#pragma once

#include <cstdint>

// Keeps map cells that just left u9.exe's visible cell set active for [Performance] CellKeepSeconds,
// so far objects that keep running do not reload them right after each camera change.
namespace u9r::cell_cache {

void install();  // From DllMain.
// [Performance] CellUnloadBudget: deactivates queued cells after the map update 0x572d60 of map.
void after_map_update(uint8_t* map);

}  // namespace u9r::cell_cache
