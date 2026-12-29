# Mods and extras in this port

All of them are written for this port. They were inspired by PC mods shown in videos, but no file and no code of any PC mod is in here: those change the PC program
and cannot run in this version. Every mod has a key and a button on a PS4 controller (hold the **PS button** and press the button in the table).
The keys are tested; nobody has tried the controller buttons yet.

State: 29 December 2026.

## In this version

### New

| Mod | What it does | Keyboard | Controller |
|---|---|---|---|
| **Rockets bring down houses** | A rocket or a tank shell makes the house it hits disappear, in fire and with a strong shake when "Stronger explosions" is on. [How it works](#rockets-and-houses) | by itself | by itself |
| **First person in more places** | New: while swimming and diving, in free fall, under the parachute and in planes; also in helicopters and boats | F10 | PS + D-pad left |
| Weapons on the body | They are hidden in cutscenes now | by itself | by itself |
| Gas stations | The places are taken from the map of the game now: you fill up beside the pumps. 17 stations; we have filled up at 7 of them | by itself | by itself |

### Everything else

| Mod | What it does | Keyboard | Controller |
|---|---|---|---|
| **Mod menu** | Switches every mod on or off while you play, or all of them at once for the game as it was | Insert, on foot | PS + Cross |
| Sleep and save | Eight hours pass, CJ is healthy again, then the save page opens | F6 | PS + D-pad down |
| Buy vehicles | 14 vehicles, with top speed, acceleration and seats in the list; they appear at a free place near CJ | F7 on foot | PS + D-pad right |
| Your own number plate | Type up to 8 letters, last row of that list. The vehicles you buy carry it | F7 on foot | type on the keyboard |
| Work on vehicles | Colour, wheels, nitro, hydraulics, repair | F7 in a vehicle | PS + D-pad right |
| Park for good | A vehicle stays where you leave it, also after loading. If it burns out, a new one stands there again later | F7 in a vehicle | PS + D-pad right |
| GTA 4 style handling | Softer springs, more roll, longer braking; off at the start | F7 in the vehicle | PS + D-pad right |
| Fuel | Every car and motorcycle has a tank and a gauge beside the radar. Empty means the engine stops. Stand still at a gas station to fill up | by itself | by itself |
| Fuel can | Fills a third of the tank, $60 | F7 in the vehicle, or F9 | PS + D-pad right / up |
| Turn signals | Left, right, both together are the hazard lights | `,` and `.` | PS + L1 / R1 |
| High beams | Stronger headlights | B | PS + Square |
| Helmet | CJ puts on a helmet on a motorcycle and has his own hat back afterwards | by itself | by itself |
| First person | On foot, at the wheel and on a motorcycle; new places above | F10 | PS + D-pad left |
| Phone | Meals, body armour, mechanic, taxi home | F9 | PS + D-pad up |
| Drinks | Next to the meals in your pockets. What you carry of meals and drinks is not saved. | F9 | PS + D-pad up |
| Pizza job | Five deliveries against the clock | F9 | PS + D-pad up |
| Bets on street fights | Two people nearby fight; the right bet pays double | F9 | PS + D-pad up |
| Houses in Grove Street | Go into four houses and out again | Enter at the door | Triangle at the door |
| Stronger explosions | The camera shakes, the fire burns higher | by itself | by itself |
| Arrest and jail | A cell with a countdown after an arrest; at the end an officer opens it | by itself | by itself |
| Livelier streets | People talk, call and fight; stop a robbery for a reward | by itself | by itself |
| Low health | CJ rests his hands on his hips when he is badly hurt | by itself | by itself |
| Clouds | In the sky and low over the horizon in every sunny weather, by day and at dusk, in the cities too; the PS2 game shows them in open country only | by itself | by itself |
| Fresher look and snow | **Off at the start: the game keeps its original colours.** One press: look, second: with snow, third: off | F8 | PS + Triangle |
| Two players | A second player on a controller | F4 | - |
| FPS counter | The frame rate in the top left corner | F5, or the mod menu | the mod menu |

An Xbox controller has no button for the mods, because Windows keeps its guide button for itself. Use the keys.

### Rockets and houses

- It works with rockets and with the gun of a tank, up to about 110 m from CJ. Grenades and exploding cars bring down nothing.
- The house is gone completely: no ruin stays, and you can walk over the place. Ground, streets, low walls and very wide buildings stay, and so does the building CJ stands in or on.
- The fire and the shake belong to the mod "Stronger explosions". Without it the house just disappears.
- **Never during a mission**: there a rocket is an ordinary rocket.
- Everything stands again when CJ is about 500 m away, when he dies, and when you load a game.
- It also stands again when CJ is arrested and when you switch the mod off.
- To switch it off: Insert, row **Rockets bring down houses**.

### During a mission

The mods keep out of its way:

- The mod menu (Insert), sleeping and saving (F6), and buying and working on vehicles (F7) say "Not during a mission".
- The phone (F9) sells meals, drinks and body armour only.
- An empty tank does not stop the engine. The houses in Grove Street are closed. CJ rides without the helmet. The GTA 4 style handling pauses.
- A running pizza job ends, a robbery is over, and an open bet is paid back.
- First person, turn signals and the weapons on the body go on.

### Repaired

- **27 December:** the weapons on CJ's body and the marks of the mods on the map were written into the saves. Now they stay out. Copies and marks in an older save go away when you load it, and the next save is without them.

## Waiting

| Mod | State |
|---|---|
| Water with more glitter | Tried and taken out again: by its colour alone water cannot be told from sand and grass; it needs the depth picture of the game |
| Help bot | Planned: answers questions about installing and playing |
| Online play through a server | Planned as a project of its own, so that the two players on one PC stay as they are |

Built, but not confirmed in play yet:

- the controller buttons of the mods
- houses standing again after an arrest and after switching the mod off
- every rule for missions in the list above
- 10 of the 17 gas stations

## Not possible

| Idea | Why |
|---|---|
| Real car models, GTA V textures and trees, new car sounds | Files of other people in the PC's formats; they may not be passed on |
| Falls and deforming cars of GTA 4 | They need another physics engine |

## Switch mods off

**In the game:** press **Insert** (controller: PS + Cross) while CJ stands on foot. Up and down choose a row, Enter (Cross) switches it, Insert closes the list.
The first row, **ALL MODS**, switches everything off at once: then the game plays like the PS2 original. The menu itself stays, so you can switch them on again.
The choice is kept for the next start, in `gta_sa_mods.txt` beside your saves. The menu does not open in a vehicle, during a mission, in a house of somebody else, during a robbery or during the pizza job.

**All of them, with the menu:** open `Play GTA San Andreas.cmd`, press **Settings** and take the tick at **Extras on** away. It counts from the next start.

**For one start only:** open PowerShell in the game's folder, set the switch, start the game from the same window and press **Play**, for example:

```powershell
$env:PS2X_GTA_MODS_FUEL = '0'
& '.\Play GTA San Andreas.cmd'
```

| Switch | Turns off |
|---|---|
| `PS2X_GTA_MODS=0` | everything on this page and the mod menu, except two players and the FPS counter |
| `PS2X_GTA_MODS_DESTROY`, `_FUEL`, `_SIGNALS`, `_HELMET`, `_BOOM`, `_BETS`, `_HOUSES`, `_HANDLING` `=0` | the mod of that name (`_DESTROY`: rockets and houses, `_BOOM`: stronger explosions) |
| `PS2X_GTA_CLOUDS=0` | only the clouds in the cities |
| `PS2X_GTA_MODS_WEAPONS`, `_PEOPLE`, `_EVENTS`, `_JAIL`, `_SAVE` `=0` | weapons on the body, talks and fights, robberies, the cell, the save page after sleeping |
