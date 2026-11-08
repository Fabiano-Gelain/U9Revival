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

## Glide usage (proxy trace, 2026-11-07)

- Proxy `glide2x.dll` → `glide2x_nglide.dll` works; all 151 nGlide exports forwarded; u9.exe resolves 48 names, `3DfxSpl2.dll` also uses `grClipWindow`, `grTexCombine`, `grCullMode`, `grDepthBiasLevel`, `grSstOrigin`, `grDitherMode`, `grTexDetailControl`.
- In-game frame rate pinned at 62.5 fps (16.0 ms avg, worst ~21-29 ms) → engine frame cap of 16 ms on the 1 ms `timeGetTime` clock (?), not vsync (would be 60).
- Steady gameplay per frame: grDrawTriangle ~1750, grDrawPolygonVertexList ~660, grFogMode ~660 (set per polygon), grTexSource ~420, grTexFilterMode ~93, grTexCombineFunction ~64, grTexClampMode ~46, alpha blend/test ~32, grBufferClear 1, grTexDownloadMipMap ~0.4.
- Not seen per frame in gameplay: grLfbLock/grLfbReadRegion (LFB only outside gameplay ?), grDrawLine/Point. grAADrawLine ~225/frame during the first seconds (menu/loading screen).
- First window after start had a 1034 ms frame (load).
- `grSstWinOpen(hwnd=0, GR_RESOLUTION_640x480, refresh 0, GR_COLORFORMAT_ARGB, GR_ORIGIN_UPPER_LEFT, 2 color, 1 aux)`: Glide path renders at 640x480 regardless of `GameScreenWidth/Height`; hwnd 0 → active window.
- `GrVertex` stride is 60 bytes (SDK with GLIDE_NUM_TMU = 2), detected at runtime by the D3D11 renderer.
- User observation vs D3D path: Glide mode has better frame rate, almost no stutter, HUD drawn unfiltered (point sampled).

## Stock nGlide behavior (glide2x_nglide.dll, image base 0x10000000)

- Patches u9.exe IAT for PeekMessageA, ClientToScreen, ScreenToClient, GetWindowRect, GetClientRect, SetCursorPos, GetCursorPos (name table at file offset 0x146d80; wrappers 0x10003080, 0x10003030, 0x10002fe0, 0x10002d70, 0x10002b00, 0x100028d0, 0x10002630).
- Effect: game window acts as a game-res screen at (0,0): ClientToScreen/ScreenToClient identity, Get*Rect = game size, cursor scaled by picture scale/offset, PeekMessageA rescales mouse lParams, WM_MOVE lParam=0, WM_SIZE lParam=game size. Also a WH_KEYBOARD hook (Alt+Enter) and timeBeginPeriod.
- grBufferSwap blocks ~12.7 ms (paces swaps to the requested refresh, GR_REFRESH_60Hz → 16 ms periods). u9.exe's mouse look relies on it: with a non-blocking swap the game's own frame wait falls between reading WM_MOUSEMOVE and SetCursorPos (14 ms vs 0.24 ms, TraceInput 2026-11-08) and the camera jitters.
- u9.exe reads the mouse only through WM_MOUSEMOVE (PeekMessageA) in gameplay, never GetCursorPos; one message + one SetCursorPos per frame.
- Presentation (PresentMon 2.6, 2026-11-08): D3D9, SyncInterval 0, tearing allowed, Hardware Composed Independent Flip; presents every 16.0 ms (own timeGetTime limiter), ~4 ms present-to-display. Display mode untouched (stays at desktop 2560x1440 180 Hz).
- D3D9 setup (apitrace 14.0, 2026-11-08): exclusive fullscreen (Windowed=FALSE) at desktop mode 2560x1440@180, PresentationInterval ONE, D24S8. Bilinear → MINFILTER ANISOTROPIC + MAXANISOTROPY 8; mipmapped → MIPFILTER LINEAR. grTexLodBiasValue and the lodBlend flag are ignored (D3D9 path only traces the call).
- grTexSource (D3D9, 0x10019121): textures get a full mip chain down to 1x1 and MIPMAPLODBIAS = smallLod − 8 (config flag at 0x10165038 forces 0). Not a clamp: it sharpens every texture by (8 − smallLod) levels, so nGlide looks sharper / shimmers more than real Voodoo LOD selection.
- With a partial remap (only Get/SetCursorPos, or real ClientToScreen), u9.exe's mouse look spins or judders.

