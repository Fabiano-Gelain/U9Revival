#pragma once

#include <cstdint>

// [Debug] TraceWorldGpu: measures what a GPU-resident world renderer (M9) needs: cost of the water
// pass 0x560680 and of the per-vertex object draw 0x560df0, and whether drawn geometries stay
// unchanged between frames (could live in GPU buffers). Summaries go to the log every interval.
namespace u9r::world_probe {

void install();  // From DllMain; no-op unless TraceWorldGpu=1.
bool enabled();
// mesh_path.cpp, around each 0x5624e0 call.
void mesh_begin(const uint8_t* mesh);
void mesh_end();
// gpu_water.cpp: one water pass call (engine or queued for the GPU) and the GPU water draws.
void note_water(const uint8_t* obj, int64_t qpc, bool on_gpu);
void note_water_flush(int64_t qpc);

}  // namespace u9r::world_probe
