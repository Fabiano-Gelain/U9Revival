#include "glide2x/game_timing.h"

#include <windows.h>
#include <timeapi.h>

#include <cstdint>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

namespace u9r::game_timing {
namespace {

// GameTick object fields (vtable 0x745c90, global [0x850240]).
constexpr int kHistory = 0xa8;     // int[128] of past dts
constexpr int kHistoryIdx = 0x2a8;
constexpr int kLastTime = 0x2ac;   // timeGetTime() after the last logic step
constexpr int kDt = 0x2b0;         // ms handed to the next logic step

auto& game_object() { return *reinterpret_cast<void**>(0x850228); }
auto& last_gtc() { return *reinterpret_cast<DWORD*>(0x850244); }

template <class T>
T& field(void* obj, int off) {
  return *reinterpret_cast<T*>(static_cast<char*>(obj) + off);
}

using LogicFn = void(__fastcall*)(void* game, void* edx, int dt_ms);
const auto game_logic = reinterpret_cast<LogicFn>(0x49f610);

using TickFn = void(__fastcall*)(void* tick, void* edx);
TickFn orig_tick;

bool g_active = false;
double g_ticks_per_ms = 0.0;
int64_t g_last_qpc = 0;
double g_carry_ms = 0.0;
DWORD g_written_time = 0;

int64_t qpc() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

// Original (0x49cef0): spin until GetTickCount (15.6 ms steps) changes, run logic with the dt
// measured on the previous frame, then take timeGetTime after the logic step. The spin ends on
// GetTickCount edges that beat against the 60 Hz present cadence, so the sampled dt wandered
// 15..19 ms while frames were presented every 16.67 ms (TraceFrames), and the spin caps the loop
// at ~64 fps. Here dt is the QPC interval since the previous tick (this runs right after
// grBufferSwap, so it follows the present cadence), rounded to integer ms with the remainder
// carried so the sum matches real time.
void __fastcall tick(void* self, void*) {
  void* game = game_object();
  if (!game) return;
  last_gtc() = GetTickCount();

  const int64_t now = qpc();
  const DWORD tgt = timeGetTime();
  int dt;
  if (!g_last_qpc || field<DWORD>(self, kLastTime) != g_written_time) {
    // First tick, or the game re-anchored the clock (paused-logic path in 0x553960, savegame
    // load 0x49d100): continue from its timestamp, like the original would.
    dt = int(tgt - field<DWORD>(self, kLastTime));
    if (!g_last_qpc || dt < 1 || dt > 1000) dt = field<int>(self, kDt);
    g_carry_ms = 0.0;
  } else {
    double exact = double(now - g_last_qpc) / g_ticks_per_ms + g_carry_ms;
    dt = int(exact);
    g_carry_ms = exact - dt;
  }
  if (dt < 1) {
    g_carry_ms += dt - 1;
    dt = 1;
  }
  g_last_qpc = now;

  field<int>(self, kDt) = dt;
  game_logic(game, nullptr, dt);

  g_written_time = timeGetTime();
  field<DWORD>(self, kLastTime) = g_written_time;
  int& idx = field<int>(self, kHistoryIdx);
  field<int>(self, kHistory + idx * 4) = dt;
  if (++idx == 0x80) idx = 0;
}

}  // namespace

bool active() { return g_active; }

void install() {
  if (!config().precise_timestep) return;
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_ticks_per_ms = double(f.QuadPart) / 1000.0;
  static const uint8_t k_tick[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x08, 0x89, 0x4d, 0xf8};
  g_active = hook::install(0x49cef0, k_tick, &tick, &orig_tick, "GameTick::Tick (0x49cef0)");
}

}  // namespace u9r::game_timing
