# Roadmap

Each `M#` is one milestone = one Claude session. Finish it, update this file and `RE_NOTES.md`, then start a fresh session.

## M0 — Reconnaissance and tooling
- [x] Project skeleton, build presets, deploy script
- [x] Identify install: GOG build, nGlide + GOG D3D wrapper bundled (see RE_NOTES)
- [x] User: install Ghidra + GhidraMCP, x32dbg, RenderDoc
- [x] Ghidra headless export script (`tools/ghidra/`) → functions, strings, xrefs into `re/exports/`
- [x] Confirm game runs in Glide mode (`Game Rasterizer=3`) with stock nGlide; note visual differences vs D3D
- [x] Glide passthrough tracer: our `glide2x.dll` forwards to `glide2x_nglide.dll` and logs per-frame call stats
- [x] Decide renderer target (expected: Glide → D3D11) and record rationale here
  - Decision: **Glide → D3D11**. Glide path already runs faster and smoother than the D3D7 path, the game uses a small API surface (48 functions, ~15 per frame), draws arrive as pre-transformed vertices through a handful of entry points we fully own, and the HUD/world distinction is visible via filter/texture state. D3D7 would mean wrapping DirectDraw + D3D7 (much larger surface, already covered poorly by the GOG wrapper).

## M1 — Base renderer (Glide → D3D11)
- [x] Implement used Glide 2.x subset (state, textures, vertex draws, LFB if used)
  - All 48 functions u9.exe imports. LFB read/write emulated but not yet seen in use. Mouse mapping replicates stock nGlide (see RE_NOTES); swap paced to the requested Voodoo refresh like nGlide.
- [x] Native resolution, borderless fullscreen, correct w-buffer → reversed-Z float depth
- [x] Vsync / fps cap / frame-time overlay (toggle key)
  - Default presents like stock nGlide (sync interval 0 + tearing, cadence = Glide refresh); measured with PresentMon to match nGlide. `FpsLimit`, `VSync`, overlay on F11.
- [x] Parity check vs nGlide via screenshots at fixed locations
  - F9 desktop-duplication screenshots in both modes; fog, alpha, colors, sky, HUD and lighting match (mean color within 0.2/255). Remaining difference is texture sharpness: nGlide applies MIPMAPLODBIAS = smallLod − 8 (see RE_NOTES); ours keeps real Voodoo LOD. Sharpness/anisotropic options belong to M2.

## M2 — Image quality
- [x] MSAA and SSAA (internal scale), optional SMAA
  - `MSAA` 1/2/4/8 + `InternalScale` 1..4 (box-filtered). Alpha-tested/chroma-keyed draws run the pixel shader per sample, so foliage/grate cutouts are antialiased too. SMAA not implemented (not needed: MSAA + per-sample cutouts + SSAA cover it).
- [x] Texture filtering per category: 3D world / 2D UI, each nearest | bilinear | anisotropic
  - `WorldFilter` / `UIFilter` = game | nearest | sharp | bilinear | anisotropic, `Anisotropy`, `WorldLodBias`. UI = triangles on the flat 1/w = 0.01017 HUD plane (see RE_NOTES).
- [x] UI pass rendered separately without AA
  - UI layer at output resolution (premultiplied alpha), composited over the resolved scene; UI also writes depth into the scene so post-HUD world draws stay occluded like the original.
- [x] All options in `u9remaster.ini`
  - `[Graphics]` section; F10 frame dump (`[Debug] FrameDumpKey`) logs every batch of one frame.

## M3 — Widescreen
- [x] Locate projection/FOV setup (start from `CameraZoom` xrefs) and patch for Hor+
  - `[Graphics] Widescreen`: viewport width = 480 x display aspect (854 on 16:9), focal from the 4:3 width (vFOV 46.8° as at 640x480). `CameraZoom` in Options.ini is unused by the camera.
