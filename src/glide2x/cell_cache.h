#pragma once

// Keeps map cells that just left u9.exe's visible cell set active for [Performance] CellKeepSeconds,
// so far objects that keep running do not reload them right after each camera change.
namespace u9r::cell_cache {

void install();  // From DllMain.

}  // namespace u9r::cell_cache
