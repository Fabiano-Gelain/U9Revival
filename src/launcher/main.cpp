// U9Revival.exe, the launcher: edits the main u9revival.ini options, makes sure Options.ini selects
// the Glide rasterizer and starts u9_laa.exe. Lives next to u9.exe. WritePrivateProfileString edits
// single keys in place, so the comments of u9revival.ini survive.
#define IMGUI_DEFINE_MATH_OPERATORS
#include <windows.h>

#include <d3d11.h>
#include <dwmapi.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "launcher/art.h"
#include "launcher/keymap.h"
#include "launcher/options.h"
#include "core/version.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

using namespace u9r::launcher;

namespace {

// Layout in 96-dpi pixels; everything is multiplied by g_scale.
constexpr float kWidth = 1080, kHeight = 720, kTop = 64, kFooter = 76, kPad = 24;

// Launcher 2 palette (RE_NOTES "Launcher 2 design"): the old leather, cream text, flat gold accent with
// dark text on it, lilac group titles.
const ImU32 kText = IM_COL32(241, 227, 196, 255);
const ImU32 kDim = IM_COL32(192, 162, 124, 255);
const ImU32 kGold = IM_COL32(232, 178, 74, 255);
const ImU32 kGoldHover = IM_COL32(246, 205, 120, 255);
const ImU32 kOnGold = IM_COL32(42, 22, 6, 255);
const ImU32 kLilac = IM_COL32(211, 154, 212, 255);
const ImU32 kBar = IM_COL32(18, 9, 5, 140);
const ImU32 kRule = IM_COL32(74, 44, 26, 255);
const ImU32 kWell = IM_COL32(28, 15, 9, 255);
const ImU32 kWellLine = IM_COL32(85, 51, 31, 255);
const ImU32 kOff = IM_COL32(74, 44, 26, 255);
const ImU32 kHover = IM_COL32(255, 235, 200, 14);
const ImU32 kButtonLine = IM_COL32(90, 53, 32, 255);
const ImU32 kWarn = IM_COL32(232, 110, 90, 255);
const ImU32 kOk = IM_COL32(169, 207, 142, 255);

std::wstring g_dir, g_ini, g_options;
HWND g_hwnd = nullptr;
ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
// Offscreen target + CPU copy instead of a swap chain (see present()).
ID3D11Texture2D* g_target = nullptr;
ID3D11Texture2D* g_staging = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
UINT g_target_w = 0, g_target_h = 0;
// Art textures (art.cpp), rebuilt when the window size or DPI changes.
ID3D11ShaderResourceView* g_bg_srv = nullptr;
ID3D11ShaderResourceView* g_title_srv = nullptr;
int g_bg_w = 0, g_bg_h = 0, g_title_w = 0, g_title_h = 0;
float g_art_scale = 0.0f;
UINT g_resize_w = 0, g_resize_h = 0, g_pending_dpi = 0;
float g_scale = 1.0f;

struct Fonts {
  ImFont *body, *semi, *note, *caps, *play;
} g_font{};

int g_page = 0;  // tab: 0 Display, 1 Effects, 2 Controls, 3 About
constexpr int kControlsPage = 2, kPages = 4;
double g_saved_at = -10.0;

// Controls tab: the key slot waiting for a key press (handled in proc before ImGui sees it).
keys::Command* g_capture = nullptr;
int g_capture_slot = 0;
std::string g_key_status;
double g_key_status_at = -10.0;

// Project page (footer and About tab).
const std::wstring kProjectUrl = L"https://github.com/Fabiano-Gelain/U9Revival";

// Installation check shown in the footer: the files U9 Revival needs next to u9.exe and what to do about each.
struct Missing {
  std::wstring file;
  const char* fix;
};
std::vector<Missing> g_missing;
bool g_key_ok = false;  // the footer message is a confirmation, not a warning

std::string utf8(const std::wstring& w) {
  std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), int(s.size()), nullptr, nullptr);
  s.pop_back();
  return s;
}

float px(float v) { return v * g_scale; }

bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

void check_install() {
  struct File {
    const wchar_t* path;
    const char* fix;
  };
  const File files[] = {
      {L"glide2x.dll",
       "Extract the whole U9 Revival package into the game folder and start U9Revival.exe again: it installs "
       "u9revival\\glide2x.dll as glide2x.dll."},
      {L"glide2x_nglide.dll",
       "The game's own glide2x.dll (nGlide), which the launcher keeps under this name. If it is gone, restore the "
       "game's files (Steam: Properties > Installed Files > Verify; GOG Galaxy: Manage installation > Verify / "
       "Repair), then start U9Revival.exe again."},
      {L"u9revival_boot.dll", "Copy u9revival_boot.dll from the U9 Revival package."},
      {L"GFSDK_SSAO_D3D11.win32.dll", "Copy GFSDK_SSAO_D3D11.win32.dll from the U9 Revival package."},
      {L"u9revival\\patch-1.19h\\static\\triggers.flx", "Copy the u9revival folder from the U9 Revival package."},
  };
  g_missing.clear();
  for (const File& f : files)
    if (!exists(g_dir + f.path)) g_missing.push_back({f.path, f.fix});
}

std::vector<char> read_file(const std::wstring& path) {
  std::vector<char> data;
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return data;
  LARGE_INTEGER size{};
  DWORD got = 0;
  if (GetFileSizeEx(f, &size) && size.QuadPart < (64 << 20)) {
    data.resize(size_t(size.QuadPart));
    if (!ReadFile(f, data.data(), DWORD(data.size()), &got, nullptr) || got != data.size()) data.clear();
  }
  CloseHandle(f);
  return data;
}

bool contains(const std::vector<char>& data, const char* text) {
  return std::search(data.begin(), data.end(), text, text + strlen(text)) != data.end();
}

ULONGLONG write_time(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA a{};
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) return 0;
  return (ULONGLONG(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
}

// The package ships the renderer as u9revival\glide2x.dll, so extracting the zip into the game folder
// can never overwrite the game's nGlide. The launcher puts it in place and keeps nGlide as
// glide2x_nglide.dll (the renderer's passthrough, [Glide] RealDll). A glide2x.dll is ours when it holds
// the "U9 Revival" log text (dllmain.cpp; "U9 Remaster" before the rename); an unknown one is renamed,
// never deleted. Ours is replaced only by a newer file, so a build from tools\deploy.ps1 stays.
std::string install_renderer() {
  const std::wstring src = g_dir + L"u9revival\\glide2x.dll", dst = g_dir + L"glide2x.dll",
                     nglide = g_dir + L"glide2x_nglide.dll";
  if (!exists(src)) return {};
  const std::vector<char> ours = read_file(src);
  std::string done = "U9 Revival renderer installed.";
  if (exists(dst)) {
    const std::vector<char> cur = read_file(dst);
    if (cur == ours) return {};
    if (contains(cur, "U9 Revival") || contains(cur, "U9 Remaster")) {
      if (write_time(dst) >= write_time(src)) return {};
      done = "U9 Revival renderer updated.";
    } else if (!exists(nglide)) {
      if (!MoveFileW(dst.c_str(), nglide.c_str())) return "!Could not rename the game's glide2x.dll to glide2x_nglide.dll.";
      done = "U9 Revival renderer installed; the game's nGlide is kept as glide2x_nglide.dll.";
    } else if (cur != read_file(nglide)) {
      // Not ours and not the nGlide already kept (another wrapper): keep it under a name of its own.
      if (!MoveFileW(dst.c_str(), (g_dir + L"glide2x_replaced.dll").c_str()))
        return "!glide2x.dll is not U9 Revival's or nGlide, and glide2x_replaced.dll already exists. Move one "
               "of them out of the game folder.";
      done = "U9 Revival renderer installed; the previous glide2x.dll is kept as glide2x_replaced.dll.";
    }
    // else: the game's file check put nGlide back over ours; its renamed copy already exists.
  }
  if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) return "!Could not copy u9revival\\glide2x.dll to glide2x.dll.";
  return done;
}

// The only problem the launcher can repair: nGlide missing while tools\deploy.ps1's backup of it exists.
bool nglide_restorable() {
  return !exists(g_dir + L"glide2x_nglide.dll") && exists(g_dir + L"u9r_backup\\glide2x.dll");
}

// ---------------------------------------------------------------------------------------------
// D3D11 and fonts

