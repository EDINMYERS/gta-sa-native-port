<#
.SYNOPSIS
    Launches the natively recompiled GTA San Andreas (PS2Recomp runtime) with first-boot diagnostics.

.DESCRIPTION
    - Verifies the executable and the guest ELF (SLUS_209.46) exist and that the ELF SHA-256 matches.
    - Sets the PS2X_* environment variables recommended for a first boot (process scope only; restored afterwards).
    - Starts the exe with WorkingDirectory = RunDir and argv[1] = full path of the ELF in RunDir.
      The runtime derives CD root / host root from the ELF folder and saves go to Documents\GTA San Andreas User Files\PS2 (PS2X_MC0_DIR overrides).
    - Redirects stdout/stderr to new timestamped files in LogDir (never overwrites).
    - Optionally kills the process after TimeoutSec seconds (0 = wait forever).
    - Prints exit code, run time and a log summary (missing functions, errors, unhandled RPCs).

    Windows PowerShell 5.1 compatible.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\Start-GtaSaNative.ps1 -TimeoutSec 120
#>
[CmdletBinding()]
param(
    [string]$Exe        = (Join-Path $PSScriptRoot 'build\Release\gta_sa_native.exe'),
    [string]$RunDir     = (Join-Path $PSScriptRoot '..\..\Runtime\run_2026-11-28'),
    [int]   $TimeoutSec = 0,
    [string]$LogDir     = (Join-Path $PSScriptRoot '..\..\Logs'),
    [switch]$GsSync,        # PS2X_GS_ASYNC=0: rasterize on the game thread (slower, simpler crash attribution)
    [switch]$GsStats,       # PS2X_GS_STATS=1: GS time breakdown every 5 s (noisy)
    [ValidateSet('gpu','cpu')][string]$GsBackend = 'gpu', # PS2X_GS_BACKEND: gpu = OpenGL renderer (default 12-10, gameplay 13-18 -> 30 vps; falls back to cpu if GL 4.5 fails)
    [int]   $GsThreads = 0, # PS2X_GS_THREADS=N raster threads (0 = runtime default; 4 measured no gain 12-09)
    [ValidateSet('0','1','2')][string]$Vu1Async = '2', # PS2X_VU1_ASYNC: 2 = VU1 stage + GS stage threads (default 12-09, ~+15%), 0 = off
    [switch]$TraceCalls,    # PS2X_TRACE_CALLS=1: per-function enter/exit trace to <RunDir>\ps2_log.txt (very slow, huge)
    [switch]$RenderDoc,     # run under RenderDoc (renderdoccmd capture); captures go to <LogDir>\rdoc. With PS2X_RDOC_CAPTURE_AT=sec,... frames are captured automatically
    [switch]$Ps2Prompts     # keep PS2 pad buttons in prompts (default 12-12: 2005 PC wording with PC keys, TEXT\AMERICAN_PCKEYS.GXT)
)

Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'

$ElfName      = 'SLUS_209.46'
$ExpectedHash = '84D4980A1253C5490EBBD039EF17384AF875DE75636A21F3451951093E8FC789'

# ---------------------------------------------------------------- checks
if (-not (Test-Path -LiteralPath $Exe -PathType Leaf)) {
    Write-Error "Executable not found: $Exe (is the build finished?)"
    exit 2
}
if (-not (Test-Path -LiteralPath $RunDir -PathType Container)) {
    Write-Error "Run folder not found: $RunDir"
    exit 2
}
$RunDir  = (Resolve-Path -LiteralPath $RunDir).ProviderPath
$Exe     = (Resolve-Path -LiteralPath $Exe).ProviderPath
$ElfPath = Join-Path $RunDir $ElfName
if (-not (Test-Path -LiteralPath $ElfPath -PathType Leaf)) {
    Write-Error "Guest ELF not found: $ElfPath"
    exit 2
}

Write-Host "Hashing $ElfPath ..."
$actualHash = (Get-FileHash -LiteralPath $ElfPath -Algorithm SHA256).Hash.ToUpperInvariant()
if ($actualHash -ne $ExpectedHash) {
    Write-Error "ELF SHA-256 mismatch.`n  expected $ExpectedHash`n  actual   $actualHash"
    exit 3
}
Write-Host "ELF SHA-256 OK ($actualHash)"

