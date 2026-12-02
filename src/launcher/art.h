#pragma once
#include <cstdint>
#include <vector>

namespace u9r::launcher {

// Launcher art as RGBA pixels (the background drawn from code, the title a pre-rendered resource)
// (R in the low byte) for a D3D11 texture shown 1:1.

// Whole-window leather (the old launcher's texture), one random tone per pixel x pixel block. Sizes in
// device pixels.
std::vector<uint32_t> make_background(int w, int h, int pixel);

// The "U9 Revival" title (flat gold): title.png (resource 2, rendered by tools/make_icon.py with the
// Avatar font, which itself does not ship) scaled with WIC to em = the font size in device pixels.
// Empty when the resource cannot be decoded.
std::vector<uint32_t> make_title(int em, int& out_w, int& out_h);

}  // namespace u9r::launcher
