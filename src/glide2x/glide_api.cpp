#include "glide2x/glide_api.h"

#include <windows.h>
#include <timeapi.h>

#include <cstdarg>
#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_map>

#include "core/config.h"
#include "core/crash_log.h"
#include "core/log.h"
#include "glide2x/camera_patch.h"
#include "glide2x/frame_trace.h"
#include "glide2x/actor_check.h"
#include "glide2x/actor_height.h"
#include "glide2x/space_trace.h"
#include "glide2x/draw_distance.h"
#include "glide2x/memory_log.h"
#include "glide2x/renderer.h"
#include "glide2x/strafe.h"
#include "glide2x/texture_slots.h"
#include "glide2x/textures.h"

namespace u9r::glide {
namespace {

Renderer& r() { return renderer(); }
GlideState& st() { return renderer().state(); }

template <class T, class V>
void set(T& field, V value) {
  if (field != T(value)) {
    field = T(value);
    r().state_changed();
  }
}

// [Debug] TraceGlide: logs each distinct texture-state combination once, to see what u9.exe asks for.
void log_once(const char* fmt, ...) {
  static std::unordered_map<std::string, int> seen;
  if (!config().trace_glide) return;
  char key[128];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(key, sizeof(key), fmt, args);
  va_end(args);
  if (seen.emplace(key, 0).second) U9R_LOG("glide state: %s", key);
}

TmuState* tmu_state(int tmu) { return tmu >= 0 && tmu < kNumTmus ? &st().tmu[tmu] : nullptr; }

// grGlideGetState callers pass an opaque buffer whose size depends on the SDK version, so the
// state lives here, keyed by the buffer address, and the buffer itself is never written.
std::unordered_map<const void*, GlideState> g_saved_states;

}  // namespace

extern "C" {

// u9.exe times its frames with timeGetTime and never raises the timer resolution itself; at the
// default ~15.6 ms resolution its frame deltas alternate between ~0 and ~31 ms and camera motion
// judders. Stock nGlide raises it as a side effect.
static void __stdcall impl_grGlideInit() {
  timeBeginPeriod(1);
  U9R_LOG("glide: grGlideInit (d3d11)");
}
static void __stdcall impl_grGlideShutdown() {
  r().close();
  timeEndPeriod(1);
}

static FxBool __stdcall impl_grSstQueryBoards(GrHwConfiguration* hw) {
  if (hw) hw->num_sst = 1;
  return 1;
}

static FxBool __stdcall impl_grSstQueryHardware(GrHwConfiguration* hw) {
  if (!hw) return 0;
  const int mb = texture_slots::memory_mb();
  hw->num_sst = 1;
  hw->sst0.type = GR_SSTTYPE_Voodoo2;
  hw->sst0.config = {4, 2, kNumTmus, 0, {{1, mb}, {1, mb}}};
  return 1;
}

static void __stdcall impl_grSstSelect(int) {}
static void __stdcall impl_grSstIdle() {}
static FxBool __stdcall impl_grSstControl(FxU32) { return 1; }

// Movie skip freeze diagnostic: every window of this process (top level and children of each) shortly
// after each grSstWinOpen, to see whether the movie wrapper left a visible window over the game.
static int g_frames_since_open = -1;

static BOOL CALLBACK log_process_window(HWND w, LPARAM depth) {
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (pid != GetCurrentProcessId()) return TRUE;
  char cls[64] = {};
  GetClassNameA(w, cls, sizeof(cls));
  RECT r{};
  GetWindowRect(w, &r);
  U9R_LOG("window list: %*s%p class=%s rect=(%ld,%ld)-(%ld,%ld) style=%08lx exstyle=%08lx visible=%d", int(depth) * 2,
          "", w, cls, r.left, r.top, r.right, r.bottom, GetWindowLongA(w, GWL_STYLE), GetWindowLongA(w, GWL_EXSTYLE),
          IsWindowVisible(w));
  if (depth == 0) EnumChildWindows(w, log_process_window, 1);
  return TRUE;
}

static void window_list_frame() {
  if (g_frames_since_open < 0 || ++g_frames_since_open != 120) return;
  U9R_LOG("window list: 120 frames after grSstWinOpen, foreground %p", GetForegroundWindow());
  EnumWindows(log_process_window, 0);
}

static FxBool __stdcall impl_grSstWinOpen(FxU32 hwnd, int res, int refresh, int cformat, int origin, int ncolor,
                                          int naux) {
  U9R_LOG("glide: grSstWinOpen(hwnd=%08x res=%d refresh=%d cformat=%d origin=%d buffers=%d aux=%d)", hwnd, res,
          refresh, cformat, origin, ncolor, naux);
  const bool ok = r().open(reinterpret_cast<HWND>(uintptr_t(hwnd)), res, refresh, cformat, origin);
  g_frames_since_open = 0;
  u9r::crash_log::check_filter();
  return ok ? 1 : 0;
}

static void __stdcall impl_grSstWinClose() {
  U9R_LOG("glide: grSstWinClose");
  u9r::draw_distance::log_guards(true);
  u9r::memory_log::final_report();
  r().close();
}

static void __stdcall impl_grBufferClear(GrColor_t color, FxU32 alpha, FxU32 depth) {
  r().clear(color, uint8_t(alpha), uint16_t(depth));
}
static void __stdcall impl_grBufferSwap(int) {
  u9r::crash_log::dump_poll();
  u9r::strafe::frame();
  u9r::draw_distance::log_guards(false);
  u9r::actor_check::frame();
  u9r::actor_height::frame();
  u9r::space_trace::frame();
  u9r::draw_distance::frame_poll();
  u9r::memory_log::frame();
  u9r::strafe::trace_conversation();
  u9r::camera::trace_cursor();
  window_list_frame();
  r().swap();
}

static void __stdcall impl_grAlphaBlendFunction(int rs, int rd, int as, int ad) {
  GlideState& s = st();
  set(s.blend_rgb_src, rs);
  set(s.blend_rgb_dst, rd);
  set(s.blend_a_src, as);
  set(s.blend_a_dst, ad);
}

static void __stdcall impl_grAlphaCombine(int func, int factor, int local, int other, FxBool invert) {
  GlideState& s = st();
  set(s.ac_func, func);
  set(s.ac_factor, factor);
  set(s.ac_local, local);
  set(s.ac_other, other);
  set(s.ac_invert, invert != 0);
}

static void __stdcall impl_grColorCombine(int func, int factor, int local, int other, FxBool invert) {
  GlideState& s = st();
  set(s.cc_func, func);
  set(s.cc_factor, factor);
  set(s.cc_local, local);
  set(s.cc_other, other);
  set(s.cc_invert, invert != 0);
}

static void __stdcall impl_grAlphaTestFunction(int fn) { set(st().alpha_test_func, fn); }
static void __stdcall impl_grAlphaTestReferenceValue(FxU32 ref) { set(st().alpha_ref, int(ref & 0xff)); }
static void __stdcall impl_grChromakeyMode(int mode) { set(st().chroma, mode != 0); }
static void __stdcall impl_grChromakeyValue(GrColor_t c) { set(st().chroma_color, c); }
static void __stdcall impl_grConstantColorValue(GrColor_t c) { set(st().constant_color, c); }
static void __stdcall impl_grFogColorValue(GrColor_t c) { set(st().fog_color, c); }
static void __stdcall impl_grFogMode(int mode) { set(st().fog_mode, mode); }
static void __stdcall impl_grFogTable(const uint8_t* table) { r().fog_table(table); }
static void __stdcall impl_grDepthBufferFunction(int fn) { set(st().depth_func, fn); }
static void __stdcall impl_grDepthBufferMode(int mode) { set(st().depth_mode, mode); }
static void __stdcall impl_grDepthMask(FxBool mask) { set(st().depth_mask, mask != 0); }
static void __stdcall impl_grGammaCorrectionValue(float g) { r().gamma(g); }

static void __stdcall impl_grDrawTriangle(const GrVertex* a, const GrVertex* b, const GrVertex* c) {
  r().draw_triangle(a, b, c);
}
static void __stdcall impl_grDrawPolygonVertexList(int n, const GrVertex* list) { r().draw_polygon(n, list); }
static void __stdcall impl_grDrawLine(const GrVertex* a, const GrVertex* b) { r().draw_line(a, b); }
static void __stdcall impl_grDrawPoint(const GrVertex* a) { r().draw_point(a); }

static void __stdcall impl_grGlideGetState(const void* buf) { g_saved_states[buf] = st(); }
static void __stdcall impl_grGlideSetState(const void* buf) {
  auto it = g_saved_states.find(buf);
  if (it == g_saved_states.end()) return;
  st() = it->second;
  r().state_changed();
}

static FxBool __stdcall impl_grLfbLock(int type, int buffer, int write_mode, int origin, FxBool, GrLfbInfo* info) {
  return r().lfb_lock(type, buffer, write_mode, origin, info) ? 1 : 0;
}
static FxBool __stdcall impl_grLfbUnlock(int type, int buffer) {
  r().lfb_unlock(type, buffer);
  return 1;
}
static FxBool __stdcall impl_grLfbReadRegion(int buffer, FxU32 x, FxU32 y, FxU32 w, FxU32 h, FxU32 stride,
                                             void* dst) {
  return r().lfb_read_region(buffer, x, y, w, h, stride, dst) ? 1 : 0;
}

static FxU32 __stdcall impl_grTexCalcMemRequired(int small_lod, int large_lod, int aspect, int format) {
  return tex_mem_required(small_lod, large_lod, aspect, format);
}
static FxU32 __stdcall impl_grTexTextureMemRequired(FxU32, const GrTexInfo* info) {
  return info ? tex_mem_required(info->smallLod, info->largeLod, info->aspectRatio, info->format) : 0;
}
static FxU32 __stdcall impl_grTexMinAddress(int) { return 0; }
// Glide: total_mem - texture alignment. u9.exe sizes its texture cache from this (0x5ab9e0).
static FxU32 __stdcall impl_grTexMaxAddress(int) { return (FxU32(texture_slots::memory_mb()) << 20) - 8; }

static void __stdcall impl_grTexClampMode(int tmu, int s, int t) {
  if (TmuState* ts = tmu_state(tmu)) {
    set(ts->clamp_s, s);
    set(ts->clamp_t, t);
  }
}

static void __stdcall impl_grTexFilterMode(int tmu, int min, int mag) {
  log_once("filter tmu=%d min=%d mag=%d", tmu, min, mag);
  if (TmuState* ts = tmu_state(tmu)) {
    set(ts->min_filter, min);
    set(ts->mag_filter, mag);
  }
}

static void __stdcall impl_grTexMipMapMode(int tmu, int mode, FxBool lod_blend) {
  log_once("mipmap tmu=%d mode=%d lodblend=%d", tmu, mode, lod_blend);
  if (TmuState* ts = tmu_state(tmu)) {
    set(ts->mipmap_mode, mode);
    set(ts->lod_blend, lod_blend != 0);
  }
}

static void __stdcall impl_grTexLodBiasValue(int tmu, float bias) {
  log_once("lodbias tmu=%d bias=%.3f", tmu, bias);
  if (TmuState* ts = tmu_state(tmu)) set(ts->lod_bias, bias);
}

// Same presets as Glide 2.x guTexCombineFunction/grTexCombineFunction.
static void __stdcall impl_grTexCombineFunction(int tmu, int fn) {
  log_once("texcombine tmu=%d fn=%d", tmu, fn);
  TmuState* ts = tmu_state(tmu);
  if (!ts) return;
  int func = GR_COMBINE_FUNCTION_ZERO, factor = GR_COMBINE_FACTOR_ZERO, invert = 0;
  switch (fn) {
    case GR_TEXTURECOMBINE_DECAL:
    case GR_TEXTURECOMBINE_TRILINEAR_ODD:
    case GR_TEXTURECOMBINE_TRILINEAR_EVEN: func = GR_COMBINE_FUNCTION_LOCAL; break;
    case GR_TEXTURECOMBINE_OTHER: func = GR_COMBINE_FUNCTION_SCALE_OTHER, factor = GR_COMBINE_FACTOR_ONE; break;
    case GR_TEXTURECOMBINE_ADD: func = GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL, factor = GR_COMBINE_FACTOR_ONE; break;
    case GR_TEXTURECOMBINE_MULTIPLY: func = GR_COMBINE_FUNCTION_SCALE_OTHER, factor = GR_COMBINE_FACTOR_LOCAL; break;
    case GR_TEXTURECOMBINE_SUBTRACT:
      func = GR_COMBINE_FUNCTION_SCALE_OTHER_MINUS_LOCAL, factor = GR_COMBINE_FACTOR_ONE;
      break;
    case GR_TEXTURECOMBINE_DETAIL:
      func = GR_COMBINE_FUNCTION_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, factor = GR_COMBINE_FACTOR_ONE_MINUS_TEXTURE_ALPHA;
      break;
    case GR_TEXTURECOMBINE_DETAIL_OTHER:
      func = GR_COMBINE_FUNCTION_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, factor = GR_COMBINE_FACTOR_TEXTURE_ALPHA;
      break;
    case GR_TEXTURECOMBINE_ONE: invert = 1; break;
    default: break;
  }
  set(ts->rgb_func, func);
  set(ts->rgb_factor, factor);
  set(ts->alpha_func, func);
  set(ts->alpha_factor, factor);
  set(ts->rgb_invert, invert);
  set(ts->alpha_invert, invert);
}

static void __stdcall impl_grTexSource(int tmu, FxU32 addr, FxU32 even_odd, const GrTexInfo* info) {
  if (info) {
    log_once("source tmu=%d lods=%d..%d aspect=%d fmt=%d evenodd=%u", tmu, info->largeLod, info->smallLod,
             info->aspectRatio, info->format, even_odd);
  }
  if (info) r().tex_source(tmu, addr, *info);
}
static void __stdcall impl_grTexDownloadMipMap(int tmu, FxU32 addr, FxU32, const GrTexInfo* info) {
  if (!info) return;
  frame_trace::count_tex_download(tex_mem_required(info->smallLod, info->largeLod, info->aspectRatio, info->format));
  r().tex_download(tmu, addr, *info);
}
static void __stdcall impl_grTexDownloadTable(int tmu, int type, const void* data) {
  r().tex_download_table(tmu, type, data, 0, 255);
}
static void __stdcall impl_grTexDownloadTablePartial(int tmu, int type, const void* data, int start, int end) {
  r().tex_download_table(tmu, type, data, start, end);
}

}  // extern "C"

void* find_impl(const char* name) {
  static const std::unordered_map<std::string_view, void*> table = {
#define IMPL(n) {#n, reinterpret_cast<void*>(&impl_##n)}
      IMPL(grGlideInit), IMPL(grGlideShutdown), IMPL(grSstQueryBoards), IMPL(grSstQueryHardware),
      IMPL(grSstSelect), IMPL(grSstIdle), IMPL(grSstControl), IMPL(grSstWinOpen), IMPL(grSstWinClose),
      IMPL(grBufferClear), IMPL(grBufferSwap), IMPL(grAlphaBlendFunction), IMPL(grAlphaCombine),
      IMPL(grColorCombine), IMPL(grAlphaTestFunction), IMPL(grAlphaTestReferenceValue), IMPL(grChromakeyMode),
      IMPL(grChromakeyValue), IMPL(grConstantColorValue), IMPL(grFogColorValue), IMPL(grFogMode), IMPL(grFogTable),
      IMPL(grDepthBufferFunction), IMPL(grDepthBufferMode), IMPL(grDepthMask), IMPL(grGammaCorrectionValue),
      IMPL(grDrawTriangle), IMPL(grDrawPolygonVertexList), IMPL(grDrawLine), IMPL(grDrawPoint),
      IMPL(grGlideGetState), IMPL(grGlideSetState), IMPL(grLfbLock), IMPL(grLfbUnlock), IMPL(grLfbReadRegion),
      IMPL(grTexCalcMemRequired), IMPL(grTexTextureMemRequired), IMPL(grTexMinAddress), IMPL(grTexMaxAddress),
      IMPL(grTexClampMode), IMPL(grTexFilterMode), IMPL(grTexMipMapMode), IMPL(grTexLodBiasValue),
      IMPL(grTexCombineFunction), IMPL(grTexSource), IMPL(grTexDownloadMipMap), IMPL(grTexDownloadTable),
      IMPL(grTexDownloadTablePartial),
#undef IMPL
  };
  auto it = table.find(name);
  return it == table.end() ? nullptr : it->second;
}

}  // namespace u9r::glide
