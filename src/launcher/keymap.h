#pragma once
// Key remapping for the main game commands, the HUD belt slots and U9 Revival's own hotkeys.
// Game commands: the game reads a text keymap named by Options.ini [Interface] Current_Keymap
// (default.kmp); the launcher never edits that file: it writes its own u9revival.kmp (the base
// keymap with the edited commands replaced) and selects it. Belt slots and hotkeys are
// u9revival.ini keys read by the DLL ([Input] BeltKeyN, [Overlay]/[Post]/[Debug] ...Key).
#include <array>
#include <string>
#include <vector>

namespace u9r::launcher::keys {

// Key codes in the game's own form (keymap lookup 0x4d3390): VK | Shift 0x100 | Alt 0x200 |
// Ctrl 0x400 | extended 0x800. 0 = no key.
constexpr int kShift = 0x100, kAlt = 0x200, kCtrl = 0x400, kExtended = 0x800;

enum Group { kMovement, kActions, kBooks, kCamera, kBelt, kRevival };

// kGame: keymap command (any modifiers). kBeltSlot: extra key the DLL turns into F1..F12 (no
// modifiers; the game sees it under no other binding). kHotkey: polled by the DLL with exactly its
// modifiers, extended bit ignored (GetAsyncKeyState cannot tell arrows from the numpad).
enum Kind { kGame, kBeltSlot, kHotkey };

struct Command {
  const char* id;       // game command name (registered by 0x4d2a10)
  const char* section;  // keymap section it is written to
  Group group;
  const char* label;
  const char* help;
  bool held;      // acts while the key is held: bound without modifiers (a release with other
                  // modifiers than the press finds no binding and is lost)
  bool variants;  // also bound with Alt and Ctrl held, like the stock CapsLock speed toggle
  Kind kind = kGame;
  const wchar_t* ini_section = nullptr;  // kBeltSlot / kHotkey: u9revival.ini key
  const wchar_t* ini_key = nullptr;
  int release = 0;  // kHotkey: default code
  std::array<int, 2> keys{}, defaults{}, loaded{};
};

std::vector<Command>& commands();

void load(const std::wstring& dir, const std::wstring& options_ini, const std::wstring& revival_ini);
// Writes u9revival.kmp and selects it, or selects the base keymap again when every command has
// its default keys. False if the file could not be written.
bool save();
void reset();
bool dirty();

// Display name, e.g. "Ctrl+S", "Up arrow", "Num 8".
std::string display(int code);
// A key pressed in the launcher, or 0 if the game has no name for it (modifier keys alone,
// media keys, numpad / which the game binds without its extended bit).
int from_message(unsigned vk, bool extended, bool shift, bool ctrl, bool alt);
int slots(const Command& cmd);  // 2 for game commands, 1 otherwise
// Why the key cannot go to cmd: reserved, or used by a game command this page does not show (or by
// Walk/run's Alt+/Ctrl+ variants). Empty when it can be bound.
std::string blocked(const Command& cmd, int code);
// Binds code to cmd's slot, taking it from any other item on the page it clashes with; returns that
// item's label, or nullptr.
const char* assign(Command& cmd, int slot, int code);

}  // namespace u9r::launcher::keys
