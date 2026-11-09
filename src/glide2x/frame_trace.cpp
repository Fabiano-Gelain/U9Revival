#include "glide2x/frame_trace.h"

#include <windows.h>
#include <psapi.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <algorithm>

#include "core/config.h"
#include "core/hook.h"
#include "core/iat.h"
#include "core/log.h"
#include "glide2x/bench.h"
#include "glide2x/game_timing.h"

namespace u9r::frame_trace {
namespace {

// Engine phases, measured inclusive (nested zones overlap: Logic runs inside Tick).
enum Zone { kUpdate, kRender, kTick, kLogic, kSound, kSwap, kPace, kWait, kObjects, kMesh, kCamList, kZones };
const char* const kZoneNames[kZones] = {"update", "render", "tick", "logic", "sound", "swap", "pace", "wait",
                                       "objects", "mesh", "camlist"};

bool g_enabled = false;
DWORD g_main_tid = 0;
double g_ms_per_tick = 0.0;
unsigned g_active = 0;  // Bitmask of zones currently on the main thread's stack.

struct Frame {
  int64_t zone[kZones] = {};
  int tick_calls = 0;
  int last_dt = -1;  // ms the game's GameTick passed to its logic update (0x49f610).
  int wait_n = 0;
  int tris = 0, polys = 0, tex_n = 0;
  // Mesh path 0x5624e0: calls, triangles in the drawn geometry, Glide tris/polys it issued, triangles
  // our fast path drew.
  int meshes = 0, mesh_tris = 0, mesh_gtris = 0, mesh_gpolys = 0, mesh_fast = 0;
  // Vertex lighting 0x4d8d10: calls, summed return (the budget 0x4d7360 counts), total and longest
  // call, and the vertex count of the geometry in the longest call.
  int light_n = 0, light_ret = 0, light_max_verts = 0, light_deferred = 0;
  // Collision sweep and prune: 0x565800 re-sorts one object's endpoints; 0x564340 is one endpoint
  // swap (overlap test + contact add/remove). Longest 0x565800 call and its swap count.
  int sap_n = 0, swaps = 0, sap_max_swaps = 0;
  int chunk_loads = 0;  // Map chunk activations (0x570270) and their cost.
  int64_t chunk_qpc = 0;
  int64_t sap_qpc = 0, sap_max_qpc = 0;
  int64_t light_qpc = 0, light_max_qpc = 0;
  uint32_t tex_bytes = 0;
  int64_t tex_flush = 0, tex_create = 0;
} g_frame;

std::atomic<int> g_read_n{0}, g_open_n{0}, g_map_n{0};
std::atomic<int64_t> g_read_bytes{0}, g_read_qpc{0}, g_open_qpc{0};

HANDLE g_file = INVALID_HANDLE_VALUE;
std::string g_buf;
int64_t g_start = 0, g_last_end = 0, g_swap_start = 0;
DWORD g_last_faults = 0, g_last_gtc = 0;
unsigned g_frames = 0;
// Downloads per texture manager size class (0x5ab9e0: 14 classes, 2^4..2^17 bytes incl. mips).
uint64_t g_tex_class[18];
bool g_flushed = false;
bool g_nesting_logged = false;

int64_t now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

double ms(int64_t ticks) { return double(ticks) * g_ms_per_tick; }

bool on_main() { return GetCurrentThreadId() == g_main_tid; }

struct Scope {
  Zone z;
  int64_t t0;
  bool outer;
  explicit Scope(Zone zone) : z(zone), t0(now()), outer(!(g_active & (1u << zone))) { g_active |= 1u << z; }
  ~Scope() {
    if (!outer) return;  // Recursive entry: the outer scope already covers it.
    g_active &= ~(1u << z);
    g_frame.zone[z] += now() - t0;
  }
};

// Functions without stack arguments are hooked as __fastcall(ecx, edx) so ecx/edx pass through
// whether the original is __cdecl or __thiscall; the 64-bit return keeps edx:eax intact in case the
// original returns a value (the Scope destructor's QPC call would clobber it otherwise).
using PlainFn = uint64_t(__fastcall*)(void*, void*);
using LogicFn = void(__fastcall*)(void*, void*, int);
PlainFn orig_update, orig_render, orig_tick, orig_sound, orig_objects, orig_camlist;
LogicFn orig_logic;

uint64_t __fastcall hk_render(void* c, void* d) { Scope s(kRender); return orig_render(c, d); }
uint64_t __fastcall hk_tick(void* c, void* d) { Scope s(kTick); return orig_tick(c, d); }
uint64_t __fastcall hk_sound(void* c, void* d) { Scope s(kSound); return orig_sound(c, d); }
uint64_t __fastcall hk_objects(void* c, void* d) { Scope s(kObjects); return orig_objects(c, d); }
uint64_t __fastcall hk_camlist(void* c, void* d) { Scope s(kCamList); return orig_camlist(c, d); }

// 0x4d8d10 thiscall(lighting, geometry, 8 more args), ret 0x24: relights one geometry's vertex colors;
// called from 0x4d7360 under its per-frame budget. geometry+0xa8 -> +0x10 = vertex count.
using LightFn = int(__fastcall*)(void*, void*, uint8_t*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                 uint32_t, uint32_t);
LightFn orig_light;
// 0x4ca680 thiscall(map, cell x, cell y), ret 8: activates a map cell's objects (1024-unit cells;
// collision insert via 0x4cc720 -> 0x565920). Reached from chunk loads (0x570270, lazy instance
// resolution 0x4ceb30) and 0x573480. Records who asked for it and how far from the camera
// ([[0x850228]+0xbc] +0xc4 = world position).
using ChunkFn = uint64_t(__fastcall*)(void*, void*, int, int);
ChunkFn orig_chunk;
std::unordered_map<std::string, int> g_chunk_chains;
int g_chunk_dist[8];  // Chebyshev distance in cells from the camera's cell: 0..6, 7 = 7+.

// Per-object simulation calls a virtual at 0x57cf11 (call [edx+0x180], ecx = object, its position at
// +0x160 among the args) that resolves objects (0x4c4e40) and caused 68% of far cell activations.
// The thunk records which object is asking while that call runs.
const uint8_t* g_requester = nullptr;
uint32_t g_requester_ret = 0;
std::unordered_map<std::string, int> g_requesters;  // "vtable cam:<cells> req->cell:<cells>"
int g_requests_logged = 0;
// Endpoint bubbles (0x564540, collision_fast.cpp): calls, swaps, and bubbles of >= 1000 swaps.
uint64_t g_bubble_calls = 0, g_bubble_swaps = 0, g_long_calls = 0, g_long_swaps = 0, g_long_empty = 0;

__declspec(naked) void requester_thunk() {
  __asm {
    mov g_requester, ecx
    pop g_requester_ret
    call dword ptr [edx + 0x180]
    mov g_requester, 0
    jmp g_requester_ret
  }
}

void record_requester(int x, int y, int cx, int cy) {
  const uint8_t* o = g_requester;
  const auto* p = reinterpret_cast<const float*>(o + 0x160);
  const int ox = int(p[0]) >> 10, oy = int(p[1]) >> 10;
  const int cam_cells = std::min(std::max(std::abs(ox - cx), std::abs(oy - cy)), 99);
  const int req_cells = std::min(std::max(std::abs(x - ox), std::abs(y - oy)), 99);
  char key[64];
  std::snprintf(key, sizeof(key), "vtbl %x cam:%d req->cell:%d", *reinterpret_cast<const uint32_t*>(o), cam_cells,
                req_cells);
  ++g_requesters[key];
  if (g_requests_logged++ < 10)
    U9R_LOG("frame trace: requester %p vtbl %x pos %.0f %.0f %.0f (+0xd8 %08x +0xdc %08x) camera cell %d,%d -> cell %d,%d",
            o, *reinterpret_cast<const uint32_t*>(o), p[0], p[1], p[2], *reinterpret_cast<const uint32_t*>(o + 0xd8),
            *reinterpret_cast<const uint32_t*>(o + 0xdc), cx, cy, x, y);
}

void record_chunk(int x, int y) {
  void* frames[24];
  const USHORT n = RtlCaptureStackBackTrace(2, 24, frames, nullptr);
  std::string chain;
  int found = 0;
  for (USHORT i = 0; i < n && found < 6; ++i) {
    const auto a = uintptr_t(frames[i]);
    if (a < 0x401000 || a >= 0x740000) continue;
    char b[12];
    std::snprintf(b, sizeof(b), found ? "<%x" : "%x", unsigned(a));
    chain += b;
    ++found;
  }
  ++g_chunk_chains[chain];
  const auto* holder = *reinterpret_cast<const uint8_t* const*>(0x850228);
  const auto* cam = holder ? *reinterpret_cast<const uint8_t* const*>(holder + 0xbc) : nullptr;
  if (!cam) return;
  const int cx = int(*reinterpret_cast<const float*>(cam + 0xc4)) >> 10;
  const int cy = int(*reinterpret_cast<const float*>(cam + 0xc8)) >> 10;
  const int dx = std::abs(x - cx);
  const int dy = std::abs(y - cy);
  ++g_chunk_dist[std::min(std::max(dx, dy), 7)];
  if (g_requester) record_requester(x, y, cx, cy);
}

uint64_t __fastcall hk_chunk(void* c, void* d, int x, int y) {
  record_chunk(x, y);
  const int64_t t0 = now();
  const uint64_t r = orig_chunk(c, d, x, y);
  ++g_frame.chunk_loads;
  g_frame.chunk_qpc += now() - t0;
  return r;
}

void log_chunks() {
  if (g_chunk_chains.empty()) return;
  U9R_LOG("frame trace: chunk activations by camera distance (cells 0..6, 7+): %d %d %d %d %d %d %d %d",
          g_chunk_dist[0], g_chunk_dist[1], g_chunk_dist[2], g_chunk_dist[3], g_chunk_dist[4], g_chunk_dist[5],
          g_chunk_dist[6], g_chunk_dist[7]);
  std::vector<std::pair<int, std::string>> v;
  for (const auto& [k, n] : g_chunk_chains) v.emplace_back(n, k);
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  for (size_t i = 0; i < v.size() && i < 12; ++i) U9R_LOG("  %6d  %s", v[i].first, v[i].second.c_str());
  v.clear();
  for (const auto& [k, n] : g_requesters) v.emplace_back(n, k);
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  U9R_LOG("frame trace: endpoint bubbles %llu (%llu swaps); >= 1000 swaps: %llu calls, %llu swaps, %llu with no contacts",
          g_bubble_calls, g_bubble_swaps, g_long_calls, g_long_swaps, g_long_empty);
  U9R_LOG("frame trace: 0x57cf11 requesters (cells from camera, requester to activated cell):");
  for (size_t i = 0; i < v.size() && i < 16; ++i) U9R_LOG("  %6d  %s", v[i].first, v[i].second.c_str());
}

using SapMoveFn = uint64_t(__fastcall*)(void*, void*);
using SapSwapFn = uint64_t(__fastcall*)(void*, void*, uint32_t);
SapMoveFn orig_sap_move;
SapSwapFn orig_sap_swap;
int g_sap_depth = 0;

uint64_t __fastcall hk_sap_swap(void* c, void* d, uint32_t a) {
  ++g_frame.swaps;
  return orig_sap_swap(c, d, a);
}

uint64_t __fastcall hk_sap_move(void* c, void* d) {
  if (g_sap_depth++) {
    const uint64_t r = orig_sap_move(c, d);
    --g_sap_depth;
    return r;
  }
  const int swaps0 = g_frame.swaps;
  const int64_t t0 = now();
  const uint64_t r = orig_sap_move(c, d);
  const int64_t dt = now() - t0;
  --g_sap_depth;
  ++g_frame.sap_n;
  g_frame.sap_qpc += dt;
  if (dt > g_frame.sap_max_qpc) {
    g_frame.sap_max_qpc = dt;
    g_frame.sap_max_swaps = g_frame.swaps - swaps0;
  }
  return r;
}

int __fastcall hk_light(void* c, void* d, uint8_t* geo, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, uint32_t a6,
                        uint32_t a7, uint32_t a8, uint32_t a9) {
  static bool logged = false;
  if (!logged) {
    logged = true;
    const auto* m = static_cast<const uint8_t*>(c);
    U9R_LOG("frame trace: lighting %p interval(+0x40)=%u budget(+0x8c)=%d frame(+0x78)=%u", c,
            *reinterpret_cast<const uint32_t*>(m + 0x40), *reinterpret_cast<const int*>(m + 0x8c),
            *reinterpret_cast<const uint32_t*>(m + 0x78));
  }
  const int64_t t0 = now();
  const int r = orig_light(c, d, geo, a2, a3, a4, a5, a6, a7, a8, a9);
  const int64_t dt = now() - t0;
  ++g_frame.light_n;
  g_frame.light_ret += r;
  g_frame.light_qpc += dt;
  if (dt > g_frame.light_max_qpc) {
    g_frame.light_max_qpc = dt;
    const uint8_t* g = geo ? *reinterpret_cast<uint8_t* const*>(geo + 0xa8) : nullptr;
    g_frame.light_max_verts = g ? *reinterpret_cast<const int*>(g + 0x10) : -1;
  }
  return r;
}

// Sampling profiler for long logic steps (world chunk loads cost 16-28 ms inside 0x49f610): while
// logic has run for more than kSampleAfterMs, a thread suspends the main thread about every
// millisecond and records EIP plus the EBP-chain return addresses (u9.exe keeps frame pointers).
// Output: <game>\u9r_samples.csv, one row per sample, mapped to functions offline.
// Whole frames are sampled too once [Debug] TraceSampleAfterMs have passed since the frame's update
// began, inside or after it; 0 profiles every frame.
constexpr double kSampleAfterMs = 4.0;
constexpr int kStackDepth = 32;
std::atomic<int64_t> g_logic_start{0};
std::atomic<int64_t> g_frame_start{0};
std::atomic<bool> g_sampler_run{false};
std::mutex g_samples_mutex;
std::string g_samples;

uint64_t __fastcall hk_update(void* c, void* d) {
  Scope s(kUpdate);
  g_frame_start = s.t0;
  return orig_update(c, d);
}

void __fastcall hk_logic(void* c, void* d, int dt_ms) {
  ++g_frame.tick_calls;
  g_frame.last_dt = dt_ms;
  Scope s(kLogic);
  g_logic_start = s.t0;
  orig_logic(c, d, dt_ms);
  g_logic_start = 0;
}

// No allocation here: the target thread is suspended and may hold the heap lock.
int walk_stack(const CONTEXT& ctx, uint32_t* out, int max) {
  int n = 0;
  out[n++] = ctx.Eip;
  uint32_t ebp = ctx.Ebp;
  __try {
    while (n < max && ebp >= ctx.Esp && ebp < ctx.Esp + (1u << 20) && (ebp & 3) == 0) {
      const uint32_t* frame = reinterpret_cast<const uint32_t*>(uintptr_t(ebp));
      uint32_t ret = frame[1], next = frame[0];
      if (ret < 0x10000) break;  // Not a frame.
      out[n++] = ret;  // System DLLs keep frame pointers on x86, so the chain continues through them.
      if (next <= ebp) break;
      ebp = next;
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
  return n;
}

DWORD WINAPI sampler(void*) {
  HANDLE thread = nullptr;
  DWORD thread_id = 0;
  uint32_t stack[kStackDepth];
  while (g_sampler_run) {
    Sleep(1);
    int64_t start = g_logic_start;
    std::atomic<int64_t>* source = &g_logic_start;
    if (!start || ms(now() - start) < kSampleAfterMs) {
      start = g_frame_start;
      source = &g_frame_start;
      if (!start || ms(now() - start) < config().trace_sample_after_ms) continue;
    }
    if (thread_id != g_main_tid) {
      if (thread) CloseHandle(thread);
      thread_id = g_main_tid;
      thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, thread_id);
      if (!thread) continue;
    }
    if (SuspendThread(thread) == DWORD(-1)) continue;
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    int n = GetThreadContext(thread, &ctx) ? walk_stack(ctx, stack, kStackDepth) : 0;
    const double elapsed = ms(now() - start);
    const unsigned zones = g_active;  // Read while suspended: the main thread is not changing it.
    ResumeThread(thread);
    if (!n || *source != start) continue;
    char line[32 + kStackDepth * 10];
    int len = std::snprintf(line, sizeof(line), "%u,%.2f,%x", g_frames, elapsed, zones);
    for (int i = 0; i < n; ++i) len += std::snprintf(line + len, sizeof(line) - len, ",%x", stack[i]);
    std::lock_guard lock(g_samples_mutex);
    g_samples += line;
    g_samples += '\n';
  }
  if (thread) CloseHandle(thread);
  return 0;
}

decltype(&ReadFile) next_read;
decltype(&CreateFileA) next_create;
decltype(&MapViewOfFile) next_map;
decltype(&MapViewOfFileEx) next_map_ex;
decltype(&WaitForSingleObject) next_wait;
decltype(&Sleep) next_sleep;

struct FileReads {
  std::string path;
  uint64_t bytes = 0, calls = 0;
};
std::mutex g_reads_mutex;
std::unordered_map<HANDLE, FileReads> g_reads;

void count_file_read(HANDLE h, DWORD n) {
  std::lock_guard lock(g_reads_mutex);
  FileReads& f = g_reads[h];
  if (f.path.empty()) {
    char path[MAX_PATH] = "?";
    GetFinalPathNameByHandleA(h, path, MAX_PATH, FILE_NAME_NORMALIZED);
    const char* slash = std::strrchr(path, '\\');
    f.path = slash ? slash + 1 : path;
  }
  f.bytes += n;
  ++f.calls;
}

// "#mod,name,base,size" rows let tools/samples.py attribute addresses outside u9.exe.
void write_module_list() {
  HMODULE mods[512];
  DWORD bytes = 0;
  if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &bytes)) return;
  std::string out;
  char line[MAX_PATH + 48];
  for (DWORD i = 0; i < bytes / sizeof(HMODULE) && i < 512; ++i) {
    char path[MAX_PATH];
    MODULEINFO mi{};
    if (!GetModuleBaseNameA(GetCurrentProcess(), mods[i], path, MAX_PATH) ||
        !GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof(mi)))
      continue;
    std::snprintf(line, sizeof(line), "#mod,%s,%x,%lx\n", path, unsigned(uintptr_t(mi.lpBaseOfDll)), mi.SizeOfImage);
    out += line;
  }
  std::unique_lock lock(g_samples_mutex, std::try_to_lock);
  if (lock) g_samples += out;
}