void release_targets() {
  if (g_rtv) g_rtv->Release(), g_rtv = nullptr;
  if (g_target) g_target->Release(), g_target = nullptr;
  if (g_staging) g_staging->Release(), g_staging = nullptr;
}

// BGRA so the mapped rows are a top-down 32-bit DIB as they are.
bool create_targets(UINT w, UINT h) {
  release_targets();
  D3D11_TEXTURE2D_DESC td{};
  td.Width = std::max(w, 1u);
  td.Height = std::max(h, 1u);
  td.MipLevels = td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.BindFlags = D3D11_BIND_RENDER_TARGET;
  if (FAILED(g_device->CreateTexture2D(&td, nullptr, &g_target)) ||
      FAILED(g_device->CreateRenderTargetView(g_target, nullptr, &g_rtv)))
    return false;
  td.BindFlags = 0;
  td.Usage = D3D11_USAGE_STAGING;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (FAILED(g_device->CreateTexture2D(&td, nullptr, &g_staging))) return false;
  g_target_w = td.Width, g_target_h = td.Height;
  return true;
}

// No DXGI swap chain: Steam starts the launcher, injects its overlay into it and hooks
// IDXGISwapChain::Present, so a swap chain made the overlay (and its notification) appear on the
// launcher instead of only in the game (user 2026-11-30). The frame is read back and drawn with GDI,
// which the overlay leaves alone; the game, started as a child, still gets the overlay.
bool create_device(HWND w) {
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
  for (D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
    if (SUCCEEDED(D3D11CreateDevice(nullptr, type, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &g_device, nullptr,
                                    &g_ctx))) {
      RECT rc{};
      GetClientRect(w, &rc);
      if (create_targets(UINT(rc.right - rc.left), UINT(rc.bottom - rc.top))) return true;
      release_targets();
      g_ctx->Release(), g_ctx = nullptr;
      g_device->Release(), g_device = nullptr;
    }
  }
  return false;
}

void present() {
  g_ctx->CopyResource(g_staging, g_target);
  D3D11_MAPPED_SUBRESOURCE m;
  if (SUCCEEDED(g_ctx->Map(g_staging, 0, D3D11_MAP_READ, 0, &m))) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = LONG(m.RowPitch / 4);
    bi.bmiHeader.biHeight = -LONG(g_target_h);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(g_hwnd);
    SetDIBitsToDevice(dc, 0, 0, g_target_w, g_target_h, 0, 0, 0, g_target_h, m.pData, &bi, DIB_RGB_COLORS);
    ReleaseDC(g_hwnd, dc);
    g_ctx->Unmap(g_staging, 0);
  }
  DwmFlush();  // one frame per compositor refresh, as Present(1) did
}

void release_art() {
  if (g_bg_srv) g_bg_srv->Release(), g_bg_srv = nullptr;
  if (g_title_srv) g_title_srv->Release(), g_title_srv = nullptr;
}

ID3D11ShaderResourceView* make_texture(const std::vector<uint32_t>& rgba, int w, int h) {
  D3D11_TEXTURE2D_DESC td{};
  td.Width = UINT(w), td.Height = UINT(h);
  td.MipLevels = td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_IMMUTABLE;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA init{rgba.data(), UINT(w) * 4, 0};
  ID3D11Texture2D* tex = nullptr;
  ID3D11ShaderResourceView* srv = nullptr;
  if (SUCCEEDED(g_device->CreateTexture2D(&td, &init, &tex))) {
    g_device->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
  }
  return srv;
}

// The art is drawn 1:1 in device pixels (no filtering), so it is redone for each size and DPI.
void ensure_art(int w, int h) {
  if (g_bg_srv && w == g_bg_w && h == g_bg_h && g_scale == g_art_scale) return;
  release_art();
  const int pixel = std::max(1, int(std::lround(2.0f * g_scale)));
  g_bg_srv = make_texture(make_background(w, h, pixel), w, h);
  // title.png is about 0.8 em high: 46 px em gives a ~37 px title.
  std::vector<uint32_t> title = make_title(int(px(46)), g_title_w, g_title_h);
  if (!title.empty()) g_title_srv = make_texture(title, g_title_w, g_title_h);
  g_bg_w = w, g_bg_h = h, g_art_scale = g_scale;
}

void destroy_device() {
  release_art();
  release_targets();
  if (g_ctx) g_ctx->Release(), g_ctx = nullptr;
  if (g_device) g_device->Release(), g_device = nullptr;
}

ImFont* load_font(const char* file, float size) {
  wchar_t win[MAX_PATH];
  GetWindowsDirectoryW(win, MAX_PATH);
  const std::wstring path = std::wstring(win) + L"\\Fonts\\" + std::wstring(file, file + strlen(file));
  ImGuiIO& io = ImGui::GetIO();
  ImFontConfig cfg;
  cfg.OversampleH = 2;
  if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
    if (ImFont* f = io.Fonts->AddFontFromFileTTF(utf8(path).c_str(), size, &cfg)) return f;
  cfg.SizePixels = size;
  return io.Fonts->AddFontDefault(&cfg);
}

void apply_style() {
  ImGuiStyle& st = ImGui::GetStyle();
  st = ImGuiStyle();
  ImGui::StyleColorsDark(&st);
  st.WindowPadding = ImVec2(0, 0);
  st.WindowBorderSize = 0;
  st.ChildBorderSize = 0;
  st.FrameRounding = 8;
  st.PopupRounding = 8;
  st.GrabRounding = 8;
  st.FrameBorderSize = 1;
  st.PopupBorderSize = 1;
  st.FramePadding = ImVec2(10, 6);
  st.ItemSpacing = ImVec2(10, 6);
  st.ScrollbarSize = 10;
  st.ScrollbarRounding = 5;
  st.GrabMinSize = 14;
  ImVec4* c = st.Colors;
  auto v = [](ImU32 col) { return ImGui::ColorConvertU32ToFloat4(col); };
  c[ImGuiCol_Text] = v(kText);
  c[ImGuiCol_TextDisabled] = v(kDim);
  c[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);  // the leather texture is the background
  c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_PopupBg] = v(kWell);
  c[ImGuiCol_Border] = v(kWellLine);
  c[ImGuiCol_FrameBg] = v(kWell);
  c[ImGuiCol_FrameBgHovered] = v(IM_COL32(44, 26, 15, 255));
  c[ImGuiCol_FrameBgActive] = v(IM_COL32(52, 31, 18, 255));
  c[ImGuiCol_Button] = v(kWell);
  c[ImGuiCol_ButtonHovered] = v(IM_COL32(52, 31, 18, 255));
  c[ImGuiCol_ButtonActive] = v(kOff);
  c[ImGuiCol_Header] = v(IM_COL32(52, 31, 18, 255));
  c[ImGuiCol_HeaderHovered] = v(IM_COL32(60, 36, 20, 255));
  c[ImGuiCol_HeaderActive] = v(kOff);
  c[ImGuiCol_SliderGrab] = v(kGold);
  c[ImGuiCol_SliderGrabActive] = v(kGoldHover);
  c[ImGuiCol_CheckMark] = v(kGold);
  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = v(kOff);
  c[ImGuiCol_ScrollbarGrabHovered] = v(kWellLine);
  c[ImGuiCol_NavCursor] = v(kGold);
  c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_TableRowBgAlt] = v(kHover);
  st.ScaleAllSizes(g_scale);
}

void apply_dpi(UINT dpi) {
  g_scale = float(dpi) / 96.0f;
  ImGuiIO& io = ImGui::GetIO();
  io.Fonts->Clear();
  // User 2026-12-01: 15/13 px, then 17/15 px, read too small.
  g_font.body = load_font("segoeui.ttf", px(19));
  g_font.semi = load_font("seguisb.ttf", px(19));
  g_font.note = load_font("segoeui.ttf", px(16));
  g_font.caps = load_font("seguisb.ttf", px(14));
  g_font.play = load_font("segoeuib.ttf", px(20));
  io.FontDefault = g_font.body;
  ImGui_ImplDX11_InvalidateDeviceObjects();  // the font atlas is rebuilt on the next NewFrame
  apply_style();
}

// ---------------------------------------------------------------------------------------------
// Widgets