- [x] Classify UI draws; keep 4:3 UI centered or edge-anchored, no stretching
  - UI plane drawn centered 4:3 by the renderer; the game's UI<->screen cursor conversions patched to the same mapping (picking, warps, journal clicks, mouse messages); free-cursor edges moved to the real screen edges. Journal backdrop (screen capture) kept full width.
  - Known limitation: UI dragged outside the 4:3 area is clipped (the rasterizer clips in game screen space, 0x589f50), as on a 4:3 screen.
  - Journal backdrop drawn from an output-resolution copy of the frame taken at the game's LFB capture (was a 640x480 squashed capture with a 1 px gap/bluish edge).
  - Fixed on the way: journal/book never visible with `SeparateUI` (its backdrop is a no-depth-write UI draw that must stay under the 3D book).
- [x] Fix culling/frustum for wider view
  - Free: frustum planes (0x55eea0) are rebuilt from the patched focal; no edge pop-in in testing.
- [x] Movies and menus letterboxed correctly
  - Movies play through DirectShow in a child window (0x584a70, GOG `dshow.dll` wrapper) and come out centered 4:3 with bars; main menu is a 3D scene and widens like gameplay.

## M4 — Stutter and high framerate
- [x] Measure: frame-time capture + disk IO timing per frame (`[Debug] TraceFrames`, `tools/frames.py`)
- [x] Replace `timeGetTime` timing with high-resolution timer where it drives frame logic (GameTick 0x49cef0 replaced: QPC dt with carried remainder, no GetTickCount spin; `[Timing] PreciseTimestep`)
- [x] Find frame-rate-dependent logic (animation, physics, `SpeedFactor`) and decouple or fix timestep — dt-driven systems are rate independent; object simulation (0x57def0) steps once per GetTickCount edge (≤64 Hz), so the engine stays at 60 fps; high framerate moved to M7 (frame interpolation)
- [x] Streaming: async loading / preload, tune `MaxMeshesPerFrame`, `MeshCache*` — texture uploads in native 16-bit DXGI formats (3.13 → 0.33 ms/MB); the periodic 28 ms hitches are the journal opening (screen capture + save list), not world streaming; cold archive reads (~5 ms) fit the frame budget; prefetch dropped (archives are exclusive, mapping crashed the game)
- [x] Frame-time spikes when looking at a house with furnished interior (house in the starting area; present before M2): measure whether CPU (engine culling/mesh processing), streaming or draw count causes it — texture cache thrashing (4 MB/TMU → 16 slots per size class); fixed by reporting 16 MB/TMU (`[Glide] TextureMemoryMB`)

## M5 — Draw distance
- [x] Raise clip planes / cull distances beyond INI limits; fix fog to hide the edge ([World] DrawDistance/ObjectDistance/FogScale/LODsFromAvatar/PortalRange, texture slot pool up to 256 MB/TMU, fast __ftol, Voodoo W-depth quantization)
- [x] Crash ~10 s into the town save at DrawDistance 20000 (0x4bf619: actor without world object, 0x4f3bb0); guard returns the actor's stored position (hit once for actor 194, no crash)
- Remaining M5 items (post-processing, SSR, journal DoF, texture replacement) moved to M8 when performance and pop-in became the priority (2026-11-08).

