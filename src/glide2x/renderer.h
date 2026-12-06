#pragma once

#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/config.h"
#include "glide2x/glide_types.h"
#include "glide2x/overlay.h"
#include "glide2x/textures.h"

namespace u9r::glide {

struct TmuState {
  uint32_t addr = 0;
  int small_lod = 0, large_lod = 0, aspect = 3, format = 0;
  bool sourced = false;
  int min_filter = GR_TEXTUREFILTER_BILINEAR, mag_filter = GR_TEXTUREFILTER_BILINEAR;
  int clamp_s = GR_TEXTURECLAMP_WRAP, clamp_t = GR_TEXTURECLAMP_WRAP;
  int mipmap_mode = GR_MIPMAP_NEAREST;
  int lod_blend = 0;
  float lod_bias = 0.0f;
  int rgb_func = GR_COMBINE_FUNCTION_LOCAL, rgb_factor = GR_COMBINE_FACTOR_ZERO;
  int alpha_func = GR_COMBINE_FUNCTION_LOCAL, alpha_factor = GR_COMBINE_FACTOR_ZERO;
  int rgb_invert = 0, alpha_invert = 0;
};

// Everything grGlideGetState/grGlideSetState must save. Plain data: compared with memcmp.
struct GlideState {
  int cc_func = GR_COMBINE_FUNCTION_SCALE_OTHER, cc_factor = GR_COMBINE_FACTOR_ONE;
  int cc_local = GR_COMBINE_LOCAL_ITERATED, cc_other = GR_COMBINE_OTHER_ITERATED, cc_invert = 0;
  int ac_func = GR_COMBINE_FUNCTION_SCALE_OTHER, ac_factor = GR_COMBINE_FACTOR_ONE;
  int ac_local = GR_COMBINE_LOCAL_ITERATED, ac_other = GR_COMBINE_OTHER_ITERATED, ac_invert = 0;
  GrColor_t constant_color = 0xffffffff, fog_color = 0, chroma_color = 0;
  int chroma = 0;
  int alpha_test_func = GR_CMP_ALWAYS, alpha_ref = 0;
  int blend_rgb_src = GR_BLEND_ONE, blend_rgb_dst = GR_BLEND_ZERO;
  int blend_a_src = GR_BLEND_ONE, blend_a_dst = GR_BLEND_ZERO;
  int depth_mode = GR_DEPTHBUFFER_DISABLE, depth_func = GR_CMP_LESS, depth_mask = 0;
  int fog_mode = GR_FOG_DISABLE;
  TmuState tmu[kNumTmus];
};

// Glide 2.x on Direct3D 11. Single-threaded, like the Glide API itself.
class Renderer {
 public:
  // DXGI video memory: local (dedicated) usage and budget, non-local usage. False without a device.
  bool video_memory(uint64_t& local, uint64_t& budget, uint64_t& nonlocal) const;
  bool open(HWND hwnd, int resolution, int refresh, int color_format, int origin);
  void close();

  GlideState& state() { return st_; }
  // Call after any change to state(); geometry queued with the old state is flushed first.
  void state_changed() { dirty_ = true; }

  void tex_source(int tmu, uint32_t addr, const GrTexInfo& info);
  void tex_download(int tmu, uint32_t addr, const GrTexInfo& info);
  void tex_download_table(int tmu, int type, const void* data, int start, int end);
  void fog_table(const uint8_t* table);
  void gamma(float g) { gamma_ = g > 0.0f ? g : 1.0f; }

  void draw_triangle(const GrVertex* a, const GrVertex* b, const GrVertex* c);
  void draw_polygon(int count, const GrVertex* list);
  void draw_line(const GrVertex* a, const GrVertex* b);
  void draw_point(const GrVertex* a);

  // Mesh fast path (mesh_path.cpp): a screen-space vertex as u9.exe would put in a GrVertex, colors
  // 0..255, plus the NDC z that places the engine's near/far clip planes at 0/1.
  struct FastVertex {
    float x, y, oow, ndc_z;
    float r, g, b, a;
    float sow, tow;
  };
  // True while clip z is free for the far plane: W-buffer depth written from oow (VoodooDepth).
  bool fast_path_ok() const;
  // Coverage for the triangles of the object being drawn (1 = opaque as the game draws it).
  void set_object_fade(float f) { object_fade_ = f; }
  // False (nothing queued) when push_tri would classify the triangle as UI plane.
  bool push_fast_tri(const FastVertex& a, const FastVertex& b, const FastVertex& c);
  float object_fade() const { return object_fade_; }
  bool dump_active() const { return dump_active_; }
  // Live world behind the open journal (journal_live.cpp): begin says whether to draw it this frame;
  // end saves the world depth for the post passes, clears it for the book and marks the book NO_FX.
  bool journal_world_begin() const;
  // The live world can replace the capture: read_back and the capture's world draw are skipped.
  bool journal_live_possible() const;
  void journal_world_end();
  bool journal_live() const { return journal_live_; }
  // UI draws while set go to the background UI layer, blurred with the world behind the journal.
  void set_ui_background(bool on) {
    if (ui_bg_ == on) return;
    flush();
    ui_bg_ = on;
    dirty_ = true;
  }
  // UI-plane draws while set go to the sharp UI layer even without depth write (the HUD belt behind an
  // open book, journal_live.cpp).
  void set_ui_sharp(bool on) {
    if (ui_sharp_ == on) return;
    flush();
    ui_sharp_ = on;
    dirty_ = true;
  }
  // Draws while set carry the NO_FX depth mark: visible, but no screen effect sees them (target cursor).
  void set_no_fx(bool on) {
    if (no_fx_ != on) no_fx_ = on, dirty_ = true;
  }
  // Draws while set carry the ACTOR depth mark: the sun shadow ignores the character's own body there.
  void set_actor(bool on) {
    if (actor_ != on) actor_ = on, dirty_ = true;
  }
  // Draws while set carry the INTERIOR depth mark: indoors they are fully in the building's shadow.
  void set_interior_obj(bool on) {
    if (interior_obj_ != on) interior_obj_ = on, dirty_ = true;
  }
  // Draws while set carry the OBJECT depth mark (static objects while the camera is under water): the
  // engine darkens their light with depth like the actors' (uw_apply undoes it; terrain is not).
  void set_object_mark(bool on) {
    if (object_mark_ != on) object_mark_ = on, dirty_ = true;
  }
  void dump_note(const char* fmt, ...);  // Appends a line to the running frame dump.

  // Camera of this frame for post-processing (post.cpp): projection from the first mesh drawn, view
  // matrix from the first terrain cell (world-coordinate vertices, so camera +0x44 is world -> camera).
  struct View {
    float m[12];     // 3x4 row-major world -> camera (x right, y depth, z up)
    float pos[3];    // camera +0xc4
    float proj[4];   // camera +8, +0xc, +0xa4, +0xa8 (sx = p0 * x / y + p2, sy = p3 - p1 * z / y)
    float far_d, oow_scale;
  };
  void note_view(const View& v, bool matrix);
  bool view_noted() const { return view_valid_; }
  const float* view_matrix() const { return view_valid_ ? view_.m : nullptr; }  // World -> camera, 3x4.

