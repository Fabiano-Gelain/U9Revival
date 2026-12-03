#include "glide2x/pop_trace.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/renderer.h"
#include "glide2x/texture_slots.h"
#include "glide2x/textures.h"

namespace u9r::pop_trace {

// u9.exe's in-memory texture ids: 1024 (8000..9023), per-id pointer table at bitmaps +0x6af70.
constexpr int kTextureIds = 1024;
constexpr uint32_t kTextureIdTable = 0x6af70;

namespace {

// Camera (see docs/RE_NOTES.md "Geometry pop-in"): +0x10 clip mode for 0x5600d0 (0x20 = far,
// 0x40 = middle), +0x8 x focal (game pixels), +0xe0 position, +0x11c / +0x128 object list heads
// (byte +0x13c selects +0x128 and skips the portal test), +0x168 near, +0x16c far, +0x170 middle.
// Object: +0x4 next, +0x14 shape record (+0xa u16 type), +0xdc radius, +0x168 s16 current LOD,
// +0x16c LOD count, +0x170 flags, +0x174 first mesh (+0xa8 geometry), +0x1bc world position.
constexpr uint32_t kNotDrawn = 0x2000;  // Set by 0x55fb40 on every object it did not draw this frame.
constexpr uint32_t kHiddenFlag = 0x10;
constexpr uint32_t kNoSizeCull = 0x50000;
constexpr uint32_t kFarClip = 0x40;  // Clips at the far plane instead of the middle plane.
constexpr uint32_t kTranslucent = 0x20;

enum Cause : uint8_t { kNone, kHidden, kSize, kPortal, kSide, kNear, kMiddle, kFar, kOther, kCell, kCauses };
const char* const kCauseName[kCauses] = {"", "hidden", "size", "portal", "side", "near", "middle", "far", "other", "cell"};
enum Event : uint8_t { kShow, kHide, kEnter, kLeave, kLod, kModel, kCellDone, kEvents };
const char* const kEventName[kEvents] = {"show", "hide", "enter", "leave", "lod", "model", "cell"};

struct State {
  uint32_t seen;
  uint16_t type;
  bool drawn;
  int16_t lod;
  const void* geom;
  Cause cause;  // Why it was hidden, while !drawn.
  float dist;
  float pos[3];  // obj +0x1bc, kept so a leave row can be projected without touching the object.
  float radius;
};

struct Camera {
  uint32_t pass = 0;
  std::unordered_map<uint8_t*, State> objects;
};

using DrawObjectsFn = uint64_t(__fastcall*)(void*, void*);
DrawObjectsFn orig_objects;
bool g_enabled = false;
HANDLE g_file = INVALID_HANDLE_VALUE;
std::string g_buf;
uint64_t g_rows = 0;
constexpr uint64_t kMaxRows = 4000000;
std::unordered_map<void*, Camera> g_cameras;
uint64_t g_counts[kEvents][kCauses] = {};
DWORD g_last_flush = 0, g_last_summary = 0;
LARGE_INTEGER g_freq{}, g_t0{};
ULONGLONG g_start_tick = 0;

template <class T>
T at(const void* base, uint32_t off) {
  return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(base) + off);
}

void flush() {
  if (g_file == INVALID_HANDLE_VALUE || g_buf.empty()) return;
  DWORD written;
  WriteFile(g_file, g_buf.data(), DWORD(g_buf.size()), &written, nullptr);
  g_buf.clear();
}

const void* geometry(const uint8_t* obj) {
  const uint8_t* mesh = at<uint8_t*>(obj, 0x174);
  return mesh ? at<void*>(mesh, 0xa8) : nullptr;
}

// 0x55fc49..0x55fc8c: k = 500 (0x74efd4), CullStartDist 0x794490, MaxObjCullSize 0x79448c.
bool size_culled(const uint8_t*, const uint8_t* obj, float dist) {
  const float r = at<float>(obj, 0xdc);
  const float k = *reinterpret_cast<const float*>(0x74efd4);
  return !(at<uint32_t>(obj, 0x170) & kNoSizeCull) && r < k && dist > *reinterpret_cast<const float*>(0x794490) &&
         r * k / dist < *reinterpret_cast<const float*>(0x79448c);
}

struct Test {
  Cause cause = kNone;
  float x = 0, depth = 0, z = 0;  // Camera-space center (y = depth).
  bool on_screen = false;
};

// The frustum test 0x5600d0 (thiscall(camera, object) -> al, camera-space center left at 0xae8ee0)
// with the far plane lifted, so its result only reflects the side and near planes.
void project(uint8_t* cam, uint8_t* obj, Test& t) {
  auto& mode = *reinterpret_cast<uint32_t*>(cam + 0x10);
  auto& far_ = *reinterpret_cast<float*>(cam + 0x16c);
  const uint32_t saved_mode = mode;
  const float saved_far = far_;
  mode = 0x20;
  far_ = FLT_MAX;
  const bool culled = reinterpret_cast<uint32_t(__fastcall*)(void*, void*, void*)>(0x5600d0)(cam, nullptr, obj) & 0xff;
  mode = saved_mode;
  far_ = saved_far;
  const auto* c = reinterpret_cast<const float*>(0xae8ee0);
  t.x = c[0];
  t.depth = c[1];
  t.z = c[2];
  t.on_screen = !culled;
}

// Replays the culling of 0x55fb40 for one object after the frame, in the engine's order; depth is
// compared against the far/middle planes here.
Test classify(uint8_t* cam, uint8_t* obj, float dist) {
  Test t;
  const uint32_t flags = at<uint32_t>(obj, 0x170);
  const float r = at<float>(obj, 0xdc);
  project(cam, obj, t);
  const bool culled = !t.on_screen;

  if (flags & kHiddenFlag) {
    t.cause = kHidden;
    return t;
  }
  if (size_culled(cam, obj, dist)) {
    t.cause = kSize;
    return t;
  }
  void* spaces = *reinterpret_cast<void**>(0xad1340);
  if (spaces && !at<uint8_t>(cam, 0x13c) &&
      reinterpret_cast<int(__fastcall*)(void*, void*, void*)>(0x53c7c0)(spaces, nullptr, obj) == 0) {
    t.cause = kPortal;
    return t;
  }
  if (culled) {
    t.cause = t.depth + r < at<float>(cam, 0x168) ? kNear : kSide;
    return t;
  }
  if (t.depth - r > at<float>(cam, 0x16c))
    t.cause = kFar;
  else if (!(flags & kFarClip) && t.depth - r > at<float>(cam, 0x170))
    t.cause = kMiddle;
  else
    t.cause = kOther;  // Translucency 0x4bf010(0x20) > 0xff (0x55fd7d) or an unmodelled path.
  return t;
}

float distance(const uint8_t* cam, const uint8_t* obj) {
  const auto* p = reinterpret_cast<const float*>(obj + 0x1bc);
  const auto* c = reinterpret_cast<const float*>(cam + 0xe0);
  const float dx = p[0] - c[0], dy = p[1] - c[1], dz = p[2] - c[2];
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// Rows for events that can be seen: frustum side/near changes of small objects and objects entering or
// leaving the list undrawn are only counted. Large objects (walls, map cells) keep side/near rows: a
// bad bounding sphere culls a big mesh in plain view (Despise wall, RE_NOTES §15).
void row(uint32_t frame, uint8_t* cam, uint8_t* obj, const State& s, Event e, Cause c, const Test* t,
         int lod_from, int lod_to, const void* obj_id = nullptr) {
  ++g_counts[e][c];
  if (((c == kSide || c == kNear) && s.radius < 256.0f) || g_rows >= kMaxRows) return;
  ++g_rows;
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  const double ms = 1000.0 * double(now.QuadPart - g_t0.QuadPart) / double(g_freq.QuadPart);
  char line[320];
  if (obj) {
    Test projected;
    if (!t) {
      project(cam, obj, projected);
      t = &projected;
    }
    // Projection of the vertex loop in 0x55fb40: sx = cam[2]*x/y + cam[0x29], sy = cam[0x2a] - cam[3]*z/y.
    const auto* cf = reinterpret_cast<const float*>(cam);
    const float depth = t->depth;
    const bool front = depth > 1.0f;
    const float sx = front ? cf[2] * t->x / depth + cf[0x29] : 0.0f;
    const float sy = front ? cf[0x2a] - cf[3] * t->z / depth : 0.0f;
    const auto* p = reinterpret_cast<const float*>(obj + 0x1bc);
    const float r = at<float>(obj, 0xdc);
    std::snprintf(line, sizeof(line),
                  "%u,%.1f,%p,%p,%u,%s,%s,%.0f,%.1f,%.2f,%.0f,%.1f,%.0f,%.0f,%d,%d,%d,%d,%08x,%.0f,%.0f,%.0f\n", frame, ms,
                  cam, obj, s.type, kEventName[e], kCauseName[c], s.dist, r, s.dist > 0 ? r * 500.0f / s.dist : 0.0f,
                  depth, front ? r * cf[2] / depth : 0.0f, sx, sy, int(t->on_screen), lod_from, lod_to, s.geom != nullptr,
                  at<uint32_t>(obj, 0x170), p[0], p[1], p[2]);
  } else {
    // Object possibly freed: project its last position with the world->camera 3x4 matrix at
    // cam +0x44 (as 0x5600d0 does through 0x4e1f60).
    const auto* m = reinterpret_cast<const float*>(cam + 0x44);
    const float* p = s.pos;
    const float x = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
    const float depth = m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7];
    const float z = m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11];
    const auto* cf = reinterpret_cast<const float*>(cam);
    const bool front = depth > 1.0f;
    std::snprintf(line, sizeof(line), "%u,%.1f,%p,%p,%u,%s,%s,%.0f,%.1f,%.2f,%.0f,%.1f,%.0f,%.0f,,%d,%d,%d,,%.0f,%.0f,%.0f\n",
                  frame, ms, cam, obj_id, s.type, kEventName[e], kCauseName[c], s.dist, s.radius,
                  s.dist > 0 ? s.radius * 500.0f / s.dist : 0.0f, depth, front ? s.radius * cf[2] / depth : 0.0f,
                  front ? cf[2] * x / depth + cf[0x29] : 0.0f, front ? cf[0x2a] - cf[3] * z / depth : 0.0f, lod_from,
                  lod_to, s.geom != nullptr, p[0], p[1], p[2]);
  }
  g_buf += line;
}

