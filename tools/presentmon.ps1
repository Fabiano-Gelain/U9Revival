# Captures u9.exe frame/display timing with PresentMon into re\exports\pm_<Label>.csv.
# Needs an elevated PowerShell (ETW). Start this first, then the game; recording starts after -Delay.
param([Parameter(Mandatory)][string]$Label,
      [int]$Delay = 15,
      [int]$Seconds = 15,
      [string]$PresentMon = 'D:\Tools\PresentMon\PresentMon.exe')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$out = Join-Path $root "re\exports\pm_$Label.csv"
New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
"Waiting for u9.exe; recording starts $Delay s after launch of this script and lasts $Seconds s -> $out"
& $PresentMon --process_name u9.exe --output_file $out --delay $Delay --timed $Seconds --terminate_after_timed
"done: $out"
