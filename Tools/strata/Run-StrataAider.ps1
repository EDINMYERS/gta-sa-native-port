# Runs Aider against the local Strata model on one task, inside one worktree.
# Settings: aider.strata.yml next to this script (passed with --config; nothing global).
# Endpoint/key are set only for this process: no user/system/Claude Code settings change.
# Usage:
#   .\Run-StrataAider.ps1 -Worktree <path> -TaskFile <task.md> -Files <f1>[,<f2>] [-ReadOnly <r1>,<r2>]
#   .\Run-StrataAider.ps1 -Worktree <path> -TaskFile <question.md> -ReadOnly <r1> -DryRun   (no edits, no commits)
param(
    [Parameter(Mandatory)][string]$Worktree,
    [Parameter(Mandatory)][string]$TaskFile,
    [string[]]$Files = @(),
    [string[]]$ReadOnly = @(),
    [switch]$DryRun,
    [ValidateSet('low', 'medium', 'xhigh')][string]$Effort = 'low',
    [string]$Base = 'http://127.0.0.1:18500/v1'
)
$ErrorActionPreference = 'Stop'
$key = [Environment]::GetEnvironmentVariable('STRATA_API_KEY', 'User')
if (-not $key) { throw 'STRATA_API_KEY is not set' }
$aider = Join-Path $env:USERPROFILE '.local\bin\aider.exe'
$conf = Join-Path $PSScriptRoot 'aider.strata.yml'
$meta = Join-Path $PSScriptRoot 'model-metadata.json'
$settings = Join-Path $PSScriptRoot 'aider.model.settings.yml'
if ($Effort -ne 'low') {
    # one-off copy with a different reasoning effort, so the shared file stays at 'low'
    $tmp = Join-Path $env:TEMP "aider.model.settings.$Effort.yml"
    (Get-Content $settings -Raw) -replace 'reasoning_effort: low', "reasoning_effort: $Effort" | Set-Content $tmp -Encoding utf8
    $settings = $tmp
}
$branch = (git -C $Worktree rev-parse --abbrev-ref HEAD).Trim()
if ($branch -notlike 'gta-sa-local-*') { throw "refusing to run on branch '$branch' (only gta-sa-local-* branches)" }

$extra = @()
foreach ($r in $ReadOnly) { $extra += @('--read', $r) }
if ($DryRun) { $extra += @('--dry-run', '--no-auto-commits', '--no-dirty-commits') }

$env:OPENAI_API_KEY = $key
$env:OPENAI_API_BASE = $Base
Push-Location $Worktree
try {
    & $aider --config $conf --model-metadata-file $meta --model-settings-file $settings --message-file $TaskFile @extra @Files
}
finally {
    Pop-Location
    Remove-Item Env:OPENAI_API_KEY, Env:OPENAI_API_BASE -ErrorAction SilentlyContinue
}
