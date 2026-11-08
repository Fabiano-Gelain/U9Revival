#pragma once

#include <string>

namespace u9r {

struct Config {
  // false = forward everything to real_glide (nGlide), used for parity checks.
  bool use_d3d11 = true;
  std::wstring real_glide = L"glide2x_nglide.dll";
  // Texture memory reported per TMU (grTexMaxAddress). u9.exe splits it into fixed slots per texture
  // size class (0x5ab9e0); 4 MB (Voodoo2) gives 16 slots per class and the game re-uploads textures
  // every frame in detailed scenes. Capped at 32: the slot nodes come from a fixed pool of 2048.
  int texture_memory_mb = 16;

  bool borderless = true;  // Borderless window covering the monitor; false keeps the game's window size.
  // false: sync interval 0 + tearing, cadence from the emulated Voodoo refresh (stock nGlide, best on
  // VRR displays); true: sync interval 1.
  bool vsync = false;
  int fps_limit = 0;  // 0 = the refresh rate the game requests from Glide (60 Hz for u9.exe).
  // [Timing] Game timestep from a high-resolution clock, sampled once per frame (see game_timing).
  bool precise_timestep = true;

  // [Graphics]
  enum class Filter { Game, Nearest, Bilinear, Anisotropic };
  int msaa = 4;            // Samples per pixel for the 3D scene: 1, 2, 4 or 8.
  int internal_scale = 1;  // SSAA: the 3D scene renders at N x the output size (1..4) and is box-filtered down.
  // Hor+ widescreen: the game's viewport width follows the display aspect at the 4:3 vertical FOV.
  bool widescreen = true;
  bool separate_ui = true; // HUD/UI in its own non-antialiased layer at output resolution.
  Filter world_filter = Filter::Game;
  Filter ui_filter = Filter::Game;
  int anisotropy = 16;
  float world_lod_bias = 0.0f;  // Added to the game's LOD bias for 3D textures; negative = sharper.

  bool overlay = false;       // Frame-time overlay visible at start.
  int overlay_key = 0x7a;     // Virtual-key code toggling it (VK_F11).
  int screenshot_key = 0x78;  // VK_F9: full-monitor capture to u9r_shots (parity checks).
  int frame_dump_key = 0x79;  // VK_F10: log every draw batch of the next frame (d3d11 renderer).

  bool virtual_cursor = false;  // Remap the game's cursor to a game-resolution virtual cursor.
  double mouse_scale = 0.33;  // Virtual cursor pixels (game resolution) per raw mouse count.

  bool trace_glide = false;
  bool trace_input = false;
  bool trace_present = false;
  bool trace_camera = false;  // Log u9.exe camera viewport/FOV setup calls.
  bool trace_frames = false;  // Per-frame CSV of engine phases, waits and IO (u9r_frames.csv).
  double trace_interval_s = 5.0;
};

// Loads u9remaster.ini from the game directory; missing keys keep defaults.
const Config& config();

} // namespace u9r
