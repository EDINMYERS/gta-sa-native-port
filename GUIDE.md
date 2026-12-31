# GTA San Andreas on your PC: from the download to playing

This guide needs no knowledge. If you can unpack a ZIP file and double-click, you can do it. Read the six steps once, then do them one after the other.

The names of buttons of Windows are given in English. If your Windows speaks another language, look for the same place; the window of the game itself is always in English.

**What happens?** Your PC makes the game itself, once, from **your own PS2 disc**. On our PC (8 cores, 16 GB of memory) that takes about 13 minutes; a slower PC needs longer. After that it starts like any other game.
There is no game in the download, and nobody may give you one: please do not ask for an `.iso` or a finished `.exe`.

**Which disc?** Only the PS2 game from the **USA, version 3.00, "Greatest Hits" (SLUS-20946)**. No other version works.

![How far the port is](Documentation/progress.png)

**Is it finished?** You can play in the whole map, with sound, saves and all controls, but it is not free of faults. The picture shows our own numbers, measured on our test PC: 100 % means that everything
we test in that area passes, not that nothing can go wrong. What we know about: [Known faults](#known-faults).

## What you need

| | You need | How do I see that? |
|---|---|---|
| **The disc** | GTA San Andreas for the **PS2**, sold in the **USA**, version **3.00**, "Greatest Hits" (SLUS-20946) | Red "Greatest Hits" stripe on the box, and SLUS-20946 on the disc. The first USA edition has the same number but is version 1.03 and does not work. Not sure? Just try: the window checks the disc in a few seconds, before it does anything else |
| **Windows** | Windows 11 or 10, 64-bit (we have only tried 11) | Settings, System, About |
| **Memory (RAM)** | 16 GB. 8 GB should work and take longer, but nobody has tried it yet | The same page |
| **Free space** | **15 GB** on the drive where the game goes, and **7 GB more on C:** if your PC has no build tools yet (most PCs have none) | Open "This PC" |
| **Graphics card** | Any with OpenGL 4.5, about from 2012 on, with its **newest driver** | See "Before you start" |
| **Internet** | Only for the installation | |
| **Administrator password** | Only if the free tools of Microsoft are missing | It is your own password if the PC is yours |

### The disc, or an image of it

You need **one** of these. All of them are the same for the game:

- **The disc in a DVD drive.** Then you need no other program. A DVD drive with a USB plug should do as well. (Nobody has tried a real drive yet.)
- **A folder with all files of the disc.** On any PC with a DVD drive: open the disc in "This PC", mark everything (Ctrl + A), copy it into a new folder, and carry that folder over, for example on a USB stick with 8 GB.
- **An `.iso` file made from your disc.** An `.iso` is one large file (about 4.2 GB) with everything that is on the disc. Windows cannot make one itself; free programs can, for example ImgBurn
  ("Create image file from disc"). Do that on any PC with a DVD drive and carry the file over.

Not possible: the disc of the PC, Xbox or PS3 version, a European or Japanese disc, a `.zip`, `.7z` or `.rar` (unpack it first), a `.bin` with a `.cue` (convert it to `.iso` first).

### Before you start

1. Install the newest driver of your graphics card, from its maker: [NVIDIA](https://www.nvidia.com/drivers), [AMD](https://www.amd.com/support) or
   [Intel](https://www.intel.com/content/www/us/en/download-center/home.html). You do not know which one you have? Right-click the Start button, choose **Device Manager**, open **Display adapters**.
2. A laptop: plug in the charger.
3. Close the browser and other large programs when you get to step 5.

## Step 1: Download

1. Open <https://github.com/EDINMYERS/gta-sa-native-port>.
2. Press the green button **Code**, then **Download ZIP** at the bottom of the small menu. No account is needed.
3. The file `gta-sa-native-port-project.zip` is now in your folder **Downloads**.
   It is small (about 10 MB), because the game itself is not in it.

## Step 2: Unpack

1. Right-click the ZIP file and choose **Extract All...**
2. Delete what is in the field, write `C:\Games` and press **Extract**. (Windows makes this folder if it is not there. Another drive is fine as well, for example `D:\Games`.)
3. A new folder opens: `gta-sa-native-port-project`. This is **the folder of the game**. It stays there; the finished game will be in it, too.

Do not start anything inside the ZIP itself. Do not use OneDrive, a network drive, a USB stick or `Program Files`. The desktop and "Documents" are often in OneDrive without you noticing: take `C:\Games`.

## Step 3: Open the window

1. In the folder of the game, double-click **`Play GTA San Andreas.cmd`**. (Windows may hide the `.cmd` at the end. It is the only file whose name begins with "Play".)
2. Windows may ask, because the file comes from the internet:
   - "Windows protected your PC": click **More info**, then **Run anyway**.
   - "The publisher could not be verified": click **Run** (or **Open**).
3. A black window appears for a moment, then the window of the game with the page **Choose your disc image** or **Install from this disc?**.

No window after half a minute? See [No window appears](#no-window-appears).

The page **"The game cannot be made in this folder"** instead? The text on it says why: see [The folder](#the-folder).

## Step 4: Choose your disc

**The easiest way:** put your `.iso` into the folder of the game, or the disc into the drive, and open the window. It finds the disc by itself after a second or two and shows its name. Press **Install**.

Otherwise:

- You have an `.iso` somewhere else: press **Choose your .iso** (or **Choose another**), find the file, press **Open**. Or drop the file into the window.
- You have a folder with the files of the disc: press the Windows key + E, find the folder, and drag it with the mouse into the window. Both windows must be visible beside each other. A drive with the disc can be dragged as well.
- Two copies of the game in the folder: the window does not guess, press **Choose your .iso**.

The window checks the disc at once. If it is the wrong one, it says so, and nothing has been copied yet.

You do not know whether your PC has the tools that are needed? The window finds out by itself.

**If your PC has no build tools**, a page lists what is missing: "Visual Studio 2022 Build Tools" from Microsoft and "Git". Both are free. They turn the code of the game into a program.

1. Press **Install them**. With that you accept their licences (the button **Read the licences** shows them).
2. Windows asks once or twice whether the program may change your PC: press **Yes**.
3. A window of Microsoft shows how far it is. How long that takes depends on your internet connection; we have not measured it. It closes by itself; you press nothing.
4. If Windows wants a restart: restart the PC, open `Play GTA San Andreas.cmd` again and press **Go on**.

Pressed **Not now**? Nothing happens. The game cannot be made without these tools; press **Go on** when you want them.

## Step 5: Wait

A bar shows how far it is and about how many minutes are left. **You have nothing to do.**

This is normal:

- The PC gets loud and warm. It calculates as much as it can.
- The bar does not move evenly. It can stand still for some minutes.
- You can use the PC meanwhile. If it feels too slow, tick **Slower** under the bar: half of the processor stays free, and it takes longer. You can change that at any time; it takes a minute or two until you notice it.
- The PC does not go to sleep by itself. Do not close the lid of a laptop.
- You can leave it alone, also over night. If Windows restarts for an update meanwhile, nothing is lost: open the window again and press **Go on**.

You can stop at any time: press **Stop** or close the window. What is finished is kept, also when the PC was switched off. Next time open `Play GTA San Andreas.cmd` and press **Go on**: it goes on where it stopped.

If something goes wrong, the window says what, in one or two sentences. Look for these words in [What the window says](#what-the-window-says-and-what-you-do).

## Step 6: Play

1. Press **Play**.
2. The very first start can stand still for up to two minutes, and Windows may say "Not responding": the graphics driver prepares itself. **Wait, do not close it.** Later starts are quick.
3. The game begins with its films. **Enter** skips them.

From now on: open `Play GTA San Andreas.cmd`, press **Play**. For an icon on the desktop: right-click the file, **Send to**, **Desktop (create shortcut)**. (Windows 11: right-click, **Show more options** first.)

**The most important keys.** The page **Controls** of the window shows all of them. A PS4 controller works, too: plug it in with its USB cable. An Xbox controller should work the same way; nobody has tried one.

| | On foot | In a car |
|---|---|---|
| Move | W A S D | W A S D |
| Look around | Mouse | Mouse |
| Run / handbrake | Left Shift | Space |
| Jump | Space | |
| Hit, shoot | Left mouse button | Left mouse button |
| Aim | Right mouse button | |
| Get in, get out | F or Enter | F or Enter |
| Menu | Esc | Esc |
| Get the mouse out of the game | F2 | F2 |
| Full screen | F11 | F11 |

**Save** at the floating disk symbols in the houses, or with **F6** (sleep and save). **Close the game:** Esc, **Game**, **Quit Game**.

**It is too slow, or too small?** In the window before the game: **Settings**. Resolution makes the picture sharper; "Smooth edges" off and "Draw smaller and enlarge" on make it faster.

**The extras.** This version can do a few things the PS2 game could not: **F6** sleep and save, **F7** buy or change a vehicle, **F9** phone (arrow keys choose, Enter calls, F9 hangs up), **F10** first person. A rocket or a tank shell brings down a house, but never during a mission.
**Insert** opens the **mod menu** (on foot, not during a mission): every extra on or off, or all of them off for the original game. [The complete list](MODS.md).
You want to play without them? In the window: **Settings**, take the tick at **Extras on** away. It counts from the next start. (The same as the line `Mods = 0` in the file `Runtime\run_2026-11-28\settings.ini`.) The [list](MODS.md#switch-mods-off) says how to switch off a single one.

## What the window says, and what you do

"Go on", "Stop" and the others are buttons of the window. After every one of these messages everything that is finished is kept.

### The folder

| It says | What you do |
|---|---|
| Title: "The game cannot be made in this folder" | The text below it says why. The next lines of this table say what to do |
| "This folder is on a network", "This folder is in OneDrive" | Close the window. Move the whole folder of the game to `C:\Games` and open it there |
| "The path of this folder has a [, a ] ..." | Rename the folder that has this sign in its name, or move everything to `C:\Games` |
| "The path of this folder is too long", "The compiler cannot work in this folder" | Move the whole folder to `C:\Games` |
| "This version of Windows is too old for a folder name with special letters", "The game cannot start from a folder with [ or ] in its name" | The same |
| "Windows does not let programs write into this folder" | The folder is in `Program Files`, or belongs to another user. Move it to `C:\Games` |
| "The other files of the port are not next to this one" | You started it inside the ZIP. Do step 2 |

### The disc

| It says | What you do |
|---|---|
| "This is another disc (...)" | It is another game, or San Andreas from another country (SLES = Europe). You need the USA disc, SLUS-20946 |
| "The program of the game (SLUS_209.46) is not there" | This folder, drive or `.iso` does not hold the PS2 game. Choose the drive or folder in which the file `SLUS_209.46` is |
| "This is another version of the game, or it is damaged" | Mostly the first USA edition (1.03). You need the "Greatest Hits" edition, version 3.00. If you have it: make the `.iso` again |
| "This is not an .iso file" | Unpack a `.zip`, `.7z` or `.rar` first. Convert a `.bin` with a `.cue` to `.iso` |
| "This file cannot be read as the image of a DVD" | The file is damaged, or something else with the ending `.iso`. Make it again from your disc |
| "This disc image is not complete" | The copy stopped too early. Copy the `.iso` again, or make it again |
| "Files of the game are missing, not complete or changed" | Copy all files from the disc again, or use the disc itself. Files changed by mods do not work here |
| "Copying ... did not work", "unexpected end of image" | Clean the disc with a soft cloth, from the middle to the edge, and press **Go on**. From an `.iso`: make it again. Also look whether the drive is full |
| "The files of the game were not copied completely" | The drive is full, or a virus scanner removed files. Make room, then press **Go on** |
| "No disc image was chosen", "Not found: ..." | The `.iso` was moved, or the disc is not in the drive. Choose it again |

### The free tools

| It says | What you do |
|---|---|
| "The tools were not installed (0x...)" | Did you press **Yes** when Windows asked? Is the PC online? Then press **Go on**. The same again: install them yourself, see below |
| "The tools are not complete yet" | Restart the PC and press **Go on**. If it says so again, install them yourself, see below |
| "Install them yourself, then ..." | See [Installing the tools yourself](#installing-the-tools-yourself) |
| "Visual Studio is there, but without its CMake tools" | Start menu, **Visual Studio Installer**, **Modify**, tab **Individual components**, tick **C++ CMake tools for Windows**, **Modify** |
| "Visual Studio is there, but without the Windows SDK" | The same place, tick the newest **Windows 11 SDK** |
| "The C++ compiler of Visual Studio does not start" | Start menu, **Visual Studio Installer**, **More**, **Repair**. Then **Go on** |

### Internet

| It says | What you do |
|---|---|
| "The download from GitHub did not work" | Is the PC online? Open github.com in the browser. If that works, press **Go on**. If it does not, wait or use another network (some schools and companies block it) |
| "The download of open-source libraries from GitHub did not work", "Preparing the translator failed" | The same |

### Memory, space, other programs

| It says | What you do |
|---|---|
| "Drive C: has ... GB free; the setup needs ... GB", "There is not enough free space on drive ..." | Make room: empty the recycle bin, then Settings, System, Storage, **Temporary files**. Or move the folder of the game to a larger drive |
| "The drive is full", "Drive C: is full" | Make room on the drive that is named. It can be C: even if the game is on D:, because Windows keeps temporary files there |
| "The memory of this PC ran out" | Close all other programs, above all the browser. Restart the PC if you are not sure. Then **Go on** |
| "Another program is using the new files" | Mostly a virus scanner. Wait a minute, then **Go on** |
| "Another compile is still running in this folder", "The setup is already running in another window" | Restart the PC, open the window again, **Go on** |
| "This window is open already" | Look for "GTA San Andreas" in the task bar. If it is not there, restart the PC |
| "The game is running. Close it", "The finished program cannot be written" | Close the game: Esc, Game, Quit Game. Then **Go on** |
| "The game was built, but the finished program is gone" | Your virus scanner has removed the game, because it does not know it: it was made a minute ago on your PC. Open the scanner, look under "quarantine" or "protection history" for `gta_sa_native.exe` and choose **Allow** or **Restore**. Then **Go on** |

### Everything else

| It says | What you do |
|---|---|
| "Building the translator failed", "Translating the game failed", "Preparing the build failed", "Compiling failed" | Press **Go on** once. The same again? Restart the PC and press **Go on**. Still the same: [ask for help](#ask-for-help) |
| "Close all programs that use files in this folder, delete it and start ...", "This folder is not complete. Delete it" | Restart the PC, delete exactly the folder that the message names, press **Go on** |
| "The installation stopped without a message" | Press **Go on**. If it stops again at the same place: [ask for help](#ask-for-help) |
| "This needs 64-bit Windows 10 or 11" | It cannot run on this Windows |
| "This window had to close" | Open it again and press **Go on** |
| "This setting could not be saved" | Close the game and the program that has the settings file open, then try again |
| "The installation is not finished. Stop it?" | **No**: it goes on. **Yes**: it stops; what is finished is kept |
| "There are no saves yet" | Save in the game first. The game makes the folder then |
| "Windows could not open this" | Windows has no program for this kind of file or address. Open what the message names yourself, or install a browser |

### When you press Play

| It says, or you see | What you do |
|---|---|
| The game starts and closes; "Windows could not open an OpenGL 3.3 window" | Install the newest driver of your graphics card (see "Before you start"), restart the PC |
| "This PC's graphics card or its driver has no OpenGL 4.5" | The same. If the newest driver does not help, the graphics card is too old: the game runs, but slowly |
| "The processor of this PC is too old" | The game cannot run on this PC (it needs a processor from about 2008 on if it is from Intel, from about 2011 on if it is from AMD) |
| "A part of Windows for C++ programs is missing" | Install [Microsoft Visual C++ Redistributable, x64](https://aka.ms/vs/17/release/vc_redist.x64.exe), then press **Play** |
| "A DLL is missing next to gta_sa_native.exe" | Only in a folder that was copied from another PC: copy the whole folder again |
| "Files of the game are missing", "Executable not found", "This file is missing" | Something was deleted from the folder of the game. Open the window and press **Go on**; the virus scanner may be the reason (see above) |
| "The game could not be started", "The game stopped because of an error", "The game stopped with an error" | Try once more. If it happens again at the same place: [ask for help](#ask-for-help) |
| The picture stands still at the first start | Wait up to two minutes |
| No sound | Plug in the headset or speakers. The game finds them within five seconds |
| The mouse does not leave the game | F2 |
| The controller does nothing, or moves the mouse of Windows | 1. Close Steam completely: right click its icon beside the clock, **Exit**. Steam can turn a controller into a mouse and keyboard. 2. Pull the cable out and put it in again. 3. Press a button |
| The controller stops for a second or two, again and again | The cable or the USB socket is loose. Take another cable or another socket. The game takes the controller back by itself |
| "The game is already running" | Go to the open game (Alt + Tab), or close it and wait ten seconds |

### No window appears

1. Wait half a minute. Look in the task bar for "GTA San Andreas".
2. Restart the PC and try again.
3. Still none: the same installation also works as text.
   - Open the folder of the game. Click on the empty part of the line at the top that shows where you are, write `cmd` and press **Enter**. A black window opens.
   - Write this, with the quotation marks, and press **Enter**: `"Play GTA San Andreas.cmd" /console`
   - It asks its questions there. Answer with **Y** for yes.

### Smart App Control

Some PCs with Windows 11 only let programs run whose company Microsoft knows. Your game was made on your own PC, so no company has signed it, and Windows may block it. The first page of the window tells you
if this protection is on. There is no exception for a single program. It can only be turned off completely: Windows Security, **App & browser control**, **Smart App Control settings**.
It protects your PC from unknown programs, so decide for yourself whether the game is worth it. On many PCs it cannot be turned on again without installing Windows anew.

### Installing the tools yourself

1. Download and open [Visual Studio 2022 Build Tools](https://aka.ms/vs/17/release/vs_BuildTools.exe).
2. Tick **Desktop development with C++**. Change nothing else. Press **Install**.
3. Download and open [Git for Windows](https://git-scm.com/download/win). Press **Next** until it is installed; all settings can stay as they are.
4. Restart the PC, open `Play GTA San Andreas.cmd`, press **Go on**.

### Ask for help

1. On the page with the message press **Copy the text**.
2. Press **Ask for help**. A page on github.com opens. Press **New issue** there. For this you need a (free) account: **Sign up** on the same page.
3. Choose **Something does not work** and answer its questions; paste the text with Ctrl + V. One problem in each report, please.
4. Press **Log files** in the window. Drag the newest file into the text on the web page. For the installation that is `builder\setup-output.txt`.
   Look into it first: the names of folders on your PC are in it, and with them often your user name.

## Known faults

You did nothing wrong when you see one of these:

- In a save made before 27 December a copy of CJ's weapons can hang in the air where you saved, and a mark of the mods can stay on the map. Load the save: both are gone, and your next save is without them.
- We have started all missions, but not played most of them to their end. If one cannot be finished, please tell us which.
- We have played with a PS4 controller, but not for hours yet. For the extras hold D-pad up or down, then press a second button ([the list](Documentation/controls-legend.md)). The mod menu, the phone and first person were opened with a real PS4 controller on Windows; the other combinations are tested with a simulated controller only.
- A house that you brought down with a rocket is gone without a ruin. Go about 500 m away and come back, and it stands again.

**What nobody has tried yet.** We have one PC (Ryzen 7 3700X, 16 GB, Radeon RX 6900 XT, Windows 11). These should work, but we do not know it:

- Windows 10, Windows in another language than English, 8 GB of memory, Intel processors, graphics cards of NVIDIA and Intel, an Xbox controller.
- The page that installs the free tools of Microsoft: our PC had them already.
- Dragging a real disc drive into the window. An `.iso` file works, a folder with the files of the disc, too.
- Restarting Windows in the middle of the installation. Ending the installer by force and going on works.
- The questions Windows asks about a downloaded file may use other words than step 3.

Something else? It may be new to us: [ask for help](#ask-for-help) and describe it.

## How you can help

We test on one PC. You do not have to be a programmer, and each of these helps:

- Tell us how it runs on your PC: press **F5** in the game, then write down the number in the city, on the Strip at night and in CJ's house. Wanted most: Intel, NVIDIA, laptops, PCs with 8 GB of memory.
- Play missions to their end and tell us the ones that do not work.
- Play for a long time with a PS4, PS5 or Xbox controller.
- You still have a PS2? Compare colours, sounds and the speed of cars and people.
- Install it on Windows 10, on a PC with 8 GB or from a real disc in a drive, and tell us how long it took and whether it stopped somewhere.
- Tell us which sentence of this guide was not clear.
- Translate this guide, Spanish first.

How: like [Ask for help](#ask-for-help), with your processor, graphics card and memory (Settings, System, About). For people who write code: [the README](README.md#how-you-can-help).
**Please never send** files of the game, an `.iso` or a finished `.exe`.

## Good to know

- **Where are my saves?** In `Documents\GTA San Andreas User Files\PS2`; **My saves** in the window goes there. They are not in the folder of the game: copy this folder from time to time as a backup.
- **How much space does it take when it is finished?** About 7 GB. Do not delete anything inside the folder of the game: the next update needs it.
- **May I delete the `.iso` afterwards?** The game does not need it any more. Keep it anyway, or keep the disc: you need it if you install again.
- **May I move the folder?** Yes, while the game and the window are closed. The game then still starts. The next update builds everything again from the start.
- **A new version is out.** Download the new ZIP, right-click, **Extract All...**, write the same place as the first time (`C:\Games`), and choose **Replace the files**.
  Then open `Play GTA San Andreas.cmd` and press **Update the game**. Saves and settings stay.
  Has your version no such window yet? Then everything is built again this one time, and it takes nearly as long as a new installation.
- **A second PC.** Do the same there with your disc. The [README](README.md) also shows how to make a folder for another PC of yours that needs no building there; nobody has tried it on a second PC yet. Do not give the finished game to other people: it contains the game itself.
- **Remove it.** Delete the folder of the game. If you do not want your saves any more, delete `Documents\GTA San Andreas User Files`. The tools: Settings, Apps, "Visual Studio Build Tools 2022" and "Git".
  Is there a folder `C:\ProgramData\GtaSaPort`? Delete it as the last one. It is only there when the path of your folder is long or has accents, and takes no space.
