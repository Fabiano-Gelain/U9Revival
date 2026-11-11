#include "glide2x/bench.h"

#include <windows.h>

#include <cstdint>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/frame_trace.h"
#include "glide2x/input_inject.h"
#include "glide2x/pop_trace.h"
#include "glide2x/renderer.h"
#include "glide2x/screenshot.h"

namespace u9r::bench {
namespace {

// Avatar heading in radians: [[0x850228]+0xc0]+0x44; the mouse handler (0x4994bd) turns it through
// 0x5b1560 thiscall([0x131f668], heading, 0), ret 8, which also updates the Avatar.
float* heading() {
  auto* holder = *reinterpret_cast<uint8_t**>(0x850228);
  auto* ctl = holder ? *reinterpret_cast<uint8_t**>(holder + 0xc0) : nullptr;
  return ctl ? reinterpret_cast<float*>(ctl + 0x44) : nullptr;
}

bool set_heading(float h) {
  void* self = *reinterpret_cast<void**>(0x131f668);
  if (!self || !heading()) return false;
  reinterpret_cast<void(__fastcall*)(void*, void*, float, int)>(0x5b1560)(self, nullptr, h, 0);
  return true;
}

constexpr float kTwoPi = 6.2831853f;
enum Phase { kLoading, kIdle, kCuts, kSpin, kWalk, kSettle, kDone };
constexpr int64_t kIdleMs = 5000, kCutMs = 3000, kCuts8 = 8, kSpinMs = 15000, kSettleMs = 3000;
// Walking route (Benchmark=2): run along the save's heading, turn around, run back; a screenshot
// every kShotMs. Keys are held inside the game's DirectInput keyboard (input_inject.cpp):
// Up = forward, Shift = move fast (Default.kmp).
constexpr int64_t kWalkLegMs = 30000, kShotMs = 2000;
constexpr uint8_t kDikUp = 0xc8, kDikLShift = 0x2a;
int g_shots = 0;
int64_t g_route_start = 0;  // Screenshots every kShotMs from the end of the idle phase.

void run_keys(bool down) {
  input_inject::hold(kDikUp, down);
  input_inject::hold(kDikLShift, down);
}

int g_phase = kLoading;
int g_loaded_frames = 0;
int64_t g_phase_start = 0;
float g_base = 0.0f;
int g_cuts_done = 0;
int g_lfb_checks = 0;

int64_t now_ms() {
  LARGE_INTEGER t, f;
  QueryPerformanceCounter(&t);
  QueryPerformanceFrequency(&f);
  return t.QuadPart * 1000 / f.QuadPart;
}

void enter(int phase) {
  g_phase = phase;
  g_phase_start = now_ms();
  U9R_LOG("bench: phase %d", phase);
}

}  // namespace

bool active() { return config().benchmark != 0; }
int phase() { return active() ? g_phase : 0; }

void on_frame(int meshes_drawn) {
  if (!active() || g_phase == kDone) return;
  const int64_t t = now_ms() - g_phase_start;
  if ((g_phase == kCuts || g_phase == kSpin || g_phase == kWalk) && now_ms() - g_route_start >= g_shots * kShotMs) {
    ++g_shots;
    glide::screenshot_capture();
  }
  switch (g_phase) {
    case kLoading:
      // In the world once meshes have been drawn for 2 s in a row; then 3 s for streaming to settle.
      g_loaded_frames = meshes_drawn > 0 ? g_loaded_frames + 1 : 0;
      if (g_loaded_frames == 120) g_phase_start = now_ms();
      if (g_loaded_frames >= 120 && t >= 3000 && heading()) {
        g_base = *heading();
        enter(kIdle);
      }
      break;
    case kIdle:
      if (t >= kIdleMs) {
        g_cuts_done = 0;
        enter(config().benchmark == 2 ? kWalk : kCuts);
        g_route_start = now_ms();
        // M7 voice check: the Avatar's dialog line 500 through the game's speech start 0x538b10
        // thiscall(sound [0xad1324], object 1 = Avatar, speech id, flags, volume) ret 0x10, as the say
        // opcode does (user sessions); pop_trace logs its buffer's state, volume and pan.
        if (void* snd = *reinterpret_cast<void**>(0xad1324)) {
          const int r = reinterpret_cast<int(__fastcall*)(void*, void*, int, int, int, int)>(0x538b10)(snd, nullptr, 1,
                                                                                                    500, 0, 100);
          U9R_LOG("bench: speech line 500 started -> %d", r);
        }
      }
      break;
    case kWalk:
      if (t < kWalkLegMs) {
        run_keys(true);
      } else if (t < kWalkLegMs + 1000) {
        run_keys(false);
        set_heading(g_base + kTwoPi / 2);
      } else if (t < 2 * kWalkLegMs + 1000) {
        run_keys(true);
      } else {
        run_keys(false);
        enter(kSettle);
        break;
      }
      break;
    case kCuts:
      if (g_cuts_done < kCuts8 && t >= g_cuts_done * kCutMs) {
        ++g_cuts_done;
        set_heading(g_base + g_cuts_done * (kTwoPi / 8));
      }
      if (t >= kCuts8 * kCutMs) enter(kSpin);
      break;
    case kSpin:
      set_heading(g_base + kTwoPi * float(t < kSpinMs ? t : kSpinMs) / kSpinMs);
      if (t >= kSpinMs) enter(kSettle);
      break;
    case kSettle:
      if (g_lfb_checks < 6) {
        ++g_lfb_checks;
        glide::renderer().verify_read_back();
      }
      if (t >= kSettleMs) {
        run_keys(false);
        g_phase = kDone;
        U9R_LOG("bench: done, exiting without saving");
        pop_trace::shutdown();
        frame_trace::shutdown();
        log::shutdown();
        TerminateProcess(GetCurrentProcess(), 0);
      }
      break;
  }
}

}  // namespace u9r::bench
