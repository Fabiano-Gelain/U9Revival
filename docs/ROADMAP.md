# Roadmap

Each `M#` is one milestone = one Claude session. Finish it, update this file and `RE_NOTES.md`, then start a fresh session.

This file lists only what ships in the final version and what is still to come. Milestones M0-M12 as they were worked (with every measurement, refuted attempt and dropped feature) are archived in `docs/archive/ROADMAP_2026-11-17.md`; the parked 20000 draw-distance work is in `docs/archive/DRAW_DISTANCE.md`.

## In the final version (done)

Renderer and presentation
- [x] Glide 2.x -> Direct3D 11 renderer: all 48 functions u9.exe imports, native resolution, borderless fullscreen, presents like stock nGlide (sync interval 0 + tearing, paced to the Glide refresh), `VSync`, `FpsLimit`, frame-time overlay (Insert)
- [x] Voodoo W-buffer depth reproduced in the shader (decals and door frames tie like the original)
- [x] Texture uploads in native 16-bit DXGI formats; texture cache sized by `[Glide] TextureMemoryMB` (node pool replaced, up to 256 MB/TMU)
- [x] Stock-nGlide mouse/window mapping (IAT remap of the cursor APIs and PeekMessageA)

Image quality
- [x] MSAA (per-sample alpha test for cutouts), SSAA `InternalScale`, TAA (`Taa`, `TaaHistory`, `TaaSharpen`); chosen look: MSAA 4 + TAA, InternalScale 1
- [x] Texture filtering per category (`WorldFilter` / `UIFilter` = game | nearest | sharp | bilinear | anisotropic, `Anisotropy`, `WorldLodBias`); chosen look: `sharp` for both
- [x] UI in its own non-antialiased layer at output resolution (`SeparateUI`), still occluding post-HUD world draws like the original

Widescreen
- [x] Hor+ widescreen (`Widescreen`), 4:3 UI centered with all cursor/picking conversions patched, free-cursor edges at the real screen edges, journal backdrop at output resolution, movies letterboxed

Timing and input
- [x] Precise timestep (`PreciseTimestep`: QPC dt instead of the GetTickCount spin)
- [x] Smooth mouse look (`SmoothMouseLook`: sub-unit cursor motion)
- [x] Diagonal movement (`DiagonalMovement`: forward/back + strafe together, body turned ±45°, lost-release fix)

Draw distance and pop-in
- [x] Game-maximum view: `[World] DrawDistance` 8000 / `ObjectDistance` 4000, `LodDistanceScale` / `TerrainLodScale` 100 (no LOD switches), `ObjectCullSize` 2, `PortalRange`, `FogScale`, `LODsFromAvatar`, wake gate within the stock distances
- [x] Object fade-in and LOD crossfade (`FadeInMs` 300): no visible pops
- [x] In-memory texture ids raised to 4096 with the terrain refcount moved (no magenta patches, no lost dialog voices)

Performance (engine patches, all exact)
- [x] `MeshFastPath` (replaces 0x5624e0, bit-exact), fast `__ftol`, texture lookup from the MRU end, `LightingBudget`, `CollisionShortcut` (+ narrow-phase duplicate index), `SoundPumpMs`, `ResourceSpinUs`, `CellUnloadBudget`, GPU LFB pick for the journal capture
- [x] GPU world renderer: `GpuMeshes` (resident geometry), `TextureArrays`, `GpuWater` (all water modes); acceptance at the game maximum: p50 16.67, p99 16.81 ms, 0 frames > 50 ms

