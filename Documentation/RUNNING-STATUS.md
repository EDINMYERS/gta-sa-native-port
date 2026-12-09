# GTA San Andreas native port: running status

_This is the current status page and replaces older status notes. Last updated 2026-11-28 (22:10)._

## Playability gate (not met)
"Playable" requires all of these, none of which have happened yet:
- reaches gameplay
- basic controls work
- graphics and audio work
- runs for 10 minutes or more without crashing

## Where boot gets to (observed in launch logs)
| Run (log) | Build | Furthest point reached | Stopped at |
|---|---|---|---|
| `gta_sa_native_2026-11-28_12-07-52` | No library stubs | Window opens, audio device initialises, guest vsync 60/s, first SIF register/DMA calls | `sceSifInitRpc`/`BindRpc` spin (pc `0x53F5B8`), the predicted hang without stubs |
| `gta_sa_native_2026-11-28_14-46-33` | 265 library stubs + ioman host wiring | `[SifInitRpc] Initialized` | CD library S-command pre-check bind loop on SID `0x80000593` (pc `0x51D740` in `_sceCd_scmd_prechk`) |
| `gta_sa_native_2026-11-28_14-54-13` | + 6 libcdvd handlers | **All 8 IRX load and run** (SIO2MAN, PADMAN, LIBSD, SDRDRV "SDR driver version 4.0.1", MCMAN, MCSERV, CDSTREAM with its RPC and streaming threads, IOPAUDIO). **First code overlay loaded by the game itself** ("Loading code overlay mc.nm", via sceOpen/sceLseek/sceRead/sceClose and the ctor table) | Call into the overlay window at `0x890060` (`j 0x3D7A80` thunk in MC.NM) that had no recompiled entry |

## Current blocker and the fix in progress
- **Blocker:** the main ELF and the overlays call overlay-window addresses that Ghidra never marked as functions, such as tail-jump thunks and frameless leaf functions.
- **Fix:**
  1. Collected all **605** call targets into the window (`Analysis\PS2Recomp\overlay-window-call-targets.txt`).
  2. Added each one to every overlay whose code range covers it.
  3. Recompiled all 8 overlays → `Recompiled\overlays-v2_2026-11-28`. All exit 0, **0 unhandled instructions**. MC now has `0x890060` and `0x890070`.
- **Build restructure:** each overlay file is now built alone, with its own header force-included (`/FI`), outside unity batches and the PCH. The shared header is the main one only. Future overlay fixes won't force a full rebuild.
- **In progress:** a full rebuild (`Logs\native-build-v2_2026-11-28.txt`).

## Completed work (newest first)
- Native glue for the libcdvd EE handlers: `Builds\native\gta_sa_libcdvd_fixes.inc`, binding `sceCdReadDvdDualInfo`, `sceCdDiskReady_old`, `sceCdPowerOff` and `_sceCdSetTimeout`, plus pre-check safety nets that log and return 0.
- IOP: ioman file API (agent-written; I verified it compiles and fixed the missing host wiring in `iop_emulator.cpp`); cdvdman ordinals 14/83/84; `cdrom1:` alias.
- ps2_analyzer built (user-approved nlohmann/json download); 213 library stubs + 292 entry points identified; main recompiled with 266 stubs (`Recompiled\main-ovl-stubs_2026-11-28`).
- Runtime overlay window (`configureOverlayWindow` / `registerOverlayTable` / `lookupOverlayFunction`); MSVC attribute shims; 86 overlay-called main entry points.
- Run folder `Runtime\run_2026-11-28` (299 files, 0 hash mismatches).

