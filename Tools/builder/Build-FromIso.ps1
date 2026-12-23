<#
Builds the native PC port of GTA San Andreas from the player's own PS2 disc image ("bring your own ISO").

    powershell -ExecutionPolicy Bypass -File Tools\builder\Build-FromIso.ps1 -Iso "D:\GTA San Andreas (USA).iso"

Needs: Windows 10/11, Visual Studio 2022 (or its Build Tools) with the C++ workload, CMake, about 15 GB free.
Optional: -PcGxt <the 2005 PC game's text\american.gxt> for PC key names in prompts.
Nothing is installed: missing tools stop the script with a message. The ISO is only read. The only downloads are
CMake fetching open-source libraries from GitHub on the first compile (ELFIO, toml11, fmt, libdwarf, rabbitizer,
raylib, imgui, rlImGui).

Steps (-From / -To pick a range, e.g. -From 8 to resume at the recompile):
   1 tools and free space        5 wrap the 8 overlays as ELF      9 generate the glue
   2 check the disc version      6 .data fix (CLOTHES, CUTSCENE)  10 compile gta_sa_native (about 1 hour)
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
    [switch]$Force                                                             # allow writing over existing outputs
)
$ErrorActionPreference = 'Stop'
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
if (-not $Ps2Recomp) { $Ps2Recomp = [IO.Path]::GetFullPath((Join-Path $Root '..\RESEARCH\Tools\PS2Recomp')) }
$Iso = [IO.Path]::GetFullPath($Iso)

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
    if ($run) { Write-Host ("`n== {0,2}. {1}" -f $n, $what) -ForegroundColor Cyan }
    return $run
}
function Assert-Writable([string]$path) {
    if ((Test-Path -LiteralPath $path) -and (Get-ChildItem -LiteralPath $path -Force | Select-Object -First 1) -and -not $Force) {
        throw "$path already has files. Use -Force to write over them, or start from a fresh checkout."
    }
}

if (Step 1 'tools and free space') {
    foreach ($t in 'cmake', 'git') { if (-not (Get-Command $t -ErrorAction SilentlyContinue)) { throw "$t not found in PATH. Install it and open a new PowerShell." } }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = if (Test-Path $vswhere) { & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath } else { $null }
    if (-not $vs) { throw 'Visual Studio 2022 (or Build Tools) with "Desktop development with C++" not found.' }
    "Visual Studio: $vs"
    foreach ($p in @($Root, $Ps2Recomp)) { if (-not (Test-Path -LiteralPath $p)) { throw "not found: $p" } }
    if (-not (Test-Path (Join-Path $Ps2Recomp 'ps2xRecomp'))) { throw "$Ps2Recomp is not a PS2Recomp checkout (no ps2xRecomp)" }
    $free = (Get-PSDrive -Name ([IO.Path]::GetPathRoot($Root).Substring(0, 1))).Free
    "free space: {0:N1} GB" -f ($free / 1GB)
    if ($free -lt 15GB) { throw 'less than 15 GB free on the project drive' }
}

if (Step 2 'check the disc version') {
    $probe = Join-Path $env:TEMP "gta_sa_builder_probe_$PID"
    & "$tools\Expand-Ps2Iso.ps1" -Iso $Iso -OutDir $probe -Include 'SLUS_209.46' | Out-Null
    $f = Join-Path $probe 'SLUS_209.46'
    if (-not (Test-Path $f)) { Remove-Item -Recurse -Force $probe; throw 'SLUS_209.46 is not on this disc: the port needs the USA release (SLUS-20946).' }
    $h = (Get-FileHash $f -Algorithm SHA256).Hash
    Remove-Item -Recurse -Force $probe
    if ($h -ne $bootSha256) { throw "SLUS_209.46 has SHA-256 $h; the port needs v3.00 (Greatest Hits, $bootSha256)." }
    'SLUS_209.46 v3.00: OK'
}

if (Step 3 'extract the disc (4.2 GB)') {
    Assert-Writable $runDir
    & "$tools\Expand-Ps2Iso.ps1" -Iso $Iso -OutDir $runDir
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
        Invoke-Native { cmake --build $recompBuild --config Release --target ps2_recomp -- /m /v:minimal }
        if ($LASTEXITCODE -or -not (Test-Path $recompExe)) { throw 'building ps2_recomp failed' }
    }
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

if (Step 10 'compile gta_sa_native (about 1 hour the first time)') {
    $buildDir = Join-Path $native 'build'
    # AVX2 when this PC has it (PF_AVX2_INSTRUCTIONS_AVAILABLE = 40); otherwise the SSE2 build that runs everywhere.
    $cpu = Add-Type -MemberDefinition '[DllImport("kernel32.dll")] public static extern bool IsProcessorFeaturePresent(uint f);' -Name CpuFeatures -Namespace GtaBuilder -PassThru
    # 2026-12-22: always OFF. An AVX2 build draws wrong colours (solid yellow/red/green sky and fog, missing ground),
    # as OPEN-ISSUES_2026-11-29.md recorded on 12-10 for the VU1 sources; the 12-16 whole-build option repeated it.
    $avx2 = if ($false -and $cpu::IsProcessorFeaturePresent(40)) { 'ON' } else { 'OFF' }
    Write-Host "CPU AVX2: $avx2"
    Invoke-Native { cmake -S $native -B $buildDir -G 'Visual Studio 17 2022' -A x64 "-DPS2RECOMP_ROOT=$Ps2Recomp" -DGTA_TEST_HOOKS=OFF "-DGTA_AVX2=$avx2" }
    if ($LASTEXITCODE) { throw 'configuring gta_sa_native failed' }
    Invoke-Native { cmake --build $buildDir --config Release --target gta_sa_native -- /m:4 /v:minimal }
    $exe = Join-Path $buildDir 'Release\gta_sa_native.exe'
    if ($LASTEXITCODE -or -not (Test-Path $exe)) { throw 'compiling gta_sa_native failed' }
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
        Invoke-Native { cmake --build $buildDir --config Release --target ps2x_vu1_aot -- /m /v:minimal }
        $aotExe = Get-ChildItem $buildDir -Recurse -Filter 'ps2x_vu1_aot.exe' | Select-Object -First 1
        if ($LASTEXITCODE -or -not $aotExe) { throw 'building ps2x_vu1_aot failed' }
        Invoke-Native { & $aotExe.FullName $aotDir $capDir }
        if (-not (Test-Path (Join-Path $aotDir 'vu1aot_table.cpp'))) { throw 'ps2x_vu1_aot wrote no table' }
        Invoke-Native { cmake -S $native -B $buildDir "-DPS2X_VU1_AOT_DIR=$aotDir" }
        if ($LASTEXITCODE) { throw 'configuring with the VU1 code failed' }
        Invoke-Native { cmake --build $buildDir --config Release --target gta_sa_native -- /m:4 /v:minimal }
        if ($LASTEXITCODE) { throw 'relinking with the VU1 code failed' }
        "VU1 code: $((Get-ChildItem $aotDir -Filter 'vu1aot_*.cpp').Count) files"
    }
}

if ($To -lt 10) { Write-Host "`nSteps $From-$To done."; return }
Write-Host "`nDone. Play with: powershell -ExecutionPolicy Bypass -File `"$native\Start-GtaSaNative.ps1`"" -ForegroundColor Green
