#include "glide2x/night_lights.h"

#include <windows.h>

#include <cstdint>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

namespace u9r::night_lights {
namespace {

// 0x5bc6f0 fastcall(sky): computes daylight from the game clock, stores lighting +0x90 (night-light
// range scale) and +0x94 through 0x4d8af0, and returns nonzero when they changed while some light has
// flags 8 and 0x10; the sky update (0x5bad90) then dirties every object with flags 2 (0x4d7d50), so all
// meshes are relit with the new scale (RE_NOTES, house lamps 2026-11-16).
using ScaleFn = int(__fastcall*)(void* sky);
using SetScaleFn = int(__fastcall*)(void* lighting, void* edx, float night, float day);
using DirtyAllFn = void(__fastcall*)(void* lighting, void* edx, int a, uint32_t flags);
const auto kSetScale = reinterpret_cast<SetScaleFn>(0x4d8af0);
const auto kDirtyAll = reinterpret_cast<DirtyAllFn>(0x4d7d50);

ScaleFn orig_scale;
void* g_sky = nullptr;
bool g_indoors = false;

uint8_t* lighting() { return *reinterpret_cast<uint8_t**>(uintptr_t(0x78a978)); }
float& at(uint8_t* p, int off) { return *reinterpret_cast<float*>(p + off); }

int __fastcall scale(void* sky) {
  g_sky = sky;
  uint8_t* lt = lighting();
  if (!lt) return orig_scale(sky);
  const float old_night = at(lt, 0x90), old_day = at(lt, 0x94);
  const int changed = orig_scale(sky);
  if (!g_indoors) return changed;
  const float day = at(lt, 0x94);
  const int any = kSetScale(lt, nullptr, 1.0f, day);
  return any && (old_night != 1.0f || old_day != day) ? 1 : 0;
}

}  // namespace

void install() {
  if (!config().indoor_lamps || !config().use_d3d11) return;
  static const uint8_t k_scale[] = {0x83, 0xec, 0x10, 0x8d, 0x44, 0x24, 0x0c};  // sub esp, 0x10; lea eax, [esp+0xc]
  hook::install(0x5bc6f0, k_scale, &scale, &orig_scale, "night light scale (0x5bc6f0, indoor lamps)");
}

// On entering or leaving an interior, redo the sky update's scale step at once (it runs only every
// ~40 game seconds) so the lamps switch with the door, as the game does at dusk.
void frame(bool indoors) {
  if (!orig_scale || !g_sky) return;
  uint8_t* lt = lighting();
  if (!lt || !*reinterpret_cast<const uint32_t*>(lt + 0x50)) return;  // +0x50 is 0 while a save loads.
  if (indoors == g_indoors) return;
  g_indoors = indoors;
  if (scale(g_sky)) kDirtyAll(lt, nullptr, 0, 2);
}

}  // namespace u9r::night_lights
