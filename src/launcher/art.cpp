#include "launcher/art.h"

#include <windows.h>

#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace u9r::launcher {
namespace {

constexpr int kTitleEm = 276;  // em size title.png was rendered at (tools/make_icon.py TITLE_EM)

struct Rgb {
  int r, g, b;
};

uint32_t pack(Rgb c, int a = 255) { return uint32_t(c.r) | uint32_t(c.g) << 8 | uint32_t(c.b) << 16 | uint32_t(a) << 24; }

uint32_t hash(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  x *= 0x846ca68bU;
  x ^= x >> 16;
  return x;
}

float rnd(uint32_t i) { return float(hash(i) & 0xffffff) / float(0xffffff); }

// The old launcher's leather (approved for Launcher 2, RE_NOTES "Launcher 2 design"): per art pixel
// 30 % dark, 15 % light, else mid.
const Rgb kLeather[] = {{28, 14, 14}, {36, 19, 17}, {44, 24, 20}};

}  // namespace

std::vector<uint32_t> make_background(int w, int h, int pixel) {
  pixel = std::max(pixel, 1);
  std::vector<uint32_t> out(size_t(w) * size_t(h));
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const int ax = x / pixel, ay = y / pixel;
      const float n = rnd(uint32_t(ay * 7919 + ax * 104729));
      out[size_t(y) * size_t(w) + size_t(x)] = pack(n < 0.3f ? kLeather[0] : n > 0.85f ? kLeather[2] : kLeather[1]);
    }
  return out;
}

std::vector<uint32_t> make_title(int em, int& out_w, int& out_h) {
  out_w = out_h = 0;
  std::vector<uint32_t> out;
  HMODULE self = GetModuleHandleW(nullptr);
  HRSRC res = FindResourceW(self, MAKEINTRESOURCEW(2), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
  HGLOBAL mem = res ? LoadResource(self, res) : nullptr;
  if (!mem) return out;
  const auto* png = static_cast<const BYTE*>(LockResource(mem));
  const DWORD size = SizeofResource(self, res);
  const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
  IWICImagingFactory* wic = nullptr;
  IWICStream* stream = nullptr;
  IWICBitmapDecoder* dec = nullptr;
  IWICBitmapFrameDecode* frame = nullptr;
  IWICFormatConverter* conv = nullptr;
  IWICBitmapScaler* scaler = nullptr;
  UINT w = 0, h = 0;
  if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
      SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(png), size)) &&
      SUCCEEDED(wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &dec)) &&
      SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) &&
      SUCCEEDED(wic->CreateBitmapScaler(&scaler)) && SUCCEEDED(wic->CreateFormatConverter(&conv))) {
    // Scale first, convert last: the scaler may hand out its own pixel order (it gave BGRA from an
    // RGBA source, swapping the chrome's blue and red), the converter's output is the one asked for.
    const float k = float(em) / float(kTitleEm);
    const UINT sw = std::max(1u, UINT(std::lround(float(w) * k))), sh = std::max(1u, UINT(std::lround(float(h) * k)));
    if (SUCCEEDED(scaler->Initialize(frame, sw, sh, WICBitmapInterpolationModeFant)) &&
        SUCCEEDED(conv->Initialize(scaler, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                   WICBitmapPaletteTypeCustom))) {
      out.resize(size_t(sw) * size_t(sh));
      if (SUCCEEDED(conv->CopyPixels(nullptr, sw * 4, UINT(out.size() * 4), reinterpret_cast<BYTE*>(out.data()))))
        out_w = int(sw), out_h = int(sh);
      else
        out.clear();
    }
  }
  for (IUnknown* u : {static_cast<IUnknown*>(scaler), static_cast<IUnknown*>(conv), static_cast<IUnknown*>(frame),
                      static_cast<IUnknown*>(dec), static_cast<IUnknown*>(stream), static_cast<IUnknown*>(wic)})
    if (u) u->Release();
  if (com) CoUninitialize();
  return out;
}

}  // namespace u9r::launcher
