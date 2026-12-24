# Compiles gta_sa_native with Ninja, never more at once than the PC's memory allows. Finished files are kept, so it can be
# stopped and started again. Build-FromIso.ps1 step 10 calls it.
#
# About 160 of the 1,700 batches hold the game's big functions: a compiler needs 1 to 4 GB for most of those, and about 7 GB was
# seen once. So these are compiled first, a few at a time, then everything else. Six at once left 0.7 of 16 GB free; four were
# fine. If one fails, for example because the memory ran out, the ones that are left are tried again one at a time.
param(
    [Parameter(Mandatory)][string]$Native,   # Builds\native
    [Parameter(Mandatory)][string]$Runtime,  # checkout of the branch runtime
    [Parameter(Mandatory)][string]$Vs,       # Visual Studio folder
    [Parameter(Mandatory)][string]$LogDir,
    [string]$Vu1Aot = '',                    # folder with the pre-compiled 3D code; empty = none
    [int]$HeavyJobs = 0,                     # 0 = from the memory of this PC
    [int]$Jobs = 0,
    [int]$HeavyKB = 600
)
$ErrorActionPreference = 'Stop'
$build = Join-Path $Native 'build'
$ninja = Join-Path $Vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
$memory = [Math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB)
$threads = [Environment]::ProcessorCount
if ($HeavyJobs -le 0) { $HeavyJobs = [Math]::Max(1, [Math]::Min([Math]::Floor(($memory - 4) / 3), [Math]::Ceiling($threads / 2))) }
if ($Jobs -le 0) { $Jobs = [Math]::Max(1, [Math]::Min([Math]::Floor(($memory - 3) / 1.3), $threads)) }
New-Item -ItemType Directory -Force $LogDir | Out-Null

# The compiler's environment, for this process only. Only what vcvars64.bat changes: letters that the text window does not know
# (a user name in another alphabet, for example in TEMP) come back as "?" through cmd.
$before = @{}
cmd /c set | ForEach-Object { if ($_ -match '^([^=]+)=(.*)$') { $before[$Matches[1]] = $Matches[2] } }
cmd /c "`"$Vs\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>&1 && set" | ForEach-Object {
    if ($_ -notmatch '^([^=]+)=(.*)$' -or $before[$Matches[1]] -ceq $Matches[2]) { return }
    $name, $value = $Matches[1], $Matches[2]
    if ($before[$name]) { $value = $value.Replace($before[$name], [Environment]::GetEnvironmentVariable($name, 'Process')) } # PATH: longer now
    [Environment]::SetEnvironmentVariable($name, $value, 'Process')
}
Remove-Item Env:CL -ErrorAction SilentlyContinue
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw "The C++ compiler of Visual Studio does not start. Open `"Visual Studio Installer`", choose Repair, then start this again.`n$Vs"
}

# Returns whether everything was built.
function Invoke-Ninja([int]$parallel, [string]$targets, [string]$log, [string]$what) {
    # Started directly: through cmd the list of big batches would be too long (it stops at 8,191 characters).
    $p = Start-Process $ninja -ArgumentList "-C `"$build`" -f build-Release.ninja -j $parallel -k 20 $targets" -NoNewWindow -PassThru `
        -RedirectStandardOutput $log -RedirectStandardError "$log.err"
    $null = $p.Handle
    try { $p.PriorityClass = 'BelowNormal' } catch { } # the compilers take it over: the PC stays usable
    while (-not $p.WaitForExit(3000)) {
        $last = Get-Content -LiteralPath $log -Tail 1 -ErrorAction SilentlyContinue
        if ($last -match '^\[(\d+)/(\d+)\]') { Write-Progress $what "$($Matches[1]) of $($Matches[2])" -PercentComplete (100 * [int]$Matches[1] / [int]$Matches[2]) }
    }
    Write-Progress $what -Completed
    if ($p.ExitCode) { Select-String -LiteralPath $log -Pattern 'error|FAILED' | Select-Object -First 5 | ForEach-Object { Write-Host $_.Line } }
    return $p.ExitCode -eq 0
}
# Says in plain words why compiling failed, if the log shows it.
function Stop-WithReason([string]$log) {
    $text = [IO.File]::ReadAllText($log)
    $why = if ($text -match '\b(C1060|C1002|C1076|C3859|LNK1102)\b') {
        "The memory of this PC ran out ($memory GB). Close other programs, above all the browser, and start this again: what is finished is kept."
    } elseif ($text -match '\b(C1085|D8037|LNK1180)\b|No space left') { 'The drive is full. Make room, then start this again: what is finished is kept.' }
    elseif ($text -match 'LNK1104.*gta_sa_native\.exe') { 'The finished program cannot be written. Close the game if it is open, then start this again.' }
    else { 'Compiling failed.' }
    throw "$why`nLog file: $log"
}

