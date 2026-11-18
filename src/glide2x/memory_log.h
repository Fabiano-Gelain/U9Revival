#pragma once

namespace u9r::memory_log {

// [Debug] MemoryLog = seconds (default 60, 0 = off): one u9remaster.log line with the 2 GB address
// space (used, peak, largest free block), private bytes, working set and DXGI video memory.
// Called once per frame.
void frame();

// The same line once more at grSstWinClose (peaks of the whole session).
void final_report();

}  // namespace u9r::memory_log
