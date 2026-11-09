#include "glide2x/lighting_budget.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/frame_trace.h"
#include "glide2x/renderer.h"

// 0x4d7360 (per drawn object, lighting object 0x8515f0 in esi) walks the object's geometries; each
// has a lighting cache (edi): +0 flags (bit 0 dirty, bit 1 lit at least once), +4 frame of the last
// relight. Its gate lets a dirty geometry through when (frame+1) % interval == 0 or the per-frame
// budget (+0x8c, 0 in practice) is not used up (+0x88 accumulates 0x4d8d10's return), so a global
// light change (every ~6 s in town) relights ~1000 geometries in the next such frame (RE_NOTES M6).
// At 0x4d76c4, just past the gate, geometry that was lit before now also needs room in our own
// per-frame budget; otherwise it takes the engine's skip exit (0x4d774c), which leaves the cache
// dirty so it is retried next frame. Never-lit geometry always passes (its colors are not valid yet).
namespace u9r::lighting_budget {
namespace {

uint32_t g_relight_body = 0x4d76c9;  // jne 0x4d76ea, after the replaced mov/test.
uint32_t g_skip = 0x4d774c;

uint32_t g_frame = ~0u;
int g_used_at_frame_start = 0;
int g_deferred = 0;
uint64_t g_deferred_total = 0;
DWORD g_last_log = 0;

// stdcall from the stub; lighting = esi (the engine's lighting object).
bool __stdcall allow(const uint8_t* lighting) {
  const int used = *reinterpret_cast<const int*>(lighting + 0x88);
  const uint32_t frame = glide::renderer().frame_index();
  if (frame != g_frame) {
    g_frame = frame;
    g_used_at_frame_start = used;
  }
  if (used - g_used_at_frame_start < config().lighting_budget) return true;
  ++g_deferred_total;
  if (frame_trace::enabled()) frame_trace::count_light_deferred();
  const DWORD t = GetTickCount();
  if (t - g_last_log > 10000) {
    g_last_log = t;
    U9R_LOG("lighting budget: %llu relights deferred so far", g_deferred_total);
  }
  return false;
}

__declspec(naked) void gate_stub() {
  __asm {
    test byte ptr [edi], 2
    jz relight
    push eax
    push ecx
    push edx
    push esi
    call allow
    test al, al
    pop edx
    pop ecx
    pop eax
    jz defer
  relight:
    mov eax, [ebp - 0x1c]
    test eax, eax
    jmp dword ptr [g_relight_body]
  defer:
    jmp dword ptr [g_skip]
  }
}

}  // namespace

void install() {
  if (config().lighting_budget <= 0) return;
  static const uint8_t k_gate_end[] = {0x8b, 0x45, 0xe4, 0x85, 0xc0};  // mov eax, [ebp-0x1c]; test eax, eax
  uint8_t jmp[5] = {0xe9};
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&gate_stub) - (0x4d76c4 + 5));
  memcpy(jmp + 1, &rel, 4);
  if (hook::patch(0x4d76c4, k_gate_end, jmp, "lighting budget gate (0x4d76c4)"))
    U9R_LOG("lighting budget: %d units per frame for already-lit geometry", config().lighting_budget);
}

}  // namespace u9r::lighting_budget
