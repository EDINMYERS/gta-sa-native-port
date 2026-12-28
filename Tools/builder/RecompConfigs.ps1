# Recompiler configurations for the release builder (step 7).
#   Export: the live TOMLs (main, mainx, 8 overlays) -> templates under -ConfigDir, with the project root replaced
#           by {ROOT_FWD} (C:/x/y) and {ROOT_BS} (C:\\x\\y, TOML-escaped), and each function map (CSV) copied next to
#           its template, referenced as {CONFIG}. Run once by the maintainer; the result is what the release ships.
#   Render: templates -> TOMLs for a given root, ready for ps2_recomp, with what makes the installation faster: files of many
#           functions (-BatchKB of guest code each, 0 = one file for each function), and in CREDITS no second copy of its longest
#           function for every piece of it (206 MB of code for 29 KB). -Check renders with the current root and
#           compares with the live TOMLs (must be identical, except ghidra_output, which points into -ConfigDir).
param(
    [ValidateSet('Export', 'Render', 'Check')][string]$Mode = 'Check',
    [string]$Root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path,
    [string]$ConfigDir = (Join-Path $PSScriptRoot '..\..\Builds\config'),
    [string]$OutDir = '',
    [int]$BatchKB = 16
)
$ErrorActionPreference = 'Stop'
$ConfigDir = [IO.Path]::GetFullPath($ConfigDir)

# name -> live TOML (relative to the root)
$jobs = [ordered]@{
    main = 'Analysis\PS2Recomp\gta_sa_config_main_ovl_stubs.toml'
    mainx = 'Analysis\PS2Recomp\mainx_recomp.toml'
}
foreach ($o in 'CLOTHES', 'CREDITS', 'CUTSCENE', 'FILELOAD', 'INIT', 'JPEG', 'MC', 'MPEG') {
    $jobs["ovl_$o"] = "Analysis\PS2Recomp\overlays\$o\$($o.ToLower())_recomp_v2.toml"
}

function Get-Fwd([string]$p) { return ($p -replace '\\', '/').TrimEnd('/') }
function Get-Bs([string]$p) { return ($p.TrimEnd('\') -replace '\\', '\\') }

function Render([string]$template, [string]$root, [string]$configDir) {
    return $template.Replace('{CONFIG_BS}', (Get-Bs $configDir)).Replace('{ROOT_FWD}', (Get-Fwd $root)).Replace('{ROOT_BS}', (Get-Bs $root))
}

switch ($Mode) {
    'Export' {
        New-Item -ItemType Directory -Force $ConfigDir | Out-Null
        foreach ($name in $jobs.Keys) {
            $live = Join-Path $Root $jobs[$name]
            $t = [IO.File]::ReadAllText($live)
            # The function map goes next to the template.
            if ($t -notmatch '(?m)^ghidra_output\s*=\s*"([^"]+)"') { throw "$live has no ghidra_output" }
            $csv = $Matches[1] -replace '\\\\', '\'
            $csvName = "$name.functions.csv"
            Copy-Item -LiteralPath $csv -Destination (Join-Path $ConfigDir $csvName) -Force
            $t = [regex]::Replace($t, '(?m)^(ghidra_output\s*=\s*)"[^"]+"', ('$1"{CONFIG_BS}\\' + $csvName + '"'))
            $t = $t.Replace((Get-Fwd $Root), '{ROOT_FWD}').Replace((Get-Bs $Root), '{ROOT_BS}')
            if ($t -match 'C:[/\\]') { throw "$live still holds an absolute path after templating" }
            [IO.File]::WriteAllText((Join-Path $ConfigDir "$name.toml.in"), $t)
            "{0,-13} template + {1}" -f $name, $csvName
        }
    }
    'Render' {
        if (-not $OutDir) { throw 'give -OutDir' }
        New-Item -ItemType Directory -Force $OutDir | Out-Null
        foreach ($name in $jobs.Keys) {
            $t = [IO.File]::ReadAllText((Join-Path $ConfigDir "$name.toml.in"))
            $more = ''
            if ($BatchKB) { $more += "`nbatch_guest_kb = $BatchKB" }
            if ($name -eq 'ovl_CREDITS') { $more += "`nfold_chunks_named = `"OVL_CREDITS_`"" }
            $line = [regex]'(?m)^single_file_output = false(?=\r?$)'
            if (-not $line.IsMatch($t)) { throw "$name.toml.in has no line single_file_output = false" }
            $t = $line.Replace($t, "single_file_output = false$more", 1)
            [IO.File]::WriteAllText((Join-Path $OutDir "$name.toml"), (Render $t $Root $ConfigDir))
        }
        "rendered $($jobs.Count) configs to $OutDir"
    }
    'Check' {
        $bad = 0
        foreach ($name in $jobs.Keys) {
            $live = [IO.File]::ReadAllText((Join-Path $Root $jobs[$name]))
            $rendered = Render ([IO.File]::ReadAllText((Join-Path $ConfigDir "$name.toml.in"))) $Root $ConfigDir
            $strip = { param($s) [regex]::Replace($s, '(?m)^ghidra_output\s*=.*$', 'ghidra_output = <map>') }
            $same = (& $strip $live) -ceq (& $strip $rendered)
            $csvLive = ($live -match '(?m)^ghidra_output\s*=\s*"([^"]+)"') | Out-Null; $csvLive = $Matches[1] -replace '\\\\', '\'
            $csvSame = (Get-FileHash -LiteralPath $csvLive).Hash -eq (Get-FileHash -LiteralPath (Join-Path $ConfigDir "$name.functions.csv")).Hash
            if (-not ($same -and $csvSame)) { $bad++ }
            "{0,-13} toml identical: {1,-5} function map identical: {2}" -f $name, $same, $csvSame
        }
        if ($bad) { throw "$bad config(s) differ" }
    }
}
