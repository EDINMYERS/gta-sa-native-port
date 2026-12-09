# Saves in Documents: emulated memory card folder (Tier A), 2026-11-29

Branch `gta-sa-saves` in the PS2Recomp worktree `C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp-wt\saves`
(based on `gta-sa-local`). Patch: `ps2recomp-saves-documents.git.patch` (same folder as this note).
Tier A from `pc-features-plan_2026-11-28.md`: no game code is touched and the save format is unchanged.
Only the place where the card's files live, and the card status answers, change.

## Which memory card path GTA uses
- GTA's EE code calls libmc (`sceMcInit/GetInfo/Open/Read/Write/GetDir/Sync…`, reached from the `mc.nm`
  overlay through jump thunks such as `0x3D7A80 → sceMcInit`). These calls are bound to the runtime's
  **EE-side HLE stubs** in `ps2xRuntime/src/lib/Kernel/Stubs/MemoryCard.cpp`, which read and write plain
  host files. Evidence: every run log has `[MC] GetInfo … [MC] Sync cmd=1 …`, and `[MC] Sync` is logged only by
  the EE stub `sceMcSync` (the IOP bridge has no Sync operation). No SIF RPC to MCSERV (sid `0x80000400`) shows up.
- The disc's `MCMAN.IRX` and `MCSERV.IRX` are loaded and started on the emulated IOP ("load-emulated id=5/6"),
  but GTA never talks to them. If anything did, the HLE MCSERV service (`ps2xIOP/src/modules/mcserv.cpp`)
  forwards through `PS2IopHostAdapter::memoryCard` into the **same** stubs, so both paths use the same folder.
- A real MCMAN on the IOP would instead see a raw SIO2 card image at `<mc0 root> + ".ps2"`. It is created
  only when MCMAN actually touches the card, which GTA never makes it do (no `mc0.ps2` exists in the run folder).

## What changed
| File | Change |
|---|---|
| `ps2xRuntime/include/runtime/ps2_mc_root.h`, `src/lib/ps2_mc_root.cpp` (new) | mc0 root resolution: env > Documents > legacy; `SHGetKnownFolderPath(FOLDERID_Documents)`, wide-char env read |
| `ps2xRuntime/src/lib/ps2_runtime.cpp` | default IoPaths, `setIoPaths` (empty mcRoot) and `configureIoPathsFromElf` use the resolver; logs `[mc] mc0 = <path> (<source>)` once per ELF load |
| `ps2xRuntime/src/lib/Kernel/Stubs/MemoryCard.cpp` | only port 0 has a card; port 1 (mc1) reports type 0 and result -10 ("no card") and no `mc1` folder is created; `sceMcFormat`/`sceMcUnformat` no longer delete the folder (the card always stays formatted); `_wfopen` on Windows; host names that can't be shown as ANSI are skipped in `GetDir` instead of throwing |
| `ps2xRuntime/src/lib/ps2_iop_host.cpp` | `hostPath()` / `translateGuestPath()` return "" instead of throwing on a path with no ANSI mapping |
| `ps2xRuntime/src/lib/ps2_vfs.cpp` | wide-char `_wfopen` for `mc0:`/`host:` files opened through fio |
| `ps2xRuntime/CMakeLists.txt` | new source; links `shell32`/`ole32`; cache var `PS2X_MC0_DOCUMENTS_SUBDIR` |
| `ps2xTest/src/ps2_runtime_io_tests.cpp` | updated GetInfo test (always formatted, Format keeps files, mc1 = no card); new precedence test; new test with `PS2X_MC0_DIR` set to a non-ASCII temp folder |

Card answers for mc0 (unchanged values, now guaranteed): type 2 (PS2 card), formatted = 1, free = 0x2000
clusters (8 MB), `sceMcGetEntSpace` = 1024, GetInfo result 0 ("same card"). The game's boot check, format
prompt and "insufficient space" screens therefore have no reason to appear.

