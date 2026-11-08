# Decompiles the functions containing the given addresses into re\exports\decomp.c (headless).
# Usage: tools\ghidra\decompile.ps1 -Addresses 0x49e7d0,0x498780
param([Parameter(Mandatory)][string[]]$Addresses,
      [string]$GhidraDir = 'D:\Tools\ghidra\ghidra_12.2_PUBLIC',
      [string]$Out)
$ErrorActionPreference = 'Stop'
# Windows PowerShell 5.1 leaves $PSScriptRoot empty inside param() defaults.
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Out) { $Out = Join-Path $root '..\..\re\exports\decomp.c' }
$Out = [IO.Path]::GetFullPath($Out)
$proj = [IO.Path]::GetFullPath((Join-Path $root '..\..\re\ghidra'))
if (Test-Path (Join-Path $proj 'U9.lock')) { throw "Ghidra project is open in the GUI. Close Ghidra and retry." }
& (Join-Path $GhidraDir 'support\analyzeHeadless.bat') $proj U9 -process u9.exe -noanalysis -readOnly `
    -scriptPath $root -postScript Decompile.java $Out @Addresses *> "$Out.log"
if ($LASTEXITCODE -ne 0) { throw "analyzeHeadless failed ($LASTEXITCODE), see $Out.log" }
"{0} lines -> {1}" -f (Get-Content $Out | Measure-Object -Line).Lines, $Out
