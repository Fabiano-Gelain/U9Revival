#include "glide2x/mesh_path.h"


#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/frame_trace.h"
#include "glide2x/gpu_mesh.h"
#include "glide2x/object_fade.h"
#include "glide2x/renderer.h"
#include "glide2x/world_probe.h"

// Layouts and behavior are in docs/RE_NOTES.md (Mesh pipeline). This mirrors 0x5624e0 step by
// step; only the final per-triangle call differs for triangles the fast path can take.
namespace u9r::mesh_path {
namespace {

using glide::GrVertex;
using glide::Renderer;

template <class T>
T& at(const void* base, uintptr_t off) {
  return *reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(base) + off);
}

// The 13-float vertex 0x5624e0 hands to the rasterizer (+0x54 / +0x5c): screen x, depth, screen y
// (camera x, depth, z after the clip re-transform), RGB, A, second RGB, second-pass flag, u, v.
struct V13 {
  float x, d, y;
  float r, g, b, a;
  float r2, g2, b2;
  uint32_t second;  // 0x588290 tests it as a float against 0.0; the engine stores 0 or 1.
  float u, v;
};
static_assert(sizeof(V13) == 0x34);

constexpr uint32_t kGlideRasterizerVtbl = 0x74fd10;

// Glide rasterizer fields.
// Distance fade (on in gameplay): byte +0x29 enables, floats +0x2c end, +0x30 start, +0x34 range.
constexpr uintptr_t kRFade = 0x29, kRFadeEnd = 0x2c, kRFadeStart = 0x30, kRFadeRange = 0x34, kRMode = 0x40, kRFar = 0x50, kRMiddle = 0x54,
                    kRNear = 0x58, kROowScale = 0x49cc8, kRTexInfo = 0x49cd4, kRFlags = 0x49cdc,
                    kRStateApplied = 0x49ce4, kRSkipAll = 0x450564;
// Rasterizer flags at kRFlags: textured, translucent modes (depth-sorted later), second pass.
constexpr uint32_t kFlagTextured = 0x20, kFlagTranslucent = 0xe;

using MeshFn = void(__fastcall*)(uint8_t* cam, void*, uint8_t* mesh);
using SetGroupFn = void(__fastcall*)(void* r, void*, const void* group);
using OutcodeFn = uint32_t(__fastcall*)(void* r, void*, V13* a, V13* b, V13* c, uint32_t clip_flags);
using ClipFn = uint32_t(__fastcall*)(void* r, void*, V13* a, V13* b, V13* c, uint32_t code);
using ApplyStateFn = void(__fastcall*)(void* r, void*, int);
using TransformFn = void(__fastcall*)(const void* m, void*, const float* in, float* out);  // 0x4e1f60
using PlaneFn = float(__fastcall*)(const void* plane, void*, const float* p);              // 0x4a6820

const auto kTransform = reinterpret_cast<TransformFn>(0x4e1f60);
const auto kPlaneDist = reinterpret_cast<PlaneFn>(0x4a6820);
int& g_stat_group_tris = *reinterpret_cast<int*>(0x98c774);
int& g_stat_backface = *reinterpret_cast<int*>(0x98c770);
int& g_stat_verts = *reinterpret_cast<int*>(0x98c764);
int& g_stat_tris = *reinterpret_cast<int*>(0x98c760);

MeshFn orig_mesh;
bool g_fast_on = false;
bool g_gpu_meshes = false;
uint64_t g_gpu_groups = 0, g_gpu_tris = 0, g_gpu_meshes_n = 0, g_cpu_near = 0;
int64_t g_prepare_q = 0, g_push_q = 0;
uint64_t g_groups_skipped = 0, g_terrain_meshes = 0, g_terrain_groups = 0;
// QueryPerformanceCounter per group cost ~10% of all frame samples (2026-11-11 walk, ~25k groups per
// frame): CPU timing of the resident path only with [Debug] TraceWorldGpu.
bool g_timing = false;

int64_t qpc() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

void poll_toggle_key() {
  static DWORD last_tick = 0;
  static bool was_down = false;
  const int key = config().mesh_path_key;
  const DWORD t = GetTickCount();
  if (!key || t == last_tick) return;
  last_tick = t;
  const bool down = (GetAsyncKeyState(key) & 0x8000) != 0;
  if (down && !was_down) {
    g_fast_on = !g_fast_on;
    U9R_LOG("mesh path: fast path %s (hotkey)", g_fast_on ? "on" : "off");
  }
  was_down = down;
}

template <class F>
F vfunc(void* obj, uintptr_t slot) {
  return reinterpret_cast<F>(at<void*>(at<void*>(obj, 0), slot));
}

// 0x5a0840: x/y go through __ftol(v * 16) * 0.0625 (1/16 px grid).
float snap(float v) { return float(int32_t(v * 16.0f)) * 0.0625f; }

// 0x5a0a2b: alpha fades out between start and end depth; past the end the third vertex gets 2.0
// instead of 0 (engine quirk, kept).
float fade_alpha(const uint8_t* r, float a, float d, int k) {
  if (!at<uint8_t>(r, kRFade) || !(d > at<float>(r, kRFadeStart))) return a;
  const float end = at<float>(r, kRFadeEnd);
  if (!(d < end)) return k == 2 ? 2.0f : 0.0f;
  return float((double(end) - d) / at<float>(r, kRFadeRange) * a);
}

struct Verify {
  std::vector<GrVertex> captured;
  uint64_t compared = 0, mismatched = 0, clipped = 0, fast_would = 0;
  float max_xy = 0, max_oow_rel = 0, max_rgba = 0, max_st_rel = 0;
  int details = 0;
  DWORD last_log = 0;
} g_verify;

void verify_compare(const Renderer::FastVertex* f, const GrVertex* g, bool textured) {
  ++g_verify.compared;
  bool bad = false;
  for (int k = 0; k < 3; ++k) {
    const float dxy = std::max(std::fabs(f[k].x - g[k].x), std::fabs(f[k].y - g[k].y));
    const float doow = std::fabs(f[k].oow - g[k].oow) / std::max(std::fabs(g[k].oow), 1e-30f);
    const float drgba = std::max({std::fabs(f[k].r - g[k].r), std::fabs(f[k].g - g[k].g), std::fabs(f[k].b - g[k].b),
                                  std::fabs(f[k].a - g[k].a)});
    float dst = 0;
    if (textured) {
      const auto rel = [](float a, float b) { return std::fabs(a - b) / std::max(std::fabs(b), 1e-3f); };
      dst = std::max(rel(f[k].sow, g[k].tmuvtx[0].sow), rel(f[k].tow, g[k].tmuvtx[0].tow));
    }
    g_verify.max_xy = std::max(g_verify.max_xy, dxy);
    g_verify.max_oow_rel = std::max(g_verify.max_oow_rel, doow);
    g_verify.max_rgba = std::max(g_verify.max_rgba, drgba);
    g_verify.max_st_rel = std::max(g_verify.max_st_rel, dst);
    if (dxy > 0 || doow > 1e-6f || drgba > 0 || dst > 1e-5f) bad = true;
  }
  if (!bad) return;
  ++g_verify.mismatched;
  if (g_verify.details < 8) {
    ++g_verify.details;
    U9R_LOG("mesh verify: mismatch v0 fast(%.4f,%.4f oow %.6g rgba %g,%g,%g,%g st %g,%g) engine(%.4f,%.4f oow %.6g rgba "
            "%g,%g,%g,%g st %g,%g)",
            f[0].x, f[0].y, f[0].oow, f[0].r, f[0].g, f[0].b, f[0].a, f[0].sow, f[0].tow, g[0].x, g[0].y, g[0].oow,
            g[0].r, g[0].g, g[0].b, g[0].a, g[0].tmuvtx[0].sow, g[0].tmuvtx[0].tow);
  }
}

// Why meshes / triangles did not take the fast path, logged with the verify results.
enum MeshReason { kMeshOk, kMeshVtbl, kMeshMode, kMeshSkip, kMeshReasons };
enum TriReason { kTriFast, kTriPlanes, kTriTranslucent, kTriSecond, kTriDepthMode, kTriNear, kTriFar, kTriUi, kTriReasons };
uint64_t g_mesh_reason[kMeshReasons], g_tri_reason[kTriReasons];
uint64_t g_casters = 0, g_blobs_hidden = 0;
// Scene caster groups by shadow_state: casts, alpha test, chroma key, texture with alpha.
uint64_t g_cast_state[4];
// TraceShadows: translucent groups of static meshes by TMU0 format (16 = untextured) and cause.
struct PlateStat {
  uint32_t draws = 0, tris = 0;
  float nz = 0.0f, size[3] = {};
  int type = -1;
};
std::unordered_map<int16_t, PlateStat> g_plates;
uint64_t g_tl_fmt[17], g_tl_group_alpha = 0, g_tl_vertex_alpha = 0, g_tl_alpha_test = 0, g_tl_tris = 0;
// TraceShadows census per mesh class (scene-wide shadow study): which meshes are world-space (drawn
// with the view matrix itself), which can be resident, and their triangle counts.
enum CensusClass { kCTerrain, kCActor, kCBlob, kCScenery, kCOutside, kCensusClasses };
struct Census {
  uint64_t meshes, world, other_matrix, no_view, cam_space, resident, tris, resident_tris;
};
Census g_census[kCensusClasses];

void stats_log() {
  const DWORD t = GetTickCount();
  if (t - g_verify.last_log < 5000) return;
  g_verify.last_log = t;
  const uint64_t* m = g_mesh_reason;
  const uint64_t* tr = g_tri_reason;
  U9R_LOG("mesh path: meshes ok %llu vtbl %llu mode %llu skip %llu; tris fast %llu planes %llu translucent %llu "
          "second %llu depthmode %llu near %llu far %llu ui %llu",
          m[kMeshOk], m[kMeshVtbl], m[kMeshMode], m[kMeshSkip], tr[kTriFast], tr[kTriPlanes],
          tr[kTriTranslucent], tr[kTriSecond], tr[kTriDepthMode], tr[kTriNear], tr[kTriFar], tr[kTriUi]);
  if (config().trace_shadows) {
    static const char* const kNames[] = {"terrain", "actor", "blob", "scenery", "outside loop"};
    for (int i = 0; i < kCensusClasses; ++i) {
      const Census& c = g_census[i];
      U9R_LOG("mesh census %s: meshes %llu, world-space %llu, other matrix %llu, before view %llu, camera-space %llu, "
              "resident %llu, tris %llu (resident %llu)",
              kNames[i], c.meshes, c.world, c.other_matrix, c.no_view, c.cam_space, c.resident, c.tris, c.resident_tris);
    }
    std::memset(g_census, 0, sizeof(g_census));
  }
  if (config().actor_shadows > 0.0f) {
    U9R_LOG("mesh path: actor shadow casters %llu, blob shadows hidden %llu; scene caster groups %llu, left out: alpha test %llu, "
            "chroma %llu, alpha texture %llu",
            g_casters, g_blobs_hidden, g_cast_state[0], g_cast_state[1], g_cast_state[2], g_cast_state[3]);
    std::memset(g_cast_state, 0, sizeof(g_cast_state));
    if (config().trace_shadows) {
      std::string f;
      for (int i = 0; i < 17; ++i)
        if (g_tl_fmt[i]) f += (f.empty() ? "" : ", ") + std::string(i == 16 ? "untextured" : "fmt" + std::to_string(i)) + " " + std::to_string(g_tl_fmt[i]);
      U9R_LOG("mesh path: translucent static groups: %s; group alpha < 255 %llu, per-vertex alpha %llu, alpha test %llu, tris %llu",
              f.empty() ? "none" : f.c_str(), g_tl_group_alpha, g_tl_vertex_alpha, g_tl_alpha_test, g_tl_tris);
      std::memset(g_tl_fmt, 0, sizeof(g_tl_fmt));
      std::vector<std::pair<int16_t, PlateStat>> pl(g_plates.begin(), g_plates.end());
      std::sort(pl.begin(), pl.end(), [](const auto& a, const auto& b) { return a.second.draws > b.second.draws; });
      std::string line;
      for (size_t i = 0; i < pl.size() && i < 16; ++i) {
        char b[128];
        std::snprintf(b, sizeof(b), " [tex %d type %d draws %u tris %u |nz| %.2f size %.0fx%.0fx%.0f]", pl[i].first,
                      pl[i].second.type, pl[i].second.draws, pl[i].second.tris, pl[i].second.nz, pl[i].second.size[0],
                      pl[i].second.size[1], pl[i].second.size[2]);
        line += b;
      }
      if (!pl.empty()) U9R_LOG("mesh path: solid alpha-tested groups (%zu textures):%s", pl.size(), line.c_str());
      g_plates.clear();
      g_tl_group_alpha = g_tl_vertex_alpha = g_tl_alpha_test = g_tl_tris = 0;
    }
    g_casters = g_blobs_hidden = 0;
  }
  if (g_gpu_meshes) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    const double k = 1000.0 / double(f.QuadPart);
    Renderer::ResStats& rs = glide::renderer().res_stats();
    U9R_LOG("mesh path: terrain meshes %llu groups %llu; resident batch ends %llu, only TMU0 texture differs %llu "
            "(same size) + %llu (other size)",
            g_terrain_meshes, g_terrain_groups, rs.changes, rs.tex_only, rs.tex_size);
    U9R_LOG("mesh path: texture array slices filled %llu, evicted %llu (since start)",
            glide::renderer().tex_array_copies(), glide::renderer().tex_array_evictions());
    g_terrain_meshes = g_terrain_groups = 0;
    U9R_LOG("mesh path: GPU meshes %llu groups %llu (state calls skipped %llu) tris %llu, CPU near %llu; draws %llu (tris "
            "%llu)",
            g_gpu_meshes_n, g_gpu_groups, g_groups_skipped, g_gpu_tris, g_cpu_near, rs.flushes, rs.tris);
    if (g_timing)
      U9R_LOG("mesh path: ms in 5 s: prepare %.1f, push %.1f (update %.1f, map %.1f, draw %.1f), uploads %.1f",
              g_prepare_q * k, g_push_q * k, rs.update_q * k, rs.map_q * k, rs.draw_q * k, rs.upload_q * k);
    g_gpu_meshes_n = g_gpu_groups = g_gpu_tris = g_cpu_near = 0;
    g_prepare_q = g_push_q = 0;
    g_groups_skipped = 0;
    rs = {};
    gpu_mesh::stats_log();
  }
  if (!config().verify_mesh_path) return;
  U9R_LOG("mesh verify: fast-eligible %llu, compared %llu, mismatched %llu, clipped by engine %llu; max |dxy| %g, "
          "oow rel %g, |drgba| %g, st rel %g",
          g_verify.fast_would, g_verify.compared, g_verify.mismatched, g_verify.clipped, g_verify.max_xy,
          g_verify.max_oow_rel, g_verify.max_rgba, g_verify.max_st_rel);
}

