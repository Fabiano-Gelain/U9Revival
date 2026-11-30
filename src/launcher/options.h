#pragma once
// The launcher's option table: which u9revival.ini keys it shows, their release values and the
// Preset logic. Values are kept as INI strings so hand-set values survive untouched.
#include <string>
#include <vector>

namespace u9r::launcher {

enum class Kind { Choice, Toggle, Slider };

// Graphics and Image tabs, then the Effects tab groups; kHidden: written but not shown.
enum Section { kGraphics, kImage, kLighting, kWater, kWorld, kHidden };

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
  bool preset = false;  // overridden by [Post] Preset unless it is Custom
  // value: shown/edited; ini: what the file holds (save writes differences); loaded: value after
  // load or save (unsaved-changes test); on_value: what a toggle writes when switched on.
  std::wstring value{}, ini{}, loaded{}, on_value{};
};

std::vector<Option>& options();
Option* find(const wchar_t* key);

// Preset names in the order the DLL numbers them (config.cpp load_post): 0 Custom .. 3 High.
extern const wchar_t* const kPresetNames[4];
int preset_index();
void set_preset(int index);
// A preset-controlled option was edited by hand: the preset no longer describes the values.
void on_edited(const Option& o);

void load(const std::wstring& ini);
void save(const std::wstring& ini);
void reset_to_release();
bool dirty();

}  // namespace u9r::launcher
