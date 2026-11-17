#pragma once

// Lamps work by day indoors. u9.exe scales the range of "night" lights (flag 0x10: house lamps, street
// lamps) by lighting +0x90, which the sky update sets to 0 from 7:30 to 16:30; with InteriorShadow the
// rooms are dark by day too, so while the camera is in an interior space the night value (1) is used.
namespace u9r::night_lights {

void install();  // From DllMain.
void frame(bool indoors);  // Once per presented frame on the game thread; indoors = camera in an interior.

}  // namespace u9r::night_lights
