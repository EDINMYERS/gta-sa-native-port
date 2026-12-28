# Compiles gta_sa_native with Ninja and leaves the PC usable meanwhile. Finished files are kept, so it can be stopped and started
# again. Build-FromIso.ps1 step 10 calls it; Install.ps1 calls it earlier with -RuntimeOnly.
#
# How long each part takes and how much memory it needs is known, because every player has the same disc: compile_costs.txt. The parts
# are compiled in rounds of about a minute, the slowest first and small ones beside them. Before each round it looks again how much
# memory is free and whether the player wants more of the PC, and takes only as many at a time as fit in, even if the largest ones
# meet. If the memory gets short in the middle of a round, the round is stopped and goes on with half as many.
param(
    [Parameter(Mandatory)][string]$Native,   # Builds\native
    [Parameter(Mandatory)][string]$Runtime,  # checkout of the branch runtime
    [Parameter(Mandatory)][string]$Vs,       # Visual Studio folder
    [Parameter(Mandatory)][string]$LogDir,
    [string]$Vu1Aot = '',                    # folder with the pre-compiled 3D code; empty = none
    [int]$RoundSeconds = 45,
    [switch]$RuntimeOnly                     # only what needs nothing from the disc: while that is still being translated
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'CompilerEnv.ps1')
. (Join-Path $PSScriptRoot 'Status.ps1')
if ($RuntimeOnly) { $env:GTA_STATUS = ''; Clear-ForeignSettings }
$build = Join-Path $Native 'build'
$exe = Join-Path $build 'Release\gta_sa_native.exe'
$ninja = Join-Path $Vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
$byHand = 600.0 # MB for a file that was written by hand
$small = 200.0  # MB for a small part
$short = [Math]::Max(500, [Math]::Min(1500, (Get-AllMemory) * 0.045)) # MB: less must not be left for everything else
$most = 64 # at a time; less after the memory got short
function Get-Jobs([int]$threads) { # for files that were written by hand
    return [int][Math]::Max(1, [Math]::Min([Math]::Floor((Get-CompilerMemory $LogDir) / $byHand), [Math]::Min($threads, $most)))
}
New-Item -ItemType Directory -Force $LogDir | Out-Null
$threads = Limit-Processor $LogDir
Enter-CompilerEnv $Vs

# One at a time in this folder: after a crash of the setup the first one can still be at work.
[void][IO.Directory]::CreateDirectory($build)
$lock = $null
foreach ($try in 1..600) {
    try { $lock = [IO.File]::Open("$build\compile.lock", 'OpenOrCreate', 'ReadWrite', 'None'); break } catch { }
    if ($try -eq 3) { Set-GtaStatus 'Waiting: another compile is still running in this folder' }
    Start-Sleep 1
}
if (-not $lock) { throw 'Another compile is still running in this folder. Restart the PC, then start this again.' }

