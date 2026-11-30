#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <tuple>
#include <vector>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/anim.h"

// Texture-frame animations (RE_NOTES "Texture-frame animation 0x576830"). u9.exe steps them per
// geometry group in 0x576830 (fastcall, ecx = geometry): floor(rate x elapsed / 1000) frames, then the
// step time +0x14 is reset to now, dropping the remainder, so the nominal 15 fps of every animation
// (spells, fire, water) ran at 12.5: each step took 5 ticks of 16 ms. AnimationRateFix keeps the
// remainder by advancing the step time by whole frame periods. A linear blend between frames was
// tried and dropped: features that move between frames dim at mid-blend and pulse at 15 Hz.
namespace u9r::anim {
namespace {

using Fn = void(__fastcall*)(uint8_t*);
Fn orig_anim = nullptr;
bool g_rate_fix = false;

template <class T>
T& at(void* base, uintptr_t off) {
  return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + off);
}
template <class T>
T at(const void* base, uintptr_t off) {
  T v;
  std::memcpy(&v, static_cast<const uint8_t*>(base) + off, sizeof(T));
  return v;
}

// Group fields.
constexpr uintptr_t kFirst = 0xe, kLast = 0xf, kCur = 0x10, kRate = 0x11, kMode = 0x12, kStep = 0x14;

// TraceAnim statistics.
struct Key {
  uint32_t tex, flags;
  uint8_t rate, mode, first, last;
  uint32_t nv;
  bool operator<(const Key& o) const {
    return std::tie(tex, flags, rate, mode, first, last, nv) < std::tie(o.tex, o.flags, o.rate, o.mode, o.first, o.last, o.nv);
  }
};
struct Stat {
  uint32_t calls = 0, steps = 0;
};
std::map<Key, Stat> g_stats;
DWORD g_last_log = 0;
// How animated groups are drawn: 0 resident, 1 mesh not resident, 2 + TriReason of a group that fell
// to the triangle path (mesh_path.cpp).
uint64_t g_paths[16] = {};

// Modes whose step is a plain clock: 1 once, 2 loop, 3 ping-pong, 6 (steps while state bit 0 is set).
// 4 (random) and 5 (flicker with random holds) read the elapsed time for their own timing.
bool steady_mode(uint8_t mode) { return mode == 1 || mode == 2 || mode == 3 || mode == 6; }

void trace_log() {
  const DWORD now = GetTickCount();
  if (now - g_last_log < 3000) return;
  const double secs = g_last_log ? (now - g_last_log) / 1000.0 : 3.0;
  g_last_log = now;
  std::vector<std::pair<Key, Stat>> v(g_stats.begin(), g_stats.end());
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second.calls > b.second.calls; });
  U9R_LOG("anim trace: %zu animated group kinds in %.1f s", v.size(), secs);
  U9R_LOG("anim trace: animated group draws by path: resident %llu, mesh not resident %llu, triangle path by reason "
          "planes %llu translucent %llu second %llu depth %llu near %llu far %llu ui %llu",
          g_paths[0], g_paths[1], g_paths[3], g_paths[4], g_paths[5], g_paths[6], g_paths[7], g_paths[8], g_paths[9]);
  std::memset(g_paths, 0, sizeof(g_paths));
  for (size_t i = 0; i < v.size() && i < 30; ++i) {
    const Key& k = v[i].first;
    const Stat& s = v[i].second;
    U9R_LOG("anim trace:   tex %08x flags %08x verts %u rate %u mode %u frames %u..%u: %u updates, %.1f frame "
            "changes/s",
            k.tex, k.flags, k.nv, k.rate, k.mode, k.first, k.last, s.calls, s.steps / secs);
  }
  g_stats.clear();
}

void __fastcall hk_anim(uint8_t* geo) {
  const bool animated = geo && (at<uint32_t>(geo, 0) & 8);
  const int n = animated ? std::min(at<int32_t>(geo, 0x18), 256) : 0;
  uint8_t* groups = animated ? at<uint8_t*>(geo, 0x2c) : nullptr;
  uint8_t cur[256];
  DWORD step[256];
  for (int i = 0; groups && i < n; ++i) {
    cur[i] = groups[i * 0x18 + kCur];
    step[i] = at<DWORD>(groups + i * 0x18, kStep);
  }
  const DWORD now = GetTickCount();
  orig_anim(geo);
  for (int i = 0; groups && i < n; ++i) {
    uint8_t* g = groups + i * 0x18;
    const uint8_t rate = g[kRate];
    // Stepped this call (step time reset): keep the remainder.
    if (g_rate_fix && rate && step[i] && steady_mode(g[kMode]) && at<DWORD>(g, kStep) != step[i]) {
      const DWORD frames = rate * (now - step[i]) / 1000;
      if (frames) {
        const DWORD carried = step[i] + frames * 1000 / rate;
        if (carried <= now && now - carried < 1000) at<DWORD>(g, kStep) = carried;
      }
    }
    if (config().trace_anim && g[kLast] > g[kFirst]) {
      Key k{at<uint32_t>(g, 0), at<uint32_t>(g, 4), rate, g[kMode], g[kFirst], g[kLast], at<uint32_t>(geo, 0x10)};
      Stat& s = g_stats[k];
      ++s.calls;
      if (g[kCur] != cur[i]) ++s.steps;
    }
  }
  if (config().trace_anim) trace_log();
}

}  // namespace

void install() {
  const Config& cfg = config();
  g_rate_fix = cfg.animation_rate_fix;
  if (!cfg.trace_anim && !g_rate_fix) return;
  static const uint8_t k_anim[] = {0x83, 0xec, 0x0c, 0x55, 0x8b, 0xe9, 0x56};
  hook::install(0x576830, k_anim, &hk_anim, &orig_anim, "texture frame animation (0x576830)");
}

void note_path(const uint8_t* geo, const uint8_t* group, int path) {
  if (!config().trace_anim || !(at<uint32_t>(geo, 0) & 8) || group[kLast] <= group[kFirst]) return;
  if (path >= 0 && path < 16) ++g_paths[path];
}

}  // namespace u9r::anim
