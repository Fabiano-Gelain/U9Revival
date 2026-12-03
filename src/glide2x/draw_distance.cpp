#include "glide2x/draw_distance.h"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/frame_trace.h"
#include "glide2x/renderer.h"

namespace u9r::draw_distance {

// Options.ini integer values (option objects 0x98f6c8/0x98f714/0x98f760, value at +0x48).
// Camera init (0x49d890) and map setup (0x49ed20) pass them to Camera::SetFar (0x55f450) and
// SetMiddle (0x55f4b0); dungeon maps use DungeonClippingPlaneDistance for both. Scripts and
// cutscenes save/restore the camera's own copy, so only these sources are overridden.
constexpr uintptr_t kFar = 0x98f710, kMiddle = 0x98f75c, kDungeon = 0x98f7a8;
// LODsFromAvatar (option object 0x990f60, value +0x48): the object loop 0x55fb40 measures LOD
// distance from the Avatar when non-zero, else from the camera; level = round(dist^2 / LODScale^2).
constexpr uintptr_t kLodsFromAvatar = 0x990fa8;
// MaxObjCullSize (int); the camera ctor 0x55df40 copies it to the float 0x79448c used by 0x55fb40.
constexpr uintptr_t kMaxObjCullSize = 0x98f7f4;
// MaximumPortalRange (int); the spaces ctor 0x53b620 copies it to its float +0x1001c, used by the
// portal test at 0x53c273 when a portal has no range of its own.
constexpr uintptr_t kPortalRange = 0x98f924;
// LODScale: the option's text buffer, parsed with atoi by the camera ctor (0x55e551) into camera +0x224.
constexpr uintptr_t kLodScaleText = 0x990efc;
// Terrain LOD level thresholds (floats, only read by 0x52bef0: level 0..3 by camera distance to the
// cell center); a level change rebuilds the cell's terrain (0x52b770), visible as a switch.
constexpr uintptr_t kTerrainLodThresholds = 0x74ce58;

namespace {

// Crash guard statistics (RE_NOTES "Engine crashes and guards"): how often each guard fired, for
// which actor records and from which callers, to tell whether they fire at the default distance.
struct GuardStats {
  const char* name;
  uint32_t total = 0, logged_total = 0;
  uint32_t per_actor[513] = {};  // 512 actor records, [512] = no record
  uint32_t callers[8] = {};
  uint32_t caller_hits[8] = {};
};
GuardStats g_guard_pos{"actor position 0x4f3bb0"}, g_guard_init{"actor init 0x4f7280"},
    g_guard_walk{"actor list walk 0x61de8a"}, g_guard_cell{"object cell record 0x4c168d"};
DWORD g_guard_log = 0;

void guard_hit(GuardStats& g, int actor, uint32_t caller) {
  ++g.total;
  ++g.per_actor[actor >= 0 && actor < 512 ? actor : 512];
  for (int i = 0; i < 8; ++i) {
    if (g.callers[i] == caller || g.callers[i] == 0) {
      g.callers[i] = caller;
      ++g.caller_hits[i];
      break;
    }
  }
  if (g.total <= 8)
    U9R_LOG("guard %s fired: actor %d caller %08x (hit %u, DrawDistance %d)", g.name, actor, caller, g.total,
            config().draw_distance);
}

int actor_index(const void* record) {
  const uintptr_t base = *reinterpret_cast<const uintptr_t*>(0x98f31c);
  const uintptr_t r = reinterpret_cast<uintptr_t>(record);
  if (!base || r < base || r >= base + 512 * 0x13c) return -1;
  return int((r - base) / 0x13c);
}

void log_guard(GuardStats& g, bool force) {
  if (g.total == g.logged_total && !force) return;
  g.logged_total = g.total;
  char line[512];
  int len = std::snprintf(line, sizeof(line), "guard %s: %u hits; actors", g.name, g.total);
  uint32_t shown[5] = {};
  for (int k = 0; k < 5; ++k) {
    int best = -1;
    for (int a = 0; a < 513; ++a)
      if (g.per_actor[a] && (best < 0 || g.per_actor[a] > g.per_actor[best]) &&
          std::find(shown, shown + k, uint32_t(a + 1)) == shown + k)
        best = a;
    if (best < 0) break;
    shown[k] = uint32_t(best + 1);
    if (best == 512) len += std::snprintf(line + len, sizeof(line) - len, " none x%u", g.per_actor[best]);
    else len += std::snprintf(line + len, sizeof(line) - len, " %d x%u", best, g.per_actor[best]);
  }
  len += std::snprintf(line + len, sizeof(line) - len, "; callers");
  for (int i = 0; i < 8 && g.callers[i]; ++i)
    len += std::snprintf(line + len, sizeof(line) - len, " %08x x%u", g.callers[i], g.caller_hits[i]);
  U9R_LOG("%s", line);
}


using LoadOptionsFn = void(__fastcall*)(void*, void*);
LoadOptionsFn orig_load_options = nullptr;
bool g_logged = false;
bool g_cull_logged = false;
int g_portal_range = 0;

void apply_lod_scale() {
  static bool done = false;
  if (done) return;
  done = true;
  const float k = config().lod_distance_scale, kt = config().terrain_lod_scale;
  auto* text = reinterpret_cast<char*>(kLodScaleText);
  // Integrity: the text is LODScale as u9.exe read it from Options.ini (a number; the shipped INI has
  // "1.0", which the camera ctor atoi's to 1), the thresholds are u9.exe's constants 3072/5120/6144;
  // anything else means another u9.exe build.
  const size_t len = strnlen(text, 8);
  bool text_ok = len > 0 && len < 8 && text[0] >= '0' && text[0] <= '9';
  for (size_t i = 0; i < len; ++i) text_ok = text_ok && ((text[i] >= '0' && text[i] <= '9') || text[i] == '.');
  static const float kStockTerrainLod[3] = {3072.0f, 5120.0f, 6144.0f};
  if (!text_ok || std::memcmp(reinterpret_cast<void*>(kTerrainLodThresholds), kStockTerrainLod, sizeof kStockTerrainLod) != 0) {
    U9R_LOG("draw distance: LOD scale skipped (unexpected data at 0x990efc / 0x74ce58)");
    return;
  }
  const int stock = std::max(std::atoi(text), 1);
  const int scaled = std::max(int(stock * k + 0.5f), 1);
  if (k != 1.0f) std::snprintf(text, 8, "%d", scaled);
  float t[3];
  std::memcpy(t, reinterpret_cast<void*>(kTerrainLodThresholds), sizeof t);
  for (float& v : t) v *= kt;
  if (kt != 1.0f) hook::write(kTerrainLodThresholds, t, sizeof t);
  U9R_LOG("draw distance: LodDistanceScale %g: LODScale %d -> %d; TerrainLodScale %g: terrain LOD %g/%g/%g", k, stock,
          k != 1.0f ? scaled : stock, kt, t[0], t[1], t[2]);
}

void apply() {
  auto* far_ = reinterpret_cast<int32_t*>(kFar);
  auto* middle = reinterpret_cast<int32_t*>(kMiddle);
  auto* dungeon = reinterpret_cast<int32_t*>(kDungeon);
  const int d = config().draw_distance;
  const int objects = config().object_distance > 0 ? std::min(config().object_distance, d) : d;
  if (!g_logged) {
    g_logged = true;
    U9R_LOG("draw distance: Options.ini far=%d middle=%d dungeon=%d LODsFromAvatar=%d -> far/dungeon %d, middle %d, "
            "LODsFromAvatar %d (FogScale %g)",
            *far_, *middle, *dungeon, *reinterpret_cast<int32_t*>(kLodsFromAvatar), d, objects,
            config().lods_from_avatar ? 1 : *reinterpret_cast<int32_t*>(kLodsFromAvatar), config().fog_scale);
  }
  auto* cull = reinterpret_cast<int32_t*>(kMaxObjCullSize);
  if (!g_cull_logged) {
    g_cull_logged = true;
    U9R_LOG("draw distance: MaxObjCullSize %d -> %d", *cull, config().object_cull_size > 0 ? config().object_cull_size : *cull);
  }
  if (config().object_cull_size > 0) *cull = config().object_cull_size;
  auto* portal = reinterpret_cast<int32_t*>(kPortalRange);
  const int portal_new = config().portal_range > 0 ? config().portal_range : int(*portal * config().fog_scale);
  U9R_LOG("draw distance: MaximumPortalRange %d -> %d", *portal, portal_new);
  *portal = portal_new;
  g_portal_range = portal_new;
  if (auto* spaces = *reinterpret_cast<uint8_t**>(0xad1340); spaces && !IsBadWritePtr(spaces + 0x1001c, 4)) {
    U9R_LOG("draw distance: existing spaces %p portal range %g -> %d", spaces,
            *reinterpret_cast<float*>(spaces + 0x1001c), portal_new);
    *reinterpret_cast<float*>(spaces + 0x1001c) = float(portal_new);
  }
  if (config().lods_from_avatar) *reinterpret_cast<int32_t*>(kLodsFromAvatar) = 1;
  apply_lod_scale();
  if (d <= 0) return;
  *far_ = d;
  *middle = objects;
  // The game's own sliders never change the dungeon distance; -1 (default) follows DrawDistance.
  const int dd = config().dungeon_distance;
  if (dd != 0) *dungeon = dd > 0 ? dd : d;
}

// Camera far/middle setters (SetFar 0x55f450 -> +0x16c, SetMiddle 0x55f4b0 -> +0x170; thiscall(float)
// ret 4). The Despise dungeon kept far 2000 although DungeonClippingPlaneDistance (0x98f7a8) was
// 8000 (2026-12-02), so some caller other than camera init 0x49d890 / map setup 0x49ed20 sets it:
// every call with a new value is logged with its callers, and frame_poll logs direct writes.
using SetClipFn = void(__fastcall*)(void* cam, void* edx, float v);
SetClipFn orig_set_far = nullptr, orig_set_middle = nullptr;
int g_clip_lines = 0;

void log_clip(const char* what, void* cam, float v, const float* field) {
  if (g_clip_lines >= 80 || *field == v) return;
  ++g_clip_lines;
  uintptr_t chain[4] = {};
  auto* sp = static_cast<const uintptr_t*>(_AddressOfReturnAddress());
  for (int i = 0, n = 0; i < 64 && n < 4; ++i)
    if (sp[i] > 0x401000 && sp[i] < 0x730000) chain[n++] = sp[i];
  U9R_LOG("camera clip: %s %g -> %g cam %p from %x %x %x %x (options far %d middle %d dungeon %d)", what, *field, v, cam,
          chain[0], chain[1], chain[2], chain[3], *reinterpret_cast<int32_t*>(kFar), *reinterpret_cast<int32_t*>(kMiddle),
          *reinterpret_cast<int32_t*>(kDungeon));
}

// WatchCameraClip: debug registers DR0/DR1 on the camera's +0x16c/+0x170 (write, 4 bytes) of the main
// thread, armed at the first setter call for a camera. Despise 2026-12-02: camera init set 8000 but the
// first frame read 2000 with no setter call in between, so something writes the fields directly.
const void* g_watched_cam = nullptr;
int g_watch_hits = 0;
PVOID g_veh = nullptr;

LONG CALLBACK watch_handler(EXCEPTION_POINTERS* e) {
  if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(e->ContextRecord->Dr6 & 3))
    return EXCEPTION_CONTINUE_SEARCH;
  CONTEXT* c = e->ContextRecord;
  const auto* cam = static_cast<const uint8_t*>(g_watched_cam);
  uintptr_t chain[5] = {};
  const auto* sp = reinterpret_cast<const uintptr_t*>(c->Esp);
  for (int i = 0, n = 0; i < 96 && n < 5; ++i)
    if (!IsBadReadPtr(sp + i, 4) && sp[i] > 0x401000 && sp[i] < 0x730000) chain[n++] = sp[i];
  U9R_LOG("camera clip: write to %s at eip %x (after the write), far %g middle %g, esi %x edi %x ecx %x, stack %x %x %x %x %x",
          (c->Dr6 & 1) ? "far +0x16c" : "middle +0x170", unsigned(c->Eip), *reinterpret_cast<const float*>(cam + 0x16c),
          *reinterpret_cast<const float*>(cam + 0x170), unsigned(c->Esi), unsigned(c->Edi), unsigned(c->Ecx), chain[0],
          chain[1], chain[2], chain[3], chain[4]);
  c->Dr6 = 0;
  if (++g_watch_hits >= 40) c->Dr7 = 0;
  return EXCEPTION_CONTINUE_EXECUTION;
}

DWORD WINAPI arm_watch(void* param) {
  const DWORD tid = DWORD(reinterpret_cast<uintptr_t>(param));
  HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, tid);
  if (!t) return 0;
  SuspendThread(t);
  CONTEXT c{};
  c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
  if (GetThreadContext(t, &c)) {
    const auto* cam = static_cast<const uint8_t*>(g_watched_cam);
    c.Dr0 = reinterpret_cast<DWORD>(cam + 0x16c);
    c.Dr1 = reinterpret_cast<DWORD>(cam + 0x170);
    // L0, L1; RW0 = RW1 = 01 (write), LEN0 = LEN1 = 11 (4 bytes).
    c.Dr7 = 0x1 | 0x4 | (0x1 << 16) | (0x3 << 18) | (0x1 << 20) | (0x3 << 22);
    SetThreadContext(t, &c);
  }
  ResumeThread(t);
  CloseHandle(t);
  return 0;
}

