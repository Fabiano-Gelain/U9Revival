#include "glide2x/renderer.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/shaders.h"
#include "glide2x/window_input.h"

namespace u9r::glide {
namespace {

constexpr UINT kVbBytes = 4u << 20;

struct Res {
  int w, h;
};
// GrScreenResolution_t, GR_RESOLUTION_320x200 = 0 ... 2048x2048 = 0x17.
constexpr Res kResolutions[] = {{320, 200},   {320, 240},   {400, 256},   {512, 384},   {640, 200},   {640, 350},
                                {640, 400},   {640, 480},   {800, 600},   {960, 720},   {856, 480},   {512, 256},
                                {1024, 768},  {1280, 1024}, {1600, 1200}, {400, 300},   {1152, 864},  {1280, 960},
                                {1600, 1024}, {1792, 1344}, {1856, 1392}, {1920, 1440}, {2048, 1536}, {2048, 2048}};

D3D11_BLEND blend_factor(int f, bool src, bool alpha) {
  switch (f) {
    case GR_BLEND_ZERO: return D3D11_BLEND_ZERO;
    case GR_BLEND_SRC_ALPHA: return D3D11_BLEND_SRC_ALPHA;
    case GR_BLEND_SRC_COLOR:
      if (src) return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
      return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case GR_BLEND_DST_ALPHA: return D3D11_BLEND_DEST_ALPHA;
    case GR_BLEND_ONE: return D3D11_BLEND_ONE;
    case GR_BLEND_ONE_MINUS_SRC_ALPHA: return D3D11_BLEND_INV_SRC_ALPHA;
    case GR_BLEND_ONE_MINUS_SRC_COLOR:
      if (src) return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
      return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case GR_BLEND_ONE_MINUS_DST_ALPHA: return D3D11_BLEND_INV_DEST_ALPHA;
    case GR_BLEND_ALPHA_SATURATE:
      // As destination factor this is PREFOG_COLOR; the post-fog color is the closest we have.
      if (src) return D3D11_BLEND_SRC_ALPHA_SAT;
      return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    default: return D3D11_BLEND_ONE;
  }
}

// W-buffer depth is stored as 1/w (reversed: larger is nearer), so the comparison flips.
int reverse_cmp(int f) {
  switch (f) {
    case GR_CMP_LESS: return GR_CMP_GREATER;
    case GR_CMP_LEQUAL: return GR_CMP_GEQUAL;
    case GR_CMP_GREATER: return GR_CMP_LESS;
    case GR_CMP_GEQUAL: return GR_CMP_LEQUAL;
    default: return f;
  }
}

bool plausible(const GrVertex& v) {
  auto in = [](float f, float lo, float hi) { return std::isfinite(f) && f >= lo && f <= hi; };
  return in(v.x, -8192, 8192) && in(v.y, -8192, 8192) && in(v.oow, 1e-7f, 64.0f) && in(v.r, -1, 256) &&
         in(v.g, -1, 256) && in(v.b, -1, 256) && in(v.a, -1, 256);
}

Microsoft::WRL::ComPtr<ID3DBlob> compile(const char* src, size_t len, const char* entry, const char* target) {
  Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
  HRESULT hr = D3DCompile(src, len, "u9r", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                          &code, &errors);
  if (FAILED(hr)) {
    U9R_LOG("d3d11: shader %s failed: %s", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
    return nullptr;
  }
  return code;
}

}  // namespace

// Never destroyed: releasing D3D/DXGI objects from DLL_PROCESS_DETACH (under the loader lock)
// can deadlock and leave u9.exe running after exit. grGlideShutdown releases the GPU resources.
Renderer& renderer() {
  static Renderer* r = new Renderer;
  return *r;
}

bool Renderer::init_device() {
  if (device_) return true;
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
  flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
  D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, &level, 1, D3D11_SDK_VERSION,
                                 &device_, nullptr, &ctx_);
  if (FAILED(hr)) {
    U9R_LOG("d3d11: D3D11CreateDevice failed (0x%08lx)", hr);
    return false;
  }
  Com<IDXGIDevice> dxgi_device;
  Com<IDXGIAdapter> adapter;
  device_.As(&dxgi_device);
  dxgi_device->GetAdapter(&adapter);
  adapter->GetParent(IID_PPV_ARGS(&factory_));
  DXGI_ADAPTER_DESC ad{};
  adapter->GetDesc(&ad);
  U9R_LOG("d3d11: device on %ls", ad.Description);

