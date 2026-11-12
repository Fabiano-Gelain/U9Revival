#include "glide2x/world_probe.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <unordered_map>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/renderer.h"

// Layouts: docs/RE_NOTES.md (Mesh pipeline, GPU world renderer M9).
namespace u9r::world_probe {
namespace {

template <class T>
T at(const void* base, uintptr_t off) {
  T v;
  std::memcpy(&v, reinterpret_cast<const uint8_t*>(base) + off, sizeof(T));
  return v;
}

int64_t now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}
double g_qpc_ms = 0;
double ms(int64_t q) { return double(q) * g_qpc_ms; }

uint64_t mix(uint64_t h, uint32_t w) { return (h ^ w) * 0x100000001b3ull; }

// Hashes of what a GPU copy of the geometry would hold, kept apart to tell why a geometry changed.
struct Hashes {
  uint64_t pos = 0, idx = 0, uv = 0, grp = 0, col = 0;
};

struct Geo {
  uint32_t nv = 0, nt = 0;
  Hashes h;
  uint32_t first = 0, last = 0;
};

struct Interval {
  uint32_t frames = 0;
  uint64_t calls = 0, instances = 0, cam_space = 0, tris = 0;
  uint64_t unique = 0, unique_max = 0, fresh = 0, fresh_max = 0, fresh_bytes = 0;
  uint64_t moved = 0, reindexed = 0, uv_changed = 0, regrouped = 0, resized = 0, relit = 0, relit_max = 0, relit_tris = 0;
  uint64_t water_calls = 0, water_pass = 0, water_tris = 0, water_shared = 0, water_mode[4] = {};
  uint64_t wave_changes = 0;
  int64_t water_q = 0, water_max_q = 0, draw_q = 0, draw_max_q = 0, mesh_q = 0, probe_q = 0;
};

struct Frame {
  uint32_t unique = 0, fresh = 0, relit = 0;
  int64_t water_q = 0, draw_q = 0;
};

std::unordered_map<const uint8_t*, Geo> g_geos;
Interval g_iv;
Frame g_fr;
uint32_t g_frame = 0;
uint64_t g_wave_hash = 0;
DWORD g_last_log = 0;
int g_draw_depth = 0;
int64_t g_mesh_t0 = 0, g_draw_t0 = 0;
int g_details = 0, g_changed_logged = 0;

uint32_t geometry_tris(const uint8_t* geo) {
  uint32_t n = 0;
  const uint32_t groups = at<uint32_t>(geo, 0x18);
  const uint8_t* g = at<const uint8_t*>(geo, 0x2c);
  for (uint32_t i = 0; g && i < groups; ++i) n += at<uint16_t>(g, i * 0x18 + 0xa);
  return n;
}

Hashes hash_geometry(const uint8_t* geo) {
  Hashes h;
  h.pos = h.idx = h.uv = h.grp = h.col = 0xcbf29ce484222325ull;
  const uint32_t nv = at<uint32_t>(geo, 0x10);
  const uint32_t* v = at<const uint32_t*>(geo, 0x24);
  for (uint32_t i = 0; v && i < nv; ++i, v += 6) h.pos = mix(mix(mix(h.pos, v[0]), v[1]), v[2]);
  const uint8_t* tris = at<const uint8_t*>(geo, 0x1c);
  const uint32_t groups = at<uint32_t>(geo, 0x18);
  const uint8_t* g = at<const uint8_t*>(geo, 0x2c);
  for (uint32_t gi = 0; g && tris && gi < groups; ++gi, g += 0x18) {
    for (int w = 0; w < 6; ++w) h.grp = mix(h.grp, at<uint32_t>(g, w * 4));
    const uint8_t* t = tris + uint32_t(at<uint16_t>(g, 8)) * 0x60;
    for (uint32_t ti = at<uint16_t>(g, 0xa); ti; --ti, t += 0x60) {
      const uint8_t* face = at<const uint8_t*>(t, 0x5c);
      h.idx = mix(mix(mix(mix(h.idx, at<uint32_t>(t, 0)), at<uint32_t>(t, 0x1c)), at<uint32_t>(t, 0x38)),
                  uint32_t(reinterpret_cast<uintptr_t>(face)));
      if (face)
        for (int k = 0; k < 3; ++k)
          h.uv = mix(mix(h.uv, at<uint32_t>(face, 0x14 + k * 0x1c)), at<uint32_t>(face, 0x18 + k * 0x1c));
      for (int k = 0; k < 3; ++k)
        h.col = mix(mix(h.col, at<uint32_t>(t, k * 0x1c + 4)), at<uint32_t>(t, k * 0x1c + 8));
    }
  }
  return h;
}

void end_frame() {
  Interval& v = g_iv;
  ++v.frames;
  v.unique += g_fr.unique;
  v.unique_max = std::max<uint64_t>(v.unique_max, g_fr.unique);
  v.fresh_max = std::max<uint64_t>(v.fresh_max, g_fr.fresh);
  v.relit_max = std::max<uint64_t>(v.relit_max, g_fr.relit);
  v.water_max_q = std::max(v.water_max_q, g_fr.water_q);
  v.draw_max_q = std::max(v.draw_max_q, g_fr.draw_q);
  g_fr = {};

  // 64x64 float wave table read by the water pass (0x560a68).
  uint64_t h = 0xcbf29ce484222325ull;
  const uint32_t* wave = reinterpret_cast<const uint32_t*>(0x91afe0);
  for (int i = 0; i < 64 * 64; ++i) h = mix(h, wave[i]);
  if (h != g_wave_hash) ++v.wave_changes;
  g_wave_hash = h;

  const DWORD t = GetTickCount();
  if (t - g_last_log < DWORD(config().trace_interval_s * 1000.0)) return;
  g_last_log = t;

  // Resident set: geometries drawn in the last 300 frames, as a 32-byte-per-corner vertex buffer.
  uint64_t live = 0, live_bytes = 0;
  for (auto it = g_geos.begin(); it != g_geos.end();) {
    if (g_frame - it->second.last > 600) {
      it = g_geos.erase(it);
      continue;
    }
    if (g_frame - it->second.last <= 300) ++live, live_bytes += uint64_t(it->second.nt) * 96;
    ++it;
  }
  const double f = std::max(1u, v.frames);
  const uint8_t* cam = reinterpret_cast<const uint8_t*>(*reinterpret_cast<uintptr_t*>(0x850228));
  float scroll_x = 0, scroll_y = 0, wave_t = 0;
  if (cam && at<const uint8_t*>(cam, 0xcc)) {
    scroll_x = at<float>(at<const uint8_t*>(cam, 0xcc), 0xe4);
    scroll_y = at<float>(at<const uint8_t*>(cam, 0xcc), 0xe8);
  }
  if (cam && at<const uint8_t*>(cam, 0xc0)) wave_t = at<float>(at<const uint8_t*>(cam, 0xc0), 0x74);
  U9R_LOG("world probe: %u frames; per frame: mesh calls %.0f (instances %.0f, cam-space %.0f), tris %.0f, unique "
          "geometries %.0f (max %llu), new %.1f (max %llu, %.1f KB), relit %.1f (max %llu, tris %.0f); in interval moved %llu, "
          "reindexed %llu, uv %llu, groups %llu, resized %llu; resident %llu geometries %.1f MB",
          v.frames, v.calls / f, v.instances / f, v.cam_space / f, v.tris / f, v.unique / f, v.unique_max,
          v.fresh / f, v.fresh_max, v.fresh_bytes / f / 1024.0, v.relit / f, v.relit_max, v.relit_tris / f,
          v.moved, v.reindexed, v.uv_changed, v.regrouped, v.resized, live, live_bytes / 1048576.0);
  U9R_LOG("world probe: per frame ms: object draw 0x560df0 %.2f (max %.2f), of it mesh 0x5624e0 %.2f, probe %.2f; "
          "water 0x560680 %.2f (max %.2f), calls %.1f, drawn %.1f, tris %.0f, shared with a drawn mesh %.1f, modes "
          "0x31/0x16/0x2b/0x31 %llu/%llu/%llu/%llu; wave table changed on %llu frames; scroll %.3f,%.3f t %.3f",
          ms(v.draw_q) / f, ms(v.draw_max_q), ms(v.mesh_q) / f, ms(v.probe_q) / f, ms(v.water_q) / f,
          ms(v.water_max_q), v.water_calls / f, v.water_pass / f, v.water_tris / f, v.water_shared / f,
          v.water_mode[0], v.water_mode[1], v.water_mode[2], v.water_mode[3], v.wave_changes, scroll_x, scroll_y,
          wave_t);
  v = {};
}

void tick_frame() {
  const uint32_t fi = glide::renderer().frame_index();
  if (fi == g_frame) return;
  end_frame();
  g_frame = fi;
}

using DrawFn = void(__fastcall*)(void* cam, void*, uint8_t* mesh);
using WaterFn = void(__fastcall*)(void* cam, void*, uint8_t* obj);
DrawFn orig_draw;
WaterFn orig_water;

void __fastcall hk_draw(void* cam, void* edx, uint8_t* mesh) {
  if (g_draw_depth++ == 0) g_draw_t0 = now();
  orig_draw(cam, edx, mesh);
  if (--g_draw_depth == 0) {
    const int64_t dt = now() - g_draw_t0;
    g_iv.draw_q += dt;
    g_fr.draw_q += dt;
  }
}

void __fastcall hk_water(void* cam, void* edx, uint8_t* obj) {
  tick_frame();
  Interval& v = g_iv;
  ++v.water_calls;
  ++v.water_mode[(at<uint32_t>(obj, 0x170) >> 7) & 3];
  const uint8_t* mesh = at<const uint8_t*>(obj, 0x174);
  const uint8_t* geo = mesh ? at<const uint8_t*>(mesh, 0xa8) : nullptr;
  if (geo) {
    // Same gate as 0x5606f2..0x560715: resource flags 0x100 and 0x200 (only when resident).
    const uint8_t* const* slot = at<const uint8_t* const*>(geo, 0x30);
    const uint8_t* res = slot ? *slot : nullptr;
    if (res) {
      const uint32_t flags = at<uint32_t>(res + at<uint32_t>(geo, 0x34), 0);
      if ((flags & 0x300) == 0x300) {
        ++v.water_pass;
        v.water_tris += at<uint32_t>(geo, 8);
      }
    }
    auto it = g_geos.find(geo);
    if (it != g_geos.end() && it->second.last == g_frame) ++v.water_shared;
    if (g_details < 3) {
      ++g_details;
      const float* p = at<const float*>(geo, 0x24);
      U9R_LOG("world probe: water obj %p flags %08x mesh %p geo %p verts %u tris(+8) %u group tris %u groups %u "
              "v0 %.1f,%.1f,%.1f res flags %08x",
              obj, at<uint32_t>(obj, 0x170), mesh, geo, at<uint32_t>(geo, 0x10), at<uint32_t>(geo, 8),
              geometry_tris(geo), at<uint32_t>(geo, 0x18), p ? p[0] : 0, p ? p[1] : 0, p ? p[2] : 0,
              res ? at<uint32_t>(res + at<uint32_t>(geo, 0x34), 0) : 0);
    }
  }
  const int64_t t0 = now();
  orig_water(cam, edx, obj);
  const int64_t dt = now() - t0;
  v.water_q += dt;
  g_fr.water_q += dt;
}

}  // namespace

