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

// Fixed palette ramps, dark to light (the look approved in the 2026-11-30 mockups).
const Rgb kSky[] = {{24, 8, 52},   {40, 12, 76},   {60, 16, 100},  {84, 22, 122},
                    {110, 30, 140}, {138, 40, 156}, {166, 56, 170}, {196, 84, 190}};
const Rgb kStone[] = {{40, 14, 36}, {74, 32, 60}, {118, 70, 98}, {176, 130, 150}};
const Rgb kGround[] = {{26, 6, 22}, {44, 10, 34}, {66, 18, 46}};
const Rgb kGold[] = {{70, 32, 6}, {150, 90, 20}, {222, 160, 50}, {255, 220, 110}};
const Rgb kLeather[] = {{28, 14, 14}, {36, 19, 17}, {44, 24, 20}};
const Rgb kBody[] = {{16, 7, 26}, {22, 10, 34}, {28, 13, 42}, {34, 16, 50}};

const int kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

// Ramp color at t (0..1) with 4x4 ordered dither between neighboring steps.
template <size_t N>
Rgb ramp(const Rgb (&r)[N], float t, int x, int y) {
  const float f = std::clamp(t, 0.0f, 0.9999f) * float(N - 1);
  const int i = int(f);
  const bool up = (f - float(i)) * 16.0f > float(kBayer[y & 3][x & 3]) + 0.5f;
  return r[std::min<size_t>(size_t(i) + (up ? 1 : 0), N - 1)];
}

struct Canvas {
  int w, h;
  std::vector<Rgb> px;
  Rgb& at(int x, int y) { return px[size_t(y) * size_t(w) + size_t(x)]; }
  void set(int x, int y, Rgb c) {
    if (x >= 0 && y >= 0 && x < w && y < h) at(x, y) = c;
  }
  void hline(int x0, int x1, int y, Rgb c) {
    for (int x = x0; x <= x1; ++x) set(x, y, c);
  }
  void vline(int x, int y0, int y1, Rgb c) {
    for (int y = y0; y <= y1; ++y) set(x, y, c);
  }
};

}  // namespace

std::vector<uint32_t> make_background(int w, int h, int header, int sidebar, int footer, int pixel) {
  pixel = std::max(pixel, 1);
  Canvas c{(w + pixel - 1) / pixel, (h + pixel - 1) / pixel, {}};
  c.px.resize(size_t(c.w) * size_t(c.h));
  const int hh = header / pixel, sb = sidebar / pixel, ft = (footer + pixel - 1) / pixel;
  // The scene was composed on a 500 x 92 header; keep its proportions at other sizes.
  const float fx = float(c.w) / 500.0f, fy = float(hh) / 92.0f;

  // Sky: ordered-dither ramp, a slight wave so the bands are not ruler-straight.
  for (int y = 0; y < hh; ++y)
    for (int x = 0; x < c.w; ++x) {
      const float t = std::pow(float(y) / float(hh), 0.9f) + 0.03f * std::sin(float(x) * 0.02f / fx + float(y) * 0.15f);
      c.at(x, y) = ramp(kSky, t, x, y);
    }
  // Cloud streaks: 1-2 pixel lines in two tones, brighter low in the sky.
  for (uint32_t i = 0; i < 26; ++i) {
    const int x = int((rnd(i * 5 + 1) * 540.0f - 40.0f) * fx);
    const int y = int((8.0f + rnd(i * 5 + 2) * 50.0f) * fy);
    const int len = int((30.0f + rnd(i * 5 + 3) * 60.0f) * fx);
    const bool low = y > int(float(hh) * 0.55f);
    c.hline(x, x + len, y, low ? kSky[6] : kSky[4]);
    c.hline(x + 6, x + len - 8, y + 1, low ? kSky[5] : kSky[3]);
  }
  // Ground: rolling hills with a lit crest.
  for (int x = 0; x < c.w; ++x) {
    const float u = float(x) / fx;
    const int g = hh - int((14.0f - 3.0f * std::sin(u * 0.03f) - 2.0f * std::sin(u * 0.11f)) * fy);
    for (int y = g; y < hh; ++y) c.set(x, y, y < g + 2 ? kGround[1] : kGround[0]);
    c.set(x, g, kGround[2]);
  }
  // Broken columns: three tones lit from the left, flutes, jagged tops, outline and plinth.
  struct Column {
    float x, height, width;
  };
  const Column cols[] = {{270, 44, 9}, {292, 30, 8}, {318, 54, 11}, {405, 50, 11}, {432, 28, 8}, {460, 40, 9}};
  for (int ci = 0; ci < 6; ++ci) {
    const int x0 = int(cols[ci].x * fx), cw = std::max(4, int(cols[ci].width * fy));
    const int base = hh - int(10 * fy), top = base - int(cols[ci].height * fy);
    for (int y = top; y < base; ++y)
      for (int x = x0; x < x0 + cw; ++x) {
        const float k = float(x - x0) / float(cw - 1);
        Rgb tone = k < 0.35f ? kStone[1] : k < 0.75f ? kStone[2] : kStone[3];
        if ((x - x0) % 4 == 2 && k < 0.75f) tone = kStone[1];
        c.set(x, y, tone);
      }
    for (int x = x0; x < x0 + cw; ++x)
      for (int y = top - int(rnd(uint32_t(ci * 97 + x)) * 4.0f); y < top; ++y) c.set(x, y, kStone[2]);
    c.vline(x0 - 1, top - 3, base, kStone[0]);
    c.vline(x0 + cw, top - 3, base, kStone[0]);
    for (int y = base - int(3 * fy); y <= base; ++y) c.hline(x0 - 2, x0 + cw + 1, y, kStone[2]);
  }
  // Leather (sidebar, footer) and the dithered body.
  for (int y = hh; y < c.h; ++y)
    for (int x = 0; x < c.w; ++x) {
      if (x < sb || y >= c.h - ft) {
        const float n = rnd(uint32_t(y * 7919 + x * 104729));
        c.at(x, y) = n < 0.3f ? kLeather[0] : n > 0.85f ? kLeather[2] : kLeather[1];
      } else {
        c.at(x, y) = ramp(kBody, 1.0f - float(y - hh) / float(std::max(1, c.h - hh - ft)), x, y);
      }
    }
  // Gold rules and the outer frame.
  c.hline(0, c.w - 1, hh, kGold[3]);
  c.hline(0, c.w - 1, hh + 1, kGold[0]);
  c.vline(sb, hh + 2, c.h - ft, kGold[2]);
  c.hline(0, c.w - 1, c.h - ft, kGold[2]);
  const Rgb frame[] = {kGold[0], kGold[2], kGold[3], kGold[1]};
  for (int i = 0; i < 4; ++i) {
    c.hline(i, c.w - 1 - i, i, frame[i]);
    c.hline(i, c.w - 1 - i, c.h - 1 - i, frame[i]);
    c.vline(i, i, c.h - 1 - i, frame[i]);
    c.vline(c.w - 1 - i, i, c.h - 1 - i, frame[i]);
  }

  std::vector<uint32_t> out(size_t(w) * size_t(h));
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) out[size_t(y) * size_t(w) + size_t(x)] = pack(c.at(x / pixel, y / pixel));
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