// Whether the rasterizer would draw this triangle right away through +0x80 with constant alpha 255
// (0x588290): opaque, no queued second pass. Translucent ones go to its depth-sorted lists instead.
TriReason fast_reason(const uint8_t* r, const V13& v0) {
  if (at<uint32_t>(r, kRFlags) & kFlagTranslucent) return kTriTranslucent;
  if (v0.second && !(at<uint32_t>(at<uint8_t*>(r, kRTexInfo), 0x10) & 0x10)) return kTriSecond;
  return kTriFast;
}

// static_caster: the mesh may cast scene shadows (inside DrawObjects, not an actor or blob shadow).
void draw_mesh(uint8_t* cam, uint8_t* mesh, bool verify, bool static_caster) {
  uint8_t* r = at<uint8_t*>(cam, 0x4);
  Renderer& rd = glide::renderer();
  const bool cam_space = (at<uint32_t>(mesh, 0xc4) >> 2) & 1;

  float eye[3];
  {
    const float zero[3] = {0, 0, 0};
    kTransform(mesh + 0x3c, nullptr, cam_space ? zero : reinterpret_cast<const float*>(cam + 0xc4), eye);
  }
  const uint8_t* geo = at<uint8_t*>(mesh, 0xa8);
  const uint8_t* group = at<uint8_t*>(geo, 0x2c);
  const uint8_t* tris = at<uint8_t*>(geo, 0x1c);
  const uint8_t* verts = at<uint8_t*>(geo, 0x24);
  const uint32_t groups = at<uint32_t>(geo, 0x18);
  const uint32_t clip_flags = at<uint32_t>(cam, 0x10);
  if (!cam_space && !rd.view_noted()) {
    const uint8_t* const* rslot = at<const uint8_t* const*>(geo, 0x30);
    const uint8_t* res = rslot ? *rslot : nullptr;
    const bool terrain = res && (at<uint32_t>(res + at<uint32_t>(geo, 0x34), 0) & 0x300) == 0x300;
    Renderer::View v{};
    std::memcpy(v.m, cam + 0x44, sizeof(v.m));
    std::memcpy(v.pos, cam + 0xc4, sizeof(v.pos));
    v.proj[0] = at<float>(cam, 8), v.proj[1] = at<float>(cam, 0xc), v.proj[2] = at<float>(cam, 0xa4),
    v.proj[3] = at<float>(cam, 0xa8);
    v.far_d = at<float>(r, kRFar);
    v.oow_scale = at<float>(r, kROowScale);
    rd.note_view(v, terrain);
  }

  const float near_d = at<float>(r, kRNear);
  const float far_d = (clip_flags & 0x20) ? at<float>(r, kRFar) : at<float>(r, kRMiddle);
  const float oow_scale = at<float>(r, kROowScale);
  const bool fast_planes = far_d > near_d && near_d > 0.0f;

  const auto set_group = vfunc<SetGroupFn>(r, 0x2c);
  const auto outcodes = vfunc<OutcodeFn>(r, 0x54);
  const auto clip = vfunc<ClipFn>(r, 0x5c);

  // GPU-resident path: the whole mesh must pass the fast path's near rule (camera-space depth of every
  // vertex, already projected by 0x55fb40 / 0x560df0) and stay clear of push_fast_tri's UI-plane test.
  uint32_t res_base = gpu_mesh::kNone, res_inst = ~0u;
  if (g_gpu_meshes && !verify && fast_planes && !cam_space && rd.fast_path_ok()) {
    const uint32_t nv = at<uint32_t>(geo, 0x10);
    float dmin = 1e30f;
    for (uint32_t i = 0; i < nv; ++i) {
      const float d = at<float>(verts, i * 0x18 + 0x10);
      dmin = std::min(dmin, d);
    }
    const int64_t q0 = g_timing ? qpc() : 0;
    if (nv && dmin >= near_d && dmin >= oow_scale / 0.002f) res_base = gpu_mesh::prepare(geo, rd.frame_index());
    else ++g_cpu_near;
    if (g_timing) g_prepare_q += qpc() - q0;
    if (res_base != gpu_mesh::kNone) {
      Renderer::ResInstance in{};
      std::memcpy(in.m, cam + 0x44, sizeof(in.m));
      std::memcpy(in.eye, eye, sizeof(in.eye));
      in.fade = rd.object_fade();
      in.near_d = near_d, in.far_d = far_d, in.oow_scale = oow_scale;
      in.fade_on = at<uint8_t>(r, kRFade) ? 1.0f : 0.0f;
      in.fade_start = at<float>(r, kRFadeStart), in.fade_end = at<float>(r, kRFadeEnd),
      in.fade_range = at<float>(r, kRFadeRange);
      in.proj[0] = at<float>(cam, 8), in.proj[1] = at<float>(cam, 0xc), in.proj[2] = at<float>(cam, 0xa4),
      in.proj[3] = at<float>(cam, 0xa8);
      res_inst = rd.res_instance(in);
      if (res_inst == ~0u) res_base = gpu_mesh::kNone;
      else ++g_gpu_meshes_n;
    }
  }

  // Terrain cells (resource flags 0x300, RE_NOTES M9) are a heightfield: one 2-triangle group per tile,
  // each with its own texture, and no two tiles cover the same pixel, so drawing the groups sorted by
  // their state descriptor gives the same image with consecutive equal states merged into one draw.
  // Other meshes keep their order (coplanar decal groups rely on it).
  const uint8_t* const group0 = group;
  const uint16_t* order = nullptr;
  if (res_base != gpu_mesh::kNone && groups <= 256 && groups > 1) {
    const uint8_t* const* rslot = at<const uint8_t* const*>(geo, 0x30);
    const uint8_t* res = rslot ? *rslot : nullptr;
    if (res && (at<uint32_t>(res + at<uint32_t>(geo, 0x34), 0) & 0x300) == 0x300) {
      order = gpu_mesh::terrain_order(geo, group0, groups);
      ++g_terrain_meshes;
      g_terrain_groups += groups;
    }
  }
  const bool sorted = order != nullptr;
  V13 v[3]{};  // Like the original's stack slots, fields not rewritten keep the previous triangle's values.
  const uint8_t* prev_group = nullptr;
  for (uint32_t gi = 0; gi < groups; ++gi, group += 0x18) {
    if (sorted) group = group0 + order[gi] * 0x18;
    // Sorted terrain: a group with the same descriptor as the one just set leaves the rasterizer
    // state as it is, so the engine's state call (texture lookup + Glide state) is skipped.
    if (sorted && prev_group && std::memcmp(group, prev_group, 8) == 0 &&
        std::memcmp(group + 0xc, prev_group + 0xc, 0xc) == 0) {
      ++g_groups_skipped;
    } else {
      set_group(r, nullptr, group);
    }
    prev_group = group;
    const bool group_alpha = ((at<uint32_t>(group, 4) >> 10) & 1) == 0;
    if (group_alpha) v[0].a = v[1].a = v[2].a = float(at<uint8_t>(group, 0xd));
    const bool has_uv = at<int16_t>(group, 0) != -1;
    const uint32_t count = at<uint16_t>(group, 0xa);
    g_stat_group_tris += count;
    if (res_base != gpu_mesh::kNone && count) {
      V13 probe{};  // Second pass flags were checked for the whole geometry (gpu_mesh::prepare).
      const TriReason group_why = fast_reason(r, probe);
      if (static_caster && group_why == kTriTranslucent) {
        // Alpha-tested cutouts (ARGB_1555 leaf cards, TraceShadows census 2026-11-14) are drawn on the
        // translucent path; they cast through a textured shadow pass that applies the same alpha test.
        if (!at<uint8_t>(r, kRStateApplied)) {
          vfunc<ApplyStateFn>(r, 0xc0)(r, nullptr, 0);
          at<uint8_t>(r, kRStateApplied) = 1;
        }
        if (at<uint32_t>(r, kRFlags) & kFlagTextured) {
          const uint8_t* ti_info = at<uint8_t*>(r, kRTexInfo);
          const int key = rd.shadow_cutout_key(float(at<uint32_t>(ti_info, 0x24)), float(at<uint32_t>(ti_info, 0x28)));
          if (key >= 0) gpu_mesh::note_cutout(geo, at<uint16_t>(group, 8), count, uint16_t(key), rd.frame_index());
        }
      }
      if (static_caster && group_why == kTriTranslucent && config().trace_shadows) {
        // Census of translucent static groups (leaf cards?): what makes them translucent.
        if (!at<uint8_t>(r, kRStateApplied)) {
          vfunc<ApplyStateFn>(r, 0xc0)(r, nullptr, 0);
          at<uint8_t>(r, kRStateApplied) = 1;
        }
        const bool textured = at<uint32_t>(r, kRFlags) & kFlagTextured;
        const int fmt = textured ? rd.tmu0_format() : 16;
        ++g_tl_fmt[std::min(fmt, 16)];
        g_tl_group_alpha += at<uint8_t>(group, 0xd) < 255;
        g_tl_vertex_alpha += (at<uint32_t>(group, 4) >> 10) & 1;
        g_tl_alpha_test += rd.shadow_state(textured) == 1;
        g_tl_tris += count;
      }
      if (group_why == kTriFast) {
        if (!at<uint8_t>(r, kRStateApplied)) {  // 0x5a0840 applies the Glide state lazily.
          vfunc<ApplyStateFn>(r, 0xc0)(r, nullptr, 0);
          at<uint8_t>(r, kRStateApplied) = 1;
        }
        const uint8_t* ti_info = at<uint8_t*>(r, kRTexInfo);
        const bool textured = at<uint32_t>(r, kRFlags) & kFlagTextured;
        const int64_t q0 = g_timing ? qpc() : 0;
        if (static_caster) {
          const int why = rd.shadow_state(textured);
          ++g_cast_state[why];
          if (why == 0) {
            gpu_mesh::note_caster(geo, at<uint16_t>(group, 8), count, rd.frame_index());
          } else if (why == 1 && textured) {
            const int key = rd.shadow_cutout_key(float(at<uint32_t>(ti_info, 0x24)), float(at<uint32_t>(ti_info, 0x28)));
            if (key >= 0) {
              gpu_mesh::note_cutout(geo, at<uint16_t>(group, 8), count, uint16_t(key), rd.frame_index());
            } else if (config().tree_canopy_shadows) {
              // RGB_565 + alpha test: in practice only tree crowns (RE_NOTES M11 census), solid in the
              // image; cast as a dappled canopy instead of the plate's solid square.
              gpu_mesh::note_cutout(geo, at<uint16_t>(group, 8), count, gpu_mesh::kCanopyKey, rd.frame_index());
            }
            if (key < 0 && config().trace_shadows) {
              // Census of the solid alpha-tested groups (tree crown plates?): texture id, size,
              // orientation, owner type, to tell crowns from other objects.
              PlateStat& ps = g_plates[at<int16_t>(group, 0)];
              ++ps.draws;
              ps.tris = std::max<uint32_t>(ps.tris, count);
              const uint8_t* tri0 = tris + uint32_t(at<uint16_t>(group, 8)) * 0x60;
              float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f}, nz = 0.0f;
              for (uint32_t ti = 0; ti < count; ++ti) {
                const uint8_t* tri = tri0 + ti * 0x60;
                if (const uint8_t* face = at<uint8_t*>(tri, 0x5c)) nz += std::fabs(at<float>(face, 0x64));
                for (int k = 0; k < 3; ++k) {
                  const float* pv = reinterpret_cast<const float*>(verts + at<int32_t>(tri, k * 0x1c) * 0x18);
                  for (int a = 0; a < 3; ++a) lo[a] = std::min(lo[a], pv[a]), hi[a] = std::max(hi[a], pv[a]);
                }
              }
              ps.nz = count ? nz / float(count) : 0.0f;
              for (int a = 0; a < 3; ++a) ps.size[a] = hi[a] - lo[a];
              const auto* obj = static_cast<const uint8_t*>(object_fade::current_object());
              const uint8_t* entry = obj ? at<uint8_t*>(obj, 0x14) : nullptr;
              ps.type = entry ? at<uint16_t>(entry, 10) : -1;
            }
          }
        }
        rd.res_push(res_base + at<uint16_t>(group, 8), count, res_inst,
                    textured ? float(at<uint32_t>(ti_info, 0x24)) : 0.0f, textured ? float(at<uint32_t>(ti_info, 0x28)) : 0.0f);
        if (g_timing) g_push_q += qpc() - q0;
        ++g_gpu_groups;
        g_gpu_tris += count;
        continue;
      }
    }
    const uint8_t* tri = tris + uint32_t(at<uint16_t>(group, 8)) * 0x60;
    for (uint32_t ti = 0; ti < count; ++ti, tri += 0x60) {
      const uint8_t* face = at<uint8_t*>(tri, 0x5c);
      const uint32_t face_flags = at<uint32_t>(face, 0x54);
      if (face_flags & 8) continue;
      if (!(face_flags & 0x400) && !(kPlaneDist(face + 0x5c, nullptr, eye) > 0.0f)) {
        ++g_stat_backface;
        continue;
      }
      const uint8_t* p[3] = {verts + at<int32_t>(tri, 0x00) * 0x18, verts + at<int32_t>(tri, 0x1c) * 0x18,
                             verts + at<int32_t>(tri, 0x38) * 0x18};
      for (int k = 0; k < 3; ++k) {
        const uint8_t* c = tri + k * 0x1c;  // Per-vertex block: RGB +4, A +7, second RGB +8, UV in face.
        std::memcpy(&v[k].x, p[k] + 0xc, 12);
        v[k].r = float(c[4]), v[k].g = float(c[5]), v[k].b = float(c[6]);
        if (!group_alpha) v[k].a = float(c[7]);
        if (has_uv) v[k].u = at<float>(face, 0x14 + k * 0x1c), v[k].v = at<float>(face, 0x18 + k * 0x1c);
      }
      const bool second = tri[0xb] != 0;
      if (second) {
        for (int k = 0; k < 3; ++k) {
          const uint8_t* c = tri + k * 0x1c;
          v[k].r2 = float(c[8]), v[k].g2 = float(c[9]), v[k].b2 = float(c[10]);
        }
      }
      v[0].second = v[1].second = v[2].second = second ? 1u : 0u;

      Renderer::FastVertex f[3];
      TriReason why = !fast_planes ? kTriPlanes : fast_reason(r, v[0]);
      if (why == kTriFast && !rd.fast_path_ok()) why = kTriDepthMode;
      if (why == kTriFast && !(v[0].d >= near_d && v[1].d >= near_d && v[2].d >= near_d)) why = kTriNear;
      // 0x588290 rejects a triangle with no vertex within the far plane.
      if (why == kTriFast && v[0].d > far_d && v[1].d > far_d && v[2].d > far_d) why = kTriFar;
      ++g_tri_reason[why];
      if (why == kTriFar) continue;
      if (why == kTriFast) {
        const uint8_t* ti_info = at<uint8_t*>(r, kRTexInfo);
        const bool textured = at<uint32_t>(r, kRFlags) & kFlagTextured;
        const float s_scale = float(at<uint32_t>(ti_info, 0x24)), t_scale = float(at<uint32_t>(ti_info, 0x28));
        for (int k = 0; k < 3; ++k) {
          const float d = v[k].d;
          const float oow = oow_scale / d;
          f[k].x = snap(v[k].x);
          f[k].y = snap(v[k].y);
          f[k].oow = oow;
          f[k].ndc_z = (d - near_d) / (far_d - near_d) * (far_d / d);
          f[k].r = v[k].r, f[k].g = v[k].g, f[k].b = v[k].b, f[k].a = fade_alpha(r, 255.0f, d, k);
          f[k].sow = textured ? s_scale * v[k].u * oow : 0.0f;
          f[k].tow = textured ? t_scale * v[k].v * oow : 0.0f;
        }
        if (verify) {
          ++g_verify.fast_would;
          const size_t before = g_verify.captured.size();
          const uint32_t code = outcodes(r, nullptr, &v[0], &v[1], &v[2], clip_flags) & 0xff;
          if (g_verify.captured.size() == before + 3) {
            verify_compare(f, &g_verify.captured[before], textured);
          } else {
            ++g_verify.clipped;
          }
          g_verify.captured.clear();
          if (code) {
            for (int k = 0; k < 3; ++k) {
              if (cam_space) std::memcpy(&v[k].x, p[k], 12);
              else kTransform(cam + 0x44, nullptr, reinterpret_cast<const float*>(p[k]), &v[k].x);
            }
            clip(r, nullptr, &v[0], &v[1], &v[2], code);
          }
          continue;
        }
        if (!at<uint8_t>(r, kRStateApplied)) {  // 0x5a0840 applies the Glide state lazily.
          vfunc<ApplyStateFn>(r, 0xc0)(r, nullptr, 0);
          at<uint8_t>(r, kRStateApplied) = 1;
        }
        if (rd.push_fast_tri(f[0], f[1], f[2])) {
          g_stat_verts += 3;
          ++g_stat_tris;
          if (frame_trace::enabled()) frame_trace::count_fast_tri();
          continue;
        }
        --g_tri_reason[kTriFast];
        ++g_tri_reason[kTriUi];
      }
      const uint32_t code = outcodes(r, nullptr, &v[0], &v[1], &v[2], clip_flags) & 0xff;
      if (!code) continue;
      for (int k = 0; k < 3; ++k) {
        if (cam_space) std::memcpy(&v[k].x, p[k], 12);
        else kTransform(cam + 0x44, nullptr, reinterpret_cast<const float*>(p[k]), &v[k].x);
      }
      clip(r, nullptr, &v[0], &v[1], &v[2], code);
    }
  }
}

