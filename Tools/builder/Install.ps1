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
$builder = Join-Path $PSScriptRoot 'Build-FromIso.ps1'
$copied = Join-Path $root 'Runtime\run_2026-11-28' # the files of the disc, once they are copied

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
    if ($root -notmatch '^[A-Za-z]:\\') { throw "This folder is on a network. Move it to a drive of this PC, for example to C:\Games:`n$root" }
    foreach ($cloud in $env:OneDrive, $env:OneDriveConsumer, $env:OneDriveCommercial) {
        if ($cloud -and "$root\".StartsWith($cloud.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
            throw "This folder is in OneDrive, which would upload the 110,000 files of the build. Move it, for example to C:\Games:`n$root"
        }
    }
    if ($root.Length -gt 80) { throw "The path of this folder is too long for the build ($($root.Length) characters, at most 80). Move it, for example to C:\Games\GTASA:`n$root" }
    if ($root -match '[^\x20-\x7E]|[\[\]`;&%!^]') { throw "The path of this folder has a special character the build cannot handle. Move it, for example to C:\Games\GTASA:`n$root" }

    try { [void][IO.Directory]::CreateDirectory($logDir); [IO.File]::WriteAllText("$logDir\write-test.txt", ''); [IO.File]::Delete("$logDir\write-test.txt") }
    catch { throw "Windows does not let programs write into this folder. Move it, for example to C:\Games:`n$root" }
    try { $lock = [IO.File]::Open("$logDir\setup.lock", 'OpenOrCreate', 'ReadWrite', 'None') } # Windows frees it when this window closes
    catch { throw 'The setup is already running in another window.' }
    if (Get-Process gta_sa_native -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$root\*" }) { throw 'The game is running. Close it, then start this again.' }

    # ---- the disc: needed until its files are copied
    $done = @(if (Test-Path -LiteralPath $doneFile) { Get-Content -LiteralPath $doneFile })
    $haveDisc = $false
    if ($done -contains '3') {
        try { & $builder -Iso $copied -Root $root -From 2 -To 2 -Quiet | Out-Null; $haveDisc = $true; $Source = $copied }
        catch { Say 'Files of the game are missing in this folder, so your disc is needed again.' Yellow }
    }
    if (-not $Source) { $Source = Find-Source }
    if (-not $Source) { throw 'No disc image was chosen. Drop your .iso file on "Play GTA San Andreas.cmd".' }
    if (-not (Test-Path -LiteralPath $Source)) { throw "Not found: $Source" }
    if ((Test-Path -LiteralPath $Source -PathType Leaf) -and [IO.Path]::GetFileName($Source) -eq 'SLUS_209.46') { $Source = Split-Path -Parent $Source }
    if ((Test-Path -LiteralPath $Source -PathType Leaf) -and [IO.Path]::GetExtension($Source) -ne '.iso') {
        throw "This is not an .iso file: $Source`nUnpack a .zip, .7z or .rar first. A .bin/.cue has to be converted to .iso."
    }
    if ($haveDisc) { Say 'The files of your disc are already copied.' } else { Say "Your disc: $Source" }
    $free = (New-Object IO.DriveInfo $root.Substring(0, 1)).AvailableFreeSpace
    # Asked at every start until the game is compiled (step 10): what is left to do after a stop needs room, too.
    $need = if (-not $done) { 15GB } elseif ($done -notcontains '10') { 5GB } else { 0 }
    if ($free -lt $need) { throw ('Drive {0}: has {1:N1} GB free; the setup needs {2} GB. Make room, then start this again.' -f $root.Substring(0, 1), ($free / 1GB), ($need / 1GB)) }
    $memory = [Math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB)
    if ($memory -lt 15) { Say "This PC has $memory GB of memory. The build was only tested with 16 GB; it may run out. Close all other programs." Yellow }
    # 1 = on. It cannot be asked whether it will let the finished game start: the game is built here and has no signature.
    $control = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CI\Policy' -ErrorAction SilentlyContinue
    if ($control -and $control.PSObject.Properties['VerifiedAndReputablePolicyState'] -and $control.VerifiedAndReputablePolicyState -eq 1) {
        Say 'Smart App Control of Windows 11 is on. It blocks programs that no known company has signed, so it may block this game, too.' Yellow
    }

    # ---- the tools
    $vs = Find-VisualStudio
    $vsCmake = 'Common7\IDE\CommonExtensions\Microsoft\CMake'
    $vsReady = $vs -and (Test-Path "$vs\$vsCmake\Ninja\ninja.exe") -and (Test-Path "$vs\$vsCmake\CMake\bin\cmake.exe")
    if ($vsReady -and -not (Test-Path "${env:ProgramFiles(x86)}\Windows Kits\10\Include\*\um\Windows.h")) {
        throw 'Visual Studio is there, but without the Windows SDK. Open "Visual Studio Installer", choose Modify and tick "Windows 11 SDK" (the newest).'
    }
    $git = Get-Command git -ErrorAction SilentlyContinue
    if (-not $vsReady -or -not $git) {
        Say "`nYour PC has to build the game itself. For that it needs these free tools:" Yellow
        if (-not $vsReady) { Say '  - Microsoft Visual Studio 2022 Build Tools with C++ and CMake (about 7 GB)' Yellow }
        if (-not $git) { Say '  - Git (about 60 MB)' Yellow }
        $byHand = "Install them yourself, then start this again:`n  https://aka.ms/vs/17/release/vs_BuildTools.exe  (tick `"Desktop development with C++`")`n  https://git-scm.com/download/win"
        if ($vs -and -not $vsReady) { throw "Visual Studio is there, but without its CMake tools. Open `"Visual Studio Installer`", choose Modify and tick `"C++ CMake tools for Windows`"." }
        if (-not (Get-Command winget -ErrorAction SilentlyContinue)) { throw $byHand }
        Say 'Windows will ask for permission. Without the administrator password of this PC they cannot be installed.'
        if (-not (Ask 'Download and install them now with winget, the package manager of Windows?')) { throw $byHand }
        $code = 0
        if (-not $git) { winget install --id Git.Git -e --source winget; $code = $LASTEXITCODE }
        if (-not $vsReady) {
            winget install --id Microsoft.VisualStudio.2022.BuildTools -e --source winget --override '--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.VC.CMake.Project --includeRecommended --addProductLang En-us'
        }
        if (-not $vsReady -and $LASTEXITCODE) { $code = $LASTEXITCODE }
        Update-Path
        $vs = Find-VisualStudio
        if (-not $vs -or -not (Test-Path "$vs\$vsCmake\Ninja\ninja.exe") -or -not (Get-Command git -ErrorAction SilentlyContinue)) {
            if ($code -and $code -ne 3010) { throw ("The tools were not installed (0x{0:X8}). Check the internet connection, choose Yes when Windows asks for permission, then start this again. Otherwise:`n$byHand" -f $code) } # 3010: restart
            throw "The tools are not complete yet. If Windows asks for a restart, restart and start this again. Otherwise:`n$byHand"
        }
    }
    $env:Path = "$vs\$vsCmake\CMake\bin;$env:Path" # before any other CMake of this PC, which can be too old

    # ---- the second half of the project (branch runtime)
    # Git refuses folders of another owner. Only on a drive that knows no owners (exFAT, FAT32) this check cannot work and is left out.
    if ((New-Object IO.DriveInfo $root.Substring(0, 1)).DriveFormat -notin 'NTFS', 'ReFS') {
        $env:GIT_CONFIG_COUNT = '1'; $env:GIT_CONFIG_KEY_0 = 'safe.directory'; $env:GIT_CONFIG_VALUE_0 = '*'
    }
    $ErrorActionPreference = 'Continue' # git writes its progress to stderr
    if (-not (Test-Path -LiteralPath (Join-Path $runtime 'ps2xRecomp'))) {
        Say "`nDownloading the PS2 runtime from GitHub"
        # Under another name until it is complete: a window closed in between must not leave half of it.
        $part = "$runtime.part"
        if (Test-Path -LiteralPath $part) { Remove-Item -Recurse -Force -LiteralPath $part }
        if (Test-Path -LiteralPath $runtime) { throw "This folder is not complete. Delete it, then start this again:`n$runtime" }
        git clone --quiet --depth 1 -b runtime $repo $part
        if ($LASTEXITCODE) { throw 'The download from GitHub did not work. Check the internet connection and start this again.' }
        foreach ($try in 1..5) { # a virus scanner can still be reading the new files
            Move-Item -LiteralPath $part -Destination $runtime -ErrorAction SilentlyContinue
            if (Test-Path -LiteralPath $runtime) { break }
            Start-Sleep 2
        }
        if (-not (Test-Path -LiteralPath $runtime)) { throw "Another program is using the new files. Start this again.`n$part" }
    } else {
        git -C $runtime pull --quiet --ff-only
        if ($LASTEXITCODE) { Say 'Looking for a newer PS2 runtime on GitHub did not work; going on with the one that is here.' Yellow }
    }
    $ErrorActionPreference = 'Stop'

    # ---- the steps
    # The recompile only has to be done again when the recompiler or its settings changed.
    $stampText = (git -C $runtime rev-parse 'HEAD:ps2xRecomp') + ((Get-ChildItem (Join-Path $root 'Builds\config') -File | Sort-Object Name |
        ForEach-Object { (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA1).Hash }) -join '')
    $sha = [Security.Cryptography.SHA1]::Create()
    $stamp = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::ASCII.GetBytes($stampText))).Replace('-', '').Substring(0, 12)
    $names = @{ 1 = 'Checking the PC'; 2 = 'Checking the disc'; 3 = 'Copying the disc (4.2 GB)'; 4 = 'Preparing the game program'; 5 = 'Preparing its parts'
        6 = 'Preparing its parts'; 7 = 'Settings of the translator'; 8 = 'Translating the game for the PC'; 9 = 'Connecting the parts'
        10 = 'Compiling (the long one: 45 minutes to 2 hours)'; 11 = 'Finishing'; 12 = 'Finishing' }
    # Keeps the PC from going to sleep while this window is open.
    $power = Add-Type -Name Power -Namespace GtaInstall -PassThru -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint flags);
