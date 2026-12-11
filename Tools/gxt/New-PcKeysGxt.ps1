# Builds TEXT\AMERICAN_PCKEYS.GXT: the PS2 AMERICAN.GXT where every prompt that shows PS2 pad buttons takes the
# 2005 PC wording (PC american.gxt, same key), with ~k~~ACTION~ written out as the port's PC default key.
# Inputs are read-only; the PS2 file is not modified. The launcher serves the result via PS2X_VFS_REDIRECT.
param(
    [string]$Ps2Gxt = "$PSScriptRoot\..\..\Runtime\run_2026-11-28\TEXT\AMERICAN.GXT",
    [string]$PcGxt = 'C:\Program Files (x86)\Rockstar Games\GTA San Andreas\text\american.gxt',
    [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
if (-not $Out) { $Out = Join-Path (Split-Path $Ps2Gxt) 'AMERICAN_PCKEYS.GXT' }
$latin = [Text.Encoding]::GetEncoding(28591)

# Port's PC defaults (pc_keymap.cpp), named as the PC game names keys. One key per action: the one players use.
$keyName = @{
    PED_FIREWEAPON = 'LMB'; VEHICLE_ENTER_EXIT = 'F'; PED_SPRINT = 'SPACE'; VEHICLE_ACCELERATE = 'W'
    TOGGLE_SUBMISSIONS = '2'; PED_ANSWER_PHONE = 'TAB'; PED_JUMPING = 'LSHIFT'; PED_LOCK_TARGET = 'RMB'
    GO_BACK = 'S'; GO_FORWARD = 'W'; GO_LEFT = 'A'; GO_RIGHT = 'D'; VEHICLE_LOOKLEFT = 'Q'; VEHICLE_LOOKRIGHT = 'E'
    CONVERSATION_YES = 'Y'; CONVERSATION_NO = 'N'; VEHICLE_HANDBRAKE = 'SPACE'; VEHICLE_FIREWEAPON_ALT = 'LCTRL'
    VEHICLE_FIREWEAPON = 'LMB'; VEHICLE_BRAKE = 'S'; VEHICLE_HORN = 'H'; PED_CYCLE_WEAPON_RIGHT = 'E'
    PED_CYCLE_WEAPON_LEFT = 'Q'; GROUP_CONTROL_FWD = 'G'; GROUP_CONTROL_BWD = 'H'; VEHICLE_STEERUP = 'UP'
    VEHICLE_STEERDOWN = 'DOWN'; VEHICLE_STEERLEFT = 'A'; VEHICLE_STEERRIGHT = 'D'; PED_SNIPER_ZOOM_IN = 'PGUP'
    PED_SNIPER_ZOOM_OUT = 'PGDN'; PED_LOOKBEHIND = 'MMB'; PED_DUCK = 'C'; VEHICLE_TURRETUP = 'NUM 2'
    VEHICLE_TURRETDOWN = 'NUM 8'; VEHICLE_TURRETLEFT = 'NUM 4'; VEHICLE_TURRETRIGHT = 'NUM 6'
    VEHICLE_RADIO_STATION_UP = 'INS'; VEHICLE_RADIO_STATION_DOWN = 'R'; CAMERA_CHANGE_VIEW_ALL_SITUATIONS = 'V'
    VEHICLE_LOOKBEHIND = 'MMB'; PED_CYCLE_TARGET_LEFT = '['; PED_CYCLE_TARGET_RIGHT = ']'; PED_WALK = 'LALT'; SNEAK_ABOUT = 'LALT'
}

function Read-Gxt([string]$p) {
    $b = [IO.File]::ReadAllBytes($p)
    if ([Text.Encoding]::ASCII.GetString($b, 4, 4) -ne 'TABL') { throw "no TABL in $p" }
    $n = [BitConverter]::ToUInt32($b, 8) / 12
    $tables = [Collections.Generic.List[object]]::new()
    for ($i = 0; $i -lt $n; $i++) {
        $e = 12 + $i * 12
        $name = [Text.Encoding]::ASCII.GetString($b, $e, 8).TrimEnd([char]0)
        $o = [int][BitConverter]::ToUInt32($b, $e + 8)
        if ($name -ne 'MAIN') { $o += 8 }
        $keySize = [BitConverter]::ToUInt32($b, $o + 4)
        $datStart = $o + 8 + $keySize + 8
        $entries = [Collections.Generic.List[object]]::new()
        for ($k = 0; $k -lt $keySize / 8; $k++) {
            $ke = $o + 8 + $k * 8
            $s = $datStart + [BitConverter]::ToUInt32($b, $ke); $end = $s
            while ($b[$end] -ne 0) { $end++ }
            $entries.Add([pscustomobject]@{ Crc = [BitConverter]::ToUInt32($b, $ke + 4); Text = $latin.GetString($b, $s, $end - $s) })
        }
        $tables.Add([pscustomobject]@{ Name = $name; Entries = $entries })
    }
    [pscustomobject]@{ Header = $b[0..3]; Tables = $tables }
}

$ps2 = Read-Gxt $Ps2Gxt
$pc = Read-Gxt $PcGxt
$pcText = @{}
foreach ($t in $pc.Tables) { foreach ($e in $t.Entries) { $pcText["$($t.Name):$($e.Crc)"] = $e.Text } }

$glyph = '~[XTOoqKJMVACudLR<>]~'
$changed = 0; $missing = [Collections.Generic.HashSet[string]]::new()
foreach ($t in $ps2.Tables) {
    foreach ($e in $t.Entries) {
        $pcVal = $pcText["$($t.Name):$($e.Crc)"]
        if (-not $pcVal -or $pcVal -notmatch '~k~') { continue }
        $e.Text = [regex]::Replace($pcVal, '~k~~([A-Z0-9_]+)~', {
                param($m) $a = $m.Groups[1].Value
                if ($keyName.ContainsKey($a)) { $keyName[$a] } else { [void]$missing.Add($a); $a } })
        $changed++
    }
}

# Write: header, TABL, then each table (name for non-MAIN, TKEY, TDAT), 4-byte aligned.
$ms = [IO.MemoryStream]::new(); $w = [IO.BinaryWriter]::new($ms)
$w.Write([byte[]]$ps2.Header)
$w.Write([Text.Encoding]::ASCII.GetBytes('TABL')); $w.Write([uint32]($ps2.Tables.Count * 12))
$tablPos = $ms.Position
foreach ($t in $ps2.Tables) { $w.Write([byte[]]::new(12)) }
$offsets = @()
foreach ($t in $ps2.Tables) {
    while ($ms.Position % 4) { $w.Write([byte]0) }
    $offsets += [uint32]$ms.Position
    if ($t.Name -ne 'MAIN') { $nb = [byte[]]::new(8); [Text.Encoding]::ASCII.GetBytes($t.Name).CopyTo($nb, 0); $w.Write($nb) }
    $data = [IO.MemoryStream]::new(); $keyOffs = @()
    foreach ($e in $t.Entries) { $keyOffs += [uint32]$data.Position; $bytes = $latin.GetBytes($e.Text); $data.Write($bytes, 0, $bytes.Length); $data.WriteByte(0) }
    $w.Write([Text.Encoding]::ASCII.GetBytes('TKEY')); $w.Write([uint32]($t.Entries.Count * 8))
    for ($i = 0; $i -lt $t.Entries.Count; $i++) { $w.Write([uint32]$keyOffs[$i]); $w.Write([uint32]$t.Entries[$i].Crc) }
    $w.Write([Text.Encoding]::ASCII.GetBytes('TDAT')); $w.Write([uint32]$data.Length); $w.Write($data.ToArray())
}
$ms.Position = $tablPos
for ($i = 0; $i -lt $ps2.Tables.Count; $i++) {
    $nb = [byte[]]::new(8); [Text.Encoding]::ASCII.GetBytes($ps2.Tables[$i].Name).CopyTo($nb, 0); $w.Write($nb); $w.Write([uint32]$offsets[$i])
}
$w.Flush()
# Same length as the PS2 file: the game reads the text by disc sector with the original size, and the folder disc
# keeps every LSN. Zero padding after the last table is never read as text.
$origLen = (Get-Item -LiteralPath $Ps2Gxt).Length
if ($ms.Length -gt $origLen) { throw "PC-keys GXT is $($ms.Length - $origLen) bytes longer than the PS2 file; shorten key names" }
$ms.Position = $ms.Length; $w.Write([byte[]]::new($origLen - $ms.Length)); $w.Flush()
[IO.File]::WriteAllBytes($Out, $ms.ToArray())
"wrote $Out ($($ms.Length) bytes), $changed prompts use PC keys"
if ($missing.Count) { "actions without a key name: $($missing -join ', ')" }