// Actors are the objects whose entry type (obj +0x14 -> +10) is an NPC number (< 0x200, Avatar 0);
// their blob shadow is its own object of type 4981 with flag 0x20 at +0x170 (RE_NOTES "Actors and
// blob shadows"). Only actors within ShadowDistance of the camera cast.
enum ObjectClass { kOther, kActor, kBlob, kStatic };
ObjectClass classify(const uint8_t* cam, const uint8_t* mesh) {
  const auto* obj = static_cast<const uint8_t*>(object_fade::current_object());
  const uint8_t* geo = at<uint8_t*>(mesh, 0xa8);
  if (!obj || !geo || (at<uint32_t>(mesh, 0xc4) & 4)) return kOther;
  const uint8_t* entry = at<uint8_t*>(obj, 0x14);
  if (!entry) return kStatic;  // Terrain cells have no entry.
  const uint16_t type = at<uint16_t>(entry, 10);
  if (type == 4981 && (at<uint32_t>(obj, 0x170) & 0x20)) return kBlob;
  if (type >= 0x200) return kStatic;
  if (config().actor_shadows <= 0.0f) return kOther;
  const float dx = at<float>(obj, 0x1bc) - at<float>(cam, 0xc4), dy = at<float>(obj, 0x1c0) - at<float>(cam, 0xc8),
              dz = at<float>(obj, 0x1c4) - at<float>(cam, 0xcc);
  const float r = config().shadow_distance;
  return dx * dx + dy * dy + dz * dz < r * r ? kActor : kOther;
}

