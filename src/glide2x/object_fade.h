#pragma once

// [World] FadeInMs: dithered fade-in for objects that start being drawn inside the screen.
namespace u9r::object_fade {

void install();  // From DllMain; no-op when FadeInMs = 0.

}  // namespace u9r::object_fade
