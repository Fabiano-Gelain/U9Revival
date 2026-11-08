#pragma once

namespace u9r::camera {

// Hooks u9.exe's camera viewport/FOV setup. Called once from DllMain.
void install();

// Viewport size the game asked for when it has no Glide resolution enum (opened as 856x480).
bool custom_game_size(int& w, int& h);

// Logs the active camera object (diagnostics, F10 frame dump).
void dump_state();

}  // namespace u9r::camera