bool toggle_switch(const char* id, bool on) {
  const ImVec2 size(px(48), px(26));
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::InvisibleButton(id, size);
  const bool hovered = ImGui::IsItemHovered();
  if (clicked) on = !on;
  // Knob position eases toward its side.
  ImGuiStorage* store = ImGui::GetStateStorage();
  const ImGuiID key = ImGui::GetItemID();
  float t = store->GetFloat(key, on ? 1.0f : 0.0f);
  t += std::clamp((on ? 1.0f : 0.0f) - t, -ImGui::GetIO().DeltaTime * 8.0f, ImGui::GetIO().DeltaTime * 8.0f);
  store->SetFloat(key, t);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec4 off_col = ImGui::ColorConvertU32ToFloat4(kOff);
  const ImVec4 on_col = ImGui::ColorConvertU32ToFloat4(hovered ? kGoldHover : kGold);
  const ImVec4 mix(off_col.x + (on_col.x - off_col.x) * t, off_col.y + (on_col.y - off_col.y) * t,
                   off_col.z + (on_col.z - off_col.z) * t, 1.0f);
  dl->AddRectFilled(p, p + size, ImGui::ColorConvertFloat4ToU32(mix), size.y * 0.5f);
  const float r = size.y * 0.5f - px(3);
  const ImVec2 c(p.x + px(3) + r + (size.x - size.y) * t, p.y + size.y * 0.5f);
  dl->AddCircleFilled(c, r, t > 0.5f ? kOnGold : kDim);
  return clicked;
}

// Short choice lists in a dark well; the selected segment is gold. width 0 = fit the labels.
int segmented(const std::vector<Choice>& choices, int current, float width) {
  const float h = px(34), pad = px(3);
  float natural = 0;
  for (const Choice& c : choices) natural += ImGui::CalcTextSize(c.label).x + px(24);
  const float inner = width > 0 ? width - pad * 2 : natural;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  dl->AddRectFilled(p, p + ImVec2(inner + pad * 2, h + pad * 2), kWell, px(8));
  dl->AddRect(p, p + ImVec2(inner + pad * 2, h + pad * 2), kWellLine, px(8), 0, px(1));
  int clicked = -1;
  float x = p.x + pad;
  for (size_t i = 0; i < choices.size(); ++i) {
    const ImVec2 ts = ImGui::CalcTextSize(choices[i].label);
    const float seg = width > 0 ? inner / float(choices.size()) : ts.x + px(24);
    const ImVec2 a(x, p.y + pad), b(x + seg, p.y + pad + h);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID(int(i));
    if (ImGui::InvisibleButton("seg", ImVec2(seg, h))) clicked = int(i);
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    const bool sel = int(i) == current;
    if (sel) dl->AddRectFilled(a, b, hovered ? kGoldHover : kGold, px(6));
    else if (hovered) dl->AddRectFilled(a, b, kHover, px(6));
    ImFont* f = sel ? g_font.semi : g_font.body;
    const ImVec2 fs = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, choices[i].label);
    dl->AddText(f, f->FontSize, ImVec2(std::floor((a.x + b.x - fs.x) * 0.5f), std::floor((a.y + b.y - fs.y) * 0.5f)),
                sel ? kOnGold : hovered ? kText : kDim, choices[i].label);
    x += seg;
  }
  ImGui::SetCursorScreenPos(p + ImVec2(0, h + pad * 2));
  ImGui::Dummy(ImVec2(inner + pad * 2, 0));
  return clicked;
}

float segmented_width(const std::vector<Choice>& choices) {
  float w = px(6);
  for (const Choice& c : choices) w += ImGui::CalcTextSize(c.label).x + px(24);
  return w;
}

// Thin track with a gold fill up to a round knob, the value printed to its right, steps of 0.05.
bool slider(const char* id, float* v, float lo, float hi, float width) {
  const float value_w = px(44), h = px(30);
  const float track_w = width - value_w;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(id, ImVec2(track_w, h));
  const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
  bool changed = false;
  const float knob_r = px(8), x0 = p.x + knob_r, x1 = p.x + track_w - knob_r;
  if (active) {
    const float f = std::clamp((ImGui::GetIO().MousePos.x - x0) / (x1 - x0), 0.0f, 1.0f);
    const float nv = std::round((lo + f * (hi - lo)) * 20.0f) / 20.0f;
    if (nv != *v) *v = nv, changed = true;
  }
  const float f = std::clamp((*v - lo) / (hi - lo), 0.0f, 1.0f);
  const float cy = p.y + h * 0.5f, kx = x0 + f * (x1 - x0);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(ImVec2(x0, cy - px(2)), ImVec2(x1, cy + px(2)), kOff, px(2));
  dl->AddRectFilled(ImVec2(x0, cy - px(2)), ImVec2(kx, cy + px(2)), kGold, px(2));
  dl->AddCircleFilled(ImVec2(kx, cy), knob_r + (hovered || active ? px(1) : 0.0f), IM_COL32(246, 215, 154, 255));
  char text[16];
  snprintf(text, sizeof(text), "%.2f", *v);
  const ImVec2 ts = ImGui::CalcTextSize(text);
  dl->AddText(ImVec2(p.x + width - ts.x, cy - ts.y * 0.5f), kDim, text);
  return changed;
}

// Rounded button: the primary one is solid gold with dark text, the others outlined.
bool button(const char* label, ImVec2 size, bool primary) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool r = ImGui::InvisibleButton(label, size);
  const bool hovered = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImFont* f = primary ? g_font.play : g_font.semi;
  const ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, label);
  const ImVec2 tp(std::floor(p.x + (size.x - ts.x) * 0.5f), std::floor(p.y + (size.y - ts.y) * 0.5f));
  const float rad = px(10);
  if (primary) {
    dl->AddRectFilled(p, p + size, held ? IM_COL32(214, 160, 60, 255) : hovered ? kGoldHover : kGold, rad);
    dl->AddText(f, f->FontSize, tp, kOnGold, label);
  } else {
    if (hovered || held) dl->AddRectFilled(p, p + size, held ? IM_COL32(60, 36, 20, 255) : kHover, rad);
    dl->AddRect(p, p + size, hovered ? kDim : kButtonLine, rad, 0, px(1));
    dl->AddText(f, f->FontSize, tp, kText, label);
  }
  return r;
}

std::wstring number(float v) {
  wchar_t b[32];
  swprintf_s(b, L"%.2f", v);
  std::wstring s = b;
  while (s.back() == L'0') s.pop_back();
  if (s.back() == L'.') s.pop_back();
  return s;
}

int choice_index(const Option& o) {
  for (size_t i = 0; i < o.choices.size(); ++i)
    if (_wcsicmp(o.value.c_str(), o.choices[i].value) == 0) return int(i);
  return -1;
}

void hover_help(ImVec2 a, ImVec2 b, const char* text) {
  if (!text || !*text || !ImGui::IsMouseHoveringRect(a, b) || !ImGui::IsWindowHovered()) return;
  ImGui::BeginTooltip();
  ImGui::PushTextWrapPos(px(320));
  ImGui::TextUnformatted(text);
  ImGui::PopTextWrapPos();
  ImGui::EndTooltip();
}

// The control of one option, right-aligned at the cursor's row; returns its width.
float control_width(const Option& o) {
  switch (o.kind) {
    case Kind::Toggle: return px(48);
    case Kind::Slider: return px(200);
    case Kind::Choice: return choice_index(o) >= 0 ? segmented_width(o.choices) : px(180);
    case Kind::List: return px(230);
  }
  return 0;
}

void control(Option& o, float width) {
  switch (o.kind) {
    case Kind::Toggle: {
      const bool on = o.value != L"0";
      if (toggle_switch("##t", on)) o.value = on ? L"0" : o.on_value;
      break;
    }
    case Kind::Slider: {
      float v = float(_wtof(o.value.c_str()));
      if (slider("##s", &v, o.min, o.max, width)) o.value = number(v);
      break;
    }
    case Kind::List: {
      const int cur = choice_index(o);
      const std::string custom = "Custom: " + utf8(o.value);
      ImGui::SetNextItemWidth(width);
      ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(12), px(8)));
      if (ImGui::BeginCombo("##l", cur >= 0 ? o.choices[size_t(cur)].label : custom.c_str())) {
        for (size_t i = 0; i < o.choices.size(); ++i)
          if (ImGui::Selectable(o.choices[i].label, int(i) == cur)) o.value = o.choices[i].value;
        ImGui::EndCombo();
      }
      ImGui::PopStyleVar();
      break;
    }
    case Kind::Choice: {
      const int cur = choice_index(o);
      if (cur >= 0) {
        if (const int i = segmented(o.choices, cur, width == control_width(o) ? 0 : width); i >= 0)
          o.value = o.choices[size_t(i)].value;
        break;
      }
      // A value set by hand in the INI stays selected and selectable.
      const std::string custom = "Custom: " + utf8(o.value);
      ImGui::SetNextItemWidth(width);
      if (ImGui::BeginCombo("##c", custom.c_str())) {
        for (size_t i = 0; i < o.choices.size(); ++i)
          if (ImGui::Selectable(o.choices[i].label, false)) o.value = o.choices[i].value;
        ImGui::Selectable(custom.c_str(), true);
        ImGui::EndCombo();
      }
      break;
    }
  }
}

