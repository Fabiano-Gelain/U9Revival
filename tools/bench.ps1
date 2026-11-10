# Unattended benchmark run ([Debug] Benchmark=1, see src/glide2x/bench.cpp).
# Usage: tools\bench.ps1 -Label base [-Set 'World.DrawDistance=0','Performance.LightingBudget=0']
#        [-Options 'Performance.MaxMeshesPerFrame=8'] (game Options.ini, same Section.Key=Value form)
# The game starts from a fixed savegame snapshot (<game>\u9r_bench_save, taken from the current
# savegame on first use); the player's savegame folder is moved aside and always put back. The INI
# is restored afterwards. Results go to re\bench\<Label>\ (u9r_frames.csv, u9r_samples.csv, log).
param([Parameter(Mandatory)][string]$Label,
      [string[]]$Set = @(),
      [string[]]$Options = @(),
      [switch]$Video,  # Also record the screen (ffmpeg ddagrab) to <results>\capture.mp4; froze the game for 77-124 s once per run (RE_NOTES M7).
      [ValidateSet('cuts', 'walk')][string]$Route = 'cuts',  # walk: run forward 30 s, turn, run back; screenshots every 2 s.
      [string]$Snapshot = 'u9r_bench_save',  # <game>\<name>; taken from the current savegame when missing.
      [string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\Ultima IX',
      [int]$TimeoutSec = 300)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (Get-Process u9 -ErrorAction SilentlyContinue) { throw 'u9.exe is running' }

$save = Join-Path $Game 'savegame'
$snapshot = Join-Path $Game $Snapshot
$userSave = Join-Path $Game 'u9r_user_save'
$ini = Join-Path $Game 'u9remaster.ini'
$iniBackup = Join-Path $Game 'u9remaster.ini.bench'
$opt = Join-Path $Game 'Options.ini'
$optBackup = Join-Path $Game 'Options.ini.bench'
if (Test-Path $optBackup) { throw "$optBackup exists: a previous run did not restore Options.ini; check it first" }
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
Copy-Item $opt $optBackup -Force
Move-Item $save $userSave
try {
  Copy-Item $snapshot $save -Recurse
  $lines = Get-Content $ini
  $lines = Set-IniValue $lines 'Debug' 'Benchmark' $(if ($Route -eq 'walk') { '2' } else { '1' })
  foreach ($s in $Set) {
    if ($s -notmatch '^(\w+)\.(\w+)=(.*)$') { throw "bad -Set '$s' (Section.Key=Value)" }
    $lines = Set-IniValue $lines $Matches[1] $Matches[2] $Matches[3]
  }
  $lines | Set-Content $ini -Encoding ascii
  if ($Options.Count) {
    $olines = Get-Content $opt
    foreach ($s in $Options) {
      if ($s -notmatch '^(\w+)\.(\w+)=(.*)$') { throw "bad -Options '$s' (Section.Key=Value)" }
      $olines = Set-IniValue $olines $Matches[1] $Matches[2] $Matches[3]
    }
    $olines | Set-Content $opt -Encoding ascii
  }
  Remove-Item (Join-Path $Game 'u9r_frames.csv'), (Join-Path $Game 'u9r_samples.csv'), (Join-Path $Game 'u9r_pops.csv') -ErrorAction SilentlyContinue
  $out = Join-Path $root "re\bench\$Label"
  New-Item -ItemType Directory -Force $out | Out-Null
  $rec = $null
  if ($Video) {
    # Desktop Duplication at 60 fps straight into NVENC; 'q' on stdin finalizes the file.
    $psi = [System.Diagnostics.ProcessStartInfo]::new((Get-Command ffmpeg).Source)
    $psi.Arguments = "-hide_banner -loglevel error -y -f lavfi -i ddagrab=framerate=60 -vf hwdownload,format=bgra -c:v libx264 -preset ultrafast -crf 18 `"$(Join-Path $out 'capture.mp4')`""
    $psi.UseShellExecute = $false
    $psi.RedirectStandardInput = $true
    $psi.CreateNoWindow = $true
    $rec = [System.Diagnostics.Process]::Start($psi)
  }
  $shots = Join-Path $Game 'u9r_shots'
  $shotsBefore = @(if (Test-Path $shots) { Get-ChildItem $shots -File | ForEach-Object Name })
  $t0 = Get-Date
  $p = Start-Process (Join-Path $Game 'u9.exe') -WorkingDirectory $Game -PassThru
  if (-not $p.WaitForExit($TimeoutSec * 1000)) {
    Stop-Process -Id $p.Id -Force
    "timeout after $TimeoutSec s: u9.exe killed"
  }
  "run took {0:n0} s" -f ((Get-Date) - $t0).TotalSeconds
  if ($rec) {
    $rec.StandardInput.Write('q')
    $rec.StandardInput.Close()
    if (-not $rec.WaitForExit(30000)) { $rec.Kill(); 'ffmpeg killed: capture.mp4 may be truncated' }
    "video -> $(Join-Path $out 'capture.mp4')"
  }
  foreach ($f in 'u9r_frames.csv', 'u9r_samples.csv', 'u9r_pops.csv', 'u9remaster.log') {
    if (Test-Path (Join-Path $Game $f)) { Copy-Item (Join-Path $Game $f) $out -Force }
  }
  if (Test-Path $shots) {
    $new = Get-ChildItem $shots -File | Where-Object { $shotsBefore -notcontains $_.Name }
    if ($new) {
      New-Item -ItemType Directory -Force (Join-Path $out 'shots') | Out-Null
      $new | Move-Item -Destination (Join-Path $out 'shots')
      "$(@($new).Count) screenshots -> $(Join-Path $out 'shots')"
    }
  }
  "results -> $out"
} finally {
  if (Get-Process u9 -ErrorAction SilentlyContinue) { Stop-Process -Name u9 -Force; Start-Sleep -Milliseconds 500 }
  Remove-Item $save -Recurse -Force
  Move-Item $userSave $save
  Copy-Item $iniBackup $ini -Force
  Remove-Item $iniBackup
  Copy-Item $optBackup $opt -Force
  Remove-Item $optBackup
}