// Also runs from DLL_PROCESS_DETACH, where a terminated reader thread may still own the mutex.
void log_file_reads() {
  std::unique_lock lock(g_reads_mutex, std::try_to_lock);
  if (!lock) return;
  std::vector<const FileReads*> v;
  for (auto& [h, f] : g_reads) v.push_back(&f);
  std::sort(v.begin(), v.end(), [](auto* a, auto* b) { return a->bytes > b->bytes; });
  std::string out;
  char line[200];
  for (size_t i = 0; i < v.size() && i < 20; ++i) {
    std::snprintf(line, sizeof(line), "\n  %8.1f MB %8llu reads  %s", v[i]->bytes / 1048576.0,
                  static_cast<unsigned long long>(v[i]->calls), v[i]->path.c_str());
    out += line;
  }
  U9R_LOG("frame trace: ReadFile totals by file (frame %u):%s", g_frames, out.c_str());
  out.clear();
  for (int c = 4; c < 18; ++c) {
    std::snprintf(line, sizeof(line), " 2^%d:%llu", c, static_cast<unsigned long long>(g_tex_class[c]));
    out += line;
  }
  U9R_LOG("frame trace: texture downloads by size class:%s", out.c_str());
}

BOOL WINAPI hk_read(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov) {
  int64_t t0 = now();
  BOOL r = next_read(h, buf, n, got, ov);
  const int64_t took = now() - t0;
  g_read_qpc += took;
  if (ms(took) > 5.0) {
    char path[MAX_PATH] = "?";
    GetFinalPathNameByHandleA(h, path, MAX_PATH, FILE_NAME_NORMALIZED);
    U9R_LOG("frame trace: slow ReadFile %.1f ms, %lu bytes, %s (frame %u, %s thread)", ms(took),
            static_cast<unsigned long>(n), path, g_frames, on_main() ? "main" : "other");
  }
  ++g_read_n;
  g_read_bytes += n;
  count_file_read(h, n);
  return r;
}

