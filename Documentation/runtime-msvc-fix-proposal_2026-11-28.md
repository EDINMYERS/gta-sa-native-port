# Proposal: make the PS2Recomp runtime build with MSVC (2026-11-28)

**Status: Option A APPROVED and APPLIED 2026-11-28. The runtime library now builds (0 errors). See the environment report.**

## Diagnosis (read-only, verified)
- Build log `Logs\ps2runtime-cmake-build_2026-11-28.txt` shows 161 errors, all in **2 files**: `gs_cpu_backend.cpp` (101) and `ps2_gs_memory.cpp` (60).
- Those two files contain exactly **10** uses of GCC/Clang-only `__attribute__`, which MSVC doesn't understand:
  - `gs_cpu_backend.cpp`: `__attribute__((always_inline)) inline` at lines **349, 398, 2318, 2447, 2462, 2468, 3099, 3104**.
  - `ps2_gs_memory.cpp`: `__attribute__((flatten))` at lines **261, 282**.
- **The errors start at exactly those lines.** The others are follow-on errors at call sites of the functions that failed to declare.
- The only other `__attribute__` in the runtime (`ps2_runtime_macros.h:156`) is already guarded for MSVC (`__declspec(noinline)`). That existing pattern is the model for this fix.
- **Upstream:** these lines were added in `ccc1655` itself, which is still the newest commit on `main` (2026-11-24). No later fix, and no GitHub issue mentioning it, was found (read-only API query).
- **Unknown until tried:** once these 10 lines compile, MSVC may reach later code and report *different* errors. I can't rule that out without building.

## What these attributes do
- `always_inline` tells GCC/Clang "always paste this function's body into the caller". MSVC's own equivalent is `__forceinline`.
- `flatten` tells GCC/Clang "also paste in everything this function calls". MSVC has no direct equivalent.
- Both are **performance hints only**. They don't change what the code computes. Dropping `flatten` on MSVC may make the software renderer slightly slower, never different in output.

## Option A (recommended): a small local source edit, 2 files
Add a guarded macro block near the top of each file, after its `#include` lines:

```cpp
#if defined(_MSC_VER) && !defined(__clang__)
#define PS2_GS_ALWAYS_INLINE __forceinline
#define PS2_GS_FLATTEN
#else
#define PS2_GS_ALWAYS_INLINE __attribute__((always_inline)) inline
#define PS2_GS_FLATTEN __attribute__((flatten))
#endif
```

Then replace the 10 occurrences in place:
- `__attribute__((always_inline)) inline` becomes `PS2_GS_ALWAYS_INLINE` (8 lines in `gs_cpu_backend.cpp`)
- `__attribute__((flatten))` becomes `PS2_GS_FLATTEN` (2 lines in `ps2_gs_memory.cpp`)

**What changes:**
- Exactly 2 files in `RESEARCH\Tools\PS2Recomp\ps2xRuntime\src\lib\gs\`, with 10 lines replaced and 7 lines added to each file.
- **GCC/Clang builds are unaffected:** the macros expand to the original attributes.
- Nothing is committed. The edit stays as an uncommitted change in the checkout.

**Record keeping:**
- The exact diff is saved to `Documentation\ps2recomp-msvc-gs-attributes.patch` (via `git diff`) for review.
- To undo it:

  ```
  git -C C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp checkout -- ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp ps2xRuntime/src/lib/gs/ps2_gs_memory.cpp
  ```

**Then:**
1. Rebuild only `--target ps2_runtime` in the existing `out\build-rt` (FFmpeg still off, no new downloads).
2. Log the result to `Logs\ps2runtime-cmake-build-msvcfix_2026-11-28.txt`.
3. Confirm `git status` shows only those 2 files changed.

**Pass condition:** `ps2_runtime.lib` is produced with exit code 0. If new errors appear, I'd stop, report them exactly, and make no further edits without asking.

**What success would and wouldn't mean:** it proves the runtime **library compiles**. It doesn't prove the runtime works, that the game boots (overlays are still unsupported), or anything about speed or graphics.

## Option B: build with Clang (no source edits)
- Install the Visual Studio Build Tools components **"C++ Clang Compiler for Windows"** (`Microsoft.VisualStudio.Component.VC.Llvm.Clang`) and **"MSBuild support for LLVM (clang-cl) toolset"** (`Microsoft.VisualStudio.Component.VC.Llvm.ClangToolset`). That's roughly 1–3 GB, through the Visual Studio Installer, with an administrator prompt.
- Reconfigure a **new** build folder with `-T ClangCL`.
- **Pros:** PS2Recomp's source stays untouched, and the attributes work as intended (full performance).
- **Cons:** a bigger install. Every dependency (raylib, ImGui) would also be rebuilt with clang-cl, which could raise its own issues. It also differs from the MSVC build the recompiler already uses.

## Option C: wait for an upstream fix
Leave everything as it is and recheck `main` later. I wouldn't open an upstream issue or pull request without your explicit approval, because that posts publicly.

## Not recommended
Checking out an older commit (e.g. `75d729c`) just for these files would mix code from two versions and drop the boot fixes in `ccc1655`.
