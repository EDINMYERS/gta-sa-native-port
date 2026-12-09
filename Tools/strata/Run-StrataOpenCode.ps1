# Runs OpenCode against the local Strata model, inside one worktree.
# Config: opencode-home\opencode\opencode.jsonc next to this script, loaded via XDG_CONFIG_HOME for this process only.
# Nothing global changes (~\.config\opencode untouched), Claude Code untouched.
# Usage:
#   .\Run-StrataOpenCode.ps1 -Worktree <path>                                 interactive TUI
#   .\Run-StrataOpenCode.ps1 -Worktree <path> -Prompt "question" -ReadOnly    one-shot, plan agent (no edits)
#   .\Run-StrataOpenCode.ps1 -Worktree <path> -TaskFile <task.md> [-Effort medium]
param(
    [Parameter(Mandatory)][string]$Worktree,
    [string]$Prompt,
    [string]$TaskFile,
    [switch]$ReadOnly,
    [ValidateSet('low', 'medium', 'xhigh')][string]$Effort = 'low'
)
$ErrorActionPreference = 'Stop'
if (-not [Environment]::GetEnvironmentVariable('STRATA_API_KEY', 'User')) { throw 'STRATA_API_KEY is not set' }
$oc = Join-Path $env:USERPROFILE '.local\opencode\v2.5.0\bin\opencode.exe'
$branch = (git -C $Worktree rev-parse --abbrev-ref HEAD).Trim()
if ($branch -notlike 'gta-sa-local-*') { throw "refusing to run on branch '$branch' (only gta-sa-local-* branches)" }

$model = 'strata/gyro-gyro-s'
if ($Effort -ne 'low') { $model += "#$Effort" }
$args2 = @('--model', $model)
if ($ReadOnly) { $args2 += @('--agent', 'plan') }

$env:XDG_CONFIG_HOME = Join-Path $PSScriptRoot 'opencode-home'
$env:STRATA_API_KEY = [Environment]::GetEnvironmentVariable('STRATA_API_KEY', 'User')
$ErrorActionPreference = 'Continue'   # native stderr (progress/ANSI) must not abort
Push-Location $Worktree
try {
    if ($TaskFile) { $Prompt = Get-Content $TaskFile -Raw }
    if ($Prompt) { & $oc run --standalone --archived @args2 $Prompt }
    else { & $oc --standalone $Worktree }
}
finally {
    Pop-Location
    Remove-Item Env:XDG_CONFIG_HOME, Env:STRATA_API_KEY -ErrorAction SilentlyContinue
}

