# GTA San Andreas - native PC port of the PS2 version

A native Windows version of **Grand Theft Auto: San Andreas** for the PlayStation 2, made by static recompilation with a fork of
[PS2Recomp](https://github.com/ran-j/PS2Recomp): the game's PS2 code is translated to C++ and compiled for your PC. It is not an emulator.

> **There is no game in here.** You need your own disc of the PS2 game. Your PC builds the game from it, once. Please do not ask for the game, an
> `.iso` or a finished `.exe`: the `.exe` contains the game's own code and may not be passed on.
>
> **Only one disc works: PlayStation 2, USA, version 3.00, "Greatest Hits" (SLUS-20946).** Not the first USA discs (1.03), not Europe (PAL), not Japan, and not the PC,
> Xbox or phone game. Every version has its code in other places; ours is made for this one.

**Contents:** [What you need](#1-what-you-need) · [Install](#2-install-step-by-step) · [Play](#3-play) · [Controls](#4-controls) · [Mods](#5-mods) ·
[Settings](#6-settings) · [Update](#7-update-to-a-new-version) · [Another PC](#8-play-on-another-pc-of-yours) · [Problems](#9-problems-and-answers) · [Remove](#10-remove-it) · [How you can help](#how-you-can-help)

## Progress

![Progress: the game 99 %, work list 23 of 23 steps](Documentation/progress.png)

Our own numbers, measured on our test PC. **100 % means that everything we test in that area passes, not that it has no faults.** Green is done; yellow would be work that is not finished yet.
Not in the picture: controllers. We have played with a PS4 controller, but not for hours yet.
Known faults and what changed last: [notes of 1 January](Documentation/changes_2027-01-01.md), [of 31 December](Documentation/changes_2026-12-31.md), [of 30 December](Documentation/changes_2026-12-30.md), [of 29 December](Documentation/changes_2026-12-29.md) and [of 28 December](Documentation/changes_2026-12-28.md).

**Did we get something wrong, or does it run differently for you?** [Tell us](https://github.com/EDINMYERS/gta-sa-native-port/issues): what you did, what you saw, your processor and graphics card. Corrections are welcome; here is [how you can help](#how-you-can-help). Please attach no game files.

## 1. What you need

| | |
|---|---|
| **The game** | PS2, **USA**, version **3.00**, Greatest Hits (SLUS-20946), as an `.iso` made from your own disc, or the disc in a drive. No other version works: not PAL, not the PC or Xbox game |
| **Windows** | 10 or 11, 64-bit |
| **Free space** | 15 GB for the game and about 7 GB for Microsoft's free build tools (the 7 GB are an estimate) |
| **Memory** | 16 GB. 8 GB should work and take longer, but nobody has tried it yet |
| **Graphics card** | OpenGL 4.5 with its newest driver |
| **Processor** | The faster the better. A Ryzen 7 3700X holds 60 fps in nearly all places we measured. Eight cores are best: the game then gives its four busiest parts a core each |
| **Internet** | Only for the installation |
| **Time** | Once. Our test PC (8 cores, 16 GB) needs about 13 minutes; a slower one needs longer. The free build tools come on top. The PC works by itself |

## 2. Install, step by step

Never done anything like this? The [guide](GUIDE.md) explains every click and what to do when something goes wrong. The short way:

1. On this page press the green **Code** button, then **Download ZIP**.
2. Right-click the ZIP file, choose **Extract All...**, and pick a folder such as `C:\Games`. Do not use OneDrive (the desktop is often in it) or `Program Files`.
   Do not open anything inside the ZIP itself.
3. Open the new folder and double-click **`Play GTA San Andreas.cmd`**.
   - "Windows protected your PC" appears? Click **More info**, then **Run anyway**.
4. A window opens. Your `.iso` lies in this folder, or the disc is in a drive? The window finds it: press **Install**.
   Otherwise press **Choose your .iso**, or drop the `.iso` into the window. (A folder with the files of the disc works, too.)
   If it is the wrong disc, the window says so in one sentence.
5. If your PC has no build tools yet, the window lists them. Press **Install them**. Windows then asks for permission once or twice: choose **Yes**.
6. **Wait.** A bar shows how far it is and about how many minutes are left. You can use the PC meanwhile: it always keeps a part of the processor and
   of the memory free. Is the PC still too slow for you? Tick **Slower** in the window: half of the processor stays free, and it takes longer.
   The PC stays awake; only do not close the lid of a laptop.
7. Press **Play**.

You closed the window, or the PC was switched off? Open `Play GTA San Andreas.cmd` again and press **Go on**. It goes on where it stopped.

The same window has **Settings** (resolution, frame rate, mods on or off), **Controls** (the picture of all keys), **My saves** and **Help**. Once your disc has been read it shows the
loading screens and the letters of the game. They come from your own disc; there is nothing of the game in this download.

No window appears? Hold Shift, right-click the empty space in the folder, choose "Open in Terminal" or "Open PowerShell window here", and enter
`& ".\Play GTA San Andreas.cmd" /console`. The same setup then runs there and asks its questions as text.

## 3. Play

- Double-click **`Play GTA San Andreas.cmd`** and press **Play**.
- The very first start can stand still for up to two minutes while the graphics driver prepares itself.
- **Save** at the save points in the houses, as on the PS2, or with **F6** (sleep and save).
- Your saves are in `Documents\GTA San Andreas User Files\PS2` (**My saves** in the window). Copy this folder to keep a backup.
- **Close the game:** Esc, Game, Quit Game.

## 4. Controls

Keyboard, mouse and controller work at the same time; you can switch at any moment. A PS4 controller only has to be plugged in (USB). An Xbox controller should work the same way; nobody has tried one.

**[Open the controls legend](Documentation/controls-legend.md)**, also as a [picture](Documentation/controls-poster.png) and as a [PDF to print](Documentation/controls-poster.pdf).

| Mods | Keyboard | Controller: hold the first, press the second |
|---|---|---|
| Phone, on foot | F9 | D-pad up + Triangle |
| Buy a vehicle, or work on the one you sit in | F7 | D-pad up + L1 |
| Sleep and save, on foot | F6 | D-pad down + Square |
| First person | F10 | D-pad up + Circle |
| Turn signals, high beams | `,` `.` and B | D-pad down + L1, R1 and Circle |
| Look and snow (off at the start) | F8 | D-pad down + Triangle, on foot |
| **Mod menu: every mod on or off**, on foot | Insert | D-pad up + Cross |

The keys are tested. A short tap on the D-pad still does what the game made it for. Hold it a little longer on foot and the game lists the combinations. They need no special button, so an Xbox controller should do them, too. On a PS4 controller you can hold the PS button as well ([list](MODS.md)). The mod menu, the phone and first person were opened with a real PS4 controller on Windows; the other combinations are tested with a simulated controller only.
The mod menu opens on foot, not during a mission.

## 5. Mods

**[The complete list](MODS.md)**: every mod in this version, its key and how to switch it off, the ones that are still coming, the ones that are not possible, and [whose work is in here](MODS.md#our-own-work-and-credits).

New: the phone is a mobile phone of 1992 with its own display and keys, rockets and tank shells bring down houses (never during a mission), and first person also works while swimming, in free fall, under the parachute and in planes, helicopters and boats. The colours are those of the original game;
the fresher look is off until you press F8.

## 6. Settings

In the window before the game: **Settings**. In the game: Esc, **Display**, then **Advanced**.

| Setting | Meaning |
|---|---|
| Resolution | 640 x 480 to 3840 x 2160, in 4:3 and 16:9 |
| Upscaling | FSR 1: draws smaller and enlarges it, for slow graphics cards |
| Anti Aliasing | FXAA, or X2 to X16 (the higher, the slower) |
| Widescreen | 16:9 picture |
| Frame Rate | 30 (as on the PS2), 60, up to 120, up to 144, or No limit. Above 60 is for fast PCs with a screen of more than 60 Hz. Menus and cutscenes stay at 60 at most |
| FPS Counter | The frame rate in the top left corner (also F5) |

**It is too slow?** Try in this order: Anti Aliasing to FXAA or off, a lower resolution with Upscaling on, then a lower Frame Rate (60, then 30).

**Play without the mods?** Open `Play GTA San Andreas.cmd`, press **Settings** and take the tick at **Extras on** away. It counts from the next start. (The same as the line `Mods = 0` in `Runtime\run_2026-11-28\settings.ini`.) [MODS.md](MODS.md#switch-mods-off) says how to switch off a single one.

## 7. Update to a new version

1. Download the new ZIP and extract it **over the old folder** (replace all files).
2. Open `Play GTA San Andreas.cmd` and press **Update the game**.
3. Wait. Only what changed is built again. Your saves and settings stay.

Has your version no such window yet? Then everything is built again this one time, and it takes nearly as long as a new installation.

## 8. Play on another PC of yours

A script makes a folder that needs no building on the other PC. We have started such a folder on our own PC only, not on a second one yet. Open PowerShell in the game's folder and enter:

```powershell
powershell -ExecutionPolicy Bypass -File Tools\port\Make-Portable.ps1 -Out D:\GTASA -WithMyGameFiles
```

Copy the folder `D:\GTASA` to the other PC and open `Play GTA San Andreas.cmd` in it. **This folder is for your own PCs only.** It contains the game; do not share it.

**Legion Go, Steam Deck and other devices with SteamOS: nobody has tried it yet.** A script brings your finished game from your PC to your own device, over your Wi-Fi at home: [the way, step by step](Tools/steamos/LEGION.md). You can see before that whether your device would be good enough. Switch to desktop mode, open Konsole and enter:

```bash
curl -fsSLO https://raw.githubusercontent.com/EDINMYERS/gta-sa-native-port/project/Tools/steamos/check-my-device.sh
bash check-my-device.sh
```

The check only reads. It installs nothing, changes nothing and sends nothing.

## 9. Problems and answers

| What you see | What to do |
|---|---|
| "This is another disc" or "another version of the game" | It must be the USA disc, version 3.00 (SLUS-20946). Press **Choose another .iso** |
| "This disc image is not complete" | Make the `.iso` from your disc again |
| "This is not an .iso file" | Unpack a `.zip`, `.7z` or `.rar` first. A `.bin` with a `.cue` has to be converted to `.iso` |
| "The other files of the port are not next to this one" | You opened it inside the ZIP. Extract the ZIP first (step 2) |
| "The game cannot be made in this folder" | Close the window, move the whole folder to a place such as `C:\Games`, and open it there. Spaces are no problem, and letters with accents should be none; OneDrive, network drives and names with `[` or `]` are |
| No window appears | Use the console way at the end of step 2 |
| "The setup is already running" | Another window of it is still open. If you see none, restart the PC |
| Smart App Control blocks it (some PCs with Windows 11) | It blocks programs without a known signature. The window tells you if it is on; it can only be turned off in Windows Security |
| The tools cannot be installed | Install them yourself: [Visual Studio 2022 Build Tools](https://aka.ms/vs/17/release/vs_BuildTools.exe) with "Desktop development with C++", and [Git](https://git-scm.com/download/win). Then press **Go on** |
| "The memory of this PC ran out" | Close all other programs and press **Go on**; what is finished is kept |
| "The download from GitHub did not work" | Check the internet connection and press **Go on** |
| Not enough free space, or "Drive C: is full" | Make 15 GB free on the drive (22 GB if the tools are missing), then press **Go on** |
| The PC is too slow while it installs | Tick **Slower** in the window; it works from the next minute on |
| "That did not work" with another text | Press **Go on** once. If it stops again: **Copy the text**, then **Ask for help** |
| The game starts and closes | Install the newest driver of your graphics card. The reason is in the newest file in the folder `Logs` |
| "A part of Windows for C++ programs is missing" | Install the [Visual C++ Redistributable](https://aka.ms/vs/17/release/vc_redist.x64.exe) from Microsoft, then start the game again |
| The game did not start and you also have GTA San Andreas for PC in Spanish or with changed texts | Repaired on 26 December: update to the newest version (section 7) |
| No sound | Plug in the headset or speakers; the game finds them within five seconds |
| The mouse is caught in the window | F2 frees it, a click in the window catches it again |
| Something else | [Open an issue](https://github.com/EDINMYERS/gta-sa-native-port/issues) with the text you see and the newest file from `Logs` |

## 10. Remove it

Delete the folder of the game. Your saves stay in `Documents\GTA San Andreas User Files\PS2`; delete that folder too if you do not want them any more.
If the path of the game was long or had letters with accents, there is also a small folder `C:\ProgramData\GtaSaPort` with a second name for it: delete it as well.
The build tools are listed in Windows under Settings, Apps, as "Visual Studio Build Tools 2022" and "Git".

## How you can help

We test on one PC. You do not have to be a programmer; every item here helps.

**If you play**

| What | Why |
|---|---|
| **You own another version of the PS2 disc: USA 1.03, Europe (PAL) or Japan?** [Tell us](https://github.com/EDINMYERS/gta-sa-native-port/issues) and test for us | We want the port to work with every version, but we only have the USA disc 3.00. Tell us which one you own. Please never send the game itself, no `.iso` and no files from it |
| Run it on another PC and tell us the frame rate (F5) in the city, on the Strip at night and in CJ's house | We have only measured one processor and one AMD card. Wanted most: Intel, NVIDIA, laptops, 8 GB of memory |
| Play missions to their end | All of them start; most have not been finished by us |
| Play a long session with a PS4, PS5 or Xbox controller | We have played with a PS4 controller only for short times |
| Compare with a real PS2: colours, sounds, speed of cars and people | Differences are easy to miss when you see only one of them |
| Follow the [installation guide](GUIDE.md) and tell us where you got stuck | A sentence that is not clear is a fault too |
| Install it on Windows 10, on a PC with 8 GB, or from a real disc in a drive | We have only one PC: Windows 11, 16 GB, no disc drive. Tell us how long it took and whether it stopped |
| Translate [GUIDE.md](GUIDE.md), Spanish first | It exists only in English |

**If you write code**

- Speed in slow places (native versions of the 3D programs, branch `runtime`).
- The installer on Windows in other languages, with little memory or a full drive.
- Reading the code and telling us what is wrong. Small pull requests with one change each are the easiest to check: game and installer to the branch `project`, engine to the branch `runtime`.

**How to report:** [open an issue](https://github.com/EDINMYERS/gta-sa-native-port/issues) with what you did, what you saw, your processor, graphics card and memory, and the newest file from `Logs`. Look through the file first: it can contain the name of your Windows user.

**Please never send** game files, an `.iso`, a finished `.exe`, or code that is not your own.

## Status

Work in progress. You can play in the whole map: the game boots, plays the intro, cutscenes and missions, saves and loads. 310 places have been visited in test tours; every
mission has been started, most have not been played to the end yet. On a Ryzen 7 3700X with an RX 6900 XT at 1920 x 1080: 60 fps in nearly all places we measured,
also in the centre of Los Santos in the rain, on the Las Venturas Strip at night and inside CJ's house. The hardest place we know, a pile-up with burning cars on the Strip at night, runs at 57 to 58 fps on average and falls to 45 to 53 for some seconds. A trained build on our own PC reaches 58.9 to 59.7 fps on average there ([what that is](Documentation/changes_2026-12-31.md#tried-on-our-own-pc-a-trained-build)). What changed last: [1 January](Documentation/changes_2027-01-01.md), [31 December](Documentation/changes_2026-12-31.md), [30 December](Documentation/changes_2026-12-30.md), [29 December](Documentation/changes_2026-12-29.md), [28 December](Documentation/changes_2026-12-28.md), [26 December](Documentation/changes_2026-12-26.md).

**Known faults in this version**

- Repaired on 27 December: a copy of CJ's weapons hung in the air where you had saved, one more with each save. Load an older save and the copies are gone; the next save is without them.
- Most missions have been started but not played to their end by us, and a controller has not been used for a long session.
- Nobody has tried yet: Windows 10, Windows in another language than English, 8 GB of memory, Intel processors, NVIDIA and Intel graphics, Windows on ARM, and the page that installs
  the build tools (our PC had them already). They should work; for ARM that is a guess.

Missing one? [Tell us](https://github.com/EDINMYERS/gta-sa-native-port/issues).

## For developers

`Play GTA San Andreas.cmd` opens `Tools/builder/Launcher.ps1`. That runs `Tools/builder/Install.ps1`, which runs the steps of `Tools/builder/Build-FromIso.ps1`:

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