  // GPU water (gpu_water.cpp, vs_water in shaders.h): terrain cell geometry in fixed-size slots,
  // drawn with the current Glide state like fast-path triangles. Layouts mirror the HLSL structs.
  struct WaterVertex {
    float x, y, zt, h, a;
    int32_t kx, ky;
    float pad;
  };
  struct WaterTri {
    uint32_t idx;
    float u[3], v[3];
    uint32_t pad;
  };
  struct WaterCell {
    float m[12];
    float cam_x, cam_y;
    uint32_t slot, nt, flags;
    float fade;
    float pad[2];
  };
  struct WaterConstants {
    float proj[4], planes[4], fade[4], light[4], ambient[4], tex[4], screen[4];
    uint32_t info[4];
    uint32_t ks[64];
  };
  static constexpr int kWaterSlotVerts = 81, kWaterSlotTris = 128;
  bool water_ready(int slots);  // Creates the slot buffers on first use.
  void water_upload(int slot, const WaterVertex* v, int nv, const WaterTri* t, int nt);
  void water_wave(const float* table4096);
  void water_cells(const WaterCell* cells, int n);
  // Draws info[1] triangle pairs (ks) of cells info[0] .. info[0] + count - 1.
  void water_draw(WaterConstants& c, int count);
  // Around u9.exe's water pass (0x560680) and the GPU water draws: textures bound meanwhile are water,
  // and pixels drawn with them get a depth mark the post passes skip (VoodooDepth only).
  // ctx: 0 off; for the TracePost log: 1 engine water pass, 2 GPU water draws, 10 + Why of the engine call.
  // Camera below the water height at its position (gpu_water, once per DrawObjects). Under water the
  // game draws the surface as quads next to the camera at the start of the frame (F10 dump 2026-11-14);
  // marking them forced a depth write that hid every later 3D draw, so nothing is marked there.
  void set_underwater(bool u, float water_height, float cam_z, float wave_amp) {
    if (u != underwater_) dirty_ = true;
    underwater_ = u;
    water_height_ = water_height;
    water_amp_ = wave_amp;
    cam_water_depth_ = water_height - cam_z;
  }
  bool underwater() const { return underwater_; }
  // Camera depth below the local water height (negative above it), logged with each screenshot.
  float camera_water_depth() const { return cam_water_depth_; }
  // Light state of the last post frame, for the screenshot log line (time of day, storm, sky light
  // p_uw5, engine ambient p_uw4, deferred water drawn).
  float shot_light_[8] = {};
  // Under water probe (post.cpp): uw_apply's inputs and steps at three screen points (shaders.h PR).
  void uw_probe_log();
  int uw_probe_seq_ = 0;  // Frames left to log the probe every frame after a screenshot.
  float uw_probe_[3 * 16][4] = {};
  bool uw_probe_valid_ = false;
  bool shot_water_deferred_ = false;
  // Bodies crossing the water surface (gpu_water.cpp) for the interaction sim (water_sim.cpp): per
  // source, now and one step before: world x, y, radius, displacement weight (units of height).
  static constexpr int kWaterSources = 16;
  void set_water_sources(const float (*s)[8], int n) {
    n = n < kWaterSources ? n : kWaterSources;
    for (int i = 0; i < n; ++i)
      for (int k = 0; k < 8; ++k) ws_sources_[i][k] = s[i][k];
    ws_source_count_ = n;
  }
  // Air bubbles under water (gpu_water.cpp): world x, y, z, radius.
  static constexpr int kBubbles = 32;
  void set_bubbles(const float (*b)[4], int n) {
    n = n < kBubbles ? n : kBubbles;
    for (int i = 0; i < n; ++i)
      for (int k = 0; k < 4; ++k) bubbles_[i][k] = b[i][k];
    bubble_count_ = n;
  }
  // Clock of our animated effects (seconds): wall time that stops while the game logic is paused (a
  // modal gump such as the journal or a book: [0x1325a58] set, the main loop 0x553960 runs logic with
  // dt 0), so water, caustics, bubbles and object fades freeze with the world (user 2026-11-29).
  static double effects_clock();
  // The same for the water animation (ripple_slope's t), wrapping every hour for float precision.
  static float water_clock();
  void world_begin() {  // gpu_water, at the engine's DrawObjects; reset in post_frame_end.
    if (!world_drawing_) dirty_ = true;
    world_drawing_ = true;
  }
  void water_pass(int ctx) {
    water_pass_ = ctx != 0;
    water_ctx_ = ctx;
    dirty_ = true;
  }

  // GPU-resident meshes (mesh_path.cpp, vs_res in shaders.h): geometry in a triangle pool, three
  // corners per triangle; per frame only instances (camera matrix etc.) and index lists change.
  struct ResCorner {
    float x, y, z, u, v;
    float pad[3];
  };
  struct ResTri {
    float n[3], d;
    uint32_t flags;  // 1: no backface test (material 0x400), 2: never drawn (material 8)
    float pad[3];
  };
  struct ResInstance {
    float m[12];
    float eye[3], fade;
    float near_d, far_d, oow_scale, fade_on;
    float fade_start, fade_end, fade_range, pad;
    float proj[4];
  };
  // 2M triangles (~280 MB): a town walk at full detail kept ~1M resident (M9).
  static constexpr uint32_t kResTris = 1u << 21;
  bool res_ready();
  void res_upload(uint32_t tri_base, const ResCorner* c, const ResTri* t, uint32_t ntri);
  void res_colors(uint32_t tri_base, const uint32_t* rgba, uint32_t ntri);  // 3 per triangle
  // Frame interpolation movers (interp_replay.cpp): gpu_mesh keeps a moved geometry's previous
  // upload until the end of this swap and reports it; the vertex shader lerps between the two.
  bool ip_movers() const { return ip_recording(); }
  void ip_mover(uint32_t new_base, uint32_t old_base, uint32_t ntri) {
    ip_moves_.push_back({new_base, old_base, ntri});
  }
  uint32_t res_instance(const ResInstance& inst);  // Index for res_push, valid until swap.
  // Sun shadow map of the actors (shadows.cpp): resident triangles tri_base .. +ntri drawn with the
  // object -> camera matrix m (camera +0x44 at their draw) into this frame's shadow map.
  void shadow_caster(uint32_t tri_base, uint32_t ntri, const float m[12]);
  // Planar water reflections (planar.cpp): gpu_water reports each water cell drawn (water height at
  // its first vertex, squared horizontal distance to the camera); the nearest one's plane is mirrored.
  void note_water_plane(float h, float dist2) {
    if (planar_d2_ < 0.0f || dist2 < planar_d2_) planar_h_ = h, planar_d2_ = dist2;
  }
  // The shadow map replaces the game's blob shadows this frame (enabled, sun up, post running).
  bool shadows_on() const;
  int tmu0_format() const { return st_.tmu[0].format; }
  static bool format_has_alpha(int f) {
    return !(f == GR_TEXFMT_RGB_332 || f == GR_TEXFMT_YIQ_422 || f == GR_TEXFMT_INTENSITY_8 || f == GR_TEXFMT_P_8 ||
             f == GR_TEXFMT_RGB_565);
  }
  // Queues triangles tri_base .. +ntri of instance inst with the current Glide state (same rules as
  // push_fast_tri); s/t scale 0 = untextured.
  void res_push(uint32_t tri_base, uint32_t ntri, uint32_t inst, float s_scale, float t_scale);
  // Resident path counters, read and cleared by mesh_path's stats log. *_q: CPU time in QPC ticks,
  // measured only with set_res_timing(true) (QueryPerformanceCounter per flush cost ~1 ms/frame).
  struct ResStats {
    uint64_t flushes = 0, tris = 0;
    // State changes that ended a resident batch; of those, ones where only TMU0's texture differs
    // (tex_only: same tex scale, tex_size: different size).
    uint64_t changes = 0, tex_only = 0, tex_size = 0;
    int64_t update_q = 0, map_q = 0, draw_q = 0, upload_q = 0;
  };
  ResStats& res_stats() { return res_stats_; }
  // Texture array slices filled / evicted since start (mesh_path stats log).
  uint64_t tex_array_copies() const { return tex_array_copies_; }
  uint64_t tex_array_evictions() const { return tex_array_evictions_; }
  void set_res_timing(bool on) { res_timing_ = on; }
  // Draws everything queued before pool data that queued triangles use changes.
  void res_sync() { flush(); }

