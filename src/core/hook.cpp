#include "core/hook.h"

#include <windows.h>

#include <MinHook.h>

#include <cstring>

#include "core/log.h"

namespace u9r::hook {

// One MinHook initialization for every installer: a second MH_Initialize returns
// MH_ERROR_ALREADY_INITIALIZED, which once made every u9.exe hook skip itself when MemoryMap's
// install_api ran first (2026-11-17).
bool ready() {
  static const bool ok = [] {
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) U9R_LOG("hook: MH_Initialize failed (%d)", int(st));
    return st == MH_OK || st == MH_ERROR_ALREADY_INITIALIZED;
  }();
  return ok;
}

bool install(uintptr_t addr, const uint8_t* expect, size_t expect_len, void* detour, void** original,
             const char* name) {
  auto* target = reinterpret_cast<void*>(addr);
  if (!ready()) {
    U9R_LOG("hook: %s at %08x skipped (MinHook not initialized)", name, unsigned(addr));
    return false;
  }
  if (IsBadReadPtr(target, expect_len) || std::memcmp(target, expect, expect_len) != 0) {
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

bool install_api(void* target, void* detour, void** original, const char* name) {
  if (!ready() || !target || MH_CreateHook(target, detour, original) != MH_OK || MH_EnableHook(target) != MH_OK) {
    U9R_LOG("hook: %s failed", name);
    return false;
  }
  U9R_LOG("hook: %s installed", name);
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
