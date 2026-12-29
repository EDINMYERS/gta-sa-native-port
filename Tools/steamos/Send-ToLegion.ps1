# Hands the finished game of this PC to your own Legion Go, Steam Deck or other device with SteamOS, over your home network.
#   powershell -ExecutionPolicy Bypass -File Send-ToLegion.ps1
#   ... -Folder D:\GTASA     another place for the folder that Make-Portable.ps1 makes (default C:\GTASA-Legion)
#   ... -DryTo D:\try        no network: writes what would be handed out into a new folder
#
# Only for your own devices: the folder holds your copy of the game. Nothing goes to the internet.
# - It listens on one address of the home network, not on all. It answers only devices of the same network, only with the code
#   that is new at every start, and after the first right code only that one device.
# - The script that the device runs is compared before it starts: this window shows the beginning of its SHA-256. The script knows
#   the SHA-256 of the list of files, and the list knows that of every file. So nobody on the way can put in something else.
# - It hands out a fixed list of files by number. No path of this PC can be asked for, and none is told.
# - It ends when the device has everything, after 30 minutes without a right request, after 50 wrong ones, or with Ctrl + C.
# - It changes nothing in Windows. The one permission it needs in the firewall is given and taken back by you.
# - The way through the home network is not encrypted: somebody in the same network could read along. Use it at home, not in a hotel or a cafe.
param(
    [string]$Folder = "$env:SystemDrive\GTASA-Legion",
    [ValidateRange(1024, 65535)][int]$Port = 8765,
    [string]$Address = '', # default: the address of the network card that leads to the router
    [string]$DryTo = ''
)
Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'
trap { Write-Host ''; Write-Host "$($_.Exception.Message)" -ForegroundColor Red; Write-Host "(line $($_.InvocationInfo.ScriptLineNumber))"; exit 1 } # the sentence alone, without the code around it
$RuleName = 'GTA SA to my Legion'
$ElfHash = '84D4980A1253C5490EBBD039EF17384AF875DE75636A21F3451951093E8FC789'
$Small = '^[A-Za-z0-9_][A-Za-z0-9_./ -]*$' # names that install.sh accepts

function New-Code { # without letters that look like others: 31 possible ones, 8 places
    $letters = 'abcdefghjkmnpqrstuvwxyz23456789'
    $random = [Security.Cryptography.RandomNumberGenerator]::Create()
    $one = New-Object byte[] 1
    $code = ''
    while ($code.Length -lt 8) { $random.GetBytes($one); if ($one[0] -lt 248) { $code += $letters[$one[0] % 31] } }
    $random.Dispose()
    $code
}
function Get-Sum([IO.Stream]$Stream) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { [BitConverter]::ToString($sha.ComputeHash($Stream)).Replace('-', '').ToLowerInvariant() } finally { $sha.Dispose() }
}
function Get-Mask([int]$Prefix) { [uint32]([math]::Pow(2, 32) - [math]::Pow(2, 32 - $Prefix)) }
function ConvertTo-Number([Net.IPAddress]$Ip) { $b = $Ip.GetAddressBytes(); [Array]::Reverse($b); [BitConverter]::ToUInt32($b, 0) }
function Test-SameNet([Net.IPAddress]$A, [Net.IPAddress]$B, [int]$Prefix) {
    $mask = Get-Mask $Prefix
    ((ConvertTo-Number $A) -band $mask) -eq ((ConvertTo-Number $B) -band $mask)
}
function Test-Private([string]$Ip) { $Ip -match '^(10\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.)' }

