#include "core/hook.h"

#include <windows.h>

#include <MinHook.h>

#include <cstring>

#include "core/log.h"

namespace u9r::hook {

bool install(uintptr_t addr, const uint8_t* expect, size_t expect_len, void* detour, void** original,
             const char* name) {
  static bool initialized = MH_Initialize() == MH_OK;
  auto* target = reinterpret_cast<void*>(addr);
  if (!initialized || IsBadReadPtr(target, expect_len) || std::memcmp(target, expect, expect_len) != 0) {
    U9R_LOG("hook: %s at %08x skipped (unexpected code)", name, unsigned(addr));
    return false;
  }
  if (MH_CreateHook(target, detour, original) != MH_OK || MH_EnableHook(target) != MH_OK) {
    U9R_LOG("hook: %s at %08x failed", name, unsigned(addr));
    return false;
  }
  U9R_LOG("hook: %s at %08x installed", name, unsigned(addr));
  return true;
}

void write(uintptr_t addr, const void* data, size_t len) {
  auto* target = reinterpret_cast<void*>(addr);
  DWORD old = 0;
  VirtualProtect(target, len, PAGE_EXECUTE_READWRITE, &old);
  std::memcpy(target, data, len);
  VirtualProtect(target, len, old, &old);
  FlushInstructionCache(GetCurrentProcess(), target, len);
}

bool patch(uintptr_t addr, const uint8_t* expect, size_t expect_len, const uint8_t* replace, size_t replace_len,
           const char* name) {
  auto* target = reinterpret_cast<uint8_t*>(addr);
  DWORD old = 0;
  if (IsBadReadPtr(target, expect_len) || std::memcmp(target, expect, expect_len) != 0 ||
      !VirtualProtect(target, replace_len, PAGE_EXECUTE_READWRITE, &old)) {
    U9R_LOG("patch: %s at %08x skipped (unexpected code)", name, unsigned(addr));
    return false;
  }
  std::memcpy(target, replace, replace_len);
  VirtualProtect(target, replace_len, old, &old);
  FlushInstructionCache(GetCurrentProcess(), target, replace_len);
  U9R_LOG("patch: %s at %08x applied", name, unsigned(addr));
  return true;
}

}  // namespace u9r::hook
