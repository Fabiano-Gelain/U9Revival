#pragma once

// Throttles u9.exe's extra sound manager updates after map cell (de)activations under
// [Performance] SoundPumpMs; a camera cut otherwise runs ~200 of them in one frame.
namespace u9r::sound_pump {

void install();  // From DllMain.

}  // namespace u9r::sound_pump
