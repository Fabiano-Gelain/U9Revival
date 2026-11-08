#include "glide2x/proxy.h"

#include <windows.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/log.h"

// Each export is a naked thunk: count the call, make sure the real DLL is loaded, then jump to the
// real entry point with the caller's stack untouched. This needs no knowledge of the signatures.
// Only the argument byte count matters: dllexport of an extern "C" __stdcall function exports the
// decorated name (_grBufferSwap@4) that callers look up; .def files and /EXPORT strip the "@N".
#define GLIDE_ARGS_0 void
#define GLIDE_ARGS_4 int
#define GLIDE_ARGS_8 int, int
#define GLIDE_ARGS_12 GLIDE_ARGS_8, int
#define GLIDE_ARGS_16 GLIDE_ARGS_8, GLIDE_ARGS_8
#define GLIDE_ARGS_20 GLIDE_ARGS_16, int
#define GLIDE_ARGS_24 GLIDE_ARGS_16, GLIDE_ARGS_8
#define GLIDE_ARGS_28 GLIDE_ARGS_24, int
#define GLIDE_ARGS_32 GLIDE_ARGS_16, GLIDE_ARGS_16
#define GLIDE_ARGS_40 GLIDE_ARGS_32, GLIDE_ARGS_8
#define GLIDE_ARGS_48 GLIDE_ARGS_32, GLIDE_ARGS_16
#define GLIDE_ARGS_60 GLIDE_ARGS_48, GLIDE_ARGS_12
#define GLIDE_ARGS_64 GLIDE_ARGS_32, GLIDE_ARGS_32

extern "C" {
#define GLIDE_EXPORT(name, bytes) \
  void* g_real_##name;            \
  unsigned long g_count_##name;
#include "glide2x/glide_exports.inc"
#undef GLIDE_EXPORT

void __cdecl u9r_ensure_resolved();

#define GLIDE_EXPORT(name, bytes)                                                \
  __declspec(dllexport, naked) void __stdcall name(GLIDE_ARGS_##bytes) {         \
    __asm {                                                                      \
      __asm inc dword ptr g_count_##name                                         \
      __asm pushad                                                               \
      __asm call u9r_ensure_resolved                                             \
      __asm popad                                                                \
      __asm jmp dword ptr g_real_##name                                          \
    }                                                                            \
  }
#include "glide2x/glide_exports.inc"
#undef GLIDE_EXPORT
}

namespace u9r::glide {
namespace {

struct Entry {
  const char* decorated;
  const char* name;
  void** real;
  unsigned long* count;
  unsigned long last = 0;
};

Entry g_entries[] = {
#define GLIDE_EXPORT(name, bytes) {"_" #name "@" #bytes, #name, &g_real_##name, &g_count_##name},
#include "glide2x/glide_exports.inc"
#undef GLIDE_EXPORT
};

HMODULE g_self = nullptr;
std::once_flag g_resolve_once;

using BufferSwapFn = void(__stdcall*)(int);
BufferSwapFn g_real_buffer_swap = nullptr;

struct FrameStats {
  LARGE_INTEGER freq{};
  LARGE_INTEGER window_start{};
  LARGE_INTEGER last_swap{};
  unsigned frames = 0;
  double max_frame_ms = 0.0;
} g_stats;

void report(double window_s) {
  std::vector<std::pair<unsigned long, const char*>> deltas;
  for (Entry& e : g_entries) {
    unsigned long now = *e.count;
    if (now != e.last) deltas.emplace_back(now - e.last, e.name);
    e.last = now;
  }
  std::sort(deltas.begin(), deltas.end(), [](auto& a, auto& b) { return a.first > b.first; });

  U9R_LOG("glide: %u frames in %.1fs, avg %.2f ms (%.1f fps), worst %.2f ms", g_stats.frames, window_s,
          1000.0 * window_s / g_stats.frames, g_stats.frames / window_s, g_stats.max_frame_ms);
  for (auto& [calls, name] : deltas) {
    U9R_LOG("  %-32s %10.1f/frame", name, double(calls) / g_stats.frames);
  }
}

void on_frame() {
  const Config& cfg = config();
  if (!cfg.trace_glide) return;

  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  if (g_stats.frames == 0 && g_stats.window_start.QuadPart == 0) {
    QueryPerformanceFrequency(&g_stats.freq);
    g_stats.window_start = g_stats.last_swap = now;
    for (Entry& e : g_entries) e.last = *e.count;
    return;
  }

  double frame_ms = 1000.0 * double(now.QuadPart - g_stats.last_swap.QuadPart) / g_stats.freq.QuadPart;
  g_stats.last_swap = now;
  g_stats.max_frame_ms = std::max(g_stats.max_frame_ms, frame_ms);
  ++g_stats.frames;

  double window_s = double(now.QuadPart - g_stats.window_start.QuadPart) / g_stats.freq.QuadPart;
  if (window_s >= cfg.trace_interval_s) {
    report(window_s);
    g_stats.window_start = now;
    g_stats.frames = 0;
    g_stats.max_frame_ms = 0.0;
  }
}

void __stdcall buffer_swap_hook(int swap_interval) {
  on_frame();
  g_real_buffer_swap(swap_interval);
}

void resolve() {
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(g_self, path, MAX_PATH);
  if (wchar_t* slash = wcsrchr(path, L'\\')) slash[1] = L'\0';
  std::wstring full = std::wstring(path) + config().real_glide;

  HMODULE real = LoadLibraryW(full.c_str());
  if (!real) {
    U9R_LOG("glide: cannot load %ls (error %lu)", full.c_str(), GetLastError());
    MessageBoxW(nullptr, (L"U9Remaster: cannot load " + full).c_str(), L"U9Remaster", MB_ICONERROR);
    ExitProcess(1);
  }

  int missing = 0;
  for (Entry& e : g_entries) {
    *e.real = reinterpret_cast<void*>(GetProcAddress(real, e.decorated));
    if (!*e.real) {
      U9R_LOG("glide: %ls lacks %s", full.c_str(), e.decorated);
      ++missing;
    }
  }
  g_real_buffer_swap = reinterpret_cast<BufferSwapFn>(g_real_grBufferSwap);
  if (g_real_buffer_swap) g_real_grBufferSwap = reinterpret_cast<void*>(&buffer_swap_hook);

  U9R_LOG("glide: forwarding to %ls, %d/%d exports resolved", full.c_str(),
          int(std::size(g_entries)) - missing, int(std::size(g_entries)));
}

} // namespace

void set_module(HMODULE self) { g_self = self; }

} // namespace u9r::glide

extern "C" void __cdecl u9r_ensure_resolved() { std::call_once(u9r::glide::g_resolve_once, u9r::glide::resolve); }
