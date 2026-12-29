@echo off
rem Hands the finished game of this PC to your own Legion Go or Steam Deck in the same home network. LEGION.md says how.
rem Bypass counts for this one start only and changes no setting of the PC.
setlocal
title GTA San Andreas: to my Legion
set "PSModulePath="
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0Send-ToLegion.ps1" %*
echo.
pause
