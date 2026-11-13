#include "glide2x/cell_stream.h"

#include <windows.h>

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstring>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/bitmap_ids.h"
#include "glide2x/cell_cache.h"

namespace u9r::cell_stream {
namespace {

// Map update 0x572d60 thiscall(map, viewpoint, a, b, stream) ret 0x10 advances cell streaming by one
// step per frame (docs/RE_NOTES.md "Geometry pop-in"): the nearest pending request whose load has
// finished (list map +0xb8, node +0x18 distance refreshed that frame, +0x20 loads outstanding) moves
// to the issued list (+0xc4); issued nodes with nothing outstanding move to the done list (+0xd0);
// one done node is completed (0x575b40 = the same code as 0x573309..0x573346), which creates the
// cell's objects when it is in view. At DrawDistance 20000 that leaves ~150 cells queued, so the
// view fills in over seconds. This repeats the step within a time budget after the stock one.
// Lists: struct +4 head, node +4 next (0x5e0d50 unlink, 0x5e0c00 append, both thiscall(list, node)).
constexpr uint32_t kPending = 0xb8, kIssued = 0xc4, kDone = 0xd0;
constexpr int kMaxSteps = 256;

using UpdateFn = void(__fastcall*)(void*, void*, void*, int, int*, int);
using ListFn = void(__fastcall*)(void*, void*, void*);
UpdateFn orig_update;
const auto unlink = reinterpret_cast<ListFn>(0x5e0d50);
const auto append = reinterpret_cast<ListFn>(0x5e0c00);
const auto complete_one = reinterpret_cast<void(__fastcall*)(void*)>(0x575b40);

int64_t g_qpc_per_us = 0;
uint64_t g_frames = 0, g_extra = 0, g_busy_frames = 0;
double g_max_ms = 0, g_total_ms = 0;
DWORD g_last_log = 0;

template <class T>
T& field(void* base, uint32_t off) {
  return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + off);
}
uint8_t* head(uint8_t* map, uint32_t list) { return field<uint8_t*>(map, list + 4); }

uint8_t* nearest_loaded(uint8_t* map) {
  uint8_t* best = nullptr;
  float best_d = FLT_MAX;
  for (uint8_t* n = head(map, kPending); n; n = field<uint8_t*>(n, 4)) {
    if (field<int>(n, 0x20) == 0 && field<float>(n, 0x18) < best_d) {
      best_d = field<float>(n, 0x18);
      best = n;
    }
  }
  return best;
}

// One stock streaming step; false when there was nothing to do.
bool step(uint8_t* map) {
  bool did = false;
  if (uint8_t* n = nearest_loaded(map)) {
    unlink(map + kPending, nullptr, n);
    append(map + kIssued, nullptr, n);
    did = true;
  }
  for (bool moved = true; moved;) {
    moved = false;
    for (uint8_t* n = head(map, kIssued); n; n = field<uint8_t*>(n, 4)) {
      if (field<int>(n, 0x20) == 0) {
        unlink(map + kIssued, nullptr, n);
        append(map + kDone, nullptr, n);
        moved = did = true;
        break;
      }
    }
  }
  if (head(map, kDone)) {
    complete_one(map);
    did = true;
  }
  return did;
}

int queue_len(uint8_t* map) {
  int k = 0;
  for (uint8_t* n = head(map, kPending); n && k < 100000; n = field<uint8_t*>(n, 4)) ++k;
  return k;
}

void __fastcall hk_update(void* map, void* edx, void* viewpoint, int a, int* b, int stream) {
  orig_update(map, edx, viewpoint, a, b, stream);
  cell_cache::after_map_update(static_cast<uint8_t*>(map));
  auto* m = static_cast<uint8_t*>(map);
  if (!stream || !field<void*>(m, 0x60)) return;
  ++g_frames;
  LARGE_INTEGER t0, t;
  QueryPerformanceCounter(&t0);
  const int64_t budget = int64_t(config().cell_stream_us) * g_qpc_per_us;
  int steps = 0;
  for (t = t0; steps < kMaxSteps && t.QuadPart - t0.QuadPart < budget; QueryPerformanceCounter(&t)) {
    if (!step(m)) break;
    ++steps;
  }
  if (steps) {
    const double ms = double(t.QuadPart - t0.QuadPart) / double(g_qpc_per_us) / 1000.0;
    g_extra += steps;
    ++g_busy_frames;
    g_total_ms += ms;
    g_max_ms = std::max(g_max_ms, ms);
  }
  const DWORD tick = GetTickCount();
  if (tick - g_last_log > 10000) {
    g_last_log = tick;
    U9R_LOG("cell stream: %llu extra steps in %llu of %llu frames, %.2f ms avg on those, max %.2f ms; %d pending",
            g_extra, g_busy_frames, g_frames, g_busy_frames ? g_total_ms / double(g_busy_frames) : 0.0, g_max_ms,
            queue_len(m));
    g_max_ms = 0;
  }
}

// The in-game visible-set builder 0x571ab0 (fastcall map) keeps only the cells under the camera's
// ground footprint, so turning the camera unloads cells and reloads them (objects popping in for
// seconds at DrawDistance 20000). CellRadius adds every cell within a circle around the viewpoint
// as a near cell (objects loaded) on top of that footprint:
// - 0x5720db: the loop extents (x: cx - [ebp-0x30] .. cx + edi, y: cy - [ebp-0x28] .. cy + ebx;
//   cx = [ebp-0x4c], cy = [ebp-0x50]) are widened to at least the radius;
// - 0x57221d: before the two polygon tests, a cell (x [ebp-0x1c], y [ebp-0x24]) inside the circle
//   takes the near path (0x5722fc, near flag [ebp-0x2c] already 1).
// Every cell in the set gets a terrain texture with an in-memory texture id (0x52bfb0 → 0x52b770 →
// 0x573800 → 0x41de40), and there are only 1024 (8000..9023); past that the game draws its magenta
// "default" bitmap. bitmap_ids.cpp raises that to 4096; the radius used still follows the ids in use
// (table [0x84f7f4] + bitmap_ids::pointer_table()): it shrinks within kIdsMargin of the capacity and
// grows back below kIdsMargin + 100, up to CellRadius.
constexpr int kIdsMargin = 144;
int g_radius_max = 0;
int g_radius = 0;
int g_radius_sq = -1;  // radius^2, -1 = no circle.
int g_ids = 0, g_ids_max = 0, g_shrinks = 0;
DWORD g_radius_log = 0;
void log_radius();
const uint32_t g_extents_back = 0x5720e1, g_near_path = 0x5722fc, g_polygon_test = 0x572222;

__declspec(naked) void extents_stub() {
  __asm {
    mov eax, g_radius
    test eax, eax
    jle done
    cmp dword ptr [ebp - 0x30], eax
    jge x_plus
    mov dword ptr [ebp - 0x30], eax
  x_plus:
    cmp edi, eax
    jge y_minus
    mov edi, eax
  y_minus:
    cmp dword ptr [ebp - 0x28], eax
    jge y_plus
    mov dword ptr [ebp - 0x28], eax
  y_plus:
    cmp ebx, eax
    jge done
    mov ebx, eax
  done:
    mov ecx, dword ptr [ebp - 0x4c]
    mov edx, dword ptr [ebp - 0x30]
    jmp dword ptr [g_extents_back]
  }
}

__declspec(naked) void circle_stub() {
  __asm {
    push eax
    push ecx
    mov eax, dword ptr [ebp - 0x1c]
    sub eax, dword ptr [ebp - 0x4c]
    imul eax, eax
    mov ecx, dword ptr [ebp - 0x24]
    sub ecx, dword ptr [ebp - 0x50]
    imul ecx, ecx
    add eax, ecx
    cmp eax, g_radius_sq
    pop ecx
    pop eax
    jle near_cell
    mov eax, dword ptr [ebp - 0x58]
    xor edx, edx
    jmp dword ptr [g_polygon_test]
  near_cell:
    jmp dword ptr [g_near_path]
  }
}

int ids_in_use() {
  const uint8_t* bitmaps = *reinterpret_cast<uint8_t* const*>(0x84f7f4);
  if (!bitmaps) return 0;
  const auto* table = reinterpret_cast<const int*>(bitmaps + bitmap_ids::pointer_table());
  int n = 0;
  for (int i = 0, cap = bitmap_ids::capacity(); i < cap; ++i) n += table[i] != 0;
  return n;
}

using BuildFn = void(__fastcall*)(void*);
BuildFn orig_build;

void __fastcall hk_build(void* map) {
  g_ids = ids_in_use();
  g_ids_max = std::max(g_ids_max, g_ids);
  const int high = bitmap_ids::capacity() - kIdsMargin, low = high - 100;
  if (g_ids > high && g_radius > 0) --g_radius, ++g_shrinks;
  else if (g_ids < low && g_radius < g_radius_max) ++g_radius;
  g_radius_sq = g_radius > 0 ? g_radius * g_radius : -1;
  orig_build(map);
  const DWORD tick = GetTickCount();
  if (tick - g_radius_log > 10000) {
    g_radius_log = tick;
    log_radius();
  }
}

bool jump_patch(uintptr_t at, const uint8_t* expect, size_t n, void* to, const char* name) {
  uint8_t code[16];
  std::memset(code, 0x90, sizeof(code));
  code[0] = 0xe9;
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(to) - (at + 5));
  std::memcpy(code + 1, &rel, 4);
  return hook::patch(at, expect, n, code, n, name);
}

