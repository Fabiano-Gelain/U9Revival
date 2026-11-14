#pragma once

// [World] FadeInMs: dithered fade-in for objects that start being drawn inside the screen.
namespace u9r::object_fade {

void install();  // From DllMain; with FadeInMs = 0 only the current-object tracking runs.
// Object whose meshes are being drawn (set before its lighting call 0x55feae, cleared after
// DrawObjects); null outside the object loop.
const void* current_object();

}  // namespace u9r::object_fade
