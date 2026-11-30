#pragma once
#include <cstdint>
#include <vector>

namespace u9r::launcher {

// Launcher art as RGBA pixels (the background drawn from code, the title a pre-rendered resource)
// (R in the low byte) for a D3D11 texture shown 1:1.

// Whole-window background in a 1999 pixel-art style: purple dithered sky with broken columns in the
// header, leather sidebar and footer, dithered body, gold rules and frame. Drawn at 1/pixel of the
// window size and enlarged without filtering. Sizes in device pixels.
std::vector<uint32_t> make_background(int w, int h, int header, int sidebar, int footer, int pixel);

// The "U9 Revival" chrome title: title.png (resource 2, rendered by tools/make_icon.py with the
// Avatar font, which itself does not ship) scaled with WIC to em = the font size in device pixels.
// Empty when the resource cannot be decoded.
std::vector<uint32_t> make_title(int em, int& out_w, int& out_h);

}  // namespace u9r::launcher
