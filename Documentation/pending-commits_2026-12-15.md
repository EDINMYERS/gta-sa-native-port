# Pending commits (drafted 2026-12-15, not committed)

Commit only after the night results (base / fbskip / mip) and the user's OK. Author:
`-c user.name=gta-port-lab -c user.email=gta-port-lab@localhost`. Push only with the user's OK, from the Terminal
panel with `$env:GCM_INTERACTIVE='never'`. Privacy scan 12-15: no personal data in any pending file; no game data
(the function maps hold addresses and names only, see release-builder-plan).

The night job also applies two patches to the runtime tree (header speedups, and the mipmap patch unless it was
reverted): check `git status` before committing and include them only if their runs were clean.

## Runtime (PS2Recomp branch gta-sa-local, pushed as `runtime`)

```
Speed, input and graphics: GIF FQC, SPU2 sweep skip, F11, tap latch, mipmaps, conditional patches

- ps2_memory: clear GIF_STAT FQC in advanceEeTimers only after GIF DMA or a GIF_CTRL write could set it.
- iop_spu2: tick volume sweeps only while sweeping (tick() returned at once otherwise).
- gs_gpu_backend: PS2X_GS_GPU_STATS=1 prints per-second draw/flush/upload counts; PS2X_GS_GPU_FEEDBACK_SKIP=1
  skips the render-target flush when a feedback draw only reads clean texels (off by default).
- ps2_runtime: F11 toggles borderless fullscreen; PS2X_FULLSCREEN=1 starts in it.
- ps2_pad: key taps shorter than a game frame are latched until the next pad read (PS2X_PAD_TAP_LATCH=0 off),
  so a quick Space tap skips cutscenes.
- header speedups: ps2_address.h special-address early out, out-of-line wrap load/store templates.
- gs_gpu: TEX1 LOD and mipmap levels in the GPU renderer, same rules as the CPU renderer
  (on by default, PS2X_GS_GPU_MIPMAP=0 off).
- ps2xRecomp: [patches].conditional = runtime-switchable patches (both versions emitted, picked by
  g_ps2xCondPatchMask; control-flow instructions refused). ps2_runtime: the mask (PS2X_COND_PATCH_MASK).
- ps2_runtime: a widescreen game frame with no letterbox bars is shown whole at 16:9 (anamorphic patch).
- gs_gpu_backend (12-16): a feedback draw writes back only the target(s) its texture overlaps
  (PS2X_GS_GPU_FEEDBACK_MIN=0: both, as before); the CLUT load uses the shader-storage barrier, not a full one
  (PS2X_GS_GPU_CLUT_FULL_BARRIER=1: full). Both bit-exact.
- EeScheduler (12-16): PS2X_EE_CYCLE_RATE=<percent> (100..1000, default 100), the PCSX2 EE cycle rate overclock;
  checkpointDue reads its switches from file-level constants (no thread-safe-init check per back-edge).
- ps2_memory (12-16): an empty code region (start == end) is skipped without a log line (OI-14).
- ps2xTest (12-16): the DMAC stall test writes D_STADR at 0x1000E060 like the runtime (OI-06).
- General speedups (12-16, full rebuild): PS_LOG_ENTRY compiles to nothing unless PS2X_CALL_TRACE=1 (the
  call tracer cost an enter/exit hook in every generated function); RUNTIME_LOG ends every line with a newline;
  the EE event queue is a reused vector (no allocation per posted event); the DMA chain buffer reserves the
  last chain's size.
- gs_gpu_backend (12-16): g_ps2xGpuMipmap (mipmaps on/off at run time, PS2X_GS_GPU_MIPMAP=0 starts off).
- ps2_runtime (12-16): g_ps2xFullscreen (wanted fullscreen state; F11 flips it, game glue may set it) and
  g_ps2xAntiAlias (FXAA in the window scaling draw, off by default, PS2X_AA=1 starts on).
- ps2_pad / input_manager.h (12-16): popTypedLetter (typed A-Z / 0-9 queue from raylib's key queue, filled on
  the main thread), for typed cheats.

Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>
```

## Project (branch `project`)

```
Bring-your-own-ISO builder, player settings, controls page, 60 FPS and no-ghosting options

- Tools/builder/Build-FromIso.ps1: 12 steps from the player's own ISO to the exe (tools and disc checks,
  extraction, overlay ELFs, recompiler configs, recompile, glue, compile, PC prompts, optional VU1 AOT).
- Tools: Expand-Ps2Iso (ISO 9660 reader, no mounting), New-OverlayElf (moved from Builds/overlay-wrap),
  Set-ElfDataExecutable (the CLOTHES/CUTSCENE .data fix), New-ShotCompare (screenshot A/B sheets).
- Builds/config: recompiler templates and function maps (addresses and names only).
- CMakeLists: GTA_TEST_HOOKS option (OFF = no autopilot); FetchContent offline only when sources exist.
- Launcher: settings.ini (mouse, invert Y, 60 FPS, widescreen, fullscreen, no colour filter, no ghosting).
- Glue: PS2X_GTA_60FPS, PS2X_GTA_NO_GHOSTING, cutscene flag log; autopilot behind GTA_TEST_HOOKS.
- Widescreen HUD follows the in-game Widescreen option: Tools/New-ConditionalPatches.ps1 turns the PCSX2
  widescreen pnach into Builds/config/widescreen.conditional.toml (60 code words) and
  Builds/native/gta_sa_widescreen_data.inc (7 data values); PS2X_GTA_WIDESCREEN_HUD=0 keeps the stock HUD.
  Tested 12-16 (widescreen-hud_2026-12-16.md).
- Regen-Diff / Run-AB: paths relative to the checkout.
- Build-FromIso (12-16): native tools run through Invoke-Native, so a CMake warning on stderr no longer stops
  the build under PowerShell 5.1. Clean-folder test 12-16: all 12 steps from the ISO, overlays and mainx
  byte-identical to the live tree, test run 23.1 fps, 0 errors, 0 pink frames.
- CMake (12-16): GTA_AVX2 (AVX2 code; Build-FromIso turns it on when the CPU has AVX2, otherwise the SSE2
  build that runs everywhere) and GTA_CALL_TRACE (the PS2X_TRACE_CALLS tracer, developer builds only).
- PC Display options (12-16, gta_sa_pcmenu.inc): the Display page gets Legend, Frame Limiter, Mip Mapping and
  Fullscreen like the PC version, plus Anti Aliasing (FXAA); Display settings are kept between sessions in
  <save folder>\..\gta_sa_port_settings.ini (the PC gta_sa.set role). padscripts/menu_display.txt tests it.
- Launcher (12-16): shows the real save folder (Documents\GTA San Andreas User Files\PS2 or PS2X_MC0_DIR).
- Docs: README for players, controls page, release builder plan, speed notes, OI-13 findings,
  tracker-check_2026-12-16.md (status of every tracker row), remaining-to-100_2026-12-16.md.

Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>
```
