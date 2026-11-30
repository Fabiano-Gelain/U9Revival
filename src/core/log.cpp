#include "core/log.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace u9r::log {
namespace {
std::FILE* g_file = nullptr;
std::mutex g_mutex;
} // namespace

void init() {
  std::lock_guard lock(g_mutex);
  if (g_file) return;

  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (wchar_t* slash = wcsrchr(path, L'\\')) {
    // The pre-rename log (U9Remaster) is stale once ours is written.
    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"u9remaster.log");
    DeleteFileW(path);
    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"u9revival.log");
  }
  _wfopen_s(&g_file, path, L"w");
}

void shutdown() {
  std::lock_guard lock(g_mutex);
  if (g_file) std::fclose(g_file);
  g_file = nullptr;
}

void write(const char* fmt, ...) {
  std::lock_guard lock(g_mutex);
  if (!g_file) return;
  std::fprintf(g_file, "[%10lu] ", GetTickCount());
  va_list args;
  va_start(args, fmt);
  std::vfprintf(g_file, fmt, args);
  va_end(args);
  std::fputc('\n', g_file);
  std::fflush(g_file);
}

} // namespace u9r::log