Post effects (`[Post]`, presets Low / Medium / High / Custom, keypad * toggles + live reload)
- [x] Per-fragment extended fog (height falloff, far-edge fade), sky-tinted fog (`SkyFog`), sun scattering (`Scattering`), god rays (`GodRays`)
- [x] Bloom (composite-shaded bright pass) and tonemapping (`Bloom`, `BloomThreshold`, `Tonemap`, `Exposure`, `ToneKnee`)
- [x] Ambient occlusion: XeGTAO under TAA (`SsaoMode=xegtao`, `XeGtao*`); GTAO, HBAO+ and classic kept as modes
- [x] Screen-space GI with sky light and emissive spells/flames (`GlobalIllumination`, `GiRadius`, `GiSky`, `GiWater`, `GiEmissive`); fx mask so translucent effects are not darkened (`FxMask`)
- [x] Water reflections: planar replay of the resident scene on the sea plane + SSR elsewhere, ripples, sun glint (`PlanarReflections`, `Reflections`, `SunGlint`)
- [x] Underwater look: absorption, visibility haze, caustics, light shafts (`UnderwaterLook`, `UnderwaterVisibility`, ...)
- [x] Soft actor shadows from the sun instead of the blob shadow (`ActorShadows`, `ShadowDistance`, `ShadowSoftness`); blob kept at night / under water
- [x] Swamp mud layer opaque at every distance (`SwampLayer`, no sawtooth edge)
- [x] House lamps light indoors by day (`IndoorLamps`)

Game bug fixes
- [x] Crash guards for actors without world objects (0x4f3bb0, 0x4f7280, 0x61de8a)
- [x] Random camera shake from far creatures (`FarShakeFix`)
- [x] Hotkeys only on keys unbound in both game keymaps (Insert/Home/End, Scroll Lock, keypad * / -, Pause)

Kept in the code but off in the chosen look (user 2026-11-16: the look without scene sun shadows reads "coherent, with depth"): scene sun shadows (cascades, tree canopy), terrain heightmap shadows, per-pixel point lights and their cube shadows, interior shadow mark, contact shadows, volumetric light, sky seam softening. See RE_NOTES §27 for what each taught.

## M13 — Stability, memory and regression protection
Study each area first (measure, record in RE_NOTES), then implement. Measurements use the user's current INI (the chosen look).

Stability
- [x] Minidump on crash (dbghelp `MiniDumpWriteDump` from crash_log, next to the log) so a rare crash is diagnosed from its first occurrence
- [x] Guard hit counters: every crash guard (0x4f3bb0, 0x4f7280, 0x61de8a) logs how often it fired and for which actor; establishes whether they fire at the default distance
- [x] Actor consistency checker (diagnostic, opt-in): every few seconds walk the 512 actor records ([0x98f31c]) and log actors without a world object or whose object's cell record (0x4cd220) is missing, before they crash (0x4b5f99 family)
- [x] Save compatibility: a save made with our build loads and plays 10 minutes on stock nGlide (saves carry simulation state)
- [x] Edge cases: Alt+Tab, minimize/restore, device removed/reset (`DXGI_ERROR_DEVICE_REMOVED`): define and test the behavior
- [ ] Long soak session (1-2 h of normal play, lightweight logging) with no crash and no growth in memory or frame time (user decision 2026-11-17: run once at the end of the project; it also covers the guard counters, ActorCheck and MemoryLog over a long session)

32-bit address space (u9.exe is not large-address-aware: 2 GB)
- [x] Memory log every 60 s: address space used, peak, largest free block (fragmentation), private bytes
- [x] (D3D side measured, RE_NOTES; MemoryMap keeps printing it) Cost table per resource at the chosen look (render targets, shadow maps, texture arrays, resident geometry pool, staging, driver allocations); record in RE_NOTES
- [ ] Reduce what the measurement points to: fixed-size pools allocated at start, staging released, LRU caps on the geometry pool and texture arrays, no CPU-side copies
- [x] Decision (user, only if the measurement shows pressure): large-address-aware through a patched copy of u9.exe started by the launcher (the original is never modified) Decided 2026-11-29 after the movie crash (GOG ddraw wrapper keeps 256 MB, largest free block 89 MB): U9Launcher creates and starts u9_laa.exe; user 2026-11-29: mirror movie 3x with skips, no crash (lowest free block 1789 MB)

