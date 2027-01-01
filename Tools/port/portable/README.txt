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
some graphics cards up to two minutes, and the window may say "Not responding". Wait and do not close it, or it starts
over.

If Windows warns about an unknown program (it does for files that came from the internet or by mail) and you made this
folder yourself: "More info", then "Run anyway".


WHAT THE PC NEEDS
-----------------
- Windows 10 (version 1903 or newer) or Windows 11, 64-bit.
- A graphics card with OpenGL 4.5 and the newest driver from its maker. Intel: HD Graphics 520/530 or newer.
  Without it the processor draws the picture, which is much slower; a window tells you so.
- A processor with SSE4.1 (nearly every one since 2011). The speed of a single core counts most: the PC the port was
  made on, a Ryzen 7 3700X, holds 60 fps in most of the places we measured, and 30 in all of them.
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
          F3 turn mouse up/down around                    F5 show the frame rate
          F4 two players on / off (see CONTROLLER)
Mods      F6, F7, F8, F9, F10, Insert: see MODS

F3 and F11 are remembered.


30 OR 60 FPS
------------
The game starts with 30 fps, as on the PS2. For 60 fps or more: Esc, Display, Advanced, Frame Rate. It is remembered.
Too slow? In the same place: Anti Aliasing to FXAA or off, a lower resolution with Upscaling on, then a lower Frame Rate.


MODS
----
They are on from the start and wait for their key. The colours stay those of the original game until you press F8.

F6        On foot: sleep for eight hours, then save
F7        On foot: buy a vehicle. In a vehicle: colour, wheels, nitro, repair, fuel can, park it for good
F9        On foot: phone (meals, drinks, body armour, mechanic, taxi, pizza job, bets)
F10       First person on / off
F8        Fresher look, then with snow, then off
, . B     In a vehicle: turn signals, high beams
Insert    On foot: the mod menu. Up and Down choose a mod, Enter switches it on or off, Insert closes the menu.
          The first row, ALL MODS, switches everything off at once. Your choice is remembered.

By themselves: fuel and gas stations, a helmet on motorcycles, weapons on CJ's body, a cell after an arrest, livelier
streets, and rockets that bring down houses. During a mission most mods wait until it is over.

No mods at all, and no mod menu: write "Mods = 0" into settings.ini (see SETTINGS AND SAVED GAMES).
All of them, one by one: MODS.md, next to this file (open it with Notepad). It speaks of a window with "Settings" and a
"Play" button. This folder has no such window: settings.ini is in its place, and the game starts at once.


CONTROLLER
----------
A PlayStation 4 controller works, also together with the keyboard. An Xbox controller should work the same way; nobody has
tried one. The buttons are the ones of the PS2 version. PS4: Share is Select, Options is Start. There is no vibration on a
PS4 controller.

Mods with any controller (mod menu, phone and first person tried with a real PS4 controller, the rest with a simulated one): hold D-pad up or down, then press a second button.
A short tap on the D-pad stays the game's.
  D-pad up   + Cross (A)      mod menu, on foot
  D-pad up   + Triangle (Y)   phone, on foot
  D-pad up   + L1 (LB)        buy a vehicle, or work on the one you sit in
  D-pad up   + Circle (B)     first person
  D-pad down + Square (X)     sleep and save, on foot
  D-pad down + Triangle (Y)   fresher look, snow, off, on foot
  D-pad down + Circle (B)     high beams
  D-pad down + L1, R1         turn signals
PS4 controller, another way: hold the PS button and press D-pad up for the phone, right for vehicles, down for sleeping,
left for first person, Triangle for the look, Cross for the mod menu, L1 / R1 for the turn signals, Square for the high beams.

Two players (new, not played yet): F4 switches it on and off. With one controller, that is player 2, and keyboard and mouse
stay player 1. With two controllers, each player has one.

The hints on the screen name PS2 buttons. They name PC keys if the 2005 PC version is installed in its usual folder.


SETTINGS AND SAVED GAMES
------------------------
- settings.ini appears next to this file at the first start: mouse speed, 60 fps, widescreen, full screen, mods, colours.
  Open it with Notepad; it explains itself. A line counts when the # in front of it is gone.
- Saved games: Documents\GTA San Andreas User Files\PS2. To take them to another PC, copy that folder.


IF SOMETHING GOES WRONG
-----------------------
- The port tells you in a window what it needs. The "Logs" folder holds a report of every start.
- Laptop with two graphics chips and the game is slow: Windows Settings > System > Display > Graphics, add
  port\gta_sa_native.exe and choose "High performance".
