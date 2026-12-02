#include "launcher/options.h"

#include <windows.h>

#include <cstdio>
#include <cwchar>

namespace u9r::launcher {
namespace {

using K = Kind;

// Effects are on/off only: switching one on writes its release strength (or the hand-set one it had).
std::vector<Option> g_options = {
    // Display tab.
    // Labels filled with the monitor's resolution at startup (set_screen_size).
    {kScreen, L"Graphics", L"RenderScale", "Resolution",
     "The 3D world drawn at a lower resolution and scaled up to your screen: faster on slow GPUs. The HUD and text "
     "stay sharp. Not used with supersampling.",
     K::List, L"100", {{"Native", L"100"}, {"75 %", L"75"}, {"67 %", L"67"}, {"50 %", L"50"}}},
    {kScreen, L"Graphics", L"InternalScale", "Supersampling",
     "Renders at 2 or 3 times your screen resolution and scales down: the cleanest image, for fast GPUs.", K::Choice,
     L"1", {{"Off", L"1"}, {"2x", L"2"}, {"3x", L"3"}}},
    {kScreen, L"Display", L"VSync", "Vertical sync", "Turn on if you see tearing; leave off on G-Sync / FreeSync.",
     K::Toggle, L"0"},
    // Options.ini sliders stop at Far 8000 / Middle 4000 (RE_NOTES "Options screen detail sliders"):
    // beyond that the engine streams and simulates a world it was not designed for.
    {kDistance, L"World", L"DrawDistance", "Draw distance",
     "How far the landscape is drawn, in world units. 8000 is the most the engine supports without changing how "
     "the game plays.",
     K::Choice, L"8000", {{"Original (game)", L"0"}, {"Long (5000)", L"5000"}, {"Extreme (8000)", L"8000"}}},
    {kAntiAliasing, L"Graphics", L"MSAA", "Multisampling", "Smooths jagged edges. 4x is a good balance.", K::Choice,
     L"4", {{"Off", L"1"}, {"2x", L"2"}, {"4x", L"4"}, {"8x", L"8"}}},
    {kAntiAliasing, L"Graphics", L"Taa", "Temporal anti-aliasing",
     "Calms the shimmer of foliage, fences and thin detail that multisampling cannot reach.", K::Toggle, L"1"},
    {kTextures, L"Graphics", L"WorldFilter", "Texture filtering",
     "Sharp: crisp original pixels. Smooth: filtered. Original: the game's blurry look.", K::Choice, L"sharp",
     {{"Sharp", L"sharp"}, {"Smooth", L"anisotropic"}, {"Original", L"game"}}},
    {kTextures, L"Graphics", L"TaaSharpen", "Sharpness", "Restores the detail temporal anti-aliasing softens. 0 = off.",
     K::Slider, L"0.5", {}, 0.0f, 1.0f},

    // Effects tab. SSAO + SsaoMode are shown as one control (Off / method).
    {kLighting, L"Post", L"SSAO", "Ambient occlusion", "", K::Toggle, L"1"},
    {kLighting, L"Post", L"SsaoMode", "Ambient occlusion", "", K::Choice, L"xegtao",
     {{"XeGTAO", L"xegtao"}, {"HBAO+", L"hbao"}, {"GTAO", L"gtao"}}},
    {kLighting, L"Post", L"GlobalIllumination", "Global illumination",
     "Light bounces off nearby surfaces: sunlit ground warms the walls beside it.", K::Toggle, L"1.5", {}, 0, 3},
    {kLighting, L"Post", L"ActorShadows", "Character shadows",
     "Real sun shadows for characters instead of the round blob.", K::Toggle, L"0.7"},
    {kLighting, L"Post", L"Fog", "Height fog", "Fog settles in valleys and hides the edge of the world.", K::Toggle,
     L"1"},
    {kLighting, L"Post", L"Scattering", "Distance haze", "Sunlit haze over the far landscape.", K::Toggle, L"0.4"},
    {kLighting, L"Post", L"GodRays", "Light shafts", "Rays of sunlight through trees and buildings.", K::Toggle,
     L"0.6"},
    {kLighting, L"Post", L"Bloom", "Bloom", "A soft glow around bright lights and sky.", K::Toggle, L"0.6"},

    {kWater, L"Post", L"Reflections", "Reflections", "Water reflects the landscape and sky around it.", K::Toggle, L"1"},
    {kWater, L"Post", L"PlanarReflections", "Mirror reflections",
     "The nearest water also reflects what is off screen, like an exact mirror.", K::Toggle, L"1"},
    {kWater, L"Post", L"UnderwaterCaustics", "Caustics", "Rippling sunlight patterns on the ground under water.",
     K::Toggle, L"1"},
    {kWater, L"Post", L"UnderwaterShafts", "Underwater light", "Beams of sunlight through the surface while diving.",
     K::Toggle, L"1"},
    {kWater, L"Post", L"WaterRipples", "Wading ripples", "Rings on the water where characters wade or swim.",
     K::Toggle, L"1"},
    {kWater, L"Post", L"RainRipples", "Rain on water", "Raindrop rings while it rains, rougher waves in storms.",
     K::Toggle, L"1"},

    // The blur behind open books and the map (0 = no blur, the slight darkening stays).
    {kBooks, L"Post", L"JournalBlur", "Depth of field",
     "Open books and the map blur the world behind them, like a camera focused on the page.", K::Toggle, L"5"},

    // Not shown, always on by default in the INI (user 2026-12-01): the game and engine fixes (community
    // patch 1.19h, NpcPlacementFix, InteriorFollowsAvatar; switching one off can break quests or the
    // game), object fade-in (FadeInMs) and the live world behind books (JournalLive).
};

bool same(const std::wstring& a, const std::wstring& b) {
  if (_wcsicmp(a.c_str(), b.c_str()) == 0) return true;
  // 1.5 and 1.50 are the same setting.
  wchar_t* ea = nullptr;
  wchar_t* eb = nullptr;
  const double da = wcstod(a.c_str(), &ea), db = wcstod(b.c_str(), &eb);
  return ea != a.c_str() && eb != b.c_str() && *ea == 0 && *eb == 0 && da == db;
}

// Graphics presets were removed (M22). An INI still naming one gets that preset's values written into
// the keys it controlled and the key deleted, as the DLL does at startup (config.cpp migrate_preset),
// so the image does not change.
void migrate_preset(const std::wstring& ini) {
  wchar_t buf[32];
  GetPrivateProfileStringW(L"Post", L"Preset", L"", buf, 32, ini.c_str());
  if (!buf[0]) return;
  int p = 0;
  const wchar_t* names[] = {L"Custom", L"Low", L"Medium", L"High"};
  for (int i = 0; i < 4; ++i)
    if (_wcsicmp(buf, names[i]) == 0) p = i;
  if (buf[0] >= L'0' && buf[0] <= L'3' && !buf[1]) p = buf[0] - L'0';
  if (p > 0) {
    const bool low = p == 1, high = p == 3;
    const wchar_t* path = ini.c_str();
    WritePrivateProfileStringW(L"Post", L"SSAO", low ? L"0" : L"1", path);
    WritePrivateProfileStringW(L"Post", L"SsaoHalfRes", high ? L"0" : L"1", path);
    WritePrivateProfileStringW(L"Post", L"GlobalIllumination", high ? L"1.5" : L"0", path);
    WritePrivateProfileStringW(L"Post", L"Reflections", low ? L"0" : L"1", path);
    WritePrivateProfileStringW(L"Post", L"UnderwaterCaustics", low ? L"0" : L"1", path);
    WritePrivateProfileStringW(L"Post", L"UnderwaterShafts", low ? L"0" : L"1", path);
  }
  WritePrivateProfileStringW(L"Post", L"Preset", nullptr, ini.c_str());
}

}  // namespace

std::vector<Option>& options() { return g_options; }

void set_screen_size(int w, int h) {
  static std::string labels[4];
  Option* o = find(L"RenderScale");
  if (!o || w <= 0 || h <= 0) return;
  for (size_t i = 0; i < o->choices.size() && i < 4; ++i) {
    const int pct = _wtoi(o->choices[i].value);
    char b[48];
    std::snprintf(b, sizeof(b), pct == 100 ? "%d x %d (native)" : "%d x %d", (w * pct + 50) / 100, (h * pct + 50) / 100);
    labels[i] = b;
    o->choices[i].label = labels[i].c_str();
  }
}

Option* find(const wchar_t* key) {
  for (Option& o : g_options)
    if (wcscmp(o.key, key) == 0) return &o;
  return nullptr;
}

void load(const std::wstring& ini) {
  migrate_preset(ini);
  for (Option& o : g_options) {
    wchar_t buf[256];
    GetPrivateProfileStringW(o.ini_section, o.key, o.release, buf, 256, ini.c_str());
    o.value = o.ini = o.loaded = buf;
    // A strength switched on keeps its hand-set amount; off -> on restores the release amount.
    o.on_value = o.value != L"0" ? o.value : (wcscmp(o.release, L"0") != 0 ? o.release : L"1");
  }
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
}

bool dirty() {
  for (const Option& o : g_options)
    if (!same(o.value, o.loaded)) return true;
  return false;
}

}  // namespace u9r::launcher