void __fastcall hk_mesh(uint8_t* cam, void* edx, uint8_t* mesh) {
  const bool trace = frame_trace::enabled();
  if (trace) {
    int tris = 0;
    if (const uint8_t* geo = at<uint8_t*>(mesh, 0xa8)) {
      const uint32_t groups = at<uint32_t>(geo, 0x18);
      const uint8_t* g = at<uint8_t*>(geo, 0x2c);
      for (uint32_t i = 0; g && i < groups; ++i) tris += at<uint16_t>(g, i * 0x18 + 0xa);
    }
    frame_trace::mesh_begin(tris);
  }
  const bool probe = world_probe::enabled() && at<uint8_t*>(mesh, 0xa8);
  if (probe) world_probe::mesh_begin(mesh);
  const Config& cfg = config();
  const uint8_t* r = at<uint8_t*>(cam, 0x4);
  MeshReason why = kMeshOk;
  if (!r || !at<uint8_t*>(mesh, 0xa8) || at<uint32_t>(r, 0) != kGlideRasterizerVtbl) why = kMeshVtbl;
  else if (at<int32_t>(r, kRMode) != 0) why = kMeshMode;
  else if (at<uint8_t>(r, kRSkipAll)) why = kMeshSkip;
  ++g_mesh_reason[why];
  poll_toggle_key();
  if (cfg.trace_set_group && glide::renderer().dump_active()) {
    const uint8_t* obj = static_cast<const uint8_t*>(object_fade::current_object());
    const uint8_t* geo = at<uint8_t*>(mesh, 0xa8);
    const uint8_t* entry = obj ? at<uint8_t*>(obj, 0x14) : nullptr;
    char texs[64] = "-";
    if (geo) {
      int len = 0;
      const uint32_t ng = std::min<uint32_t>(at<uint32_t>(geo, 0x18), 4);
      for (uint32_t i = 0; i < ng; ++i)
        len += std::snprintf(texs + len, sizeof(texs) - len, i ? ",%d" : "%d", at<int16_t>(at<uint8_t*>(geo, 0x2c), i * 0x18));
    }
    // Engine u/v range over the mesh's faces (sky tile seams: whether tiles span exactly one wrap).
    float uv[4] = {1e30f, 1e30f, -1e30f, -1e30f};
    if (geo && at<const uint8_t*>(geo, 0x1c)) {
      const uint8_t* tris = at<const uint8_t*>(geo, 0x1c);
      for (uint32_t t = 0; t < at<uint32_t>(geo, 8); ++t) {
        const uint8_t* face = at<const uint8_t*>(tris + t * 0x60, 0x5c);
        if (!face) continue;
        for (int k = 0; k < 3; ++k) {
          const float u = at<float>(face, 0x14 + k * 0x1c), v = at<float>(face, 0x18 + k * 0x1c);
          uv[0] = std::min(uv[0], u), uv[1] = std::min(uv[1], v), uv[2] = std::max(uv[2], u), uv[3] = std::max(uv[3], v);
        }
      }
    }
    glide::renderer().dump_note(
        "mesh %p obj %p ret=%06x vt=%06x type=%d of=%08x pos=%.0f,%.0f,%.0f r=%.0f root=%d mf=%08x nv=%u ng=%u tex=%s "
        "uv=%.4g..%.4g,%.4g..%.4g", mesh, obj,
        unsigned(uintptr_t(_ReturnAddress())),
        obj ? at<uint32_t>(obj, 0) : 0, entry ? at<uint16_t>(entry, 10) : -1, obj ? at<uint32_t>(obj, 0x170) : 0,
        obj ? at<float>(obj, 0x1bc) : 0.f, obj ? at<float>(obj, 0x1c0) : 0.f, obj ? at<float>(obj, 0x1c4) : 0.f,
        obj ? at<float>(obj, 0xdc) : 0.f, obj && at<uint8_t*>(obj, 0x174) == mesh, at<uint32_t>(mesh, 0xc4),
        geo ? at<uint32_t>(geo, 0x10) : 0, geo ? at<uint32_t>(geo, 0x18) : 0, texs, uv[0], uv[2], uv[1], uv[3]);
  }
  const ObjectClass oc = classify(cam, mesh);
  if (cfg.trace_shadows && cfg.use_d3d11 && at<uint8_t*>(mesh, 0xa8)) {
    Renderer& rd = glide::renderer();
    const uint8_t* geo = at<uint8_t*>(mesh, 0xa8);
    const auto* obj = static_cast<const uint8_t*>(object_fade::current_object());
    const uint8_t* const* rslot = at<const uint8_t* const*>(geo, 0x30);
    const uint8_t* res = rslot ? *rslot : nullptr;
    const bool terrain = res && (at<uint32_t>(res + at<uint32_t>(geo, 0x34), 0) & 0x300) == 0x300;
    const uint8_t* entry = obj ? at<uint8_t*>(obj, 0x14) : nullptr;
    const int type = entry ? at<uint16_t>(entry, 10) : -1;
    const CensusClass k = terrain ? kCTerrain : !obj ? kCOutside : type == 4981 ? kCBlob : type >= 0 && type < 0x200 ? kCActor : kCScenery;
    Census& c = g_census[k];
    const uint32_t nt = at<uint32_t>(geo, 8);
    ++c.meshes;
    c.tris += nt;
    if (at<uint32_t>(mesh, 0xc4) & 4) {
      ++c.cam_space;
    } else if (const float* v = rd.view_matrix()) {
      float e = 0.0f;
      for (int i = 0; i < 12; ++i) e = std::max(e, std::fabs(at<float>(cam, 0x44 + i * 4) - v[i]) / (i % 4 == 3 ? 1000.0f : 1.0f));
      ++(e < 1e-4f ? c.world : c.other_matrix);
    } else {
      ++c.no_view;
    }
    if (!(at<uint32_t>(mesh, 0xc4) & 4) && gpu_mesh::prepare(geo, rd.frame_index()) != gpu_mesh::kNone) {
      ++c.resident;
      c.resident_tris += nt;
    }
  }
  if (oc == kActor && cfg.use_d3d11) {
    // Shadow caster: its triangles in the resident pool (uploaded here even when the draw below takes
    // the CPU path) with the object -> camera matrix of this draw, as vs_res uses it.
    Renderer& rd = glide::renderer();
    const uint8_t* geo = at<uint8_t*>(mesh, 0xa8);
    const uint32_t base = gpu_mesh::prepare(geo, rd.frame_index());
    if (base != gpu_mesh::kNone) {
      rd.shadow_caster(base, at<uint32_t>(geo, 8), &at<float>(cam, 0x44));
      ++g_casters;
    }
  }
  const bool eligible = (g_fast_on || cfg.verify_mesh_path) && cfg.use_d3d11 && why == kMeshOk;
  const bool actor_mark = oc == kActor && cfg.use_d3d11 && cfg.actor_self_shadow > 0.0f;
  if (actor_mark) glide::renderer().set_actor(true);
  // Terrain cells: objects without an entry (classify).
  const auto* cur = static_cast<const uint8_t*>(object_fade::current_object());
  // Always marked: the terrain shadow pass gives terrain pixels heightmap normals; the terrain facing
  // shade past the shadow range stays behind SunFacingFar (p_sky2.w).
  const bool terrain = oc == kStatic && cur && !at<const uint8_t*>(cur, 0x14) && cfg.use_d3d11;
  if (terrain) glide::renderer().set_terrain(true);
  // Objects in an interior portal space (object +0x1c != -1, RE_NOTES "Portals").
  const bool in_space = oc == kStatic && cur && at<int32_t>(cur, 0x1c) != -1 && cfg.use_d3d11;
  if (in_space) glide::renderer().set_interior_obj(true);
  if (oc == kBlob && glide::renderer().shadows_on()) {
    ++g_blobs_hidden;
  } else if (!eligible) {
    orig_mesh(cam, edx, mesh);
  } else if (cfg.verify_mesh_path) {
    Renderer& rd = glide::renderer();
    rd.capture_triangles(&g_verify.captured);
    draw_mesh(cam, mesh, true, false);
    rd.capture_triangles(nullptr);
    g_verify.captured.clear();
  } else {
    draw_mesh(cam, mesh, false, oc == kStatic && cfg.scene_shadows && cfg.actor_shadows > 0.0f);
  }
  if (actor_mark) glide::renderer().set_actor(false);
  if (terrain) glide::renderer().set_terrain(false);
  if (in_space) glide::renderer().set_interior_obj(false);
  if (probe) world_probe::mesh_end();
  stats_log();
  if (trace) frame_trace::mesh_end();
}

}  // namespace