Regression protection
- [x] `tools/check.ps1`: build + `shader_check` + static checks in one command, run before every user test
- [x] Hook integrity: every patch checks the original bytes at install; on a mismatch (another u9.exe build) it disables itself and logs instead of patching
- [ ] (blocked: most drawing no longer goes through Glide calls; GPU meshes and water read u9.exe memory through hooks, so a Glide-stream replay would not reproduce a frame. Needs a different design, e.g. RenderDoc captures of fixed places compared by image) Offline image tests: record the Glide call stream of representative frames (town, tavern, church, beach, swamp, under water, journal) and replay it through the DLL in a small test host, compared against reference images with a tolerance (no game needed)
- [x] Verify modes for the exact engine patches (like `VerifyMeshPath`): CollisionShortcut contact lists and the other replacements compared against the stock path, opt-in before each release
- [x] Manual release checklist (docs/RELEASE_CHECKLIST.md): fixed places and what to check in each (town, tavern, church, beach, swamp, under water, dialogue, journal, save/load)

## M14 — Release defaults and cleanup
- [x] Defaults and presets match the chosen look: `dist/u9remaster.ini` and config.h (MSAA 4 + Taa 1 + InternalScale 1, WorldFilter/UIFilter sharp, SsaoMode xegtao, GpuMeshes 1, GpuWater 1, DrawDistance 8000 / ObjectDistance 4000, LodDistanceScale / TerrainLodScale 100, ObjectCullSize 2, TextureMemoryMB 128, scene/terrain/point shadows off); decide `LightingBudget` (user INI has 0) and `IndoorLamps` side effects (light through floors, street lamps indoors) with a user check
- [x] Remove refuted / long-range-only experiments from code and INI after a user decision on each: `WakeDistance`, `WakeBudget`, `CellKeepSeconds`/`CellKeepMax`, `ActivationBudgetMs`, `CellStreamUs`, `CellRadius`, `ContactShadows`, `Volumetric`, `SkySeamBlur`, the effects-review switches (`ShadowKeepCasters`, `SunFacingFar`, `ShadowFogAware`, `SunFacing*`, `ShadowAlphaTestOpaque`), and the shadow features above if they will not return; keep the trace/diagnostic tools
- [x] Install/readme for the drop-in DLL (dist/README.md, tools/package.ps1 -> build/package/U9Remaster.zip; user to confirm the HBAO+ license allows redistributing the DLL) (files, INI keys, hotkeys, third-party licenses: HBAO+, XeGTAO)
- [x] Launcher for the game and U9Remaster options (U9Launcher.exe, src/launcher: preset, draw distance, MSAA, TAA, supersampling, texture filter, diagonal movement, smooth mouse look, overlay; Play sets Options.ini Game Rasterizer=3 and starts u9.exe) (graphics presets and keys of `u9remaster.ini`, the relevant Options.ini settings such as draw distance), then starts the game

## M15 — Widescreen UI
Today the UI lives in the centered 4:3 area: the rasterizer clips in game screen space (0x589f50, +0x44/+0x48 = 640x480) and the free cursor is clamped to 0..639 in UI units (0x4990cf / 0x49913b), with the edges only moved to the real screen edges for camera turning (RE_NOTES §6, §7).
- [x] Cursor drawn and usable across the whole widescreen width (outside the 4:3 area), not only at its edges (wide gump contains test 0x5c4d10, cursor sprite client test 0x4e8d25; ultrawide untested)
- [x] Bags (backpack/containers) and HUD panels draggable and interactive outside the 4:3 area (UI-triangle shifted screen clip 0x588290/0x589f50): RE the UI coordinate space, the 640x480 clip and the hit tests so panels placed in the side areas draw, receive clicks and drag items like inside it