  auto vs = compile(kShaderSource, sizeof(kShaderSource) - 1, "vs_main", "vs_5_0");
  auto ps = compile(kShaderSource, sizeof(kShaderSource) - 1, "ps_main", "ps_5_0");
  auto vsp = compile(kPresentSource, sizeof(kPresentSource) - 1, "vs_present", "vs_5_0");
  auto psp = compile(kPresentSource, sizeof(kPresentSource) - 1, "ps_present", "ps_5_0");
  auto psl = compile(kPresentSource, sizeof(kPresentSource) - 1, "ps_lfb", "ps_5_0");
  if (!vs || !ps || !vsp || !psp || !psl) return false;
  device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vs_);
  device_->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_);
  device_->CreateVertexShader(vsp->GetBufferPointer(), vsp->GetBufferSize(), nullptr, &vs_present_);
  device_->CreatePixelShader(psp->GetBufferPointer(), psp->GetBufferSize(), nullptr, &ps_present_);
  device_->CreatePixelShader(psl->GetBufferPointer(), psl->GetBufferSize(), nullptr, &ps_lfb_);

  const D3D11_INPUT_ELEMENT_DESC layout[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, pos), D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, color), D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, st), D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0, offsetof(Vertex, oow), D3D11_INPUT_PER_VERTEX_DATA, 0},
  };
  device_->CreateInputLayout(layout, UINT(std::size(layout)), vs->GetBufferPointer(), vs->GetBufferSize(), &layout_);

  auto make_buffer = [&](UINT size, UINT bind, Com<ID3D11Buffer>& out) {
    D3D11_BUFFER_DESC d{size, D3D11_USAGE_DYNAMIC, bind, D3D11_CPU_ACCESS_WRITE, 0, 0};
    return SUCCEEDED(device_->CreateBuffer(&d, nullptr, &out));
  };
  if (!make_buffer(kVbBytes, D3D11_BIND_VERTEX_BUFFER, vb_) ||
      !make_buffer(sizeof(DrawConstants), D3D11_BIND_CONSTANT_BUFFER, cb_draw_) ||
      !make_buffer(16 * 16, D3D11_BIND_CONSTANT_BUFFER, cb_fog_) ||
      !make_buffer(16, D3D11_BIND_CONSTANT_BUFFER, cb_present_)) {
    U9R_LOG("d3d11: buffer creation failed");
    return false;
  }

  D3D11_RASTERIZER_DESC rd{};
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;  // u9.exe never calls grCullMode
  rd.DepthClipEnable = FALSE;     // Glide has no near/far clipping; depth is clamped instead.
  device_->CreateRasterizerState(&rd, &raster_);

  D3D11_SAMPLER_DESC sd{};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.MaxLOD = D3D11_FLOAT32_MAX;
  device_->CreateSamplerState(&sd, &point_clamp_);
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  device_->CreateSamplerState(&sd, &linear_clamp_);

  D3D11_BLEND_DESC bd{};
  bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  device_->CreateBlendState(&bd, &opaque_);
  D3D11_DEPTH_STENCIL_DESC dd{};
  device_->CreateDepthStencilState(&dd, &no_depth_);

  texmem_.init(device_.Get());
  overlay_ready_ = overlay_.init(device_.Get());
  overlay_on_ = config().overlay;
  uint8_t zero_fog[64] = {};
  fog_table(zero_fog);
  return true;
}

bool Renderer::create_targets(HWND hwnd) {
  release_targets();
  hwnd_ = hwnd;

  if (config().borderless) {
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
    SetWindowLongPtrW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & ~(WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_WINDOWEDGE));
    const RECT& m = mi.rcMonitor;
    SetWindowPos(hwnd, HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
  }
  RECT rc{};
  GetClientRect(hwnd, &rc);
  UINT win_w = std::max<LONG>(rc.right - rc.left, 1), win_h = std::max<LONG>(rc.bottom - rc.top, 1);

  DXGI_SWAP_CHAIN_DESC1 sc{};
  sc.Width = win_w;
  sc.Height = win_h;
  sc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sc.SampleDesc.Count = 1;
  sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sc.BufferCount = 2;
  sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  Com<IDXGIFactory5> factory5;
  BOOL tearing = FALSE;
  if (SUCCEEDED(factory_.As(&factory5)) &&
      SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) &&
      tearing) {
    sc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
  }
  allow_tearing_ = tearing != FALSE;
  Com<IDXGISwapChain1> sc1;
  HRESULT hr = factory_->CreateSwapChainForHwnd(device_.Get(), hwnd, &sc, nullptr, nullptr, &sc1);
  if (SUCCEEDED(hr)) hr = sc1.As(&swapchain_);
  if (FAILED(hr)) {
    U9R_LOG("d3d11: CreateSwapChainForHwnd failed (0x%08lx)", hr);
    return false;
  }
  factory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
  Com<ID3D11Texture2D> bb;
  swapchain_->GetBuffer(0, IID_PPV_ARGS(&bb));
  device_->CreateRenderTargetView(bb.Get(), nullptr, &backbuffer_rtv_);

  // Internal target: the game's aspect ratio at the window's full height (or width), so the 3D
  // scene renders at native resolution; the present pass only pillarboxes.
  scene_h_ = win_h;
  scene_w_ = UINT(std::lround(double(win_h) * game_w_ / game_h_));
  if (scene_w_ > win_w) {
    scene_w_ = win_w;
    scene_h_ = UINT(std::lround(double(win_w) * game_h_ / game_w_));
  }
  present_vp_ = {float((win_w - scene_w_) / 2), float((win_h - scene_h_) / 2), float(scene_w_), float(scene_h_), 0, 1};
  RECT view{LONG(present_vp_.TopLeftX), LONG(present_vp_.TopLeftY), LONG(present_vp_.TopLeftX + scene_w_),
            LONG(present_vp_.TopLeftY + scene_h_)};
  set_input_mapping(hwnd, game_w_, game_h_, view);

  D3D11_TEXTURE2D_DESC td{};
  td.Width = scene_w_;
  td.Height = scene_h_;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  device_->CreateTexture2D(&td, nullptr, &scene_);
  device_->CreateRenderTargetView(scene_.Get(), nullptr, &scene_rtv_);
  device_->CreateShaderResourceView(scene_.Get(), nullptr, &scene_srv_);

  td.BindFlags = 0;
  td.Usage = D3D11_USAGE_STAGING;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  device_->CreateTexture2D(&td, nullptr, &readback_);

  td.Format = DXGI_FORMAT_D32_FLOAT;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.CPUAccessFlags = 0;
  td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  device_->CreateTexture2D(&td, nullptr, &depth_);
  device_->CreateDepthStencilView(depth_.Get(), nullptr, &dsv_);

  td.Width = game_w_;
  td.Height = game_h_;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  device_->CreateTexture2D(&td, nullptr, &lfb_tex_);
  device_->CreateShaderResourceView(lfb_tex_.Get(), nullptr, &lfb_srv_);
  lfb_read_.assign(size_t(game_w_) * game_h_, 0);
  lfb_write_.assign(size_t(game_w_) * game_h_, 0);

  if (!scene_rtv_ || !dsv_ || !readback_ || !lfb_srv_) {
    U9R_LOG("d3d11: render target creation failed");
    return false;
  }
  float black[4] = {0, 0, 0, 1};
  ctx_->ClearRenderTargetView(scene_rtv_.Get(), black);
  ctx_->ClearDepthStencilView(dsv_.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);
  U9R_LOG("d3d11: game %dx%d, window %ux%u, scene %ux%u", game_w_, game_h_, win_w, win_h, scene_w_, scene_h_);
  pipeline_bound_ = false;
  return true;
}

