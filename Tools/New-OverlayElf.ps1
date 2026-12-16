# Wraps a Metrowerks MWo3 overlay (.NM) into a minimal ELF32-LE MIPS executable so
# PS2Recomp's ELF parser can read it. Reads the .NM (never modifies it); refuses to
# overwrite the output.
#   Layout: [ELF hdr 52][PHDR 32][pad to 0x100][whole .NM file][.shstrtab][SHDRs x5]
#   PT_LOAD : off 0x100 -> vaddr 0x88E400, filesz=len, memsz=len+bss, RWX
#   .text   : 0x88E440 .. +code        (AX)
#   .data   : after .text, size=data   (WA)
#   .bss    : after .data, size=bss    (WA, NOBITS)
param(
    [Parameter(Mandatory)][string]$Overlay,
    [Parameter(Mandatory)][string]$OutElf,
    [uint32]$EFlags = 0x20924000
)
if (Test-Path -LiteralPath $OutElf) { throw "$OutElf already exists" }
$nm = [IO.File]::ReadAllBytes($Overlay)
if ([Text.Encoding]::ASCII.GetString($nm, 0, 4) -ne 'MWo3') { throw 'not an MWo3 overlay' }
$load = [BitConverter]::ToUInt32($nm, 8); $code = [BitConverter]::ToUInt32($nm, 12)
$data = [BitConverter]::ToUInt32($nm, 16); $bss = [BitConverter]::ToUInt32($nm, 20)
if ((0x40 + $code + $data) -ne $nm.Length) { throw "header sizes do not add up to file length" }

$ms = New-Object IO.MemoryStream; $w = New-Object IO.BinaryWriter($ms)
function U16($v) { $script:w.Write([uint16]$v) }; function U32($v) { $script:w.Write([uint32]$v) }

$dataOff = 0x100
$shstr = [Text.Encoding]::ASCII.GetBytes("`0.text`0.data`0.bss`0.shstrtab`0")
$nText = 1; $nData = 7; $nBss = 13; $nShs = 18
$shstrOff = $dataOff + $nm.Length
$shOff = [uint32](($shstrOff + $shstr.Length + 3) -band -4)

# ELF header
$w.Write([byte[]](0x7F,0x45,0x4C,0x46, 1,1,1,0, 0,0,0,0, 0,0,0,0))
U16 2; U16 8; U32 1; U32 ($load + 0x80); U32 52; U32 $shOff; U32 $EFlags
U16 52; U16 32; U16 1; U16 40; U16 5; U16 4
# Program header (PT_LOAD)
U32 1; U32 $dataOff; U32 $load; U32 $load; U32 $nm.Length; U32 ($nm.Length + $bss); U32 7; U32 0x80
while ($ms.Length -lt $dataOff) { $w.Write([byte]0) }
$w.Write($nm); $w.Write($shstr)
while ($ms.Length -lt $shOff) { $w.Write([byte]0) }
function Shdr($name,$type,$flags,$addr,$off,$size,$align) { U32 $name; U32 $type; U32 $flags; U32 $addr; U32 $off; U32 $size; U32 0; U32 0; U32 $align; U32 0 }
Shdr 0 0 0 0 0 0 0
Shdr $nText 1 6 ($load + 0x40) ($dataOff + 0x40) $code 16
Shdr $nData 1 3 ($load + 0x40 + $code) ($dataOff + 0x40 + $code) $data 16
Shdr $nBss 8 3 ($load + 0x40 + $code + $data) ($dataOff + 0x40 + $code + $data) $bss 16
Shdr $nShs 3 0 0 $shstrOff $shstr.Length 1
$w.Flush(); [IO.File]::WriteAllBytes($OutElf, $ms.ToArray())
"wrote $OutElf ($($ms.Length) bytes): load=0x{0:X8} code=0x{1:X} data=0x{2:X} bss=0x{3:X} entry=0x{4:X8}" -f $load,$code,$data,$bss,($load+0x80)
