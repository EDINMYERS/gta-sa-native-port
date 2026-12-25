# GTA San Andreas - native PC port of the PS2 version

A native Windows version of **Grand Theft Auto: San Andreas** for the PlayStation 2, made by static recompilation with a fork of
[PS2Recomp](https://github.com/ran-j/PS2Recomp): the game's PS2 code is translated to C++ and compiled for your PC. It is
not an emulator.

> This repository contains no game data and no code generated from the game. You need your own copy of the game. Your PC
> builds the game from your own disc, once.

## Play

1. **Download:** the green **Code** button above, then **Download ZIP**. Right-click the file, **Extract All**, to a short path such as
   `C:\Games` (not into OneDrive).
2. **Open `Play GTA San Andreas.cmd`** and choose the `.iso` of your disc. (Dropping the `.iso` on that file works too.)
3. **Wait.** The first time, your PC builds the game: 1 to 2 hours. You can keep using it.
4. **Play.** The game starts by itself. From then on the same file starts it directly.

> **Tested (2026-12-24):** the one-file setup ran from the disc image to the running game on one PC, not on a second one yet. If it stops with
> an error, please open an issue with the text it shows.

The setup asks before it installs anything. If you stop it, open the file again: it goes on where it was.

<details>
<summary><b>Questions and problems</b></summary>

- **Which disc?** See the table below. The setup checks it before anything else.
- **No `.iso`, but the disc or its files?** Put the disc in the drive, or drop the folder with the files on the `.cmd` file.
- **"Windows protected your PC" or "unknown publisher":** the file came from the internet. "More info", then "Run anyway".
- **Smart App Control** (some PCs with Windows 11) blocks programs without a known signature. It may block this file or the finished
  game, because your own PC made it. The setup tells you if it is on.
- **It says the disc is another version, or not complete:** it needs the USA disc, version 3.00. An image that is too short was not
  copied or made completely: make it again from your disc.
- **It wants to install tools:** building needs Microsoft's free Visual Studio 2022 Build Tools (about 7 GB) and Git. Say Y and
  they are installed with winget, the package manager of Windows, or install them yourself; it tells you where. Windows asks for
  the administrator password of the PC for that.
- **The memory ran out while building:** close other programs, above all the browser, and open the file again.
- **The first start stands still:** the graphics driver prepares itself. Usually a second or two, on some graphics cards up to a minute. Please wait.
- **A new version:** download the ZIP again, unpack it over the old folder and drop your `.iso` on the `.cmd` file. What did
  not change is not built again; after a big change it takes as long as the first time.
- **On another PC of yours:** a script makes a folder that runs there without building. It is for your own PCs only, because it
  contains code made from the game: do not share it. Open PowerShell in this folder and enter
  `powershell -ExecutionPolicy Bypass -File Tools\port\Make-Portable.ps1 -Out D:\GTASA -WithMyGameFiles`

</details>

## Supported editions

| Edition | Status |
|---|---|
| PS2, USA, v3.00, Greatest Hits (SLUS-20946) | Supported |
| Other PS2 versions, PC, Xbox | No |

## What your PC needs

- Windows 10 or 11, 64-bit, 15 GB free for the game and about 7 GB for the tools.
- 16 GB of memory for building. With less it compiles fewer parts at once, but one part alone was seen taking about 7 GB, so 8 GB may
  not be enough. Close other programs while it builds.
- A graphics card with OpenGL 4.5 and its newest driver. Without it the game runs, but slowly.
- A fast processor: on a Ryzen 7 3700X it holds 30 fps everywhere, and with the Frame Limiter off 60 in most places, about 55 on the busiest
  street. With four cores it stays close to 30.

## Features

- Keyboard and mouse as in the 2005 PC version, with the mouse turning the camera directly, or a controller. Switch at any
  time. The hints on screen name PS2 buttons; if the 2005 PC game is installed in its usual folder, they name PC keys and follow the
  device you use.
- **Two players** (new): F4 switches it on and off. With one controller, that is player 2, and keyboard and mouse stay
  player 1. With two controllers, each player has one.
- Display menu with an **Advanced** page: resolution from 640 x 480 to 3840 x 2160 (4:3 and 16:9), upscaling (FSR 1), anti aliasing
  (FXAA or X2 to X16), widescreen, 60 fps, mip mapping, fullscreen. F11 switches fullscreen too, F5 the small frame rate number in the top left corner.
- Cheats typed on the keyboard, as on the PC.
- Saves in `Documents\GTA San Andreas User Files\PS2`; a replaced save is kept next to it.

All keys and buttons: [controls legend](Documentation/controls-legend.md), [details](Documentation/controls_2026-12-15.md).

### Extras

Not in the PS2 game, made for this port (own code, inspired by well-known PC mods; no mod files are included):

| Key | What it does |
|---|---|
| F6 | Sleep: eight hours pass, CJ is healthy again, and the save page opens (on foot, not while the police is looking for him) |
| F7 | On foot: buy a vehicle. In a vehicle: colour, wheels, nitro, hydraulics, repair, or park it for good (it is there again after loading) |
| F8 | Fresher look on or off: contrast, colours, glow, sharpness |
| F9 | Phone: meals, body armour, mechanic, taxi home, pizza deliveries |
| F10 | First-person view on foot, with the mouse |

Arrows and Enter work in the lists. Without a key: weapons CJ does not hold hang on his back and hip, people in the street talk, call or fight,
now and then somebody is robbed (stop the thief for a reward), CJ gasps for breath when he is badly hurt, and after an arrest he waits in a cell (40 seconds).
`PS2X_GTA_MODS=0` turns all of it off; `PS2X_GTA_MODS_JAIL`, `_WEAPONS`, `_PEOPLE`, `_EVENTS`, `_LOOK`, `_SAVE` set to 0 turn off one part.

## Status

Work in progress. The game boots, plays the intro, cutscenes and missions, saves and loads. All cities and the countryside have been
visited in test tours (214 places); every mission has been started, most have not been played to the end yet. What changed last and what is
next: [changes](Documentation/changes_2026-12-24.md).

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
