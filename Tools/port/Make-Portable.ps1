# Makes a folder with the GTA SA port that runs on another Windows 10/11 x64 PC: copy it there, double-click
# "Play GTA San Andreas.cmd". Nothing is installed, there or here.
#   powershell -ExecutionPolicy Bypass -File Make-Portable.ps1 -Out D:\GTASA
#   ... -Out D:\GTASA -WithMyGameFiles     also your own disc files (4.2 GB), for your own second PC
# Works from Tools\port of the folder the setup built the game in, and from the folder that holds both branches (README.md).
# Run it again on the same folder to bring in a new build; game, settings.ini and Logs stay as they are.
#
#   <Out>\Play GTA San Andreas.cmd, README.txt    from port\portable; MODS.md from the project
#   <Out>\port\    exe, Microsoft's C++ runtime DLLs, Start-GtaSaNative.ps1 (the same launcher as here), game-files.txt
#   <Out>\game\    the player's own disc files; empty without -WithMyGameFiles
param(
    [Parameter(Mandatory)][string]$Out,
    [switch]$WithMyGameFiles,
    [string]$Exe = '',   # default Builds\native\build\Release\gta_sa_native.exe
    [string]$RunDir = '' # default Runtime\run_2026-11-28
)
$ErrorActionPreference = 'Stop'
$project = foreach ($dir in 'game', '..\..') {
    $full = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot $dir))
    if (Test-Path -LiteralPath "$full\Builds\native\Start-GtaSaNative.ps1") { $full; break }
}
if (-not $project) { throw "$PSScriptRoot is not part of the project: Builds\native is not where it should be" }
$native = Join-Path $project 'Builds\native'
$templates = Join-Path $PSScriptRoot 'portable'
if (-not $Exe) { $Exe = Join-Path $native 'build\Release\gta_sa_native.exe' }
if (-not $RunDir) { $RunDir = Join-Path $project 'Runtime\run_2026-11-28' }
$launcher = Join-Path $native 'Start-GtaSaNative.ps1'
$list = Join-Path $templates 'game-files.txt'

if (-not (Test-Path -LiteralPath $Exe)) { throw "The game is not built yet. Open `"Play GTA San Andreas.cmd`" first.`n$Exe" }
if (-not (Select-String -LiteralPath $launcher -Pattern 'game-files.txt' -SimpleMatch -Quiet)) {
    throw "$launcher is from an older version, which does not know the portable folder"
}
$names = @()
if ($WithMyGameFiles) {
    # Only what is on the disc: the run folder also holds screenshots and settings of this PC. Plus the prompts with PC key
    # names, made here from the player's own two games.
    $names = @([IO.File]::ReadAllLines($list) | ForEach-Object { ($_ -split ' ', 2)[1] })
    $missing = @($names | Where-Object { -not (Test-Path -LiteralPath (Join-Path $RunDir $_)) })
    if ($missing) { throw "$($missing.Count) files of the game are missing in ${RunDir}, for example $($missing[0])" }
    if (Test-Path -LiteralPath "$RunDir\TEXT\AMERICAN_PCKEYS.GXT") { $names += 'TEXT\AMERICAN_PCKEYS.GXT' }
}
# The exe needs MSVCP140.dll, VCRUNTIME140.dll and VCRUNTIME140_1.dll, which a clean Windows lacks. Microsoft allows the
# files of this folder next to a program; all of them go along (1 MB), so a new import cannot be forgotten.
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$crt = Get-ChildItem "$vs\VC\Redist\MSVC\*\x64\Microsoft.VC143.CRT" -Directory | Sort-Object { [version]$_.Parent.Parent.Name } | Select-Object -Last 1
if (-not $crt) { throw "no Microsoft.VC143.CRT folder below $vs\VC\Redist\MSVC" }

$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$port = Join-Path $Out 'port'
$game = Join-Path $Out 'game'
if ((Test-Path -LiteralPath $Out) -and @(Get-ChildItem -LiteralPath $Out -Force).Count -gt 0 -and -not (Test-Path -LiteralPath "$port\game-files.txt")) {
    throw "$Out is not empty and not a folder made by this script: choose another one"
}
foreach ($d in $port, $game) { [void][IO.Directory]::CreateDirectory($d) }

Copy-Item -LiteralPath $list, $launcher, (Join-Path $project 'Tools\gxt\New-PcKeysGxt.ps1') -Destination $port -Force
Copy-Item -LiteralPath (Get-ChildItem -LiteralPath $crt.FullName -Filter *.dll).FullName -Destination $port -Force
Copy-Item -LiteralPath $Exe -Destination $port -Force
Copy-Item -LiteralPath "$templates\Play GTA San Andreas.cmd", "$templates\README.txt", "$project\MODS.md" -Destination $Out -Force
$hint = 'PUT YOUR GAME FILES HERE.txt'
if (-not $WithMyGameFiles) {
    if (-not (Test-Path -LiteralPath "$game\SLUS_209.46")) { Copy-Item -LiteralPath "$templates\$hint" -Destination $game -Force }
} else {
    $n = 0
    foreach ($name in $names) {
        Write-Progress 'Copying your game files' $name -PercentComplete (100 * $n++ / $names.Count)
        $to = Join-Path $game $name
        [void][IO.Directory]::CreateDirectory((Split-Path $to))
        Copy-Item -LiteralPath (Join-Path $RunDir $name) -Destination $to -Force
    }
    Write-Progress 'Copying your game files' -Completed
}
if (Test-Path -LiteralPath "$Out\Logs") {
    'The folder Logs in it comes from games played here and holds folder names of this PC: leave it out when you copy.'
}
$filled = Test-Path -LiteralPath "$game\SLUS_209.46"

$gb = '{0:N1}' -f ((Get-ChildItem -LiteralPath $Out -Recurse -File | Measure-Object Length -Sum).Sum / 1GB)
"Ready: $Out ($gb GB). Copy the whole folder to the other PC and double-click `"Play GTA San Andreas.cmd`"."
if ($filled) { 'It holds your own copy of the game: it is for your own use on your own PCs. Do not pass it on.' }
else { 'The game files are not in it. They come from the disc of whoever plays: README.txt says how. The exe holds code translated from the game: personal use only, do not pass it on.' }
