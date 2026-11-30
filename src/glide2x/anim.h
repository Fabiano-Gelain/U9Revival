#pragma once

#include <cstdint>

namespace u9r::anim {

// [Graphics] AnimationRateFix / [Debug] TraceAnim: hooks the texture-frame animation step (0x576830).
void install();
// TraceAnim: path an animated group took (0 resident, 1 mesh not resident, 2 + triangle-path reason).
void note_path(const uint8_t* geo, const uint8_t* group, int path);

}  // namespace u9r::anim
