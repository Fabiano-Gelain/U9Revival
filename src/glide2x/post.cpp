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
  float ao[4];
  float ao2[4];
};

Microsoft::WRL::ComPtr<ID3DBlob> compile_post(const char* entry, const D3D_SHADER_MACRO* defines) {
  Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
  HRESULT hr = D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "u9r_post", defines, nullptr, entry, "ps_5_0",
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
  if (FAILED(hr)) {
    U9R_LOG("post: shader %s failed: %s", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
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
  ssao_debug_ = config().ssao_debug;
  const D3D_SHADER_MACRO ms[] = {{"POST_MS", "1"}, {nullptr, nullptr}};
  struct {
    const char* entry;
    const D3D_SHADER_MACRO* defines;
    Com<ID3D11PixelShader>* out;
  } list[] = {{"ps_post_fog", nullptr, &ps_post_fog_},   {"ps_post_fog", ms, &ps_post_fog_ms_},
              {"ps_ssao_depth", nullptr, &ps_ssao_depth_}, {"ps_ssao_depth", ms, &ps_ssao_depth_ms_},
              {"ps_ssao", nullptr, &ps_ssao_},             {"ps_ssao_blur", nullptr, &ps_ssao_blur_}};
  for (auto& e : list) {
    auto code = compile_post(e.entry, e.defines);
    if (!code) return false;
    device_->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, e.out->ReleaseAndGetAddressOf());
  }
  D3D11_BUFFER_DESC bd{};
  bd.ByteWidth = sizeof(PostConstants);
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  return SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &cb_post_));
}

void Renderer::post_targets() {
  const Config& cfg = config();
  if (!cfg.post_fog && !cfg.ssao) return;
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
  if (cfg.ssao) {
    for (int i = 0; i < 2; ++i) {
      AoTargets& t = ao_[i];
      t = AoTargets{};
      td.Width = std::max<UINT>(rt_w_ >> i, 1);
      td.Height = std::max<UINT>(rt_h_ >> i, 1);
      td.Format = DXGI_FORMAT_R32_FLOAT;
      Com<ID3D11Texture2D> lin, raw, ao;
      if (FAILED(device_->CreateTexture2D(&td, nullptr, &lin))) continue;
      td.Format = DXGI_FORMAT_R8_UNORM;
      if (FAILED(device_->CreateTexture2D(&td, nullptr, &raw)) || FAILED(device_->CreateTexture2D(&td, nullptr, &ao)))
        continue;
      t.lin = lin, t.raw = raw, t.ao = ao;
      t.w = td.Width, t.h = td.Height;
      device_->CreateRenderTargetView(lin.Get(), nullptr, &t.lin_rtv);
      device_->CreateShaderResourceView(lin.Get(), nullptr, &t.lin_srv);
      device_->CreateRenderTargetView(raw.Get(), nullptr, &t.raw_rtv);
      device_->CreateShaderResourceView(raw.Get(), nullptr, &t.raw_srv);
      device_->CreateRenderTargetView(ao.Get(), nullptr, &t.ao_rtv);
      device_->CreateShaderResourceView(ao.Get(), nullptr, &t.ao_srv);
    }
  }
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
  return post_on_ && post_rtv_ && depth_srv_ && cb_post_ &&
         (msaa_ > 1 ? ps_post_fog_ms_ && scene_ms_srv_ : ps_post_fog_ && scene_srv_);
}

bool Renderer::post_fog_active() const { return config().post_fog && post_active(); }

void Renderer::note_view(const View& v, bool matrix) {
  if (!proj_valid_) {
    std::memcpy(view_.proj, v.proj, sizeof(view_.proj));
    view_.far_d = v.far_d;
    view_.oow_scale = v.oow_scale;
    proj_valid_ = v.oow_scale > 0.0f && v.proj[0] != 0.0f && v.proj[1] != 0.0f;
  }
  if (matrix && !view_valid_) {
    std::memcpy(view_.m, v.m, sizeof(view_.m));
    std::memcpy(view_.pos, v.pos, sizeof(view_.pos));
    view_valid_ = true;
  }
}

void Renderer::post_pass(ID3D11RenderTargetView* rtv, ID3D11PixelShader* ps, ID3D11ShaderResourceView* ao) {
  ctx_->OMSetRenderTargets(1, &rtv, nullptr);
  ctx_->PSSetShader(ps, nullptr, 0);
  ctx_->PSSetShaderResources(7, 1, &ao);
  ctx_->Draw(3, 0);
  ID3D11ShaderResourceView* none = nullptr;
  ctx_->PSSetShaderResources(7, 1, &none);
}

