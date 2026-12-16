# Widescreen HUD as a normal option (audit A6), 2026-12-15

Problem: the PCSX2 "Widescreen 16:9" patch (PeterDelta, DanielSantos, ThirteenAG, kesterstudios) is mostly code
patches. In a recompiled port, code is compiled in, so baking them in would squeeze the HUD for 4:3 players with
no way to turn it off.

Solution: **conditional recompiler patches.** The recompiler emits both versions of each patched instruction:

```cpp
{ extern uint32_t g_ps2xCondPatchMask; if (g_ps2xCondPatchMask & (1u << 0u)) { /* patched */ } else { /* original */ } }
```

The game glue sets mask bit 0 from the game's own Display menu "Widescreen" option (0x7004EF), every frame, and
writes the patch's HUD width floats (restoring the originals when the option is off). So the in-game option, the
window aspect (already following it), the HUD code and the HUD data all switch together, live. `Widescreen=1` in
settings.ini forces the option on as before; `PS2X_GTA_WIDESCREEN_HUD=0` keeps the stock stretched HUD.

## Files (not applied; nothing compiled yet)

| File | What |
|---|---|
| `RESEARCH\Tools\PS2Recomp-patches\conditional_patches_runtime_2026-12-15.patch` | ps2xRecomp: `[patches].conditional = [{address, value, bit}]` parsing, decode + safety check (no control flow on either side, else a warning and the original only), both versions emitted in `translateInstruction`, address-hint constants cleared after a switchable instruction, error if one lands in a folded GIF DMA kick. ps2_runtime.cpp: `g_ps2xCondPatchMask` (`PS2X_COND_PATCH_MASK` at start). |
| `widescreen_glue_project_2026-12-15.patch` (same folder) | gta_sa_pcinput.inc: mask bit 0 + data writes, following the menu option. |
| `Tools\New-ConditionalPatches.ps1` | pnach section + ELF + function map -> TOML entries and the glue's data table. Narrow (8/16-bit) code patches widened with the ELF's original word; code = inside a Ghidra function (the SLUS ELF has a single RWX section, and an analyzer `entry_` label spans the data at 0x65BB00-0x66B900). |
| `Builds\config\widescreen.conditional.toml` | 60 code words, bit 0 (generated). 8 pnach lines equal the original word and are skipped. |
| `Builds\native\gta_sa_widescreen_data.inc` | 7 data patches: menu flag + 6 HUD widths (generated). |

## Apply and test (needs about 1.5 hours of PC time)

1. `git apply` both patches (runtime tree, project tree).
2. Append `Builds\config\widescreen.conditional.toml` to the end of the main TOML (its last table is `[patches]`):
   the live `Analysis\PS2Recomp\gta_sa_config_main_ovl_stubs.toml` and `Builds\config\main.toml.in`.
3. Rebuild ps2_recomp, regenerate main (`Regen-Diff.ps1 -Apply`): expect 60 "conditional patch" infos, no
   "skipped" warnings, and changes only in the files holding those 60 addresses.
4. Full build of gta_sa_native (generated code changes), then:
   - widescreen off: HUD identical to today (screenshot A/B with `Tools\New-ShotCompare.ps1`);
   - widescreen on: radar round, HUD at PCSX2 proportions, menus OK; toggle in the Display menu live.

Review 12-15 (second pass): the emitted if/else first put both versions on one line. Translations can be a bare
line comment (`// NOP`, `// CACHE instruction (ignored)`), which would have commented out the closing braces and
broken the build for any patch to or from a NOP. Fixed: each version on its own line. Other checks: delay-slot
instructions go through the same `translateInstruction`, so they are wrapped too; no `lui` folding exists outside
the address-hint constants (cleared after a switchable instruction); `fmt` is already used in code_generator.cpp.