void watch_camera(const void* cam) {
  if (!config().watch_camera_clip || g_watched_cam == cam) return;
  g_watched_cam = cam;
  if (!g_veh) g_veh = AddVectoredExceptionHandler(1, watch_handler);
  HANDLE h = CreateThread(nullptr, 0, arm_watch, reinterpret_cast<void*>(uintptr_t(GetCurrentThreadId())), 0, nullptr);
  if (h) WaitForSingleObject(h, 2000), CloseHandle(h);
  U9R_LOG("camera clip: watching writes to camera %p far/middle", cam);
}

void __fastcall set_far(void* cam, void* edx, float v) {
  log_clip("SetFar", cam, v, reinterpret_cast<const float*>(static_cast<uint8_t*>(cam) + 0x16c));
  orig_set_far(cam, edx, v);
  watch_camera(cam);
}

void __fastcall set_middle(void* cam, void* edx, float v) {
  log_clip("SetMiddle", cam, v, reinterpret_cast<const float*>(static_cast<uint8_t*>(cam) + 0x170));
  orig_set_middle(cam, edx, v);
  watch_camera(cam);
}

// Camera load from a save (0x5630b0 thiscall(camera), called by the save load at 0x51f4de): it reads
// +0x168/+0x16c/+0x170 from the save stream (0x5221b0 at 0x563410/0x563427/0x56343e), so the far and
// middle stored when the game was saved replace the options (Despise 2026-12-02: a save made at 2000
// kept the dungeon at 2000 whatever DungeonClippingPlaneDistance said; WatchCameraClip caught the
// stream copy). After it, far/middle are set again with camera init's rule (0x49dbd2..0x49dc00): map
// flags [[0x850228]+0xcc]+0xb8 bit 0 set and bit 1 clear = dungeon (far = middle = 0x98f7a8), else
// Far 0x98f710 / Middle 0x98f75c. Called from camera_patch.cpp's Camera::Load hook (one hook per address).
void apply_after_camera_load(void* cam) {
  const auto* view = *reinterpret_cast<const uint8_t* const*>(0x850228);
  const auto* map = view ? *reinterpret_cast<const uint8_t* const*>(view + 0xcc) : nullptr;
  if (!cam || !map) return;
  const uint32_t flags = *reinterpret_cast<const uint32_t*>(map + 0xb8);
  const bool dungeon = (flags & 1) && !(flags & 2);
  const float far_ = float(*reinterpret_cast<int32_t*>(dungeon ? kDungeon : kFar));
  const float middle = float(*reinterpret_cast<int32_t*>(dungeon ? kDungeon : kMiddle));
  auto* c = static_cast<uint8_t*>(cam);
  U9R_LOG("draw distance: camera loaded from the save with far %g middle %g -> %g / %g (map flags %x, %s)",
          *reinterpret_cast<float*>(c + 0x16c), *reinterpret_cast<float*>(c + 0x170), far_, middle, flags,
          dungeon ? "dungeon" : "outdoors");
  reinterpret_cast<SetClipFn>(0x55f450)(cam, nullptr, far_);
  reinterpret_cast<SetClipFn>(0x55f4b0)(cam, nullptr, middle);
}

