#include "glide2x/cell_stream.h"

#include <windows.h>

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstring>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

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

// The in-game visible-set builder 0x571ab0 (fastcall map) rasterizes the camera's ground footprint
// into cells, so turning the camera unloads and reloads cells. It has an unused radius mode (camera
// +0xf0 == 0: every cell within R = 1 / camera[+0xac] of the viewpoint cell), whose polygon counts
// [ebp-0x58]/[ebp-0x48] are only written on the frustum path. CellRadius takes that mode with R from
// the INI: 0x571b65 sets R and continues at the clamp's end (0x571ba8), 0x571bbd zeroes both counts
// and jumps to the cell loop (0x5720db).
int g_radius = 0;
const uint32_t g_after_radius = 0x571ba8, g_cell_loop = 0x5720db;

__declspec(naked) void radius_stub() {
  __asm {
    mov dword ptr [ebp - 0x50], eax
    mov eax, g_radius
    jmp dword ptr [g_after_radius]
  }
}

__declspec(naked) void counts_stub() {
  __asm {
    mov dword ptr [ebp - 0x58], 0
    mov dword ptr [ebp - 0x48], 0
    jmp dword ptr [g_cell_loop]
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
  g_radius = config().cell_radius;
  static const uint8_t k_radius[] = {0x8b, 0xb9, 0xf0, 0x00, 0x00, 0x00, 0x89, 0x45, 0xb0};
  static const uint8_t k_counts[] = {0x8b, 0x81, 0xf0, 0x00, 0x00, 0x00, 0x85, 0xc0, 0x0f, 0x84, 0x10, 0x05, 0x00, 0x00};
  if (jump_patch(0x571b65, k_radius, sizeof(k_radius), &radius_stub, "cell set radius (0x571b65)") &&
      jump_patch(0x571bbd, k_counts, sizeof(k_counts), &counts_stub, "cell set radius counts (0x571bbd)"))
    U9R_LOG("cell stream: visible cells = square of %d cells around the viewpoint (%d cells)", g_radius,
            (2 * g_radius + 1) * (2 * g_radius + 1));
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