  // Copies every grDrawTriangle vertex triple into out (nullptr stops); drawing continues.
  void capture_triangles(std::vector<GrVertex>* out) { capture_ = out; }

  void clear(GrColor_t color, uint8_t alpha, uint16_t depth);
  void swap();

  bool lfb_lock(int type, int buffer, int write_mode, int origin, GrLfbInfo* info);
  void lfb_unlock(int type, int buffer);
  bool lfb_read_region(int buffer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t stride, void* dst);
  // Benchmark check: the GPU-picked LFB read against the full-frame CPU pick (timing + pixel diff).
  void verify_read_back();

  int width() const { return game_w_; }
  uint32_t frame_index() const { return frame_index_; }  // Incremented by every swap().
  int height() const { return game_h_; }

 private:
  struct Vertex {
    float pos[4];
    float color[4];
    float st[4];
    float oow;
    float fade = 1.0f;  // Object fade-in (object_fade.cpp): dithered coverage below 1.
  };
  struct DrawConstants {
    uint32_t cc[4], ac[4], tc0[4], tc1[4], flags[4];
    float constant_color[4], fog_color[4], chroma_color[4], tex_scale[4], misc[4];
  };
  struct Snapshot {
    DrawConstants c;
    uint32_t blend, depth, sampler[kNumTmus];
    uint32_t ui;        // Drawn into the UI layer (see push_tri).
    uint32_t backdrop;  // Journal backdrop tile, drawn from backdrop_ (see is_backdrop).
    uint32_t uw_surface;  // Under water: the game's surface sheet seen from below, not drawn (UnderwaterLook).
    float lod_bias[kNumTmus];
    ID3D11ShaderResourceView* srv[kNumTmus];
  };

  bool init_device();
  bool create_targets(HWND hwnd);
  void release_targets();
  void bind_pipeline();
  void gpu_mark(int which);
  void gpu_collect(std::string& out);
  void snapshot();
  // snapshot() if needed; res: the state is for res_push (TMU0 may come from a texture array).
  void ensure_state(bool res);
  bool tex_array_lookup(ID3D11ShaderResourceView* srv, ID3D11ShaderResourceView** array_srv, uint32_t* slice);
  void flush();
  void flush_verts();
  // Binds s's constants, shaders, samplers and textures; returns its blend and depth states.
  void bind_snapshot(const Snapshot& s, ID3D11BlendState** blend, ID3D11DepthStencilState** depth);
  void set_om(ID3D11BlendState* blend, ID3D11DepthStencilState* depth);
  void bind_vs(bool res);  // bind_pipeline, then vs_res + its buffers (true) or vs_ + layout_ (false).
  void push(const GrVertex& v);
  void push_tri(const GrVertex& a, const GrVertex& b, const GrVertex& c);
  // Journal backdrop tile: UI plane, no depth write, no alpha test (frame dumps 2026-11-08: only the
  // journal's screen capture matches, not the HUD, menus, backpack or dialogue).
  bool is_backdrop() const { return cur_ui_ && !st_.depth_mask && st_.alpha_test_func == GR_CMP_ALWAYS; }
  const GrVertex& vertex_at(const GrVertex* list, int i);
  void detect_vertex_stride(int count, const GrVertex* list);
  void unpack_color(GrColor_t c, float out[4]) const;
  ID3D11BlendState* blend_state(uint32_t key);
  ID3D11DepthStencilState* depth_state(uint32_t key);
  ID3D11SamplerState* sampler_state(uint32_t key, float lod_bias);
  void pace_frame();
  void read_back();
  void read_back_full(std::vector<uint16_t>& out);
  void draw_fullscreen(ID3D11ShaderResourceView* srv, ID3D11PixelShader* ps, ID3D11SamplerState* smp,
                       ID3D11BlendState* blend = nullptr);
  void compose();
  // post.cpp
  bool post_init();
  void post_targets();
  bool post_active() const;
  bool post_fog_active() const;  // ps_main leaves table fog to the post pass.
  // Renders the scene through the post passes into post_; false leaves the scene as it is.
  bool post_run();
  void post_pass(ID3D11RenderTargetView* rtv, ID3D11PixelShader* ps, ID3D11ShaderResourceView* ao);
  void post_poll_key();
  void post_frame_end();
  void post_sync_fog();  // Re-uploads the fog constants after post_active() changed.
  void fog_view_update();  // Extended fog constants from this frame's camera, for the next frame.
  void bind_target(int target);
  void dump_poll();
  // taa.cpp
  bool taa_init();
  void taa_targets();
  // History-blended scene for this frame (once per frame; compose() may run more than once).
  ID3D11ShaderResourceView* taa_resolve(ID3D11ShaderResourceView* color);
  ID3D11ShaderResourceView* journal_dof(ID3D11ShaderResourceView* color);
  void taa_frame_end();
  [[noreturn]] void device_lost(HRESULT hr);  // Logs, dumps, tells the user and exits.

  template <class T>
  using Com = Microsoft::WRL::ComPtr<T>;

  Com<ID3D11Device> device_;
  Com<ID3D11DeviceContext> ctx_;
  Com<IDXGIFactory2> factory_;
  Com<IDXGISwapChain2> swapchain_;
  bool allow_tearing_ = false;
  Com<ID3D11RenderTargetView> backbuffer_rtv_;
  // 3D scene at internal_scale x output size, multisampled; scene_srv_ views scene_ or, with MSAA,
  // its resolve target. The UI layer (premultiplied alpha) and final_ (scene + UI) are output size.
  Com<ID3D11Texture2D> scene_;
  Com<ID3D11RenderTargetView> scene_rtv_;
  Com<ID3D11Texture2D> scene_resolve_;
  Com<ID3D11ShaderResourceView> scene_srv_;
  Com<ID3D11Texture2D> ui_;
  Com<ID3D11RenderTargetView> ui_rtv_;
  Com<ID3D11ShaderResourceView> ui_srv_;
  Com<ID3D11Texture2D> final_;
  Com<ID3D11RenderTargetView> final_rtv_;
  Com<ID3D11ShaderResourceView> final_srv_;
  Com<ID3D11Texture2D> depth_;
  Com<ID3D11DepthStencilView> dsv_;
  Com<ID3D11Texture2D> readback_;
  // final_ as of the last LFB read: u9.exe builds the journal backdrop from that read (0x561f40).
  Com<ID3D11Texture2D> backdrop_;
  Com<ID3D11ShaderResourceView> backdrop_srv_;
  bool backdrop_valid_ = false;
  bool backdrop_drawn_ = false;   // A backdrop batch was drawn this frame.
  // compose's world image (post + TAA, before the UI layer); the live journal's capture reads it.
  Com<ID3D11ShaderResourceView> last_world_srv_;
  uint32_t backdrop_frame_ = 0;   // frame_index_ of the capture.

