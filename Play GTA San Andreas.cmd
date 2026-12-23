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
if not "%~1"=="" goto setup
if exist "%~dp0Logs\builder\ready.txt" goto play

:setup
"%SHELL_EXE%" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0Tools\builder\Install.ps1"
if errorlevel 1 goto stop

:play
"%SHELL_EXE%" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0Builds\native\Start-GtaSaNative.ps1"
if not errorlevel 1 exit /b 0
echo.
echo The game stopped with an error. The lines above say why; the log files are in the folder Logs.

:stop
echo.
pause
exit /b 1
