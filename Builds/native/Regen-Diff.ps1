param([switch]$Apply, [switch]$Resume)
# Regenerate all recompiled code into temporary folders with the current ps2_recomp.exe, then list the
# files that differ from the live folders. With -Apply, copy ONLY the changed/new files into the live
# folders (unchanged files keep their timestamps, so the incremental build recompiles only affected batches).
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path # GTA-SAN-ANDREAS
$recomp = Join-Path $root '..\RESEARCH\Tools\PS2Recomp\out\build\ps2xRecomp\Release\ps2_recomp.exe'
$tmp = "$root\Recompiled\_regen_tmp"
$jobs = @(
    @{ Name = 'main'; Toml = "$root\Analysis\PS2Recomp\gta_sa_config_main_ovl_stubs.toml"; Live = "$root\Recompiled\main-ovl-stubs_2026-11-28" },
    @{ Name = 'mainx'; Toml = "$root\Analysis\PS2Recomp\mainx_recomp.toml"; Live = "$root\Recompiled\mainx_2026-11-28" }
)
foreach ($o in 'MPEG', 'CREDITS', 'INIT', 'CLOTHES', 'JPEG', 'FILELOAD', 'MC', 'CUTSCENE') {
    $t = Get-ChildItem "$root\Analysis\PS2Recomp\overlays\$o" -Filter '*_recomp_v2.toml' | Select -First 1
    $jobs += @{ Name = $o; Toml = $t.FullName; Live = "$root\Recompiled\overlays-v2_2026-11-28\$o" }
}
New-Item -ItemType Directory -Force $tmp | Out-Null
$total = 0
foreach ($j in $jobs) {
    $out = Join-Path $tmp $j.Name
    $tomlCopy = Join-Path $tmp ($j.Name + '.toml')
    $lines = Get-Content $j.Toml
    $found = $false
    $lines = $lines | ForEach-Object { if ($_ -match '^\s*output\s*=') { $found = $true; 'output = "' + ($out -replace '\\', '\\\\') + '"' } else { $_ } }
    if (-not $found) { throw "no output line in $($j.Toml)" }
    Set-Content -Path $tomlCopy -Value $lines -Encoding utf8
    # Verify the copy really points into the temp folder before running.
    $check = (Select-String -Path $tomlCopy -Pattern '^\s*output\s*=').Line
    if ($check -notmatch '_regen_tmp') { throw "output path not redirected for $($j.Name): $check" }
    $log = Join-Path $tmp ($j.Name + '.log')
    # ps2_recomp exits nonzero when baseline data-as-code warnings exist; success = the completion line.
    $done = (Test-Path $log) -and (Select-String -Path $log -Pattern 'Recompilation completed successfully' -Quiet)
    if (-not $Apply -and -not ($Resume -and $done)) {
        if (Test-Path $out) { Remove-Item $out -Recurse -Force }
        cmd /c ('"' + $recomp + '" "' + $tomlCopy + '" > "' + $log + '" 2>&1')
        if (-not (Select-String -Path $log -Pattern 'Recompilation completed successfully' -Quiet)) { throw "recompile failed for $($j.Name) (exit $LASTEXITCODE, see $log)" }
    }
    $changed = @()
    foreach ($f in Get-ChildItem $out -File) {
        $live = Join-Path $j.Live $f.Name
        if (-not (Test-Path $live)) { $changed += $f; continue }
        if ((Get-FileHash $f.FullName -Algorithm MD5).Hash -ne (Get-FileHash $live -Algorithm MD5).Hash) { $changed += $f }
    }
    "{0,-9} changed/new files: {1}" -f $j.Name, $changed.Count
    $changed | Select -First 12 | ForEach-Object { '    ' + $_.Name }
    $total += $changed.Count
    if ($Apply) { foreach ($f in $changed) { Copy-Item $f.FullName (Join-Path $j.Live $f.Name) -Force } }
}
"TOTAL changed/new: $total" + $(if ($Apply) { ' (applied)' } else { ' (dry run)' })
