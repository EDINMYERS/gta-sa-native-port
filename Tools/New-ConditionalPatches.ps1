# Turns one section of a PCSX2 pnach (e.g. "[Widescreen 16:9]") into runtime-switchable patches for the port:
#   - code patches (inside an executable ELF segment) -> TOML lines for [patches].conditional: the recompiler emits
#     both versions and the runtime picks one with bit -Bit of g_ps2xCondPatchMask (PS2X_COND_PATCH_MASK);
#   - data patches -> a C++ table { address, size, value } for the game glue to write while the option is on.
# 8- and 16-bit code patches are widened to the full instruction word using the ELF's original bytes.
# Reads the pnach and the ELF only.
param(
    [Parameter(Mandatory)][string]$Pnach,
    [Parameter(Mandatory)][string]$Elf,
    [Parameter(Mandatory)][string]$FunctionMap,   # Builds\config\main.functions.csv
    [string]$Section = 'Widescreen 16:9',
    [int]$Bit = 0,
    [string]$OutToml = '',      # default: print
    [string]$OutData = ''       # default: print
)
$ErrorActionPreference = 'Stop'
$b = [IO.File]::ReadAllBytes($Elf)
if ($b[0] -ne 0x7F -or $b[1] -ne 0x45 -or $b[4] -ne 1 -or $b[5] -ne 1) { throw "$Elf is not a 32-bit little-endian ELF" }
$phoff = [BitConverter]::ToUInt32($b, 0x1C); $phent = [BitConverter]::ToUInt16($b, 0x2A); $phnum = [BitConverter]::ToUInt16($b, 0x2C)
$segs = for ($i = 0; $i -lt $phnum; $i++) {
    $h = $phoff + $i * $phent
    if ([BitConverter]::ToUInt32($b, $h) -ne 1) { continue } # PT_LOAD
    [pscustomobject]@{
        Off = [BitConverter]::ToUInt32($b, $h + 4); VAddr = [BitConverter]::ToUInt32($b, $h + 8)
        FileSz = [BitConverter]::ToUInt32($b, $h + 16); Exec = ([BitConverter]::ToUInt32($b, $h + 24) -band 1) -ne 0
    }
}
function Find-Seg([uint32]$a) { $segs | Where-Object { $a -ge $_.VAddr -and $a -lt $_.VAddr + $_.FileSz } | Select-Object -First 1 }
# Code = inside a function of the recompiler's function map (Name,Start,End,Size). The SLUS ELF has a single RWX
# section covering code and data, so the ELF alone cannot tell them apart.
$fnStart = New-Object Collections.Generic.List[uint32]; $fnEnd = @{}
foreach ($row in [IO.File]::ReadLines($FunctionMap)) {
    $c = $row.Split(',')
    if ($c.Count -lt 3 -or $c[1] -notmatch '^0x[0-9A-Fa-f]+$') { continue }
    # Ghidra functions only: analyzer entry_ labels can span data (e.g. 0x65BB00-0x66B900 in SLUS_209.46).
    if ($c[0] -notmatch '^((OVL_[A-Z]+_)|MAINX_)?(FUN|thunk_FUN)_') { continue }
    $s = [Convert]::ToUInt32($c[1].Substring(2), 16); $e = [Convert]::ToUInt32($c[2].Substring(2), 16)
    if (-not $fnEnd.ContainsKey($s)) { $fnStart.Add($s); $fnEnd[$s] = $e } elseif ($e -gt $fnEnd[$s]) { $fnEnd[$s] = $e }
}
$fnStart.Sort()
function Test-Code([uint32]$a) {
    $i = $fnStart.BinarySearch($a)
    if ($i -lt 0) { $i = (-bnot $i) - 1 }
    # Nested labels share ranges: walk back a little to find an enclosing function.
    for ($k = $i; $k -ge 0 -and $k -gt $i - 64; $k--) { if ($a -lt $fnEnd[$fnStart[$k]]) { return $true } }
    return $false
}

# Lines of the section.
$lines = Get-Content $Pnach
$start = [Array]::FindIndex($lines, [Predicate[string]] { param($l) $l.Trim() -eq "[$Section]" })
if ($start -lt 0) { throw "section [$Section] not found in $Pnach" }
$patches = foreach ($l in $lines[($start + 1)..($lines.Count - 1)]) {
    if ($l.Trim().StartsWith('[')) { break }
    if ($l -notmatch '^\s*patch\s*=\s*\d+\s*,\s*EE\s*,\s*([0-9A-Fa-f]{8})\s*,\s*extended\s*,\s*([0-9A-Fa-f]+)\s*(//\s*(.*))?$') { continue }
    $raw = [Convert]::ToUInt32($Matches[1], 16)
    [pscustomobject]@{
        Width = @{ 0 = 1; 1 = 2; 2 = 4 }[[int]($raw -shr 28)]
        Addr = [uint32]($raw -band 0x0FFFFFFF); Value = [Convert]::ToUInt32($Matches[2], 16); Note = "$($Matches[4])".Trim()
    }
}
$toml = New-Object Collections.Generic.List[string]
$data = New-Object Collections.Generic.List[string]
$byWord = [ordered]@{}
foreach ($p in $patches) {
    if (-not $p.Width) { Write-Warning ("unsupported patch type at 0x{0:X}" -f $p.Addr); continue }
    $seg = Find-Seg $p.Addr
    if ($seg -and (Test-Code $p.Addr)) {
        # Code: merge into the aligned instruction word (several narrow patches may hit one word).
        $w = [uint32]($p.Addr -band 0xFFFFFFFC)
        if (-not $byWord.Contains($w)) {
            $orig = [BitConverter]::ToUInt32($b, [int]($seg.Off + ($w - $seg.VAddr)))
            $byWord[$w] = [pscustomobject]@{ Orig = $orig; New = $orig; Notes = @() }
        }
        $e = $byWord[$w]
        $shift = 8 * ($p.Addr - $w)
        $mask = [uint32]((([uint64]1 -shl (8 * $p.Width)) - 1) -shl $shift)
        $e.New = [uint32](($e.New -band (-bnot $mask -band 0xFFFFFFFF)) -bor (([uint64]$p.Value -shl $shift) -band $mask))
        if ($p.Note) { $e.Notes += $p.Note }
    } else {
        $data.Add(('    {{0x{0:X6}u, {1}u, 0x{2:X}u}}, // {3}' -f $p.Addr, $p.Width, $p.Value, $p.Note))
    }
}
foreach ($w in $byWord.Keys) {
    $e = $byWord[$w]
    if ($e.New -eq $e.Orig) { Write-Warning ("0x{0:X}: patch equals the original word, skipped" -f $w); continue }
    $toml.Add(('    {{ address = "0x{0:X}", value = "0x{1:X8}", bit = {2} }},{3}' -f $w, $e.New, $Bit, $(if ($e.Notes) { ' # ' + ($e.Notes -join '; ') } else { '' })))
}
$tomlText = "# [$Section] from $(Split-Path $Pnach -Leaf): $($toml.Count) code words, bit $Bit`nconditional = [`n" + ($toml -join "`n") + "`n]`n"
$dataText = "// [$Section] data patches from $(Split-Path $Pnach -Leaf): {address, bytes, value}`n" + ($data -join "`n") + "`n"
if ($OutToml) { [IO.File]::WriteAllText($OutToml, $tomlText) } else { $tomlText }
if ($OutData) { [IO.File]::WriteAllText($OutData, $dataText) } else { $dataText }
"{0} code words, {1} data patches" -f $toml.Count, $data.Count | Write-Host
