# Release checklist

Run before tagging a release, with the release `u9revival.ini` (`dist/`) unless a step says
otherwise. Each line names a place or action and what must hold. Record the date and the result of
every run at the end of this file.

## Release procedure (when the user asks for a new version)

Do all of it in one go, without asking first; only the commit and publishing stay with the user.

1. Version: next number from the last tag (`git tag`): fixes only -> patch (0.8.1 -> 0.8.2), features -> minor.
   Set `U9R_VERSION` in `src/core/version.h`.
2. Release notes: `docs/releases/<version>.md`, for players, in English: what changed since the last tag
   (`git log <last tag>..HEAD`), each item as the player sees it (symptom, place, what to do), then the
   "Install or update" lines. Same tone and format as the previous notes.
3. README.md and site/index.html: every version string (download button, zip name, known-limitations
   heading, badge, footer) and the fix/feature lists for the new player-visible changes, same wording in both.
4. `tools\check.ps1`, then `tools\package.ps1`; check the zip: version string in glide2x.dll and
   U9Revival.exe, `u9revival.default.ini` with the release defaults (traces off).
5. Add a line to "Runs" below.
6. Give the user, in Portuguese: the version, the release text, the commit message, and numbered steps
   to publish (commit and push; GitHub > Releases > Draft a new release; tag `v<version>` on master,
   title `U9 Revival <version>`, notes pasted from the file, the zip from `build\package\` attached;
   publish). The site redeploys from master by itself (Pages workflow); check it after the push.

## Before playing

1. `tools\check.ps1 -Deploy` passes (build, shaders, static checks).
2. Set `[Debug] VerifyCollision=1` and `VerifyMeshPath=1` for the first session only.

## Package install (clean game folder)

1. `tools\package.ps1`; the zip name carries `U9R_VERSION` (`src/core/version.h`), updated for the release.
2. Restore the game folder to stock first (`tools\deploy.ps1 -Restore`, then delete U9 Revival's files),
   extract the zip into it and start `U9Revival.exe`: footer "U9 Revival renderer installed; the game's
   nGlide is kept as glide2x_nglide.dll", then "Installation OK"; `u9revival.ini` created; About shows the
   version; the log's first line names it.

## Session 1: verification (about 20 min)

| Place / action | Check |
|---|---|
| Load a save in Britain | No hitch longer than a moment after the load; widescreen picture and UI centered |
| Walk through town at the release draw distance | No magenta textures, no objects popping in mid-screen, NPCs move normally |
| Tavern (incl. the side stairs) | Interior lit, no light through floors, camera steady on the stairs |
| Church (the small room with portal gaps) | Room and its objects visible from the doorway |
| Beach / shoreline | Water surface, reflections and shore blending look right; no sun-facing black-and-white image |
| Swamp | Opaque mud surface (SwampLayer), no see-through holes |
| Under water (dive) | Underwater tint, caustics, no UI-plane artifacts |
| Dialogue with an NPC | Camera cut without a long hitch; voices play; dialogue camera does not zoom by itself |
| Journal / book | Opens over the live world, evenly blurred; pages and belt sharp; a spell drags onto a free belt slot |
| Loot a corpse, move the cursor into both side bars | No crash (UI hover guard 0x5cd7ea) |
| Bridge troll toll, with no fight in progress | Dialogue opens; walking diagonally into it does not leave the Avatar turned 45 degrees afterwards |
| Hold W, Alt+Tab out, release, return | Avatar stands still on return; picture, cursor and mouse look normal |
| Minimize (Win+D) and restore | Picture comes back; no log spam |
| Save, then load that save | Loads; world state as saved |

Then quit through the menu and run `python tools/logcheck.py`. Required: `result: clean` apart from the
harmless sampler, `verify collision: ... 0 mismatches`, no `mesh path verify` differences, guards at
0 hits.

## Session 2: release settings (about 20 min)

Set `VerifyCollision=0`, `VerifyMeshPath=0`. Play normally (town, a fight, an interior) and quit
through the menu. `logcheck` clean; memory line at close: largest free block above 100 MB.

## Optional

- Save compatibility: load a save made with this build on stock nGlide (`tools\deploy.ps1 -Restore`,
  then deploy again) and play 10 minutes.
- Device loss: `dxcap -forcetdr` (Graphics Tools) with the game in front and behind: the message box
  appears and the game exits; a `u9revival_device_lost_*.dmp` is written.

## Runs

| Date | Build | Result |
|---|---|---|
| 2026-12-01 | 0.8 beta (6b0f7aa0) | Package install on a stock game folder (user): install message, Installation OK, About version, short play; logcheck clean. Session 1-2 not run for this tag. |
| 2026-12-02 | 0.8.1 beta (6b0f9a3a, tag 12ff601) | Belt fix verified in game with the dev build (user). Release published with the zip; README on master updated; site deploys failed 3 times (Pages artifact lookup race, RE_NOTES), workflow split into build and deploy jobs with delayed retries; site live with 0.8.1 (ca00fdf). Package not installed on the game folder for this tag (it still runs the 0.8 dev build). Session 1-2 not run. |
| 2026-12-03 | 0.8.2 beta (tag v0.8.2-beta at 991968b, notes docs/releases/0.8.2-beta.md) | Published by the user (2026-12-04). | Fixes verified in game with the dev build (user): binding ritual no longer restarted by area activation (castle keyboard), prompt opens when relighting a candle at the pentagram; crash on load after death; collision guard. Zip checked: version string in glide2x.dll and U9Revival.exe, default INI with BindRitualRangeFix=1 and traces off. Package not installed on a stock folder; Session 1-2 not run. |
| 2026-12-06 | 0.8.3 beta (tag v0.8.3-beta, notes docs/releases/0.8.3-beta.md) | Fixes verified in game with the dev build (user): under water color and brightness (s1070-s1078, approved), area music hold/resume, waterfall veil from behind. Zip checked: version string in glide2x.dll and U9Revival.exe, default INI with traces off and AreaMusicHoldMs 45000. Package not installed on a stock folder; Session 1-2 not run. |
