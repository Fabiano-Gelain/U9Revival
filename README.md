# U9Remaster

Drop-in modernization for Ultima IX: Ascension: a custom Glide → Direct3D 11 renderer plus engine patches (widescreen, high framerate, stutter fixes, draw distance, controller support).

No game files are distributed or modified on disk. See `docs/ROADMAP.md`.

## Build

Requires Visual Studio 2022 (or Build Tools) with the C++ workload.

```
cmake --preset x86
cmake --build --preset x86-release
powershell -File tools\deploy.ps1          # install into the game folder
powershell -File tools\deploy.ps1 -Restore # restore original DLLs
```