if (-not (Test-Path -LiteralPath $LogDir -PathType Container)) {
    New-Item -ItemType Directory -Path $LogDir | Out-Null
}
$LogDir = (Resolve-Path -LiteralPath $LogDir).ProviderPath

# ---------------------------------------------------------------- log file names (never overwrite)
$stamp = Get-Date -Format 'yyyy-MM-dd_HH-mm-ss'
$base  = "gta_sa_native_$stamp"
$n = 0
while ($true) {
    if ($n -eq 0) { $candidate = $base } else { $candidate = "{0}_{1}" -f $base, $n }
    $outLog = Join-Path $LogDir ($candidate + '.stdout.log')
    $errLog = Join-Path $LogDir ($candidate + '.stderr.log')
    if (-not (Test-Path -LiteralPath $outLog) -and -not (Test-Path -LiteralPath $errLog)) { break }
    $n++
}

# ---------------------------------------------------------------- environment (process scope)
# Note: PS2X_PERF_LOG and PS2X_GS_STATS are enabled by mere PRESENCE (any value, even "0"),
# so variables we do not want are REMOVED rather than set to 0.
$envPlan = [ordered]@{
    'PS2X_PERF_LOG'      = '1'
    'PS2X_GS_ASYNC'      = '1'
    # 12-01: the ee-paced IOP clock (f28e0c9) starves the IOP during INIT audio setup (boot stalls
    # after "Initialised SoundManager"); keep the legacy IOP timing until that is fixed.
    # 'PS2X_IOP_TIMING_LEGACY' = '1'   # 12-02: ee-paced fixed by ioptiming2 (19f761b); uncomment to fall back
    'PS2X_GS_STATS'      = $null
    'PS2X_TRACE_CALLS'   = $null
    'PS2X_GS_THREADS'    = $null
    'PS2X_AUDIO_CAPTURE' = $null
}
if ($GsSync)     { $envPlan['PS2X_GS_ASYNC']    = '0' }
if ($GsStats)    { $envPlan['PS2X_GS_STATS']    = '1' }
if ($TraceCalls) { $envPlan['PS2X_TRACE_CALLS'] = '1' }
if (-not [Environment]::GetEnvironmentVariable('PS2X_VU1_ASYNC', 'Process')) {   # an explicit env value (A/B runs) wins
    # 12-10: no PS2X_VU1_ASYNC_VBLANK=lag. With lag the boot/intro movies showed a pink screen (no display capture
    # without GS commands after a vblank); async=2 without lag shows them and is within ~5-10% of lag in gameplay.
    if ($Vu1Async -ne '0') { $envPlan['PS2X_VU1_ASYNC'] = $Vu1Async; $envPlan['PS2X_VU1_ASYNC_VBLANK'] = $null }
}
if ($Vu1Async -ne '0' -and -not [Environment]::GetEnvironmentVariable('PS2X_VU1_ASYNC_VBLANK', 'Process')) {   # explicit env (A/B runs) wins
    # 12-13: EE and VU1/GS worker in parallel. lag + depth 4: the worker may trail up to 4 VBlanks (GTA draws one
    # frame per 2-5 VBlanks as one VIF1 job); PATH3 is queued on the worker and CSR reads (the game only reads the
    # FIELD bit) do not drain it. Soak route, movies on: gameplay 13.3 -> 21.8-23.5 game fps, frames >50 ms per 5 s
    # 60 -> 17-27, 0 errors. Movies: the glue turns lag (and with it PATH3/CSR) off while they play.
    # Off: PS2X_VU1_ASYNC_VBLANK=drain (any value other than lag).
    $envPlan['PS2X_VU1_ASYNC_VBLANK']     = 'lag'
    $envPlan['PS2X_VU1_ASYNC_LAG_DEPTH']  = '4'
    $envPlan['PS2X_VU1_ASYNC_PATH3']      = '1'
    $envPlan['PS2X_GS_CSR_NOSYNC']        = '1'
}
if (-not [Environment]::GetEnvironmentVariable('PS2X_VU1_HLE', 'Process')) {      # an explicit env value (A/B runs) wins
    # 12-12: native VU1 skin/ped pipeline (skinhle fd3706d, bit-exact on 3 captures). Movies-on bike route:
    # gameplay 23 -> 28 vps, ~88k native runs, 0 rollbacks, image identical. PS2X_VU1_HLE=0 turns it off.
    $envPlan['PS2X_VU1_HLE'] = '1'
}
if (-not [Environment]::GetEnvironmentVariable('PS2X_VSYNC_CATCHUP', 'Process')) { # an explicit env value (A/B runs) wins
    # 12-12: vsync catch-up on. A VBlank more than one period late in host time fires anyway, so game time, audio
    # and the clock run at real speed while frames are slow. Soak route, movies on: game time 55% -> 80% of real
    # speed (audio_rate 26.5k -> 38.7k), 0 errors, opening cutscene matches PCSX2. PS2X_VSYNC_CATCHUP=0 turns it off.
    $envPlan['PS2X_VSYNC_CATCHUP'] = '1'
}
if ($GsThreads -gt 0) { $envPlan['PS2X_GS_THREADS'] = [string]$GsThreads }
# 12-15: player settings, <RunDir>\settings.ini (key = value; '#' starts a comment). A template with the defaults is
# written the first time. An explicit environment value (A/B and test runs) wins over the file.
$settingsPath = Join-Path $RunDir 'settings.ini'
if (-not (Test-Path -LiteralPath $settingsPath)) {
    @'
# GTA San Andreas native port: player settings. Remove the '#' in front of a line to use it.
#
# Mouse look speed (default 3.0).
# MouseSensitivity = 3.0
#
# Invert the mouse's vertical axis: 1 = on, 0 = off (default 0). F3 also toggles it while playing.
# InvertMouseY = 0
#
# 60 fps (the PCSX2 60 FPS patch, cutscenes included): 1 = on, 0 = off (default 0).
# Needs a PC fast enough to run the game above 30 fps.
# Fps60 = 0
#
# Widescreen: 1 = always 16:9, 0 = always 4:3. Unset: follows the game's Display menu.
# Widescreen = 1
#
# Start in borderless fullscreen: 1 = on, 0 = off (default 0). F11 switches while playing.
# Fullscreen = 0
#
# PC look (the PCSX2 community patches): 1 = on, 0 = off (default 0).
# NoColorFilter = no yellow tint. NoGhosting = no double image from the blur passes (keeps a slight bloom).
# NoColorFilter = 0
# NoGhosting = 0
'@ | Set-Content -LiteralPath $settingsPath -Encoding ASCII
}
$settings = @{}
foreach ($line in (Get-Content -LiteralPath $settingsPath -ErrorAction SilentlyContinue)) {
    $l = ($line -replace '#.*$', '').Trim()
    if ($l -match '^([A-Za-z0-9]+)\s*=\s*(\S+)$') { $settings[$Matches[1]] = $Matches[2] }
}
$settingEnv = [ordered]@{ MouseSensitivity = 'PS2X_MOUSE_SENS'; InvertMouseY = 'PS2X_MOUSE_INVERT_Y'; Fps60 = 'PS2X_GTA_60FPS'; Widescreen = 'PS2X_GTA_WIDESCREEN'; Fullscreen = 'PS2X_FULLSCREEN'; NoColorFilter = 'PS2X_GTA_POSTFX_OFF'; NoGhosting = 'PS2X_GTA_NO_GHOSTING' }
foreach ($key in $settingEnv.Keys) {
    $name = $settingEnv[$key]
    if (-not $settings.ContainsKey($key) -or [Environment]::GetEnvironmentVariable($name, 'Process')) { continue }
    $v = $settings[$key]
    $valid = if ($key -eq 'MouseSensitivity') { $v -match '^\d+(\.\d+)?$' -and [double]$v -gt 0 -and [double]$v -lt 1000 } else { $v -in '0', '1' }
    if ($valid) { $envPlan[$name] = $v } else { Write-Warning "settings.ini: ignoring $key = $v" }
}
# 12-11: prompts with PC key names (2005 PC wording), built from the player's own PS2 + PC text by
# Tools\gxt\New-PcKeysGxt.ps1. Generated here once if missing and the PC game is installed.
$pcKeysGxt = Join-Path $RunDir 'TEXT\AMERICAN_PCKEYS.GXT'
$envPlan['PS2X_VFS_REDIRECT'] = $null
if (-not $Ps2Prompts) {
    $gen = Join-Path $PSScriptRoot '..\..\Tools\gxt\New-PcKeysGxt.ps1'
    $pcGxt = 'C:\Program Files (x86)\Rockstar Games\GTA San Andreas\text\american.gxt'
    if (-not (Test-Path -LiteralPath $pcKeysGxt) -and (Test-Path -LiteralPath $gen) -and (Test-Path -LiteralPath $pcGxt)) {
        & $gen -Ps2Gxt (Join-Path $RunDir 'TEXT\AMERICAN.GXT') -PcGxt $pcGxt -Out $pcKeysGxt | Write-Host
    }
    if (Test-Path -LiteralPath $pcKeysGxt) { $envPlan['PS2X_VFS_REDIRECT'] = 'TEXT/AMERICAN.GXT=TEXT/AMERICAN_PCKEYS.GXT' }
}
if (-not [Environment]::GetEnvironmentVariable('PS2X_GS_BACKEND', 'Process')) {  # an explicit env value (A/B runs) wins
    if ($GsBackend -eq 'gpu') { $envPlan['PS2X_GS_BACKEND'] = 'gpu' }
}

