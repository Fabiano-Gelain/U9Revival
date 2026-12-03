#include "glide2x/bind_ritual.h"

#include <windows.h>

#include <cmath>
#include <cstdint>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

namespace u9r::bind_ritual {
namespace {

// Safety net only (area activations are caught by their own check): the player lit candles by hand from up
// to 274 units of the pentagram's centre (log 2026-12-03); the off-screen prompts were 1800+ away, from the
// courtyard 1630 below the castle's tower-top pentagram, so the distance is 3D.
constexpr double kMaxDistance = 350.0;

using ActivateFn = void(__fastcall*)(int* ev);
using CtorFn = int*(__fastcall*)(int* self, void* edx, int pentagram);
using StepFn = void(__fastcall*)(int* proc);
ActivateFn g_orig_activate;
CtorFn g_orig_ctor;
StepFn g_orig_step;

int g_activating = 0;  // Game thread only.
// Rituals created while a light was being activated; ended at their first step (state 0).
int* g_from_activation[8];
uint32_t g_logged = 0;

// Event 5 of light objects (class 0x240, event table 0x7a2488: 0x624a80) runs when the object is activated
// with its area: it re-applies the saved state, and a lit candle goes through the same switch-on 0x6254e0
// as lighting it by hand, which starts BindRitual next to a ready pentagram. Rituals born there are not
// the player's doing.
void __fastcall activate(int* ev) {
  ++g_activating;
  g_orig_activate(ev);
  --g_activating;
}

void mark(int* proc, bool on) {
  for (auto& p : g_from_activation)
    if (p == proc) p = nullptr;
  if (!on) return;
  for (auto& p : g_from_activation)
    if (!p) {
      p = proc;
      return;
    }
  g_from_activation[0] = proc;
}

bool take(int* proc) {
  for (auto& p : g_from_activation)
    if (p == proc) {
      p = nullptr;
      return true;
    }
  return false;
}

// BindRitual ctor 0x65de90 (thiscall(this, pentagram id) ret 4) runs its scan 0x65dfc0, which may already end
// the process; the mark is cleared whenever the same address is constructed again outside an activation.
int* __fastcall ctor(int* self, void* edx, int pentagram) {
  int* r = g_orig_ctor(self, edx, pentagram);
  mark(self, g_activating > 0);
  return r;
}

// p = {x, y, z}: 0x4be730 returns {int x, int y, int16 z}.
bool position(int id, double* p) {
  __try {
    auto* table = *reinterpret_cast<uint8_t**>(0x8515d0);
    uint8_t* obj = table && id > 0 ? *reinterpret_cast<uint8_t**>(table + id * 0xc + 8) : nullptr;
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

// The Avatar is actor 0: actor records [0x98f31c] + type x 0x13c hold the position at +0x5c (int x, y, int16 z),
// where 0x4be730 reads it for objects of type < 0x200.
bool avatar_position(double* p) {
  __try {
    const auto* actors = *reinterpret_cast<const uint8_t* const*>(0x98f31c);
    if (!actors) return false;
    p[0] = *reinterpret_cast<const int*>(actors + 0x5c);
    p[1] = *reinterpret_cast<const int*>(actors + 0x60);
    p[2] = *reinterpret_cast<const int16_t*>(actors + 0x64);
    return p[0] != 0 || p[1] != 0;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

void end(int* proc) {
  using EndFn = void(__fastcall*)(int*);
  reinterpret_cast<EndFn>((*reinterpret_cast<void***>(proc))[0x2c / 4])(proc);
}

// BindRitual step (vtable 0x756fd0 +4): state proc[0x4c] 0 opens the text field (0x41ca30, anchored to the
// pentagram proc[0x36]) and goes to 1; vtable +0x2c ends the process, as the scan 0x65dfc0 does on failure.
void __fastcall step(int* proc) {
  if (proc[0x4c] == 0) {
    double avatar[3] = {}, pentagram[3] = {};
    const bool known = avatar_position(avatar) && position(proc[0x36], pentagram);
    const double dist = known ? std::sqrt((avatar[0] - pentagram[0]) * (avatar[0] - pentagram[0]) +
                                          (avatar[1] - pentagram[1]) * (avatar[1] - pentagram[1]) +
                                          (avatar[2] - pentagram[2]) * (avatar[2] - pentagram[2]))
                              : -1.0;
    const bool activation = take(proc);
    // Away from the pentagram the field is off screen and would hold the keyboard focus unseen.
    const bool away = known && dist > kMaxDistance;
    if (activation || away) {
      if (g_logged++ < 32)
        U9R_LOG("bind ritual: pentagram %d at %.0f,%.0f,%.0f, Avatar %.0f away: %s, incantation prompt not opened "
                "(spell %d, candles %d)",
                proc[0x36], pentagram[0], pentagram[1], pentagram[2], dist,
                activation ? "started by the area activation of a lit candle" : "Avatar too far", proc[0x49],
                proc[0x3c]);
      end(proc);
      return;
    }
    U9R_LOG("bind ritual: incantation prompt at pentagram %d, Avatar %.0f away (spell %d)", proc[0x36], dist,
            proc[0x49]);
  }
  g_orig_step(proc);
}

}  // namespace

void install() {
  if (!config().bind_ritual_range_fix) return;
  static const uint8_t k_activate[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff};
  static const uint8_t k_ctor[] = {0x6a, 0xff, 0x68, 0xba, 0x87, 0x73, 0x00, 0x64};
  static const uint8_t k_step[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff};
  if (!hook::install(0x624a80, k_activate, &activate, &g_orig_activate, "light activation 0x624a80 (BindRitualFix)") ||
      !hook::install(0x65de90, k_ctor, &ctor, &g_orig_ctor, "BindRitual ctor 0x65de90 (BindRitualFix)"))
    U9R_LOG("bind ritual: activation check unavailable, distance check only");
  hook::install(0x65e4e0, k_step, &step, &g_orig_step, "BindRitual step 0x65e4e0 (BindRitualFix)");
}

}  // namespace u9r::bind_ritual
