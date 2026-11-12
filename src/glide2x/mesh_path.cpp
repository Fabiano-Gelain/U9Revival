#include "glide2x/mesh_path.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/frame_trace.h"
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

void draw_mesh(uint8_t* cam, uint8_t* mesh, bool verify) {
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

  const float near_d = at<float>(r, kRNear);
  const float far_d = (clip_flags & 0x20) ? at<float>(r, kRFar) : at<float>(r, kRMiddle);
  const float oow_scale = at<float>(r, kROowScale);
  const bool fast_planes = far_d > near_d && near_d > 0.0f;

  const auto set_group = vfunc<SetGroupFn>(r, 0x2c);
  const auto outcodes = vfunc<OutcodeFn>(r, 0x54);
  const auto clip = vfunc<ClipFn>(r, 0x5c);

  V13 v[3]{};  // Like the original's stack slots, fields not rewritten keep the previous triangle's values.
  for (uint32_t gi = 0; gi < groups; ++gi, group += 0x18) {
    set_group(r, nullptr, group);
    const bool group_alpha = ((at<uint32_t>(group, 4) >> 10) & 1) == 0;
    if (group_alpha) v[0].a = v[1].a = v[2].a = float(at<uint8_t>(group, 0xd));
    const bool has_uv = at<int16_t>(group, 0) != -1;
    const uint32_t count = at<uint16_t>(group, 0xa);
    g_stat_group_tris += count;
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
  const bool eligible = (g_fast_on || cfg.verify_mesh_path) && cfg.use_d3d11 && why == kMeshOk;
  if (!eligible) {
    orig_mesh(cam, edx, mesh);
  } else if (cfg.verify_mesh_path) {
    Renderer& rd = glide::renderer();
    rd.capture_triangles(&g_verify.captured);
    draw_mesh(cam, mesh, true);
    rd.capture_triangles(nullptr);
    g_verify.captured.clear();
  } else {
    draw_mesh(cam, mesh, false);
  }
  if (probe) world_probe::mesh_end();
  stats_log();
  if (trace) frame_trace::mesh_end();
}

}  // namespace

void install() {
  const Config& cfg = config();
  if (!cfg.mesh_fast_path && !cfg.verify_mesh_path && !cfg.trace_frames && !cfg.mesh_path_key && !cfg.trace_world_gpu) return;
  g_fast_on = cfg.mesh_fast_path;
  static const uint8_t k_mesh[] = {0x81, 0xec, 0xf4, 0x00, 0x00, 0x00};
  hook::install(0x5624e0, k_mesh, &hk_mesh, &orig_mesh, "Camera::DrawMeshSoftware (0x5624e0)");
  U9R_LOG("mesh path: fast=%d verify=%d", cfg.mesh_fast_path, cfg.verify_mesh_path);
}

}  // namespace u9r::mesh_path
