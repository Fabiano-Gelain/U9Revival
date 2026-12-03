#include "glide2x/collision_fast.h"

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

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

// TraceFrames: steps of the current walk by loop. A min node moving right and a max node moving left
// can have no effect when the owner has no contacts ("pure"); the other two loops test overlaps.
int g_steps[4];
struct CallerStats {
  uint64_t calls = 0, steps = 0, head_calls = 0, head_steps = 0;
};
std::unordered_map<uint32_t, CallerStats> g_callers;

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

// VerifyCollision: every swap the shortcut would only relink goes through 0x564340 instead, and the
// state it could touch is compared before/after: both owners' contact lists (entries and their six
// fields), their +0x4c flags and the pair-test counter, which must have grown exactly as the
// shortcut would have counted. The game runs the stock path; mismatches are only logged.
uint64_t g_verified = 0, g_mismatches = 0, g_dup_verified = 0, g_dup_mismatches = 0;

uint32_t contact_digest(const uint8_t* obj) {
  uint32_t h = 2166136261u;
  auto mix = [&](uint32_t v) { h = (h ^ v) * 16777619u; };
  mix(flags(obj));
  auto* c = *reinterpret_cast<const uint32_t* const*>(obj + 0x78);
  for (int i = 0; c && i < 512; ++i) {
    mix(uint32_t(uintptr_t(c)));
    for (int k = 0; k < 6; ++k) mix(c[k]);
    c = reinterpret_cast<const uint32_t*>(uintptr_t(reinterpret_cast<const uint8_t*>(c[1]) == obj ? c[3] : c[4]));
  }
  return h;
}

void verify_relink(Node* l, uint32_t axis, bool counted) {
  Node* r = l->next;
  const uint8_t *a = l->owner, *b = r->owner;
  const uint32_t da = contact_digest(a), db = contact_digest(b);
  const int pairs = g_stat_pair_tests;
  kSwap(l, nullptr, axis);
  ++g_verified;
  const bool links = l->prev == r && r->next == l;
  const bool counter = g_stat_pair_tests == pairs + (counted ? 1 : 0);
  if (links && counter && contact_digest(a) == da && contact_digest(b) == db) return;
  if (g_mismatches++ < 8)
    U9R_LOG("verify collision: swap of %08x (value %d) and %08x (value %d) did more than relink: links %d, pair counter "
            "%d -> %d (expected +%d), contacts A %s, B %s",
            unsigned(uintptr_t(a)), l->value, unsigned(uintptr_t(b)), r->value, int(links), pairs, g_stat_pair_tests,
            int(counted), contact_digest(a) == da ? "same" : "changed", contact_digest(b) == db ? "same" : "changed");
}

void swap(Node* l, uint32_t axis) {
  Node* r = l->next;
  const uint8_t *a = l->owner, *b = r->owner;
  bool effect = false, counted = false;
  if (!(l->value & 1)) {  // max passing ...
    if ((r->value & 1) && a != b && ((flags(a) & 1) || (flags(b) & 1))) {  // ... a min
      if (overlap(a, b)) effect = true;
      else counted = true;
    }
  } else if (!(r->value & 1)) {  // min passing a max
    effect = !(flags(a) & 0x4240) && !(flags(b) & 0x4240) && *reinterpret_cast<void* const*>(a + 0x78) &&
             share_contact(a, b);
  }
  if (!effect && config().verify_collision) return verify_relink(l, axis, counted);
  if (counted) ++g_stat_pair_tests;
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
    while (p->prev && p->value < p->prev->value) swap(p->prev, axis), ++g_steps[0];
    while (p->next && (p->value >= p->next->value || p->owner == p->next->owner)) swap(p, axis), ++g_steps[1];
  } else {
    while (p->next && p->value > p->next->value) swap(p, axis), ++g_steps[2];
    while (p->prev && p->value <= p->prev->value) swap(p->prev, axis), ++g_steps[3];
  }
}

void log_callers() {
  std::vector<std::pair<uint32_t, CallerStats>> v(g_callers.begin(), g_callers.end());
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second.steps > b.second.steps; });
  for (size_t i = 0; i < v.size() && i < 8; ++i)
    U9R_LOG("collision walk: caller %x: %llu calls, %llu steps; from the list head %llu calls, %llu steps", v[i].first,
            v[i].second.calls, v[i].second.steps, v[i].second.head_calls, v[i].second.head_steps);
}