float g_polled_far = -1.0f, g_polled_middle = -1.0f;

// 0x4ff450 (thiscall, no args) parses Options.ini into the option table at 0x78b578. It runs after
// glide2x.dll loads (at DllMain the values still hold the 0x4fb840 defaults 5000/3500/2000), and
// everything that sets the camera's far/middle reads the values afterwards.
void __fastcall load_options(void* self, void* edx) {
  orig_load_options(self, edx);
  apply();
}

// Spaces/portals ctor 0x53b620 (thiscall, no args, called from world init 0x496603) copies
// MaximumPortalRange into +0x1001c. Its order relative to the Options.ini load is not known, so the
// range is also written here.
using SpacesCtorFn = void*(__fastcall*)(void*, void*);
SpacesCtorFn orig_spaces_ctor = nullptr;

void* __fastcall spaces_ctor(void* self, void* edx) {
  void* r = orig_spaces_ctor(self, edx);
  auto* range = reinterpret_cast<float*>(static_cast<uint8_t*>(self) + 0x1001c);
  const float before = *range;
  if (g_portal_range > 0) *range = float(g_portal_range);
  U9R_LOG("draw distance: spaces %p portal range %g -> %g", self, before, *range);
  return r;
}

// Actor position (0x4f3bb0, thiscall(actor, out) -> out; actors are 0x13c-byte records at [0x98f31c]):
// it resolves the actor's world object via [0x98f320][index + 1], else [0x91f0e0]+0xd0 -> +0x34 base +
// actor[0]. With neither (object not loaded) it still binds a null script context (0x4c3910) and
// reads its variables 0x46/0x47 through handle 0 -> null deref at 0x4bf619. At long draw distances the
// object simulation (0x57def0 -> 0x580c76 -> vtable +0xe8) reaches such actors within ~10 s in town.
// Return the position stored in the actor instead: the engine's own fallback when those variables are
// unset (actor[0x17..0x19]).
using ActorPosFn = uint32_t*(__fastcall*)(uint32_t* actor, void*, uint32_t* out);
ActorPosFn orig_actor_pos;

