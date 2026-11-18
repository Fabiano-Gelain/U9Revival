#include "glide2x/camera_patch.h"

#include <windows.h>

#include <intrin.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

namespace u9r::camera {
namespace {

// Camera object fields (RE_NOTES: Camera::SetViewport 0x55ea30).
template <class T>
T& field(void* obj, size_t off) {
  return *reinterpret_cast<T*>(static_cast<uint8_t*>(obj) + off);
}
float& focal_x(void* cam) { return field<float>(cam, 0x08); }
float& focal_y(void* cam) { return field<float>(cam, 0x0c); }
float& half_w(void* cam) { return field<float>(cam, 0xa4); }
float& half_h(void* cam) { return field<float>(cam, 0xa8); }
float& vfov(void* cam) { return field<float>(cam, 0x160); }

constexpr double kRadToDeg = 57.29577951308232;

int g_custom_w = 0, g_custom_h = 0;

void log_camera(const char* what, void* cam, void* caller) {
  if (!config().trace_camera) return;
  U9R_LOG("camera: %s from %p: half %.1fx%.1f focal %.2f/%.2f fov h %.2f v %.2f uiscale %d %.4f/%.4f", what,
          caller, half_w(cam), half_h(cam), focal_x(cam), focal_y(cam), field<float>(cam, 0x15c), vfov(cam),
          field<uint8_t>(cam, 0x108), field<float>(cam, 0x10c), field<float>(cam, 0x110));
}

using SetViewportFn = void(__fastcall*)(void* cam, void* edx, unsigned w, unsigned h, unsigned arg3);
using SetFovFn = void(__fastcall*)(void* cam, void* edx, float hfov);
using SetFov2Fn = void(__fastcall*)(void* cam, void* edx, float hfov, float vfov);
using SetResolutionFn = int(__fastcall*)(void* rast, void* edx, unsigned w, unsigned h, unsigned arg3);
using UpdateFrustumFn = void(__fastcall*)(void* cam);

SetViewportFn orig_set_viewport;
SetFovFn orig_set_fov;
SetFov2Fn orig_set_fov2;
SetResolutionFn orig_set_resolution;
const auto update_frustum = reinterpret_cast<UpdateFrustumFn>(0x55eea0);

// u9.exe derives focal_x from half_w and the horizontal FOV (focal = half_w / tan(hfov/2)), which is
// Vert- on a wider viewport. Hor+: use the 4:3 width the FOV was tuned for, so the vertical FOV and
// pixel scale match 640x480 and the extra width only adds view at the sides. The frustum planes
// (0x55eea0) are built from focal / half size, so culling widens with it.
void apply_hor_plus(void* cam, bool uniform) {
  double ref_half_w = half_h(cam) * 4.0 / 3.0;
  if (!config().widescreen || half_w(cam) <= ref_half_w) return;
  focal_x(cam) = float(focal_x(cam) * ref_half_w / half_w(cam));
  if (uniform) {
    focal_y(cam) = focal_x(cam);
    vfov(cam) = float(2.0 * std::atan(half_h(cam) / focal_y(cam)) * kRadToDeg);
  }
  update_frustum(cam);
}

double display_aspect() {
  HWND hwnd = GetActiveWindow();
  RECT r{};
  if (config().borderless || !hwnd) {
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
    r = mi.rcMonitor;
  } else {
    GetClientRect(hwnd, &r);
  }
  return r.bottom > r.top ? double(r.right - r.left) / (r.bottom - r.top) : 4.0 / 3.0;
}

// --- 4:3 UI centered in the wide screen -------------------------------------------------------
// u9.exe keeps its UI and free cursor (0x83d3b8/0x83d3bc) in 640x480 design units and converts to
// screen pixels with x * sx (camera +0x10c = w/640), which stretches the UI on a wide viewport. The
// renderer draws the UI plane un-stretched and centered (x' = off + x/sx*sy); these patches make the
// game's own UI<->screen conversions (cursor warps, world picking, mouse messages) use the same
// mapping, screen = ui * sy + off, so the cursor, UI hit tests and picking stay consistent.
float g_ui_scale = 1.0f;   // sy = h / 480
float g_ui_offset = 0.0f;  // (w - 640 * sy) / 2
int g_left_trigger = 0;    // Free cursor: UI x at or left of this turns the camera (orig x == 0).
uintptr_t g_left_turn = 0x49908b, g_left_no_turn = 0x4990f0;

__declspec(naked) void ui_to_screen_x() {
  __asm {
    fmul dword ptr [g_ui_scale]
    fadd dword ptr [g_ui_offset]
    ret
  }
}

__declspec(naked) void screen_to_ui_x() {
  __asm {
    fsub dword ptr [g_ui_offset]
    fdiv dword ptr [g_ui_scale]
    ret
  }
}

// Replaces "xor cl,cl; test eax,eax; jne 0x4990f0" at 0x499085 (left edge was x == 0).
__declspec(naked) void left_edge_check() {
  __asm {
    xor cl, cl
    cmp eax, dword ptr [g_left_trigger]
    jg no_turn
    jmp dword ptr [g_left_turn]
  no_turn:
    jmp dword ptr [g_left_no_turn]
  }
}

bool g_ui_patched = false;

void patch_call(uintptr_t site, void (*fn)()) {
  uint8_t code[6] = {0xe8, 0, 0, 0, 0, 0x90};
  int32_t rel = int32_t(reinterpret_cast<uintptr_t>(fn) - (site + 5));
  std::memcpy(code + 1, &rel, 4);
  hook::write(site, code, sizeof(code));
}

// UI hover update 0x5cd7e5 calls the hit test 0x5c4890 and links its result into a list
// ([result+0x18], 0x5e0c00) without a null check. Stock confines the cursor to 0..639, where at
// least the root widget is hit; our widescreen cursor reaches -106..745 and a point in the side
// bars hits nothing: crash at 0x5e0c00 reading [0x20] while looting a corpse (minidump
// 2026-11-17: mouse event x -14, y 421). A null result now takes the "hover unchanged" exit
// 0x5cd8bb; the other three callers of 0x5c4890 already check for null.
const void* g_hover_back = reinterpret_cast<const void*>(0x5cd7f1);    // je 0x5cd8bb (same hover)
const void* g_hover_same = reinterpret_cast<const void*>(0x5cd8bb);
__declspec(naked) void hover_null_check() {
  __asm {
    mov ebx, eax
    test ebx, ebx
    jz none
    mov eax, dword ptr [ebp + 0x24]
    cmp ebx, eax
    jmp g_hover_back
  none:
    jmp g_hover_same
  }
}

bool install_ui_patches() {
  struct Site {
    uintptr_t addr;
    uint8_t bytes[6];
  };
  // fmul dword ptr [reg+0x10c]: UI -> screen x of the free cursor / picking (0x434e45 picking ray,
  // 0x42460e journal/book click -> pick ray in 0x423d90, 0x49743c and 0x498fa1..0x4996ed cursor
  // warps in mouse_event_process).
  static const Site kToScreen[] = {
      {0x42460e, {0xd8, 0x8f, 0x0c, 0x01, 0x00, 0x00}}, {0x434e45, {0xd8, 0x8f, 0x0c, 0x01, 0x00, 0x00}}, {0x49743c, {0xd8, 0x88, 0x0c, 0x01, 0x00, 0x00}},
      {0x498fa1, {0xd8, 0x89, 0x0c, 0x01, 0x00, 0x00}}, {0x499237, {0xd8, 0x89, 0x0c, 0x01, 0x00, 0x00}},
      {0x49939a, {0xd8, 0x8a, 0x0c, 0x01, 0x00, 0x00}}, {0x499536, {0xd8, 0x89, 0x0c, 0x01, 0x00, 0x00}},
      {0x4996ed, {0xd8, 0x88, 0x0c, 0x01, 0x00, 0x00}}};
  static const Site kToUi = {0x5c3bac, {0xd8, 0xb1, 0x0c, 0x01, 0x00, 0x00}};  // fdiv: mouse message -> UI
  static const Site kEdges[] = {{0x499085, {0x32, 0xc9, 0x85, 0xc0, 0x75, 0x65}},
                                {0x4990cf, {0xbb, 0x01, 0x00, 0x00, 0x00, 0x89}},   // mov ebx, 1 (left clamp)
                                {0x4990f0, {0x3d, 0x7e, 0x02, 0x00, 0x00, 0x7c}},   // cmp eax, 638
                                {0x49913b, {0xb8, 0x7d, 0x02, 0x00, 0x00, 0xb1}}};  // mov eax, 637
  auto matches = [](const Site& s) { return std::memcmp(reinterpret_cast<void*>(s.addr), s.bytes, 6) == 0; };
  bool ok = matches(kToUi);
  for (auto& s : kToScreen) ok = ok && matches(s);
  for (auto& s : kEdges) ok = ok && matches(s);
  if (!ok) {
    U9R_LOG("patch: UI centering skipped (unexpected code)");
    return false;
  }
  for (auto& s : kToScreen) patch_call(s.addr, &ui_to_screen_x);
  patch_call(kToUi.addr, &screen_to_ui_x);
  uint8_t jmp[6] = {0xe9, 0, 0, 0, 0, 0x90};
  int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&left_edge_check) - (0x499085 + 5));
  std::memcpy(jmp + 1, &rel, 4);
  hook::write(0x499085, jmp, sizeof(jmp));
  U9R_LOG("patch: UI centering applied");
  // mov ebx, eax; mov eax, [ebp+0x24]; cmp ebx, eax (then je 0x5cd8bb at 0x5cd7f1)
  static const uint8_t k_hover[] = {0x8b, 0xd8, 0x8b, 0x45, 0x24, 0x3b, 0xd8};
  uint8_t hover[7] = {0xe9, 0, 0, 0, 0, 0x90, 0x90};
  rel = int32_t(reinterpret_cast<uintptr_t>(&hover_null_check) - (0x5cd7ea + 5));
  std::memcpy(hover + 1, &rel, 4);
  hook::patch(0x5cd7ea, k_hover, hover, "UI hover null hit (0x5cd7ea)");
  return true;
}

