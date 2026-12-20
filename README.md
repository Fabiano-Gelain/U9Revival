<p align="center"><img src="site/img/title.png" alt="U9 Revival" width="420"></p>

U9 Revival is a mod for Ultima IX: Ascension (the Steam and GOG releases). It replaces the Glide
wrapper the game ships with by a Direct3D 11 renderer, adds widescreen, and fixes a number of engine
bugs. It's in beta; the current version is 0.8.3.

[Download](https://github.com/Fabiano-Gelain/U9Revival/releases) ·
[Website and screenshots](https://fabiano-gelain.github.io/U9Revival/) ·
[Report a problem](https://github.com/Fabiano-Gelain/U9Revival/issues)

![The Avatar on a beach at sunset beside a ship at the pier](site/img/hero.jpg)

## How it works

On a current PC the game runs through nGlide at 4:3, stutters, and still has the bugs of the 1.19
release. U9 Revival is a replacement `glide2x.dll` plus a launcher. Engine patches are applied in
memory, so no game file is modified, and removing the mod's files gives you the original game back.
Saves work in both directions.

The textures, art and baked lighting are the original ones. The added effects can each be turned off.

Every patch checks the original bytes of the 1.19 `u9.exe` first and disables itself if they don't
match. Engine routines that were rewritten for speed were compared with the original code and give the
same results.

The draw distance goes up to 8000, which is the game's own maximum. I tried 20000: the engine then has
to simulate far more of the world than it was built for, and characters outside the loaded area crashed
the game. Which map cells exist and when they load is still up to the engine. The mod only keeps
recently seen cells loaded a bit longer and spreads unloading over several frames.

## Features

| | |
|---|---|
| ![A moongate glowing at dusk on a riverbank](site/img/moongate.jpg) | ![The Avatar swimming in a clear town pond](site/img/swim.jpg) |
| ![The spellbook open over the live castle hall](site/img/spellbook.jpg) | ![A riverside house at sunset](site/img/time-sunset.jpg) |

### Lighting

- Ambient occlusion: XeGTAO by default, with HBAO+ and a built-in GTAO as alternatives.
- Screen-space global illumination (one bounce), including light from the sky, spells and flames.
- Sun shadows for characters, sharper near the feet and softer further away. The original round blob is
  still used at night and under water.
- Height fog that hides the edge of the world, distance haze, light shafts and bloom.

### Water

- You can see the bottom through the water, with refraction, reflections and sun glints.
- Waves are simulated around the camera. Characters leave ripples and wakes, rain makes rings, and
  storms make the water rougher.
- Under water: light fades with depth, caustics, bubbles, and the sky seen through the surface.

### Image

- Native resolution, borderless fullscreen and widescreen. The view gets wider; the vertical field of
  view stays the same (Hor+).
- MSAA up to 8x, TAA with sharpening, or supersampling. On a slow GPU the 3D can also be rendered at a
  lower resolution while the HUD stays sharp.
- A "sharp" texture filter that keeps the original pixels crisp without shimmering in the distance.
  Smooth and original filtering are also available.
- Full detail at any distance (no LOD switches). Objects fade in instead of popping up.
- Books and the map open over the live world, blurred, instead of a frozen picture. The belt isn't
  blurred, so you can still drag spells onto it.
- Fire, spell and water textures animate at 15 fps as intended; the original ran them at 12.5.

### Performance and controls

- 60 fps at the maximum draw distance. In my test town 99% of frames took less than 16.8 ms.
- Cells seen in the last 20 seconds stay loaded, so camera cuts in dialogs no longer reload the area. In
  one church dialog this took the number of long frames from 17 to 1.
- Compiled shaders are cached on disk. After the first launch, getting into the world takes 3.7 s
  instead of 18.7 s.
- Smoother mouse look and more precise frame timing.
- You can walk forward and sidestep at the same time.
- The cursor, backpack and other panels work across the full screen width. Clicking the side bars closes
  books.
- 24 commands can be remapped in the launcher, plus an extra key for each belt slot. The game's own
  keymaps aren't changed.
- The room you're in no longer disappears when the camera is in a doorway.

## Game fixes

These are on by default.

The unofficial patch 1.19h by the Forgotten World team is included, unchanged. Its files are read in
place of the originals only if yours are the unmodified 1.19F ones, so a manually installed 1.19h or
other data mods are left alone. It fixes:

- The towns' positive music after shrine cleansings (Minoc/Cove, Valoria, Skara Brae).
- The rune and sigil floating out of reach at the shrine (needs a new game).
- Mariah and Jaana in Moonglow and Yew (needs a new game).
- The Moonglow Catacombs, which can now be revisited.
- Dermot's pub and cemetery schedule, and Vasagralem missing from the first Yew trial.

Fixed in the engine by U9 Revival:

- NPCs following their daily schedule ended up standing on counters and tables.
- The camera shook at random because of creatures far away.
- Candles left lit on a binding pentagram restarted the ritual every time the area loaded. That opened
  an invisible incantation prompt that took over the keyboard (Castle Britannia).
- Crashes with characters that have no world object, with items dropped against an object without
  collision, and when a movie plays after a long session. For the last one, the launcher runs a
  large-address-aware copy of `u9.exe`.
- Area music stopped and restarted from the beginning when you crossed between two areas with the same
  tune, or after a short fight.
- Characters turned black under water.
- Swamp mud became see-through near the camera.

## Launcher

![The launcher's Effects tab](site/img/launcher-effects.png)

The launcher has the display options, a switch for each effect, and the key bindings. The rest of the
settings are in `u9revival.ini`, which has comments. It also selects Glide in the game's options, and it
stays open while you play so Steam counts the time. If something goes wrong, it can pack the log and
crash dumps into a zip for a bug report.

## Install

You need the Steam or GOG release of Ultima IX (1.19), Windows 10 or 11 and a Direct3D 11 GPU. Leave
nGlide, which comes with both releases, installed.

1. Download `U9Revival-0.8.3-beta.zip` from the [releases page](https://github.com/Fabiano-Gelain/U9Revival/releases).
2. Extract the whole zip into the game folder, next to `u9.exe` (Steam:
   `Steam\steamapps\common\Ultima IX`; GOG: the folder you installed to). It doesn't overwrite any game
   file.
3. Start `U9Revival.exe`. The first time, it renames the game's `glide2x.dll` (nGlide) to
   `glide2x_nglide.dll` and puts its own in place. The footer should then say "Installation OK". Choose
   your options and press Play.
4. Always start the game through the launcher. If you run `u9.exe` directly, it can crash when a movie
   plays after a long session. To have Steam count play time, go to Library > Ultima IX > Properties >
   Launch Options and enter
   `"C:\Program Files (x86)\Steam\steamapps\common\Ultima IX\U9Revival.exe" %command%` (adjust the path
   to your game folder).

To update, extract the new zip over the old files and start `U9Revival.exe`. Your settings are kept.

To uninstall, delete `glide2x.dll`, `GFSDK_SSAO_D3D11.win32.dll`, `U9Revival.exe`,
`U9Revival_README.md`, `u9revival_boot.dll`, `u9_laa.exe`, `u9revival.ini` and the `licenses` and
`u9revival` folders, then rename `glide2x_nglide.dll` back to `glide2x.dll`. If you no longer have
`glide2x_nglide.dll`, verify the game files to get nGlide back (Steam: Properties > Installed Files >
Verify; GOG Galaxy: Manage installation > Verify / Repair).

Hotkeys, the main settings and troubleshooting are covered in [dist/README.md](dist/README.md), which
is also in the zip as `U9Revival_README.md`.

## Known limitations (beta 0.8.3)

- Limited to 60 fps. The game simulates at 60 Hz, so going higher needs frame interpolation, which I'm
  still working on.
- Menus, HUD and movies keep their 4:3 layout, centered. I haven't tested ultrawide screens.
- Only the Steam/GOG 1.19 `u9.exe` is supported.
- Only characters cast real sun shadows. Buildings and trees use the game's baked lighting.
- No controller support.
- I haven't done a 1-2 hour session to check for memory growth yet.

## To do

- More than 60 fps. Interpolating the camera and moving characters works, but isn't enabled yet.
- Interpolate the texture animations (fire, spells, water).
- Before/after screenshots for the effects and fixes.
- The long session test, lower memory use, and automated image tests.
- Sun shadows for the whole scene and per-pixel point lights. Both are in the code but turned off,
  because the results aren't good enough.

I don't plan to go past the engine's draw distance, or to change game content beyond the community patch.

## Building

You need Visual Studio 2022 (or the Build Tools) with the C++ workload. The target is 32-bit (Win32).

```
cmake --preset x86
cmake --build --preset x86-release
powershell -File tools\check.ps1            # build + shader check + static checks
powershell -File tools\deploy.ps1           # install into the game folder
powershell -File tools\deploy.ps1 -Restore  # restore the original DLL
powershell -File tools\package.ps1          # release folder and U9Revival-<version>.zip in build\package
```

| Folder | Contents |
|---|---|
| `src/glide2x` | Renderer and engine patches (`glide2x.dll`) |
| `src/launcher` | Launcher |
| `src/boot` | Boot DLL that redirects the community patch files |
| `src/core` | Logging, settings, hooking, version number (`version.h`) |
| `site` | Website (GitHub Pages) |
| `tools` | Build and analysis scripts |
| `docs` | Roadmap and reverse engineering notes |

## Credits

- Ultima IX: Ascension: Origin Systems, 1999.
- Patch 1.19h: the [Forgotten World](http://www.forgottenworld.de) team. Shipped with its original readme.
- XeGTAO: Intel (Filip Strugar), MIT license.
- HBAO+: NVIDIA GameWorks.
- Global illumination: based on "Screen Space Indirect Lighting with Visibility Bitmask" by O. Therrien,
  Y. Levesque and G. Gilet, with the cosine weighting from Blender's EEVEE.
- Soft shadows: percentage-closer soft shadows, R. Fernando (NVIDIA).
- Bloom: J. Jimenez, "Next Generation Post Processing in Call of Duty: Advanced Warfare".
- Waves: J. Tessendorf, "Simulating Ocean Water".
- MinHook: Tsuda Kageyu, BSD 2-clause license.
- Dear ImGui: Omar Cornut, MIT license.
- nGlide: Zeus Software. It comes with the Steam and GOG releases and isn't part of this project.

The license texts are in the `licenses` folder of the zip.

Ultima and Ultima IX: Ascension are trademarks of Electronic Arts. This is a fan project, not affiliated
with or endorsed by Electronic Arts, and it doesn't distribute any game files.