void Renderer::release_targets() {
  if (ctx_) {
    ctx_->ClearState();
    ctx_->Flush();
  }
  backbuffer_rtv_.Reset();
  swapchain_.Reset();
  scene_.Reset();
  scene_rtv_.Reset();
  scene_srv_.Reset();
  depth_.Reset();
  dsv_.Reset();
  readback_.Reset();
  lfb_tex_.Reset();
  lfb_srv_.Reset();
  pipeline_bound_ = false;
}

bool Renderer::open(HWND hwnd, int resolution, int refresh, int color_format, int origin) {
  if (!hwnd) hwnd = GetActiveWindow();
  if (!hwnd) {
    U9R_LOG("glide: grSstWinOpen without a window");
    return false;
  }
  if (resolution >= 0 && resolution < int(std::size(kResolutions))) {
    game_w_ = kResolutions[resolution].w;
    game_h_ = kResolutions[resolution].h;
  } else {
    U9R_LOG("glide: unsupported resolution %d, using 640x480", resolution);
    game_w_ = 640;
    game_h_ = 480;
  }
  color_format_ = color_format;
  origin_ = origin;
  // GrScreenRefresh_t: 60, 70, 72, 75, 80, 90, 100, 85, 120 Hz.
  constexpr int kRefreshHz[] = {60, 70, 72, 75, 80, 90, 100, 85, 120};
  int hz = refresh >= 0 && refresh < int(std::size(kRefreshHz)) ? kRefreshHz[refresh] : 60;
  if (config().fps_limit > 0) hz = config().fps_limit;
  LARGE_INTEGER freq;
  QueryPerformanceFrequency(&freq);
  frame_period_qpc_ = double(freq.QuadPart) / hz;
  next_frame_qpc_ = 0;
  if (!init_device() || !create_targets(hwnd)) return false;
  st_ = GlideState{};
  dirty_ = true;
  constants_valid_ = false;
  verts_.clear();
  return true;
}

void Renderer::close() {
  flush();
  release_targets();
  texmem_.reset();
}

