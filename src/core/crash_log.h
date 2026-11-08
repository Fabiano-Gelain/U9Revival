#pragma once

namespace u9r::crash_log {

// Logs the first few access violations (registers, EBP-chain return addresses; u9.exe keeps frame
// pointers) to u9remaster.log. Observes only: the exception continues to the game's own handlers.
void install();

}  // namespace u9r::crash_log
