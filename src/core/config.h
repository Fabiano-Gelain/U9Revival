#pragma once

#include <string>

namespace u9r {

struct Config {
  // false = forward everything to real_glide (nGlide), used for parity checks.
  bool use_d3d11 = true;
  std::wstring real_glide = L"glide2x_nglide.dll";
  // Texture memory reported per TMU (grTexMaxAddress). u9.exe splits it into fixed slots per texture
  // size class (0x5ab9e0); 4 MB (Voodoo2) gives 16 slots per class and the game re-uploads textures
  // every frame in detailed scenes. Above 32 the node pool (2048) is replaced (texture_slots), max 256.
  int texture_memory_mb = 128;

  bool borderless = true;  // Borderless window covering the monitor; false keeps the game's window size.
  // false: sync interval 0 + tearing, cadence from the emulated Voodoo refresh (stock nGlide, best on
  // VRR displays); true: sync interval 1.
  bool vsync = false;
  int fps_limit = 0;  // 0 = the refresh rate the game requests from Glide (60 Hz for u9.exe).
  // [Timing] Game timestep from a high-resolution clock, sampled once per frame (see game_timing).
  bool precise_timestep = true;

  // [Graphics]
  // Sharp: hard-edged texels like Nearest, but texel edges are blended over one screen pixel and
  // minification is bilinear with mip blending (shaders.h sharp_uv), so fine stripes do not crawl when
  // the camera moves; Nearest crawls even up close (tavern stairs, M8).
  enum class Filter { Game, Nearest, Sharp, Bilinear, Anisotropic };
  int msaa = 4;            // Samples per pixel for the 3D scene: 1, 2, 4 or 8.
  int internal_scale = 1;  // SSAA: the 3D scene renders at N x the output size (1..4) and is box-filtered down.
  // [Graphics] Taa: temporal anti-aliasing (taa.cpp), sub-pixel jitter + reprojected history. Meant
  // to replace MSAA / InternalScale (MSAA=1, InternalScale=1); needs SeparateUI so the HUD is not jittered.
  bool taa = true;
  float taa_history = 0.9f;  // [Graphics] TaaHistory: history weight per frame (0.5..0.97).
  float taa_sharpen = 0.5f;  // [Graphics] TaaSharpen: contrast-adaptive sharpening of the TAA result (0 = off..1).
  // Hor+ widescreen: the game's viewport width follows the display aspect at the 4:3 vertical FOV.
  bool widescreen = true;
  bool separate_ui = true; // HUD/UI in its own non-antialiased layer at output resolution.
  Filter world_filter = Filter::Sharp;
  Filter ui_filter = Filter::Sharp;
  int anisotropy = 16;
  // [Graphics] VoodooDepth: quantize W-buffer depth like the Voodoo's 16-bit W (4.12 float) so
  // near-coplanar decals tie and the later draw wins instead of z-fighting by view angle.
  bool voodoo_depth = true;
  float world_lod_bias = 0.0f;  // Added to the game's LOD bias for 3D textures; negative = sharper.

