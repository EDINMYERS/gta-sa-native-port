# Speed work, 2026-12-15

Goal: gameplay at PCSX2 parity (about 30 game fps), then the 60 FPS option. Clean baseline: 22.6 game fps
(17:22 run, 240 s movies-on soak, with PS2X_EE_PROFILE on, which itself costs speed).

## Measurement notes

- Runs taken while another game (Red Dead Redemption, about 36% CPU) or a compile was running are not usable:
  14-17 fps tonight, 8-16 fps in the morning. That includes the "1x resolution slowdown" (17.5 fps).
- The [pacing] game_fps meter is always on; PS2X_EE_PROFILE is not needed and inflates the cost of the runtime.

## Where the time goes

- EE thread (game code): ee_cpu about 94%, guest code about 53% of samples, spread thin (top function 4.8%).
  Every guest load and store goes through Ps2IsSpecialAddress plus a fast RAM read, inlined into each generated function.
- VU1 worker: after the FMAC shortcut (c158a43), fmacExactPath went from 23.4% to 1.5%. What is left is the
  trace engine's dispatch (about 46%) and the FMAC ops themselves (about 28%). VU1 is not the bottleneck.
- Sampler caveat: per-function attribution is wrong for tiny stubs (0x54A7A8, sceDmaRecv, is never called).

## Audio dips = one GPU-bound scene

All audio underruns of the clean runs fall in one window about 155 s into the soak (vsync 9250-9500):
gs_stage_busy 95-98%, gif 80-95%, ee_cpu 23%, guest_vps falls to about 20, audio_rate to about 17 kHz.
The game slows to a third of real time while the GS stage is saturated, so the audio runs dry. Elsewhere the
audio is fine (0 underruns in the 21:28 run). Suspect: feedback draws (texture = the frame being drawn), which record
one RtFlush (compute pass plus full barrier) per primitive. To confirm: PS2X_GS_GPU_STATS=1 prints the backend's
per-second counts (prims, draws, kicks, rt_flush, rt_load, clut, pages up/down) every 5 s.

## Changes written (all meant to be bit-exact)

| Change | Where | Rebuild |
|---|---|---|
| Skip the GIF_STAT FQC map lookup on each dispatch unless something set FQC | ps2_memory.cpp | quick |
| Skip VolumeSweep::tick calls for voices that do not sweep | iop_spu2.cpp | quick |
| PS2X_GS_GPU_STATS log line (adds feedback_flush / feedback_skip per second) | gs_gpu_backend.cpp | quick |
| PS2X_GS_GPU_FEEDBACK_SKIP=1 (off by default): skip a feedback primitive's frame write-back when its texels, conservatively bounded, miss everything drawn since the last one; the primitive then joins the previous draw | gs_gpu_backend.cpp | quick |
| Ps2IsSpecialAddress: one compare for addresses below PS2_IO_BASE | ps2_address.h | full (~1 h) |
| RAM-wrap paths of Ps2FastRead/Write moved out of line (no byte buffers or stack cookies in generated code) | ps2_runtime_macros.h | full (~1 h) |
| GTA_TEST_HOOKS CMake option (OFF compiles the autopilot out of release builds) | gta_sa_pcinput.inc, CMakeLists.txt | quick |
| PS2X_GTA_60FPS=1: byte 0x66804C 2 to 1 (the PCSX2 pnach, cutscenes included; 0x66C7F8 cannot detect cutscenes, it stays set after the intro) | gta_sa_pcinput.inc | quick |

The two header changes are saved as RESEARCH\Tools\PS2Recomp-patches\header_speedups_2026-12-15.patch and are applied
by the overnight build only once the PC is free.

## Resolution feature (PS2X_GS_SCALE)

Still reverted (adda25d), at the user's request. Code review: at scale 1 every new path is gated on scale > 1,
so 1x should cost nothing; the measured slowdown was taken with RDR running. Re-measure 1x cleanly before
proposing it again.

## Other changes written the same night (not compiled yet)

