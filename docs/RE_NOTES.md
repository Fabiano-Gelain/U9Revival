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
- `FarClippingPlaneDistance=5000`, `MiddleClippingPlaneDistance=3000`, `CullStartDist=1000`, `MaximumPortalRange=700` — draw distance knobs. Later found at 2000/2000: the in-game detail slider (0x423330) rewrites Far/Middle as (s+1)*2000 and saves the INI.
- `CameraZoom=600` — focal length, relevant to widescreen FOV.
- `MaxMeshesPerFrame=2`, `MaxInstancesPerFrame=5`, `MeshCacheMemorySize=6291456` — streaming throttles. MeshCacheMemorySize 6→64 MB at far 20000 did not change disk reads or pop-in (M5); the pop-in was texture slots.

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

## Frame loop and stutter (M4, 2026-11-08)

- Main loop 0x553960: per iteration 0x497780 (frame update: game systems, then render 0x4a09f0 → 0x561f10/0x561d90/0x561f30) or, when [0x1325a58] != 0, logic with dt 0; then 0x585540 and scheduler 0x5dddc0, which runs GameTick (object [0x850240], vtable 0x745c90).
- GameTick 0x49cef0: busy-waits until GetTickCount changes ([0x850244]) → loop can never exceed ~64 fps; passes the *previous* frame's timeGetTime delta in integer ms (+0x2b0, 0 → 1) to logic 0x49f610, which scales it by [0x7876f8]/[0x745d50] into 0x4ab080 (variable timestep, no fixed step). 128-entry dt history at +0xa8.
- GetTickCount steps 15/16 ms even with timeBeginPeriod(1) (measured on Win11). 49 u9.exe functions use it, mostly AI/sound/music timeouts; per-frame users: 0x508ed0 (UI sprite anim, 15 fps), 0x576830 (rate anim), 0x57def0 (collision/movement), 0x4f72f0 (combat).
- Logic 0x49f610 calls 0x42f250 (fastcall ecx = dt_ms × [0x7876f8], which is 1 in the file): [0x83d39c] = dt, [0x83d3ac] = min(dt, 1000), [0x83d3a0]/[0x83d3a4]/[0x83d3a8] = that or 0 when 0x5dd8b0() == 0x40 (paused ?), [0x784cd8] = fps 16.16 EMA (0x3e80000/dt, 7/8). Game systems read these integer-ms globals; 0x4ab080 gets dt/100.0 as float. GameTick fields are only read elsewhere by save/load (0x49d010/0x49d100) and the paused-logic path in 0x553960 (logic(0), then +0x2ac = timeGetTime).
- Replacing 0x49cef0 with a QPC dt (integer, remainder carried) gives dt 16/17 at 60 fps, |dt − frame interval| < 0.7 ms (p1/p99), game time = real time within 0.06% (TraceFrames 2026-11-08); original gave 15..19.
- dt global readers (86 refs to [0x83d3a0] in 63 funcs): 54 timers/accumulators, ~24 fild→fmul (velocity × dt), clamps at 100/200 ms; integer truncation only at 0x448bf0 (fade step = max(dt>>2, 1), slower at dt < 16). [0x784cd8] (fps EMA) read by 0x4c3ea0.
- 0x5dddc0 is random(n) (rand & 0xffff mod ecx), not a scheduler. FloatingItem (vtable 0x74ebf0, update 0x54c5a0) / FloatingItemProcess (0x7545f0, update 0x5e9040) are dt-based hover/bob animations.
- Object simulation base update 0x57def0 (creature/object classes, vtables 0x7430e0, 0x746450, 0x747860, 0x7485e0, 0x749c00, 0x74c858; derived update 0x4bc430): runs only if (GetTickCount − obj[0x127]) × 0.001 != 0, then sets obj[0x127] = GetTickCount. Movement steps it calls (+0x154 0x57e620, +0x158 0x57ec70, +0x17c 0x5809c0) read no clock and no dt global → fixed step per call, at most one per GetTickCount edge (≤64 Hz). The GameTick spin guaranteed an edge per frame; at 60 fps paced frames (≥16.57 ms > 15.625 ms) every frame still has one, so behavior is unchanged without the spin. Above ~64 fps these objects would skip frames.
- Known community issue "floating rune" (runes/sigils stuck in mid-air on fast systems, fixed by a 30 fps cap or U9BB.exe / Forgotten World patch) — mechanism not yet identified; the GetTickCount gate above is a candidate.
- Texture upload: Glide RGB_565 / ARGB_1555 / ARGB_4444 have the bit layout of DXGI B5G6R5 / B5G5R5A1 / B4G4R4A4 (all sampleable with mips here); uploading them directly instead of decoding to RGBA8 took in-game create cost from 3.13 to 0.33 ms/MB (texbench: decode was ~1 ms/MB fixed, create of 2x larger RGBA8 spiked to 18 ms with a cold allocator). grChromakeyMode is called once at init only.
- Periodic 20-30 ms hitches first read as world chunk loads are the journal opening for save/load: frame render 0x561f40 captures the screen via grLfbReadRegion (called at 0x5a04a0 from 0x5a0070; our synchronous GPU readback waits ~7 ms in the driver), squashes it in 0x563860, and the Load/Save page (0x426a60 → 0x51cd70, "u9game*.sav") reads every save header (~650 ReadFile, ~700 KB). Followed by a dt=0 save (2.3 MB) or a 36 MB load. Not gameplay streaming.
- Gameplay stalls left at 60 fps: cold synchronous ReadFile on the main thread (anim.flx, bitmap16.flx, texture16.*, Speech.flx, sfx.flx): ~5 ms each, occasionally 20-26 ms, on an NVMe drive (likely power-state exit). The archives are opened before glide2x.dll loads and kept open, with share mode 0 (CreateFileA in 0x415c70), so a second handle cannot read them. Prefetching through a read-only mapping of a duplicated game handle crashed the game right after the first 8 MB views (likely address-space collision with the game's own fixed-base MapViewOfFileEx, 0x5e5170); prefetch dropped (2026-11-08). These ~5 ms reads fit in the frame budget at 60 fps.
- grBufferSwap is called inside 0x497780 → 0x4a09f0 (render).
- File IO: memory-mapped files (0x415c70, 0x5e5170 "MMF"), ReadFile 0x5de4e0; worker threads created at 0x4e3c00/0x4e4280 (entry 0x4e39f0/0x4e4160), main thread waits INFINITE on them in 0x4e3870/0x4e4020. TraceFrames: no IO or waits in gameplay spikes; a 232 ms frame was a load (20k ReadFile, 30 MB).
- Texture manager ctor 0x5ab9e0 (called from GlideRasterizer::Init at 0x59f5d4 with param 1): per TMU (count = hw nTexelfx) size = (grTexMaxAddress+8) & ~0x1fffff; total split into fixed slots for 14 size classes (2^4..2^17 bytes + mips, 515088 B per set) → total/515088 slots per class, never crossing a 2 MB boundary; slot nodes from a fixed pool of 0x800 (free list at +0x9046*4), so total slots must stay ≤ 2048 (≤ 35 MB/TMU). tmuRam from grSstQueryHardware is not used.
- With 4 MB/TMU (16 slots per class) the game thrashes in detailed scenes (furnished house, start area): >130 grTexDownloadMipMap/frame, ~6.3 MB/frame; our D3D11 upload costs 3.1 ms/MB (decode + CreateTexture2D; flush 0.02 ms/MB) → 20-26 ms frames.

## Draw distance, fog, texture slots (M5, 2026-11-08)

- Options table: static defaults 0x4fb840 (entry = name[0x20] + option object ptr, value at object +0x48); Options.ini is parsed by 0x4ff450 (thiscall, table 0x78b578) **after** glide2x.dll loads (at DllMain the values are still the defaults 5000/3500/2000).
- Clip values (int): Far 0x98f710, Middle 0x98f75c, Dungeon 0x98f7a8, MaxObjCullSize 0x98f7f4, CullStartDist 0x98f840, MaximumPortalRange 0x98f924, MeshCacheMemorySize 0x98fc1c. No upper clamp anywhere (only < 1 → 1).
- Readers: camera init 0x49d890 and map setup 0x49ed20 (not called on save load) → Camera::SetFar 0x55f450 (+0x16c) / SetMiddle 0x55f4b0 (+0x170) → rasterizer vtable +0x10 0x5a0600 (+0x50 far, +0x49cc8 = far/65535) / +0x14 (+0x54 middle). Scripts/cutscenes (0x545ddf, 0x620100, 0x622b22) and debug keys (0x432dd5) save/restore the camera copy.
- Vertex 1/w is normalized to the far plane: oow = (far/65535)/z, so 1/65535 at the far plane at any far (W-buffer never overflows).
- Object cull 0x55fb40: drawn if radius*k/dist >= MaxObjCullSize (0x79448c) or dist <= CullStartDist (0x794490); objects with flag 0x40 clip at far, others at middle. Triangle outcodes 0x588290 use rasterizer far/middle/near (+0x50/+0x54/+0x58).
- Fog: object at rasterizer +0xc (Glide subclass vtable 0x7458c8, ctor 0x494f00), 64-byte table at +0xfd8 uploaded by 0x495330/0x4953e0 (grFogMode 2 = table). Glide function table base 0xafc2c0 (grFogColorValue +0xb0, grFogMode +0xb4, grFogTable +0xb8). The table is built in world units: same curve shifted 8 entries when far went 2000→8000; ~20% at 2000, 83% at 4000, 93% at ~4600 units. The edge at the far plane is hidden by per-vertex alpha fading terrain to 0 over the last ~13% of far (blended over the sky), not by fog.
- Texture slots: at far 20000 the 16 MB/TMU cache thrashed: bitmap16.flx re-read 1.3 GB in 67 s, buildings vanish while their textures reload (camera still). 32 MB: 123 MB, still 8 KB/32 KB classes reloading. The node pool (0x800 nodes × 0x38 at manager +0x8118, free list head +0x24118) is referenced by base only in the ctor (0x5aba3b `lea edx,[esi+0x8118]`, count `mov edx,0x800` at 0x5abaa0); replacing it allows 128 MB/TMU (521 slots per class), which stops the reloads. The manager is re-created at 0x5a01ab/0x5a166d after the old one is destroyed (0x5abd40).
- Cost at far 20000 (town view): render path scales with triangles (25k tris: ~14 ms render; Middle 8000: 9.4k tris, ~7 ms, 60 fps but the castle disappears). All-frame sampling of render work: glide2x+d3d11+driver ~38%, CRT `__ftol` 0x710e40 17.7% exclusive (two fldcw per call), game rasterizer 0x5a0070 / outcodes 0x588290 the rest. Sampling only >20 ms frames had overstated outside-update math (0x4e2600 3x4 matrix multiply, 0x4e2f40, 0x4c3c50 chain). Replacing `__ftol` with SSE3 fisttp (same truncation/result) took render from ~14 to ~12 ms.
- LOD: 0x55fb40 picks a model LOD for objects with >1 LOD (+0x16c) as round(dist² · camera[0x89]) → 0x5a83d0, camera[0x89] = 1/LODScale² (LODScale string option 0x990efc, parsed with atoi 0x714750 in 0x55e551). Distance from the camera (0x5b3c10 = squared length) unless LODsFromAvatar (0x990fa8, static default 1, Options.ini 0) — the orbiting camera made buildings switch models while the Avatar stood still. IgnoreZforLODs 0x990ff4.
- Size cull constant k = 500 (0x74efd4, 480-line focal). MaxObjCullSize 10 → 3 drew 43k instead of 26k tris and did not fix the popping door frame (refuted).
- Portals: spaces object (ctor 0x53b620 from world init 0x496603, after Options.ini load; global 0xad1340, flags per space at +0x8008[id], camera space +0x10020) copies MaximumPortalRange to +0x1001c; portal test 0x53c254 compares camera→portal distance against the portal's own range, MaximumPortalRange when 0, or camera far. Raising it 700→2800 did not fix the door (refuted).
- Door frames / wall decals flickering by view angle were z-fighting: they are near-coplanar with the wall and the game relies on the Voodoo's 16-bit W-buffer (MAME: 1/w in .32 fixed point → leading-zero count << 12 | 12-bit mantissa) making them tie, with LEQUAL letting the later decal win. An exact float 1/w depth breaks the ties; quantizing in the pixel shader (SV_Depth) fixes it with no measurable frame-time change.
- Camera "earthquake" shaking was reported only in the run at ~45 fps (frame dt 16-25 ms) and stopped back at ~60 fps; cause not investigated.
- Reproduced 2026-11-08 (mesh fast path verify mode, town/tavern at 20-23 ms frames): camera shakes on entering the tavern, then access violation at 0x4bf619 (0x4bf610 reads [ecx+0x14], ecx = 0) from object code; stack 0x4c565a < 0x4f3c3b < 0x580c76 < 0x57e569 (object simulation) < 0x4bc43c < 0x5dd5a9 (scheduler) < 0x553aa4 (main loop). Crash cause: not M7 (crashes with all M7 code off) and gone with DrawDistance=0 (stock 2000), reproducible ~10 s into the town save at 20000. 0x4f3bb0 (actor position, actors = 0x13c-byte records at [0x98f31c]) resolves the world object via [0x98f320][index+1] or [0x91f0e0]+0xd0 -> +0x34 + actor[0]; when neither exists it still binds a null script context (0x4c3910 leaves handle 0) and 0x4c5640 reads entry 0 of [0x8515d0] -> null. Engine fallback for unset variables 0x46/0x47 = actor[0x17..0x19]. Guard at 0x4f3bb0 returning that fallback: hit once (actor 194) ~11 s in, no crash. The camera shaking on the side stairs also happens at a steady 60 fps; not investigated.

## Mesh pipeline (M6, 2026-11-08)

- Camera vtable 0x74ef30: +0x0 0x55e780 (viewport), +0xc DrawObjects 0x55fb40, +0x10 0x55fae0 (list at camera +0x134; costs 0 in town), +0x14 DrawMeshSoftware 0x5624e0. Camera render 0x561d90 calls +0xc then +0x10.
- Per object, 0x55fb40 transforms mesh vertices with the 3x4 object→camera matrix at camera +0x44 (0x4e1f60 = thiscall(m, in, out), row-major 3x4) and projects in place: sx = cam[2]·x/y + cam[0x29], sy = cam[0x2a] − cam[3]·z/y (camera space y = depth). Then rasterizer vtable +0x48 DrawMesh(mesh); if it returns false → camera vtable +0x14.
- Glide rasterizer +0x48 = 0x586490 (returns false, base class): on Glide every mesh takes 0x5624e0. The D3D7 rasterizer (vtable 0x74fbb8, ctors 0x5952a0/0x595500) implements it at 0x59a9a0: same pre-projected vertices, skips per-triangle clipping when 0x59a120 classifies the mesh as inside (2 = culled), ≤ 3000 verts. 0x74fa70 is another rasterizer (ctors 0x58c100/0x58c300), +0x48 not implemented.
- mesh +0xa8 = geometry; mesh +0xc4 bit 2 = vertices already in camera space (uses 0x5b35b0 instead of camera +0xc4 matrix). Geometry: +0x10 vertex count, +0x18 group count, +0x1c triangles (0x60 bytes), +0x24 vertices (0x18 bytes: +0 object xyz, +0xc camera xyz overwritten as sx, depth, sy), +0x2c groups (0x18 bytes: +0 s16 texture id, −1 = untextured; +4 flags, bit 10 = per-vertex alpha; +8 u16 first triangle; +0xa u16 triangle count; +0xd u8 group alpha).
- Triangle (0x60): vertex indices at +0x0/+0x1c/+0x38; per vertex RGB at +0x4/+0x20/+0x3c, alpha +0x7/.., second RGB +0x8.. used when byte +0xb != 0; +0x5c → material (+0x54 flags: 8 = skip, 0x400 = no backface test; UVs at +0x14/+0x18, +0x30/+0x34, +0x4c/+0x50). Backface: 0x4a6820(tri, camera position in object space) > threshold 0x74f018.
- 0x5624e0 per group calls rasterizer +0x2c(group) (texture/state), per triangle rasterizer +0x54 0x588290 (outcodes, draws unclipped, returns clip code) and on clip re-transforms the 3 vertices and calls +0x5c 0x588750 (3D clip + draw). Engine counters: 0x98c774 += group triangles, 0x98c770 backface rejects, 0x98c764 drawn verts.
- Rasterizer distance fade (byte +0x29, on for every gameplay mesh): 0x5a0a2b scales vertex alpha by (end +0x2c − z) / range +0x34 when z > start +0x30; past the end v0/v1 get 0 and v2 gets 2.0 (quirk). Lazy Glide state: 0x5a0840 calls vtable +0xc0(0) when byte +0x49ce4 is 0, then sets it. x/y snap: __ftol(v·16)·0.0625. Fast path (mesh_path.cpp) matched the engine's GrVertex bit-exactly on 55.9M triangles.
- TraceFrames town view, DrawDistance 20000: render 13.9 ms median (swap wait 4.2 inside); DrawObjects 8.9 ms, of which 0x5624e0 6.4 ms; 0x5624e0 issues 16050 of 16336 grDrawTriangle and 728 of 1102 polygons (98%: terrain goes through it too); 35105 triangles in drawn geometry (~54% backface). 33-40 ms spikes are inside DrawObjects but outside 0x5624e0 (streaming/LOD, not investigated).

## Main-thread frame budget (M6 study, 2026-11-08)

- Town view, DrawDistance 20000, MeshFastPath on, 60 fps, `tools/frame_budget.py` over all-frame samples (ms per 16.7 ms frame): vsync/pacing wait 6.2 (idle); mesh loop 4.9; DrawObjects outside the loop 2.3; main loop outside update/render 1.3; logic 0.8; our present/compose 0.4. About 10.5 ms of real work.
- Mesh loop detail: engine texture lookup 0x5abeb0 0.9; push_fast_tri 0.8 + non-inlined std::min/max_element 0.3; draw_mesh 0.7; flush → driver 0.5 + memcpy 0.1; std::map in TextureMemory::resolve 0.17; plane test 0x4a6820 0.2; SetGroup 0x585c90 0.18.
- 0x5abeb0 (texture manager bind) searches the per-size-class LRU list linearly from the head (+0x7d70, least recent) for (bitmap id, frame) while hits move to the tail (+0x7d74): hot textures sit at the end, so a lookup walks almost the whole list; longer since the M5 slot pool. Nodes are doubly linked (+0 next, +4 prev; new head's prev is cleared on unlink).
- Per-object vertex lighting: 0x4d7360 → 0x4d8e70 walks the light list (0x5e4270/0x5e4290) and writes the triangles' per-vertex colors; per-light inner loop 0x4da7b0. ~0.5 ms average, but 30-40 ms in single frames when a large mesh is relit: it causes the remaining DrawObjects spikes (objects 33-47 ms with mesh ~7 ms).
- Vertex lighting throttle (0x4d7360, lighting object 0x8515f0): per geometry cache (geometry+0xa8 → lighting cache, +0 flags bit 0 dirty / bit 1 lit once, +4 last relight frame); after a relight: last = frame (+0x78), bit 0 cleared, bit 1 set. Gate 0x4d768f-0x4d76c4: relight if frame == 0, interval (+0x40, 5) == 1, (frame+1) % interval == 0, used (+0x88, sum of 0x4d8d10 returns) <= budget (+0x8c, 0), or last < interval; skip exit 0x4d774c leaves the cache untouched. 0x4d8d10 = thiscall(lighting, geometry, 8 args) ret 0x24. TraceFrames town run: spikes every ~355-360 frames = 640-1210 relights of small geometries (≤ 0.5 ms each, ≤ 665 verts) in one frame. Fix: stub at 0x4d76c4 (LightingBudget).
- Actor init 0x4f7280 thiscall([0x98f324] object id → actor table, actor) writes actor +0x139/+0x13a without a null check; random-chance script process 0x5e9a30 creates an object (0x413810) and passes [0x98f324][id] (0x4f7260 = return table[id]) checking only that the object exists: crashed (read 0x20) on skipping a dialog at DrawDistance 20000. Guarded (skip when null). Same family as the 0x4f3bb0 crash (objects/actors out of sync); whether the long draw distance causes it is not established.
- 4.5 min town run (dialogs, walking) with LightingBudget: no lighting spikes, but logic hitches of 70-300 ms every ~2-4 s while talking to NPCs, and 300-600 ms frames on area transitions (never-lit geometry relights + 10-17 ms reads; the phases do not add up to the interval). Slow-frame samples: mostly 0x564340 (collision broadphase: AABB overlap of two objects' +0x04/+0x14/+0x24/+0x34, pair counter 0x98c7a0; on overlap a linear search of the object's contact list +0x78, new contact via 0x5665d0), 0x565800, 0x52f570, 0x532100, 0x564540, in the logic zone and in the main loop between frames.
- Collision broadphase = 2D sweep and prune (axes 0/1): endpoint nodes (+0 value, bit 0 = min/max; +4 owner; +8 next; +0xc prev) in sorted lists; 0x564540 thiscall(node, axis) bubbles one endpoint into place, calling 0x564340(axis) per step (swap + AABB overlap test; on min/max crossing a linear search of the object's contact list +0x78, new contact 0x5665d0, separation marks contact +0x30 |= 1). 0x565920 inserts/updates an object (4 x 0x564540); 0x565800 re-sorts a moved object's endpoints.
- Logic hitches = chunk activation: process 0x570270 (map cell +0xc/+0x10) → 0x4ca680(x, y) walks the cell's objects and activates each (0x4cc720 → 0x565920). TraceFrames at DrawDistance 20000 (dialog route): hitch frames 176-342 ms have 950-1650 0x565800 calls and 4.7-9.9 M endpoint swaps (~27 ns each = the logic time): every new object bubbles across a large part of the lists.
- Same dialog route at DrawDistance 0: 0 logic hitches (18 at 20000), 1.8 M endpoint swaps in ~1 min (129 M), 955 collision inserts/re-sorts (26 599), p99 16.7 ms (29.1). The long draw distance causes the extra activations.
- Lazy instancing: 0x4ceb30 thiscall(handle*, report) resolves an object's instance; when missing it takes the object position's cell (pos >> 10, 1024-unit cells; grid [0xad127c] +0x44 cells of 0x28 bytes, +0x4c width, +0x50 height) and activates that cell's chunk (0x570270 → 0x4ca680). Called by script variable access 0x4c4e40 and many others. 0x572d60 = map change (rebuilds the grid); 0x574cc0 = savegame chunk restore.
- Who activates far cells (hook on 0x4ca680 thiscall(map, x, y) ret 8, 20000 dialog route): 1776 of 2165 activations ≥ 7 cells from the camera; 1462 via 0x57cf17 (per-object simulation, virtual +0x180 on the object, frame-pointer-less) → 0x4c4e40 (fastcall(handle*): resolve instance → 0x4ceb30) → 0x570270; 244 via 0x5735a8, 153 via 0x57343b. Hitch frames activate 56-100 cells.
- Wake by drawing: 0x55fb40 at 0x55fe3a: a drawn object with obj+0x170 bit 13 (asleep) calls 0x55afe0 on its process obj+0x28 (+0x118 = 1 on it and its 0xec chain via 0x5dd870) and process vtable +4, then clears bit 13; an undrawn one (end of loop 0x560078) calls 0x55b010 (+0x118 = 0) and sets bit 13. Process update 0x49a110: +0x118 == 0 only accumulates time (+0x10c += dt). So DrawDistance woke objects km away. Object position = obj+0x1bc (0x5a7e10 refreshes it), radius obj+0xdc. Patched: wake only within the stock Middle/Far (flag 0x40) clip distance or [World] WakeDistance.
- Requesters at 0x57cf11 (thunk recording ecx, 20000 dialog route): all far objects, 3-23 cells from the camera, many classes (vtables 74d9e0, 749c00, 744bc8, 750dd0, 7485e0, 745160, 747268), each activating its own cell (requester → cell distance 0). The user's observation: dialog camera cuts bring everything behind the NPC/Avatar into view at once. WakeDistance (sleeping drawn objects beyond a radius) cut logic hitches 18 → 3 but froze visible NPCs and did not reduce activations: rejected as default.
- Collision node insertion: 0x5650d0 (object enters the world) → 0x565e10 (endpoint values: min = 2v-1 odd, max = 2(v+1) even, at obj +0x04/+0x14 min x/y, +0x24/+0x34 max x/y; nodes 0x10 bytes from obj+4) → 0x565600 (for each of 4 nodes: plain-compare walk to the sorted spot and relink, no swaps; then scans nodes between its min-x and max-x for 2D overlaps → contacts, flag 0x40000 objects, filter 0x566430). Object update 0x565920 (+0x50 != 0): 0x565e10, 0x565800 if +0x4c & 0x80, then 4 x 0x564540 bubbling from the old list position: the source of the millions of swaps.
- Endpoint walk detail (disassembly 0x564540-0x5645d4): min node: while prev && v < prev.v swap(prev); then while next && (v >= next.v || same owner) swap(node). Max node: while next && v > next.v swap(node); then while prev && v <= prev.v swap(prev). 0x564340 thiscall(L, axis) swaps L with L->next; effects: L max/R min, different owners, either owner +0x4c & 1 → ++0x98c7a0, on 2D overlap (and 0x7944a8) contact create/reactivate (0x566430 filter); L min/R max, neither +0x4c & 0x4240, L owner has contacts → mark their contact +0x30 |= 1; else relink only (0x5644f4). Long walks start at the list head (prev null); objects also park at values -3/-2 and come back. Lists ~1290 nodes per axis in town; two giant objects (extents 20399, ~17847 in 2v units).
- CollisionShortcut (collision_fast.cpp) reimplements 0x564540 and relinks effect-free swaps itself: benchmark cuts phase 15 M → 0.02 M engine swaps (0.1% need 0x564340). An earlier variant caching object pointers per frame crashed (frame index does not advance during loading; objects freed): no cross-call pointer caches.
- Benchmark (tools/bench.ps1, [Debug] Benchmark): cut frames at 20000 still 30-47 ms with logic 20-38 ms and no cell activations; all-frame samples: ntdll/kernelbase under DirectSound from the sound manager (0x536170 per-frame update of sound requests +0x78 → 0x533d10 status, 0x533280/0x5338a0/0x5372c0 → IDirectSoundBuffer +0x48/+0x34), plus 0x5728e0/0x4cb5f0/0x576020. Woken far objects start sounds. At DrawDistance 0 the same cuts stay ≤ 20 ms.
- Threading constraints: everything the mesh loop calls into the engine (SetGroup → texture manager uploads, lazy Glide state) is order-dependent and not thread-safe; game logic/simulation shares engine globals. Candidates: (1) D3D11 submission on a render thread (~1-1.3 ms: flush, present, snapshot lookups); (2) splitting 0x4d8e70's per-vertex work for big meshes across workers (spike 30-40 ms → ~10 ms on 4 cores; needs its writes mapped first); (3) pure-math part of the fast path farmed out with an ordered merge (~1 ms, complex). Single-threaded fixes first: 0x5abeb0 search from the tail (~1 ms), push_fast_tri/minmax/reserve (~0.4 ms), TextureMemory hash (~0.2 ms). Applied: tail walk patched at 0x5ac1bc (start [+0x7d74]) and 0x5ac1ec (jmp to a stub: esi = [esi+4], loop 0x5ac1d2, miss 0x5ac3ae); 0x5abeb0 0.91 → 0.34 ms with texture uploads unchanged (median 1/frame).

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
| 0x553960 | main_loop ? | Runs frames until quit (see Frame loop). |
| 0x497780 | frame_update ? | Game systems update then render 0x4a09f0; contains grBufferSwap. |
| 0x49cef0 | GameTick::Tick | GetTickCount busy-wait, timeGetTime dt → 0x49f610. |
| 0x49f610 | game_logic ? | thiscall(dt_ms): game time step. |
| 0x5ab9e0 | TextureManager ctor | Sizes the texture cache from grTexMaxAddress; node pool patched by texture_slots (M5). |
| 0x4ff450 | Options::Load | Parses Options.ini into the option table 0x78b578 (after glide2x.dll loads). |
| 0x55f450 / 0x55f4b0 | Camera::SetFar / SetMiddle | Store +0x16c / +0x170, forward to rasterizer vtable +0x10 / +0x14. |
| 0x4945d0 / 0x494790 | Fog::Linear / Fog::Exp ? | Build the 64-entry fog table (+0xfd8). |
| 0x55fb40 | Camera::DrawObjects ? | Object loop: size cull, portal test 0x53c7c0, LOD selection, draw. |
| 0x53b620 | Spaces ctor | Interior spaces/portals (spaces.flx), portal range +0x1001c. |
| 0x710e40 | __ftol (CRT) | Patched to fisttp (cpu_patches). |
| 0x61da60 / 0x61dbe0 | cursor save / restore ? | Save GetCursorPos at +0x2a4/+0x2a8, later SetCursorPos back. |
