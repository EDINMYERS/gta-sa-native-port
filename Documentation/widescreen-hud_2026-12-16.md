# Widescreen HUD: applied and tested, 2026-12-16

Applied the two patches from `widescreen-hud_2026-12-15.md`, appended the 60 conditional entries to the main TOML
(live + `Builds/config/main.toml.in`), rebuilt ps2_recomp, regenerated: exactly 60 files changed (one per entry),
all 60 accepted, none skipped. Incremental game build 4.8 min.

Bug found by the first widescreen-on run: the runtime still cropped 44 rows top and bottom (the stock option's
letterbox bars), but the patched game draws a full-height anamorphic frame, so the clock/weapon icon and the radar
bottom were cut off. Fix: glue reports 0 bar rows while the HUD patch is on, and the runtime shows a no-bars
widescreen frame whole at 16:9 (`ps2_runtime.cpp`, display code).

| Run | errors | pink | fps | audio underruns |
|---|---|---|---|---|
| ws0 (`Widescreen=0`, mipmaps now on by default) | 0 | 0 | 24.7 | 8 |
| ws1b (`Widescreen=1`, after the fix) | 0 | 0 | 20.2 | 2 |

Sheets: `Logs\compare_ws0_vs_ws1b_*.png`. Right column: 16:9 with a wider view, round radar, whole HUD at PC
proportions. Not yet checked by hand: switching the option live in the Display menu, and menus/map screen in 16:9.
The generator no longer writes the game's original words into the TOML comments (public repo).
