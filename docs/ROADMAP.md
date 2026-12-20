# Roadmap

What is in the current version, by area, with the remaining work at the end ("Not done yet"). Finished
items are on by default unless noted. The names in backticks are keys in `u9revival.ini`; measurements and
details are in `RE_NOTES.md`.

Older versions of this file are in `docs/archive/`: `ROADMAP_2026-11-17.md` (M0-M12, including the attempts
that failed) and `ROADMAP_2026-12-01.md` (M13-M22). The 20000 draw distance work, which I put aside, is in
`DRAW_DISTANCE.md` there.

## Installation and launcher

- [x] Drop-in `glide2x.dll` (Glide 2.x -> Direct3D 11); the game files are never modified on disk. Package with README, licenses and `u9revival.ini` (`tools/package.ps1`)
- [x] Launcher `U9Revival.exe`: Display tab (internal resolution, vertical sync, draw distance Original / Long (5000) / Extreme (8000), multisampling, temporal AA, texture filtering, sharpness) and Effects tab (ambient occlusion and its method, GI, character shadows, height fog, distance haze, light shafts, bloom, water effects, book depth of field); Controls and About tabs; installation check, GitHub link, Save / Play
- [x] Launcher: "Resolution" (3D world below native, scaled up, HUD sharp: `RenderScale`), supersampling, problem-report zip, clear shader cache, missing-file instructions with a fix where possible
- [x] Launcher look: the old leather texture, "U9 Revival" title in the Avatar font (flat gold, baked image: the font never ships), cream text, gold accent, lilac group headings, Segoe UI; icon = leather, gold frame and an Avatar-font "R" (`tools/make_icon.py`)
- [x] No graphics presets: every effect has its own key; an old INI's `Preset` is converted once into the individual keys (DLL and launcher) so the image does not change
- [x] Key remapping: 24 main game commands in `u9revival.kmp` (selected in `Options.ini`, the game's keymaps untouched), an extra key per belt slot, U9 Revival hotkeys with modifiers, conflict checks
- [x] Play: sets Glide in `Options.ini`, builds and starts `u9_laa.exe` (large-address-aware copy of u9.exe, importing `u9revival_boot.dll`), gives the game the focus and waits so Steam counts play time
- [x] Install by extracting the zip: renderer and default INI ship in `u9revival\`, the launcher installs the renderer (keeps nGlide as `glide2x_nglide.dll`) and creates the INI only when missing; version `U9R_VERSION` (0.8 beta) in About, log and zip name
- [x] Project renamed U9 Revival (one-time migration of the old `u9remaster.ini`)

## Renderer and presentation

- [x] All 48 Glide functions u9.exe imports; native resolution, borderless fullscreen; presents like stock nGlide (paced to the Glide refresh), `VSync`, `FpsLimit`
- [x] Voodoo W-buffer depth reproduced (decals and door frames tie like the original); textures in native 16-bit formats; texture cache `TextureMemoryMB` 128
- [x] Stock-nGlide mouse and window mapping; Alt+Tab, minimize and device-removed handling
- [x] Shader cache on disk (`u9revival\shader_cache`): startup to a running world 18.7 s -> 3.7 s after the first start
- [x] Frame statistics overlay (Shift+Insert); screenshots (Shift+Scroll Lock) taken off the game thread

## Image quality

- [x] MSAA 4 with per-sample alpha test, temporal AA with sharpening, supersampling `InternalScale`
- [x] Texture filtering per category (`WorldFilter` / `UIFilter`, sharp by default, anisotropic on the sharp path)
- [x] UI in its own non-antialiased layer at output resolution, still occluding like the original

## Widescreen

- [x] Hor+ widescreen; 4:3 UI centered with every cursor and picking conversion patched; cursor, bags and HUD panels usable across the whole width; books close from clicks in the side bars; movies letterboxed

## Lighting and atmosphere

- [x] Ambient occlusion XeGTAO under TAA with its own history (HBAO+ and GTAO as alternatives), geometric face normals for the AO
- [x] Screen-space GI (visibility bitmask, half resolution) with sky light and light from spells and flames
- [x] Character sun shadows, contact-hardening (`ShadowSunAngle`); blob shadow kept at night and under water
- [x] Height fog with far-edge fade, sky-tinted fog, sunlit distance haze, light shafts, bloom (13-tap dual filter), tonemapping
- [x] House lamps light interiors by day (`IndoorLamps`); swamp mud layer opaque at every distance (`SwampLayer`)
- [x] Texture-frame animations (fire, spells, water) at their nominal 15 fps (`AnimationRateFix`)

## Water

- [x] Deferred water: bed seen through the water with depth absorption and refraction, Fresnel, sky / mirror (planar) / screen-space reflections, GGX sun glint; every water mode drawn on the GPU (`GpuWater`)
- [x] Spectral wave simulation around the camera: ripples and wakes from wading or swimming characters, raindrops and rougher waves in storms
- [x] Under water: depth-driven light and color from a measured sky table, Snell window, caustics and light shafts from the real surface, bubbles; characters and statics no longer turned black

## Books and map

- [x] Live world behind open books and the world map (`JournalLive`), uniform depth of field behind them (`JournalBlur`, launcher option), HUD blurred except the belt (spell drag target), pages and map sharp; save pictures still captured

## Draw distance and world streaming

- [x] The engine's maximum view: `DrawDistance` 8000 / `ObjectDistance` 4000, no LOD switches, `ObjectCullSize` 2, `PortalRange`, `FogScale`
- [x] Objects and LODs fade in instead of popping (`FadeInMs` 300)
- [x] Cell unloads spread over frames (`CellUnloadBudget`) and recently seen cells kept 20 s (`CellKeepSeconds`): dialog camera cuts no longer reload the same cells (frames > 50 ms 17 -> 1 in a church dialog)
- [x] Interiors: the room the Avatar is in stays drawn while the camera sits in a doorway (`InteriorFollowsAvatar`)

## Performance (engine routines replaced, same results)

- [x] GPU-resident geometry (`GpuMeshes`) and texture arrays; `MeshFastPath` (bit-exact replacement of 0x5624e0), fast `__ftol`, texture lookup from the MRU end
- [x] `CollisionShortcut` (+ exact narrow-phase duplicate index), `LightingBudget`, `SoundPumpMs`, `ResourceSpinUs`, GPU LFB read for the journal capture; steady 60 fps at the game maximum (p99 16.8 ms)

## Timing and input

- [x] Precise timestep (`PreciseTimestep`), smooth mouse look (`SmoothMouseLook`), diagonal movement (`DiagonalMovement`)
- [x] Hotkeys only on keys the game does not use (Shift+Insert, Shift+Scroll Lock, Shift+Pause by default)

## Game fixes

- [x] Community patch 1.19h by the Forgotten World team: its 5 data files read in place of the 1.19F originals by `u9revival_boot.dll` (only when the installed file is the unmodified original), credited in the README
- [x] NPCs moved by their schedule land on the floor instead of counters and tables (`NpcPlacementFix`)
- [x] Crash guards for actors without world objects; random camera shake from far creatures (`FarShakeFix`); movie crash after long sessions (large-address-aware copy)
- [x] Saved games compatible with the unmodified game in both directions
- [x] Area music no longer stops at once and restarts from the beginning at the edge of its trigger regions: it lingers after the last region and resumes where it was (`AreaMusicHoldMs` 45 s, `AreaMusicResumeSeconds`); `TraceMusic` logs every music request with its cause

## Diagnostics and checks

- [x] Log, crash minidumps, memory snapshot key, memory and D3D resource accounting, guard hit counters, actor consistency check
- [x] `tools/check.ps1` (build, shader check, static checks, deploy) and `tools/logcheck.py`; hook integrity checks (a different u9.exe build disables the patch); verify modes for the exact replacements (`VerifyCollision`, `VerifyMeshPath`); `docs/RELEASE_CHECKLIST.md`
- [x] Trace tools: `TraceFrames` (per-frame CSV, stack samples, `TraceStartup`), `TraceActorHeight` / `CollisionDebugKey` / `CollisionDebugRise` (NPC placement and the engine's collision log), `TraceSpaces` (portal visibility), `TraceFileOpens` (boot DLL), frame dumps, sky sweep
- [x] Frame interpolation infrastructure (not active yet): frame recorder replayed at an interpolated camera with movers lerped per vertex, verified identical to the engine frame (`InterpProbe`, `InterpVerify`, `InterpShow`)

In the code but off by default (decided 2026-11-16, I preferred the look without them): scene sun shadows (cascades, tree canopy), terrain heightmap shadows, per-pixel point lights and their cube shadows, interior shadow mark.

## Not done yet

High framerate, part 2 (the recorder, camera and mover interpolation above are in place and verified)
- [ ] Post split: per-tick stages (shadow map, AO, GI, SSR/planar) vs per-displayed-frame stages (composite, fog, bloom, TAA), AO/GI reprojected to the interpolated camera; UI layer composited on every present
- [ ] Scheduler in swap: present slots in the pacing window, GPU-budget-adaptive count, `[Display] FrameInterpolation` / max fps keys, off on camera cuts, journal/pause, menus and movies; overlay counts displayed frames
- [ ] Smooth flipbook animations: motion-compensated interpolation between texture frames (optical flow per frame pair, computed once on the GPU and cached), covering the resident, non-resident mesh and translucent triangle paths
- [ ] Deferred water target comparison in InterpVerify; water waves and screen-space effects moving on their own

Stability and memory
- [ ] Long soak session (1-2 h of normal play, lightweight logging): no crash, no growth in memory or frame time (to run once at the end of the project)
- [ ] Reduce what the memory measurement points to: fixed-size pools allocated at start, staging released, LRU caps on the geometry pool and texture arrays
- [ ] Offline image tests (blocked: most drawing no longer goes through Glide calls, so a Glide-stream replay would not reproduce a frame; needs another design, e.g. RenderDoc captures of fixed places compared by image)

Mod page
- [x] GitHub Pages site styled like the launcher (`site/`, deployed by `.github/workflows/pages.yml`): about, visuals, gameplay, fixes, launcher, install, roadmap, credits; beta 0.8
- [ ] Site screenshots taken for the page (water, under water, GI, light shafts, widescreen UI) and a before/after comparison for every effect and fix (same place and time, stock nGlide vs U9 Revival) and the launcher (old vs new), at fixed saves
