# Can the game be made in this folder? The window asks that before anything is chosen, the setup before anything is copied.
# Returns what is wrong in the words of a player, '' if nothing is.
function Get-FolderFault([string]$Root) {
    $move = 'Move the whole folder of the port, for example to C:\Games'
    if ($Root -notmatch '^[A-Za-z]:\\') { return "This folder is on a network. $move`:`n$Root" }
    foreach ($cloud in $env:OneDrive, $env:OneDriveConsumer, $env:OneDriveCommercial) {
        if ($cloud -and "$Root\".StartsWith($cloud.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
            return "This folder is in OneDrive, which would upload everything the setup makes (about 8 GB). $move`:`n$Root"
        }
    }
    if ($Root -match '[\[\]`]') { return "The path of this folder has a [, a ] or a `` in it, which Windows PowerShell cannot handle. Rename that folder, or move the port to C:\Games:`n$Root" }
    if ($Root.Length -gt 120) { return "The path of this folder is too long ($($Root.Length) characters, at most 120). $move`:`n$Root" }
    try {
        $test = "$Root\write-test-$PID.txt"
        [IO.File]::WriteAllText($test, ''); [IO.File]::Delete($test)
    } catch { return "Windows does not let programs write into this folder. $move`:`n$Root" }
    return ''
}

# The disc nobody has to be asked about: the only .iso in the folder of the port with the program of the game in it, else the only
# drive with the disc. A single .iso that is something else is taken as well: the setup says what is wrong with it. '' = the player chooses.
function Find-Disc([string]$Root) {
    $images = @(([IO.DirectoryInfo]$Root).GetFiles('*.iso') | Where-Object { $_.Extension -eq '.iso' } | ForEach-Object { $_.FullName })
    $right = @(foreach ($image in $images) {
        try { if ((& "$(Split-Path $PSScriptRoot)\Expand-Ps2Iso.ps1" -Iso $image -List | Out-String) -match '(?m)^SLUS_209\.46\s') { $image } } catch { } # not a DVD
    })
    if ($right.Count -eq 0) {
        # Not every drive: one on the network that is not there answers after half a minute.
        $right = @(foreach ($drive in [IO.DriveInfo]::GetDrives()) {
            if ($drive.DriveType -in 'CDRom', 'Removable' -and $drive.IsReady -and [IO.File]::Exists("$($drive.Name)SLUS_209.46")) { $drive.Name }
        })
        if ($right.Count -eq 0) { $right = $images }
    }
    if ($right.Count -eq 1) { return $right[0] }
    return ''
}

# The compiler and its helpers only know simple paths: letters without accents, nothing like & or %, and not too long. Every other
# folder (the Downloads of somebody whose name has an accent) gets a second name for them: a junction in C:\ProgramData. It needs no
# administrator, takes no space and stays, because the finished files of the compiler name it.
$secondNames = @(foreach ($place in $env:ProgramData, $env:PUBLIC) {
    if ($place -and $place -notmatch "[^A-Za-z0-9 ._()\\:-]") { Join-Path $place 'GtaSaPort' }
})
# Takes away the names of folders that were deleted or moved. That removes only the junction, never what it leads to.
function Remove-DeadNames {
    foreach ($names in $secondNames) {
        if (-not [IO.Directory]::Exists($names)) { continue }
        try {
            foreach ($old in [IO.Directory]::GetDirectories($names)) {
                if (-not ([IO.File]::GetAttributes($old) -band [IO.FileAttributes]::ReparsePoint)) { continue }
                # Exists() says yes to a junction that leads nowhere. Looking into it does not.
                try { [void][IO.Directory]::GetFileSystemEntries($old) } catch [IO.DirectoryNotFoundException] { [IO.Directory]::Delete($old, $false) }
            }
            if (-not [IO.Directory]::GetFileSystemEntries($names)) { [IO.Directory]::Delete($names, $false) }
        } catch { } # somebody else is using it
    }
}
function Get-PlainFolder([string]$Root) {
    Remove-DeadNames
    if ($Root.Length -le 80 -and $Root -notmatch "[^A-Za-z0-9 ._()\\:-]") { return $Root }
    $hash = [BitConverter]::ToString([Security.Cryptography.SHA1]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($Root.ToLowerInvariant()))).Replace("-", "").Substring(0, 8)
    $test = "link-test-$PID.txt"
    [IO.File]::WriteAllText("$Root\$test", "")
    try {
        foreach ($names in $secondNames) {
            $link = Join-Path $names $hash
            if ([IO.File]::Exists("$link\$test")) { return $link } # it is there and leads here
            try {
                [void][IO.Directory]::CreateDirectory($names)
                if ([IO.Directory]::Exists($link)) { [IO.Directory]::Delete($link, $false) } # it leads elsewhere
                # Through variables and with ! instead of %: cmd does not look at the characters of the path then.
                $env:GTA_LINK = $link; $env:GTA_LINK_TO = $Root
                cmd /d /v:on /c "mklink /J ""!GTA_LINK!"" ""!GTA_LINK_TO!""" *> $null
            } catch { } finally { Remove-Item Env:GTA_LINK, Env:GTA_LINK_TO -ErrorAction SilentlyContinue }
            if ([IO.File]::Exists("$link\$test")) { return $link }
        }
    } finally { [IO.File]::Delete("$Root\$test") }
    throw "The compiler cannot work in this folder, because its path has a special letter or is long. Move the whole folder of the port, for example to C:\Games:`n$Root"
}
