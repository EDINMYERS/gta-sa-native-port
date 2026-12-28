@echo off
rem The one file to open. It opens the window of the port: choose your own disc image (.iso) the first time, then play.
rem Dropping an .iso, or a folder or drive with the files of the disc, on this file starts the installation with it.
rem Without the window, everything in this console:  "Play GTA San Andreas.cmd" /console ["D:\my disc.iso"]
rem Paths go through variables because a drive such as E:\ would break the quotes. The empty PSModulePath keeps an
rem installed PowerShell 7 from handing its modules to Windows PowerShell.
setlocal
title GTA San Andreas
set "PSModulePath="
set "SHELL_EXE=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
set "GTA_LAUNCHER=%~dp0Tools\builder\Launcher.ps1"
if not exist "%~dp0Tools\builder\Install.ps1" goto incomplete
if /i "%~1"=="/console" goto console
set "GTA_SOURCE=%~1"
if not exist "%GTA_LAUNCHER%" goto check
rem Started hidden, in a console of its own. This one waits until the window is there and closes, so only the window stays.
rem If it ends before that (Windows does not let scripts open windows, for example), the setup runs here as text.
echo Opening the window of GTA San Andreas ...
"%SHELL_EXE%" -NoLogo -NoProfile -Command "$p = Start-Process -FilePath $env:SHELL_EXE -WindowStyle Hidden -PassThru -ArgumentList ('-NoLogo -NoProfile -ExecutionPolicy Bypass -STA -File \"' + $env:GTA_LAUNCHER + '\"'); $null = $p.Handle; foreach ($i in 1..120) { if ($p.WaitForExit(250)) { exit $p.ExitCode }; $p.Refresh(); if ($p.MainWindowHandle -ne 0) { exit 0 } }; exit 0"
if "%errorlevel%"=="0" exit /b 0
goto check

:console
set "GTA_SOURCE=%~2"

:check
if not "%GTA_SOURCE%"=="" goto setup
if not exist "%~dp0Logs\builder\ready.txt" goto setup
if exist "%~dp0Builds\native\build\Release\gta_sa_native.exe" goto play
rem Built by the setup, but the program is gone: the setup makes it again.
if not exist "%~dp0Logs\builder\finished-steps.txt" goto play

:setup
"%SHELL_EXE%" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0Tools\builder\Install.ps1"
if not "%errorlevel%"=="0" goto stop

:play
"%SHELL_EXE%" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0Builds\native\Start-GtaSaNative.ps1"
rem A crash gives a negative number, which "if errorlevel 1" does not see.
if "%errorlevel%"=="0" exit /b 0
echo.
echo The game stopped with an error. The lines above say why; the log files are in the folder Logs.
goto stop

:incomplete
echo The other files of the port are not next to this one. If you opened it inside the ZIP file: close this window,
echo right-click the ZIP file, choose "Extract All...", then open "Play GTA San Andreas.cmd" in the new folder.

:stop
echo.
pause
exit /b 1
