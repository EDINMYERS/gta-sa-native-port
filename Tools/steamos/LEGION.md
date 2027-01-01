# The game on your own Legion Go (SteamOS)

This brings the game that your PC has finished to your Legion Go, over your Wi-Fi at home. It should be the same for a Steam Deck and other devices with SteamOS.

> **Nobody has played this port on SteamOS yet.** The way described here is written and tried in parts on a PC, but not on a real device. Tell us what happens: [open an issue](https://github.com/EDINMYERS/gta-sa-native-port/issues), without game files.

> **Only for your own devices.** The folder holds your copy of the game. Do not pass it on, and do not put it on GitHub, into a cloud or on any other place in the internet, not even a private one.

**You need**

- the finished game on your PC: you have pressed **Play** there and it runs
- 5.5 GB of free space on the PC and 5 GB on the Legion
- both in the same home network; the PC may be on the cable. A guest Wi-Fi does not work, and a VPN has to be off

Would your Legion be good enough at all? The [device check](../../README.md#8-play-on-another-pc-of-yours) says it before you copy anything.

## 1. On the PC

1. Open the folder of the game, then `Tools`, then `steamos`. Double-click **`Send to my Legion.cmd`**.
2. The first time it asks whether it may make the folder `C:\GTASA-Legion`, a copy for the Legion. Write **Y**, press Enter and wait a few minutes.
3. It asks "Is it your own network at home?" only if Windows calls your network public, as it often does. At home: **Y**. In a hotel or a cafe: **N**.
4. The firewall of Windows lets no other device in. The window shows one blue line that allows it for this one port, this one program and devices of your own network.
   Right-click the **Start** button, choose **Terminal (Admin)**, answer **Yes**, copy the blue line into it, press Enter. Then go back to the first window and press Enter there.
5. Now the window shows two **green lines** and a **yellow row** of 16 letters and numbers. The first green line looks like `curl -sS 192.168.1.20:8765/k7mp2xqd >gta.sh; sha256sum gta.sh`, the second one is `bash gta.sh`. Yours has other numbers and letters, and new ones at every start. Leave the window open and do not click into it.

## 2. On the Legion

1. Steam button, **Power**, **Switch to Desktop**. On the Legion Go S it is beside the left stick. On the first Legion Go it may be called differently: try the left button with the Legion sign.
2. Open **Konsole**: start menu at the bottom left, **System**, **Konsole**. The keyboard on the screen comes with Steam button + X; a USB keyboard is easier.
3. Write the first green line exactly as the PC shows it, all in small letters, and press Enter. It fetches a small script and does not start it yet.
4. The answer is a long row of letters and numbers. **Its first 16 must be the yellow ones on the PC.** This is how you know that the script comes from your PC and that nobody changed it on the way.
5. The same? Write the second green line, `bash gta.sh`, and press Enter. **Not the same? Do not write it.** Close the window on the PC and start again with part 1.
6. Wait. 4.3 GB take about 5 to 20 minutes, depending on your Wi-Fi. Then every file is checked.

It ends with "All ... files are here and the same as on your PC", and the PC says "Finished". Did it stop before that? Write `bash gta.sh` again: it goes on where it was. If the window on the PC is closed, start it again and write its new lines; what is there already is not fetched twice.

## 3. Add it to Steam, once

Still in desktop mode. Nobody here has these menus in front of them: the names come from public guides. Where a guide could not confirm one, it says "may be called differently".

1. Open Steam. Menu **Games** at the top, **Add a Non-Steam Game to My Library**. (The same is behind **Add a Game** at the bottom left of the library.) Then **Browse**. Go to your home folder (`deck`), `GTASA`, `port`, and choose `gta_sa_native.exe`. You do not see it? Choose "All Files" as the file type. Then **Add Selected Programs**.
2. In your library: right-click `gta_sa_native.exe`, **Properties**. On the page **Shortcut** (may be called differently) you can give it a better name. The field **Launch options** is there, too (it may be on another page of the same window). Write into it, with the quotation marks:

   ```
   "/home/deck/GTASA/play.sh" %command%
   ```

   The same line, right for your device, is in the file `steam-launch-options.txt` in the folder `GTASA`: open it and copy it.
3. In the same window under **Compatibility** tick **Force the use of a specific Steam Play compatibility tool** and choose the newest Proton.
4. Go back to gaming mode: double-click **Return to Gaming Mode** on the desktop. The game is in the library under **Non-Steam**. Press **Play**. The first start takes longer: Proton makes its own folder, and the graphics driver prepares itself.

The game begins with a start screen in the look of San Andreas: **Play, Settings, Controls, Quit**. D-pad or left stick moves, A chooses, B goes back. Its pictures and letters come from your own disc. (It was tried on a PC with a keyboard, not yet on a handheld.) To begin without it, write `PS2X_GTA_START=0` and a space in front of the launch options.

## 4. Buttons

SteamOS shows its buttons to the game as an Xbox controller, so the game itself needs no setup: A is cross, B is circle, X is square, Y is triangle.

**Mods: hold the D-pad up or down, then press a button.**

| Hold | Press | What it does |
|---|---|---|
| D-pad up | A | Mod menu (on foot) |
| D-pad up | Y | Phone (on foot) |
| D-pad up | LB | Buy a vehicle, or work on the one you sit in |
| D-pad up | B | First person |
| D-pad down | X | Sleep and save (on foot) |
| D-pad down | Y | Fresher look, snow, off (on foot) |
| D-pad down | B | High beams |
| D-pad down | LB, RB | Turn signals |

Tested on a PC with a simulated controller only, not on a handheld yet.

If you like single buttons better: Steam can put keys on the buttons at the back (on the Legion Go S: Y1 and Y2). Start the game, then: Steam button, **Controller settings**, **Edit layout**.
Choose a back button in the list, then the key from the picture of a keyboard (these two may be called differently). At the end save the layout with the cog.

| Key | What it does |
|---|---|
| F6 | Sleep and save |
| F7 | Buy a vehicle, or work on the one you sit in |
| F9 | Phone |
| F10 | First person |
| F8 | Fresher look, snow, off |
| B | High beams |
| Comma, period | Turn signals left, right |
| Insert | Mod menu |

In the lists of the mods: D-pad up and down, A chooses, B closes.

## 5. Too slow, or too small?

In the game: the Menu button (three lines) or Esc, **Display**, **Advanced**. Begin with 1280 x 720 and Anti Aliasing off. Then try more. Frame Rate: 30, 60, or more (up to 144; the busy streets of the game need a fast PC for that).

## 6. Tidy up on the PC

1. Take the permission back. In **Terminal (Admin)**: `Remove-NetFirewallRule -DisplayName 'GTA SA to my Legion'`
2. Does the game run on the Legion? Then you can delete `C:\GTASA-Legion`. The game on the PC is in another folder and stays.

## Good to know

- **Saves** are on the Legion in the folder `GTASA`, `saves`, `PS2`. They are not shared with the PC.
- **Take the saves of the PC along:** first let step 1.2 make the folder `C:\GTASA-Legion`, then close the window. Make the folder `saves` in it and in that one the folder `PS2`, and copy into `PS2` what is in `Documents\GTA San Andreas User Files\PS2`. Then start `Send to my Legion.cmd` again. Saves that are on the Legion already are never replaced.
- **A new version of the game:** update it on the PC, then do parts 1 and 2 again. Only what changed is fetched. Steam needs nothing new.
- **Remove it:** delete the folder `GTASA` on the Legion, and in Steam right-click, **Manage**, **Remove non-Steam game from your library**.
- **Is this safe?** The PC answers only on your home network, only to somebody who knows the eight letters, and after that only to this one device. It ends by itself. The 16 yellow letters and numbers make sure that nobody puts another script or another file in, but only if you compare them.
  The way through the network is not encrypted: somebody who is in your Wi-Fi and listens could read the files of the game along. So use it at home only.

## When something does not work

| What you see | What to do |
|---|---|
| `curl: (28)` or `curl: (7)`, or nothing happens | The PC is not reached. Is its window still open? Did you do step 1.4? Are both in the same network, not one of them in the guest Wi-Fi? Another firewall or virus scanner on the PC can block it, too |
| The long row begins with `e3b0c442` | Nothing arrived. The eight letters are not right, or they are from an older start. Look at the first green line again |
| "Port 8765 is in use" on the PC | Is the window open twice? Close the other one. If not, restart the PC |
| "Another device was refused" on the PC | The first device that asked is the only one that gets anything. Was it another one, or did your Legion get a new address? Close the window on the PC, start it again and write its new lines |
| "... did not arrive" | Write `bash gta.sh` again. Does it not help? Close the window on the PC, start it again and write its new lines |
| "Not enough free space" | Make room on the Legion |
| Steam shows Play again after a few seconds | Look at **Launch options** (with the quotation marks, `%command%` at the end) and **Compatibility**. The reason is in the file `GTASA/Logs/game.log` |
| Something else | [Open an issue](https://github.com/EDINMYERS/gta-sa-native-port/issues) with the text you see and `GTASA/Logs/game.log`. No game files |