// Frame-dump diagnostic: the rasterizer's set_group (vtable +0x2c, 0x59f980) is called by every
// drawer with its group, so its return address names the engine code behind batches whose stack walk
// ends in the translucent-list flush (e.g. the actors' blob shadows, one untextured batch at alpha 191).
using SetGroupOrig = void(__fastcall*)(void*, void*, const void*);
const auto kSetGroup = reinterpret_cast<SetGroupOrig>(0x59f980);
struct GroupCaller {
  uint32_t ret, word4;
  int16_t tex;
  uint8_t alpha;
  uint32_t count;
};
std::vector<GroupCaller> g_group_callers;

void __fastcall hk_set_group(void* r, void* edx, const void* group) {
  Renderer& rd = glide::renderer();
  if (rd.dump_active()) {
    const auto ret = uint32_t(uintptr_t(_ReturnAddress()));
    const int16_t tex = at<int16_t>(group, 0);
    const uint32_t w4 = at<uint32_t>(group, 4);
    const uint8_t alpha = at<uint8_t>(group, 0xd);
    auto it = std::find_if(g_group_callers.begin(), g_group_callers.end(), [&](const GroupCaller& c) {
      return c.ret == ret && c.tex == tex && c.word4 == w4 && c.alpha == alpha;
    });
    if (it == g_group_callers.end()) g_group_callers.push_back({ret, w4, tex, alpha, 1});
    else ++it->count;
  } else if (!g_group_callers.empty()) {
    for (const GroupCaller& c : g_group_callers)
      U9R_LOG("set_group caller %06x tex=%d word4=%08x alpha=%u calls=%u", c.ret, c.tex, c.word4, c.alpha, c.count);
    g_group_callers.clear();
  }
  kSetGroup(r, edx, group);
}

