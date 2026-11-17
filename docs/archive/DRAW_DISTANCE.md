# Long draw distance (20000): state and open problems

Status (2026-11-13): parked. Default play uses the game's own maximum (Far 8000 / Middle 4000, see
below). This file collects what is known so the 20000 work can resume. Details and addresses are in
`RE_NOTES.md` (sections cited by their first words).

## What the game itself supports

- Options screen detail sliders (init 0x422a2a..0x422ae1, apply 0x423560..0x4235ec):
  `Middle = (s1 + 1) * 2000`, `Far = (s2 + 1) * Middle`, both sliders clamped to [0, 1]. So the
  designed range is Middle 2000-4000 and Far up to 8000. Shipped Options.ini: 2000/2000; executable
  defaults when the INI lacks them: 5000/3500 (RE_NOTES "Options table").
- `MaximumPortalRange` 700, `CullStartDist` 1000, `MaxObjCullSize` 10, `LODScale` 1.

## Why 20000 is not just a renderer setting

1. **Drawing wakes objects.** 0x55fb40 wakes every drawn object's process and puts undrawn ones to
   sleep (RE_NOTES "Wake by drawing"). A longer view simulates more of the world. Our wake limit
   keeps waking within the stock distances, but drawn far objects still run scripts.
2. **Far objects activate their own cells.** Their movement step (0x57cf11 -> 0x4c4e40 -> 0x570270)
   loads map cells 3-23 cells away; on dialog camera cuts 80-140 cells per frame, most of them
   deactivated seconds earlier (RE_NOTES "Requesters at 0x57cf11", "Dialog spikes = cell thrash").
3. **Cell deactivation is expensive.** A camera cut flushes 140-230 cells (15-60 ms, ~4 us per object
   removal, no single hot spot; RE_NOTES "Cell flush 0x5728e0", "Cut deactivation cost").
4. **Collision scales with active objects.** Broadphase walks (fixed: CollisionShortcut) and the
   narrow phase per moving object (0x56bdb0 / 0x569d90, ~8 ms per frame outside the update at 20000).
5. **Objects and actors get out of sync.** Actors (512 fixed records at [0x98f31c]) end up without a
   world object or with an object whose cell is not loaded. Crashes guarded: 0x4f3bb0, 0x4f7280,
   0x61de8a; unguarded: 0x4b5f99 (with several cell completions per frame). The broken state is
   **saved**: a 20000 save (u9game9.sav) crashes stock on load and has enemies that never attack far
   from the load point, while an older save behaves normally on stock and on our build.
6. **Fixed engine tables run out with CellRadius.** 1024 in-memory texture ids (one per terrain cell;
   raised by bitmap_ids), bitmap headers -> magenta "default" patches; the text dictionary lookup that
   lost dialog voices (RE_NOTES "Magenta", "Bitmap manager layout", "Dialog voices lost").
7. **Memory is not the limit** (961 MB of 2 GB address space at CellRadius 20; RE_NOTES "Memory with
   a large preload").

## Done and still useful at any distance

- GPU world renderer (M9): resident meshes, texture arrays (draws 2.2 M -> 0.2 M per 5 s), GPU water
  (all modes), terrain sort cache. Frame p50 at the 60 Hz pace.
- Exact engine speedups: CollisionShortcut, narrow-phase duplicate index, lighting budget, sound pump.
- Crash guards above; journal backdrop expiry.

## Tried for 20000 and the outcome

| Attempt | Result |
| --- | --- |
| WakeDistance (sleep drawn objects beyond a radius) | logic hitches 18 -> 3, but froze visible NPCs: rejected |
| WakeBudget (cap far wakes per frame) | did not remove cut spikes (they were cell flushes) |
| CellKeepSeconds (keep leaving cells active) | +90-160 MB, texture slot exhaustion (magenta, HUD flicker), user found it worse |
| CellStreamUs (several cell completions per frame) | fills the view faster; crashes 0x4b5f99: off |
| ActivationBudgetMs | refuted: the stuck-actor fallback activates the cells anyway |
| CellUnloadBudget (spread a cut's deactivations over frames) | works mechanically; spike effect not measured; does not touch the cause |
| Terrain/object LOD scales, CellRadius preload | remove visible loading, cost CPU on the engine path (now on the GPU path) |

## Remaining work to make 20000 viable

- **Decouple view distance from simulation** (the root cause): draw far scenery from our renderer
  without the engine knowing it is in view (no wake, no cell activation). The GPU-resident geometry
  pool already holds terrain cells and meshes; missing is a source of far geometry independent of
  0x55fb40's object loop (static terrain/buildings captured or loaded from the map data) and its
  lighting/fog in shaders.
- Or keep engine drawing but stop far drawn objects from running movement/scripts (finer than
  WakeDistance: e.g. no cell activation requests from objects beyond the stock distance) without
  freezing visible NPCs.
- Root-cause the actor/object desync (M8 item) before any long-range streaming change; saves made
  during 20000 experiments may already carry broken state.
- Acceptance as planned in M9: 20000, CellRadius >= 20, no visible loading, p99 <= 16.9 ms.