HANDLE WINAPI hk_create(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags,
                        HANDLE tmpl) {
  int64_t t0 = now();
  HANDLE r = next_create(name, access, share, sa, disp, flags, tmpl);
  g_open_qpc += now() - t0;
  ++g_open_n;
  return r;
}

LPVOID WINAPI hk_map(HANDLE h, DWORD access, DWORD hi, DWORD lo, SIZE_T n) {
  ++g_map_n;
  return next_map(h, access, hi, lo, n);
}

LPVOID WINAPI hk_map_ex(HANDLE h, DWORD access, DWORD hi, DWORD lo, SIZE_T n, LPVOID base) {
  ++g_map_n;
  return next_map_ex(h, access, hi, lo, n, base);
}

// The main thread waits with INFINITE on the game's worker threads (0x4e3870, 0x4e4020).
DWORD WINAPI hk_wait(HANDLE h, DWORD timeout) {
  if (!on_main()) return next_wait(h, timeout);
  ++g_frame.wait_n;
  Scope s(kWait);
  return next_wait(h, timeout);
}

void WINAPI hk_sleep(DWORD t) {
  if (!on_main()) return next_sleep(t);
  ++g_frame.wait_n;
  Scope s(kWait);
  next_sleep(t);
}

template <class F>
void iat(HMODULE exe, const char* func, F hook, F* next) {
  *next = reinterpret_cast<F>(patch_iat(exe, "KERNEL32.DLL", func, reinterpret_cast<void*>(hook)));
  if (!*next) U9R_LOG("frame trace: u9.exe does not import %s", func);
}

