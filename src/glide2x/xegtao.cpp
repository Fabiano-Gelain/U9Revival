// Intel XeGTAO ([Post] SsaoMode=xegtao), integrated after Intel's vaGTAO.cpp: depth prefilter into 5
// view-depth MIPs, the main pass (normals generated in place from the FP32 depth), then 1-3 spatial
// denoise passes; the final R8_UINT term is resolved into ao_[0].ao, which the composite reads at full
// resolution (p_info.z == 2). The noise index follows the frame only with TAA on.
#include "glide2x/shader_cache.h"
#include "glide2x/renderer.h"

#include <d3dcompiler.h>

#include <cassert>
#include <cstring>
#include <string>

#include "XeGTAO.h"
#include "core/config.h"
#include "core/log.h"
#include "glide2x/xegtao_source.h"

namespace u9r::glide {

namespace {

Microsoft::WRL::ComPtr<ID3D11ComputeShader> compile_cs(ID3D11Device* dev, const char* entry, const D3D_SHADER_MACRO* defines) {
  Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
  const HRESULT hr = u9r::shader_cache::compile(kXeGtaoSource, sizeof(kXeGtaoSource) - 1, "xegtao", defines, nullptr, entry, "cs_5_0",
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs;
  if (FAILED(hr) || FAILED(dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs))) {
    U9R_LOG("xegtao: %s failed: %s", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
    return nullptr;
  }
  return cs;
}

}  // namespace

bool Renderer::xegtao_run() {
  const Config& cfg = config();
  if (!cs_xg_main_) {
    static const int kSlices[4] = {1, 2, 3, 9}, kSteps[4] = {2, 2, 3, 3};
    const std::string slices = std::to_string(kSlices[cfg.xegtao_quality]);
    const std::string steps = std::to_string(kSteps[cfg.xegtao_quality]);
    const D3D_SHADER_MACRO defs[] = {{"XG_SLICES", slices.c_str()}, {"XG_STEPS", steps.c_str()}, {nullptr, nullptr}};
    cs_xg_prefilter_ = compile_cs(device_.Get(), "CSPrefilterDepths16x16", defs);
    cs_xg_main_ = compile_cs(device_.Get(), "CSGTAOMain", defs);
    cs_xg_denoise_ = compile_cs(device_.Get(), "CSDenoisePass", defs);
    cs_xg_denoise_last_ = compile_cs(device_.Get(), "CSDenoiseLastPass", defs);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = (sizeof(XeGTAO::GTAOConstants) + 15) & ~15u;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    device_->CreateBuffer(&bd, nullptr, &cb_xg_);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    device_->CreateSamplerState(&sd, &xg_point_clamp_);
    if (!cs_xg_prefilter_ || !cs_xg_main_ || !cs_xg_denoise_ || !cs_xg_denoise_last_ || !cb_xg_ || !xg_point_clamp_) {
      xg_failed_ = true;
      return false;
    }
    U9R_LOG("xegtao: quality %d (%d slices x %d steps), %d denoise passes", cfg.xegtao_quality,
            kSlices[cfg.xegtao_quality], kSteps[cfg.xegtao_quality], cfg.xegtao_denoise);
  }
  if (xg_w_ != rt_w_ || xg_h_ != rt_h_) {
    xg_w_ = xg_h_ = 0;
    auto tex = [&](DXGI_FORMAT f, UINT mips, UINT bind, Com<ID3D11Texture2D>& t) {
      D3D11_TEXTURE2D_DESC td{};
      td.Width = rt_w_, td.Height = rt_h_;
      td.MipLevels = mips;
      td.ArraySize = 1;
      td.Format = f;
      td.SampleDesc.Count = 1;
      td.BindFlags = bind;
      t.Reset();
      return SUCCEEDED(device_->CreateTexture2D(&td, nullptr, &t));
    };
    const UINT su = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    bool ok = tex(DXGI_FORMAT_R32_FLOAT, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, xg_raw_) &&
              tex(DXGI_FORMAT_R32_FLOAT, XE_GTAO_DEPTH_MIP_LEVELS, su, xg_depth_) &&
              tex(DXGI_FORMAT_R8_UINT, 1, su, xg_ao_[0]) && tex(DXGI_FORMAT_R8_UINT, 1, su, xg_ao_[1]) &&
              tex(DXGI_FORMAT_R8_UNORM, 1, su, xg_edges_) && tex(DXGI_FORMAT_R8_UINT, 1, su, xg_final_);
    ok = ok && SUCCEEDED(device_->CreateRenderTargetView(xg_raw_.Get(), nullptr, &xg_raw_rtv_)) &&
         SUCCEEDED(device_->CreateShaderResourceView(xg_raw_.Get(), nullptr, &xg_raw_srv_)) &&
         SUCCEEDED(device_->CreateShaderResourceView(xg_depth_.Get(), nullptr, &xg_depth_srv_)) &&
         SUCCEEDED(device_->CreateShaderResourceView(xg_edges_.Get(), nullptr, &xg_edges_srv_)) &&
         SUCCEEDED(device_->CreateUnorderedAccessView(xg_edges_.Get(), nullptr, &xg_edges_uav_)) &&
         SUCCEEDED(device_->CreateShaderResourceView(xg_final_.Get(), nullptr, &xg_final_srv_)) &&
         SUCCEEDED(device_->CreateUnorderedAccessView(xg_final_.Get(), nullptr, &xg_final_uav_));
    for (int i = 0; ok && i < 2; ++i)
      ok = SUCCEEDED(device_->CreateShaderResourceView(xg_ao_[i].Get(), nullptr, &xg_ao_srv_[i])) &&
           SUCCEEDED(device_->CreateUnorderedAccessView(xg_ao_[i].Get(), nullptr, &xg_ao_uav_[i]));
    for (UINT m = 0; ok && m < XE_GTAO_DEPTH_MIP_LEVELS; ++m) {
      D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
      ud.Format = DXGI_FORMAT_R32_FLOAT;
      ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
      ud.Texture2D.MipSlice = m;
      ok = SUCCEEDED(device_->CreateUnorderedAccessView(xg_depth_.Get(), &ud, &xg_depth_uav_[m]));
    }
    if (!ok) {
      U9R_LOG("xegtao: resources %ux%u failed, using our AO", rt_w_, rt_h_);
      xg_failed_ = true;
      return false;
    }
    xg_w_ = rt_w_, xg_h_ = rt_h_;
  }

  // Input depth (-1 / camera depth) at the scene resolution.
  D3D11_VIEWPORT vp{0, 0, float(rt_w_), float(rt_h_), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  post_pass(xg_raw_rtv_.Get(), msaa_ > 1 ? ps_xg_depth_ms_.Get() : ps_xg_depth_.Get(), nullptr);
  ctx_->OMSetRenderTargets(0, nullptr, nullptr);

  // Same symmetric projection as HBAO+ (game camera, principal point at the screen center).
  const float tx = 0.5f * float(game_w_) / view_.proj[0], ty = 0.5f * float(game_h_) / view_.proj[1];
  const float zn = 1.0f, zf = 1e7f;
  const float m[16] = {1.0f / tx, 0, 0, 0, 0, 1.0f / ty, 0, 0, 0, 0, zf / (zf - zn), 1, 0, 0, -zn * zf / (zf - zn), 0};
  XeGTAO::GTAOSettings set;
  set.QualityLevel = cfg.xegtao_quality;
  set.DenoisePasses = cfg.xegtao_denoise;
  set.Radius = cfg.ssao_radius;  // World units (XeGTAO's view space is ours).
  set.ThinOccluderCompensation = cfg.xegtao_thin;
  set.FinalValuePower = cfg.xegtao_power;
  XeGTAO::GTAOConstants k{};
  // With TAA the noise changes every frame (frame % 64) and the history averages it, as Intel intends.
  XeGTAO::GTAOUpdateConstants(k, int(rt_w_), int(rt_h_), set, m, true, cfg.taa ? frame_index_ : 0);
  if (!cfg.taa) k.NoiseIndex = 0;
  k.DepthUnpackConsts = {1.0f, 0.0f};  // ps_xegtao_depth stores -1 / depth: 1 / (0 - s) = depth exactly.
  D3D11_MAPPED_SUBRESOURCE mc;
  if (FAILED(ctx_->Map(cb_xg_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mc))) return false;
  std::memcpy(mc.pData, &k, sizeof(k));
  ctx_->Unmap(cb_xg_.Get(), 0);

  ID3D11ShaderResourceView* no_srv[2] = {};
  ID3D11UnorderedAccessView* no_uav[5] = {};
  ctx_->CSSetConstantBuffers(0, 1, cb_xg_.GetAddressOf());
  ctx_->CSSetSamplers(0, 1, xg_point_clamp_.GetAddressOf());

  ctx_->CSSetShader(cs_xg_prefilter_.Get(), nullptr, 0);
  ctx_->CSSetShaderResources(0, 1, xg_raw_srv_.GetAddressOf());
  ID3D11UnorderedAccessView* mips[5];
  for (int i = 0; i < 5; ++i) mips[i] = xg_depth_uav_[i].Get();
  ctx_->CSSetUnorderedAccessViews(0, 5, mips, nullptr);
  ctx_->Dispatch((rt_w_ + 15) / 16, (rt_h_ + 15) / 16, 1);
  ctx_->CSSetUnorderedAccessViews(0, 5, no_uav, nullptr);

  ctx_->CSSetShader(cs_xg_main_.Get(), nullptr, 0);
  ctx_->CSSetShaderResources(0, 1, xg_depth_srv_.GetAddressOf());
  ID3D11UnorderedAccessView* main_out[2] = {xg_ao_uav_[0].Get(), xg_edges_uav_.Get()};
  ctx_->CSSetUnorderedAccessViews(0, 2, main_out, nullptr);
  ctx_->Dispatch((rt_w_ + XE_GTAO_NUMTHREADS_X - 1) / XE_GTAO_NUMTHREADS_X,
                 (rt_h_ + XE_GTAO_NUMTHREADS_Y - 1) / XE_GTAO_NUMTHREADS_Y, 1);
  ctx_->CSSetUnorderedAccessViews(0, 2, no_uav, nullptr);

  // Denoise: ping-pong between the working terms, the last pass into the final term. With 0 passes the
  // last pass still runs once (vaGTAO does the same; DenoiseBlurBeta then disables the blur).
  const int passes = std::max(cfg.xegtao_denoise, 1);
  int src = 0;
  for (int i = 0; i < passes; ++i) {
    const bool last = i == passes - 1;
    ctx_->CSSetShader(last ? cs_xg_denoise_last_.Get() : cs_xg_denoise_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* in[2] = {xg_ao_srv_[src].Get(), xg_edges_srv_.Get()};
    ctx_->CSSetShaderResources(0, 2, in);
    ID3D11UnorderedAccessView* out = last ? xg_final_uav_.Get() : xg_ao_uav_[1 - src].Get();
    ctx_->CSSetUnorderedAccessViews(0, 1, &out, nullptr);
    ctx_->Dispatch((rt_w_ + XE_GTAO_NUMTHREADS_X * 2 - 1) / (XE_GTAO_NUMTHREADS_X * 2),
                   (rt_h_ + XE_GTAO_NUMTHREADS_Y - 1) / XE_GTAO_NUMTHREADS_Y, 1);
    ctx_->CSSetUnorderedAccessViews(0, 1, no_uav, nullptr);
    ctx_->CSSetShaderResources(0, 2, no_srv);
    src = 1 - src;
  }
  ctx_->CSSetShader(nullptr, nullptr, 0);

  // Final term -> ao_[0].ao (R8_UNORM) for the composite; with TAA through the AO's own history.
  ctx_->PSSetShaderResources(30, 1, xg_final_srv_.GetAddressOf());
  if (!xegtao_accumulate()) {
    xg_hist_valid_ = false;
    post_pass(ao_[0].ao_rtv.Get(), ps_xg_resolve_.Get(), nullptr);
  }
  ctx_->PSSetShaderResources(30, 1, no_srv);
  return true;
}

// ps_xegtao_accum: the final term blended into a longer history than the image TAA's (shaders.h).
// Only on jittered world frames, when the noise index changes every frame (cfg.taa).
bool Renderer::xegtao_accumulate() {
  const Config& cfg = config();
  if (!cfg.taa || cfg.xegtao_history <= 0.0f || !ps_xg_accum_ || !cb_taa_ || !proj_valid_ || !taa_jittered_) return false;
  D3D11_TEXTURE2D_DESC have{};
  if (xg_hist_[0].tex) xg_hist_[0].tex->GetDesc(&have);
  if (!xg_hist_[0].rtv || have.Width != rt_w_ || have.Height != rt_h_) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = rt_w_;
    td.Height = rt_h_;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16_FLOAT;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    for (auto& h : xg_hist_) {
      h = FxTarget{};
      if (FAILED(device_->CreateTexture2D(&td, nullptr, &h.tex)) ||
          FAILED(device_->CreateRenderTargetView(h.tex.Get(), nullptr, &h.rtv)) ||
          FAILED(device_->CreateShaderResourceView(h.tex.Get(), nullptr, &h.srv))) {
        U9R_LOG("xegtao: history %ux%u failed, no AO accumulation", rt_w_, rt_h_);
        xg_hist_[0] = xg_hist_[1] = FxTarget{};
        return false;
      }
    }
    xg_hist_valid_ = false;
    U9R_LOG("xegtao: AO history %ux%u, weight %.2f", rt_w_, rt_h_, cfg.xegtao_history);
  }
  bool cam = false;
  if (!taa_upload(xg_hist_valid_ ? 1.0f : 0.0f, cfg.xegtao_history, &cam)) return false;
  const FxTarget& out = xg_hist_[xg_hist_cur_];
  const FxTarget& hist = xg_hist_[xg_hist_cur_ ^ 1];
  ID3D11RenderTargetView* rtv[2] = {ao_[0].ao_rtv.Get(), out.rtv.Get()};
  ctx_->OMSetRenderTargets(2, rtv, nullptr);
  ctx_->PSSetShader(ps_xg_accum_.Get(), nullptr, 0);
  ctx_->PSSetConstantBuffers(8, 1, cb_taa_.GetAddressOf());
  ID3D11ShaderResourceView* srv[2] = {hist.srv.Get(), xg_raw_srv_.Get()};
  ctx_->PSSetShaderResources(31, 2, srv);
  ctx_->Draw(3, 0);
  ID3D11ShaderResourceView* none[2] = {};
  ctx_->PSSetShaderResources(31, 2, none);
  ctx_->OMSetRenderTargets(0, nullptr, nullptr);
  xg_hist_cur_ ^= 1;
  xg_hist_valid_ = true;
  return true;
}

}  // namespace u9r::glide
