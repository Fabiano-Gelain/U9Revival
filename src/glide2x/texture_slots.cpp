#include "glide2x/texture_slots.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

namespace u9r::texture_slots {
namespace {

// Texture manager ctor 0x5ab9e0 (thiscall, 1 arg) splits the reported TMU memory into equal slot
// counts for 14 size classes (515088 bytes per set of one slot each) and takes one 56-byte node per
// slot from an embedded pool of 0x800 (object +0x8118, free list head +0x24118). Only the ctor
// touches the pool base; everything else goes through the free list, so the pool can live outside.
constexpr uint32_t kNodes = 0x8000;
constexpr uint32_t kNodeSize = 0x38;
constexpr uint32_t kSetBytes = 515088;

uint8_t* g_pool = nullptr;  // Read by the patched ctor ("mov edx, [g_pool]").
bool g_patched = false;

using CtorFn = void*(__fastcall*)(void*, void*, int);
CtorFn orig_ctor = nullptr;

// The manager is recreated on rasterizer re-init (0x5a01ab, 0x5a166d) after the old one is destroyed;
// each instance gets its own pool. The old pool is not freed (the dtor is not hooked; ~1.8 MB per re-init).
void* __fastcall ctor(void* self, void* edx, int arg) {
  g_pool = static_cast<uint8_t*>(VirtualAlloc(nullptr, kNodes * kNodeSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  return orig_ctor(self, edx, arg);
}

}  // namespace

void install() {
  if (config().texture_memory_mb <= 32) return;
  static const uint8_t k_ctor[] = {0x6a, 0xff, 0x68, 0x52, 0x20, 0x73, 0x00, 0x64};
  static const uint8_t k_base[] = {0x8d, 0x96, 0x18, 0x81, 0x00, 0x00};  // lea edx, [esi+0x8118]
  static const uint8_t k_count[] = {0xba, 0x00, 0x08, 0x00, 0x00};       // mov edx, 0x800
  uint8_t base_new[6] = {0x8b, 0x15};                                      // mov edx, [g_pool]
  const uint32_t pool_addr = uint32_t(reinterpret_cast<uintptr_t>(&g_pool));
  memcpy(base_new + 2, &pool_addr, 4);
  uint8_t count_new[5] = {0xba};
  memcpy(count_new + 1, &kNodes, 4);
  // The ctor's own "rep stosd" still clears the first 0x1c000 bytes at the new base; harmless.
  if (!hook::install(0x5ab9e0, k_ctor, &ctor, &orig_ctor, "TextureManager ctor (node pool)")) return;
  if (!hook::patch(0x5aba3b, k_base, base_new, "TextureManager node pool base")) return;
  g_patched = hook::patch(0x5abaa0, k_count, count_new, "TextureManager node pool size");
  if (g_patched) {
    const int mb = memory_mb();
    U9R_LOG("texture slots: %d MB/TMU -> %u slots per size class (pool %u nodes)", mb,
            unsigned(2ull * mb * 1048576 / kSetBytes), kNodes);
  }
}

int memory_mb() {
  const int mb = config().texture_memory_mb;
  return g_patched ? mb : std::min(mb, 32);
}

}  // namespace u9r::texture_slots