HANDLE g_sample_file = INVALID_HANDLE_VALUE;

void flush() {
  DWORD written;
  if (g_sample_file != INVALID_HANDLE_VALUE) {
    std::string samples;
    {
      std::lock_guard lock(g_samples_mutex);
      samples.swap(g_samples);
    }
    if (!samples.empty()) WriteFile(g_sample_file, samples.data(), DWORD(samples.size()), &written, nullptr);
  }
  if (g_file == INVALID_HANDLE_VALUE || g_buf.empty()) return;
  WriteFile(g_file, g_buf.data(), DWORD(g_buf.size()), &written, nullptr);
  g_buf.clear();
  g_flushed = true;
}

HANDLE create_in_game_dir(const wchar_t* name) {
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (wchar_t* slash = wcsrchr(path, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), name);
  return CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
}

void open_file() {
  g_sample_file = create_in_game_dir(L"u9r_samples.csv");
  if (g_sample_file != INVALID_HANDLE_VALUE) {
    static const char kHeader[] = "frame,frame_ms,zones,eip,callers...\n";
    DWORD written;
    WriteFile(g_sample_file, kHeader, DWORD(sizeof(kHeader) - 1), &written, nullptr);
  }
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (wchar_t* slash = wcsrchr(path, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"u9r_frames.csv");
  g_file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
  if (g_file == INVALID_HANDLE_VALUE) {
    U9R_LOG("frame trace: cannot create %ls (%lu)", path, GetLastError());
    return;
  }
  U9R_LOG("frame trace: writing %ls", path);
  g_buf =
      "frame,t_ms,interval_ms,update_ms,render_ms,tick_ms,logic_ms,sound_ms,swap_ms,pace_ms,wait_ms,wait_n,"
      "ticks,game_dt,gtc_delta,faults,read_n,read_kb,read_ms,open_n,open_ms,map_n,tris,polys,tex_n,tex_kb,"
      "tex_flush_ms,tex_create_ms,marker,flushed,objects_ms,mesh_ms,camlist_ms,meshes,mesh_tris,mesh_gtris,"
      "mesh_gpolys,mesh_fast,light_n,light_ret,light_ms,light_max_ms,light_max_verts,light_deferred,sap_n,sap_ms,sap_max_ms,sap_max_swaps,swaps,chunk_loads,chunk_ms\n";
}

DWORD page_faults() {
  PROCESS_MEMORY_COUNTERS pmc{sizeof(pmc)};
  return K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)) ? pmc.PageFaultCount : 0;
}

}  // namespace