## M6 — Performance (priority)
Goal: stable 60 fps with no spikes at DrawDistance 20000, plus headroom for M7 (fixing pop-in means drawing more). Baseline (RE_NOTES "Main-thread frame budget"): ~10.5 ms real work per frame in the town view, spikes 30-40 ms.
- [x] Capture geometry before the engine's software transform: `[Performance] MeshFastPath` replaces 0x5624e0; opaque triangles in front of the near plane (~89%) go straight to D3D11 with GPU clipping, the rest keep the engine path. Bit-exact vs the engine (`[Debug] VerifyMeshPath`, 55.9M triangles, 0 mismatches); town render work 9.7 → 6.4 ms, p99 22 → 17.3 ms
- [x] Study: multithreading gains — single-threaded fixes first (~1.6 ms), then split vertex lighting across workers or move it to the GPU; render thread only if frame interpolation needs the headroom
- [x] Single-threaded fixes from the study: texture lookup 0x5abeb0 walks from the MRU tail (0.91 → 0.34 ms), push_fast_tri without initializer_list min/max (1.15 → 0.79 ms), TextureMemory hash index (0.17 → 0.09 ms); mesh loop 4.89 → 4.10 ms, p99 17.8 → 16.9 ms, texture uploads unchanged
- [x] Vertex lighting spikes: not big meshes but mass relights — a global light change every ~6 s dirties ~1000 already-lit geometries and the engine gate (budget +0x8c = 0, forced on (frame+1)%5) relights them in one frame (21-38 ms). `[Performance] LightingBudget` (4000 engine units ≈ 2 ms/frame) defers already-lit geometry past the budget (still valid colors), never-lit always passes; bursts now spread over 6-12 frames at 16.7 ms, max lighting per frame 38 → 4.6 ms
- [x] Logic hitches on camera cuts (dialogs) at DrawDistance 20000. Cause: drawn objects wake (0x55fb40), simulate, activate their own map cell (0x4ceb30 → 0x4ca680) and their objects walk the collision lists swap by swap. Done: `CollisionShortcut` (exact, 99.9% of swaps relinked without the engine; benchmark cuts 15 M → 0.02 M swaps); `WakeDistance` opt-in only (froze NPCs); unattended benchmark `tools/bench.ps1`; `SoundPumpMs` (the engine ran a full sound update per (de)activated cell, ~200 per cut = 10-17 ms; benchmark cut max 53.8 → 34.8 ms, logic 23-41 → 12-25 ms). Left: 5 of 8 benchmark cuts still 25-36 ms = the frustum's cell flush (2300-3200 object removals, scripts/actors/frees spread, no hot spot) plus the new cells' loads; keeping near cells loaded and turning off the CRT small-block heap were measured and refuted (RE_NOTES). Only a frame-spread flush is left (deactivation and terrain release 0x52c1a0 must move together, nodes kept alive past 0x5e0dc0). Real dialogs (2026-11-09): much better, but spikes of 100-400 ms remain at dialog start/end and NPC <-> Avatar camera switches = cell thrash (cells unloaded on a camera switch and reactivated by far objects' scripts a few seconds later). Refuted: `WakeBudget` (wakes are not the trigger), `CellKeepSeconds` cell cache (fewer reloads but texture slot exhaustion: magenta textures, flickering HUD, +130 MB). Re-investigated: burst cost is ~0.1 ms per activated object (not per cell); 82% of activations are actors' movement-step ground probes (0x57cf11 → 0x580d60) in far cells re-entering the set. Refuted: `ActivationBudgetMs` (deferring those probes): a failed step sends the actor into the stuck fallback (0x57d480: retries, then forced placement via the 0x568950 box query), which activates the same cells; dialog frames > 100 ms 12 -> 17. Third failed approach; direction chosen with the user: make each activation cheaper without changing behavior. `ResourceSpinUs` (200): appearance requests no longer sleep twice per request (benchmark 23 -> 15 us per request; user dialogs 19.3 -> 11.7 us, request time in the 10 worst frames 57 -> 33 ms, no visible bugs). Accepted with the user (2026-11-09): better, not fully solved; the remaining ~250 ms frames are collision walks (0x56eab0 re-parks objects with no ground on every probe, 0x565920 bubbles, 0x565800), exact-bound without an index: see the M11 item.
- [x] Per-vertex projection in 0x55fb40 still runs on the CPU: send camera-space vertices to the GPU for fast-path meshes (only if the budget after the items above still justifies it) — not justified: all-frame samples (benchmark, 2026-11-09) put transform + projection (0x4e1f60 + 0x55fb40 self) at ~0.3 ms of ~6.9 ms real work, with ~9.2 ms per frame idle in swap; dropped
- [x] Journal open hitch (~28 ms): our synchronous grLfbReadRegion GPU readback is ~7 ms of it; replace with a cheaper readback — the game-size pick runs on the GPU (`ps_lfb_pick`), only 854x480 crosses to the CPU: 10.2 → 7.2 ms with the GPU still busy, 4.4 → 1.2 ms idle, bit-exact (benchmark `verify_read_back`, 0 of 409920 pixels differ); the rest is waiting for the frame being read
- [x] Acceptance capture: TraceFrames + PresentMon on the town route at 20000, p99 frame time and spike count vs the baseline above. Benchmark part done (2026-11-09, `m6_off` = MeshFastPath/LightingBudget/CollisionShortcut/SoundPumpMs off vs `m6_on`, same save): busy p50 7.3-8.3 → 5.7-6.8 ms, p99.9 51.3 → 33.9 ms, frames >33 ms 8 → 3, max 69.8 → 36.9 ms, interval p99 16.8 both. Left: the user's town route with PresentMon (needs the user at the PC) User town route (2026-11-09, `pm_m6_accept`, `user_m6_accept2`): PresentMon 180 s MsBetweenPresents p50 16.67, p99 16.79, p99.9 88.6 ms, 9 frames > 100 ms; TraceFrames 393 s p99 16.84 ms, 19 frames > 100 ms, all cell-activation bursts in the first ~112 s (none > 50 ms from 120 s on) vs baseline p99 ~22 ms with 30-40 ms spikes. Residual bursts: M11 collision index.

Pending in-game checks (user, at the PC): journal backdrop looks identical when opened (GPU LFB pick); sound during area transitions and camera cuts (SoundPumpMs); a few real dialogs at DrawDistance 20000 (cut hitches); then the PresentMon town route above.

## M7 — Geometry pop-in (priority)
Objects appear/disappear/switch models abruptly. Mechanisms already identified (RE_NOTES "Draw distance"), none yet tied to a specific visible pop:
(a) size cull in 0x55fb40: drawn only if radius·500/dist ≥ MaxObjCullSize, hard on/off;
(b) objects without flag 0x40 clip at the Middle plane, not Far;
(c) LOD switch round(dist² / LODScale²) swaps models instantly;
(d) streaming throttles `MaxMeshesPerFrame=2` / `MaxInstancesPerFrame=5` delay newly needed meshes;
(e) portal range (700) hides interiors/spaces.
Already refuted/fixed: texture slot thrashing (M5), door-frame z-fighting (W quantization), LODs from the orbiting camera (`LODsFromAvatar`).
- [x] Measure: log per-object visibility/LOD transitions from 0x55fb40 (object, distance, cause a-e, frame) on a fixed route, and capture video; frame-by-frame analysis to attribute every visible pop to a cause — TracePops (2026-11-09/10): ~81% of mid-screen arrivals are objects of the cell completed that frame or a neighbour (one cell per frame, queue never drains); size/far/portal rare; LOD switches ~20/min on screen; video capture froze the game, screenshots used instead
- [x] Fix per cause, in order of how many pops it explains: fade instead of pop (reuse the rasterizer distance fade 0x5a0a2b for cull/Middle transitions; dithered or alpha crossfade between LODs), tuned thresholds/streaming limits within the M6 budget — `FadeInMs`: dithered fade-in for objects that start being drawn where the camera already looked (covers cell streaming and size/far/portal), complementary-dither crossfade on visible LOD switches; CellRadius (hybrid, 4096 ids) and CellStreamUs measured and kept off (cost, M8 crash)
- [x] Expose the knobs in `u9remaster.ini` with defaults chosen from the measurements; verify the route again (no visible pops, frame budget held) — FadeInMs=300 default; user town walk 2026-11-10: no visible pops, interval p99 16.88 ms

## M8 — Visual polish and bugs
- [x] No visible object loading, first step (user, 2026-11-11): memory is not the limit (CellRadius 20: 1448 cells, 961 MB of 2 GB); `[World] LodDistanceScale` (objects, auto = draw distance factor) and `TerrainLodScale` (default stock) push LOD switches out; CellRadius preload cuts pop-in to rare and distant. Full detail to 20000 costs ~50 ms/frame on u9.exe's CPU vertex path: the rest moves to M9 (GPU world renderer).
- [x] Post-processing infrastructure + SSAO (post.cpp, 2026-11-13): depth buffer readable (Voodoo W decoded), camera view from the first terrain cell; SSAO at full or half resolution (`[Post] SsaoHalfRes`; full: ~4.5 ms at 5120x2880 MSAA 4, half: ~3 ms, user-verified "ótimo" at full), F4 AO-only view, F5 toggle + live INI reload, `[Debug] TracePost` GPU timing
- [x] Fog: height falloff and far-edge fade per fragment in ps_main (a post-pass fog over the depth buffer washed out translucent sprites such as the Torch light, and a sky horizon band was too strong: dropped)
- [x] Bloom and tonemapping (optional) — bloom implemented 2026-11-13 (`Bloom`, `BloomThreshold`; bright pass at 1/4, two blurred levels, screen-blended), user-verified; tonemapping implemented 2026-11-13 (`Tonemap`, `Exposure`, `ToneKnee`: bloom/rays/reflections added in linear light over the inverse tone curve, identity where nothing is added), user-verified 2026-11-13
- [x] Screen-space global illumination (user, 2026-11-13; interiors user-verified "ótimo", SSAO 6.5 ms in the tavern at 5120x2880 MSAA 4): one diffuse bounce at 1/4 resolution from the SSAO linear depth, samples escaping to open sky return the captured sky color (`GlobalIllumination`, `GiRadius`, `GiDistance`, `GiSky`; F4 cycles occlusion / bounce / depth-normal views) — implemented; AO/GI weighted by the fog and ended at the object distance (far-edge fade restored, user 2026-11-13); water masked out of SSAO/GI via a depth mark (shore wedges gone, user captures 2026-11-13). World-space GI is in M11
- [~] Underwater look (user, 2026-11-14): camera under water = below the water height at its position (0x4e1120); SSAO scaled by `UnderwaterSsao` (terrain facets showed), distance absorption (red first), world-anchored sun caustics projected along the sun direction, light shafts marched at 1/4 resolution in the god-rays pass (`UnderwaterLook`, `UnderwaterAbsorption`, `UnderwaterCaustics`, `UnderwaterRays`), darkness by depth below the surface; caustics from the game's lit water texture (`CausticTile`) — user: clarity right, caustics look odd (open)
- [ ] The red target cursor (a world object, drawn through the GPU mesh path) shows in water reflections and other effects (user, 2026-11-14): identify its draw (diagnostic toggling GPU mesh batches) and keep it out of the post inputs
- [ ] Quality presets for the post effects (user, 2026-11-13): e.g. SSAO off / half / full resolution and sample count, one INI setting
- [ ] Hotkeys collide with the HUD item slots (F1-F12 use slots 1-12): hide U9Remaster's hotkeys from the game's keyboard input, or move them off the F-keys
- [x] Volumetric fog (user, 2026-11-13): nicer distance fog with depth/height falloff and light scattering, hiding the 8000 edge and the Middle 4000 object fade — sun found (RE_NOTES "Sun and sky"); sky-colored distant fog (`SkyFog`, sky captured before the world) and sun scattering (`Scattering`) implemented 2026-11-13, user-verified ("no geral, ficou bom")
- [ ] Facing the sun the scene looks harsh black and white (user, 2026-11-13): backlit Avatar with full SSAO against the brightened sky/rays/bloom. Keep SSAO elsewhere; first compare normal / F4 / F5 screenshots facing the sun, then e.g. veiling glare (less AO, lifted shadows) only while the sun is near the view center
- [x] God rays (user, 2026-11-13): screen-space light shafts from the sun's screen position over the sky/depth mask; needs the sun direction from u9.exe (shared with the fog's light scattering) — implemented 2026-11-13 (`GodRays`, radial march over the sky mask at 1/4 resolution), user-verified; open question: whether the sky dome's painted sun sits at the light direction
- [x] Screen-space reflections on water — 2026-11-13 at half the scene size over the water depth mark (world-anchored animated ripples, captured sky on misses, Fresnel capped at 0.6, sun glint; `Reflections`, `ReflectionDistance`, `SunGlint`), ~0.4 ms; user-verified "no geral, agora ficou bom". Original study item: — identify water surfaces in the draw stream (texture/state signature), check what the depth buffer and reconstructed normals give us, and evaluate SSR quality/cost against the original look
- [ ] Depth-of-field blur on the journal/book backdrop (the renderer already identifies it: UI plane, no depth write, no alpha test)
- [x] Floor texture flickers just under the tavern main door: texture aliasing of a dark striped riser texture under `WorldFilter=nearest` (point filtering, no mip blend), not z-fighting; `WorldFilter=game` fixes it, and the new `WorldFilter=sharp` keeps crisp texels without the crawl (user-verified 2026-11-11). FrameProbe capture tool (`[Debug] FrameProbe`, tools/probe.py) added; a ROV tolerance depth test was tried and removed (RE_NOTES M8).
- [ ] Objects and actors out of sync (three null-actor crashes guarded: 0x4f3bb0 at DrawDistance 20000, 0x4f7280 on a dialog skip, 0x61de8a actor list walk (2026-11-12, 7 min session); enemies that never attack far from the load point: state stored in u9game9.sav, not reproduced from u9game1.sav on stock or the current build (2026-11-13); see RE_NOTES; unguarded: 0x4b5f99, actor object whose cell is not loaded, seen twice with `CellStreamUs` completing several cells per frame, which stays off until this is fixed): find the root cause (actor pool limit? streaming at long range?) and whether stock settings also hit it
- [x] Camera shakes vertically: the game's own random camera shake, requested by far creatures (awake because of DrawDistance) with a negative magnitude (10 − dist/300, unclamped) that `rand % n` turns into a strong shake; `[World] FarShakeFix` ignores non-positive magnitudes (camera_shake.cpp, user-verified 2026-11-10).

