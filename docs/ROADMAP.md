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
  - `WorldFilter` / `UIFilter` = game | nearest | bilinear | anisotropic, `Anisotropy`, `WorldLodBias`. UI = triangles on the flat 1/w = 0.01017 HUD plane (see RE_NOTES).
- [x] UI pass rendered separately without AA
  - UI layer at output resolution (premultiplied alpha), composited over the resolved scene; UI also writes depth into the scene so post-HUD world draws stay occluded like the original.
- [x] All options in `u9remaster.ini`
  - `[Graphics]` section; F10 frame dump (`[Debug] FrameDumpKey`) logs every batch of one frame.

## M3 — Widescreen
- [ ] Locate projection/FOV setup (start from `CameraZoom` xrefs) and patch for Hor+
- [ ] Classify UI draws; keep 4:3 UI centered or edge-anchored, no stretching
- [ ] Fix culling/frustum for wider view
- [ ] Movies and menus letterboxed correctly

## M4 — Stutter and high framerate
- [ ] Measure: frame-time capture + disk IO timing per frame
- [ ] Replace `timeGetTime` timing with high-resolution timer where it drives frame logic
- [ ] Find frame-rate-dependent logic (animation, physics, `SpeedFactor`) and decouple or fix timestep
- [ ] Streaming: async loading / preload, tune `MaxMeshesPerFrame`, `MeshCache*`
- [ ] Frame-time spikes when looking at a house with furnished interior (house in the starting area; present before M2): measure whether CPU (engine culling/mesh processing), streaming or draw count causes it

## M5 — Draw distance and lighting
- [ ] Raise clip planes / cull distances beyond INI limits; fix fog to hide the edge
- [ ] Post-processing from depth: SSAO, fog, bloom, tonemapping (each optional)
- [ ] Optional texture replacement by hash (dump + load)

## M6 — XInput controller
- [ ] Hook input path (DirectInput / window messages)
- [ ] Movement, camera (right stick = mouse look), actions, menus; configurable bindings
- [ ] Controller glyphs/prompts not required for v1

## M7 — World-space rendering (advanced)
- [ ] Capture geometry before the engine's software transform
- [ ] Real shadow maps and per-pixel lighting

## M8 — Physics and interactivity (advanced)
- [ ] Map object system and movement/collision code
- [ ] Targeted improvements (object pickup/drop, collision bugs, falling-through-world)
