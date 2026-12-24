GTA SAN ANDREAS - PC PORT OF THE PS2 VERSION
============================================

For personal use only. The program contains code translated from the game, and the "game" folder holds the game itself:
do not pass this folder on, and do not put it on the internet. Everyone who plays needs their own disc.


START
-----
1. Copy this whole folder to the PC, for example to C:\Games. Nothing has to be installed.
2. Fill the "game" folder, if it is still empty: see GAME FILES.
3. Double-click "Play GTA San Andreas.cmd". A text window opens first; leave it open while you play.

The first start on a PC can take a little longer, because the graphics driver prepares itself: usually a second or two, on
some graphics cards up to a minute, and the window may say "Not responding". Wait and do not close it, or it starts over.

If Windows warns about an unknown program (it does for files that came from the internet or by mail) and you made this
folder yourself: "More info", then "Run anyway".


WHAT THE PC NEEDS
-----------------
- Windows 10 (version 1903 or newer) or Windows 11, 64-bit.
- A graphics card with OpenGL 4.5 and the newest driver from its maker. Intel: HD Graphics 520/530 or newer.
  Without it the processor draws the picture, which is much slower; a window tells you so.
- A processor with SSE4.1 (nearly every one since 2011). The speed of a single core counts most: on the PC the port was
  made on, a Ryzen 7 3700X, it runs at 30 fps almost everywhere and at 27 in the busiest places.
- About 5 GB of disk space.


GAME FILES
----------
They come from your own PS2 disc: Grand Theft Auto: San Andreas, USA, version 3.00 ("Greatest Hits"), SLUS-20946. Other
versions do not work; the port checks it.

- With the disc: put it in the PC's DVD drive, open the drive in Explorer, select everything and copy it into "game".
- With an image (.iso) of your disc: double-click it, Windows shows it as a drive. Then the same.

Afterwards SLUS_209.46 and the folders ANIM, AUDIO, DATA, MODELS, MOVIES, SYSTEM and TEXT are directly in "game". If
something is missing, the port says what.


KEYS
----
As in the 2005 PC version, with jump and sprint swapped.

On foot   W A S D move            Mouse look              Left mouse fire       Right mouse aim
          Space jump              Left Shift sprint       C crouch              Left Alt walk
          F or Enter get in       E / Q or wheel weapon   Tab action            Y / N yes / no
          G / H gang: join / go   V camera                Middle mouse look behind
In a car  W / S gas, brake        A / D steer             Space handbrake       Left mouse fire
          Q / E look left, right  H horn                  R / 4 radio           2 side mission
          F or Enter get out      V camera                Up / Down lean (bikes)
Menus     Arrow keys              Enter select            Backspace back        Esc pause, go on
Port      F11 full screen         F2 let go of the mouse (click to catch it again)
          F3 turn mouse up/down around
          F4 two players on / off (see CONTROLLER)

F3 and F11 are remembered.


CONTROLLER
----------
Xbox and PlayStation 4 controllers work, also together with the keyboard. The buttons are the ones of the PS2 version.
PS4: Share is Select, Options is Start. There is no vibration on a PS4 controller.

Two players (new, not played yet): F4 switches it on and off. With one controller, that is player 2, and keyboard and mouse
stay player 1. With two controllers, each player has one.

The hints on the screen name PS2 buttons. They name PC keys if the 2005 PC version is installed in its usual folder.


SETTINGS AND SAVED GAMES
------------------------
- settings.ini appears next to this file at the first start: mouse speed, 60 fps, widescreen, full screen, colours.
  Open it with Notepad; it explains itself.
- Saved games: Documents\GTA San Andreas User Files\PS2. To take them to another PC, copy that folder.


IF SOMETHING GOES WRONG
-----------------------
- The port tells you in a window what it needs. The "Logs" folder holds a report of every start.
- Laptop with two graphics chips and the game is slow: Windows Settings > System > Display > Graphics, add
  port\gta_sa_native.exe and choose "High performance".
