#include "glide2x/shader_cache.h"
#include "glide2x/overlay.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "core/log.h"

namespace u9r::glide {
namespace {

constexpr UINT kMaxVertices = 24000;

constexpr char kOverlayShader[] = R"hlsl(
struct V { float2 pos : POSITION; float4 color : COLOR; };
struct P { float4 pos : SV_Position; float4 color : COLOR; };
P vs_main(V v) { P p; p.pos = float4(v.pos, 0, 1); p.color = v.color; return p; }
float4 ps_main(P p) : SV_Target { return p.color; }
)hlsl";

// 3x5 glyphs, one row per entry (bit 2 = left column).
struct Glyph {
  char c;
  unsigned char rows[5];
};
constexpr Glyph kFont[] = {
    {'0', {7, 5, 5, 5, 7}}, {'1', {2, 6, 2, 2, 7}}, {'2', {7, 1, 7, 4, 7}}, {'3', {7, 1, 7, 1, 7}},
    {'4', {5, 5, 7, 1, 1}}, {'5', {7, 4, 7, 1, 7}}, {'6', {7, 4, 7, 5, 7}}, {'7', {7, 1, 1, 1, 1}},
    {'8', {7, 5, 7, 5, 7}}, {'9', {7, 5, 7, 1, 7}}, {'.', {0, 0, 0, 0, 2}}, {'F', {7, 4, 6, 4, 4}},
    {'P', {7, 5, 7, 4, 4}}, {'S', {7, 4, 7, 1, 7}}, {'M', {5, 7, 7, 5, 5}}, {'A', {7, 5, 7, 5, 5}},
    {'X', {5, 5, 2, 5, 5}}, {'V', {5, 5, 5, 5, 2}}, {'G', {7, 4, 5, 5, 7}}, {'/', {1, 1, 2, 4, 4}},
    {'B', {6, 5, 6, 5, 6}}, {'C', {7, 4, 4, 4, 7}}, {'D', {6, 5, 5, 5, 6}}, {'E', {7, 4, 6, 4, 7}},
    {'H', {5, 5, 7, 5, 5}}, {'I', {7, 2, 2, 2, 7}}, {'K', {5, 5, 6, 5, 5}}, {'L', {4, 4, 4, 4, 7}},
    {'N', {7, 5, 5, 5, 5}}, {'O', {7, 5, 5, 5, 7}}, {'R', {7, 5, 6, 5, 5}}, {'T', {7, 2, 2, 2, 2}},
    {'U', {5, 5, 5, 5, 7}}, {'W', {5, 5, 7, 7, 5}}, {'Y', {5, 5, 2, 2, 2}}, {'-', {0, 0, 7, 0, 0}},
};

const unsigned char* glyph(char c) {
  for (const Glyph& g : kFont) {
    if (g.c == c) return g.rows;
  }
  return nullptr;
}

constexpr float kBackground[4] = {0.0f, 0.0f, 0.0f, 0.6f};
constexpr float kGuide[4] = {0.5f, 0.5f, 0.5f, 0.8f};
constexpr float kGood[4] = {0.3f, 0.9f, 0.3f, 1.0f};
constexpr float kSlow[4] = {1.0f, 0.75f, 0.2f, 1.0f};
constexpr float kBad[4] = {1.0f, 0.25f, 0.25f, 1.0f};
constexpr float kText[4] = {1.0f, 1.0f, 1.0f, 1.0f};

}  // namespace

bool Overlay::init(ID3D11Device* device) {
  Microsoft::WRL::ComPtr<ID3DBlob> vs, ps, err;
  if (FAILED(u9r::shader_cache::compile(kOverlayShader, sizeof(kOverlayShader) - 1, "overlay", nullptr, nullptr, "vs_main", "vs_5_0",
                        0, 0, &vs, &err)) ||
      FAILED(u9r::shader_cache::compile(kOverlayShader, sizeof(kOverlayShader) - 1, "overlay", nullptr, nullptr, "ps_main", "ps_5_0",
                        0, 0, &ps, &err))) {
    U9R_LOG("overlay: shader compile failed: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
    return false;
  }
  device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vs_);
  device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_);
  const D3D11_INPUT_ELEMENT_DESC layout[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, x), D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, rgba), D3D11_INPUT_PER_VERTEX_DATA, 0},
  };
  device->CreateInputLayout(layout, 2, vs->GetBufferPointer(), vs->GetBufferSize(), &layout_);
  D3D11_BUFFER_DESC bd{kMaxVertices * sizeof(Vertex), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER,
                       D3D11_CPU_ACCESS_WRITE, 0, 0};
  device->CreateBuffer(&bd, nullptr, &vb_);
  D3D11_BLEND_DESC blend{};
  auto& rt = blend.RenderTarget[0];
  rt.BlendEnable = TRUE;
  rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
  rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
  rt.BlendOp = D3D11_BLEND_OP_ADD;
  rt.SrcBlendAlpha = D3D11_BLEND_ONE;
  rt.DestBlendAlpha = D3D11_BLEND_ZERO;
  rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
  rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  device->CreateBlendState(&blend, &blend_);
  return vs_ && ps_ && layout_ && vb_ && blend_;
}

void Overlay::add_frame(float ms) {
  samples_[next_] = ms;
  next_ = (next_ + 1) % kSamples;
  count_ = std::min(count_ + 1, kSamples);
}

