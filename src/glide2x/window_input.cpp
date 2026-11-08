#include "glide2x/window_input.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <type_traits>

#include "core/config.h"
#include "core/iat.h"
#include "core/log.h"

namespace u9r::glide {
namespace {

// The game's mouse code assumes a 640x480-style client area (it clamps the cursor to 1..637 x
// 1..477) and does mouse look by reading the cursor and warping it back toward the center every
// event (0x498780). Mapping that onto a bigger window through the real cursor loses precision and
// races with the WM_MOUSEMOVE messages the warps generate (rotation then only advances every other
// frame). Instead the game gets a virtual cursor in game coordinates, moved by raw mouse deltas;
// the real cursor stays clipped inside the window while it is active.
struct State {
  HWND hwnd = nullptr;
  int game_w = 640, game_h = 480;
  RECT view{0, 0, 640, 480};  // Picture rectangle in real client coordinates.
  double x = 320.0, y = 240.0;  // Virtual cursor, game client coordinates.
  RECT clip{0, 0, 640, 480};  // Game client coordinates, exclusive right/bottom.
  bool active = false;
} g;

WNDPROC g_original_wndproc = nullptr;
HWND g_subclassed = nullptr;

using GetCursorPosFn = BOOL(WINAPI*)(LPPOINT);
using SetCursorPosFn = BOOL(WINAPI*)(int, int);
using ClipCursorFn = BOOL(WINAPI*)(const RECT*);
using GetClientRectFn = BOOL(WINAPI*)(HWND, LPRECT);
GetCursorPosFn g_get_cursor_pos = ::GetCursorPos;
SetCursorPosFn g_set_cursor_pos = ::SetCursorPos;
ClipCursorFn g_clip_cursor = ::ClipCursor;
GetClientRectFn g_get_client_rect = ::GetClientRect;

POINT client_origin() {
  POINT o{0, 0};
  ClientToScreen(g.hwnd, &o);
  return o;
}

void clamp_cursor() {
  g.x = std::clamp(g.x, double(g.clip.left), double(g.clip.right) - 1.0);
  g.y = std::clamp(g.y, double(g.clip.top), double(g.clip.bottom) - 1.0);
}

POINT cursor() { return {LONG(std::floor(g.x)), LONG(std::floor(g.y))}; }

// Keeps the real cursor parked inside the picture while the game is active, so clicks land on our
// window and raw deltas keep coming at the screen edges.
void confine_real_cursor(bool on) {
  if (on && g.hwnd) {
    POINT o = client_origin();
    LONG cx = o.x + (g.view.left + g.view.right) / 2, cy = o.y + (g.view.top + g.view.bottom) / 2;
    RECT r{cx, cy, cx + 1, cy + 1};
    g_clip_cursor(&r);
  } else {
    g_clip_cursor(nullptr);
  }
}

BOOL WINAPI hook_GetCursorPos(LPPOINT p) {
  if (!g.hwnd || !p) return g_get_cursor_pos(p);
  POINT o = client_origin(), c = cursor();
  *p = {o.x + c.x, o.y + c.y};
  return TRUE;
}

BOOL WINAPI hook_SetCursorPos(int x, int y) {
  if (!g.hwnd) return g_set_cursor_pos(x, y);
  POINT o = client_origin();
  // Keep the sub-pixel remainder so slow motion is not lost on every recentering warp.
  g.x = (x - o.x) + (g.x - std::floor(g.x));
  g.y = (y - o.y) + (g.y - std::floor(g.y));
  clamp_cursor();
  return TRUE;
}

BOOL WINAPI hook_ClipCursor(const RECT* rc) {
  if (!g.hwnd) return g_clip_cursor(rc);
  if (rc) {
    POINT o = client_origin();
    g.clip.left = std::clamp<LONG>(rc->left - o.x, 0, g.game_w - 1);
    g.clip.top = std::clamp<LONG>(rc->top - o.y, 0, g.game_h - 1);
    g.clip.right = std::clamp<LONG>(rc->right - o.x, g.clip.left + 1, g.game_w);
    g.clip.bottom = std::clamp<LONG>(rc->bottom - o.y, g.clip.top + 1, g.game_h);
  } else {
    g.clip = {0, 0, g.game_w, g.game_h};
  }
  clamp_cursor();
  return TRUE;
}

// Default mode replicates stock nGlide's u9.exe IAT hooks (glide2x_nglide.dll 0x10002630..0x10003080):
// the game window becomes a game_w x game_h "screen" at the origin. ClientToScreen
// is identity, Get{Client,Window}Rect report the game size, the cursor is scaled between the
// picture rectangle and game coordinates, and PeekMessageA rewrites mouse/WM_MOVE/WM_SIZE params.

using ClientToScreenFn = BOOL(WINAPI*)(HWND, LPPOINT);
using GetWindowRectFn = BOOL(WINAPI*)(HWND, LPRECT);
using PeekMessageAFn = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
GetWindowRectFn g_get_window_rect = ::GetWindowRect;
PeekMessageAFn g_peek_message = ::PeekMessageA;

// Game <-> real pixels in integer math. real = round(game * view / game_size) (SetCursorPos) and
// game = floor((real + 0.5) * game_size / view) are exact inverses for any view >= game size, so the
// mouse-look recenter warp reads back as zero motion. With a non-integer scale (e.g. 854 -> 2560)
// a plain floor(real / scale) returned center - 1 and the camera drifted up/left every frame.
LONG game_to_real(LONG v, LONG view, LONG game) { return LONG((2LL * v * view + game) / (2LL * game)); }
LONG real_to_game(LONG v, LONG view, LONG game) {
  long long n = (2LL * v + 1) * game, d = 2LL * view;
  return LONG(n >= 0 ? n / d : -((-n + d - 1) / d));
}

POINT real_client_to_game(LONG x, LONG y) {
  return {real_to_game(x - g.view.left, g.view.right - g.view.left, g.game_w),
          real_to_game(y - g.view.top, g.view.bottom - g.view.top, g.game_h)};
}

BOOL WINAPI ng_GetCursorPos(LPPOINT p) {
  BOOL ok = g_get_cursor_pos(p);
  if (!ok || !p || !g.hwnd) return ok;
  POINT o = client_origin();
  *p = real_client_to_game(p->x - o.x, p->y - o.y);
  return TRUE;
}

BOOL WINAPI ng_SetCursorPos(int x, int y) {
  if (!g.hwnd) return g_set_cursor_pos(x, y);
  POINT o = client_origin();
  return g_set_cursor_pos(o.x + g.view.left + game_to_real(x, g.view.right - g.view.left, g.game_w),
                          o.y + g.view.top + game_to_real(y, g.view.bottom - g.view.top, g.game_h));
}

BOOL WINAPI ng_ClientToScreen(HWND hwnd, LPPOINT p) {
  if (g.hwnd && hwnd == g.hwnd) return p != nullptr;
  return ::ClientToScreen(hwnd, p);
}

BOOL WINAPI ng_GetWindowRect(HWND hwnd, LPRECT rc) {
  if (g.hwnd && hwnd == g.hwnd && rc) {
    *rc = {0, 0, g.game_w, g.game_h};
    return TRUE;
  }
  return g_get_window_rect(hwnd, rc);
}

BOOL WINAPI ng_PeekMessageA(LPMSG msg, HWND hwnd, UINT min, UINT max, UINT remove) {
  BOOL got = g_peek_message(msg, hwnd, min, max, remove);
  if (!got || !msg || !g.hwnd || msg->hwnd != g.hwnd) return got;
  switch (msg->message) {
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK: {
      POINT c = real_client_to_game(GET_X_LPARAM(msg->lParam), GET_Y_LPARAM(msg->lParam));
      msg->lParam = MAKELPARAM(c.x, c.y);
      break;
    }
    case WM_MOUSEWHEEL: {
      POINT o = client_origin();
      POINT c = real_client_to_game(GET_X_LPARAM(msg->lParam) - o.x, GET_Y_LPARAM(msg->lParam) - o.y);
      msg->lParam = MAKELPARAM(c.x, c.y);
      break;
    }
    case WM_MOVE: msg->lParam = 0; break;
    case WM_SIZE: msg->lParam = MAKELPARAM(g.game_w, g.game_h); break;
  }
  return got;
}

// The game sets its window class cursor on every WM_MOUSEMOVE (0x5d87c0) but draws its own
// cursor; under the original fullscreen DirectDraw/Glide setup the system one was never visible.
HCURSOR WINAPI hook_SetCursor(HCURSOR) { return ::SetCursor(nullptr); }

BOOL WINAPI hook_GetClientRect(HWND hwnd, LPRECT rc) {
  if (hwnd && hwnd == g.hwnd && rc) {
    *rc = {0, 0, g.game_w, g.game_h};
    return TRUE;
  }
  return g_get_client_rect(hwnd, rc);
}

LPARAM cursor_lparam() {
  POINT c = cursor();
  return MAKELPARAM(c.x, c.y);
}

void on_raw_input(HRAWINPUT handle) {
  RAWINPUT ri;
  UINT size = sizeof(ri);
  if (GetRawInputData(handle, RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return;
  if (ri.header.dwType != RIM_TYPEMOUSE || (ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) return;
  LONG dx = ri.data.mouse.lLastX, dy = ri.data.mouse.lLastY;
  if (!dx && !dy) return;
  double scale = config().mouse_scale;
  g.x += dx * scale;
  g.y += dy * scale;
  clamp_cursor();
  WPARAM keys = (GetKeyState(VK_LBUTTON) < 0 ? MK_LBUTTON : 0) | (GetKeyState(VK_RBUTTON) < 0 ? MK_RBUTTON : 0) |
                (GetKeyState(VK_MBUTTON) < 0 ? MK_MBUTTON : 0) | (GetKeyState(VK_SHIFT) < 0 ? MK_SHIFT : 0) |
                (GetKeyState(VK_CONTROL) < 0 ? MK_CONTROL : 0);
  PostMessageA(g.hwnd, WM_MOUSEMOVE, keys, cursor_lparam());
}

void set_active(bool active) {
  g.active = active;
  confine_real_cursor(active);
}

LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_INPUT:
      if (g.active) on_raw_input(reinterpret_cast<HRAWINPUT>(lp));
      break;
    case WM_ACTIVATE: set_active(LOWORD(wp) != WA_INACTIVE); break;
    case WM_DESTROY: set_active(false); break;
    case WM_SETCURSOR:
      // The game draws its own cursor.
      if (LOWORD(lp) == HTCLIENT) {
        SetCursor(nullptr);
        return TRUE;
      }
      break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK: lp = cursor_lparam(); break;
    case WM_MOUSEWHEEL: {
      POINT o = client_origin(), c = cursor();
      lp = MAKELPARAM(o.x + c.x, o.y + c.y);
      break;
    }
  }
  return CallWindowProcA(g_original_wndproc, hwnd, msg, wp, lp);
}

void patch_imports() {
  static bool done = false;
  if (done) return;
  done = true;
  HMODULE exe = GetModuleHandleW(nullptr);
  if (!patch_iat(exe, "USER32.dll", "SetCursor", reinterpret_cast<void*>(&hook_SetCursor))) {
    U9R_LOG("input: u9.exe does not import SetCursor");
  }
  auto patch = [&](const char* name, void* hook, auto& original) {
    if (void* o = patch_iat(exe, "USER32.dll", name, hook)) {
      original = reinterpret_cast<std::remove_reference_t<decltype(original)>>(o);
    } else {
      U9R_LOG("input: u9.exe does not import %s", name);
    }
  };
  if (!config().virtual_cursor) {
    ClientToScreenFn unused = nullptr;  // u9.exe does not import ScreenToClient
    patch("GetCursorPos", reinterpret_cast<void*>(&ng_GetCursorPos), g_get_cursor_pos);
    patch("SetCursorPos", reinterpret_cast<void*>(&ng_SetCursorPos), g_set_cursor_pos);
    patch("ClientToScreen", reinterpret_cast<void*>(&ng_ClientToScreen), unused);
    patch("GetClientRect", reinterpret_cast<void*>(&hook_GetClientRect), g_get_client_rect);
    patch("GetWindowRect", reinterpret_cast<void*>(&ng_GetWindowRect), g_get_window_rect);
    patch("PeekMessageA", reinterpret_cast<void*>(&ng_PeekMessageA), g_peek_message);
    return;
  }
  patch("GetCursorPos", reinterpret_cast<void*>(&hook_GetCursorPos), g_get_cursor_pos);
  patch("SetCursorPos", reinterpret_cast<void*>(&hook_SetCursorPos), g_set_cursor_pos);
  patch("ClipCursor", reinterpret_cast<void*>(&hook_ClipCursor), g_clip_cursor);
  patch("GetClientRect", reinterpret_cast<void*>(&hook_GetClientRect), g_get_client_rect);
}

}  // namespace

void set_input_mapping(HWND hwnd, int game_w, int game_h, const RECT& view) {
  patch_imports();
  ::SetCursor(nullptr);
  // Like stock nGlide; DefWindowProc's WM_SETCURSOR would otherwise restore the class arrow.
  while (ShowCursor(FALSE) >= 0) {
  }
  g.hwnd = hwnd;
  g.game_w = game_w;
  g.game_h = game_h;
  g.view = view;
  if (!config().virtual_cursor) {
    U9R_LOG("input: nGlide-style mapping %dx%d -> (%ld,%ld)-(%ld,%ld)", game_w, game_h, view.left, view.top, view.right,
            view.bottom);
    return;
  }
  g.clip = {0, 0, game_w, game_h};
  clamp_cursor();
  if (hwnd != g_subclassed) {
    // ANSI on purpose: the game's window is created with CreateWindowExA.
    g_original_wndproc =
        reinterpret_cast<WNDPROC>(SetWindowLongPtrA(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&wndproc)));
    g_subclassed = hwnd;
    RAWINPUTDEVICE rid{0x01, 0x02, 0, hwnd};  // Generic desktop / mouse
    if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) {
      U9R_LOG("input: RegisterRawInputDevices failed (%lu)", GetLastError());
    }
  }
  set_active(GetForegroundWindow() == hwnd);
  U9R_LOG("input: virtual cursor %dx%d, picture at (%ld,%ld)-(%ld,%ld), mouse scale %.2f", game_w, game_h, view.left,
          view.top, view.right, view.bottom, config().mouse_scale);
}

}  // namespace u9r::glide
