# U9Remaster

A drop-in renderer and engine fix layer for Ultima IX: Ascension (Steam and GOG releases). It replaces
the game's Glide wrapper with a Direct3D 11 renderer (widescreen, MSAA + TAA, ambient occlusion,
global illumination, reflections, long draw distance) and patches engine bugs and stalls in memory.
No game file is modified on disk.

## Requirements

- Ultima IX: Ascension, Steam or GOG release (the patched 1.19 `u9.exe` they ship).
- Windows 10 or 11, a Direct3D 11 GPU (feature level 11.0).

## Install

1. Open the game folder (Steam: `Steam\steamapps\common\Ultima IX`).
2. Rename the game's `glide2x.dll` (nGlide) to `glide2x_nglide.dll`. Keep it: `[Glide] Renderer=passthrough`
   uses it, and it is your way back.
3. Copy `glide2x.dll`, `GFSDK_SSAO_D3D11.win32.dll`, `U9Launcher.exe` and `u9remaster.ini` from this
   package into the game folder.
4. Run `U9Launcher.exe`: pick the options and press Play. It also sets `Game Rasterizer=3` (Glide) in
   the game's `Options.ini`.
5. Always start the game through the launcher. Play starts `u9_laa.exe`, a copy of `u9.exe` that the
   launcher creates with the large-address-aware flag set (4 GB of address space instead of 2 GB; the
   original `u9.exe` is never modified). Started directly, `u9.exe` can run out of address space and
   crash when a movie starts. Steam: Library > Ultima IX > Properties > Launch Options:
   `"C:\Program Files (x86)\Steam\steamapps\common\Ultima IX\U9Launcher.exe" %command%` (adjust the
   path to your game folder). Steam then starts the launcher, which stays running until the game
   exits, so play time is still counted.

Uninstall: delete `glide2x.dll`, `GFSDK_SSAO_D3D11.win32.dll`, `U9Launcher.exe`, `u9_laa.exe` and `u9remaster.ini`, and rename
`glide2x_nglide.dll` back to `glide2x.dll`. Saved games are compatible both ways.

## Hotkeys

| Key | Action |
|---|---|
| Insert | Overlay: off -> frame statistics -> statistics + graphics preset |
| Home / End | Change the graphics preset (while the preset overlay is shown) |
| Keypad * | Post-processing on/off (compare with the plain image) |
| Keypad / | Cycle the debug views (occlusion, bounce light, normals, shadows) |
| Scroll Lock | Screenshot to `u9r_shots\` |
| Pause | Full memory snapshot for bug reports (`u9remaster_snap_*.dmp`, large) |
| Keypad - | Frame dump to the log (developer diagnostics) |

All keys are virtual-key codes in `u9remaster.ini` and can be changed or set to 0.

## Settings

`u9remaster.ini` is commented; the main keys:

- `[Post] Preset`: `Low`, `Medium`, `High` (the release look) or `Custom` (every key below as written).
- `[Graphics]`: `MSAA`, `Taa`, `InternalScale` (supersampling), `WorldFilter` / `UIFilter`
  (`sharp` keeps the original pixel-art texture look).
- `[World]`: `DrawDistance`, `ObjectDistance`, LOD scales and fade-in time.
- `[Post]`: ambient occlusion (`SsaoMode`), global illumination, reflections, bloom, fog, shadows.
- `[Input]`: `DiagonalMovement`, smooth mouse look, mouse scale.

## When something goes wrong

- `u9remaster.log` (game folder) records what was installed and every problem found.
- A crash writes `u9remaster_<date>_<time>.dmp` next to it; a lost graphics device (driver reset)
  shows a message, writes `u9remaster_device_lost_*.dmp` and closes the game. Send the log and the
  dump with a bug report.

## Third-party components

- NVIDIA HBAO+ (`GFSDK_SSAO_D3D11.win32.dll`): NVIDIA GameWorks license, `licenses\HBAO+_LICENSE.txt`.
- Intel XeGTAO (shader code compiled into `glide2x.dll`): MIT license, `licenses\XeGTAO_LICENSE.txt`.
- MinHook (linked into `glide2x.dll`): BSD 2-clause license, `licenses\MinHook_LICENSE.txt`.

Ultima IX: Ascension is a trademark of Electronic Arts. nGlide is by Zeus Software and is not part of
this package.
