# One measured, unattended run of the GTA SA port, summed up in a few lines, for comparing settings and builds:
#   .\Measure-Port.ps1 -Name aot
#   .\Measure-Port.ps1 -Name 'no aot' -Set 'PS2X_VU1_ENGINE=trace'
#   .\Measure-Port.ps1 -Name lag2 -Set 'PS2X_VU1_ASYNC_VBLANK=lag','PS2X_VU1_ASYNC_LAG_DEPTH=2'
# -Set: environment switches for this run only. The averages skip the first -Skip 5-second windows (loading).
param(
    [Parameter(Mandatory)][string]$Name,
    [string[]]$Set = @(),
    [int]$Seconds = 90,
    [string]$PadScript = 'smoke_play.txt',
    [double]$ShotEvery = 10,
    [int]$Skip = 2
)
$ErrorActionPreference = 'Stop'
$names = @()
foreach ($s in $Set) {
    $k, $v = $s -split '=', 2
    Set-Item "Env:$k" $v
    $names += $k
}
$cores = [Environment]::ProcessorCount
$total0 = (Get-Process | Measure-Object CPU -Sum).Sum
$radeon0 = (Get-Process RadeonSoftware, AMDRSServ -ErrorAction SilentlyContinue | Measure-Object CPU -Sum).Sum
$start = Get-Date
try { $out = powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Test-Port.ps1') -Seconds $Seconds -ShotEvery $ShotEvery -PadScript $PadScript }
finally { $names | ForEach-Object { Remove-Item "Env:$_" -ErrorAction SilentlyContinue } }
$wall = ((Get-Date) - $start).TotalSeconds
$radeon = ((Get-Process RadeonSoftware, AMDRSServ -ErrorAction SilentlyContinue | Measure-Object CPU -Sum).Sum - $radeon0) / $wall * 100

$log = Get-ChildItem (Join-Path $PSScriptRoot 'game\Logs') -Filter 'gta_sa_native_*.stderr.log' |
    Where-Object LastWriteTime -ge $start | Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (-not $log) { throw 'no log from this run' }
$text = Get-Content -LiteralPath $log.FullName
function Get-Values([string]$Pattern) {
    @($text | Select-String -Pattern $Pattern | ForEach-Object { [double]$_.Matches[0].Groups[1].Value })
}
function Get-Average([double[]]$Values) {
    if ($Values.Count -eq 0) { return '-' }
    '{0:N1}' -f ($Values | Measure-Object -Average).Average
}
$fps = Get-Values 'game_fps=([\d.]+)'
$play = @($fps | Select-Object -Skip $Skip)
$n = $play.Count
$behind = @(Get-Values 'picture_behind_ms=([\d.]+)' | Select-Object -Last $n)
$vps = @(Get-Values 'guest_vps=([\d.]+)' | Select-Object -Last $n)
$under = (Get-Values 'audio_underruns=\+(\d+)' | Select-Object -Last $n | Measure-Object -Sum).Sum
$over50 = (Get-Values 'over50=(\d+)' | Select-Object -Skip $Skip | Measure-Object -Sum).Sum
$longest = (Get-Values 'frame_ms .*max=([\d.]+)' | Select-Object -Skip $Skip | Measure-Object -Maximum).Maximum

"== $Name  [$($Set -join ' ')]"
"   fps per 5 s : $($fps -join ' ')"
"   average     : fps $(Get-Average $play) | game speed $(Get-Average $vps) of 60 | picture behind $(Get-Average $behind) ms | frames over 50 ms $over50 | longest $longest ms | sound gaps $under"
"   other load  : Radeon Software {0:N0}% of one core ({1} threads)" -f $radeon, $cores
"   log         : $($log.Name)"
$out | Select-String -Pattern 'missing-target|unhandled|exception|test-shots' | ForEach-Object { "   $($_.Line.Trim())" }