  // TracePresent GPU timing: disjoint + timestamps at frame start, scene end, present-pass end.
  struct GpuFrame {
    Com<ID3D11Query> disjoint, ts[3];
    bool pending = false;
    unsigned index = 0;
  };
  GpuFrame gpu_frames_[6];
  unsigned gpu_frame_ = 0;
  bool gpu_frame_open_ = false;
  uint64_t gpu_prev_end_ = 0;
  Com<ID3D11Texture2D> lfb_tex_;
  Com<ID3D11ShaderResourceView> lfb_srv_;
  Com<ID3D11Texture2D> lfb_pick_, lfb_pick_staging_;  // Game-size LFB read target and its staging copy.
  Com<ID3D11RenderTargetView> lfb_pick_rtv_;

  Com<ID3D11VertexShader> vs_, vs_present_, vs_water_;
  Com<ID3D11Buffer> water_verts_, water_tris_, water_cells_, water_wave_, cb_water_;
  Com<ID3D11ShaderResourceView> water_srv_[4];
  int water_slots_ = 0, water_cell_cap_ = 0;
  bool water_failed_ = false;
  void flush_res();
  void upload_instances();
  // Draws list (pool triangle << 2 | corner, instance) pairs with snapshot s and s/t scale st.
  void draw_res_list(const Snapshot& s, const float st[2], const uint32_t* list, size_t nverts);
  Com<ID3D11VertexShader> vs_res_;
  Com<ID3D11Buffer> res_corners_, res_tris_, res_colors_, res_inst_, res_list_buf_, cb_res_;
  Com<ID3D11ShaderResourceView> res_srv_[4];
  Com<ID3D11InputLayout> res_layout_;
  bool res_ok_ = false, res_failed_ = false, res_map_inst_ = false;
  bool res_bound_ = false;  // vs_res and its buffers are bound instead of vs_ / layout_ / vb_.
  float res_cb_[20] = {};   // Last ResFrame contents uploaded.
  bool res_cb_valid_ = false;
  bool res_timing_ = false;
  std::vector<ResInstance> res_inst_cpu_;
  size_t res_inst_sent_ = 0;
  float res_st_[2] = {};
  std::vector<uint32_t> res_list_;  // Pending batch: (pool triangle << 2 | corner, instance) pairs.
  UINT res_list_offset_ = 0;        // Ring position in res_list_buf_ (a vertex buffer), in corners.
  ResStats res_stats_;
  ID3D11BlendState* bound_blend_ = nullptr;
  ID3D11DepthStencilState* bound_depth_ = nullptr;
  ID3D11SamplerState* bound_samplers_[kNumTmus] = {};
  ID3D11ShaderResourceView* bound_srv_[kNumTmus] = {};
  ID3D11ShaderResourceView* bound_srv3_ = nullptr;
  bool om_valid_ = false, ps_res_valid_ = false;
  // Texture arrays (tex0a in shaders.h): one per size/format/mip class, slices filled by GPU copy.
  struct TexArrayClass {
    D3D11_TEXTURE2D_DESC desc{};
    Com<ID3D11Texture2D> tex;
    Com<ID3D11ShaderResourceView> srv;
    uint32_t cap = 0;
    std::vector<ID3D11ShaderResourceView*> owner;  // Source view per slice.
    std::vector<uint32_t> last;                    // Frame the slice was last used.
  };
  struct TexArraySlot {
    Com<ID3D11ShaderResourceView> src;  // Held so the address cannot be reused by another texture.
    uint32_t cls, slice;
  };
  std::vector<TexArrayClass> tex_classes_;
  std::unordered_map<ID3D11ShaderResourceView*, TexArraySlot> tex_slots_;
  struct TexSlotCache {
    ID3D11ShaderResourceView* srv;
    uint32_t cls, slice;
  };
  TexSlotCache tex_slot_cache_[4096] = {};
  uint64_t tex_array_copies_ = 0, tex_array_evictions_ = 0;
  bool tex_arrays_on_ = true, tex_array_key_down_ = false;
  bool snap_array_ = false, snap_for_res_ = false;  // snap_ uses TEX_ARRAY; snapshot() is for res_push.
  uint32_t cur_slice_ = 0;  // bound_* above match the context.
  Com<ID3D11PixelShader> ps_upscale_;  // RenderScale < 100: Catmull-Rom from the smaller scene to output size
  Com<ID3D11PixelShader> ps_, ps_backdrop_, ps_sample_, ps_present_, ps_lfb_, ps_downsample_, ps_copy_, ps_lfb_pick_,
      ps_sharpen_;
  Com<ID3D11InputLayout> layout_;
  Com<ID3D11Buffer> vb_, cb_draw_, cb_fog_, cb_present_, cb_backdrop_, cb_lfb_pick_;
  Com<ID3D11RasterizerState> raster_;
  Com<ID3D11SamplerState> point_clamp_, linear_clamp_;
  Com<ID3D11BlendState> opaque_, premultiplied_, depth_only_;
  Com<ID3D11DepthStencilState> no_depth_;
  std::unordered_map<uint32_t, Com<ID3D11BlendState>> blend_cache_;
  std::unordered_map<uint32_t, Com<ID3D11DepthStencilState>> depth_cache_;
  std::unordered_map<uint64_t, Com<ID3D11SamplerState>> sampler_cache_;

  TextureMemory texmem_;
  Overlay overlay_;
  bool overlay_ready_ = false;
  int overlay_mode_ = 0;  // 0 off, 1 frame stats.
  bool overlay_key_down_ = false;
  int64_t last_present_qpc_ = 0;
  GlideState st_;
  Snapshot snap_{};
  // Glide state behind snap_ that the draw itself does not need; only for the frame dump.
  struct SnapInfo {
    int depth_mode;
    struct {
      uint32_t addr;
      int small_lod, large_lod, aspect, format, min_filter;
    } tex[kNumTmus];
  } snap_info_{};
  Snapshot uploaded_{};
  bool dirty_ = true;
  bool water_pass_ = false;
  bool underwater_ = false;
  float ws_sources_[kWaterSources][8] = {};
  int ws_source_count_ = 0;
  float bubbles_[kBubbles][4] = {};
  int bubble_count_ = 0;
  bool world_drawing_ = false;
  float water_height_ = 0.0f;
  float cam_water_depth_ = -1.0f;
  float water_amp_ = 0.0f;
  int water_ctx_ = 0;
  std::unordered_set<uint32_t> water_tex_;  // TMU0 addresses holding a water texture.
  bool constants_valid_ = false;
  bool pipeline_bound_ = false;
  int bound_target_ = 0;  // 0 none, 1 scene, 2 UI layer
  ID3D11PixelShader* bound_ps_ = nullptr;
  bool cur_ui_ = false;   // Category of the geometry being pushed.
  bool ui_used_ = false;  // UI layer has content since its last clear.
  std::vector<Vertex> verts_;
  // Screen bounds and 1/w range of the pending batch's game vertices (x, y min/max, oow min/max), for
  // spotting the engine's under water veil in flush_verts.
  float batch_bounds_[6] = {1e30f, -1e30f, 1e30f, -1e30f, 1e30f, -1e30f};
  uint64_t veils_skipped_ = 0;
  UINT vb_offset_ = 0;

