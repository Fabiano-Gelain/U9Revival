#include "glide2x/interior_view.h"

#include <windows.h>

#include <cmath>
#include <cstdint>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/gpu_water.h"
#include "glide2x/space_trace.h"

namespace u9r::interior_view {
namespace {

template <typename T>
T at(const void* p, int off) {
  return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
}

// 0x53c7c0 thiscall(spaces, obj) ret 4: nonzero = may be drawn (RE_NOTES §15). Scene object: +0x14
// entry (+0xa u16 type: 0 = Avatar, < 0x200 actors), +0x1c space (-1 outdoors), +0x1bc world position.
// Spaces: +0 the camera 0x53bf50 last ran with (+0xc4 position), +0x10020 camera space.
using PortalFn = int(__fastcall*)(void* spaces, void*, const uint8_t* obj);
PortalFn orig_portal;
bool g_on = false;
constexpr float kNear = 800.0f;  // Camera boom range: the follow camera stays within a few hundred units.

int g_avatar_space = -1;
float g_avatar_pos[3] = {};
uint32_t g_forced = 0, g_forced_avatar = 0;
DWORD g_last_log = 0;

bool is_avatar(const uint8_t* obj) {
  const auto* entry = at<const uint8_t*>(obj, 0x14);
  return entry && at<uint16_t>(entry, 0xa) == 0;
}

int __fastcall hk_portal(void* spaces, void* edx, const uint8_t* obj) {
  int r = orig_portal(spaces, edx, obj);
  if (g_on && obj) {
    const bool avatar = is_avatar(obj);
    const int space = at<int32_t>(obj, 0x1c);
    if (avatar) {
      g_avatar_space = space;
      const float* p = reinterpret_cast<const float*>(obj + 0x1bc);
      g_avatar_pos[0] = p[0], g_avatar_pos[1] = p[1], g_avatar_pos[2] = p[2];
    }
    if (!r && space >= 0 && space == g_avatar_space && at<int32_t>(spaces, 0x10020) != space) {
      const auto* cam = at<const uint8_t*>(spaces, 0);
      if (cam) {
        const float* c = reinterpret_cast<const float*>(cam + 0xc4);
        const float dx = c[0] - g_avatar_pos[0], dy = c[1] - g_avatar_pos[1], dz = c[2] - g_avatar_pos[2];
        if (dx * dx + dy * dy + dz * dz < kNear * kNear) {
          r = 1;
          ++g_forced;
          if (avatar) ++g_forced_avatar;
        }
      }
    }
  }
  if (space_trace::enabled()) space_trace::note(spaces, obj, r);
  gpu_water::note_portal(obj, r);
  if (g_forced && GetTickCount() - g_last_log > 10000) {
    g_last_log = GetTickCount();
    U9R_LOG("interior view: %u objects of the Avatar's space %d drawn that the portal test culled (Avatar %u times)",
            g_forced, g_avatar_space, g_forced_avatar);
    g_forced = g_forced_avatar = 0;
  }
  return r;
}

}  // namespace

void install() {
  g_on = config().interior_follows_avatar;
  static const uint8_t k_portal[] = {0x8a, 0x91, 0x0c, 0x00, 0x01, 0x00};
  if (!hook::install(0x53c7c0, k_portal, &hk_portal, &orig_portal, "portal test (0x53c7c0)")) g_on = false;
  U9R_LOG("interior view: %s", g_on ? "the Avatar's room is drawn while the camera is near him" : "off");
}

}  // namespace u9r::interior_view