# Returns ok, failed, or memory: it was stopped because the memory got short. $weights: object file -> what it counts in the progress.
$weights = @{}; $script:done = 0.0; $script:all = 0.0
function Invoke-Ninja([int]$parallel, [string]$targets, [string]$log, [string]$what) {
    # Started directly: through cmd the list of parts would be too long (it stops at 8,191 characters).
    $p = Start-Process $ninja -ArgumentList "-C `"$build`" -f build-Release.ninja -j $parallel -k 20 $targets" -NoNewWindow -PassThru `
        -RedirectStandardOutput $log -RedirectStandardError "$log.err"
    $null = $p.Handle
    $read = 0L; $rest = ''; $low = 0; $counted = @{}
    do {
        $ended = $p.WaitForExit(1000)
        $stream = [IO.File]::Open($log, 'Open', 'Read', 'ReadWrite')
        try { [void]$stream.Seek($read, 'Begin'); $text = $rest + (New-Object IO.StreamReader $stream).ReadToEnd(); $read = $stream.Length } finally { $stream.Dispose() }
        $lines = $text -split '\r?\n'
        $rest = $lines[-1]
        $last = $null
        foreach ($line in $lines) {
            if ($line -match '^\[(\d+)/(\d+)\] (?:Building CXX object (\S+)|(Linking CXX executable))?') {
                $last = [int]$Matches[1], [int]$Matches[2]
                $object = $Matches[3] -replace '\\', '/'
                if ($object -and $weights.ContainsKey($object)) { $counted[$object] = $weights[$object]; $script:done += $weights[$object]; $weights.Remove($object) }
            } elseif ($line -match '^FAILED: (?:\[\S+\] )?(\S+\.obj)') { # the line before counted it as finished
                $object = $Matches[1] -replace '\\', '/'
                if ($counted.ContainsKey($object)) { $weights[$object] = $counted[$object]; $script:done -= $counted[$object]; $counted.Remove($object) }
            }
        }
        if ($script:all -gt 0) {
            Write-Progress $what -PercentComplete ([Math]::Min(100, 100 * $script:done / $script:all))
            if ($last -and $last[0] -ge $last[1] - 1 -and $targets -eq 'gta_sa_native') { Set-GtaProgress 'link' } else { Set-GtaProgress 'compile' ($script:done / $script:all) }
        } elseif ($last) { Write-Progress $what "$($last[0]) of $($last[1])" -PercentComplete (100 * $last[0] / $last[1]) }
        if ($ended -or $parallel -eq 1) { continue }
        $low = if ((Get-FreeMemory) -lt $short) { $low + 1 } else { 0 }
        if ($low -ge 3) {
            $ErrorActionPreference = 'Continue' # taskkill complains about compilers that end by themselves meanwhile
            & "$env:SystemRoot\System32\taskkill.exe" /T /F /PID $p.Id 2>&1 | Out-Null
            $p.WaitForExit()
            return 'memory'
        }
    } until ($ended)
    Write-Progress $what -Completed
    if (-not $p.ExitCode) { return 'ok' }
    Select-String -LiteralPath $log -Pattern 'error|FAILED' | Select-Object -First 5 | ForEach-Object { Write-Host $_.Line }
    return 'failed'
}
# Says in plain words why compiling failed, if the log shows it.
function Stop-WithReason([string]$log) {
    $text = [IO.File]::ReadAllText($log)
    $why = if ($text -match $fullDrive) { Get-FullDrive $build }
    elseif ($text -match '\b(C1060|C1002|C1076|C3859|LNK1102)\b') {
        'The memory of this PC ran out. Close other programs, above all the browser, and start this again: what is finished is kept.'
    } elseif ($text -match 'LNK1104.*gta_sa_native\.exe') { 'The finished program cannot be written. Close the game if it is open, then start this again.' }
    else { 'Compiling failed.' }
    throw "$why`nLog file: $log"
}