void Renderer::bind_pipeline() {
  if (pipeline_bound_) return;
  UINT stride = sizeof(Vertex), offset = 0;
  ctx_->IASetInputLayout(layout_.Get());
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx_->IASetVertexBuffers(0, 1, vb_.GetAddressOf(), &stride, &offset);
  ctx_->VSSetShader(vs_.Get(), nullptr, 0);
  ctx_->PSSetShader(ps_.Get(), nullptr, 0);
  ID3D11Buffer* cbs[] = {cb_draw_.Get(), cb_fog_.Get()};
  ctx_->PSSetConstantBuffers(0, 2, cbs);
  ctx_->PSSetSamplers(2, 1, point_clamp_.GetAddressOf());
  ctx_->RSSetState(raster_.Get());
  D3D11_VIEWPORT vp{0, 0, float(scene_w_), float(scene_h_), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  ctx_->OMSetRenderTargets(1, scene_rtv_.GetAddressOf(), dsv_.Get());
  pipeline_bound_ = true;
  constants_valid_ = false;
}

void Renderer::unpack_color(GrColor_t c, float out[4]) const {
  uint32_t b0 = c >> 24, b1 = (c >> 16) & 0xff, b2 = (c >> 8) & 0xff, b3 = c & 0xff;
  uint32_t r, g, b, a;
  switch (color_format_) {
    case GR_COLORFORMAT_ABGR: a = b0, b = b1, g = b2, r = b3; break;
    case GR_COLORFORMAT_RGBA: r = b0, g = b1, b = b2, a = b3; break;
    case GR_COLORFORMAT_BGRA: b = b0, g = b1, r = b2, a = b3; break;
    default: a = b0, r = b1, g = b2, b = b3; break;
  }
  out[0] = r / 255.0f;
  out[1] = g / 255.0f;
  out[2] = b / 255.0f;
  out[3] = a / 255.0f;
}

void Renderer::snapshot() {
  Snapshot s{};
  DrawConstants& c = s.c;
  c.cc[0] = st_.cc_func, c.cc[1] = st_.cc_factor, c.cc[2] = st_.cc_local, c.cc[3] = st_.cc_other;
  c.ac[0] = st_.ac_func, c.ac[1] = st_.ac_factor, c.ac[2] = st_.ac_local, c.ac[3] = st_.ac_other;
  const TmuState& t0 = st_.tmu[0];
  const TmuState& t1 = st_.tmu[1];
  c.tc0[0] = t0.rgb_func, c.tc0[1] = t0.rgb_factor, c.tc0[2] = t0.alpha_func, c.tc0[3] = t0.alpha_factor;
  c.tc1[0] = t1.rgb_func, c.tc1[1] = t1.rgb_factor, c.tc1[2] = t1.alpha_func, c.tc1[3] = t1.alpha_factor;
  c.flags[0] = (st_.cc_invert ? 1 : 0) | (st_.ac_invert ? 2 : 0) | (t0.rgb_invert ? 4 : 0) |
               (t0.alpha_invert ? 8 : 0) | (t1.rgb_invert ? 16 : 0) | (t1.alpha_invert ? 32 : 0) |
               (st_.chroma ? 64 : 0);
  c.flags[1] = st_.alpha_test_func;
  c.flags[2] = st_.fog_mode;
  unpack_color(st_.constant_color, c.constant_color);
  unpack_color(st_.fog_color, c.fog_color);
  unpack_color(st_.chroma_color, c.chroma_color);
  c.misc[0] = float(st_.alpha_ref);

  for (int i = 0; i < kNumTmus; ++i) {
    const TmuState& t = st_.tmu[i];
    // Glide s/t span 0..256 along the texture's longer side, at every LOD.
    int w = t.aspect <= 3 ? 8 : 8 >> (t.aspect - 3);  // relative size, 1..8
    int h = t.aspect >= 3 ? 8 : 8 >> (3 - t.aspect);
    c.tex_scale[i * 2 + 0] = 8.0f / (256.0f * w);
    c.tex_scale[i * 2 + 1] = 8.0f / (256.0f * h);
    s.srv[i] = t.sourced ? texmem_.resolve(i, t.addr) : nullptr;
    s.sampler[i] = uint32_t(t.min_filter) | (t.mag_filter << 1) | (t.clamp_s << 2) | (t.clamp_t << 3) |
                   ((t.mipmap_mode != GR_MIPMAP_DISABLE) << 4) |
                   // NEAREST_DITHER dithers between two mip levels on the Voodoo; a linear mip blend is the
                   // noise-free equivalent (stock nGlide also maps it to D3DTEXF_LINEAR). u9.exe uses it.
                   ((t.lod_blend != 0 || t.mipmap_mode == GR_MIPMAP_NEAREST_DITHER) << 5);
    s.lod_bias[i] = t.lod_bias;
  }

  s.blend = uint32_t(st_.blend_rgb_src) | (st_.blend_rgb_dst << 8) | (st_.blend_a_src << 16) | (st_.blend_a_dst << 24);
  if (st_.depth_mode == GR_DEPTHBUFFER_DISABLE) {
    s.depth = 0;
  } else {
    bool w_mode = st_.depth_mode == GR_DEPTHBUFFER_WBUFFER || st_.depth_mode == GR_DEPTHBUFFER_WBUFFER_COMPARE_TO_BIAS;
    int func = w_mode ? reverse_cmp(st_.depth_func) : st_.depth_func;
    s.depth = 1 | (uint32_t(func) << 1) | (st_.depth_mask ? 16 : 0);
  }

  if (std::memcmp(&s, &snap_, sizeof(s)) != 0) {
    flush();
    snap_ = s;
  }
  dirty_ = false;
}

// which: 0 = first draw of the frame (opens the disjoint query), 1 = scene done, 2 = present pass done.
void Renderer::gpu_mark(int which) {
  if (!config().trace_present || !device_) return;
  GpuFrame& f = gpu_frames_[gpu_frame_ % std::size(gpu_frames_)];
  if (which == 0) {
    if (gpu_frame_open_ || f.pending) return;
    if (!f.disjoint) {
      D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
      device_->CreateQuery(&d, &f.disjoint);
      d.Query = D3D11_QUERY_TIMESTAMP;
      for (auto& q : f.ts) device_->CreateQuery(&d, &q);
    }
    ctx_->Begin(f.disjoint.Get());
    gpu_frame_open_ = true;
  }
  if (!gpu_frame_open_) return;
  ctx_->End(f.ts[which].Get());
  if (which == 2) {
    ctx_->End(f.disjoint.Get());
    f.pending = true;
    f.index = gpu_frame_++;
    gpu_frame_open_ = false;
  }
}

void Renderer::gpu_collect(std::string& out) {
  for (GpuFrame& f : gpu_frames_) {
    if (!f.pending) continue;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
    uint64_t t[3];
    if (ctx_->GetData(f.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
    bool ok = true;
    for (int i = 0; i < 3; ++i) {
      ok = ok && ctx_->GetData(f.ts[i].Get(), &t[i], sizeof(t[i]), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    }
    if (!ok) continue;
    f.pending = false;
    if (dj.Disjoint) continue;
    auto ms = [&](uint64_t a, uint64_t b) { return 1000.0 * double(int64_t(b - a)) / double(dj.Frequency); };
    char line[160];
    std::snprintf(line, sizeof(line), "gp n=%u idle_before=%.2f scene=%.2f present_pass=%.2f\n", f.index,
                  gpu_prev_end_ ? ms(gpu_prev_end_, t[0]) : -1.0, ms(t[0], t[1]), ms(t[1], t[2]));
    out += line;
    gpu_prev_end_ = t[2];
  }
}

void Renderer::flush() {
  if (verts_.empty() || !scene_rtv_) {
    verts_.clear();
    return;
  }
  bind_pipeline();
  gpu_mark(0);

  if (!constants_valid_ || std::memcmp(&uploaded_.c, &snap_.c, sizeof(DrawConstants)) != 0) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx_->Map(cb_draw_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
      std::memcpy(m.pData, &snap_.c, sizeof(DrawConstants));
      ctx_->Unmap(cb_draw_.Get(), 0);
    }
    uploaded_.c = snap_.c;
    constants_valid_ = true;
  }
  ctx_->OMSetBlendState(blend_state(snap_.blend), nullptr, 0xffffffff);
  ctx_->OMSetDepthStencilState(depth_state(snap_.depth), 0);
  ID3D11SamplerState* samplers[kNumTmus];
  for (int i = 0; i < kNumTmus; ++i) samplers[i] = sampler_state(snap_.sampler[i], snap_.lod_bias[i]);
  ctx_->PSSetSamplers(0, kNumTmus, samplers);
  ctx_->PSSetShaderResources(0, kNumTmus, snap_.srv);

  size_t done = 0;
  while (done < verts_.size()) {
    UINT chunk = std::min<UINT>(UINT(verts_.size() - done), (kVbBytes / sizeof(Vertex)) / 3 * 3);
    UINT chunk_bytes = chunk * sizeof(Vertex);
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (vb_offset_ + chunk_bytes > kVbBytes) {
      vb_offset_ = 0;
      mode = D3D11_MAP_WRITE_DISCARD;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx_->Map(vb_.Get(), 0, mode, 0, &m))) break;
    std::memcpy(static_cast<uint8_t*>(m.pData) + vb_offset_, verts_.data() + done, chunk_bytes);
    ctx_->Unmap(vb_.Get(), 0);
    ctx_->Draw(chunk, vb_offset_ / sizeof(Vertex));
    vb_offset_ += chunk_bytes;
    done += chunk;
  }
  verts_.clear();
}

ID3D11BlendState* Renderer::blend_state(uint32_t key) {
  auto& slot = blend_cache_[key];
  if (!slot) {
    int rs = key & 0xff, rd = (key >> 8) & 0xff, as = (key >> 16) & 0xff, ad = key >> 24;
    D3D11_BLEND_DESC bd{};
    auto& rt = bd.RenderTarget[0];
    rt.BlendEnable = !(rs == GR_BLEND_ONE && rd == GR_BLEND_ZERO && as == GR_BLEND_ONE && ad == GR_BLEND_ZERO);
    rt.SrcBlend = blend_factor(rs, true, false);
    rt.DestBlend = blend_factor(rd, false, false);
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = blend_factor(as, true, true);
    rt.DestBlendAlpha = blend_factor(ad, false, true);
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    device_->CreateBlendState(&bd, &slot);
  }
  return slot.Get();
}

ID3D11DepthStencilState* Renderer::depth_state(uint32_t key) {
  auto& slot = depth_cache_[key];
  if (!slot) {
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = key & 1;
    dd.DepthFunc = D3D11_COMPARISON_FUNC(((key >> 1) & 7) + 1);  // GR_CMP_* + 1 == D3D11_COMPARISON_*
    dd.DepthWriteMask = (key & 16) ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    device_->CreateDepthStencilState(&dd, &slot);
  }
  return slot.Get();
}

ID3D11SamplerState* Renderer::sampler_state(uint32_t key, float lod_bias) {
  uint32_t bias_bits;
  std::memcpy(&bias_bits, &lod_bias, 4);
  auto& slot = sampler_cache_[(uint64_t(bias_bits) << 32) | key];
  if (!slot) {
    D3D11_SAMPLER_DESC sd{};
    UINT min = key & 1, mag = (key >> 1) & 1, mip = (key >> 5) & 1;
    sd.Filter = D3D11_FILTER((min << 4) | (mag << 2) | mip);
    sd.AddressU = (key & 4) ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressV = (key & 8) ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MipLODBias = lod_bias;
    sd.MaxLOD = (key & 16) ? D3D11_FLOAT32_MAX : 0.0f;
    device_->CreateSamplerState(&sd, &slot);
  }
  return slot.Get();
}

void Renderer::push(const GrVertex& v) {
  Vertex o;
  float oow = v.oow > 0.0f ? v.oow : 1.0f;
  float w = 1.0f / oow;
  float x = v.x * (2.0f / game_w_) - 1.0f;
  float y = v.y * (2.0f / game_h_);
  y = origin_ == GR_ORIGIN_LOWER_LEFT ? y - 1.0f : 1.0f - y;

  float depth = 0.0f;
  switch (st_.depth_mode) {
    case GR_DEPTHBUFFER_WBUFFER:
    case GR_DEPTHBUFFER_WBUFFER_COMPARE_TO_BIAS: depth = std::min(oow, 1.0f); break;
    case GR_DEPTHBUFFER_ZBUFFER:
    case GR_DEPTHBUFFER_ZBUFFER_COMPARE_TO_BIAS: depth = std::clamp(v.ooz / 65535.0f, 0.0f, 1.0f); break;
  }
  // Clip w = 1/oow makes the rasterizer interpolate s, t perspective-correctly, exactly like
  // Glide's s/w, t/w, 1/w iterators; depth and color stay linear in screen space.
  o.pos[0] = x * w;
  o.pos[1] = y * w;
  o.pos[2] = depth * w;
  o.pos[3] = w;
  o.color[0] = v.r / 255.0f;
  o.color[1] = v.g / 255.0f;
  o.color[2] = v.b / 255.0f;
  o.color[3] = v.a / 255.0f;
  o.st[0] = v.tmuvtx[0].sow * w;
  o.st[1] = v.tmuvtx[0].tow * w;
  o.st[2] = v.tmuvtx[1].sow * w;
  o.st[3] = v.tmuvtx[1].tow * w;
  o.oow = oow;
  verts_.push_back(o);
}

void Renderer::push_tri(const GrVertex& a, const GrVertex& b, const GrVertex& c) {
  if (dirty_) snapshot();
  push(a);
  push(b);
  push(c);
}

void Renderer::draw_triangle(const GrVertex* a, const GrVertex* b, const GrVertex* c) {
  if (a && b && c) push_tri(*a, *b, *c);
}

void Renderer::detect_vertex_stride(int count, const GrVertex* list) {
  int n = std::min(count, 4);
  bool ok[2] = {true, true};
  const int strides[2] = {60, 72};
  for (int s = 0; s < 2; ++s) {
    for (int i = 1; i < n; ++i) {
      ok[s] = ok[s] && plausible(*reinterpret_cast<const GrVertex*>(reinterpret_cast<const char*>(list) + i * strides[s]));
    }
  }
  if (ok[0] != ok[1]) {
    vertex_stride_ = ok[0] ? 60 : 72;
    U9R_LOG("glide: GrVertex stride detected as %d bytes", vertex_stride_);
  }
}

const GrVertex& Renderer::vertex_at(const GrVertex* list, int i) {
  int stride = vertex_stride_ ? vertex_stride_ : 60;
  return *reinterpret_cast<const GrVertex*>(reinterpret_cast<const char*>(list) + i * stride);
}

void Renderer::draw_polygon(int count, const GrVertex* list) {
  if (!list || count < 3) return;
  if (!vertex_stride_) detect_vertex_stride(count, list);
  for (int i = 1; i + 1 < count; ++i) push_tri(vertex_at(list, 0), vertex_at(list, i), vertex_at(list, i + 1));
}

void Renderer::draw_line(const GrVertex* a, const GrVertex* b) {
  if (!a || !b) return;
  float dx = b->x - a->x, dy = b->y - a->y;
  float len = std::sqrt(dx * dx + dy * dy);
  if (len <= 0.0f) return;
  float nx = -dy / len * 0.5f, ny = dx / len * 0.5f;
  GrVertex q[4] = {*a, *a, *b, *b};
  q[0].x += nx, q[0].y += ny, q[1].x -= nx, q[1].y -= ny;
  q[2].x -= nx, q[2].y -= ny, q[3].x += nx, q[3].y += ny;
  push_tri(q[0], q[1], q[2]);
  push_tri(q[0], q[2], q[3]);
}

void Renderer::draw_point(const GrVertex* a) {
  if (!a) return;
  GrVertex q[4] = {*a, *a, *a, *a};
  q[1].x += 1, q[2].x += 1, q[2].y += 1, q[3].y += 1;
  push_tri(q[0], q[1], q[2]);
  push_tri(q[0], q[2], q[3]);
}

void Renderer::tex_source(int tmu, uint32_t addr, const GrTexInfo& info) {
  if (tmu < 0 || tmu >= kNumTmus) return;
  TmuState& t = st_.tmu[tmu];
  t.addr = addr;
  t.small_lod = info.smallLod;
  t.large_lod = info.largeLod;
  t.aspect = info.aspectRatio;
  t.format = info.format;
  t.sourced = true;
  dirty_ = true;
}

void Renderer::tex_download(int tmu, uint32_t addr, const GrTexInfo& info) {
  if (!device_) return;
  // The batch may reference the texture being replaced.
  flush();
  texmem_.download(tmu, addr, info);
  snap_.srv[0] = snap_.srv[1] = nullptr;
  dirty_ = true;
}

void Renderer::tex_download_table(int tmu, int type, const void* data, int start, int end) {
  flush();
  texmem_.download_table(tmu, type, data, start, end);
  dirty_ = true;
}

void Renderer::fog_table(const uint8_t* table) {
  if (!cb_fog_ || !table) return;
  flush();
  float f[64];
  for (int i = 0; i < 64; ++i) f[i] = table[i] / 255.0f;
  D3D11_MAPPED_SUBRESOURCE m;
  if (SUCCEEDED(ctx_->Map(cb_fog_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
    std::memcpy(m.pData, f, sizeof(f));
    ctx_->Unmap(cb_fog_.Get(), 0);
  }
}

void Renderer::clear(GrColor_t color, uint8_t alpha, uint16_t depth) {
  if (!scene_rtv_) return;
  flush();
  float c[4];
  unpack_color(color, c);
  c[3] = alpha / 255.0f;
  ctx_->ClearRenderTargetView(scene_rtv_.Get(), c);
  if (st_.depth_mask) {
    bool w_mode = st_.depth_mode == GR_DEPTHBUFFER_WBUFFER || st_.depth_mode == GR_DEPTHBUFFER_WBUFFER_COMPARE_TO_BIAS;
    float d = w_mode ? (depth >= 0xfff0 ? 0.0f : 1.0f) : depth / 65535.0f;
    ctx_->ClearDepthStencilView(dsv_.Get(), D3D11_CLEAR_DEPTH, d, 0);
  }
}

void Renderer::draw_fullscreen(ID3D11ShaderResourceView* srv, ID3D11PixelShader* ps, ID3D11SamplerState* smp) {
  ctx_->IASetInputLayout(nullptr);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx_->VSSetShader(vs_present_.Get(), nullptr, 0);
  ctx_->PSSetShader(ps, nullptr, 0);
  ctx_->PSSetShaderResources(0, 1, &srv);
  ctx_->PSSetSamplers(0, 1, &smp);
  ctx_->PSSetConstantBuffers(0, 1, cb_present_.GetAddressOf());
  ctx_->OMSetBlendState(opaque_.Get(), nullptr, 0xffffffff);
  ctx_->OMSetDepthStencilState(no_depth_.Get(), 0);
  ctx_->RSSetState(raster_.Get());
  ctx_->Draw(3, 0);
  ID3D11ShaderResourceView* none[kNumTmus] = {};
  ctx_->PSSetShaderResources(0, kNumTmus, none);
  pipeline_bound_ = false;
  snap_ = Snapshot{};
  dirty_ = true;
}

// grBufferSwap blocks until the next emulated Voodoo refresh, like stock nGlide (whose swap takes
// ~12.7 ms of the 16 ms frame). u9.exe's own frame limiter otherwise waits between reading a mouse
// message and warping the cursor (14 ms apart instead of 0.24 ms, measured with TraceInput), so
// motion during the wait is applied against a stale position and the camera jitters back and forth.
void Renderer::pace_frame() {
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  const int64_t period = int64_t(frame_period_qpc_);
  if (next_frame_qpc_ == 0 || now.QuadPart - next_frame_qpc_ > period) {
    next_frame_qpc_ = now.QuadPart + period;  // First frame, or fell behind: restart the cadence.
    return;
  }
  LARGE_INTEGER freq;
  QueryPerformanceFrequency(&freq);
  for (;;) {
    QueryPerformanceCounter(&now);
    int64_t left = next_frame_qpc_ - now.QuadPart;
    if (left <= 0) break;
    double ms = 1000.0 * double(left) / double(freq.QuadPart);
    if (ms > 2.0) Sleep(DWORD(ms - 1.5));  // Timer resolution is 1 ms (timeBeginPeriod in grGlideInit).
    else YieldProcessor();
  }
  next_frame_qpc_ += period;
}

namespace {

// [Debug] TracePresent: per-frame swap timing and DXGI frame statistics (which vblank each present
// reached), buffered and logged every 120 frames so file writes do not disturb the timing.
struct PresentTrace {
  std::string buf;
  unsigned frames = 0;
  LARGE_INTEGER freq{};
  double ms(int64_t qpc) const { return 1000.0 * double(qpc) / double(freq.QuadPart); }
} g_ptrace;

int64_t qpc_now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

}  // namespace

void Renderer::swap() {
  if (!swapchain_) return;
  const bool trace = config().trace_present;
  const int64_t t_enter = qpc_now();
  flush();
  gpu_mark(1);
  pace_frame();
  const int64_t t_paced = qpc_now();

  float params[4] = {1.0f / gamma_, 0, 0, 0};
  D3D11_MAPPED_SUBRESOURCE m;
  if (SUCCEEDED(ctx_->Map(cb_present_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
    std::memcpy(m.pData, params, sizeof(params));
    ctx_->Unmap(cb_present_.Get(), 0);
  }
  float black[4] = {0, 0, 0, 1};
  ctx_->OMSetRenderTargets(1, backbuffer_rtv_.GetAddressOf(), nullptr);
  ctx_->ClearRenderTargetView(backbuffer_rtv_.Get(), black);
  ctx_->RSSetViewports(1, &present_vp_);
  bool exact = UINT(present_vp_.Width) == scene_w_ && UINT(present_vp_.Height) == scene_h_;
  draw_fullscreen(scene_srv_.Get(), ps_present_.Get(), exact ? point_clamp_.Get() : linear_clamp_.Get());

  const int64_t t_present = qpc_now();
  if (last_present_qpc_) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    overlay_.add_frame(float(1000.0 * double(t_present - last_present_qpc_) / double(f.QuadPart)));
  }
  last_present_qpc_ = t_present;
  // Polled here because the game owns the window procedure; edge-triggered, foreground only.
  bool key = GetForegroundWindow() == hwnd_ && (GetAsyncKeyState(config().overlay_key) & 0x8000);
  if (key && !overlay_key_down_) overlay_on_ = !overlay_on_;
  overlay_key_down_ = key;
  if (overlay_on_ && overlay_ready_) {
    D3D11_TEXTURE2D_DESC bd;
    Com<ID3D11Texture2D> bb;
    swapchain_->GetBuffer(0, IID_PPV_ARGS(&bb));
    bb->GetDesc(&bd);
    overlay_.draw(ctx_.Get(), bd.Width, bd.Height);
  }
  gpu_mark(2);
  // Default (VSync=0) matches stock nGlide (PresentMon: D3D9, sync interval 0, tearing allowed,
  // independent flip): pace_frame sets the cadence and a VRR display scans each frame out ~4 ms
  // after Present. Sync interval 1 added a variable flip delay that pushed frames past the panel's
  // 48 Hz hold limit, so it repeated the old image (11-15% of frames >3 ms off vs 2% for nGlide).
  const bool vsync = config().vsync;
  HRESULT hr = swapchain_->Present(vsync ? 1 : 0, !vsync && allow_tearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0);
  if (FAILED(hr)) U9R_LOG("d3d11: Present failed (0x%08lx)", hr);
  if (trace) {
    const int64_t t_done = qpc_now();
    if (!g_ptrace.freq.QuadPart) {
      QueryPerformanceFrequency(&g_ptrace.freq);
      DEVMODEW dm{};
      dm.dmSize = sizeof(dm);
      EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm);
      U9R_LOG("present trace: display %lu Hz, vsync %d, tearing %d", dm.dmDisplayFrequency, vsync, allow_tearing_);
    }
    DXGI_FRAME_STATISTICS fs{};
    HRESULT fhr = swapchain_->GetFrameStatistics(&fs);
    UINT last = 0;
    swapchain_->GetLastPresentCount(&last);
    // DXGI_FRAME_PRESENTATION_MODE: 0 composed (DWM), 1 overlay, 2 none, 3 composition failure.
    int mode = -1;
    Com<IDXGISwapChainMedia> media;
    DXGI_FRAME_STATISTICS_MEDIA fsm{};
    if (SUCCEEDED(swapchain_.As(&media)) && SUCCEEDED(media->GetFrameStatisticsMedia(&fsm))) {
      mode = int(fsm.CompositionMode);
    }
    char line[200];
    std::snprintf(line, sizeof(line),
                  "pr t=%.2f flush+pace=%.2f present=%.2f last=%u stats=%08lx pc=%u prc=%u src=%u sync=%.2f mode=%d\n",
                  g_ptrace.ms(t_enter), g_ptrace.ms(t_paced - t_enter), g_ptrace.ms(t_done - t_present), last,
                  static_cast<unsigned long>(fhr), fs.PresentCount, fs.PresentRefreshCount, fs.SyncRefreshCount,
                  g_ptrace.ms(fs.SyncQPCTime.QuadPart), mode);
    g_ptrace.buf += line;
    gpu_collect(g_ptrace.buf);
    if (++g_ptrace.frames % 120 == 0) {
      U9R_LOG("present trace block\n%s", g_ptrace.buf.c_str());
      g_ptrace.buf.clear();
    }
  }
  // FLIP_DISCARD unbinds the back buffer after Present.
  ctx_->OMSetRenderTargets(0, nullptr, nullptr);
}

void Renderer::read_back() {
  flush();
  ctx_->CopyResource(readback_.Get(), scene_.Get());
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(readback_.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
  for (int y = 0; y < game_h_; ++y) {
    UINT sy = UINT((y + 0.5) * scene_h_ / game_h_);
    const auto* row = reinterpret_cast<const uint8_t*>(m.pData) + size_t(sy) * m.RowPitch;
    uint16_t* out = lfb_read_.data() + size_t(y) * game_w_;
    for (int x = 0; x < game_w_; ++x) {
      const uint8_t* p = row + size_t((x + 0.5) * scene_w_ / game_w_) * 4;
      out[x] = uint16_t(((p[0] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[2] >> 3));
    }
  }
  ctx_->Unmap(readback_.Get(), 0);
}

bool Renderer::lfb_lock(int type, int buffer, int write_mode, int origin, GrLfbInfo* info) {
  if (!info || !scene_) return false;
  if ((type & 1) == GR_LFB_READ_ONLY) {
    if (buffer == GR_BUFFER_AUXBUFFER) {
      std::fill(lfb_read_.begin(), lfb_read_.end(), uint16_t(0));
    } else {
      read_back();
    }
    info->lfbPtr = lfb_read_.data();
    info->strideInBytes = game_w_ * 2;
    info->writeMode = GR_LFBWRITEMODE_565;
    info->origin = GR_ORIGIN_UPPER_LEFT;
    return true;
  }

  if (write_mode == GR_LFBWRITEMODE_ANY) write_mode = GR_LFBWRITEMODE_565;
  bool wide = write_mode == GR_LFBWRITEMODE_888 || write_mode == GR_LFBWRITEMODE_8888;
  if (!wide && write_mode != GR_LFBWRITEMODE_565 && write_mode != GR_LFBWRITEMODE_555 &&
      write_mode != GR_LFBWRITEMODE_1555) {
    U9R_LOG("glide: unsupported LFB write mode %d", write_mode);
    return false;
  }
  // We cannot see which pixels the game writes, so unwritten pixels keep a magenta key and are
  // skipped when the buffer is composited on unlock.
  uint32_t key = wide ? 0x00ff00ffu : (write_mode == GR_LFBWRITEMODE_565 ? 0xf81fu : 0x7c1fu);
  if (wide) {
    std::fill(lfb_write_.begin(), lfb_write_.end(), key);
  } else {
    auto* p16 = reinterpret_cast<uint16_t*>(lfb_write_.data());
    std::fill(p16, p16 + lfb_write_.size(), uint16_t(key));
  }
  lfb_write_locked_ = true;
  lfb_write_mode_ = write_mode;
  lfb_origin_ = origin;
  info->lfbPtr = lfb_write_.data();
  info->strideInBytes = game_w_ * (wide ? 4 : 2);
  info->writeMode = write_mode;
  info->origin = origin;
  return true;
}

void Renderer::lfb_unlock(int type, int buffer) {
  if ((type & 1) != GR_LFB_WRITE_ONLY || !lfb_write_locked_) return;
  lfb_write_locked_ = false;

  bool wide = lfb_write_mode_ == GR_LFBWRITEMODE_888 || lfb_write_mode_ == GR_LFBWRITEMODE_8888;
  std::vector<uint32_t> rgba(lfb_write_.size());
  const auto* p16 = reinterpret_cast<const uint16_t*>(lfb_write_.data());
  bool any = false;
  for (int y = 0; y < game_h_; ++y) {
    int sy = lfb_origin_ == GR_ORIGIN_LOWER_LEFT ? game_h_ - 1 - y : y;
    for (int x = 0; x < game_w_; ++x) {
      size_t i = size_t(sy) * game_w_ + x;
      uint32_t r, g, b;
      bool written;
      if (wide) {
        uint32_t v = lfb_write_[i];
        written = (v & 0xffffff) != 0xff00ff;
        r = (v >> 16) & 0xff, g = (v >> 8) & 0xff, b = v & 0xff;
      } else {
        uint16_t v = p16[i];
        if (lfb_write_mode_ == GR_LFBWRITEMODE_565) {
          written = v != 0xf81f;
          r = (v >> 11) << 3, g = ((v >> 5) & 63) << 2, b = (v & 31) << 3;
        } else {
          written = (v & 0x7fff) != 0x7c1f;
          r = ((v >> 10) & 31) << 3, g = ((v >> 5) & 31) << 3, b = (v & 31) << 3;
        }
      }
      any |= written;
      rgba[size_t(y) * game_w_ + x] = r | (g << 8) | (b << 16) | (written ? 0xff000000u : 0);
    }
  }
  if (!any) return;

  flush();
  ctx_->UpdateSubresource(lfb_tex_.Get(), 0, nullptr, rgba.data(), game_w_ * 4, 0);
  D3D11_VIEWPORT vp{0, 0, float(scene_w_), float(scene_h_), 0, 1};
  ctx_->OMSetRenderTargets(1, scene_rtv_.GetAddressOf(), nullptr);
  ctx_->RSSetViewports(1, &vp);
  draw_fullscreen(lfb_srv_.Get(), ps_lfb_.Get(), point_clamp_.Get());
  // Front-buffer writes are visible without a swap on real hardware.
  if (buffer == GR_BUFFER_FRONTBUFFER) swap();
}

bool Renderer::lfb_read_region(int buffer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t stride,
                               void* dst) {
  if (!dst || !scene_ || buffer == GR_BUFFER_AUXBUFFER) return false;
  if (x + w > uint32_t(game_w_) || y + h > uint32_t(game_h_)) return false;
  read_back();
  for (uint32_t row = 0; row < h; ++row) {
    std::memcpy(static_cast<uint8_t*>(dst) + size_t(row) * stride, lfb_read_.data() + size_t(y + row) * game_w_ + x,
                w * 2);
  }
  return true;
}

}  // namespace u9r::glide
