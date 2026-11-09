#include "glide2x/collision_fast.h"

#include <windows.h>

#include <cstdint>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/frame_trace.h"

// u9.exe's collision broadphase is a 2D sweep and prune (RE_NOTES M6). Each object has 4 endpoint
// nodes (0x10 bytes from obj+4: min x, min y, max x, max y; +0 value, odd for min (2v - 1) and even
// for max (2v + 2); +4 owner; +8 next; +0xc prev) in one sorted list per axis. 0x564540
// thiscall(node, axis) moves a node into place by repeated 0x564340 thiscall(L, axis) swaps of a node
// L with L->next. Objects re-entering the world start at the head of the list (or park there), so
// with a long draw distance thousands of walks crossed the whole list on a camera cut.
//
// This is 0x564540 with the same loops and conditions, but a swap that can have no effect besides
// relinking is done here instead of through 0x564340. From 0x564340: a max L passing a min R of
// another object, when either owner has +0x4c bit 0, counts a pair test (0x98c7a0) and on 2D overlap
// creates or reactivates their contact; a min L passing a max R, when neither owner has +0x4c &
// 0x4240 and L's owner has contacts, marks their contact separated if there is one. Every other swap
// only relinks. Here: no overlap means no contact work (the count is kept), and the separation case
// goes to 0x564340 whenever the two objects share a contact.
namespace u9r::collision_fast {
namespace {

struct Node {
  int32_t value;
  uint8_t* owner;
  Node* next;
  Node* prev;
};

using BubbleFn = uint64_t(__fastcall*)(Node*, void*, uint32_t);
using SwapFn = uint64_t(__fastcall*)(Node*, void*, uint32_t);
BubbleFn orig_bubble;
const auto kSwap = reinterpret_cast<SwapFn>(0x564340);
int& g_stat_pair_tests = *reinterpret_cast<int*>(0x98c7a0);

bool g_enabled = false;
uint64_t g_relinked = 0, g_engine_swaps = 0;
DWORD g_last_log = 0;

int32_t at(const uint8_t* obj, int off) { return *reinterpret_cast<const int32_t*>(obj + off); }
uint32_t flags(const uint8_t* obj) { return *reinterpret_cast<const uint32_t*>(obj + 0x4c); }

// 0x564340's overlap test (+0x04/+0x14 min x/y, +0x24/+0x34 max x/y).
bool overlap(const uint8_t* a, const uint8_t* b) {
  return at(a, 0x14) < at(b, 0x34) && at(b, 0x14) < at(a, 0x34) && at(a, 0x04) < at(b, 0x24) && at(b, 0x04) < at(a, 0x24);
}

// Contact list entries: [1] object A, [2] object B, [3] next entry for A, [4] next entry for B.
bool share_contact(const uint8_t* a, const uint8_t* b) {
  auto* c = *reinterpret_cast<uint8_t* const* const*>(a + 0x78);
  while (c) {
    const auto* x = reinterpret_cast<const uint8_t*>(c[1]);
    const auto* y = reinterpret_cast<const uint8_t*>(c[2]);
    if ((x == a && y == b) || (x == b && y == a)) return true;
    c = reinterpret_cast<uint8_t* const*>(x == a ? c[3] : c[4]);
  }
  return false;
}

// 0x564340's relink (0x5644f4): L and R = L->next trade places.
void relink(Node* l) {
  Node* r = l->next;
  if (l->prev) l->prev->next = r;
  r->prev = l->prev;
  l->prev = r;
  l->next = r->next;
  if (l->next) l->next->prev = l;
  r->next = l;
}

void swap(Node* l, uint32_t axis) {
  Node* r = l->next;
  const uint8_t *a = l->owner, *b = r->owner;
  bool effect = false;
  if (!(l->value & 1)) {  // max passing ...
    if ((r->value & 1) && a != b && ((flags(a) & 1) || (flags(b) & 1))) {  // ... a min
      if (overlap(a, b)) effect = true;
      else ++g_stat_pair_tests;
    }
  } else if (!(r->value & 1)) {  // min passing a max
    effect = !(flags(a) & 0x4240) && !(flags(b) & 0x4240) && *reinterpret_cast<void* const*>(a + 0x78) &&
             share_contact(a, b);
  }
  if (effect) {
    kSwap(l, nullptr, axis);
    ++g_engine_swaps;
  } else {
    relink(l);
    ++g_relinked;
  }
}

// 0x564540, same loops (disassembly 0x564540-0x5645d4).
void bubble_exact(Node* p, uint32_t axis) {
  if (p->value & 1) {
    while (p->prev && p->value < p->prev->value) swap(p->prev, axis);
    while (p->next && (p->value >= p->next->value || p->owner == p->next->owner)) swap(p, axis);
  } else {
    while (p->next && p->value > p->next->value) swap(p, axis);
    while (p->prev && p->value <= p->prev->value) swap(p->prev, axis);
  }
}

uint64_t __fastcall bubble(Node* n, void* edx, uint32_t axis) {
  if (!g_enabled) {
    const bool trace = frame_trace::enabled();
    const bool no_contacts = !*reinterpret_cast<void* const*>(n->owner + 0x78);
    const int swaps0 = trace ? frame_trace::swap_count() : 0;
    const uint64_t r = orig_bubble(n, edx, axis);
    if (trace) frame_trace::add_bubble(frame_trace::swap_count() - swaps0, no_contacts);
    return r;
  }
  bubble_exact(n, axis);
  const DWORD t = GetTickCount();
  if (t - g_last_log > 10000) {
    g_last_log = t;
    U9R_LOG("collision walk: %llu swaps relinked here, %llu through 0x564340", g_relinked, g_engine_swaps);
  }
  return 0;
}

}  // namespace

void install() {
  g_enabled = config().collision_shortcut;
  if (!g_enabled && !config().trace_frames) return;
  static const uint8_t k_bubble[] = {0x56, 0x8b, 0xf1, 0x57, 0xf6, 0x06, 0x01};
  hook::install(0x564540, k_bubble, &bubble, &orig_bubble, "collision endpoint walk (0x564540)");
  U9R_LOG("collision walk: %s", g_enabled ? "relinks effect-free swaps itself" : "stock");
}

}  // namespace u9r::collision_fast
