# Phase B setup proposal — PS2Recomp (2026-11-28)

**Status: PROPOSAL ONLY. Nothing in this document has been installed, downloaded, or run.**
Every version below was looked up on 2026-11-28 with read-only queries (`winget show`, GitHub API).

Approval is requested in four separate steps. Each step can be approved or refused on its own.

---

## B1. Build tools (installed with winget)

| Package | winget ID | Version | What it adds or changes |
|---|---|---|---|
| Git for Windows | `Git.Git` | 2.56.1 | About 350 MB in `C:\Program Files\Git`. **Adds `git` to the system PATH.** Also installs Git Bash, Git Credential Manager, and an Explorer right-click entry (default options). |
| CMake | `Kitware.CMake` | 4.4.4 | About 100 MB in `C:\Program Files\CMake` (MSI). **Adds `cmake` to PATH.** |
| Visual Studio Build Tools 2022 | `Microsoft.VisualStudio.2022.BuildTools` | 17.14.45 | Only the **"Desktop development with C++"** workload (`Microsoft.VisualStudio.Workload.VCTools`, with the recommended parts: MSVC v143 compiler and the Windows SDK). About **6–8 GB** in `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools`, plus the Visual Studio Installer. Needs a UAC (administrator) prompt and **may ask for a reboot**. Doesn't touch PATH. It's used through its own "Developer" environment. |

Notes:
- PS2Recomp says it needs "CMake 3.20+" and a "C++20 compiler (currently tested mainly with MSVC)". VS 2022 (v143) meets that, and it's the conservative choice. VS Build Tools 2026 (18.12.1) is also available on winget, but I haven't verified that PS2Recomp builds with it.
- **CMake 4.x risk:** CMake 4 refuses projects that declare a very old minimum version. If one of the libraries the build downloads hits this, the documented workaround is `-DCMAKE_POLICY_VERSION_MINIMUM=3.5` on the configure command. I'd report it if it happens and wouldn't use the workaround silently.
- Not proposed: Ninja (not needed with the Visual Studio generator), Python, WSL.
- Disk: about 91 GB free now. B1 + B2 + B3 need roughly 9–10 GB in total.

## B2. Get the PS2Recomp source

- Repository: `https://github.com/ran-j/PS2Recomp` (GPL-3.0, not archived, about 6 MB).
- **Pinned commit:** `ccc1655f4fe015b1615eb1a5d63e15acf6d69561` (2026-11-24, "Fix boot hangs from BIOS-only CD search and IOP module loading paths (#359)"). The latest tagged release is v0.4 (2026-04-05), which is much older than main.
- Destination: `C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp`, a new folder.
- The repo has **no Git submodules**. Its dependencies are downloaded by CMake during step B3 instead.
- Commands:
  ```
  git clone https://github.com/ran-j/PS2Recomp.git C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp
  git -C C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp checkout ccc1655f4fe015b1615eb1a5d63e15acf6d69561
  ```

## B3. Build only the recompiler (`ps2xRecomp`)

The full build downloads a lot of extra code: a graphics library, GUI libraries, SDL, and a prebuilt FFmpeg. Some of it is unpinned (`master` branches), and the FFmpeg zip comes from a **third-party** repository (`System233/ffmpeg-msvc-prebuilt`) with no pinned hash. None of that is needed to produce generated C++, so I'm proposing to turn it off:

```
cmake -S RESEARCH\Tools\PS2Recomp -B RESEARCH\Tools\PS2Recomp\out\build -G "Visual Studio 17 2022" -A x64 ^
  -DPS2X_BUILD_RECOMP=ON -DPS2X_BUILD_RUNTIME=OFF -DPS2X_BUILD_ANALYZER=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF
cmake --build RESEARCH\Tools\PS2Recomp\out\build --config Release
```

During configure, CMake would download these sources (all pinned to tags, all from GitHub) into `out\build\_deps`:

| Library | Tag | Used for |
|---|---|---|
| serge1/ELFIO | Release_3.12 | reading the ELF |
| ToruNiina/toml11 | v4.4.0 | the TOML config |
| fmtlib/fmt | 12.1.0 | text formatting |
| davea42/libdwarf-code | v2.2.0 | debug info (not used for our stripped ELF) |
| Decompollaborate/rabbitizer | 1.14.3 | MIPS/R5900 instruction decoding |

Deferred, each needing its own approval later:
- **Runtime:** raylib 5.5, Dear ImGui v1.92.7-docking, rlImGui, and the third-party FFmpeg zip. FFmpeg can be turned off with `-DPS2X_ENABLE_FFMPEG=OFF`.
- **Studio:** SDL 2.32.10 plus ImGui add-ons pinned to `master`/`main`/`docking`, which aren't reproducible.
- **Tests**

Risk I haven't verified: the recompiler may not build with the runtime turned off. If it doesn't, I'd stop and report the exact error. I wouldn't turn the runtime on without asking.

How I'd check success: `ps2recomp.exe` (or whatever name the build produces) exists and prints its usage text when run with no arguments. The exact binary name isn't documented; the README says `ps2_recomp`.

## B4. Proof of concept on the game's entry function

1. **Read `ps2xRecomp/tools/ghidra/ExportPS2Functions.java` (51 KB) first.** It's third-party code that would run inside Ghidra on your game data. I'd report what it reads and writes before running it.
2. Run it headless on the existing Ghidra project to export the function map (CSV) and a starting TOML into `GTA-SAN-ANDREAS\Analysis\PS2Recomp\`.
3. Run the recompiler with the output directory set to `GTA-SAN-ANDREAS\Recompiled\`. That folder stays private: the generated code is derived from the game.
4. **The check:** find the generated C++ for `entry @ 0x00100008`. Confirm it does what Ghidra and the hand-decoding both show:
   - 128-bit zeroing of GPRs at, v0 … ra, skipping k0/k1
   - then hi, hi1, lo, lo1, sa
   - then FPU f0…

   Record the matching lines next to the disassembly.

What this proves:
- The toolchain runs end to end on this exact Metrowerks-built, stripped ELF.
- It translates EE-only instructions (`padduw`, `mthi1`/`mtlo1`, `mtsah`) into C++ that does the same thing, at least for one function, checked by reading the code.

What it does **not** prove:
- That the generated code compiles or runs. That needs the runtime, which is deferred.
- Anything about the 8 `.NM` overlays, VU0/VU1, GS graphics, IOP/sound, or file I/O.
- That the game boots.
- That the other ~9,906 functions translate correctly.

A later step (B5, separate approval) could build the runtime with FFmpeg off and compile the entry function into a tiny test program. That program would set all registers to non-zero values, run the function's register-clearing part, and check that every register reads zero.

---

## Unchanged in every step
- The source folder in Downloads, the `.7z` archives, and any ISO aren't touched.
- The game executable isn't run, and no emulator is installed.
- Nothing is pushed or uploaded anywhere. The game data and generated code stay local.
- The Getaway stays a separate task.
