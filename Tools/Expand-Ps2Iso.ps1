# Reads a PS2 DVD image (ISO 9660) without mounting it (no admin) and lists or extracts its files.
# Release builder step 3. The image is only read. -Include takes wildcards on the full path ('SLUS_*', '*.NM',
# 'AUDIO/*'); without it every file is extracted. -List prints path, size and LBA instead of extracting.
param(
    [Parameter(Mandatory)][string]$Iso,
    [string]$OutDir = '',
    [string[]]$Include = @('*'),
    [scriptblock]$Progress, # called while it extracts, with the finished part (0 to 1)
    [switch]$List
)
$ErrorActionPreference = 'Stop'
$sector = 2048
$fs = [IO.File]::Open($Iso, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
try {
    function Read-At([long]$offset, [int]$count) {
        $buf = New-Object byte[] $count
        $fs.Position = $offset
        $got = 0
        while ($got -lt $count) {
            $n = $fs.Read($buf, $got, $count - $got)
            if ($n -le 0) { throw "unexpected end of image at $offset" }
            $got += $n
        }
        return , $buf
    }

    # Primary volume descriptor: sector 16, type 1, "CD001".
    $pvd = Read-At (16 * $sector) $sector
    if ($pvd[0] -ne 1 -or [Text.Encoding]::ASCII.GetString($pvd, 1, 5) -ne 'CD001') { throw "$Iso has no ISO 9660 primary volume descriptor" }
    $rootLba = [BitConverter]::ToUInt32($pvd, 156 + 2)
    $rootSize = [BitConverter]::ToUInt32($pvd, 156 + 10)

    $files = New-Object Collections.Generic.List[object]
    $stack = New-Object Collections.Generic.Stack[object]
    $stack.Push(@('', $rootLba, $rootSize))
    $seenDirs = @{}
    while ($stack.Count -gt 0) {
        $dir = $stack.Pop()
        $dirPath = $dir[0]; $lba = [long]$dir[1]; $size = [long]$dir[2]
        if ($seenDirs.ContainsKey($lba)) { continue }
        $seenDirs[$lba] = $true
        $data = Read-At ($lba * $sector) ([int]$size)
        $pos = 0
        while ($pos -lt $data.Length) {
            $len = $data[$pos]
            if ($len -eq 0) { $pos = ([Math]::Floor($pos / $sector) + 1) * $sector; continue } # records never cross a sector
            $extLba = [BitConverter]::ToUInt32($data, $pos + 2)
            $extSize = [BitConverter]::ToUInt32($data, $pos + 10)
            $flags = $data[$pos + 25]
            $nameLen = $data[$pos + 32]
            $name = [Text.Encoding]::ASCII.GetString($data, $pos + 33, $nameLen)
            $pos += $len
            if ($nameLen -eq 1 -and ($name -eq [string][char]0 -or $name -eq [string][char]1)) { continue } # . and ..
            $name = $name -replace ';\d+$', ''
            if ($name.EndsWith('.')) { $name = $name.TrimEnd('.') }
            $full = if ($dirPath) { "$dirPath/$name" } else { $name }
            if ($flags -band 2) { $stack.Push(@($full, $extLba, $extSize)) }
            else { $files.Add([pscustomobject]@{ Path = $full; Size = [long]$extSize; Lba = [long]$extLba }) }
        }
    }

    $selected = $files | Where-Object { $p = $_.Path; $Include | Where-Object { $p -like $_ } } | Sort-Object Path
    if ($List) { $selected | Format-Table -AutoSize | Out-String -Width 200; return }
    if (-not $OutDir) { throw 'give -OutDir (or -List)' }
    $total = 0L; $all = [Math]::Max(1.0, [double]($selected | Measure-Object Size -Sum).Sum); $told = [Diagnostics.Stopwatch]::StartNew()
    foreach ($f in $selected) {
        $dest = Join-Path $OutDir ($f.Path -replace '/', '\')
        New-Item -ItemType Directory -Force (Split-Path $dest) | Out-Null
        $out = [IO.File]::Create($dest)
        try {
            $fs.Position = $f.Lba * $sector
            $left = $f.Size
            $buf = New-Object byte[] (4MB)
            while ($left -gt 0) {
                $n = $fs.Read($buf, 0, [int][Math]::Min($buf.Length, $left))
                if ($n -le 0) { throw "unexpected end of image in $($f.Path)" }
                $out.Write($buf, 0, $n)
                $left -= $n
                if ($Progress -and $told.ElapsedMilliseconds -gt 700) { & $Progress (($total + $f.Size - $left) / $all); $told.Restart() }
            }
        } finally { $out.Dispose() }
        $total += $f.Size
    }
    "extracted {0} files, {1:N1} MB to {2}" -f @($selected).Count, ($total / 1MB), $OutDir
} finally { $fs.Dispose() }
