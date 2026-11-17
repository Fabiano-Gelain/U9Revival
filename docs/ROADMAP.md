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

## M13 — Release defaults and cleanup
- [ ] Defaults and presets match the chosen look: `dist/u9remaster.ini` and config.h (MSAA 4 + Taa 1 + InternalScale 1, WorldFilter/UIFilter sharp, SsaoMode xegtao, GpuMeshes 1, GpuWater 1, DrawDistance 8000 / ObjectDistance 4000, LodDistanceScale / TerrainLodScale 100, ObjectCullSize 2, TextureMemoryMB 128, scene/terrain/point shadows off); decide `LightingBudget` (user INI has 0) and `IndoorLamps` side effects (light through floors, street lamps indoors) with a user check
- [ ] Remove refuted / long-range-only experiments from code and INI after a user decision on each: `WakeDistance`, `WakeBudget`, `CellKeepSeconds`/`CellKeepMax`, `ActivationBudgetMs`, `CellStreamUs`, `CellRadius`, `ContactShadows`, `Volumetric`, `SkySeamBlur`, the effects-review switches (`ShadowKeepCasters`, `SunFacingFar`, `ShadowFogAware`, `SunFacing*`, `ShadowAlphaTestOpaque`), and the shadow features above if they will not return; keep the trace/diagnostic tools
- [ ] Install/readme for the drop-in DLL (files, INI keys, hotkeys, third-party licenses: HBAO+, XeGTAO)
- [ ] Launcher for the game and U9Remaster options (graphics presets and keys of `u9remaster.ini`, the relevant Options.ini settings such as draw distance), then starts the game

## M14 — Widescreen UI
Today the UI lives in the centered 4:3 area: the rasterizer clips in game screen space (0x589f50, +0x44/+0x48 = 640x480) and the free cursor is clamped to 0..639 in UI units (0x4990cf / 0x49913b), with the edges only moved to the real screen edges for camera turning (RE_NOTES §6, §7).
- [ ] Cursor drawn and usable across the whole widescreen width (outside the 4:3 area), not only at its edges
- [ ] Bags (backpack/containers) and HUD panels draggable and interactive outside the 4:3 area: RE the UI coordinate space, the 640x480 clip and the hit tests so panels placed in the side areas draw, receive clicks and drag items like inside it

## M15 — Visual polish
- [ ] Depth-of-field blur on the journal/book backdrop (the renderer already identifies it: UI plane, no depth write, no alpha test)
- [ ] Underwater caustics from the water surface's own wave normals (current ones look odd)
- [ ] Bloom: dual-filter / 13-tap downsample chain (wider glow, no flicker on small highlights)
- [ ] Water interaction: expanding ripples where the Avatar and actors move through water (actor positions per frame are known; the GPU water vertex shader and the SSR ripples can take a list of sources)
- [ ] Bubbles under water around the Avatar while diving
- [ ] Re-check with the final look: harsh black-and-white image when facing the sun (backlit Avatar with AO against bloom/rays)
- [ ] Optional: DLAA through a 64-bit helper process (no 32-bit DLSS libraries); decision pending (user)

## M16 — High framerate
- [ ] Frame interpolation above 60 fps (game logic stays at 60 Hz: object simulation 0x57def0 is tied to GetTickCount edges); render thread if it needs the headroom

## M17 — Engine and gameplay (optional)
- [ ] Evaluate: live world behind the open journal instead of the frozen capture (journal mode stops world rendering in 0x561f40)
- [ ] Exact sweep-and-prune index for the collision lists (remaining dialog/area-transition hitches: 0x56eab0 park/unpark, 0x565800 / 0x566360 scans), verified against the stock walk
- [ ] Targeted gameplay fixes (object pickup/drop, collision bugs, falling through the world)