void Overlay::rect(float x, float y, float w, float h, const float rgba[4]) {
  if (verts_.size() + 6 > kMaxVertices) return;
  auto v = [&](float px, float py) {
    Vertex o{px / screen_w_ * 2.0f - 1.0f, 1.0f - py / screen_h_ * 2.0f, {}};
    std::memcpy(o.rgba, rgba, sizeof(o.rgba));
    verts_.push_back(o);
  };
  v(x, y), v(x + w, y), v(x, y + h);
  v(x + w, y), v(x + w, y + h), v(x, y + h);
}

void Overlay::text(float x, float y, float px, const char* s, const float rgba[4]) {
  for (; *s; ++s, x += 4 * px) {
    const unsigned char* rows = glyph(*s);
    if (!rows) continue;
    for (int r = 0; r < 5; ++r) {
      for (int c = 0; c < 3; ++c) {
        if (rows[r] & (4 >> c)) rect(x + c * px, y + r * px, px, px, rgba);
      }
    }
  }
}

void Overlay::graph() {
  const float screen_h = float(screen_h_);
  // Scale with screen height so it stays readable at 4K; 1440p gives bar width 1, height 4 px/ms.
  const float s = std::max(1.0f, screen_h / 1440.0f);
  const float bar_w = 1.0f * s, ms_h = 4.0f * s, graph_h = 40.0f * ms_h, pad = 8.0f * s, font = 3.0f * s;
  const float header = (extra_[0] ? 21 : 14) * font;  // Two text lines, three with the extra line.
  const float x0 = pad, y0 = pad, w = kSamples * bar_w + 2 * pad, h = graph_h + 2 * pad + header;

  float sum = 0.0f, worst = 0.0f;
  for (int i = 0; i < count_; ++i) {
    sum += samples_[i];
    worst = std::max(worst, samples_[i]);
  }
  const float avg = sum / count_;

  rect(x0, y0, w, h, kBackground);
  char line[64];
  std::snprintf(line, sizeof(line), "FPS %.1f", avg > 0 ? 1000.0f / avg : 0.0f);
  text(x0 + pad, y0 + pad, font, line, kText);
  std::snprintf(line, sizeof(line), "AVG %.2f MAX %.2f", avg, worst);
  text(x0 + pad, y0 + pad + 7 * font, font, line, kText);
  if (extra_[0]) text(x0 + pad, y0 + pad + 14 * font, font, extra_, kText);

  const float gx = x0 + pad, gy = y0 + pad + header, base = gy + graph_h;
  rect(gx, base - 16.67f * ms_h, kSamples * bar_w, s, kGuide);
  rect(gx, base - 33.33f * ms_h, kSamples * bar_w, s, kGuide);
  for (int i = 0; i < count_; ++i) {
    float ms = samples_[(next_ - count_ + i + kSamples) % kSamples];
    float bh = std::min(ms, 40.0f) * ms_h;
    const float* color = ms > 33.4f ? kBad : (ms > 20.0f ? kSlow : kGood);
    rect(gx + i * bar_w, base - bh, bar_w, bh, color);
  }
}

// Layout shared with tools/pops.py: cell = max(4, h / 120) px; a black box from (0, h - 4 cells) to
// (27 cells, h); bits at y = h - 2.5 cells, x = (1.5 + i) cells: i = 0 white guard, then 24 bits
// MSB first, then a black guard; white = 1. The decimal text sits above the box.
void Overlay::stamp(uint32_t n) {
  const float cell = std::max(4.0f, float(screen_h_ / 120)), h = float(screen_h_);
  constexpr float kBlack[4] = {0, 0, 0, 1};
  rect(0, h - 4 * cell, 27 * cell, 4 * cell, kBlack);
  rect(1 * cell, h - 3 * cell, cell, cell, kText);
  for (int i = 0; i < 24; ++i) {
    if (n & (1u << (23 - i))) rect((2 + i) * cell, h - 3 * cell, cell, cell, kText);
  }
  char line[16];
  std::snprintf(line, sizeof(line), "%u", n);
  const float font = cell / 2;
  rect(0, h - 4 * cell - 7 * font, (4 * float(std::strlen(line)) + 2) * font, 7 * font, kBlack);
  text(font, h - 4 * cell - 6 * font, font, line, kText);
}

void Overlay::draw(ID3D11DeviceContext* ctx, UINT screen_w, UINT screen_h, bool show_graph, int64_t stamp_value,
                   const char* extra) {
  if (!vb_) return;
  std::snprintf(extra_, sizeof(extra_), "%s", extra ? extra : "");
  screen_w_ = screen_w;
  screen_h_ = screen_h;
  verts_.clear();
  if (show_graph && count_ > 0) graph();
  if (stamp_value >= 0) stamp(uint32_t(stamp_value));
  if (verts_.empty()) return;

  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx->Map(vb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
  std::memcpy(m.pData, verts_.data(), verts_.size() * sizeof(Vertex));
  ctx->Unmap(vb_.Get(), 0);

  UINT stride = sizeof(Vertex), offset = 0;
  D3D11_VIEWPORT vp{0, 0, float(screen_w), float(screen_h), 0, 1};
  ctx->RSSetViewports(1, &vp);
  ctx->IASetInputLayout(layout_.Get());
  ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx->IASetVertexBuffers(0, 1, vb_.GetAddressOf(), &stride, &offset);
  ctx->VSSetShader(vs_.Get(), nullptr, 0);
  ctx->PSSetShader(ps_.Get(), nullptr, 0);
  ctx->OMSetBlendState(blend_.Get(), nullptr, 0xffffffff);
  ctx->Draw(UINT(verts_.size()), 0);
}

}  // namespace u9r::glide
