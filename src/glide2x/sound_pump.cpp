#include "glide2x/sound_pump.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <iterator>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/frame_trace.h"

// 0x5351b0 thiscall(sound manager [0xad1324]) is the full sound update (0x536170: every sound request,
// DirectSound buffer status/stop, ~70 us). Besides the once-per-frame call (0x497829), u9.exe pumps it
// after every map cell activation (0x4ca66a), cell deactivation (0x4cb72e), object activation
// (0x4cc6cd) and map grid row while loading (0x5731e6), so work stays audible during long loads. A
// camera cut deactivates 140-230 far cells in one 0x5728e0 flush: 10-17 ms of the 15-32 ms hitch was
// these pumps (RE_NOTES M6). They ignore the return value; throttled to one per [Performance]
// SoundPumpMs, sound is still updated more often than the per-frame call does during play (16.7 ms).
namespace u9r::sound_pump {
namespace {

constexpr uintptr_t kSoundUpdate = 0x5351b0;
constexpr uintptr_t kSites[] = {0x4ca66a, 0x4cb72e, 0x4cc6cd, 0x5731e6};

int64_t g_interval = 0;  // QPC ticks.
int64_t g_last = 0;

void __fastcall pump(void* sound, void*) {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  if (t.QuadPart - g_last < g_interval) {
    if (frame_trace::enabled()) frame_trace::count_sound_pump_skipped();
    return;
  }
  g_last = t.QuadPart;
  reinterpret_cast<void(__fastcall*)(void*, void*)>(kSoundUpdate)(sound, nullptr);
}

}  // namespace

void install() {
  if (config().sound_pump_ms <= 0) return;
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_interval = f.QuadPart * config().sound_pump_ms / 1000;
  int n = 0;
  for (uintptr_t site : kSites) {
    uint8_t expect[5] = {0xe8}, call[5] = {0xe8};
    const int32_t old_rel = int32_t(kSoundUpdate - (site + 5));
    const int32_t new_rel = int32_t(reinterpret_cast<uintptr_t>(&pump) - (site + 5));
    std::memcpy(expect + 1, &old_rel, 4);
    std::memcpy(call + 1, &new_rel, 4);
    if (hook::patch(site, expect, call, "sound pump call")) ++n;
  }
  U9R_LOG("sound pump: %d of %d call sites throttled to one update per %d ms", n, int(std::size(kSites)),
          config().sound_pump_ms);
}

}  // namespace u9r::sound_pump
