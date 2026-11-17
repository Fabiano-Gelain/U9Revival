#include "glide2x/actor_check.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "core/config.h"
#include "core/log.h"

namespace u9r::actor_check {
namespace {

// Actor records: 512 x 0x13c at [0x98f31c]; record -> world object as 0x4f1d90 does ([0x98f320][i+1],
// else [[0x91f0e0]+0xd0]+0x34 + record[0]). Problems looked for, each the precondition of a known
// crash family (RE_NOTES "Engine crashes and guards"):
//  - no object: alive (+0x34) in the current area (+0x58) without a world object (0x4f3bb0, 0x61de8a).
//    Records with +0x48 bit 0x800 (spawned/pooled creatures, 478+ and a few others) lack one in normal
//    play (18 of them in the 2026-11-17 bridge snapshot, none without the bit): counted, not listed;
//  - missing cell record: active object (entry +0x14 & 0x10, the filter of 0x4b5d00) whose cell is
//    loaded but whose slot record +0xc is null: 0x4bf7e0 returns null and 0x4b5f99 crashes;
//  - cell not loaded: same object, cell data null; 0x573620 would load it on demand (0x572cd0), so
//    no crash, but it means simulation reaches outside the loaded set.
// Everything is replicated read-only: 0x573620 itself must not be called (it loads cells).
enum Problem { kNoObject, kNoCellRecord, kCellNotLoaded, kProblems };
const char* const kNames[kProblems] = {"no world object", "missing cell record", "cell not loaded"};

struct Scan {
  int live = 0, active = 0, pooled = 0;
  int count[kProblems] = {};
  int first[kProblems][8] = {};
};

// Actors of other areas resolve through the record[0] fallback to objects of their own map, whose
// cells are meaningless in the current one (bridge snapshot: 53 such, all "cell not loaded"), so
// only actors in the current area are classified. During world loads the fallback base can still be
// stale: check the pointer before reading it rather than leaning on the __try (a first-chance AV
// would also land in the crash log).
bool readable(uint32_t p) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(reinterpret_cast<const void*>(uintptr_t(p)), &mbi, sizeof(mbi))) return false;
  return mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
         uintptr_t(p) + 0x18 <= uintptr_t(mbi.BaseAddress) + mbi.RegionSize;
}

using ObjectPosFn = void(__fastcall*)(const void* object, void*, int32_t* out);  // 0x4be730, read-only

int classify(const uint8_t* obj) {
  const uint32_t slot = *reinterpret_cast<const uint32_t*>(obj + 0x14) >> 21;
  if (slot == 0 || slot == 0x7fe || slot == 0x7ff) return -1;  // not placed in a map cell (0x4cd220)
  const auto* map = *reinterpret_cast<const uint8_t* const*>(0xad127c);
  const auto* grid = map ? *reinterpret_cast<const uint8_t* const*>(map + 0x64) : nullptr;
  if (!grid) return -1;
  int32_t pos[3] = {};
  reinterpret_cast<ObjectPosFn>(0x4be730)(obj, nullptr, pos);
  const int cx = pos[0] >> 10, cy = pos[1] >> 10;
  if (cx < 0 || cy < 0 || cx >= (*reinterpret_cast<const int32_t*>(grid + 0x30) >> 3) ||
      cy >= (*reinterpret_cast<const int32_t*>(grid + 0x2c) >> 3))
    return -1;
  const auto* cells = *reinterpret_cast<const uint8_t* const*>(map + 0x44);
  const uint8_t* cell = cells + (cy * *reinterpret_cast<const int32_t*>(map + 0x4c) + cx) * 0x28;
  const auto* data = *reinterpret_cast<const uint8_t* const*>(cell + 0x10);
  if (!data) return kCellNotLoaded;
  return *reinterpret_cast<const uint32_t*>(data + slot * 0x10 + 0xc) ? -1 : kNoCellRecord;
}