$savedEnv = @{}
foreach ($name in $envPlan.Keys) {
    $savedEnv[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
    [Environment]::SetEnvironmentVariable($name, $envPlan[$name], 'Process')
}

Write-Host ''
Write-Host "Exe      : $Exe"
$mcShown = if ($env:PS2X_MC0_DIR) { $env:PS2X_MC0_DIR } else { Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'GTA San Andreas User Files\PS2' }
Write-Host "RunDir   : $RunDir (cwd; CD/host root = RunDir)"
Write-Host "Saves    : $mcShown"
Write-Host "argv[1]  : $ElfPath"
Write-Host "stdout   : $outLog"
Write-Host "stderr   : $errLog"
if ($TimeoutSec -gt 0) { Write-Host "Timeout  : $TimeoutSec s" } else { Write-Host 'Timeout  : none' }
Write-Host 'Env      :'
foreach ($name in $envPlan.Keys) {
    $v = $envPlan[$name]
    if ($null -eq $v) { $v = '<unset>' }
    Write-Host ("  {0,-20} = {1}" -f $name, $v)
}
Write-Host ''

# ---------------------------------------------------------------- run
$exitCode = $null
$killed   = $false
$sw = [System.Diagnostics.Stopwatch]::StartNew()
try {
    $launchExe  = $Exe
    $launchArgs = '"' + $ElfPath + '"'
    if ($RenderDoc) {
        $rdocCmd = 'C:\Program Files\RenderDoc\renderdoccmd.exe'
        $rdocDir = Join-Path $LogDir 'rdoc'
        if (-not (Test-Path -LiteralPath $rdocDir)) { New-Item -ItemType Directory -Path $rdocDir | Out-Null }
        $launchExe  = $rdocCmd
        $launchArgs = 'capture -w -d "{0}" -c "{1}" "{2}" "{3}"' -f $RunDir, (Join-Path $rdocDir $candidate), $Exe, $ElfPath
        Write-Host "RenderDoc: captures -> $rdocDir"
    }
    $proc = Start-Process -FilePath $launchExe `
                          -ArgumentList $launchArgs `
                          -WorkingDirectory $RunDir `
                          -RedirectStandardOutput $outLog `
                          -RedirectStandardError $errLog `
                          -NoNewWindow -PassThru
    $null = $proc.Handle   # cache the handle so ExitCode is available after exit (PS 5.1 quirk)
    Write-Host ("Started PID {0}" -f $proc.Id)
    # 12-16 CPU placement (A/B on a Ryzen 7 3700X). PS2X_CPU_AFFINITY=<hex mask of logical CPUs> keeps the game's
    # threads together (e.g. FF00 = the second 4-core cluster of a Ryzen 3000), so the game, VU1 and GS threads hand
    # work over through one shared cache. PS2X_CPU_PRIORITY=AboveNormal|High raises the process priority class.
    if (-not $RenderDoc) {
        $aff = [Environment]::GetEnvironmentVariable('PS2X_CPU_AFFINITY', 'Process')
        if ($aff) {
            try { $proc.ProcessorAffinity = [IntPtr][Convert]::ToInt64($aff, 16); Write-Host "CPU affinity: 0x$aff" }
            catch { Write-Warning "PS2X_CPU_AFFINITY=${aff}: $($_.Exception.Message)" }
        }
        $prio = [Environment]::GetEnvironmentVariable('PS2X_CPU_PRIORITY', 'Process')
        if ($prio) {
            try { $proc.PriorityClass = [Diagnostics.ProcessPriorityClass]$prio; Write-Host "CPU priority: $prio" }
            catch { Write-Warning "PS2X_CPU_PRIORITY=${prio}: $($_.Exception.Message)" }
        }
    }

    if ($TimeoutSec -gt 0) {
        if (-not $proc.WaitForExit($TimeoutSec * 1000)) {
            Write-Warning "Timeout of $TimeoutSec s reached - killing PID $($proc.Id)"
            if ($RenderDoc) {   # renderdoccmd waits on the game: stop the game it launched first
                Get-CimInstance Win32_Process -Filter "ParentProcessId=$($proc.Id)" | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
            }
            try { $proc.Kill() } catch { Write-Warning "Kill failed: $($_.Exception.Message)" }
            $killed = $true
            $null = $proc.WaitForExit(10000)
        }
    } else {
        $proc.WaitForExit()
    }
    try { $exitCode = $proc.ExitCode } catch { $exitCode = $null }
}
finally {
    $sw.Stop()
    foreach ($name in $savedEnv.Keys) {
        [Environment]::SetEnvironmentVariable($name, $savedEnv[$name], 'Process')
    }
}

# ---------------------------------------------------------------- summary
function Get-MatchCount {
    param([string[]]$Files, [string]$Pattern)
    $c = 0
    foreach ($f in $Files) {
        if (Test-Path -LiteralPath $f) {
            $c += @(Select-String -LiteralPath $f -Pattern $Pattern -SimpleMatch).Count
        }
    }
    return $c
}

$logs = @($outLog, $errLog)
$cNoExact   = Get-MatchCount -Files $logs -Pattern 'No exact recompiled function'
$cMissing   = Get-MatchCount -Files $logs -Pattern 'missing'
$cError     = Get-MatchCount -Files $logs -Pattern 'error'
$cUnhandled = Get-MatchCount -Files $logs -Pattern 'unhandled'

# Distinct missing PCs, in first-seen order, from both message forms:
#   "Error: No exact recompiled function for guest PC 0x..."      (lookupFunction, every miss)
#   "[guest-branch:missing-target] ... target=0x..."             (reportMissingFunction, first 16)
$pcs = New-Object System.Collections.Generic.List[string]
$seen = @{}
$rx = 'No exact recompiled function for guest PC 0x([0-9A-Fa-f]+)|\[guest-branch:missing-target\].*?\btarget=0x([0-9A-Fa-f]+)'
foreach ($f in $logs) {
    if (-not (Test-Path -LiteralPath $f)) { continue }
    foreach ($m in (Select-String -LiteralPath $f -Pattern $rx -AllMatches)) {
        foreach ($mm in $m.Matches) {
            $hex = $mm.Groups[1].Value
            if ([string]::IsNullOrEmpty($hex)) { $hex = $mm.Groups[2].Value }
            $key = ('0x' + $hex.ToUpperInvariant())
            if (-not $seen.ContainsKey($key)) {
                $seen[$key] = $true
                $pcs.Add($key)
            }
        }
    }
}

$exitText = '<unknown>'
if ($null -ne $exitCode) { $exitText = ('{0} (0x{0:X8})' -f $exitCode) }
if ($killed) { $exitText = $exitText + ' [killed by timeout]' }

Write-Host ''
Write-Host '================ run summary ================'
Write-Host ("Exit code                     : {0}" -f $exitText)
Write-Host ("Run time                      : {0:hh\:mm\:ss\.fff}" -f $sw.Elapsed)
Write-Host ("stdout                        : {0}" -f $outLog)
Write-Host ("stderr                        : {0}" -f $errLog)
Write-Host ("'No exact recompiled function': {0}" -f $cNoExact)
Write-Host ("'missing'                     : {0}" -f $cMissing)
Write-Host ("'error'                       : {0}" -f $cError)
Write-Host ("'unhandled'                   : {0}" -f $cUnhandled)
if ($pcs.Count -gt 0) {
    Write-Host ("Distinct missing-function PCs : {0} (first 20 below)" -f $pcs.Count)
    $i = 0
    foreach ($p in $pcs) {
        if ($i -ge 20) { break }
        Write-Host ("  {0}" -f $p)
        $i++
    }
} else {
    Write-Host 'Distinct missing-function PCs : none'
}
Write-Host '============================================='

if ($null -ne $exitCode) { exit $exitCode } else { exit 1 }