## Test machine display

- ASUS XG27ACS, 2560x1440, VRR range 48-180 Hz (EDID). With VRR, a frame later than 20.8 ms makes the panel repeat the old image (DXGI refresh-count step 2, ~21 ms interval).
- D3D11 path with SyncInterval 1 had a variable flip delay (6.5-20 ms present-to-scanout) → 11-15% of frames >3 ms off; SyncInterval 0 + ALLOW_TEARING → 5.6% (nGlide: 2%).

## Options.ini (current)

- `Game Rasterizer=3` (Glide) confirmed working with stock nGlide (3dfx splash shown); original with `=2` backed up to `<game>\u9r_backup\Options.ini.orig`.
- Originally `Game Rasterizer=2` (D3D), `GameScreenWidth/Height=1600x1200`, depth 32.
- `FarClippingPlaneDistance=5000`, `MiddleClippingPlaneDistance=3000`, `CullStartDist=1000`, `MaximumPortalRange=700` — draw distance knobs.
- `CameraZoom=600` — focal length, relevant to widescreen FOV.
- `MaxMeshesPerFrame=2`, `MaxInstancesPerFrame=5`, `MeshCacheMemorySize=6291456` — streaming throttles, stutter/pop-in suspects.

## Game texture state (TraceGlide, 2026-11-08)

- grTexLodBiasValue always 0.0; grTexMipMapMode always GR_MIPMAP_NEAREST_DITHER (2) with lodBlend 0; filters point or bilinear (min = mag); grTexCombineFunction DECAL/OTHER on TMU0, DECAL on TMU1.
- Formats seen: RGB_565 (0xa) and ARGB_1555 (0xb); mip ranges like GR_LOD_256..GR_LOD_16 (0..4/0..5) and single-level textures.

## Frame structure (F10 frame dumps, 2026-11-08: gameplay, backpack, book, dialogue, quit box)

- Every draw uses depth mode W-buffer (2) with the test enabled and blend SRC_ALPHA / ONE_MINUS_SRC_ALPHA (alpha ONE/ZERO); the frame starts with grBufferClear (color 0x464646/0x474747, depth 0xffff).
- Order: sky (1/w 4.8e-4..6.4e-4, no depth write) → world (1/w 1.5e-5..1.4e-4) → HUD/2D panels → translucent world (depth test, no write) and the Avatar's blob shadow (iterated color, untextured).
- HUD, panels, text boxes and cursor are drawn on a flat plane at 1/w = 0.01017 (w ~ 98) with depth write on, point filtered, clamped, mipmapped; 3D never gets nearer than 1/w ~ 6.4e-4. The HUD's depth writes hide the post-HUD translucent world draws behind it.
- The journal book is 3D geometry (1/w 6.6e-5..8.1e-5), not on the HUD plane.
- Texture cutouts (foliage, grates, in-world cursor marker) use alpha test GREATER 0 (`at=4/0`), mostly point sampled without mips.

## Camera / widescreen (M3, 2026-11-08)