// ---------------------------------------------------------------------------------------------
// Cards

constexpr float kRowH = 48;

// One row: label on the left (with the description under it when `describe`), control on the right.
// Without the description the help shows on hover.
void option_row(Option& o, float width, bool describe) {
  const ImVec2 pos = ImGui::GetCursorPos(), sp = ImGui::GetCursorScreenPos();
  const float cw = control_width(o);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  float h = px(kRowH);
  if (describe) {
    const float text_w = width - cw - px(24);
    const ImVec2 hs = g_font.note->CalcTextSizeA(g_font.note->FontSize, FLT_MAX, text_w, o.help);
    h = std::max(h, px(8) + g_font.semi->FontSize + px(2) + hs.y + px(8));
    dl->AddText(g_font.semi, g_font.semi->FontSize, ImVec2(sp.x, sp.y + px(8)), kText, o.label);
    dl->AddText(g_font.note, g_font.note->FontSize, ImVec2(sp.x, sp.y + px(10) + g_font.semi->FontSize), kDim, o.help,
                nullptr, text_w);
  } else {
    dl->AddText(ImVec2(sp.x, sp.y + (h - ImGui::GetFontSize()) * 0.5f), kText, o.label);
    hover_help(sp, sp + ImVec2(width - cw - px(8), h), o.help);
  }
  const float ch = o.kind == Kind::Toggle ? px(26) : px(40);
  ImGui::SetCursorPos(pos + ImVec2(width - cw, (h - ch) * 0.5f));
  ImGui::PushID(o.key);
  control(o, cw);
  ImGui::PopID();
  ImGui::SetCursorPos(pos + ImVec2(0, h));
  ImGui::Dummy(ImVec2(width, 0));
}

// The draw distance: label, a full-width choice and its explanation.
void wide_choice_row(Option& o, float width) {
  ImGui::TextUnformatted(o.label);
  ImGui::Dummy(ImVec2(0, px(2)));
  ImGui::PushID(o.key);
  control(o, width);
  ImGui::PopID();
  ImGui::Dummy(ImVec2(0, px(4)));
  ImGui::PushFont(g_font.note);
  ImGui::PushStyleColor(ImGuiCol_Text, kDim);
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
  ImGui::TextUnformatted(o.help);
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
  ImGui::PopFont();
}

// SSAO (on/off) and SsaoMode (method) as one Off / method row.
void ao_row(float width) {
  Option& on = *find(L"SSAO");
  Option& mode = *find(L"SsaoMode");
  std::vector<Choice> choices = {{"Off", L"0"}};
  choices.insert(choices.end(), mode.choices.begin(), mode.choices.end());
  int cur = 0;
  if (on.value != L"0") {
    cur = 1;  // a hand-set method outside the list shows as the first one
    for (size_t i = 0; i < mode.choices.size(); ++i)
      if (_wcsicmp(mode.value.c_str(), mode.choices[i].value) == 0) cur = int(i) + 1;
  }
  const ImVec2 pos = ImGui::GetCursorPos(), sp = ImGui::GetCursorScreenPos();
  const float h = px(kRowH), cw = segmented_width(choices);
  ImGui::GetWindowDrawList()->AddText(ImVec2(sp.x, sp.y + (h - ImGui::GetFontSize()) * 0.5f), kText,
                                      "Ambient occlusion");
  hover_help(sp, sp + ImVec2(width - cw - px(8), h),
             "Soft contact shadows in creases, corners and under objects. XeGTAO (Intel) is the intended look, HBAO+ "
             "(NVIDIA) is softer, GTAO is the built-in fallback.");
  ImGui::SetCursorPos(pos + ImVec2(width - cw, (h - px(40)) * 0.5f));
  ImGui::PushID("ao");
  if (const int i = segmented(choices, cur, 0); i >= 0 && i != cur) {
    on.value = i == 0 ? L"0" : on.on_value;
    if (i > 0) mode.value = choices[size_t(i)].value;
  }
  ImGui::PopID();
  ImGui::SetCursorPos(pos + ImVec2(0, h));
  ImGui::Dummy(ImVec2(width, 0));
}

void group_heading(const char* text) {
  ImGui::Dummy(ImVec2(0, px(6)));
  ImGui::PushFont(g_font.caps);
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kLilac), "%s", text);
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, px(2)));
}

enum class CardKind { Rows, Described, Wide, Lighting };

struct Card {
  const char* title;
  Section section;
  CardKind kind;
  bool full = false;  // spans both columns
  const char* more_title = nullptr;  // a second group in the same card, under its own subheading
  Section more = kScreen;
};

void card_body(const Card& c, float width) {
  if (c.kind == CardKind::Lighting) ao_row(width);
  for (Option& o : options()) {
    if (o.section != c.section || wcscmp(o.key, L"SSAO") == 0 || wcscmp(o.key, L"SsaoMode") == 0) continue;
    if (c.kind == CardKind::Wide) wide_choice_row(o, width);
    else option_row(o, width, c.kind == CardKind::Described);
  }
  if (!c.more_title) return;
  ImGui::Dummy(ImVec2(0, px(6)));
  group_heading(c.more_title);
  for (Option& o : options())
    if (o.section == c.more) option_row(o, width, false);
}

// Option groups in two columns (or full width) straight on the leather, like the Controls tab (user
// 2026-12-01: no card boxes); a row of groups is as tall as its tallest group.
void cards(const std::vector<Card>& list) {
  const float avail = ImGui::GetContentRegionAvail().x, gap = px(28);
  const float half = (avail - gap) * 0.5f;
  const ImVec2 origin = ImGui::GetCursorPos();
  float y = origin.y;
  for (size_t i = 0; i < list.size();) {
    const size_t n = list[i].full || i + 1 >= list.size() || list[i + 1].full ? 1 : 2;
    float row_h = 0;
    for (size_t k = 0; k < n; ++k) {
      const Card& c = list[i + k];
      const float w = n == 1 && c.full ? avail : half;
      ImGui::SetCursorPos(ImVec2(origin.x + float(k) * (half + gap), y));
      ImGui::BeginGroup();
      group_heading(c.title);
      card_body(c, w);
      ImGui::EndGroup();
      row_h = std::max(row_h, ImGui::GetCursorPosY() - y);
    }
    y += row_h + px(10);
    i += n;
  }
  ImGui::SetCursorPos(ImVec2(origin.x, y));
  ImGui::Dummy(ImVec2(avail, px(4)));
}

// ---------------------------------------------------------------------------------------------
// Views

void open(const std::wstring& target) {
  ShellExecuteW(g_hwnd, L"open", target.c_str(), nullptr, g_dir.c_str(), SW_SHOWNORMAL);
}

// Clickable text that opens a URL or file.
void link(const char* text, const std::wstring& target, ImFont* font) {
  ImGui::PushFont(font);
  const ImVec2 p = ImGui::GetCursorScreenPos(), ts = ImGui::CalcTextSize(text);
  if (ImGui::InvisibleButton(text, ts)) open(target);
  const bool hovered = ImGui::IsItemHovered();
  if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddText(p, hovered ? kGoldHover : kGold, text);
  if (hovered) dl->AddLine(ImVec2(p.x, p.y + ts.y), ImVec2(p.x + ts.x, p.y + ts.y), kGoldHover);
  ImGui::PopFont();
}

void paragraph(const char* text, ImU32 color = kDim) {
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextUnformatted(text);
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
}

