#include "glide2x/memory_log.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cstdint>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/renderer.h"

namespace u9r::memory_log {
namespace {

constexpr double kMB = 1.0 / (1024.0 * 1024.0);

struct AddressSpace {
  uint64_t committed = 0, reserved = 0, largest_free = 0;
};

// u9.exe is not large-address-aware: its user space ends at 2 GB. Free space only counts in blocks
// a big allocation could use, so the largest free block is the fragmentation measure.
AddressSpace walk() {
  AddressSpace a;
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  auto* p = static_cast<uint8_t*>(si.lpMinimumApplicationAddress);
  auto* end = static_cast<uint8_t*>(si.lpMaximumApplicationAddress);
  MEMORY_BASIC_INFORMATION mbi;
  while (p < end && VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi)) {
    if (mbi.State == MEM_COMMIT) a.committed += mbi.RegionSize;
    else if (mbi.State == MEM_RESERVE) a.reserved += mbi.RegionSize;
    else if (mbi.State == MEM_FREE) a.largest_free = std::max<uint64_t>(a.largest_free, mbi.RegionSize);
    p = static_cast<uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
  }
  return a;
}

DWORD g_next = 0;
uint64_t g_peak_used = 0, g_min_free = UINT64_MAX;

void log_now(const char* when) {
  const AddressSpace a = walk();
  const uint64_t used = a.committed + a.reserved;
  g_peak_used = std::max(g_peak_used, used);
  g_min_free = std::min(g_min_free, a.largest_free);
  PROCESS_MEMORY_COUNTERS_EX pm{};
  pm.cb = sizeof(pm);
  GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof(pm));
  uint64_t local = 0, budget = 0, nonlocal = 0;
  const bool vid = glide::renderer().video_memory(local, budget, nonlocal);
  U9R_LOG("memory%s: address space used %.0f MB (committed %.0f, reserved %.0f), peak %.0f; largest free block %.0f MB "
          "(lowest %.0f); private %.0f MB (peak %.0f), working set %.0f MB; video local %.0f / budget %.0f MB, "
          "non-local %.0f MB%s",
          when, used * kMB, a.committed * kMB, a.reserved * kMB, g_peak_used * kMB, a.largest_free * kMB,
          g_min_free * kMB, pm.PrivateUsage * kMB, pm.PeakPagefileUsage * kMB, pm.WorkingSetSize * kMB, local * kMB,
          budget * kMB, nonlocal * kMB, vid ? "" : " (no device)");
}

}  // namespace

void frame() {
  const int interval = config().memory_log_s;
  if (interval <= 0) return;
  const DWORD t = GetTickCount();
  if (g_next && int(t - g_next) < 0) return;
  g_next = t + DWORD(interval) * 1000;
  log_now("");
}

void final_report() {
  if (config().memory_log_s > 0) log_now(" (window close)");
}

}  // namespace u9r::memory_log