- Camera object = `[[0x850228]+0xbc]`: +0x08/+0x0c focal x/y, +0xa4/+0xa8 half width/height, +0x15c hFOV deg (20..160, reset 60), +0x160 vFOV deg, +0x174/+0x178 focal/half (frustum slopes), +0x108 UI-scale flag with +0x10c = w/640, +0x110 = h/480 (set when viewport != 640x480).
- Camera init (0x49d890) reads `GameScreenWidth/Height` (globals 0x990b30/0x990b7c, min 640x480, only reader) → `GlideRasterizer::Init(w,h,..)` (0x59f540) → `SetResolution` (vtable 0x74fd10 +0x1c = 0x59f620, maps w,h to a Glide enum incl. 856x480 = 10, unknown → 640x480 fallback at 0x59f7d3) → then `Camera::SetViewport`.
- Focal = half_w / tan(hFOV/2) → Vert- on wider viewports; Hor+ = scale focal by (4/3·half_h)/half_w. Zoom keys and cutscenes go through SetFov/SetFov2; none fired in gameplay.
- Options.ini `CameraZoom` (config object 0x98f630, value +0x48) is loaded by 0x4ff450 but never read elsewhere — dead option.
- `Camera::Load` (0x5630b0, savegame) also recomputes focal from half_w and hFOV (stock Vert-), bypassing the setters.
- UI/free cursor live in 640x480 design units (cursor at 0x83d3b8/0x83d3bc). UI→screen x = ui·[cam+0x10c] (`fmul` sites 0x42460e journal click → pick ray 0x423d90, 0x434e45 world pick ray, 0x49743c, 0x498fa1, 0x499237, 0x49939a, 0x499536, 0x4996ed cursor warps); screen→UI = x/[cam+0x10c] + 0.25 at 0x5c3bac (mouse messages). UI sprites scaled by 0x508ed0 (copies the factors).
- Free cursor (mouse_event_process): left edge `x == 0` at 0x499085 → clamp `mov ebx,1` 0x4990cf; right edge `cmp eax,0x27e` 0x4990f0 → clamp `mov eax,0x27d` 0x49913b; edge hits turn the camera. Mouse-look mode recenters at (320,240).
- Journal/book: frame render 0x561f40 captures the screen (rasterizer vtable +0xcc), squashes it to 640x480 when the UI-scale flag is set (0x563860) and adds it as a UI sprite (0x508d50) → drawn as 256px tiles on the UI plane with depth write off and alpha test off; then the 3D book; then UI overlays with depth write. Tiles cover 0..639/0..479 only (1 px edge uncovered, edge texel bluish, also at 640x480). The capture is the LFB read (grLfbLock/ReadRegion) made while building that frame.
- Movies: 0x584a70 plays `.\movies\*.dat` via DirectShow; IVideoWindow owned by the game window at (0, 240−h/2, 640, h) after rasterizer vtable +0xd0; GOG `ddraw.dll`/`dshow.dll` wrappers present it (centered 4:3 in widescreen, verified 2026-11-08).
- GlideRasterizer vtable 0x74fd10: +0x1c SetResolution, +0x60 DrawTriangle-ish 0x589f50 (clips in screen space using +0x44/+0x48), +0xcc screen capture.
- Mouse look with a non-integer picture scale needs an exact rounding inverse: floor(real/scale) read the recenter warp back as center−1 → constant up/left drift.

## Functions

| Address | Name | Note |
|---|---|---|
| 0x498780 | mouse_event_process ? | Handles a mouse input event (x,y at event+4/+8); in mode 1 (mouse look) recenters the cursor via ClientToScreen + SetCursorPos every event. Called from 0x498720. |
| 0x49e7d0 | window_activate ? | GetWindowRect/MoveWindow, GetCursorPos, ClipCursor(NULL), SetCursorPos(0x84f908, 0x84f90c), ShowCursor; PostQuitMessage. |
| 0x49d890 | camera_init ? | Reads GameScreenWidth/Height, creates the rasterizer, calls camera vtable[0] (0x55e780 → SetViewport). |
| 0x55ea30 | Camera::SetViewport | thiscall(w, h, depth): half sizes, focal, vFOV, frustum, UI scale flag. |
| 0x55ec20 | Camera::SetFov | thiscall(hfov deg); focal x = y. |
| 0x55ecc0 | Camera::SetFov2 | thiscall(hfov, vfov); focal x from half_w, focal y from half_h. |
| 0x55eea0 | Camera::UpdateFrustum | fastcall(cam): planes from focal/half sizes. |
| 0x423d90 | journal_hit_test ? | (screen x, y, ...) pick ray against the 3D book → region id (0xe73/0xe83/0x1acc page/bookmark). |
| 0x5630b0 | Camera::Load | fastcall(cam): savegame restore; recomputes focal (Vert-). |
| 0x561f40 | frame_render ? | Renders a frame; journal mode captures the screen as a UI sprite. |
| 0x59f540 | GlideRasterizer::Init | (w, h, depth); calls SetResolution via vtable. |
| 0x59f620 | GlideRasterizer::SetResolution | thiscall(w, h, depth): enum mapping, grSstWinOpen, stores w,h at +0x44/+0x48. |
| 0x5d87c0 | ofc_frame_wndproc ? | OFC framework frame window proc (creates MDICLIENT); WM_MOUSEMOVE sets the class cursor. |
| 0x5dcd20 | ofc_child_mouse ? | Child window: forwards WM_MOUSEMOVE to parent as msg 0x7e8 with screen coords. |
| 0x61da60 / 0x61dbe0 | cursor save / restore ? | Save GetCursorPos at +0x2a4/+0x2a8, later SetCursorPos back. |
