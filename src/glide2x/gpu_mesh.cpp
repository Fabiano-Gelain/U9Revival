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

// Ranges of moved geometries kept for frame interpolation until the end of this swap (tick_end).
std::vector<std::pair<uint32_t, uint32_t>> g_deferred;

void evict(const uint8_t* geo, bool defer = false) {
  auto it = g_entries.find(geo);
  if (it == g_entries.end()) return;
  if (cache_slot(geo).geo == geo) cache_slot(geo) = {};
  if (defer) g_deferred.emplace_back(it->second.base, it->second.nt);
  else release(it->second.base, it->second.nt);
  g_used_tris -= it->second.nt;
  if (g_last == &it->second) g_last = nullptr;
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

namespace {
uint32_t g_moved_same = 0, g_moved_other = 0;
}  // namespace

void tick_end() {
  for (const auto& [off, size] : g_deferred) release(off, size);
  g_deferred.clear();
}

void take_move_counts(uint32_t& same_topology, uint32_t& other) {
  same_topology = g_moved_same, other = g_moved_other;
  g_moved_same = g_moved_other = 0;
}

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
  uint32_t moved_from = kNone;
  if (found) {
    const Entry& e = *found;
    if (e.nt != nt || e.nv != nv || e.verts != verts || e.tris != tris || e.pos_hash != pos_hash) {
      if (e.last == frame) rd.res_sync();  // Its pool range may still be queued in the pending batch.
      const bool same = e.nt == nt && e.nv == nv && e.tris == tris;
      ++(same ? g_moved_same : g_moved_other);
      // Interpolation lerps from the previous tick's upload: only one drawn in the previous tick.
      const bool keep = same && e.last + 1 == frame && rd.ip_movers();
      if (keep) moved_from = e.base;
      evict(geo, keep), found = nullptr;
    }
  }
  if (!found) {
    uint32_t off;
    if (!build_shape(geo, nt, nv) || !alloc_evicting(nt, off)) {
      ++g_failed;
      return kNone;
    }
    rd.res_upload(off, g_corners.data(), g_tris.data(), nt);
    if (moved_from != kNone) rd.ip_mover(off, moved_from, nt);
    Entry e;
    e.base = off, e.nt = nt, e.nv = nv, e.verts = verts, e.tris = tris, e.pos_hash = pos_hash;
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
