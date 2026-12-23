# GTA San Andreas native PC port

A native Windows build of the PS2 version of GTA San Andreas, made by static recompilation (a PS2Recomp fork).
It is not an emulator: the game's MIPS code is translated to C++ and compiled for your PC.

**This repository contains no game data and no code generated from the game.** You need your own PS2 disc of
the game; a script builds the port from it on your PC.

Status: work in progress. The game boots, plays the intro, cutscenes and missions, saves and loads. Speed is 30 fps in
quiet places and drops in heavy traffic. What changed last and what is next: `Documentation/changes_2026-12-23.md`.

## What you need

- Windows 10 or 11, 64-bit, and about 15 GB free.
- Your own disc image of **Grand Theft Auto: San Andreas, USA, v3.00 (Greatest Hits), SLUS-20946**. Other
  versions are refused by the build script (it checks the boot file's SHA-256).
- [Visual Studio 2022 Build Tools](https://visualstudio.microsoft.com/downloads/) with "Desktop development
  with C++", [CMake](https://cmake.org/download/) and [Git](https://git-scm.com/download/win).
- Optional: the 2005 PC game's `text\american.gxt`, so prompts name PC keys instead of PS2 buttons.

## Build

```powershell
git clone -b project https://github.com/EDINMYERS/gta-sa-native-port.git GTA-SAN-ANDREAS
git clone -b runtime https://github.com/EDINMYERS/gta-sa-native-port.git RESEARCH\Tools\PS2Recomp
cd GTA-SAN-ANDREAS
powershell -ExecutionPolicy Bypass -File Tools\builder\Build-FromIso.ps1 -Iso "D:\path\to\your.iso"
```

The script checks the tools and the disc, extracts the disc, recompiles the game code and compiles the
executable: about 1 to 1.5 hours the first time. It installs nothing; the only downloads are CMake fetching open-source libraries from GitHub
(ELFIO, toml11, fmt, libdwarf, rabbitizer, raylib, imgui, rlImGui). If a step fails, fix the cause and resume with `-From <step>`.

Options: `-PcGxt <american.gxt>` (PC key prompts), `-Vu1Aot` (adds a 4-minute unattended game run that
compiles the game's VU1 microcode to C++: faster in heavy scenes).

## Play

```powershell
powershell -ExecutionPolicy Bypass -File Builds\native\Start-GtaSaNative.ps1
```

Controls are the PC version's defaults (keyboard and mouse, full list in `Documentation/controls_2026-12-15.md`), or an Xbox-style gamepad. F11 switches
fullscreen. `Runtime\run_2026-11-28\settings.ini` (written on first start) holds mouse sensitivity, invert Y,
60 FPS, widescreen, fullscreen, no colour filter and no ghosting. Widescreen can also be switched in the game's
Display menu (Advanced page); the HUD and radar follow it. Saves go to `Documents\GTA San Andreas User Files\PS2` (`PS2X_MC0_DIR` points them elsewhere).

## Repository layout

- `Tools/builder/` the build script and the recompiler configuration tool; `Tools/` disc and ELF helpers.
- `Builds/config/` recompiler settings and function maps (addresses and names only, no game code).
- `Builds/native/` launcher, glue code (`*.inc`), CMake project, pad scripts for unattended tests.
- `Tools/port/` build, test and portable-folder scripts.
- `Documentation/` status board (`OPEN-ISSUES_2026-11-29.md`), design notes, the release builder plan.
- Runtime fork: branch `runtime` of this repository (PS2Recomp `gta-sa-local`).
