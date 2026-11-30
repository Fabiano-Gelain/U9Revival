#pragma once

#include <cstdint>
#include <vector>

// GPU-resident copies of u9.exe mesh geometry (mesh +0xa8) for mesh_path.cpp: uploaded once into the
// renderer's triangle pool, re-uploaded when positions/UVs change, colors when the geometry is relit.
namespace u9r::gpu_mesh {

constexpr uint32_t kNone = ~0u;
// Pool triangle index of geo's triangle 0, current for this frame; kNone if it cannot be resident or
// some triangle needs the engine's second pass (then the caller draws it on the CPU).
uint32_t prepare(const uint8_t* geo, uint32_t frame);
// Draw order of a terrain cell's groups (geo just passed to prepare): sorted by state descriptor
// (texture id, flags, alpha, frame), stable; cached per geometry until a group word changes.
const uint16_t* terrain_order(const uint8_t* geo, const uint8_t* groups, uint32_t count);
void stats_log();
// Geometries re-uploaded since the last call because their positions changed: with the same
// topology (a per-vertex lerp between two frames can follow them) and with a different one.
void take_move_counts(uint32_t& same_topology, uint32_t& other);
// End of a swap: frees the previous uploads of moved geometries kept for frame interpolation.
void tick_end();

}  // namespace u9r::gpu_mesh