void view_display() {
  cards({{"SCREEN", kScreen, CardKind::Rows},
         {"DRAW DISTANCE", kDistance, CardKind::Wide},
         {"ANTI-ALIASING", kAntiAliasing, CardKind::Rows},
         {"TEXTURES AND SHARPNESS", kTextures, CardKind::Rows}});
}

void view_effects() {
  cards({{"LIGHTING", kLighting, CardKind::Lighting},
         {"WATER", kWater, CardKind::Rows, false, "BOOKS AND MAP", kBooks}});
  ImGui::PushFont(g_font.note);
  paragraph("Hover an effect for what it does. Effect strengths are in u9revival.ini.");
  ImGui::PopFont();
}

void key_status(std::string text, bool ok = false) {
  g_key_status = std::move(text);
  g_key_status_at = ImGui::GetTime();
  g_key_ok = ok;
}

// Zip of what a bug report needs (log, boot log, INIs, keymap, the newest crash dump; never the large
// memory snapshots), made with the tar.exe that ships with Windows 10/11, next to u9.exe.
void problem_report() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  wchar_t name[64];
  swprintf_s(name, L"u9revival_report_%04u%02u%02u_%02u%02u%02u.zip", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
             st.wSecond);
  std::wstring args = L"tar.exe -a -c -f \"" + std::wstring(name) + L"\"";
  int n = 0;
  for (const wchar_t* f : {L"u9revival.log", L"u9revival_boot.log", L"u9revival.ini", L"Options.ini", L"u9revival.kmp"})
    if (exists(g_dir + f)) args += L" \"" + std::wstring(f) + L"\"", ++n;
  // Newest crash minidump (u9revival_YYYYMMDD_HHMMSS.dmp; snapshots are u9revival_snap_*).
  WIN32_FIND_DATAW fd;
  std::wstring newest;
  FILETIME newest_t{};
  if (HANDLE h = FindFirstFileW((g_dir + L"u9revival_2*.dmp").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
    do {
      if (CompareFileTime(&fd.ftLastWriteTime, &newest_t) > 0 && fd.nFileSizeHigh == 0 && fd.nFileSizeLow < (64u << 20))
        newest = fd.cFileName, newest_t = fd.ftLastWriteTime;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  if (!newest.empty()) args += L" \"" + newest + L"\"", ++n;
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  DWORD code = 1;
  if (n && CreateProcessW(nullptr, args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, g_dir.c_str(), &si,
                         &pi)) {
    if (WaitForSingleObject(pi.hProcess, 30000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
  const std::wstring zip = g_dir + name;
  if (code != 0 || !exists(zip)) {
    key_status("Could not create the problem report.");
    return;
  }
  key_status(utf8(name) + " created in the game folder.", true);
  ShellExecuteW(g_hwnd, L"open", L"explorer.exe", (L"/select,\"" + zip + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}

// u9revival\shader_cache holds compiled shaders (glide2x shader_cache.cpp); the next start rebuilds them.
void clear_shader_cache() {
  const std::wstring dir = g_dir + L"u9revival\\shader_cache\\";
  WIN32_FIND_DATAW fd;
  int n = 0;
  if (HANDLE h = FindFirstFileW((dir + L"*.cso").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
    do n += DeleteFileW((dir + fd.cFileName).c_str()) ? 1 : 0;
    while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  key_status(std::to_string(n) + " cached shaders deleted; the next start compiles them again.", true);
}

void key_captured(UINT vk, bool extended) {
  if (vk == VK_ESCAPE) {
    g_capture = nullptr;
    return;
  }
  const bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0, alt = GetKeyState(VK_MENU) < 0;
  if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) return;  // wait for the key itself
  keys::Command& c = *g_capture;
  g_capture = nullptr;
  int code = keys::from_message(vk, extended, shift, ctrl, alt);
  if (!code) {
    key_status("The game cannot use that key.");
    return;
  }
  if (c.held || c.kind == keys::kBeltSlot) code &= ~(keys::kShift | keys::kCtrl | keys::kAlt);
  const std::string reason = keys::blocked(c, code);
  if (!reason.empty()) {
    key_status(reason);
    return;
  }
  const char* from = keys::assign(c, g_capture_slot, code);
  key_status(from ? keys::display(code) + " moved from " + from + "." : "");
}

void key_row(keys::Command& c, float width) {
  const float h = px(34), slot_w = px(112), label_w = width - 2 * slot_w - px(8);
  const int slots = keys::slots(c);
  const ImVec2 start = ImGui::GetCursorPos();
  ImGui::PushID(c.id);
  ImGui::SetCursorPos(ImVec2(start.x, start.y + (h - ImGui::GetTextLineHeight()) * 0.5f));
  std::array<int, 2> a = c.keys, b = c.defaults;
  std::sort(a.begin(), a.end());
  std::sort(b.begin(), b.end());
  ImGui::TextUnformatted(c.label);
  if (a != b) {
    ImGui::SameLine(0, px(6));
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kGold), "*");
  }
  const ImVec2 wp = ImGui::GetWindowPos() - ImVec2(ImGui::GetScrollX(), ImGui::GetScrollY());
  hover_help(wp + start, wp + start + ImVec2(label_w, h), c.help);
  for (int s = 0; s < slots; ++s) {
    ImGui::SetCursorPos(ImVec2(start.x + label_w + px(8) + (s + 2 - slots) * slot_w, start.y + px(2)));
    const bool capturing = g_capture == &c && g_capture_slot == s;
    const int code = c.keys[size_t(s)];
    const std::string text = capturing ? "Press a key..." : code ? keys::display(code) : "-";
    // A key that also fires something else (e.g. a hand-edited INI or the stock Pause binding).
    const std::string clash = code && !capturing ? keys::blocked(c, code) : std::string();
    ImGui::PushStyleColor(ImGuiCol_Button, capturing ? kGold : kWell);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, capturing ? kGoldHover : IM_COL32(52, 31, 18, 255));
    ImGui::PushStyleColor(ImGuiCol_Text, capturing ? kOnGold : !clash.empty() ? kWarn : code ? kText : kDim);
    ImGui::PushID(s);
    const bool clicked = ImGui::Button(text.c_str(), ImVec2(slot_w - px(6), h - px(4)));
    if (!clash.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", clash.c_str());
    if (clicked) {
      g_capture = capturing ? nullptr : &c;
      g_capture_slot = s;
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && code) {
      c.keys[size_t(s)] = 0;
      if (!c.keys[0]) std::swap(c.keys[0], c.keys[1]);
      g_capture = nullptr;
    }
    ImGui::PopID();
    ImGui::PopStyleColor(3);
  }
  ImGui::PopID();
  ImGui::SetCursorPos(ImVec2(start.x, start.y + h + px(2)));
}

void key_group(const char* title, keys::Group g, float width) {
  group_heading(title);
  for (keys::Command& c : keys::commands())
    if (c.group == g) key_row(c, width);
}

void view_controls() {
  ImGui::PushFont(g_font.note);
  paragraph("Click a key, then press the new one (with Ctrl, Alt or Shift if wanted; Esc cancels). Right-click a key "
            "to clear it. Mouse buttons are fixed by the game: right button moves, left button uses or attacks. "
            "Game keys are saved to u9revival.kmp (the game's own keymap files are not changed); belt slot keys and "
            "U9 Revival hotkeys to u9revival.ini. A key in red also triggers something else: hover it.");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, px(4)));
  const float gap = px(28), col = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
  const ImVec2 top = ImGui::GetCursorPos();
  ImGui::BeginGroup();
  key_group("MOVEMENT", keys::kMovement, col);
  key_group("ACTIONS & COMBAT", keys::kActions, col);
  key_group("CAMERA & INTERFACE", keys::kCamera, col);
  ImGui::EndGroup();
  const float left_end = ImGui::GetCursorPosY();
  ImGui::SetCursorPos(ImVec2(top.x + col + gap, top.y));
  ImGui::BeginGroup();
  key_group("BOOKS & SAVES", keys::kBooks, col);
  key_group("BELT SLOTS", keys::kBelt, col);
  key_group("U9 REVIVAL HOTKEYS", keys::kRevival, col);
  ImGui::EndGroup();
  ImGui::SetCursorPos(ImVec2(top.x, std::max(left_end, ImGui::GetCursorPosY()) + px(10)));
  if (button("Restore default keys", ImVec2(px(200), px(36)), false)) {
    keys::reset();
    g_capture = nullptr;
  }
  if (g_capture && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered()) g_capture = nullptr;
}

void view_about() {
  paragraph("U9 Revival replaces the game's Glide renderer with a Direct3D 11 renderer and fixes engine bugs and "
            "stalls in memory: widescreen, modern anti-aliasing, ambient occlusion, global illumination, real "
            "shadows, reflections, new water and a long draw distance. No game file is modified on disk; "
            "removing the files restores the original game.",
            kText);
  ImGui::Dummy(ImVec2(0, px(4)));
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kDim), "Version " U9R_VERSION);
  ImGui::SameLine(0, px(18));
  const std::string url = utf8(kProjectUrl).substr(8);  // shown without "https://"
  link(url.c_str(), kProjectUrl, g_font.body);

  group_heading("HOTKEYS IN GAME (CHANGE THEM ON THE CONTROLS TAB)");
  if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_PadOuterX)) {
    ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, px(140));
    ImGui::TableSetupColumn("a", ImGuiTableColumnFlags_WidthStretch);
    for (const keys::Command& k : keys::commands()) {
      if (k.kind != keys::kHotkey) continue;
      ImGui::TableNextRow(0, px(28));
      ImGui::TableNextColumn();
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + px(4));
      ImGui::PushFont(g_font.semi);
      const std::string name = k.keys[0] ? keys::display(k.keys[0]) : "-";
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kGold), "%s", name.c_str());
      ImGui::PopFont();
      ImGui::TableNextColumn();
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + px(4));
      ImGui::TextUnformatted(k.help);
    }
    ImGui::EndTable();
  }

  group_heading("FILES");
  ImGui::PushFont(g_font.note);
  paragraph("Every other setting (effect strengths, water, mouse and movement options) is in u9revival.ini, with a comment "
            "on each.");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, px(4)));
  if (button("Advanced settings", ImVec2(px(180), px(36)), false)) open(g_ini);
  ImGui::SameLine();
  if (button("Open game folder", ImVec2(px(180), px(36)), false)) open(g_dir);
  ImGui::SameLine();
  if (button("Open last log", ImVec2(px(180), px(36)), false)) open(g_dir + L"u9revival.log");
  ImGui::SameLine();
  if (button("Reset to defaults", ImVec2(px(180), px(36)), false)) reset_to_release();
  if (button("Problem report", ImVec2(px(180), px(36)), false)) problem_report();
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Zips the log, settings and the newest crash dump in the game folder, to attach to a bug report.");
  ImGui::SameLine();
  if (button("Clear shader cache", ImVec2(px(180), px(36)), false)) clear_shader_cache();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Only needed if graphics look wrong after an update.");
  ImGui::Dummy(ImVec2(0, px(10)));

  ImGui::PushFont(g_font.note);
  paragraph("Uses NVIDIA HBAO+, Intel XeGTAO, MinHook by Tsuda Kageyu and Dear ImGui by Omar Cornut; their licenses "
            "ship in the licenses folder. Includes the Ultima IX patch 1.19h by the Forgotten World team. Ultima and "
            "Ultima IX: Ascension are trademarks of Electronic Arts. U9 Revival is a fan project, not affiliated with or "
            "endorsed by Electronic Arts.");
  ImGui::PopFont();
}

