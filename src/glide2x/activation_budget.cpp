#include "glide2x/activation_budget.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/frame_trace.h"
#include "glide2x/renderer.h"

// Dialog camera switches bring 60-140 cells back into the visible set at once. They return as
// inactive nodes, and every awake actor standing in one runs its movement step (0x57cf11, virtual
// +0x180 = 0x580d60 ground probe), which resolves the floor object under it (0x4c4e40 -> 0x4ceb30).
// The object has no instance while its cell is inactive, so 0x4ceb30 activates the whole cell
// (0x570270: ~28 objects, appearance builds, collision inserts, scripts, ~0.1 ms per object):
// 100-400 ms frames (RE_NOTES M6, 82% of dialog activations). When the cell has no node in the
// current set, 0x4ceb30 already returns 0 in u9.exe: the probe reports no floor and the step fails
// ("isBadHeight"/"too high"), the actor stays where it is and probes again on its next step. Cells
// within stock range of the camera always activate; beyond it, once this frame's activations have
// used ActivationBudgetMs, the probe takes that same path and the cell activates on a later frame.
// Refuted as a fix (opt-in only): a failed step makes the actor's caller (0x57d480-0x57d730) retry
// the step at offset positions and then force-place it (0x4c3c10 -> 0x4bff80 -> 0x568950 box
// query), which activates the same cells through 0x573480; dialog frames > 100 ms went 12 -> 17.
namespace u9r::activation_budget {
namespace {

constexpr int kNearCells = 5;  // Stock far distance 5000 (0x4fb840) in 1024-unit cells.
constexpr uintptr_t kActivate = 0x570270;  // thiscall(set node)
uint32_t g_activated = 0x4cec91;  // Sets cell +0x1c bit 2 and reads the resolved instance.
uint32_t g_skipped = 0x4cecaa;    // Branch taken when the cell has no node in the current set.

const uint8_t* g_requester = nullptr;
uint32_t g_requester_ret = 0;

int64_t g_budget = 0;  // QPC ticks.
uint32_t g_frame = ~0u;
int64_t g_spent = 0;
uint64_t g_deferred = 0, g_allowed_far = 0;
DWORD g_log = 0;

__declspec(naked) void requester_thunk() {
  __asm {
    mov g_requester, ecx
    pop g_requester_ret
    call dword ptr [edx + 0x180]
    mov g_requester, 0
    jmp g_requester_ret
  }
}

int64_t now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

bool near_camera(const uint8_t* node) {
  const auto* holder = *reinterpret_cast<const uint8_t* const*>(0x850228);
  const auto* cam = holder ? *reinterpret_cast<const uint8_t* const*>(holder + 0xbc) : nullptr;
  if (!cam) return true;
  const int cx = int(*reinterpret_cast<const float*>(cam + 0xc4)) >> 10;
  const int cy = int(*reinterpret_cast<const float*>(cam + 0xc8)) >> 10;
  const int x = *reinterpret_cast<const int*>(node + 0xc);
  const int y = *reinterpret_cast<const int*>(node + 0x10);
  return std::max(std::abs(x - cx), std::abs(y - cy)) <= kNearCells;
}

void log_counts() {
  const DWORD t = GetTickCount();
  if (t - g_log < 10000) return;
  g_log = t;
  U9R_LOG("activation budget: far probe activations %llu, deferred %llu", g_allowed_far, g_deferred);
}

// Returns 0 when the activation is deferred.
int __cdecl activate(uint8_t* node) {
  const uint32_t frame = glide::renderer().frame_index();
  if (frame != g_frame) {
    g_frame = frame;
    g_spent = 0;
  }
  if (g_budget > 0 && g_requester && !near_camera(node)) {
    if (g_spent >= g_budget) {
      ++g_deferred;
      if (frame_trace::enabled()) frame_trace::count_activation_deferred();
      log_counts();
      return 0;
    }
    ++g_allowed_far;
  }
  const int64_t t0 = now();
  reinterpret_cast<void(__fastcall*)(void*)>(kActivate)(node);
  g_spent += now() - t0;
  return 1;
}

__declspec(naked) void activate_stub() {
  __asm {
    push dword ptr [ebp - 0x18]
    call activate
    add esp, 4
    test eax, eax
    jz deferred
    jmp g_activated
  deferred:
    jmp g_skipped
  }
}

}  // namespace

const uint8_t* requester() { return g_requester; }

void install() {
  const int budget_ms = config().activation_budget_ms;
  if (budget_ms <= 0 && !config().trace_frames) return;

  static const uint8_t k_vcall[] = {0xff, 0x92, 0x80, 0x01, 0x00, 0x00};  // call [edx+0x180]
  uint8_t thunk_call[6] = {0xe8, 0, 0, 0, 0, 0x90};
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&requester_thunk) - (0x57cf11 + 5));
  std::memcpy(thunk_call + 1, &rel, 4);
  if (!hook::patch(0x57cf11, k_vcall, thunk_call, "movement step ground probe (0x57cf11)")) return;
  if (budget_ms <= 0) return;

  // mov ecx, [ebp-0x18]; call 0x570270
  static const uint8_t k_site[] = {0x8b, 0x4d, 0xe8, 0xe8, 0xdf, 0x15, 0x0a, 0x00};
  uint8_t jmp[8] = {0xe9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
  const int32_t jrel = int32_t(reinterpret_cast<uintptr_t>(&activate_stub) - (0x4cec89 + 5));
  std::memcpy(jmp + 1, &jrel, 4);
  if (!hook::patch(0x4cec89, k_site, jmp, "on-demand cell activation (0x4ceb30)")) return;
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_budget = f.QuadPart * budget_ms / 1000;
  U9R_LOG("activation budget: far ground-probe cell activations limited to %d ms per frame (beyond %d cells)",
          budget_ms, kNearCells);
}

}  // namespace u9r::activation_budget