struct Chain {
  uint32_t ret[6];
  bool operator==(const Chain& o) const { return std::memcmp(ret, o.ret, sizeof(ret)) == 0; }
};
struct ChainHash {
  size_t operator()(const Chain& c) const {
    size_t h = 0;
    for (uint32_t r : c.ret) h = h * 31 + r;
    return h;
  }
};
std::unordered_map<Chain, uint32_t, ChainHash> g_request_chains;

void log_request_chains() {
  std::vector<std::pair<uint32_t, Chain>> v;
  for (const auto& [c, n] : g_request_chains) v.emplace_back(n, c);
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  for (size_t i = 0; i < v.size() && i < 25; ++i) {
    const uint32_t* r = v[i].second.ret;
    U9R_LOG("pop trace: requests %6u from %08x < %08x < %08x < %08x < %08x < %08x", v[i].first, r[0], r[1], r[2], r[3],
            r[4], r[5]);
  }
}

// Map streaming (0x572d60, per frame): pending cell-load requests on the list headed at map +0xbc
// (distance to the viewpoint at node +0x18); the nearest one is issued each frame. Finished loads
// (head +0xd4) are completed one per frame by 0x5759a0 thiscall(map, request), which creates the
// cell's object appearances (0x4c9b10) when the cell is in view (flags +0x1c: 0x10 wanted, 1 shown).
// Request: +0xc/+0x10 cell x/y (1024 units), +0x14 cell.
using CellDoneFn = void(__fastcall*)(void*, void*, uint8_t*);
CellDoneFn orig_cell_done;
std::vector<uint32_t> g_cells_shown;  // Since the last DrawObjects pass.
uint32_t pack_cell(int x, int y) { return (uint32_t(x) & 0xffff) << 16 | (uint32_t(y) & 0xffff); }

int list_len(const uint8_t* map, uint32_t head) {
  int n = 0;
  for (auto* node = at<uint8_t*>(map, head); node && n < 100000; node = at<uint8_t*>(node, 4)) ++n;
  return n;
}