// ---------------------------------------------------------------------------------------------
// Frame

enum class Action { None, Play };

Action frame() {
  ImGuiIO& io = ImGui::GetIO();
  const float W = io.DisplaySize.x, H = io.DisplaySize.y;
  Action action = Action::None;
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(io.DisplaySize);
  ImGui::Begin("root", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
  ImDrawList* dl = ImGui::GetWindowDrawList();

  // Leather background, darker top bar and footer with a rule, the flat gold title.
  const float top = px(kTop), foot = px(kFooter);
  ensure_art(int(W), int(H));
  if (g_bg_srv) dl->AddImage(ImTextureID(g_bg_srv), ImVec2(0, 0), ImVec2(W, H));
  dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, top), kBar);
  dl->AddLine(ImVec2(0, top - px(1)), ImVec2(W, top - px(1)), kRule, px(1));
  dl->AddRectFilled(ImVec2(0, H - foot), ImVec2(W, H), kBar);
  dl->AddLine(ImVec2(0, H - foot), ImVec2(W, H - foot), kRule, px(1));
  float x = px(kPad);
  if (g_title_srv) {
    const ImVec2 tp(std::floor(x), std::floor((top - float(g_title_h)) * 0.5f));
    dl->AddImage(ImTextureID(g_title_srv), tp, tp + ImVec2(float(g_title_w), float(g_title_h)));
    x += float(g_title_w) + px(28);
  }

  // Tabs in the top bar: text, the active one underlined in gold.
  const char* tabs[] = {"Display", "Effects", "Controls", "About"};
  for (int i = 0; i < kPages; ++i) {
    ImFont* f = g_page == i ? g_font.semi : g_font.body;
    const ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, tabs[i]);
    const ImVec2 p(x, 0), size(ts.x + px(28), top);
    ImGui::SetCursorScreenPos(p);
    ImGui::PushID(i);
    if (ImGui::InvisibleButton("tab", size)) g_page = i;
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    const bool sel = g_page == i;
    dl->AddText(f, f->FontSize, ImVec2(std::floor(p.x + px(14)), std::floor((top - ts.y) * 0.5f)),
                sel || hovered ? kText : kDim, tabs[i]);
    if (sel) dl->AddRectFilled(ImVec2(p.x + px(10), top - px(3)), ImVec2(p.x + size.x - px(10), top - px(1)), kGold);
    x += size.x;
  }
  if (g_page != kControlsPage) g_capture = nullptr;

  // Page (scrolls if the window is shorter than its content).
  ImGui::SetCursorPos(ImVec2(0, top));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(kPad), px(20)));
  ImGui::BeginChild("page", ImVec2(W, H - top - foot), ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PopStyleVar();
  switch (g_page) {
    case 0: view_display(); break;
    case 1: view_effects(); break;
    case kControlsPage: view_controls(); break;
    default: view_about(); break;
  }
  ImGui::Dummy(ImVec2(0, px(8)));
  ImGui::EndChild();

  // Footer: installation status, project link, messages; Save and Play.
  const float fy = H - foot, bh = px(46), by = fy + (foot - bh) * 0.5f;
  ImGui::PushFont(g_font.note);
  const float ty = fy + (foot - ImGui::GetFontSize()) * 0.5f;
  ImGui::SetCursorPos(ImVec2(px(kPad), ty));
  if (g_missing.empty()) {
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kOk), "Installation OK");
  } else {
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kWarn), "Missing files (hover)");
    if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();
      ImGui::PushTextWrapPos(px(460));
      for (const Missing& m : g_missing) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kGold), "%s", utf8(m.file).c_str());
        ImGui::TextUnformatted(m.fix);
      }
      ImGui::PopTextWrapPos();
      ImGui::EndTooltip();
    }
    if (nglide_restorable()) {
      ImGui::SameLine(0, px(10));
      if (button("Fix", ImVec2(px(60), ImGui::GetFontSize() + px(8)), false)) {
        const bool ok = CopyFileW((g_dir + L"u9r_backup\\glide2x.dll").c_str(), (g_dir + L"glide2x_nglide.dll").c_str(), TRUE);
        check_install();
        key_status(ok ? "glide2x_nglide.dll restored from u9r_backup." : "Could not copy glide2x_nglide.dll.", ok);
      }
    }
  }
  ImGui::SameLine(0, px(18));
  const std::string url = utf8(kProjectUrl).substr(8);
  link(url.c_str(), kProjectUrl, g_font.note);
  ImGui::SameLine(0, px(18));
  // Key messages show here, not on the page, so they stay visible with the page scrolled.
  if (!g_key_status.empty() && ImGui::GetTime() - g_key_status_at < 6.0)
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(g_key_ok ? kOk : kWarn), "%s", g_key_status.c_str());
  else if (dirty() || keys::dirty())
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kGold), "Unsaved changes");
  else if (ImGui::GetTime() - g_saved_at < 2.5)
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kDim), "Saved");
  ImGui::PopFont();
  const float play_w = px(170), save_w = px(110);
  ImGui::SetCursorPos(ImVec2(W - px(kPad) - play_w - px(10) - save_w, by));
  if (button("Save", ImVec2(save_w, bh), false)) {
    save(g_ini);
    if (!keys::save()) key_status("Could not write u9revival.kmp or Options.ini.");
    g_saved_at = ImGui::GetTime();
  }
  ImGui::SetCursorPos(ImVec2(W - px(kPad) - play_w, by));  // not SameLine: the footer text line shifts it
  if (button("Play", ImVec2(play_w, bh), true)) action = Action::Play;

  ImGui::End();
  return action;
}