void bubble_traced(Node* n, uint32_t axis, uint32_t ret) {
  const bool head = !n->prev;
  const bool no_contacts = !*reinterpret_cast<void* const*>(n->owner + 0x78);
  g_steps[0] = g_steps[1] = g_steps[2] = g_steps[3] = 0;
  LARGE_INTEGER t0, t1;
  QueryPerformanceCounter(&t0);
  bubble_exact(n, axis);
  QueryPerformanceCounter(&t1);
  const int steps = g_steps[0] + g_steps[1] + g_steps[2] + g_steps[3];
  const int pure = no_contacts ? g_steps[1] + g_steps[3] : 0;
  frame_trace::add_walk(steps, head ? steps : 0, pure, t1.QuadPart - t0.QuadPart);
  auto& c = g_callers[ret];
  ++c.calls;
  c.steps += steps;
  if (head) ++c.head_calls, c.head_steps += steps;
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
  if (frame_trace::enabled()) bubble_traced(n, axis, uint32_t(uintptr_t(_ReturnAddress())));
  else bubble_exact(n, axis);
  const DWORD t = GetTickCount();
  if (t - g_last_log > 10000) {
    g_last_log = t;
    U9R_LOG("collision walk: %llu swaps relinked here, %llu through 0x564340", g_relinked, g_engine_swaps);
    if (config().verify_collision)
      U9R_LOG("verify collision: %llu relink-only swaps checked, %llu mismatches; duplicate search %llu checked, %llu "
              "mismatches", g_verified, g_mismatches, g_dup_verified, g_dup_mismatches);
    if (frame_trace::enabled()) log_callers();
  }
  return 0;
}

// Narrow phase 0x56bdb0 (fastcall(contact)) keeps the triangles of the other object that overlap
// this object's box in a list at contact +0x34 (nodes: +0 triangle, +4, +8 flag, +0xc next). Before
// adding a triangle found by its cursor scans it walks the whole list for a duplicate (0x56c474..
// 0x56c48d): O(n^2), the top sample address of the collision code (M9). The list only grows by that
// insert during one call (pruned at its start), so a set built from it on the first search and fed
// by every "not found" (always followed by the insert at 0x56c48f) answers exactly the same.
using NarrowFn = void(__fastcall*)(int* contact);
NarrowFn orig_narrow;
uint32_t g_gen = 1, g_set_gen = 0;
const uint8_t* g_set_contact = nullptr;
bool g_set_linear = false;
uint32_t g_set_count = 0;
struct SetSlot {
  uint32_t key, gen;
};
constexpr uint32_t kSetBits = 12, kSetSize = 1u << kSetBits, kSetMax = kSetSize / 2;
SetSlot g_set[kSetSize];

// A collision object's model (+0x68) is a mesh whose LOD 0 geometry is +0xac; the triangle scan
// (0x56c18b: [[model+0xac]+0x30]) does not check it, and a mesh without geometry crashed it while
// 0x4366d0 settled objects around a dropped item (user 2026-12-02, read 0x30 at 0x56c194). With no
// geometry there are no triangles to overlap, so the contact is left empty.
uint32_t g_no_geometry = 0;
bool missing_geometry(const uint8_t* coll, const int* contact) {
  const uint8_t* model = coll ? *reinterpret_cast<const uint8_t* const*>(coll + 0x68) : nullptr;
  if (!model || *reinterpret_cast<const void* const*>(model + 0xac)) return false;
  if (g_no_geometry++ < 16) {
    const uint8_t* owner = *reinterpret_cast<const uint8_t* const*>(coll + 0x50);
    U9R_LOG("collision: narrow phase skipped, model %08x has no LOD 0 geometry (contact %08x, collision object "
            "%08x flags %08x, owner %08x vtable %08x; moving object %08x)",
            unsigned(uintptr_t(model)), unsigned(uintptr_t(contact)), unsigned(uintptr_t(coll)),
            *reinterpret_cast<const uint32_t*>(coll + 0x4c), unsigned(uintptr_t(owner)),
            owner ? *reinterpret_cast<const uint32_t*>(owner) : 0u, unsigned(contact[0]));
  }
  return true;
}

void __fastcall narrow(int* contact) {
  ++g_gen;
  // Only the other object's triangles are scanned; this object takes part through its box.
  if (missing_geometry(reinterpret_cast<const uint8_t*>(contact[1]), contact)) return;
  orig_narrow(contact);
}

