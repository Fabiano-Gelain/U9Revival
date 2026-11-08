#pragma once

#include <windows.h>

namespace u9r::glide {

// The game assumes its client area is exactly the Glide resolution. Once we enlarge the window,
// mouse APIs (patched in u9.exe's IAT) and mouse messages are remapped so the game keeps seeing
// coordinates in a game_w x game_h client area mapped onto the picture rectangle `view`.
void set_input_mapping(HWND hwnd, int game_w, int game_h, const RECT& view);

}  // namespace u9r::glide
