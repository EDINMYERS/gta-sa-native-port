# PCSX2 vs native port: side-by-side comparison (2026-12-12)

**Setup.**
- **PCSX2** v2.8.2 runs the user's ISO (SLUS-20946 v3.00). The user played it.
- **The port** is a native build as of 12-12 (`PS2X_VSYNC_CATCHUP=1`, movies on, no pad script, new game).
- **Method.** Screenshots of both windows every 10–15 s, from the Rockstar logo to the first gameplay (the BMX in the alley).
- **Load.** PCSX2 was running at the same time, so the port's timings are a little pessimistic.

## Same as the original (OK)

| Part | Result |
|---|---|
| Intro movies (Rockstar, Rockstar North, GTA logo, the "comic panels" sequence, copyright) | Same sequence and colours |
| Loading screen (artwork + bar) | Correct art |
| Airport cutscene | **Grey ceiling, correct.** The old "purple airport" bug is gone. |
| "In the Beginning" cutscene: police car, taxi from above, the cops, Tenpenny/Pulaski, train, alley | Same shots, same orange colour filter, letterbox bars, lighting and shadows |
| First gameplay | HUD (fist, clock, health, money), radar, area name ("Jefferson"), PC prompt "Use W, S, A and D to move Carl" |

## Differences (what is left for 100%)

| # | Difference | PCSX2 | Port | Priority |
|---|---|---|---|---|
| 1 | **Speed: opening cutscene** (airport → BMX) | ~3:00 | ~3:50 (about 78%) | high |
| 2 | **Speed: gameplay** (game time, `audio_rate`; 48k = 100%) | 100% | 55% without catch-up; **80% with catch-up** | high |
| 3 | **Loading screen** (new game) | ~15 s | ~36 s (shows 3 artworks) | medium |
| 4 | **Intro movies** (GTA logo → copyright) | ~60 s | ~80 s | medium |
| 5 | **Power lines** | Continuous lines | Dotted / checkered lines (sky, every shot with wires) | medium (visible) |
| 6 | Glare in the BMX-in-the-alley shot | Moderate | Brighter, hazier (needs an exact-frame check) | low, to confirm |
| 7 | Cutscene skip | — | Not tested (pending A4) | medium |
| 8 | **Audio** (voices, lip sync, music) | — | **Cannot be compared from screenshots.** The user must listen to the opening cutscene in the port. | high |

## Harness lesson

During cutscenes the pad script sees CJ "on foot" (the player ped exists). It starts its clock and **skips the cutscene** with its first button. Any test that compares cutscenes must run without a pad script, or the context must include `CCutsceneMgr::ms_running`. That flag needs care: it caused the 12-10 bug where the context stayed on "menu".

## Next steps (in order)

1. Catch-up on by default in gameplay. It has 0 errors and gives +45% game time. First check the audio by ear (#8).
2. Loading: profile the new-game load (CD reads vs CPU).
3. Power lines (A7): a GS dump of a sky frame, replayed against PCSX2.
4. Keep reducing the EE runtime cost (getenv done; `advanceGuestCycles`/`checkpointDue` next) and the VU1 sync.

## Round 2: PCSX2 played from scratch by Claude (keyboard)

**Corrections to round 1:**
- The new-game load in PCSX2 also takes ~35 s and shows several artworks. Difference #3 (loading) is withdrawn.
- Airport → CJ in the alley in PCSX2: ~3:15. The port: ~3:50 while PCSX2 was running at the same time, so the real gap is ~10-15%.

**Speed meter.** At real speed the HUD clock moves 1 game minute per real second. PCSX2: 10:26 → 10:31 in ~6 s.

**The user's PCSX2 setup ("run like that"):**

| Setting | PCSX2 (user) | Port | Work needed |
|---|---|---|---|
| Renderer | Vulkan, hardware | OpenGL, hardware | — |
| Internal resolution | **2x (1280x896)**, bilinear, mipmaps on | 1x (no upscaling) | New feature: render targets at N x in gs_gpu_backend (agent task) |
| Aspect | 4:3 (widescreen patch off) | 4:3 / follows the game's Widescreen option | — |
| Patch "60 FPS" | ON: `D066804C 00000002` → `0066804C 10000001` (byte 2→1 every frame) | off | Data patch, trivial in glue. Useful only once the port reaches ~2x its current speed; cutscenes stay at 30 |
| Patch "SilentPatch Lite Fixes" | ON: plate filtering, melee ammo, cargen counter, Pay'n'Spray, last-bullet muzzle flash, help boxes, weapon icon | off | Code patches (MIPS instructions). Need function overrides in the glue, or ELF patching before recompile |

The full pnach is saved in `Analysis\pcsx2_SLUS-20946_2C6BE434.pnach.txt`. Our PC controls and mods (PC keys, PC prompts, frontend changes) stay; the PCSX2 parity items are added on top.