// ---------------------------------------------------------------------------------------------
// Starting the game

bool read_file(const std::wstring& path, std::vector<uint8_t>& out) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size{};
  bool ok = GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < (64 << 20);
  if (ok) {
    out.resize(size_t(size.QuadPart));
    DWORD got = 0;
    ok = ReadFile(f, out.data(), DWORD(out.size()), &got, nullptr) && got == out.size();
  }
  CloseHandle(f);
  return ok;
}

// u9.exe is not large-address-aware: 2 GB of address space. The GOG ddraw.dll wrapper keeps 256 MB
// after its first use, and on top of the renderer a movie's primary surface then fails and dshow.dll
// crashes on the null surface (RE_NOTES "Movie crash cause"). The original stays untouched (Steam file
// checks); the copy differs only in the LAA flag and the PE checksum, and is rebuilt when u9.exe changes.
// Appends a section holding a copy of the import directory plus an import of u9revival_boot.dll
// (ordinal 1), so the loader maps that DLL before the game's code runs: the game reads static\*.flx
// in world init 0x496300, before it loads glide2x.dll (RE_NOTES "Data file paths"). The old
// descriptors keep pointing at their own thunks. Raw data goes after everything in the file (u9.exe
// ends with an overlay and a certificate, both left in place).
bool add_boot_import(std::vector<uint8_t>& exe, DWORD pe) {
  auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(&exe[pe]);
  IMAGE_OPTIONAL_HEADER32& opt = nt->OptionalHeader;
  auto* sections = IMAGE_FIRST_SECTION(nt);
  const WORD count = nt->FileHeader.NumberOfSections;
  const size_t table_end = size_t(reinterpret_cast<uint8_t*>(sections + count + 1) - exe.data());
  if (table_end > opt.SizeOfHeaders || opt.FileAlignment == 0 || opt.SectionAlignment == 0) return false;
  IMAGE_DATA_DIRECTORY& imports = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_BOUND_IMPORT].VirtualAddress) return false;
  // Old descriptors, located through the section that contains them.
  const IMAGE_IMPORT_DESCRIPTOR* old = nullptr;
  for (WORD i = 0; i < count; ++i) {
    const auto& s = sections[i];
    if (imports.VirtualAddress >= s.VirtualAddress && imports.VirtualAddress < s.VirtualAddress + s.SizeOfRawData) {
      const size_t off = s.PointerToRawData + imports.VirtualAddress - s.VirtualAddress;
      if (off + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= exe.size())
        old = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(&exe[off]);
    }
  }
  if (!old) return false;
  size_t n_old = 0;
  while (old[n_old].Name) ++n_old;
  constexpr char kDll[] = "u9revival_boot.dll";
  const DWORD rva = (opt.SizeOfImage + opt.SectionAlignment - 1) & ~(opt.SectionAlignment - 1);
  const DWORD desc_size = DWORD((n_old + 2) * sizeof(IMAGE_IMPORT_DESCRIPTOR));
  const DWORD ilt = desc_size, iat = ilt + 8, name = iat + 8, used = name + sizeof(kDll);
  std::vector<uint8_t> data((used + opt.FileAlignment - 1) & ~(opt.FileAlignment - 1), 0);
  std::memcpy(data.data(), old, n_old * sizeof(IMAGE_IMPORT_DESCRIPTOR));
  auto* ours = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(&data[n_old * sizeof(IMAGE_IMPORT_DESCRIPTOR)]);
  ours->OriginalFirstThunk = rva + ilt;
  ours->Name = rva + name;
  ours->FirstThunk = rva + iat;
  *reinterpret_cast<DWORD*>(&data[ilt]) = IMAGE_ORDINAL_FLAG32 | 1;
  *reinterpret_cast<DWORD*>(&data[iat]) = IMAGE_ORDINAL_FLAG32 | 1;
  std::memcpy(&data[name], kDll, sizeof(kDll));
  const size_t raw = (exe.size() + opt.FileAlignment - 1) & ~size_t(opt.FileAlignment - 1);
  IMAGE_SECTION_HEADER& s = sections[count];
  std::memset(&s, 0, sizeof(s));
  std::memcpy(s.Name, ".u9rboot", 8);
  s.Misc.VirtualSize = used;
  s.VirtualAddress = rva;
  s.SizeOfRawData = DWORD(data.size());
  s.PointerToRawData = DWORD(raw);
  // Writable: the loader fills our IAT entry.
  s.Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;
  nt->FileHeader.NumberOfSections = count + 1;
  opt.SizeOfImage = rva + ((used + opt.SectionAlignment - 1) & ~(opt.SectionAlignment - 1));
  opt.SizeOfInitializedData += DWORD(data.size());
  imports.VirtualAddress = rva;
  imports.Size = desc_size;
  exe.resize(raw, 0);  // Invalidates nt: write the section data last.
  exe.insert(exe.end(), data.begin(), data.end());
  return true;
}

bool make_laa_copy(const std::wstring& src, const std::wstring& dst, bool boot) {
  std::vector<uint8_t> exe;
  if (!read_file(src, exe) || exe.size() < 0x400) return false;
  const DWORD pe = *reinterpret_cast<const DWORD*>(&exe[0x3c]);
  if (pe + sizeof(IMAGE_NT_HEADERS32) > exe.size() || *reinterpret_cast<const DWORD*>(&exe[pe]) != IMAGE_NT_SIGNATURE)
    return false;
  reinterpret_cast<IMAGE_NT_HEADERS32*>(&exe[pe])->FileHeader.Characteristics |= IMAGE_FILE_LARGE_ADDRESS_AWARE;
  if (boot && !add_boot_import(exe, pe)) return false;
  auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(&exe[pe]);
  // Standard PE checksum: 16-bit one's-complement sum of the file with the checksum field as zero, plus the size.
  nt->OptionalHeader.CheckSum = 0;
  uint64_t sum = 0;
  for (size_t i = 0; i + 1 < exe.size(); i += 2) {
    sum += uint16_t(exe[i] | (exe[i + 1] << 8));
    sum = (sum & 0xffff) + (sum >> 16);
  }
  if (exe.size() & 1) sum += exe.back(), sum = (sum & 0xffff) + (sum >> 16);
  nt->OptionalHeader.CheckSum = DWORD(((sum & 0xffff) + (sum >> 16)) & 0xffff) + DWORD(exe.size());
  std::vector<uint8_t> current;
  if (read_file(dst, current) && current == exe) return true;
  const std::wstring tmp = dst + L".tmp";
  HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD put = 0;
  const bool ok = WriteFile(f, exe.data(), DWORD(exe.size()), &put, nullptr) && put == exe.size();
  CloseHandle(f);
  if (!ok || !MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(tmp.c_str());
    return false;
  }
  return true;
}

// u9_laa.exe, with the boot DLL import when u9revival_boot.dll is next to the game (without the DLL
// the import would stop u9_laa.exe from starting at all).
bool make_game_copy() {
  const std::wstring src = g_dir + L"u9.exe", dst = g_dir + L"u9_laa.exe";
  const bool boot = GetFileAttributesW((g_dir + L"u9revival_boot.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
  return make_laa_copy(src, dst, boot) || (boot && make_laa_copy(src, dst, false));
}

HANDLE start_game() {
  save(g_ini);
  if (!keys::save())
    MessageBoxW(g_hwnd, L"Could not write the key settings (u9revival.kmp / Options.ini).", L"U9 Revival",
                MB_OK | MB_ICONWARNING);
  // Options.ini [Game] Game Rasterizer: 2 = Direct3D, 3 = Glide (the renderer U9 Revival replaces).
  WritePrivateProfileStringW(L"Game", L"Game Rasterizer", L"3", g_options.c_str());
  std::wstring exe = g_dir + L"u9_laa.exe";
  if (!make_game_copy()) {
    MessageBoxW(g_hwnd,
                L"Could not create u9_laa.exe (the large-address-aware copy of u9.exe). Starting u9.exe instead: "
                L"movies may crash after long sessions.",
                L"U9 Revival", MB_OK | MB_ICONWARNING);
    exe = g_dir + L"u9.exe";
  }
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  std::wstring cmd = L"\"" + exe + L"\"";
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_dir.c_str(), &si, &pi)) {
    MessageBoxW(g_hwnd, L"Could not start the game.", L"U9 Revival", MB_OK | MB_ICONERROR);
    return nullptr;
  }
  CloseHandle(pi.hThread);
  AllowSetForegroundWindow(pi.dwProcessId);
  return pi.hProcess;
}