// Free cursor edges (mouse_event_process 0x498780): the game turns the camera when the cursor
// reaches x == 0 or x >= 638 and clamps it to 1 / 637 (real pixels 1 / 638 at 640x480). Move both
// to the real screen edges in UI units, with the same ftol truncation as the mouse conversion.
void update_ui_mapping(unsigned w, unsigned h) {
  g_ui_scale = h / 480.0f;
  g_ui_offset = (w - 640.0f * g_ui_scale) / 2.0f;
  if (!g_ui_patched) return;
  g_left_trigger = int((0.0f - g_ui_offset) / g_ui_scale + 0.25f);
  int left_clamp = g_left_trigger + 1;
  if ((left_clamp & 0xff) == 0) ++left_clamp;  // Its low byte also serves as the "cursor clamped" flag (mov cl, bl).
  int right_trigger = int((w - 1 - g_ui_offset) / g_ui_scale + 0.25f) - 1;
  int right_clamp = right_trigger - 1;
  hook::write(0x4990d0, &left_clamp, 4);
  hook::write(0x4990f1, &right_trigger, 4);
  hook::write(0x49913c, &right_clamp, 4);
  U9R_LOG("camera: UI scale %.4f offset %.2f, cursor edges %d..%d", g_ui_scale, g_ui_offset, g_left_trigger,
          right_trigger);
}

