#pragma once

#include <cstdint>

// [Performance] CellUnloadBudget: spreads the deactivation of map cells leaving u9.exe's visible cell
// set over several frames instead of one flush per view change.
namespace u9r::cell_cache {

void install();  // From DllMain.
// [Performance] CellUnloadBudget: deactivates queued cells after the map update 0x572d60 of map.
void after_map_update(uint8_t* map);

}  // namespace u9r::cell_cache
