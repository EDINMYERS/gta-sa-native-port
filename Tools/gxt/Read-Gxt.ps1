# Reads a GTA SA GXT (version 4, 8-bit) into a hashtable "TABLE:crc" -> text. Read-only.
param([Parameter(Mandatory)][string]$Path)

function Read-GxtFile([string]$p) {
    $b = [IO.File]::ReadAllBytes($p)
    $out = @{}
    $pos = 4                                             # version (2) + bits per char (2)
    if ([Text.Encoding]::ASCII.GetString($b, $pos, 4) -ne 'TABL') { throw "no TABL in $p" }
    $tablSize = [BitConverter]::ToUInt32($b, $pos + 4)
    $tables = for ($i = 0; $i -lt $tablSize / 12; $i++) {
        $e = $pos + 8 + $i * 12
        [pscustomobject]@{ Name = [Text.Encoding]::ASCII.GetString($b, $e, 8).TrimEnd([char]0); Off = [BitConverter]::ToUInt32($b, $e + 8) }
    }
    foreach ($t in $tables) {
        $o = [int]$t.Off
        if ($t.Name -ne 'MAIN') { $o += 8 }              # other tables repeat their name first
        if ([Text.Encoding]::ASCII.GetString($b, $o, 4) -ne 'TKEY') { throw "no TKEY for $($t.Name)" }
        $keySize = [BitConverter]::ToUInt32($b, $o + 4)
        $dat = $o + 8 + $keySize
        if ([Text.Encoding]::ASCII.GetString($b, $dat, 4) -ne 'TDAT') { throw "no TDAT for $($t.Name)" }
        $datStart = $dat + 8
        for ($k = 0; $k -lt $keySize / 8; $k++) {
            $ke = $o + 8 + $k * 8
            $sOff = [BitConverter]::ToUInt32($b, $ke)
            $crc = [BitConverter]::ToUInt32($b, $ke + 4)
            $s = $datStart + $sOff; $e = $s
            while ($b[$e] -ne 0) { $e++ }
            $out["$($t.Name):$('{0:X8}' -f $crc)"] = [Text.Encoding]::GetEncoding(28591).GetString($b, $s, $e - $s)
        }
    }
    $out
}
Read-GxtFile $Path
