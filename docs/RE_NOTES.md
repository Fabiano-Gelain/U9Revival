# Reverse engineering notes

One line per confirmed fact. Format: `address | name | note`. Mark guesses with `?`.

## Install (Steam build, checked 2026-11-07)

| File | Identity |
|---|---|
| `u9.exe` | 4,603,776 bytes, sha256 prefix `339A5BA868354636`, PE timestamp 2000-01-31, image base 0x400000, no ASLR/DEP flags |
| `ddraw.dll` | GOG.com DirectX 1-7 wrapper 1.1.0.6423 (handles the D3D path) |
| `dshow.dll` | GOG.com DirectShow wrapper (movies) |
| `glide2x.dll` | nGlide (reports as 3dfx Glide 2.61.00.0658) |
| `3DfxSpl2.dll` | 3dfx splash screen |

## u9.exe

- Debug dir references PDB `\U9\Ankh1\u9.pdb` (NB10, sig 0x3895f6ee, age 2); PDB not shipped. Ghidra import: 123 functions before analysis, 13,572 after auto-analysis (+254 external). Entry point 0x714920.
- Static imports: dshow, DDRAW, DSOUND, WINMM, KERNEL32, USER32, GDI32, ADVAPI32, Quartz, comdlg32.
- Glide: `glide2x.dll` loaded at runtime; exports resolved by stdcall-decorated names (e.g. `_grSstWinOpen@28`).
- Renderers: Glide and Direct3D7 (via DirectDraw).
- Input: `DirectInputCreateA` resolved at runtime (no static dinput import).
- Timing: imports `timeGetTime`; no `QueryPerformanceCounter` string found → likely 1 ms timer resolution, stutter suspect.
- `timeGetTime` callers: 0x49cdc0, 0x49cef0, 0x49d010, 0x49d100, 0x553960, 0x5c3460, 0x5c39e0.
- Glide export names (`_grSstWinOpen@28`, …) referenced from 0x5a19d0 → likely the Glide loader/GetProcAddress table (?).

## Options.ini (current)

- `Game Rasterizer=2` (D3D), `GameScreenWidth/Height=1600x1200`, depth 32.
- `FarClippingPlaneDistance=5000`, `MiddleClippingPlaneDistance=3000`, `CullStartDist=1000`, `MaximumPortalRange=700` — draw distance knobs.
- `CameraZoom=600` — focal length, relevant to widescreen FOV.
- `MaxMeshesPerFrame=2`, `MaxInstancesPerFrame=5`, `MeshCacheMemorySize=6291456` — streaming throttles, stutter/pop-in suspects.

## Functions

| Address | Name | Note |
|---|---|---|