try {
    # A new version from a ZIP has the date of its publication. That can be before the last build here, and Ninja would then keep the
    # old result: files with new contents get the date of today.
    if (-not $RuntimeOnly) {
        $sources = Join-Path $build 'sources.txt'
        $known = @(if (Test-Path -LiteralPath $sources) { [IO.File]::ReadAllLines($sources) })
        $now = @(foreach ($file in ([IO.DirectoryInfo]$Native).GetFiles()) {
            $line = '{0} {1}' -f (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA1).Hash, $file.Name
            if ($line -notin $known) { $file.LastWriteTime = Get-Date }
            $line
        })
        [IO.File]::WriteAllLines($sources, [string[]]$now)
    }

    $configureLog = Join-Path $LogDir $(if ($RuntimeOnly) { 'configure-runtime.log' } else { 'configure.log' })
    $options = @('-S', $Native, '-B', $build, '-G', 'Ninja Multi-Config', "-DCMAKE_MAKE_PROGRAM=$ninja", "-DPS2RECOMP_ROOT=$Runtime",
        '-DGTA_TEST_HOOKS=OFF', '-DGTA_AVX2=OFF', '-DGTA_NO_STACK_CHECKS=ON', "-DPS2X_VU1_AOT_DIR=$($Vu1Aot -replace '\\', '/')",
        "-DGTA_RUNTIME_ONLY=$(if ($RuntimeOnly) { 'ON' } else { 'OFF' })")
    $ErrorActionPreference = 'Continue' # Windows PowerShell takes every stderr line of a program for an error
    & cmake @options *> $configureLog
    $failed = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    if ($failed) {
        Get-Content -LiteralPath $configureLog -Tail 15 | Write-Host
        Stop-AtLibraries $configureLog 'Preparing the build failed (cmake).'
    }
    if ($RuntimeOnly) {
        # Half of what is allowed: the translator is built and runs beside it.
        $parallel = [Math]::Max(1, [Math]::Floor((Get-Jobs $threads) / 2))
        Write-Host ('{0:HH:mm:ss} compiling the runtime, {1} at a time' -f (Get-Date), $parallel)
        $result = Invoke-Ninja $parallel 'ps2_runtime rlImGui imgui raylib' (Join-Path $LogDir 'compile-runtime.log') 'Compiling the runtime'
        Write-Host ('{0:HH:mm:ss} runtime: {1}' -f (Get-Date), $result)
        exit [int]($result -ne 'ok')
    }

    # What each part counts in the progress (tenths of a second) and how much memory it needs. Parts nobody has measured: from their size.
    $costs = @{}
    foreach ($line in Get-Content -LiteralPath "$Native\compile_costs.txt" -ErrorAction SilentlyContinue) {
        if ($line -match '^([^# ]\S*) (\d+) (\d+)$') { $costs[$Matches[1]] = [double]$Matches[2], [double]$Matches[3] }
    }
    $needs = @{}
    foreach ($line in Select-String -LiteralPath "$build\CMakeFiles\impl-Release.ninja" -Pattern '^build ([^ $:]+\.obj): CXX_COMPILER__') {
        $object = $line.Matches[0].Groups[1].Value -replace '\\', '/'
        if ($object -match 'vu1aot_\d+\.cpp') { $weights[$object] = 1000.0; $needs[$object] = 1300.0 } # pre-compiled 3D code
        elseif ($object -match '^CMakeFiles/gta_sa_native\.dir/' -and $object -notmatch '/unity/|cmake_pch') { # written by hand
            $cost = $costs['native/' + ($object -replace '^.*/|\.cpp\.obj$')]
            if (-not $cost) { $cost = 40.0, $byHand }
            $weights[$object] = 1 + $cost[0]; $needs[$object] = $cost[1]
        }
    }
    foreach ($dir in Get-ChildItem -LiteralPath "$build\unity" -Directory) {
        $target = if ($dir.Name -eq 'main') { 'gta_sa_native' } else { $dir.Name }
        # Objects of parts that are gone: the first update after 2026-12-26 leaves 380 MB of them.
        $objects = New-Object IO.DirectoryInfo "$build\CMakeFiles\$target.dir\Release\unity\$($dir.Name)"
        if ($objects.Exists) { foreach ($old in $objects.GetFiles('*.obj')) { if (-not [IO.File]::Exists("$($dir.FullName)\$($old.BaseName)")) { $old.Delete() } } }
        foreach ($batch in $dir.GetFiles('*.cpp')) {
            $object = "CMakeFiles/$target.dir/Release/unity/$($dir.Name)/$($batch.Name).obj"
            $cost = $costs["$($dir.Name)/$($batch.BaseName)"]
            if (-not $cost) {
                $size = 0L
                foreach ($line in [IO.File]::ReadAllLines($batch.FullName)) {
                    if ($line.StartsWith('#include "')) { $size += ([IO.FileInfo]$line.Substring(10).TrimEnd('"')).Length }
                }
                $cost = (5 + $size / 60KB), (150 + $size / 6KB)
            }
            $weights[$object] = 1 + $cost[0]; $needs[$object] = $cost[1]
        }
    }
    $script:all = ($weights.Values | Measure-Object -Sum).Sum
    # What is finished already, and not changed by a new version? Ninja knows: with -n it only says what it would do. Under another name,
    # because for its own file it would only say that it wants to look for new source files first.
    $todo = @{}
    Copy-Item -LiteralPath "$build\build-Release.ninja" "$build\look-Release.ninja"
    & $ninja -C $build -f look-Release.ninja -n gta_sa_native | ForEach-Object { if ($_ -match 'Building CXX object (\S+)') { $todo[($Matches[1] -replace '\\', '/')] = 1 } }
    foreach ($object in @($weights.Keys)) {
        if (-not $todo.ContainsKey($object)) { $script:done += $weights[$object]; $weights.Remove($object); $needs.Remove($object) }
    }
    if ($script:done -gt 0) { Set-GtaProgress 'compile' ($script:done / $script:all) -Skip }
    Write-Host ('{0:HH:mm:ss} {1} parts, {2:N0} % of the work is done already' -f (Get-Date), $weights.Count, (100 * $script:done / $script:all))

    # The rounds. What fails in one of them is tried again at the end.
    $left = New-Object Collections.Generic.List[string]
    $needs.Keys | Sort-Object { -$weights[$_] }, { $_ } | ForEach-Object { $left.Add($_) }
    $round = 0; $broken = 0
    while ($left.Count -and $broken -lt 20) {
        $threads = [Math]::Min((Limit-Processor $LogDir), $most)
        $budget = Get-CompilerMemory $LogDir
        $now = New-Object Collections.Generic.List[string]
        # The slowest ones, as many as fit in while up to three other threads have a small part (room for one in every thread would
        # leave the large ones to come one by one at the end: 1,810 instead of 765 s with 14 threads and 3 GB) ...
        $memory = 0.0; $time = 0.0
        while ($left.Count -and $now.Count -lt $threads) {
            $object = $left[0]
            if ($now.Count -and $memory + $needs[$object] + [Math]::Min(3, $threads - $now.Count - 1) * $small -gt $budget) { break }
            $now.Add($object); $left.RemoveAt(0); $memory += $needs[$object]; $time += $weights[$object]
        }
        # ... and then parts that fit in beside them, until everybody has work for the whole round.
        $beside = [Math]::Max(0, [Math]::Min($threads - $now.Count, [Math]::Floor(($budget - $memory) / $small)))
        $size = if ($beside) { ($budget - $memory) / $beside } else { ($now | ForEach-Object { $needs[$_] } | Measure-Object -Minimum).Minimum }
        $parallel = $now.Count + $beside
        $end = $parallel * [Math]::Max($RoundSeconds * 10, $weights[$now[0]])
        for ($i = 0; $i -lt $left.Count -and $now.Count -lt 400 -and $time -lt $end;) {
            $object = $left[$i]
            if ($needs[$object] -gt $size) { $i++; continue }
            $now.Add($object); $left.RemoveAt($i); $time += $weights[$object]
        }
        $round++
        Write-Host ('{0:HH:mm:ss} round {1}: {2} parts, {3} at a time ({4:N1} GB for them)' -f (Get-Date), $round, $now.Count, $parallel, ($budget / 1KB))
        $log = Join-Path $LogDir "compile-$round.log"
        $result = Invoke-Ninja $parallel ($now -join ' ') $log 'Compiling'
        $open = @($now | Where-Object { $weights.ContainsKey($_) })
        if ($result -eq 'memory') {
            $most = [Math]::Max(1, [Math]::Floor($parallel / 2))
            Write-Host ('{0:HH:mm:ss} the memory got short: going on with {1} at a time' -f (Get-Date), $most)
            $left.InsertRange(0, [string[]]$open)
            Start-Sleep 3
            continue
        }
        if ($open -and [IO.File]::ReadAllText($log) -match $fullDrive) { Stop-WithReason $log }
        $broken += $open.Count
        $most = [Math]::Min(64, 2 * $most)
    }

    # What is left, and putting it together. From here on the old program is replaced: until this is through there is none to play.
    $ready = Join-Path $LogDir 'ready.txt'
    $before = if (Test-Path -LiteralPath $exe) { (Get-Item -LiteralPath $exe).LastWriteTimeUtc }
    $wasReady = $before -and (Test-Path -LiteralPath $ready)
    if ($wasReady) { Remove-Item -LiteralPath $ready }
    $parallel = Get-Jobs (Limit-Processor $LogDir)
    if ($broken) { $parallel = [Math]::Max(1, [Math]::Floor($parallel / 3)) }
    foreach ($try in 1..4) {
        $log = Join-Path $LogDir $(if ($try -eq 1) { 'compile.log' } else { "compile-again$try.log" })
        Write-Host ('{0:HH:mm:ss} the last part{1}, {2} at a time' -f (Get-Date), $(if ($try -gt 1) { ' again' }), $parallel)
        $result = Invoke-Ninja $parallel 'gta_sa_native' $log 'Compiling'
        if ($result -eq 'ok' -or $parallel -eq 1) { break }
        $parallel = [Math]::Max(1, [Math]::Floor($parallel / 3))
    }
    if ($wasReady -and ($result -eq 'ok' -or ((Test-Path -LiteralPath $exe) -and (Get-Item -LiteralPath $exe).LastWriteTimeUtc -eq $before))) {
        Set-Content -LiteralPath $ready -Value (Get-Date -Format s) -Encoding ASCII
    }
    if ($result -ne 'ok') { Stop-WithReason $log }
    Write-Host ('{0:HH:mm:ss} compiled' -f (Get-Date))
}
finally { $lock.Dispose() }