| Change | Where | Check needed |
|---|---|---|
| settings.ini (MouseSensitivity, InvertMouseY, Fps60, Widescreen, Fullscreen, NoColorFilter, NoGhosting) | Start-GtaSaNative.ps1 | parsing unit-tested; in-game check |
| F11 borderless fullscreen, PS2X_FULLSCREEN=1 at start | ps2_runtime.cpp | in-game check |
| PS2X_GTA_NO_GHOSTING=1 (pnach "Remove Ghosting Effects" data writes) | gta_sa_pcinput.inc | visual check |
| Tap latch (audit A4): a key seen down on any host frame reaches the next game pad read; dropped after > 250 ms without reads; PS2X_PAD_TAP_LATCH=0 off | ps2_pad.cpp | cutscene skip with a short tap |
| [gta_sa:cutscene] log of ms_running / widescreen bars changes | gta_sa_pcinput.inc | read in the next run that plays a cutscene |
| Regen-Diff.ps1, Run-AB.ps1 paths relative to the script (audit B2) | Builds/native | parse-checked |

## A7 power lines: GPU mipmaps (patch, not applied)

Cause (from code, not yet confirmed on a frame): the GPU renderer (the default) samples only texture level 0 and
ignores TEX1 LOD. The CPU renderer does the full GS rules (LCM/K/L, MMAG/MMIN, MIPTBP1/2, MTBA). Thin far
geometry like the wires then reads isolated texels of the full-size alpha texture: dotted/checkered lines.
PCSX2 draws them with the small levels, so they stay continuous.

Patch `RESEARCH\Tools\PS2Recomp-patches\gs_gpu_mipmap_2026-12-15.patch` (gs_gpu_backend.cpp, gs_gpu_shaders.inl),
kept out of the tree so tonight's build is not at risk:
- `PS2X_GS_GPU_MIPMAP=1` turns it on; off, the output is unchanged (every new path checks the switch; the
  sprite/UV vertices now carry Q in a slot the shader reads only for LOD).
- Draw parameters grow 64 -> 96 bytes: LOD control, K, levels 1-6 (tbp | tbw << 14).
- Shader: `sampleTextureLod` = GSCpuBackend::TextureLod + SampleTextureLod (nearest/linear mipmap, mag/min filter).
- Batch key includes TEX1 and MIPTBP1/2 while LOD is on; texture page tracking covers the levels (render-target
  feedback); the feedback skip is disabled for mipmapped draws.
Test: apply, incremental build (no header change), a sky shot with wires A/B against PCSX2, and fps (up to 2x
texel fetches for LINEAR_MIPMAP_LINEAR draws).

## Night run 2026-12-16 (after the full rebuild with header_speedups)

| Run | errors | game fps (avg) | audio underruns / 240 s | pink | notes |
|---|---|---|---|---|---|
| base (header patch) | 0 | 22.9 (was 22.6) | 9 | 0 | build 53 min, clean |
| fbskip (`PS2X_GS_GPU_FEEDBACK_SKIP=1`) | 0 | 21.3 | 10 | 0 | **feedback_skip=0 all run**: SA's feedback draws always overlap the dirty area. Dead end; leave it off. |
| mip (`PS2X_GS_GPU_MIPMAP=1`) | 0 | 23.1 | 7 | 0 | no shader errors; patch kept in the tree, off by default |

- Header patch: safe, no measurable speed change (within noise).
- The slow windows sit at host_fps ~9 on screen: that is where the real speed problem is.
- Mip: sheets `Logs\compare_base_vs_mip_*.png`. Load screens identical (0%), cutscene 3-4% (timing).
  Gameplay frames can't be pixel-compared (the scripted walk drifts), but they show no pink, no broken
  textures, and distant power lines/buildings draw normally. Next: a hand-placed A/B at one spot, then default on.

## Profile 2026-12-16 (sampler, soak20 route, movies on, after the night rebuild)

