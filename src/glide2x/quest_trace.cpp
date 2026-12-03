#include "glide2x/quest_trace.h"

#include <windows.h>
#include <intrin.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

// Trigger scripts fastcall(int* ev): ev[0] = object that speaks (bark 0x41bbb0), ev[1] = object whose
// distance to the Avatar is tested (< 400, [0x756df0]), ev[4] = event flags (0x65a6e0 skips & 0x4c0).
// Each needs global flag 0x148 set and 0x100 clear, then ORs its bit into variable 0x3d of party
// record 6 (0x4f1de0(6) -> 0x4c5640 get / 0x4c56f0 set); with bits 1|2|4 it creates SpiritReturn
// (ctor 0x65ec00), whose step 0x65ed00 opens the text entry (state 0 -> 1), compares the input
// (+0xec) with "om" (state 1 -> 2, or ends and clears 0x3d) and cleans up (state 2).
namespace u9r::quest_trace {
namespace {

using TriggerFn = void(__fastcall*)(int* ev);
using StepFn = void(__fastcall*)(int* proc);
using BarkFn = void*(__fastcall*)(void* self, void*, void* obj, const char* prefix, const char* text, int a, int b,
                                  int c);

TriggerFn g_orig[3];
StepFn g_orig_step;
BarkFn g_orig_bark;
using LightOnFn = void(__stdcall*)(int id);
LightOnFn g_orig_light_on;
const char* const kNames[3] = {"0x65aa10 (bit 1)", "0x65a490 (bit 2)", "0x65a6e0 (bit 4)"};

uint8_t* entry_object(int id) {
  auto* table = *reinterpret_cast<uint8_t**>(0x8515d0);
  return table && id > 0 ? *reinterpret_cast<uint8_t**>(table + id * 0xc + 8) : nullptr;
}

int entry_type(int id) {
  auto* table = *reinterpret_cast<uint8_t**>(0x8515d0);
  return table && id > 0 ? *reinterpret_cast<int*>(table + id * 0xc + 4) : -1;
}

// 0x4be730 thiscall(object, out) returns {int x, int y, int16 z} (as 0x648870 reads it).
// Everything under __try: the object table read faults on a bad id.
bool position(int id, int* p) {
  __try {
    uint8_t* obj = entry_object(id);
    if (!obj) return false;
    uint8_t out[32] = {};
    using PosFn = const uint8_t*(__fastcall*)(void*, void*, void*);
    const uint8_t* r = reinterpret_cast<PosFn>(0x4be730)(obj, nullptr, out);
    p[0] = *reinterpret_cast<const int*>(r);
    p[1] = *reinterpret_cast<const int*>(r + 4);
    p[2] = *reinterpret_cast<const int16_t*>(r + 8);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

// Avatar = actor 0; actor records [0x98f31c] + type x 0x13c, position {int x, int y, int16 z} at +0x5c.
// (0x4f1de0 returns an actor's object pointer, not an entry id.)
bool avatar_position(int* p) {
  __try {
    const auto* a = *reinterpret_cast<const uint8_t* const*>(0x98f31c);
    if (!a) return false;
    p[0] = *reinterpret_cast<const int*>(a + 0x5c);
    p[1] = *reinterpret_cast<const int*>(a + 0x60);
    p[2] = *reinterpret_cast<const int16_t*>(a + 0x64);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

int quest_var() {
  __try {
    int id = reinterpret_cast<int(__fastcall*)(int)>(0x4f1de0)(6);
    using GetFn = uint32_t(__fastcall*)(int*, void*, int);
    return int(reinterpret_cast<GetFn>(0x4c5640)(&id, nullptr, 0x3d));
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -1;
  }
}

int flag(int i) {
  const auto* table = *reinterpret_cast<const uint8_t* const*>(0x1333e64);
  return table ? table[i] : -1;
}

char g_last[3][256];

template <int I>
void __fastcall trigger(int* ev) {
  const int before = quest_var();
  int avatar[3] = {}, target[3] = {}, speaker[3] = {};
  const bool pa = avatar_position(avatar), pt = position(ev[1], target), ps = position(ev[0], speaker);
  g_orig[I](ev);
  const int after = quest_var();
  const double dist = pa && pt ? std::sqrt(double(avatar[0] - target[0]) * (avatar[0] - target[0]) +
                                           double(avatar[1] - target[1]) * (avatar[1] - target[1]) +
                                           double(avatar[2] - target[2]) * (avatar[2] - target[2]))
                               : -1.0;
  // Logged when anything but the exact distance changes (distance in 100-unit steps).
  char line[256];
  std::snprintf(line, sizeof(line),
                "speaker %d type %d at %d,%d,%d; target %d type %d at %d,%d,%d; event flags %x; flag148 %d flag100 %d; "
                "var 0x3d %x -> %x; dist/100 %d",
                ev[0], entry_type(ev[0]), ps ? speaker[0] : 0, ps ? speaker[1] : 0, ps ? speaker[2] : 0, ev[1],
                entry_type(ev[1]), pt ? target[0] : 0, pt ? target[1] : 0, pt ? target[2] : 0, unsigned(ev[4]),
                flag(0x148), flag(0x100), unsigned(before), unsigned(after), int(dist / 100.0));
  if (std::strcmp(line, g_last[I]) == 0) return;
  std::memcpy(g_last[I], line, sizeof(line));
  U9R_LOG("quest trace: trigger %s: %s (dist %.0f, avatar at %d,%d,%d)", kNames[I], line, dist, avatar[0],
          avatar[1], avatar[2]);
}

void* __fastcall bark(void* self, void* edx, void* obj, const char* prefix, const char* text, int a, int b, int c) {
  __try {
    U9R_LOG("quest trace: text gump 0x41bbb0 this %p object %p (from %p): \"%.120s\" args %d %d %d", self, obj,
            _ReturnAddress(), text ? text : "(null)", a, b, c);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
  return g_orig_bark(self, edx, obj, prefix, text, a, b, c);
}

void __fastcall step(int* proc) {
  const int state = proc[0x38];
  g_orig_step(proc);
  const int now = proc[0x38];
  if (now == state) return;
  char typed[0x81] = {};
  __try {
    std::memcpy(typed, proc + 0x3b, 0x80);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
  int avatar[3] = {};
  avatar_position(avatar);
  U9R_LOG("quest trace: SpiritReturn %p state %d -> %d, typed \"%.64s\", var 0x3d %x, flag148 %d flag100 %d, avatar at "
          "%d,%d,%d",
          proc, state, now, typed, unsigned(quest_var()), flag(0x148), flag(0x100), avatar[0], avatar[1], avatar[2]);
}

// 0x6254e0 switches a light object on (0x6247d0 mode 0/2); with a binding pentagram (0x14c6) within 70
// units it creates BindRitual. Logged for candles (0xb60) with the u9.exe return addresses found on the
// stack (raw scan: the game omits frame pointers), to see which event lights them.
void __stdcall light_on(int id) {
  const int type = [&] {
    __try {
      uint8_t* obj = entry_object(id);
      return obj ? int(*reinterpret_cast<uint16_t*>(obj + 10)) : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
      return -1;
    }
  }();
  if (type == 0xb60) {
    char chain[160] = {};
    int n = 0, len = 0;
    const auto* sp = reinterpret_cast<const uint32_t*>(_AddressOfReturnAddress());
    __try {
      for (int i = 0; i < 160 && n < 8; ++i)
        if (sp[i] >= 0x401000 && sp[i] < 0x740000) {
          len += std::snprintf(chain + len, sizeof(chain) - len, " %06x", sp[i]);
          ++n;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    int avatar[3] = {}, at[3] = {};
    avatar_position(avatar);
    position(id, at);
    U9R_LOG("quest trace: light on 0x6254e0 candle %d at %d,%d,%d, avatar at %d,%d,%d; stack%s", id, at[0], at[1],
            at[2], avatar[0], avatar[1], avatar[2], chain);
  }
  g_orig_light_on(id);
}

}  // namespace

void install() {
  if (!config().trace_quest) return;
  static const uint8_t k_aa10[] = {0x6a, 0xff, 0x68, 0xc6, 0x82, 0x73, 0x00, 0x64};
  static const uint8_t k_a490[] = {0x6a, 0xff, 0x68, 0x4e, 0x82, 0x73, 0x00, 0x64};
  static const uint8_t k_a6e0[] = {0x6a, 0xff, 0x68, 0x8e, 0x82, 0x73, 0x00, 0x64};
  static const uint8_t k_step[] = {0x6a, 0xff, 0x68, 0xf7, 0x88, 0x73, 0x00, 0x64};
  static const uint8_t k_bark[] = {0x6a, 0xff, 0x68, 0x93, 0x8a, 0x72, 0x00, 0x64};
  hook::install(0x65aa10, k_aa10, &trigger<0>, &g_orig[0], "mantra trigger 0x65aa10 (TraceQuest)");
  hook::install(0x65a490, k_a490, &trigger<1>, &g_orig[1], "mantra trigger 0x65a490 (TraceQuest)");
  hook::install(0x65a6e0, k_a6e0, &trigger<2>, &g_orig[2], "mantra trigger 0x65a6e0 (TraceQuest)");
  hook::install(0x65ed00, k_step, &step, &g_orig_step, "SpiritReturn step 0x65ed00 (TraceQuest)");
  static const uint8_t k_light[] = {0x6a, 0xff, 0x68, 0x9d, 0x51, 0x73, 0x00, 0x64};
  hook::install(0x6254e0, k_light, &light_on, &g_orig_light_on, "light on 0x6254e0 (TraceQuest)");
  hook::install(0x41bbb0, k_bark, &bark, &g_orig_bark, "text gump ctor 0x41bbb0 (TraceQuest)");
}

}  // namespace u9r::quest_trace
