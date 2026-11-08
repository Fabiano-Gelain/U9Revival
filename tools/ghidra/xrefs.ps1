# Lists references to the given addresses into re\exports\xrefs.tsv (headless).
# Usage: tools\ghidra\xrefs.ps1 -Addresses 0x98f678
param([Parameter(Mandatory)][string[]]$Addresses,
      [string]$GhidraDir = 'D:\Tools\ghidra\ghidra_12.2_PUBLIC',
      [string]$Out)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Out) { $Out = Join-Path $root '..\..\re\exports\xrefs.tsv' }
$Out = [IO.Path]::GetFullPath($Out)
$proj = [IO.Path]::GetFullPath((Join-Path $root '..\..\re\ghidra'))
if (Test-Path (Join-Path $proj 'U9.lock')) { throw "Ghidra project is open in the GUI. Close Ghidra and retry." }
& (Join-Path $GhidraDir 'support\analyzeHeadless.bat') $proj U9 -process u9.exe -noanalysis -readOnly `
    -scriptPath $root -postScript Xrefs.java $Out @Addresses *> "$Out.log"
if ($LASTEXITCODE -ne 0) { throw "analyzeHeadless failed ($LASTEXITCODE), see $Out.log" }
Get-Content $Out