struct FindWindowOf {
  DWORD pid;
  HWND found;
};

// Hiding the launcher before the game has a window hands the foreground to whatever window is behind
// it, and the game's window then opens unfocused (Windows' foreground lock). Stay visible until the
// game's first visible top-level window exists and give it the foreground while we still hold it.
void focus_game(HANDLE game) {
  const DWORD pid = GetProcessId(game);
  for (int i = 0; i < 600 && WaitForSingleObject(game, 0) == WAIT_TIMEOUT; ++i) {
    FindWindowOf f{pid, nullptr};
    EnumWindows(
        [](HWND w, LPARAM lp) -> BOOL {
          auto* f = reinterpret_cast<FindWindowOf*>(lp);
          DWORD owner = 0;
          GetWindowThreadProcessId(w, &owner);
          if (owner != f->pid || !IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
          f->found = w;
          return FALSE;
        },
        reinterpret_cast<LPARAM>(&f));
    if (f.found) {
      SetForegroundWindow(f.found);
      return;
    }
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    Sleep(100);
  }
}

LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  if (g_capture && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)) {
    key_captured(UINT(wp), (lp >> 24) & 1);  // lParam bit 24: extended key (arrows vs numpad)
    return 0;
  }
  if (ImGui_ImplWin32_WndProcHandler(w, msg, wp, lp)) return 1;
  switch (msg) {
    case WM_ERASEBKGND:
      return 1;  // every frame covers the whole client area
    case WM_SIZE:
      if (wp != SIZE_MINIMIZED) g_resize_w = LOWORD(lp), g_resize_h = HIWORD(lp);
      return 0;
    case WM_DPICHANGED: {
      g_pending_dpi = HIWORD(wp);
      const RECT* r = reinterpret_cast<const RECT*>(lp);
      SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_SYSCOMMAND:
      if ((wp & 0xfff0) == SC_KEYMENU) return 0;  // Alt would open the (absent) window menu
      break;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(w, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdline, int show) {
  // --page=N opens on tab N (used to check the layout without clicking through it).
  if (const wchar_t* pg = wcsstr(cmdline, L"--page=")) g_page = std::clamp(_wtoi(pg + 7), 0, kPages - 1);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  g_dir = path;
  g_dir.resize(g_dir.find_last_of(L'\\') + 1);
  g_ini = g_dir + L"u9revival.ini";
  g_options = g_dir + L"Options.ini";
  if (GetFileAttributesW((g_dir + L"u9.exe").c_str()) == INVALID_FILE_ATTRIBUTES) {
    MessageBoxW(nullptr, L"Place U9Revival.exe in the Ultima IX folder, next to u9.exe.", L"U9 Revival",
                MB_OK | MB_ICONERROR);
    return 1;
  }
  // --make-laa: only write u9_laa.exe (tools check the generated executable without starting the game).
  if (wcsstr(cmdline, L"--make-laa")) return make_game_copy() ? 0 : 1;
  // One-time migration from the pre-rename name (U9Remaster); fails harmlessly once done.
  MoveFileW((g_dir + L"u9remaster.ini").c_str(), g_ini.c_str());
  // The commented default INI ships inside u9revival\ so that extracting an update never overwrites the
  // user's settings; it is copied only when there is no u9revival.ini yet.
  CopyFileW((g_dir + L"u9revival\\u9revival.default.ini").c_str(), g_ini.c_str(), TRUE);
  load(g_ini);
  {  // The game window goes borderless on the primary monitor (renderer.cpp create_targets).
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
    set_screen_size(int(mi.rcMonitor.right - mi.rcMonitor.left), int(mi.rcMonitor.bottom - mi.rcMonitor.top));
  }
  const std::string installed = install_renderer();
  if (!installed.empty() && installed[0] == '!') {
    const std::wstring text = std::wstring(installed.begin() + 1, installed.end());
    MessageBoxW(nullptr, text.c_str(), L"U9 Revival", MB_OK | MB_ICONWARNING);
  } else if (!installed.empty()) {
    g_key_status = installed;  // footer message; ImGui's clock starts at 0 when the window opens
    g_key_status_at = 0.0;
    g_key_ok = true;
  }
  check_install();
  keys::load(g_dir, g_options, g_ini);

  WNDCLASSEXW wc{sizeof(wc)};
  wc.lpfnWndProc = proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = CreateSolidBrush(RGB(17, 19, 25));
  wc.lpszClassName = L"U9Revival";
  // launcher.rc icon 1 (tools/make_icon.py); the small one picks the 16/24 px frames.
  wc.hIcon = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                           GetSystemMetrics(SM_CYICON), 0));
  wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                             GetSystemMetrics(SM_CYSMICON), 0));
  RegisterClassExW(&wc);

  // Size for the monitor the window opens on (the primary one), centered in its work area.
  const UINT dpi = GetDpiForSystem();
  g_scale = float(dpi) / 96.0f;
  const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  RECT r{0, 0, LONG(px(kWidth)), LONG(px(kHeight))};
  AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
  RECT work{};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  // Never taller than the work area (small screens): the page then scrolls.
  const int ww = r.right - r.left, wh = std::min<int>(r.bottom - r.top, work.bottom - work.top);
  g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"U9 Revival", style, work.left + (work.right - work.left - ww) / 2,
                           work.top + std::max(0L, (work.bottom - work.top - wh) / 2), ww, wh, nullptr, nullptr, inst,
                           nullptr);
  const BOOL dark = TRUE;
  DwmSetWindowAttribute(g_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
  const COLORREF caption = RGB(9, 12, 30);
  DwmSetWindowAttribute(g_hwnd, 35 /* DWMWA_CAPTION_COLOR, Windows 11 */, &caption, sizeof(caption));

  if (!create_device(g_hwnd)) {
    MessageBoxW(nullptr, L"Direct3D 11 is not available.", L"U9 Revival", MB_OK | MB_ICONERROR);
    return 1;
  }
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.LogFilename = nullptr;
  ImGui_ImplWin32_Init(g_hwnd);
  ImGui_ImplDX11_Init(g_device, g_ctx);
  apply_dpi(GetDpiForWindow(g_hwnd));
  ShowWindow(g_hwnd, show);
  UpdateWindow(g_hwnd);

  HANDLE game = nullptr;
  bool running = true;
  while (running) {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&m);
      DispatchMessageW(&m);
      if (m.message == WM_QUIT) running = false;
    }
    if (!running) break;
    if (IsIconic(g_hwnd)) {
      WaitMessage();
      continue;
    }
    if (GetForegroundWindow() != g_hwnd) MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
    if (g_resize_w && g_resize_h) {
      if (g_resize_w != g_target_w || g_resize_h != g_target_h) create_targets(g_resize_w, g_resize_h);
      g_resize_w = g_resize_h = 0;
    }
    if (g_pending_dpi) {
      apply_dpi(g_pending_dpi);
      g_pending_dpi = 0;
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    const Action action = frame();
    ImGui::Render();
    const float clear[4] = {17 / 255.0f, 19 / 255.0f, 25 / 255.0f, 1.0f};
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_ctx->ClearRenderTargetView(g_rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    present();
    if (action == Action::Play && (game = start_game()) != nullptr) running = false;
  }

  ImGui_ImplDX11_Shutdown();
  ImGui_ImplWin32_Shutdown();
  ImGui::DestroyContext();
  destroy_device();
  if (game) {
    // Stay alive (hidden, GPU resources released) until the game exits: Steam counts play time and
    // keeps "playing" while the process it started runs.
    focus_game(game);
    ShowWindow(g_hwnd, SW_HIDE);
    WaitForSingleObject(game, INFINITE);
    CloseHandle(game);
  }
  DestroyWindow(g_hwnd);
  return 0;
}
