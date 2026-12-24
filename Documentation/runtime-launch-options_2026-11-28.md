# PS2Recomp runtime launch options (gta_sa_native) - 2026-11-28

Source examined: `C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp\ps2xRuntime` (paths below are relative to it).
Executable: `C:\PS2-NATIVE-PORTS\GTA-SAN-ANDREAS\Builds\native\build\Release\gta_sa_native.exe`
(built from `ps2xRuntime/src/main.cpp` + `ps2_debug_panel.cpp` + generated code, see `Builds\native\CMakeLists.txt`).

## Command line

`src/main.cpp` has **one** command-line input only: `argv[1]` = guest ELF path (`main.cpp:143-164`).
There are no flags (no headless, no frame-limit, no policy switch). If argv[1] is missing it falls back to the
compile-time `PS2X_DEFAULT_BOOT_ELF`, else throws. `loadELF()` calls `configureIoPathsFromElf()`
(`ps2_runtime.cpp:846`, `1136-1153`): host root = CD root = ELF folder, memory card root = `<ELF folder>\mc0`.

## Environment variables (all runtime getenv calls in the tree)

| Variable | Effect | File:line | First-boot value |
|---|---|---|---|
| `PS2X_PERF_LOG` | Enabled by **presence** (any value, even `0`). Every 5 s prints guest vblanks/s vs host fps, black-frame count, audio underruns/drops. | `src/lib/ps2_runtime.cpp:398` (used 404, 480) | `1` |
| `PS2X_GS_ASYNC` | GS rasterization on a separate thread unless value starts with `0`. Unset = async. | `src/lib/ps2_runtime.cpp:2557` | `1` (default). Use `0` (script `-GsSync`) if crashes look GS-related. |
| `PS2X_GS_STATS` | Enabled by **presence**. GS time breakdown every 5 s. | `src/lib/gs/gs_cpu_backend.cpp:43` | unset (noisy; `-GsStats`) |
| `PS2X_GS_THREADS` | Raster worker count, clamped 1..16. Default = cores-2, clamped 1..8. | `src/lib/gs/gs_cpu_backend.cpp:878` | unset |
| `PS2X_TRACE_CALLS` | Only in builds with `AGRESSIVE_LOGS=1`. Non-empty and not starting with `0` = write enter/exit of every generated function to `ps2_log.txt` in the **current directory** (= RunDir). Costs ~90% of EE time. | `include/ps2_log.h:170` | unset / `0` (`-TraceCalls` only for targeted runs) |
| `PS2X_AUDIO_CAPTURE` | Path of a WAV file to record the SPU2 mix. | `src/lib/ps2_audio_stream.cpp:222` | unset |

No other `getenv` / `_dupenv_s` / `GetEnvironmentVariable` calls exist in `ps2xRuntime`.

## Compile-time options (cannot be changed at launch)

| Option / define | Effect | Where | Note |
|---|---|---|---|
| `PS2X_ENABLE_RUNTIME_LOGS` -> `PS2_RUNTIME_LOGS=1` | Enables `RUNTIME_LOG(...)` to stdout + in-memory ring (4096 entries, shown in debug panel). | `CMakeLists.txt:13, 401-405`; `include/ps2_log.h:120-139` | default ON |
| `PS2X_ENABLE_AGRESSIVE_LOGS` -> `AGRESSIVE_LOGS=1` | Very verbose logs, `[run:tick]` every 120 host frames, makes `PS2X_TRACE_CALLS` available. | `CMakeLists.txt:14, 407-412`; `ps2_runtime.cpp:2591` | default ON |
| `PS2X_ENABLE_IOP_RPC_TRACE` | Logs `[IOP/RPC trace:unhandled]` for RPCs no HLE service consumed. | `CMakeLists.txt:15, 414-422`; `src/lib/Kernel/Syscalls/RPC.cpp:129` | default ON |
| `PS2X_STRICT_RETURN_DIAGNOSTICS` | Route `JR $ra` through branch diagnostics. | `CMakeLists.txt:16, 424-428` | default OFF |
| `PS2X_ENABLE_DEBUG_UI` | ImGui debug panel, toggled with **F1**. | `main.cpp:197-216`; `ps2_debug_panel.cpp:2209` | forced ON for gta_sa_native (`Builds\native\CMakeLists.txt:49`) |
| `PS2X_SHOW_WINDOWS_CONSOLE` | When OFF, Release links `/SUBSYSTEM:WINDOWS` - applies to `ps2EntryRunner` only, not gta_sa_native. | `CMakeLists.txt:17, 561-574` | n/a |
| Window / frame limit | Resizable raylib window, `SetTargetFPS(60)` hard-coded; no headless mode. | `ps2_runtime.cpp:818-823` | n/a |

The actual values used for the current build live in its CMakeCache (not inspected; the build folder was left untouched).

