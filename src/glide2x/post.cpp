#include "glide2x/renderer.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/shaders.h"

// Post-processing over the 3D scene before the UI layer is composed (M8). The scene depth holds
// voodoo_w_depth(oow) (or oow without VoodooDepth), oow = (far / 65535) / camera depth, 0 = cleared.

namespace u9r::glide {
namespace {

struct PostConstants {
  float inv[3][4];
  float proj[4];
  float screen[4];
  float fog[4];
  float color[4];
  uint32_t info[4];
};

Microsoft::WRL::ComPtr<ID3DBlob> compile_post(const D3D_SHADER_MACRO* defines) {
  Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
  HRESULT hr = D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "u9r_post", defines, nullptr, "ps_post_fog", "ps_5_0",
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
  if (FAILED(hr)) {
    U9R_LOG("post: shader failed: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
    return nullptr;
  }
  return code;
}

bool invert3(const float m[12], float out[3][4]) {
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

}  // namespace

bool Renderer::post_init() {
  post_on_ = true;
  auto ps = compile_post(nullptr);
  const D3D_SHADER_MACRO ms[] = {{"POST_MS", "1"}, {nullptr, nullptr}};
  auto psm = compile_post(ms);
  if (!ps || !psm) return false;
  device_->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_post_fog_);
  device_->CreatePixelShader(psm->GetBufferPointer(), psm->GetBufferSize(), nullptr, &ps_post_fog_ms_);
  D3D11_BUFFER_DESC bd{};
  bd.ByteWidth = sizeof(PostConstants);
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  return SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &cb_post_));
}

void Renderer::post_targets() {
  if (!config().post_fog) return;
  D3D11_TEXTURE2D_DESC td{};
  td.Width = rt_w_;
  td.Height = rt_h_;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(device_->CreateTexture2D(&td, nullptr, &post_))) return;
  device_->CreateRenderTargetView(post_.Get(), nullptr, &post_rtv_);
  device_->CreateShaderResourceView(post_.Get(), nullptr, &post_srv_);
  post_sync_fog();
}

// ps_main leaves table fog to the post pass only while it runs (fog_params.y).
void Renderer::post_sync_fog() {
  uint8_t table[64];
  std::memcpy(table, fog_table_, sizeof(table));
  fog_set_ = false;
  fog_table(table);
}

bool Renderer::post_active() const {
  return config().post_fog && post_on_ && post_rtv_ && depth_srv_ && cb_post_ &&
         (msaa_ > 1 ? ps_post_fog_ms_ && scene_ms_srv_ : ps_post_fog_ && scene_srv_);
}

void Renderer::note_view(const View& v) {
  if (view_valid_) return;
  view_ = v;
  view_valid_ = true;
}

bool Renderer::post_run() {
  // Without a table-fogged world batch (menus, journal, interiors without fog) nothing was left out
  // of ps_main and the scene is shown as drawn.
  if (!post_active() || !post_fog_seen_) return false;
  const Config& cfg = config();
  PostConstants c{};
  const bool view = view_valid_ && view_.oow_scale > 0.0f && view_.proj[0] != 0.0f && view_.proj[1] != 0.0f &&
                    invert3(view_.m, c.inv);
  if (view) std::memcpy(c.proj, view_.proj, sizeof(c.proj));
  else c.proj[0] = c.proj[1] = 1.0f;
  c.screen[0] = float(game_w_) / float(rt_w_);
  c.screen[1] = float(game_h_) / float(rt_h_);
  c.screen[2] = origin_ == GR_ORIGIN_LOWER_LEFT ? float(game_h_) : 0.0f;
  c.screen[3] = view ? 1.0f : 0.0f;
  c.fog[0] = cfg.fog_height > 0.0f ? 0.693147f / cfg.fog_height : 0.0f;
  c.fog[1] = view ? view_.oow_scale : 0.0f;
  c.fog[2] = cfg.fog_edge;
  c.fog[3] = std::sin(cfg.fog_horizon * 0.0174533f);
  unpack_color(post_fog_color_, c.color);
  c.info[0] = cfg.voodoo_depth ? 1 : 0;
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(cb_post_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
  std::memcpy(m.pData, &c, sizeof(c));
  ctx_->Unmap(cb_post_.Get(), 0);

  D3D11_VIEWPORT vp{0, 0, float(rt_w_), float(rt_h_), 0, 1};
  ctx_->OMSetRenderTargets(1, post_rtv_.GetAddressOf(), nullptr);
  ctx_->RSSetViewports(1, &vp);
  ctx_->IASetInputLayout(nullptr);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx_->VSSetShader(vs_present_.Get(), nullptr, 0);
  ctx_->PSSetShader(msaa_ > 1 ? ps_post_fog_ms_.Get() : ps_post_fog_.Get(), nullptr, 0);
  ID3D11ShaderResourceView* srv[2] = {msaa_ > 1 ? scene_ms_srv_.Get() : scene_srv_.Get(), depth_srv_.Get()};
  ctx_->PSSetShaderResources(5, 2, srv);
  ctx_->PSSetConstantBuffers(1, 1, cb_fog_.GetAddressOf());
  ctx_->PSSetConstantBuffers(5, 1, cb_post_.GetAddressOf());
  ctx_->OMSetBlendState(opaque_.Get(), nullptr, 0xffffffff);
  ctx_->OMSetDepthStencilState(no_depth_.Get(), 0);
  ctx_->RSSetState(raster_.Get());
  ctx_->Draw(3, 0);
  ID3D11ShaderResourceView* none[2] = {};
  ctx_->PSSetShaderResources(5, 2, none);
  pipeline_bound_ = false;
  snap_ = Snapshot{};
  dirty_ = true;
  return true;
}

void Renderer::post_frame_end() {
  post_fog_seen_ = false;
  view_valid_ = false;
}

void Renderer::post_poll_key() {
  const int k = config().post_key;
  if (!k || !config().post_fog) return;
  const bool down = key_down_in_game(k);
  if (down && !post_key_down_) {
    post_on_ = !post_on_;
    post_sync_fog();
    U9R_LOG("post: %s (hotkey)", post_on_ ? "on" : "off");
  }
  post_key_down_ = down;
}

}  // namespace u9r::glide
