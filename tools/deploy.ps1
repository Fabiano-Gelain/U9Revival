param(
  [string]$Config = 'Release',
  [string]$GameDir = 'C:\Program Files (x86)\Steam\steamapps\common\Ultima IX',
  [switch]$Restore
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$backup = Join-Path $GameDir 'u9r_backup'
$files = @('glide2x.dll')

if ($Restore) {
  foreach ($f in $files) {
    if (Test-Path "$backup\$f") { Copy-Item "$backup\$f" "$GameDir\$f" -Force; "restored $f" }
  }
  if (Test-Path "$GameDir\glide2x_nglide.dll") { Remove-Item "$GameDir\glide2x_nglide.dll"; "removed glide2x_nglide.dll" }
  return
}

New-Item -ItemType Directory -Force $backup | Out-Null
foreach ($f in $files) {
  # Keep the very first original only; later deploys must not overwrite it with our build.
  if (-not (Test-Path "$backup\$f") -and (Test-Path "$GameDir\$f")) { Copy-Item "$GameDir\$f" "$backup\$f"; "backed up $f" }
  Copy-Item "$root\build\bin\$Config\$f" "$GameDir\$f" -Force
  "deployed $f"
}
# NVIDIA HBAO+ for [Post] SsaoMode=hbao (loaded at run time; its license must ship with it).
Copy-Item "$root\third_party\hbaoplus\GFSDK_SSAO_D3D11.win32.dll" "$GameDir\GFSDK_SSAO_D3D11.win32.dll" -Force
Copy-Item "$root\third_party\hbaoplus\LICENSE.txt" "$GameDir\GFSDK_SSAO_LICENSE.txt" -Force
"deployed GFSDK_SSAO_D3D11.win32.dll"
# Imported by the launcher's u9_laa.exe (loads at process start); community patch 1.19h data, read in
# place of the 1.19F originals ([Game] CommunityPatch).
Copy-Item "$root\build\bin\$Config\u9revival_boot.dll" "$GameDir\u9revival_boot.dll" -Force
"deployed u9revival_boot.dll"
New-Item -ItemType Directory -Force "$GameDir\u9revival\patch-1.19h" | Out-Null
Copy-Item "$root\third_party\u9patch-1.19h\*" "$GameDir\u9revival\patch-1.19h" -Recurse -Force
"deployed u9revival\patch-1.19h"
# Our own file (no original to back up); it creates and starts u9_laa.exe.
Copy-Item "$root\build\bin\$Config\U9Revival.exe" "$GameDir\U9Revival.exe" -Force
"deployed U9Revival.exe"
# Our glide2x.dll forwards to the original nGlide under this name (see [Glide] RealDll).
if ((Test-Path "$backup\glide2x.dll") -and -not (Test-Path "$GameDir\glide2x_nglide.dll")) {
  Copy-Item "$backup\glide2x.dll" "$GameDir\glide2x_nglide.dll"; "deployed glide2x_nglide.dll"
}
# Pre-rename (U9Remaster) files: keep the user's INI under the new name, drop the old launcher.
if ((Test-Path "$GameDir\u9remaster.ini") -and -not (Test-Path "$GameDir\u9revival.ini")) {
  Rename-Item "$GameDir\u9remaster.ini" 'u9revival.ini'; "migrated u9remaster.ini -> u9revival.ini"
}
if (Test-Path "$GameDir\U9Launcher.exe") { Remove-Item "$GameDir\U9Launcher.exe"; "removed old U9Launcher.exe" }
if (-not (Test-Path "$GameDir\u9revival.ini")) { Copy-Item "$root\dist\u9revival.ini" $GameDir; "deployed u9revival.ini" }
