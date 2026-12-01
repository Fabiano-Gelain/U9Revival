#pragma once

#include <cstdint>

// [Debug] TraceActorHeight = minimum rise in world units (0 = off): logs NPCs that end up higher
// than they were in one step (shopkeepers standing on counters). Every placement goes through
// 0x4c3c50 (50 callers: movement, activities, usecode, the stuck-actor fallback via 0x4c3c10), so
// the hook there names the code that raised the NPC; a per-frame poll of every actor reports rises
// that did not come through it.
namespace u9r::actor_height {

void install();  // From DllMain.
void frame();    // Once per presented frame on the game thread.
// npc_placement.cpp, after each 0x57cd10 call: logs placements ending >= 40 above the requested z
// (`want`; the engine may change pos).
void note_landing(const uint8_t* movement, const float* pos, float want, float step_up, int ok, uintptr_t ret);

}  // namespace u9r::actor_height
