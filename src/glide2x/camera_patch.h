#pragma once

namespace u9r::camera {

// Hooks u9.exe's camera viewport/FOV setup. Called once from DllMain.
void install();

// Viewport size the game asked for when it has no Glide resolution enum (opened as 856x480).
bool custom_game_size(int& w, int& h);

// True when the UI is drawn 4:3 centered: mouse x then converts to UI units by h/480, not w/640.
bool ui_centered();
// [Debug] TraceCursor: per-frame free cursor / input mode / UI x range changes to the log.
void trace_cursor();
// Logs the active camera object (diagnostics, F10 frame dump).
void dump_state();
// HUD belt gump (vtable 0x753590) or null.
void* belt_gump();

}  // namespace u9r::camera
