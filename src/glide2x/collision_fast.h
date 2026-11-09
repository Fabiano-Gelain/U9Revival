#pragma once

// Shortens u9.exe's collision endpoint walks (0x564540) when an object re-enters the sweep-and-prune
// lists far from its place, without changing which contacts are created ([Performance] CollisionShortcut).
namespace u9r::collision_fast {

void install();  // From DllMain.

}  // namespace u9r::collision_fast
