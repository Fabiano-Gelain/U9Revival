#include "glide2x/draw_distance.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

namespace u9r::draw_distance {

// Options.ini integer values (option objects 0x98f6c8/0x98f714/0x98f760, value at +0x48).
// Camera init (0x49d890) and map setup (0x49ed20) pass them to Camera::SetFar (0x55f450) and
// SetMiddle (0x55f4b0); dungeon maps use DungeonClippingPlaneDistance for both. Scripts and
// cutscenes save/restore the camera's own copy, so only these sources are overridden.
constexpr uintptr_t kFar = 0x98f710, kMiddle = 0x98f75c, kDungeon = 0x98f7a8;
// LODsFromAvatar (option object 0x990f60, value +0x48): the object loop 0x55fb40 measures LOD
// distance from the Avatar when non-zero, else from the camera; level = round(dist^2 / LODScale^2).
constexpr uintptr_t kLodsFromAvatar = 0x990fa8;
// MaxObjCullSize (int); the camera ctor 0x55df40 copies it to the float 0x79448c used by 0x55fb40.
constexpr uintptr_t kMaxObjCullSize = 0x98f7f4;
// MaximumPortalRange (int); the spaces ctor 0x53b620 copies it to its float +0x1001c, used by the
// portal test at 0x53c273 when a portal has no range of its own.
constexpr uintptr_t kPortalRange = 0x98f924;

namespace {

using LoadOptionsFn = void(__fastcall*)(void*, void*);
LoadOptionsFn orig_load_options = nullptr;
bool g_logged = false;
bool g_cull_logged = false;
int g_portal_range = 0;

void apply() {
  auto* far_ = reinterpret_cast<int32_t*>(kFar);
  auto* middle = reinterpret_cast<int32_t*>(kMiddle);
  auto* dungeon = reinterpret_cast<int32_t*>(kDungeon);
  const int d = config().draw_distance;
  const int objects = config().object_distance > 0 ? std::min(config().object_distance, d) : d;
  if (!g_logged) {
    g_logged = true;
    U9R_LOG("draw distance: Options.ini far=%d middle=%d dungeon=%d LODsFromAvatar=%d -> far/dungeon %d, middle %d, "
            "LODsFromAvatar %d (FogScale %g)",
            *far_, *middle, *dungeon, *reinterpret_cast<int32_t*>(kLodsFromAvatar), d, objects,
            config().lods_from_avatar ? 1 : *reinterpret_cast<int32_t*>(kLodsFromAvatar), config().fog_scale);
  }
  auto* cull = reinterpret_cast<int32_t*>(kMaxObjCullSize);
  if (!g_cull_logged) {
    g_cull_logged = true;
    U9R_LOG("draw distance: MaxObjCullSize %d -> %d", *cull, config().object_cull_size > 0 ? config().object_cull_size : *cull);
  }
  if (config().object_cull_size > 0) *cull = config().object_cull_size;
  auto* portal = reinterpret_cast<int32_t*>(kPortalRange);
  const int portal_new = config().portal_range > 0 ? config().portal_range : int(*portal * config().fog_scale);
  U9R_LOG("draw distance: MaximumPortalRange %d -> %d", *portal, portal_new);
  *portal = portal_new;
  g_portal_range = portal_new;
  if (auto* spaces = *reinterpret_cast<uint8_t**>(0xad1340); spaces && !IsBadWritePtr(spaces + 0x1001c, 4)) {
    U9R_LOG("draw distance: existing spaces %p portal range %g -> %d", spaces,
            *reinterpret_cast<float*>(spaces + 0x1001c), portal_new);
    *reinterpret_cast<float*>(spaces + 0x1001c) = float(portal_new);
  }
  if (config().lods_from_avatar) *reinterpret_cast<int32_t*>(kLodsFromAvatar) = 1;
  if (d <= 0) return;
  *far_ = *dungeon = d;
  *middle = objects;
}

// 0x4ff450 (thiscall, no args) parses Options.ini into the option table at 0x78b578. It runs after
// glide2x.dll loads (at DllMain the values still hold the 0x4fb840 defaults 5000/3500/2000), and
// everything that sets the camera's far/middle reads the values afterwards.
void __fastcall load_options(void* self, void* edx) {
  orig_load_options(self, edx);
  apply();
}

// Spaces/portals ctor 0x53b620 (thiscall, no args, called from world init 0x496603) copies
// MaximumPortalRange into +0x1001c. Its order relative to the Options.ini load is not known, so the
// range is also written here.
using SpacesCtorFn = void*(__fastcall*)(void*, void*);
SpacesCtorFn orig_spaces_ctor = nullptr;

void* __fastcall spaces_ctor(void* self, void* edx) {
  void* r = orig_spaces_ctor(self, edx);
  auto* range = reinterpret_cast<float*>(static_cast<uint8_t*>(self) + 0x1001c);
  const float before = *range;
  if (g_portal_range > 0) *range = float(g_portal_range);
  U9R_LOG("draw distance: spaces %p portal range %g -> %g", self, before, *range);
  return r;
}

}  // namespace

void install() {
  if (config().draw_distance <= 0 && !config().lods_from_avatar && config().object_cull_size <= 0 &&
      config().portal_range <= 0)
    return;
  static const uint8_t k_load_options[] = {0x83, 0xec, 0x6c, 0x53, 0x55, 0x56, 0x57, 0x89};
  hook::install(0x4ff450, k_load_options, &load_options, &orig_load_options, "Options.ini load (draw distance)");
  static const uint8_t k_spaces[] = {0x6a, 0xff, 0x68, 0x29, 0x02, 0x73, 0x00, 0x64};
  hook::install(0x53b620, k_spaces, &spaces_ctor, &orig_spaces_ctor, "Spaces ctor (portal range)");
}

}  // namespace u9r::draw_distance
