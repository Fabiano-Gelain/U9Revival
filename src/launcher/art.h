#pragma once
#include <imgui.h>

namespace u9r::launcher {

// Dusk landscape behind the title, drawn from code (no image assets ship with the launcher).
// t: seconds, for the slow star twinkle; fade_to: panel color the bottom edge blends into.
void draw_header(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float t, ImU32 fade_to);

}  // namespace u9r::launcher
