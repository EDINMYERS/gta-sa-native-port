# Side-by-side contact sheet of two screenshot folders (e.g. Logs\night_shots_base vs Logs\night_shots_mip).
# Pairs shots by file name (shot_NNNNN.png), puts A left and B right, one pair per row, with the name and the
# share of differing pixels (runs are not frame-exact, so treat the number as a pointer, not a verdict).
# Writes one PNG per -PerSheet pairs. Reads the folders only.
param(
    [Parameter(Mandatory)][string]$A,
    [Parameter(Mandatory)][string]$B,
    [Parameter(Mandatory)][string]$Out,           # output file prefix, e.g. Logs\compare_mip -> compare_mip_1.png
    [int]$PerSheet = 8,
    [double]$Scale = 0.5
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$pairs = foreach ($f in Get-ChildItem $A -Filter 'shot_*.png' | Sort-Object Name) {
    $g = Join-Path $B $f.Name
    if (Test-Path $g) { [pscustomobject]@{ Name = $f.BaseName; A = $f.FullName; B = $g } }
}
if (-not $pairs) { throw "no shots with the same name in $A and $B" }

function Get-DiffShare([Drawing.Bitmap]$x, [Drawing.Bitmap]$y) {
    $w = [Math]::Min($x.Width, $y.Width); $h = [Math]::Min($x.Height, $y.Height); $n = 0; $d = 0
    for ($j = 0; $j -lt $h; $j += 4) { for ($i = 0; $i -lt $w; $i += 4) {
        $p = $x.GetPixel($i, $j); $q = $y.GetPixel($i, $j); $n++
        if ([Math]::Abs($p.R - $q.R) + [Math]::Abs($p.G - $q.G) + [Math]::Abs($p.B - $q.B) -gt 48) { $d++ }
    } }
    return $d / [Math]::Max($n, 1)
}

$font = New-Object Drawing.Font('Consolas', 12)
$sheet = 0
for ($start = 0; $start -lt @($pairs).Count; $start += $PerSheet) {
    $chunk = @($pairs)[$start..([Math]::Min($start + $PerSheet, @($pairs).Count) - 1)]
    $first = [Drawing.Bitmap]::FromFile($chunk[0].A)
    $cw = [int]($first.Width * $Scale); $ch = [int]($first.Height * $Scale); $first.Dispose()
    $label = 20
    $img = New-Object Drawing.Bitmap ($cw * 2 + 6), (($ch + $label) * $chunk.Count)
    $gr = [Drawing.Graphics]::FromImage($img)
    $gr.Clear([Drawing.Color]::Black)
    $row = 0
    foreach ($p in $chunk) {
        $x = [Drawing.Bitmap]::FromFile($p.A); $y = [Drawing.Bitmap]::FromFile($p.B)
        $share = Get-DiffShare $x $y
        $top = $row * ($ch + $label)
        $gr.DrawString(("{0}   differs {1:P0}   left: {2}   right: {3}" -f $p.Name, $share, (Split-Path $A -Leaf), (Split-Path $B -Leaf)), $font, [Drawing.Brushes]::White, 4, $top + 2)
        $gr.DrawImage($x, 0, $top + $label, $cw, $ch)
        $gr.DrawImage($y, $cw + 6, $top + $label, $cw, $ch)
        $x.Dispose(); $y.Dispose(); $row++
    }
    $sheet++
    $file = "{0}_{1}.png" -f $Out, $sheet
    $img.Save($file, [Drawing.Imaging.ImageFormat]::Png)
    $gr.Dispose(); $img.Dispose()
    $file
}