  // [Post] Fog: the game's table fog (still per fragment in ps_main) gains height falloff (density
  // halves every FogHeight world units above the camera, 0 = flat) and fades geometry fully into fog
  // from FogEdge x far, hiding the far-plane edge.
  bool post_fog = true;
  // [Post] SkyFog: distant fogged geometry takes the color of the sky behind it (0..1); Scattering:
  // sunlit aerial haze, strongest toward the sun (0..2); GodRays: light shafts from the sun (0..2);
  // Bloom: glow around bright parts of the scene (0..2) above BloomThreshold (0..1).
  float sky_fog = 1.0f;
  float scattering = 0.4f;
  float god_rays = 0.6f;
  float bloom = 0.6f;
  float bloom_threshold = 0.65f;
  float fog_height = 3000.0f;
  // [Post] ActorShadows: sun shadows of characters from a shadow map (0..1 darkening, 0 = off and the
  // game's blob shadow stays); ShadowDistance: actors within this distance of the camera cast them;
  // ShadowSoftness: filter radius in shadow-map texels; ShadowMapSize: 1024..8192 (read at startup).
  float actor_shadows = 0.55f;
  float shadow_distance = 2000.0f;
  float shadow_softness = 1.5f;
  // [Post] SunFacing: shade on faces turned from the sun (0..1 of the shadow darkness; 1 = as dark as a
  // cast shadow); SunFacingRadius: world units its normals span (0 = 2-pixel normals, one per triangle).
  float sun_facing = 1.0f;
  float sun_facing_radius = 0.0f;
  // [Post] ActorSelfShadow: on characters, occluders closer than this (world units toward the sun) are
  // ignored, i.e. no shadow of the body on itself, and no facing shade (0 = both as on scenery).
  float actor_self_shadow = 60.0f;
  // A/B switches for the effects-review fixes (2026-11-14): FxMask (translucent effects skip shadow/AO),
  // ShadowKeepCasters (off-screen casters kept; 0 = 10-second age), SunFacingFar (terrain facing shade
  // past the shadow range), ShadowFogAware (darken only the surface part of fogged pixels).
  // Defaults are the pre-volumetric behavior (0dedcf8), which the user confirmed as working.
  bool fx_mask = true;
  bool shadow_keep_casters = false;
  bool sun_facing_far = false;
  bool shadow_fog_aware = false;
  int shadow_map_size = 2048;
  // [Post] SceneShadows: everything opaque casts sun shadows (buildings, trees, terrain), not only
  // actors; SceneShadowDistance: reach of the outer cascade from the camera.
  bool scene_shadows = false;
  bool shadow_alpha_test_opaque = false;
  // [Post] TreeCanopyShadows: tree crowns (solid alpha-tested plates) cast a dappled generic canopy;
  // TreeCanopyDensity: share of the crown that casts (0..1).
  bool tree_canopy_shadows = false;
  // [Post] ContactShadows: short screen-space rays toward the sun for detail the shadow map misses
  // (feet, props, folds); ContactShadowLength: ray length in world units.
  bool contact_shadows = false;
  // [Post] Volumetric: sunlight scattered in the air, shadowed by the scene (light shafts between
  // trees and buildings, 0..2; 0 = the screen-space god rays instead). Off: the user preferred the
  // fog and god rays without it (2026-11-14).
  float volumetric = 0.0f;
  float contact_shadow_length = 40.0f;
  float tree_canopy_density = 0.55f;  // [Post] ShadowAlphaTestOpaque (A/B, see renderer.h shadow_state).
  float scene_shadow_distance = 5000.0f;
  float fog_edge = 0.85f;
  // [Post] SSAO: ambient occlusion from the depth buffer (u9.exe only has per-vertex lighting), over
  // SsaoRadius world units, faded out toward SsaoDistance; SsaoDebug shows the AO term alone.
  bool ssao = true;
  float ssao_radius = 100.0f;
  float ssao_intensity = 1.0f;
  float ssao_distance = 8000.0f;
  bool ssao_debug = false;
  // [Post] SsaoHalfRes: occlusion computed at half the scene resolution and upsampled by depth (AO is
  // low-frequency and blurred anyway); SsaoMaxScreen caps the radius on screen (fraction of the height).
  bool ssao_half_res = false;
  int ssao_mode = 3;  // [Post] SsaoMode: 0 classic, 1 gtao, 2 hbao (NVIDIA HBAO+), 3 xegtao (Intel XeGTAO); 2-3 full resolution.
  // [Post] XeGtaoQuality 0..3 (low, medium, high, ultra: 1/2/3/9 slices) and XeGtaoDenoise passes (0..3).
  int xegtao_quality = 2;
  int xegtao_denoise = 1;
  // [Post] XeGtaoThin: thin-occluder compensation (0..1; 0 = everything solid behind its silhouette,
  // which darkened the sides of the characters' legs); XeGtaoPower: final AO curve (XeGTAO default 2.2).
  float xegtao_thin = 0.5f;
  float xegtao_power = 2.2f;
  float ssao_thickness = 0.7f;  // [Post] SsaoThickness: GTAO thin-occluder compensation (0 = off, 0..4).  // [Post] SsaoMode: gtao (1, horizon-based) or classic (0, hemisphere kernel).
  float ssao_max_screen = 0.5f;
  // [Post] GlobalIllumination: one screen-space diffuse bounce (0 = off, up to 3), gathered over
  // GiRadius world units and faded out toward GiDistance.
  float gi = 1.0f;
  float gi_radius = 400.0f;
  float gi_distance = 8000.0f;
  float gi_sky = 0.5f;  // GiSky: weight of the light from samples that reach the open sky (0..2).
  bool gi_water = true;  // [Post] GiWater: water surfaces receive bounce light (never occlude or emit it).
  float gi_emissive = 4.0f;  // [Post] GiEmissive: how strongly spells, flames and glows light their surroundings (0 = off).
  bool shadow_on_water = true;  // [Post] ShadowOnWater: water surfaces receive sun cast shadows.
  // [Post] InteriorShadow: indoors, interior surfaces are fully in shadow (no sun through openings).
  bool interior_shadow = false;
  // [Post] IndoorLamps: night lights (house lamps) keep their night range by day while the camera is in an
  // interior (night_lights.cpp); the game gives them zero range from 7:30 to 16:30.
  bool indoor_lamps = true;
  // [Post] SwampLayer: the swamp's mud layer (water mode 0x16) drawn opaque at every distance (1) instead of
  // the game's per-triangle alpha near the camera (0), whose edge showed as a sawtooth line (gpu_water.cpp).
  bool swamp_layer = true;
  // [Post] TerrainShadows: hills shade from a heightmap of the terrain cells (ray-marched toward the sun)
  // instead of the cascades; TerrainShadowLength: how far a hill's shadow reaches (world units).
  bool terrain_shadows = false;
  float terrain_shadow_length = 6000.0f;
  // [Post] PointLights: the game's torches, candles and spells lighting shadowed surfaces per pixel
  // (0 = off, 1 = the game's own intensity, up to 3).
  float point_lights = 1.0f;
  int point_shadows = 0;         // [Post] PointShadows: lights nearest the camera with a shadow cube (0..8).
  int point_shadow_size = 512;   // [Post] PointShadowSize: cube face size (restart).
  // [Post] PointShadowStrength: darkening where a shadowed light is blocked, outside our own shadows
  // (-1 = ActorShadows, the sun's).
  float point_shadow_strength = -1.0f;
  // [Post] Tonemap: bloom and rays added in linear light over the inverse of a tone curve (identity up
  // to ToneKnee, a soft shoulder above), so highlights roll off instead of clipping; Exposure scales it.
  bool tonemap = true;
  float exposure = 1.0f;
  float tone_knee = 0.5f;
  // [Post] Reflections: screen-space reflections on water (0 = off, up to 2), rays up to
  // ReflectionDistance world units, the captured sky where they miss; SunGlint: sun highlight (0..4).
  float reflections = 1.0f;
  float reflection_distance = 3000.0f;
  float sun_glint = 1.0f;
  // [Post] PlanarReflections: the water plane nearest the camera reflects the frame's resident geometry
  // drawn mirrored (parts off screen or hidden included); other water keeps the screen-space rays.
  bool planar_reflections = true;
  // [Post] SkySeamBlur: soften the borders between u9.exe's sky dome tiles (their textures do not
  // continue across them) with a blur this wide, as a fraction of the screen height (0 = off).
  float sky_seam_blur = 0.0f;  // Off: both attempts looked worse to the user (RE_NOTES Planar reflections section).
  float underwater_ssao = 0.0f;  // [Post] UnderwaterSsao: SSAO strength while the camera is under water (0..1).
  // [Post] UnderwaterLook: while the camera is under water, light absorbed with distance
  // (UnderwaterAbsorption, red first), sun caustics on the ground (UnderwaterCaustics) and light shafts
  // from the surface (UnderwaterRays); 0 turns each off.
  bool underwater_look = true;
  float underwater_absorption = 1.0f;
  float underwater_caustics = 1.0f;
  float underwater_rays = 1.0f;
  // [Post] UnderwaterVisibility: view distance fully hazed under water (0 = absorption only); kept
  // inside the object fade-in distance so objects never appear in plain view.
  float underwater_visibility = 2500.0f;
  float caustic_texel = 6.0f;  // [Post] CausticTexel: world units per caustic block (game texture look).
  // [Post] Preset: 0 Custom (the individual values above), 1 Low, 2 Medium, 3 High; overrides the
  // effect switches when not Custom (apply_preset). Changed in game from the overlay (Home / End).
  int preset = 0;
  bool trace_post = false;  // [Debug] TracePost: GPU time of the post passes in the log.
  bool trace_lighting = false;  // [Debug] TraceLighting: game vertex relights per second (lighting_budget.cpp).
  // Hotkeys stay off F1-F12 (the HUD item slots) and off everything bound in the game's keymaps
  // (Default.kmp, KEYMAP.NEW): keypad * / -, Scroll Lock, Insert, Home, End are free.
  int post_key = 0x6a;        // VK_MULTIPLY (keypad *): toggle post-processing in game (A/B comparisons).
  int ssao_debug_key = 0x6f;  // VK_DIVIDE (keypad /): cycle the post debug views in game.

