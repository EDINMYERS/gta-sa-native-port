# Configures (if needed) and compiles the GTA SA port: port\game\Builds\native\build\Release\gta_sa_native.exe.
# Finished files are kept, so it can be stopped and started again at any time.
#
# Two passes, because the batches differ a lot in size: about 200 hold the game's big functions, and a compiler needs
# 1 to 1.3 GB for one of those (and uses 2-4 cores by itself). Nine at once left 0.7 of 16 GB free. So the big ones
# are compiled -HeavyJobs at a time, then everything else -Jobs at a time.
# The options are the ones game\Tools\builder\Build-FromIso.ps1 step 10 uses, except AVX2: always off. With AVX2 the
# colours break (solid yellow/red/green sky and fog, missing ground), as game\Documentation\OPEN-ISSUES_2026-11-29.md
# already recorded on 12-10; seen again 2026-12-22. Turning it off recompiles everything (about 30 minutes).
param([int]$HeavyJobs = 6, [int]$Jobs = 12, [int]$HeavyKB = 600)
$ErrorActionPreference = 'Stop'
$native = Join-Path $PSScriptRoot 'game\Builds\native'
$build = Join-Path $native 'build'
$logDir = Join-Path $PSScriptRoot 'game\Logs\builder'
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$ninja = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
New-Item -ItemType Directory -Force $logDir | Out-Null

# The compiler's environment (vcvars64) for this process.
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>&1 && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process') }
}
Remove-Item Env:CL -ErrorAction SilentlyContinue
function Say([string]$s) { '{0:HH:mm:ss} {1}' -f (Get-Date), $s }
# Runs ninja directly: through cmd the list of big files would be too long (cmd stops at 8,191 characters).
function Invoke-Ninja([int]$parallel, [string]$targets, [string]$log) {
    $p = Start-Process $ninja -ArgumentList "-C `"$build`" -f build-Release.ninja -j $parallel -k 20 $targets" -NoNewWindow -PassThru `
        -RedirectStandardOutput $log -RedirectStandardError "$log.err"
    $null = $p.Handle
    $p.WaitForExit()
    $p.ExitCode
}

$cache = Join-Path $build 'CMakeCache.txt'
# Always configure: it picks up added or removed generated files (the batching has no glob check) and is quick.
$null = $cache
& {
    # Pre-compiled 3D geometry code (made on this PC by Record-Vu1.ps1 + ps2x_vu1_aot); empty = none yet.
    $aot = Join-Path $native 'vu1aot'
    $aot = if (Test-Path "$aot\vu1aot_table.cpp") { $aot -replace '\\', '/' } else { '' }
    Say "configure (AVX2 off, 3D code: $(if ($aot) { 'yes' } else { 'none' }))"
    cmd /c "cmake -S `"$native`" -B `"$build`" -G `"Ninja Multi-Config`" `"-DCMAKE_MAKE_PROGRAM=$ninja`" `"-DPS2RECOMP_ROOT=$PSScriptRoot\runtime`" -DGTA_TEST_HOOKS=OFF -DGTA_AVX2=OFF -DGTA_NO_STACK_CHECKS=ON `"-DPS2X_VU1_AOT_DIR=$aot`" > `"$logDir\configure.log`" 2>&1"
    if ($LASTEXITCODE) { throw "configure failed, see $logDir\configure.log" }
}

# Big batches: more than -HeavyKB of generated source.
$heavy = foreach ($dir in Get-ChildItem "$build\unity" -Directory) {
    $target = if ($dir.Name -eq 'main') { 'gta_sa_native' } else { $dir.Name }
    foreach ($batch in $dir.GetFiles('*.cpp')) {
        $size = 0L
        foreach ($line in [IO.File]::ReadAllLines($batch.FullName)) {
            if ($line.StartsWith('#include "')) { $size += ([IO.FileInfo]$line.Substring(10).TrimEnd('"')).Length }
        }
        if ($size -gt $HeavyKB * 1KB) { "CMakeFiles/$target.dir/Release/unity/$($dir.Name)/$($batch.Name).obj" }
    }
}
# The pre-compiled 3D code is as heavy: about 2 minutes and 1.3 GB per file. Twelve at once needed 25 GB and got stuck.
$aotObjects = @(Select-String -LiteralPath "$build\CMakeFiles\impl-Release.ninja" -Pattern '^build (\S+vu1aot_\d+\.cpp\.obj):' |
    ForEach-Object { $_.Matches[0].Groups[1].Value -replace '\\', '/' })
$heavy = $aotObjects + @($heavy)
Say "big batches: $(@($heavy).Count) ($($aotObjects.Count) of 3D code), $HeavyJobs at a time"
for ($i = 0; $i -lt @($heavy).Count; $i += 250) {
    $part = @($heavy)[$i..([Math]::Min($i + 249, @($heavy).Count - 1))] -join ' '
    if (Invoke-Ninja $HeavyJobs $part "$logDir\compile-big$i.log") { Say "FAILED, see $logDir\compile-big$i.log"; exit 1 }
}
Say "everything else, $Jobs at a time"
$rc = Invoke-Ninja $Jobs 'gta_sa_native' "$logDir\compile.log"
Say "compile exit=$rc"
exit $rc