uint32_t* __fastcall actor_pos(uint32_t* actor, void* edx, uint32_t* out) {
  const uintptr_t base = *reinterpret_cast<const uintptr_t*>(0x98f31c);
  const uint32_t index = uint32_t((reinterpret_cast<uintptr_t>(actor) - base) / 0x13c) & 0xffff;
  const auto* objects = *reinterpret_cast<const uint32_t* const*>(0x98f320);
  if (objects[index + 1] == 0 && actor[0] == 0) {
    guard_hit(g_guard_pos, int(index), uint32_t(reinterpret_cast<uintptr_t>(_ReturnAddress())));
    out[0] = actor[0x17];
    out[1] = actor[0x18];
    out[2] = actor[0x19];
    return out;
  }
  return orig_actor_pos(actor, edx, out);
}

// Camera::DrawObjects (0x55fb40) wakes the process of every object it draws (0x55afe0 sets +0x118 on
// obj+0x28 and its chain; 0x49a110 only runs awake processes) and puts undrawn ones to sleep
// (0x55b010, obj+0x170 |= 0x2000). With a long draw distance, objects kilometres away woke up, ran
// their AI and resolved far objects (0x4c4e40 -> 0x4ceb30), activating whole map cells (RE_NOTES M6).
// TraceFrames counts those far wakes here; limiting them (WakeDistance froze visible NPCs, WakeBudget
// did not remove the cut spikes) was refuted and removed.
uint32_t g_wake_test = 0x55fe4c;  // je past the wake block, after "test cl, 1" on the asleep bit.
uint32_t g_wake_skip = 0x55fe7d;  // First instruction after the wake block.
constexpr float kStockFar = 5000.0f;  // Options.ini far distance default (0x4fb840).
uint64_t g_far_woken = 0;
DWORD g_wake_log = 0;

