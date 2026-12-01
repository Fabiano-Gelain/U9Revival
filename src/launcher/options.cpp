#include "launcher/options.h"

#include <windows.h>

#include <cwchar>

namespace u9r::launcher {

const wchar_t* const kPresetNames[4] = {L"Custom", L"Low", L"Medium", L"High"};

namespace {

using K = Kind;

// Effects are on/off only: switching one on writes its release strength (or the hand-set one it had).
std::vector<Option> g_options = {
    {kGraphics, L"Post", L"Preset", "Graphics preset", "", K::Choice, L"High",
     {{"Custom", L"Custom"}, {"Low", L"Low"}, {"Medium", L"Medium"}, {"High", L"High"}}},
    // Options.ini sliders stop at Far 8000 / Middle 4000 (RE_NOTES "Options screen detail sliders"):
    // beyond that the engine streams and simulates a world it was not designed for.
    {kGraphics, L"World", L"DrawDistance", "Draw distance",
     "How far the landscape is drawn. Original uses the game's own setting. Extreme is the maximum the engine "
     "supports without changing how the game behaves.",
     K::Choice, L"8000", {{"Original", L"0"}, {"Long", L"5000"}, {"Extreme", L"8000"}}},

    {kImage, L"Graphics", L"MSAA", "Anti-aliasing", "Smooths jagged edges. 4x is a good balance.", K::Choice, L"4",
     {{"Off", L"1"}, {"2x", L"2"}, {"4x", L"4"}, {"8x", L"8"}}},
    {kImage, L"Graphics", L"Taa", "Temporal anti-aliasing",
     "Calms the shimmer of foliage, fences and thin detail that MSAA cannot reach.", K::Toggle, L"1"},
    {kImage, L"Graphics", L"InternalScale", "Internal resolution",
     "Renders at a multiple of your screen resolution: the cleanest image, for fast GPUs.", K::Choice, L"1",
     {{"Native", L"1"}, {"2x", L"2"}, {"3x", L"3"}}},
    {kImage, L"Graphics", L"TaaSharpen", "Sharpness", "Restores the detail temporal anti-aliasing softens. 0 = off.",
     K::Slider, L"0.5", {}, 0.0f, 1.0f},
    {kImage, L"Graphics", L"WorldFilter", "Textures",
     "Sharp: crisp original pixels. Smooth: filtered. Original: the game's blurry look.", K::Choice,
     L"sharp", {{"Sharp", L"sharp"}, {"Smooth", L"anisotropic"}, {"Original", L"game"}}},
    {kImage, L"Display", L"VSync", "Vertical sync", "Turn on if you see tearing; leave off on G-Sync / FreeSync.",
     K::Toggle, L"0"},

    // SSAO + SsaoMode are shown as one control (Off / method).
    {kLighting, L"Post", L"SSAO", "Ambient occlusion", "", K::Toggle, L"1", {}, 0, 1, true},
    {kLighting, L"Post", L"SsaoMode", "Ambient occlusion", "", K::Choice, L"xegtao",
     {{"XeGTAO", L"xegtao"}, {"HBAO+", L"hbao"}, {"GTAO", L"gtao"}}},
    {kLighting, L"Post", L"GlobalIllumination", "Global illumination",
     "Light bounces off nearby surfaces: sunlit ground warms the walls beside it.", K::Toggle, L"1.5", {}, 0, 3, true},
    {kLighting, L"Post", L"ActorShadows", "Character shadows",
     "Real sun shadows for characters instead of the round blob.", K::Toggle, L"0.7"},

    {kLighting, L"Post", L"Fog", "Height fog", "Fog settles in valleys and hides the edge of the world.", K::Toggle,
     L"1"},
    {kLighting, L"Post", L"Scattering", "Distance haze", "Sunlit haze over the far landscape.", K::Toggle, L"0.4"},
    {kLighting, L"Post", L"GodRays", "Light shafts", "Rays of sunlight through trees and buildings.", K::Toggle,
     L"0.6"},
    {kLighting, L"Post", L"Bloom", "Bloom", "A soft glow around bright lights and sky.", K::Toggle, L"0.6"},

    {kWater, L"Post", L"Reflections", "Reflections", "Water reflects the landscape and sky around it.", K::Toggle, L"1",
     {}, 0, 1, true},
    {kWater, L"Post", L"PlanarReflections", "Mirror reflections",
     "The nearest water also reflects what is off screen, like an exact mirror.", K::Toggle, L"1"},
    {kWater, L"Post", L"UnderwaterCaustics", "Caustics", "Rippling sunlight patterns on the ground under water.",
     K::Toggle, L"1", {}, 0, 1, true},
    {kWater, L"Post", L"UnderwaterShafts", "Underwater light", "Beams of sunlight through the surface while diving.",
     K::Toggle, L"1", {}, 0, 1, true},
    {kWater, L"Post", L"WaterRipples", "Wading ripples", "Rings on the water where characters wade or swim.",
     K::Toggle, L"1"},
    {kWater, L"Post", L"RainRipples", "Rain on water", "Raindrop rings while it rains, rougher waves in storms.",
     K::Toggle, L"1"},

    {kWorld, L"World", L"FadeInMs", "Object fade-in", "Objects coming into view fade in instead of popping up.",
     K::Toggle, L"300"},
    {kWorld, L"Post", L"JournalLive", "Live world in books",
     "Open books and the map show the live world behind them, softly blurred, instead of a frozen picture.", K::Toggle, L"1"},
    {kWorld, L"Game", L"CommunityPatch", "Community patch 1.19h",
     "Forgotten World's quest and music fixes. Some (runes and sigils, Mariah and Jaana) need a new game.",
     K::Toggle, L"1"},

    // Not shown: set by the preset and written so a later Custom continues from it.
    {kHidden, L"Post", L"SsaoHalfRes", "", "", K::Toggle, L"0", {}, 0, 1, true},
};

// Mirrors apply_preset in src/core/config.cpp (the DLL applies it again at startup).
struct PresetValue {
  const wchar_t* key;
  const wchar_t* low;
  const wchar_t* medium;
  const wchar_t* high;
};
const PresetValue kPresetValues[] = {
    {L"SSAO", L"0", L"1", L"1"},
    {L"SsaoHalfRes", L"1", L"1", L"0"},
    {L"GlobalIllumination", L"0", L"0", L"1.5"},
    {L"Reflections", L"0", L"1", L"1"},
    {L"UnderwaterCaustics", L"0", L"1", L"1"},
    {L"UnderwaterShafts", L"0", L"1", L"1"},
};

bool same(const std::wstring& a, const std::wstring& b) {
  if (_wcsicmp(a.c_str(), b.c_str()) == 0) return true;
  // 1.5 and 1.50 are the same setting.
  wchar_t* ea = nullptr;
  wchar_t* eb = nullptr;
  const double da = wcstod(a.c_str(), &ea), db = wcstod(b.c_str(), &eb);
  return ea != a.c_str() && eb != b.c_str() && *ea == 0 && *eb == 0 && da == db;
}

}  // namespace

std::vector<Option>& options() { return g_options; }

Option* find(const wchar_t* key) {
  for (Option& o : g_options)
    if (wcscmp(o.key, key) == 0) return &o;
  return nullptr;
}

int preset_index() {
  const std::wstring& v = find(L"Preset")->value;
  for (int i = 0; i < 4; ++i)
    if (_wcsicmp(v.c_str(), kPresetNames[i]) == 0) return i;
  if (v.size() == 1 && v[0] >= L'0' && v[0] <= L'3') return v[0] - L'0';
  return 0;
}

void set_preset(int index) {
  find(L"Preset")->value = kPresetNames[index];
  if (index == 0) return;
  for (const PresetValue& p : kPresetValues) {
    Option* o = find(p.key);
    o->value = index == 1 ? p.low : index == 2 ? p.medium : p.high;
    if (o->kind == Kind::Toggle && o->value != L"0") o->on_value = o->value;
  }
}

void on_edited(const Option& o) {
  if (o.preset && preset_index() != 0) find(L"Preset")->value = kPresetNames[0];
}

void load(const std::wstring& ini) {
  for (Option& o : g_options) {
    wchar_t buf[256];
    GetPrivateProfileStringW(o.ini_section, o.key, o.release, buf, 256, ini.c_str());
    o.value = o.ini = buf;
    // A strength switched on keeps its hand-set amount; off -> on restores the release amount.
    o.on_value = o.value != L"0" ? o.value : (wcscmp(o.release, L"0") != 0 ? o.release : L"1");
  }
  // Show what the game will actually use: a named preset overrides its keys at startup.
  if (const int p = preset_index(); p != 0) set_preset(p);
  for (Option& o : g_options) o.loaded = o.value;
}

void save(const std::wstring& ini) {
  for (Option& o : g_options) {
    o.loaded = o.value;
    if (same(o.value, o.ini)) continue;
    WritePrivateProfileStringW(o.ini_section, o.key, o.value.c_str(), ini.c_str());
    // Objects without the far flag clip at half the draw distance (release: 8000 / 4000).
    if (wcscmp(o.key, L"DrawDistance") == 0)
      WritePrivateProfileStringW(L"World", L"ObjectDistance", std::to_wstring(_wtoi(o.value.c_str()) / 2).c_str(),
                                 ini.c_str());
    if (wcscmp(o.key, L"WorldFilter") == 0)
      WritePrivateProfileStringW(L"Graphics", L"UIFilter", o.value.c_str(), ini.c_str());
    o.ini = o.value;
  }
}

void reset_to_release() {
  for (Option& o : g_options) {
    o.value = o.release;
    if (o.kind == Kind::Toggle && o.value != L"0") o.on_value = o.value;
  }
  set_preset(preset_index());
}

bool dirty() {
  for (const Option& o : g_options)
    if (!same(o.value, o.loaded)) return true;
  return false;
}

}  // namespace u9r::launcher
