# Sets the game up from the player's own disc: "Play GTA San Andreas.cmd" in the main folder starts this.
# It gets what is missing (asking first), then runs Build-FromIso.ps1 one step after the other and remembers what is done:
# after a stop or an error, start it again and it goes on from there. Nothing of the game is ever downloaded.
# The window (Launcher.ps1) starts it with -Window: then it asks nothing and tells the window how far it is (Status.ps1).
param(
    [string]$Source = $env:GTA_SOURCE,  # .iso, or a folder or drive with the files of the disc
    [int]$To = 12,                      # last step to run (for tests)
    [switch]$NoQuestions,               # for tests: never ask, stop instead
    [switch]$Window,
    [switch]$InstallTools               # the player has agreed to the download of the tools
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = if ($Window) { 'SilentlyContinue' } else { 'Continue' }
. (Join-Path $PSScriptRoot 'Status.ps1')
. (Join-Path $PSScriptRoot 'CompilerEnv.ps1')
. (Join-Path $PSScriptRoot 'Folder.ps1')
if ($Window) { $NoQuestions = $true } else { $env:GTA_STATUS = '' }
$kind = 'error' # what the window shows if this stops: error, disc = another disc image is needed, tools = the build tools are missing
$folder = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..')).TrimEnd('\')
$root = ''
$repo = 'https://github.com/EDINMYERS/gta-sa-native-port.git'
$builder = Join-Path $PSScriptRoot 'Build-FromIso.ps1'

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
    if (Test-Path -LiteralPath $discFile) {
        $before = [IO.File]::ReadAllText($discFile).Trim()
        if ($before -and (Test-Path -LiteralPath $before)) { return $before }
    }
    $found = Find-Disc $root
    if ($found -or $NoQuestions) { return $found }
    Say 'Choose the disc image (.iso) of your GTA San Andreas disc in the window that opens.'
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.OpenFileDialog -Property @{ Title = 'Your GTA San Andreas disc image'; Filter = 'Disc image (*.iso)|*.iso' }
    $front = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true }
    if ($dialog.ShowDialog($front) -eq 'OK') { return $dialog.FileName }
    return ''
}

