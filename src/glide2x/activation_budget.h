#pragma once

#include <cstdint>

// TraceFrames: records which actor's ground probe (0x57cf11 -> 0x580d60 -> 0x4c4e40 -> 0x4ceb30) is
// running, so frame_trace can attribute the map cell activations it causes.
namespace u9r::activation_budget {

void install();  // From DllMain, before frame_trace::install.

// Object whose movement step (0x57cf11) is running, or null. Valid while TraceFrames is enabled.
const uint8_t* requester();

}  // namespace u9r::activation_budget
