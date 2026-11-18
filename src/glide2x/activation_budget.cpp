#include "glide2x/activation_budget.h"

#include <windows.h>

#include <cstring>

#include "core/config.h"
#include "core/hook.h"

// TraceFrames: dialog camera switches bring 60-140 cells back into the visible set at once, and every
// awake actor standing in one runs its movement step (0x57cf11, virtual +0x180 = 0x580d60 ground
// probe), which resolves the floor object under it and activates its whole cell (0x4c4e40 -> 0x4ceb30
// -> 0x570270; RE_NOTES M6, 82% of dialog activations). The thunk records which actor is probing so
// frame_trace can attribute those activations. Deferring them (ActivationBudgetMs) was refuted and
// removed: the stuck-actor fallback activates the same cells.
namespace u9r::activation_budget {
namespace {

const uint8_t* g_requester = nullptr;
uint32_t g_requester_ret = 0;

__declspec(naked) void requester_thunk() {
  __asm {
    mov g_requester, ecx
    pop g_requester_ret
    call dword ptr [edx + 0x180]
    mov g_requester, 0
    jmp g_requester_ret
  }
}

}  // namespace

const uint8_t* requester() { return g_requester; }

void install() {
  if (!config().trace_frames) return;
  static const uint8_t k_vcall[] = {0xff, 0x92, 0x80, 0x01, 0x00, 0x00};  // call [edx+0x180]
  uint8_t thunk_call[6] = {0xe8, 0, 0, 0, 0, 0x90};
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&requester_thunk) - (0x57cf11 + 5));
  std::memcpy(thunk_call + 1, &rel, 4);
  hook::patch(0x57cf11, k_vcall, thunk_call, "movement step ground probe (0x57cf11)");
}

}  // namespace u9r::activation_budget
