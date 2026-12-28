<#
Builds the native PC port of GTA San Andreas from the player's own PS2 disc image ("bring your own ISO").

    powershell -ExecutionPolicy Bypass -File Tools\builder\Build-FromIso.ps1 -Iso "D:\GTA San Andreas (USA).iso"

Players use "Play GTA San Andreas.cmd" in the main folder, which gets the tools and runs these steps (Install.ps1).
-Iso may also be a folder or a drive that holds the files of the disc.

Needs: Windows 10/11, Visual Studio 2022 (or its Build Tools) with the C++ workload and its CMake tools, Git, 15 GB free.
Optional: -PcGxt <the 2005 PC game's text\american.gxt> for PC key names in prompts.
Nothing is installed: missing tools stop the script with a message. The ISO is only read. The only downloads are
CMake fetching open-source libraries from GitHub on the first compile (ELFIO, toml11, fmt, libdwarf, rabbitizer,
raylib, imgui, rlImGui).

Steps (-From / -To pick a range, e.g. -From 8 to resume at the recompile):
   1 tools and free space        5 wrap the 8 overlays as ELF      9 generate the glue
   2 check the disc version      6 .data fix (CLOTHES, CUTSCENE)  10 compile gta_sa_native (5-60 min)
   3 extract the disc            7 recompiler configs             11 PC prompts (with -PcGxt)
   4 boot ELF + overlays         8 build ps2_recomp, recompile    12 VU1 speed code (with -Vu1Aot)
