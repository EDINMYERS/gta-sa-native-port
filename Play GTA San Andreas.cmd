@echo off
rem The one file to open. The first time it asks for your own disc image (.iso) and builds the game from it; after that it
rem starts the game. Dropping an .iso, or a folder or drive with the files of the disc, on this file runs the setup too.
rem The path goes through a variable because a drive such as E:\ would break the quotes. The empty PSModulePath keeps an
rem installed PowerShell 7 from handing its modules to Windows PowerShell.
setlocal
title GTA San Andreas
set "GTA_SOURCE=%~1"
set "PSModulePath="
set "SHELL_EXE=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
if not exist "%~dp0Tools\builder\Install.ps1" goto incomplete
if not "%~1"=="" goto setup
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
