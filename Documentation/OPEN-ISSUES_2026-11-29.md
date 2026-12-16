# GTA SA native port: open issues (coordinator list)

> **12-16:** the status columns below are out of date. Current status of every row: `Documentation/tracker-check_2026-12-16.md`.

_Created 2026-11-29, updated 2026-11-30. Sources: RUNNING-STATUS.md, every Analysis/Documentation report from 11-28 and 11-29, the 11-29 run logs, git log of `gta-sa-local`, and the reports from the sub-agents (stubs, dma, ptrsweep, ioptiming, perf-ee, perf-gs). Sub-agents did static analysis and built libraries in their own worktrees only. None of them ran the game._

Severity is measured against reaching gameplay: **blocker** / **likely-blocker** / **quality** / **feature**. Status: **fixed** / **open** / **needs runtime test** (a fix exists on a branch, or the issue can only be confirmed in a run).

## Current state (lead, 11-30)
- The game reaches its main loop (CGame::Process 0x2433D0, CWorld::Process 0x283810), but only at about 1 guest vsync/s.
- The loading screen renders correctly. After loading, the window shows the start of the intro cutscene: letterbox bars and a very dark, purple, grainy frame. Every screenshot over 2+ minutes is byte-identical (`PS2X_SCREENSHOT_EVERY`, f315155).
- Merged on `gta-sa-local`: d407080, 871157a, 1bedc6d, 719d647, 0f6d98f, 0391a7d, f315155. The chunk-alias tables are in the glue (main 53,851 / overlays 10,523).

## OI-32 pink colours: root cause located (colorfx, 12-02)
- **The GS is correct.** Replaying the PCSX2 taxi dump through our CPU backend gives grey/white, matching PCSX2.
- **The cause is EE-side.** CPostEffects::Render (0x514210, call at 0x515C68) computes ColourFilter colour1 ≈ (0x10,0,0x10) instead of 0x404040, with float bit-tricks and cvt.w.s. That points to wrong COP1/MMI semantics in the recompiled code. Agent **eecolor** is on it.
- **colorfx merged** (`9044351`):
  - interlaced frame-mode display: the credits were drawn twice
  - 16-bit clear alpha fix
  - GS-dump replayer (`ps2_gs_dump_replay`)
  - runtime GS dump recorder: `PS2X_GS_DUMP=<file>.gs`, with `PS2X_GS_DUMP_AT` or a `.trigger` file, and `PS2X_GS_DUMP_FRAMES`
- **Note:** our libgraph stub sets PMODE 0x66, while the PS2 uses 0x8067 (cosmetic; GS.cpp owner).

## 12-02 08:41 boot test, ee-paced IOP timing (ioptiming2)
- **Works:** boot reaches the cutscene; debt 0.0 ms, iop_vs_ee 1.0000. OI-31 is fixed and the legacy default has been removed from the launcher.
- **Running agents:** vu1perf, gsgpu, wheels, eecolor.
- **Queue:** regen, eeperf, usertracks, settings.

## 12-02 08:46 boot test (colorfx and frontend built in)
- No regression; reaches the cutscene with 0 missing functions.
- `[gta_sa:frontend] PC frontend active: 4/4 hooks`, `menu table patched (screen position hidden=1, exit game=1)`.
- **wheels done:** `gta_sa_wheels.inc`, off unless `PS2X_GTA_WHEELS=1`.
  - Integration is deferred until the game is playable: include it in the generator, and add the small overlay hook from `agent-reports\wheels_2026-12-02.md`.
  - Open: the enter/exit-car task IDs, and $1513.
- **Slots:** vu1perf, gsgpu, eecolor, regen (resumed). **Queue:** eeperf, usertracks, settings.

## Checkpoint 12-02 (lead): rule changed to 2 agents
- **New rule (user):** at most **2 agents**. The lead is architect: integrates one branch at a time, with a build and boot check after each, then picks the next pair.
- **On hold:** gsgpu, because the colour bug is attributed to the EE and the GS passes the reference comparison; regen v3, until its paths and compatibility are confirmed; wheels integration, until gameplay is reached.
- **Agent A, eecolor:** resumed. Acceptance:
  - the exact COP1/MMI instruction behind the wrong colour
  - a reproducible host test against the PCSX2-expected value
  - a fix, plus a glue workaround if the fix needs regeneration
- **vu1perf `1ae5faa` + `ec8362a` integrated.**
  - Fast VU1 engine, 5-7x in replay, bit-identical (6000/6000); `PS2X_VU1_ENGINE=ref` falls back.
  - In-game A/B boot running (`Builds\native\Run-AB.ps1`).
- **Agent B:** decided after the A/B result.

## OI-32 update (eecolor `951e460`, 12-02)
- **The recompiled ColourFilter colour path is correct:** run on the host with PS2 inputs, it gives 0x7F404040, the same as the PS2 dump. The purple comes from wrong **inputs** (timecyc postfx floats at 0x7073B8 parsed by guest sscanf, or the flags at gp+0x1624/0x162C), or from something other than the filter.
- **Real bug found:** `FPU_CVT_W_S` rounds to nearest; the R5900 truncates and saturates. The fix is in `ps2_runtime_macros.h`, so all generated code must be rebuilt (scheduled with the full rebuild).
- **Diagnostic** `gta_sa_postfx_fix.inc`, wired into the generator:
  - `PS2X_GTA_POSTFX_LOG=1`: log the actual colours.
  - `PS2X_GTA_POSTFX_FORCE=7F404040`: force the PS2 colours.
  - `PS2X_GTA_POSTFX_OFF=1`: skip the filter.
- **Next (lead):** after the A/B test, run the diagnostic in-game and compare with the timecyc values read in PCSX2.

## A/B 12-02 13:42 / 13:44 (vu1perf integrated)
| Metric | Ref | Fast |
|---|---|---|
| VU1 interp share | 36.7% | 11.3% |
| ns/pair | 307 | 78 |
| path1-GS share | 58% | **85%** |
| guest vps | about 1.5 | about 1.5 |

- **The bottleneck is now the GS rasterizer.** The EE waits on the GS queue: kick cpu dropped from 43% to 12%.
- Earlier gsstats: about 25 Mpx/s rejected by the Z test, mostly from about 100 near-full-screen triangles per frame.
- **Next:** test early-Z, and a colour-filter log run.

## Checkpoint 12-02 14:05 (lead)
- **Early-Z run (13-49-13):** 7.2 vsync/s, up from 1.5. ColourFilter inputs are **correct** in our port (7F404040, timecyc 64/64/64/127), so OI-32 is not the colour filter.
- **New symptom, the real OI-32:** the airport scene renders **magenta (G≈0) with exploded triangles**. The "Los Santos International Airport" title draws fine. The GIF input is wrong before the GS: VIF unpack, VU1 semantics or EE data.
- **Reference data:**
  - Our dump `Analysis\ps2-reference\port\airport_port.gs` (vsync 2950).
  - PCSX2 dumps of the same scene: `pcsx2\airport.gs/.png` (corridor with CJ) and `pcsx2\lsdusk.gs/.png` (LS sunset, orange grading).
  - VU1 capture: `Logs\vu1cap_airport` (54 MB).
- **Pair running:**
  - **A geomcolor:** magenta and geometry, in VIF/VU.
  - **B gsperf:** early-Z bit-identical and default on, then the next GS cost.

## Checkpoint 12-02 14:25 (lead)
- **gsperf `1423626` integrated.** Early-Z is the default and output-identical (GS memory hash per vsync matches on 3 dumps × 1-8 threads). Replay ms/frame: taxi 149 → 40, airport_port 304 → 68. In-game boot test running.
- **OI-32 root cause (geomcolor):** the recompiler emitted the wrong lane order for **PEXEW** (also PEXCW, PROT3W, PEXEH, PEXCH, PREVH, PINTH, PINTEH). GTA builds every VU1 vec4 with mfc1×4, pexew×2, ppacw, so G got a stale word and A a VIFcode.
  - Evidence: the VU1 capture shows mem[1019] = {0.502, stale, 0.502, 0x6C0103FB}; the port's GS dump has G ≈ R/5, A = 0xFF, while the PS2 dump has R ≈ G ≈ B, A = 0x80.
  - Fix `ef3e180` (recompiler), with tests (536/536). The exploded geometry is likely the same cause; to be verified.
- **In progress:** the `Regen-Diff.ps1` dry run regenerates all code into `Recompiled\_regen_tmp` and lists changed files. Then apply only the changed files, do an incremental build and a boot check.
- `ps2_runtime_macros.h` still has the wrong PS2_PEXEW and related macros. The fixed generator no longer uses them; fix them during the full rebuild along with cvt.w.s.

## END-OF-SESSION CHECKPOINT 12-02 (resume here)
- **gta-sa-local tip:** `ef3e180`, the recompiler PEXEW fix. Before it, `1423626` gsperf (early-Z default) and `1ae5faa`/`ec8362a` vu1perf (fast VU1).
- **Last boot test (14-25-55, gsperf):** OK. Reaches the cutscene with 0 missing functions. Speed 2.4-4.8 vsync/s, skewed because ps2_recomp ran at the same time; re-measure cleanly.
- **Unfinished:** `Builds\native\Regen-Diff.ps1` (dry run) was regenerating all code into `Recompiled\_regen_tmp` with the fixed recompiler.
  - **Next:** rerun it if the session ended first; review the changed-file list (expect only the MMI functions); then run `Regen-Diff.ps1 -Apply`, which copies only changed files.
  - Then regenerate glue (`Generate-NativeGlue.ps1`, needed if MAINX/overlay tables change), do an incremental build and boot.
  - Compare the airport screenshot with `pcsx2\airport.png`: magenta and exploded geometry should be gone.