bool within(const uint8_t* cam, const uint8_t* obj, float limit) {
  const auto* p = reinterpret_cast<const float*>(obj + 0x1bc);  // 0x5a7e10, refreshed earlier in the loop.
  const auto* c = reinterpret_cast<const float*>(cam + 0xc4);
  const float dx = p[0] - c[0], dy = p[1] - c[1], dz = p[2] - c[2];
  const float reach = limit + *reinterpret_cast<const float*>(obj + 0xdc);
  return dx * dx + dy * dy + dz * dz <= reach * reach;
}

// 0 = run the stock wake test (always; the stub keeps the skip path for its shape).
int __stdcall wake_gate(const uint8_t* cam, uint8_t* obj) {
  const DWORD t = GetTickCount();
  if (t - g_wake_log >= 10000) {
    g_wake_log = t;
    U9R_LOG("draw distance: far objects woken %llu", g_far_woken);
  }
  if (!(*reinterpret_cast<const uint32_t*>(obj + 0x170) & 0x2000) || within(cam, obj, kStockFar)) return 0;
  frame_trace::count_wake(false);
  ++g_far_woken;
  return 0;
}

__declspec(naked) void wake_stub() {
  __asm {
    push edx
    mov eax, [esi + 0xfc]
    push eax
    push esi
    call wake_gate
    pop edx
    test eax, eax
    jnz skip
    mov eax, [esi + 0xfc]
    mov ecx, [eax + 0x170]
    shr ecx, 0xd
    test cl, 1
    jmp dword ptr [g_wake_test]
  skip:
    jmp dword ptr [g_wake_skip]
  }
}