## M9 — GPU world renderer (priority)
Goal: DrawDistance 20000 with no visible loading and no LOD switches at 60+ fps. u9.exe transforms, lights and clips every vertex on one CPU core each frame; full-detail terrain/objects to 20000 cost ~50 ms/frame (RE_NOTES M8: LodDistanceScale 100, objects 49 ms, 12.8k terrain triangles through the per-triangle Glide path) while the GPU idles, and at that rate the one-cell-per-frame streaming falls behind. The engine stays the source of truth (which objects exist, where, LOD, textures); the renderer keeps their geometry on the GPU and does transform, lighting, fog and LOD in shaders.
- [x] RE the terrain draw path (hot spot 0x560680 inside DrawObjects, terrain levels 0x52bef0 / rebuild 0x52b770, height lookups 0x4e1210/0x4e1120) and the object/mesh data the GPU needs (mesh +0xa8 geometry, groups, vertex colors from the CPU lighting 0x4d7360) — terrain/water done (RE_NOTES M9): 0x560680 is the per-triangle water pass over every terrain cell, 20-48 ms/frame at full detail (41% of samples), the biggest single cost; land terrain is ordinary world-space meshes. geometry changes per frame: ~70-200 small movers (sprites, animated meshes) change positions, animated textures change group words, the rest is static
- [x] GPU water: the water pass's vertex math (height + amplitude × scrolling wave table, per-triangle alpha/frame, colors) in a vertex shader over the cell geometry kept on the GPU; translucent near triangles (< ~1270 units) stay on the engine path — `GpuWater` (F6), user walk 2026-11-11: water looks identical, pass 41-59 → 0.5-5 ms/frame, frame p50 70-94 → ~29 ms at full detail (diagnostics on); default stays off until the M9 acceptance walk
- [x] GPU-resident meshes: upload each geometry once (keyed by geometry pointer + LOD), draw with per-object transforms instead of per-frame CPU vertex work; keep MeshFastPath as the fallback and VerifyMeshPath-style comparison — `GpuMeshes` (F7) + `TextureArrays` (F8): same-size texture changes share one draw (draws per 5 s 2.2 M -> 0.2 M), timing only under TraceWorldGpu; user walk 2026-11-12: identical image, update p50 28 -> 13 ms, GPU scene 9.6 ms
- [x] GPU terrain: cell terrain in vertex buffers at full detail to the draw distance (no 0x52bef0 switches) — terrain cells are GPU-resident meshes (sorted groups, texture arrays); TerrainLodScale 100 keeps level 0 to the 8000 view
- [x] Water mode 0x16 on the GPU (per-face texture/frame, ambient color) and an exact index for the collision narrow phase duplicate search (0x56c474); user walk 2026-11-12: p50 16.95 ms (at the 60 Hz pace), p90 27.6, p99 74.8, no visible differences
- [x] Lighting and fog in shaders — not needed for performance (vertex lighting 0.6 ms/frame with LightingBudget); the nicer volumetric fog moves to M8 (visual polish)
- [x] Streaming that keeps up — moved to "Long draw distance (parked)": at the game's own maximum the stock one cell per frame keeps up; CellUnloadBudget spreads cut deactivations
- [x] Acceptance (rescoped 2026-11-13): play at the game's own maximum distance (Far 8000 / Middle 4000 from the options sliders, CellRadius 0, stock dungeon and portal range), stable, frame p99 ≤ 16.9 ms. The 20000 goal is parked: see docs/DRAW_DISTANCE.md and "Long draw distance" below. User walk 2026-11-13 (DrawDistance 8000, ObjectDistance 4000, LodDistanceScale/TerrainLodScale 100): p50 16.67, p99 16.81 ms, 0 frames > 50 ms, no LOD switches visible, "smooth"

