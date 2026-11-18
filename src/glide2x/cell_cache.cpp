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
// Kept cells (in the current set); a node is used only after its cell's slot still points to it, as
// another path (map change) may have freed it.
struct Queued {
  uint8_t* node;
  int x, y;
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
  std::vector<uint8_t*> first, later;
  for (auto* n = at<uint8_t*>(list(map, old), 4); n; n = at<uint8_t*>(n, 4)) {
    if (!leaving_active(map, n, cur, old)) continue;
    const bool queued = map == g_queue_map &&
                        std::find_if(g_queue.begin(), g_queue.end(), [&](const Queued& q) { return q.node == n; }) !=
                            g_queue.end();
    (queued ? first : later).push_back(n);
  }
  first.insert(first.end(), later.begin(), later.end());
  g_queue.clear();
  g_queue_map = map;
  for (size_t i = size_t(g_budget); i < first.size(); ++i) {
    uint8_t* n = first[i];
    uint8_t* c = cell(map, n);
    const int x = at<int>(n, 0xc), y = at<int>(n, 0x10);
    if (at<uint32_t>(c, 0x1c) & 8) kCellBit3(map, nullptr, x, y);
    kListRemove(list(map, old), nullptr, n);
    at<void*>(c, old * 4) = nullptr;
    kListPushFront(list(map, cur), nullptr, n);
    at<void*>(c, cur * 4) = n;
    g_queue.push_back({n, x, y});
    ++g_deferred;
  }
  g_flushed_now = true;
  kFlush(map);
}

void drain(uint8_t* map) {
  if (map != g_queue_map || g_queue.empty()) return;
  const int cur = at<int>(map, 0x18), old = at<int>(map, 0x1c);
  if (cur < 0 || cur > 1 || old < 0 || old > 1 || cur == old || at<uint8_t*>(list(map, old), 4)) return;
  const int64_t t0 = now();
  int moved = 0;
  while (!g_queue.empty() && moved < g_budget) {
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

void __fastcall hk_update(void* map, void* edx, void* viewpoint, int a, int* b, int stream) {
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
    U9R_LOG("cell unload: deferred %llu cells, deactivated later %llu in %llu flushes (%.1f ms, max %.2f ms), queued %zu",
            g_deferred, g_drained, g_drain_calls, g_drain_q * k, g_drain_max_q * k, g_queue.size());
    g_deferred = g_drained = g_drain_calls = 0;
    g_drain_q = g_drain_max_q = 0;
  }
}

void install() {
  if (config().cell_unload_budget > 0 && config().draw_distance > 0) {
    g_budget = config().cell_unload_budget;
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
