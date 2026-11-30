#include "launcher/art.h"

#include <cmath>
#include <cstdint>

namespace u9r::launcher {
namespace {

uint32_t hash(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  x *= 0x846ca68bU;
  x ^= x >> 16;
  return x;
}

float rnd(uint32_t i) { return float(hash(i) & 0xffffff) / float(0xffffff); }

// Ridge height 0..1 at u (0..1 across the header): a few sines plus a little seeded noise.
float ridge(float u, float seed, float roughness) {
  float h = 0.5f + 0.22f * std::sin(u * 5.1f + seed) + 0.14f * std::sin(u * 11.7f + seed * 2.3f) +
            0.07f * std::sin(u * 23.9f + seed * 4.1f);
  h += roughness * (0.05f * std::sin(u * 61.0f + seed * 7.7f) + 0.025f * std::sin(u * 137.0f + seed));
  return h;
}

}  // namespace

void draw_header(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float t, ImU32 fade_to) {
  const float w = p1.x - p0.x, h = p1.y - p0.y;
  const float horizon = p0.y + h * 0.62f;
  dl->PushClipRect(p0, p1, true);

  // Sky: night blue at the top through violet to an amber horizon.
  const ImU32 top = IM_COL32(9, 12, 30, 255), mid = IM_COL32(52, 36, 78, 255), low = IM_COL32(196, 112, 58, 255);
  dl->AddRectFilledMultiColor(p0, ImVec2(p1.x, p0.y + h * 0.42f), top, top, mid, mid);
  dl->AddRectFilledMultiColor(ImVec2(p0.x, p0.y + h * 0.42f), ImVec2(p1.x, horizon + 2), mid, mid, low, low);

  // Stars, fading out toward the horizon glow.
  for (uint32_t i = 0; i < 140; ++i) {
    const float x = p0.x + rnd(i * 3 + 1) * w;
    const float yn = rnd(i * 3 + 2);
    const float y = p0.y + yn * yn * h * 0.5f;
    const float twinkle = 0.6f + 0.4f * std::sin(t * (0.6f + rnd(i * 3 + 3)) + float(i));
    const float a = (1.0f - yn) * twinkle * (0.35f + 0.65f * rnd(i * 7 + 5));
    dl->AddCircleFilled(ImVec2(x, y), 0.6f + 0.9f * rnd(i * 11 + 9), IM_COL32(255, 244, 220, int(a * 200)));
  }

  // Setting sun: layered translucent discs make the glow.
  const ImVec2 sun(p0.x + w * 0.72f, horizon - h * 0.02f);
  for (int i = 12; i >= 1; --i) {
    const float r = h * 0.05f * float(i);
    dl->AddCircleFilled(sun, r, IM_COL32(255, 170, 90, 10), 64);
  }
  dl->AddCircleFilled(sun, h * 0.075f, IM_COL32(255, 226, 170, 255), 64);

  // Three ridges, far (hazy violet) to near (almost black), drawn as vertical quads.
  struct Layer {
    float base, amp, seed, rough;
    ImU32 color;
  };
  const Layer layers[] = {
      {0.66f, 0.22f, 1.3f, 0.6f, IM_COL32(86, 58, 92, 255)},
      {0.76f, 0.24f, 4.7f, 0.8f, IM_COL32(44, 30, 54, 255)},
      {0.88f, 0.20f, 9.1f, 1.0f, IM_COL32(18, 16, 26, 255)},
  };
  const float step = 3.0f;
  for (const Layer& l : layers) {
    for (float x = 0.0f; x < w; x += step) {
      const float x1 = x + step + 0.5f;
      const float y0 = p0.y + h * (l.base - l.amp * ridge(x / w, l.seed, l.rough));
      const float y1 = p0.y + h * (l.base - l.amp * ridge(x1 / w, l.seed, l.rough));
      dl->AddQuadFilled(ImVec2(p0.x + x, y0), ImVec2(p0.x + x1, y1), ImVec2(p0.x + x1, p1.y), ImVec2(p0.x + x, p1.y),
                        l.color);
    }
  }

  // Blend the bottom edge into the panel below.
  const ImU32 clear = fade_to & ~IM_COL32_A_MASK;
  dl->AddRectFilledMultiColor(ImVec2(p0.x, p1.y - h * 0.28f), p1, clear, clear, fade_to, fade_to);
  dl->PopClipRect();
}

}  // namespace u9r::launcher
