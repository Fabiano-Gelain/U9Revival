#pragma once

#include <cstdint>

// Keys held for the game through its DirectInput keyboard (benchmark walking route).
namespace u9r::input_inject {

void install();  // From DllMain, before the game creates DirectInput.
void hold(uint8_t dik, bool down);  // DirectInput key code (DIK_*).

}  // namespace u9r::input_inject
