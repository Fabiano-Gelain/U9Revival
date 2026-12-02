#pragma once
// The launcher's option table: which u9revival.ini keys it shows, their release values and the
// cards they appear in. Values are kept as INI strings so hand-set values survive untouched.
#include <string>
#include <vector>

namespace u9r::launcher {

enum class Kind { Choice, Toggle, Slider, List };  // List: a drop-down of choices

// The card an option is shown in: Display tab (Screen, Draw distance, Anti-aliasing, Textures), Effects
// tab (Lighting, Water, Books and map).
enum Section { kScreen, kDistance, kAntiAliasing, kTextures, kLighting, kWater, kBooks };

struct Choice {
  const char* label;
  const wchar_t* value;
};

struct Option {
  Section section;
  const wchar_t* ini_section;
  const wchar_t* key;
  const char* label;
  const char* help;
  Kind kind;
  const wchar_t* release;  // value in dist/u9revival.ini
  std::vector<Choice> choices{};
  float min = 0.0f, max = 1.0f;
  // value: shown/edited; ini: what the file holds (save writes differences); loaded: value after
  // load or save (unsaved-changes test); on_value: what a toggle writes when switched on.
  std::wstring value{}, ini{}, loaded{}, on_value{};
};

std::vector<Option>& options();
// Resolution choice labels from the monitor's pixel size (the game uses the monitor the launcher is on).
void set_screen_size(int w, int h);
Option* find(const wchar_t* key);

void load(const std::wstring& ini);
void save(const std::wstring& ini);
void reset_to_release();
bool dirty();

}  // namespace u9r::launcher
