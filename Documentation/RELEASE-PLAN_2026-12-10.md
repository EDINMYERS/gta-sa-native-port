# GTA SA native port: release plan (draft 2026-12-10, finalised after the VU1 agent reports)

## Where we are (measured 12-10)
- Boots, intro movies, menus, gameplay, vehicles, PC keys with context, mouse camera, PS4 pad: working.
- GPU GS renderer default; 16 min with flat memory (450-495 MB).
- Speed: gameplay 21-25 guest vsync/s (real time = 60; streets, CPU not shared). Audio time-stretch hides it.
  **Speed is the main gap to "playable".** Bottleneck: VU1 (worker ~94% busy).
- Correctness: ~5 VU1 programs/s cut off at the 65536-cycle budget (lost geometry). Repro offline in vu1cap_gameplay.

## Release definition (v1.0 "playable")
1. Gameplay at >= 50 vsync/s in the streets (cutscenes 30 fps locked as on PS2), no audio stretch needed.
2. 0 VU1 budget cut-offs in a 10-min session; no pink/black frames.
3. Save + load at a safehouse round-trips.
4. 30-min session without crash or memory growth.
5. PC keybinds + PC 2005 button prompts; settings (resolution, fps cap, mouse sens/invert).
6. Packaging: the user supplies their own disc image; a build/install script produces the exe locally.
   No game data or recompiled game code is distributed.

## Order of work (each step ends with a movies-on, scripted play test: PS2X_PAD_SCRIPT + screenshots)
| # | Step | Owner | Est. |
|---|------|-------|------|
| 1 | VU1: fix budget cut-offs (emulation bug or resumable programs) | VU1 agent (running) | 0.5-1 day |
| 2 | VU1: native RenderWare pipelines (HLE) for the hot programs + AOT coverage from gameplay captures | VU1 agent | 2-3 days |
| 3 | Speed re-measure with the CPU free; profile EE vs VU1 vs GS; next bottleneck | lead | 0.5 day |
| 4 | Saves test (OI-24) at a safehouse; fix card/dir issues | lead + user test | 0.5 day |
| 5 | 30-min soak with scripted driving route; fix leaks/crashes | lead | 0.5 day |
| 6 | GPU phase 2: present from GPU, resolution x2/x3, texture cache | next agent | 2-3 days |
| 7 | 60 fps gameplay option (cutscenes 30) | lead | 1 day |
| 8 | PC prompts from PC 2005 GXT, settings menu, user tracks | lead | 1-2 days |
| 9 | Packaging script + README (own-disc build), final pass | lead | 0.5 day |

Critical path to a first shareable build ("v0.9 beta"): steps 1, 3, 4, 5, 9 (~3 days), with whatever speed step 2 has reached.
v1.0 adds steps 2, 6, 7, 8.
