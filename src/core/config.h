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
  int fps_limit = 0;  // 0 = the refresh rate the game requests from Glide (60 Hz for u9.exe).

  bool overlay = false;       // Frame-time overlay visible at start.
  int overlay_key = 0x7a;     // Virtual-key code toggling it (VK_F11).
  int screenshot_key = 0x78;  // VK_F9: full-monitor capture to u9r_shots (parity checks).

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
