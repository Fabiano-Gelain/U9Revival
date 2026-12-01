# Builds the release folder build\package\U9Revival (and a zip of it): the DLL, HBAO+, the release
# u9revival.ini, README.md and the third-party licenses. nGlide is not redistributable: the README
# tells the user to rename the game's own glide2x.dll.
# Usage: tools\package.ps1
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
& powershell -NoProfile -File "$root\tools\check.ps1"
if ($LASTEXITCODE -ne 0) { throw 'check.ps1 failed' }
$out = Join-Path $root 'build\package\U9Revival'
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Force "$out\licenses" | Out-Null
Copy-Item "$root\build\bin\Release\glide2x.dll" $out
Copy-Item "$root\build\bin\Release\U9Revival.exe" $out
Copy-Item "$root\build\bin\Release\u9revival_boot.dll" $out
Copy-Item "$root\third_party\hbaoplus\GFSDK_SSAO_D3D11.win32.dll" $out
Copy-Item "$root\dist\u9revival.ini" $out
Copy-Item "$root\dist\README.md" $out
New-Item -ItemType Directory -Force "$out\u9revival\patch-1.19h" | Out-Null
Copy-Item "$root\third_party\u9patch-1.19h\*" "$out\u9revival\patch-1.19h" -Recurse
Copy-Item "$root\third_party\hbaoplus\LICENSE.txt" "$out\licenses\HBAO+_LICENSE.txt"
Copy-Item "$root\third_party\xegtao\LICENSE.txt" "$out\licenses\XeGTAO_LICENSE.txt"
Copy-Item "$root\third_party\minhook\LICENSE.txt" "$out\licenses\MinHook_LICENSE.txt"
Copy-Item "$root\third_party\imgui\LICENSE.txt" "$out\licenses\DearImGui_LICENSE.txt"
$zip = Join-Path $root 'build\package\U9Revival.zip'
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path $out -DestinationPath $zip
Get-ChildItem $out -Recurse -File | ForEach-Object { '{0,10:N0}  {1}' -f $_.Length, $_.FullName.Substring($out.Length + 1) }
"package: $zip"
