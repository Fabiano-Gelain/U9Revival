#pragma once

// [Game] BindRitualRangeFix: the spell-binding ritual (BindRitual, RE_NOTES) starts whenever a candle near a
// ready binding pentagram (5 lit candles, a scroll) is switched on, including when a candle left lit is
// re-lit by its area's activation (load, coming back). Its "Enter the incantation." text field is anchored
// to the pentagram, so it opened off screen and held the keyboard focus (original-game bug: keyboard dead
// at Castle Britannia). Rituals started by an area activation are ended, and the prompt never opens with
// the Avatar away from the pentagram.
namespace u9r::bind_ritual {

void install();  // From DllMain.

}  // namespace u9r::bind_ritual