void install_wake_count() {
  static const uint8_t k_wake[] = {0x8b, 0x86, 0xfc, 0x00, 0x00, 0x00};  // mov eax, [esi+0xfc]
  uint8_t jmp[6] = {0xe9, 0, 0, 0, 0, 0x90};
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&wake_stub) - (0x55fe3a + 5));
  memcpy(jmp + 1, &rel, 4);
  hook::patch(0x55fe3a, k_wake, jmp, "far wake count (0x55fe3a, TraceFrames)");
}

// Actor schedule init (0x4f7280, thiscall(table [0x98f324], actor), ret 4) writes actor +0x139/+0x13a
// without a null check. A random-chance script process (0x5e9a30) creates an object (0x413810) and
// passes [0x98f324][object id] (0x4f7260), checking only that the object exists: crashed reading
// [0+0x20] when that object had no actor record. Skip the init in that case.
using ActorInitFn = void(__fastcall*)(void* table, void*, uint8_t* actor);
ActorInitFn orig_actor_init;

void __fastcall actor_init(void* table, void* edx, uint8_t* actor) {
  if (!actor) {
    guard_hit(g_guard_init, -1, uint32_t(reinterpret_cast<uintptr_t>(_ReturnAddress())));
    return;
  }
  orig_actor_init(table, edx, actor);
}

// 0x61de40 (227 callers) walks up to 16 actor records at this +0x248, maps each to its world object
// with 0x4f1d90 and compares the object's type ([0xae7c7c] + type * 0x10 + 4) with the wanted one.
// 0x4f1d90 returns 0 for an actor with no world object (the out-of-sync state of 0x4f3bb0), and
// 0x61de92 read [0+0xa] (user crash 2026-11-12). A missing object cannot match: go to the next entry.
// slot = esi (current entry of the +0x248 list), caller = 0x61de40's return address.
void __stdcall note_null_owner(const void* const* slot, uint32_t caller) {
  guard_hit(g_guard_walk, actor_index(*slot), caller);
}
const void* g_owner_continue = reinterpret_cast<const void*>(0x61de96);
const void* g_owner_next = reinterpret_cast<const void*>(0x61dea4);

