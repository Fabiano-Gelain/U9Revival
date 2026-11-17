// NVIDIA HBAO+ as an alternative ambient occlusion ([Post] SsaoMode=hbao). The library takes a linear
// camera depth at full resolution (ps_hbao_depth) and a symmetric perspective matrix built from the
// game camera; it saves and restores the D3D11 state itself. GFSDK_SSAO_D3D11.win32.dll is loaded at
// run time, so without it the game keeps our own AO (hbao_failed_).
#include "glide2x/renderer.h"

#include <windows.h>

#include <cstring>

#define GFSDK_SSAO_DYNAMIC_LOAD_LIBRARY 1
#include <GFSDK_SSAO.h>

#include "core/config.h"
#include "core/log.h"

PFN_GFSDK_SSAO_CreateContext_D3D11 GFSDK_SSAO_CreateContext_D3D11 = nullptr;
PFN_GFSDK_SSAO_GetVersion GFSDK_SSAO_GetVersion = nullptr;

namespace u9r::glide {

void Renderer::hbao_release() {
  if (hbao_ctx_) static_cast<GFSDK_SSAO_Context_D3D11*>(hbao_ctx_)->Release();
  hbao_ctx_ = nullptr;
  hbao_depth_.Reset();
  hbao_depth_rtv_.Reset();
  hbao_depth_srv_.Reset();
}

bool Renderer::hbao_run() {
  if (!hbao_ctx_) {
    HMODULE lib = LoadLibraryW(L"GFSDK_SSAO_D3D11.win32.dll");
    if (lib) {
      GFSDK_SSAO_CreateContext_D3D11 = reinterpret_cast<PFN_GFSDK_SSAO_CreateContext_D3D11>(
          GetProcAddress(lib, "GFSDK_SSAO_CreateContext_D3D11"));
    }
    GFSDK_SSAO_Context_D3D11* ctx = nullptr;
    const GFSDK_SSAO_Status st = GFSDK_SSAO_CreateContext_D3D11
                                     ? GFSDK_SSAO_CreateContext_D3D11(device_.Get(), &ctx, nullptr, GFSDK_SSAO_Version())
                                     : GFSDK_SSAO_NULL_ARGUMENT;
    if (st != GFSDK_SSAO_OK || !ctx) {
      U9R_LOG("hbao: %s (status %d), using our AO", lib ? "context creation failed" : "GFSDK_SSAO_D3D11.win32.dll not found",
              int(st));
      hbao_failed_ = true;
      return false;
    }
    hbao_ctx_ = ctx;
    U9R_LOG("hbao: NVIDIA HBAO+ loaded");
  }
  D3D11_TEXTURE2D_DESC have{};
  if (hbao_depth_) hbao_depth_->GetDesc(&have);
  if (!hbao_depth_ || have.Width != rt_w_ || have.Height != rt_h_) {
    hbao_depth_.Reset(), hbao_depth_rtv_.Reset(), hbao_depth_srv_.Reset();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = rt_w_, td.Height = rt_h_;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32_FLOAT;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &hbao_depth_)) ||
        FAILED(device_->CreateRenderTargetView(hbao_depth_.Get(), nullptr, &hbao_depth_rtv_)) ||
        FAILED(device_->CreateShaderResourceView(hbao_depth_.Get(), nullptr, &hbao_depth_srv_))) {
      hbao_failed_ = true;
      return false;
    }
  }
  D3D11_VIEWPORT vp{0, 0, float(rt_w_), float(rt_h_), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  post_pass(hbao_depth_rtv_.Get(), msaa_ > 1 ? ps_hbao_depth_ms_.Get() : ps_hbao_depth_.Get(), nullptr);
  ctx_->OMSetRenderTargets(0, nullptr, nullptr);

  // Game camera (view_.proj, game pixels): sx = p0 x / y + p2, sy = p3 - p1 z / y over a game_w_ x
  // game_h_ screen. HBAO+ expects the principal point at the center (its UV-to-view mapping is symmetric).
  const float tx = 0.5f * float(game_w_) / view_.proj[0], ty = 0.5f * float(game_h_) / view_.proj[1];
  static bool logged = false;
  if (!logged) {
    logged = true;
    U9R_LOG("hbao: principal point %.1f %.1f, screen center %.1f %.1f (game px)", view_.proj[2], view_.proj[3],
            0.5f * float(game_w_), 0.5f * float(game_h_));
  }
  const float zn = 1.0f, zf = 1e7f;
  float m[16] = {1.0f / tx, 0, 0, 0, 0, 1.0f / ty, 0, 0, 0, 0, zf / (zf - zn), 1, 0, 0, -zn * zf / (zf - zn), 0};

  const Config& cfg = config();
  GFSDK_SSAO_InputData_D3D11 in;
  in.DepthData.DepthTextureType = GFSDK_SSAO_VIEW_DEPTHS;
  in.DepthData.pFullResDepthTextureSRV = hbao_depth_srv_.Get();
  in.DepthData.ProjectionMatrix.Data = GFSDK_SSAO_Float4x4(m);
  in.DepthData.ProjectionMatrix.Layout = GFSDK_SSAO_ROW_MAJOR_ORDER;
  in.DepthData.MetersToViewSpaceUnits = 1.0f;  // Radius below is in world units.
  GFSDK_SSAO_Parameters par;
  par.Radius = cfg.ssao_radius;
  par.Bias = 0.1f;
  par.SmallScaleAO = 1.0f;
  par.LargeScaleAO = 1.0f;
  par.PowerExponent = 2.0f;
  par.StepCount = GFSDK_SSAO_STEP_COUNT_8;
  par.DepthStorage = GFSDK_SSAO_FP32_VIEW_DEPTHS;  // Depths reach thousands of units: FP16 adds false occlusion.
  par.Blur.Enable = true;
  par.Blur.Radius = GFSDK_SSAO_BLUR_RADIUS_4;
  par.Blur.Sharpness = 16.0f;
  GFSDK_SSAO_Output_D3D11 out;
  out.pRenderTargetView = ao_[0].ao_rtv.Get();
  out.Blend.Mode = GFSDK_SSAO_OVERWRITE_RGB;
  const GFSDK_SSAO_Status st =
      static_cast<GFSDK_SSAO_Context_D3D11*>(hbao_ctx_)->RenderAO(ctx_.Get(), in, par, out);
  if (st != GFSDK_SSAO_OK) {
    U9R_LOG("hbao: RenderAO failed (status %d), using our AO", int(st));
    hbao_failed_ = true;
    return false;
  }
  return true;
}

}  // namespace u9r::glide