## M16 — Visual polish
- [x] Depth-of-field blur on the journal/book backdrop (the renderer already identifies it: UI plane, no depth write, no alpha test) Done 2026-11-29 (JournalLive): live world behind books, HUD and backpack blurred, pages sharp; user: "deu certo o desfoque".
- [x] Bug (user 2026-11-19): "muito pop in na renderização do SSAO" (AO appearing abruptly). Isolate first: XeGtaoHistory 0.98 convergence after disocclusion vs SsaoDistance fade vs objects fading in at the draw distance (AO on them before their alpha fade) Resolved (user 2026-11-20).
- [x] Bug (user 2026-11-19): the soft draw-distance fade does not work under water (objects pop at the edge). Isolate first: underwater look (absorption/visibility) vs the object fade-in (object_fade.cpp) vs fog Resolved (user 2026-11-20).
- [x] Water surface from above (user 2026-11-19, "de cima parece a velha água"): deferred water (WaterLook 2, near and far): bed through the water with depth absorption, refraction, bed shadow and AO through the water, soft screen edge (ShoreSoft), reflection by Fresnel; GI blended multiplicatively (GiBlend). User: "tudo excelente"; the wet shore band was tried and removed
- [x] Underwater caustics from the water surface's own wave normals (current ones look odd) Done 2026-11-19: caustics from the surface ripples, faded out from 120 to 320 deep (no blobs on the deep bed); user: "agora ficou bom".
- [x] Water rework (user 2026-11-29: water and interaction effects not natural, "o mais natural possível, efeitos bem avançados"; replaces the s807 dark-spots bug: the dark streaks were the WaterRipples underside darkening, RE_NOTES). One surface (base waves + interaction sim) read by every effect above and below, energy-conserving terms, each phase tuned in a Python sim first, then A/B screenshots at fixed places with the same save:
  - [x] Phase 0: identify the white blobs around the swimming Avatar seen from above (remain with WaterRipples=0, s822): frame dump while swimming (engine sprites vs our water shading) Done 2026-11-29: no game sprites in the dumps (s827/s828); ours, most likely GI on the water surface (RE_NOTES)
  - [x] Phase 1: GPU wave-equation heightfield around the camera, actors inject by contact and velocity (rings, V wakes, interference, damping); replaces the analytic rings Done 2026-11-29 as a spectral sim (exact deep-water dispersion; iWave refuted, RE_NOTES), debug view 8
  - [x] Phase 2: surface from above: exact Fresnel, sky/SSR/planar reflection, refraction with Beer-Lambert absorption by water thickness, sun specular with roughness from normal variance, physically placed subtle foam only Done 2026-11-29 (no GI on the water surface, slope-shading hacks removed, GGX sun with sub-pixel roughness); user: "a superfície ficou perfeita"
  - [x] Phase 3: under water by depth: downwelling light per channel falling with depth (shallow bright, turquoise and clear nearby; deep dark blue), surface from below with Snell window and total reflection in the water's own color Done 2026-11-29: depth-driven medium, Snell window smoothing, wave-amplitude surface margin (dark lenses), underwater shafts removed; user: "ficou boa as cores"
  - [x] Phase 4: light shafts and caustics (old shafts removed 2026-11-29 on request) from the surface's real focusing pattern, shadowed by the terrain sun shadow, strongest in shallow water; off if unconvincing Done 2026-11-29: 48-wave caustic tile (bed caustics, UnderwaterShafts after Jensen & Golias), physical surface-tension constant; terrain shadow not possible (only actors cast sun shadows in the release look). Also: effects pause with the game (books), weather and time of day RE'd, under water light and color follow a measured sky table (SkySweepKey), direct-sun effects follow the weather, the water seen from above takes the sky's light too (user: "ficou excelente"); user: "ficou ótimo"