-Vu1Aot adds a 4-minute unattended game run that records the VU1 microcode the game uses, compiles it to C++ and
relinks (VU1 work about 1.6x faster; without it the game runs the same, a little slower).
#>
param(
    [Parameter(Mandatory)][string]$Iso,
    [string]$Root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path,   # this project (GTA-SAN-ANDREAS checkout)
    [string]$Ps2Recomp = '',                                                   # PS2Recomp checkout (branch runtime)
    [string]$PcGxt = '',
    [int]$From = 1,
    [int]$To = 12,
    [switch]$Vu1Aot,
    [switch]$Quiet,                                                            # no closing lines (Install.ps1)
    [switch]$Force                                                             # allow writing over existing outputs
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'CompilerEnv.ps1')
. (Join-Path $PSScriptRoot 'Status.ps1')
Clear-ForeignSettings
# Runs a native program (cmake, the AOT tool) and shows its output. Windows PowerShell 5.1 turns every stderr line
# of a native program into an error once its output is redirected (for example `*> build.log`), which 'Stop' then
# makes fatal: a harmless CMake deprecation warning would end the build. Success is judged by $LASTEXITCODE.
function Invoke-Native([scriptblock]$Block)
{
    $eap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $Block 2>&1 | ForEach-Object { if ($_ -is [Management.Automation.ErrorRecord]) { $_.Exception.Message } else { $_ } } | Out-Host }
    finally { $ErrorActionPreference = $eap }
}
$Root = [IO.Path]::GetFullPath($Root).TrimEnd('\')
# Git refuses folders of another owner. Only on a drive that knows no owners (exFAT, FAT32) this check cannot work and is left out.
if ($Root -match '^[A-Za-z]:' -and (New-Object IO.DriveInfo $Root.Substring(0, 1)).DriveFormat -notin 'NTFS', 'ReFS') {
    $env:GIT_CONFIG_COUNT = '2'; $env:GIT_CONFIG_KEY_1 = 'safe.directory'; $env:GIT_CONFIG_VALUE_1 = '*'
}
# PS2Recomp in this folder, where Install.ps1 puts it; or the layout of the first builds.
if (-not $Ps2Recomp) {
    $Ps2Recomp = Join-Path $Root 'PS2Recomp'
    if (-not (Test-Path -LiteralPath $Ps2Recomp)) { $Ps2Recomp = Join-Path $Root '..\RESEARCH\Tools\PS2Recomp' }
}
$Ps2Recomp = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Ps2Recomp)
$Iso = [IO.Path]::GetFullPath($Iso)
$isFolder = Test-Path -LiteralPath $Iso -PathType Container
function Find-VisualStudio {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) { & $vswhere -latest -products * -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath }
}
$vs = Find-VisualStudio
$ninja = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
if ($vs -and -not (Get-Command cmake -ErrorAction SilentlyContinue)) { $env:Path = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;$env:Path" }

# Layout (the names the CMake project, the glue generator and the launcher use).
$runDir = Join-Path $Root 'Runtime\run_2026-11-28'
$bootDir = Join-Path $Root 'Extracted\Initial-Analysis'
$nmDir = Join-Path $Root 'Extracted\Overlays'
$elfDir = Join-Path $Root 'Extracted\Overlays-ELF'
$configDir = Join-Path $Root 'Builds\config'
$renderDir = Join-Path $Root 'Builds\config\rendered'
$recompBuild = Join-Path $Ps2Recomp 'out\build-translator'
$recompExe = Join-Path $recompBuild 'ps2xRecomp\Release\ps2_recomp.exe'
$native = Join-Path $Root 'Builds\native'
$overlays = 'CLOTHES', 'CREDITS', 'CUTSCENE', 'FILELOAD', 'INIT', 'JPEG', 'MC', 'MPEG'
$bootSha256 = '84D4980A1253C5490EBBD039EF17384AF875DE75636A21F3451951093E8FC789' # SLUS_209.46, v3.00, CRC 2C6BE434
$tools = Join-Path $Root 'Tools'
$discFiles = @{} # every file of the disc: name -> size
foreach ($line in [IO.File]::ReadAllLines("$tools\port\portable\game-files.txt")) { $size, $name = $line -split ' ', 2; $discFiles[$name] = [long]$size }

function Step([int]$n, [string]$what) {
    $run = $n -ge $From -and $n -le $To
    if ($run -and -not $Quiet) { Write-Host ("`n== {0,2}. {1}" -f $n, $what) -ForegroundColor Cyan }
    return $run
}
function Assert-Writable([string]$path) {
    if ((Test-Path -LiteralPath $path) -and (Get-ChildItem -LiteralPath $path -Force | Select-Object -First 1) -and -not $Force) {
        throw "$path already has files. Use -Force to write over them, or start from a fresh checkout."
    }
}

# The files of the disc that are missing in $folder or have another size.
function Get-WrongFiles([string]$folder) {
    foreach ($name in $discFiles.Keys | Sort-Object) {
        $file = New-Object IO.FileInfo (Join-Path $folder $name)
        if (-not $file.Exists) { "$name (missing)" } elseif ($file.Length -ne $discFiles[$name]) { "$name (wrong size)" }
    }
}
# Was the drive full? Windows has two numbers for it, 39 and 112. Says so in the words of the player, or nothing.
function Stop-IfFull($problem) {
    for ($why = $problem; $why; $why = $why.InnerException) {
        if (($why.HResult -band 0xFFFF) -in 39, 112) { throw "Drive $($Root.Substring(0, 1)): is full. Make room, then start this again." }
    }
}
function Format-Some([string[]]$list) {
    if ($list.Count -gt 5) { $list = $list[0..4] + "and $($list.Count - 5) more" }
    return '  ' + ($list -join "`n  ")
}
# CMake refuses a build folder that was moved or copied, or whose compiler is gone (Visual Studio updated). It has to be made again.
function Remove-StaleBuild([string]$build) {
    $cache = Join-Path $build 'CMakeCache.txt'
    if (-not (Test-Path -LiteralPath $cache)) { return }
    $text = [IO.File]::ReadAllText($cache)
    $was = if ($text -match '(?m)^CMAKE_CACHEFILE_DIR:INTERNAL=(.+?)\r?$') { [IO.Path]::GetFullPath($Matches[1]) } else { $build }
    $compiler = if ($text -match '(?m)^CMAKE_CXX_COMPILER:\w+=([A-Za-z]:.+?)\r?$') { $Matches[1] } else { '' }
    $moved = $was -ne $build
    if ($moved -and (Test-Path -LiteralPath "$was\CMakeCache.txt")) { # the same folder under another name (subst, network drive)?
        $moved = (Get-Item -LiteralPath "$was\CMakeCache.txt").CreationTimeUtc -ne (Get-Item -LiteralPath $cache).CreationTimeUtc
    }
    if (-not $moved -and (-not $compiler -or (Test-Path -LiteralPath $compiler))) { return }
    Write-Host 'This folder was moved, or Visual Studio was updated: this part is built again from the start.' -ForegroundColor Yellow
    cmd /c "rd /s /q `"\\?\$build`"" # \\?\: names longer than 260 characters
    if (Test-Path -LiteralPath $build) { throw "Close all programs that use files in this folder, delete it and start again:`n$build" }
}

if (Step 1 'tools and free space') {
    foreach ($t in 'cmake', 'git') { if (-not (Get-Command $t -ErrorAction SilentlyContinue)) { throw "$t not found in PATH. Install it and open a new PowerShell." } }
    if (-not $vs) { throw 'Visual Studio 2022 (or Build Tools) with "Desktop development with C++" not found.' }
    "Visual Studio: $vs"
    foreach ($p in @($Root, $Ps2Recomp)) { if (-not (Test-Path -LiteralPath $p)) { throw "not found: $p" } }
    if (-not (Test-Path (Join-Path $Ps2Recomp 'ps2xRecomp'))) { throw "$Ps2Recomp is not a PS2Recomp checkout (no ps2xRecomp)" }
    $free = (Get-PSDrive -Name ([IO.Path]::GetPathRoot($Root).Substring(0, 1))).Free
    "free space: {0:N1} GB" -f ($free / 1GB)
    # What an earlier run has already written counts; with a finished build little more is needed.
    $used = 0L
    foreach ($dir in $runDir, (Join-Path $Root 'Recompiled'), (Join-Path $native 'build')) {
        if (Test-Path -LiteralPath $dir) { foreach ($file in ([IO.DirectoryInfo]$dir).EnumerateFiles('*', 'AllDirectories')) { $used += $file.Length } }
    }
    $need = [Math]::Max(3GB, 15GB - $used)
    if ($free -lt $need -and -not (Test-Path (Join-Path $native 'build\Release\gta_sa_native.exe'))) {
        throw ("There is not enough free space on drive {0} {1:N1} GB are free, {2:N0} GB are needed. Make room, then start this again." -f [IO.Path]::GetPathRoot($Root).Replace('\', ''), ($free / 1GB), [Math]::Ceiling($need / 1GB))
    }
}

if (Step 2 'check the disc version') {
    Set-GtaProgress 'disc'
    $needed = 'The port needs the USA disc for the PS2, version 3.00 (Greatest Hits, SLUS-20946).'
    if ($isFolder) {
        $all = @(Get-ChildItem -LiteralPath $Iso -File -Force | ForEach-Object Name)
        $f = Join-Path $Iso 'SLUS_209.46'
    }
    else {
        try { $list = & "$tools\Expand-Ps2Iso.ps1" -Iso $Iso -List }
        catch { throw "This file cannot be read as the image of a DVD:`n$Iso`nIt is damaged, or something else that was only named .iso. Make the image from your disc again.`n($($_.Exception.Message))" }
        $length = (New-Object IO.FileInfo $Iso).Length
        $end = 0L; $sizes = @{}
        foreach ($line in $list -split '\r?\n') {
            if ($line -notmatch '^(\S.*?)\s+(\d+)\s+(\d+)\s*$') { continue }
            $sizes[($Matches[1] -replace '/', '\')] = [long]$Matches[2]
            $end = [Math]::Max($end, 2048 * [long]$Matches[3] + [long]$Matches[2])
        }
        if ($length -lt $end) { throw ("This disc image is not complete: it has {0:N2} GB, but its files need {1:N2} GB. Copy it again, or make it again from your disc:`n{2}" -f ($length / 1GB), ($end / 1GB), $Iso) }
        $all = @($sizes.Keys)
    }
    if ('SLUS_209.46' -notin $all) {
        $other = @($all | Where-Object { $_ -match '^S[A-Z]{3}_\d{3}\.\d{2}$' })
        throw "$(if ($other) { "This is another disc ($($other[0] -replace '_', '-' -replace '\.', ''))." } else { 'The program of the game (SLUS_209.46) is not there.' }) $needed`n$Iso"
    }
    if (-not $isFolder) {
        $probe = Join-Path $env:TEMP "gta_sa_builder_probe_$PID"
        & "$tools\Expand-Ps2Iso.ps1" -Iso $Iso -OutDir $probe -Include 'SLUS_209.46' | Out-Null
        $f = Join-Path $probe 'SLUS_209.46'
    }
    $h = (Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash
    if (-not $isFolder) { Remove-Item -Recurse -Force -LiteralPath $probe }
    if ($h -ne $bootSha256) { throw "This is another version of the game, or it is damaged. $needed The first USA disc (version 1.03) has the same number, but does not work.`n$Iso`nSHA-256 of SLUS_209.46: $h, needed: $bootSha256" }
    $wrong = @(if ($isFolder) { Get-WrongFiles $Iso } else { $discFiles.Keys | Sort-Object | Where-Object { $sizes[$_] -ne $discFiles[$_] } })
    if ($wrong) { throw "Files of the game are missing, not complete or changed. Copy everything from your disc again:`n$(Format-Some $wrong)" }
    'SLUS_209.46 v3.00: OK'
}

if (Step 3 'extract the disc (4.2 GB)') {
    Set-GtaProgress 'copy'
    Assert-Writable $runDir
    if (-not $isFolder) {
        try { & "$tools\Expand-Ps2Iso.ps1" -Iso $Iso -OutDir $runDir -Progress { param($part) Set-GtaProgress 'copy' $part } }
        catch { Stop-IfFull $_.Exception; throw }
    }
    elseif ($Iso.TrimEnd('\') -ne $runDir) {
        # Only the files of the disc, whatever else is in that folder (this project can be in it, too).
        $n = 0
        foreach ($name in $discFiles.Keys | Sort-Object) {
            Set-GtaProgress 'copy' ($n / $discFiles.Count)
            Write-Progress 'Copying the files of the game' $name -PercentComplete (100 * $n++ / $discFiles.Count)
            $target = Join-Path $runDir $name
            [void][IO.Directory]::CreateDirectory((Split-Path $target))
            if (Test-Path -LiteralPath $target) { [IO.File]::SetAttributes($target, 'Normal') }
            try { [IO.File]::Copy((Join-Path $Iso $name), $target, $true) }
            catch {
                Stop-IfFull $_.Exception
                throw "Copying $name did not work. Is the disc dirty or damaged?`n($($_.Exception.InnerException.Message))"
            }
            [IO.File]::SetAttributes($target, 'Normal') # files from a disc are read-only
        }
        Write-Progress 'Copying the files of the game' -Completed
    }
    $wrong = @(Get-WrongFiles $runDir)
    if ($wrong) { throw "The files of the game were not copied completely:`n$(Format-Some $wrong)" }
}

if (Step 4 'boot ELF and overlays') {
    New-Item -ItemType Directory -Force $bootDir, $nmDir | Out-Null
    Copy-Item (Join-Path $runDir 'SLUS_209.46'), (Join-Path $runDir 'SYSTEM.CNF') $bootDir -Force
    foreach ($o in $overlays) { Copy-Item (Join-Path $runDir "$o.NM") $nmDir -Force }
    "copied boot ELF, SYSTEM.CNF and $($overlays.Count) overlays"
}

if (Step 5 'wrap the overlays as ELF') {
    New-Item -ItemType Directory -Force $elfDir | Out-Null
    foreach ($o in $overlays) {
        $out = Join-Path $elfDir "$o.elf"
        if (Test-Path $out) { if ($Force) { Remove-Item $out } else { "$o.elf exists, kept"; continue } } # the wrapper refuses to overwrite
        & "$tools\New-OverlayElf.ps1" -Overlay (Join-Path $nmDir "$o.NM") -OutElf $out | Out-Null
        "$o.elf"
    }
}

if (Step 6 '.data fix (CLOTHES, CUTSCENE)') {
    foreach ($o in 'CLOTHES', 'CUTSCENE') { & "$tools\Set-ElfDataExecutable.ps1" -Path (Join-Path $elfDir "$o.elf") }
}

if (Step 7 'recompiler configs') {
    & "$tools\builder\RecompConfigs.ps1" -Mode Render -Root $Root -ConfigDir $configDir -OutDir $renderDir
}

if (Step 8 'build ps2_recomp and recompile') {
    $logDir = Join-Path $Root 'Logs\builder'
    New-Item -ItemType Directory -Force $logDir | Out-Null
    Enter-CompilerEnv $vs
    Remove-StaleBuild $recompBuild
    Set-GtaProgress 'translator'
    $sw = [Diagnostics.Stopwatch]::StartNew()
    if (-not (Test-Path "$recompBuild\build.ninja")) {
        # Ninja and not a Visual Studio solution: the many small checks of the libraries take a fifth of the time.
        Invoke-Native { cmake -S $Ps2Recomp -B $recompBuild -G 'Ninja Multi-Config' "-DCMAKE_MAKE_PROGRAM=$ninja" -DPS2X_BUILD_RUNTIME=OFF -DPS2X_BUILD_ANALYZER=OFF `
            -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF *> "$logDir\translator.log" }
        if ($LASTEXITCODE) { Stop-AtLibraries "$logDir\translator.log" 'Preparing the translator failed (cmake).' }
        "translator prepared after {0:N0} s" -f $sw.Elapsed.TotalSeconds
    }
    Set-GtaProgress 'translator' 0.5
    # Half of the threads that are not left to the player: the runtime is compiled beside it.
    $parallel = [int][Math]::Max(1, [Math]::Floor([Math]::Min((Limit-Processor $logDir), (Get-CompilerMemory $logDir) / 400) / 2))
    Invoke-Native { cmake --build $recompBuild --config Release --target ps2_recomp --parallel $parallel *> "$logDir\translator-build.log" } # also after an update
    if ($LASTEXITCODE -or -not (Test-Path $recompExe)) { throw "Building the translator failed.`nLog file: $logDir\translator-build.log" }
    "translator built after {0:N0} s" -f $sw.Elapsed.TotalSeconds
    Set-GtaProgress 'translate'
    # All programs of the disc side by side. The main program takes the longest and most of the memory, the others are small.
    $jobs = foreach ($toml in Get-ChildItem $renderDir -Filter '*.toml' | Sort-Object { $_.BaseName -ne 'main' }, Name) {
        $outLine = (Select-String -Path $toml.FullName -Pattern '^\s*output\s*=\s*"([^"]+)"').Matches[0].Groups[1].Value -replace '\\\\', '\'
        Assert-Writable $outLine
        if (-not $outLine.StartsWith("$Root\Recompiled\", [StringComparison]::OrdinalIgnoreCase)) { throw "$($toml.Name) writes outside of this project: $outLine" }
        # The translator keeps files whose contents are the same and removes those it does not make any more. The files of an earlier
        # version of the setup, one for each function, have to go: the build would take them as well.
        if ((Test-Path -LiteralPath $outLine) -and -not [IO.Directory]::GetFiles($outLine, 'batch_*.cpp')) {
            cmd /c "rd /s /q `"\\?\$outLine`""
            if (Test-Path -LiteralPath $outLine) { throw "Close all programs that use files in this folder, delete it and start this again:`n$outLine" }
        }
        $log = Join-Path $logDir ($toml.BaseName + '.log')
        $p = Start-Process $recompExe -ArgumentList "`"$($toml.FullName)`"" -NoNewWindow -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.err"
        $null = $p.Handle
        try { $p.PriorityClass = 'BelowNormal' } catch { }
        [pscustomobject]@{ Name = $toml.BaseName; Out = $outLine; Log = $log; Process = $p; Files = 0 }
    }
    $sw.Restart()
    while ($jobs | Where-Object { -not $_.Process.HasExited }) {
        Start-Sleep -Milliseconds 500
        Set-GtaProgress 'translate' (1 - [Math]::Exp(-$sw.Elapsed.TotalSeconds / 10)) # it does not say how far it is
    }
    foreach ($job in $jobs) {
        # ps2_recomp exits nonzero on baseline data-as-code warnings; success is its completion line.
        if (-not (Select-String -LiteralPath $job.Log -Pattern 'Recompilation completed successfully' -Quiet)) {
            if ((New-Object IO.DriveInfo $Root.Substring(0, 1)).AvailableFreeSpace -lt 500MB) { throw "Drive $($Root.Substring(0, 1)): is full. Make room, then start this again: what is finished is kept." }
            throw "Translating the game failed ($($job.Name)).`nLog file: $($job.Log)"
        }
        "{0,-13} {1,6} files  {2:N0} s" -f $job.Name, [IO.Directory]::GetFiles($job.Out).Count, ($job.Process.ExitTime - $job.Process.StartTime).TotalSeconds
    }
}

if (Step 9 'generate the glue') {
    Set-GtaProgress 'connect'
    & (Join-Path $native 'Generate-NativeGlue.ps1')
}

if (Step 10 'compile gta_sa_native (10 minutes to an hour the first time)') {
    Remove-StaleBuild (Join-Path $native 'build')
    # AVX2 stays off: with it an MSVC fault draws wrong colours (solid yellow/red/green sky and fog, missing ground).
    & (Join-Path $PSScriptRoot 'Compile-Port.ps1') -Native $native -Runtime $Ps2Recomp -Vs $vs -LogDir (Join-Path $Root 'Logs\builder') `
        -Vu1Aot $(if (Test-Path (Join-Path $native 'vu1aot\vu1aot_table.cpp')) { Join-Path $native 'vu1aot' })
    $exe = Join-Path $native 'build\Release\gta_sa_native.exe'
    if (-not (Test-Path $exe)) { throw "The game was built, but the finished program is gone. A virus scanner may have removed it: look in its quarantine.`n$exe" }
    "built $exe"
}

if (Step 11 'PC prompts') {
    if ($PcGxt) {
        & "$tools\gxt\New-PcKeysGxt.ps1" -Ps2Gxt (Join-Path $runDir 'TEXT\AMERICAN.GXT') -PcGxt $PcGxt -Out (Join-Path $runDir 'TEXT\AMERICAN_PCKEYS.GXT')
    } else {
        'no -PcGxt: prompts keep the PS2 buttons'
    }
}

if (Step 12 'VU1 speed code') {
    if (-not $Vu1Aot) {
        'no -Vu1Aot: VU1 microcode runs in the trace engine'
    } else {
        $buildDir = Join-Path $native 'build'
        $capDir = Join-Path $Root 'Logs\builder\vu1cap'
        $aotDir = Join-Path $native 'vu1aot'
        Assert-Writable $aotDir
        if (Test-Path $capDir) { Remove-Item -Recurse -Force $capDir }
        # Unattended run: the soak pad script plays through the intro into gameplay while VU1 runs are recorded.
        $env:PS2X_VU1_CAPTURE = $capDir
        $env:PS2X_PAD_SCRIPT = Join-Path $native 'padscripts\soak20.txt'
        try { & (Join-Path $native 'Start-GtaSaNative.ps1') -TimeoutSec 240 | Out-Host }
        finally { Remove-Item Env:PS2X_VU1_CAPTURE, Env:PS2X_PAD_SCRIPT -ErrorAction SilentlyContinue }
        if (-not (Get-ChildItem $capDir -File -ErrorAction SilentlyContinue)) { throw "the capture run recorded nothing in $capDir" }
        Invoke-Native { cmake --build $buildDir --config Release --target ps2x_vu1_aot }
        $aotExe = Get-ChildItem $buildDir -Recurse -Filter 'ps2x_vu1_aot.exe' | Select-Object -First 1
        if ($LASTEXITCODE -or -not $aotExe) { throw 'building ps2x_vu1_aot failed' }
        Invoke-Native { & $aotExe.FullName $aotDir $capDir }
        if (-not (Test-Path (Join-Path $aotDir 'vu1aot_table.cpp'))) { throw 'ps2x_vu1_aot wrote no table' }
        & (Join-Path $PSScriptRoot 'Compile-Port.ps1') -Native $native -Runtime $Ps2Recomp -Vs $vs -LogDir (Join-Path $Root 'Logs\builder') -Vu1Aot $aotDir
        "VU1 code: $((Get-ChildItem $aotDir -Filter 'vu1aot_*.cpp').Count) files"
    }
}

if ($Quiet) { return }
if ($To -lt 10) { Write-Host "`nSteps $From-$To done."; return }
Write-Host "`nDone. Play with: powershell -ExecutionPolicy Bypass -File `"$native\Start-GtaSaNative.ps1`"" -ForegroundColor Green
