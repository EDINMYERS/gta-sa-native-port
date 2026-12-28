# Tells the window of the port (Launcher.ps1) how far the setup is: the file named in $env:GTA_STATUS. Without a window it does nothing.
# Lines of the file: state=work, tools, disc or error; text=what is being done; percent=of the whole setup; left=seconds, 0 = not known.
# A new line inside the text is written as the character U+2028: "\n" is also the beginning of a folder name in C:\new.

# The steps in their order, with the seconds each one took on a PC with 8 cores and 16 GB: only their proportions count. What is
# left is worked out from them and from the time the finished ones really took here.
$GtaSteps = [ordered]@{
    disc       = 6, 'Checking your disc'
    copy       = 15, 'Copying the files of your disc'
    runtime    = 10, 'Getting the PS2 runtime from the internet'
    translator = 80, 'Building the translator'
    translate  = 15, 'Translating the game for the PC'
    connect    = 200, 'Preparing the PS2 runtime' # downloads its libraries and compiles them; most of it after the translation is ready
    compile    = 560, 'Compiling the game'
    link       = 15, 'Putting the game together'
}
function Set-GtaStatus([string]$Text, [double]$Percent = -1, [double]$Left = 0, [string]$State = 'work') {
    if (-not $env:GTA_STATUS) { return }
    $lines = "state=$State", "pid=$PID", "text=$(($Text -replace "`r").Replace("`n", [string][char]0x2028))"
    if ($Percent -ge 0) { $lines += 'percent=' + $Percent.ToString('0.0', [Globalization.CultureInfo]::InvariantCulture) }
    $lines += 'left=' + [Math]::Round($Left)
    foreach ($try in 1..5) { # the window may be reading it
        try {
            [IO.File]::WriteAllLines("$env:GTA_STATUS.new", [string[]]$lines)
            if (Test-Path -LiteralPath $env:GTA_STATUS) { [IO.File]::Replace("$env:GTA_STATUS.new", $env:GTA_STATUS, [NullString]::Value) }
            else { [IO.File]::Move("$env:GTA_STATUS.new", $env:GTA_STATUS) }
            return
        } catch { Start-Sleep -Milliseconds 60 }
    }
}
# How far Ninja is, from the log it is just writing: 0 to 1.
function Get-NinjaPart([string]$Log) {
    try {
        $stream = [IO.File]::Open($Log, 'Open', 'Read', 'ReadWrite')
        try { $all = [regex]::Matches((New-Object IO.StreamReader $stream).ReadToEnd(), '(?m)^\[(\d+)/(\d+)\]') } finally { $stream.Dispose() }
        if ($all.Count) { return [int]$all[$all.Count - 1].Groups[1].Value / [int]$all[$all.Count - 1].Groups[2].Value }
    } catch { } # not there yet
    return 0.0
}
# Part: 0 to 1 of this step. -Skip: it was finished in an earlier run, so it says nothing about the speed of this PC.
function Set-GtaProgress([string]$Step, [double]$Part = 0, [switch]$Skip) {
    if (-not $env:GTA_STATUS) { return }
    if (-not $global:GtaRun) {
        # Seconds for one unit here, a guess for the start: from the number of processor threads, and with little memory fewer compilers run at a time.
        $guess = [Math]::Max(1.0, 16 / [Environment]::ProcessorCount)
        try {
            Add-Type -AssemblyName Microsoft.VisualBasic
            if ((New-Object Microsoft.VisualBasic.Devices.ComputerInfo).TotalPhysicalMemory -lt 10GB) { $guess = [Math]::Max(1.8, $guess) }
        } catch { }
        $global:GtaRun = @{ Start = Get-Date; Skipped = 0.0; Done = 0.0; Guess = $guess }
    }
    $run = $global:GtaRun
    $done = 0.0; $total = 0.0; $before = $true
    foreach ($name in $GtaSteps.Keys) {
        $weight = if ($name -eq 'connect' -and $global:GtaNoRuntimeStep) { 5 } else { $GtaSteps[$name][0] }
        # 0.0 and 1.0: with 0 and 1 Windows PowerShell takes the Max and Min for whole numbers, and 0.49 becomes 0.
        if ($name -eq $Step) { $done += $weight * [Math]::Max(0.0, [Math]::Min(1.0, $Part)); $before = $false }
        elseif ($before) { $done += $weight }
        $total += $weight
    }
    if ($Skip) { $run.Skipped += [Math]::Max(0.0, $done - $run.Done) }
    $run.Done = [Math]::Max($run.Done, $done) # never backwards
    # The guess counts as much as 60 units.
    $rate = (((Get-Date) - $run.Start).TotalSeconds + 60 * $run.Guess) / ([Math]::Max(0.0, $run.Done - $run.Skipped) + 60)
    Set-GtaStatus $GtaSteps[$Step][1] (100 * $run.Done / $total) (($total - $run.Done) * $rate)
}
