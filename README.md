# GTA San Andreas - native PC port of the PS2 version

A native Windows version of **Grand Theft Auto: San Andreas** for the PlayStation 2, made by static recompilation with a fork of
[PS2Recomp](https://github.com/ran-j/PS2Recomp): the game's PS2 code is translated to C++ and compiled for your PC. It is not an emulator.

> **There is no game in here.** You need your own disc of the PS2 game. Your PC builds the game from it, once. Please do not ask for the game, an
> `.iso` or a finished `.exe`: the `.exe` contains the game's own code and may not be passed on.

**Contents:** [What you need](#1-what-you-need) · [Install](#2-install-step-by-step) · [Play](#3-play) · [Controls](#4-controls) · [Mods](#5-mods) ·
[Settings](#6-settings) · [Update](#7-update-to-a-new-version) · [Another PC](#8-play-on-another-pc-of-yours) · [Problems](#9-problems-and-answers) · [Remove](#10-remove-it) · [How you can help](#how-you-can-help)

## Progress

![Progress: the game 99 %, work list 12 of 23 steps](Documentation/progress.png)

Our own numbers, measured on our test PC. **100 % means that everything we test in that area passes, not that it has no faults.** The yellow bars are work that is not in this version yet.
Not in the picture: controllers. Every button of a PS4 pad answers, but nobody has played for long with one yet.
Known faults and what changed last: [notes of 26 December](Documentation/changes_2026-12-26.md).

**Did we get something wrong, or does it run differently for you?** [Tell us](https://github.com/EDINMYERS/gta-sa-native-port/issues): what you did, what you saw, your processor and graphics card. Corrections are welcome; here is [how you can help](#how-you-can-help). Please attach no game files.

## 1. What you need

| | |
|---|---|
| **The game** | PS2, **USA**, version **3.00**, Greatest Hits (SLUS-20946), as an `.iso` made from your own disc, or the disc in a drive. No other version works: not PAL, not the PC or Xbox game |
| **Windows** | 10 or 11, 64-bit |
| **Free space** | 15 GB for the game and about 7 GB for Microsoft's free build tools |
| **Memory** | 16 GB. With 8 GB the build may stop |
| **Graphics card** | OpenGL 4.5 with its newest driver |
| **Processor** | The faster the better. A Ryzen 7 3700X holds 30 fps everywhere and 60 in nearly all places |
| **Internet** | Only for the installation |
| **Time** | 30 minutes to 2 hours once, depending on your processor. The PC works by itself |

## 2. Install, step by step

1. On this page press the green **Code** button, then **Download ZIP**.
2. Right-click the ZIP file, choose **Extract All...**, and pick a short folder such as `C:\Games`. Do not use OneDrive, the desktop or `Program Files`.
   Do not open anything inside the ZIP itself.
3. Open the new folder and double-click **`Play GTA San Andreas.cmd`**.
   - "Windows protected your PC" appears? Click **More info**, then **Run anyway**.
4. A window asks for your disc image. Choose your **`.iso`**. (Or drop the `.iso`, or the folder with the disc's files, onto `Play GTA San Andreas.cmd`.)
5. The setup checks your disc and your PC. If the build tools are missing, it lists them and asks. Press **Y** and Enter. Windows then asks for permission
   once or twice: choose **Yes**.
6. **Wait.** You see twelve steps, from `[1 of 12]` to `[12 of 12]`. Step 10, "Compiling", takes nearly all of the time. You can use the PC meanwhile, but
   close the browser and other large programs. The setup keeps the PC awake; only do not close the lid of a laptop.
7. At the end it says **"Done in ..."** and the game starts.

You closed the window, or the PC was switched off? Open `Play GTA San Andreas.cmd` again. It goes on where it stopped.

## 3. Play

- Double-click **`Play GTA San Andreas.cmd`**. From now on it starts the game directly.
- The very first start can stand still for up to a minute while the graphics driver prepares itself.
- **Save** at the save points in the houses, as on the PS2, or with **F6** (sleep and save).
- Your saves are in `Documents\GTA San Andreas User Files\PS2`. Copy this folder to keep a backup.
- **Close the game:** Esc, Game, Quit Game.

## 4. Controls

Keyboard, mouse and controller work at the same time; you can switch at any moment. A PS4 or Xbox controller only has to be plugged in.

**[Open the controls legend](Documentation/controls-legend.md)**, also as a [picture](Documentation/controls-poster.png) and as a [PDF to print](Documentation/controls-poster.pdf).

| Mods | Keyboard | PS4 controller (hold PS) |
|---|---|---|
| Phone | F9 | D-pad up |
| Buy a vehicle, or work on the one you sit in | F7 | D-pad right |
| Sleep and save | F6 | D-pad down |
| First person | F10 | D-pad left |
| Turn signals, high beams | `,` `.` and B | L1, R1 and Square |
| Look and snow (off at the start) | F8 | Triangle |

## 5. Mods

**[The complete list](MODS.md)**: every mod in this version, its key and how to switch it off, the ones that are still coming, and the ones that are not possible.

## 6. Settings

In the game: Esc, **Display**, then **Advanced**.

| Setting | Meaning |
|---|---|
| Resolution | 640 x 480 to 3840 x 2160, in 4:3 and 16:9 |
| Upscaling | FSR 1: draws smaller and enlarges it, for slow graphics cards |
| Anti Aliasing | FXAA, or X2 to X16 (the higher, the slower) |
| Widescreen | 16:9 picture |
| Frame Limiter | On: 30 fps, as on the PS2. Off: 60 fps |
| FPS Counter | The frame rate in the top left corner (also F5) |

**It is too slow?** Try in this order: Anti Aliasing to FXAA or off, a lower resolution with Upscaling on, then Frame Limiter on.

**Play without the mods?** Put the line `Mods = 0` into the file `Runtime\run_2026-11-28\settings.ini` in the folder of the game and start the game again. `Mods = 1` switches them on again.

## 7. Update to a new version

1. Download the new ZIP and extract it **over the old folder** (replace all files).
2. Drop your `.iso` onto `Play GTA San Andreas.cmd` once.
3. Wait. Only what changed is built again. Your saves and settings stay.

## 8. Play on another PC of yours

A script makes a folder that runs on another PC without building. Open PowerShell in the game's folder and enter:

```powershell
powershell -ExecutionPolicy Bypass -File Tools\port\Make-Portable.ps1 -Out D:\GTASA -WithMyGameFiles
```

Copy the folder `D:\GTASA` to the other PC and open `Play GTA San Andreas.cmd` in it. **This folder is for your own PCs only.** It contains the game; do not share it.

**Legion Go, Steam Deck and other devices with SteamOS: not supported yet, nobody has tried it.** You can see now whether your device would be good enough. Switch to desktop mode, open Konsole and enter:

```bash
curl -fsSLO https://raw.githubusercontent.com/EDINMYERS/gta-sa-native-port/project/Tools/steamos/check-my-device.sh
bash check-my-device.sh
```

The check only reads. It installs nothing, changes nothing and sends nothing.

## 9. Problems and answers

| What you see | What to do |
|---|---|
| "The disc is another version" | It must be the USA disc, version 3.00 (SLUS-20946) |
| "Not complete", or the image is too short | Make the `.iso` from your disc again |
| "The other files of the port are not next to this one" | You opened it inside the ZIP. Extract the ZIP first (step 2) |
| Smart App Control blocks it (some PCs with Windows 11) | It blocks programs without a known signature. The setup tells you if it is on; it can only be turned off in Windows Security |
| The tools cannot be installed | Install them yourself: [Visual Studio 2022 Build Tools](https://aka.ms/vs/17/release/vs_BuildTools.exe) with "Desktop development with C++", and [Git](https://git-scm.com/download/win). Then open the `.cmd` file again |
| "The memory ran out" | Close all other programs and open the `.cmd` file again; it goes on |
| Not enough free space | Make 22 GB free on the drive, then open the `.cmd` file again |
| The game starts and closes | Install the newest driver of your graphics card. The reason is in the newest file in the folder `Logs` |
| "A part of Windows for C++ programs is missing" | Install the [Visual C++ Redistributable](https://aka.ms/vs/17/release/vc_redist.x64.exe) from Microsoft, then start the game again |
| The game did not start and you also have GTA San Andreas for PC in Spanish or with changed texts | Repaired on 26 December: update to the newest version (section 7) |
| No sound | Plug in the headset or speakers; the game finds them within five seconds |
| The mouse is caught in the window | F2 frees it, a click in the window catches it again |
| Something else | [Open an issue](https://github.com/EDINMYERS/gta-sa-native-port/issues) with the text you see and the newest file from `Logs` |

## 10. Remove it

Delete the folder of the game. Your saves stay in `Documents\GTA San Andreas User Files\PS2`; delete that folder too if you do not want them any more.
The build tools are listed in Windows under Settings, Apps, as "Visual Studio Build Tools 2022" and "Git".

## How you can help

We test on one PC. You do not have to be a programmer; every item here helps.

**If you play**

| What | Why |
|---|---|
| Run it on another PC and tell us the frame rate (F5) in the city, on the Strip at night and in CJ's house | We have only measured one processor and one AMD card. Wanted most: Intel, NVIDIA, laptops, 8 GB of memory |
| Play missions to their end | All of them start; most have not been finished by us |
| Play a long session with a PS4, PS5 or Xbox controller | Every button of a PS4 pad answers, but nobody has played for long |
| Compare with a real PS2: colours, sounds, speed of cars and people | Differences are easy to miss when you see only one of them |
| Follow the installation guide and tell us where you got stuck | A sentence that is not clear is a fault too |

**If you write code**

- Speed inside CJ's house and in other slow places (native versions of the 3D programs, branch `runtime`).
- The installer on Windows in other languages, with little memory or a full drive.
- Reading the code and telling us what is wrong. Small pull requests with one change each are the easiest to check: game and installer to the branch `project`, engine to the branch `runtime`.

**How to report:** [open an issue](https://github.com/EDINMYERS/gta-sa-native-port/issues) with what you did, what you saw, your processor, graphics card and memory, and the newest file from `Logs`. Look through the file first: it can contain the name of your Windows user.

**Please never send** game files, an `.iso`, a finished `.exe`, or code that is not your own.

## Status

Work in progress, playable from start to end of the map: the game boots, plays the intro, cutscenes and missions, saves and loads. 214 places have been visited in test tours; every
mission has been started, most have not been played to the end yet. On a Ryzen 7 3700X with an RX 6900 XT at 1920 x 1080: 60 fps in nearly all places,
also on the Las Venturas Strip at night and at the beach; about 40 inside CJ's house. What changed last: [changes](Documentation/changes_2026-12-26.md).

**Known faults in this version**

- Repaired on 27 December: a copy of CJ's weapons hung in the air where you had saved, one more with each save. Load an older save and the copies are gone; the next save is without them.
- Inside CJ's house the game runs at about 40 fps instead of 60. A faster version reaches 60 in our tests; it is not in this version, because one check still fails.
- Most missions have been started but not played to their end by us, and a controller has not been used for a long session.
- The installation still compiles for a long time. A faster installer with its own window is being tested and is **not** in this version.

Missing one? [Tell us](https://github.com/EDINMYERS/gta-sa-native-port/issues).

## For developers

`Play GTA San Andreas.cmd` runs `Tools/builder/Install.ps1`, which runs the steps of `Tools/builder/Build-FromIso.ps1`:

```powershell
git clone -b project https://github.com/EDINMYERS/gta-sa-native-port.git gtasa
git clone -b runtime https://github.com/EDINMYERS/gta-sa-native-port.git gtasa\PS2Recomp
cd gtasa
powershell -ExecutionPolicy Bypass -File Tools\builder\Build-FromIso.ps1 -Iso "D:\path\to\your.iso"
```

If a step fails, fix the cause and go on with `-From <step>`. `-PcGxt <american.gxt>` takes the prompts with PC key names from your 2005
PC game. `-Vu1Aot` compiles the game's 3D programs ahead of time (a 4-minute unattended run, then more compiling).

- `Tools/builder/` setup and build scripts; `Tools/port/` test and portable-folder scripts; `Tools/` disc and ELF helpers.
- `Builds/config/` recompiler settings and function maps (addresses and names only, no game code).
- `Builds/native/` launcher, glue code (`*.inc`), CMake project, pad scripts for unattended tests.
- `Documentation/` status and design notes.
- Branch `runtime`: the PS2Recomp fork.

Not affiliated with or endorsed by Rockstar Games, Take-Two Interactive or Sony. Grand Theft Auto is a trademark of Take-Two
Interactive.
