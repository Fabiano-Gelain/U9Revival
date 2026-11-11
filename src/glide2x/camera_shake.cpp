#include "glide2x/camera_shake.h"

#include <intrin.h>

#include <cstdint>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/follow_trace.h"

// 0x4342f0 thiscall(follow camera controller [[0x850228]+0xc0], rise s, fall s, magnitude) ret 0xc
// starts the random camera shake: every frame 0x434390 adds rand % int(magnitude × phase) to the
// camera target height, testing only != 0. Creatures (vtable 0x7430e0 slot +0x128 = 0x4300a0) pass
// 10 − distance to the Avatar / 300 without clamping, meant to fade out at 3000 units; past that the
// magnitude is negative and C's remainder makes it a full-strength shake of |magnitude| (−60 at
// 21000 units, user session 2026-11-10). Stock u9.exe only simulates creatures near the Avatar, so it
// rarely sees more than a few units; with DrawDistance far creatures are awake and the camera shakes
// for seconds. A non-positive magnitude is no shake.
namespace u9r::camera_shake {
namespace {

using ShakeRand = void(__fastcall*)(void*, void*, float, float, int);
ShakeRand orig_shake_rand = nullptr;
bool g_fix = false;

void __fastcall hk_shake_rand(void* self, void* edx, float rise, float fall, int magnitude) {
  const bool skip = g_fix && magnitude <= 0;
  if (follow_trace::enabled())
    follow_trace::note_shake(rise, fall, magnitude, reinterpret_cast<uintptr_t>(_ReturnAddress()), skip);
  if (skip) return;
  orig_shake_rand(self, edx, rise, fall, magnitude);
}

}  // namespace

void install() {
  g_fix = config().far_shake_fix;
  if (!g_fix && !config().trace_follow) return;
  static const uint8_t k_rand[] = {0x8b, 0x44, 0x24, 0x04, 0x89, 0x81, 0xc4, 0x00, 0x00, 0x00};
  if (hook::install(0x4342f0, k_rand, &hk_shake_rand, &orig_shake_rand, "random camera shake (0x4342f0)") && g_fix)
    U9R_LOG("camera shake: non-positive magnitudes (far creatures) ignored");
}

}  // namespace u9r::camera_shake
