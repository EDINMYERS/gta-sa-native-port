param([int]$Seconds = 120)
# A/B boot: fast VU1 engine (default) vs reference (PS2X_VU1_ENGINE=ref), same switches; prints key metrics.
$native = $PSScriptRoot
$env:PS2X_MC0_DIR = 'C:\PS2-NATIVE-PORTS\GTA-SAN-ANDREAS\Runtime\run_2026-11-28\mc0'
$env:PS2X_EE_PROFILE = '1'; $env:PS2X_EE_PROFILE_FRAMECOUNTER = '0x66C1B8'; $env:PS2X_VU1_STATS = '1'
foreach ($mode in 'fast', 'ref') {
    if ($mode -eq 'ref') { $env:PS2X_VU1_ENGINE = 'ref' } else { Remove-Item Env:PS2X_VU1_ENGINE -EA SilentlyContinue }
    & "$native\Start-GtaSaNative.ps1" -TimeoutSec $Seconds 2>&1 | Out-Null
    $o = (Get-ChildItem C:\PS2-NATIVE-PORTS\GTA-SAN-ANDREAS\Logs\gta_sa_native_*.stdout.log | Sort LastWriteTime -Desc | Select -First 1).FullName -replace '\.stdout\.log$', ''
    "=== $mode  $(Split-Path $o -Leaf)"
    Select-String -Path "$o.stdout.log" -Pattern 'PS2 printf' | Select -Last 1 | % Line
    Select-String -Path "$o.stderr.log" -Pattern '\[perf\] vsync' | Select -Last 2 | % { ($_.Line -split ' ')[1..2] -join ' ' }
    Select-String -Path "$o.stderr.log" -Pattern '\[perf:ee\] vsync' | Select -Last 1 | % { $_.Line.Substring(0, [Math]::Min(160, $_.Line.Length)) }
    Select-String -Path "$o.stderr.log" -Pattern '\[perf:ee\] win' | Select -Last 1 | % { $_.Line.Substring(0, [Math]::Min(260, $_.Line.Length)) }
    Select-String -Path "$o.stderr.log" -Pattern 'vu1stats' | Select -Last 1 | % { $_.Line.Substring(0, [Math]::Min(260, $_.Line.Length)) }
    Select-String -Path "$o.*" -Pattern 'missing-target' | Select -First 1 | % { $_.Line.Substring(0, [Math]::Min(160, $_.Line.Length)) }
}
