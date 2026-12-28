# The environment of the C++ compiler, for this process only: what vcvars64.bat changes and nothing else. Letters that the text
# window does not know (a user name in another alphabet, for example in TEMP) come back as "?" through cmd.
function Enter-CompilerEnv([string]$Vs) {
    if ($env:GTA_COMPILER_ENV -eq $Vs -and (Get-Command cl.exe -ErrorAction SilentlyContinue)) { return }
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
    $env:GTA_COMPILER_ENV = $Vs
}
# Settings of other projects on this PC (another compiler, extra compiler options, vcpkg) must not get into this build.
function Clear-ForeignSettings {
    Remove-Item Env:CC, Env:CXX, Env:CFLAGS, Env:CXXFLAGS, Env:LDFLAGS, Env:CL, Env:_CL_, Env:LINK, Env:_LINK_, Env:CMAKE_TOOLCHAIN_FILE,
        Env:CMAKE_GENERATOR_PLATFORM, Env:CMAKE_GENERATOR_TOOLSET, Env:CMAKE_GENERATOR_INSTANCE -ErrorAction SilentlyContinue
    $env:VSLANG = '1033' # compiler messages in English where that language is installed: Ninja reads them, and so do the checks here
    # File names longer than 260 characters: for the Git that CMake starts from here, not a setting of the PC. A test folder of toml11
    # needs it in a folder such as Downloads\gta-sa-native-port-project.
    $env:GIT_CONFIG_COUNT = '1'; $env:GIT_CONFIG_KEY_0 = 'core.longpaths'; $env:GIT_CONFIG_VALUE_0 = 'true'
}
# The player's PC stays usable while the setup works. "Slower, the PC stays free" in the window makes the file slower.txt.
function Test-Slower([string]$LogDir) { return Test-Path -LiteralPath (Join-Path $LogDir 'slower.txt') }
# Two processor threads are never used, half of them with "slower", and everybody else goes first. Whatever this process starts from
# now on (compiler, translator, Git) keeps to it, too. Returns the number of threads for the work; GTA_JOBS=3 makes it at most 3.
function Limit-Processor([string]$LogDir) {
    $all = [Math]::Min(64, [Environment]::ProcessorCount)
    $free = if (Test-Slower $LogDir) { [Math]::Ceiling($all / 2) } else { 2 }
    $free = [int][Math]::Min($free, [Math]::Floor($all / 2))
    $me = [Diagnostics.Process]::GetCurrentProcess()
    try { $me.PriorityClass = 'BelowNormal' } catch { }
    $mask = if ($all -eq 64) { -1L } else { (1L -shl $all) - 1 }
    try { $me.ProcessorAffinity = [IntPtr]($mask -band (-bnot ((1L -shl $free) - 1))) } catch { } # the first ones stay free
    if ([int]$env:GTA_JOBS -gt 0) { return [int][Math]::Min([int]$env:GTA_JOBS, $all - $free) }
    return $all - $free
}
# MB of memory that programs can have now, and that the PC has.
function Get-FreeMemory {
    if (-not $script:pcMemory) { Add-Type -AssemblyName Microsoft.VisualBasic; $script:pcMemory = New-Object Microsoft.VisualBasic.Devices.ComputerInfo }
    return $script:pcMemory.AvailablePhysicalMemory / 1MB
}
function Get-AllMemory { [void](Get-FreeMemory); return $script:pcMemory.TotalPhysicalMemory / 1MB }
# MB the compilers may take together: what is free now, without a reserve for the player (an eighth of the memory, a fifth with
# "slower"). On a full PC at least a part of the memory: what stands still in the background is moved out by Windows.
function Get-CompilerMemory([string]$LogDir) {
    if (Test-Slower $LogDir) { return [Math]::Max((Get-FreeMemory) - (Get-AllMemory) / 5, (Get-AllMemory) / 12) }
    return [Math]::Max((Get-FreeMemory) - (Get-AllMemory) / 8, (Get-AllMemory) / 7)
}
# What a program says when a drive is full, and the words for the player. The compiler also writes into the folder for temporary
# files, which can be on another drive.
$fullDrive = '\b(C1085|D8037|LNK1180)\b|No space left|not enough space on the disk'
function Get-FullDrive([string]$Folder) {
    $full = @(@($Folder, $env:TEMP) | ForEach-Object { $_.Substring(0, 1).ToUpper() } | Select-Object -Unique |
        Where-Object { (New-Object IO.DriveInfo $_).AvailableFreeSpace -lt 2GB } | ForEach-Object { "$_`:" })
    return "$(if ($full) { "Drive $($full -join ' and ')" } else { 'The drive' }) is full. Make room, then start this again: what is finished is kept."
}
# Why did CMake stop? It gets open-source libraries from GitHub the first time.
function Stop-AtLibraries([string]$Log, [string]$Otherwise) {
    if (Select-String -LiteralPath $Log -Pattern $fullDrive -Quiet) { throw (Get-FullDrive $Log) }
    if (Select-String -LiteralPath $Log -Pattern 'Could not resolve host|unable to access|Failed to connect|Failed to clone|early EOF|RPC failed|Connection was reset' -Quiet) {
        throw 'The download of open-source libraries from GitHub did not work. Check the internet connection and start this again.'
    }
    throw "$Otherwise`nLog file: $Log"
}
