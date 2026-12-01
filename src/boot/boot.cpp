#include "boot/boot.h"

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace u9r::boot {
namespace {

HANDLE g_log = INVALID_HANDLE_VALUE;
CRITICAL_SECTION g_log_lock;

}  // namespace

void log(const char* fmt, ...) {
  if (g_log == INVALID_HANDLE_VALUE) return;
  char line[1024];
  int n = std::snprintf(line, sizeof(line), "[%10lu] ", GetTickCount());
  va_list args;
  va_start(args, fmt);
  const int m = std::vsnprintf(line + n, sizeof(line) - n - 2, fmt, args);
  va_end(args);
  n = m < 0 ? n : (std::min)(n + m, int(sizeof(line)) - 3);
  line[n++] = '\r';
  line[n++] = '\n';
  EnterCriticalSection(&g_log_lock);
  DWORD put = 0;
  WriteFile(g_log, line, DWORD(n), &put, nullptr);
  LeaveCriticalSection(&g_log_lock);
}

}  // namespace u9r::boot

// Imported by ordinal from u9_laa.exe; never called. The import is what loads this DLL.
extern "C" void u9r_boot() {}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  if (reason != DLL_PROCESS_ATTACH) return TRUE;
  DisableThreadLibraryCalls(module);
  char dir[MAX_PATH];
  if (!GetModuleFileNameA(module, dir, MAX_PATH)) return TRUE;
  if (char* slash = std::strrchr(dir, '\\')) *slash = 0;
  InitializeCriticalSection(&u9r::boot::g_log_lock);
  char path[MAX_PATH + 32];
  std::snprintf(path, sizeof(path), "%s\\u9revival_boot.log", dir);
  u9r::boot::g_log = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  std::snprintf(path, sizeof(path), "%s\\u9revival.ini", dir);
  // Off only when the INI says so; the launcher writes [Game] CommunityPatch.
  if (GetPrivateProfileIntA("Game", "CommunityPatch", 1, path) != 0)
    u9r::boot::community_patch::install(dir, GetPrivateProfileIntA("Debug", "TraceFileOpens", 0, path) != 0);
  else
    u9r::boot::log("community patch: off ([Game] CommunityPatch=0)");
  return TRUE;
}