__declspec(naked) void owner_null_stub() {
  __asm {
    test eax, eax
    jz skip
    mov ebp, dword ptr ds:[0xae7c7c]
    xor ecx, ecx
    mov cx, word ptr [eax + 0xa]
    jmp g_owner_continue
  skip:
    push dword ptr [esp + 0x34]
    push esi
    call note_null_owner
    jmp g_owner_next
  }
}

// 0x4c1650 (fastcall(object entry)) looks up the entry's cell record with 0x4cd1d0 and reads its
// flags through 0x4ce780 without a null check; 0x4cd1d0 returns 0 when the object's cell record is
// not loaded (user crash 2026-11-18 at 0x4ce78a, from the area NPC pick 0x403fa0 < 0x403cb0). A
// missing record now answers 0 ("not usable"), which 0x403fa0 already handles by skipping the NPC.
void __stdcall note_null_cell(uint32_t caller) { guard_hit(g_guard_cell, -1, caller); }
const void* g_cell_lookup = reinterpret_cast<const void*>(0x4ce780);
const void* g_cell_back = reinterpret_cast<const void*>(0x4c169b);

__declspec(naked) void cell_null_stub() {
  __asm {
    test eax, eax
    jz none
    push esi
    mov ecx, eax
    call g_cell_lookup
    test eax, eax
    jz none
    mov eax, dword ptr [eax + 0x170]
    jmp g_cell_back
  none:
    push dword ptr [esp + 4]
    call note_null_cell
    xor eax, eax
    pop esi
    ret
  }
}

// The same area NPC pick 0x403fa0 also keeps every active NPC object in a second list (0x40401b),
// draws one at random (0x404108) and calls 0x4bf830 on it, which repeats the unchecked lookup
// (second crash 2026-11-18 at 0x4ce78a from 0x404133, right after the 0x4c168d guard fired). An
// object whose cell record is missing is now left out at 0x40400b, before either list sees it.
using CellRecordFn = void*(__fastcall*)(void* table, void* edx, void* entry);
int __stdcall entry_has_cell(void* entry) {
  auto* world = *reinterpret_cast<uint8_t**>(0xad127c);
  auto* table = *reinterpret_cast<void**>(*reinterpret_cast<uint8_t**>(world + 0x64) + 0xd0);
  void* rec = reinterpret_cast<CellRecordFn>(0x4cd1d0)(table, nullptr, entry);
  if (rec && reinterpret_cast<CellRecordFn>(0x4ce780)(rec, nullptr, entry)) return 1;
  guard_hit(g_guard_cell, -1, 0x40400b);
  return 0;
}
const void* g_pick_take = reinterpret_cast<const void*>(0x404011);
const void* g_pick_skip = reinterpret_cast<const void*>(0x40404c);

__declspec(naked) void pick_cell_stub() {
  __asm {
    test byte ptr [esi + 0x14], 0x10
    jz skip
    pushad
    push esi
    call entry_has_cell
    test eax, eax
    popad
    jz skip
    jmp g_pick_take
  skip:
    jmp g_pick_skip
  }
}

}  // namespace

void after_camera_load(void* cam) {
  if (config().draw_distance > 0) apply_after_camera_load(cam);
}

void log_guards(bool final) {
  const DWORD t = GetTickCount();
  if (!final && t - g_guard_log < 60000) return;
  g_guard_log = t;
  for (GuardStats* g : {&g_guard_pos, &g_guard_init, &g_guard_walk, &g_guard_cell}) log_guard(*g, final);
}

// The camera 0x53bf50 last ran with (spaces [0xad1340] +0): logs far/middle changes that did not go
// through the setters (e.g. a camera copy restored by a script or a save).
void frame_poll() {
  const auto* spaces = *reinterpret_cast<const uint8_t* const*>(0xad1340);
  const auto* cam = spaces ? *reinterpret_cast<const uint8_t* const*>(spaces) : nullptr;
  if (!cam) return;
  const float f = *reinterpret_cast<const float*>(cam + 0x16c), m = *reinterpret_cast<const float*>(cam + 0x170);
  if (f != g_polled_far || m != g_polled_middle) {
    U9R_LOG("camera clip: camera %p now far %g middle %g (was %g / %g)", cam, f, m, g_polled_far, g_polled_middle);
    g_polled_far = f, g_polled_middle = m;
  }
}

