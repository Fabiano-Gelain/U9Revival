# U9 Revival

A mod for Ultima IX: Ascension (Steam and GOG releases). It replaces the game's Glide wrapper with a
Direct3D 11 renderer and fixes engine bugs and stutter in memory. No game file is modified on disk.

## Requirements

- Ultima IX: Ascension, Steam or GOG release (the 1.19 `u9.exe` they ship).
- Windows 10 or 11 and a Direct3D 11 GPU (feature level 11.0).
- nGlide, which comes with both releases. U9 Revival keeps it as `glide2x_nglide.dll`.

## Install

1. Open the game folder (Steam: `Steam\steamapps\common\Ultima IX`; GOG: the folder you installed to).
2. Extract the whole zip into it, so that `U9Revival.exe` ends up next to `u9.exe`. This doesn't
   overwrite any game file.
3. Run `U9Revival.exe`. The first time, it renames the game's `glide2x.dll` (nGlide) to
   `glide2x_nglide.dll`, copies `u9revival\glide2x.dll` in its place and creates `u9revival.ini` from
   `u9revival\u9revival.default.ini`. The footer should then say "Installation OK". Choose your options
   and press Play. Play also sets `Game Rasterizer=3` (Glide) in the game's `Options.ini`.
4. Always start the game through the launcher. It runs `u9_laa.exe`, a copy of `u9.exe` that can use
   4 GB of address space instead of 2 GB (`u9.exe` itself isn't changed). If you start `u9.exe`
   directly, it can run out of address space and crash when a movie plays after a long session.

To start it from Steam, go to Library > Ultima IX > Properties > Launch Options and enter
`"C:\Program Files (x86)\Steam\steamapps\common\Ultima IX\U9Revival.exe" %command%` (adjust the path to
your game folder). The launcher stays running until the game exits, so play time is still counted.

### Update

Extract the new zip over the old files and run `U9Revival.exe`. It installs the new renderer and keeps
your `u9revival.ini`.

If you are coming from U9Remaster (the old name of this mod), your `u9remaster.ini` is renamed to
`u9revival.ini` on the first start. Delete the old `U9Launcher.exe` and change the Steam launch option to
`U9Revival.exe`.

### Uninstall

Delete `glide2x.dll`, `GFSDK_SSAO_D3D11.win32.dll`, `U9Revival.exe`, `U9Revival_README.md`,
`u9revival_boot.dll`, `u9_laa.exe`, `u9revival.ini` and the `licenses` and `u9revival` folders, then
rename `glide2x_nglide.dll` back to `glide2x.dll`. Your saves keep working in the original game.

If you no longer have `glide2x_nglide.dll`, verify the game files to get nGlide back (Steam: Properties >
Installed Files > Verify; GOG Galaxy: Manage installation > Verify / Repair).

## What it changes

Image:

- Native resolution, borderless fullscreen and widescreen. The view gets wider; the vertical field of
  view stays the same.
- MSAA up to 8x, TAA with sharpening, and supersampling (internal resolution up to 4x).
- Texture filtering: "sharp" keeps the original pixels crisp without shimmering in the distance. Smooth
  (anisotropic) and original filtering are also available.
- The HUD is drawn separately at full resolution, so the effects don't touch it.
- The game's maximum draw distance (8000 units) with full detail. Objects fade in instead of popping up.
- Fire, spell and water textures animate at 15 fps as intended, instead of 12.5.
- Books open over the live world, blurred, instead of a frozen picture.

Lighting:

- Ambient occlusion (XeGTAO, HBAO+ or a built-in GTAO).
- Screen-space global illumination, one bounce, including light from the sky, spells and flames.
- Sun shadows for characters instead of the round blob.
- Height fog that hides the edge of the world, distance haze, light shafts, bloom and tonemapping.

Water:

- The bottom is visible through the water, with refraction, reflections and sun glints.
- Characters leave ripples and wakes, rain makes rings, and storms make the water rougher.
- Under water: light fades with depth, caustics, light shafts and bubbles. Characters no longer turn
  black.

Performance and controls:

- 60 fps at the maximum draw distance. Geometry, water and textures stay on the GPU, and slow engine
  routines were replaced by faster ones that give the same results.
- More precise frame timing, smoother mouse look, and diagonal movement (forward and sidestep together).
- The cursor, backpack and other panels work across the full screen width.

Bugs:

- Crashes with characters that have no world object, and when a movie plays after a long session.
- Random camera shake caused by creatures far away.
- NPCs placed on counters and tables by their daily schedule.

### Community patch 1.19h

The unofficial patch by the Forgotten World team is included. It restores the towns' positive music after
shrine cleansings (Minoc/Cove, Valoria, Skara Brae), puts the rune and sigil within reach near the top of
the shrine, fixes Mariah and Jaana in Moonglow and Yew, lets you revisit the Moonglow Catacombs, and
fixes Dermot's pub/cemetery schedule and Vasagralem's appearance at the first Yew trial. The rune/sigil
and Mariah/Jaana fixes need a new game.

The game reads the patched files from `u9revival\patch-1.19h`, and only if your installed files are the
unmodified 1.19F ones, so a manually installed 1.19h or other data mods are left alone. The redirect is
done by `u9revival_boot.dll`, which `u9_laa.exe` loads at start. To turn the patch off, set
`[Game] CommunityPatch=0`.

## Launcher

- Display: resolution, vertical sync, draw distance, anti-aliasing, texture filtering and sharpness.
- Effects: lighting, water and the blur behind books, each on or off.
- Controls: keys for the main commands (movement, actions, combat, books, camera), an extra key for each
  belt slot (F1-F12 keep working) and U9 Revival's own hotkeys. Keys that clash are refused. Game keys are
  saved to `u9revival.kmp`, which the launcher selects in `Options.ini`. The game's `Default.kmp` isn't
  changed, and "Restore default keys" goes back to it.

The game fixes, object fade-in and the live world behind books are on by default and have no switch in
the launcher. They can be changed in `u9revival.ini`.

## Hotkeys

These are the defaults. You can change them on the Controls tab.

| Key | Action |
|---|---|
| Shift+Insert | Frame statistics overlay on / off |
| Shift+Scroll Lock | Screenshot to `u9r_shots\` |
| Shift+Pause | Full memory snapshot for bug reports (`u9revival_snap_*.dmp`, large) |

A few more are off by default and can be set in `u9revival.ini`: `[Post] ToggleKey` (effects on/off),
`[Post] SsaoDebugKey` (debug views) and `[Debug] FrameDumpKey` (frame dump to the log). Keys in the INI
are virtual-key codes; 0 turns a hotkey off.

## Settings

Every setting is in `u9revival.ini` (About tab > Advanced settings), with a comment. The main ones:

- `[Graphics]`: `MSAA`, `Taa`, `InternalScale` (supersampling), `WorldFilter` / `UIFilter`.
- `[World]`: `DrawDistance`, `ObjectDistance`, LOD scales and fade-in time.
- `[Post]`: ambient occlusion (`SsaoMode`), global illumination, reflections, bloom, fog, shadows.
- `[Input]`: `DiagonalMovement`, smooth mouse look, mouse scale.

## Known limitations

- Limited to 60 fps. The game simulates at 60 Hz, so going higher needs frame interpolation, which isn't
  finished.
- The draw distance stops at 8000, the game's maximum. At 20000, characters outside the loaded world
  crashed the game.
- Menus, HUD and movies keep their 4:3 layout, centered. Ultrawide screens are untested.
- Only the Steam/GOG 1.19 `u9.exe` is supported. On any other build the engine patches turn themselves
  off.
- Only characters cast real sun shadows. Shadows for the whole scene are in the code, but they didn't
  look right.
- No controller support.
- The launcher remaps only the main commands. The others (spell circles, journal pages, fine camera
  control) can be edited as text in `u9revival.kmp`.
- Memory use over sessions of 1-2 hours hasn't been tested.

## Reporting problems

Use the launcher's Problem report button, or send these files from the game folder:

- `u9revival.log`, which lists what was installed and any problem found.
- `u9revival_<date>_<time>.dmp`, written when the game crashes.
- `u9revival_device_lost_*.dmp`, written when the graphics device is lost (a driver reset, for example).
  The game shows a message and closes when that happens.

Issues: https://github.com/Fabiano-Gelain/U9Revival/issues

## Third-party components

- NVIDIA HBAO+ (`GFSDK_SSAO_D3D11.win32.dll`): NVIDIA GameWorks license, `licenses\HBAO+_LICENSE.txt`.
- Intel XeGTAO (shader code in `glide2x.dll`): MIT license, `licenses\XeGTAO_LICENSE.txt`.
- MinHook (in `glide2x.dll`): BSD 2-clause license, `licenses\MinHook_LICENSE.txt`.
- Dear ImGui (in `U9Revival.exe`): MIT license, `licenses\DearImGui_LICENSE.txt`.
- Ultima IX patch 1.19h (`u9revival\patch-1.19h`) by the Forgotten World team
  (http://www.forgottenworld.de), unchanged, with its original readme
  (`u9revival\patch-1.19h\U9Patch-1.19H-readme.TXT`). Thanks to them.

Ultima IX: Ascension is a trademark of Electronic Arts. nGlide is by Zeus Software and isn't part of this
package.
