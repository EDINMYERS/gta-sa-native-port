# Sets the game up from the player's own disc: "Play GTA San Andreas.cmd" in the main folder starts this.
# It gets what is missing (asking first), then runs Build-FromIso.ps1 one step after the other and remembers what is done:
# after a stop or an error, start it again and it goes on from there. Nothing of the game is ever downloaded.
param(
    [string]$Source = $env:GTA_SOURCE,  # .iso, or a folder or drive with the files of the disc
    [int]$To = 12,                      # last step to run (for tests)
    [switch]$NoQuestions                # for tests: never ask, stop instead
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..')).TrimEnd('\')
$repo = 'https://github.com/EDINMYERS/gta-sa-native-port.git'
$runtime = Join-Path $root 'PS2Recomp'
$logDir = Join-Path $root 'Logs\builder'
$doneFile = Join-Path $logDir 'finished-steps.txt'

function Say([string]$text, [string]$color = 'White') { Write-Host $text -ForegroundColor $color }
function Ask([string]$question) {
    if ($NoQuestions) { return $false }
    return (Read-Host "$question [Y/N]") -match '^\s*y'
}
function Update-Path {
    $env:Path = (@([Environment]::GetEnvironmentVariable('Path', 'Machine'), [Environment]::GetEnvironmentVariable('Path', 'User'), $env:Path) | Where-Object { $_ }) -join ';'
}
function Find-VisualStudio {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { return $null }
    & $vswhere -latest -products * -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
function Find-Source {
    $iso = Get-ChildItem -LiteralPath $root -Filter *.iso -File | Select-Object -First 1
    if ($iso) { return $iso.FullName }
    foreach ($drive in [IO.DriveInfo]::GetDrives()) {
        if ($drive.IsReady -and (Test-Path -LiteralPath (Join-Path $drive.Name 'SLUS_209.46'))) { return $drive.Name }
    }
    if ($NoQuestions) { return '' }
    Say 'Choose the disc image (.iso) of your GTA San Andreas disc in the window that opens.'
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.OpenFileDialog -Property @{ Title = 'Your GTA San Andreas disc image'; Filter = 'Disc image (*.iso)|*.iso' }
    $front = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true }
    if ($dialog.ShowDialog($front) -eq 'OK') { return $dialog.FileName }
    return ''
}

try {
    Say "GTA San Andreas - setup`n" Cyan
    if ([Environment]::OSVersion.Version.Major -lt 10 -or -not [Environment]::Is64BitOperatingSystem) { throw 'This needs 64-bit Windows 10 or 11.' }
    if ($root.Length -gt 80) { throw "The path of this folder is too long for the build ($($root.Length) characters, at most 80). Move it, for example to C:\Games\GTASA:`n$root" }
    if ($root -match '[^\x20-\x7E]|[\[\]`;&%!^]') { throw "The path of this folder has a special character the build cannot handle. Move it, for example to C:\Games\GTASA:`n$root" }

    # ---- the disc
    if (-not $Source) { $Source = Find-Source }
    if (-not $Source) { throw 'No disc image was chosen. Drop your .iso file on "Play GTA San Andreas.cmd".' }
    if (-not (Test-Path -LiteralPath $Source)) { throw "Not found: $Source" }
    if ((Test-Path -LiteralPath $Source -PathType Leaf) -and [IO.Path]::GetFileName($Source) -eq 'SLUS_209.46') { $Source = Split-Path -Parent $Source }
    if ((Test-Path -LiteralPath $Source -PathType Leaf) -and [IO.Path]::GetExtension($Source) -ne '.iso') {
        throw "This is not an .iso file: $Source`nUnpack a .zip, .7z or .rar first. A .bin/.cue has to be converted to .iso."
    }
    Say "Your disc: $Source"

    # ---- the tools
    $vs = Find-VisualStudio
    $vsCmake = 'Common7\IDE\CommonExtensions\Microsoft\CMake'
    $vsReady = $vs -and (Test-Path "$vs\$vsCmake\Ninja\ninja.exe") -and (Test-Path "$vs\$vsCmake\CMake\bin\cmake.exe")
    $git = Get-Command git -ErrorAction SilentlyContinue
    if (-not $vsReady -or -not $git) {
        Say "`nYour PC has to build the game itself. For that it needs these free tools:" Yellow
        if (-not $vsReady) { Say '  - Microsoft Visual Studio 2022 Build Tools with C++ and CMake (about 7 GB)' Yellow }
        if (-not $git) { Say '  - Git (about 60 MB)' Yellow }
        $byHand = "Install them yourself, then start this again:`n  https://aka.ms/vs/17/release/vs_BuildTools.exe  (tick `"Desktop development with C++`")`n  https://git-scm.com/download/win"
        if ($vs -and -not $vsReady) { throw "Visual Studio is there, but without its CMake tools. Open `"Visual Studio Installer`", choose Modify and tick `"C++ CMake tools for Windows`"." }
        if (-not (Get-Command winget -ErrorAction SilentlyContinue)) { throw $byHand }
        if (-not (Ask 'Download and install them now with winget, the package manager of Windows?')) { throw $byHand }
        if (-not $git) { winget install --id Git.Git -e --source winget }
        if (-not $vsReady) {
            winget install --id Microsoft.VisualStudio.2022.BuildTools -e --source winget --override '--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.VC.CMake.Project --includeRecommended'
        }
        Update-Path
        $vs = Find-VisualStudio
        if (-not $vs -or -not (Test-Path "$vs\$vsCmake\Ninja\ninja.exe") -or -not (Get-Command git -ErrorAction SilentlyContinue)) {
            throw "The tools are not complete yet. If Windows asks for a restart, restart and start this again. Otherwise:`n$byHand"
        }
    }
    if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) { $env:Path = "$vs\$vsCmake\CMake\bin;$env:Path" }

    # ---- the second half of the project (branch runtime)
    $ErrorActionPreference = 'Continue' # git writes its progress to stderr
    if (-not (Test-Path -LiteralPath (Join-Path $runtime 'ps2xRecomp'))) {
        Say "`nDownloading the PS2 runtime from GitHub"
        git clone --quiet --depth 1 -b runtime $repo $runtime
        $failed = $LASTEXITCODE
    } else {
        git -C $runtime pull --quiet --ff-only
        $failed = 0 # without internet the copy that is there is used
    }
    $ErrorActionPreference = 'Stop'
    if ($failed) { throw 'The download from GitHub did not work. Check the internet connection and start this again.' }

    # ---- the steps
    New-Item -ItemType Directory -Force $logDir | Out-Null
    # The recompile only has to be done again when the recompiler or its settings changed.
    $stampText = (git -C $runtime rev-parse 'HEAD:ps2xRecomp') + ((Get-ChildItem (Join-Path $root 'Builds\config') -File | Sort-Object Name |
        ForEach-Object { (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA1).Hash }) -join '')
    $sha = [Security.Cryptography.SHA1]::Create()
    $stamp = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::ASCII.GetBytes($stampText))).Replace('-', '').Substring(0, 12)
    $names = @{ 1 = 'Checking the PC'; 2 = 'Checking the disc'; 3 = 'Copying the disc (4.2 GB)'; 4 = 'Preparing the game program'; 5 = 'Preparing its parts'
        6 = 'Preparing its parts'; 7 = 'Settings of the translator'; 8 = 'Translating the game for the PC'; 9 = 'Connecting the parts'
        10 = 'Compiling (the long one: 45 minutes to 2 hours)'; 11 = 'Finishing'; 12 = 'Finishing' }
    $done = @(if (Test-Path -LiteralPath $doneFile) { Get-Content -LiteralPath $doneFile })
    # Keeps the PC from going to sleep while this window is open.
    $power = Add-Type -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint flags);' -Name Power -Namespace GtaInstall -PassThru
    [void]$power::SetThreadExecutionState([uint32]2147483649)
    $start = Get-Date
    foreach ($n in 1..$To) {
        $key = if ($n -eq 8) { "8 $stamp" } else { "$n" }
        if ($n -in 2, 3, 4, 5, 6, 8 -and $done -contains $key) { continue } # the others are quick, or go on where they stopped
        Say ("`n[{0} of 12] {1}" -f $n, $names[$n]) Cyan
        & (Join-Path $PSScriptRoot 'Build-FromIso.ps1') -Iso $Source -Root $root -Ps2Recomp $runtime -From $n -To $n -Force -Quiet
        Add-Content -LiteralPath $doneFile -Value $key -Encoding ASCII
    }
    $time = (Get-Date) - $start
    Say ("`nDone in {0} h {1} min." -f [int][Math]::Floor($time.TotalHours), $time.Minutes) Green
    if ($To -lt 12) { exit 0 }
    Set-Content -LiteralPath (Join-Path $logDir 'ready.txt') -Value (Get-Date -Format s) -Encoding ASCII
    Say 'From now on, "Play GTA San Andreas.cmd" starts the game directly.' Green
    Say 'The first start takes longer: the window can stand still for up to a minute while the graphics driver prepares itself.'
    exit 0
}
catch {
    Say "`n$($_.Exception.Message)" Red
    Say "`nWhat is finished is kept: open `"Play GTA San Andreas.cmd`" again to go on from here." Yellow
    exit 1
}
