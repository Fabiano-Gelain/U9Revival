#include "glide2x/gpu_water.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/renderer.h"
#include "glide2x/world_probe.h"

// Water pass 0x560680 and its data: docs/RE_NOTES.md (GPU world renderer, M9). A cell goes to the GPU
// only where the engine would draw every one of its triangles straight through the rasterizer (+0x80,
// like the mesh fast path): opaque state, all of it in front of the near plane, and far enough that
// the per-triangle alpha is 255. Everything else calls the original.
extern "C" IMAGE_DOS_HEADER __ImageBase;  // this DLL

namespace u9r::gpu_water {
namespace {

using glide::Renderer;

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

constexpr uint32_t kDrawObjectsSlot = 0x74ef3c;
constexpr uint32_t kGlideRasterizerVtbl = 0x74fd10;
constexpr uintptr_t kRFade = 0x29, kRFadeEnd = 0x2c, kRFadeStart = 0x30, kRFadeRange = 0x34, kRMode = 0x40,
                    kRFar = 0x50, kRNear = 0x58, kROowScale = 0x49cc8, kRTexInfo = 0x49cd4, kRFlags = 0x49cdc,
                    kRStateApplied = 0x49ce4, kRSkipAll = 0x450564;
constexpr uint32_t kFlagTextured = 0x20, kFlagTranslucent = 0xe;
constexpr int kSlots = 2048;
// Per-triangle alpha 0x80 + 0.1 * distance reaches 255 at 1270 units (0x5608e4); margin for the
// float math and for triangles whose first vertex is not the cell's nearest point.
constexpr float kOpaqueDistance = 1300.0f;
// Mode 0x16: base alpha 0xc0 reaches 255 at 630 units.
constexpr float kOpaqueDistance16 = 700.0f;

uint8_t* camera_controller() { return *reinterpret_cast<uint8_t**>(0x850228); }
// thiscall(this = [[0x850228]+0xcc], x, y): water height (cell record +0x20) and amplitude (+0x120).
using HeightFn = float(__fastcall*)(void* self, void*, float x, float y);
const auto kWaterHeight = reinterpret_cast<HeightFn>(0x4e1120);
const auto kWaterAmplitude = reinterpret_cast<HeightFn>(0x4e1210);
using SetGroupFn = void(__fastcall*)(void* r, void*, const void* group);
using ApplyStateFn = void(__fastcall*)(void* r, void*, int);
using WaterFn = void(__fastcall*)(void* cam, void*, uint8_t* obj);
using DrawObjectsFn = uint64_t(__fastcall*)(void*, void*);

template <class F>
F vfunc(void* obj, uintptr_t slot) {
  return reinterpret_cast<F>(at<void*>(at<void*>(obj, 0), slot));
}

struct Slot {
  const uint8_t* geo = nullptr;
  const uint8_t* verts = nullptr;
  const uint8_t* tris = nullptr;
  uint32_t nv = 0, nt = 0;
  float v0[3]{}, h0 = 0;
  float ox = 0, oy = 0;
  float lo[3]{}, hi[3]{};  // World bounds of terrain and water (water at any wave value).
  uint32_t last = 0;
};

WaterFn orig_water;
DrawObjectsFn g_prev_draw_objects;
bool g_on = false;
std::vector<Slot> g_slots;
std::unordered_map<const uint8_t*, int> g_slot_of;
std::vector<Renderer::WaterCell> g_lit, g_bright, g_tex;  // Modes 0x31, 0x2b and 0x16.
int g_last_counts[3] = {};  // Cells per mode drawn in the last frame (screenshot log).
// Mode 0x16 per-triangle group of each g_tex cell: texture id << 8 | frame (0x560d4b..0x560d67).
std::vector<std::vector<uint32_t>> g_tex_keys;
size_t g_tex_used = 0;
float g_wave[4096];
float g_wave_max = 0;
uint64_t g_wave_hash = 0;
uint32_t g_call = 0;  // DrawObjects calls, for slot recency.
// Opaque check of the water state for this DrawObjects call: -1 unknown, 0 translucent, 1 opaque.
int g_opaque_lit = -1, g_opaque_bright = -1;
uint64_t g_stat_gpu = 0, g_stat_engine = 0, g_stat_uploads = 0, g_stat_lost = 0;
uint64_t g_why[8] = {};
// Engine-path water time per reason (QPC ticks) in the 5 s window, and the worst frame's total.
int64_t g_why_q[8] = {}, g_frame_engine_q = 0, g_max_frame_engine_q = 0;
// Portal test 0x53c7c0 thiscall(spaces, obj): objects in an interior space (obj +0x1c != -1) that
// pass it, and all tested, per 5 s; worst frame's interior count.
using PortalFn = int(__fastcall*)(void* spaces, void*, const uint8_t* obj);
PortalFn orig_portal;
uint64_t g_portal_tested = 0, g_portal_interior = 0, g_portal_interior_drawn = 0;
uint32_t g_frame_interior = 0, g_max_frame_interior = 0;
int __fastcall hk_portal(void* spaces, void* edx, const uint8_t* obj) {
  const int r = orig_portal(spaces, edx, obj);
  ++g_portal_tested;
  if (at<int32_t>(obj, 0x1c) != -1) {
    ++g_portal_interior;
    if (r) ++g_portal_interior_drawn, ++g_frame_interior;
  }
  return r;
}
DWORD g_last_log = 0;

void poll_toggle_key() {
  static DWORD last_tick = 0;
  static bool was_down = false;
  const int key = config().gpu_water_key;
  const DWORD t = GetTickCount();
  if (!key || t == last_tick) return;
  last_tick = t;
  const bool down = (GetAsyncKeyState(key) & 0x8000) != 0;
  if (down && !was_down) {
    g_on = !g_on;
    U9R_LOG("gpu water: %s (hotkey)", g_on ? "on" : "off");
  }
  was_down = down;
}

// The group 0x560680 builds on its stack at [ebp-0x3c] (0x5607be..0x5607e3, frame byte 0x560889).
void make_group(uint8_t g[0x18], uint16_t tex, uint8_t base_alpha, uint8_t frame) {
  std::memset(g, 0, 0x18);
  std::memcpy(g, &tex, 2);
  const uint16_t one = 1;
  std::memcpy(g + 0xa, &one, 2);
  g[0xc] = base_alpha;
  g[0xd] = 255;
  g[0x10] = frame;
}

void set_group(uint8_t* r, uint16_t tex, uint8_t base_alpha, uint8_t frame) {
  uint8_t g[0x18];
  make_group(g, tex, base_alpha, frame);
  vfunc<SetGroupFn>(r, 0x2c)(r, nullptr, g);
}

// What 0x588290 checks before handing a triangle to +0x80 with alpha 255 (second pass flag is 0 here).
bool state_opaque(const uint8_t* r) { return (at<uint32_t>(r, kRFlags) & kFlagTranslucent) == 0; }

bool check_opaque(uint8_t* r, bool bright) {
  if (bright) {
    set_group(r, 0x2b, 0xff, 0);
    return state_opaque(r);
  }
  for (int f = 0; f < 16; ++f) {
    set_group(r, 0x31, 0x80, uint8_t(f));
    if (!state_opaque(r)) return false;
  }
  return true;
}

bool refresh_wave() {
  const float* wave = reinterpret_cast<const float*>(0x91afe0);
  uint64_t h = 0xcbf29ce484222325ull;
  for (int i = 0; i < 4096; ++i) {
    uint32_t w;
    std::memcpy(&w, wave + i, 4);
    h = (h ^ w) * 0x100000001b3ull;
  }
  if (h == g_wave_hash) return false;
  g_wave_hash = h;
  std::memcpy(g_wave, wave, sizeof(g_wave));
  g_wave_max = 0;
  for (float w : g_wave) g_wave_max = std::max(g_wave_max, std::fabs(w));
  return true;
}

bool slot_valid(const Slot& s, const uint8_t* geo, void* self) {
  const uint8_t* verts = at<const uint8_t*>(geo, 0x24);
  if (s.geo != geo || s.verts != verts || s.tris != at<const uint8_t*>(geo, 0x1c) || s.nv != at<uint32_t>(geo, 0x10) ||
      s.nt != at<uint32_t>(geo, 8))
    return false;
  float v0[3];
  std::memcpy(v0, verts, 12);
  if (std::memcmp(v0, s.v0, 12) != 0) return false;
  return kWaterHeight(self, nullptr, v0[0], v0[1]) == s.h0;  // Cell record replaced or water level changed.
}

int find_free_slot() {
  int best = 0;
  for (int i = 0; i < kSlots; ++i) {
    if (!g_slots[i].geo) return i;
    if (g_slots[i].last < g_slots[best].last) best = i;
  }
  if (g_slots[best].last == g_call) return -1;  // Every slot is in use by this frame's cells.
  g_slot_of.erase(g_slots[best].geo);
  g_slots[best].geo = nullptr;
  return best;
}

bool upload(Slot& s, int slot, const uint8_t* geo, void* self) {
  const uint32_t nv = at<uint32_t>(geo, 0x10), nt = at<uint32_t>(geo, 8);
  const uint8_t* verts = at<const uint8_t*>(geo, 0x24);
  const uint8_t* tris = at<const uint8_t*>(geo, 0x1c);
  Renderer::WaterVertex wv[Renderer::kWaterSlotVerts];
  Renderer::WaterTri wt[Renderer::kWaterSlotTris];
  float v0[3];
  std::memcpy(v0, verts, 12);
  s.ox = std::floor(v0[0] / 1024.0f) * 1024.0f;
  s.oy = std::floor(v0[1] / 1024.0f) * 1024.0f;
  for (int k = 0; k < 3; ++k) s.lo[k] = 1e30f, s.hi[k] = -1e30f;
  for (uint32_t i = 0; i < nv; ++i) {
    float p[3];
    std::memcpy(p, verts + i * 0x18, 12);
    const float h = kWaterHeight(self, nullptr, p[0], p[1]);
    const float a = kWaterAmplitude(self, nullptr, p[0], p[1]);
    // 0x5609b7..0x5609c3: trunc, then signed division by 128 toward zero.
    wv[i] = {p[0] - s.ox, p[1] - s.oy, p[2], h, a, int32_t(p[0]) / 128, int32_t(p[1]) / 128, 0.0f};
    if (i == 0) s.h0 = h;
    const float zw_lo = h - std::fabs(a) * g_wave_max, zw_hi = h + std::fabs(a) * g_wave_max;
    s.lo[0] = std::min(s.lo[0], p[0]), s.hi[0] = std::max(s.hi[0], p[0]);
    s.lo[1] = std::min(s.lo[1], p[1]), s.hi[1] = std::max(s.hi[1], p[1]);
    s.lo[2] = std::min({s.lo[2], p[2], zw_lo}), s.hi[2] = std::max({s.hi[2], p[2], zw_hi});
  }
  for (uint32_t t = 0; t < nt; ++t) {
    const uint8_t* tri = tris + t * 0x60;
    const uint8_t* face = at<const uint8_t*>(tri, 0x5c);
    uint32_t idx = 0;
    for (int k = 0; k < 3; ++k) {
      const int32_t vi = at<int32_t>(tri, k * 0x1c);
      if (vi < 0 || uint32_t(vi) >= nv || !face) return false;
      idx |= uint32_t(vi) << (8 * k);
      wt[t].u[k] = at<float>(face, 0x14 + k * 0x1c);
      wt[t].v[k] = at<float>(face, 0x18 + k * 0x1c);
    }
    wt[t].idx = idx;
    wt[t].pad = 0;
  }
  glide::renderer().water_upload(slot, wv, int(nv), wt, int(nt));
  s.geo = geo, s.verts = verts, s.tris = tris, s.nv = nv, s.nt = nt;
  std::memcpy(s.v0, v0, 12);
  ++g_stat_uploads;
  return true;
}

enum Why { kGpu, kOff, kRasterizer, kMode, kOverride, kNotWater, kNear, kSlot };

Why try_queue(uint8_t* cam, const uint8_t* obj) {
  if (!g_on) return kOff;
  uint8_t* r = at<uint8_t*>(cam, 4);
  Renderer& rd = glide::renderer();
  if (!r || at<uint32_t>(r, 0) != kGlideRasterizerVtbl || at<int32_t>(r, kRMode) != 0 || at<uint8_t>(r, kRSkipAll) ||
      !rd.fast_path_ok() || !rd.water_ready(kSlots))
    return kRasterizer;
  const uint32_t mode = (at<uint32_t>(obj, 0x170) >> 7) & 3;
  const bool tex16 = mode == 1;  // 0x16: per-face texture and frame, alpha 0xc0, ambient color.
  const bool bright = mode == 2;
  // SwampLayer: every swamp cell on the GPU, opaque at any distance. The engine path near the camera
  // (per-triangle alpha 0xc0 + 0.1 x distance) met the opaque GPU cells in a sawtooth line that our AO and
  // shadows on the terrain seen through it made stand out (user s660-s666, 2026-11-17). A depth fade to
  // show wading legs revealed the lower parts of grass and stakes standing in the mud; dropped.
  const bool soft16 = tex16 && config().swamp_layer;
  if (!tex16) {
    int& opaque = bright ? g_opaque_bright : g_opaque_lit;
    if (opaque < 0) opaque = check_opaque(r, bright) ? 1 : 0;
    if (!opaque) return kMode;
  }
  uint8_t* self = at<uint8_t*>(camera_controller(), 0xcc);
  if (!self || at<uint32_t>(self, 0xec) != 0) return kOverride;
  const uint8_t* mesh = at<const uint8_t*>(obj, 0x174);
  const uint8_t* geo = mesh ? at<const uint8_t*>(mesh, 0xa8) : nullptr;
  if (!geo) return kNotWater;
  const uint8_t* const* res_slot = at<const uint8_t* const*>(geo, 0x30);
  const uint8_t* res = res_slot ? *res_slot : nullptr;
  if (!res) return kNotWater;  // Not resident: the original loads it (0x4e3870).
  const uint32_t res_flags = at<uint32_t>(res + at<uint32_t>(geo, 0x34), 0);
  if ((res_flags & 0x300) != 0x300) return kNotWater;
  if (at<uint32_t>(geo, 0x10) > uint32_t(Renderer::kWaterSlotVerts) || at<uint32_t>(geo, 8) > uint32_t(Renderer::kWaterSlotTris))
    return kSlot;

  int slot;
  auto it = g_slot_of.find(geo);
  if (it != g_slot_of.end() && slot_valid(g_slots[it->second], geo, self)) {
    slot = it->second;
  } else {
    if (it != g_slot_of.end()) {
      g_slots[it->second].geo = nullptr;
      g_slot_of.erase(it);
    }
    slot = find_free_slot();
    if (slot < 0 || !upload(g_slots[slot], slot, geo, self)) return kSlot;
    g_slot_of[geo] = slot;
  }
  Slot& s = g_slots[slot];

  // +0x4c (0x587e80) transforms with its own camera ([r+0x10]) +0x44, as set for this object.
  const float* m = reinterpret_cast<const float*>(at<uint8_t*>(r, 0x10) + 0x44);
  const float* cpos = reinterpret_cast<const float*>(cam + 0xc4);
  if (!bright && !soft16) {
    const float dx = std::max({s.lo[0] - cpos[0], 0.0f, cpos[0] - s.hi[0]});
    const float dy = std::max({s.lo[1] - cpos[1], 0.0f, cpos[1] - s.hi[1]});
    const float lim = tex16 ? kOpaqueDistance16 : kOpaqueDistance;
    if (dx * dx + dy * dy < lim * lim) return kNear;
  }
  // Camera-space depth of the bounds' corners: all of the cell must be in front of the near plane.
  const float near_d = at<float>(r, kRNear);
  double dmin = 1e300;
  for (int c = 0; c < 8; ++c) {
    const double p[3] = {(c & 1) ? s.hi[0] : s.lo[0], (c & 2) ? s.hi[1] : s.lo[1], (c & 4) ? s.hi[2] : s.lo[2]};
    dmin = std::min(dmin, double(m[4]) * p[0] + double(m[5]) * p[1] + double(m[6]) * p[2] + m[7]);
  }
  // The swamp layer may cross it: vs_water drops each triangle not wholly in front of the near plane.
  if (!soft16 && dmin < double(near_d) + 1.0) return kNear;

  Renderer::WaterCell c{};
  for (int row = 0; row < 3; ++row) {
    const float* mr = m + row * 4;
    c.m[row * 4 + 0] = mr[0], c.m[row * 4 + 1] = mr[1], c.m[row * 4 + 2] = mr[2];
    c.m[row * 4 + 3] = float(double(mr[3]) + double(mr[0]) * s.ox + double(mr[1]) * s.oy);
  }
  c.cam_x = float(double(cpos[0]) - s.ox);
  c.cam_y = float(double(cpos[1]) - s.oy);
  c.slot = uint32_t(slot);
  c.nt = s.nt;
  c.flags = (res_flags & 0x1000) ? 1 : 0;
  c.fade = rd.object_fade();
  if (tex16) {
    if (g_tex_used == g_tex_keys.size()) g_tex_keys.emplace_back();
    std::vector<uint32_t>& keys = g_tex_keys[g_tex_used];
    keys.resize(s.nt);
    const uint8_t* tris = at<const uint8_t*>(geo, 0x1c);
    uint32_t checked[8], nchecked = 0;
    for (uint32_t t = 0; t < s.nt; ++t) {
      const uint8_t* face = at<const uint8_t*>(tris + t * 0x60, 0x5c);
      const uint16_t tex = at<uint16_t>(face, 0x6c);
      const uint8_t frame = tex < 8000 ? at<uint8_t>(face, 0x73) : 0;
      const uint32_t key = (uint32_t(tex) << 8) | frame;
      keys[t] = key;
      // Every state this cell needs must draw straight through (+0x80), as in check_opaque.
      if (std::find(checked, checked + nchecked, key) != checked + nchecked) continue;
      set_group(r, tex, 0xc0, frame);
      if (!state_opaque(r)) return kMode;
      if (nchecked < 8) checked[nchecked++] = key;
    }
    ++g_tex_used;
  }
  s.last = g_call;
  (tex16 ? g_tex : bright ? g_bright : g_lit).push_back(c);
  return kGpu;
}

// Planar reflections mirror the plane of the nearest real water cell (lit / bright modes: mode 0x16
// draws terrain textures and gets no water mark, so SSR never runs on it).
void note_plane(const uint8_t* cam, const uint8_t* obj) {
  if (((at<uint32_t>(obj, 0x170) >> 7) & 3) == 1) return;
  uint8_t* ctl = camera_controller();
  uint8_t* self = ctl ? at<uint8_t*>(ctl, 0xcc) : nullptr;
  const uint8_t* mesh = at<const uint8_t*>(obj, 0x174);
  const uint8_t* geo = mesh ? at<const uint8_t*>(mesh, 0xa8) : nullptr;
  const uint8_t* verts = geo ? at<const uint8_t*>(geo, 0x24) : nullptr;
  if (!self || !verts || !at<uint32_t>(geo, 0x10)) return;
  float v0[3];
  std::memcpy(v0, verts, 12);
  const float* cp = reinterpret_cast<const float*>(cam + 0xc4);
  const float dx = v0[0] - cp[0], dy = v0[1] - cp[1];
  glide::renderer().note_water_plane(kWaterHeight(self, nullptr, v0[0], v0[1]), dx * dx + dy * dy);
}

void __fastcall hk_water(void* cam, void* edx, uint8_t* obj) {
  const int64_t t0 = now();
  if (config().planar_reflections) note_plane(static_cast<const uint8_t*>(cam), obj);
  const Why why = try_queue(static_cast<uint8_t*>(cam), obj);
  ++g_why[why];
  if (why == kGpu) {
    ++g_stat_gpu;
  } else {
    ++g_stat_engine;
    const int64_t e0 = now();
    // Mode 0x16 draws the cell's own per-face terrain textures: tagging them marked grass and sand as
    // water wherever the same textures are used (TracePost 2026-11-13).
    const bool own_tex = ((at<uint32_t>(obj, 0x170) >> 7) & 3) != 1;
    glide::renderer().water_pass(own_tex ? 10 + int(why) : 0);
    orig_water(cam, edx, obj);
    glide::renderer().water_pass(0);
    const int64_t dt = now() - e0;
    g_why_q[why] += dt;
    g_frame_engine_q += dt;
  }
  if (world_probe::enabled()) world_probe::note_water(obj, now() - t0, why == kGpu);
}

void draw_queued(uint8_t* cam) {
  if (g_lit.empty() && g_bright.empty() && g_tex.empty()) return;
  Renderer& rd = glide::renderer();
  uint8_t* r = at<uint8_t*>(cam, 4);
  const uint8_t* pc = at<const uint8_t*>(r, 0x10);  // Projection of +0x4c.
  uint8_t* ctl = camera_controller();
  const uint8_t* self = at<const uint8_t*>(ctl, 0xcc);

  std::vector<Renderer::WaterCell> cells(g_lit);
  cells.insert(cells.end(), g_bright.begin(), g_bright.end());
  cells.insert(cells.end(), g_tex.begin(), g_tex.end());
  rd.water_cells(cells.data(), int(cells.size()));

  Renderer::WaterConstants c{};
  c.proj[0] = at<float>(pc, 8), c.proj[1] = at<float>(pc, 0xc), c.proj[2] = at<float>(pc, 0xa4),
  c.proj[3] = at<float>(pc, 0xa8);
  c.planes[0] = at<float>(r, kRNear), c.planes[1] = at<float>(r, kRFar), c.planes[2] = at<float>(r, kROowScale);
  c.fade[0] = at<uint8_t>(r, kRFade) ? 1.0f : 0.0f, c.fade[1] = at<float>(r, kRFadeStart),
  c.fade[2] = at<float>(r, kRFadeEnd), c.fade[3] = at<float>(r, kRFadeRange);
  c.light[0] = *reinterpret_cast<const float*>(0xae8fe4), c.light[1] = *reinterpret_cast<const float*>(0xae8fe0),
  c.light[2] = *reinterpret_cast<const float*>(0xae8fdc);
  const uint8_t* lighting = reinterpret_cast<const uint8_t*>(0x8515f0);  // 0x4d8140
  const bool unlit = at<int32_t>(lighting, 0x58) != 0;
  c.ambient[0] = unlit ? 1.0f : at<float>(lighting, 0x6c), c.ambient[1] = unlit ? 1.0f : at<float>(lighting, 0x70),
  c.ambient[2] = unlit ? 1.0f : at<float>(lighting, 0x74);
  c.tex[0] = self ? at<float>(self, 0xe4) : 0.0f, c.tex[1] = self ? at<float>(self, 0xe8) : 0.0f;

  auto draw = [&](uint16_t tex, uint8_t base_alpha, uint8_t frame, uint32_t first, int count, const uint32_t* ks,
                  int nk, uint32_t bright) {
    set_group(r, tex, base_alpha, frame);
    if (!state_opaque(r)) {
      g_stat_lost += uint64_t(count);
      return;
    }
    if (!at<uint8_t>(r, kRStateApplied)) {  // 0x5a0840 applies the Glide state lazily.
      vfunc<ApplyStateFn>(r, 0xc0)(r, nullptr, 0);
      r[kRStateApplied] = 1;
    }
    const uint8_t* ti = at<const uint8_t*>(r, kRTexInfo);
    c.planes[3] = (at<uint32_t>(r, kRFlags) & kFlagTextured) ? 1.0f : 0.0f;
    c.tex[2] = float(at<uint32_t>(ti, 0x24)), c.tex[3] = float(at<uint32_t>(ti, 0x28));
    c.info[0] = first, c.info[1] = uint32_t(nk), c.info[2] = bright;
    std::memcpy(c.ks, ks, size_t(nk) * 4);
    rd.water_draw(c, count);
  };
  if (!g_lit.empty()) {
    // Frame per triangle pair k = t >> 1: trunc(float(k * 13) + t) & 0xf (0x560834..0x560889).
    const float t = at<float>(at<const uint8_t*>(ctl, 0xc0), 0x74);
    uint32_t ks[16][64];
    int nk[16] = {};
    for (uint32_t k = 0; k < 64; ++k) {
      const float sum = float(int32_t(k * 13)) + t;
      const uint32_t f = uint32_t(int32_t(sum)) & 0xf;
      ks[f][nk[f]++] = k;
    }
    for (int f = 0; f < 16; ++f)
      if (nk[f]) draw(0x31, 0x80, uint8_t(f), 0, int(g_lit.size()), ks[f], nk[f], 0);
  }
  if (!g_bright.empty()) {
    uint32_t ks[64];
    for (uint32_t k = 0; k < 64; ++k) ks[k] = k;
    draw(0x2b, 0xff, 0, uint32_t(g_lit.size()), int(g_bright.size()), ks, 64, 1);
  }
  // Mode 0x16: one draw per cell and state; ks are single triangles here (bright = 2 in vs_water). Its
  // textures are the terrain's (see hk_water): not marked as water.
  glide::renderer().water_pass(0);
  const uint32_t tex_first = uint32_t(g_lit.size() + g_bright.size());
  for (size_t i = 0; i < g_tex.size(); ++i) {
    const std::vector<uint32_t>& keys = g_tex_keys[i];
    uint32_t order[Renderer::kWaterSlotTris];
    const uint32_t nt = uint32_t(std::min<size_t>(keys.size(), Renderer::kWaterSlotTris));
    for (uint32_t t = 0; t < nt; ++t) order[t] = t;
    std::stable_sort(order, order + nt, [&](uint32_t a, uint32_t b) { return keys[a] < keys[b]; });
    for (uint32_t b = 0; b < nt;) {
      uint32_t e = b;
      uint32_t ks[64];
      int nk = 0;
      while (e < nt && keys[order[e]] == keys[order[b]] && nk < 64) ks[nk++] = order[e++];
      const uint32_t key = keys[order[b]];
      draw(uint16_t(key >> 8), 0xc0, uint8_t(key), tex_first + uint32_t(i), 1, ks, nk, 2);
      b = e;
    }
  }
  g_last_counts[0] = int(g_lit.size()), g_last_counts[1] = int(g_bright.size()), g_last_counts[2] = int(g_tex.size());
  g_lit.clear();
  g_bright.clear();
  g_tex.clear();
  g_tex_used = 0;
}

void stats_log() {
  const DWORD t = GetTickCount();
  if (t - g_last_log < 5000) return;
  g_last_log = t;
  U9R_LOG("gpu water: %s; cells GPU %llu engine %llu (off %llu rasterizer %llu mode %llu override %llu not-water %llu "
          "near %llu slot %llu), uploads %llu, lost %llu",
          g_on ? "on" : "off", g_stat_gpu, g_stat_engine, g_why[kOff], g_why[kRasterizer], g_why[kMode],
          g_why[kOverride], g_why[kNotWater], g_why[kNear], g_why[kSlot], g_stat_uploads, g_stat_lost);
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  const double k = 1000.0 / double(f.QuadPart);
  U9R_LOG("gpu water: engine-path ms in 5 s by reason: off %.1f rasterizer %.1f mode %.1f override %.1f not-water %.1f "
          "near %.1f slot %.1f; worst frame %.1f ms. portal test: %llu objects, %llu in interiors, %llu of them drawn "
          "(worst frame %u)",
          g_why_q[kOff] * k, g_why_q[kRasterizer] * k, g_why_q[kMode] * k, g_why_q[kOverride] * k, g_why_q[kNotWater] * k,
          g_why_q[kNear] * k, g_why_q[kSlot] * k, g_max_frame_engine_q * k, g_portal_tested, g_portal_interior,
          g_portal_interior_drawn, g_max_frame_interior);
  g_stat_gpu = g_stat_engine = g_stat_uploads = g_stat_lost = 0;
  std::memset(g_why, 0, sizeof(g_why));
  std::memset(g_why_q, 0, sizeof(g_why_q));
  g_max_frame_engine_q = 0, g_max_frame_interior = 0;
  g_portal_tested = g_portal_interior = g_portal_interior_drawn = 0;
}

// Water contact (data for surface ripples and bubbles): every actor drawn last frame against the
// water height at its position. Position = object +0x1bc, radius +0xdc (RE_NOTES §10).
struct Contact {
  const uint8_t* obj;
  float last[3];
  DWORD last_t;
};
const void* g_actors[64];
int g_nactors = 0;
Contact g_contacts[64];
int g_ncontacts = 0;
DWORD g_contact_log = 0;

bool contact_read(const uint8_t* obj, float pos[3], float& radius, uint16_t& type) {
  __try {
    std::memcpy(pos, obj + 0x1bc, 12);
    radius = at<float>(obj, 0xdc);
    const uint8_t* entry = at<const uint8_t*>(obj, 0x14);
    type = entry ? at<uint16_t>(entry, 10) : 0xffff;
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

float speed_of(const float a[3], const float b[3], DWORD dt) {
  if (!dt) return 0.0f;
  const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
  return std::sqrt(dx * dx + dy * dy + dz * dz) * 1000.0f / float(dt);
}

void contact_log(uint8_t* hself) {
  const DWORD now_t = GetTickCount();
  // Within 300 units of the surface, every 2 s (the Avatar is type 0).
  if (now_t - g_contact_log < 2000) return;
  g_contact_log = now_t;
  char line[1024];
  int len = 0, near_n = 0;
  for (int i = 0; i < g_nactors; ++i) {
    const auto* obj = static_cast<const uint8_t*>(g_actors[i]);
    float p[3], r;
    uint16_t type;
    if (!contact_read(obj, p, r, type)) continue;
    const float h = kWaterHeight(hself, nullptr, p[0], p[1]);
    Contact* c = nullptr;
    for (int k = 0; k < g_ncontacts; ++k)
      if (g_contacts[k].obj == obj) c = &g_contacts[k];
    float v = 0.0f;
    if (c) v = speed_of(p, c->last, now_t - c->last_t);
    else if (g_ncontacts < 64) c = &g_contacts[g_ncontacts++], c->obj = obj;
    if (c) std::memcpy(c->last, p, 12), c->last_t = now_t;
    if (std::fabs(p[2] - h) >= 300.0f) continue;
    ++near_n;
    if (len < int(sizeof(line)) - 80)
      len += std::snprintf(line + len, sizeof(line) - len, " [type %u z-w %.0f r %.0f v %.0f]", type, p[2] - h, r, v);
  }
  if (near_n) U9R_LOG("water contact actors: %d of %d drawn near the surface:%s", near_n, g_nactors, line);
}

// Interaction sources (WaterRipples, water_sim.cpp): an actor's body crosses the surface while
// -1.6 x radius < z - water < 45 (contact log 2026-11-19: Avatar r 102 wading -14..-34, swimming at
// the surface ~-26, diving below -300, ashore +80; the position is not at the soles). Each one sends its
// displacement now and as last sent, so the sim injects only the change: moving pushes water ahead and
// returns it behind, entering or leaving makes a splash, and a slow bob makes faint rings while still.
struct Track {
  const uint8_t* obj;
  float pos[3];
  float sent[4];  // x, y, radius, weight as last sent to the sim.
  float phase;
  uint32_t seen;
};
Track g_tracks[32];
uint32_t g_ring_frame = 0, g_ring_contacts = 0, g_ring_sent = 0;
DWORD g_ring_log = 0;
double g_ring_prev_t = -1.0;

// Air bubbles (UnderwaterBubbles, shaders.h uw_apply): from the Avatar (type 0) while fully under
// water (z - water < -1.6 x radius; contact log 2026-11-19: diving goes below -300, swimming at the
// surface stays ~-26). The game draws none itself (underwater frame dump 2026-11-19). A breath burst
// every ~3 s and a thin trail while moving; they rise with a wobble and vanish at the surface.
struct Bubble {
  float pos[3], r, rise, phase, age;
};
Bubble g_bubbles[Renderer::kBubbles];
int g_nbubbles = 0;
double g_next_burst = 0.0, g_next_trail = 0.0, g_next_wake = 0.0;
float g_av_prev[3];
bool g_av_prev_ok = false;
int g_burst_left = 0;
uint32_t g_rand = 0x9e3779b9u;

float rnd() {
  g_rand = g_rand * 1664525u + 1013904223u;
  return float(g_rand >> 8) / 16777216.0f;
}

void spawn_bubble(const float at_pos[3], float radius) {
  if (g_nbubbles >= Renderer::kBubbles) return;
  Bubble& b = g_bubbles[g_nbubbles++];
  b.pos[0] = at_pos[0] + (rnd() - 0.5f) * 12.0f;
  b.pos[1] = at_pos[1] + (rnd() - 0.5f) * 12.0f;
  b.pos[2] = at_pos[2] + (rnd() - 0.5f) * 8.0f;
  b.r = radius * (0.6f + 0.8f * rnd());
  b.rise = 45.0f + 12.0f * b.r + 20.0f * rnd();  // Larger bubbles rise faster.
  b.phase = rnd() * 6.2831853f;
  b.age = 0.0f;
}

void update_bubbles(uint8_t* hself, double now_t, float dt) {
  if (config().underwater_bubbles <= 0.0f) {
    g_nbubbles = 0;
    glide::renderer().set_bubbles(nullptr, 0);
    return;
  }
  const uint8_t* avatar = nullptr;
  float ap[3] = {}, ar = 0.0f;
  for (int i = 0; i < g_nactors && !avatar; ++i) {
    const auto* obj = static_cast<const uint8_t*>(g_actors[i]);
    uint16_t type;
    if (contact_read(obj, ap, ar, type) && type == 0) avatar = obj;
  }
  if (avatar) {
    float speed = 0.0f;
    if (g_av_prev_ok && dt > 0.0f) {
      const float dx = ap[0] - g_av_prev[0], dy = ap[1] - g_av_prev[1], dz = ap[2] - g_av_prev[2];
      speed = std::sqrt(dx * dx + dy * dy + dz * dz) / dt;
    }
    std::memcpy(g_av_prev, ap, 12);
    g_av_prev_ok = true;
    const float rel = ap[2] - kWaterHeight(hself, nullptr, ap[0], ap[1]);
    if (rel < -1.6f * ar) {
      const float src[3] = {ap[0], ap[1], ap[2] + 0.9f * ar};  // Upper body (pivot at the feet).
      double to_burst = g_next_burst - now_t;
      if (to_burst > 30.0 || to_burst < -3000.0) g_next_burst = now_t;  // Clock wrap / first dive.
      if (now_t >= g_next_burst && !g_burst_left) g_burst_left = 5 + int(rnd() * 5.0f), g_next_burst = now_t + 2.5 + rnd() * 1.5;
      if (g_next_trail - now_t > 30.0) g_next_trail = now_t;
      if (g_burst_left && now_t >= g_next_trail) {
        spawn_bubble(src, 3.0f);
        --g_burst_left;
        g_next_trail = now_t + 0.05;
      }
      // Swimming (~90 units/s): small bubbles shed from the body.
      if (speed > 30.0f && speed < 400.0f && now_t >= g_next_wake) {
        spawn_bubble(src, 1.5f);
        g_next_wake = now_t + 0.2 + rnd() * 0.2;
      }
      if (g_next_wake - now_t > 30.0) g_next_wake = now_t;
    } else {
      g_burst_left = 0;
    }
  } else {
    g_av_prev_ok = false;
  }
  int n = 0;
  for (int i = 0; i < g_nbubbles; ++i) {
    Bubble b = g_bubbles[i];
    b.age += dt;
    b.pos[2] += b.rise * dt;
    b.pos[0] += std::sin(b.age * 7.0f + b.phase) * 10.0f * dt;
    b.pos[1] += std::cos(b.age * 5.0f + b.phase) * 10.0f * dt;
    const float h = kWaterHeight(hself, nullptr, b.pos[0], b.pos[1]);
    if (b.pos[2] + b.r >= h || b.age > 12.0f) continue;
    g_bubbles[n++] = b;
  }
  g_nbubbles = n;
  float out[Renderer::kBubbles][4];
  for (int i = 0; i < n; ++i)
    out[i][0] = g_bubbles[i].pos[0], out[i][1] = g_bubbles[i].pos[1], out[i][2] = g_bubbles[i].pos[2], out[i][3] = g_bubbles[i].r;
  glide::renderer().set_bubbles(out, n);
}

void update_rings(uint8_t* hself) {
  const double now_t = Renderer::water_clock();
  double dt = g_ring_prev_t < 0.0 ? 0.0 : now_t - g_ring_prev_t;
  if (dt < 0.0) dt += 3600.0;
  g_ring_prev_t = now_t;
  update_bubbles(hself, now_t, float(std::min(dt, 0.1)));
  if (config().water_ripples <= 0.0f) return;
  ++g_ring_frame;
  if (GetTickCount() - g_ring_log >= 2000) {
    g_ring_log = GetTickCount();
    if (g_ring_contacts)
      U9R_LOG("water sources: %u actor-frames in contact, %u sent in 2 s", g_ring_contacts, g_ring_sent);
    g_ring_contacts = g_ring_sent = 0;
  }
  float out[Renderer::kWaterSources][8];
  int n = 0;
  for (int i = 0; i < g_nactors; ++i) {
    const auto* obj = static_cast<const uint8_t*>(g_actors[i]);
    float p[3], r;
    uint16_t type;
    if (!contact_read(obj, p, r, type)) continue;
    const float rel = p[2] - kWaterHeight(hself, nullptr, p[0], p[1]);
    // Cross-section at the surface: the game radius bounds the whole figure (Avatar 102), the torso is
    // ~0.28 of it; only the legs while wading. Weight in units of height, fading in from 45 above (feet
    // in the water) and out once the body is fully under (no surface crossing left).
    float R = std::clamp(0.28f * r, 10.0f, 40.0f);
    if (rel > 0.0f) R *= 0.6f;
    const float in = std::clamp((45.0f - rel) / 55.0f, 0.0f, 1.0f);
    const float out_w = std::clamp((rel + 1.6f * r) / (0.4f * r), 0.0f, 1.0f);
    Track* tr = nullptr;
    for (Track& t : g_tracks)
      if (t.obj == obj) tr = &t;
    const bool fresh = !tr;
    if (!tr) {
      // Reuse the slot seen longest ago.
      tr = &g_tracks[0];
      for (Track& t : g_tracks)
        if (t.seen < tr->seen) tr = &t;
      *tr = Track{obj, {p[0], p[1], p[2]}, {}, rnd() * 6.2831853f, g_ring_frame};
    }
    const float dx = p[0] - tr->pos[0], dy = p[1] - tr->pos[1];
    const bool jump = fresh || g_ring_frame - tr->seen > 2 || dx * dx + dy * dy > 200.0f * 200.0f;
    std::memcpy(tr->pos, p, 12);
    tr->seen = g_ring_frame;
    const float bob = 1.0f + 0.06f * std::sin(float(now_t) * 3.8f + tr->phase);
    const float cur[4] = {p[0], p[1], R, 0.35f * R * in * out_w * bob};
    // Appearing, teleporting or after a gap: no injection (the change is not a real motion).
    if (jump) std::memcpy(tr->sent, cur, 16);
    if (cur[3] <= 0.0f && tr->sent[3] <= 0.0f) continue;
    ++g_ring_contacts;
    if (n < Renderer::kWaterSources) {
      std::memcpy(out[n], cur, 16);
      std::memcpy(out[n] + 4, tr->sent, 16);
      ++n;
      ++g_ring_sent;
      std::memcpy(tr->sent, cur, 16);
    }
  }
  glide::renderer().set_water_sources(out, n);
}

uint64_t __fastcall draw_objects(void* cam, void* edx) {
  poll_toggle_key();
  if (uint8_t* ctl = camera_controller(); ctl && at<uint8_t*>(ctl, 0xcc)) {
    contact_log(at<uint8_t*>(ctl, 0xcc));
    update_rings(at<uint8_t*>(ctl, 0xcc));
  }
  g_nactors = 0;
  ++g_call;
  g_opaque_lit = g_opaque_bright = -1;
  g_lit.clear();
  g_bright.clear();
  g_tex.clear();
  g_tex_used = 0;
  if (g_on && glide::renderer().water_ready(kSlots) && refresh_wave()) glide::renderer().water_wave(g_wave);
  if (uint8_t* ctl = camera_controller(); ctl && at<uint8_t*>(ctl, 0xcc)) {
    const float* cp = reinterpret_cast<const float*>(static_cast<uint8_t*>(cam) + 0xc4);
    const float h = kWaterHeight(at<uint8_t*>(ctl, 0xcc), nullptr, cp[0], cp[1]);
    const bool under = cp[2] < h;
    // The engine animates its surface mesh by amplitude (0x4e1210) x wave table 0x91afe0 (as its own
    // under water test 0x434390 does); uw_apply needs it to tell the surface from things under it.
    const float amp = std::fabs(kWaterAmplitude(at<uint8_t*>(ctl, 0xcc), nullptr, cp[0], cp[1]));
    if (under != glide::renderer().underwater())
      U9R_LOG("post: camera %s water (z %.1f, water height %.1f, wave amplitude %.1f)", under ? "under" : "above",
              cp[2], h, amp);
    glide::renderer().set_underwater(under, h, cp[2], amp);
  }
  glide::renderer().world_begin();
  const uint64_t r = g_prev_draw_objects(cam, edx);
  const int64_t t0 = now();
  glide::renderer().water_pass(2);
  draw_queued(static_cast<uint8_t*>(cam));
  glide::renderer().water_pass(0);
  g_max_frame_engine_q = std::max(g_max_frame_engine_q, g_frame_engine_q);
  g_max_frame_interior = std::max(g_max_frame_interior, g_frame_interior);
  g_frame_engine_q = 0, g_frame_interior = 0;
  if (world_probe::enabled()) world_probe::note_water_flush(now() - t0);
  stats_log();
  return r;
}

}  // namespace

void install() {
  const Config& cfg = config();
  if ((!cfg.gpu_water && !cfg.gpu_water_key && !cfg.trace_world_gpu) || !cfg.use_d3d11) return;
  g_on = cfg.gpu_water;
  g_slots.resize(kSlots);
  static const uint8_t k_water[] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0x20, 0x02, 0x00, 0x00};
  if (!hook::install(0x560680, k_water, &hk_water, &orig_water, "water pass (0x560680)")) return;
  static const uint8_t k_portal[] = {0x8a, 0x91, 0x0c, 0x00, 0x01, 0x00};
  hook::install(0x53c7c0, k_portal, &hk_portal, &orig_portal, "portal test (0x53c7c0)");
  // Chains whatever is in the camera vtable's DrawObjects slot: 0x55fb40 or object_fade's wrapper
  // (inside this DLL); anything else means another u9.exe build.
  g_prev_draw_objects = *reinterpret_cast<DrawObjectsFn*>(uintptr_t(kDrawObjectsSlot));
  HMODULE owner = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(g_prev_draw_objects), &owner);
  if (uintptr_t(g_prev_draw_objects) != 0x55fb40 && owner != reinterpret_cast<HMODULE>(&__ImageBase)) {
    U9R_LOG("gpu water: unexpected camera vtable, DrawObjects not chained");
    return;
  }
  const uint32_t wrapper = uint32_t(reinterpret_cast<uintptr_t>(&draw_objects));
  hook::write(kDrawObjectsSlot, &wrapper, 4);
  U9R_LOG("gpu water: %s (toggle key 0x%x)", g_on ? "on" : "off", cfg.gpu_water_key);
}

void note_actor(const void* obj) {
  if (!obj || g_nactors >= 64) return;
  for (int i = 0; i < g_nactors; ++i)
    if (g_actors[i] == obj) return;
  g_actors[g_nactors++] = obj;
}

const int* last_mode_counts() { return g_last_counts; }

}  // namespace u9r::gpu_water