  HWND hwnd_ = nullptr;
  int game_w_ = 640, game_h_ = 480;
  // UI plane x remap: u9.exe stretches its 640x480 UI by w/640 on a wide viewport; drawn at
  // ui_cx_ + (x - ui_cx_) * ui_x_scale_ it is 4:3 and centered (see camera_patch.cpp).
  float ui_x_scale_ = 1.0f, ui_cx_ = 320.0f;
  int color_format_ = GR_COLORFORMAT_ARGB;
  int origin_ = GR_ORIGIN_UPPER_LEFT;
  UINT scene_w_ = 0, scene_h_ = 0;  // Output size (game aspect at window height).
  UINT rt_w_ = 0, rt_h_ = 0;        // 3D scene size = output size x internal scale.
  int scale_ = 1, msaa_ = 1;
  D3D11_VIEWPORT present_vp_{};
  float gamma_ = 1.0f;
  double frame_period_qpc_ = 0.0;  // Emulated Voodoo refresh period, in QPC ticks.
  int64_t next_frame_qpc_ = 0;
  int vertex_stride_ = 0;  // 0 = not detected yet
  uint32_t frame_index_ = 0;
  HRESULT present_status_ = S_OK;  // Last Present result, logged when it changes.
  float object_fade_ = 1.0f;
  std::vector<GrVertex>* capture_ = nullptr;

  // [Debug] FrameDumpKey: every batch of one frame, with screen bounds and 1/w range, to the log.
  bool dump_active_ = false;
  bool dump_key_down_ = false;
  unsigned dump_count_ = 0, dump_batch_ = 0, dump_frames_left_ = 0;
  char dump_caller_[48] = {};  // u9.exe return addresses of the batch's first draw call.
  void dump_note_caller();
  std::string dump_;
  float dump_x_[2]{}, dump_y_[2]{}, dump_oow_[2]{}, dump_a_[2]{};
  float dump_rgb_[4]{};  // Iterated color brightness (r+g+b)/3: min, max, sum, count.
  float dump_st_[2][4]{};  // Per TMU: s min, t min, s max, t max (Glide texel units, sow / oow).
  uint8_t fog_table_[64]{};
  bool fog_set_ = false;

