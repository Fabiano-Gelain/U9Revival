#include "glide2x/shader_cache.h"
#include "glide2x/renderer.h"

#include <d3dcompiler.h>

#include <cmath>
#include <cstring>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/shaders.h"

// Temporal anti-aliasing ([Graphics] Taa). Every Glide vertex reaches the rasterizer already in
// screen space, so the jitter is a sub-pixel offset of the scene viewport (bind_target): no
// projection matrix to change and every draw path (CPU vertices, resident meshes, GPU water) follows.
// Motion comes from the depth buffer and the camera of this and the previous frame (note_view), which
// covers the world; animated actors and water rely on the neighborhood clip in ps_taa.

namespace u9r::glide {
namespace {

struct TaaConstants {
  float inv[3][4];
  float cam[4];
  float prev[3][4];
  float proj[4];
  float pproj[4];
  float screen[4];
  float size[4];
  float jit[4];
  float depth[4];
};

float halton(uint32_t i, uint32_t base) {
  float f = 1.0f, r = 0.0f;
  for (; i > 0; i /= base) {
    f /= float(base);
    r += f * float(i % base);
  }
  return r;
}

bool invert_rows(const float m[12], float out[3][4]) {
  const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
  const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
  if (!(std::fabs(det) > 1e-12f)) return false;
  const float r = 1.0f / det;
  const float v[3][3] = {{(e * i - f * h) * r, (c * h - b * i) * r, (b * f - c * e) * r},
                         {(f * g - d * i) * r, (a * i - c * g) * r, (c * d - a * f) * r},
                         {(d * h - e * g) * r, (b * g - a * h) * r, (a * e - b * d) * r}};
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col) out[row][col] = v[row][col];
    out[row][3] = 0.0f;
  }
  return true;
}

struct TaaStats {
  uint32_t resolved = 0, no_camera = 0, resets = 0, passthrough = 0;
} g_stats;

}  // namespace

bool Renderer::taa_init() {
  for (int ms = 0; ms < 2; ++ms) {
    const D3D_SHADER_MACRO defs[] = {{"POST_MS", "1"}, {nullptr, nullptr}};
    Com<ID3DBlob> code, errors;
    HRESULT hr = u9r::shader_cache::compile(kShaderSource, sizeof(kShaderSource) - 1, "u9r_taa", ms ? defs : nullptr, nullptr, "ps_taa",
                            "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (FAILED(hr)) {
      U9R_LOG("taa: shader failed: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
      return false;
    }
    device_->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, ms ? &ps_taa_ms_ : &ps_taa_);
  }
  D3D11_BUFFER_DESC bd{};
  bd.ByteWidth = sizeof(TaaConstants);
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  return SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &cb_taa_));
}

void Renderer::taa_targets() {
  taa_hist_valid_ = false;
  if (!config().taa) return;
  D3D11_TEXTURE2D_DESC td{};
  td.Width = rt_w_;
  td.Height = rt_h_;
  td.MipLevels = 1;
  td.ArraySize = 1;
  // Float16: an 8-bit history fed back at 10% per frame rounds away small changes (stuck gradients).
  td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  td.SampleDesc.Count = 1;
  td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  for (auto& h : taa_hist_) {
    h = FxTarget{};
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &h.tex))) return;
    device_->CreateRenderTargetView(h.tex.Get(), nullptr, &h.rtv);
    device_->CreateShaderResourceView(h.tex.Get(), nullptr, &h.srv);
  }
  U9R_LOG("taa: on, history %ux%u, weight %.2f, msaa %d, scale %d", rt_w_, rt_h_, config().taa_history, msaa_, scale_);
}