- **Still to do:**
  - Header fixes needing a full rebuild: `ps2_runtime_macros.h` (cvt.w.s from eecolor `951e460`; the PS2_PEXEW-family macros), and the ipu `ps2_iop.h` queue.
  - On hold: gsgpu; recompchunks (option 2) and regen v3; wiring in wheels (needs gameplay).
- **Agents:** none running. Pick the next pair from the post-regeneration boot evidence.

## Concurrency rule (user, 12-02)
Run exactly **4 agents** at a time. When one finishes, its slot takes the next task from the queue.
**Queue:**
1. regen
2. eeperf
3. usertracks
4. settings
5. Then follow-ups from agent reports: the deferred ps2_ipu.h queue change (with regen), and the exact Gaussian table values.

## Team protocol (lead, 12-01)
- The **lead (architect)** owns builds, game runs, merges into `gta-sa-local`, the MAINX/glue data, and this board.
- **Agents** read this board first. They work only in their own worktree `PS2Recomp-wt\<topic>` on branch `gta-sa-<topic>`, and touch only the files assigned to them. Each writes its result to `Analysis\agent-reports\<topic>_<date>.md` with these sections: Result, Branch+commit, Files, How to test, Findings for other agents.
- The lead merges branches one at a time, runs the game, records the results here, and forwards findings to the agents they affect.

### 12-01 integration (lead)
- Merged on `gta-sa-local`, in this order:
  - perfee `5a7f438`
  - stubs `a9bf97c`
  - perfgs `3c61c59` + `c458202`
  - dma `1ef4c7e`
  - ioptiming `f28e0c9`
- MAINX: the 15 additions appended and recompiled.
- The only header changed is `gs_cpu_backend.h`, which only runtime .cpp files include, so no full rebuild is needed.
- Run (a) with the profiler is in progress.

### 12-01 regression and next steps (lead; usage limit reached, resume here)
- **Regression:** "skyfs.c: Ran out of space in cd info array", and boot stops after init.nm. The cause is the run folder: the virtual disc includes every file in it, and shot_*.png, screens\ and imgui.ini filled skyfs's table. None of the commits are at fault: bisect reverts of ioptiming, stubs and dma did not change it, and all three are restored. The screenshots were moved to `Logs\screens`. **Rerun to confirm.**
- **The cdpath branch fixes this for good:** it leaves run-folder extras off the virtual disc. Merge it first.
- CLOTHES was accidentally overwritten by the recompchunks agent and has been regenerated by the lead from the CSV.
- **Ready to merge, in order:**
  1. cdpath `2bc4454`
  2. stubs2 `828f177`
  3. gsfeat `a1f1034` (`PS2X_GS_MIPMAP=0` to disable)
  4. spu2fx `07689c5` (`PS2X_SPU2_NO_REVERB=1`)
  5. input2 `062803f` (adds 3 lines to ps2_runtime.cpp; review them)
  6. heap `e29d753`, plus a glue change: in the malloc-wrapper margin, change 0x80000 to 0x10000
- recompchunks `5d22ea5` needs a full main regeneration and rebuild (hours); schedule it separately.
- 12-01 07:37 run (before the regression showed): 30 guest vps, 0 fread errors. The EE profiler works (`[perf:ee]`).

### 12-01 evening (lead)
- Merged cdpath `2bc4454`. Rebuilt; the boot test is running.
- New agents, each fed by another agent's findings:

| Agent | Source finding | Task | Owns |
|---|---|---|---|
| syscallabi | stubs2: handlers read args 5+ from the stack, but GTA passes them in t0-t3 | Audit and fix syscall/stub handlers with more than 4 args | Kernel/Syscalls/*.cpp and stub handlers, except the files stubs2 already changed |
| padvib | input: Pad.cpp drops the motor data | Forward scePadSetActAlign/ActDirect to XInput (based on input2) | Kernel/Stubs/Pad.cpp |
| spu2gauss | spu2fx: linear interpolation; reverb RAM accesses raise no IRQ | 4-tap Gaussian interpolation, IRQ on reverb accesses (based on spu2fx) | iop_spu2.* |
| ipu | OI-22: movies about 6 fps and black | IPU decode speed and correctness for PSS movies | IPU files (minimal ps2_memory.cpp changes, listed in the report) |

### 12-01 17:3x boot results (lead)
- **With cdpath:** the skyfs regression is gone. But boot stalled after "Initialised SoundManager": the ee-paced IOP clock (`f28e0c9`) starves the IOP (debt pinned at 250 ms, iop_vs_ee 4.49, EE waiting at INIT 0x8A0F14).
  - **Workaround:** the launcher now defaults to `PS2X_IOP_TIMING_LEGACY=1`.
  - **Open:** fix the ee-paced mode (new item OI-31).
- **With legacy IOP timing:** the game reaches the intro cutscene and the main loop at 1.2 vsync/s and 0.6 game frames/s. The EE profile shows:
  - kick 97%: the RW DMAC handler 0x34D1B8, at 1.5 s per call
  - vu1 95.5%: 382 microprograms/s, 2.5 ms each
  - gif 52%
  - kick cpu 45%
- **OI-01 is now a VU1 interpreter performance problem.** It is assigned to the new agent **vu1perf**: capture/replay tooling, a pre-decoded or SIMD interpreter, and less EE blocking on the GS queue.

### 12-01 late (lead)
- **User PS2 reference footage:** `Analysis\ps2-reference\ps2_ref_1.mp4` (intro credits) and `ps2_ref_2.mp4` (Francis Intl. Airport, Liberty City 1992). Viewer: `viewer.html` served by `serve.ps1`.
  - The real PS2 shows a neutral grey corridor with white ceiling tiles.
  - Ours is dark pink/purple and grainy. New item **OI-32 (colour)**, agent **colorfx** (based on gsfeat).
- **Finished, waiting to merge:**
  - syscallabi `1505958`: args 5-8 in t0-t3; the printf %f reader fixed
  - padvib `3879ad1`, on top of input2

### 12-01 night: PCSX2 reference (lead)
- The user's PCSX2 2.x with the same disc ran the intro. Single-frame GS dumps and PCSX2 screenshots are in `Analysis\ps2-reference\pcsx2\`:
  - `credits.gs` + `credits.png`: intro credit panels
  - `taxi.gs` + `taxi.png`: 3D street, yellow taxi
  - The `.gs.zst` originals were decompressed with PCSX2's own zstd.dll, copied to the scratchpad.
- **Golden-reference tests:** colorfx builds a GS-dump replayer and diffs our output against the PCSX2 png.
- Merged stubs2 (`5b555a7`) and syscallabi (`6dc4b01`). The boot test is running.
- Agents cut off by the usage limit (colorfx, vu1perf, ipu) have been resumed.

### 12-02 merges (lead)
- **stubs2 + syscallabi boot test (22-18-38):** no regression. Reaches the cutscene with 0 missing functions; still slow, about 0.7 game frames/s (OI-01).
- **Merged batch:**
  - spu2fx `4b50745`
  - spu2gauss `98350c6`
  - input2 `2291766`
  - padvib `b818ef2`
  - gsfeat `7a4266d`
  - ipu `7e2405c`
- Each has an off switch (`PS2X_SPU2_NO_REVERB`, `PS2X_SPU2_LINEAR_INTERP`, `PS2X_NO_VIBRATION`, `PS2X_GS_MIPMAP=0`). Boot test running.

### 12-02 morning (lead)
- **Boot test of the merged batch (22-33-15):** no regression. Reaches the cutscene, 0 missing functions, about 0.7 game frames/s.
- All 10 agents were cut off by the usage limit. They are being resumed in waves of 4 to stay under it:
  - **Wave 1 (running):** vu1perf, colorfx, ioptiming2, frontend.
  - **Wave 2 (pending):** gsgpu, wheels, regen, eeperf, usertracks, settings.

### 12-02 integration (lead)
- **ioptiming2 `3b5ce0a` merged.** The launcher no longer forces legacy IOP timing. Boot test running.
- **frontend done.** `gta_sa_frontend.inc` is wired into Generate-NativeGlue.ps1 (include, plus `apply` before libcdvd).
  - The glue will be regenerated after the current test.
  - Expect the log lines `4/4 hooks` and `menu table patched`.
  - `PS2X_GTA_PS2_FRONTEND=1` restores the original menus.
- **Agents running:** vu1perf, colorfx, gsgpu, wheels.
- **Pending:** regen, eeperf, usertracks, settings.

### 12-02 ipu result
- ipu `039a732` is ready to merge.
  - Host IPU decode: OPEN1 91.6 → 115.1 fps, VCNTSC 100.2 → 129.6 fps; 0 decode errors, frames correct.
  - The IPU is **not** the cause of slow movies. The black frames are VCNTSC's own fade-in, about 70 pictures, which takes over 10 s at about 6 guest fps. The slowness comes from elsewhere, likely the same EE/VU1 cost as OI-01.
- **Deferred:** an output-queue change in `ps2_ipu.h` saves about 4 ms per frame, but that header needs a full rebuild. Do it together with the recompchunks regeneration.

### 12-02 agents
| Agent | Item | Owns |
|---|---|---|
| ioptiming2 | OI-31: the ee-paced IOP clock throttles the IOP while the EE waits on it, stalling boot | iop_emulator.cpp timing |
| gsgpu | P2a/perf: OpenGL GS backend prototype (`PS2X_GS_BACKEND=gpu`), validated against the PCSX2 dumps | new gs/gpu/* plus a switch hook |
| frontend | Skip the memory-card screens, hide screen position, add Exit Game (`PS2X_GTA_PS2_FRONTEND=1` keeps the original) | new `Builds\native\gta_sa_frontend.inc` |
| wheels | Native weapon and radio wheels (`PS2X_GTA_WHEELS=1`, off until playable) | new `Builds\native\gta_sa_wheels.inc` |
| regen | Full regeneration with the recompchunks recompiler into NEW folders (`Recompiled\*-v3_2026-12-02`) for the next full rebuild | new Recompiled folders and TOML copies only |
| eeperf | Cost of generated EE code per instruction and proposals; standalone benchmarks | report and benchmark scratch folder only |
| usertracks | User Tracks radio, decoded with Windows Media Foundation (`PS2X_GTA_USERTRACKS=1`) | new usertracks/*, new `gta_sa_usertracks.inc`, a minimal audio-stream hook |
| settings | settings.ini plus a PC settings overlay (F10); env vars still override | new settings/*, minimal hunks at the read sites |

### 12-01 agents (base f28e0c9)
| Agent | Items | Owns |
|---|---|---|
| stubs2 | OI-05 sceGsSyncPath, OI-12 throwing stubs, OI-15 SIF bindings, OI-16 strcasecmp | Kernel/Stubs GS.cpp (sceGsSyncPath), LibC.cpp (strcasecmp), SIF.cpp, throwing-stub files |
| gsfeat | OI-19 GS features: mipmaps/LOD, dithering, COLCLAMP, SCANMSK, fog/alpha/DATE checks | gs/* |
| recompchunks | OI-17 option 2 (recompiler) | ps2xRecomp/* |
| heap | OI-21 heap clamp: analysis done (`agent-reports\heap_2026-12-01.md`); now implementing on `gta-sa-heap`. Lead adjusts the glue clamp after merging | runtime stack/pool layout (not headers) |
| cdpath | OI-11 CD read errors/modes/LSN mapping, opt-in CD timing | iop_cdvd.*, CD.cpp, ps2_path.cpp |
| spu2fx | OI-20 SPU2 reverb, noise, PMON, volume sweeps | SPU2 files in ps2xIOP |
| input | OI-23 keys no longer double as the D-pad; hot-swap input manager; mouse-look; vibration | ps2_pad.cpp, input_manager.* |

## Error/warning classes in the 11-29 logs (10 runs, 08-24 → 09-12)
| Class | Count | Example | Meaning / item |
|---|---|---|---|
| `fread error: Invalid arguments ... Handle: 0x1ffbe50 (file valid: 0), Size: 1, Count: 1` | 100 per run (1,000 total). These are the "102 error lines" per run, together with the next row | `fread error: Invalid arguments. Ptr: 0x1ffbf5f (host ptr valid: 1), Handle: 0x1ffbe50 ...` | sscanf `%c` on a guest string FILE; GRIDREF.DAT parse fails and corrupts memory → **OI-03** |
| `IOPAudio Error: Cannot load bank/sound into bank slot N as slot is being played back` | 2 per run | slot 3, slot 6 | OI-13 |
| `Ignoring invalid code region: start=0x88e400 end=0x88e400` | 8 per run | — | Empty overlay window region at registration; harmless (OI-14) |
| `[guest-branch:missing-target]` | 2 (run 09-12-44 only) | `IndirectCall op=JALR source=0x3915f4 target=0x4bfbb0` | Fixed by the lead (MAINX); same class remains open in **OI-02** |
| `[MC] Chdir '/BASLUS-20946GTA50000' -> -4` | 1 per run | — | Card has no save yet; expected (OI-24) |
| `[perf] ... audio_underruns=+N` | every 5 s | `audio_rate=43910 audio_underruns=+2` | OI-10 |
| `[runtime] ... callbacks may corrupt it` | **0** in all Logs | (ps2_runtime.cpp:2298) | Not hit; no action |
| `Unimplemented PS2 stub`, `[IOP] unhandled import`, overlay-window miss, CD read failure, `[VU1 reserved` | **0** | — | — |

## Issue table
| ID | Issue | Evidence | Status | Severity | Owner / agent | Result | Branch / commit |
|---|---|---|---|---|---|---|---|
| OI-01 | **Main loop at about 1 guest vsync/s, and the displayed frame never changes (cutscene start)** | Lead samples: pc=0x34D1B8 on the callback stack. GS thread 72% busy. Screenshots identical for 2+ min | needs runtime test | **blocker** | perf-ee + perf-gs (done); lead measures | perf-ee: **about 99% of EE host time is inside synchronous DMA kicks** (VIF1 chain → VIF unpack → cycle-accurate VU1 interpreter → GS frontend; blocks on GS queue full at 2048 or FINISH drain), issued by RW's DMAC handler 0x34D1B8. 0x34D1B8 is the RW packet-queue pump, registered at 0x34F480 for causes 1 and 2; 0x34D728 is the VBlank handler and frame limiter. Guest code is under 1% of the time; there is no interrupt storm and no busy spin in RW. VBlank needs EE cycles, so game time, IOP and SPU2 all run at about 1.3% speed (slow motion). perf-gs: "untracked" is the fast parallel path. The real cost is about 200 ns per pixel, caused by **false sharing** of per-band trace/stats/undo arrays. 85% of textured pixels then fail Z or alpha. About 100 nearly full-screen triangles per frame, mostly failing Z, look suspicious. Frozen frame: consistent with the 1.3%-speed game clock, since the cutscene's first frames barely advance in 2 min. Still to rule out: a FINISH/SIGNAL that never completes, and sceGsSyncPath (OI-05) | `gta-sa-perfee` 7ac789a (profilers, `PS2X_VSYNC_CATCHUP`, `PS2X_EE_NO_TIMESLICE`); `gta-sa-perfgs` 68e21cd + cbca7c0 (false-sharing fix, early-Z switch, VU1 copies, stats) |
| OI-02 | Pointer-only main functions missing from tables (next `missing-target` stops) | 0x4BFBB0 was referenced only from an INIT-overlay RxNodeDefinition (0x8A3A70) and hidden inside oversized row `MAINX_entry_004bfba0`. The earlier sweep counted "inside a range" as callable | open (lead appends CSV) | **likely-blocker** | ptrsweep (done) → lead | 15 new main starts, checked by disassembly. The most urgent are **0x58BE50** and **0x58B060** (same pattern: INIT node defs 0x8A3D1C/0x8A3DCC). 0 for overlays, 0 genuine mid-function hits | `Analysis\scratch-ptrsweep\mainx-additions_2026-11-29.csv` (append to mainx_functions.csv, recompile MAINX, regen glue) |
| OI-03 | Host `fread` rejects guest newlib FILEs, so sscanf `%c` fails | CGridRef::Init (FUN_00499850) parses GRIDREF.DAT 100 times; `strcpy(0x8478E0, stale)`, 0x5160 bytes below GridRefList 0x84CA60, corrupts a global at boot | needs runtime test | **likely-blocker** (memory corruption) | stubs (done) | fread/fflush now handle guest FILE structs like newlib | `gta-sa-stubs` 6d34be8 |
| OI-04 | Double-precision math stubs (sin 0x53B068, cos 0x53AA80, atan, floor, fabs) return in $f0, but newlib double uses $v0 | FUN_002F9380 fills a (cos,sin) table at 0x81A7B0 with the input angle | needs runtime test | likely-blocker (wrong vectors/physics) | stubs (done) | Stubs now also return the double result in $v0; `__ieee754_rem_pio2f` reduces in double; sceDmaSendI uses normal mode | `gta-sa-stubs` 6d34be8 |
| OI-05 | `sceGsSyncPath` mode 0 busy-spins up to 0x1000000 polls per register | stubs audit | open | likely-blocker (stall candidate for OI-01) | perf-ee follow-up / lead | Time it with `PS2X_EE_PROFILE=1`. If it shows up, make it yield/complete instantly, since DMA is synchronous | — |
| OI-06 | DMA/VIF gaps: an empty kick raises no completion/DMAC interrupt (RW queue would freeze); stall-address register modelled at 0x1000E020 (= D_PCR); silent 4096-tag cap; bad tag throws into the game thread; MADR not written back; V4-5 unscaled; VU stop flag sticky | dma audit; RW uses VIF1 0x145, GIF 0x104, MSKPATH3, DMAC handlers ch1/2 | needs runtime test | likely-blocker | dma (done) | All fixed, with logs `[dma:chain]`, `[VIF1] undefined VIFcode`, `[VU0 budget]`, `[VU1 budget]`. Note: a larger chain cap may increase per-frame work (OI-01). `ps2xTest/src/ps2_memory_tests.cpp:1238` must move to 0x1000E060 | `gta-sa-dma` 8bf47f0 (ps2_runtime build re-run by coordinator, see below) |
| OI-07 | VU0 collision microcode budget is 4096 cycles (ps2_runtime.cpp:1716); 24 VCALLMS sites 0x121000-0x125FFF | dma audit | needs runtime test | likely-blocker if `[VU0 budget]` fires | lead | Raise to 65536 if logged | — |
| OI-08 | Scheduler preempts at an interrupt-ready checkpoint and time-slices (EE kernel does neither); risk of loader thread running in the middle of the SPR anim update | scratchpad-users §2/§5 | open (partly switchable) | likely-blocker (rare corruption) | perf-ee | `PS2X_EE_NO_TIMESLICE=1` added. Preemption semantics not changed | `gta-sa-perfee` 7ac789a |
| OI-09 | IOP runs ahead of EE during synchronous waits (audio fix 3) | audio-boot-crackle §3 #3: 7,208 dropped frames, 3% sharp pitch | needs runtime test | quality | ioptiming (done) | Absolute IOP target clock with debt and a 250 ms cap. `PS2X_IOP_TIMING_LEGACY=1`, `PS2X_IOP_DEBT_CAP_MS`, `[iop:timing]`. 5 ps2xIOP test suites pass | `gta-sa-ioptiming` 7306c76 |
| OI-10 | Audio underruns and crackle when EE < 0.95x real time | `[perf] audio_rate` 41-46k at 50-57 vps; about 700 in the slow phase | open (depends on OI-01) | quality | — | Declick merged (0391a7d). `PS2X_VSYNC_CATCHUP=1` (perfee) should give a 48k rate | — |
| OI-11 | CD path gaps: failed sceCdRead returns 0 (hardware returns 1 plus sceCdGetError); mode argument ignored; ISO file vs folder LSN mismatch; reads take no IOP time | ioptiming audit (CDSTREAM imports 6/8/11-14/28/83/84 all handled) | open | quality (feature for ISO) | — | Added a failed-read warning (max 16) and a last-file cache | `gta-sa-ioptiming` 7306c76 |
| OI-12 | Throwing stubs: _sceFsSemInit, _sceRpcGetFPacket/2, sceTty*/Deci2*. sceCdCallback never registers | stubs audit | open | quality (not reached in normal play) | — | Left as they are | — |
| OI-13 | IOPAudio "slot is being played back" (2 per run) | logs | needs runtime test | quality | — | 12-15: printed by the game's own IOPAUDIO.IRX (a busy-slot check before a bank load), not by our code. SPU2 key-on/key-off/release/ENDX read as on hardware; no web reports of the message. Next: run the same scene in PCSX2 with the IOP console log on; if PCSX2 prints it too, close as game behaviour, else log voice phase/ENVX of the slot at the message | — |
| OI-14 | "Ignoring invalid code region 0x88e400-0x88e400" | logs, 8 per run | open | quality (cosmetic) | — | — | — |
| OI-15 | `_sceSifSendCmd` / `_sceSifLoadModule*` bound to the non-underscore syscalls, whose signatures may differ | stubs audit | open | quality (verify) | syscall owner | Report only | — |
| OI-16 | strcasecmp stub allocates 2 std::strings per call (108 sites) | stubs audit | fixed (12-16 check: LibC.cpp strcasecmp compares in place, no copies) | quality (perf) | — | — | — |
| OI-17 | Chunked `entry_` rows cause per-basic-block scheduler round trips | chunked-functions-perf | fixed (glue aliases); Option 2 recompiler fix open | quality (perf) | lead | Alias tables generated | Generate-NativeGlue.ps1 |
| OI-18 | VIF0 MSCAL/MSCNT cannot run VU0 microcode; VIF1 DIR=0 readback unsupported | dma audit | open (needs header change) | feature (not used by GTA SA) | — | Report only | — |
| OI-19 | GS features missing: mipmaps/LOD, dithering, COLCLAMP wrap, SCANMSK, AA | graphics audit | open | quality | — | — | — |
| OI-20 | SPU2 not emulated: reverb, noise, PMON, volume sweeps | audio-path-audit | open | quality | — | — | — |
| OI-21 | Game heap clamped to 21.9 MB (1.4 MB less than PS2) | RUNNING-STATUS heap fix | needs runtime test | likely-blocker for 10-minute stability | lead | Watch for allocation failures in-world | glue |
| OI-22 | Boot movies skipped (software IPU at about 6 fps) | RUNNING-STATUS | open | feature | — | `PS2X_GTA_PLAY_MOVIES=1` restores | — |
| OI-23 | Keyboard sticks still also press the D-pad (radio/gang commands) | input commit 7161a1a caveat | fixed (12-16 check: ps2_pad.cpp, every key drives exactly one PS2 input; D-pad = I K J L / numpad) | quality | — | Proper fix: P3a mouse-look | — |
| OI-24 | Saves: card has no GTA dir yet (Chdir -4); save/load never exercised | logs; saves design | needs runtime test | feature | lead | mc0 in Documents merged (0f6d98f) | — |
| OI-25 | Missing-target 0x4BFBB0 | run 09-12-44 | fixed | blocker | lead | Added to MAINX | — |
| OI-26 | NextKeyFrame spin (SPR tags not transferred, fromSPR chain missing) | scratchpad-users | fixed | blocker | — | — | 1bedc6d |
| OI-27 | Guest unwind mistaken for return; IOP module-start 1 s give-up | RUNNING-STATUS | fixed | blocker | — | — | d407080 |
| OI-28 | IOP Kprintf arguments | — | fixed | quality | — | — | 871157a |
| OI-29 | Boot audio crackle declick (fixes #1/#2) | audio-boot-crackle | fixed | quality | — | — | 0391a7d |
| OI-30 | Roadmap: P2a internal resolution, P2b 60 fps, P3a mouse-look, P3b post shader, P3c mods, P4 settings, Void wheels, front-end menu map (ps2-frontend-menu-map_2026-11-29.md) | pc-features-plan, void-wheels design | open | feature | after playable | — | — |

**Counts (30 items):**
- **By status:** fixed 6 (OI-17, 25-29), needs runtime test 11, open 13.
- **By severity:** blocker 4 (OI-01 open/test; OI-25, 26, 27 fixed), likely-blocker 9, quality 14, feature 3 (OI-18 and OI-22 are features; OI-24 and OI-30 are counted under features too).

## Ready for the lead to integrate
Order chosen to keep each test attributable. All branches are based on 0391a7d; none touches a header included by generated code, so each needs only a runtime/IOP library relink, not a game regeneration.

1. **`gta-sa-stubs` 6d34be8** (Kernel/Stubs/LibC.cpp, DMA.cpp; ps2_runtime 0 errors)
   - Test: `fread error` lines = 0; no `[fread] guest FILE` / `[fflush] ... dropped`; 0x84CA60 holds grid names.
2. **`gta-sa-perfee` 7ac789a** (EeScheduler.cpp, ps2_runtime.cpp; 0 errors, 0 warnings)
   - Measurement only (all switches default off). Run 60 s three times:
     - (a) `PS2X_PERF_LOG=1 PS2X_EE_PROFILE=1 PS2X_EE_PROFILE_FRAMECOUNTER=0x66C1B8`
     - (b) (a) + `PS2X_GS_ASYNC=0`
     - (c) (a) + `PS2X_VSYNC_CATCHUP=1 PS2X_EE_NO_TIMESLICE=1`
   - Read `kick cpu`: under 60% means the EE is waiting on the GS; `vu1` large means VU1 is the cost. Also check `h=0x34d1b8`.
3. **`gta-sa-perfgs` 68e21cd, cbca7c0** (gs/*, VU1 core; 0 errors; output bit-identical; merges cleanly with dma)
   - Run with `-GsStats`: `gs-thread time untracked=` should fall well below 71%; Mpx/s should rise 2x or more.
   - Then try `PS2X_GS_EARLYZ=1` and sweep `PS2X_GS_THREADS=4/6/8`.
   - Check `[vu1stats] wall=` and `producer-wait`.
4. **`gta-sa-dma` 8bf47f0** (ps2_memory.cpp, VIF/VU .cpp)
   - Build: the agent's own build was cut off. The coordinator re-ran it in `<wt>\out\build-rt\build_ps2_runtime2.log`; see the result line below.
   - Test: grep `[dma:chain]`, `[VIF1] undefined VIFcode`, `[VU0 budget]`, `[VU1 budget]`; check that the RW flip loop 0x34DE10 never hangs. Update ps2_memory_tests.cpp:1238.
5. **`gta-sa-ioptiming` 7306c76** (ps2xIOP iop_emulator.cpp, iop_cdvd.cpp; ps2_iop 0 errors; tests pass)
   - Test with `PS2X_PERF_LOG=1`: `audio_rate` should be about 48.0k, `iop_vs_ee` about 1.000, first-window `audio_dropped_frames` about 0.
   - Regression checks: all 8 IRX load, IOPAUDIO bank-load pairs appear, no `[IOP:cdvd] sceCdRead failed`.
   - Fallback: `PS2X_IOP_TIMING_LEGACY=1`.
6. **MAINX additions** (data, not a branch)
   - Append `Analysis\scratch-ptrsweep\mainx-additions_2026-11-29.csv` (15 rows) to `mainx_functions.csv`, recompile MAINX, regenerate `g_mainx[]`.

dma build result (coordinator, 11-30): `ps2_runtime` Release builds with **0 errors** (`out\build-rt\build_ps2_runtime2.log`; output `out\build-rt\ps2xRuntime\Release\ps2_runtime.lib`).

## Reports
`Analysis\stubs-audit_2026-11-29.md`, `dma-vif-gaps_2026-11-29.md`, `pointer-only-sweep_2026-11-29.md`, `iop-timing-runahead_2026-11-29.md`, `perf-ee-frame_2026-11-30.md`, `perf-gs-vu1_2026-11-30.md`.

## CHECKPOINT 12-02 evening (resume here)
- Regen with fixed recompiler (ef3e180): only 12 files changed (10 main, 2 mainx; overlays 0), all PEXEW-family lane shuffles. Applied by direct copy (backup in Recompiled\_regen_tmp\backup_live). Regen-Diff.ps1 now judges success by the log's completion line (ps2_recomp exits 4 on baseline data-as-code warnings) and has -Resume. Incremental build OK (5 unity batches).
- Boot 19:00 (5 min, 0 missing): **magenta + exploded geometry GONE**; airport frame matches pcsx2\airport.png; intro progresses to street/police dusk scenes. Speed ~8 vsync/s. Profile: vu1=77% of wall, kick cpu=94% (EE CPU-bound in VU1, GS no longer the bottleneck).
- Remaining image defects: garbled close textures (CJ jeans/cars), vertical streaks over ground, wrong-aspect inner rect when window > 640x448 (presentation). Screens: Logs\screens\mmiregen. Port GS dump: Analysis\ps2-reference\port\street_port.gs (tick 5000, 2 frames).
- Agents running (2): **vu1jit** (VU1 cached-trace engine, wt PS2Recomp-wt\vu1jit, accept: bit-identical on vu1cap_airport, >=3x vs fast) and **gstex** (GS texture/streak attribution+fix, wt PS2Recomp-wt\gstex).
- Still deferred to full rebuild: macros cvt.w.s (951e460), PS2_PEXEW-family macros, ipu queue.
- 12-02 late: merged **gstex** (0ad722a; GS self-sampling prims read a pre-draw texture copy = street streaks fixed, exact flat colour; kill switch PS2X_GS_PREDRAW_TEXTURE=0) + lead f92a96f (4:3 present aspect, PS2X_ASPECT). Boot OK, 0 missing, taxi/dusk frames now match PCSX2 (Logs\screens\gstex_boot). CJ arm/head noise not seen this run; re-check when it appears. ~7.6 vsync/s. vu1jit still running.

## CHECKPOINT 12-03 (resume here)
- **GAMEPLAY REACHED** (long run 12-02 19:48, ~18 min, vsync ~10800 at ~7.2 vps): intro finishes unattended, player control in Jefferson with HUD/radar/money/clock and "Press triangle to jump on the bike" (Logs\screens\long25\shot_00034.png).
- New gameplay image defects: CJ missing head+legs (torso noisy dark), foliage/LOD trees as black speckles or dark boxes (alpha?), some ground textures garbled green/cyan. Recording Analysis\ps2-reference\port\gameplay_port.gs (tick 10900).
- Agents (2): vu1jit and headers resumed after the 5-hour limit cut them off (both had uncommitted work in their worktrees).
- 12-03 USER REQUEST (queued, next free agent slot): **official GTA SA PC default keybinds** for keyboard+mouse, context-aware (on foot vs vehicle, read player state from game memory via the CPad::UpdatePads 0x2479A0 wrapper used by wheels). Gamepad keeps PS2 layout. Table agreed in chat: WASD move / W-S accel-brake in car, mouse camera, Space sprint/handbrake, LShift jump, F/Enter enter vehicle, LMB fire (LCtrl in car), RMB target, C crouch, H horn, LAlt walk, wheel/Q/E weapon cycle (Q/E look in car), Esc pause, mouse wheel radio.
- 12-03 play session: cutscene skip works (gameplay at ~5 min). CJ drawn as noisy fragments (player model), ground flat; ~5 vps with agents competing for CPU.
- 12-03 user: keybinds must be EXACTLY the PC version defaults -> extract the default table from %USERPROFILE%\Downloads\sa pc hdlm\gta_sa.exe (PC 1.0, read-only; CControllerConfigManager default-config init) rather than a hand-written list.
- 12-03 play session (trace VU1): 11m48s, clean exit, 0 missing; gameplay ~9 vps; vu1 us/call 114 (was 210). CJ moves; ground shows RADAR tile textures (play_2026-12-03\shot_00017) -> suspect texture-upload vs draw ordering (GIF PATH1/2/3); clue sent to gstex2. Next: make trace the default after the clean A/B.
- 12-03: merged trace-default 26a2325, mmigen 31e57b0 (PABSW/PADDUH/PSxxH/HI1-LO1 ops/LQ-SQ mask/VCALLMSR/QMTC2 vf0; only LQ/SQ mask changes game code ~14.4k files), headers 7a302a1 (cvt.w.s trunc, MMI macros incl. PSLLVW/PSRLVW/PSRAVW live bug, ipu queue), gstex2 f524b45 (parallel pre-draw fix, dump MINBYTES/paths, arbiter FIFO A/B switch). Running: regen with new ps2_recomp -> apply -> FULL rebuild.
- Agents: pcinput (exact PC keybinds from gta_sa.exe), gifpath (GIF PATH1/2/3 ordering; prime suspect for radar-tiles-on-road / noisy CJ). Quick A/B after rebuild: PS2X_GIF_ARBITER_FIFO=1. Re-record gameplay dump with PS2X_GS_DUMP_MINBYTES=4000000.
- 12-03: merged pcinput c75d415 (exact PC keybinds, PS2X_GTA_PCKEYS) and gifpath (masked PATH3 one packet per unmask window = root cause of radar-on-road/noisy CJ/garbled walls; A/B PS2X_GIF_ARBITER_LEGACY=1, stats PS2X_GIF_PATH3_STATS=1). vu1aot agent running (VU1 microcode AOT). All goes into the pending full rebuild.

## CHECKPOINT 12-03 evening (resume here)
- Full rebuild (93 min) with regen 14,396 files + headers + mmigen + gstex2 + gifpath + pcinput + trace default: boots clean, 23-min run 0 missing, 10.8 vps (vu1 100 us/call, 65% wall; gif 13%). **Textures now correct** (CJ, cars, walls, road, trees: Logs\screens\fullrebuild\shot_00040/44). PATH3 releases one packet per unmask window. Remaining visible: power-line checker pattern. Dump: port\gameplay2_port.gs (13.6 MB, full frame).
- wheels2 merged f4bc495 + glue regenerated; incremental build OK (wheels not yet tested in game).
- Agent running: vu1aot. Next speed idea after it: asynchronous VU1 (overlap with EE). User to play-test PC keys + wheels.
- 12-03 user play-test (19:41, ~3.5 min, clean exit): PC keys context on-foot->vehicle->on-foot works, rode the BMX (play2_2026-12-03\shot_00006), weapon wheel opened, wheel locks correct. ~10 vps. Follow-up: on-screen prompts still show PS2 buttons (e.g. "hold X") -> PC version shows key names; consider PC prompt text later.
- 12-03 user: Esc/aim/camera failed because the mouse left the window (focus lost -> pad input ignored). Fixed 49ed0f5: auto mouse capture in PC-keys mode (PS2X_MOUSE_AUTOLOCK=0 disables). User wants the Rockstar boot movies back: with PS2X_GTA_PLAY_MOVIES=1 VCNTSC.PSS plays but all frames black at 4.6 vps -> agent "movies" started. User: compare with PCSX2 when in doubt.

## END-OF-SESSION CHECKPOINT 12-03 (resume here)
- gta-sa-local tip 49ed0f5 (mouse auto-capture) on top of f4bc495 (wheels2). Game exe built from it and working: boots, reaches gameplay (skip intro with Space), correct textures, PC keybinds + wheels + mouse capture, ~10-11 vps. Run only via Builds\native\Start-GtaSaNative.ps1.
- Agents stopped with WIP commits (resume them, don't restart): **vu1aot** (wt PS2Recomp-wt\vu1aot, VU1 microcode AOT for speed; report vu1aot_2026-12-03.md) and **movies** (wt PS2Recomp-wt\movies, Rockstar boot movies black at 4.6 vps; report movies_2026-12-03.md).
- Next, in order: 1) resume vu1aot + movies; 2) integrate each with build+boot; 3) speed: async VU1 / remaining EE; 4) power-line checker texture; 5) PC prompt text (shows PS2 buttons); 6) 10-minute played session for the playable bar.
- Scratch to delete when convenient: Recompiled\_mmigen_tmp (~200k files), Recompiled\_regen_tmp.

## LIVE CHECKPOINT 12-08 (architect + 2 implementation agents; update on every milestone)
- **Status:** ~70/100. Native exe (gta-sa-local 49ed0f5, built 12-03 19:53) boots, reaches gameplay (skip intro with Space), correct textures, PC keybinds + wheels; ~10-11 vps.
- **Completed (verified in game):** EE/MMI/FPU semantics (full rebuild), GIF PATH3 ordering (textures), GS streak + parallel fixes, trace VU1 (default), PC keybinds context switch, weapon wheel open, bike riding, 23-min clean run.
- **Implemented, not yet verified in game:** mouse auto-capture 49ed0f5 (boot check running 12-08), radio wheel, Esc pause in PC mode.
- **In progress:** Agent A **vu1aot** (wt PS2Recomp-wt\vu1aot; 3 commits 36ae756..29a6929 + WIP) VU1 microcode AOT for speed. Agent B **movies** (wt PS2Recomp-wt\movies; nothing committed yet) black boot movies (VCNTSC.PSS, 4.6 vps).
- **Known problems:** speed ~10 vps (VU1 65% wall); boot movies black (skipped by default); power-line checker texture; prompts show PS2 buttons; no 10-min played session yet.
- **Latest build:** 12-03 19:53 OK (incremental after 93-min full rebuild). **Latest verified test:** 12-03 23-min run, 0 missing; user play-test (bike, wheel, keys).
- **Next three:** 1) integrate vu1aot (speed) with A/B boot; 2) integrate movies; 3) 10-minute played session + fix what it shows (then async VU1 / EE speed).
- **Ownership:** vu1aot = lib/vu/* + tools/vu1 + Builds\native\vu1aot; movies = ps2_ipu.cpp, IPU/DMA in ps2_memory.cpp, PCRTC display path, glue movie section. Architect = merges, builds, boots, glue generator, board.
- 12-08 verified: mouse auto-capture 49ed0f5 boots clean (0 missing), log "[input] mouse captured" at startup. Agents vu1aot + movies resumed after weekly limit.
- 12-08: merged movies ac8632d (exception-free yield + kernel time per yield) + 60 Hz catch-up cadence. VERIFIED: movie runs at 30 vps (was 4.6), still black; gameplay regression run 23 min clean, 12.0 vps (was 10.8), visuals correct (Logs\screens\yieldfix). Movie diag (Logs\moviediag_2026-12-08.txt): decoder spins on no-data/refill (33.6k/s), 0 pictures, CD reads OK -> movies agent on it.
- 12-08 VERIFIED: Rockstar boot movie now DISPLAYS (glue host-file stream for mpeg.nm open/read; root cause: EE sceCdSearchFile pseudo-LSN 0x100000 vs IOP virtual-ISO layout -> zeros). 60 vps, audio 48k (Logs\screens\movies3). Remaining: logo drawn too low (cut off), pacing ~2x long?, OPEN1 not seen in 45 s -> movies agent. Follow-up (runtime, CD.cpp/ps2xIOP): make EE folder-mode LSNs match the IOP virtual ISO (generic fix for EE-search + IOP-read).

### Checkpoint 12-08 18:10
- Round-3 movie diag run done (build exit 0, 32 s): Logs\moviediag3_2026-12-08.txt. Sent to movies agent.
- Both agents hit the 5-hour usage limit at ~13:20; resumed 18:10.
- vu1aot branch: 0ff8ccf = AOT 1.6x vs trace, bit-identical (not yet 2x; uncommitted WIP in progress). Not merged.
- movies branch: nothing new since 9dfe193 (merged as b5caae4). Open: logo vertical 2x/too low, ~10 pictures/s pacing.
- Main: b5caae4. Next: merge movie fix -> verify in game; merge vu1aot -> A/B speed; 10-min played session.

### 12-08 18:20 movies round 4 (main bb5b4ef = merge 616cb4a)
- Built and ran 60 s (log gta_sa_native_2026-12-08_18-19-39). VERIFIED: Rockstar logo framing matches reference (Logs\screens\movies4\shot_00003). vps 60, audio 48 kHz, 0 underruns.
- NOT fixed: pacing still 12-13 pictures/s while streaming; readKB stalls at 2432/3904 and VCNTSC never finishes in 60 s; black_frames 30-120/5 s (dispfbp=0) give a flicker between logo and black. Sent back to movies agent.

### 12-08 18:30 movies round 5 (main a35138b = merge bbb3cb5, toIPU REFE/END restart)
- VERIFIED (log 18-26-30, screens movies5): VCNTSC reads to the end (3968 KB) -> OPEN1.PSS starts and streams; OPEN1 credits render correctly; flicker mostly gone (black 0-24/5 s); slice errors 1 (was many); vps 60, 0 underruns.
- VERIFIED no regression: PLAY_MOVIES=0 boot reaches the airport cutscene, correct image (screens movies5_boot), 17-19 vps cutscene.
- Open: pacing audio-bound (VCNTSC 11-13 pictures/s while streaming; IOP audio ring full). Assigned to movies agent (IOP audio drain).

### 12-08 19:00 played session (main a35138b, log gta_sa_native_2026-12-08_18-46-23)
- PLAYED ~11 min with keyboard/mouse via input automation: intro movies -> OPEN1 skip (hold Enter) -> loading -> airport cutscene (Space skips; Enter does NOT) -> Jefferson gameplay -> walk, bike to Watts Towers, Esc pause menu (map page) and resume, mouse camera, fell off bike, jump, swim in canal with tutorial prompts. No crash, no exception.
- Perf over the session: guest vps avg 11.4 (min 6.3), i.e. ~19% of real time; 628 audio underruns; audio rate ~9.4k/s (starved because the game runs slow).
- Verdict: STABLE 10+ min = yes; PLAYABLE = no — speed is the blocker (needs ~5x). Priority: VU1 AOT merge, then EE/VU1 profiling of gameplay frame.
- Minor: Enter doesn't skip cutscenes (PC SA: Enter/Space both skip? verify vs PC exe binds); movie skip needs a held key (single tap missed at low vps).

### 12-08 19:15 movies DONE pacing (main = merge c1038da, SIF trace cap)
- Cause: uncapped sceSifSetDma stderr trace (~7 ms/call) each main-loop pass. Capped to 32.
- VERIFIED (log 19-13-14): VCNTSC 29-31 pictures/s, full file in ~16 s; OPEN1 24-30 pictures/s streaming to 26.5 MB in 75 s; vps 60, 0 underruns, black frames 0-24/5 s.
- Movies remaining (minor): OPEN1 24-27 dips (VBlank handler 0x89A700 ~6 ms/call); in-game skip needs held key.

### 12-08 19:25 gameplay profile (log 19-14-41, extract Logs\gameplay_profile_2026-12-08.txt)
- Gameplay 8.8 vps: kick 75.5% (3113/s, 243 us), vu1 68.8%, gif 12.7%; VIF1 DMAC handler 0x34d1b8 ~85 ms/call = 75% wall; pace 4.8%, iop 1.4%. VU1 is THE bottleneck.
- Agents now: vu1aot (VU1 AOT codegen, owns vu/ps2_vu1_aot.*, ps2_vu1_fast*.); vu1async (new, branch gta-sa-vu1async: VU1+PATH1 on worker thread, PS2X_VU1_ASYNC=1, owns VIF1 interpreter/kick sites/gif arbiter). Movies agent retired (movies done).

### 12-09 Team formula changed: ONE agent at a time (user)
- Active order: 1) vu1aot (resume; 0ff8ccf 1.6x bit-identical + uncommitted WIP) -> integrate + measure gameplay. 2) then vu1async (branch gta-sa-vu1async, PARKED, unreviewed WIP; was about to edit ps2_runtime.cpp outside its file list - review before resuming). 3) re-profile, then image/controls, then PC features.

### 12-09 speed integration (main c0cc466)
- Merged vu1aot (ca567db): AOT default when table linked. Table regenerated from vu1cap_airport + new vu1cap_cutscene2 (523 variants; old table in Builds\native\vu1aot_backup_airport). Coverage in game 76% -> 83%; cutscene 19-27 vps vs trace 17-19 (small gain).
- Merged vu1async (c0cc466), off by default. VERIFIED with PS2X_VU1_ASYNC=1 (log 10-18-23, screens vu1async): airport cutscene 32-42 vps (was 19-27), heavy stretch 15 (was 12), image correct. Worker busy 92% -> new bottleneck. Next (agent): 2-stage pipeline VU1 | GIF+GS (PS2X_VU1_ASYNC=2).
- Gameplay A/B with keyboard pending (window focus was blocked by another app).
- Strata: local API is the desktop app's server on 127.0.0.1:18500 (not 8080), needs API key; inspection report given; key must be supplied by the user.

### 12-09 two-stage async (main dd62dce) + Strata
- ASYNC=2 measured (log 10-28-58): cutscene 22-39, heavy 11-12 vps -> NOT better than ASYNC=1 (32-42 / 15). Stages 41%/53% busy, VBlank full drain = 77% of waits -> frame serialization. Agent task: relax VBlank sync (PS2X_VU1_ASYNC_VBLANK=lag), branch gta-sa-vu1async3.
- Strata: UI shows no API key/token (only ports 47831 app / 18500 model server). Local API needs a key the app doesn't expose -> integration PARKED, nothing installed or changed.

### 12-09 Strata hybrid worker LIVE + VBlank lag merged
- Strata API = desktop app server 127.0.0.1:18500 (key in user env STRATA_API_KEY). Tested: models OK, chat 7 s, tool call 16 s correct.
- Aider installed isolated (uv tool). Runner: Tools\strata\Run-StrataAider.ps1 (only gta-sa-local-* branches, per-process endpoint). Tasks: Documentation\local-tasks\Tnnn.md.
- Pilot T001 (vehicle keymap unit tests): Strata 276 s, 9.2k in / 2.9k out, diff correct + in scope, test PASS. Found a stale menu_keys test (Space now skips movies) -> fixed by Claude. Merged 4f131ab. Keymap tests 12/12 PASS.
- Merged vu1async3 (e059e6c): PS2X_VU1_ASYNC_VBLANK=lag (shadow display regs, worker <=1 frame behind). Tool: a1+lag 1.37x, a2+lag 1.69x vs sync. In-game A/B pending build.

### 12-09 11:00 VBlank-lag A/B (main 4f131ab)
| mode | cutscene vps | heavy | vblank wait |
| a1 | 32-42 | 15 | 69% |  a1+lag | 27-47 | 13-15 | 64% |  a2 | 22-39 | 11-12 | 77% |  a2+lag | 23-45 | 12-13 | 70% |
- Finding: a1 worker 98% busy; a2 stages 43%+55%=98% -> stages serialize (stage 1 waits stage 2 per job). Agent task: real pipelining (branch gta-sa-vu1async4). Lag mode correct (no new black frames) but no gain until then.
- Git note: all commits are in C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp (branch gta-sa-local) + worktrees PS2Recomp-wt\*; the GTA-SAN-ANDREAS folder is NOT a git repo.
- Strata: app closed (18500 down). Setup plan given to user; waiting approval for isolated Aider config file + read-only verify run.

### 12-09 Strata worker VERIFIED (approved setup)
- Endpoint http://127.0.0.1:18500/v1 (Strata desktop model server; load the model in the app first). Model ids: qwen3.8-flash-next-gyro-gyro-s / gyro-gyro-s. Key: user env STRATA_API_KEY (changes when Strata restarts -> user reruns the key script).
- Config: Tools\strata\aider.strata.yml (project-local, passed with --config) + model-metadata.json; runner Tools\strata\Run-StrataAider.ps1 (per-process OPENAI_API_BASE/KEY, gta-sa-local-* branches only, -DryRun = no edits/commits). Aider: %USERPROFILE%\.local\bin\aider.exe (uv tool, isolated). No global Aider config, no Claude Code change.
- Tests: models OK; chat "OK" 6 s; read-only Aider dry run on pc_keymap.cpp: 3/3 correct answers, 122 s, 5.7k in / 0.8k out, HEAD unchanged, no edits; worktree removed. Chat log: Logs\strata_verify_chat_2026-12-09.md.

### ROADMAP (user goal 12-09): gameplay 120 fps / uncapped
1) CPU speed work -> ~30 fps gameplay (async VU1 pipeline, profile EE). 2) GPU GS renderer (D3D11/Vulkan, resolution multiplier, texture cache) -> 60+ fps and 720p-1440p. 3) Frame-rate unlock: remove limiter + SilentPatch-style high-fps fixes in code; cutscenes/minigames auto-lock 30; PC menu option 30/60/120/Unlimited.

### 12-09 NIGHT CHECKPOINT (resume here)
- OpenCode v2.5.0 installed isolated: %USERPROFILE%\.local\opencode\v2.5.0\bin\opencode.exe (official GitHub release, SHA256 = release digest, Authenticode valid "Anomaly Innovations"). Config Tools\strata\opencode-home\opencode\opencode.jsonc (provider strata -> 127.0.0.1:18500/v1, key env STRATA_API_KEY, effort low + variants medium/xhigh, edit/bash = ask, webfetch deny, updates/share off), loaded only by Tools\strata\Run-StrataOpenCode.ps1 (XDG_CONFIG_HOME per process). ~\.config\opencode untouched. Verify: read-only plan agent, 3/3 correct, 126 s, worktree clean, removed. Log Logs\opencode_verify_2026-12-09.txt.
- Strata T002 (low effort): commit e873f3f on gta-sa-local-T002 (600 s). NOT reviewed/merged yet -> review + test tomorrow.
- Claude agent (pipeline fix, branch gta-sa-vu1async4) had not reported at shutdown; check its worktree/branch state first thing.
- Next: 1) review/merge T002, 2) integrate vu1async4 + A/B, 3) async default + keyboard gameplay test, 4) Enter skips cutscenes.

### 12-09 evening checkpoint
- Merged: T002 Strata perf summary (ce741fc, Claude fixed [perf:ee] line), vu1async4 pipeline (9e7b60d). A/B: async2+lag avg 30.6 vps (cutscene 39-46, heavy 14-15) vs async1+lag 29.1; stages now overlap (56%+87%). Image checked (Logs\screens\pipe_a2). GS_THREADS=4: no gain (28.5) -> GS stage cost is per-primitive frontend, needs GPU renderer.
- Launcher default now async=2 + VBLANK lag (Start-GtaSaNative.ps1 -Vu1Async 0 to disable; explicit env wins); new -GsThreads N.
- GitHub (public by user choice): EDINMYERS/gta-sa-native-port, branches project + runtime. Allow-list .gitignore; personal paths redacted.

## AUDIT 12-09 (lead) — corrected status (supersedes the OI table above where they differ)
Method: `git cherry` of every unmerged branch vs gta-sa-local (patch-id), board history, today's runs.
- **Mistake found + fixed:** gta-sa-heap (OI-21) was "ready to merge #6" on 12-01 but never merged. Merged 88450fa + glue margin 0x80000->0x10000. Verified: layout low pools, arena 0x1746000 (+1.42 MB, 59 KB short of PS2), 5-min run clean.
- 22 of 25 "unmerged" branches are already in main by patch-id (merged via rebase/cherry-pick). Remaining: recompchunks (deferred on purpose: needs full regen), eecolor harness (NOT to merge: contains ~7k lines of recompiled game code; main repo is public).
- Never started (empty worktrees at 7e2405c): gsgpu, settings, usertracks.

| OI | status now | evidence |
|---|---|---|
| 01 main loop speed | fixed (boot->gameplay, 12-60 vps) | runs 12-09 |
| 02 missing-target | fixed in practice | 23-min run 0 missing |
| 03/04 fread/libm stubs | merged (stubs) | no errors in long runs |
| 05/12/15/16 stubs | merged (stubs2) | |
| 06 DMA/VIF | merged (dma) | |
| 07 VU0 budget | needs test | |
| 08 scheduler preempt | open (switchable) | |
| 09 IOP run-ahead | merged (ioptiming/2) | |
| 10 audio underruns | OPEN: ~170 underruns per 3 min while < real time | perf logs 12-09 |
| 11 CD path | merged (cdpath) | |
| 13 IOPAudio slot | needs test | |
| 14 invalid code region | open (cosmetic) | |
| 17 chunked entries | glue fix; recompiler option deferred | |
| 18 VU0 microcode via VIF0 | open | |
| 19 GS features | merged (gsfeat) | |
| 20 SPU2 fx | merged (spu2fx, spu2gauss) | |
| 21 heap | FIXED 12-09 | see above |
| 22 boot movies | fixed (movies, real-time) | |
| 23 sticks + D-pad | merged (input2) | |
| 24 saves | OPEN: save/load never exercised in game | |
| 31 IOP stall | fixed | |
| 32 magenta | fixed (geomcolor) | |
- Tests after audit (main 9f1c9a4, new tree out\build-test): 538 pass / 25 known fail = baseline. The heap merge had broken 2 tests that hard-coded the old stack layout (SetupThread return, callback stack >= 0x1F00000); updated to the new layout.
- Enter skips cutscenes: CCutsceneMgr::ms_running 0x66C7F8 -> menu context (Enter/Space = Cross, Esc = Start); log shows context menu during the intro cutscene. Needs a hands-on check by the user.

### WHAT'S LEFT TO FINISH (12-09)
1. Speed: heavy scenes 12-17 vps (target 60 = full console speed). CPU path is nearly exhausted (async2 +15%, GS threads no gain) -> GPU GS renderer (D3D11/Vulkan) is the main job; also unlocks upscaling and later 60/120 fps.
2. Audio underruns (~170 per 3 min) while below real speed (OI-10); improves with speed.
3. Saves (OI-24): save + load never exercised in game -> user test at a save point (Documents\...\mc0).
4. Image: power-line checker texture; prompts show PS2 buttons (need PC key names).
5. PC features not started: Settings menu, User Tracks (worktrees empty). Done: Documents saves, Exit Game, no memory-card screens, hot-swap input, Void wheels (wiring needs gameplay test).
6. Long keyboard play session (missions, driving) with async=2 default.

### NEXT SESSION START HERE (12-09 19:05)
1. **GPU GS renderer, phase 1 (one Claude agent, branch gta-sa-gsgpu from main 9f1c9a4).** The gsgpu worktree is empty (never started). Scope: `PS2X_GS_BACKEND=gpu` switch, D3D11 (or OpenGL via the existing raylib context) backend fed from the GS stage of vu1async=2; phase 1 = sprites/triangles with flat+gouraud colour, texture upload from GS VRAM (no texture cache yet), alpha blend, ztest, scissor; software path stays default. Validate against the PCSX2 GS dumps (colorfx recorder) + screenshot diff of the airport cutscene. Measure gs_stage_busy (now 87%) and vps (cutscene 39-46, heavy 14-17). Rule: no generated-header changes without a planned full rebuild.
2. User checks: Enter skips a cutscene; save at a safehouse + load (OI-24).
3. PC key names in prompts (GXT button glyphs -> PC keys), power-line checker texture.
4. Strata: give it small routine tasks only (tests/scripts), effort low; it is slow (~10 tok/s).

### 12-09 19:20 PC key prompts: findings (task ready)
- AMERICAN.GXT (PS2) marks pad buttons with glyph tokens: ~X~ Cross 67, ~T~ Triangle 88, ~o~ Circle 43, ~q~ Square 31, ~K~ 36 / ~J~ 32 (shoulders), ~A~ 23, plus a few ~k~. Colour/format tokens (~z~ ~s~ ~r~ ~h~ ~n~ ~y~ ~w~ ~b~) are not buttons.
- Plan: hook the PS2 CFont token parser (find it: the code that compares the char after '~' against 'X','T','o','q','K','J'...), and when PC keys are on (pcKeysEnabled) print the PC key name instead of the glyph, chosen by the current GameContext with the same table as pc_keymap (Cross: on foot Space, vehicle W; Triangle: F/Enter; Circle: on foot LMB/fire, vehicle LAlt; Square: on foot LShift jump, vehicle S...). Verify each against the PC GXT wording (~k~~PED_SPRINT~ etc.). Glue-only (new gta_sa_prompts.inc), no runtime header change.
- 19:20: GPU renderer phase 1 agent running on gta-sa-gsgpu2 (worktree PS2Recomp-wt\gsgpu2).

### 12-09 19:35 user play session (log 19-12-43, 10+ min, keyboard + PS4 DualShock 4 over USB)
- User: "looks perfect almost with no visual bugs"; flaws = low fps + choppy audio.
- vps: street 12-18, interiors/cutscenes 30-35, menu 60. audio_rate 17-21k/s vs 48k needed -> 385 underruns: audio cuts are a direct consequence of guest speed (SPU2 output tracks guest time). Fix = speed (GPU renderer); time-stretch stopgap rejected.
- Errors: 0 crashes / 0 missing targets / 0 heap errors. sceCdSearchFile \AUDIO\SFX\*03.PAK not found = benign (game counts the 01/02 duplicate copies). OI-14 invalid code region x8 (cosmetic), OI-13 IOPAudio slot busy x2.
- PS4 controller: detected (Windows "Wireless Controller"), plays with PS2 layout via raylib/GLFW; no rumble unless DS4Windows (XInput). Hot-swap ok.

### 12-09 20:00 GPU renderer phase 1 merged (32c54e8), NOT yet tested in game
- Agent report: OpenGL 4.5 backend on its own WGL thread, PS2X_GS_BACKEND=gpu (CPU default, falls back if GL fails). Replay vs CPU: airport 43.1 dB / lsdusk 46.7 dB worst frame (0.01-0.02% px off >16); ms/frame CPU->GPU airport 306->30, lsdusk 380->21. Tests 538/25. Gaps: mipmaps, As>128 clamp, frame/Z sharing, Z32 24-bit, VRAM download each frame for present, no upscaling/texture cache.
- gta_sa_native rebuild was in progress at shutdown (CMakeLists change -> reconfigure; may recompile a lot). NEXT: finish build, run Start-GtaSaNative.ps1 with $env:PS2X_GS_BACKEND='gpu' (+PS2X_GTA_PLAY_MOVIES=0, PS2X_EE_PROFILE=1), compare vps/audio_rate vs CPU baseline (16-min session 19-12-43: avg 19.5, street 13-18, 1254 underruns), screenshots.

### 12-10 10:30 GPU renderer in game + VU1 is the new bottleneck
- GPU backend (main 32c54e8) in game: OpenGL 4.5 on RX 6900 XT; Grove Street gameplay 30-31 vps (CPU backend 13-18); image correct (gameplay + intro cutscene); no new errors. gs_stage_busy 87% -> 12%. Launcher now defaults to -GsBackend gpu (cpu = old software renderer).
- New bottleneck: VU1 worker 94% busy (avg ~58 us/program). Intro cutscene AOT stats: aot 72% / trace 27.5%, 1510 variants missed (table 523, airport only) -> regenerate AOT coverage.
- /arch:AVX2 for VU1 sources: TRIED AND REVERTED. Colours broke (saturated yellow/red, missing geometry) and it was slower (~21 vps). Never build VU code with AVX2/FMA.
- Agent rwpipe (branch gta-sa-rwpipe): profile VU1 programs, identify RenderWare pipelines, AOT coverage from capture Logs\vu1cap_gameplay (intro cutscene, 3000 records), native bit-exact fast paths behind PS2X_VU1_HLE=1.
- Queue after it: GPU phase 2 (present from GPU, resolution multiplier, texture cache). PC key prompts: follow the 2005 PC american.gxt wording; do last (user).

### 12-10 18:40 user-reported regressions FIXED
- PINK SCREEN in boot/intro movies: caused by PS2X_VU1_ASYNC_VBLANK=lag (made default 12-09). The lag shadow display path never captured a frame during the movies (both GPU and CPU backends pink; async=0 fine; async=2 WITHOUT lag fine, movies verified by screenshot). Launcher no longer sets lag. Cost ~5-10% in gameplay. Lesson: every default change must be tested WITH movies on (PS2X_GTA_PLAY_MOVIES unset) as the user runs it.
- CONTROLS stuck in menu map (F did not enter vehicles, clicks punched, mouse not driving camera): caused by the 12-09 cutscene->menu context (CCutsceneMgr::ms_running 0x66C7F8 stays set in gameplay after the intro). Removed; Space (= Cross on foot) still skips cutscenes. Context log now prints userPause/codePause/cutscene.
- "Aim inverted": reported while the context was stuck on menu; no default inversion added. F3 toggles mouse Y.
- 20-min stability run (GPU + audio stretch): 16 min observed, memory flat 450-495 MB, no leak.

### 12-10 19:45 scripted play tests (PS2X_PAD_SCRIPT, new)
- Two routes + 13-min soak (sprint/jump/punch/camera loop). Movies, HUD, pause/map, on-foot controls, context switches OK.
- Soak: no crash, memory 373 -> 466 MB (peak 512), no leak. Black frames only in boot/loading (first ~60 s, dispfbp=0), none in gameplay.
- VU1 budget cut-offs ~1.3-5/s in gameplay; entry pc mostly 0x0, exits 0x440/0x630/0x700/0xa10/0x1070; repro offline in Logs\vu1cap_gameplay (pc=0xc00). Assigned to the VU1 agent.
- Speed numbers invalid while the agent compiles (CPU 74%): 21-23 vps no screenshots, 15-19 with PS2X_SCREENSHOT_EVERY=2. Re-measure with the CPU free.
- Release plan draft: Documentation\RELEASE-PLAN_2026-12-10.md.

### 12-11 session
- VU1 agent work merged (f63d5f3): budget 65536 -> 4M cycles (PS2X_VU1_BUDGET). In game 11 min incl. first mission: 0 VU1 cut-offs (was ~5/s). HLE framework merged, off by default.
- Speed measured with CPU free: 17-30 vps in streets (downtown bike ~17). Main gap remains speed.
- Saves (OI-24) still untested: no SA save on PCSX2 cards; the first mission's bike chase is impractical to drive by screenshot at 37% speed. Retest once faster or by the user.
- Cutscene skip: Space skipped the intro but not the "Big Smoke" mission cutscene (two 0.6-0.8 s holds). To check.
- PC key prompts WIP: Tools\gxt\New-PcKeysGxt.ps1 builds TEXT\AMERICAN_PCKEYS.GXT from the PS2 GXT + the installed PC 2005 american.gxt (317 prompts, ~k~ written out as PC keys). Runtime PS2X_VFS_REDIRECT (VFS, EE CD stub, IOP cdvd). The first two hooks never fired (the game reads text via IOP cdvd); the IOP hook is built, test pending. Launcher: -PcPrompts (opt-in until verified).
- AOT v3 (aot_v3.sh in rwpipe worktree) was started; check its output (vu1aot_v3, replay bit-exact + gameplay no crash) before using it in the game.
- Agent running: native skinned/ped VU1 pipeline (worktree PS2Recomp-wt\skinhle, branch gta-sa-skinhle), report Analysis\agent-reports\skinhle_2026-12-11.md.

- NEXT SESSION (user, 12-11): start with a full project audit (fails, unnoticed issues, best-port strategies) -> Analysis\AUDIT_<date>.md, then fix by player impact.


### 12-12 audit + skin HLE default
- Audit: Analysis\AUDIT_2026-12-12.md (local). PCSX2 patches for our exact ELF (v3.00, CRC 2C6BE434) found: 60 FPS flag, PC look (no colour filter / ghosting), widescreen (code patches -> need hooks in a recompiled port).
- skinhle merged; launcher default PS2X_VU1_HLE=1. Movies-on bike route: gameplay 23 -> 28 vps (+20%), 88k native runs, 0 rollbacks, image identical.
- Launcher paths relative to the script.

- 12-12 PC prompts DONE (default): IOP folder-disc redirect, GXT padded to the original size, 480 prompts (every PS2 text whose PC 2005 version uses keys, incl. 'left analog stick' wording). In game: 'Use W, S, A and D to move Carl.', 'To pedal hold down W.'. Movies-on default run clean. -Ps2Prompts keeps PS2 buttons.

- 12-12 widescreen: SA PS2 'Widescreen' (Display menu, 0x7004EF) is a LETTERBOX (bars rows 0-43 / 404-447). The window now follows it: bars cropped, inner 640x360 shown at its true shape (~1.66:1), nothing stretched. PS2X_GTA_WIDESCREEN=1/0 forces it; PS2X_ASPECT still overrides. Not yet seen in the real window (screenshots are the game buffer) -> user check. True anamorphic 16:9 + HUD fix = PCSX2 v3.00 code patches -> hooks, later.
- 12-12 profile (soak route, HLE on): 15-33 vps; VU1 worker 88% busy, 59 us/program, EE waits ~50% at vblank -> VU1 still the bottleneck. Agent vu1hle2 started (skin clipper, pipelines 58194d09/987a390f/286af1f8, worldA).

- 12-12 vu1hle2 merged (skin clipper + building 58194d09 no-clip path; bit-exact 3 captures; replay gameplay 98.5 -> 47.0 us/program). In game, movies on: bike 26.0 -> 31.9 vps, soak 23.4 -> 30.7 vps (HLE 0 vs 1), 0 errors, 0 rollbacks, image correct. Next: 58194d09/987a390f clip path (~18%), 286af1f8 (18.2%), worldA.

- 12-12 vu1hle3 merged (building clip path, litFX 286af1f8; bit-exact; replay gameplay 47.0 -> 31.9 us/program). In game movies on: bike 31.5, soak 31.2 avg / min 22.4 -> 25.6, 0 errors. Both routes plateau ~31 vps -> next limit is not VU1. EE sampler (PS2X_EE_SAMPLER=1, gta_sa_sampler.cpp) added to find it.
- Build paths relative (CMakeLists, Generate-NativeGlue).