## Long draw distance (parked, 2026-11-13)
Drawing wakes objects in u9.exe, so 20000 changed gameplay: far objects activate cells, cuts flush hundreds of cells, actors and objects fall out of sync (crashes, broken saves). Everything known and tried is in docs/DRAW_DISTANCE.md.
- [ ] Decouple view distance from simulation: draw far scenery from the renderer's own GPU data without the engine waking or activating anything there
- [ ] Root-cause the actor/object desync (M8 item) before any long-range streaming change

## M10 — Mouse and keyboard input
- [ ] Hook input path (DirectInput / window messages)
- [ ] Mouse look smoothness: the game reads one WM_MOUSEMOVE per frame in 640x480 units (≈4 physical px per step at 2560 wide), so slow turns step; measure, then feed sub-unit raw input (see `VirtualCursor`). Same feel as stock nGlide.
- [ ] Strafe while moving: allow forward/back and strafe keys at the same time (diagonal movement); find where the avatar movement code picks a single direction

## M11 — Advanced rendering
- [ ] Soft character shadows instead of the blob shadow (user, 2026-11-13): actor meshes (GPU-resident instances) drawn from the sun into a shadow map, applied in the post pass from reconstructed world positions (PCF), the blob batch suppressed by its signature
- [ ] World-space global illumination (user, 2026-11-13): light probes from the GPU-resident meshes and real textures, with sun visibility from the shadow maps; sees off-screen surfaces and does not shimmer, unlike the M8 screen-space bounce
- [ ] Real shadow maps and per-pixel lighting (may replace the CPU vertex lighting from M6)
- [ ] High framerate via frame interpolation (game logic stays at 60 Hz: object simulation 0x57def0 is tied to GetTickCount edges, see RE_NOTES M4); render thread if it needs the headroom

## M12 — Physics and interactivity (advanced)
- [ ] Exact sweep-and-prune index for the collision lists (dialog hitches left after M6): a sorted per-axis index kept in sync with u9.exe's headless endpoint lists so walks from the list head (0x56eab0 park/unpark of objects without ground, 0x566360, 0x565800 scans) jump to their place while creating the same contacts in the same order (the two giant objects, extents ~20000, need separate handling); verify contact lists against the stock walk like `VerifyMeshPath`. Estimated 30-50% of the remaining dialog hitch frames (RE_NOTES M6).
- [ ] Map object system and movement/collision code
- [ ] Evaluate: live world behind the open journal instead of the frozen capture (journal mode stops world rendering in 0x561f40)
- [ ] Targeted improvements (object pickup/drop, collision bugs, falling-through-world)
