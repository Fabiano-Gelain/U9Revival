// Spectral water interaction sim ([Post] WaterRipples), replacing the analytic rings. A 512 x 512
// height field of 3-unit texels (1536 units) follows the camera; characters crossing the surface push
// water by volume displacement and every Fourier mode evolves with the deep-water dispersion of
// gravity and capillary waves (RE_NOTES: Python prototypes 2026-11-29). Per frame: source -> forward
// FFT, evolve, two inverse FFTs -> ws_slope_ (dh/dx, dh/dy) and ws_aux_ (laplacian, height), read by
// the post shaders' ripple_slope / ripple_div (t42, t43).
#include "glide2x/shader_cache.h"
#include "glide2x/renderer.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/water_sim_source.h"

namespace u9r::glide {

namespace {

constexpr int kN = 512;
constexpr float kTexel = 3.0f;
// Game scale: one unit ~ 1.2 cm (83.3 u/m), so g = 9.81 m/s^2 ~ 817 u/s^2 and sigma / rho = 7.4e-5
// m^3/s^2 x 83.3^3 ~ 42.8 u^3/s^2 (capillary waves under ~2 cm, finer than a texel). It was 42800 (m vs
// mm): the shortest 3-unit ripples ran ~7x too fast (omega 224 instead of 30 rad/s, RE_NOTES).
constexpr float kG = 817.0f, kTension = 42.8f;

struct WsConstants {
  float ws0[4];
  float ws1[4];
  float ws2[4];
  float ws3[4];
  float ws4[4];
  float src[Renderer::kWaterSources * 2][4];
};

Microsoft::WRL::ComPtr<ID3D11ComputeShader> compile_ws(ID3D11Device* dev, const char* entry,
                                                       const D3D_SHADER_MACRO* defines) {
  Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
  const HRESULT hr = u9r::shader_cache::compile(kWaterSimSource, sizeof(kWaterSimSource) - 1, "water_sim", defines, nullptr, entry,
                                "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs;
  if (FAILED(hr) || FAILED(dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs))) {
    U9R_LOG("water sim: %s failed: %s", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
    return nullptr;
  }
  return cs;
}

}  // namespace

bool Renderer::water_sim_init() {
  if (ws_failed_) return false;
  if (cs_ws_evolve_) return true;
  const D3D_SHADER_MACRO rows_fwd[] = {{"FFT_ROWS", "1"}, {nullptr, nullptr}};
  const D3D_SHADER_MACRO cols_fwd[] = {{nullptr, nullptr}};
  const D3D_SHADER_MACRO rows_inv[] = {{"FFT_ROWS", "1"}, {"FFT_INVERSE", "1"}, {nullptr, nullptr}};
  const D3D_SHADER_MACRO cols_inv[] = {{"FFT_INVERSE", "1"}, {nullptr, nullptr}};
  cs_ws_source_ = compile_ws(device_.Get(), "cs_ws_source", cols_fwd);
  cs_ws_fft_[0] = compile_ws(device_.Get(), "cs_ws_fft", rows_fwd);
  cs_ws_fft_[1] = compile_ws(device_.Get(), "cs_ws_fft", cols_fwd);
  cs_ws_fft_[2] = compile_ws(device_.Get(), "cs_ws_fft", rows_inv);
  cs_ws_fft_[3] = compile_ws(device_.Get(), "cs_ws_fft", cols_inv);
  cs_ws_evolve_ = compile_ws(device_.Get(), "cs_ws_evolve", cols_fwd);
  bool ok = cs_ws_source_ && cs_ws_fft_[0] && cs_ws_fft_[1] && cs_ws_fft_[2] && cs_ws_fft_[3] && cs_ws_evolve_;
  D3D11_BUFFER_DESC bd{};
  bd.ByteWidth = (sizeof(WsConstants) + 15) & ~15u;
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  ok = ok && SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &cb_ws_));
  auto make = [&](WsTex& t, DXGI_FORMAT fmt) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = kN;
    td.MipLevels = td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    return SUCCEEDED(device_->CreateTexture2D(&td, nullptr, &t.tex)) &&
           SUCCEEDED(device_->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv)) &&
           SUCCEEDED(device_->CreateUnorderedAccessView(t.tex.Get(), nullptr, &t.uav));
  };
  ok = ok && make(ws_state_[0], DXGI_FORMAT_R32G32B32A32_FLOAT) && make(ws_state_[1], DXGI_FORMAT_R32G32B32A32_FLOAT);
  for (WsTex* t : {&ws_a_, &ws_b_, &ws_c_, &ws_tmp_, &ws_slope_, &ws_aux_})
    ok = ok && make(*t, DXGI_FORMAT_R32G32_FLOAT);
  if (!ok) {
    U9R_LOG("water sim: init failed, interaction ripples off");
    ws_failed_ = true;
    return false;
  }
  // The state starts at rest (zeroed textures are not guaranteed).
  const float zero[4] = {0, 0, 0, 0};
  for (WsTex* t : {&ws_state_[0], &ws_state_[1], &ws_slope_, &ws_aux_})
    ctx_->ClearUnorderedAccessViewFloat(t->uav.Get(), zero);
  U9R_LOG("water sim: %dx%d texels of %.0f units (%.0f MB)", kN, kN, kTexel,
          (2.0 * 16 + 6.0 * 8) * kN * kN / (1024.0 * 1024.0));
  return true;
}

