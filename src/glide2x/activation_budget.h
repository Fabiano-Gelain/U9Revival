#pragma once

#include <cstdint>

// Spreads far map cell activations requested by actors' ground probes (0x57cf11 -> 0x580d60 ->
// 0x4c4e40 -> 0x4ceb30) over several frames under [Performance] ActivationBudgetMs.
namespace u9r::activation_budget {

void install();  // From DllMain, before frame_trace::install.

// Object whose movement step (0x57cf11) is running, or null. Valid while either this module or
// TraceFrames is enabled.
const uint8_t* requester();

}  // namespace u9r::activation_budget
