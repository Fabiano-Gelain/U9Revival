# Unattended benchmark run ([Debug] Benchmark=1, see src/glide2x/bench.cpp).
# Usage: tools\bench.ps1 -Label base [-Set 'World.DrawDistance=0','Performance.LightingBudget=0']
# The game starts from a fixed savegame snapshot (<game>\u9r_bench_save, taken from the current
# savegame on first use); the player's savegame folder is moved aside and always put back. The INI
# is restored afterwards. Results go to re\bench\<Label>\ (u9r_frames.csv, u9r_samples.csv, log).
param([Parameter(Mandatory)][string]$Label,
      [string[]]$Set = @(),
      [string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\Ultima IX',
      [int]$TimeoutSec = 300)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (Get-Process u9 -ErrorAction SilentlyContinue) { throw 'u9.exe is running' }

$save = Join-Path $Game 'savegame'
$snapshot = Join-Path $Game 'u9r_bench_save'
$userSave = Join-Path $Game 'u9r_user_save'
$ini = Join-Path $Game 'u9remaster.ini'
$iniBackup = Join-Path $Game 'u9remaster.ini.bench'
if (Test-Path $userSave) { throw "$userSave exists: a previous run did not restore the player's savegame; check it first" }
if (-not (Test-Path $snapshot)) {
  Copy-Item $save $snapshot -Recurse
  "snapshot taken from current savegame -> $snapshot"
}

function Set-IniValue([string[]]$lines, [string]$section, [string]$key, [string]$value) {
  $out = [System.Collections.Generic.List[string]]::new()
  $in = $false; $done = $false
  foreach ($l in $lines) {
    if ($l -match '^\s*\[(.+)\]\s*$') {
      if ($in -and -not $done) { $out.Add("$key=$value"); $done = $true }
      $in = $Matches[1] -eq $section
    } elseif ($in -and $l -match "^\s*$([regex]::Escape($key))\s*=") {
      $out.Add("$key=$value"); $done = $true; continue
    }
    $out.Add($l)
  }
  if (-not $done) { if (-not $in) { $out.Add("[$section]") }; $out.Add("$key=$value") }
  return $out.ToArray()
}

Copy-Item $ini $iniBackup -Force
Move-Item $save $userSave
try {
  Copy-Item $snapshot $save -Recurse
  $lines = Get-Content $ini
  $lines = Set-IniValue $lines 'Debug' 'Benchmark' '1'
  foreach ($s in $Set) {
    if ($s -notmatch '^(\w+)\.(\w+)=(.*)$') { throw "bad -Set '$s' (Section.Key=Value)" }
    $lines = Set-IniValue $lines $Matches[1] $Matches[2] $Matches[3]
  }
  $lines | Set-Content $ini -Encoding ascii
  Remove-Item (Join-Path $Game 'u9r_frames.csv'), (Join-Path $Game 'u9r_samples.csv') -ErrorAction SilentlyContinue
  $t0 = Get-Date
  $p = Start-Process (Join-Path $Game 'u9.exe') -WorkingDirectory $Game -PassThru
  if (-not $p.WaitForExit($TimeoutSec * 1000)) {
    Stop-Process -Id $p.Id -Force
    "timeout after $TimeoutSec s: u9.exe killed"
  }
  "run took {0:n0} s" -f ((Get-Date) - $t0).TotalSeconds
  $out = Join-Path $root "re\bench\$Label"
  New-Item -ItemType Directory -Force $out | Out-Null
  foreach ($f in 'u9r_frames.csv', 'u9r_samples.csv', 'u9remaster.log') {
    if (Test-Path (Join-Path $Game $f)) { Copy-Item (Join-Path $Game $f) $out -Force }
  }
  "results -> $out"
} finally {
  if (Get-Process u9 -ErrorAction SilentlyContinue) { Stop-Process -Name u9 -Force; Start-Sleep -Milliseconds 500 }
  Remove-Item $save -Recurse -Force
  Move-Item $userSave $save
  Copy-Item $iniBackup $ini -Force
  Remove-Item $iniBackup
}