  // [World] Overrides Options.ini Far/Middle/DungeonClippingPlaneDistance (world units); 0 keeps them.
  int draw_distance = 8000;
  // [World] MiddleClippingPlaneDistance override: objects without the "far" flag (0x55fb40) clip here.
  // Their per-object CPU work dominates long views. 0 = draw_distance.
  int object_distance = 4000;
  // [World] DungeonDistance: DungeonClippingPlaneDistance override; -1 = DrawDistance, 0 = keep
  // Options.ini (the game's sliders leave it at 2000).
  int dungeon_distance = 0;
  // Stretches the game's fog with distance. The game builds its fog table in fixed world units
  // (full at ~5000 regardless of the far plane); 0 = auto: draw_distance / 5000, the game's
  // own top preset, so the fog keeps closing in at the far plane.
  float fog_scale = 0.0f;
  // [World] LodDistanceScale: multiplies the distance at which buildings/objects switch to coarser
  // models (Options.ini LODScale, read with atoi into camera +0x224), tuned for u9.exe's 2000-5000
  // view. 0 = auto: fog_scale (the draw distance factor); 1 = stock. Cheap: x4 kept mesh time.
  float lod_distance_scale = 0.0f;
  // [World] TerrainLodScale: same for terrain cells (0x52bef0: levels at 3072/5120/6144 from the
  // camera). Expensive: full-detail terrain goes through u9.exe's per-triangle path (x4: +25 ms per
  // frame at CellRadius 20, user walk M8); 1 = stock, 0 = LodDistanceScale.
  float terrain_lod_scale = 1.0f;
  // Options.ini LODsFromAvatar override: model LODs follow the Avatar's distance instead of the
  // orbiting camera's, so buildings stop switching models while the Avatar stands still.
  bool lods_from_avatar = true;
  // Options.ini MaxObjCullSize override: beyond CullStartDist, objects whose projected radius
  // (radius * 500 / camera distance, 480-line pixels) is below this are not drawn (0x55fb40). The
  // stock 10 culls ~60 px wide objects at 1440p; 3 drew 43k instead of 26k tris in town. 0 = keep.
  int object_cull_size = 2;
  // Options.ini MaximumPortalRange override: interior spaces (and objects in them, e.g. doors) are
  // drawn only while the camera is this close to one of their portals (0x53c254). 0 = auto: the
  // stock value times fog_scale (the draw distance factor), so doors stop popping as the camera orbits.
  int portal_range = 700;
  // [World] WakeDistance: objects drawn farther than this from the camera stay asleep (no AI or
  // physics; they look frozen). 0 = off: every drawn object wakes, as u9.exe does.
  int wake_distance = 0;
  // [Performance] WakeBudget: asleep objects drawn beyond the stock far distance (5000) that may wake
  // per frame; the rest wake on the next frames. 0 = no cap (a camera cut wakes them all at once).
  int wake_budget = 0;
  // [Performance] CellKeepSeconds: map cells that leave the visible set stay active this long (up to
  // CellKeepMax cells), instead of being unloaded and reloaded by far objects' scripts after every
  // camera change. 0 = stock (unload at once). Only with DrawDistance > 0.
  int cell_keep_seconds = 0;
  int cell_keep_max = 1024;
  // [Performance] CellUnloadBudget: at most this many active map cells are deactivated per frame when
  // they leave the visible set; the rest stay active a few frames longer and go in later frames
  // (cell_cache.cpp). 0 = stock (all at once: 140-230 cells, 15-60 ms on a camera cut).
  int cell_unload_budget = 16;
  // [Performance] Replace the CRT __ftol (0x710e40, two fldcw per call, ~18% of render time at long
  // draw distances) with SSE3 fisttp. Same truncation and result.
  bool fast_ftol = true;
  // [Performance] MeshFastPath: opaque mesh triangles that need no near-plane clipping go straight to
  // the D3D11 renderer instead of through u9.exe's per-triangle rasterizer path (0x5624e0).
  bool mesh_fast_path = true;
  // [Performance] GpuWater: the water pass 0x560680 (every terrain cell, per triangle on the CPU) runs
  // in a vertex shader over cell geometry kept on the GPU (gpu_water.cpp); near translucent water stays
  // on the engine path.
  bool gpu_water = true;
  // [Performance] GpuMeshes: fast-path meshes wholly in front of the near plane draw from geometry kept
  // on the GPU (gpu_mesh.cpp, vs_res) instead of per-triangle CPU work; needs MeshFastPath (F7 toggles both).
  bool gpu_meshes = true;
  // [Performance] TextureArrays: GPU-resident batches that differ only in their TMU0 texture (same
  // size) sample it from a texture array slice and stay one draw (F8 toggles).
  bool texture_arrays = true;
  // [Performance] LightingBudget: per-frame cap, in the engine's own relight units (0x4d8d10's return,
  // ~0.5 ms per 1000), for relighting geometry that was already lit; the rest waits for the next
  // frames. 0 = stock behavior (a global light change relights ~1000 meshes in one 20-40 ms frame).
  int lighting_budget = 4000;
  // [Performance] CollisionShortcut: shorten collision endpoint walks of objects re-entering the
  // world far from their place (collision_fast.cpp); same contacts as u9.exe.
  bool collision_shortcut = true;
  // [Performance] SoundPumpMs: minimum ms between the extra sound manager updates u9.exe runs after
  // each map cell (de)activation (sound_pump.cpp); 0 = stock (one per cell, ~200 in a camera cut).
  int sound_pump_ms = 4;
  // [Performance] ActivationBudgetMs: per-frame time for map cell activations that actors' ground
  // probes request beyond the stock range (activation_budget.cpp); later ones wait for the next
  // frames. 0 = stock. Refuted (the stuck-actor fallback activates the cells anyway): opt-in only.
  int activation_budget_ms = 0;
  // [Performance] CellStreamUs: per-frame time for extra map cell streaming steps (cell_stream.cpp);
  // u9.exe completes one cell per frame, so at long draw distances the view fills in over seconds.
  // 0 = stock.
  int cell_stream_us = 0;
  // [World] CellRadius: map cells (1024 units) within this radius of the viewpoint stay loaded with
  // their objects in every direction, on top of the camera's footprint, so turning does not reload
  // them (cell_stream.cpp). The radius used shrinks to keep the game's 1024 in-memory texture ids
  // (one per terrain cell) from running out. 0 = stock.
  int cell_radius = 0;
  // [World] FadeInMs: objects that start being drawn while wholly inside the screen (newly streamed
  // cells, size/far/portal transitions) fade in with a dither over this many ms instead of popping;
  // objects entering from the screen edges and camera cuts are not faded; visible LOD switches crossfade
  // over the same time (object_fade.cpp). 0 = off (stock pops).
  int fade_in_ms = 300;
  // [World] FarShakeFix: creatures farther than 3000 units from the Avatar request a camera shake with a
  // negative magnitude that u9.exe turns into a full-strength one; with DrawDistance they are awake and
  // shake the camera for seconds (camera_shake.cpp). 1 = ignore those requests.
  bool far_shake_fix = true;
  // [Performance] ResourceSpinUs: microseconds a synchronous resource request and the resource
  // worker poll their events before blocking (resource_spin.cpp). 0 = stock (two thread wake-ups
  // per request, ~3500 requests on a dialog camera switch).
  int resource_spin_us = 200;

