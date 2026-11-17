#include "glide2x/lighting_budget.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <intrin.h>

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

uint32_t g_new = 0, g_lit = 0, g_held = 0;  // TraceLighting counts since the last log line.
DWORD g_trace_tick = 0;

void trace_log() {
  const DWORD t = GetTickCount();
  if (t - g_trace_tick < 1000) return;
  if (g_trace_tick) U9R_LOG("lighting: 1 s: relit never-lit %u, relit lit %u, deferred %u", g_new, g_lit, g_held);
  g_trace_tick = t;
  g_new = g_lit = g_held = 0;
}

// stdcall from the stub for every geometry past the engine's gate; lighting = esi (the engine's
// lighting object), lit = geometry cache +0 bit 1 (lit at least once).
bool __stdcall allow(const uint8_t* lighting, uint32_t lit) {
  const bool trace = config().trace_lighting;
  if (trace) trace_log();
  if (!lit) {
    if (trace) ++g_new;
    return true;
  }
  if (config().lighting_budget <= 0) {
    if (trace) ++g_lit;
    return true;
  }
  const int used = *reinterpret_cast<const int*>(lighting + 0x88);
  const uint32_t frame = glide::renderer().frame_index();
  if (frame != g_frame) {
    g_frame = frame;
    g_used_at_frame_start = used;
  }
  if (used - g_used_at_frame_start < config().lighting_budget) {
    if (trace) ++g_lit;
    return true;
  }
  if (trace) ++g_held;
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
    push eax
    push ecx
    push edx
    movzx eax, byte ptr [edi]
    and eax, 2
    push eax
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


// TraceLighting, lamp diagnosis (2026-11-16): switching a lamp on cleared the "lit once" bit of ~75
// meshes in the broken save but of none in the working one, so the calls that dirty meshes after a
// light change are logged with their arguments and caller. 0x4d7ec0 thiscall(lighting, light, a,
// flags) ret 0xc dirties objects in the light's range; 0x4d7d50 (a, flags) ret 8 every listed object;
// 0x4d80a0 (object, flags) ret 8 one object (flags bit 0 zero the relight frame, bit 1 clear lit once).
using DirtyLightFn = void(__fastcall*)(void* lighting, void* edx, const uint8_t* light, int a, uint32_t flags);
using DirtyAllFn = void(__fastcall*)(void* ecx, void* edx, int a, uint32_t flags);
using DirtyObjFn = void(__fastcall*)(void* ecx, void* edx, const uint8_t* obj, uint32_t flags);
DirtyLightFn orig_dirty_light;
DirtyAllFn orig_dirty_all;
DirtyObjFn orig_dirty_obj;
DWORD g_obj_window = 0;
int g_obj_calls = 0, g_obj_logged = 0;

void __fastcall dirty_light(void* lighting, void* edx, const uint8_t* light, int a, uint32_t flags) {
  const void* ret = _ReturnAddress();
  if (light) {
    const float* p = reinterpret_cast<const float*>(light + 0xc);
    U9R_LOG("dirty by light (0x4d7ec0) from %p: light %p flags %08x rgb %u %u %u pos %.0f %.0f %.0f range %.0f, a %d, "
            "flags %x", ret, light, *reinterpret_cast<const uint32_t*>(light), light[8], light[9], light[10], p[0], p[1],
            p[2], *reinterpret_cast<const float*>(light + 0x28), a, flags);
  }
  orig_dirty_light(lighting, edx, light, a, flags);
}

void __fastcall dirty_all(void* ecx, void* edx, int a, uint32_t flags) {
  U9R_LOG("dirty all (0x4d7d50) from %p: a %d, flags %x", _ReturnAddress(), a, flags);
  orig_dirty_all(ecx, edx, a, flags);
}

void __fastcall dirty_obj(void* ecx, void* edx, const uint8_t* obj, uint32_t flags) {
  const DWORD t = GetTickCount();
  if (t - g_obj_window > 1000) {
    if (g_obj_calls) U9R_LOG("dirty object (0x4d80a0): %d calls in the last second", g_obj_calls);
    g_obj_window = t;
    g_obj_calls = 0;
    g_obj_logged = 0;
  }
  ++g_obj_calls;
  if (obj && g_obj_logged++ < 6) {
    const float* p = reinterpret_cast<const float*>(obj + 0x1bc);
    U9R_LOG("dirty object (0x4d80a0) from %p: object %p at %.0f %.0f %.0f, flags %x", _ReturnAddress(), obj, p[0], p[1],
            p[2], flags);
  }
  orig_dirty_obj(ecx, edx, obj, flags);
}

}  // namespace

void install() {
  if (config().trace_lighting) {
    static const uint8_t k_seh[] = {0x6a, 0xff, 0x68};  // push -1; push <handler>
    hook::install(0x4d7ec0, k_seh, &dirty_light, &orig_dirty_light, "dirty by light (0x4d7ec0, trace)");
    hook::install(0x4d7d50, k_seh, &dirty_all, &orig_dirty_all, "dirty all (0x4d7d50, trace)");
    static const uint8_t k_obj[] = {0x8b, 0x44, 0x24, 0x04, 0x56};  // mov eax, [esp+4]; push esi
    hook::install(0x4d80a0, k_obj, &dirty_obj, &orig_dirty_obj, "dirty object (0x4d80a0, trace)");
  }
  if (config().lighting_budget <= 0 && !config().trace_lighting) return;
  static const uint8_t k_gate_end[] = {0x8b, 0x45, 0xe4, 0x85, 0xc0};  // mov eax, [ebp-0x1c]; test eax, eax
  uint8_t jmp[5] = {0xe9};
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&gate_stub) - (0x4d76c4 + 5));
  memcpy(jmp + 1, &rel, 4);
  if (hook::patch(0x4d76c4, k_gate_end, jmp, "lighting budget gate (0x4d76c4)"))
    U9R_LOG("lighting budget: %d units per frame for already-lit geometry", config().lighting_budget);
}

}  // namespace u9r::lighting_budget
