# Pre-test check: build, HLSL compile check and static checks in one command. Run before every user
# test; -Deploy also copies the DLL into the game. After the user's session: python tools/logcheck.py
# Usage: tools\check.ps1 [-Deploy]
param([switch]$Deploy)
# Native tools write warnings to stderr; Windows PowerShell would turn them into terminating errors.
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
$cmake = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$failed = @()

Push-Location $root
try {
  "== build"
  $out = & $cmake --build --preset x86-release 2>&1
  $errors = $out | Select-String -Pattern ' error ' -SimpleMatch
  if ($LASTEXITCODE -ne 0 -or $errors) { $errors | Select-Object -First 10 | ForEach-Object { "  $_" }; $failed += 'build' }
  else { "  ok" }

  "== shaders"
  $out = & python tools/shader_check.py 2>&1
  if ($LASTEXITCODE -ne 0) { $out | Select-Object -Last 15 | ForEach-Object { "  $_" }; $failed += 'shaders' }
  else { "  ok" }

  "== static"
  # MinHook must be initialized in one place (hook::ready): a second MH_Initialize once made every
  # u9.exe hook skip itself.
  $mh = Get-ChildItem src -Recurse -Include *.cpp, *.h | Select-String -Pattern 'MH_Initialize\(' |
        Where-Object { $_.Path -notmatch 'core\\hook\.cpp$' }
  if ($mh) { $mh | ForEach-Object { "  MH_Initialize outside hook.cpp: $($_.Path):$($_.LineNumber)" }; $failed += 'static' }
  # Raw MinHook calls bypass the byte checks of hook::install.
  $raw = Get-ChildItem src -Recurse -Include *.cpp | Select-String -Pattern 'MH_CreateHook|MH_EnableHook' |
         Where-Object { $_.Path -notmatch 'core\\hook\.cpp$' }
  if ($raw) { $raw | ForEach-Object { "  raw MinHook call: $($_.Path):$($_.LineNumber)" }; $failed += 'static' }
  # Every source in src/glide2x must be in CMakeLists.txt (a missing one links stale code or fails late).
  $cm = Get-Content CMakeLists.txt -Raw
  Get-ChildItem src\glide2x -Filter *.cpp | Where-Object { $cm -notmatch [regex]::Escape("src/glide2x/$($_.Name)") } |
    ForEach-Object { "  not in CMakeLists.txt: $($_.Name)"; $failed += 'static' }
  if ($failed -notcontains 'static') { "  ok" }

  if ($Deploy -and -not $failed) {
    "== deploy"
    & powershell -NoProfile -File tools\deploy.ps1 | Select-String 'glide2x.dll' | ForEach-Object { "  $_" }
  }
} finally {
  Pop-Location
}
if ($failed) { "result: FAILED ($(($failed | Select-Object -Unique) -join ', '))"; exit 1 }
"result: ok"