  bool overlay = false;       // Frame-time overlay visible at start.
  // VK_INSERT: off -> frame stats -> stats + graphics preset. Insert, Home and End are bound in neither
  // of the game's keymaps (Default.kmp, KEYMAP.NEW), unlike F1-F12 (reserved, HUD slots) and PageUp/Down.
  int overlay_key = 0x2d;
  int preset_prev_key = 0x24;  // VK_HOME, while the preset line is shown.
  int preset_next_key = 0x23;  // VK_END.
  int screenshot_key = 0x91;  // VK_SCROLL: full-monitor capture to u9r_shots (parity checks).
  int frame_dump_key = 0x6d;  // VK_SUBTRACT (keypad -): log every draw batch of the next frame.
  int frame_dump_frames = 1;  // Consecutive frames per F10 press.
  bool frame_probe = false;   // [Debug] FrameProbe: F10 dumps also write triangles + images to u9r_probe_N.bin.
  int mesh_path_key = 0;      // Toggle MeshFastPath in game (A/B comparisons); 0 = none.
  int gpu_water_key = 0;      // Toggle GpuWater in game; 0 = none.
  int texture_array_key = 0;  // Toggle TextureArrays in game (A/B: the image must not change); 0 = none.

  bool virtual_cursor = false;  // Remap the game's cursor to a game-resolution virtual cursor.
  double mouse_scale = 0.33;  // Virtual cursor pixels (game resolution) per raw mouse count.
  // [Input] SmoothMouseLook: mouse look turns by the exact cursor motion instead of whole 640x480 UI
  // units (3-4 screen pixels per step at 1440p), so slow turns no longer step.
  bool smooth_mouse_look = true;
  // [Input] DiagonalMovement: forward/backward and sidestep keys held together move diagonally.
  bool diagonal_movement = true;