# The first line and the headers of a request, at most 4 KB in at most 10 seconds. $null: not a request this script answers.
function Read-Request([IO.Stream]$Stream) {
    $text = New-Object Text.StringBuilder
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($text.Length -lt 4096 -and $clock.ElapsedMilliseconds -lt 10000) { # else one that sends a letter now and then holds up everybody
        try { $b = $Stream.ReadByte() } catch { return $null } # silent for 5 seconds, or gone
        if ($b -lt 0) { return $null }
        [void]$text.Append([char]$b)
        if ($b -eq 10 -and $text.ToString().EndsWith("`r`n`r`n")) {
            $all = $text.ToString()
            if ($all -notmatch '^GET /([a-z0-9/]*) HTTP/1\.[01]\r\n') { return $null }
            $path = $Matches[1]
            $from = [long]0
            if ($all -match '(?im)^Range: *bytes=(\d{1,15})-\r$') { $from = [long]$Matches[1] }
            return New-Object PSObject -Property @{ Path = $path; From = $from }
        }
    }
    $null
}
# What the path asks for: 'script', 'list', 'done', the number of a file from 1 on, or $null.
function Resolve-Request([string]$Path, [string]$Code, [int]$Count) {
    if ($Path -ceq $Code) { return 'script' }
    if (-not $Path.StartsWith("$Code/", [StringComparison]::Ordinal)) { return $null }
    $rest = $Path.Substring($Code.Length + 1)
    if ($rest -ceq 'list' -or $rest -ceq 'done') { return $rest }
    if ($rest -match '^f/([1-9]\d{0,5})$' -and [int]$Matches[1] -le $Count) { return [int]$Matches[1] }
    $null
}
function Write-Head([IO.Stream]$Stream, [string]$Status, [string[]]$More) {
    $head = "HTTP/1.1 $Status`r`nConnection: close`r`nCache-Control: no-store`r`n" + (($More | ForEach-Object { "$_`r`n" }) -join '') + "`r`n"
    $bytes = [Text.Encoding]::ASCII.GetBytes($head)
    $Stream.Write($bytes, 0, $bytes.Length)
}
function Write-Answer([IO.Stream]$Stream, [IO.Stream]$Body, [long]$From) {
    $length = $Body.Length
    if ($From -gt 0 -and $From -ge $length) { Write-Head $Stream '416 Range Not Satisfiable' @("Content-Range: bytes */$length", 'Content-Length: 0'); return }
    $more = @('Content-Type: application/octet-stream', "Content-Length: $($length - $From)")
    if ($From -gt 0) { Write-Head $Stream '206 Partial Content' ($more + "Content-Range: bytes $From-$($length - 1)/$length") }
    else { Write-Head $Stream '200 OK' $more }
    [void]$Body.Seek($From, [IO.SeekOrigin]::Begin)
    $Body.CopyTo($Stream, 1MB)
}
function Read-Script([string]$Name) { # with the line ends of Linux, whatever Git or an editor made of them
    [IO.File]::ReadAllText((Join-Path $PSScriptRoot $Name)).Replace("`r`n", "`n")
}

