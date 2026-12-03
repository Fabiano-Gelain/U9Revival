#include "glide2x/cell_cache.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

// The per-frame map update (0x5733e0 -> 0x571ab0/0x570d30) rebuilds the visible cell set on every view
// change: set i is the list at map+0x20+i*0xc (+4 head; node +4 next, +0xc/+0x10 cell x/y), map+0x18
// the set being built, +0x1c the previous one; cell = [map+0x44] + (y*[map+0x4c] + x)*0x28, cell slot
// i (+i*4) holds its node in set i, cell +0x1c bit 1 = active. A cell still visible is moved from the
// previous set by 0x5727c0; the flush 0x5728e0 (called at 0x5733db) then deactivates every cell left
// in the previous set (0x4cb5f0: all its objects removed). With a long draw distance, objects in those
// cells are still drawn and simulated, and their scripts reactivate their own cells (0x57cf11 ->
// 0x4c4e40 -> 0x570270) a few seconds later: on dialog camera changes 80-140 cells per frame, most of
// them deactivated 3-30 s earlier, 100-400 ms frames (RE_NOTES M6). 0x570270 activates a node of
// the current set: the cells come back into view (dialog camera NPC <-> Avatar) as new, inactive
// nodes and are activated on demand.
namespace u9r::cell_cache {
namespace {

using ListFn = void(__fastcall*)(void* list, void*, void* node);  // thiscall(list, node) ret 4
using CellFn = void(__fastcall*)(void* map, void*, int x, int y);  // thiscall(map, x, y) ret 8
const auto kListRemove = reinterpret_cast<ListFn>(0x5e0d50);
const auto kListPushFront = reinterpret_cast<ListFn>(0x5e0bd0);
const auto kCellBit3 = reinterpret_cast<CellFn>(0x5758d0);
const auto kFlush = reinterpret_cast<void(__fastcall*)(void*)>(0x5728e0);

DWORD g_last_log = 0;

int64_t now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

template <typename T>
T& at(const void* p, int off) {
  return *reinterpret_cast<T*>(static_cast<uint8_t*>(const_cast<void*>(p)) + off);
}

uint8_t* list(uint8_t* map, int set) { return map + 0x20 + set * 0xc; }
uint32_t key(const uint8_t* node) { return uint32_t(at<int>(node, 0xc)) << 16 | (uint32_t(at<int>(node, 0x10)) & 0xffff); }
uint8_t* cell(uint8_t* map, const uint8_t* node) {
  return at<uint8_t*>(map, 0x44) + (at<int>(node, 0x10) * at<int>(map, 0x4c) + at<int>(node, 0xc)) * 0x28;
}

// [Performance] CellUnloadBudget: a view change flushes at most that many active cells at once; the
// other leaving active cells are moved into the new set (0x5727c0's move of a still-visible cell) and queued. After
// each map update, when the previous set's list is empty (it is between view changes: the flush clears
// it), up to the budget of queued cells are put back into it and the stock flush 0x5728e0 deactivates
// exactly those, with its own chunk cleanup. A queued cell that the next view change finds visible
// again is moved into that set by the game and simply stays active.
int g_budget = 0;
// [Performance] CellKeepSeconds / CellKeepMax: a leaving cell is deactivated only after that long out of
// view, at most CellKeepMax kept (oldest go first). Dialog cuts alternate Avatar <-> NPC views every few
// seconds and each cut re-activated the cells the previous one had unloaded (act_re30 ~12 per cut, first
// lighting of ~630 geometries, 45-59 ms; RE_NOTES §17). At draw distance 20000 an unbounded keep ran out of
// in-memory texture ids (magenta); the 5 s log line reports their use.
int64_t g_keep_q = 0;
size_t g_keep_max = 0;
int64_t g_qpf = 1;
// Kept cells (in the current set); a node is used only after its cell's slot still points to it, as
// another path (map change) may have freed it.
struct Queued {
  uint8_t* node;
  int x, y;
  int64_t since;  // QPC when it first left the view (kept across view changes while it stays out).
};
std::vector<Queued> g_queue;
uint8_t* g_queue_map = nullptr;
bool g_flushed_now = false;  // flush_budgeted ran in this map update.
uint64_t g_deferred = 0, g_drained = 0, g_drain_calls = 0;
int64_t g_drain_q = 0, g_drain_max_q = 0;

using UpdateFn = void(__fastcall*)(void*, void*, void*, int, int*, int);
UpdateFn orig_update;

bool leaving_active(uint8_t* map, uint8_t* n, int cur, int old) {
  uint8_t* c = cell(map, n);
  return (at<uint32_t>(c, 0x1c) & 2) && !at<void*>(c, cur * 4) && at<uint8_t*>(c, old * 4) == n;
}

void __fastcall flush_budgeted(uint8_t* map) {
  const int cur = at<int>(map, 0x18), old = at<int>(map, 0x1c);
  if (cur < 0 || cur > 1 || old < 0 || old > 1 || cur == old) {
    kFlush(map);
    return;
  }
  // Cells queued earlier that are still out of view are in the old set again: they go first.
  // Oldest-out first: cells queued earlier (by their leave time), then the ones leaving now.
  const int64_t t = now();
  std::vector<std::pair<int64_t, uint8_t*>> leaving;
  for (auto* n = at<uint8_t*>(list(map, old), 4); n; n = at<uint8_t*>(n, 4)) {
    if (!leaving_active(map, n, cur, old)) continue;
    int64_t since = t;
    if (map == g_queue_map)
      for (const Queued& q : g_queue)
        if (q.node == n) since = q.since;
    leaving.push_back({since, n});
  }
  std::stable_sort(leaving.begin(), leaving.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  g_queue.clear();
  g_queue_map = map;
  // Deactivated now: out of view long enough (or over the keep cap), within the per-frame budget.
  size_t flush = 0;
  while (flush < leaving.size() && flush < size_t(g_budget) &&
         (t - leaving[flush].first >= g_keep_q || leaving.size() - flush > g_keep_max))
    ++flush;
  for (size_t i = flush; i < leaving.size(); ++i) {
    uint8_t* n = leaving[i].second;
    uint8_t* c = cell(map, n);
    const int x = at<int>(n, 0xc), y = at<int>(n, 0x10);
    if (at<uint32_t>(c, 0x1c) & 8) kCellBit3(map, nullptr, x, y);
    kListRemove(list(map, old), nullptr, n);
    at<void*>(c, old * 4) = nullptr;
    kListPushFront(list(map, cur), nullptr, n);
    at<void*>(c, cur * 4) = n;
    g_queue.push_back({n, x, y, leaving[i].first});
    ++g_deferred;
  }
  g_flushed_now = true;
  kFlush(map);
}

void drain(uint8_t* map) {
  if (map != g_queue_map || g_queue.empty()) return;
  const int cur = at<int>(map, 0x18), old = at<int>(map, 0x1c);
  if (cur < 0 || cur > 1 || old < 0 || old > 1 || cur == old || at<uint8_t*>(list(map, old), 4)) return;
  if (!at<uint8_t*>(map, 0x44)) {
    g_queue.clear();
    return;
  }
  const int64_t t0 = now();
  int moved = 0;
  // The queue is in leave order: drain while the oldest is due or the keep cap is exceeded.
  while (!g_queue.empty() && moved < g_budget &&
         (t0 - g_queue.front().since >= g_keep_q || g_queue.size() > g_keep_max)) {
    const Queued q = g_queue.front();
    g_queue.erase(g_queue.begin());
    if (q.x < 0 || q.y < 0 || q.x >= at<int>(map, 0x4c) || q.y >= at<int>(map, 0x50)) continue;
    uint8_t* n = q.node;
    uint8_t* c = at<uint8_t*>(map, 0x44) + (q.y * at<int>(map, 0x4c) + q.x) * 0x28;
    // Still ours: in the current set and active.
    if (at<uint8_t*>(c, cur * 4) != n || !(at<uint32_t>(c, 0x1c) & 2)) continue;
    kListRemove(list(map, cur), nullptr, n);
    at<void*>(c, cur * 4) = nullptr;
    kListPushFront(list(map, old), nullptr, n);
    at<void*>(c, old * 4) = n;
    ++moved;
  }
  if (!moved) return;
  kFlush(map);
  g_drained += uint64_t(moved);
  ++g_drain_calls;
  const int64_t dt = now() - t0;
  g_drain_q += dt;
  g_drain_max_q = std::max(g_drain_max_q, dt);
}

int active_cells(uint8_t* map) {
  const int cur = at<int>(map, 0x18);
  if (cur < 0 || cur > 1 || !at<uint8_t*>(map, 0x44)) return -1;
  int n = 0;
  for (auto* node = at<uint8_t*>(list(map, cur), 4); node; node = at<uint8_t*>(node, 4))
    if (at<uint32_t>(cell(map, node), 0x1c) & 2) ++n;
  return n;
}

// In-memory texture ids: 0x41de40 hands out 8000 + the first index whose pointer (manager +0x6af70 =
// +0x63270 + 8000 x 4, 0x3ff entries) is null and counts it in [0x838fa0] (all managers; 0x41df90
// decrements on release). Past index 1022 the object draws bitmap 0 (magenta). Managers [0x84f7f4] /
// [0x84f7f8] / [0x84f7fc] (RE_NOTES §16). Returns the highest index in use (-1 none).
int texture_ids(uintptr_t global) {
  const auto* mgr = *reinterpret_cast<const uint8_t* const*>(global);
  if (!mgr) return -1;
  const auto* table = reinterpret_cast<const uint32_t*>(mgr + 0x6af70);
  int top = -1;
  for (int i = 0; i < 0x3ff; ++i)
    if (table[i]) top = i;
  return top;
}

void __fastcall hk_update(void* map, void* edx, void* viewpoint, int a, int* b, int stream) {
  // A viewpoint other than map+0x60 (map change, save load after death) frees every cell's nodes and
  // the cell array itself (+0x44 = 0, width/height kept) before rebuilding: queued nodes are gone.
  if (viewpoint != at<void*>(map, 0x60) && map == g_queue_map) {
    if (!g_queue.empty()) U9R_LOG("cell unload: map change, %zu queued cells dropped", g_queue.size());
    g_queue.clear();
    g_queue_map = nullptr;
  }
  orig_update(map, edx, viewpoint, a, b, stream);
  after_map_update(static_cast<uint8_t*>(map));
}

}  // namespace

void after_map_update(uint8_t* map) {
  if (g_budget <= 0) return;
  if (!g_flushed_now) drain(map);
  g_flushed_now = false;
  const DWORD tc = GetTickCount();
  if (tc - g_last_log > 5000) {
    g_last_log = tc;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    const double k = 1000.0 / double(f.QuadPart);
    U9R_LOG("cell unload: deferred %llu cells, deactivated later %llu in %llu flushes (%.1f ms, max %.2f ms), queued %zu; "
            "active cells %d, in-memory texture ids in use %d (highest index %d/%d/%d of 1022)",
            g_deferred, g_drained, g_drain_calls, g_drain_q * k, g_drain_max_q * k, g_queue.size(), active_cells(map),
            *reinterpret_cast<const int*>(0x838fa0), texture_ids(0x84f7f4), texture_ids(0x84f7f8), texture_ids(0x84f7fc));
    g_deferred = g_drained = g_drain_calls = 0;
    g_drain_q = g_drain_max_q = 0;
  }
}

void install() {
  if (config().cell_unload_budget > 0 && config().draw_distance > 0) {
    g_budget = config().cell_unload_budget;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_qpf = f.QuadPart;
    g_keep_q = int64_t(config().cell_keep_seconds) * g_qpf;
    g_keep_max = size_t(std::max(0, config().cell_keep_max));
    static const uint8_t k_call[] = {0xe8, 0x00, 0xf5, 0xff, 0xff};  // call 0x5728e0
    uint8_t call[5] = {0xe8};
    const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&flush_budgeted) - (0x5733db + 5));
    memcpy(call + 1, &rel, 4);
    if (!hook::patch(0x5733db, k_call, call, "cell flush call (0x5733db, unload budget)")) {
      g_budget = 0;
      return;
    }
    static const uint8_t k_update[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff, 0x68, 0xfb, 0x17, 0x73, 0x00};
    hook::install(0x572d60, k_update, &hk_update, &orig_update, "map update (0x572d60, cell unload)");
    U9R_LOG("cell unload: at most %d active cells deactivated per frame", g_budget);
  }
}

}  // namespace u9r::cell_cache
