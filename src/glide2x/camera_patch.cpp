#include "glide2x/camera_patch.h"

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/draw_distance.h"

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

float g_last_msg_ui_x = 0.0f;  // [Debug] TraceCursor: last mouse message x in UI units.

__declspec(naked) void screen_to_ui_x() {
  __asm {
    fsub dword ptr [g_ui_offset]
    fdiv dword ptr [g_ui_scale]
    fst dword ptr [g_last_msg_ui_x]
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

// The rasterizer clips in game screen space against x 0..[rast+0x44] (outcodes 0x588290 = vtable
// +0x54, clip 0x589f50 = +0x60; planes at 0 and w hard-wired in the interpolation). The UI is laid
// out in that stretched space (x * w/640), so UI 0..640 fills 0..w and anything outside it is cut,
// although the renderer squeezes the UI into the centered 4:3 area and the side bars are visible.
// For UI-plane triangles both are run on copies shifted right by E with the clip width widened by
// 2E, and the shift is undone on the clipped result right before it becomes Glide vertices
// (single triangle 0x5a0840 = +0x80, clipped polygon 0x5a0f20 = +0x84).
struct GameVertex {
  float x, depth, y, rest[10];  // 0x34 bytes; depth = camera-space distance, oow = [rast+0x49cc8] / depth
};
static_assert(sizeof(GameVertex) == 0x34);

using TriFn = int(__fastcall*)(void* rast, void* edx, GameVertex* a, GameVertex* b, GameVertex* c, unsigned arg);
using PolyFn = int(__fastcall*)(void* rast, void* edx, int n, GameVertex* v, float arg, int flag);
TriFn orig_outcode_tri, orig_clip_tri, orig_draw_tri;
PolyFn orig_draw_poly;
int g_ui_shift = 0;  // E in game pixels while a shifted UI triangle is being clipped, else 0.
float g_ui_min_x = 1e9f, g_ui_max_x = -1e9f;  // [Debug] TraceCursor: UI triangle x range this frame.

// Same test as the renderer's is_ui_plane (renderer.cpp), on the oow 0x5a0840 will compute.
bool is_ui_tri(void* rast, const GameVertex& a, const GameVertex& b, const GameVertex& c) {
  if (!(a.depth > 0.0f && b.depth > 0.0f && c.depth > 0.0f)) return false;
  float scale = field<float>(rast, 0x49cc8);
  float oa = scale / a.depth, ob = scale / b.depth, oc = scale / c.depth;
  float lo = std::fmin(oa, std::fmin(ob, oc)), hi = std::fmax(oa, std::fmax(ob, oc));
  return lo >= 0.002f && hi - lo <= lo * 1e-4f;
}

// Game x of the real screen edges: the renderer maps UI x to cx + (x - cx) * k, k = (h*640)/(w*480).
int ui_shift_for(void* rast) {
  int w = field<int>(rast, 0x44), h = field<int>(rast, 0x48);
  if (w * 3 <= h * 4) return 0;
  float k = (h * 640.0f) / (w * 480.0f);
  return int(std::ceil(w * 0.5f * (1.0f / k - 1.0f)));
}

// [Debug] TraceCursor: UI triangles grouped by the u9.exe return addresses found on the stack
// (the frame dump's RtlCaptureStackBackTrace stops at the first frame-pointer-less function).
struct UiCaller {
  uintptr_t chain[6];
  int tris;
  float x0, x1, y0, y1;
};
UiCaller g_ui_callers[32];
int g_ui_caller_count = 0;

bool is_u9_return(uintptr_t v) {
  if (v < 0x401006 || v >= 0x401000 + 0x33ea3a) return false;
  auto* p = reinterpret_cast<const uint8_t*>(v);
  return p[-5] == 0xe8 || (p[-2] == 0xff && (p[-1] & 0x38) == 0x10) ||
         (p[-3] == 0xff && (p[-2] & 0x38) == 0x10) || (p[-6] == 0xff && (p[-5] & 0x38) == 0x10);
}

__declspec(noinline) void record_ui_tri(const GameVertex* v) {
  float x0 = std::fmin(v[0].x, std::fmin(v[1].x, v[2].x)), x1 = std::fmax(v[0].x, std::fmax(v[1].x, v[2].x));
  float y0 = std::fmin(v[0].y, std::fmin(v[1].y, v[2].y)), y1 = std::fmax(v[0].y, std::fmax(v[1].y, v[2].y));
  g_ui_min_x = std::fmin(g_ui_min_x, x0);
  g_ui_max_x = std::fmax(g_ui_max_x, x1);
  uintptr_t chain[6] = {};
  auto* sp = static_cast<const uintptr_t*>(_AddressOfReturnAddress());
  for (int i = 0, n = 0; i < 400 && n < 6; ++i)
    if (is_u9_return(sp[i])) chain[n++] = sp[i];
  for (int i = 0; i < g_ui_caller_count; ++i) {
    UiCaller& c = g_ui_callers[i];
    if (std::memcmp(c.chain, chain, sizeof(chain)) != 0) continue;
    ++c.tris;
    c.x0 = std::fmin(c.x0, x0), c.x1 = std::fmax(c.x1, x1), c.y0 = std::fmin(c.y0, y0), c.y1 = std::fmax(c.y1, y1);
    return;
  }
  if (g_ui_caller_count == int(std::size(g_ui_callers))) return;
  UiCaller& c = g_ui_callers[g_ui_caller_count++];
  std::memcpy(c.chain, chain, sizeof(chain));
  c.tris = 1, c.x0 = x0, c.x1 = x1, c.y0 = y0, c.y1 = y1;
}

template <class Call>
int with_ui_shift(void* rast, GameVertex* a, GameVertex* b, GameVertex* c, Call call) {
  int e = g_ui_shift ? 0 : ui_shift_for(rast);
  if (!e || !is_ui_tri(rast, *a, *b, *c)) return call(a, b, c);
  GameVertex s[3] = {*a, *b, *c};
  if (config().trace_cursor) record_ui_tri(s);
  for (auto& v : s) v.x += float(e);
  field<int>(rast, 0x44) += 2 * e;
  g_ui_shift = e;
  int r = call(&s[0], &s[1], &s[2]);
  g_ui_shift = 0;
  field<int>(rast, 0x44) -= 2 * e;
  return r;
}

int __fastcall outcode_tri(void* rast, void* edx, GameVertex* a, GameVertex* b, GameVertex* c, unsigned flags) {
  return with_ui_shift(rast, a, b, c, [&](GameVertex* x, GameVertex* y, GameVertex* z) {
    return orig_outcode_tri(rast, edx, x, y, z, flags);
  });
}

// The caller's outcodes describe the unshifted triangle: 0 makes the clip recompute them.
int __fastcall clip_tri(void* rast, void* edx, GameVertex* a, GameVertex* b, GameVertex* c, unsigned codes) {
  return with_ui_shift(rast, a, b, c, [&](GameVertex* x, GameVertex* y, GameVertex* z) {
    return orig_clip_tri(rast, edx, x, y, z, x != a ? 0 : codes);
  });
}

// Vertices reaching here during a shift are our copies or the clip's scratch buffers.
int __fastcall draw_tri(void* rast, void* edx, GameVertex* a, GameVertex* b, GameVertex* c, unsigned alpha) {
  int e = g_ui_shift;
  if (!e) return orig_draw_tri(rast, edx, a, b, c, alpha);
  for (GameVertex* v : {a, b, c}) v->x -= float(e);
  g_ui_shift = 0;
  int r = orig_draw_tri(rast, edx, a, b, c, alpha);
  g_ui_shift = e;
  return r;
}

int __fastcall draw_poly(void* rast, void* edx, int n, GameVertex* v, float arg, int flag) {
  int e = g_ui_shift;
  if (!e) return orig_draw_poly(rast, edx, n, v, arg, flag);
  for (int i = 0; i < n; ++i) v[i].x -= float(e);
  g_ui_shift = 0;
  int r = orig_draw_poly(rast, edx, n, v, arg, flag);
  g_ui_shift = e;
  return r;
}

// [Debug] TraceCursor: mouse events reaching the game view gump's handler (mouse_event_process
// 0x498780, thiscall(event) ret 4; event +0 type, +4 x, +8 y, +0x14 flags) near or past the 4:3 edges.
using MouseEventFn = int(__fastcall*)(void* gump, void* edx, int* ev);
MouseEventFn orig_mouse_event;
int __fastcall mouse_event_trace(void* gump, void* edx, int* ev) {
  static int lines = 0;
  int msg = int(std::floor(g_last_msg_ui_x));
  if (lines < 300 && (ev[1] <= 1 || ev[1] >= 636 || msg < 0 || msg > 639)) {
    uintptr_t chain[6] = {};
    auto* sp = static_cast<const uintptr_t*>(_AddressOfReturnAddress());
    for (int i = 0, n = 0; i < 400 && n < 6; ++i)
      if (is_u9_return(sp[i])) chain[n++] = sp[i];
    ++lines;
    U9R_LOG("cursor trace: event type %x x %d y %d flags %x (msg_ui_x %d) from %x %x %x %x %x %x", ev[0], ev[1], ev[2],
            ev[5], msg, chain[0], chain[1], chain[2], chain[3], chain[4], chain[5]);
  }
  return orig_mouse_event(gump, edx, ev);
}

// Gump "contains point" 0x5c4d10 (thiscall(event) ret 4: PtInRect(this+0x2c, event +4/+8)) decides
// which gump gets a mouse event (dispatch 0x5c4a30 via vtable +0x40) and the hover hit test 0x5c4890.
// Full-screen gumps (game view, vtable 0x745b18; modal menus) have the rect 0,0,640,480, so without a
// button held (no capture) events in the side bars reached no gump and the free cursor froze at
// 0 / 638. Their test now spans the visible width; the rects stay, so children keep their offsets.
RECT g_ui_visible{0, 0, 640, 480};
using ContainsFn = int(__fastcall*)(void* gump, void* edx, const int* ev);
ContainsFn orig_contains;
int __fastcall gump_contains(void* gump, void* edx, const int* ev) {
  const RECT& r = field<RECT>(gump, 0x2c);
  // The journal class (books, 0x422580) and the movie gump (0x584780) copy the game view's rect
  // minus one (0,0,639,479): without them side-bar clicks never reached an open book, so it only
  // closed inside the 4:3 area (TraceJournal 2026-11-30: x -102..-19 -> inside 0, ret 0).
  if (r.left == 0 && r.top == 0 && (r.right == 640 || r.right == 639) && (r.bottom == 480 || r.bottom == 479))
    return ev[1] >= g_ui_visible.left && ev[1] < g_ui_visible.right && ev[2] >= 0 && ev[2] < 480;
  return orig_contains(gump, edx, ev);
}

// TraceJournal: what a modal gump ([0x1325a58]: journal, books, menus) receives. The dispatcher
// 0x5c38c0 sends every event to the modal's 0x5c4a30 (vtable +0x3c), which can return before the
// gump's own handler when the contains test fails. The journal (vtable 0x742c70, handler 0x4245b0)
// closes on right-button up (type 0x800) anywhere and on left-button up (type 2) off the pages,
// by setting +0x134. Its rect is the game view's minus one (0,0,639,479), widened above too.
using DispatchFn = int(__fastcall*)(void* gump, void* edx, uint32_t* ev, int modal);
DispatchFn orig_dispatch;
int __fastcall dispatch_trace(void* gump, void* edx, uint32_t* ev, int modal) {
  void* top = *reinterpret_cast<void* const*>(uintptr_t(0x1325a58));
  const uint32_t type = ev ? ev[0] : 0;
  const bool button = type == 2 || type == 4 || type == 0x40 || type == 0x80 || type == 0x800 || type == 0x1000 ||
                      type == 0x20;  // 0x20: drag start (spellbook page widgets capture on it)
  const bool key_down = type == 0x20000 && (ev[5] & 0x20) && !(ev[5] & 0x10000);
  const uintptr_t vt = gump ? *reinterpret_cast<const uintptr_t*>(gump) : 0;
  if (!(button || key_down) || !(gump == top || (!top && vt == 0x745b18))) return orig_dispatch(gump, edx, ev, modal);
  const int x = int(ev[1]), y = int(ev[2]);
  const RECT r = field<RECT>(gump, 0x2c);
  const bool journal = vt == 0x742c70;
  const int was_closing = journal ? field<int>(gump, 0x134) : -1;
  const int ret = orig_dispatch(gump, edx, ev, modal);
  if (button)
    U9R_LOG("journal trace: %s vt %x ev %x at %d,%d rect %ld,%ld,%ld,%ld inside %d -> ret %d closing %d->%d",
            gump == top ? "modal" : "view", unsigned(vt), type, x, y, r.left, r.top, r.right, r.bottom,
            x >= r.left && x < r.right && y >= r.top && y < r.bottom, ret, was_closing,
            journal ? field<int>(gump, 0x134) : -1);
  else
    U9R_LOG("journal trace: %s vt %x key vk %02x state %x -> ret %d", gump == top ? "modal" : "view", unsigned(vt),
            ev[3] & 0xff, ev[5], ret);
  return ret;
}

// Spell icon drag from the spellbook to the belt (stock feature, string 0x7caf8c). Page widget
// handler 0x421590 thiscall(ev, page x, page y) ret 0xc: type 0x20 inside its rect (+0x10) with +0x34
// set captures it (journal +0x174 = widget, journal = widget +0xc); while captured, mouse move
// (0x10000) and left up (2) call 0x421780 thiscall(ev x, ev y) ret 8, which sets +0x30 = 1 when
// PtInRect(belt +0x2c) and belt vtbl +0x70 and !belt vtbl +0x44(local x, y, -1); left up with +0x30
// drops it via belt vtbl +0x7c. Belt = gump table [[[0x13259c4] slot] +0xd8] + 0x20 + 9 * 4.

using SpellWidgetFn = int(__fastcall*)(void* w, void* edx, const int* ev, int px, int py);
SpellWidgetFn orig_spell_widget;
int __fastcall spell_widget_trace(void* w, void* edx, const int* ev, int px, int py) {
  auto* journal = field<uint8_t*>(w, 0xc);
  const bool captured = journal && field<void*>(journal, 0x174) == w;
  const int drop_before = field<int>(w, 0x30);
  const int ret = orig_spell_widget(w, edx, ev, px, py);
  const bool captured_after = journal && field<void*>(journal, 0x174) == w;
  static int moves = 0;
  const bool log = ev[0] != 0x10000 || captured != captured_after || (captured && (++moves % 15) == 0);
  if (log) {
    const RECT r = field<RECT>(w, 0x10);
    U9R_LOG("journal trace: spell widget %p ev %x at %d,%d page %d,%d rect %ld,%ld,%ld,%ld drag %d captured %d->%d "
            "drop %d->%d -> ret %d",
            w, unsigned(ev[0]), ev[1], ev[2], px, py, r.left, r.top, r.right, r.bottom, field<int>(w, 0x34), captured,
            captured_after, drop_before, field<int>(w, 0x30), ret);
  }
  return ret;
}

using SpellBeltTestFn = void(__fastcall*)(void* w, void* edx, int x, int y);
SpellBeltTestFn orig_spell_belt_test;
void __fastcall spell_belt_test_trace(void* w, void* edx, int x, int y) {
  const int before = field<int>(w, 0x30);
  orig_spell_belt_test(w, edx, x, y);
  void* belt = belt_gump();
  const RECT r = belt ? field<RECT>(belt, 0x2c) : RECT{};
  const bool in = x >= r.left && x < r.right && y >= r.top && y < r.bottom;
  static bool last_in = false;
  static int calls = 0;
  if (in != last_in || before != field<int>(w, 0x30) || (++calls % 30) == 0) {
    // Belt (vtable 0x753590) checks, all read-only: +0x70 = 0x5c9560 (first empty slot of +0x98 x +0x9c
    // entries at +0xb8, 0x1c bytes, byte +0x18 = used) != 0; +0x44 = 0x5cb7e0: 1 when hidden (+0x3c bit
    // 0 clear), else 0x5e5a50 = pixel of its shape bitmap +0xc0 transparent.
    int flags = -1, free_slot = -1, transparent = -1, slots = -1;
    uint32_t used = 0;
    if (belt) {
      // Slot table (0x5cbdd0 uses slot i only when byte +0x18 of entry i is set: occupied).
      slots = field<int>(belt, 0x98) * field<int>(belt, 0x9c);
      const auto* entries = field<const uint8_t*>(belt, 0xb8);
      for (int i = 0; entries && i < slots && i < 32; ++i) used |= uint32_t(entries[i * 0x1c + 0x18] != 0) << i;
    }
    if (belt && in) {
      const auto vt = *static_cast<uintptr_t* const*>(belt);
      flags = field<uint8_t>(belt, 0x3c);
      free_slot = reinterpret_cast<bool(__fastcall*)(void*, void*)>(vt[0x70 / 4])(belt, nullptr);
      transparent = reinterpret_cast<bool(__fastcall*)(void*, void*, int, int, int)>(vt[0x44 / 4])(
          belt, nullptr, x - r.left, y - r.top, -1);
    }
    U9R_LOG("journal trace: spell belt test at %d,%d belt %p vt %x rect %ld,%ld,%ld,%ld in %d flags %x free %d "
            "transparent %d slots %d used %x drop %d->%d",
            x, y, belt, belt ? unsigned(*static_cast<uintptr_t*>(belt)) : 0u, r.left, r.top, r.right, r.bottom, in,
            flags, free_slot, transparent, slots, used, before, field<int>(w, 0x30));
  }
  last_in = in;
}

void journal_poll() {
  static void* last = nullptr;
  void* top = *reinterpret_cast<void* const*>(uintptr_t(0x1325a58));
  if (top == last) return;
  if (top) {
    const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(top);
    const RECT r = field<RECT>(top, 0x2c);
    // Journal ctor 0x422580 stores its open mode (4th argument) at +0x19c.
    U9R_LOG("journal trace: modal %p opened, vt %x rect %ld,%ld,%ld,%ld mode %d", top, unsigned(vt), r.left, r.top,
            r.right, r.bottom, vt == 0x742c70 ? field<int>(top, 0x19c) : -1);
  } else {
    U9R_LOG("journal trace: modal %p closed", last);
  }
  last = top;
}

// Cursor sprite update 0x4e8cf0 (from mouse_event_process 0x499029) moves the sprite (+0x46c/+0x470,
// drawn by 0x4e8730) only when PtInRect(GetClientRect, x, y) at 0x4e8d25; x is in UI units and the
// client rect is the game size, so x < 0 failed (sprite stuck at the 4:3 left edge) while the right
// side passed. The x test now spans the visible width.
BOOL WINAPI cursor_in_client(const RECT* rc, LONG x, LONG y) {
  return x >= std::min(rc->left, g_ui_visible.left) && x < std::max(rc->right, g_ui_visible.right) && y >= rc->top &&
         y < rc->bottom;
}

void install_ui_clip_hooks() {
  static const uint8_t k_pt_in_rect[] = {0xff, 0x15, 0xec, 0x03, 0x74, 0x00};  // call [PtInRect]
  uint8_t call[6] = {0xe8, 0, 0, 0, 0, 0x90};
  int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&cursor_in_client) - (0x4e8d25 + 5));
  std::memcpy(call + 1, &rel, 4);
  hook::patch(0x4e8d25, k_pt_in_rect, call, "Cursor sprite in client (0x4e8d25)");
  static const uint8_t k_contains[] = {0x8b, 0x44, 0x24, 0x04, 0x83, 0xc1, 0x2c, 0x8b};
  hook::install(0x5c4d10, k_contains, &gump_contains, &orig_contains, "Gump contains point (full-screen gumps wide)");
  if (config().trace_cursor) {
    static const uint8_t k_mouse[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x8b, 0x15};
    hook::install(0x498780, k_mouse, &mouse_event_trace, &orig_mouse_event, "mouse_event_process (TraceCursor)");
  }
  if (config().trace_journal) {
    static const uint8_t k_dispatch[] = {0x8b, 0x44, 0x24, 0x08, 0x83, 0xec, 0x20, 0x85};
    hook::install(0x5c4a30, k_dispatch, &dispatch_trace, &orig_dispatch, "Gump dispatch (TraceJournal)");
    static const uint8_t k_spell_widget[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff};
    hook::install(0x421590, k_spell_widget, &spell_widget_trace, &orig_spell_widget,
                  "Spellbook page widget (TraceJournal)");
    static const uint8_t k_spell_belt[] = {0x53, 0x8b, 0x5c, 0x24, 0x0c, 0x55, 0x56, 0x57};
    hook::install(0x421780, k_spell_belt, &spell_belt_test_trace, &orig_spell_belt_test,
                  "Spell drag belt test (TraceJournal)");
  }
  static const uint8_t k_outcode[] = {0x83, 0xec, 0x18, 0x8a, 0x44, 0x24, 0x28, 0x53};
  static const uint8_t k_clip[] = {0x83, 0xec, 0x4c, 0x8b, 0x44, 0x24, 0x5c, 0x53};
  static const uint8_t k_draw_tri[] = {0x83, 0xec, 0x08, 0x53, 0x55, 0x8b, 0xe9, 0x56};
  static const uint8_t k_draw_poly[] = {0x83, 0xec, 0x28, 0x53, 0x55, 0x8b, 0xe9, 0x56};
  // Undo hooks first: a shift must never reach the draws unrestored.
  if (!hook::install(0x5a0840, k_draw_tri, &draw_tri, &orig_draw_tri, "Rasterizer draw triangle (UI unshift)") ||
      !hook::install(0x5a0f20, k_draw_poly, &draw_poly, &orig_draw_poly, "Rasterizer draw polygon (UI unshift)"))
    return;
  hook::install(0x588290, k_outcode, &outcode_tri, &orig_outcode_tri, "Rasterizer outcodes (UI wide clip)");
  hook::install(0x589f50, k_clip, &clip_tri, &orig_clip_tri, "Rasterizer screen clip (UI wide clip)");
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
  install_ui_clip_hooks();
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
  g_ui_visible.left = LONG(std::floor((0.0f - g_ui_offset) / g_ui_scale));
  g_ui_visible.right = LONG(std::ceil((w - g_ui_offset) / g_ui_scale));
  U9R_LOG("camera: UI scale %.4f offset %.2f, cursor edges %d..%d, full-screen gumps hit %ld..%ld", g_ui_scale,
          g_ui_offset, g_left_trigger, right_trigger, g_ui_visible.left, g_ui_visible.right);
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
  draw_distance::after_camera_load(cam);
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

void trace_cursor() {
  if (config().trace_journal) journal_poll();
  if (!config().trace_cursor) return;
  static int last_x = INT_MIN, last_y = INT_MIN, last_mode = -1, last_msg = INT_MIN;
  static DWORD last_tick = 0;
  int x = *reinterpret_cast<int*>(0x83d3b8), y = *reinterpret_cast<int*>(0x83d3bc);
  int mode = -1;
  auto* app = *reinterpret_cast<uint8_t**>(0x850228);
  if (!IsBadReadPtr(app, 0xcc)) {
    auto* in = *reinterpret_cast<uint8_t**>(app + 0xc8);
    if (!IsBadReadPtr(in, 0xc)) mode = *reinterpret_cast<int*>(in + 8);
  }
  int msg = int(std::floor(g_last_msg_ui_x));
  DWORD now = GetTickCount();
  if ((x != last_x || y != last_y || mode != last_mode || msg != last_msg) && now - last_tick >= 250) {
    U9R_LOG("cursor trace: free %d,%d mode %d msg_ui_x %d | ui tris x %.0f..%.0f (game px, w %d)", x, y, mode, msg,
            g_ui_min_x, g_ui_max_x, g_custom_w);
    for (int i = 0; i < g_ui_caller_count; ++i) {
      const UiCaller& c = g_ui_callers[i];
      U9R_LOG("cursor trace:   %d tris x %.0f..%.0f y %.0f..%.0f from %x %x %x %x %x %x", c.tris, c.x0, c.x1, c.y0,
              c.y1, c.chain[0], c.chain[1], c.chain[2], c.chain[3], c.chain[4], c.chain[5]);
    }
    last_x = x, last_y = y, last_mode = mode, last_msg = msg, last_tick = now;
  }
  g_ui_min_x = 1e9f, g_ui_max_x = -1e9f;
  g_ui_caller_count = 0;
}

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

// HUD belt gump (vtable 0x753590): 0x5ae920(9) = gump table [ui + 0x20 + 9 * 4], ui = [[[0x13259c4] +0x3c]
// [[0x13259c4] +0x60]] + 0xd8 (0x5c3fa0 getter).
void* belt_gump() {
  auto* disp = *reinterpret_cast<uint8_t* const*>(uintptr_t(0x13259c4));
  if (!disp) return nullptr;
  const int slot = *reinterpret_cast<const int*>(disp + 0x60);
  if (slot < 0) return nullptr;
  auto* owner = (*reinterpret_cast<uint8_t** const*>(disp + 0x3c))[slot];
  if (!owner) return nullptr;
  auto* ui = *reinterpret_cast<uint8_t* const*>(owner + 0xd8);
  return ui ? *reinterpret_cast<void* const*>(ui + 0x20 + 9 * 4) : nullptr;
}

}  // namespace u9r::camera
