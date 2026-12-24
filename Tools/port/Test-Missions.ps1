# Starts every mission of the game once, unattended (PS2X_GTA_MISSIONS, see game\Builds\native\gta_sa_tour.inc): shows code that no
# other test reaches. A mission that ends the game or hangs is noted, and the next start goes on with the one after it.
# -Copies games run side by side, each with its own saves and logs (3 = about 17 minutes for all missions on 8 cores).
# -Car <model>: the player arrives in this vehicle. Missions 36 and 132 (race, courier) stop the game without one, as on the PS2.
# Pictures and report.txt: test-shots\missions_<time>. Two-player missions (135-139) get a second controller that moves and shoots.
param([int]$First = 11, [int]$Last = 150, [double]$Seconds = 22, [int]$Copies = 3, [string]$Out = '', [string]$Exe = '', [int]$Copy = 0, [int]$Car = 0)
$ErrorActionPreference = 'Stop'
$native = Join-Path $PSScriptRoot 'game\Builds\native'; $run = Join-Path $PSScriptRoot 'game\Runtime\run_2026-11-28'
if (-not $Exe) { $Exe = Join-Path $native 'build\Release\gta_sa_native.exe' }
$shots = if ($Out) { $Out } else { Join-Path $PSScriptRoot ('test-shots\missions_{0:yyyy-MM-dd_HH-mm}' -f (Get-Date)) }
New-Item -ItemType Directory -Force $shots | Out-Null

if ($Copy -eq 0) { # the supervisor: deals the missions out, waits, puts the reports together
    if (Get-CimInstance Win32_Process -Filter "Name='gta_sa_native.exe'" | Where-Object ExecutablePath -eq $Exe) { throw 'the game is already running: close it first' }
    $count = $Last - $First + 1; $Copies = [Math]::Max(1, [Math]::Min($Copies, $count)); $from = $First
    $jobs = foreach ($c in 1..$Copies) {
        $to = $First + [int][Math]::Floor($count * $c / $Copies) - 1
        Start-Process powershell -WindowStyle Hidden -PassThru -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -File "{0}" -First {1} -Last {2} -Seconds {3} -Out "{4}" -Exe "{5}" -Copy {6} -Car {7}' -f $PSCommandPath, $from, $to, $Seconds.ToString([Globalization.CultureInfo]::InvariantCulture), $shots, $Exe, $c, $Car)
        $from = $to + 1
    }
    $jobs | ForEach-Object { $_.WaitForExit() }
    $all = 1..$Copies | ForEach-Object { Get-Content (Join-Path $shots "report_$_.txt") -ErrorAction SilentlyContinue }
    $all | Set-Content (Join-Path $shots 'report.txt') -Encoding utf8
    $started = @($all | Select-String '^\[missions\] start (\d+)' | ForEach-Object { $_.Matches[0].Groups[1].Value } | Sort-Object -Unique).Count
    "$started of $count missions started"
    $all | Select-String -NotMatch '^\[missions\] (start|seen)' | ForEach-Object Line
    "pictures and report in $shots"
    return
}

$report = Join-Path $shots "report_$Copy.txt"; $logs = Join-Path $shots "logs_$Copy"; $saves = Join-Path $PSScriptRoot "test-saves-missions$Copy"
New-Item -ItemType Directory -Force $logs, $saves | Out-Null
$pad = Join-Path $shots "pad1_$Copy.txt"; $pad2 = Join-Path $shots "pad2_$Copy.txt"
0..2200 | ForEach-Object { '{0} 0.15 CROSS' -f (4 + 4 * $_) } | Set-Content $pad -Encoding ascii # skips cutscenes
0..2200 | ForEach-Object { '{0} 1.5 LY=0' -f (4 + 4 * $_); '{0} 0.3 CIRCLE' -f (6 + 4 * $_) } | Set-Content $pad2 -Encoding ascii
$env:PS2X_MC0_DIR = $saves; $env:PS2X_PAD_SCRIPT_ONLY = '1'; $env:PS2X_GTA_PLAY_MOVIES = '0'; $env:PS2X_PAD_SCRIPT = $pad; $env:PS2X_PAD2_SCRIPT = $pad2
if ($Car -gt 0) { $env:PS2X_GTA_MISSIONS_CAR = "$Car" } else { Remove-Item Env:PS2X_GTA_MISSIONS_CAR -ErrorAction SilentlyContinue }
$limit = [Math]::Max(150, 5 * $Seconds) # nothing new for this long = it hangs
$n = $First
while ($n -le $Last) {
    $env:PS2X_GTA_MISSIONS = '{0}-{1}:{2}' -f $n, $Last, $Seconds.ToString([Globalization.CultureInfo]::InvariantCulture)
    $begin = Get-Date
    $host_ = Start-Process powershell -WindowStyle Hidden -PassThru -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$native\Start-GtaSaNative.ps1`" -Exe `"$Exe`" -LogDir `"$logs`" -TimeoutSec 5400"
    $log = $null; $seen = 0; $change = Get-Date; $hung = $false
    while (-not $host_.HasExited) {
        Start-Sleep 3
        if (-not $log) { $log = Get-ChildItem $logs -Filter '*.stderr.log' | Where-Object LastWriteTime -ge $begin | Sort-Object LastWriteTime | Select-Object -Last 1; continue }
        $now = @(Select-String -LiteralPath $log.FullName -Pattern '^\[missions\]').Count
        if ($now -ne $seen) { $seen = $now; $change = Get-Date } elseif (((Get-Date) - $change).TotalSeconds -gt $limit) { $hung = $true }
        if ($hung -or (Select-String -LiteralPath $log.FullName -Pattern '^\[missions\] (done|stopped)' -Quiet)) {
            Get-CimInstance Win32_Process -Filter "ParentProcessId=$($host_.Id) AND Name='gta_sa_native.exe'" | ForEach-Object { Stop-Process -Id $_.ProcessId -Force }
            $host_.WaitForExit(20000) | Out-Null; break
        }
    }
    $lines = if ($log) { Get-Content -LiteralPath $log.FullName } else { @() }
    $lines | Select-String '^\[missions\]|missing-target|unhandled|exception|request failed|\[gs-gpu\] incomplete|not implemented' | ForEach-Object Line | Add-Content $report
    $reached = $lines | Select-String '^\[missions\] start (\d+)' | ForEach-Object { [int]$_.Matches[0].Groups[1].Value } | Select-Object -Last 1
    if ($lines | Select-String '^\[missions\] done') { break }
    if ($null -eq $reached) { Add-Content $report "NO MISSION STARTED (from $n), $($log.Name)"; break }
    Add-Content $report ('{0} at mission {1}, logs_{2}\{3}' -f $(if ($hung) { 'HUNG' } else { 'ENDED' }), $reached, $Copy, $log.Name)
    $n = $reached + 1
}
Get-ChildItem $run -Filter 'shot_mission_*.png' -ErrorAction SilentlyContinue |
    Where-Object { $k = [int]($_.BaseName -replace '\D'); $k -ge $First -and $k -le $Last } | Move-Item -Destination $shots -Force
