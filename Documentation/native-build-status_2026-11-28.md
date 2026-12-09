# Native build status (2026-11-28)

The user asked to "keep working to get the project running fast". This page tracks that work. **Nothing has been launched yet.**

## Done
| Step | Result | Evidence |
|---|---|---|
| All 8 overlays: export → `OVL_<X>_` names → wrap as ELF → recompile | All exit 0, **0 unhandled instructions, 0 errors**. Functions: MPEG 1274, CREDITS 25, INIT 1098, CLOTHES 544, JPEG 1608, FILELOAD 591, MC 1058, CUTSCENE 411 (6,609 in total). | `Logs\ps2recomp-<overlay>-stdout_2026-11-28.txt`. Configs in `Analysis\PS2Recomp\overlays\<X>\` |
| Missing main-ELF functions | Overlays call **86** main-ELF addresses that weren't in the main build. Added as rows to a copy of the main CSV (`gta_sa_functions_with_overlay_targets.csv`; each entry ends at the next known function start). | `Analysis\PS2Recomp\overlay-missing-main-entry-points.txt` |
| Main ELF re-recompile | Into the new folder `Recompiled\main-ovl_2026-11-28` (the old one is untouched). Exit 0, 305 s, 97,781 functions, **all 86 now present**. Unhandled 2,367, the same data-as-code records as before. | `Logs\ps2recomp-main-ovl-stdout_2026-11-28.txt` |
| Runtime overlay window (local PS2Recomp edit #2) | `ps2_runtime.h/.cpp`: `configureOverlayWindow`, `registerOverlayTable`, `lookupOverlayFunction`. `hasFunction`/`lookupFunction` check the loaded overlay (magic + id read from guest RAM) when the dense table has no entry. Generic, nothing GTA-specific. CRLF kept. Runtime lib rebuilt: exit 0, **0 errors, 0 warnings** (170 s). | `Documentation\ps2recomp-overlay-window.patch`; `Logs\ps2runtime-build-overlaywindow_2026-11-28.txt` |
| Glue + GTA override | `Builds\native\Generate-NativeGlue.ps1` → `generated\`: a merged 9.1 MB function header, `overlay_tables.cpp` (8 tables, 1,341–17,225 entries), `gta_sa_override.cpp` (matched by `SLUS_209.46` / entry `0x100008` / CRC-32 `0xC66FCAE1`; window `0x88E400–0x8A5C80`, magic `MWo3`, id at +4) | `Builds\native\generated\` |
| Native build project | `Builds\native\CMakeLists.txt`: PS2Recomp as a subproject; FetchContent **forced offline**, reusing raylib/imgui/rlImGui from `out\build-rt\_deps`; unity batches of 64; precompiled header; `/MP` capped at 8. Configure exit 0; **no downloads in the log**; 97,782 main + 6,609 overlay sources. | `Logs\native-cmake-configure_2026-11-28.txt` |

## In progress
- `cmake --build … --target gta_sa_native` (Release, background). Log: `Logs\native-build_2026-11-28.txt`.

## Blocker before the first launch (needs the user's decision)
The runtime sets the **CD folder, host folder and memory-card folder (`mc0`) to the folder of the ELF it's given** (`configureIoPathsFromElf`, `ps2_runtime.cpp` ~L1136).
- If it's given the Downloads ELF, the runtime would **write `mc0` into Downloads**, which isn't allowed.
- If it's given the lab ELF, the CD folder lacks the game data (about 4.5 GB: ANIM, AUDIO, DATA, MODELS, MOVIES, SYSTEM, TEXT, STREAM.INI, …).

The options are a full copy of the data into a lab run folder, or a run folder with links to the Downloads subfolders. Either needs approval.

## Update (later on 2026-11-28)
| Step | Result |
|---|---|
| Run folder | The user asked to keep going until the game is playable; that's taken as approval for the data copy. All 299 files (4,499,563,218 bytes) copied to `Runtime\run_2026-11-28`, **0 SHA-256 mismatches**. Manifest: `Logs\run-folder-copy-manifest_2026-11-28.txt`. Downloads was only read. |
| Helper agents (read-only) | IOP module audit → `Analysis\iop-module-audit_2026-11-28.md`; cdrom1 flag → `Analysis\cdrom1-flag-analysis_2026-11-28.md`; launch script `Builds\native\Start-GtaSaNative.ps1` (reviewed) + `Documentation\runtime-launch-options_2026-11-28.md` |
| PS2Recomp local edit #3 | `ps2xIOP`: `cdrom1:` alias to the CD device; cdvdman ordinals 14 (TrayReq), 83 (ReadDvdDualInfo → single layer), 84 (LayerSearchFile). ps2_iop builds with 0 errors. Patch: `Documentation\ps2recomp-iop-cdrom1-dualinfo.patch` |
| ps2_analyzer | The user approved the nlohmann/json v3.11.3 download (the only new dependency). Built with 0 errors. It identified **213** Sony library functions with runtime handlers (SIF/RPC, module load, CD, file I/O, pad, MC, GS, DMA) plus 292 without handlers (kept as guest code via `entry_points`). It independently confirms the earlier hand identification of sceOpen/sceRead/sceLseek/sceClose/strcmp/strcpy. The 11 "potential self-modifying code" nop patches were **not** applied. |
| First native build (no library stubs) | **Exit 0, 52 min, 0 errors**: `gta_sa_native.exe` (255.5 MB) |
| First diagnostic launch (60 s, then killed) | The window opened (raylib/OpenGL 3.3, RX 6900 XT, 640×448), audio initialised, guest vsync ~60/s, **0 missing-function messages**. Boot then **stuck in sceSifInitRpc/BindRpc** (pc `0x53F5B8–C0`, ra `0x51D8E4` in sceCdInit), the hang the IOP audit predicted for a build without stubs. Logs: `Logs\gta_sa_native_2026-11-28_12-07-52.*.log` |
| Main recompile with stubs | `gta_sa_config_main_ovl_stubs.toml` (266 stubs + 292 entry points) → `Recompiled\main-ovl-stubs_2026-11-28`: exit 0, 265 stubs applied, 97,801 functions. (The first try failed on a missing `]` in the TOML I generated; fixed.) |
| In progress | Rebuild against the stub recompile; agent auditing the SIF RPC path to emulated IRX servers |
