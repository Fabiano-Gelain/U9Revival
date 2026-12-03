#include "glide2x/space_trace.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "core/config.h"
#include "core/log.h"

namespace u9r::space_trace {
namespace {

template <typename T>
T at(const void* p, int off) {
  return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off);
}

// Spaces object [0xad1340]: +0 camera, +8 + 4i space record, +0x8008 + 4i state (byte 0 flags: 1 visible through a
// portal, 2 camera inside), +0x1000c global flags, +0x10020 camera space. State +4 = portal node list
// (node +0 next, +0xc, +0x10 portal, +0x74 visible this frame). Portal: corners +4/+0x10/+0x1c/+0x28,
// +0x34 space on the other side, +0x38 range (0 = MaximumPortalRange), +0x40 bit 0 closed
// (re/exports/m18_portal.c).
constexpr float kNear = 600.0f;

int g_cam_space = -2;
const uint8_t* g_spaces = nullptr;
struct Culled {
  const uint8_t* obj;
  float dist;
};
Culled g_best{nullptr, 0};
int g_frame_culls = 0;
int g_episode_frames = 0, g_quiet_frames = 0;
int g_logged_space = -2;
DWORD g_logged_at = 0;

// The camera 0x53bf50 last ran with (it stores it at spaces +0); [0x850228] is the game view, not the camera.
const float* camera_pos() {
  const auto* spaces = *reinterpret_cast<const uint8_t* const*>(0xad1340);
  const auto* cam = spaces ? at<const uint8_t*>(spaces, 0) : nullptr;
  return cam ? reinterpret_cast<const float*>(cam + 0xc4) : nullptr;
}

std::string portals(int space) {
  std::string out;
  const auto* state = at<const uint8_t*>(g_spaces, 0x8008 + space * 4);
  const float* c = camera_pos();
  if (!state || !c) return out;
  int n = 0;
  for (auto* node = at<const uint8_t*>(state, 4); node && n < 6; node = at<const uint8_t*>(node, 0), ++n) {
    const auto* p = at<const uint8_t*>(node, 0x10);
    if (!p) continue;
    const float* a = reinterpret_cast<const float*>(p + 4);
    const float* b = reinterpret_cast<const float*>(p + 0x10);
    const float* d = reinterpret_cast<const float*>(p + 0x1c);
    const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {d[0] - a[0], d[1] - a[1], d[2] - a[2]};
    float nrm[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
    const float len = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
    const float dist = len > 0 ? ((c[0] - a[0]) * nrm[0] + (c[1] - a[1]) * nrm[1] + (c[2] - a[2]) * nrm[2]) / len : 0;
    char s[200];
    std::snprintf(s, sizeof(s), " [to %d range %.0f %s vis %d plane %.0f at %.0f,%.0f,%.0f]", at<int32_t>(p, 0x34),
                  at<float>(p, 0x38), (at<uint8_t>(p, 0x40) & 1) ? "closed" : "open", at<int32_t>(node, 0x74), dist, a[0],
                  a[1], a[2]);
    out += s;
  }
  return out;
}

// Every culled interior object of the frame by space, at any distance, for the screenshot line: tells
// whether a missing far wall (Despise altar room, 2026-12-02) belongs to a space the portal test culled.
struct SpaceCulls {
  int space, count;
  float nearest;
};
constexpr int kMaxSpaces = 8;
SpaceCulls g_cur[kMaxSpaces], g_last[kMaxSpaces];
int g_cur_n = 0, g_last_n = 0;

void add_frame_cull(int space, float d) {
  for (int i = 0; i < g_cur_n; ++i)
    if (g_cur[i].space == space) {
      ++g_cur[i].count;
      if (d < g_cur[i].nearest) g_cur[i].nearest = d;
      return;
    }
  if (g_cur_n < kMaxSpaces) g_cur[g_cur_n++] = {space, 1, d};
}

}  // namespace

bool enabled() { return config().trace_spaces; }

std::string location() {
  const auto* spaces = *reinterpret_cast<const uint8_t* const*>(0xad1340);
  const float* c = camera_pos();
  const auto* view = *reinterpret_cast<const uint8_t* const*>(0x850228);
  const auto* area = view ? at<const uint8_t*>(view, 0xcc) : nullptr;
  char s[128];
  std::snprintf(s, sizeof(s), "camera at %.0f,%.0f,%.0f space %d region %d", c ? c[0] : 0.0f, c ? c[1] : 0.0f,
                c ? c[2] : 0.0f, spaces ? at<int32_t>(spaces, 0x10020) : -2, area ? at<int32_t>(area, 0x20) : -1);
  std::string out = s;
  if (config().trace_spaces) {
    out += ", portal-culled last frame:";
    if (!g_last_n) out += " none";
    for (int i = 0; i < g_last_n; ++i) {
      const auto* state = spaces ? at<const uint8_t*>(spaces, 0x8008 + g_last[i].space * 4) : nullptr;
      std::snprintf(s, sizeof(s), " space %d x%d (nearest %.0f, state %02x)", g_last[i].space, g_last[i].count,
                    g_last[i].nearest, state ? state[0] : 0xff);
      out += s;
    }
  }
  return out;
}

void note(void* spaces, const uint8_t* obj, int drawn) {
  if (drawn || !obj) return;
  const int space = at<int32_t>(obj, 0x1c);
  if (space < 0 || space >= 0x2000) return;
  const float* c = camera_pos();
  if (!c) return;
  const float* p = reinterpret_cast<const float*>(obj + 0x1bc);
  const float d = std::sqrt((p[0] - c[0]) * (p[0] - c[0]) + (p[1] - c[1]) * (p[1] - c[1]) + (p[2] - c[2]) * (p[2] - c[2]));
  add_frame_cull(space, d);
  if (d > kNear) return;
  g_spaces = static_cast<const uint8_t*>(spaces);
  ++g_frame_culls;
  if (!g_best.obj || d < g_best.dist) g_best = {obj, d};
}

void frame() {
  if (!config().trace_spaces) return;
  const auto* spaces = *reinterpret_cast<const uint8_t* const*>(0xad1340);
  const float* c = camera_pos();
  if (spaces && c) {
    g_spaces = spaces;
    const int cam_space = at<int32_t>(spaces, 0x10020);
    if (cam_space != g_cam_space) {
      U9R_LOG("spaces: camera space %d -> %d at %.0f,%.0f,%.0f", g_cam_space, cam_space, c[0], c[1], c[2]);
      g_cam_space = cam_space;
    }
  }
  if (g_frame_culls && g_spaces && c && g_best.obj) {
    const int space = at<int32_t>(g_best.obj, 0x1c);
    const auto* state = at<const uint8_t*>(g_spaces, 0x8008 + space * 4);
    // One line per space at most every 2 s (side rooms seen through closed doors culled every frame).
    const bool fresh = space != g_logged_space || GetTickCount() - g_logged_at > 2000;
    if ((g_episode_frames == 0 && fresh) || (g_episode_frames && g_episode_frames % 30 == 0)) {
      g_logged_space = space;
      g_logged_at = GetTickCount();
      U9R_LOG("spaces: %s %d near objects of space %d culled (nearest %.0f, flags %08x), camera %.0f,%.0f,%.0f in space %d, "
                "space state %02x, global %08x;%s",
                g_episode_frames ? "still" : "start:", g_frame_culls, space, g_best.dist, at<uint32_t>(g_best.obj, 0x170),
                c[0], c[1], c[2], at<int32_t>(g_spaces, 0x10020), state ? state[0] : 0xff, at<uint32_t>(g_spaces, 0x1000c),
                portals(space).c_str());
    }
    ++g_episode_frames;
    g_quiet_frames = 0;
  } else if (g_episode_frames && ++g_quiet_frames >= 3) {
    if (g_episode_frames > 30) U9R_LOG("spaces: near culling ended after %d frames", g_episode_frames);
    g_episode_frames = 0;
  }
  g_frame_culls = 0;
  g_best = {nullptr, 0};
  std::copy(g_cur, g_cur + g_cur_n, g_last);
  g_last_n = g_cur_n;
  g_cur_n = 0;
}

}  // namespace u9r::space_trace
