# Environment report — 2026-11-28

Every item was checked directly on this PC with read-only commands. Nothing was installed or configured.

## Source folder (read-only, untouched)
`%USERPROFILE%\Downloads\gta sa dATA FOR PORT`: 299 files, 4,499,563,218 bytes. Top level: `ANIM AUDIO DATA MODELS MOVIES SYSTEM TEXT`, 8 `.NM` files, `SLUS_209.46`, `STREAM.INI`, `SYSTEM.CNF`.
Downloads also contains `Grand Theft Auto - San Andreas (USA) (v3.00) (Rev 1).7z`. It was not opened or extracted.

## Lab folder
`C:\PS2-NATIVE-PORTS` has `GTA-SAN-ANDREAS`, `THE-GETAWAY`, and `RESEARCH`, each with subfolders. All of them were empty before this session.
Disk: 91.4 GB free on C:.

## Tools
| Tool | Status |
|---|---|
| Java | **JDK 17.0.9** (`C:\Program Files\Java\jdk-17`). JAVA_HOME is not set. |
| Ghidra | **Not found** on PATH or in common install locations (searched 3 levels deep) |
| ghidra-emotionengine-reloaded | Not found. Can't be present without Ghidra. |
| PS2Recomp | **Not found** |
| Python | **Not usable**: `python` is only the Microsoft Store placeholder ("Python was not found") |
| Git, CMake, Ninja | Not found |
| C/C++ compiler (MSVC `cl`, clang, gcc) | Not found. No Visual Studio installation detected (no vswhere). |
| binutils / readelf / objdump / PS2 toolchain | Not found |
| 7-Zip | Not found |
| PCSX2 | Not found |
| WSL | Not installed |
| winget | Present |

## Documented requirements (read 2026-11-28 from the official GitHub pages)
- **Ghidra 12.2** (latest stable, released 22 Oct). Needs a **JDK 25** 64-bit (Temurin or Corretto suggested). Published SHA-256 for the release zip: `2c2cd776db3c1f6a097ba418922378ac3649cadd5e844a6f5f088ae628a7be67`.
  → **Blocker: the installed JDK 17 is too old.**
- **ghidra-emotionengine-reloaded v2.1.39** ("Added support for Ghidra 12.2"). Adds EE disassembly and decompilation (MMI, VU0 macro). Installed in Ghidra with File → Install Extensions.
- **PS2Recomp** (ran-j/PS2Recomp, GPL-3.0, labeled "Experimental"). Needs CMake 3.20+, a C++20 compiler ("tested mainly with MSVC"), and Git with submodules.
  Recommended workflow for stripped retail games:
  1. Open the ELF in Ghidra.
  2. Run `ps2xRecomp/tools/ghidra/ExportPS2Functions.java`. It writes a CSV function map and a TOML file.
  3. Run `ps2_recomp config.toml`.
  4. Build the generated C++ and link it with `ps2xRuntime`.
  The README says GS/VU performance is very bad and that hardware emulation is partial. The docs say nothing about overlays.
  → **Blocker: no Git, CMake, or C++ compiler.**
- GTA Reversed covers the Windows PC version of San Andreas. It is not PS2 support and was not used.