void Renderer::water_sim_run() {
  ws_valid_ = false;
  const Config& cfg = config();
  if (cfg.water_ripples <= 0.0f || !view_valid_ || !water_sim_init()) return;
  const float now = water_clock();
  float dt = ws_prev_t_ < 0.0f ? 0.0f : now - ws_prev_t_;
  if (dt < 0.0f) dt += 3600.0f;
  ws_prev_t_ = now;
  // Domain centred on the camera, snapped to whole texels so the shift is an exact phase factor.
  const int ox = int(std::floor(view_.pos[0] / kTexel)) - kN / 2, oy = int(std::floor(view_.pos[1] / kTexel)) - kN / 2;
  int sx = ox - ws_origin_[0], sy = oy - ws_origin_[1];
  if (!ws_started_ || std::abs(sx) >= kN || std::abs(sy) >= kN) {
    const float zero[4] = {0, 0, 0, 0};
    ctx_->ClearUnorderedAccessViewFloat(ws_state_[ws_cur_].uav.Get(), zero);
    ctx_->ClearUnorderedAccessViewFloat(ws_slope_.uav.Get(), zero);
    ctx_->ClearUnorderedAccessViewFloat(ws_aux_.uav.Get(), zero);
    sx = sy = 0;
    ws_started_ = true;
  }
  ws_origin_[0] = ox, ws_origin_[1] = oy;
  ws_valid_ = true;
  if (dt <= 0.0f && sx == 0 && sy == 0) return;  // Paused: keep the last fields.
  dt = std::min(dt, 0.1f);

  WsConstants c{};
  c.ws0[0] = kTexel;
  c.ws0[1] = dt;
  c.ws1[0] = float(sx), c.ws1[1] = float(sy);
  c.ws1[2] = kG, c.ws1[3] = kTension;
  // Damping: viscous 2 nu k^2 (nu raised far above water's 1e-6 m^2/s so sub-texel energy dies), a
  // floor, and extra damping for long fast waves, which would otherwise wrap around the periodic domain.
  c.ws2[0] = 0.5f, c.ws2[1] = 0.15f, c.ws2[2] = 0.6f, c.ws2[3] = 40.0f;
  c.ws3[0] = float(ox) * kTexel, c.ws3[1] = float(oy) * kTexel;
  c.ws3[2] = cfg.water_ripples;
  int n = 0;
  for (int i = 0; i < ws_source_count_ && n < kWaterSources; ++i) {
    const float* a = ws_sources_[i];
    const float dx = a[0] - view_.pos[0], dy = a[1] - view_.pos[1];
    if (dx * dx + dy * dy > 600.0f * 600.0f) continue;  // Keep sources well inside the periodic domain.
    std::memcpy(c.src[2 * n], a, 16);
    std::memcpy(c.src[2 * n + 1], a + 4, 16);
    ++n;
  }
  ws_source_count_ = 0;  // Each change is injected once, even if the next frame brings no new game frame.
  c.ws0[2] = float(n);
  // Rain on the water (user 2026-11-29): drops from the raining state on (storm intensity 0.5), full
  // by 0.8; up to 0.02 drops per 3-unit texel per second (~15 per square meter per second).
  const float rain = std::clamp((storm_intensity() - 0.45f) / 0.35f, 0.0f, 1.0f) * cfg.rain_ripples;
  if (rain > 0.0f) {
    c.ws4[0] = std::min(0.02f * rain * dt, 0.5f);
    c.ws4[1] = 1.2f;
    static uint32_t seed = 0;
    c.ws4[2] = float(++seed % 65536u);  // Its bits feed the drop hash.
    c.ws4[3] = 0.8f;
  }
  c.ws0[3] = n > 0 || rain > 0.0f ? 1.0f : 0.0f;
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(cb_ws_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
  std::memcpy(m.pData, &c, sizeof(c));
  ctx_->Unmap(cb_ws_.Get(), 0);

  ID3D11ShaderResourceView* no_srv[2] = {nullptr, nullptr};
  ID3D11UnorderedAccessView* no_uav[3] = {nullptr, nullptr, nullptr};
  ctx_->CSSetConstantBuffers(0, 1, cb_ws_.GetAddressOf());
  auto fft = [&](WsTex& in, WsTex& out, bool inverse) {
    ctx_->CSSetShader(cs_ws_fft_[inverse ? 2 : 0].Get(), nullptr, 0);
    ctx_->CSSetShaderResources(0, 1, in.srv.GetAddressOf());
    ctx_->CSSetUnorderedAccessViews(0, 1, ws_tmp_.uav.GetAddressOf(), nullptr);
    ctx_->Dispatch(kN, 1, 1);
    ctx_->CSSetUnorderedAccessViews(0, 1, no_uav, nullptr);
    ctx_->CSSetShader(cs_ws_fft_[inverse ? 3 : 1].Get(), nullptr, 0);
    ctx_->CSSetShaderResources(0, 1, ws_tmp_.srv.GetAddressOf());
    ctx_->CSSetUnorderedAccessViews(0, 1, out.uav.GetAddressOf(), nullptr);
    ctx_->Dispatch(kN, 1, 1);
    ctx_->CSSetUnorderedAccessViews(0, 1, no_uav, nullptr);
    ctx_->CSSetShaderResources(0, 1, no_srv);
  };
  if (c.ws0[3] != 0.0f) {
    ctx_->CSSetShader(cs_ws_source_.Get(), nullptr, 0);
    ctx_->CSSetUnorderedAccessViews(0, 1, ws_b_.uav.GetAddressOf(), nullptr);
    ctx_->Dispatch(kN / 8, kN / 8, 1);
    ctx_->CSSetUnorderedAccessViews(0, 1, no_uav, nullptr);
    fft(ws_b_, ws_a_, false);
  }
  const int next = ws_cur_ ^ 1;
  ctx_->CSSetShader(cs_ws_evolve_.Get(), nullptr, 0);
  ID3D11ShaderResourceView* ev_in[2] = {ws_state_[ws_cur_].srv.Get(), ws_a_.srv.Get()};
  ID3D11UnorderedAccessView* ev_out[3] = {ws_state_[next].uav.Get(), ws_b_.uav.Get(), ws_c_.uav.Get()};
  ctx_->CSSetShaderResources(0, 2, ev_in);
  ctx_->CSSetUnorderedAccessViews(0, 3, ev_out, nullptr);
  ctx_->Dispatch(kN / 8, kN / 8, 1);
  ctx_->CSSetUnorderedAccessViews(0, 3, no_uav, nullptr);
  ctx_->CSSetShaderResources(0, 2, no_srv);
  ws_cur_ = next;
  fft(ws_b_, ws_slope_, true);
  fft(ws_c_, ws_aux_, true);
  ctx_->CSSetShader(nullptr, nullptr, 0);
  if (GetTickCount() - ws_log_ >= 5000 && n > 0) {
    ws_log_ = GetTickCount();
    U9R_LOG("water sim: %d sources in the domain, dt %.4f, origin %.0f %.0f", n, dt, c.ws3[0], c.ws3[1]);
  }
}

ID3D11ShaderResourceView* Renderer::water_caustics_run() {
  if (caus_failed_) return nullptr;
  if (!cs_caustics_) {
    const D3D_SHADER_MACRO none[] = {{nullptr, nullptr}};
    cs_caustics_ = compile_ws(device_.Get(), "cs_caustics", none);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(float) * 48;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = 512;
    td.MipLevels = 0;  // Full chain: the shaders pick the mip by screen footprint and depth blur.
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
    ud.Format = td.Format;
    ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    if (!cs_caustics_ || FAILED(device_->CreateBuffer(&bd, nullptr, &cb_caus_)) ||
        FAILED(device_->CreateTexture2D(&td, nullptr, &caus_tex_)) ||
        FAILED(device_->CreateShaderResourceView(caus_tex_.Get(), nullptr, &caus_srv_)) ||
        FAILED(device_->CreateUnorderedAccessView(caus_tex_.Get(), &ud, &caus_uav_))) {
      U9R_LOG("water caustics: init failed, caustics and light shafts off");
      caus_failed_ = true;
      return nullptr;
    }
    U9R_LOG("water caustics: 512x512 tile ready");
  }
  // Phases in double on the CPU: omega x t reaches ~2e5 rad within the clock's hour.
  const double t = effects_clock();
  float ph[48];
  for (int i = 0; i < 48; ++i) {
    const double a = std::fmod(double(kCausPhase[i]) - double(kCausOmega[i]) * t, 6.283185307179586);
    ph[i] = float(a);
  }
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(cb_caus_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return nullptr;
  std::memcpy(m.pData, ph, sizeof(ph));
  ctx_->Unmap(cb_caus_.Get(), 0);
  ID3D11UnorderedAccessView* no_uav = nullptr;
  ctx_->CSSetShader(cs_caustics_.Get(), nullptr, 0);
  ctx_->CSSetConstantBuffers(1, 1, cb_caus_.GetAddressOf());
  ctx_->CSSetUnorderedAccessViews(0, 1, caus_uav_.GetAddressOf(), nullptr);
  ctx_->Dispatch(512 / 8, 512 / 8, 1);
  ctx_->CSSetUnorderedAccessViews(0, 1, &no_uav, nullptr);
  ctx_->CSSetShader(nullptr, nullptr, 0);
  ctx_->GenerateMips(caus_srv_.Get());
  return caus_srv_.Get();
}

}  // namespace u9r::glide
