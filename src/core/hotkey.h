#pragma once

namespace u9r {

// U9 Revival hotkey codes use the game's keymap form: VK | Shift 0x100 | Alt 0x200 | Ctrl 0x400
// (0x800, the extended bit, is ignored: GetAsyncKeyState cannot tell arrows from the numpad).
// True while the key is held with exactly those modifiers and u9.exe is the foreground window,
// so Ctrl+Insert (the game's zoom_reset) does not also toggle an Insert hotkey. 0 = never.
bool hotkey_held(int code);

}  // namespace u9r