# A new version from a ZIP has the date of its publication. That can be before the last build here, and Ninja would then keep the
# old result: files with new contents get the date of today.
[void][IO.Directory]::CreateDirectory($build)
$sources = Join-Path $build 'sources.txt'
$known = @(if (Test-Path -LiteralPath $sources) { [IO.File]::ReadAllLines($sources) })
$now = @(foreach ($file in Get-ChildItem -LiteralPath $Native -File) {
    $line = '{0} {1}' -f (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA1).Hash, $file.Name
    if ($line -notin $known) { $file.LastWriteTime = Get-Date }
    $line
})
[IO.File]::WriteAllLines($sources, [string[]]$now)

$configureLog = Join-Path $LogDir 'configure.log'
$options = @('-S', $Native, '-B', $build, '-G', 'Ninja Multi-Config', "-DCMAKE_MAKE_PROGRAM=$ninja", "-DPS2RECOMP_ROOT=$Runtime",
    '-DGTA_TEST_HOOKS=OFF', '-DGTA_AVX2=OFF', '-DGTA_NO_STACK_CHECKS=ON', "-DPS2X_VU1_AOT_DIR=$($Vu1Aot -replace '\\', '/')")
$ErrorActionPreference = 'Continue' # Windows PowerShell takes every stderr line of a program for an error
& cmake @options *> $configureLog
$failed = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
if ($failed) {
    Get-Content $configureLog -Tail 15 | Write-Host
    if (Select-String -LiteralPath $configureLog -Pattern 'Could not resolve host|unable to access|Failed to connect|Failed to clone|early EOF' -Quiet) {
        throw 'The download of open-source libraries from GitHub did not work. Check the internet connection and start this again.'
    }
    throw "Preparing the build failed (cmake).`nLog file: $configureLog"
}

# The big batches: more than -HeavyKB of generated source, and the pre-compiled 3D code.
$heavy = @(Select-String -LiteralPath "$build\CMakeFiles\impl-Release.ninja" -Pattern '^build (\S+vu1aot_\d+\.cpp\.obj):' |
    ForEach-Object { $_.Matches[0].Groups[1].Value -replace '\\', '/' })
$heavy += foreach ($dir in Get-ChildItem "$build\unity" -Directory) {
    $target = if ($dir.Name -eq 'main') { 'gta_sa_native' } else { $dir.Name }
    foreach ($batch in $dir.GetFiles('*.cpp')) {
        $size = 0L
        foreach ($line in [IO.File]::ReadAllLines($batch.FullName)) {
            if ($line.StartsWith('#include "')) { $size += ([IO.FileInfo]$line.Substring(10).TrimEnd('"')).Length }
        }
        if ($size -gt $HeavyKB * 1KB) { "CMakeFiles/$target.dir/Release/unity/$($dir.Name)/$($batch.Name).obj" }
    }
}
Write-Host ('{0:HH:mm} compiling {1} big parts, {2} at a time ({3} GB of memory)' -f (Get-Date), $heavy.Count, $HeavyJobs, $memory)
for ($i = 0; $i -lt $heavy.Count; $i += 250) {
    $part = $heavy[$i..([Math]::Min($i + 249, $heavy.Count - 1))] -join ' '
    $log = Join-Path $LogDir "compile-big$i.log"
    $ok = Invoke-Ninja $HeavyJobs $part $log 'Compiling the big parts (1 of 2)'
    if (-not $ok -and $HeavyJobs -gt 1) {
        Write-Host ('{0:HH:mm} that did not work with {1} at a time; going on with one at a time' -f (Get-Date), $HeavyJobs)
        $HeavyJobs = 1
        $log = Join-Path $LogDir "compile-big$i-again.log"
        $ok = Invoke-Ninja 1 $part $log 'Compiling the big parts, one at a time (1 of 2)'
    }
    if (-not $ok) { Stop-WithReason $log }
}
Write-Host ('{0:HH:mm} compiling the rest, {1} at a time' -f (Get-Date), $Jobs)
$log = Join-Path $LogDir 'compile.log'
$ok = Invoke-Ninja $Jobs 'gta_sa_native' $log 'Compiling the rest (2 of 2)'
if (-not $ok -and $Jobs -gt 2) {
    $Jobs = [Math]::Max(1, [Math]::Floor($Jobs / 3))
    Write-Host ('{0:HH:mm} that did not work; going on with {1} at a time' -f (Get-Date), $Jobs)
    $log = Join-Path $LogDir 'compile-again.log'
    $ok = Invoke-Ninja $Jobs 'gta_sa_native' $log 'Compiling the rest (2 of 2)'
}
if (-not $ok) { Stop-WithReason $log }
Write-Host ('{0:HH:mm} compiled' -f (Get-Date))