  Com<ID3D11ShaderResourceView> depth_srv_, scene_ms_srv_, post_srv_;
  // The scene depth copied before the first UI-plane depth write of a frame: the HUD, cursor and
  // dialogs write their depth into the scene (render() ui_depth); the post passes read this copy only
  // where the live depth is the UI plane (shaders.h depth_at).
  Com<ID3D11Texture2D> world_depth_;
  Com<ID3D11ShaderResourceView> world_depth_srv_;
  bool world_depth_saved_ = false;
  // Deferred near water (WaterLook=1): its color (the game's, alpha unblended) and its own depth, so the
  // scene keeps the bed; the composite blends it back and depth_at merges its depth for the post passes.
  Com<ID3D11Texture2D> water_depth_, water_col_;
  Com<ID3D11DepthStencilView> water_dsv_;
  Com<ID3D11RenderTargetView> water_rtv_;
  Com<ID3D11ShaderResourceView> water_depth_srv_, water_col_srv_;
  bool water_deferred_ = false;  // Something was drawn into the water targets this frame.
  // Translucent draws without depth write in front of the deferred water (over_water_draw): kept out of
  // the scene, which the composite treats as the bed under the water, and laid over the shaded water.
  Com<ID3D11Texture2D> over_col_;
  Com<ID3D11RenderTargetView> over_rtv_;
  Com<ID3D11ShaderResourceView> over_srv_;
  Com<ID3D11PixelShader> ps_over_, ps_over_ms_;
  bool over_drawn_ = false;
  uint32_t over_batches_ = 0;
  bool over_water_draw(UINT count, UINT first, ID3D11BlendState* blend, ID3D11DepthStencilState* depth);
  uint32_t depth_writes_after_ui_ = 0, depth_snapshot_frames_ = 0;
  // Draw order around the near (translucent) water, for the planned refraction copy: batches after the
  // first translucent water batch of a frame, by kind, logged every 600 frames with near water.
  bool water_seen_ = false;
  uint32_t water_frames_ = 0, after_water_depth_ = 0, after_water_blend_ = 0, after_water_res_ = 0;
  void water_order_note(const Snapshot& s, bool resident);
  Com<ID3D11Texture2D> post_;
  Com<ID3D11RenderTargetView> post_rtv_;
  Com<ID3D11PixelShader> ps_gtao_, ps_contact_;
  Com<ID3D11PixelShader> ps_post_fog_, ps_post_fog_ms_, ps_ssao_depth_, ps_ssao_depth_ms_, ps_ssao_, ps_ssao_blur_,
      ps_godrays_, ps_uw_shafts_;
  Com<ID3D11SamplerState> linear_wrap_;
  struct AoTargets {  // At the scene size ([0]) or half of it ([1]).
    Com<ID3D11Texture2D> lin, raw, ao, contact;
    Com<ID3D11RenderTargetView> lin_rtv, raw_rtv, ao_rtv, contact_rtv;
    Com<ID3D11ShaderResourceView> lin_srv, raw_srv, ao_srv, contact_srv;
    UINT w = 0, h = 0;
  } ao_[2];
  // [Debug] TracePost GPU marks per frame: start (first buffer clear), scene done (post entry), then
  // after each post stage; stages that do not run take the previous mark's time.
  enum PostMark { kPmFrame, kPmScene, kPmShadow, kPmPlanar, kPmAo, kPmRays, kPmSsr, kPmGi, kPmBloom, kPmComposite, kPostMarks };
  struct PostTimer {
    Com<ID3D11Query> disjoint, ts[kPostMarks];
    bool pending = false;
    int last = -1;
    float cpu_ms = 0, interval_ms = 0;
  } post_timers_[6];
  uint32_t post_timer_next_ = 0;
  bool post_timer_open_ = false;
  std::vector<float> post_samples_[kPostMarks + 2];  // Stage times, GPU total, u9.exe CPU time, interval.
  int64_t cpu_frame_start_ = 0, last_present_ = 0;
  float cpu_ms_ = 0, interval_ms_ = 0;
  void post_time(int mark);
  void post_time_collect();
  Com<ID3D11Buffer> cb_post_, cb_lights_;
  void lights_update();  // Game point lights -> light_cb_ (post.cpp).
  void lights_trace();   // TraceLighting: engine lights near the camera, logged on change (post.cpp).
  void lights_upload();  // light_cb_ -> cb_lights_.
  float light_cb_[4 + 48 * 8]{};
  int light_count_ = 0;
  struct LightItem {
    float key, pos[3], range, rgb[3], wrap;
  };
  std::vector<LightItem> light_scratch_;
  std::vector<const uint8_t*> light_seen_;
  View view_{};
  bool view_valid_ = false;  // View matrix noted this frame.
  bool proj_valid_ = false;  // Projection noted this frame (a mesh was drawn).
  bool post_on_ = true, post_key_down_ = false;
  int ssao_debug_ = 0;  // Debug view: 0 off, 1 occlusion, 2 bounce light, 3 depth-buffer normals, 4 sun shadows, 5 contact shadows, 6 point lights.
  bool ssao_debug_key_down_ = false;
  // fog_view, fog_inv2, fog_proj, fog_screen, fog_sun, fog_sun_col, fog_sky (shaders.h cbuffer Fog).
  static constexpr int kFogExt = 28, kFogSkyValid = 24;
  float fog_ext_[kFogExt]{};
  void upload_fog();  // cb_fog_ from fog_table_ / fog_ext_, without ending the pending batch.
  // Sky captured as drawn before the first depth-writing world batch (u9.exe draws the sky first,
  // RE_NOTES M1), mipmapped for the fog color and the god-ray mask.
  Com<ID3D11Texture2D> sky_tex_;
  // 1x1 readback of the captured sky's last mip (its mean color) for the weather log line.
  Com<ID3D11Texture2D> sky_probe_;
  bool sky_probe_pending_ = false;
  uint8_t sky_mean_[4] = {};
  DWORD sky_probe_t_ = 0, weather_log_t_ = 0;
  // [Debug] SkySweepKey (sky_sweep.cpp): sky color by time of day and weather.
  void sky_sweep_frame();
  void sky_band_capture();
  void sky_band_read();
  bool sweep_active_ = false, sweep_key_down_ = false;
  int sweep_step_ = 0, sweep_wait_ = 0;
  uint32_t sweep_clock_ = 0;
  uint8_t sweep_storm_[0x88 - 0x4c] = {};  // Weather +0x4c..+0x87: storm motion, position, strength.
  Com<ID3D11Texture2D> band_probe_;
  // Frame dump pixel history: the scene's mid-low pixel (the under water probe's point) after every
  // draw of the dumped frame, logged where it changed.
  void dump_pixel(const char* tag);
  void dump_pixel_log();
  void dump_pixel_from(const char* tag, ID3D11Texture2D* src);  // Same column of another rt-sized RGBA8 target.
  Com<ID3D11Texture2D> dpx_resolve_, dpx_staging_;
  std::vector<std::string> dpx_tags_;
  Com<ID3D11Buffer> uwp_buf_;
  struct UwpStaging {
    Com<ID3D11Buffer> buf;
    bool pending = false;
    uint32_t frame = 0;
  } uwp_staging_[4];
  uint32_t uwp_next_ = 0, uwp_read_ = 0;
  Com<ID3D11UnorderedAccessView> uwp_uav_;
  UINT band_w_ = 0, band_h_ = 0;
  bool band_request_ = false, band_pending_ = false, band_done_ = false, band_need_view_ = false;
  View band_view_{};
  float band_mean_[3] = {}, band_low_[3] = {}, band_high_[3] = {};
  int band_count_ = 0;
  Com<ID3D11ShaderResourceView> sky_srv_;
  float sky_mip_fog_ = 0;
  int sky_batches_ = 0;
  bool sky_done_ = false, sky_captured_ = false;
  void sky_note(const Snapshot& s);
  // Sun from the sky object (RE_NOTES "Sun and sky"), read once per frame.
  bool sun_valid_ = false;
  bool no_fx_ = false;
  bool actor_ = false;
  bool interior_obj_ = false;
  bool object_mark_ = false;
  // Camera depth where the rasterizer's distance fade of objects starts (vertex alpha, still writing
  // depth); 0 until a faded draw was seen. Sun shadows end before it.
  float object_fade_start_ = 0.0f;
  uint32_t sun_smooth_frames_ = 0, sun_mismatch_frames_ = 0;  // read_sun: continuous sun used / formula did not match.
  struct ShadowCaster {
    uint32_t base, ntri;
    float m[12];
  };
  std::vector<ShadowCaster> shadow_casters_;
  uint32_t shadow_drops_ = 0, shadow_kept_ = 0;  // TraceShadows: caster drops / off-screen casters kept.
  // planar.cpp: this frame's resident batches (state, corner list range in planar_list_), replayed
  // mirrored about the water plane into a reflection target at the SSR size before the post passes.
  struct PlanarBatch {
    Snapshot s;
    Com<ID3D11ShaderResourceView> hold[kNumTmus];  // Texture memory may be reused before the replay.
    float st[2];
    uint32_t first, count;
  };
  std::vector<PlanarBatch> planar_batches_;
  std::vector<uint32_t> planar_list_;
  float planar_h_ = 0.0f, planar_d2_ = -1.0f;
  float scene_clear_depth_ = 0.0f;
  bool planar_failed_ = false;
  UINT planar_vb_verts_ = 0, planar_w_ = 0, planar_h_px_ = 0;
  Com<ID3D11VertexShader> vs_res_mirror_;
  Com<ID3D11RasterizerState> planar_raster_;  // Depth clip on: the mirrored pass relies on near clipping.
  Com<ID3D11Buffer> planar_vb_;
  Com<ID3D11Texture2D> planar_col_tex_, planar_depth_tex_;
  Com<ID3D11RenderTargetView> planar_rtv_;
  Com<ID3D11DepthStencilView> planar_dsv_;
  Com<ID3D11ShaderResourceView> planar_col_srv_, planar_depth_srv_;
  bool planar_recording() const;
  void planar_record(const Snapshot& s, const float st[2], const uint32_t* list, size_t nverts);
  // Replays the recorded batches; on success fills the Post constants' planar row (x on, y plane
  // height, z height tolerance, w depth clear value) and binds the reflection to t20 / t21.
  bool planar_render(float out[4]);
  void planar_frame_end();
  // interp.cpp, [Debug] InterpProbe (M17 measurement): every resident batch of the frame is recorded
  // and, after compose, drawn again with the same state into a scratch copy of the scene targets,
  // timed with GPU timestamps; the cost of re-rendering the scene once per extra displayed frame.
  struct ProbeQuery {
    Com<ID3D11Query> disjoint, t0, t1;
    bool pending = false;
  };
  std::vector<PlanarBatch> probe_batches_;
  std::vector<uint32_t> probe_list_;
  bool probe_running_ = false;
  bool probe_failed_ = false;
  Com<ID3D11Texture2D> probe_col_tex_, probe_depth_tex_;
  Com<ID3D11RenderTargetView> probe_rtv_;
  Com<ID3D11DepthStencilView> probe_dsv_;
  ProbeQuery probe_q_[4];
  unsigned probe_qi_ = 0;
  std::vector<float> probe_ms_;
  uint64_t probe_corners_ = 0, probe_nbatches_ = 0, probe_frames_ = 0;
  uint64_t probe_world_verts_ = 0, probe_ui_verts_ = 0;  // Screen-space (non-resident) Glide vertices.
  DWORD probe_last_log_ = 0;
  // interp.cpp (M17 frame interpolation): the tick's world draws in draw order, replayed through the
  // same draw paths into a second set of scene/water targets. Kinds: 0 resident list, 1 world
  // vertices, 2 world vertices into the deferred water targets, 3 UI depth-only vertices (they hide
  // world draws that follow), 4 GPU water, 5 clear. [Debug] InterpVerify replays at the tick's own
  // camera and compares the result with the engine-drawn scene.
  struct InterpEvent {
    uint8_t kind = 0;
    bool water_deferred = false;
    PlanarBatch b{};  // State, held textures, st scale, and the range in ip_list_ (kind 0) or ip_verts_.
    WaterConstants wc{};
    int water_count = 0;
    float clear_color[4] = {};
    float clear_depth = 0.0f;
    bool clear_depth_on = false;
  };
  std::vector<InterpEvent> ip_events_;
  std::vector<uint32_t> ip_list_;
  std::vector<Vertex> ip_verts_;
  bool ip_replaying_ = false, ip_failed_ = false;
  Com<ID3D11Texture2D> ip_scene_, ip_depth_, ip_water_col_, ip_water_depth_;
  Com<ID3D11RenderTargetView> ip_scene_rtv_, ip_water_rtv_;
  Com<ID3D11DepthStencilView> ip_dsv_, ip_water_dsv_;
  Com<ID3D11Texture2D> ip_resolved_[3], ip_staging_[3];
  bool ip_staging_pending_ = false;
  DWORD ip_verify_t_ = 0;
  uint32_t ip_staged_counts_[6] = {};
  int ip_check_state_ = 0;  // InterpVerify 2: 1 = tick N resolved, 2 = read-back pending.
  // Interpolated camera: previous tick's view and TAA jitter, this tick's real view (kept before
  // InterpShow replaces view_ for the post passes), and the camera(tick) -> camera(interp) delta.
  Com<ID3D11Buffer> cb_interp_;
  View ip_prev_view_{}, ip_cur_view_{};
  bool ip_prev_valid_ = false, ip_cur_valid_ = false;
  uint32_t ip_cur_frame_ = ~0u;  // frame_index_ whose real view ip_cur_view_ holds.
  // Previous-upload map (VS t12): pool triangle -> its geometry's triangle in the previous tick's
  // upload, ~0 when not moved. Ranges set last tick are reset before this tick's are written.
  struct IpMove {
    uint32_t new_base, old_base, ntri;
  };
  std::vector<IpMove> ip_moves_, ip_moves_set_;
  Com<ID3D11Buffer> ip_prev_buf_;
  Com<ID3D11ShaderResourceView> ip_prev_srv_;
  void ip_upload_moves();
  bool ip_staging_ready(DXGI_FORMAT fmt, UINT w, UINT h);
  float ip_prev_jit_[2] = {};
  bool ip_interp_on_ = false;
  float ip_cb_[24] = {};
  bool ip_camera(float alpha, float d[12], View& out);
  void ip_constants(bool on, bool glide_reproject);
  void ip_run();
  void ip_diff_log(const char* what, int a, int b, const void* pa, UINT pitch_a, const void* pb, UINT pitch_b, UINT w, UINT h);
  bool ip_recording() const;
  void ip_record_res(const Snapshot& s, const float st[2], const uint32_t* list, size_t nverts);
  void ip_record_verts(uint8_t kind, const Snapshot& s, const Vertex* v, size_t n);
  void ip_record_water(const WaterConstants& c, int count, bool deferred);
  void ip_record_clear(const float color[4], bool depth_on, float depth);
  bool ip_targets();
  void ip_replay();
  void ip_verify();
  void ip_frame_end();
  void draw_verts_raw(const Vertex* v, size_t n);  // Uploads into the vertex ring and draws with the bound state.
  void probe_record(const Snapshot& s, const float st[2], const uint32_t* list, size_t nverts);
  void probe_run();
  void probe_collect();
  static constexpr UINT kShadowCascades = 3;
  static constexpr float kShadowDepthRange = 8000.0f;  // Light-view depth on each side of the camera.
  Com<ID3D11Texture2D> shadow_tex_;  // Texture2DArray, one slice per cascade.
  Com<ID3D11DepthStencilView> shadow_dsv_[kShadowCascades];
  Com<ID3D11ShaderResourceView> shadow_srv_;
  Com<ID3D11VertexShader> vs_shadow_;
  Com<ID3D11InputLayout> shadow_layout_;
  Com<ID3D11Buffer> shadow_list_, cb_shadow_;
  Com<ID3D11RasterizerState> shadow_raster_;
  Com<ID3D11DepthStencilState> shadow_depth_;
  Com<ID3D11SamplerState> shadow_cmp_;
  bool shadow_ok_ = false, shadow_failed_ = false;
  int shadow_size_ = 0;
  bool shadow_ready();
  // Actor meshes are world-space (their matrix is the view itself), so a frame with no terrain cell
  // through the mesh path (camera at the top of its arc) takes the view from the first caster.
  void shadow_view_fallback();
  uint32_t shadow_fallbacks_ = 0;
  // Draws this frame's casters into the cascades. rows: camera -> (light x, y in world units, depth
  // 0..1); casc[i]: cascade center x, y, 1 / half-size, texel size (world units); dir: sun direction
  // in camera space.
  bool shadow_render(float rows[3][4], float casc[kShadowCascades][4], float dir[3]);
  float sun_world_[3]{}, sun_color_[3]{};
  void read_sun();
  bool sun_view(float out[3]) const;
  // NVIDIA HBAO+ (hbao.cpp, SsaoMode=hbao): full-resolution AO from a linear depth copy into ao_[0].ao.
  bool hbao_run();
  void hbao_release();
  void* hbao_ctx_ = nullptr;  // GFSDK_SSAO_Context_D3D11.
  bool hbao_failed_ = false;
  Com<ID3D11Texture2D> hbao_depth_;
  Com<ID3D11RenderTargetView> hbao_depth_rtv_;
  Com<ID3D11ShaderResourceView> hbao_depth_srv_;
  Com<ID3D11PixelShader> ps_hbao_depth_, ps_hbao_depth_ms_;
  // Intel XeGTAO (xegtao.cpp, SsaoMode=xegtao): compute passes at full resolution into ao_[0].ao.
  bool xegtao_run();
  bool water_sim_init();
  void water_sim_run();
  struct WsTex {
    Com<ID3D11Texture2D> tex;
    Com<ID3D11ShaderResourceView> srv;
    Com<ID3D11UnorderedAccessView> uav;
  };
  Com<ID3D11ComputeShader> cs_ws_source_, cs_ws_fft_[4], cs_ws_evolve_;
  Com<ID3D11Buffer> cb_ws_;
  WsTex ws_state_[2], ws_a_, ws_b_, ws_c_, ws_tmp_, ws_slope_, ws_aux_;
  int ws_cur_ = 0;
  int ws_origin_[2] = {};
  bool ws_started_ = false, ws_valid_ = false, ws_failed_ = false;
  float ws_prev_t_ = -1.0f;
  DWORD ws_log_ = 0;
  // Under water caustic light tile (water_sim.cpp, cs_caustics): 512 x 512 rgba16f with mips.
  ID3D11ShaderResourceView* water_caustics_run();
  Com<ID3D11ComputeShader> cs_caustics_;
  Com<ID3D11Buffer> cb_caus_;
  Com<ID3D11Texture2D> caus_tex_;
  Com<ID3D11ShaderResourceView> caus_srv_;
  Com<ID3D11UnorderedAccessView> caus_uav_;
  bool caus_failed_ = false;
  bool xegtao_accumulate();
  bool xg_failed_ = false;
  UINT xg_w_ = 0, xg_h_ = 0;
  Com<ID3D11Texture2D> xg_raw_, xg_depth_, xg_ao_[2], xg_edges_, xg_final_;
  Com<ID3D11RenderTargetView> xg_raw_rtv_;
  Com<ID3D11ShaderResourceView> xg_raw_srv_, xg_depth_srv_, xg_ao_srv_[2], xg_edges_srv_, xg_final_srv_;
  Com<ID3D11UnorderedAccessView> xg_depth_uav_[5], xg_ao_uav_[2], xg_edges_uav_, xg_final_uav_;
  Com<ID3D11ComputeShader> cs_xg_prefilter_, cs_xg_main_, cs_xg_denoise_, cs_xg_denoise_last_;
  Com<ID3D11Buffer> cb_xg_;
  Com<ID3D11SamplerState> xg_point_clamp_;
  Com<ID3D11PixelShader> ps_xg_depth_, ps_xg_depth_ms_, ps_xg_resolve_, ps_xg_accum_;
  bool interior() const;  // Camera in an interior portal space (post.cpp).
  mutable uint32_t interior_frame_ = 0;  // Last frame the camera was in a space (interior() hold).
  mutable bool interior_seen_ = false;
  float sun_strength() const;
  // Weather (post.cpp): storm intensity 0..1 and the direct sun's share left by the clouds (1 clear).
  static float storm_intensity();
  static float sun_direct();
  float shadow_sun() const;  // Sun shadow strength, 0 at the horizon (post.cpp).
  static constexpr uintptr_t kSkyObject = 0x13206d8;
  // God rays and bloom at a fixed 1/kFxScale of the scene target (independent of SsaoHalfRes: at
  // full resolution the ray march cost up to 5.5 ms at 5120x2880), bloom level 2 at half of that.
  static constexpr UINT kFxScale = 4;
  struct FxTarget {
    Com<ID3D11Texture2D> tex;
    Com<ID3D11RenderTargetView> rtv;
    Com<ID3D11ShaderResourceView> srv;
  };
  FxTarget fx_rays_, fx_rays2_, fx_b1_[2], fx_b2_[2], fx_gi_col_, fx_gi_[2], fx_ssr_;
  FxTarget fx_shore_;  // Deferred water fraction around each 1/kFxScale texel (soft water edge).
  // BloomMode 1 chain: down[0] = the bright pass at 1/kFxScale, each next level half the size; up[k] =
  // down[k] + tent(up[k + 1]) (up[5] is down[5]).
  static constexpr int kBloomLevels = 6;
  FxTarget bl_down_[kBloomLevels], bl_up_[kBloomLevels - 1];
  UINT bl_w_[kBloomLevels] = {}, bl_h_[kBloomLevels] = {};
  // Temporal AA: two float16 histories at the scene target size, read one / write the other.
  FxTarget taa_hist_[2];
  Com<ID3D11PixelShader> ps_taa_, ps_taa_ms_;
  Com<ID3D11Buffer> cb_taa_;
  bool taa_upload(float ao_valid, float ao_weight, bool* cam, float gi_weight = 0.0f);
  // Bitmask GI (post.cpp, GiMode=bitmask) at half the scene size: radiance + normal/depth inputs, the
  // raw scan, its temporal history (rgb + depth, read one / write the other) and the smoothed result.
  FxTarget gib_col_, gib_nd_, gib_raw_, gib_hist_[2], gib_out_;
  UINT gib_w_ = 0, gib_h_ = 0;
  int gib_cur_ = 0;
  bool gib_hist_valid_ = false;
  ID3D11ShaderResourceView* gib_frame(bool ms);
  Com<ID3D11PixelShader> ps_gib_prep_, ps_gib_prep_ms_, ps_gib_, ps_gib_blur_, ps_gib_accum_, ps_shore_, ps_shore_ms_;
  // XeGTAO's own temporal history (R16G16F: AO, camera depth), read one / write the other.
  FxTarget xg_hist_[2];
  int xg_hist_cur_ = 0;
  bool xg_hist_valid_ = false;
  int taa_cur_ = 0;
  bool taa_hist_valid_ = false;
  bool taa_world_prev_ = false;   // The previous frame drew the 3D world: this one is jittered.
  bool taa_jittered_ = false;     // This frame's scene was drawn with taa_jit_.
  uint32_t taa_phase_ = 0;
  bool taa_resolved_ = false;     // Resolved this frame (read_back composes before swap does).
  ID3D11ShaderResourceView* taa_out_ = nullptr;
  float taa_jit_[2]{};
  bool taa_prev_valid_ = false;
  View taa_prev_view_{};
  Com<ID3D11Buffer> cb_sky_id_;
  bool journal_live_ = false;  // This frame drew the live world behind the journal (see journal_world_end).
  bool ui_bg_ = false, ui_bg_used_ = false, ui_sharp_ = false;
  int open_log_frames_ = 0;  // Frames after a journal capture whose timing is logged.
  Com<ID3D11Texture2D> ui_bg_tex_;
  Com<ID3D11RenderTargetView> ui_bg_rtv_;
  Com<ID3D11ShaderResourceView> ui_bg_srv_;
  Com<ID3D11PixelShader> ps_journal_dof_, ps_journal_dof_ms_;
  Com<ID3D11Buffer> cb_jdof_;
  Com<ID3D11Texture2D> jdof_tex_;
  Com<ID3D11RenderTargetView> jdof_rtv_;
  Com<ID3D11ShaderResourceView> jdof_srv_;
  // Translucent draws without depth (fx_mask_draw): their coverage, so the post shadow and occlusion
  // skip them (they show the surface behind in the depth buffer).
  FxTarget fx_mask_;
  Com<ID3D11PixelShader> ps_fx_mask_, ps_fx_mask_ms_;
  Com<ID3D11BlendState> blend_max_;
  bool fx_mask_drawn_ = false;
  void fx_mask_draw(UINT count, UINT first);
  UINT fx_w_ = 0, fx_h_ = 0, fx2_w_ = 0, fx2_h_ = 0, ssr_w_ = 0, ssr_h_ = 0;
  uint64_t water_forced_ = 0;  // Water batches given depth write (TracePost).
  // TracePost: water snapshots by state (depth mode/func/mask, UI plane, blend src/dst, alpha test).
  std::unordered_map<uint64_t, uint64_t> water_states_;
  Com<ID3D11PixelShader> ps_bloom_bright_, ps_bloom_bright_ms_, ps_bloom_down_, ps_bloom_h_, ps_bloom_v_, ps_bloom_down13_,
      ps_bloom_up_;
  Com<ID3D11PixelShader> ps_gi_color_, ps_gi_color_ms_, ps_gi_, ps_gi_blur_, ps_ssr_, ps_ssr_ms_;
  bool fx_target(FxTarget& t, UINT w, UINT h, DXGI_FORMAT f);
  void dump_reset_bounds() {
    dump_x_[0] = dump_y_[0] = dump_oow_[0] = dump_a_[0] = dump_rgb_[0] = 1e30f;
    dump_x_[1] = dump_y_[1] = dump_oow_[1] = dump_a_[1] = dump_rgb_[1] = -1e30f;
    dump_rgb_[2] = dump_rgb_[3] = 0.0f;
    for (auto& r : dump_st_) r[0] = r[1] = 1e30f, r[2] = r[3] = -1e30f;
  }
  void dump_fog_table(const char* what);
  // [Debug] FrameProbe: while a frame dump runs, every 3D triangle and the game-size image of each frame
  // go to u9r_probe_N.bin (tools/probe.py finds pixels that change between frames and who covers them).
  HANDLE probe_file_ = INVALID_HANDLE_VALUE;
  uint32_t probe_seq_ = 0;
  std::string probe_buf_;
  void probe_tri(const float x[3], const float y[3], const float oow[3], int path);
  void probe_frame_end();

  // LFB emulation at game resolution.
  std::vector<uint16_t> lfb_read_;
  std::vector<uint32_t> lfb_write_;
  bool lfb_write_locked_ = false;
  int lfb_write_mode_ = GR_LFBWRITEMODE_565;
  int lfb_origin_ = GR_ORIGIN_UPPER_LEFT;
};

Renderer& renderer();
bool key_down_in_game(int code);
bool map_open();  // The world map (modal gump vtable 0x7539b0) is open.  // Hotkey code held (core/hotkey.h), u9.exe in the foreground.

}  // namespace u9r::glide
