<#
Get-PerfSummary.ps1

Usage:
  powershell -File tools/perf/Get-PerfSummary.ps1 -Log gta_sa_native_*.stderr.log [-Skip <int>]

Parameters:
  -Log   Path to a gta_sa_native_*.stderr.log file. Mandatory.
  -Skip  Number of leading [perf] samples to ignore. Default: 0.

Output:
  samples: N
  vps: avg X min Y max Z
  vps list: v1 v2 v3 ...
  underruns: total N
  black_frames: total N
  ee (last): kick=...% vu1=...% gif=...% pace=...%
  vu1async (last): worker_busy=...% gs_stage_busy=...%
  vu1async: none
#>

param(
    [Parameter(Mandatory=$true)]
    [string]$Log,

    [Parameter(Mandatory=$false)]
    [int]$Skip = 0
)

if ($Skip -lt 0) {
    $Skip = 0
}

if (-not (Test-Path -LiteralPath $Log)) {
    Write-Error "Log file does not exist: $Log"
    exit 1
}

if ((Get-Item -LiteralPath $Log).PSIsContainer) {
    Write-Error "Log path is not a file: $Log"
    exit 1
}

$lines = Get-Content -LiteralPath $Log
if ($lines -eq $null) {
    $lines = @()
}

$perfLines = @($lines | Where-Object { $_ -match '^\[perf\]' })
if ($Skip -gt 0) {
    $perfLines = @($perfLines | Select-Object -Skip $Skip)
}

$samples = $perfLines.Count
$vps = @()
$vpsStrings = @()
$underruns = 0
$blackFrames = 0

foreach ($line in $perfLines) {
    if ($line -match 'guest_vps=([0-9]+(?:\.[0-9]+)?)') {
        $vpsStrings += $matches[1]
        $vps += [double]$matches[1]
    }

    if ($line -match 'audio_underruns=\+([0-9]+)') {
        $underruns += [int]$matches[1]
    }

    if ($line -match 'black_frames=([0-9]+)') {
        $blackFrames = [int]$matches[1]   # cumulative counter in the log: keep the last value
    }
}

Write-Output "samples: $samples"

$fmt = [System.Globalization.CultureInfo]::InvariantCulture

if ($vps.Count -gt 0) {
    $avg = ($vps | Measure-Object -Average).Average
    $min = ($vps | Measure-Object -Minimum).Minimum
    $max = ($vps | Measure-Object -Maximum).Maximum
} else {
    $avg = 0.0
    $min = 0.0
    $max = 0.0
}

Write-Output ('vps: avg ' + $avg.ToString('F1', $fmt) + ' min ' + $min.ToString('F1', $fmt) + ' max ' + $max.ToString('F1', $fmt))

if ($vpsStrings.Count -gt 0) {
    Write-Output ('vps list: ' + ($vpsStrings -join ' '))
} else {
    Write-Output 'vps list:'
}

Write-Output "underruns: total $underruns"
Write-Output "black_frames: total $blackFrames (cumulative, last sample)"

$eeLines = @($lines | Where-Object { $_ -match '^\[perf:ee\] win=' })   # the profile variant (has kick/vu1/gif)
if ($eeLines.Count -gt 0) {
    $lastEe = $eeLines[-1]
    $eeParts = @()

    if ($lastEe -match 'kick=([0-9]+(?:\.[0-9]+)?)%') {
        $eeParts += 'kick=' + $matches[1] + '%'
    }

    if ($lastEe -match 'vu1=([0-9]+(?:\.[0-9]+)?)%') {
        $eeParts += 'vu1=' + $matches[1] + '%'
    }

    if ($lastEe -match 'gif=([0-9]+(?:\.[0-9]+)?)%') {
        $eeParts += 'gif=' + $matches[1] + '%'
    }

    if ($lastEe -match 'pace=([0-9]+(?:\.[0-9]+)?)%') {
        $eeParts += 'pace=' + $matches[1] + '%'
    }

    if ($eeParts.Count -gt 0) {
        Write-Output ('ee (last): ' + ($eeParts -join ' '))
    } else {
        Write-Output 'ee (last): none'
    }
} else {
    Write-Output 'ee (last): none'
}

$vuLines = @($lines | Where-Object { $_ -match '^\[perf:vu1async\]' })
if ($vuLines.Count -gt 0) {
    $lastVu = $vuLines[-1]
    $vuParts = @()

    if ($lastVu -match 'worker_busy=([0-9]+(?:\.[0-9]+)?)%') {
        $vuParts += 'worker_busy=' + $matches[1] + '%'
    }

    if ($lastVu -match 'gs_stage_busy=([0-9]+(?:\.[0-9]+)?)%') {
        $vuParts += 'gs_stage_busy=' + $matches[1] + '%'
    }

    if ($vuParts.Count -gt 0) {
        Write-Output ('vu1async (last): ' + ($vuParts -join ' '))
    } else {
        Write-Output 'vu1async (last): none'
    }
} else {
    Write-Output 'vu1async: none'
}