// The camera (SetViewport) and the Glide rasterizer (Init 0x59f540 -> SetResolution, called first
// by camera init 0x49d890) both get GameScreenWidth/Height; both must be widened the same way.
unsigned widen(unsigned w, unsigned h) {
  if (!config().widescreen) return w;
  // Even width keeps the screen center (half_w) on a whole pixel, where mouse look recenters.
  unsigned wide = 2 * unsigned(std::lround(h * display_aspect() / 2.0));
  return wide > w ? wide : w;
}

void __fastcall set_viewport(void* cam, void* edx, unsigned w, unsigned h, unsigned arg3) {
  w = widen(w, h);
  U9R_LOG("camera: SetViewport(%u, %u, %u)", w, h, arg3);
  orig_set_viewport(cam, edx, w, h, arg3);
  apply_hor_plus(cam, true);
  if (config().widescreen) update_ui_mapping(w, h);
  log_camera("SetViewport", cam, _ReturnAddress());
}

void __fastcall set_fov(void* cam, void* edx, float hfov) {
  orig_set_fov(cam, edx, hfov);
  apply_hor_plus(cam, true);
  log_camera("SetFov", cam, _ReturnAddress());
}

// Explicit horizontal + vertical FOV (focal_y from half_h stays as is).
void __fastcall set_fov2(void* cam, void* edx, float hfov, float vfov_deg) {
  orig_set_fov2(cam, edx, hfov, vfov_deg);
  apply_hor_plus(cam, false);
  log_camera("SetFov2", cam, _ReturnAddress());
}