bool enabled() { return g_enabled; }

void install() {
  if (!config().trace_frames) return;
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_ms_per_tick = 1000.0 / double(f.QuadPart);
  g_main_tid = GetCurrentThreadId();

  // Prologue bytes guard against other u9.exe builds; see docs/RE_NOTES.md (M4 frame loop).
  static const uint8_t k_update[] = {0x6a, 0xff, 0x68, 0x91, 0xad, 0x72, 0x00};
  static const uint8_t k_render[] = {0x55, 0x8b, 0xec, 0x51, 0x89, 0x4d, 0xfc};
  static const uint8_t k_tick[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x08};
  static const uint8_t k_logic[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x3c};
  static const uint8_t k_sound[] = {0x8b, 0x0d, 0x48, 0xa2, 0xae, 0x00};
  hook::install(0x497780, k_update, &hk_update, &orig_update, "frame update (0x497780)");
  hook::install(0x4a09f0, k_render, &hk_render, &orig_render, "frame render (0x4a09f0)");
  if (!game_timing::active()) hook::install(0x49cef0, k_tick, &hk_tick, &orig_tick, "GameTick (0x49cef0)");
  hook::install(0x49f610, k_logic, &hk_logic, &orig_logic, "game logic (0x49f610)");
  hook::install(0x585540, k_sound, &hk_sound, &orig_sound, "0x585540");
  // Render breakdown, see docs/RE_NOTES.md (Mesh pipeline).
  static const uint8_t k_objects[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x58, 0x53};
  static const uint8_t k_camlist[] = {0x53, 0x8b, 0xd9, 0x56, 0x8b, 0xb3, 0x34, 0x01};
  hook::install(0x55fb40, k_objects, &hk_objects, &orig_objects, "Camera::DrawObjects (0x55fb40)");
  hook::install(0x55fae0, k_camlist, &hk_camlist, &orig_camlist, "camera list draw (0x55fae0)");
  static const uint8_t k_light[] = {0x53, 0x8b, 0x5c, 0x24, 0x08, 0x56, 0x57};
  hook::install(0x4d8d10, k_light, &hk_light, &orig_light, "vertex lighting (0x4d8d10)");
  static const uint8_t k_sap_move[] = {0x51, 0x8b, 0x51, 0x4c, 0x53};
  static const uint8_t k_sap_swap[] = {0x6a, 0xff, 0x68, 0x6b, 0x14, 0x73, 0x00};
  static const uint8_t k_chunk[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x3c};
  hook::install(0x4ca680, k_chunk, &hk_chunk, &orig_chunk, "cell activation (0x4ca680)");
  static const uint8_t k_vcall[] = {0xff, 0x92, 0x80, 0x01, 0x00, 0x00};  // call [edx+0x180]
  uint8_t thunk_call[6] = {0xe8, 0, 0, 0, 0, 0x90};
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&requester_thunk) - (0x57cf11 + 5));
  std::memcpy(thunk_call + 1, &rel, 4);
  hook::patch(0x57cf11, k_vcall, thunk_call, "simulation resolve call (0x57cf11)");
  hook::install(0x565800, k_sap_move, &hk_sap_move, &orig_sap_move, "collision endpoint sort (0x565800)");
  hook::install(0x564340, k_sap_swap, &hk_sap_swap, &orig_sap_swap, "collision endpoint swap (0x564340)");

  HMODULE exe = GetModuleHandleW(nullptr);
  iat(exe, "ReadFile", &hk_read, &next_read);
  iat(exe, "CreateFileA", &hk_create, &next_create);
  iat(exe, "MapViewOfFile", &hk_map, &next_map);
  iat(exe, "MapViewOfFileEx", &hk_map_ex, &next_map_ex);
  iat(exe, "WaitForSingleObject", &hk_wait, &next_wait);
  iat(exe, "Sleep", &hk_sleep, &next_sleep);
  g_enabled = true;
  g_sampler_run = true;
  if (HANDLE t = CreateThread(nullptr, 0, sampler, nullptr, 0, nullptr)) {
    SetThreadPriority(t, THREAD_PRIORITY_ABOVE_NORMAL);
    CloseHandle(t);
  }
}