## Changed files
- **PS2Recomp checkout** (uncommitted; patches in `Documentation\`):
  - `ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp`, `ps2_gs_memory.cpp`: MSVC shims (`ps2recomp-msvc-gs-attributes.patch`)
  - `ps2xRuntime/include/ps2_runtime.h`, `src/lib/ps2_runtime.cpp`: overlay window (`ps2recomp-overlay-window.patch`)
  - `ps2xIOP/src/ps2_path.cpp`, `src/emulator/imports/iop_cdvd.cpp`: `ps2recomp-iop-cdrom1-dualinfo.patch`
  - `ps2xIOP/src/emulator/imports/iop_ioman.cpp/.h`, `src/emulator/iop_emulator.cpp`: ioman file API. **Patch still to be saved.**
- **Project:**
  - `Builds\native\CMakeLists.txt`, `Generate-NativeGlue.ps1`, `gta_sa_libcdvd_fixes.inc`, `generated\*`, `Start-GtaSaNative.ps1`
  - `Builds\overlay-wrap\New-OverlayElf.ps1`
  - `Analysis\PS2Recomp\*` (configs, CSVs, analyzer output)

## Agents
| Work | Owner (files it may write) | State |
|---|---|---|
| Controls / save guide | `Documentation\how-to-play-native_2026-11-28.md` | Done. Findings: Esc = Circle but also raylib's quit key, which closes the game instantly; L3/R3 have no keyboard key; saves go in `run\mc0` |
| Graphics GS/VU1 audit | `Analysis\graphics-gs-vu1-audit_2026-11-28.md` | Done. VU1 is a real interpreter (all opcodes; XGKICK→PATH1 works); the GS supports all primitives and the formats GTA uses. Missing: mipmaps/LOD, dithering, COLCLAMP wrap, AA. **Crash risk:** the runtime stubs sceDmaPause/Watch/Recv/RecvI throw. **Fixed in project glue** (`gta_sa_libcdvd_fixes.inc`: Pause/Watch become logged no-ops, Recv/RecvI → sceDmaRecvN). Expected performance (unmeasured): low fps in the city because VU1 runs on the game thread; try `PS2X_GS_THREADS=6..8`. |
| Audio path audit | `Analysis\audio-path-audit_2026-11-28.md` | Done. The real LIBSD drives an emulated SPU2 (DMA 4/7 + AutoDMA) → 48 kHz → raylib. **No missing imports** in any of the 8 IRX. Not emulated: reverb, noise, PMON, volume sweeps. Risks: ioman open failures and CD read errors are not logged; a leftover HLE libsd service on SID 0x80000701 may answer RPCs the real SDRDRV should handle. |
| QA review of all local changes | `Analysis\qa-review-local-changes_2026-11-28.md` | Done.<br>**B1 fixed:** `writeGuest32` now refuses non-RDRAM addresses instead of masking them into RDRAM.<br>**Its theory for the 0x890060 miss is likely wrong for that run:** it reviewed the v2 tables, while the 14-54-13 run used the earlier tables, which lacked 0x890060. It also assumed sceOpen/Read are guest code, but they are runtime stubs. If v2 still misses there, add a log of the magic/id read at 0x88E400.<br>Open risks: R3 (ioman path vs IRX-registered devices such as "mc"), R4 (O_RDWR rejected on cdrom). Confirmed correct: ioman/cdvdman ordinals, ELF wrapper, overlay-lookup thread safety, glue tables. |
| SIF RPC audit | — | Stopped by the usage limit; no longer needed, because the runtime run answered it |

## Parallel fix agents (git worktrees; local branches only, nothing pushed)
Base: local branch `gta-sa-local` @ `b77af44` in the PS2Recomp checkout (our local changes, committed locally). Each agent works in its own worktree under `C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp-wt\` and hands back a patch. The lead integrates the patches one at a time.

| Agent / worktree | Owns | Task | State |
|---|---|---|---|
| `iop` (gta-sa-iop) | `iop_ioman.cpp/.h`, `iop_subsystem.cpp` | QA R3 (IRX-registered devices such as "mc"), R4 (O_RDWR on cdrom), open-failure logging, SID 0x80000701 HLE precedence, ~IopIoman | **Integrated** as local commit `4ac6f84` (ps2_iop builds with 0 errors; reviewed; CRLF kept). SID 0x80000701: the real SDRDRV wins once registered, so no change needed. The guest-driver ops layout has not been tested at runtime. |
| `input` (gta-sa-input) | `ps2_pad.cpp` | L3/R3 keys, remove Esc→Circle, keyboard analog, keyboard+pad OR | **Integrated** as local commit `7161a1a` (builds with 0 errors; CRLF kept). L3=F, R3=R; Circle=C only; with no pad, WASD → left stick and arrows → right stick. **Caveat:** these keys also still press the D-pad, so camera movement can trigger radio/gang commands. Proper fix is P3a mouse-look. |
| `diag` (gta-sa-diag) | `ps2_runtime.cpp`, `Kernel/Stubs/CD.cpp` | `SetExitKey(KEY_NULL)`, overlay-miss log (magic/id), CD read-failure logs | **Integrated** as local commit `3814f1d` (ps2_runtime builds with 0 errors; reviewed; CRLF kept). The agent's suspected `continueCdStRead` fall-through is not a bug, because `waitVSync` is `[[noreturn]]` (`ee_scheduler.h:344`). |

## Known issues to fix after boot
- Esc closes the game (raylib exit key). Fix: `SetExitKey(KEY_NULL)` in the runtime, or remap Circle.
- Add logging for ioman open failures (`iop_ioman.cpp`) and CD read errors, so missing SFX or stream files show up. Do this after the v2 build finishes, to avoid editing files it is compiling.
- To check audio once it boots: run with `PS2X_AUDIO_CAPTURE=<file.wav>` and check whether the samples are non-zero.

## Roadmap after boot (user-approved 2026-11-28; current layout kept)
Phase 1 (title screen) comes first. Each later item is tested before moving on.
- **P2a: Internal resolution.** Needs a new GPU (or upscaling) GS backend; the current one is software-only at native resolution. The largest item.
- **P2b: 60 fps without speeding up the game.** Measure first (test plan in `Analysis\modern-features-feasibility_2026-11-28.md`). Then try the `0x66804C` frame-limiter approach, or interpolation as a fallback.
- **P3a: Mouse-look.** Mouse delta → right analog stick in `ps2_pad.cpp`, plus a cursor-lock hotkey.
- **P3b: Post-process shader / ReShade.** Expose the final present cleanly, add a hot-reloadable post pass. Depth export depends on P2a.
- **P3c: `./mods` override.** In the VFS resolve (`PS2Vfs::resolveHostPath`) and the CD search, check `<run>\mods\` first.
- **P4: ImGui settings.** The F1 panel already exists; add a `settings.ini` for resolution, fps/vsync, mouse sensitivity, shader and mod toggles.

## Build note (16:40)
The per-file overlay compile (no PCH) dropped to about 29 files/min, which would have taken about 4 more hours, so I stopped it at 1,930/8,933 overlay files. This stopped the build; it did not clean it. The main target was already done: all 1,529 current unity batches were rebuilt with the 15:22 PCH. The 103 older `unity_1529..1631` objects are leftovers from the previous layout.
Overlays are now 8 OBJECT libraries (`gta_ovl_<X>`), each with its own include path, unity batches of 64 and its own PCH; only `CMakeLists.txt` changed. Rebuild log: `Logs\native-build-v3_2026-11-28.txt`.

## Progress log (evening 2026-11-28)
| Run | Result | Fix applied |
|---|---|---|
| 17-03-20 (v3 build) | Overlay dispatch works (0x890060 runs MC code), then a jump to 0x3D7A80 has no function | Generic **jump-thunk handler**: at load, registers "j X; nop" stubs in main (16 found), e.g. 0x3D7A80 → sceMcInit |
| 19-45-30 | **MC + MPEG overlays load, GS initialised (GsSetCrt), first primitives drawn, intro movie `\MOVIES\VCNTSC.PSS` starts.** Then a null `jr` in CPad::Update (switch table at 0x64D5F0 read as 0) | Diagnosed with a RAM snapshot/diff: `sceMpegCreate` memset 1.87 MB at 0x604540, i.e. over game data |
| (root cause) | CMemoryMgr::Init (0x100250) does `malloc(0x1754B80)` (23.3 MB = all RAM to its stack). The runtime caps its heap at 0x1F00000 (async-callback stacks above), so malloc returned **0** and the whole game heap sat at address 0 | **Heap fix** in the GTA glue: arena request clamped to available (0x15DA000 = 21.9 MB, 512 KB margin) and heapInit told the real size. **Risk:** 1.4 MB less heap than on PS2 |
| 20-1x | Heap at 0x8A5C80, no corruption, no crash; stuck in the intro movie at ~6 guest fps with black frames for 5 min (software IPU/MPEG) | **Boot-movie skip** (`FUN_00245900` → sets gp+0x7A4 = 1; `PS2X_GTA_PLAY_MOVIES=1` restores) |
| 20-2x | **Movies skipped → INIT overlay loads, game display set up (2nd GsSetCrt, frame buffer 0x51400), VIF/VU1 activity, guest 60 fps.** Then a virtual call to 0x391AC0 (pointer-only function) has no code; screen still black | **MAINX**: 381 main-ELF function starts missing from the main build (code sweep + data pointers) recompiled separately (`Recompiled\mainx_2026-11-28`, 0 unhandled) as an object library; the override fills only empty main-table slots. Rebuild in progress |

| 21-0x | MAINX loaded; jal targets still missing | Added the missing `jal` targets to MAINX (now 385 functions) |
| 21-1x | Main stack overwritten by async-callback stacks | **SetupThread fix** in `Kernel/Syscalls/System.cpp` (local commit `951a258`): exclude the main stack range from async-callback stacks |
| 21-20-19 | **"PS2 printf: Into TheGame!!!"**, then a deadlock: the main thread waits in `FUN_00592d10` (loading-screen shutdown) while the loading thread stays paused. The INIT overlay's audio init (`FUN_008a0d70`) pauses the loading screen and resumes it only on success. The IOP log shows `IOPAudio Error: Failed to wait on Load Manager initialisation` | Root cause: IOPAUDIO's module start calls `WaitEventFlag` while its Load Manager thread scans about 60 disc files. ps2xIOP's `waitOutsideThread` gave up after **1 s of IOP time**, mid-scan. **Fix** (`ps2xIOP/src/emulator/iop_emulator.cpp`, uncommitted): give-up window raised to 30 s of IOP time |
| 21-29-04 | **Audio init succeeds** ("Initialised SoundManager"), and the loading screen RESUMEs. Next: the CLOTHES overlay's static constructor at `0x895280` has no code | The CLOTHES and CUTSCENE ctors are in the overlay **.data** section, which the recompiler skips. Fixes: `.data` marked executable in `Extracted\Overlays-ELF\{CLOTHES,CUTSCENE}.elf` (originals kept as `*.bak-noexec`); ctor rows added to the CSVs (backups `*.bak-ctor`); MPEG thunk `0x893A68` split out |
| 21-54-46 | Ctor runs, then tail-jumps to `0x8902B0`, which is not inside any listed function | Coverage sweep of every overlay's .text found 11 code gaps that Ghidra missed (MPEG 8, CLOTHES 2, JPEG 1). Each gap was added as a function (backups `*.bak-gaps`), and MPEG/CLOTHES/JPEG were recompiled. Rebuild in progress |

| 22-12-15 | Past the CLOTHES ctor's first call; then a `jal 0x304AD0` (main ELF) has no function | Swept every overlay byte (including .data code) for j/jal into main that have no function: 5 found (0x1F0000, 0x304AD0, 0x3228F0, 0x3B1050, 0x3B1070), added to MAINX (backup `mainx_functions.csv.bak-ovlcalls`). Rebuild in progress |

| 22-27 → 23-37 | CLOTHES crash (`ra`=0x101F5F4) | Root cause: a **PS2Recomp runtime bug**. `dispatchGuestBranch` treated "callee left pc == its entry" as a normal return, so a recursive call interrupted at its own nested call let the caller resume on the callee's stack frame. Fixed with an explicit guest-unwind flag (`ps2_runtime.cpp`, `EeScheduler.cpp`), committed with the IOP wait fix as `d407080` on `gta-sa-local` |
| 23-37-40 / 11-29 | **0 missing functions.** clothes.nm and cutscene.nm load; the user sees the airport intro loading screen. Then the guest slows to about 1 vsync/s and the screen freezes | Main thread spins in `CAnimBlendNode::NextKeyFrame` (0x105E30; named from the PC 1.0 mapping). Node at scratchpad 0x70000530 holds garbage (sequence 0x3D3FAC66, frames 0), so a looped animation never runs out of time. Scratchpad is guarded by a semaphore at gp+0xA8, used by CLOTHES (octree pool 0x70000400-0x70004000) and the loading-screen thread. Agent is mapping all scratchpad users (`Analysis\scratchpad-users_2026-11-29.md`) |

| 11-29 09:12 | **Airport freeze fixed:** a runtime bug in scratchpad DMA. toSPR ignored TTE, and fromSPR destination chain was missing (`1bedc6d`). The guest is back to 60 vps. Next: missing pointer-only stub 0x4BFBB0 | Pointer sweep of main and overlay data: 11 functions added to MAINX |
| 11-29 13:4x | **No missing functions. The game reaches its main loop:** samples in `CGame::Process` 0x2433D0 (0x243628) and `CWorld::Process` 0x283810 (0x283A28). It is very slow, about 1 guest vsync/s | GS thread about 72% busy (about 26 Mpx/s, about 4,300 tristrips per guest frame), not saturated. The hot main-thread code is around 0x34D1B8-0x34DF20 (unnamed). The coordinator agent is investigating. Also merged: mc0 in Documents (`0f6d98f`), audio declick (`0391a7d`), IOP Kprintf formatting (`871157a`), env-gated profilers (`719d647`), chunk-alias tables (generator) |

Known minor issue: audio crackles for a moment at start (underruns while boot runs slowly).

PC 1.0 vs PS2 address mapping (CTimer, weapons, menu, saves, flags): `Analysis\pc10-vs-ps2-mapping_2026-11-28.md`.

Post-playable work is planned in `Documentation\pc-features-plan_2026-11-28.md`. That includes the user-supplied Void Weapon Wheel and Void Radio Wheel mods (in the Downloads data folder, read-only), to be adapted once the game is playable.

## Next action
Finish the rebuild → launch → read the next blocker. Commit the ps2xIOP wait fix to `gta-sa-local` once a run confirms it.