// Camera::Load (savegame, 0x5630b0) restores the FOV and recomputes focal with the stock Vert- formula.
using LoadFn = void(__fastcall*)(void* cam);
LoadFn orig_load;
void __fastcall load(void* cam) {
  orig_load(cam);
  apply_hor_plus(cam, true);
  log_camera("Load", cam, _ReturnAddress());
}

bool is_glide_mode(unsigned w, unsigned h) {
  static const unsigned kModes[][2] = {{320, 200}, {320, 240}, {400, 256}, {512, 384}, {640, 200}, {640, 350},
                                       {640, 400}, {640, 480}, {800, 600}, {960, 720}, {856, 480}, {512, 256},
                                       {1024, 768}, {1280, 1024}, {1600, 1200}, {400, 300}};
  for (auto& m : kModes)
    if (m[0] == w && m[1] == h) return true;
  return false;
}

int __fastcall set_resolution(void* rast, void* edx, unsigned w, unsigned h, unsigned arg3) {
  w = widen(w, h);
  // Sizes without a Glide enum go through the patched fallback (enum 856x480); the renderer takes
  // the real size from custom_game_size().
  g_custom_w = is_glide_mode(w, h) ? 0 : int(w);
  g_custom_h = is_glide_mode(w, h) ? 0 : int(h);
  int ok = orig_set_resolution(rast, edx, w, h, arg3);
  U9R_LOG("camera: GlideRasterizer::SetResolution(%u, %u, %u) from %p -> %d, stored %dx%d", w, h, arg3,
          _ReturnAddress(), ok & 0xff, field<int>(rast, 0x44), field<int>(rast, 0x48));
  return ok;
}

}  // namespace

bool custom_game_size(int& w, int& h) {
  if (!g_custom_w) return false;
  w = g_custom_w;
  h = g_custom_h;
  return true;
}