int64_t g_mesh_t0 = 0;

void mesh_begin(int geometry_tris) {
  ++g_frame.meshes;
  g_frame.mesh_tris += geometry_tris;
  g_active |= 1u << kMesh;
  g_mesh_t0 = now();
}

void mesh_end() {
  g_frame.zone[kMesh] += now() - g_mesh_t0;
  g_active &= ~(1u << kMesh);
}

void count_fast_tri() { ++g_frame.mesh_fast; }
int swap_count() { return g_frame.swaps; }
void add_bubble(int swaps, bool no_contacts) {
  ++g_bubble_calls;
  g_bubble_swaps += swaps;
  if (swaps >= 1000) {
    ++g_long_calls;
    g_long_swaps += swaps;
    if (no_contacts) ++g_long_empty;
  }
}
void count_light_deferred() { ++g_frame.light_deferred; }

void count_tri() {
  ++g_frame.tris;
  if (g_active & (1u << kMesh)) ++g_frame.mesh_gtris;
}
void count_poly() {
  ++g_frame.polys;
  if (g_active & (1u << kMesh)) ++g_frame.mesh_gpolys;
}

void count_tex_download(uint32_t bytes) {
  ++g_frame.tex_n;
  g_frame.tex_bytes += bytes;
  int c = 4;
  while (c < 17 && (1u << c) < bytes) ++c;
  ++g_tex_class[c];
}

