#pragma once

// [Debug] TraceQuest: logs the Spirituality mantra prompt chain (RE_NOTES "SpiritReturn"): the three
// trigger scripts 0x65aa10 / 0x65a490 / 0x65a6e0 (bits 1 / 2 / 4 of variable 0x3d), the text barks
// they create (0x41bbb0), the SpiritReturn process states (0x65ed00) and candles switched on (0x6254e0,
// which starts the spell-binding ritual BindRitual).
namespace u9r::quest_trace {

void install();  // From DllMain.

}  // namespace u9r::quest_trace