- [x] Interaction sim surface tension: water_sim.cpp kTension is 1000x too big (42800 vs 42.8 u^3/s^2, RE_NOTES); the shortest ripples around swimmers move ~7x too fast. Fix and re-check the approved ripples Done 2026-11-29 (kTension 42.8, commit 997cf27); user: ripples fine after the water review
- [x] Bloom: dual-filter / 13-tap downsample chain (wider glow, no flicker on small highlights) Done 2026-11-29: BloomMode 1 after Call of Duty: AW (Jimenez 2014): full-coverage Karis-weighted bright pass, 6-level 13-tap chain, tent upsamples, same total strength; user: "ficou bom"
- [x] Water interaction: expanding ripples where the Avatar and actors move through water (actor positions per frame are known; the GPU water vertex shader and the SSR ripples can take a list of sources) Done 2026-11-19 (WaterRipples): rings from actors crossing the surface (feet-only included), sun-lit ripple shading from above and below.
- [x] Bubbles under water around the Avatar while diving Done 2026-11-19 (UnderwaterBubbles).
- [x] Under water: the Avatar and statics no longer black (undo the engine's depth darkening 0x4da7b0) and light shafts redone (more samples, blur), or removed if unconvincing Done 2026-11-19: engine darkening undone for actors and OBJECT-marked statics; shafts rebuilt as sparse sun-aligned beams fading by 500 deep; UnderwaterVisibility 3500.
- [x] Bug (user 2026-11-17, d3d11_679/680.bmp): at the altar in the forest, in rain at night, a blurry overexposed teal glow on the ground and the altar stones (suspected GI / bounce light; 680 looks like a debug view of the same spot). Isolate first (GI, AO, bloom, rain/fog on/off) Gone with the bitmask GI (user 2026-11-19).
- [x] Bug (user 2026-11-17): planar reflections do not seem to show, although the pass runs (log: plane ~220 units below the camera, 450-520 batches drawn into 1280x720 per frame). Find where the composite/SSR uses planar_col/planar_depth and confirm with a screenshot of a spot where a reflection is expected Not reproduced 2026-11-19 (debug view 7, s737/s738): the planar pass reaches the water; the reflections are just faint.
- [x] Bug (user 2026-11-17): WorldFilter=sharp textures look quite blurred at a distance (cause found 2026-11-18, s706: Filter::Sharp never sets aniso, so Anisotropy=16 is ignored and grazing surfaces get isotropic trilinear mips; fix: anisotropic sampler for the sharp path too) Fixed 2026-11-18, s707 confirmed sharp far cobbles and slopes.
- [x] Bug (user 2026-11-17, again 2026-11-18 with XeGTAO + AO history: near all screen edges, also before the history): GI or SSAO flickers just below the HUD bars near the bottom edge of the screen (isolate GI vs AO first; suspect the screen edge / HUD plane depth in the AO and GI sampling) Fixed 2026-11-18: XeGTAO off-screen samples no longer occlude (edge blinks gone); the HUD, cursor and dialogs no longer reach the post depth (world depth snapshot) and the target star is filled out of every post pass (RE_NOTES).
- [x] GI quality (user 2026-11-18: "a implementação do GI não está legal"): the 1/4-resolution bounce with a 1400-unit gather shows wide halos (pale objects glowing, light spilling around them). Decide with the user: rebuild at higher resolution with depth-aware gathering, tune GlobalIllumination, or turn it off Done 2026-11-19: visibility-bitmask GI at half resolution with its own temporal history (GiMode=bitmask, after Blender EEVEE fast GI), sky light through open sectors; user: "muito bonito". Also: sun shadows fade with the caster-receiver gap (ShadowFadeStart/End, birds over the lake), post depth = live depth with the pre-UI copy only under the UI plane.
- [x] Contact-hardening sun shadows (PCSS; what the user expected from "contact shadows", 2026-11-17): sharp where the caster touches the receiver, wider penumbra with distance from it. Today cascade_cast is a fixed 12-tap PCF (ShadowSoftness texels, same blur everywhere). Add a blocker search (average occluder light depth in the search disk) and scale the filter radius by (receiver - blocker) x a sun-size factor, clamped; only actor shadows are rendered in the release look Done 2026-11-30 (ShadowSunAngle 0.53 = real sun, 0 = old filter): 16-Gather blocker search, penumbra from the caster gap; user: "está feito"
- [x] Clean XeGTAO without TAA (no stipple, no crawl; textures stay sharp). Step 1, INI only: Taa=0, XeGtaoQuality=3 (9 slices), XeGtaoDenoise=3 against today's default (High, 1 pass, TAA), same save and framing, camera still and moving; judge stipple, blur of fine occlusion (corners, gaps) and GPU cost. Step 2, only if step 1 is too blurred or too costly: AO-only temporal accumulation (own AO history reprojected with the TAA camera reprojection, depth-rejected; the image itself never goes through TAA). Already refuted: 4x4 Bayer tile + box resolve (RE_NOTES). Not worth it: G-buffer normals (depth normals are exact per low-poly face at SSAA 2), DenoiseBlurBeta tweaks (only blur strength) Result 2026-11-18: step 1 tried (s699-s700), then HBAO+ and our GTAO; the user kept XeGTAO + MSAA + TAA with sharpen. The real complaint was dotted lines on terrain creases in every AO mode (aliasing of the depth-derived normals, RE_NOTES), tracked below. Static AO crawl with TAA solved by XeGTAO's own temporal history (XeGtaoHistory 0.98; video std -45..55% at 0.95, user: excellent at 0.98).
- [x] AO dotted lines on terrain creases (all AO modes, SSAA does not help; RE_NOTES 2026-11-18): write per-pixel geometric face normals in the scene pass and feed them to the AO instead of depth-derived normals Resolved (user 2026-11-20).
- [x] TAA quality (user 2026-11-19): current-frame reconstruction filter (0.75 px), motion-adaptive history (TaaHistory 0.94), Halton 16. User: "melhorou bastante"
- [x] Re-check with the final look: harsh black-and-white image when facing the sun (backlit Avatar with AO against bloom/rays) Done (user 2026-11-29)
- [x] Bug (user 2026-11-30, s960/s961): flat untextured grey-beige quad over the ground and pond at the start area at dawn (06:57). Isolate first (post on/off, WaterLook, GPU water) Dropped (user 2026-11-30): not reproduced at the same place and time
- [x] Optional: DLAA through a 64-bit helper process (no 32-bit DLSS libraries); decision pending (user) Dropped (user 2026-11-30)

## M17 — High framerate
- [x] Frame interpolation above 60 fps, part 1 (user 2026-11-30: the rest goes to a later version, M20) (game logic stays at 60 Hz: object simulation 0x57def0 is tied to GetTickCount edges). User decision 2026-11-30 after the InterpProbe measurement (RE_NOTES section 5): hybrid re-render + interpolation. Extra frames re-render the recorded world draws with the camera and movers interpolated between ticks N-1 and N and reuse tick N's AO/GI/shadows (reprojected); they are presented inside the pacing wait of swap N with alpha = (now - R(N-1)) / period, so tick N's own frame keeps today's present time (no added latency) and the count adapts to the GPU budget (VRR shows whatever fits, 120 guaranteed, up to 180).
  - [x] Measure: replay GPU/CPU cost, movers, screen-space share (`[Debug] InterpProbe`)
  - [x] Unified frame recorder (resident batches, screen-space world draws, GPU water, in draw order) replayed into a second set of scene targets at tick N's camera; verified against the engine-drawn frame (pixel diff: identical, 2026-11-30; deferred water target comparison still to add)
  - [x] Camera interpolation (view rotation + position, projection) and reprojection of screen-space world vertices (sky, effects) from tick N's camera to the interpolated one
  - [x] Movers: previous upload kept one tick (deferred free) and a per-triangle previous-pool remap read by the vertex shader for a per-vertex lerp
  - [x] Low-rate animations: every texture-frame animation (spells, fire, water) ran at 12.5 fps instead of its nominal 15 (0x576830 drops the step remainder); fixed (`[Graphics] AnimationRateFix`, 2026-11-30). A linear crossfade between frames pulsed and was removed (RE_NOTES dead end); smooth flipbooks moved to M20

## M20 — High framerate, part 2 (later version)
- [ ] Remaining frame interpolation steps (M17 recorder, camera and mover interpolation are in place and verified):
  - [ ] Post split: per-tick stages (shadow map, AO, GI, SSR/planar) vs per-displayed-frame stages (composite, fog, bloom, TAA), AO/GI reprojected to the interpolated camera; UI layer composited on every present
  - [ ] Scheduler in swap: present slots in the pacing window, GPU-budget-adaptive count, `[Display] FrameInterpolation` / max fps keys, off on camera cuts, journal/pause, menus and movies; overlay counts displayed frames
  - [ ] Smooth flipbook animations: motion-compensated interpolation between texture frames (optical flow per frame pair, computed once on the GPU and cached), covering the resident, non-resident mesh and translucent triangle paths (spells are translucent)
  - [ ] Deferred water target comparison in InterpVerify; water waves and screen-space effects moving on their own (the p90 residual of the mover check)

## M19 — U9 Revival: rename and launcher (user 2026-11-29)
- [x] Rename the project to "U9 Revival": user-visible names (launcher title, README, package zip, log/message texts), file names (`u9remaster.ini` -> new name with a one-time migration of the old INI, log, dumps, `u9r_*` captures), code namespace/identifiers and docs; the drop-in `glide2x.dll` name stays (the game loads it by that name)
- [x] Key remapping in the launcher (user 2026-11-30: "controles 100% customizados"): the game reads text keymaps (`key = command`, Options.ini `Current_Keymap=default.kmp`); the launcher writes its own `u9revival.kmp` from Default.kmp and points Current_Keymap at it (game files untouched). First RE the key-name table and modifier syntax the u9.exe parser accepts (keymap dispatch 0x4d3430 / registration 0x4d2a10), and which commands are hard-coded (mouse buttons) RE done 2026-11-30 (RE_NOTES §6): Controls tab with 24 main commands, u9revival.kmp written and selected; also belt slot keys ([Input] BeltKeyN, DLL turns them into F1-F12) and U9 Revival hotkeys with modifiers (user 2026-11-30); user: remap OK in game
- [x] Journal depth of field uniform (user 2026-11-30, d3d11_971.bmp): the blur should cover the whole world evenly; now it varies with depth (JournalBlur radius by distance, less near the Avatar), which reads as per-object blur; in that shot HUD bars and backpack also look sharp (test 4 had them blurred): verify with a frame dump before changing Fixed 2026-11-30: 971 was a readable book (same journal class) and its HUD was blurred; the near ground was sharp from the depth ramp; now one radius over everything but the book (RE_NOTES §20); user: "ficou ótimo". World map (modal vtable 0x7539b0, no capture) gets the same blur, HUD blurred and map sharp by sprite node (user: "Perfeito!")
- [x] Journal input check (user 2026-11-30): Ctrl+S / Ctrl+L, J and the HUD belt open the journal; right-click outside it and left-click off the pages close it, also in the widescreen side bars (suspect: journal rect 0,0,639,479 misses the wide contains test, RE_NOTES §20); measured with `[Debug] TraceJournal` Done 2026-11-30: side-bar clicks did not reach books (rect 0,0,639,479 outside the wide contains test); fixed, user: "funcionou"
- [x] Polished launcher (2026-11-30: 1999 box-art restyle: pixel-art background, chrome title shipped as an image (the Avatar font is not redistributed), U9:R icon; user: "Launcher lindo!") — (user 2026-11-30: simplified, in tabs: preset, draw distance, AA, internal resolution, textures, sharpness, VSync, on/off effects only; the rest stays at release values in the INI; GitHub link): a well-designed window (artwork/branding, clear sections) with all user options (preset, draw distance, AA, filters, AO/GI, water, movement, overlay), short explanations per option, presets that fill the fields, Play / Save / reset to defaults; keeps the current duties (Options.ini Game Rasterizer=3, u9_laa.exe, waiting for the game so Steam counts play time)

## M21 — Mod page (GitHub Pages, later)
- [ ] Mod page (user 2026-11-30): a GitHub Pages site for U9 Revival in the launcher's look (purple pixel-art sky and columns, chrome title, gold and leather) with a before/after comparison for every implemented effect and fix (same place and time, stock nGlide vs U9 Revival: AA/TAA, texture filtering, draw distance and fade-in, AO, GI, water above and below, reflections, shadows, bloom, fog, book and map blur, widescreen UI, high framerate) and the launcher (old vs new, Controls tab); screenshots taken with the Shift+Scroll Lock capture at fixed saves

## M18 — Engine and gameplay (optional)
- [x] Evaluate: live world behind the open journal instead of the frozen capture (journal mode stops world rendering in 0x561f40) Done 2026-11-29 together with the book depth of field (M16).
- [x] Exact sweep-and-prune index for the collision lists (remaining dialog/area-transition hitches: 0x56eab0 park/unpark, 0x565800 / 0x566360 scans), verified against the stock walk — closed 2026-12-01 without implementing: measured (RE_NOTES §17 "Collision index cost check") collision walks < 0.4 s in 5 min with dialogs and area transitions, never among a spike's top costs at draw distance 8000
- [ ] Remaining frame spikes (user 2026-12-01: attack the biggest now): (a) lighting + 8-13 chunk loads every 6-10 s, 45-59 ms (LightingBudget deferred 0 there); (b) synchronous disk reads while entering a place, 40-100 ms; (c) screenshot BMP save 80-280 ms (fixed: capture on its own thread). Camera turns measured 2026-12-01: no frame > 27 ms, so keeping cells around the Avatar was not needed (user idea, RE_NOTES §17). (a) cause = dialog camera cuts unloading/reloading the same cells; fixed by bounded CellKeepSeconds=20 (release default; > 33 ms frames 29 -> 8, > 50 ms 17 -> 1; user: no magenta or visible problems)
- [x] Slow startup (user 2026-12-01): 85% of the time before the first frame was our runtime HLSL compile; disk shader cache (u9revival\shader_cache): world running 18.7 s -> 3.7 s after the first start
- [x] Church entry: Avatar, pillars and pews not drawn for ~1.5-2 s while the camera passes the door (user 2026-12-01; interior space/portal visibility, RE_NOTES §15) — fixed 2026-12-01: [World] InteriorFollowsAvatar draws the Avatar's room while the camera is near him; user: "deu certo"
- [x] Targeted gameplay fixes (user 2026-12-01: object pickup/drop and falling through the world dropped, no reproducible case) — 2026-12-01: NPCs placed on counters/tables by their schedule fixed (`[Game] NpcPlacementFix`, RE_NOTES §17; user: "deu certo"); launcher now gives the game focus
- [x] Community patch 1.19h (Forgotten World, user 2026-11-30: include and credit): ship its 5 data files (static/activity.flx, highway.dat, triggers.flx, runtime/nonfixed.9, nonfixed.22) with our package and redirect the game's file opens to them only when the installed file's md5 matches the 1.19F original (RE_NOTES section 5), so a manual 1.19h or other data mods are left alone; nothing on disk is changed. `[Game] CommunityPatch=1` (default on, launcher option in M19); credit the Forgotten World team in the README and package with the original readme; note that the rune/sigil and Mariah/Jaana fixes need a new game — done 2026-12-01: u9revival_boot.dll imported by the launcher's u9_laa.exe (the static files are read before glide2x.dll loads), 4 of 5 files confirmed redirected at startup (nonfixed.22 when map 22 loads), launcher toggle, README credit