void dump_state() {
  auto* app = *reinterpret_cast<uint8_t**>(0x850228);
  if (IsBadReadPtr(app, 0xc0)) return;
  auto* cam = *reinterpret_cast<uint8_t**>(app + 0xbc);
  constexpr size_t kSize = 0x240;
  if (IsBadReadPtr(cam, kSize)) return;
  std::string out;
  char line[160];
  for (size_t off = 0; off < kSize; off += 16) {
    auto* f = reinterpret_cast<const float*>(cam + off);
    auto* u = reinterpret_cast<const uint32_t*>(cam + off);
    snprintf(line, sizeof(line), "\n  +%03zx: %08x %08x %08x %08x | %g %g %g %g", off, u[0], u[1], u[2], u[3], f[0], f[1],
             f[2], f[3]);
    out += line;
  }
  U9R_LOG("camera: object %p%s", cam, out.c_str());
  // Rasterizer (camera +4): +0x2c fog end, +0x30 end-start, +0x34 fog start, +0x29 fog off,
  // +0x50 far (vtable +0x10, 0x5a0600), +0x54 middle, +0x49cc8 far/65535 (vertex oow scale).
  // Spaces/portals object (created at 0x496603 → 0x53b620, global 0xad1340): +0x1001c portal range.
  auto* spaces = *reinterpret_cast<uint8_t**>(0xad1340);
  if (!IsBadReadPtr(spaces, 0x10024))
    U9R_LOG("spaces %p: portal range %g, camera space %d", spaces, *reinterpret_cast<float*>(spaces + 0x1001c),
            *reinterpret_cast<int*>(spaces + 0x10020));
  auto* ras = *reinterpret_cast<uint8_t**>(cam + 4);
  if (IsBadReadPtr(ras, 0x49cd0)) return;
  auto f = [ras](size_t off) { return *reinterpret_cast<const float*>(ras + off); };
  auto* fog = *reinterpret_cast<uint8_t**>(ras + 0xc);
  bool fog_ok = !IsBadReadPtr(fog, 0x10);
  U9R_LOG("rasterizer %p: fog off=%u start=%g end=%g range=%g far=%g middle=%g oow_scale=%g | fog obj %p color=%08x "
          "on=%u mode=%u",
          ras, ras[0x29], f(0x34), f(0x2c), f(0x30), f(0x50), f(0x54), f(0x49cc8), fog,
          fog_ok ? *reinterpret_cast<uint32_t*>(fog + 4) : 0, fog_ok ? *reinterpret_cast<uint32_t*>(fog + 8) : 0,
          fog_ok ? *reinterpret_cast<uint32_t*>(fog + 0xc) : 0);
}

bool ui_centered() { return g_ui_patched; }

void install() {
  if (!config().trace_camera && !config().widescreen) return;
  static const uint8_t k_set_viewport[] = {0x83, 0xec, 0x14, 0x53, 0x55, 0x56, 0x57, 0x8b};
  static const uint8_t k_set_fov[] = {0xd9, 0x44, 0x24, 0x04, 0xd8, 0x1d, 0x70, 0xef};
  static const uint8_t k_set_fov2[] = {0xd9, 0x44, 0x24, 0x04, 0xd8, 0x1d, 0x90, 0xef};
  static const uint8_t k_set_resolution[] = {0x81, 0xec, 0x04, 0x04, 0x00, 0x00, 0x33, 0xc0};
  if (config().widescreen) {
    // GlideRasterizer::SetResolution fallback for unknown sizes: "mov eax,7 (640x480); store 640,480"
    // becomes "mov eax,10 (856x480); jmp to the store of the requested w,h" (0x59f7e8).
    static const uint8_t k_fallback[] = {0xb8, 0x07, 0x00, 0x00, 0x00, 0xc7, 0x47, 0x44, 0x80, 0x02, 0x00, 0x00};
    static const uint8_t k_fallback_new[] = {0xb8, 0x0a, 0x00, 0x00, 0x00, 0xeb, 0x0e};
    if (!hook::patch(0x59f7d3, k_fallback, k_fallback_new, "GlideRasterizer custom size")) return;
    g_ui_patched = install_ui_patches();
  }
  hook::install(0x55ea30, k_set_viewport, &set_viewport, &orig_set_viewport, "Camera::SetViewport");
  hook::install(0x55ec20, k_set_fov, &set_fov, &orig_set_fov, "Camera::SetFov");
  hook::install(0x55ecc0, k_set_fov2, &set_fov2, &orig_set_fov2, "Camera::SetFov2");
  static const uint8_t k_load[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff};
  hook::install(0x5630b0, k_load, &load, &orig_load, "Camera::Load");
  hook::install(0x59f620, k_set_resolution, &set_resolution, &orig_set_resolution, "GlideRasterizer::SetResolution");
}

}  // namespace u9r::camera
