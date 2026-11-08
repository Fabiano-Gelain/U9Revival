#pragma once

// Replaces u9.exe's GameTick::Tick (0x49cef0) so the game's integer-ms timestep follows a
// high-resolution clock sampled once per frame instead of timeGetTime behind a GetTickCount wait.
namespace u9r::game_timing {

void install();  // From DllMain; no-op unless [Timing] PreciseTimestep=1.
bool active();

}  // namespace u9r::game_timing
