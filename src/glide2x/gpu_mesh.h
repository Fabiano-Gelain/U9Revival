#pragma once

#include <cstdint>

// GPU-resident copies of u9.exe mesh geometry (mesh +0xa8) for mesh_path.cpp: uploaded once into the
// renderer's triangle pool, re-uploaded when positions/UVs change, colors when the geometry is relit.
namespace u9r::gpu_mesh {

constexpr uint32_t kNone = ~0u;
// Pool triangle index of geo's triangle 0, current for this frame; kNone if it cannot be resident or
// some triangle needs the engine's second pass (then the caller draws it on the CPU).
uint32_t prepare(const uint8_t* geo, uint32_t frame);
void stats_log();

}  // namespace u9r::gpu_mesh
