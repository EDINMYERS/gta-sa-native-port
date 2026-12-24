# Shows places of the game without a player: one or more tour lists (game\Builds\native\padscripts\tour_*.txt), one after the
# other in one run. For long stability runs: -Lists tour_grid,tour_vehicles,tour_extras -Rounds 5 -Stay 10
# Own saves, logs and pictures (test-shots\tour_<time>). At the end: errors, the slowest places, memory from start to end.
param([string[]]$Lists = @('tour_stops'), [int]$Rounds = 1, [double]$Stay = 0, [string]$Pad = 'tour_play.txt', [string]$Exe = '', [string]$Name = 'tour', [hashtable]$More = @{})
$ErrorActionPreference = 'Stop'
$native = Join-Path $PSScriptRoot 'game\Builds\native'; $run = Join-Path $PSScriptRoot 'game\Runtime\run_2026-11-28'
if (-not $Exe) { $Exe = Join-Path $native 'build\Release\gta_sa_native.exe' }
if (Get-CimInstance Win32_Process -Filter "Name='gta_sa_native.exe'" | Where-Object ExecutablePath -eq $Exe) { throw 'the game is already running: close it first' }
$out = Join-Path $PSScriptRoot ('test-shots\{0}_{1:yyyy-MM-dd_HH-mm-ss}' -f $Name, (Get-Date)); $saves = Join-Path $PSScriptRoot "test-saves-$Name"
New-Item -ItemType Directory -Force $out, $saves | Out-Null
$ic = [Globalization.CultureInfo]::InvariantCulture; $total = 90.0
$stops = foreach ($r in 1..$Rounds) { foreach ($l in ($Lists -split ',')) { foreach ($line in Get-Content (Join-Path $native "padscripts\$l.txt")) {
    if ($line -notmatch '^\s*([\d.]+)(\s.+)$') { continue }
    $sec = [double]::Parse($Matches[1], $ic); $rest = $Matches[2]; if ($Stay -gt 0 -and -not $line.Contains('|')) { $sec = $Stay }
    $total += $sec + 9; $sec.ToString($ic) + $rest
} } }
$stops | Set-Content "$out\list.txt" -Encoding ascii
$set = @{ PS2X_GTA_TOUR = "$out\list.txt"; PS2X_GTA_TOUR_QUIT = '1'; PS2X_MC0_DIR = $saves; PS2X_PAD_SCRIPT_ONLY = '1'; PS2X_GTA_PLAY_MOVIES = '0'; PS2X_PAD_SCRIPT = "$native\padscripts\$Pad" }
foreach ($k in $More.Keys) { $set[$k] = $More[$k] }
foreach ($k in $set.Keys) { Set-Item "Env:$k" $set[$k] }
$begin = Get-Date
"{0:HH:mm:ss} {1} stops, at most {2:N0} minutes" -f $begin, @($stops).Count, ($total / 60)
try { $p = Start-Process powershell -WindowStyle Hidden -PassThru -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$native\Start-GtaSaNative.ps1`" -Exe `"$Exe`" -LogDir `"$out`" -TimeoutSec $([int]$total)" }
finally { foreach ($k in $set.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue } }
$memory = @()
while (-not $p.HasExited) {
    Start-Sleep 5
    $g = Get-CimInstance Win32_Process -Filter "ParentProcessId=$($p.Id) AND Name='gta_sa_native.exe'"
    if ($g) { $memory += '{0:N0}s {1:N0} MB private, {2:N0} MB in use, {3} handles, {4} threads' -f ((Get-Date) - $begin).TotalSeconds, ($g.PrivatePageCount / 1MB), ($g.WorkingSetSize / 1MB), $g.HandleCount, $g.ThreadCount }
    # Frozen: the game thread at the same place, with nothing sent to the graphics chip, in 12 reports in a row (some 24 s).
    $log = Get-ChildItem $out -Filter '*.stdout.log' | Select-Object -First 1
    $ticks = if ($log) { @(Get-Content -LiteralPath $log.FullName -Tail 60 | Select-String '^\[run:tick\] tick=\d+ (pc=\S+ ra=\S+).* (dma=\d+ gif=\d+)' | Select-Object -Last 12 | ForEach-Object { $_.Matches[0].Groups[1].Value + ' ' + $_.Matches[0].Groups[2].Value }) }
    if ($g -and $ticks.Count -eq 12 -and @($ticks | Sort-Object -Unique).Count -eq 1) {
        "FROZEN after {0:N0} s at {1}: closed" -f ((Get-Date) - $begin).TotalSeconds, $ticks[0]
        Stop-Process -Id $g.ProcessId -Force; $p.WaitForExit(20000) | Out-Null; break
    }
}
$memory | Set-Content "$out\memory.txt"
$logs = Get-ChildItem $out -Filter '*.log'
$tour = @($logs | Where-Object Name -like '*stderr*' | Get-Content | Where-Object { $_ -like '`[tour`]*' }); $tour | Set-Content "$out\tour.txt"
$seen = @($tour | Select-String '^\[tour\] stop .*? ''(.*?)''.* fps=([\d.]+) worst=(\d+)ms load=([\d.]+)s(.*)$')
"{0:N1} minutes, {1} of {2} stops seen, exit code {3}" -f ((Get-Date) - $begin).TotalMinutes, $seen.Count, @($stops).Count, $p.ExitCode
if ($seen) {
    $fps = @($seen | ForEach-Object { [double]::Parse($_.Matches[0].Groups[2].Value, $ic) } | Sort-Object)
    "fps: middle {0}, lowest {1}; still loading at {2} stops" -f $fps[[int][Math]::Floor($fps.Count / 2)], $fps[0], @($seen | Where-Object Line -match 'still-loading').Count
    $seen | Sort-Object { [double]::Parse($_.Matches[0].Groups[2].Value, $ic) } | Select-Object -First 6 | ForEach-Object { '  {0} fps, longest frame {1} ms, loaded in {2} s: {3}' -f $_.Matches[0].Groups[2].Value, $_.Matches[0].Groups[3].Value, $_.Matches[0].Groups[4].Value, $_.Matches[0].Groups[1].Value }
}
'errors:'
$logs | ForEach-Object { Select-String -LiteralPath $_.FullName -Pattern 'missing-target|unhandled|exception|request failed|incomplete|not implemented|budget\]|reserved|cannot|abort' } |
    ForEach-Object { $_.Line -replace '0x[0-9A-Fa-f]+', '0xN' -replace '\d+', 'N' } | Group-Object | Sort-Object Count -Descending | Select-Object -First 12 | ForEach-Object { '{0,5} {1}' -f $_.Count, $_.Name.Substring(0, [Math]::Min(170, $_.Name.Length)) }
'memory: ' + ((@($memory)[0, [int]($memory.Count / 4), [int]($memory.Count / 2), [int](3 * $memory.Count / 4), -1]) -join ' | ')
# Only the pictures of this run's own places: another tour may be running beside it.
$own = @{}; foreach ($s in $stops) { if ($s -match '^(?:\s*\S+){7}\s+\S+\s+([^|]+?)\s*(\||$)') { $own[($Matches[1].ToLower() -replace '[^a-z0-9]+', '_').Trim('_')] = 1 } }
Get-ChildItem $run -Filter 'shot_tour_*.png' -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -ge $begin -and $own[($_.BaseName -replace '^shot_tour_\d+_').Trim('_')] } | Move-Item -Destination $out -Force
"pictures, logs: $out"
