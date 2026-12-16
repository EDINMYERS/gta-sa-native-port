# Release builder plan ("bring your own ISO"), 2026-12-15

User decision (audit B1): each player supplies their own PS2 ISO of GTA San Andreas (USA, SLUS-20946 v3.00,
ELF CRC 2C6BE434) and one script builds the port on their PC. Nothing from Rockstar is shipped: no exe with
recompiled code, no game files, no generated code. Same model as Zelda64Recomp and Unleashed Recompiled.

Speed work comes first; this is the plan for after it.

## What the player needs

- Windows 10/11, the ISO, about 15 GB free (ISO files, generated C++, build tree).
- Free tools: Visual Studio 2022 Build Tools (C++ workload), CMake, Git. The script checks for them and stops with
  a clear message instead of installing anything.
- Optional: the 2005 PC game's `text\american.gxt`, for PC key prompts. Without it, prompts show PS2 buttons.

## What we ship (code and game-specific configuration only)

| Item | Today | For release |
|---|---|---|
| Runtime (ps2xRuntime, ps2xIOP, ps2xRecomp) | PS2Recomp branch `gta-sa-local`, pushed as `runtime` | same; the builder clones or downloads it |
| Glue, launcher, CMake | `Builds/native` (tracked) | same |
| Recompiler configs | `Analysis/PS2Recomp/*.toml`, `overlays/*/..._v2.toml` (untracked, absolute paths) | templates with `{ROOT}` paths, tracked under `Builds/config/` |
| Function maps | Ghidra CSV exports (97,695 rows main, plus mainx and 8 overlays; untracked) | ship them: addresses and names only. **Review before publishing** (no code bytes, no strings). |
| SilentPatch Lite | `[patches]` in the main TOML | same (instruction words, documented in silentpatch_lite_patches.md) |
| Overlay ELF wrapper | copied to `Tools/New-OverlayElf.ps1` (12-15) | tracked with Tools |

Players never need Ghidra: the function maps are part of the configuration.

## Build steps (one script, `Build-FromIso.ps1`)

| # | Step | Today | Work |
|---|---|---|---|
| 1 | Check tools (cl, cmake, git) and free space | manual | new |
| 2 | Check the ISO: SHA-256 of SLUS_209.46 inside it = `84D4980A1253C5490EBBD039EF17384AF875DE75636A21F3451951093E8FC789` (ELF CRC 2C6BE434) | manual | read it with step 3's reader (-Include SLUS_209.46) |
| 3 | Extract the ISO to `Runtime\<run>` (all files; boot ELF, overlays .NM, data) | **done 12-15**: `Tools/Expand-Ps2Iso.ps1` (ISO 9660, no admin). Verified: 10 small files byte-identical to the November copies; all 299 disc files (4.19 GB) present in the run folder with the same sizes | call it |
| 4 | Copy SLUS_209.46 and SYSTEM.CNF to `Extracted\Initial-Analysis`, the 8 `.NM` to `Extracted\Overlays` | by hand | new |
| 5 | Wrap each `.NM` as an ELF (`Tools/New-OverlayElf.ps1`) | **verified 12-15**: all 8 rebuild byte-identical to the live ELFs | call it for all 8 |
| 6 | Mark `.data` executable in CLOTHES and CUTSCENE ELFs (their static constructors live there) | **done 12-15**: `Tools/Set-ElfDataExecutable.ps1` reproduces both hand edits byte for byte (sh_flags 3 -> 7) | call it |
| 7 | Write the TOMLs from templates (paths under the chosen root) | **done 12-15**: `Tools/builder/RecompConfigs.ps1` (-Mode Export/Render/Check); templates + function maps in `Builds/config` (20 files, 4.3 MB, untracked until pushed). Check: all 10 TOMLs and 10 maps identical to the live ones | call -Mode Render |
| 8 | Run `ps2_recomp` for main, mainx and the 8 overlays | `Regen-Diff.ps1` (main, mainx) and by hand (overlays) | new loop; one job per config |
| 9 | `Generate-NativeGlue.ps1` | script exists | call it |
| 10 | CMake configure + build `gta_sa_native` (about 1 hour the first time) | script exists | call it, Release, `GTA_TEST_HOOKS=OFF` |
| 11 | PC prompts GXT if the PC `american.gxt` is given | `Tools/gxt/New-PcKeysGxt.ps1` | call it |
| 12 | Desktop shortcut to the launcher | done once by hand | optional |

## Open points before building it

1. **Reviewed 12-15:** the function maps hold Name, Start, End, Size only (107,145 rows). Names are Ghidra automatic names (FUN_/entry_/caseD_/thunk_) plus 59 public PS2 kernel/SDK names (CreateThread, WaitSema, sceSif*...); no game-specific names, no code bytes. The TOMLs hold SDK stub names with addresses, entry-point addresses and the 15 SilentPatch instruction words. Fine to publish once the user approves the push.
2. Manual CSV edits made in November (`*.bak-ctor`, `*.bak-gaps`, `*.bak-ovlcalls`) are already in the
   current files, so shipping the current files carries them. Keep the diffs documented.
3. Folder names with dates (`run_2026-11-28`, `main-ovl-stubs_2026-11-28`, `overlays-v2_2026-11-28`) become
   neutral names (`run`, `recompiled\main`, ...), as CMake cache variables and launcher parameters already allow.
4. Test from scratch: empty folder, fresh clone, the ISO, the script, then the movies-on soak. Compare the
   generated C++ file list (and hashes) with the current live folders.

## Estimate

1-2 days for the script and the moves, plus one clean-folder test (about 2 hours of CPU).

## Status 2026-12-15 (evening, offline)

- `Tools/builder/Build-FromIso.ps1` written: steps 1-12, `-From/-To` to resume, `-Force` to overwrite, `-PcGxt`,
  `-Vu1Aot`. Steps 1-2 run for real on the user's ISO (VS Build Tools found, 78 GB free, SLUS_209.46 v3.00 OK);
  a non-ISO file is refused. Step 7 render checked. Steps 3-12 not run yet (they write the live folders or need
  the CPU): the clean-folder test will run them.
- Gaps found and closed:
  - **VU1 AOT code** (`Builds/native/vu1aot`, 1.6x on VU1 vs the trace engine) is made from capture runs, so it
    can't ship. Optional step 12 (`-Vu1Aot`): a 4-minute unattended run with `soak20.txt`, `ps2x_vu1_aot`,
    reconfigure, relink. Without it the runtime picks the trace engine by itself.
  - **raylib/imgui/rlImGui**: `Builds/native/CMakeLists.txt` forced offline sources from `out/build-rt/_deps`,
    which a fresh checkout doesn't have. Now only when that folder exists; otherwise FetchContent downloads the
    pinned tags (the one download of the build, stated in the script header).
- `.gitignore` allow-list: `Builds/config/` (templates + function maps, `rendered/` excluded) and
  `Builds/native/padscripts/` (our button scripts).
- Still open: the live folder names keep their dates (the script writes the same paths the CMake defaults use);
  the clean-folder test; the README section for players.