bool enabled() { return config().trace_world_gpu; }

void mesh_begin(const uint8_t* mesh) {
  const int64_t t0 = now();
  tick_frame();
  Interval& v = g_iv;
  ++v.calls;
  if ((at<uint32_t>(mesh, 0xc4) >> 2) & 1) ++v.cam_space;
  const uint8_t* geo = at<const uint8_t*>(mesh, 0xa8);
  if (geo) {
    const uint32_t nv = at<uint32_t>(geo, 0x10), nt = geometry_tris(geo);
    v.tris += nt;
    Geo& g = g_geos[geo];
    if (g.last == g_frame && g.first != 0) {
      ++v.instances;
    } else {
      ++g_fr.unique;
      const Hashes h = hash_geometry(geo);
      if (g.first == 0) {
        ++g_fr.fresh, ++v.fresh, v.fresh_bytes += uint64_t(nt) * 96;
        g.first = g_frame ? g_frame : 1;
      } else if (g.nv != nv || g.nt != nt) {
        ++v.resized;
      } else {
        const bool moved = h.pos != g.h.pos, reidx = h.idx != g.h.idx, uv = h.uv != g.h.uv, grp = h.grp != g.h.grp;
        v.moved += moved, v.reindexed += reidx, v.uv_changed += uv, v.regrouped += grp;
        if (h.col != g.h.col) ++g_fr.relit, ++v.relit, v.relit_tris += nt;
        if ((moved || reidx || uv || grp) && g_changed_logged < 12) {
          ++g_changed_logged;
          U9R_LOG("world probe: changed geo %p mesh %p flags(+0xc4) %08x verts %u tris %u groups %u: pos %d idx %d "
                  "uv %d groups %d, group0 %08x %08x %08x",
                  geo, mesh, at<uint32_t>(mesh, 0xc4), nv, nt, at<uint32_t>(geo, 0x18), moved, reidx, uv, grp,
                  at<uint32_t>(at<const uint8_t*>(geo, 0x2c), 0), at<uint32_t>(at<const uint8_t*>(geo, 0x2c), 4),
                  at<uint32_t>(at<const uint8_t*>(geo, 0x2c), 0x10));
        }
      }
      g.h = h;
      g.nv = nv, g.nt = nt, g.last = g_frame;
    }
  }
  g_mesh_t0 = now();
  v.probe_q += g_mesh_t0 - t0;
}

void mesh_end() { g_iv.mesh_q += now() - g_mesh_t0; }

void install() {
  if (!enabled()) return;
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_qpc_ms = 1000.0 / double(f.QuadPart);
  static const uint8_t k_draw[] = {0x56, 0x57, 0x8b, 0x7c, 0x24, 0x0c};
  static const uint8_t k_water[] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0x20, 0x02, 0x00, 0x00};
  hook::install(0x560df0, k_draw, &hk_draw, &orig_draw, "object draw (0x560df0, world probe)");
  hook::install(0x560680, k_water, &hk_water, &orig_water, "water pass (0x560680, world probe)");
  U9R_LOG("world probe: on");
}

}  // namespace u9r::world_probe