## Where saves go now
Order of precedence:
1. `PS2X_MC0_DIR`: an **absolute** path. A relative value is ignored with a `[mc] ignoring PS2X_MC0_DIR` warning.
2. Windows: `<Documents>\GTA San Andreas User Files\PS2`, where Documents comes from the Known Folder API. That
   means it follows OneDrive redirection, moved Documents folders and non-ASCII user names.
3. If Documents can't be resolved (or on non-Windows builds): the old `<ELF folder>\mc0`.

The folder is created on first use (`sceMcInit`, or any card command), not at path resolution.
The game then creates `BASLUS-20946GTA5…` sub-folders inside it as before.
Build-time switch: `-DPS2X_MC0_DOCUMENTS_SUBDIR=` (empty) brings back the old default; another value changes the
sub-folder.

Override examples (PowerShell, process scope):
```powershell
$env:PS2X_MC0_DIR = 'D:\GTA-SA-Saves\PS2'      # use this folder as the card
Remove-Item Env:PS2X_MC0_DIR                    # back to the Documents default
```
Note: `Start-GtaSaNative.ps1` still prints `mc0 = <RunDir>\mc0`. That line is now wrong. The real path is in the
runtime's stderr log line `[mc] mc0 = … (Documents|PS2X_MC0_DIR|legacy)`. Updating that script's banner is left to
its owner, since `Builds\native` was off-limits for this change.

## Migrating the existing card (do it yourself; nothing was moved)
`Runtime\run_2026-11-28\mc0` was empty when checked on 2026-11-29 (there was also an empty `mc1`), so there is
probably nothing to copy yet. If it has content later:
```powershell
$docs = [Environment]::GetFolderPath('MyDocuments')        # same Known Folder as the runtime uses
$dst  = Join-Path $docs 'GTA San Andreas User Files\PS2'
New-Item -ItemType Directory -Force $dst | Out-Null
Copy-Item 'C:\PS2-NATIVE-PORTS\GTA-SAN-ANDREAS\Runtime\run_2026-11-28\mc0\*' $dst -Recurse
```
Copy rather than move, check that the game lists the save, and only then delete the old copy. `mc1` can be removed: slot 2
is never used now. To keep using the old folder instead, set
`PS2X_MC0_DIR=C:\PS2-NATIVE-PORTS\GTA-SAN-ANDREAS\Runtime\run_2026-11-28\mc0`.

## Open risks
- `sceMcFormat` no longer wipes anything. This is deliberate, because the root may be a user folder. A game that relies on
  format to clear the card would now keep the old files. GTA never formats, since the card always reports formatted.
- Slot 2 now reports "no card" (before, it reported a second formatted card backed by `mc1`). The result code -10 follows
  the libmc "≤ -10 = no card" rule. Only port 0 was seen in GTA logs.
- Saves still write in place (no temp-file and rename step). Atomic writes are a Tier B item.
- OneDrive "Files On-Demand" can leave save files online-only. The first read then needs a network fetch.
- The raw IOP card image (`…\PS2.ps2`, beside the folder) would appear in `GTA San Andreas User Files` if MCMAN ever
  accessed SIO2. That is not seen with GTA.
- Not yet verified in a real game run (the runtime library and unit tests only).
- Running `ps2x_tests` would itself create the Documents folder, because the MCSERV test starts the service before
  it sets its paths. `ps2xTest/src/main.cpp` now points `PS2X_MC0_DIR` at `%TEMP%\ps2x_tests_mc0` when it is unset.

## Verification (commit `86cc239` on `gta-sa-saves`)
- Runtime-only build (`out\build-saves`, VS 2022, offline FetchContent, FFmpeg off): `ps2_runtime.lib` builds clean.
- Test build (`out\build-saves-test`, recomp/analyzer deps from `PS2Recomp\out\build\_deps`): 524/525 pass.
  The new MC tests pass, including writing a save under the non-ASCII `PS2X_MC0_DIR`. The one failure ("VU0 macro mappings…",
  `instructions.h should be readable from the test working directory`) depends on the working directory and has nothing
  to do with this change. The real Documents folder was not created.