## Phase A setup (approved by the user, carried out 2026-11-28)
| Item | Result |
|---|---|
| Temurin JDK 25 | `winget install EclipseAdoptium.Temurin.25.JDK`. winget verified the installer hash. Installed **25.0.5.1+2 LTS** to `C:\Program Files\Eclipse Adoptium\jdk-25.0.5.10002-hotspot`. **The installer set the system JAVA_HOME** to this JDK. JDK 17 is still present and unchanged. Log: `Logs\winget-temurin25_2026-11-28.txt` |
| Ghidra 12.2 | Downloaded `ghidra_12.2_PUBLIC_20261016.zip` (569,712,708 bytes) into `RESEARCH\Tools\_downloads\ghidra-12.2\`. SHA-256 **matches** the published hash `2c2cd776…a7be67`. Extracted to `RESEARCH\Tools\ghidra_12.2_PUBLIC`. |
| ghidra-emotionengine-reloaded v2.1.39 | Downloaded `ghidra_12.2_PUBLIC_20261029_ghidra-emotionengine-reloaded.zip` (917,609 bytes) into `RESEARCH\Tools\_downloads\ghidra-emotionengine-reloaded-v2.1.39\`. SHA-256 **matches** the published hash `68a5657c…de70c6`. Installed by extracting into `ghidra_12.2_PUBLIC\Ghidra\Extensions\`, which is the documented alternative to File → Install Extensions. It provides the language `r5900:LE:32:default`. |
| Headless launch, attempt 1 | **Failed.** The OSGi (Felix) framework error said "The data file must be inside the data dir". Cause: Ghidra was launched from the Claude desktop app, which is a packaged Windows app. Windows redirected its `%APPDATA%\ghidra` folder to `%LOCALAPPDATA%\Packages\Claude_pzs8sxrjxfjjc\LocalCache\Roaming\ghidra`, and Java then saw two different real paths for the same folder. This doesn't happen when Ghidra is launched normally from Explorer or a regular terminal. |
| Headless launch, attempt 2 | **Succeeded.** For that command only, set `GHIDRA_HEADLESS_JAVA_OPTIONS` to `-Dapplication.settingsdir/cachedir/tempdir` pointing at `RESEARCH\Tools\ghidra-userdata\`. No Ghidra files were edited. Created the project `GTA-SAN-ANDREAS\Analysis\Ghidra\GTA_SA_SLUS20946` and imported the lab copy of `SLUS_209.46` with the R5900 language: "Import succeeded". Log: `Logs\ghidra-headless-import-retry_2026-11-28.txt` |

Leftover: Ghidra preferences and an empty felixcache folder from attempt 1, inside the Claude app's redirected AppData (`%LOCALAPPDATA%\Packages\Claude_pzs8sxrjxfjjc\LocalCache\Roaming\ghidra`). They're harmless and were left in place.
## Phase B steps B1–B3 (approved by the user, carried out 2026-11-28)
| Item | Result |
|---|---|
| Git | `winget install Git.Git 2.56.1`. winget verified the installer hash. `git version 2.56.1.windows.1`. Installed to `C:\Program Files\Git` and added to PATH. Log: `Logs\winget-git_2026-11-28.txt` |
| CMake | `winget install Kitware.CMake 4.4.4`. Hash verified. `cmake version 4.4.4`. Installed to `C:\Program Files\CMake` and added to PATH. Log: `Logs\winget-cmake_2026-11-28.txt` |
| VS Build Tools 2022 | `winget install Microsoft.VisualStudio.2022.BuildTools 17.14.45` with only `Workload.VCTools --includeRecommended`. Hash verified. Install took about 5 min. vswhere reports 17.14.37906.3 at `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools`, MSVC toolset 14.44.35207, Windows SDK 10.0.26100.0. **No reboot required.** Log: `Logs\winget-vsbuildtools2022_2026-11-28.txt` |
| PS2Recomp source | Cloned to `RESEARCH\Tools\PS2Recomp` and checked out at **`ccc1655f4fe015b1615eb1a5d63e15acf6d69561`**. Clean working tree, no submodules, 26.6 MB including `.git`. |
| Configure | `-G "Visual Studio 17 2022" -A x64`, with Recomp ON and Runtime/Analyzer/Test/Studio OFF. Compiler: MSVC 19.44.35230.0. FetchContent downloaded exactly 5 libraries: ELFIO, toml11, fmt, libdwarf, rabbitizer. One deprecation warning from toml11. **The CMake 4 compatibility problem did not occur.** "Configuring done" (173 s). Log: `Logs\ps2recomp-cmake-configure_2026-11-28.txt` |
| Build | `cmake --build … --config Release`: **exit 0, 92 s, 0 errors, 1 warning** (C4834 inside fmt's `base.h`, third-party code). Output: `out\build\ps2xRecomp\Release\ps2_recomp.exe`, 1,478,144 bytes, SHA-256 `F652172F8707702083E851A840428923CAFFADBFE252CA0719C0F48F920EFA8E`. Log: `Logs\ps2recomp-cmake-build_2026-11-28.txt` |
| Smoke test | Ran `ps2_recomp.exe` with no arguments. It printed "PS2Recomp - A static recompiler for PlayStation 2 ELF files / Usage: ps2recomp <config.toml>" and exited with code 1 (expected when no config is given). **This proves only that the binary was built and starts. No game code has been recompiled.** |

Still not installed or built: the PS2Recomp runtime, analyzer, tests and Studio (deferred), the third-party FFmpeg, and a real Python.

## B5 runtime build (approved; carried out 2026-11-28): FAILED
| Item | Result |
|---|---|
| Configure | Separate build dir `out\build-rt`, Runtime ON, everything else OFF, `PS2X_ENABLE_FFMPEG=OFF`, sccache OFF. Downloaded only raylib 5.5, ImGui, rlImGui. "FFmpeg disabled". Configure exit 0. Log: `Logs\ps2runtime-cmake-configure_2026-11-28.txt` |
| Build `--target ps2_runtime` | **Exit 1, 176 s, 161 errors.** Root cause: `ps2xRuntime\src\lib\gs\ps2_gs_memory.cpp:261` uses `__attribute__((flatten))`, which only GCC/Clang accept; MSVC rejects it. Follow-on errors in `gs_cpu_backend.cpp`. Log: `Logs\ps2runtime-cmake-build_2026-11-28.txt` |
| Test harness | Written but **not built or run**: `Builds\poc-entry-test_2026-11-28\` |
| Fix options (each needs approval) | VS ClangCL component, a local MSVC compatibility define, or an upstream fix |

## Runtime MSVC fix, Option A (approved; carried out 2026-11-28): BUILD SUCCEEDED
| Item | Result |
|---|---|
| Local source edit (uncommitted) | 2 files: `ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp` (8 × `__attribute__((always_inline)) inline` → `PS2_GS_ALWAYS_INLINE`) and `ps2_gs_memory.cpp` (2 × `__attribute__((flatten))` → `PS2_GS_FLATTEN`), plus a 7-line `_MSC_VER` macro block in each. GCC/Clang get the original attributes. Original CRLF line endings and no-BOM encoding kept. **A first attempt with `sed` was undone** (`git checkout` of those 2 files) because it inserted a literal `$block` line and converted the files to LF. The successful edit was redone in PowerShell. |
| Patch file | `Documentation\ps2recomp-msvc-gs-attributes.patch` (5,987 bytes, SHA-256 `E04F47D5…49AF`). `git diff --stat`: 2 files, +24 / −10. |
| Undo | `git -C C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp checkout -- ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp ps2xRuntime/src/lib/gs/ps2_gs_memory.cpp` |
| Rebuild `--target ps2_runtime` (`out\build-rt`, FFmpeg off, no new downloads) | **Exit 0, 39 s, 0 errors, 0 warnings.** Built `ps2_runtime.lib` (29.7 MB, SHA-256 `56859A0F199B04ADE74EA91B96ECBB96AD60C77B1DD5EC1A04C36AF087335102`), plus `ps2_iop.lib`, `raylib.lib`, `glfw.lib`. Log: `Logs\ps2runtime-cmake-build-msvcfix_2026-11-28.txt` |
| What this proves | The runtime **library compiles** with MSVC. Nothing was linked against game code or run. Whether the runtime works, or the game boots (the `.NM` overlays are still unsupported), is not established. On MSVC, `flatten` is dropped, which affects speed only, not output. |