// The target cursor (0x435ef0: colors object [this +0x18] by target state, then draws its mesh tree
// with the single 0x560df0 call at 0x436067, right after the sky and before DrawObjects) is a world
// mesh in the depth buffer, so AO, GI, shadows and reflections treated it as geometry. It keeps its
// depth write (later terrain must not cover it) but carries the NO_FX mark that the post passes skip.
void __fastcall cursor_draw(void* cam, void* edx, void* mesh) {
  glide::renderer().set_no_fx(true);
  reinterpret_cast<void(__fastcall*)(void*, void*, void*)>(0x560df0)(cam, edx, mesh);
  glide::renderer().set_no_fx(false);
}

void install() {
  const Config& cfg = config();
  if (cfg.use_d3d11) {
    static const uint8_t k_call[] = {0xe8, 0x84, 0xad, 0x12, 0x00};
    uint8_t call[5] = {0xe8};
    const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&cursor_draw) - (0x436067 + 5));
    std::memcpy(call + 1, &rel, 4);
    hook::patch(0x436067, k_call, call, "target cursor draw (0x436067, no screen effects)");
  }
  if (cfg.trace_set_group && *reinterpret_cast<const uint32_t*>(uintptr_t(kGlideRasterizerVtbl + 0x2c)) != 0x59f980) {
    U9R_LOG("mesh path: TraceSetGroup skipped (unexpected rasterizer vtable)");
  } else if (cfg.trace_set_group) {
    const uint32_t wrapper = uint32_t(reinterpret_cast<uintptr_t>(&hk_set_group));
    hook::write(kGlideRasterizerVtbl + 0x2c, &wrapper, 4);
    U9R_LOG("mesh path: set_group callers logged in frame dumps");
  }
  if (!cfg.mesh_fast_path && !cfg.verify_mesh_path && !cfg.trace_frames && !cfg.mesh_path_key && !cfg.trace_world_gpu) return;
  g_fast_on = cfg.mesh_fast_path;
  g_gpu_meshes = cfg.gpu_meshes;
  g_timing = cfg.trace_world_gpu;
  glide::renderer().set_res_timing(g_timing);
  static const uint8_t k_mesh[] = {0x81, 0xec, 0xf4, 0x00, 0x00, 0x00};
  hook::install(0x5624e0, k_mesh, &hk_mesh, &orig_mesh, "Camera::DrawMeshSoftware (0x5624e0)");
  U9R_LOG("mesh path: fast=%d verify=%d gpu=%d", cfg.mesh_fast_path, cfg.verify_mesh_path, cfg.gpu_meshes);
}

}  // namespace u9r::mesh_path