  bool trace_glide = false;
  bool trace_input = false;
  bool trace_present = false;
  bool trace_camera = false;  // Log u9.exe camera viewport/FOV setup calls.
  bool trace_frames = false;  // Per-frame CSV of engine phases, waits and IO (u9r_frames.csv).
  int benchmark = 0;  // [Debug] Benchmark: unattended camera route, then exit (bench.cpp); forces TraceFrames.
  bool trace_follow = false;  // [Debug] TraceFollow: follow camera state per frame to u9r_follow.csv (follow_trace.cpp).
  bool trace_world_gpu = false;  // [Debug] TraceWorldGpu: geometry residency and water/draw cost (world_probe.cpp).
  bool trace_shadows = false;  // [Debug] TraceShadows: actor shadow map state every 2 s (shadows.cpp).
  bool trace_set_group = false;  // [Debug] TraceSetGroup: engine callers of the rasterizer set_group in frame dumps.
  bool trace_pops = false;  // [Debug] TracePops: object visibility/LOD transitions to u9r_pops.csv (pop_trace.cpp).
  int crash_dump = 1;  // [Debug] CrashDump: minidump on a fatal exception (0 off, 1 small, 2 full memory).
  int dump_key = 0x13;  // [Debug] DumpKey: full-memory snapshot of the live process (0x13 = Pause); 0 = off.
  int actor_check_s = 0;  // [Debug] ActorCheck: seconds between actor consistency scans (actor_check.cpp); 0 = off.
  bool memory_map = false;  // [Debug] MemoryMap: address space by owner with each memory line (memory_log.cpp).
  int memory_log_s = 60;  // [Debug] MemoryLog: seconds between memory lines (memory_log.cpp); 0 = off.
  bool trace_conversation = false;  // [Debug] TraceConversation: conversation/freeze state changes (strafe.cpp).
  bool verify_collision = false;  // [Debug] VerifyCollision: CollisionShortcut checked against the stock swap (collision_fast.cpp).
  bool verify_mesh_path = false;  // Draw meshes the original way and log how the fast path would differ.
  double trace_interval_s = 5.0;
  int trace_sample_after_ms = 20;  // TraceFrames stack samples once a frame is this old; 0 = every frame.
};

// Loads u9remaster.ini from the game directory; missing keys keep defaults.
const Config& config();
void set_post_preset(int preset);  // Writes [Post] Preset to the INI and reloads the [Post] values.
const char* preset_name(int preset);
void reload_post_config();  // Re-reads the [Post] tuning values (fog/SSAO numbers) from the INI.

} // namespace u9r