void __fastcall hk_cell_done(void* map, void* edx, uint8_t* req) {
  const int x = at<int>(req, 0xc), y = at<int>(req, 0x10);
  const uint8_t* cell = at<uint8_t*>(req, 0x14);
  const uint32_t f = cell ? at<uint32_t>(cell, 0x1c) : 0;
  const bool show = (f & 8) && (f & 0x10) && !(f & 1);
  orig_cell_done(map, edx, req);
  if (!g_enabled) return;
  if (show) g_cells_shown.push_back(pack_cell(x, y));
  ++g_counts[kCellDone][show ? kCell : kNone];
  const auto* m = static_cast<const uint8_t*>(map);
  const uint8_t* vp = at<uint8_t*>(m, 0x60);
  const float cx = x * 1024.0f + 512.0f, cy = y * 1024.0f + 512.0f;
  const float dx = vp ? cx - at<float>(vp, 0xe0) : 0.0f, dy = vp ? cy - at<float>(vp, 0xe4) : 0.0f;
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  char line[200];
  // lod_from/lod_to/geom columns carry the pending, issued and finished list lengths.
  std::snprintf(line, sizeof(line), "%u,%.1f,%p,,0,cell,%s,%.0f,,,,,,,,%d,%d,%d,%08x,%.0f,%.0f,\n",
                glide::renderer().frame_index(), 1000.0 * double(now.QuadPart - g_t0.QuadPart) / double(g_freq.QuadPart),
                map, show ? "cell" : "", std::sqrt(dx * dx + dy * dy), list_len(m, 0xbc), list_len(m, 0xc8),
                list_len(m, 0xd4), f, cx, cy);
  g_buf += line;
}

// CPU time per thread with its start address (u9.exe workers: 0x4e39f0 loader A, 0x4e4160 appearance
// worker), to tell a CPU-bound loader from one that waits on IO or locks.
void log_thread_times() {
  using QueryFn = LONG(WINAPI*)(HANDLE, int, void*, ULONG, ULONG*);
  const auto query = reinterpret_cast<QueryFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE || !query) return;
  const double wall = double(GetTickCount64() - g_start_tick) / 1000.0;
  THREADENTRY32 te{sizeof(te)};
  for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
    if (te.th32OwnerProcessID != GetCurrentProcessId()) continue;
    HANDLE h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
    if (!h) continue;
    void* start = nullptr;
    query(h, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof(start), nullptr);
    FILETIME c, e, k, u;
    if (GetThreadTimes(h, &c, &e, &k, &u)) {
      auto secs = [](const FILETIME& f) { return double(uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime) / 1e7; };
      U9R_LOG("pop trace: thread %5lu start %p user %.1f s kernel %.1f s (trace %.0f s)", te.th32ThreadID, start, secs(u),
              secs(k), wall);
    }
    CloseHandle(h);
  }
  CloseHandle(snap);
}

void summary() {
  std::string s = "pop trace (visible rows only exclude side/near):";
  char part[64];
  for (int e = 0; e < kEvents; ++e) {
    for (int c = 0; c < kCauses; ++c) {
      if (!g_counts[e][c]) continue;
      std::snprintf(part, sizeof(part), " %s%s%s=%llu", kEventName[e], c ? "/" : "", kCauseName[c], g_counts[e][c]);
      s += part;
    }
  }
  U9R_LOG("%s; %llu rows", s.c_str(), g_rows);
}

uint64_t __fastcall hk_objects(void* cam, void* edx) {
  const uint64_t r = orig_objects(cam, edx);
  after_objects(cam);
  return r;
}

}  // namespace

bool enabled() { return g_enabled; }