void add_tex_time(int64_t flush_qpc, int64_t create_qpc) {
  g_frame.tex_flush += flush_qpc;
  g_frame.tex_create += create_qpc;
}

void add_pace(int64_t ticks) { g_frame.zone[kPace] += ticks; }

void swap_begin() {
  if (!g_enabled) return;
  g_main_tid = GetCurrentThreadId();
  if (!g_nesting_logged) {
    g_nesting_logged = true;
    std::string zones;
    for (int z = 0; z < kZones; ++z) {
      if (g_active & (1u << z)) zones += std::string(" ") + kZoneNames[z];
    }
    U9R_LOG("frame trace: grBufferSwap runs inside:%s", zones.empty() ? " (none)" : zones.c_str());
  }
  g_swap_start = now();
}

void swap_end() {
  if (!g_enabled) return;
  const int64_t t = now();
  g_frame.zone[kSwap] += t - g_swap_start;
  if (!g_last_end) {
    open_file();
    g_start = g_last_end = t;
    g_last_faults = page_faults();
    g_last_gtc = GetTickCount();
    g_frame = Frame{};
    return;
  }
  const DWORD faults = page_faults(), gtc = GetTickCount();
  const Frame& f = g_frame;
  char line[640];
  std::snprintf(line, sizeof(line),
                "%u,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%d,%d,%lu,%lu,%d,%lld,%.3f,%d,%.3f,%d,%d,%d,"
                "%d,%u,%.3f,%.3f,%d,%d,%.3f,%.3f,%.3f,%d,%d,%d,%d,%d,%d,%d,%.3f,%.3f,%d,%d,%d,%.3f,%.3f,%d,%d,%d,%.3f\n",
                g_frames, ms(t - g_start), ms(t - g_last_end), ms(f.zone[kUpdate]), ms(f.zone[kRender]),
                ms(f.zone[kTick]), ms(f.zone[kLogic]), ms(f.zone[kSound]), ms(f.zone[kSwap]),
                ms(f.zone[kPace]), ms(f.zone[kWait]), f.wait_n, f.tick_calls, f.last_dt,
                static_cast<unsigned long>(gtc - g_last_gtc), static_cast<unsigned long>(faults - g_last_faults),
                g_read_n.exchange(0), static_cast<long long>(g_read_bytes.exchange(0) / 1024),
                ms(g_read_qpc.exchange(0)), g_open_n.exchange(0), ms(g_open_qpc.exchange(0)), g_map_n.exchange(0),
                f.tris, f.polys, f.tex_n, f.tex_bytes / 1024, ms(f.tex_flush), ms(f.tex_create), bench::active() ? bench::phase() : (GetAsyncKeyState(VK_F8) & 0x8000) ? 1 : 0,
                g_flushed ? 1 : 0, ms(f.zone[kObjects]), ms(f.zone[kMesh]), ms(f.zone[kCamList]), f.meshes,
                f.mesh_tris, f.mesh_gtris, f.mesh_gpolys, f.mesh_fast, f.light_n, f.light_ret, ms(f.light_qpc),
                ms(f.light_max_qpc), f.light_max_verts, f.light_deferred, f.sap_n, ms(f.sap_qpc),
                ms(f.sap_max_qpc), f.sap_max_swaps, f.swaps, f.chunk_loads, ms(f.chunk_qpc));
  g_buf += line;
  g_flushed = false;
  ++g_frames;
  g_last_end = t;
  g_last_faults = faults;
  g_last_gtc = gtc;
  const int meshes = f.meshes;
  g_frame = Frame{};
  if (g_frames % 512 == 0) flush();
  if (g_frames % 1800 == 0) log_file_reads(), write_module_list(), log_chunks();
  bench::on_frame(meshes);
}

void shutdown() {
  log_chunks();
  g_sampler_run = false;
  log_file_reads();
  flush();
}

}  // namespace u9r::frame_trace
