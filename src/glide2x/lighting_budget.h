#pragma once

// Spreads u9.exe's vertex relighting (0x4d7360 -> 0x4d8d10) of already-lit geometry over several
// frames under [Performance] LightingBudget, instead of one 20-40 ms frame after a global light change.
namespace u9r::lighting_budget {

void install();  // From DllMain.

}  // namespace u9r::lighting_budget
