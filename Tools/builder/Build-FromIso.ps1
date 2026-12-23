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
   2 check the disc version      6 .data fix (CLOTHES, CUTSCENE)  10 compile gta_sa_native (1-2 h)     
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
# File names longer than 260 characters: for the Git that CMake starts from here, not a setting of the PC. A test folder of toml11
# needs it in a folder such as Downloads\gta-sa-native-port-project.
$env:GIT_CONFIG_COUNT = '1'; $env:GIT_CONFIG_KEY_0 = 'core.longpaths'; $env:GIT_CONFIG_VALUE_0 = 'true'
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
$Root = [IO.Path]::GetFullPath($Root)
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
if ($vs -and -not (Get-Command cmake -ErrorAction SilentlyContinue)) { $env:Path = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;$env:Path" }

# Layout (the names the CMake project, the glue generator and the launcher use).
$runDir = Join-Path $Root 'Runtime\run_2026-11-28'
$bootDir = Join-Path $Root 'Extracted\Initial-Analysis'
$nmDir = Join-Path $Root 'Extracted\Overlays'
$elfDir = Join-Path $Root 'Extracted\Overlays-ELF'
$configDir = Join-Path $Root 'Builds\config'
$renderDir = Join-Path $Root 'Builds\config\rendered'
$recompBuild = Join-Path $Ps2Recomp 'out\build-builder'
$recompExe = Join-Path $recompBuild 'ps2xRecomp\Release\ps2_recomp.exe'
$native = Join-Path $Root 'Builds\native'
$overlays = 'CLOTHES', 'CREDITS', 'CUTSCENE', 'FILELOAD', 'INIT', 'JPEG', 'MC', 'MPEG'
$bootSha256 = '84D4980A1253C5490EBBD039EF17384AF875DE75636A21F3451951093E8FC789' # SLUS_209.46, v3.00, CRC 2C6BE434
$tools = Join-Path $Root 'Tools'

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

if (Step 1 'tools and free space') {
    foreach ($t in 'cmake', 'git') { if (-not (Get-Command $t -ErrorAction SilentlyContinue)) { throw "$t not found in PATH. Install it and open a new PowerShell." } }
    if (-not $vs) { throw 'Visual Studio 2022 (or Build Tools) with "Desktop development with C++" not found.' }
    "Visual Studio: $vs"
    foreach ($p in @($Root, $Ps2Recomp)) { if (-not (Test-Path -LiteralPath $p)) { throw "not found: $p" } }
    if (-not (Test-Path (Join-Path $Ps2Recomp 'ps2xRecomp'))) { throw "$Ps2Recomp is not a PS2Recomp checkout (no ps2xRecomp)" }
    $free = (Get-PSDrive -Name ([IO.Path]::GetPathRoot($Root).Substring(0, 1))).Free
    "free space: {0:N1} GB" -f ($free / 1GB)
    # A folder that already holds the game's files and a finished build needs little more.
    if ($free -lt 15GB -and -not (Test-Path (Join-Path $native 'build\Release\gta_sa_native.exe'))) { throw 'less than 15 GB free on the project drive' }
}

if (Step 2 'check the disc version') {
    $probe = Join-Path $env:TEMP "gta_sa_builder_probe_$PID"
    if ($isFolder) { $f = Join-Path $Iso 'SLUS_209.46' }
    else {
        & "$tools\Expand-Ps2Iso.ps1" -Iso $Iso -OutDir $probe -Include 'SLUS_209.46' | Out-Null
        $f = Join-Path $probe 'SLUS_209.46'
    }
    $h = if (Test-Path -LiteralPath $f) { (Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash } else { '' }
    if (-not $isFolder -and (Test-Path -LiteralPath $probe)) { Remove-Item -Recurse -Force -LiteralPath $probe }
    if (-not $h) { throw 'SLUS_209.46 is not on this disc: the port needs the USA release for the PS2 (SLUS-20946).' }
    if ($h -ne $bootSha256) { throw "This is another version of the game. The port needs the USA disc v3.00 (Greatest Hits, SLUS-20946).`nSHA-256 of SLUS_209.46: $h, needed: $bootSha256" }
    'SLUS_209.46 v3.00: OK'
}

if (Step 3 'extract the disc (4.2 GB)') {
    Assert-Writable $runDir
    if (-not $isFolder) { & "$tools\Expand-Ps2Iso.ps1" -Iso $Iso -OutDir $runDir }
    elseif ([IO.Path]::GetFullPath($Iso).TrimEnd('\') -ne $runDir) {
        # /A-:R: files from a disc are read-only, and the launcher must be able to write in this folder. "\." because a
        # drive such as E:\ would break the quotes.
        robocopy ($Iso.TrimEnd('\') + '\.') $runDir /E /A-:RSH /R:2 /W:2 /NFL /NDL /NJH /NJS | Out-Host
        if ($LASTEXITCODE -ge 8) { throw 'copying the files of the disc failed (is the disc damaged?)' }
        $global:LASTEXITCODE = 0
    }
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

if (Step 8 'build ps2_recomp and recompile (10 jobs)') {
    if (-not (Test-Path $recompExe)) {
        Invoke-Native { cmake -S $Ps2Recomp -B $recompBuild -G 'Visual Studio 17 2022' -A x64 -DPS2X_BUILD_RUNTIME=OFF -DPS2X_BUILD_ANALYZER=OFF `
            -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF }
        if ($LASTEXITCODE) { throw 'configuring ps2_recomp failed' }
    }
    Invoke-Native { cmake --build $recompBuild --config Release --target ps2_recomp -- /m /v:minimal } # also after an update
    if ($LASTEXITCODE -or -not (Test-Path $recompExe)) { throw 'building ps2_recomp failed' }
    $logDir = Join-Path $Root 'Logs\builder'
    New-Item -ItemType Directory -Force $logDir | Out-Null
    foreach ($toml in Get-ChildItem $renderDir -Filter '*.toml' | Sort-Object Name) {
        $outLine = (Select-String -Path $toml.FullName -Pattern '^\s*output\s*=\s*"([^"]+)"').Matches[0].Groups[1].Value -replace '\\\\', '\'
        Assert-Writable $outLine
        $log = Join-Path $logDir ($toml.BaseName + '.log')
        $sw = [Diagnostics.Stopwatch]::StartNew()
        cmd /c ('"' + $recompExe + '" "' + $toml.FullName + '" > "' + $log + '" 2>&1')
        # ps2_recomp exits nonzero on baseline data-as-code warnings; success is its completion line.
        if (-not (Select-String -Path $log -Pattern 'Recompilation completed successfully' -Quiet)) { throw "recompile failed for $($toml.BaseName), see $log" }
        "{0,-13} {1,6} files  {2:N0} s" -f $toml.BaseName, (Get-ChildItem $outLine -File).Count, $sw.Elapsed.TotalSeconds
    }
}

if (Step 9 'generate the glue') {
    & (Join-Path $native 'Generate-NativeGlue.ps1')
}

if (Step 10 'compile gta_sa_native (45 minutes to 2 hours the first time)') {
    # AVX2 stays off: with it an MSVC fault draws wrong colours (solid yellow/red/green sky and fog, missing ground).
    & (Join-Path $PSScriptRoot 'Compile-Port.ps1') -Native $native -Runtime $Ps2Recomp -Vs $vs -LogDir (Join-Path $Root 'Logs\builder') `
        -Vu1Aot $(if (Test-Path (Join-Path $native 'vu1aot\vu1aot_table.cpp')) { Join-Path $native 'vu1aot' })
    $exe = Join-Path $native 'build\Release\gta_sa_native.exe'
    if (-not (Test-Path $exe)) { throw 'compiling gta_sa_native failed' }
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
