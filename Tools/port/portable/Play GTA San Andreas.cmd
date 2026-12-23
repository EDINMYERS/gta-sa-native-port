@echo off
rem Starts port\Start-GtaSaNative.ps1 next to this file. Bypass counts for this one start only and changes no setting of
rem the PC. The empty PSModulePath keeps an installed PowerShell 7 from handing its modules to Windows PowerShell.
setlocal
title GTA San Andreas
set "PSModulePath="
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0port\Start-GtaSaNative.ps1" %*
if "%errorlevel%"=="0" exit /b 0
echo.
echo The game could not be started. The lines above say why.
echo If they say that running scripts is disabled, the administrator of this PC does not allow it.
echo.
pause
exit /b 1
