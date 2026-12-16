# Tracker check, 2026-12-16

Every open row of OPEN-ISSUES_2026-11-29.md and AUDIT_2026-12-12.md was checked against the current code (both
repos, git log) and all six 12-16 runs. This file supersedes the status columns of those two tables.

## Fixed (12)

OI-01 (main loop stall: guest_vps 57-58 now), OI-02 (missing targets: 0), OI-03 (fread: 0), OI-04 (double math
returns in $v0), OI-05 (sceGsSyncPath: no spin), OI-09 (IOP timing 1.0000), OI-11 (CD path), OI-12 (throwing stubs),
OI-16 (strcasecmp: in place), OI-20 (SPU2 reverb/noise/PMON on by default), OI-22 (boot movies play),
OI-23 (keys no longer double as the D-pad), A5 (PC prompts), A6 (widescreen HUD, uncommitted), B1 (bring your own ISO),
B2 (no hard-coded paths). OI-07 needs no change (the VU0 budget message never fires).

## Fixed today after the check

- OI-06: the test wrote D_STADR at 0x1000E020 (that is D_PCR); now 0x1000E060 like the runtime (ps2_memory_tests.cpp).
- OI-14: empty code regions (start == end) are skipped silently; only reversed ones are logged (ps2_memory.cpp).
- B4: the clean-folder build from the ISO finished all 12 steps; test run follows.

## Still open

| ID | State | Next step |
|---|---|---|
| OI-08 | runtime time-slices equal-priority threads; the EE kernel does not | **closed 12-16**: A/B with `PS2X_EE_NO_TIMESLICE=1` gave 23.1 fps vs 24.5, no gain; keep the default |
| OI-10 / A2 | audio dips were all in the GPU-bound cutscene window at vsync ~9100 | **12-16**: GPU fixes cut them 10 -> 1 per 4 min; the rest needs the feedback render-target path |
| OI-13 | IOPAudio "slot is being played back", 2 per run (game's own module) | PCSX2 IOP-console comparison |
| OI-15 | `_sceSifLoadModule` ignores the modres pointer (a3); all 8 modules load | write the module result to *a3 when not null (low priority) |
| OI-17 | chunk aliasing lives in the glue, not the recompiler | low priority |
| OI-18 | VIF0 MSCAL not executed | not used by SA; leave |
| OI-19 | GPU renderer: no AA1 anti-aliasing | low priority |
| OI-21 | heap: only 59 KB short of the request (log `0x1754b80 -> 0x1746000`), not 1.4 MB | the 60-minute soak |
| OI-24 / A3 | saves never exercised (`[MC] Chdir result=-4` = no GTA folder yet) | the user saves and loads once |
| OI-30 / B3 | no in-game options menu, no mods, resolution scaling reverted | optional |
| A1 | game_fps 18-23 vs target 30 | speed plan (profile queued) |
| A4 | tap latch on, but a real keyboard tap during a cutscene was never tried (pad scripts inject at pad level) | one Space tap while ms_running=1 |
| A7 | mipmaps on; wires never compared at one fixed spot | hand-placed comparison |

## New log notes (no tracker row)

1. `[EeScheduler] thread 5/7 reached pc=0 ... treating as thread exit`, 2 per run: a thread returning from its entry
   with ra=0; the runtime ends it, which is what the kernel's thread-exit return does. Probably harmless, unconfirmed.
2. black_frames 58-119 around vsync 9470-9600, when ms_running toggles: a cutscene fade, unconfirmed.
3. Cosmetic: some stdout lines lack newlines (`[MC]`, `[game_overrides]`, `ELF file loaded` run together).
