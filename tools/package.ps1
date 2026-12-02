# Builds the release folder build\package\U9Revival and U9Revival-<version>.zip (version from
# src\core\version.h). The zip's root is the game folder's root. glide2x.dll and the default INI ship
# inside u9revival\ so extracting the zip never overwrites the game's nGlide or the user's settings: the
# launcher installs the renderer (keeping nGlide as glide2x_nglide.dll) and copies the INI only when
# missing. nGlide itself is not redistributable.
# Usage: tools\package.ps1
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
& powershell -NoProfile -File "$root\tools\check.ps1"
if ($LASTEXITCODE -ne 0) { throw 'check.ps1 failed' }
$version = ([regex]'U9R_VERSION "([^"]+)"').Match((Get-Content "$root\src\core\version.h" -Raw)).Groups[1].Value
if (-not $version) { throw 'U9R_VERSION not found in src\core\version.h' }
$out = Join-Path $root 'build\package\U9Revival'
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Force "$out\licenses", "$out\u9revival\patch-1.19h" | Out-Null
Copy-Item "$root\build\bin\Release\U9Revival.exe" $out
Copy-Item "$root\build\bin\Release\u9revival_boot.dll" $out
Copy-Item "$root\third_party\hbaoplus\GFSDK_SSAO_D3D11.win32.dll" $out
Copy-Item "$root\dist\README.md" "$out\U9Revival_README.md"
Copy-Item "$root\build\bin\Release\glide2x.dll" "$out\u9revival\glide2x.dll"
Copy-Item "$root\dist\u9revival.ini" "$out\u9revival\u9revival.default.ini"
Copy-Item "$root\third_party\u9patch-1.19h\*" "$out\u9revival\patch-1.19h" -Recurse
Copy-Item "$root\third_party\hbaoplus\LICENSE.txt" "$out\licenses\HBAO+_LICENSE.txt"
Copy-Item "$root\third_party\xegtao\LICENSE.txt" "$out\licenses\XeGTAO_LICENSE.txt"
Copy-Item "$root\third_party\minhook\LICENSE.txt" "$out\licenses\MinHook_LICENSE.txt"
Copy-Item "$root\third_party\imgui\LICENSE.txt" "$out\licenses\DearImGui_LICENSE.txt"
$zip = Join-Path $root ("build\package\U9Revival-{0}.zip" -f ($version -replace ' ', '-'))
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path "$out\*" -DestinationPath $zip
Get-ChildItem $out -Recurse -File | ForEach-Object { '{0,10:N0}  {1}' -f $_.Length, $_.FullName.Substring($out.Length + 1) }
"package: $zip"
