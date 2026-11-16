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
// Scene shadow casters. note_caster: triangles first .. first+count of geo (just passed to prepare)
// were drawn this frame with a state that casts (opaque, no cutout). for_each_caster: every resident
// geometry noted as a caster and not dropped (see for_each_caster), with its pool base, merged ranges (first << 16 | count)
// and bounding sphere (world units; all meshes are world-space, RE_NOTES M11 mesh census).
void note_caster(const uint8_t* geo, uint32_t first, uint32_t count, uint32_t frame);
// Same for an alpha-tested (cutout) group; key: the renderer's shadow cutout texture entry, or
// kCanopyKey for a solid alpha-tested group (tree crowns), cast with a generic leaf pattern.
constexpr uint16_t kCanopyKey = 0xffff;
void note_cutout(const uint8_t* geo, uint32_t first, uint32_t count, uint16_t key, uint32_t frame);
struct Caster {
  uint32_t base;
  uint32_t* last_cast;  // Set to 0 to drop the caster until its geometry is drawn again.
  uint32_t age;         // Frames since it was last drawn.
  const uint32_t* ranges;
  uint32_t nranges;
  const uint32_t* cut_ranges;  // first << 16 | count, with cut_keys[i] the texture entry
  const uint16_t* cut_keys;
  uint32_t ncut;
  float center[3], radius;
  bool terrain;  // Terrain cell geometry (drawn into the terrain heightmap instead of the cascades).
};
template <class F>
void for_each_caster(uint32_t frame, uint32_t max_age, F&& f);
void stats_log();
inline uint32_t take_superseded();

namespace detail {
struct CasterView {  // Points into the live entry (unordered_map elements do not move).
  const uint32_t* base;
  uint32_t* last_cast;
  const void* const* obj;
  const std::vector<uint32_t>* ranges;
  const std::vector<uint32_t>* cut_ranges;
  const std::vector<uint16_t>* cut_keys;
  const float* bounds;
  const bool* terrain;
};
// Snapshot of the caster entries (rebuilt on demand, invalid after the next prepare).
const std::vector<CasterView>& casters();
bool superseded(const void* obj, uint32_t last_cast);
extern uint32_t g_superseded;
}  // namespace detail

// Geometry stays a caster after it was last drawn (u9.exe frustum-culls objects, so whatever is behind
// the camera is not drawn) until its object draws other geometry (LOD switch) or the caller drops it.
template <class F>
void for_each_caster(uint32_t frame, bool drop_superseded, F&& f) {
  for (const detail::CasterView& c : detail::casters()) {
    if (!*c.last_cast) continue;
    if (drop_superseded && detail::superseded(*c.obj, *c.last_cast)) {
      *c.last_cast = 0;
      ++detail::g_superseded;
      continue;
    }
    f(Caster{*c.base, c.last_cast, frame - *c.last_cast, c.ranges->data(), uint32_t(c.ranges->size()),
             c.cut_ranges->data(), c.cut_keys->data(), uint32_t(c.cut_ranges->size()),
             {c.bounds[0], c.bounds[1], c.bounds[2]}, c.bounds[3], *c.terrain});
  }
}

inline uint32_t take_superseded() {
  const uint32_t n = detail::g_superseded;
  detail::g_superseded = 0;
  return n;
}

}  // namespace u9r::gpu_mesh