namespace {
// Texture bind 0x5abeb0 thiscall(manager, info) ret 4: info +8 s16 bitmap id, +0xa frame. It takes
// bitmap 0 when the bitmap table [0x84f7f4] (0x30-byte entries at +0x36c, present byte +0x37b,
// 0x41dcb0) has no entry for the id.
using BindFn = void(__fastcall*)(void*, void*, uint8_t*);
BindFn orig_bind;
int g_bind_id = -1, g_bind_frame = -1;
uint64_t g_binds = 0, g_bind0 = 0, g_bind0_frames = 0, g_bind_fallbacks = 0, g_magenta = 0, g_downloads = 0;
std::unordered_map<uint32_t, uint32_t> g_magenta_ids, g_fallback_ids;

void __fastcall hk_bind(void* mgr, void* edx, uint8_t* info) {
  g_bind_id = *reinterpret_cast<const int16_t*>(info + 8);
  g_bind_frame = *reinterpret_cast<const int16_t*>(info + 0xa);
  ++g_binds;
  if (g_bind_id == 0) {
    // Bitmap 0 is the "default" placeholder (magenta) the terrain shows until its texture loads.
    static uint32_t last_frame = ~0u;
    ++g_bind0;
    const uint32_t f = glide::renderer().frame_index();
    if (f != last_frame) last_frame = f, ++g_bind0_frames;
  }
  const uint8_t* table = *reinterpret_cast<uint8_t* const*>(0x84f7f4);
  if (table && g_bind_id >= 0 && !table[g_bind_id * 0x30 + 0x37b]) {
    if (g_bind_fallbacks < 6) {
      void* frames[32];
      const USHORT k = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
      std::string s;
      char part[16];
      for (USHORT i = 0, shown = 0; i < k && shown < 12; ++i) {
        const auto a = reinterpret_cast<uintptr_t>(frames[i]);
        if (a < 0x401000 || a >= 0x740000) continue;
        std::snprintf(part, sizeof(part), " %08x", unsigned(a));
        s += part;
        ++shown;
      }
      U9R_LOG("pop trace: bitmap %d missing (drawn as bitmap 0), stack%s", g_bind_id, s.c_str());
    }
    ++g_bind_fallbacks;
    ++g_fallback_ids[uint32_t(g_bind_id)];
  }
  orig_bind(mgr, edx, info);
  g_bind_id = g_bind_frame = -1;
}

// In-memory texture id allocator 0x41de40 thiscall(bitmaps, out[2]) ret 4: first free index of the
// 0x400-entry table at +0x6af70 -> id 8000 + index. When all are taken its scan runs past the table
// and can return 9025, which 0x41df00 (valid 8000..9024) refuses: that texture never exists.
using AllocFn = int*(__fastcall*)(void*, void*, int*);
AllocFn orig_alloc;
uint64_t g_alloc = 0, g_alloc_bad = 0;
int g_alloc_max = 0;

int* __fastcall hk_alloc(void* bitmaps, void* edx, int* out) {
  int* r = orig_alloc(bitmaps, edx, out);
  ++g_alloc;
  if (out[0] >= 8000 + kTextureIds || out[0] < 0) ++g_alloc_bad;
  g_alloc_max = std::max(g_alloc_max, out[0]);
  return r;
}

// Speech start 0x538b10 thiscall(sound manager, object, speech id, flags, volume) ret 0x10: 2 = sound
// off, 1 = refused by 0x530b50 before Speech.flx is read, 0 = queued on the speech list (+0x90).
// Buffer pool: +0x50 array of {buffer, byte in use at +4}, count +0xb0. Lists: object sounds +0x78,
// free sounds +0x84, speech +0x90 (node +4 next).
using SpeechFn = int(__fastcall*)(void*, void*, int, int, int, int);
SpeechFn orig_speech;
int g_speech_logged = 0;

int sound_list(const uint8_t* snd, uint32_t head) {
  int n = 0;
  for (auto* p = at<uint8_t*>(snd, head); p && n < 100000; p = at<uint8_t*>(p, 4)) ++n;
  return n;
}

int __fastcall hk_speech(void* snd, void* edx, int obj, int id, int flags, int volume) {
  const int r = orig_speech(snd, edx, obj, id, flags, volume);
  if (g_speech_logged++ < 40) {
    const auto* s = static_cast<const uint8_t*>(snd);
    const uint32_t n = at<uint32_t>(s, 0xb0);
    const uint8_t* pool = at<uint8_t*>(s, 0x50);
    uint32_t busy = 0;
    for (uint32_t i = 0; pool && i < n; ++i) busy += pool[i * 8 + 4] != 0;
    U9R_LOG("pop trace: speech start obj %d id %d flags %x vol %d -> %d; buffers %u/%u busy; object sounds %d, free "
            "sounds %d, speech %d",
            obj, id, flags, volume, r, busy, n, sound_list(s, 0x78), sound_list(s, 0x84), sound_list(s, 0x90));
  }
  return r;
}

// Say opcode line read (0x6176d7..0x6176df): line = [[process +0xdc] +0xc], speech id = line +0xc
// (-1 = unvoiced). Patched at 0x6176df (mov [esp+0x18], eax / xor eax, eax) to log each line.
int g_say_lines = 0;
const uint32_t g_say_back = 0x6176e5;

void __stdcall log_say(const uint8_t* process) {
  if (g_say_lines >= 120) return;
  __try {
    const uint8_t* ctx = at<uint8_t*>(process, 0xdc);
    const uint32_t* line = at<uint32_t*>(ctx, 0xc);
    // The handler runs every frame while a line is up: log each line once.
    static const uint32_t* last = nullptr;
    if (line == last) return;
    last = line;
    char text[72] = {};
    if (const char* t = reinterpret_cast<const char*>(uintptr_t(line[0])))
      for (int i = 0; i < 70 && t[i]; ++i) text[i] = t[i] >= 32 && t[i] < 127 ? t[i] : '.';
    ++g_say_lines;
    U9R_LOG("pop trace: say line %p frame %u: id %d speaker %u fields %08x %08x %08x %08x %08x %08x text \"%s\"", line,
            glide::renderer().frame_index(), int(line[3]), line[4], line[0], line[1], line[2], line[5], line[6],
            line[7], text);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    U9R_LOG("pop trace: say line unreadable");
  }
}

__declspec(naked) void say_stub() {
  __asm {
    pushad
    pushfd
    push edi
    call log_say
    popfd
    popad
    mov dword ptr [esp + 0x18], eax
    xor eax, eax
    jmp dword ptr [g_say_back]
  }
}

// Line build 0x615fc0 fastcall(prefix "<speaker name> : ", text) -> 0xa4-byte line: the speech id
// (+0xc) and wide translation (+8) come from looking up prefix + text in the dictionary 0xae7848
// (0x5458a0); a miss leaves id -1, so the line shows its text unvoiced. Speaker names come from
// 0x61de40: actor +4, or for actors with flag 0x800 the first conversation participant (+0x248)
// of the same class.
using LineFn = uint32_t*(__fastcall*)(const char*, const char*);
LineFn orig_line;
int g_line_logged = 0;

void copy_printable(char* out, int cap, const char* s) {
  int i = 0;
  for (; s && i < cap - 1 && s[i]; ++i) out[i] = s[i] >= 32 && s[i] < 127 ? s[i] : '.';
  out[i] = 0;
}

// Translation dictionary: hash table [0xae7c50] with [0xae7c54] buckets of 0xc bytes (+4 chain head);
// node +4 next, +8 bucket, +0xc ~CRC32 of the key, +0x10 line index. Lookup 0x5458a0 fastcall(key,
// out) -> al. Loaded by 0x545580 (text.flx/misctext.flx; table from 0x4af030), freed by 0x545810.
// The table is snapshotted on the first hit and checked every frame for changes.
using DictLookupFn = bool(__fastcall*)(const char*, int*);
const auto dict_lookup = reinterpret_cast<DictLookupFn>(0x5458a0);
std::string g_dict_good_key;
const uint8_t* g_dict_table = nullptr;
uint32_t g_dict_count = 0;
std::vector<uint32_t> g_dict_buckets;  // Snapshot of bucket words (3 per bucket).
struct DictNode { const uint32_t* p; uint32_t w[5]; };
std::vector<DictNode> g_dict_nodes;
int g_dict_change_lines = 0;
bool g_dict_reported_buckets = false, g_dict_reported_nodes = false;

void dict_snapshot() {
  g_dict_table = *reinterpret_cast<uint8_t* const*>(uintptr_t(0xae7c50));
  g_dict_count = *reinterpret_cast<const uint32_t*>(uintptr_t(0xae7c54));
  g_dict_buckets.assign(reinterpret_cast<const uint32_t*>(g_dict_table),
                        reinterpret_cast<const uint32_t*>(g_dict_table) + g_dict_count * 3);
  g_dict_nodes.clear();
  for (uint32_t b = 0; b < g_dict_count; ++b)
    for (auto* n = reinterpret_cast<const uint32_t*>(uintptr_t(g_dict_buckets[b * 3 + 1])); n && g_dict_nodes.size() < 200000;
         n = reinterpret_cast<const uint32_t*>(uintptr_t(n[1])))
      g_dict_nodes.push_back({n, {n[0], n[1], n[2], n[3], n[4]}});
  U9R_LOG("pop trace: dict snapshot frame %u: table %p, %u buckets, %zu nodes", glide::renderer().frame_index(),
          g_dict_table, g_dict_count, g_dict_nodes.size());
}

void watch_dict() {
  if (!g_dict_table || g_dict_change_lines >= 60) return;
  const auto* t = *reinterpret_cast<uint8_t* const*>(uintptr_t(0xae7c50));
  const uint32_t c = *reinterpret_cast<const uint32_t*>(uintptr_t(0xae7c54));
  const uint32_t frame = glide::renderer().frame_index();
  __try {
    if (t != g_dict_table || c != g_dict_count) {
      ++g_dict_change_lines;
      U9R_LOG("pop trace: dict frame %u: table %p -> %p, buckets %u -> %u", frame, g_dict_table, t, g_dict_count, c);
      g_dict_table = nullptr;
      return;
    }
    const auto* w = reinterpret_cast<const uint32_t*>(t);
    if (!g_dict_reported_buckets && std::memcmp(w, g_dict_buckets.data(), g_dict_buckets.size() * 4) != 0) {
      g_dict_reported_buckets = true;
      int shown = 0, changed = 0;
      for (size_t i = 0; i < g_dict_buckets.size(); ++i) {
        if (w[i] == g_dict_buckets[i]) continue;
        ++changed;
        if (shown++ < 12) U9R_LOG("pop trace: dict frame %u: bucket word %zu (%p) %08x -> %08x", frame, i, w + i, g_dict_buckets[i], w[i]);
      }
      g_dict_change_lines += shown;
      U9R_LOG("pop trace: dict frame %u: %d bucket words changed", frame, changed);
    }
    // Nodes: every 8th frame (pointer chase over the whole table).
    if (!g_dict_reported_nodes && (frame & 7) == 0) {
      int shown = 0, changed = 0;
      for (const auto& n : g_dict_nodes) {
        if (std::memcmp(n.p, n.w, sizeof n.w) == 0) continue;
        ++changed;
        if (shown++ < 12)
          U9R_LOG("pop trace: dict frame %u: node %p %08x %08x %08x %08x %08x -> %08x %08x %08x %08x %08x", frame, n.p, n.w[0],
                  n.w[1], n.w[2], n.w[3], n.w[4], n.p[0], n.p[1], n.p[2], n.p[3], n.p[4]);
      }
      if (changed) {
        g_dict_reported_nodes = true;
        g_dict_change_lines += shown;
        U9R_LOG("pop trace: dict frame %u: %d of %zu nodes changed", frame, changed, g_dict_nodes.size());
        // Context for the writer: the 64 bytes before the first changed node and the node itself.
        for (const auto& n : g_dict_nodes)
          if (std::memcmp(n.p, n.w, sizeof n.w) != 0) {
            const auto* b = reinterpret_cast<const uint32_t*>(n.p) - 16;
            for (int r = 0; r < 24; r += 8)
              U9R_LOG("pop trace: dict around %p: %08x %08x %08x %08x %08x %08x %08x %08x", b + r, b[r], b[r + 1], b[r + 2],
                      b[r + 3], b[r + 4], b[r + 5], b[r + 6], b[r + 7]);
            break;
          }
      }
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    ++g_dict_change_lines;
    U9R_LOG("pop trace: dict frame %u: table unreadable", frame);
    g_dict_table = nullptr;
  }
}

using DictLoadFn = void(__fastcall*)(char);
DictLoadFn orig_dict_load;
void __fastcall hk_dict_load(char flag) {
  U9R_LOG("pop trace: dict load 0x545580(%d) frame %u from %08x", int(flag), glide::renderer().frame_index(),
          uint32_t(uintptr_t(_ReturnAddress())));
  orig_dict_load(flag);
  g_dict_table = nullptr;
}
using DictFreeFn = void(__cdecl*)();
DictFreeFn orig_dict_free;
void __cdecl hk_dict_free() {
  U9R_LOG("pop trace: dict free 0x545810 frame %u from %08x", glide::renderer().frame_index(),
          uint32_t(uintptr_t(_ReturnAddress())));
  orig_dict_free();
  g_dict_table = nullptr;
}

// r, prefix and text are the engine's own valid objects here; the table walk has its own __try.
void check_line(const uint32_t* r, const char* prefix, const char* text) {
  if (r && int(r[3]) != -1 && g_dict_good_key.empty()) {
    g_dict_good_key = std::string(prefix) + text;
    dict_snapshot();
  } else if (r && int(r[3]) == -1 && !g_dict_good_key.empty() && g_line_logged < 200) {
    int idx = -1;
    const bool hit = dict_lookup(g_dict_good_key.c_str(), &idx);
    U9R_LOG("pop trace: line miss; table %p buckets %u; earlier key \"%.40s\" -> %d (%d)",
            *reinterpret_cast<void* const*>(uintptr_t(0xae7c50)), *reinterpret_cast<const uint32_t*>(uintptr_t(0xae7c54)),
            g_dict_good_key.c_str(), int(hit), idx);
  }
}

uint32_t* __fastcall hk_line(const char* prefix, const char* text) {
  uint32_t* r = orig_line(prefix, text);
  check_line(r, prefix, text);
  if (g_line_logged < 200) {
    ++g_line_logged;
    char p[48], t[72];
    __try {
      copy_printable(p, sizeof p, prefix);
      copy_printable(t, sizeof t, text);
      U9R_LOG("pop trace: line build %p frame %u from %08x: id %d translated %u prefix \"%s\" text \"%s\"", r,
              glide::renderer().frame_index(), uint32_t(uintptr_t(_ReturnAddress())), r ? int(r[3]) : -2,
              r && r[2] ? 1u : 0u, p, t);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
      U9R_LOG("pop trace: line build unreadable");
    }
  }
  return r;
}

// Voice check 0x530b00 thiscall([0xad130c] speech archive holder, speech id) -> al: the say opcode
// (0x6178f9..0x61791b) voices a line only when the archive's lookup (holder -> object, vtable +8:
// out {data, size}) gives a size other than 0/-1. Logged with the raw lookup result.
using VoiceCheckFn = uint32_t(__fastcall*)(void*, void*, int);
VoiceCheckFn orig_voice_check;
int g_voice_check_lines = 0;

uint32_t __fastcall hk_voice_check(void* holder, void* edx, int id) {
  const uint32_t r = orig_voice_check(holder, edx, id);
  if (g_voice_check_lines++ < 60) {
    uint32_t out[4] = {};
    void* obj = *static_cast<void**>(holder);
    if (obj) reinterpret_cast<uint32_t*(__fastcall*)(void*, void*, uint32_t*, int)>((*reinterpret_cast<void***>(obj))[2])(obj, nullptr, out, id);
    U9R_LOG("pop trace: voice check id %d -> %u (entry %08x size %d) frame %u", id, r & 0xff, out[0], int(out[1]),
            glide::renderer().frame_index());
  }
  return r;
}

// Speech stream service 0x533280 fastcall(sound object): waits (timeout 0) on the buffer's position
// notification events (+0x38, count +0x3c), refills from the line's data (0x532fe0; write position
// +0x40), and once the data ends (+0x56 = 1, end +0x48, bytes left +0x4c) stops the buffer. Logged for
// 2D speech objects (on the speech list, +0x51 == 0) whenever those fields change, with call counts.
using StreamFn = int(__fastcall*)(void*);
StreamFn orig_stream;
std::unordered_map<const void*, std::pair<uint64_t, uint32_t>> g_stream_state;  // fields, calls since last log
int g_stream_lines = 0;

bool on_speech_list(const void* so) {
  const uint8_t* snd = *reinterpret_cast<uint8_t* const*>(0xad1324);
  for (auto* node = snd ? at<uint8_t*>(snd, 0x90) : nullptr; node; node = at<uint8_t*>(node, 4))
    if (at<void*>(node, 0xc) == so) return true;
  return false;
}

int __fastcall hk_stream(void* so) {
  const int r = orig_stream(so);
  const auto* o = static_cast<const uint8_t*>(so);
  if (g_stream_lines >= 400 || o[0x51] || !on_speech_list(so)) return r;
  const uint64_t key = uint64_t(at<uint32_t>(o, 0x40)) << 32 ^ uint64_t(at<uint32_t>(o, 0x4c)) << 8 ^ o[0x56];
  auto& st = g_stream_state[so];
  ++st.second;
  if (st.first == key && st.second < 600) return r;
  ++g_stream_lines;
  U9R_LOG("pop trace: speech stream %p frame %u (%u calls): write %x end %x left %d draining %u events %u -> %d", so,
          glide::renderer().frame_index(), st.second, at<uint32_t>(o, 0x40), at<uint32_t>(o, 0x48), at<int>(o, 0x4c),
          o[0x56], at<uint32_t>(o, 0x3c), r);
  st = {key, 0};
  return r;
}

// Per frame: each queued speech node's sound object (node +0xc): bytes +0x51..+0x56 (+0x53 loaded,
// +0x51 3D) and IDirectSoundBuffer::GetStatus (object +0xc, vtable +0x24) when loaded. Logged on change.
std::unordered_map<const void*, uint64_t> g_speech_state;
int g_speech_watch_lines = 0;

void watch_speech() {
  const uint8_t* snd = *reinterpret_cast<uint8_t* const*>(0xad1324);
  if (!snd || g_speech_watch_lines >= 300) return;
  for (auto* node = at<uint8_t*>(snd, 0x90); node; node = at<uint8_t*>(node, 4)) {
    const uint8_t* so = at<uint8_t*>(node, 0xc);
    if (!so) continue;
    uint64_t key = 0;
    for (int i = 0x51; i <= 0x56; ++i) key = key << 8 | so[i];
    // IDirectSoundBuffer vtable: 6 GetVolume, 7 GetPan, 9 GetStatus.
    DWORD status = 0xffffffff;
    LONG volume = 1, pan = 1;
    if (so[0x53]) {
      if (void* buf = at<void*>(so, 0xc)) {
        void** vt = *reinterpret_cast<void***>(buf);
        reinterpret_cast<HRESULT(__stdcall*)(void*, DWORD*)>(vt[9])(buf, &status);
        reinterpret_cast<HRESULT(__stdcall*)(void*, LONG*)>(vt[6])(buf, &volume);
        reinterpret_cast<HRESULT(__stdcall*)(void*, LONG*)>(vt[7])(buf, &pan);
      }
    }
    key = key << 32 ^ status ^ uint64_t(uint32_t(volume)) << 20 ^ uint64_t(uint32_t(pan)) << 40;
    auto& last = g_speech_state[node];
    if (last == key) continue;
    last = key;
    ++g_speech_watch_lines;
    U9R_LOG("pop trace: speech node %p frame %u: bytes51-56 %02x %02x %02x %02x %02x %02x status %lx volume %ld pan %ld",
            node, glide::renderer().frame_index(), so[0x51], so[0x52], so[0x53], so[0x54], so[0x55], so[0x56],
            static_cast<unsigned long>(status), volume, pan);
  }
}

void log_textures() {
  int live = 0;
  if (const uint8_t* bm = *reinterpret_cast<uint8_t* const*>(0x84f7f4))
    for (int i = 0; i < kTextureIds; ++i) live += at<int>(bm, kTextureIdTable + i * 4) != 0;
  U9R_LOG("pop trace: in-memory texture ids: %llu allocated, %llu out of range, max id %d, %d of %d in use at exit",
          g_alloc, g_alloc_bad, g_alloc_max, live, kTextureIds);
  U9R_LOG("pop trace: bitmap 0 (default) binds %llu on %llu frames", g_bind0, g_bind0_frames);
  U9R_LOG("pop trace: texture binds %llu, bitmap-0 fallbacks %llu (%zu ids); downloads %llu, magenta %llu (%zu ids)",
          g_binds, g_bind_fallbacks, g_fallback_ids.size(), g_downloads, g_magenta, g_magenta_ids.size());
  const glide::TexStats& ts = glide::tex_stats();
  U9R_LOG("pop trace: TMU downloads %llu, replaced same address %llu, overlapping another slot %llu; highest end "
          "%08x / %08x (TMU size %d MB)", ts.downloads, ts.same_addr, ts.overlaps, ts.max_end[0], ts.max_end[1],
          texture_slots::memory_mb());
  for (const auto* m : {&g_magenta_ids, &g_fallback_ids}) {
    std::vector<std::pair<uint32_t, uint32_t>> v(m->begin(), m->end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    std::string s = m == &g_magenta_ids ? "pop trace: magenta bitmap:frame x count:" : "pop trace: fallback ids:";
    char part[32];
    for (size_t i = 0; i < v.size() && i < 20; ++i) {
      if (m == &g_magenta_ids)
        std::snprintf(part, sizeof(part), " %u:%u x%u", v[i].first >> 16, v[i].first & 0xffff, v[i].second);
      else
        std::snprintf(part, sizeof(part), " %u x%u", v[i].first, v[i].second);
      s += part;
    }
    U9R_LOG("%s", s.c_str());
  }
}
}  // namespace

void note_download(const void* data, unsigned bytes, int format) {
  ++g_downloads;
  // 16-bit formats only: 0xa RGB_565 (magenta 0xf81f), 0xb ARGB_1555 (0x7c1f, any alpha bit).
  if ((format != 0xa && format != 0xb) || bytes < 2) return;
  const auto* p = static_cast<const uint16_t*>(data);
  const unsigned n = bytes / 2;
  unsigned hits = 0;
  // Magenta-ish (the terrain "default" placeholder is magenta/pink stripes with text).
  for (unsigned i = 0; i < n; ++i) {
    const unsigned v = p[i];
    const bool m = format == 0xa ? ((v >> 11) >= 24 && (v & 31) >= 24 && ((v >> 5) & 63) < 24)
                                 : (((v >> 10) & 31) >= 24 && (v & 31) >= 24 && ((v >> 5) & 31) < 12);
    hits += m;
  }
  if (hits * 10 < n * 3) return;
  if (g_magenta < 12) {
    void* frames[24];
    const USHORT k = RtlCaptureStackBackTrace(0, 24, frames, nullptr);
    std::string s;
    char part[16];
    for (USHORT i = 0, shown = 0; i < k && shown < 10; ++i) {
      const auto a = reinterpret_cast<uintptr_t>(frames[i]);
      if (a < 0x401000 || a >= 0x740000) continue;
      std::snprintf(part, sizeof(part), " %08x", unsigned(a));
      s += part;
      ++shown;
    }
    U9R_LOG("pop trace: magenta texture bitmap %d frame %d (%u%% of %u px), stack%s", g_bind_id, g_bind_frame,
            hits * 100 / n, n, s.c_str());
  }
  ++g_magenta;
  ++g_magenta_ids[uint32_t(g_bind_id & 0xffff) << 16 | uint32_t(g_bind_frame & 0xffff)];
}

void note_request() {
  // u9.exe return addresses only (our hook frames are skipped); the EBP chain walk of
  // RtlCaptureStackBackTrace works because u9.exe keeps frame pointers in these paths.
  void* frames[24];
  const USHORT n = RtlCaptureStackBackTrace(1, 24, frames, nullptr);
  Chain c{};
  int k = 0;
  for (USHORT i = 0; i < n && k < 6; ++i) {
    const auto a = reinterpret_cast<uintptr_t>(frames[i]);
    if (a >= 0x401000 && a < 0x740000) c.ret[k++] = uint32_t(a);
  }
  ++g_request_chains[c];
}

void after_objects(void* camera) {
  if (!g_enabled) return;
  auto* cam = static_cast<uint8_t*>(camera);
  Camera& c = g_cameras[camera];
  const uint32_t pass = ++c.pass;
  const uint32_t frame = glide::renderer().frame_index();
  const bool first = pass == 1;
  if (first) {
    const auto* cf = reinterpret_cast<const float*>(cam);
    U9R_LOG("pop trace: camera %p focal %.1f/%.1f center %.1f/%.1f near %.0f middle %.0f far %.0f", camera, cf[2], cf[3],
            cf[0x29], cf[0x2a], at<float>(cam, 0x168), at<float>(cam, 0x170), at<float>(cam, 0x16c));
    // Resource loader A ([0x98c750], worker 0x4e39f0): +0x10 low-priority loads per frame
    // (MaxMeshesPerFrame); 0x98fbd0 frames an unreferenced resource is kept (MaxInstancesPerFrame).
    const uint8_t* loader = *reinterpret_cast<uint8_t**>(0x98c750);
    U9R_LOG("pop trace: loader budget %d per frame, keep %d frames", loader ? at<int>(loader, 0x10) : -1,
            *reinterpret_cast<const int*>(0x98fbd0));
  }
  for (uint8_t* obj = at<uint8_t*>(cam, at<uint8_t>(cam, 0x13c) ? 0x128 : 0x11c); obj; obj = at<uint8_t*>(obj, 0x4)) {
    const uint32_t flags = at<uint32_t>(obj, 0x170);
    const uint8_t* shape = at<uint8_t*>(obj, 0x14);
    State now{pass, uint16_t(shape ? at<uint16_t>(shape, 0xa) : 0xffff), !(flags & kNotDrawn),
              int16_t(at<int32_t>(obj, 0x16c) > 1 ? at<int16_t>(obj, 0x168) : 0), geometry(obj), kNone,
              distance(cam, obj), {}, at<float>(obj, 0xdc)};
    std::memcpy(now.pos, obj + 0x1bc, sizeof(now.pos));
    auto it = c.objects.find(obj);
    const bool known = it != c.objects.end() && it->second.type == now.type;
    if (it != c.objects.end() && !known) {
      if (it->second.drawn) row(frame, cam, nullptr, it->second, kLeave, kNone, nullptr, it->second.lod, -1, it->first);
      c.objects.erase(it);
      it = c.objects.end();
    }
    // A hidden object's cause can change while it stays hidden (behind the camera, then too small);
    // a show is attributed to the last cause seen. Hidden flag and size are re-tested every pass,
    // portal and frustum when those clear or every 4th pass.
    Test t;
    if (!now.drawn) {
      const Cause cheap = (flags & kHiddenFlag) ? kHidden : size_culled(cam, obj, now.dist) ? kSize : kNone;
      const Cause last = known && !it->second.drawn ? it->second.cause : kNone;
      if (!known || first || last == kNone || last == kHidden || last == kSize || ((pass ^ (uintptr_t(obj) >> 4)) & 3) == 0)
        t = classify(cam, obj, now.dist);
      else if (cheap != kNone)
        t.cause = cheap;
      else
        t.cause = last;
      now.cause = t.cause;
    }
    if (!known) {
      Cause cause = now.drawn ? kNone : now.cause;
      if (now.drawn && !g_cells_shown.empty()) {
        const uint32_t key = pack_cell(int(now.pos[0]) >> 10, int(now.pos[1]) >> 10);
        if (std::find(g_cells_shown.begin(), g_cells_shown.end(), key) != g_cells_shown.end()) cause = kCell;
      }
      if (!first) row(frame, cam, obj, now, kEnter, cause, now.drawn ? nullptr : &t, -1, now.lod);
      c.objects.emplace(obj, now);
      continue;
    }
    State& prev = it->second;
    if (now.drawn != prev.drawn) {
      if (now.drawn)
        row(frame, cam, obj, now, kShow, prev.cause, nullptr, prev.lod, now.lod);
      else
        row(frame, cam, obj, now, kHide, now.cause, &t, prev.lod, now.lod);
    } else if (now.drawn && now.lod != prev.lod) {
      row(frame, cam, obj, now, kLod, kNone, nullptr, prev.lod, now.lod);
    } else if (now.drawn && now.geom != prev.geom) {
      row(frame, cam, obj, now, kModel, kNone, nullptr, prev.lod, now.lod);
    }
    prev = now;
  }
  for (auto it = c.objects.begin(); it != c.objects.end();) {
    if (it->second.seen != pass) {
      if (it->second.drawn) row(frame, cam, nullptr, it->second, kLeave, kNone, nullptr, it->second.lod, -1, it->first);
      else ++g_counts[kLeave][it->second.cause];
      it = c.objects.erase(it);
    } else {
      ++it;
    }
  }
  g_cells_shown.clear();
  watch_speech();
  watch_dict();
  const DWORD tick = GetTickCount();
  if (g_buf.size() > (1u << 20) || tick - g_last_flush > 2000) {
    g_last_flush = tick;
    flush();
  }
  if (tick - g_last_summary > 10000) {
    g_last_summary = tick;
    summary();
  }
}

void install() {
  if (!config().trace_pops) return;
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (wchar_t* slash = wcsrchr(path, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"u9r_pops.csv");
  g_file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
  if (g_file == INVALID_HANDLE_VALUE) {
    U9R_LOG("pop trace: cannot create %ls (%lu)", path, GetLastError());
    return;
  }
  g_buf = "frame,ms,cam,obj,type,event,cause,dist,radius,size,depth,px,sx,sy,on_screen,lod_from,lod_to,geom,flags,x,y,z\n";
  QueryPerformanceFrequency(&g_freq);
  QueryPerformanceCounter(&g_t0);
  g_start_tick = GetTickCount64();
  g_enabled = true;
  U9R_LOG("pop trace: writing %ls", path);
  static const uint8_t k_cell_done[] = {0x6a, 0xff, 0x68, 0x5b, 0x18, 0x73, 0x00};
  hook::install(0x5759a0, k_cell_done, &hk_cell_done, &orig_cell_done, "cell load completion (0x5759a0, pop trace)");
  static const uint8_t k_bind[] = {0x81, 0xec, 0x20, 0x01, 0x00, 0x00, 0x53};
  hook::install(0x5abeb0, k_bind, &hk_bind, &orig_bind, "texture bind (0x5abeb0, pop trace)");
  static const uint8_t k_alloc[] = {0x83, 0xec, 0x08, 0x33, 0xd2, 0x89, 0x91, 0x70};
  hook::install(0x41de40, k_alloc, &hk_alloc, &orig_alloc, "in-memory texture id (0x41de40, pop trace)");
  static const uint8_t k_speech[] = {0x55, 0x8b, 0xec, 0x6a, 0xff, 0x68, 0x0e, 0x00, 0x73, 0x00};
  hook::install(0x538b10, k_speech, &hk_speech, &orig_speech, "speech start (0x538b10, pop trace)");
  static const uint8_t k_voice[] = {0x83, 0xec, 0x10, 0x8b, 0x54, 0x24, 0x14, 0x8b};
  hook::install(0x530b00, k_voice, &hk_voice_check, &orig_voice_check, "voice check (0x530b00, pop trace)");
  static const uint8_t k_line[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff};
  hook::install(0x615fc0, k_line, &hk_line, &orig_line, "line build (0x615fc0, pop trace)");
  static const uint8_t k_dict_load[] = {0x6a, 0xff, 0x68, 0x50, 0x04, 0x73, 0x00};
  hook::install(0x545580, k_dict_load, &hk_dict_load, &orig_dict_load, "dictionary load (0x545580, pop trace)");
  static const uint8_t k_dict_free[] = {0x56, 0x8b, 0x35, 0x48, 0x7c, 0xae, 0x00};
  hook::install(0x545810, k_dict_free, &hk_dict_free, &orig_dict_free, "dictionary free (0x545810, pop trace)");
  {
    static const uint8_t k_say[] = {0x89, 0x44, 0x24, 0x18, 0x33, 0xc0};
    uint8_t jmp[6] = {0xe9, 0, 0, 0, 0, 0x90};
    const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&say_stub) - (0x6176df + 5));
    std::memcpy(jmp + 1, &rel, 4);
    hook::patch(0x6176df, k_say, jmp, "say line read (0x6176df, pop trace)");
  }
  static const uint8_t k_stream[] = {0x83, 0xec, 0x08, 0x53, 0x55, 0x56, 0x8b, 0xf1};
  hook::install(0x533280, k_stream, &hk_stream, &orig_stream, "speech stream service (0x533280, pop trace)");
  if (config().trace_frames) return;  // frame_trace owns the 0x55fb40 hook and calls after_objects().
  static const uint8_t k_objects[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x58, 0x53};
  hook::install(0x55fb40, k_objects, &hk_objects, &orig_objects, "Camera::DrawObjects (0x55fb40, pop trace)");
}

void shutdown() {
  if (!g_enabled) return;
  summary();
  log_request_chains();
  log_thread_times();
  log_textures();
  flush();
}

}  // namespace u9r::pop_trace