# ---- the second half of the project (branch runtime), downloaded while the disc is being copied
# Under another name until it is complete: a window closed in between must not leave half of it.
function Start-RuntimeDownload {
    if (Test-Path -LiteralPath (Join-Path $runtime 'ps2xRecomp')) {
        $process = Start-Process git -ArgumentList "-C `"$runtime`" pull --quiet --ff-only" -NoNewWindow -PassThru -RedirectStandardError "$logDir\runtime-download.log"
        $null = $process.Handle # without this Windows PowerShell forgets the exit code
        return $process
    }
    Say "`nDownloading the PS2 runtime from GitHub"
    if (Test-Path -LiteralPath $part) { Remove-Item -Recurse -Force -LiteralPath $part }
    if (Test-Path -LiteralPath $runtime) { throw "This folder is not complete. Delete it, then start this again:`n$runtime" }
    $process = Start-Process git -ArgumentList "clone --quiet --depth 1 -b runtime $repo `"$part`"" -NoNewWindow -PassThru -RedirectStandardError "$logDir\runtime-download.log"
    $null = $process.Handle
    return $process
}
# Files of a new version next to an old runtime: its translator writes the game in parts that no longer fit.
function Test-RuntimeVersion([string]$Reason) {
    if (-not (Test-Path -LiteralPath (Join-Path $runtime 'ps2xRecomp\include\ps2recomp\function_index.h'))) { throw "This version needs the newest PS2 runtime from GitHub, and $Reason" }
}
function Complete-RuntimeDownload($process) {
    $process.WaitForExit()
    $tooOld = 'the one on GitHub is older. Try again later.'
    if (Test-Path -LiteralPath (Join-Path $runtime 'ps2xRecomp')) {
        if (-not $process.ExitCode) { Test-RuntimeVersion $tooOld; return }
        Test-RuntimeVersion 'the download did not work. Check the internet connection and start this again.'
        Say 'Looking for a newer PS2 runtime on GitHub did not work; going on with the one that is here.' Yellow
        return
    }
    if ($process.ExitCode) { throw 'The download from GitHub did not work. Check the internet connection and start this again.' }
    foreach ($try in 1..5) { # a virus scanner can still be reading the new files
        Move-Item -LiteralPath $part -Destination $runtime -ErrorAction SilentlyContinue
        if (Test-Path -LiteralPath $runtime) { break }
        Start-Sleep 2
    }
    if (-not (Test-Path -LiteralPath $runtime)) { throw "Another program is using the new files. Start this again.`n$part" }
    Test-RuntimeVersion $tooOld
}

$early = $null; $download = $null; $transcript = $false
try {
    Say "GTA San Andreas - setup`n" Cyan
    Set-GtaStatus 'Checking this PC' 0
    if ([Environment]::OSVersion.Version.Major -lt 10 -or -not [Environment]::Is64BitOperatingSystem) { throw 'This needs 64-bit Windows 10 or 11.' }
    $fault = Get-FolderFault $folder
    if ($fault) { throw $fault }
    $root = Get-PlainFolder $folder # the same folder, under a name the compiler can work with
    $runtime = Join-Path $root 'PS2Recomp'
    $part = "$runtime.part"
    $logDir = Join-Path $root 'Logs\builder'
    $doneFile = Join-Path $logDir 'finished-steps.txt'
    $discFile = Join-Path $logDir 'disc.txt' # where the right disc is: after a stop nobody has to choose it again
    $unfinished = Join-Path $logDir 'unfinished.txt' # there while something is built: a finished game can be played all the same
    $copied = Join-Path $root 'Runtime\run_2026-11-28' # the files of the disc, once they are copied
    [void][IO.Directory]::CreateDirectory($logDir)
    if ("$env:TEMP$env:TMP" -match '[^\x20-\x7E]') { # C:\Users\<a name with an accent>\...: the compiler writes there, too
        $env:TEMP = $env:TMP = Join-Path $logDir 'temp'
        [void][IO.Directory]::CreateDirectory($env:TEMP)
    }
    [void](Limit-Processor $logDir) # the PC stays usable
    try { $lock = [IO.File]::Open("$logDir\setup.lock", 'OpenOrCreate', 'ReadWrite', 'None') } # Windows frees it when this window closes
    catch { throw 'The setup is already running in another window.' }
    if ($Window) { try { [void](Start-Transcript -LiteralPath "$logDir\setup-output.txt" -Force); $transcript = $true } catch { } }
    if (Get-Process gta_sa_native -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$root\*" -or $_.Path -like "$folder\*" }) { throw 'The game is running. Close it, then start this again.' }

    # ---- the disc: needed until its files are copied
    $done = @(if (Test-Path -LiteralPath $doneFile) { Get-Content -LiteralPath $doneFile })
    $haveDisc = $false
    $kind = 'disc'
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
    if ($haveDisc) { Say 'The files of your disc are already copied.' }
    else {
        # First of all: whoever has the wrong disc hears it before anything is downloaded.
        Say "Your disc: $Source"
        try { & $builder -Iso $Source -Root $root -From 2 -To 2 -Quiet }
        catch {
            if ($Window) { throw }
            throw "$($_.Exception.Message)`n`nThen drop the right .iso file on `"Play GTA San Andreas.cmd`"."
        }
        Add-Content -LiteralPath $doneFile -Value '2' -Encoding ASCII
        [IO.File]::WriteAllText($discFile, $Source)
    }
    $kind = 'error'
    if (-not $haveDisc) { # Build-FromIso.ps1 looks at it again after the copy
        $free = (New-Object IO.DriveInfo $folder.Substring(0, 1)).AvailableFreeSpace
        $here = 0L # of a copy that was stopped
        if (Test-Path -LiteralPath $copied) { foreach ($file in ([IO.DirectoryInfo]$copied).EnumerateFiles('*', 'AllDirectories')) { $here += $file.Length } }
        if ($free + $here -lt 15GB) { throw ('Drive {0}: has {1:N1} GB free; the setup needs {2:N0} GB. Make room, then start this again.' -f $folder.Substring(0, 1), ($free / 1GB), [Math]::Ceiling((15GB - $here) / 1GB)) }
    }
    $memory = [Math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB)
    if ($memory -lt 15) { Say "This PC has $memory GB of memory. The build was only tested with 16 GB; it may run out. Close all other programs." Yellow }
    # 1 = on. It cannot be asked whether it will let the finished game start: the game is built here and has no signature.
    $control = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CI\Policy' -ErrorAction SilentlyContinue
    if ($control -and $control.PSObject.Properties['VerifiedAndReputablePolicyState'] -and $control.VerifiedAndReputablePolicyState -eq 1) {
        Say 'Smart App Control of Windows 11 is on. It blocks programs that no known company has signed, so it may block this game, too.' Yellow
    }

    $start = Get-Date
    # ---- the tools
    $vs = Find-VisualStudio
    $vsCmake = 'Common7\IDE\CommonExtensions\Microsoft\CMake'
    $vsReady = $vs -and (Test-Path "$vs\$vsCmake\Ninja\ninja.exe") -and (Test-Path "$vs\$vsCmake\CMake\bin\cmake.exe")
    if ($vsReady -and -not (Test-Path "${env:ProgramFiles(x86)}\Windows Kits\10\Include\*\um\Windows.h")) {
        throw 'Visual Studio is there, but without the Windows SDK. Open "Visual Studio Installer", choose Modify and tick "Windows 11 SDK" (the newest).'
    }
    $git = Get-Command git -ErrorAction SilentlyContinue
    if ($Window -and -not $InstallTools -and (-not $vsReady -or -not $git) -and -not ($vs -and -not $vsReady) -and (Get-Command winget -ErrorAction SilentlyContinue)) {
        $kind = 'tools' # the window says what they are and asks
        throw ((@(if (-not $vsReady) { 'Visual Studio 2022 Build Tools from Microsoft: the C++ compiler and CMake (about 7 GB)' }) + @(if (-not $git) { 'Git (about 60 MB)' })) -join "`n")
    }
    if (-not $vsReady -or -not $git) {
        Say "`nYour PC has to build the game itself. For that it needs these free tools:" Yellow
        if (-not $vsReady) { Say '  - Microsoft Visual Studio 2022 Build Tools with C++ and CMake (about 7 GB)' Yellow }
        if (-not $git) { Say '  - Git (about 60 MB)' Yellow }
        $byHand = "Install them yourself, then start this again:`n  https://aka.ms/vs/17/release/vs_BuildTools.exe  (tick `"Desktop development with C++`")`n  https://git-scm.com/download/win"
        if ($vs -and -not $vsReady) { throw "Visual Studio is there, but without its CMake tools. Open `"Visual Studio Installer`", choose Modify and tick `"C++ CMake tools for Windows`"." }
        if (-not (Get-Command winget -ErrorAction SilentlyContinue)) { throw $byHand }
        Say 'Windows will ask for permission. Without the administrator password of this PC they cannot be installed.'
        if (-not $InstallTools -and -not (Ask 'Download and install them now with winget, the package manager of Windows?')) { throw $byHand }
        # The page of the window names the licences: its button is the yes that winget would ask for.
        $agreed = @(if ($InstallTools) { '--accept-package-agreements', '--accept-source-agreements', '--disable-interactivity' })
        $codes = @()
        if (-not $git) {
            Set-GtaStatus 'Installing Git'
            winget install --id Git.Git -e --source winget @agreed
            $codes += $LASTEXITCODE
        }
        if (-not $vsReady) {
            Set-GtaStatus 'Installing the build tools from Microsoft. This can take a while. A window of Microsoft shows how far it is.'
            winget install --id Microsoft.VisualStudio.2022.BuildTools -e --source winget @agreed --override '--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.VC.CMake.Project --includeRecommended --addProductLang En-us'
            $codes += $LASTEXITCODE
        }
        Update-Path
        $vs = Find-VisualStudio
        if (-not $vs -or -not (Test-Path "$vs\$vsCmake\Ninja\ninja.exe") -or -not (Get-Command git -ErrorAction SilentlyContinue)) {
            $failed = @($codes | Where-Object { $_ -notin 0, 3010, 0x8A150109, 0x8A15010A }) # the last three: only a restart is missing
            if ($failed) { throw "The tools were not installed ($(($failed | ForEach-Object { '0x{0:X8}' -f $_ }) -join ', ')). Check the internet connection, choose Yes when Windows asks for permission, and start this again.`n`nIf that does not help:`n$byHand" }
            throw "The tools are not complete yet. Restart the PC, then start this again.`n`nIf that does not help:`n$byHand"
        }
    }
    $env:Path = "$vs\$vsCmake\CMake\bin;$env:Path" # before any other CMake of this PC, which can be too old

    # ---- the second half of the project (branch runtime)
    # Git refuses folders of another owner. Only on a drive that knows no owners (exFAT, FAT32) this check cannot work and is left out.
    if ((New-Object IO.DriveInfo $folder.Substring(0, 1)).DriveFormat -notin 'NTFS', 'ReFS') {
        $env:GIT_CONFIG_COUNT = '1'; $env:GIT_CONFIG_KEY_0 = 'safe.directory'; $env:GIT_CONFIG_VALUE_0 = '*'
    }
    if ($To -lt 3) { exit 0 }
    $download = Start-RuntimeDownload
    if (-not $haveDisc) {
        Say "`nCopying the disc (4.2 GB)" Cyan
        & $builder -Iso $Source -Root $root -From 3 -To 3 -Force -Quiet
        Add-Content -LiteralPath $doneFile -Value '3' -Encoding ASCII
    } else { Set-GtaProgress 'copy' 1 -Skip }
    Set-GtaProgress 'runtime'
    Complete-RuntimeDownload $download

    # ---- the steps
    # The recompile only has to be done again when the recompiler or its settings changed.
    $stampText = (git -C $runtime rev-parse 'HEAD:ps2xRecomp') + ((@(Get-ChildItem (Join-Path $root 'Builds\config') -File | Sort-Object Name) +
        (Get-Item -LiteralPath (Join-Path $PSScriptRoot 'RecompConfigs.ps1')) | ForEach-Object { (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA1).Hash }) -join '')
    $sha = [Security.Cryptography.SHA1]::Create()
    $stamp = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::ASCII.GetBytes($stampText))).Replace('-', '').Substring(0, 12)
    $names = @{ 1 = 'Checking the PC'; 2 = 'Checking the disc'; 3 = 'Copying the disc (4.2 GB)'; 4 = 'Preparing the game program'; 5 = 'Preparing its parts'
        6 = 'Preparing its parts'; 7 = 'Settings of the translator'; 8 = 'Translating the game for the PC'; 9 = 'Connecting the parts'
        10 = 'Compiling (the long one: 10 minutes to an hour)'; 11 = 'Finishing'; 12 = 'Finishing' }
    # Keeps the PC from going to sleep while this window is open.
    $power = Add-Type -Name Power -Namespace GtaInstall -PassThru -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint flags);
[DllImport("kernel32.dll")] public static extern IntPtr GetStdHandle(int which);
[DllImport("kernel32.dll")] public static extern bool GetConsoleMode(IntPtr handle, out uint mode);
[DllImport("kernel32.dll")] public static extern bool SetConsoleMode(IntPtr handle, uint mode);
[DllImport("kernel32.dll")] public static extern uint SetErrorMode(uint mode);
'@
    # No error boxes of Windows for the compilers: "Stop" ends some of them while they are just starting ("cmd.exe - Application Error"). Everything started from here takes it over.
    [void]$power::SetErrorMode(3)
    [void]$power::SetThreadExecutionState([uint32]2147483649)
    # A click into this window must not stop the setup (Windows 10 marks text then and lets the program wait): no quick edit.
    $console = $power::GetStdHandle(-10); $mode = [uint32]0
    if ($power::GetConsoleMode($console, [ref]$mode)) { [void]$power::SetConsoleMode($console, [uint32](($mode -bor 0x80) -band 0xFFFFFFBFL)) }
    [IO.File]::WriteAllText($unfinished, '') # stopped now, the next start goes on here
    # The runtime needs nothing from the disc: it is compiled in a process of its own while the game is being translated. With
    # little memory step 10 does it. A failure is not looked at here: step 10 tries it again and says what is wrong.
    if ($To -ge 10 -and $memory -ge 12 -and -not (Test-Path -LiteralPath (Join-Path $root 'Builds\native\build\Release\gta_sa_native.exe'))) {
        $status = $env:GTA_STATUS; $env:GTA_STATUS = ''
        $early = Start-Process (Join-Path $PSHOME 'powershell.exe') -NoNewWindow -PassThru -RedirectStandardOutput "$logDir\runtime-compile.txt" -RedirectStandardError "$logDir\runtime-compile.err.txt" `
            -ArgumentList ('-NoLogo -NoProfile -ExecutionPolicy Bypass -File "{0}" -Native "{1}" -Runtime "{2}" -Vs "{3}" -LogDir "{4}" -RuntimeOnly' -f (Join-Path $PSScriptRoot 'Compile-Port.ps1'), (Join-Path $root 'Builds\native'), $runtime, $vs, $logDir)
        $null = $early.Handle
        $env:GTA_STATUS = $status
    }
    $global:GtaNoRuntimeStep = -not $early # compiled before, or by step 10
    foreach ($n in 1..$To) {
        if ($n -in 2, 3) { continue } # done above
        $key = if ($n -eq 8) { "8 $stamp" } else { "$n" }
        if ($n -eq 8 -and $done -contains $key) { Set-GtaProgress 'translate' 1 -Skip; continue } # the others are quick, or go on where they stopped
        Say ("`n[{0} of 12] {1}" -f $n, $names[$n]) Cyan
        if ($n -eq 10 -and $early) {
            # With few processor threads the runtime can take some minutes more than the translation: the bar goes on with its parts.
            # While it still downloads its libraries nothing says how far it is: a third of the step goes by the clock.
            $wait = [Diagnostics.Stopwatch]::StartNew()
            while (-not $early.WaitForExit(1000)) {
                Set-GtaProgress 'connect' ((1 - [Math]::Exp(-$wait.Elapsed.TotalSeconds / 60)) / 3 + (Get-NinjaPart "$logDir\compile-runtime.log") * 2 / 3)
            }
            $early = $null
        }
        $watch = [Diagnostics.Stopwatch]::StartNew()
        & $builder -Iso $Source -Root $root -Ps2Recomp $runtime -From $n -To $n -Force -Quiet
        Add-Content -LiteralPath $doneFile -Value $key -Encoding ASCII
        # The translator of the versions before 2026-12-27 was built here; nothing uses it any more.
        if ($n -eq 8) { Remove-Item -LiteralPath (Join-Path $runtime 'out\build-builder') -Recurse -Force -ErrorAction SilentlyContinue }
        Say ('step {0}: {1:N0} s' -f $n, $watch.Elapsed.TotalSeconds) DarkGray
    }
    $time = (Get-Date) - $start
    Say ("`nDone in {0} h {1} min." -f [int][Math]::Floor($time.TotalHours), $time.Minutes) Green
    if ($To -lt 12) { exit 0 }
    Set-Content -LiteralPath (Join-Path $logDir 'ready.txt') -Value (Get-Date -Format s) -Encoding ASCII
    Remove-Item -LiteralPath $unfinished
    Say 'From now on, "Play GTA San Andreas.cmd" starts the game directly.' Green
    Say 'The first start can take a little longer while the graphics driver prepares itself (on some graphics cards up to two minutes).'
    exit 0
}
catch {
    $message = $_.Exception.Message
    if ($root) { $message = $message.Replace($root, $folder) } # the player knows the folder by its own name
    Say "`n$message" Red
    if ($Window) {
        # The window has buttons for what the console explains.
        $message = $message -replace '(?i)start (this|it) again', 'press "Go on"' -replace '(?i)Choose the disc image[^.]*\.', 'Choose your .iso.' `
            -replace [regex]::Escape('Drop your .iso file on "Play GTA San Andreas.cmd".'), 'Choose your .iso.'
        Set-GtaStatus $message -State $kind
        exit 1
    }
    Say "`nWhat is finished is kept: open `"Play GTA San Andreas.cmd`" again to go on from here." Yellow
    if ($done) { Say "If it stops here again, please open an issue with this text: https://github.com/EDINMYERS/gta-sa-native-port/issues`nThe log files are in $folder\Logs\builder" }
    exit 1
}
finally {
    $ErrorActionPreference = 'Continue' # taskkill complains about processes that end by themselves meanwhile
    foreach ($process in $early, $download) { # nothing of this may go on alone
        if ($process -and -not $process.HasExited) { & "$env:SystemRoot\System32\taskkill.exe" /T /F /PID $process.Id 2>&1 | Out-Null }
    }
    if ($transcript) { try { [void](Stop-Transcript) } catch { } }
}
