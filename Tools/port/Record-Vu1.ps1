# Records the 3D geometry programs (VU1 microcode) the game runs, for ps2x_vu1_aot. One run in -Every is kept, so the
# recording covers the whole session (cutscene, on foot, driving) and not just its first seconds.
# The output is made from the game's own code: keep it out of public repositories.
param([int]$Seconds = 140, [int]$Every = 499, [int]$Max = 6000, [string]$PadScript = 'smoke_play.txt', [string]$Name = 'drive')
$ErrorActionPreference = 'Stop'
$dir = Join-Path $PSScriptRoot "game\Logs\vu1cap\$Name"
if (Test-Path "$dir\vu1_capture.bin") { throw "$dir already holds a recording: choose another -Name" }
$env:PS2X_VU1_CAPTURE = $dir; $env:PS2X_VU1_CAPTURE_EVERY = "$Every"; $env:PS2X_VU1_CAPTURE_MAX = "$Max"
try { powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Test-Port.ps1') -Seconds $Seconds -ShotEvery 20 -PadScript $PadScript }
finally { Remove-Item Env:PS2X_VU1_CAPTURE, Env:PS2X_VU1_CAPTURE_EVERY, Env:PS2X_VU1_CAPTURE_MAX -ErrorAction SilentlyContinue }
Get-ChildItem $dir | ForEach-Object { '{0}: {1:N0} MB' -f $_.Name, ($_.Length / 1MB) }
