# U9 Revival

Modernization layer for Ultima IX: Ascension (Steam/GOG build). Ships as a drop-in DLL; game files are never modified on disk.

## Working rules (mandatory)

- **Token efficiency first.** Read only the lines you need (offset/limit, grep). Never dump whole decompilations, logs or binaries into context; write a script that extracts/summarizes and read its output. Don't re-read files you just edited. Don't restate plans the user already approved.
- **Record findings once.** Every confirmed address, struct or behavior goes into `docs/RE_NOTES.md` (one line each). Check it before doing any reverse engineering.
- **Document everything a test teaches.** Anything learned from a test that could help a future change goes into `docs/RE_NOTES.md` right away, not only addresses: measurements (counts, costs, value ranges), what a capture/log showed, causes ruled out and why, the user's observations, dead ends, and how each diagnostic tool or debug view is used and what it can tell. The goal is that no later task repeats an investigation or a user test.
- **Guide the user step by step.** When the user must act (install a tool, run the game, test something, take a capture), give numbered, concrete steps with exact paths/commands and say what result to report back. One step list at a time.
- **No trial-and-error on the user's time.** Every user test must verify a hypothesis already
  backed by evidence (disassembly, decompilation, logs, measurements), never probe a guess.
  - When a working reference exists (stock nGlide, the D3D path, original behavior), reverse
    engineer how it does it *first* and replicate it completely, not partially.
  - Measure before changing: add logging/diagnostics or analyze captures (e.g. frame-by-frame
    video analysis) to confirm the root cause before writing a fix.
  - Before asking the user to test, state the root cause, the evidence, and what result
    confirms or refutes it. If the evidence is insufficient, gather more instead of shipping.
  - After 2 failed attempts at the same problem, stop and re-investigate from scratch.
- **One measurement per bug.** Before the first user session on a bug, list every plausible cause,
  map each to the diagnostic that would confirm or rule it out (`docs/RE_NOTES.md` "Diagnostics and
  test methods"), add any missing logging, and enable all of them for that one session, plus located
  screenshots and a save at the spot. Never enable one tool per session to test one hypothesis at a
  time. Ask for another session only when the data raises a question no enabled tool could answer.
- **Comments: only relevant ones.** Explain *why* (game quirk, RE finding with address, non-obvious API behavior). No comments that restate the code, no banners, no changelogs in code.
- **English only** for all code, comments, docs, commit messages and identifiers. (Chat with the user is in Portuguese.)
- **New version on request.** When the user asks for a new version/release, follow `docs/RELEASE_CHECKLIST.md` "Release procedure" completely (version, notes, README, site, package, steps) without asking.
- **Never commit.** The user handles all git commits. Instead, tell the user when it's a good moment to commit (a roadmap checkbox done and the build passing, before a risky change, at milestone end), with a one-line suggested commit message in English.
- Keep changes scoped to the current roadmap item. Update its checkbox in `docs/ROADMAP.md` when done.
- **New session per milestone.** When a roadmap milestone (any `M#` heading) is completed: update `docs/ROADMAP.md` and `docs/RE_NOTES.md`, then stop and ask the user to open a new session for the next milestone, naming it (e.g. "Start a new session: M2 — Image quality"). Don't begin the next milestone in the same session.

## Paths

- Game install: `C:\Program Files (x86)\Steam\steamapps\common\Ultima IX`
- Game config: `<game>\Options.ini` (`[Game] Game Rasterizer`: 2 = D3D, 3 = Glide)
- Build output: `build\bin\<Config>\`
- Deploy: `tools\deploy.ps1` (backs up originals to `<game>\u9r_backup\` before overwriting)
- RE tools: Ghidra 12.2 `D:\Tools\ghidra\ghidra_12.2_PUBLIC\` (needs JDK 25: Temurin `C:\Program Files\Eclipse Adoptium\jdk-25.0.5.8-hotspot`, set via `support\launch.properties` JAVA_HOME_OVERRIDE; GhidraMCP 2.0 extension installed from `D:\Tools\GhidraMCP\GhidraMCP-ghidra12.2.zip` (version patched from 12.1.4; GUI backend `http://127.0.0.1:8080/health`), Ghidra project `re\ghidra\U9`), MCP bridge `D:\Tools\GhidraMCP\venv\Scripts\ghidra-mcp.exe`, x32dbg `D:\Tools\x64dbg\release\x32\x32dbg.exe`, RenderDoc `C:\Program Files\RenderDoc\`

## Build

Toolchain: VS 2022 Build Tools (MSVC 14.44), CMake bundled with VS. **Target is x86 (Win32) only** — the game is a 32-bit exe.

```
cmake --preset x86
cmake --build --preset x86-release
```

Before every user test run `tools\check.ps1 -Deploy` (build + shader check + static checks + deploy); after every user session run `python tools/logcheck.py` before drawing any conclusion. After any HLSL change also run `python tools/shader_check.py` (shaders compile at runtime; this catches errors without starting the game). Diagnostic tools and what each one answers: `docs/RE_NOTES.md` "Diagnostics and test methods".

`cmake` lives at `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe` (not on PATH).

## Architecture

- `src/core/` — shared: logging, INI config (`u9revival.ini`), hooking helpers.
- `src/glide2x/` — our `glide2x.dll`: Glide 2.x → Direct3D 11 renderer + engine patches (installed via MinHook from `DllMain`/first `grGlideInit`).
- `tools/` — deploy and analysis scripts (Ghidra headless exports go to `re/exports/`, git-ignored).
- `docs/` — `ROADMAP.md`, `RE_NOTES.md`.

## Key facts

See `docs/RE_NOTES.md`. Highlights: u9.exe has fixed image base 0x400000 (no ASLR), so addresses are stable; Glide and DirectInput are loaded dynamically.
