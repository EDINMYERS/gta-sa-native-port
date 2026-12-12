# Names the exe RVAs printed by PS2X_EE_SAMPLER=1 ("[ee-sampler] system-callers:" / "runtime-rvas:") using the
# MSVC linker map (build\Release\gta_sa_native.map). Sums samples per function across every report in the log.
# Usage: Resolve-SamplerRvas.ps1 -Log <stderr log> [-Map <map>] [-Top 30]
param(
    [Parameter(Mandatory)][string]$Log,
    [string]$Map = (Join-Path $PSScriptRoot '..\Builds\native\build\Release\gta_sa_native.map'),
    [int]$Top = 30
)
$ErrorActionPreference = 'Stop'
# Map "Publics by Value" lines:  0001:00012340  ?name@@...  0000000140013340 f   obj.obj
$base = $null; $syms = New-Object System.Collections.Generic.List[object]
foreach ($line in [IO.File]::ReadLines((Resolve-Path $Map))) {
    if (-not $base -and $line -match 'Preferred load address is ([0-9a-fA-F]+)') { $base = [Convert]::ToUInt64($Matches[1], 16); continue }
    if ($line -match '^\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{16})\s+f\s') {
        $syms.Add([pscustomobject]@{ Rva = [uint64]([Convert]::ToUInt64($Matches[2], 16) - $base); Name = $Matches[1] })
    }
}
$sorted = $syms | Sort-Object Rva
$rvas = [uint64[]]($sorted | ForEach-Object Rva)
$names = [string[]]($sorted | ForEach-Object Name)
function Find-Sym([uint64]$rva) {
    $i = [Array]::BinarySearch($rvas, $rva); if ($i -lt 0) { $i = (-bnot $i) - 1 }
    if ($i -lt 0) { return '?' }
    $n = $names[$i]
    if ($n -match '^\?([^@]+)@([^@]+)@') { $n = "$($Matches[2])::$($Matches[1])" } elseif ($n -match '^\?([^@]+)@') { $n = $Matches[1] }
    return $n
}
$pairSum = @{}; $pairTotal = 0
foreach ($l in Select-String -LiteralPath $Log -Pattern '\[ee-sampler\] system-pairs:(.*)') {
    foreach ($m in [regex]::Matches($l.Matches[0].Groups[1].Value, '([0-9A-F]+)<([0-9A-F]+)=(\d+)')) {
        $k = '{0}  <-  {1}' -f (Find-Sym ([Convert]::ToUInt64($m.Groups[1].Value, 16))), (Find-Sym ([Convert]::ToUInt64($m.Groups[2].Value, 16)))
        $pairSum[$k] = [int]$pairSum[$k] + [int]$m.Groups[3].Value; $pairTotal += [int]$m.Groups[3].Value
    }
}
if ($pairTotal) {
    "== system-pairs: caller <- its caller ($pairTotal samples) =="
    $pairSum.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First $Top |
        ForEach-Object { '{0,6:N1}%  {1}' -f (100.0 * $_.Value / $pairTotal), $_.Key }
}
foreach ($tag in 'system-callers', 'runtime-rvas') {
    $sum = @{}; $total = 0
    foreach ($l in Select-String -LiteralPath $Log -Pattern "\[ee-sampler\] ${tag}:(.*)") {
        foreach ($m in [regex]::Matches($l.Matches[0].Groups[1].Value, '([0-9A-F]+)=(\d+)')) {
            $name = if ($m.Groups[1].Value -eq '0') { '(no exe frame)' } else { Find-Sym ([Convert]::ToUInt64($m.Groups[1].Value, 16)) }
            $sum[$name] = [int]$sum[$name] + [int]$m.Groups[2].Value; $total += [int]$m.Groups[2].Value
        }
    }
    "== $tag ($total samples) =="
    $sum.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First $Top |
        ForEach-Object { '{0,6:N1}%  {1}' -f (100.0 * $_.Value / [Math]::Max(1, $total)), $_.Key }
}
