#include "glide2x/follow_trace.h"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

// Per-frame state of the follow camera controller (M8 camera shake). 0x434390 fastcall(controller built
// by 0x433910, camera at +0x10) runs once per frame. In follow mode
// (camera +0xf0 == 2) it copies the Avatar position into +0x20..+0x28 (0x435021), then sets the
// target height from a flag of the Avatar's object entry (0x435047: entry +0x14 bit 1, or 0x4bf680
// when [0x8515c0] != 0): flag set → z + h (or z + h/2 when +0x7c), clear → z − 120, with
// h = [[ebp−0x28]+0x50]+0xc8. Then a collision ray (0x5688e0) sets the boom length (+0x54, rate-limited
// growth, +0xf4 = result) and +0xf8/+0xfc blend to a close camera when the boom is under 25 units.
namespace u9r::follow_trace {
namespace {

using Update = void(__fastcall*)(void*);
Update orig_update = nullptr;
// Spring shake setter on the controller: 0x434250 thiscall(float, int) ret 8 → damped spring offset at
// +0x80 (the random one, 0x4342f0, is hooked by camera_shake and reported through note_shake).
using ShakeSpring = void(__fastcall*)(void*, void*, float, int);
// 0x4300a0 thiscall(creature, a, b) ret 8 (vtable 0x7430e0 slot +0x128, called from 0x57deb7 with
// that function's ecx/edx): shake with magnitude 10 − dist/300 from the Avatar, then plays the sound in
// byte +0x684.
using CreatureShake = void(__fastcall*)(void*, void*, uint32_t, uint32_t);
ShakeSpring orig_shake_spring = nullptr;
CreatureShake orig_creature_shake = nullptr;
const uint8_t* g_shaker = nullptr;
uintptr_t g_shaker_ret = 0;

HANDLE g_file = INVALID_HANDLE_VALUE;
std::string g_buf;
LARGE_INTEGER g_freq, g_t0;
uint32_t g_frame = 0;

// Written by flag_stub on the follow-mode path; g_flag = -1 when the stub did not run this call.
extern "C" {
int32_t u9r_follow_flag = -1;
float u9r_follow_height = 0.0f;
float u9r_follow_zbase = 0.0f;
uintptr_t u9r_follow_ret_set = 0x43505b;
uintptr_t u9r_follow_ret_clear = 0x435087;
}

// Replaces 0x435054 `test eax,eax; je 0x435087; mov eax,[esi+0x7c]` (7 bytes); ecx is dead here
// (reloaded at 0x435062 / 0x435099 on every path).
__declspec(naked) void flag_stub() {
  __asm {
    mov u9r_follow_flag, eax
    mov ecx, [esi + 0x28]
    mov u9r_follow_zbase, ecx
    mov ecx, [ebp - 0x28]
    test ecx, ecx
    jz no_height
    mov ecx, [ecx + 0x50]
    test ecx, ecx
    jz no_height
    mov ecx, [ecx + 0xc8]
    mov u9r_follow_height, ecx
  no_height:
    test eax, eax
    jz flag_clear
    mov eax, [esi + 0x7c]
    jmp dword ptr [u9r_follow_ret_set]
  flag_clear:
    jmp dword ptr [u9r_follow_ret_clear]
  }
}

template <class T>
T at(const uint8_t* p, uint32_t off) {
  T v;
  std::memcpy(&v, p + off, sizeof v);
  return v;
}

void flush() {
  if (g_file == INVALID_HANDLE_VALUE || g_buf.empty()) return;
  DWORD written;
  WriteFile(g_file, g_buf.data(), DWORD(g_buf.size()), &written, nullptr);
  g_buf.clear();
}

void __fastcall hk_shake_spring(void* self, void* edx, float amount, int magnitude) {
  U9R_LOG("follow trace: frame %u shake spring %.2f mag %d from 0x%08x", g_frame, amount, magnitude,
          unsigned(reinterpret_cast<uintptr_t>(_ReturnAddress())));
  orig_shake_spring(self, edx, amount, magnitude);
}

void __fastcall hk_creature_shake(void* creature, void* edx, uint32_t a, uint32_t b) {
  g_shaker = static_cast<const uint8_t*>(creature);
  g_shaker_ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
  U9R_LOG("follow trace: frame %u creature +0x128 %p args 0x%08x 0x%08x from 0x%08x", g_frame, creature,
          unsigned(a), unsigned(b), unsigned(g_shaker_ret));
  orig_creature_shake(creature, edx, a, b);
  g_shaker = nullptr;
}

void __fastcall hk_update(void* self) {
  u9r_follow_flag = -1;
  orig_update(self);
  const auto* c = static_cast<const uint8_t*>(self);
  const auto* cam = c ? at<const uint8_t*>(c, 0x10) : nullptr;
  if (!cam) return;
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  const double ms = double(t.QuadPart - g_t0.QuadPart) * 1000.0 / double(g_freq.QuadPart);
  const int mark = (GetAsyncKeyState(VK_SCROLL) & 0x8000) ? 1 : 0;
  char row[1024];
  snprintf(row, sizeof row,
           "%u,%.2f,%d,%d,%d,%d,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%.3f,%.3f,%.3f,%.3f,%.4f,%d,%d,%.4f,%.4f,"
           "%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%.3f,%.3f,%.4f,%.4f,%.3f,%.3f,%.3f,%d,%.3f,%.3f,%.3f,%.3f,%d\n",
           g_frame++, ms, *reinterpret_cast<const int32_t*>(0x83d39c), at<int32_t>(cam, 0xf0), mark,
           u9r_follow_flag, u9r_follow_height, u9r_follow_zbase, at<float>(c, 0x20), at<float>(c, 0x24),
           at<float>(c, 0x28), at<int32_t>(c, 0x7c), at<float>(c, 0x54), at<float>(c, 0x58), at<float>(c, 0x5c),
           at<float>(c, 0xf4), at<float>(c, 0xf8), at<int32_t>(c, 0xfc), at<int32_t>(c, 0xd8), at<float>(c, 0x44),
           at<float>(c, 0x4c), at<float>(cam, 0xc4), at<float>(cam, 0xc8), at<float>(cam, 0xcc), at<float>(cam, 0xe0),
           at<float>(cam, 0xe4), at<float>(cam, 0xe8), at<int32_t>(cam, 0xec), at<float>(cam, 0xec),
           at<float>(cam, 0x168), at<float>(cam, 0x140), at<float>(cam, 0x144), at<float>(c, 0x80),
           at<float>(c, 0x84), at<float>(c, 0x88), at<int32_t>(c, 0x98), at<float>(c, 0xc0), at<float>(c, 0xc8),
           at<float>(c, 0xd0), at<float>(c, 0xa4), at<int32_t>(c, 0xd4));
  g_buf += row;
  if (g_buf.size() > (1u << 16)) flush();
}

}  // namespace

bool enabled() { return g_file != INVALID_HANDLE_VALUE; }

void note_shake(float rise, float fall, int magnitude, uintptr_t ret, bool skipped) {
  const char* what = skipped ? "skipped" : "started";
  if (g_shaker && ret == 0x4301d2)
    U9R_LOG("follow trace: frame %u random shake %s: rise %.2f fall %.2f mag %d from 0x%08x; creature %p vtable "
            "0x%08x sound %u, its caller 0x%08x",
            g_frame, what, rise, fall, magnitude, unsigned(ret), g_shaker, at<uint32_t>(g_shaker, 0),
            unsigned(g_shaker[0x684]), unsigned(g_shaker_ret));
  else
    U9R_LOG("follow trace: frame %u random shake %s: rise %.2f fall %.2f mag %d from 0x%08x", g_frame, what, rise,
            fall, magnitude, unsigned(ret));
}

void install() {
  if (!config().trace_follow) return;
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (wchar_t* slash = wcsrchr(path, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"u9r_follow.csv");
  g_file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
  if (g_file == INVALID_HANDLE_VALUE) {
    U9R_LOG("follow trace: cannot create %ls (%lu)", path, GetLastError());
    return;
  }
  g_buf =
      "frame,ms,dt,mode,mark,flag,height,zbase,tx,ty,tz,c7c,boom,boom_max,boom_vel,boom_want,blend,close,cd8,yaw,"
      "pitch,cx,cy,cz,ex,ey,ez,ec_i,ec_f,c168,c140,c144,spring_x,spring_y,spring_z,spring_mag,rand_z,rand_rise,"
      "rand_fall,spring_t,rand_mag\n";
  QueryPerformanceFrequency(&g_freq);
  QueryPerformanceCounter(&g_t0);
  static const uint8_t k_update[] = {0x55, 0x8b, 0xec, 0x6a, 0xff, 0x68, 0x6b, 0x9d, 0x72, 0x00};
  hook::install(0x434390, k_update, &hk_update, &orig_update, "follow camera update (0x434390, follow trace)");
  static const uint8_t k_flag[] = {0x85, 0xc0, 0x74, 0x2f, 0x8b, 0x46, 0x7c};
  uint8_t jmp[7] = {0xe9, 0, 0, 0, 0, 0x90, 0x90};
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&flag_stub) - (0x435054 + 5));
  std::memcpy(jmp + 1, &rel, 4);
  hook::patch(0x435054, k_flag, jmp, "follow target height flag (0x435054, follow trace)");
  static const uint8_t k_spring[] = {0xd9, 0x44, 0x24, 0x04, 0xd8, 0x0d, 0x00, 0x37, 0x74, 0x00};
  hook::install(0x434250, k_spring, &hk_shake_spring, &orig_shake_spring, "spring camera shake (0x434250, follow trace)");
  static const uint8_t k_creature[] = {0x6a, 0xff, 0x68, 0xf0, 0x9a, 0x72, 0x00};
  hook::install(0x4300a0, k_creature, &hk_creature_shake, &orig_creature_shake, "creature shake (0x4300a0, follow trace)");
  U9R_LOG("follow trace: writing %ls (Scroll Lock held = mark column)", path);
}

void shutdown() {
  flush();
}

}  // namespace u9r::follow_trace