[DllImport("kernel32.dll")] public static extern IntPtr GetStdHandle(int which);
[DllImport("kernel32.dll")] public static extern bool GetConsoleMode(IntPtr handle, out uint mode);
[DllImport("kernel32.dll")] public static extern bool SetConsoleMode(IntPtr handle, uint mode);
'@
    [void]$power::SetThreadExecutionState([uint32]2147483649)
    # A click into this window must not stop the setup (Windows 10 marks text then and lets the program wait): no quick edit.
    $console = $power::GetStdHandle(-10); $mode = [uint32]0
    if ($power::GetConsoleMode($console, [ref]$mode)) { [void]$power::SetConsoleMode($console, [uint32](($mode -bor 0x80) -band 0xFFFFFFBFL)) }
    Remove-Item -LiteralPath (Join-Path $logDir 'ready.txt') -ErrorAction SilentlyContinue # stopped now, the next start goes on here
    $start = Get-Date
    foreach ($n in 1..$To) {
        $key = if ($n -eq 8) { "8 $stamp" } else { "$n" }
        if ($n -in 2, 3) { if ($haveDisc) { continue } } # both again for another disc, also if only one of them was done
        elseif ($n -eq 8 -and $done -contains $key) { continue } # the others are quick, or go on where they stopped
        Say ("`n[{0} of 12] {1}" -f $n, $names[$n]) Cyan
        try { & $builder -Iso $Source -Root $root -Ps2Recomp $runtime -From $n -To $n -Force -Quiet }
        catch { if ($n -eq 2) { throw "$($_.Exception.Message)`n`nThen drop the right .iso file on `"Play GTA San Andreas.cmd`"." } else { throw } }
        Add-Content -LiteralPath $doneFile -Value $key -Encoding ASCII
    }
    $time = (Get-Date) - $start
    Say ("`nDone in {0} h {1} min." -f [int][Math]::Floor($time.TotalHours), $time.Minutes) Green
    if ($To -lt 12) { exit 0 }
    Set-Content -LiteralPath (Join-Path $logDir 'ready.txt') -Value (Get-Date -Format s) -Encoding ASCII
    Say 'From now on, "Play GTA San Andreas.cmd" starts the game directly.' Green
    Say 'The first start can take a little longer while the graphics driver prepares itself (on some graphics cards up to a minute).'
    exit 0
}
catch {
    Say "`n$($_.Exception.Message)" Red
    Say "`nWhat is finished is kept: open `"Play GTA San Andreas.cmd`" again to go on from here." Yellow
    if ($done) { Say "If it stops here again, please open an issue with this text: https://github.com/EDINMYERS/gta-sa-native-port/issues`nThe log files are in $logDir" }
    exit 1
}