bool set_insert(uint32_t key) {  // false if already present
  uint32_t h = ((key >> 4) * 2654435761u) >> (32 - kSetBits);
  for (;; h = (h + 1) & (kSetSize - 1)) {
    SetSlot& s = g_set[h];
    if (s.gen != g_set_gen) {
      s = {key, g_set_gen};
      ++g_set_count;
      return true;
    }
    if (s.key == key) return false;
  }
}

int find_dup_fast(const uint8_t* contact, uint32_t key);

// VerifyCollision: the set's answer against the stock list walk (0x56c474..0x56c48d).
int __cdecl find_dup(const uint8_t* contact, uint32_t key) {
  const int fast = find_dup_fast(contact, key);
  if (!config().verify_collision) return fast;
  int linear = 0;
  for (const uint8_t* n = *reinterpret_cast<const uint8_t* const*>(contact + 0x34); n;
       n = *reinterpret_cast<const uint8_t* const*>(n + 0xc))
    if (*reinterpret_cast<const uint32_t*>(n) == key) linear = 1;
  ++g_dup_verified;
  if (linear != fast && g_dup_mismatches++ < 8)
    U9R_LOG("verify collision: duplicate search for %08x in contact %08x: set %d, list %d", key,
            unsigned(uintptr_t(contact)), fast, linear);
  return linear;
}

int find_dup_fast(const uint8_t* contact, uint32_t key) {
  const uint8_t* const* head = reinterpret_cast<const uint8_t* const*>(contact + 0x34);
  if (g_set_gen != g_gen || g_set_contact != contact) {
    g_set_gen = g_gen, g_set_contact = contact, g_set_count = 0, g_set_linear = false;
    for (const uint8_t* n = *head; n; n = *reinterpret_cast<const uint8_t* const*>(n + 0xc)) {
      if (g_set_count >= kSetMax) {
        g_set_linear = true;
        break;
      }
      set_insert(*reinterpret_cast<const uint32_t*>(n));
    }
  }
  if (!g_set_linear) {
    if (g_set_count < kSetMax) return set_insert(key) ? 0 : 1;
    g_set_linear = true;  // Too full to stay fast: the list walk from here on.
  }
  for (const uint8_t* n = *head; n; n = *reinterpret_cast<const uint8_t* const*>(n + 0xc))
    if (*reinterpret_cast<const uint32_t*>(n) == key) return 1;
  return 0;
}

const void* g_dup_found = reinterpret_cast<const void*>(0x56c4b7);
const void* g_dup_insert = reinterpret_cast<const void*>(0x56c48f);

__declspec(naked) void dup_stub() {
  __asm {
    push dword ptr [ebp - 0x14]
    push edi
    call find_dup
    add esp, 8
    test eax, eax
    jnz found
    jmp g_dup_insert
  found:
    jmp g_dup_found
  }
}

}  // namespace

void install() {
  g_enabled = config().collision_shortcut;
  if (!g_enabled && !config().trace_frames) return;
  static const uint8_t k_bubble[] = {0x56, 0x8b, 0xf1, 0x57, 0xf6, 0x06, 0x01};
  hook::install(0x564540, k_bubble, &bubble, &orig_bubble, "collision endpoint walk (0x564540)");
  if (g_enabled) {
    static const uint8_t k_narrow[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x48};
    static const uint8_t k_dup[] = {0x8b, 0x47, 0x34, 0x85, 0xc0, 0x74, 0x14, 0x8b, 0x4d, 0xec, 0x8b, 0x10, 0x3b, 0xd1,
                                    0x74, 0x07, 0x8b, 0x40, 0x0c, 0x85, 0xc0, 0x75, 0xf0, 0x85, 0xc0, 0x75, 0x28};
    uint8_t jmp[sizeof(k_dup)];
    std::memset(jmp, 0x90, sizeof(jmp));
    jmp[0] = 0xe9;
    const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&dup_stub) - (0x56c474 + 5));
    std::memcpy(jmp + 1, &rel, 4);
    if (hook::install(0x56bdb0, k_narrow, &narrow, &orig_narrow, "collision narrow phase (0x56bdb0)"))
      hook::patch(0x56c474, k_dup, jmp, "narrow phase duplicate search (0x56c474)");
  }
  U9R_LOG("collision walk: %s", g_enabled ? "relinks effect-free swaps itself" : "stock");
}

}  // namespace u9r::collision_fast
