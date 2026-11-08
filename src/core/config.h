#pragma once

#include <string>

namespace u9r {

struct Config {
  // false = forward everything to real_glide (nGlide), used for parity checks.
  bool use_d3d11 = true;
  std::wstring real_glide = L"glide2x_nglide.dll";

  bool borderless = true;  // Borderless window covering the monitor; false keeps the game's window size.
  // false: sync interval 0 + tearing, cadence from the emulated Voodoo refresh (stock nGlide, best on
  // VRR displays); true: sync interval 1.
  bool vsync = false;

  bool virtual_cursor = false;  // Remap the game's cursor to a game-resolution virtual cursor.
  double mouse_scale = 0.33;  // Virtual cursor pixels (game resolution) per raw mouse count.

  bool trace_glide = false;
  bool trace_input = false;
  bool trace_present = false;
  double trace_interval_s = 5.0;
};

// Loads u9remaster.ini from the game directory; missing keys keep defaults.
const Config& config();

} // namespace u9r
