# Unattended test of the GTA SA port: starts it through its own launcher, takes screenshots, stops it after -Seconds,
# then counts errors in the log. Test saves go to port\test-saves, never to Documents.
#   -Movies      play the boot movies (default: skip them, to reach the game sooner)
#   -PadScript   scripted controls from game\Builds\native\padscripts (default smoke_play.txt; '' = none)
param(
    [int]$Seconds = 60,
    [switch]$Movies,
    [string]$PadScript = 'smoke_play.txt',
    [double]$ShotEvery = 5,
    [ValidateSet('gpu','cpu')][string]$GsBackend = 'gpu'
)
$ErrorActionPreference = 'Stop'
$native = Join-Path $PSScriptRoot 'game\Builds\native'
$run = Join-Path $PSScriptRoot 'game\Runtime\run_2026-11-28'
$saves = Join-Path $PSScriptRoot 'test-saves'
New-Item -ItemType Directory -Force $saves | Out-Null
if (Get-Process gta_sa_native -ErrorAction SilentlyContinue) { throw 'the game is already running: close it first' }

$start = Get-Date
$env:PS2X_MC0_DIR = $saves
$env:PS2X_PAD_SCRIPT_ONLY = '1' # the PC stays usable: the test does not take the mouse, and real input does not disturb it
$env:PS2X_SCREENSHOT_EVERY = "$ShotEvery"
$env:PS2X_GTA_PLAY_MOVIES = if ($Movies) { '1' } else { '0' }
if ($PadScript) { $env:PS2X_PAD_SCRIPT = Join-Path $native "padscripts\$PadScript" }
try { powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $native 'Start-GtaSaNative.ps1') -TimeoutSec $Seconds -GsBackend $GsBackend | Select-String 'Exit code|Run time|No exact|error|unhandled|missing' | ForEach-Object { $_.Line } }
finally { Remove-Item Env:PS2X_MC0_DIR, Env:PS2X_PAD_SCRIPT_ONLY, Env:PS2X_SCREENSHOT_EVERY, Env:PS2X_GTA_PLAY_MOVIES, Env:PS2X_PAD_SCRIPT -ErrorAction SilentlyContinue }

$logs = Get-ChildItem (Join-Path $PSScriptRoot 'game\Logs') -Filter 'gta_sa_native_*.log' | Where-Object LastWriteTime -ge $start
"logs: " + ($logs.Name -join ', ')
'--- error lines, grouped:'
$logs | ForEach-Object { Select-String -LiteralPath $_.FullName -Pattern 'error|exception|missing-target|unhandled|failed|abort' } |
    ForEach-Object { ($_.Line -replace '0x[0-9A-Fa-f]+', '0xN' -replace '\d+', 'N') } | Group-Object | Sort-Object Count -Descending |
    Select-Object -First 15 | ForEach-Object { '{0,5} {1}' -f $_.Count, $_.Name.Substring(0, [Math]::Min(170, $_.Name.Length)) }
'--- speed:'
$logs | ForEach-Object { Select-String -LiteralPath $_.FullName -Pattern 'game_fps|guest_vps' } | Select-Object -Last 4 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(260, $_.Line.Length)) }
'--- screenshots (moved to test-shots, one folder per run):'
$shots = Join-Path $PSScriptRoot ("test-shots\{0:yyyy-MM-dd_HH-mm-ss}_$GsBackend" -f $start)
$new = Get-ChildItem $run -Filter 'shot_*.png' -ErrorAction SilentlyContinue | Where-Object LastWriteTime -ge $start
if ($new) { New-Item -ItemType Directory -Force $shots | Out-Null; $new | Move-Item -Destination $shots; "$(@($new).Count) in $shots" } else { 'none' }