Game thread (`PS2X_EE_SAMPLER=1`, 20 reports): guest code 36%, runtime 30%, system/waits 34%.
- 14% of the thread sleeps in `processDueDeadlines` (pace): the guest reached the next VBlank's cycle before its
  host time. Either the 30 fps gate waiting (normal) or a busy frame held to the counted cycles; the
  `PS2X_EE_CYCLE_RATE` A/B (below) tells which. Cycle counting is coarse: every loop back-edge counts 32 cycles.
- Runtime half: `checkpointDue` 19.5% + `advanceGuestCycles` 9.2% of runtime samples (~9% of the thread),
  `Ps2IsSpecialAddress` 12.9% (one out-of-line copy), `log_entry/log_exit` 4.3% (every generated function enters and
  leaves the call tracer even when it is off), `__security_check_cookie` 5.8%.
- System half besides the pace wait: `operator new` ~3% (scheduler `due` vectors, DMAC causes, snapshots), a vector
  range insert ~3.6%, `ps2vif1async::onVBlank` 2.8% and `Worker::sync` 1.6% (waits for the VU1 worker).
- GS thread ("GIF-GS async"): 86% idle in `Worker::run`; not the gameplay bottleneck.
- Generated code: 995 large functions keep 156k memory-access lambdas out of line (MSVC inline budget), but only
  one of the 15 hottest game functions is among them (0.7% of samples): a forced-inline rebuild is not worth an
  hour now.
- Cutscene window (~9 fps on screen): GPU-bound, double feedback write-back (research agent). Fixed 12-16:
  feedback writes back only the overlapped target; CLUT loads use the storage barrier.

## A/B 2026-12-16 15:17-15:41 (same build, same session, soak20 first 4 min, movies on)

| Run | game fps | frames >50 ms per 5 s | audio dips | errors / pink |
|---|---|---|---|---|
| base (feedback min + CLUT storage barrier, both default on) | **24.5** | **21.0** | **1** | 0 / 0 |
| fbmin0 (`PS2X_GS_GPU_FEEDBACK_MIN=0`, `PS2X_GS_GPU_CLUT_FULL_BARRIER=1`: old path) | 21.3 | 39.4 | 10 | 0 / 0 |
| nots (`PS2X_EE_NO_TIMESLICE=1`) | 23.1 | 25.2 | 1 | 0 / 0 |
| oc300 (`PS2X_EE_CYCLE_RATE=300`) | 23.3 | 18.3 | 1 | 0 / 0 |
| fps60 (`PS2X_GTA_60FPS=1`) | 21.8 | 38.6 | 12 | 0 / 0 |

- The GPU fixes: +15% game fps, half the slow frames, audio dips 10 -> 1. The cutscene window: worst 8.3 -> 10.7 fps
  on screen and shorter; rt_flush 170k/s -> 104k/s (one write-back per feedback draw instead of two). That window
  is still the slowest spot: ~100k feedback draws/s, each a write-back + barrier. Next step there: sample the render
  target directly for feedback draws (PCSX2-style texture barrier) instead of the VRAM round trip.
- Time-slicing off: no gain (OI-08 closed, keep the default).
- Overclock: no clear gain, so the 14% pace sleep is the game's 30 fps gate waiting, not work held back. What is
  left is host CPU work on the game thread.
- 60 FPS mode costs more than it gains on this PC (more work per second, more dips): keep it off by default.

## Build time note 2026-12-16
- The full rebuild of 15:47 compiled the 17 VU1 AOT sources (`vu1aot_*.cpp`, per-file `/fp:precise`) in one
  `cl.exe` without `/MP`: one after another, 3:57-4:27 PM (30 min). The ps2_runtime target has no `/MP`.
  Next full rebuild: `target_compile_options(ps2_runtime PRIVATE /MP)` (MSVC) in Builds/native/CMakeLists.txt
  after `add_subdirectory`, so they compile side by side (~25 min saved on a full rebuild and in Build-FromIso
  step 12). Not done now: changing the target's options recompiles the whole runtime on the next quick build.