## MissingFunctionPolicy

Declared in `include/ps2_runtime.h:322-335`:

| Value | Name | Behaviour |
|---|---|---|
| 0 | `Stop` | Log, then `requestStop()` -> runtime and window shut down. |
| 1 | `ContinueToTarget` | **Default.** Log, leave `ctx->pc` on the bad target, caller unwinds. Not skipped. |
| 2 | `BreakOnce` | As 1, plus `__debugbreak()` on the first report (MSVC). Only useful under a debugger. |
| 3 | `SkipCallDebug` | Skip the missing call (resume at fallthrough). Hides bugs. |

- Default: member initializer `m_missingFunctionPolicy{ContinueToTarget}` at `include/ps2_runtime.h:534`.
- Changing it: **only in code** via `PS2Runtime::setMissingFunctionPolicy()` (`ps2_runtime.cpp:1337`). Nothing in
  `main.cpp`, the debug panel or any env var calls it (only the unit tests in `ps2xTest`). To change it you would
  edit the initializer or add a `runtime.setMissingFunctionPolicy(...)` call in `main.cpp` after constructing
  `PS2Runtime` and rebuild.
- For the first boot the default `ContinueToTarget` is exactly what we want: logged, not silently skipped,
  and it does not request a stop.

What gets printed (stderr):

1. `lookupFunction()` (`ps2_runtime.cpp:1316-1321`), on **every** miss:
   `Error: No exact recompiled function for guest PC 0x<pc> tableBase=0x.. tableEnd=0x.. codeRegion=yes|no trace=<dispatch history>`
2. `reportMissingFunction()` (`ps2_runtime.cpp:1352-1513`), only the **first 16** reports
   (`kMaxMissingFunctionReports`): one line
   `[guest-branch:missing-target] kind=<DirectCall|IndirectJump|...> op=<name> source=0x.. target=0x.. pc ra sp gp a0-a3 s0 s1 v0 v1`,
   plus 16 bytes at `a0`, `s0`, `*(s0+4)` ("record"), the vtable at `*a0`, `codeRegion`, `policy=<n>`, `trace=`.

Caveat: the host window loop (`ps2_runtime.cpp:2589`) exits as soon as the game thread finishes, so if the
guest unwinds completely after a missing function the window will close regardless of policy. Exceptions in the
game thread print `Error during program execution: ...`; uncaught ones print `[terminate] ...` (`main.cpp:95-123`).

## Recommended first-boot settings

```
PS2X_PERF_LOG=1
PS2X_GS_ASYNC=1
(unset) PS2X_GS_STATS, PS2X_TRACE_CALLS, PS2X_GS_THREADS
MissingFunctionPolicy = ContinueToTarget (build default, nothing to set)
```

The launcher no longer clears `PS2X_AUDIO_CAPTURE` (12-23): if it is set, the sound is recorded.

## Launch script

`C:\PS2-NATIVE-PORTS\GTA-SAN-ANDREAS\Builds\native\Start-GtaSaNative.ps1` (Windows PowerShell 5.1).

```
powershell -ExecutionPolicy Bypass -File C:\PS2-NATIVE-PORTS\GTA-SAN-ANDREAS\Builds\native\Start-GtaSaNative.ps1 [-TimeoutSec 180] [-GsSync] [-GsStats] [-TraceCalls]
```

Parameters: `-Exe` (default the Release exe), `-RunDir` (default `Runtime\run_2026-11-28`), `-TimeoutSec`
(default 0 = wait forever), `-LogDir` (default `C:\PS2-NATIVE-PORTS\GTA-SAN-ANDREAS\Logs`).

What it does:
1. Checks the exe, RunDir and `<RunDir>\SLUS_209.46` exist (exit 2 otherwise).
2. Verifies ELF SHA-256 = `84D4980A1253C5490EBBD039EF17384AF875DE75636A21F3451951093E8FC789` (exit 3 otherwise).
3. Sets the env vars above in process scope (removing presence-triggered ones) and restores them afterwards.
4. Starts the exe with working directory = RunDir and `argv[1]` = full ELF path.
5. Writes `gta_sa_native_<yyyy-MM-dd_HH-mm-ss>[_n].stdout.log` / `.stderr.log` in LogDir; never overwrites.
6. With `-TimeoutSec > 0`, kills the process when the timeout elapses.
7. Prints exit code, run time, counts of lines containing `No exact recompiled function`, `missing`, `error`,
   `unhandled` (case-insensitive, both logs), and the first 20 distinct missing PCs (from both message forms).
   The script's own exit code is the game's exit code.

Notes: the game writes saves to `<RunDir>\mc0`, and `-TraceCalls` writes `<RunDir>\ps2_log.txt`. Press F1 in
the window for the debug panel (runtime log ring, RPC tracer).
