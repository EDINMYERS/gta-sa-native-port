# Helper scripts

They expect this layout (copy the scripts, and the folder `portable`, into the folder that holds both branches). Only
`Make-Portable.ps1` also works from here, in the folder where "Play GTA San Andreas.cmd" built the game:

```
port\            these scripts
port\game\       branch project of this repository
port\runtime\    branch runtime
```

| Script | What it does |
|---|---|
| `Build-Port.ps1` | Compiles the port; finished files are kept. After a change of a runtime header use `-HeavyJobs 4 -Jobs 10` on 16 GB of memory |
| `Test-Port.ps1` | Unattended run with a pad script, screenshots and an error count. Test saves go to `port\test-saves` |
| `Test-Tour.ps1` | Visits the places of one or more tour lists (`Builds/native/padscripts/tour_*.txt`) in one run. At the end: errors, the slowest places, memory from start to end |
| `Test-Missions.ps1` | Starts every mission once, three copies of the game side by side, with pictures and a report |
| `Measure-Port.ps1` | One measured run, summed up in a few lines, to compare settings |
| `Record-Vu1.ps1` | Records the 3D programs for `ps2x_vu1_aot`. The output is made from the game: never publish it |
| `Make-Portable.ps1` | Makes a folder that runs on another Windows 10/11 PC. The exe in it holds code translated from the game: for your own PCs only, never publish it |
