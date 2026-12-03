#include "glide2x/screenshot.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "core/config.h"
#include "core/log.h"
#include "core/hotkey.h"
#include "glide2x/gpu_water.h"
#include "glide2x/renderer.h"
#include "glide2x/space_trace.h"

namespace u9r::glide {
void renderdoc_capture();  // renderer.cpp
namespace {

using Microsoft::WRL::ComPtr;

bool g_key_down = false;
// One capture at a time; the hotkey's runs on its own thread (it used to stall the game 80-280 ms:
// factory, second device, DuplicateOutput, frame waits of up to 200 ms, an 11 MB BMP; RE_NOTES §17).
std::atomic<bool> g_busy{false};

std::wstring shots_dir() {
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (wchar_t* slash = wcsrchr(path, L'\\')) slash[1] = L'\0';
  std::wstring dir = std::wstring(path) + L"u9r_shots\\";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

bool write_bmp(const std::wstring& file, const uint8_t* bgra, UINT pitch, UINT w, UINT h) {
  const UINT row = (w * 3 + 3) & ~3u;
  BITMAPFILEHEADER fh{};
  BITMAPINFOHEADER ih{};
  fh.bfType = 0x4d42;
  fh.bfOffBits = sizeof(fh) + sizeof(ih);
  fh.bfSize = fh.bfOffBits + row * h;
  ih.biSize = sizeof(ih);
  ih.biWidth = LONG(w);
  ih.biHeight = LONG(h);  // Bottom-up.
  ih.biPlanes = 1;
  ih.biBitCount = 24;
  FILE* f = nullptr;
  if (_wfopen_s(&f, file.c_str(), L"wb") != 0 || !f) return false;
  std::fwrite(&fh, sizeof(fh), 1, f);
  std::fwrite(&ih, sizeof(ih), 1, f);
  std::vector<uint8_t> line(row, 0);
  for (UINT y = 0; y < h; ++y) {
    const uint8_t* src = bgra + size_t(h - 1 - y) * pitch;
    for (UINT x = 0; x < w; ++x) {
      line[x * 3 + 0] = src[x * 4 + 0];
      line[x * 3 + 1] = src[x * 4 + 1];
      line[x * 3 + 2] = src[x * 4 + 2];
    }
    std::fwrite(line.data(), 1, row, f);
  }
  std::fclose(f);
  return true;
}

// The renderer's state is read on the game thread when the key is pressed; "details" ends the log line.
void capture(HWND hwnd, const std::string& details) {
  HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);

  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;
  ComPtr<IDXGIAdapter1> adapter;
  ComPtr<IDXGIOutput> output;
  for (UINT a = 0; !output && factory->EnumAdapters1(a, &adapter) == S_OK; ++a) {
    ComPtr<IDXGIOutput> o;
    for (UINT i = 0; adapter->EnumOutputs(i, &o) == S_OK; ++i) {
      DXGI_OUTPUT_DESC d;
      o->GetDesc(&d);
      if (d.Monitor == monitor) {
        output = o;
        break;
      }
    }
    if (!output) adapter.Reset();
  }
  if (!output) {
    U9R_LOG("screenshot: monitor not found");
    return;
  }

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> ctx;
  if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                               &device, nullptr, &ctx))) {
    U9R_LOG("screenshot: device creation failed");
    return;
  }
  ComPtr<IDXGIOutput1> output1;
  ComPtr<IDXGIOutputDuplication> dup;
  output.As(&output1);
  HRESULT hr = output1 ? output1->DuplicateOutput(device.Get(), &dup) : E_NOINTERFACE;
  if (FAILED(hr)) {
    U9R_LOG("screenshot: DuplicateOutput failed (0x%08lx)", hr);
    return;
  }

  // The first acquired frame can be empty (no desktop image yet); retry a few times.
  ComPtr<ID3D11Texture2D> frame;
  for (int attempt = 0; attempt < 10 && !frame; ++attempt) {
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> res;
    hr = dup->AcquireNextFrame(200, &info, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
    if (FAILED(hr)) break;
    if (info.LastPresentTime.QuadPart != 0) res.As(&frame);
    if (!frame) dup->ReleaseFrame();
  }
  if (!frame) {
    U9R_LOG("screenshot: no frame acquired (0x%08lx)", hr);
    return;
  }

  D3D11_TEXTURE2D_DESC desc;
  frame->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  ComPtr<ID3D11Texture2D> staging;
  device->CreateTexture2D(&desc, nullptr, &staging);
  ctx->CopyResource(staging.Get(), frame.Get());
  dup->ReleaseFrame();

  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
  static int counter = 0;  // Only touched by the single capture in flight.
  std::wstring dir = shots_dir();
  const wchar_t* mode = config().use_d3d11 ? L"d3d11" : L"nglide";
  std::wstring file;
  do {
    wchar_t name[64];
    swprintf_s(name, L"%s_%02d.bmp", mode, ++counter);
    file = dir + name;
  } while (GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES);
  bool ok = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
            write_bmp(file, static_cast<const uint8_t*>(m.pData), m.RowPitch, desc.Width, desc.Height);
  ctx->Unmap(staging.Get(), 0);
  U9R_LOG("screenshot: %s %ls (%ux%u, format %d, %s", ok ? "saved" : "FAILED", file.c_str(), desc.Width, desc.Height,
          desc.Format, details.c_str());
  if (ok) MessageBeep(MB_OK);
}

std::string state_details() {
  const float* l = renderer().shot_light_;
  char s[320];
  std::snprintf(s, sizeof(s), "camera %.0f below the water), time %02d:%02d, storm %.2f, sky light %.3f %.3f %.3f, engine ambient "
                "%.2f %.2f %.2f, deferred water %d, water cells lit %d bright %d textured %d",
                renderer().camera_water_depth(), int(l[0]) / 3600, int(l[0]) % 3600 / 60, l[1], l[2], l[3], l[4], l[5],
                l[6], l[7], int(renderer().shot_water_deferred_), gpu_water::last_mode_counts()[0],
                gpu_water::last_mode_counts()[1], gpu_water::last_mode_counts()[2]);
  renderer().uw_probe_log();
  return std::string(s) + ", " + space_trace::location();
}

void capture_now() {
  if (g_busy.exchange(true)) return;
  capture(GetForegroundWindow(), state_details());
  g_busy = false;
}

void capture_async() {
  if (g_busy.exchange(true)) return;
  std::thread([hwnd = GetForegroundWindow(), details = state_details()] {
    capture(hwnd, details);
    g_busy = false;
  }).detach();
}

}  // namespace

void screenshot_poll() {
  bool key = hotkey_held(config().screenshot_key);
  if (key && !g_key_down) {
    renderdoc_capture();  // [Debug] RenderDoc: the next frame goes to re/captures.
    capture_async();
  }
  g_key_down = key;
}

void screenshot_capture() { capture_now(); }

}  // namespace u9r::glide
