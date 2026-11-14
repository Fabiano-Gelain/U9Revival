#include "glide2x/input_trace.h"

#include <windows.h>
#include <intrin.h>
#include <windowsx.h>

#include <cstdarg>
#include <cstdio>
#include <string>

#include "core/config.h"
#include "core/iat.h"
#include "core/log.h"
#include "glide2x/strafe.h"
#include "glide2x/window_input.h"

namespace u9r::glide {
namespace {

constexpr unsigned kMaxLines = 20000;

using GetCursorPosFn = BOOL(WINAPI*)(LPPOINT);
using SetCursorPosFn = BOOL(WINAPI*)(int, int);
using PeekMessageAFn = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
GetCursorPosFn g_next_get = nullptr;
SetCursorPosFn g_next_set = nullptr;
PeekMessageAFn g_next_peek = nullptr;

unsigned g_frame = 0;
unsigned g_lines = 0;
LARGE_INTEGER g_freq{}, g_start{};

double now_ms() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return 1000.0 * double(t.QuadPart - g_start.QuadPart) / double(g_freq.QuadPart);
}

// Buffered and written every 120 frames: a file write per event would disturb the timing traced.
std::string g_buf;

void append(const char* fmt, ...) {
  if (g_lines >= kMaxLines) return;
  ++g_lines;
  char line[256];
  int n = std::snprintf(line, sizeof(line), "in f=%u t=%.2f ", g_frame, now_ms());
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(line + n, sizeof(line) - n, fmt, args);
  va_end(args);
  g_buf += line;
  g_buf += '\n';
}

#define TRACE(...) append(__VA_ARGS__)

BOOL WINAPI trace_GetCursorPos(LPPOINT p) {
  POINT real{};
  GetCursorPos(&real);  // Our own import: the unhooked system cursor.
  BOOL ok = g_next_get(p);
  if (p) TRACE("get %ld,%ld real %ld,%ld", p->x, p->y, real.x, real.y);
  return ok;
}

BOOL WINAPI trace_SetCursorPos(int x, int y) {
  note_set_cursor_caller(reinterpret_cast<uintptr_t>(_ReturnAddress()));
  BOOL ok = g_next_set(x, y);
  note_set_cursor_caller(0);
  POINT real{};
  GetCursorPos(&real);
  TRACE("set %d,%d real %ld,%ld", x, y, real.x, real.y);
  return ok;
}

BOOL WINAPI trace_PeekMessageA(LPMSG msg, HWND hwnd, UINT min, UINT max, UINT remove) {
  BOOL got = g_next_peek(msg, hwnd, min, max, remove);
  if (got && msg && msg->message >= WM_KEYDOWN && msg->message <= WM_SYSKEYUP && msg->message != WM_CHAR &&
      msg->message != WM_DEADCHAR) {
    TRACE("kmsg %04x vk %02x lp %08lx remove %u", msg->message, unsigned(msg->wParam), unsigned(msg->lParam), remove);
  }
  if (got && msg && msg->message >= WM_MOUSEFIRST && msg->message <= WM_MOUSELAST) {
    TRACE("msg %04x %d,%d time %lu remove %u", msg->message, GET_X_LPARAM(msg->lParam), GET_Y_LPARAM(msg->lParam),
          msg->time, remove);
  }
  return got;
}

}  // namespace

void input_trace_note(const char* fmt, ...) {
  if (g_frame == 0 || g_lines >= kMaxLines) return;
  char text[200];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(text, sizeof(text), fmt, args);
  va_end(args);
  TRACE("%s", text);
}

void input_trace_on_swap() {
  if (!config().trace_input) return;
  if (g_frame == 0) {
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_start);
    HMODULE exe = GetModuleHandleW(nullptr);
    g_next_get = reinterpret_cast<GetCursorPosFn>(
        patch_iat(exe, "USER32.dll", "GetCursorPos", reinterpret_cast<void*>(&trace_GetCursorPos)));
    g_next_set = reinterpret_cast<SetCursorPosFn>(
        patch_iat(exe, "USER32.dll", "SetCursorPos", reinterpret_cast<void*>(&trace_SetCursorPos)));
    g_next_peek = reinterpret_cast<PeekMessageAFn>(
        patch_iat(exe, "USER32.dll", "PeekMessageA", reinterpret_cast<void*>(&trace_PeekMessageA)));
    U9R_LOG("input trace: installed (get=%p set=%p peek=%p)", g_next_get, g_next_set, g_next_peek);
  }
  ++g_frame;
  TRACE("swap");
  strafe::trace_frame();
  if (g_frame % 120 == 0 && !g_buf.empty()) {
    U9R_LOG("input trace block\n%s", g_buf.c_str());
    g_buf.clear();
  }
}

}  // namespace u9r::glide
