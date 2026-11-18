#pragma once

#include <cstddef>
#include <cstdint>

namespace u9r::hook {

// Detours the u9.exe function at addr (fixed image base, no ASLR) after checking that its first
// bytes match `expect`, so a different u9.exe build is left untouched. Returns false on mismatch.
bool install(uintptr_t addr, const uint8_t* expect, size_t expect_len, void* detour, void** original,
             const char* name);

// Detours a system DLL export (no byte check: its code differs between Windows builds).
bool install_api(void* target, void* detour, void** original, const char* name);

// Overwrites code at addr with `replace` after checking it holds `expect`.
bool patch(uintptr_t addr, const uint8_t* expect, size_t expect_len, const uint8_t* replace, size_t replace_len,
           const char* name);

// Overwrites code at addr without checking (for immediates of an already verified patch site).
void write(uintptr_t addr, const void* data, size_t len);

template <size_t N, size_t M>
bool patch(uintptr_t addr, const uint8_t (&expect)[N], const uint8_t (&replace)[M], const char* name) {
  return patch(addr, expect, N, replace, M, name);
}

template <class F, size_t N>
bool install(uintptr_t addr, const uint8_t (&expect)[N], F* detour, F** original, const char* name) {
  return install(addr, expect, N, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original), name);
}

}  // namespace u9r::hook