bool scan(Scan& s) {
  __try {
    const auto* recs = *reinterpret_cast<const uint8_t* const*>(0x98f31c);
    const auto* objects = *reinterpret_cast<const uint32_t* const*>(0x98f320);
    const auto* cam = *reinterpret_cast<const uint8_t* const*>(0x850228);
    const auto* area_obj = cam ? *reinterpret_cast<const uint8_t* const*>(cam + 0xcc) : nullptr;
    if (!recs || !objects || !area_obj) return false;
    const uint32_t area = *reinterpret_cast<const uint32_t*>(area_obj + 0x20);
    const auto* holder = *reinterpret_cast<const uint8_t* const*>(0x91f0e0);
    const auto* sub = holder ? *reinterpret_cast<const uint8_t* const*>(holder + 0xd0) : nullptr;
    const uint32_t obj_base = sub ? *reinterpret_cast<const uint32_t*>(sub + 0x34) : 0;
    for (int i = 0; i < 512; ++i) {
      const uint8_t* r = recs + i * 0x13c;
      uint32_t obj = objects[i + 1];
      if (!obj && *reinterpret_cast<const uint32_t*>(r) && obj_base) obj = obj_base + *reinterpret_cast<const uint32_t*>(r);
      const bool alive = *reinterpret_cast<const int16_t*>(r + 0x34) != 0;
      const bool here = *reinterpret_cast<const uint32_t*>(r + 0x58) == area;
      if (alive && here) ++s.live;
      int problem = -1;
      if (!obj) {
        if (alive && here) {
          if (*reinterpret_cast<const uint32_t*>(r + 0x48) & 0x800) ++s.pooled;
          else problem = kNoObject;
        }
      } else if (here && readable(obj) && *reinterpret_cast<const uint32_t*>(obj + 0x14) & 0x10) {
        ++s.active;
        problem = classify(reinterpret_cast<const uint8_t*>(uintptr_t(obj)));
      }
      if (problem < 0) continue;
      if (s.count[problem] < 8) s.first[problem][s.count[problem]] = i;
      ++s.count[problem];
    }
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

DWORD g_next = 0, g_summary = 0;
char g_last[512];
uint64_t g_scans = 0, g_totals[kProblems] = {};

}  // namespace

void frame() {
  const int interval = config().actor_check_s;
  if (interval <= 0) return;
  const DWORD t = GetTickCount();
  if (int(t - g_next) < 0) return;
  g_next = t + DWORD(interval) * 1000;
  Scan s;
  if (!scan(s)) return;
  ++g_scans;
  char line[512];
  int len = std::snprintf(line, sizeof(line), "%d alive here, %d active objects, %d pooled without object", s.live,
                          s.active, s.pooled);
  for (int p = 0; p < kProblems; ++p) {
    g_totals[p] += s.count[p];
    if (!s.count[p]) continue;
    len += std::snprintf(line + len, sizeof(line) - len, "; %s %d:", kNames[p], s.count[p]);
    for (int k = 0; k < s.count[p] && k < 8; ++k) len += std::snprintf(line + len, sizeof(line) - len, " %d", s.first[p][k]);
  }
  // Problems are logged when they change; the plain counts every 60 s.
  const bool problems = s.count[0] || s.count[1] || s.count[2];
  const char* tail = std::strchr(line, ';');
  const char* last_tail = std::strchr(g_last, ';');
  const bool changed = (tail == nullptr) != (last_tail == nullptr) || (tail && std::strcmp(tail, last_tail) != 0);
  if (changed || t - g_summary >= 60000) {
    g_summary = t;
    U9R_LOG("actor check: %s%s", line, problems ? "" : " (no problems)");
    if (!changed)
      U9R_LOG("actor check: %llu scans; actor-scans with %s %llu, %s %llu, %s %llu", g_scans, kNames[0], g_totals[0],
              kNames[1], g_totals[1], kNames[2], g_totals[2]);
  }
  std::memcpy(g_last, line, sizeof(line));
}

}  // namespace u9r::actor_check
