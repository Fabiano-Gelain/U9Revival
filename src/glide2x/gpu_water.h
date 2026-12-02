#pragma once

#include <cstdint>

// [Performance] GpuWater: replaces u9.exe's per-triangle water pass 0x560680 with vs_water over
// terrain cell geometry kept on the GPU (docs/RE_NOTES.md, GPU world renderer M9). Also owns the
// 0x560680 hook for [Debug] TraceWorldGpu.
namespace u9r::gpu_water {

void install();  // From DllMain, after object_fade (chains the DrawObjects vtable slot).
// interior_view.cpp, after each portal test 0x53c7c0 (interior statistics).
void note_portal(const uint8_t* obj, int drawn);
// Actor objects drawn this frame (mesh_path), for the water-contact log (ripples, bubbles).
void note_actor(const void* obj);
const int* last_mode_counts();  // Water cells drawn last frame: lit 0x31, bright 0x2b, textured 0x16.

}  // namespace u9r::gpu_water