// GPU timestamps around the post passes ([Debug] TracePost), read back a few frames later.
void Renderer::post_time(int mark) {
  if (!config().trace_post) return;
  PostTimer& t = post_timers_[post_timer_next_ % std::size(post_timers_)];
  if (mark == 0) {
    if (t.pending) return;
    if (!t.disjoint) {
      D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
      device_->CreateQuery(&d, &t.disjoint);
      d.Query = D3D11_QUERY_TIMESTAMP;
      for (auto& q : t.ts) device_->CreateQuery(&d, &q);
    }
    ctx_->Begin(t.disjoint.Get());
  } else if (t.pending || !t.disjoint) {
    return;
  }
  ctx_->End(t.ts[mark].Get());
  if (mark == 3) {
    ctx_->End(t.disjoint.Get());
    t.pending = true;
    ++post_timer_next_;
  }
}

void Renderer::post_time_collect() {
  if (!config().trace_post) return;
  for (PostTimer& t : post_timers_) {
    if (!t.pending) continue;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
    uint64_t v[4];
    if (ctx_->GetData(t.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
    bool ok = true;
    for (int i = 0; i < 4; ++i)
      ok = ok && ctx_->GetData(t.ts[i].Get(), &v[i], sizeof(v[i]), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    if (!ok) continue;
    t.pending = false;
    if (dj.Disjoint) continue;
    for (int i = 0; i < 3; ++i) post_ms_[i] += 1000.0 * double(v[i + 1] - v[i]) / double(dj.Frequency);
    if (++post_ms_n_ == 300) {
      const Config& cfg = config();
      U9R_LOG("post: gpu ms/frame over 300 frames: ssao %.3f, blur %.3f, composite %.3f (SSAO %d half %d radius %g, "
              "fog %d, %ux%u, MSAA %d)",
              post_ms_[0] / 300, post_ms_[1] / 300, post_ms_[2] / 300, cfg.ssao ? 1 : 0, cfg.ssao_half_res ? 1 : 0,
              cfg.ssao_radius, cfg.post_fog ? 1 : 0, rt_w_, rt_h_, msaa_);
      post_ms_[0] = post_ms_[1] = post_ms_[2] = 0;
      post_ms_n_ = 0;
    }
  }
}

void Renderer::fog_view_update() {
  const Config& cfg = config();
  float e[16] = {};
  float inv[3][4];
  const bool view = proj_valid_ && view_valid_ && invert3(view_.m, inv);
  e[0] = cfg.fog_height > 0.0f ? 0.693147f / cfg.fog_height : 0.0f;
  e[1] = proj_valid_ ? view_.oow_scale : 0.0f;
  e[2] = cfg.fog_edge;
  e[3] = view ? 1.0f : 0.0f;
  if (view) {
    std::memcpy(e + 4, inv[2], sizeof(inv[2]));
    std::memcpy(e + 8, view_.proj, sizeof(view_.proj));
  }
  e[12] = float(game_w_) / float(rt_w_ ? rt_w_ : 1);
  e[13] = float(game_h_) / float(rt_h_ ? rt_h_ : 1);
  e[14] = origin_ == GR_ORIGIN_LOWER_LEFT ? float(game_h_) : 0.0f;
  if (std::memcmp(e, fog_ext_, sizeof(e)) == 0) return;
  std::memcpy(fog_ext_, e, sizeof(e));
  post_sync_fog();
}

bool Renderer::post_run() {
  if (!post_active()) return false;
  const Config& cfg = config();
  const AoTargets& at = ao_[cfg.ssao_half_res ? 1 : 0];
  const bool ssao = cfg.ssao && proj_valid_ && at.ao_rtv && at.lin_rtv && ps_ssao_ && ps_ssao_blur_ &&
                    ps_ssao_depth_ && ps_ssao_depth_ms_;
  if (!ssao) return false;
  PostConstants c{};
  const bool view = proj_valid_ && view_valid_ && invert3(view_.m, c.inv);
  if (proj_valid_) std::memcpy(c.proj, view_.proj, sizeof(c.proj));
  else c.proj[0] = c.proj[1] = 1.0f;
  c.screen[0] = float(game_w_) / float(rt_w_);
  c.screen[1] = float(game_h_) / float(rt_h_);
  c.screen[2] = origin_ == GR_ORIGIN_LOWER_LEFT ? float(game_h_) : 0.0f;
  c.screen[3] = view ? 1.0f : 0.0f;
  c.fog[0] = cfg.fog_height > 0.0f ? 0.693147f / cfg.fog_height : 0.0f;
  c.fog[1] = proj_valid_ ? view_.oow_scale : 0.0f;
  c.fog[2] = cfg.fog_edge;
  c.info[0] = cfg.voodoo_depth ? 1 : 0;
  c.info[2] = 1;
  c.info[3] = ssao_debug_ ? 1 : 0;
  c.ao[0] = cfg.ssao_radius;
  c.ao[1] = cfg.ssao_intensity;
  c.ao[2] = cfg.ssao_distance * 0.5f;
  c.ao[3] = cfg.ssao_distance;
  c.ao2[0] = cfg.ssao_half_res ? 2.0f : 1.0f;
  c.ao2[1] = cfg.ssao_max_screen * float(at.h);
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(cb_post_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
  std::memcpy(m.pData, &c, sizeof(c));
  ctx_->Unmap(cb_post_.Get(), 0);

  const bool ms = msaa_ > 1;
  post_time_collect();
  post_time(0);
  ctx_->IASetInputLayout(nullptr);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx_->VSSetShader(vs_present_.Get(), nullptr, 0);
  ctx_->OMSetRenderTargets(0, nullptr, nullptr);  // The depth must not stay bound as DSV while read.
  ID3D11ShaderResourceView* srv[2] = {ms ? scene_ms_srv_.Get() : scene_srv_.Get(), depth_srv_.Get()};
  ctx_->PSSetShaderResources(5, 2, srv);
  ctx_->PSSetConstantBuffers(1, 1, cb_fog_.GetAddressOf());
  ctx_->PSSetConstantBuffers(5, 1, cb_post_.GetAddressOf());
  ctx_->OMSetBlendState(opaque_.Get(), nullptr, 0xffffffff);
  ctx_->OMSetDepthStencilState(no_depth_.Get(), 0);
  ctx_->RSSetState(raster_.Get());
  {
    D3D11_VIEWPORT avp{0, 0, float(at.w), float(at.h), 0, 1};
    ctx_->RSSetViewports(1, &avp);
    post_pass(at.lin_rtv.Get(), ms ? ps_ssao_depth_ms_.Get() : ps_ssao_depth_.Get(), nullptr);
    // Still bound as the render target here: D3D11 would silently drop the SRV binding (all AO = 1).
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    ID3D11ShaderResourceView* lin = at.lin_srv.Get();
    ctx_->PSSetShaderResources(8, 1, &lin);
    post_pass(at.raw_rtv.Get(), ps_ssao_.Get(), nullptr);
    post_time(1);
    post_pass(at.ao_rtv.Get(), ps_ssao_blur_.Get(), at.raw_srv.Get());
  }
  post_time(2);
  D3D11_VIEWPORT vp{0, 0, float(rt_w_), float(rt_h_), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  post_pass(post_rtv_.Get(), ms ? ps_post_fog_ms_.Get() : ps_post_fog_.Get(), at.ao_srv.Get());
  post_time(3);
  ID3D11ShaderResourceView* none[4] = {};
  ctx_->PSSetShaderResources(5, 4, none);
  pipeline_bound_ = false;
  snap_ = Snapshot{};
  dirty_ = true;
  return true;
}

void Renderer::post_frame_end() {
  view_valid_ = false;
  proj_valid_ = false;
}

void Renderer::post_poll_key() {
  if (const int dk = config().ssao_debug_key; dk && config().ssao) {
    const bool down = key_down_in_game(dk);
    if (down && !ssao_debug_key_down_) {
      ssao_debug_ = !ssao_debug_;
      U9R_LOG("post: SSAO debug view %s (hotkey)", ssao_debug_ ? "on" : "off");
    }
    ssao_debug_key_down_ = down;
  }
  const int k = config().post_key;
  if (!k || (!config().post_fog && !config().ssao)) return;
  const bool down = key_down_in_game(k);
  if (down && !post_key_down_) {
    post_on_ = !post_on_;
    if (post_on_) reload_post_config();  // Tuning without a restart: edit the INI, press the key twice.
    post_sync_fog();
    U9R_LOG("post: %s (hotkey)", post_on_ ? "on" : "off");
  }
  post_key_down_ = down;
}

}  // namespace u9r::glide
