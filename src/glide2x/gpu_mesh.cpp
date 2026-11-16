#include "glide2x/gpu_mesh.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <unordered_map>
#include <vector>

#include "core/log.h"
#include "glide2x/object_fade.h"
#include "glide2x/renderer.h"

// Geometry layout: docs/RE_NOTES.md (Mesh pipeline). Geometry +0 bit 0 / +4 are the lighting state
// of 0x4d7360 (dirty, frame of the last relight), so colors are re-sent only when +4 changes.
namespace u9r::gpu_mesh {
namespace {

using glide::Renderer;

template <class T>
T at(const void* base, uintptr_t off) {
  T v;
  std::memcpy(&v, reinterpret_cast<const uint8_t*>(base) + off, sizeof(T));
  return v;
}


struct Entry {
  uint32_t base = 0, nt = 0, nv = 0;
  const uint8_t* verts = nullptr;
  const uint8_t* tris = nullptr;
  uint64_t pos_hash = 0;
  uint32_t light_stamp = 0, light_flags = 0;
  uint32_t last = 0;
  bool colors_valid = false, second = false;
  float bounds[4] = {};            // Bounding sphere of the positions (center, radius).
  uint32_t last_cast = 0;          // Frame it was last drawn with casting groups (0 = never / dropped).
  const void* obj = nullptr;       // Object it was last drawn for (object_fade's current object).
  bool terrain = false;            // That object is a terrain cell (no entry at +0x14).
  std::vector<uint32_t> ranges;    // Casting triangle ranges, first << 16 | count, merged.
  std::vector<uint32_t> cut_ranges;  // Cutout groups (first << 16 | count) and their texture entries.
  std::vector<uint16_t> cut_keys;
  // terrain_order cache: group words it was sorted from, and the order.
  std::vector<uint8_t> group_words;
  std::vector<uint16_t> order;
};

std::unordered_map<const uint8_t*, Entry> g_entries;
// Direct-mapped front for g_entries (element pointers are stable): the map lookup alone was ~2.7% of
// frame samples with ~1800 resident meshes drawn per frame (M9).
struct CacheSlot {
  const uint8_t* geo;
  Entry* e;
};
CacheSlot g_cache[8192];
CacheSlot& cache_slot(const uint8_t* geo) { return g_cache[(uintptr_t(geo) >> 4) & 8191]; }
Entry* find(const uint8_t* geo) {
  CacheSlot& c = cache_slot(geo);
  if (c.geo == geo) return c.e;
  auto it = g_entries.find(geo);
  if (it == g_entries.end()) return nullptr;
  c = {geo, &it->second};
  return c.e;
}
Entry* g_last = nullptr;  // Entry of g_last_geo, the geometry last passed to prepare.
const uint8_t* g_last_geo = nullptr;
std::vector<detail::CasterView> g_caster_views;
// Last frame each object noted casting groups: geometry noted earlier than its object's latest note was
// replaced (LOD switch, other mesh) and stops casting.
std::unordered_map<const void*, uint32_t> g_obj_cast;
bool g_casters_dirty = false;  // An entry with casting groups was added or evicted.
std::map<uint32_t, uint32_t> g_free;  // Pool offset -> size, coalesced.
bool g_init = false;
uint32_t g_frame = 0;
std::vector<Renderer::ResCorner> g_corners;
std::vector<Renderer::ResTri> g_tris;
std::vector<uint32_t> g_rgba;
uint64_t g_uploads = 0, g_upload_tris = 0, g_color_uploads = 0, g_evictions = 0, g_failed = 0, g_used_tris = 0;
DWORD g_last_log = 0;

void release(uint32_t off, uint32_t size) {
  auto next = g_free.lower_bound(off);
  if (next != g_free.begin()) {
    auto prev = std::prev(next);
    if (prev->first + prev->second == off) {
      off = prev->first;
      size += prev->second;
      g_free.erase(prev);
    }
  }
  if (next != g_free.end() && off + size == next->first) {
    size += next->second;
    g_free.erase(next);
  }
  g_free[off] = size;
}

bool alloc(uint32_t size, uint32_t& off) {
  for (auto it = g_free.begin(); it != g_free.end(); ++it) {
    if (it->second < size) continue;
    off = it->first;
    const uint32_t rest = it->second - size;
    g_free.erase(it);
    if (rest) g_free[off + size] = rest;
    return true;
  }
  return false;
}

void evict(const uint8_t* geo) {
  auto it = g_entries.find(geo);
  if (it == g_entries.end()) return;
  if (cache_slot(geo).geo == geo) cache_slot(geo) = {};
  release(it->second.base, it->second.nt);
  g_used_tris -= it->second.nt;
  if (g_last == &it->second) g_last = nullptr;
  if (it->second.last_cast) g_casters_dirty = true;  // g_caster_views points into it.
  g_entries.erase(it);
}

// When the pool is full, one pass frees the least recently drawn quarter of it (never this frame's
// geometry), so a full pool does not cost a scan per upload.
bool alloc_evicting(uint32_t size, uint32_t& off) {
  if (alloc(size, off)) return true;
  std::vector<std::pair<uint32_t, const uint8_t*>> by_age;
  by_age.reserve(g_entries.size());
  for (const auto& [geo, e] : g_entries)
    if (e.last != g_frame) by_age.emplace_back(e.last, geo);
  std::sort(by_age.begin(), by_age.end());
  uint64_t freed = 0;
  for (const auto& [last, geo] : by_age) {
    if (freed >= Renderer::kResTris / 4) break;
    freed += g_entries[geo].nt;
    evict(geo);
    ++g_evictions;
  }
  return alloc(size, off);
}

// Two independent 32-bit lanes: a 64-bit multiply is a call (_allmul) on x86, ~1% of frame samples.
uint64_t hash_positions(const uint8_t* verts, uint32_t nv) {
  uint32_t a = 2166136261u, b = 0x9e3779b9u;
  const uint32_t* v = reinterpret_cast<const uint32_t*>(verts);
  for (uint32_t i = 0; i < nv; ++i, v += 6) {
    a = (((a ^ v[0]) * 16777619u ^ v[1]) * 16777619u ^ v[2]) * 16777619u;
    b = ((b + v[0]) * 0x85ebca6bu + v[1]) * 0xc2b2ae35u + v[2];
    b = (b << 13) | (b >> 19);
  }
  return (uint64_t(a) << 32) | b;
}

bool build_shape(const uint8_t* geo, uint32_t nt, uint32_t nv) {
  const uint8_t* verts = at<const uint8_t*>(geo, 0x24);
  const uint8_t* tris = at<const uint8_t*>(geo, 0x1c);
  g_corners.resize(size_t(nt) * 3);
  g_tris.resize(nt);
  for (uint32_t t = 0; t < nt; ++t) {
    const uint8_t* tri = tris + t * 0x60;
    const uint8_t* face = at<const uint8_t*>(tri, 0x5c);
    if (!face) return false;
    const uint32_t flags = at<uint32_t>(face, 0x54);
    Renderer::ResTri& rt = g_tris[t];
    std::memcpy(rt.n, face + 0x5c, 12);
    rt.d = at<float>(face, 0x68);
    rt.flags = ((flags & 0x400) ? 1u : 0u) | ((flags & 8) ? 2u : 0u);
    rt.pad[0] = rt.pad[1] = rt.pad[2] = 0;
    for (int k = 0; k < 3; ++k) {
      const int32_t vi = at<int32_t>(tri, k * 0x1c);
      if (vi < 0 || uint32_t(vi) >= nv) return false;
      Renderer::ResCorner& c = g_corners[size_t(t) * 3 + k];
      std::memcpy(&c.x, verts + size_t(vi) * 0x18, 12);
      c.u = at<float>(face, 0x14 + k * 0x1c);
      c.v = at<float>(face, 0x18 + k * 0x1c);
      c.pad[0] = c.pad[1] = c.pad[2] = 0;
    }
  }
  return true;
}

// Triangle corner RGB (+4..+6 per 0x1c block); returns whether a triangle has the second pass (+0xb).
bool build_colors(const uint8_t* tris, uint32_t nt) {
  g_rgba.resize(size_t(nt) * 3);
  bool second = false;
  for (uint32_t t = 0; t < nt; ++t) {
    const uint8_t* tri = tris + t * 0x60;
    second |= tri[0xb] != 0;
    for (int k = 0; k < 3; ++k) {
      const uint8_t* c = tri + k * 0x1c;
      g_rgba[size_t(t) * 3 + k] = uint32_t(c[4]) | (uint32_t(c[5]) << 8) | (uint32_t(c[6]) << 16);
    }
  }
  return second;
}

}  // namespace

uint32_t prepare(const uint8_t* geo, uint32_t frame) {
  Renderer& rd = glide::renderer();
  if (!rd.res_ready()) return kNone;
  if (!g_init) {
    g_free[0] = Renderer::kResTris;
    g_init = true;
  }
  g_frame = frame;
  const uint32_t nt = at<uint32_t>(geo, 8), nv = at<uint32_t>(geo, 0x10);
  const uint8_t* verts = at<const uint8_t*>(geo, 0x24);
  const uint8_t* tris = at<const uint8_t*>(geo, 0x1c);
  if (!nt || !nv || !verts || !tris || nt > Renderer::kResTris / 8) return kNone;
  const uint64_t pos_hash = hash_positions(verts, nv);

  Entry* found = find(geo);
  if (found) {
    const Entry& e = *found;
    if (e.nt != nt || e.nv != nv || e.verts != verts || e.tris != tris || e.pos_hash != pos_hash) {
      if (e.last == frame) rd.res_sync();  // Its pool range may still be queued in the pending batch.
      evict(geo), found = nullptr;
    }
  }
  if (!found) {
    uint32_t off;
    if (!build_shape(geo, nt, nv) || !alloc_evicting(nt, off)) {
      ++g_failed;
      return kNone;
    }
    rd.res_upload(off, g_corners.data(), g_tris.data(), nt);
    Entry e;
    e.base = off, e.nt = nt, e.nv = nv, e.verts = verts, e.tris = tris, e.pos_hash = pos_hash;
    {
      float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
      for (const Renderer::ResCorner& c : g_corners) {
        const float p[3] = {c.x, c.y, c.z};
        for (int i = 0; i < 3; ++i) lo[i] = std::min(lo[i], p[i]), hi[i] = std::max(hi[i], p[i]);
      }
      float r2 = 0.0f;
      for (int i = 0; i < 3; ++i) e.bounds[i] = (lo[i] + hi[i]) * 0.5f;
      for (const Renderer::ResCorner& c : g_corners) {
        const float dx = c.x - e.bounds[0], dy = c.y - e.bounds[1], dz = c.z - e.bounds[2];
        r2 = std::max(r2, dx * dx + dy * dy + dz * dz);
      }
      e.bounds[3] = std::sqrt(r2);
    }
    found = &g_entries.emplace(geo, e).first->second;
    g_used_tris += nt;
    ++g_uploads;
    g_upload_tris += nt;
  }
  Entry& e = *found;
  g_last = &e, g_last_geo = geo;
  const uint32_t stamp = at<uint32_t>(geo, 4), lflags = at<uint32_t>(geo, 0);
  // Never-lit geometry (bit 1 clear) has no settled colors yet: re-send every frame until it is lit.
  if (!e.colors_valid || stamp != e.light_stamp || lflags != e.light_flags || !(lflags & 2)) {
    if (e.colors_valid && e.last == frame) rd.res_sync();
    e.second = build_colors(tris, nt);
    rd.res_colors(e.base, g_rgba.data(), nt);
    e.light_stamp = stamp, e.light_flags = lflags, e.colors_valid = true;
    ++g_color_uploads;
  }
  e.last = frame;
  return e.second ? kNone : e.base;
}

static void note_cast_frame(Entry* e, uint32_t frame) {
  if (e->last_cast == 0) g_casters_dirty = true;
  e->last_cast = frame;
  e->obj = object_fade::current_object();
  e->terrain = e->obj && !*reinterpret_cast<const void* const*>(static_cast<const uint8_t*>(e->obj) + 0x14);
  if (e->obj) g_obj_cast[e->obj] = frame;
}

void note_caster(const uint8_t* geo, uint32_t first, uint32_t count, uint32_t frame) {
  if (!count || first + count > 0xffff) return;
  Entry* e = g_last_geo == geo ? g_last : find(geo);
  if (!e) return;
  note_cast_frame(e, frame);
  for (uint32_t& r : e->ranges) {
    const uint32_t f = r >> 16, n = r & 0xffff;
    if (first >= f && first + count <= f + n) return;  // Already noted.
    if (f + n == first) {  // Contiguous with this range: extend it.
      r = (f << 16) | (n + count);
      return;
    }
  }
  e->ranges.push_back((first << 16) | count);
}

void note_cutout(const uint8_t* geo, uint32_t first, uint32_t count, uint16_t key, uint32_t frame) {
  if (!count || first + count > 0xffff) return;
  Entry* e = g_last_geo == geo ? g_last : find(geo);
  if (!e) return;
  note_cast_frame(e, frame);
  const uint32_t r = (first << 16) | count;
  for (size_t i = 0; i < e->cut_ranges.size(); ++i)
    if (e->cut_ranges[i] == r) {
      e->cut_keys[i] = key;  // The group's texture may have been reloaded under another entry.
      return;
    }
  e->cut_ranges.push_back(r);
  e->cut_keys.push_back(key);
}

namespace detail {
uint32_t g_superseded = 0;

bool superseded(const void* obj, uint32_t last_cast) {
  if (!obj) return false;
  const auto it = g_obj_cast.find(obj);
  return it != g_obj_cast.end() && it->second != last_cast;
}

const std::vector<CasterView>& casters() {
  if (g_casters_dirty) {
    g_caster_views.clear();
    for (const auto& [geo, e] : g_entries)
        if (e.last_cast)
          g_caster_views.push_back({&e.base, const_cast<uint32_t*>(&e.last_cast), &e.obj, &e.ranges, &e.cut_ranges,
                                    &e.cut_keys, e.bounds, &e.terrain});
    g_casters_dirty = false;
  }
  return g_caster_views;
}
}  // namespace detail

const uint16_t* terrain_order(const uint8_t* geo, const uint8_t* groups, uint32_t count) {
  if (!g_last || g_last_geo != geo) return nullptr;
  Entry& e = *g_last;
  const size_t bytes = size_t(count) * 0x18;
  if (e.order.size() == count && e.group_words.size() == bytes && std::memcmp(e.group_words.data(), groups, bytes) == 0)
    return e.order.data();
  e.group_words.assign(groups, groups + bytes);
  e.order.resize(count);
  for (uint32_t i = 0; i < count; ++i) e.order[i] = uint16_t(i);
  std::stable_sort(e.order.begin(), e.order.end(), [&](uint16_t a, uint16_t b) {
    const uint8_t* ga = groups + a * 0x18;
    const uint8_t* gb = groups + b * 0x18;
    const int c = std::memcmp(ga, gb, 8);  // texture id, flags
    if (c) return c < 0;
    return std::memcmp(ga + 0xc, gb + 0xc, 0xc) < 0;  // alpha, frame, rest (not first/count)
  });
  return e.order.data();
}

void stats_log() {
  const DWORD t = GetTickCount();
  if (t - g_last_log < 5000) return;
  g_last_log = t;
  U9R_LOG("gpu mesh: resident %zu geometries %llu triangles; in 5 s uploads %llu (%llu tris), color uploads %llu, "
          "evictions %llu, failed %llu",
          g_entries.size(), g_used_tris, g_uploads, g_upload_tris, g_color_uploads, g_evictions, g_failed);
  g_uploads = g_upload_tris = g_color_uploads = g_evictions = g_failed = 0;
}

}  // namespace u9r::gpu_mesh