// The Taa constants of this frame into cb_taa_ (camera, both projections, jitter); also used by the
// XeGTAO accumulation (ao_valid / ao_weight: its own history state and weight) and the bitmask GI's
// (gi_weight: 0 = no valid history).
bool Renderer::taa_upload(float ao_valid, float ao_weight, bool* cam, float gi_weight) {
  const Config& cfg = config();
  TaaConstants t{};
  const bool has_cam = view_valid_ && invert_rows(view_.m, t.inv);
  if (has_cam) std::memcpy(t.cam, view_.pos, sizeof(view_.pos));
  t.cam[3] = has_cam && taa_prev_valid_ ? 1.0f : 0.0f;
  for (int r = 0; r < 3; ++r) std::memcpy(t.prev[r], taa_prev_view_.m + 4 * r, 4 * sizeof(float));
  std::memcpy(t.proj, view_.proj, sizeof(t.proj));
  std::memcpy(t.pproj, taa_prev_view_.proj, sizeof(t.pproj));
  t.screen[0] = float(game_w_) / float(rt_w_);
  t.screen[1] = float(game_h_) / float(rt_h_);
  t.screen[2] = origin_ == GR_ORIGIN_LOWER_LEFT ? float(game_h_) : 0.0f;
  t.screen[3] = cfg.voodoo_depth ? 1.0f : 0.0f;
  t.size[0] = float(rt_w_);
  t.size[1] = float(rt_h_);
  t.size[2] = 1.0f / float(rt_w_);
  t.size[3] = 1.0f / float(rt_h_);
  t.jit[0] = taa_jit_[0];
  t.jit[1] = taa_jit_[1];
  t.jit[2] = cfg.taa_history;
  t.jit[3] = taa_hist_valid_ ? 1.0f : 0.0f;
  t.depth[0] = view_.oow_scale;
  t.depth[1] = ao_valid;
  t.depth[2] = ao_weight;
  t.depth[3] = gi_weight;
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(cb_taa_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
  std::memcpy(m.pData, &t, sizeof(t));
  ctx_->Unmap(cb_taa_.Get(), 0);
  *cam = has_cam;
  return true;
}

ID3D11ShaderResourceView* Renderer::taa_resolve(ID3D11ShaderResourceView* color) {
  const Config& cfg = config();
  if (!cfg.taa || !color || !cb_taa_ || !taa_hist_[0].rtv || !taa_hist_[1].rtv || !(msaa_ > 1 ? ps_taa_ms_ : ps_taa_))
    return color;
  if (taa_resolved_) return taa_out_ ? taa_out_ : color;
  taa_resolved_ = true;
  taa_out_ = nullptr;
  // Menus, movies and the journal capture: no world, no jitter, nothing to accumulate.
  if (!proj_valid_ || !taa_jittered_) {
    if (taa_hist_valid_) ++g_stats.resets;
    taa_hist_valid_ = false;
    ++g_stats.passthrough;
    return color;
  }
  bool cam = false;
  if (!taa_upload(0.0f, 0.0f, &cam)) return color;
  if (!cam) ++g_stats.no_camera;

  const FxTarget& out = taa_hist_[taa_cur_];
  const FxTarget& hist = taa_hist_[taa_cur_ ^ 1];
  D3D11_VIEWPORT vp{0, 0, float(rt_w_), float(rt_h_), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  ctx_->OMSetRenderTargets(1, out.rtv.GetAddressOf(), nullptr);
  ctx_->IASetInputLayout(nullptr);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx_->VSSetShader(vs_present_.Get(), nullptr, 0);
  ctx_->PSSetShader(msaa_ > 1 ? ps_taa_ms_.Get() : ps_taa_.Get(), nullptr, 0);
  ctx_->PSSetConstantBuffers(8, 1, cb_taa_.GetAddressOf());
  ctx_->PSSetSamplers(0, 1, linear_clamp_.GetAddressOf());
  ctx_->PSSetShaderResources(6, 1, depth_srv_.GetAddressOf());
  ID3D11ShaderResourceView* srv[2] = {color, hist.srv.Get()};
  ctx_->PSSetShaderResources(26, 2, srv);
  ctx_->OMSetBlendState(opaque_.Get(), nullptr, 0xffffffff);
  ctx_->OMSetDepthStencilState(no_depth_.Get(), 0);
  ctx_->RSSetState(raster_.Get());
  ctx_->Draw(3, 0);
  ID3D11ShaderResourceView* none[2] = {};
  ctx_->PSSetShaderResources(26, 2, none);
  ctx_->PSSetShaderResources(6, 1, none);
  pipeline_bound_ = false;
  snap_ = Snapshot{};
  dirty_ = true;
  bound_target_ = 0;

  taa_out_ = out.srv.Get();
  taa_cur_ ^= 1;
  taa_hist_valid_ = true;
  ++g_stats.resolved;
  if (cfg.trace_post && (g_stats.resolved + g_stats.passthrough) % 600 == 0)
    U9R_LOG("taa: resolved %u, without camera %u, history resets %u, passthrough %u", g_stats.resolved,
            g_stats.no_camera, g_stats.resets, g_stats.passthrough);
  return taa_out_;
}

// After the frame is composed, before post_frame_end clears the camera: keep it for the next frame's
// reprojection and pick the next jitter. Only frames following a world frame are jittered, so menus
// and 2D screens drawn into the scene never wobble.
void Renderer::taa_frame_end() {
  taa_resolved_ = false;
  taa_prev_valid_ = proj_valid_ && view_valid_;
  if (taa_prev_valid_) taa_prev_view_ = view_;
  taa_world_prev_ = proj_valid_;
  const Config& cfg = config();
  taa_jittered_ = cfg.taa && cfg.separate_ui && taa_world_prev_ && taa_hist_[0].rtv;
  if (taa_jittered_) {
    // Halton (2, 3), 16 phases: even coverage of the pixel; with the longer still-image history
    // (TaaHistory ~0.94, ~16 frames) 8 phases repeated twice within it.
    const uint32_t i = (taa_phase_++ % 16) + 1;
    taa_jit_[0] = halton(i, 2) - 0.5f;
    taa_jit_[1] = halton(i, 3) - 0.5f;
  } else {
    taa_jit_[0] = taa_jit_[1] = 0.0f;
  }
}

}  // namespace u9r::glide
