# U9 Revival

A drop-in modernization of **Ultima IX: Ascension** (Steam and GOG releases): it replaces the game's Glide
renderer with a Direct3D 11 renderer and fixes engine bugs and stalls in memory. No game file is
modified on disk, and no game file is distributed: remove the files and the original game is back.

## What it does

**Renderer and image**
- Native resolution, borderless fullscreen, Hor+ widescreen (the view widens, the vertical field of
  view stays the original).
- Anti-aliasing: MSAA up to 8x, temporal anti-aliasing with sharpening, and supersampling (internal
  resolution up to 4x).
- Texture filtering: "sharp" keeps the crisp pixels of the original art without shimmering in the
  distance; smooth (anisotropic) and the original look are also available.
- The HUD is drawn sharp at full resolution in its own layer, never touched by the effects.

**Lighting and atmosphere**
- Ambient occlusion (Intel XeGTAO, NVIDIA HBAO+ or the built-in GTAO).
- Screen-space global illumination: one bounce of light, sky light and light from spells and flames.
- Real sun shadows for characters, soft and contact-hardening, instead of the round blob.
- Height fog that hides the edge of the world, sunlit distance haze, light shafts, bloom and
  tonemapping.

**Water**
- New water surface: the bed seen through the water with depth absorption and refraction, Fresnel
  reflections (mirror reflection of the nearest water plus screen-space reflections), sun glints.
- A wave simulation around the camera: ripples and wakes where characters wade or swim, raindrops and
  rougher waves in storms.
- Under water: light absorbed with depth, caustics and light shafts from the rippled surface, bubbles,
  and characters no longer turned black by the engine.

**World**
- The longest draw distance the engine supports (the game's own maximum, 8000 units) with full detail
  (no LOD switches), and objects that fade in instead of popping up.
- Texture-frame animations (fire, spells, water) at their intended 15 fps instead of 12.5.
- The open journal shows the live world behind the book, blurred, instead of a frozen picture.
- The cursor, backpack and other panels work across the whole widescreen width.

**Smoothness and stability**
- A steady 60 fps at the maximum draw distance: geometry, water and textures are kept on the GPU, and
  slow engine routines are replaced by exact faster versions (each verified against the original).
- Precise frame timing, smooth mouse look and diagonal movement (forward plus sidestep together).
- Fixes for crashes from characters without a world object, for the movie crash after long sessions
  (the launcher starts a large-address-aware copy of `u9.exe`; the original is untouched) and for the
  random camera shake caused by far creatures.
- Saved games are compatible with the unmodified game in both directions.
- A log, crash minidumps and a lost-device message make problems reportable.

**Launcher** (`U9Revival.exe`)
- Graphics preset (Low / Medium / High), draw distance, anti-aliasing, internal resolution, textures,
  sharpness, vertical sync, and every effect on or off. Everything else is in the commented
  `u9revival.ini`.
- Starts the game the right way (Glide selected, large-address-aware copy) and stays running so Steam
  counts play time.

## Limitations

- **60 fps.** The game simulates at 60 Hz; displaying more frames needs frame interpolation, which is
  in progress and not in this version.
- **Draw distance stops at the game's maximum (8000).** Beyond it the engine streams and simulates a
  world it was not built for (crashes from characters outside the loaded world were seen at 20000).
- **Menus, HUD and movies keep their 4:3 layout** (centered; movies letterboxed). Ultrawide screens are
  untested.
- **Only the Steam/GOG 1.19 `u9.exe`.** Every engine patch checks the original bytes and switches
  itself off on any other build.
- **Requires nGlide** (shipped with the Steam and GOG releases): it is kept as `glide2x_nglide.dll`
  for the passthrough mode and as the way back.
- **Start through the launcher.** Started directly, `u9.exe` has 2 GB of address space and can crash
  when a movie plays after a long session.
- **Scene sun shadows are off.** Only characters cast real shadows; buildings and trees keep the
  game's baked lighting (shadow casting for the whole scene exists in the code but did not look
  right).
- **No controller support and no key remapping in the launcher yet;** keys are changed in the game's
  keymap file (`Default.kmp`).
- **Windows 10 or 11 with a Direct3D 11 GPU.** The renderer is 32-bit, like the game.
- Known issue: the blur behind the open journal varies with distance instead of being even.
- Not yet done: a 1-2 hour soak test for memory growth over long sessions.

## Install

Download the release package and follow its `README.md` (also in [dist/README.md](dist/README.md)): copy
the files into the game folder, rename the game's `glide2x.dll` to `glide2x_nglide.dll`, and start
the game with `U9Revival.exe` (Steam: set it as the launch option).

## Build

Requires Visual Studio 2022 (or Build Tools) with the C++ workload. The target is 32-bit (Win32).

```
cmake --preset x86
cmake --build --preset x86-release
powershell -File tools\check.ps1            # build + shader check + static checks
powershell -File tools\deploy.ps1           # install into the game folder
powershell -File tools\deploy.ps1 -Restore  # restore the original DLL
powershell -File tools\package.ps1          # release folder and zip in build\package
```

Layout: `src/glide2x` is the renderer and the engine patches (`glide2x.dll`), `src/launcher` the
launcher, `src/core` logging, settings and hooking, `tools` build and analysis scripts, `docs` the
roadmap and reverse-engineering notes.

## Credits

NVIDIA HBAO+, Intel XeGTAO, MinHook by Tsuda Kageyu and Dear ImGui by Omar Cornut (licenses in the
package's `licenses` folder). nGlide is by Zeus Software and is not part of this project.

Ultima and Ultima IX: Ascension are trademarks of Electronic Arts. U9 Revival is a fan project, not
affiliated with or endorsed by Electronic Arts.
