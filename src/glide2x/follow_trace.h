#pragma once

#include <cstdint>

namespace u9r::follow_trace {

void install();  // From DllMain when [Debug] TraceFollow = 1.
void shutdown();
bool enabled();
// camera_shake: a random shake request (0x4342f0) from return address `ret`.
void note_shake(float rise, float fall, int magnitude, uintptr_t ret, bool skipped);

}  // namespace u9r::follow_trace