void install_radius() {
  // Starts at 0 and grows one ring per set build while ids allow: starting at the maximum could
  // overshoot the id table in the first build.
  g_radius_max = config().cell_radius;
  static const uint8_t k_build[] = {0x55, 0x8b, 0xec, 0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff};
  static const uint8_t k_extents[] = {0x8b, 0x4d, 0xb4, 0x8b, 0x55, 0xd0};
  static const uint8_t k_circle[] = {0x8b, 0x45, 0xa8, 0x33, 0xd2};
  // Hook first: the patches need g_radius_sq maintained by it.
  if (!hook::install(0x571ab0, k_build, &hk_build, &orig_build, "visible cell set build (0x571ab0)")) return;
  if (jump_patch(0x5720db, k_extents, sizeof(k_extents), &extents_stub, "cell set extents (0x5720db)") &&
      jump_patch(0x57221d, k_circle, sizeof(k_circle), &circle_stub, "cell set circle (0x57221d)"))
    U9R_LOG("cell stream: near cells within %d cells all around, plus the camera footprint (%d texture ids)",
            g_radius_max, bitmap_ids::capacity());
}

void log_radius() {
  U9R_LOG("cell stream: circle radius %d of %d (%d shrinks), texture ids in use %d (max %d of %d)", g_radius,
          g_radius_max, g_shrinks, g_ids, g_ids_max, bitmap_ids::capacity());
}

}  // namespace

void install() {
  if (config().cell_radius > 0) install_radius();
  if (config().cell_stream_us <= 0) return;
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_qpc_per_us = std::max<int64_t>(1, f.QuadPart / 1000000);
  static const uint8_t k_update[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff, 0x68, 0xfb, 0x17, 0x73, 0x00};
  if (hook::install(0x572d60, k_update, &hk_update, &orig_update, "map update (0x572d60, cell stream)"))
    U9R_LOG("cell stream: up to %d us of extra cell streaming per frame", config().cell_stream_us);
}

}  // namespace u9r::cell_stream
