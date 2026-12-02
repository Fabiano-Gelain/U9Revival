# U9 Revival

A drop-in renderer and engine fix layer for Ultima IX: Ascension (Steam and GOG releases). It replaces
the game's Glide wrapper with a Direct3D 11 renderer (widescreen, MSAA + TAA, ambient occlusion,
global illumination, reflections, long draw distance) and patches engine bugs and stalls in memory.
No game file is modified on disk.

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
- Community patch 1.19h by the Forgotten World team, included: the towns' positive music after shrine
  cleansings (Minoc/Cove, Valoria, Skara Brae), the rune and sigil appear near the top of the shrine
  instead of floating out of reach, Mariah and Jaana in Moonglow and Yew, the Moonglow Catacombs can be
  revisited, Dermot keeps his pub/cemetery schedule and Vasagralem appears at the first Yew trial. The
  game reads the patched files from `u9revival\patch-1.19h` only where the installed file is the
  unmodified 1.19F one (a hand-installed 1.19h or other data mods are left alone); nothing in the game
  folder is changed (`u9revival_boot.dll`, which the launcher's `u9_laa.exe` loads at start, does the
  redirect). The rune/sigil and Mariah/Jaana fixes need a new game. Off: launcher or
  `[Game] CommunityPatch=0`.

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
- Display (internal resolution, vertical sync, draw distance, anti-aliasing, texture filtering,
  sharpness) and Effects (lighting, water and the depth of field behind books, each on or off) tabs.
  The game fixes (community patch, NPC placement, interiors), object fade-in and the live world behind
  books are always on. Everything
  else is in the commented `u9revival.ini`.
- Controls tab: new keys for the main commands (movement, actions, combat, books, camera), an extra
  key for each belt slot (F1-F12 keep working) and U9 Revival's own hotkeys. Game keys are saved to
  `u9revival.kmp`, which the launcher selects in `Options.ini`; the game's own `Default.kmp` is not
  changed, and "Restore default keys" selects it again. Keys that would clash are refused.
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
- **No controller support.** The launcher remaps the main commands only; the rest (spell circles,
  journal pages, camera fine control) are in `u9revival.kmp` / `Default.kmp` as text.
- **Windows 10 or 11 with a Direct3D 11 GPU.** The renderer is 32-bit, like the game.
- Known issue: the blur behind the open journal varies with distance instead of being even.
- Not yet done: a 1-2 hour soak test for memory growth over long sessions.

## Requirements

- Ultima IX: Ascension, Steam or GOG release (the patched 1.19 `u9.exe` they ship).
- Windows 10 or 11, a Direct3D 11 GPU (feature level 11.0).

## Install

1. Open the game folder (Steam: `Steam\steamapps\common\Ultima IX`; GOG: the folder you installed to).
2. Extract the whole zip into it (the zip's top level goes next to `u9.exe`). Nothing in it replaces a
   game file: the renderer and the default settings wait inside the `u9revival` folder.
3. Run `U9Revival.exe`. On its first start it installs the renderer: the game's `glide2x.dll` (nGlide) is
   kept as `glide2x_nglide.dll` (`[Glide] Renderer=passthrough` uses it, and it is your way back) and
   `u9revival\glide2x.dll` takes its place; `u9revival.ini` is created from
   `u9revival\u9revival.default.ini`. The footer then says "Installation OK". Pick the options and press
   Play; it also sets `Game Rasterizer=3` (Glide) in the game's `Options.ini`.
4. Always start the game through the launcher. Play starts `u9_laa.exe`, a copy of `u9.exe` that the
   launcher creates with the large-address-aware flag set (4 GB of address space instead of 2 GB; the
   original `u9.exe` is never modified). Started directly, `u9.exe` can run out of address space and
   crash when a movie starts. Steam: Library > Ultima IX > Properties > Launch Options:
   `"C:\Program Files (x86)\Steam\steamapps\common\Ultima IX\U9Revival.exe" %command%` (adjust the
   path to your game folder). Steam then starts the launcher, which stays running until the game
   exits, so play time is still counted.

Update: extract the new zip over the old files and run `U9Revival.exe`; it installs the newer renderer
and keeps your `u9revival.ini`.

Uninstall: delete `glide2x.dll`, `GFSDK_SSAO_D3D11.win32.dll`, `U9Revival.exe`, `U9Revival_README.md`,
`u9revival_boot.dll`, `u9_laa.exe`, `u9revival.ini`, the `licenses` and `u9revival` folders, and rename
`glide2x_nglide.dll` back to `glide2x.dll`. Saved games are compatible both ways. If `glide2x_nglide.dll`
was lost, the game's file check brings nGlide back (Steam: Properties > Installed Files > Verify; GOG
Galaxy: Manage installation > Verify / Repair).

Upgrading from U9Remaster (the earlier name): your `u9remaster.ini` is renamed to `u9revival.ini` on the
first start. Delete the old `U9Launcher.exe` and point the Steam launch option at `U9Revival.exe`.

## Hotkeys

Defaults; change them on the launcher's Controls tab.

| Key | Action |
|---|---|
| Shift+Insert | Frame statistics overlay on / off |
| Shift+Scroll Lock | Screenshot to `u9r_shots\` |
| Shift+Pause | Full memory snapshot for bug reports (`u9revival_snap_*.dmp`, large) |

Off by default, set in `u9revival.ini`: `[Post] ToggleKey` (effects on/off), `[Post] SsaoDebugKey` (debug
views), `[Debug] FrameDumpKey` (frame dump to the log).

All keys are virtual-key codes in `u9revival.ini` and can be changed or set to 0.

## Settings

The launcher covers the usual choices. `u9revival.ini` (About tab > Advanced settings) holds every
setting with a comment; the main keys:

- `[Graphics]`: `MSAA`, `Taa`, `InternalScale` (supersampling), `WorldFilter` / `UIFilter`
  (`sharp` keeps the original pixel-art texture look).
- `[World]`: `DrawDistance`, `ObjectDistance`, LOD scales and fade-in time.
- `[Post]`: ambient occlusion (`SsaoMode`), global illumination, reflections, bloom, fog, shadows.
- `[Input]`: `DiagonalMovement`, smooth mouse look, mouse scale.

## When something goes wrong

- `u9revival.log` (game folder) records what was installed and every problem found.
- A crash writes `u9revival_<date>_<time>.dmp` next to it; a lost graphics device (driver reset)
  shows a message, writes `u9revival_device_lost_*.dmp` and closes the game. Send the log and the
  dump with a bug report.

## Third-party components

- NVIDIA HBAO+ (`GFSDK_SSAO_D3D11.win32.dll`): NVIDIA GameWorks license, `licenses\HBAO+_LICENSE.txt`.
- Intel XeGTAO (shader code compiled into `glide2x.dll`): MIT license, `licenses\XeGTAO_LICENSE.txt`.
- MinHook (linked into `glide2x.dll`): BSD 2-clause license, `licenses\MinHook_LICENSE.txt`.
- Dear ImGui (linked into `U9Revival.exe`): MIT license, `licenses\DearImGui_LICENSE.txt`.
- Ultima IX patch 1.19h (`u9revival\patch-1.19h`) by the Forgotten World team (http://www.forgottenworld.de),
  shipped unchanged with its original readme, `u9revival\patch-1.19h\U9Patch-1.19H-readme.TXT`. Thank you!

Ultima IX: Ascension is a trademark of Electronic Arts. nGlide is by Zeus Software and is not part of
this package.