# ---------------------------------------------------------------- the folder
$Folder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Folder)
if ([IO.Path]::GetPathRoot($Folder).TrimEnd('\') -eq $Folder.TrimEnd('\')) { throw "$Folder is a whole drive. Name a folder on it, for example -Folder $($Folder.TrimEnd('\'))\GTASA-Legion" }
$maker = Join-Path $PSScriptRoot '..\port\Make-Portable.ps1'
if (-not (Test-Path -LiteralPath "$Folder\port\game-files.txt")) {
    if (-not (Test-Path -LiteralPath $maker)) { throw "There is no finished game in $Folder, and Make-Portable.ps1 is not where it belongs (Tools\port)." }
    if ((Test-Path -LiteralPath $Folder) -and @(Get-ChildItem -LiteralPath $Folder -Force).Count) { throw "$Folder exists already and holds something else. Give it another name, or choose another place: -Folder D:\GTASA-Legion" }
    Write-Host "The folder $Folder does not exist yet. It gets a copy of your finished game: about 4.3 GB."
    $drive = New-Object IO.DriveInfo ([IO.Path]::GetPathRoot($Folder))
    if ($drive.AvailableFreeSpace -lt 5.5GB) { throw ('Drive {0} has {1:N1} GB free; 5.5 GB are needed. Make room, or choose another drive: -Folder D:\GTASA-Legion' -f $drive.Name, ($drive.AvailableFreeSpace / 1GB)) }
    if ((Read-Host 'Make it now? Y or N') -notmatch '^[yY]') { 'Stopped: nothing was copied and nothing was handed out.'; return }
    & $maker -Out $Folder -WithMyGameFiles | Out-Null # it speaks of another PC with Windows
} else { # made earlier: is the game on this PC a newer one by now?
    $built = Join-Path $PSScriptRoot '..\..\Builds\native\build\Release\gta_sa_native.exe'
    $here = "$Folder\port\gta_sa_native.exe"
    if ((Test-Path -LiteralPath $built) -and (Test-Path -LiteralPath $here) -and (Get-Item -LiteralPath $built).LastWriteTimeUtc -ne (Get-Item -LiteralPath $here).LastWriteTimeUtc) {
        Write-Host "The game on this PC is not the one in $Folder. Was it updated since?"
        if ((Read-Host 'Bring the version of this PC into the folder? Y or N') -match '^[yY]') { & $maker -Out $Folder | Out-Null }
    }
}
$root = (Get-Item -LiteralPath $Folder).FullName.TrimEnd('\')
$exe = "$root\port\gta_sa_native.exe"
function Get-Wrong { # what is missing or not complete, for example because the window was closed while it was copied
    if (-not (Test-Path -LiteralPath $exe)) { 'gta_sa_native.exe' }
    foreach ($line in [IO.File]::ReadAllLines("$root\port\game-files.txt")) {
        $size, $name = $line -split ' ', 2
        if (-not (Test-Path -LiteralPath "$root\game\$name") -or (Get-Item -LiteralPath "$root\game\$name" -Force).Length -ne [long]$size) { $name }
    }
}
$wrong = @(Get-Wrong)
if ($wrong.Count -and (Test-Path -LiteralPath $maker)) {
    Write-Host "$($wrong.Count) files in $root are missing or not complete, for example $($wrong[0])."
    if ((Read-Host 'Copy the game into it once more? Y or N') -match '^[yY]') { & $maker -Out $root -WithMyGameFiles | Out-Null; $wrong = @(Get-Wrong) }
}
if ($wrong.Count) { throw "$($wrong.Count) files are missing or not complete in $root, for example $($wrong[0]). Nothing was handed out." }
$files = New-Object Collections.Generic.List[object] # Path as the device gets it, and File or Bytes
$add = { param($Path, $File) $files.Add((New-Object PSObject -Property @{ Path = $Path; File = $File; Bytes = $null; Size = (Get-Item -LiteralPath $File -Force).Length; Sum = '' })) }

& $add 'port/gta_sa_native.exe' $exe
foreach ($dll in Get-ChildItem -LiteralPath "$root\port" -Filter *.dll) { & $add "port/$($dll.Name)" $dll.FullName }
foreach ($line in [IO.File]::ReadAllLines("$root\port\game-files.txt")) { $name = ($line -split ' ', 2)[1]; & $add ('game/' + $name.Replace('\', '/')) "$root\game\$name" }
if (Test-Path -LiteralPath "$root\game\TEXT\AMERICAN_PCKEYS.GXT") { & $add 'game/TEXT/AMERICAN_PCKEYS.GXT' "$root\game\TEXT\AMERICAN_PCKEYS.GXT" }
if (Test-Path -LiteralPath "$root\settings.ini") { & $add 'settings.ini' "$root\settings.ini" }
if (Test-Path -LiteralPath "$root\saves\PS2") { # only when you put your saves there yourself
    foreach ($save in Get-ChildItem -LiteralPath "$root\saves\PS2" -Recurse -File) { & $add ('saves/PS2/' + $save.FullName.Substring("$root\saves\PS2\".Length).Replace('\', '/')) $save.FullName }
}
$play = (New-Object Text.UTF8Encoding $false).GetBytes((Read-Script 'play.sh'))
$files.Add((New-Object PSObject -Property @{ Path = 'play.sh'; File = $null; Bytes = $play; Size = $play.Length; Sum = '' }))
foreach ($f in $files) { if ($f.Path.Contains('..') -or ($f.Path -notmatch $Small -and -not $f.Path.StartsWith('saves/PS2/'))) { throw "This name cannot be handed over: $($f.Path)" } }

function Open-Body($File) {
    if ($null -ne $File.Bytes) { return New-Object IO.MemoryStream (, [byte[]]$File.Bytes) }
    New-Object IO.FileStream ($File.File, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
}
$total = ($files | Measure-Object Size -Sum).Sum
$done = [long]0
foreach ($f in $files) {
    Write-Progress 'Reading your files once, for the check afterwards' $f.Path -PercentComplete (100 * $done / [math]::Max(1, $total))
    $body = Open-Body $f
    try { $f.Sum = Get-Sum $body } finally { $body.Dispose() }
    $done += $f.Size
    if ($f.Path -eq 'game/SLUS_209.46' -and $f.Sum -ne $ElfHash.ToLowerInvariant()) { throw 'SLUS_209.46 in the folder is damaged or from another version of the game.' }
}
Write-Progress 'Reading your files once, for the check afterwards' -Completed
$utf8 = New-Object Text.UTF8Encoding $false
$list = $utf8.GetBytes((($files | ForEach-Object { "$($_.Sum) $($_.Size) $($_.Path)`n" }) -join ''))
$listSum = Get-Sum (New-Object IO.MemoryStream (, $list))
Write-Host ('{0} files, {1:N1} GB, are ready.' -f $files.Count, ($total / 1GB))
function New-InstallScript([string]$Base) { , $utf8.GetBytes((Read-Script 'install.sh').Replace('@BASE@', $Base).Replace('@LISTSUM@', $listSum)) }

if ($DryTo) {
    $DryTo = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($DryTo)
    if (Test-Path -LiteralPath $DryTo) { throw "$DryTo exists already: name a new folder" }
    [void][IO.Directory]::CreateDirectory("$DryTo\f")
    $script = New-InstallScript ('file:///' + $DryTo.Replace('\', '/'))
    [IO.File]::WriteAllBytes("$DryTo\script", $script)
    [IO.File]::WriteAllBytes("$DryTo\list", $list)
    [IO.File]::WriteAllBytes("$DryTo\done", (New-Object byte[] 0))
    for ($i = 0; $i -lt $files.Count; $i++) {
        $body = Open-Body $files[$i]; $to = [IO.File]::Create("$DryTo\f\$($i + 1)")
        try { $body.CopyTo($to) } finally { $to.Dispose(); $body.Dispose() }
    }
    "Dry run: nothing was handed out. What a device would get is in $DryTo. The SHA-256 of the script begins with $((Get-Sum (New-Object IO.MemoryStream (, $script))).Substring(0, 16))"
    return
}

# ---------------------------------------------------------------- the network
$cards = @(Get-NetIPConfiguration | Where-Object { $_.IPv4DefaultGateway -and $_.NetAdapter.Status -eq 'Up' } | ForEach-Object {
    $card = $_
    foreach ($a in $card.IPv4Address) { New-Object PSObject -Property @{ Ip = $a.IPAddress; Prefix = [int]$a.PrefixLength; Name = $card.InterfaceAlias; Index = $card.InterfaceIndex } }
} | Where-Object { Test-Private $_.Ip })
if ($Address) { $cards = @($cards | Where-Object { $_.Ip -eq $Address }) }
if ($cards.Count -eq 0) { throw 'This PC has no address in a home network (192.168..., 10... or 172.16-31...). Is the cable or the Wi-Fi connected? A VPN has to be off.' }
if ($cards.Count -gt 1) {
    $cards | ForEach-Object { "  $($_.Ip)   $($_.Name)" } | Out-Host
    throw "This PC is in more than one network. Start again with the one your device is in, for example: -Address $($cards[0].Ip)"
}
$card = $cards[0]
$kind = Get-NetConnectionProfile -InterfaceIndex $card.Index -ErrorAction SilentlyContinue | Select-Object -First 1
if ($kind -and $kind.NetworkCategory -eq 'Public') {
    Write-Host "Windows has this network marked as public. That is also normal for many home networks."
    if ((Read-Host 'Is it your own network at home, where you know every device? Y or N') -notmatch '^[yY]') { 'Stopped: nothing was handed out.'; return }
}
$me = (Get-Process -Id $PID).Path # the program that listens: Windows PowerShell, or whatever this was started with
$ruleOn = "New-NetFirewallRule -DisplayName '$RuleName' -Direction Inbound -Action Allow -Protocol TCP -LocalPort $Port -RemoteAddress LocalSubnet -Program `"$me`""
$ruleOff = "Remove-NetFirewallRule -DisplayName '$RuleName'"
# One "no" in the firewall counts more than every permission. Windows writes one when somebody presses Cancel in its question about a program.
$no = @(Get-NetFirewallApplicationFilter -Program $me -ErrorAction SilentlyContinue | Get-NetFirewallRule -ErrorAction SilentlyContinue |
    Where-Object { "$($_.Enabled)" -eq 'True' -and "$($_.Direction)" -eq 'Inbound' -and "$($_.Action)" -eq 'Block' })
if ($no.Count) {
    Write-Host "The firewall has a rule that lets nobody reach this program: `"$($no[0].DisplayName)`". It counts more than a permission, so your Legion would get no answer."
    Write-Host 'If you made it yourself or know what it is for: "Windows Defender Firewall with Advanced Security", Inbound Rules, switch it off, start this again, and switch it on again afterwards.'
    return
}
while ($true) {
    $rule = @(Get-NetFirewallRule -DisplayName $RuleName -ErrorAction SilentlyContinue)
    if ($rule.Count) {
        $fits = @($rule | Where-Object { "$($_.Enabled)" -eq 'True' -and "$($_.Action)" -eq 'Allow' -and @($_ | Get-NetFirewallPortFilter | ForEach-Object { $_.LocalPort }) -contains "$Port" -and
            [Environment]::ExpandEnvironmentVariables("$(($_ | Get-NetFirewallApplicationFilter).Program)") -eq $me })
        if ($fits.Count) { break }
        Write-Host "There is a permission in the firewall from an earlier time, but it is for another port or another program. Take it back first:  $ruleOff"
    }
    Write-Host ''
    Write-Host 'The firewall of Windows lets no other device in. Give this one permission, for devices of your own network only:'
    Write-Host '  1. Right-click the Start button, choose "Terminal (Admin)" or "Windows PowerShell (Admin)", answer Yes.'
    Write-Host '  2. Copy this line into it and press Enter:'
    Write-Host ''
    Write-Host "     $ruleOn" -ForegroundColor Cyan
    Write-Host ''
    Write-Host 'You take it back at the end: this window shows the line for it, and so does part 6 of LEGION.md.'
    if ((Read-Host 'Then press Enter here (or write N to stop)') -match '^[nN]') { 'Stopped: nothing was handed out.'; return }
}

# ---------------------------------------------------------------- handing out
$code = New-Code
$base = "http://$($card.Ip):$Port/$code"
$fixed = @{ script = [byte[]](New-InstallScript $base); list = [byte[]]$list; done = [byte[]]@() }
$print = (Get-Sum (New-Object IO.MemoryStream (, $fixed.script))).Substring(0, 16) # 64 bits: nobody finds another script with the same beginning in time
$state = @{ Friend = $null; Bad = 0; Right = $false; Refused = $false; Sent = @{}; Bytes = [long]0; Finished = $false }
# One request. $From: the address it came from, already checked to be in this network and to be the friend, once there is one.
function Invoke-Request([IO.Stream]$Stream, [string]$From) {
    $ask = Read-Request $Stream
    $what = if ($ask) { Resolve-Request $ask.Path $code $files.Count }
    if ($null -eq $what -or $From -eq $card.Ip) {
        if (++$state.Bad -le 3) {
            if ($From -eq $card.Ip) { Write-Host 'That was this PC itself. The green line belongs into Konsole on the Legion.' }
            else { Write-Host "$From asked for something that is not here. If that was your Legion: compare the green line letter by letter." }
        }
        Write-Head $Stream '404 Not Found' @('Content-Length: 0')
        return
    }
    $state.Right = $true
    if (-not $state.Friend) { $state.Friend = $From; Write-Host "A device answered: $From. From now on only this one gets anything." }
    if ($what -is [int]) {
        $f = $files[$what - 1]
        if (-not $state.Sent.ContainsKey($what)) { $state.Sent[$what] = $true; $state.Bytes += $f.Size }
        Write-Host ('{0}  {1,3} %  {2}' -f (Get-Date -Format HH:mm:ss), [int][math]::Floor(100 * $state.Bytes / [math]::Max(1, $total)), $f.Path)
        try { $body = Open-Body $f } catch {
            Write-Host "$($f.Path) cannot be read any more. Press Ctrl + C and start this again."
            Write-Head $Stream '404 Not Found' @('Content-Length: 0')
            return
        }
    } else {
        $body = New-Object IO.MemoryStream (, [byte[]]$fixed[$what])
    }
    try { Write-Answer $Stream $body $ask.From } finally { $body.Dispose() }
    if ($what -is [string] -and $what -eq 'done') { $state.Finished = $true }
}
$awake = Add-Type -PassThru -Namespace GtaSa -Name Awake -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint flags);'
$listener = New-Object Net.Sockets.TcpListener ([Net.IPAddress]::Parse($card.Ip), $Port)
$listener.ExclusiveAddressUse = $true
try { $listener.Start(4) } catch { throw "Port $Port is in use. Is this window open twice? Close the other one and start again. If not, restart the PC." }
try {
    [void]$awake::SetThreadExecutionState([uint32]2147483649) # the PC stays awake as long as this runs
    Write-Host ''
    Write-Host 'Ready. On the Legion: desktop mode, open Konsole, write this line and press Enter:'
    Write-Host ''
    Write-Host "     curl -sS $($card.Ip):$Port/$code >gta.sh; sha256sum gta.sh" -ForegroundColor Green
    Write-Host ''
    Write-Host 'It answers with a long row of letters and numbers. The row must begin with exactly these 16:'
    Write-Host ''
    Write-Host "     $print" -ForegroundColor Yellow
    Write-Host ''
    Write-Host 'The same? Then write this there and press Enter. Not the same? Do not write it: somebody or something changed the script on the way.'
    Write-Host ''
    Write-Host '     bash gta.sh' -ForegroundColor Green
    Write-Host ''
    Write-Host 'Keep this window open and do not click into it: a click holds everything up (Esc lets it go on). Ctrl + C stops it.'
    Write-Host ''
    $quietUntil = [DateTime]::UtcNow.AddMinutes(30)
    while (-not $state.Finished) {
        if ($state.Bad -ge 50) { Write-Host 'Too many wrong requests: stopped. Start it again for a new line.'; break }
        if ([DateTime]::UtcNow -gt $quietUntil) { Write-Host 'No right request for 30 minutes: stopped. Start it again for a new line.'; break }
        if (-not $listener.Pending()) {
            Start-Sleep -Milliseconds 50
            continue
        }
        $client = $listener.AcceptTcpClient()
        $state.Right = $false
        try {
            $from = $client.Client.RemoteEndPoint.Address
            if (-not (Test-SameNet $from ([Net.IPAddress]::Parse($card.Ip)) $card.Prefix)) { continue }
            if ($state.Friend -and $state.Friend -ne "$from") {
                if (-not $state.Refused) { $state.Refused = $true; Write-Host "Another device was refused: $from. Is that your Legion with a new address? Then press Ctrl + C and start this again." }
                continue
            }
            $client.ReceiveTimeout = 5000; $client.SendTimeout = 60000; $client.SendBufferSize = 1MB
            Invoke-Request ($client.GetStream()) "$from"
        } catch { # one broken connection must not end the whole thing
            if ($state.Right) { Write-Host 'The connection broke off. The Legion tries again by itself; if not, write  bash gta.sh  there once more.' } else { $state.Bad++ }
        } finally {
            $client.Close()
            if ($state.Right) { $quietUntil = [DateTime]::UtcNow.AddMinutes(30) }
        }
    }
} finally {
    $listener.Stop()
    [void]$awake::SetThreadExecutionState([uint32]2147483648)
    if ($state.Finished) { Write-Host ''; Write-Host 'Finished: your Legion has every file and has checked it. Nothing is handed out any more.' -ForegroundColor Green }
    Write-Host ''
    Write-Host 'Now take the permission back. In "Terminal (Admin)":'
    Write-Host ''
    Write-Host "     $ruleOff" -ForegroundColor Cyan
    Write-Host ''
    Write-Host "You can delete the folder $root when the game runs on the Legion. The game on this PC is another folder and stays."
}
