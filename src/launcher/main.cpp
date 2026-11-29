// U9Launcher: edits the main u9remaster.ini options, makes sure Options.ini selects the Glide
// rasterizer and starts u9.exe. Lives next to u9.exe. WritePrivateProfileString edits single keys in
// place, so the comments of u9remaster.ini survive.
#include <windows.h>

#include <string>
#include <vector>

namespace {

constexpr int kSaveId = 100;  // IDOK and IDCANCEL are 1 and 2

std::wstring g_dir, g_ini, g_options;
HFONT g_font = nullptr;
int g_dpi = 96;

struct Choice {
  const wchar_t* label;
  const wchar_t* value;
};

struct ComboOption {
  const wchar_t* title;
  const wchar_t* section;
  const wchar_t* key;
  std::vector<Choice> choices;
  HWND combo = nullptr;
};

struct CheckOption {
  const wchar_t* title;
  const wchar_t* section;
  const wchar_t* key;
  HWND box = nullptr;
};

std::vector<ComboOption> g_combos = {
    {L"Graphics preset", L"Post", L"Preset",
     {{L"High (release look)", L"High"}, {L"Medium", L"Medium"}, {L"Low", L"Low"}, {L"Custom (INI values)", L"Custom"}}},
    {L"Draw distance", L"World", L"DrawDistance",
     {{L"Original game", L"0"}, {L"Long (5000)", L"5000"}, {L"Very long (8000, release)", L"8000"}, {L"Extreme (12000)", L"12000"}}},
    {L"Anti-aliasing (MSAA)", L"Graphics", L"MSAA", {{L"Off", L"1"}, {L"2x", L"2"}, {L"4x (release)", L"4"}, {L"8x", L"8"}}},
    {L"Supersampling", L"Graphics", L"InternalScale", {{L"Off (release)", L"1"}, {L"2x (heavy)", L"2"}}},
    {L"Texture filter", L"Graphics", L"WorldFilter",
     {{L"Sharp pixels (release)", L"sharp"}, {L"Game default", L"game"}, {L"Bilinear", L"bilinear"}, {L"Anisotropic", L"anisotropic"}}},
};

std::vector<CheckOption> g_checks = {
    {L"Temporal anti-aliasing (TAA)", L"Graphics", L"Taa"},
    {L"Diagonal movement (two movement keys)", L"Input", L"DiagonalMovement"},
    {L"Smooth mouse look", L"Input", L"SmoothMouseLook"},
    {L"Show frame statistics", L"Overlay", L"Visible"},
};

std::wstring read(const wchar_t* section, const wchar_t* key, const wchar_t* fallback) {
  wchar_t buf[256];
  GetPrivateProfileStringW(section, key, fallback, buf, 256, g_ini.c_str());
  return buf;
}

int scale(int v) { return MulDiv(v, g_dpi, 96); }

HWND add(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = 0) {
  HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, scale(x), scale(y), scale(w), scale(h), parent,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
  SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
  return c;
}

void build(HWND w) {
  int y = 14;
  for (ComboOption& o : g_combos) {
    add(w, L"STATIC", o.title, 0, 16, y + 3, 150, 20);
    o.combo = add(w, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 170, y, 230, 200);
    const std::wstring cur = read(o.section, o.key, o.choices[0].value);
    int sel = -1;
    for (size_t i = 0; i < o.choices.size(); ++i) {
      SendMessageW(o.combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(o.choices[i].label));
      if (_wcsicmp(cur.c_str(), o.choices[i].value) == 0) sel = int(i);
    }
    if (sel < 0) {  // A value set by hand in the INI stays selectable.
      std::wstring label = L"Current: " + cur;
      SendMessageW(o.combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
      sel = int(o.choices.size());
    }
    SendMessageW(o.combo, CB_SETCURSEL, sel, 0);
    y += 32;
  }
  y += 4;
  for (CheckOption& o : g_checks) {
    o.box = add(w, L"BUTTON", o.title, BS_AUTOCHECKBOX | WS_TABSTOP, 16, y, 384, 22);
    SendMessageW(o.box, BM_SETCHECK, read(o.section, o.key, L"0") != L"0" ? BST_CHECKED : BST_UNCHECKED, 0);
    y += 26;
  }
  y += 12;
  add(w, L"BUTTON", L"Play", BS_DEFPUSHBUTTON | WS_TABSTOP, 16, y, 120, 30, IDOK);
  add(w, L"BUTTON", L"Save", WS_TABSTOP, 148, y, 120, 30, kSaveId);
  add(w, L"BUTTON", L"Close", WS_TABSTOP, 280, y, 120, 30, IDCANCEL);
}

void save() {
  for (const ComboOption& o : g_combos) {
    const int sel = int(SendMessageW(o.combo, CB_GETCURSEL, 0, 0));
    if (sel < 0 || sel >= int(o.choices.size())) continue;  // "Current: ..." keeps the hand-set value
    WritePrivateProfileStringW(o.section, o.key, o.choices[sel].value, g_ini.c_str());
    if (wcscmp(o.key, L"DrawDistance") == 0) {
      // Objects without the far flag clip at half the draw distance (release: 8000 / 4000).
      const int dd = _wtoi(o.choices[sel].value);
      WritePrivateProfileStringW(L"World", L"ObjectDistance", std::to_wstring(dd / 2).c_str(), g_ini.c_str());
    }
    if (wcscmp(o.key, L"WorldFilter") == 0)
      WritePrivateProfileStringW(L"Graphics", L"UIFilter", o.choices[sel].value, g_ini.c_str());
  }
  for (const CheckOption& o : g_checks)
    WritePrivateProfileStringW(o.section, o.key, SendMessageW(o.box, BM_GETCHECK, 0, 0) == BST_CHECKED ? L"1" : L"0",
                               g_ini.c_str());
}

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
bool make_laa_copy(const std::wstring& src, const std::wstring& dst) {
  std::vector<uint8_t> exe;
  if (!read_file(src, exe) || exe.size() < 0x400) return false;
  const DWORD pe = *reinterpret_cast<const DWORD*>(&exe[0x3c]);
  if (pe + sizeof(IMAGE_NT_HEADERS32) > exe.size() || *reinterpret_cast<const DWORD*>(&exe[pe]) != IMAGE_NT_SIGNATURE)
    return false;
  auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(&exe[pe]);
  nt->FileHeader.Characteristics |= IMAGE_FILE_LARGE_ADDRESS_AWARE;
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

bool play(HWND w) {
  save();
  // Options.ini [Game] Game Rasterizer: 2 = Direct3D, 3 = Glide (the renderer U9Remaster replaces).
  WritePrivateProfileStringW(L"Game", L"Game Rasterizer", L"3", g_options.c_str());
  std::wstring exe = g_dir + L"u9_laa.exe";
  if (!make_laa_copy(g_dir + L"u9.exe", exe)) {
    MessageBoxW(w,
                L"Could not create u9_laa.exe (the large-address-aware copy of u9.exe). Starting u9.exe instead: "
                L"movies may crash after long sessions.",
                L"U9Remaster", MB_OK | MB_ICONWARNING);
    exe = g_dir + L"u9.exe";
  }
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  std::wstring cmd = L"\"" + exe + L"\"";
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_dir.c_str(), &si, &pi)) {
    MessageBoxW(w, L"Could not start the game.", L"U9Remaster", MB_OK | MB_ICONERROR);
    return false;
  }
  CloseHandle(pi.hThread);
  // Stay alive (hidden) until the game exits: Steam counts play time and keeps "playing" while the
  // process it started runs.
  ShowWindow(w, SW_HIDE);
  WaitForSingleObject(pi.hProcess, INFINITE);
  CloseHandle(pi.hProcess);
  return true;
}

LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_CREATE:
      build(w);
      return 0;
    case WM_COMMAND:
      switch (LOWORD(wp)) {
        case IDOK:
          if (play(w)) DestroyWindow(w);
          return 0;
        case kSaveId:
          save();
          return 0;
        case IDCANCEL:
          DestroyWindow(w);
          return 0;
      }
      break;
    case WM_CTLCOLORSTATIC:
      return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(w, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
  using SetDpiCtx = BOOL(WINAPI*)(HANDLE);
  if (auto f = reinterpret_cast<SetDpiCtx>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")))
    f(reinterpret_cast<HANDLE>(-4));  // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  g_dir = path;
  g_dir.resize(g_dir.find_last_of(L'\\') + 1);
  g_ini = g_dir + L"u9remaster.ini";
  g_options = g_dir + L"Options.ini";
  if (GetFileAttributesW((g_dir + L"u9.exe").c_str()) == INVALID_FILE_ATTRIBUTES) {
    MessageBoxW(nullptr, L"Place U9Launcher.exe in the Ultima IX folder, next to u9.exe.", L"U9Remaster",
                MB_OK | MB_ICONERROR);
    return 1;
  }
  HDC dc = GetDC(nullptr);
  g_dpi = GetDeviceCaps(dc, LOGPIXELSY);
  ReleaseDC(nullptr, dc);
  NONCLIENTMETRICSW ncm{sizeof(ncm)};
  SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
  g_font = CreateFontIndirectW(&ncm.lfMessageFont);

  WNDCLASSW wc{};
  wc.lpfnWndProc = proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
  wc.lpszClassName = L"U9Launcher";
  wc.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
  RegisterClassW(&wc);
  const int rows_h = int(g_combos.size()) * 32 + int(g_checks.size()) * 26 + 14 + 4 + 12 + 30 + 16;
  RECT r{0, 0, scale(416), scale(rows_h)};
  const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  AdjustWindowRect(&r, style, FALSE);
  HWND w = CreateWindowW(L"U9Launcher", L"Ultima IX - U9Remaster", style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                         r.bottom - r.top, nullptr, nullptr, inst, nullptr);
  ShowWindow(w, show);
  MSG m;
  while (GetMessageW(&m, nullptr, 0, 0)) {
    if (IsDialogMessageW(w, &m)) continue;
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
  return 0;
}