void install() {
  if (config().draw_distance > 0 && config().trace_frames) install_wake_count();
  static const uint8_t k_actor_pos[] = {0x6a, 0xff, 0x68, 0x88, 0xda, 0x72, 0x00};
  hook::install(0x4f3bb0, k_actor_pos, &actor_pos, &orig_actor_pos, "actor position (0x4f3bb0)");
  static const uint8_t k_actor_init[] = {0x56, 0x8b, 0x74, 0x24, 0x08, 0x57};
  hook::install(0x4f7280, k_actor_init, &actor_init, &orig_actor_init, "actor init (0x4f7280)");
  {
    // mov ebp, [0xae7c7c]; xor ecx, ecx; mov cx, [eax+0xa]
    static const uint8_t k_owner[] = {0x8b, 0x2d, 0x7c, 0x7c, 0xae, 0x00, 0x33, 0xc9, 0x66, 0x8b, 0x48, 0x0a};
    uint8_t jmp[sizeof(k_owner)];
    std::memset(jmp, 0x90, sizeof(jmp));
    jmp[0] = 0xe9;
    const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&owner_null_stub) - (0x61de8a + 5));
    std::memcpy(jmp + 1, &rel, 4);
    hook::patch(0x61de8a, k_owner, jmp, "actor list walk null object (0x61de8a)");
  }
  {
    // push esi; mov ecx, eax; call 0x4ce780; mov eax, [eax+0x170]
    static const uint8_t k_cell[] = {0x56, 0x8b, 0xc8, 0xe8, 0xeb, 0xd0, 0x00, 0x00, 0x8b, 0x80, 0x70, 0x01, 0x00, 0x00};
    uint8_t jmp[sizeof(k_cell)];
    std::memset(jmp, 0x90, sizeof(jmp));
    jmp[0] = 0xe9;
    const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&cell_null_stub) - (0x4c168d + 5));
    std::memcpy(jmp + 1, &rel, 4);
    hook::patch(0x4c168d, k_cell, jmp, "object cell record null (0x4c168d)");
  }
  {
    static const uint8_t k_pick[] = {0xf6, 0x46, 0x14, 0x10, 0x74, 0x3b};  // test byte [esi+0x14], 0x10; je 0x40404c
    uint8_t jmp[sizeof(k_pick)] = {0xe9, 0, 0, 0, 0, 0x90};
    const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&pick_cell_stub) - (0x40400b + 5));
    std::memcpy(jmp + 1, &rel, 4);
    hook::patch(0x40400b, k_pick, jmp, "area NPC pick without cell record (0x40400b)");
  }
  if (config().draw_distance <= 0 && !config().lods_from_avatar && config().object_cull_size <= 0 &&
      config().portal_range <= 0)
    return;
  static const uint8_t k_set_far[] = {0xd9, 0x44, 0x24, 0x04, 0xd8, 0x1d, 0xcc, 0xef};
  hook::install(0x55f450, k_set_far, &set_far, &orig_set_far, "Camera::SetFar (clip log)");
  static const uint8_t k_set_middle[] = {0xd9, 0x44, 0x24, 0x04, 0xd8, 0x1d, 0xd0, 0xef};
  hook::install(0x55f4b0, k_set_middle, &set_middle, &orig_set_middle, "Camera::SetMiddle (clip log)");
  static const uint8_t k_load_options[] = {0x83, 0xec, 0x6c, 0x53, 0x55, 0x56, 0x57, 0x89};
  hook::install(0x4ff450, k_load_options, &load_options, &orig_load_options, "Options.ini load (draw distance)");
  static const uint8_t k_spaces[] = {0x6a, 0xff, 0x68, 0x29, 0x02, 0x73, 0x00, 0x64};
  hook::install(0x53b620, k_spaces, &spaces_ctor, &orig_spaces_ctor, "Spaces ctor (portal range)");
}

}  // namespace u9r::draw_distance
