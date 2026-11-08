# Runs ExportU9.java headless against the U9 Ghidra project and writes TSVs to re\exports\.
param(
    [string]$GhidraDir = 'D:\Tools\ghidra\ghidra_12.2_PUBLIC',
    [string]$ProjectDir = (Join-Path $PSScriptRoot '..\..\re\ghidra'),
    [string]$ProjectName = 'U9',
    [string]$OutDir = (Join-Path $PSScriptRoot '..\..\re\exports')
)
$ErrorActionPreference = 'Stop'
$ProjectDir = [IO.Path]::GetFullPath($ProjectDir)
$OutDir = [IO.Path]::GetFullPath($OutDir)

# The GUI holds U9.lock while the project is open; headless cannot open it then.
if (Test-Path (Join-Path $ProjectDir "$ProjectName.lock")) {
    throw "Ghidra project '$ProjectName' is open in the GUI. Close Ghidra and retry."
}

New-Item -ItemType Directory -Force $OutDir | Out-Null
$log = Join-Path $OutDir 'export.log'
& (Join-Path $GhidraDir 'support\analyzeHeadless.bat') $ProjectDir $ProjectName `
    -process u9.exe -noanalysis -readOnly `
    -scriptPath $PSScriptRoot -postScript ExportU9.java $OutDir *> $log
if ($LASTEXITCODE -ne 0) { throw "analyzeHeadless failed ($LASTEXITCODE), see $log" }

Get-ChildItem $OutDir -Filter *.tsv | ForEach-Object {
    '{0,-15} {1,8} lines' -f $_.Name, ((Get-Content $_.FullName | Measure-Object -Line).Lines - 1)
}
