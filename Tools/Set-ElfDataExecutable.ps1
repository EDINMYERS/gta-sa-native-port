# Marks the .data section of a 32-bit little-endian MIPS ELF as executable (sh_flags |= SHF_EXECINSTR).
# Release builder step 6: the CLOTHES and CUTSCENE overlays keep their static constructors in .data, which the
# recompiler skips unless the section is executable. Same one-byte change as the November hand edit
# (sh_flags 3 -> 7). Writes -Out (default: in place); a file already marked is left as it is.
param(
    [Parameter(Mandatory)][string]$Path,
    [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
if (-not $Out) { $Out = $Path }
$b = [IO.File]::ReadAllBytes($Path)
if ($b.Length -lt 52 -or $b[0] -ne 0x7F -or $b[1] -ne 0x45 -or $b[2] -ne 0x4C -or $b[3] -ne 0x46) { throw "$Path is not an ELF" }
if ($b[4] -ne 1 -or $b[5] -ne 1) { throw "$Path is not a 32-bit little-endian ELF" }
$shoff = [BitConverter]::ToUInt32($b, 0x20)
$shentsize = [BitConverter]::ToUInt16($b, 0x2E)
$shnum = [BitConverter]::ToUInt16($b, 0x30)
$shstrndx = [BitConverter]::ToUInt16($b, 0x32)
if ($shentsize -ne 40 -or $shnum -eq 0 -or $shstrndx -ge $shnum -or ($shoff + $shnum * 40) -gt $b.Length) { throw "$Path has no usable section table" }
$strOff = [BitConverter]::ToUInt32($b, $shoff + $shstrndx * 40 + 0x10)
$found = $false
for ($i = 0; $i -lt $shnum; $i++) {
    $h = $shoff + $i * 40
    $nameOff = $strOff + [BitConverter]::ToUInt32($b, $h)
    $end = $nameOff
    while ($end -lt $b.Length -and $b[$end] -ne 0) { $end++ }
    if ([Text.Encoding]::ASCII.GetString($b, $nameOff, $end - $nameOff) -ne '.data') { continue }
    $flags = [BitConverter]::ToUInt32($b, $h + 8)
    if (($flags -band 4) -eq 0) {
        [BitConverter]::GetBytes([uint32]($flags -bor 4)).CopyTo($b, $h + 8)
        "{0}: .data sh_flags 0x{1:X} -> 0x{2:X}" -f (Split-Path $Path -Leaf), $flags, ($flags -bor 4)
    } else {
        "{0}: .data already executable (sh_flags 0x{1:X})" -f (Split-Path $Path -Leaf), $flags
    }
    $found = $true
    break
}
if (-not $found) { throw "$Path has no .data section" }
[IO.File]::WriteAllBytes($Out, $b)
