# PS2 frontend menu map (SLUS-20946 v3.00): screens, memory card, exit hook, display position

_2026-11-29. Static, read-only analysis. Nothing was built or run. gp = 0x0066B870._

**Sources.** I decoded the screen table straight from `Extracted\Initial-Analysis\SLUS_209.46`
(file offset = VA − 0x100000 + 0x180). GXT keys were resolved by CRC32 lookup in
`Runtime\run_2026-11-28\TEXT\AMERICAN.GXT` (MAIN table). Code reading used the existing read-only Ghidra
decompile dumps of the main ELF and `MC.NM`, plus raw disassembly of the `MC.elf` gaps that Ghidra did not
turn into functions (0x890060, 0x890070, 0x891080, 0x892270, 0x893860). The PC table at 0x8CE008 was
decoded from `Analysis\pc10\gta_sa_pc10.exe`.

Abbreviations: **FEM** = `FrontEndMenuManager` @ 0x7004A0. **MC** = `TheMemoryCard` @ 0x83E200 (MC overlay
object). **MCERR** = `MC+0xC88` (0x83EE88), the int error/result code.

## 0. Layout facts (high confidence)

| Item | Value | Evidence |
|---|---|---|
| Screen table | 0x601CC0, 55 × 0xE0 bytes, ends at 0x604CE0 (zeros follow) | `name[8]`, then 12 entries × 18 bytes. No prev/parent bytes. |
| Entry (18 bytes) | +0 action (u8), +1 GXT key[8], +9 type (u8: 2..9 = save slot 1..8, 0x24 = save-success, 0x25 = mission-pack slot), +0xA target page (u8), +0xB pad, +0xC x (s16), +0xE y (s16), +0x10 align (u8), +0x11 pad | Same 18-byte entry layout as PC. 0x23A0B0 reads `0x601CC8[page*0xE0 + sel*0x12]` (action) and `0x601CC9+…+9` (target). |
| Entry list end | The first entry with action 0 ends the list. Action 3 = message/header line (when entry 0 has action 3, the cursor starts at 1). Action 1 = skipped by the cursor. | 0x23A0B0 up/down loops; 0x23E4A0 counts selectable items |
| **The table is writable RAM** (main `.data`) | The game rewrites it itself: `SetMessageScreen` 0x239E60 copies the title and message keys into template screens 21, 22 and 37 and patches entry 1's action and target. | The plan's assumption that the tables are fixed overlay data is **wrong**. Entries can be patched at run time. |
| Item-count cache | 0x23E4A0 caches the item count per page: last page in `gp-0x5590` (0x6662E0), count in `gp+0x744` (0x66BFB4). Write −1 to 0x6662E0 after patching a page. | decompile of 0x23E4A0 |
| FEM fields | +0x171 current page, +0x172 previous page (written by `SwitchToNewScreen`), +0x60 selected entry, +0x84 "inside a page" (0 = on the tab bar), +0x178 tab (1..8), +0x173 selected slot, +0x68 menu active, +0x36 close request, +0x37 force open, +0x69 restart/new-game request, +0x6B activate save menu, +0x6C load requested, +0x110 save-point mode, +0x39 gallery/camera mode, +0x176 screen-position edit mode | 0x23EDA0, 0x23AE00, 0x23B810, 0x23D1C0 |
| `SwitchToNewScreen(page)` | **0x23B810** (high). page = 0 → use the current entry's target. Page 44 is redirected to 38 or 39. Page 17 sets the cursor to 9 (Cancel). | decompile |

**Parent screens.** PS2 has no parent field. "Back" works in two ways:
- Triangle inside a top-level page (0x23EDA0) returns to the tab bar (+0x84 = 0).
- Sub-pages are left only through their own entries (Cancel/No/OK targets), or through the code-driven
  transitions listed in sections 1 and 2.

**Tab bar.** The tab bar is code, not the table (0x23EDA0). The tab index +0x178 maps to a page as follows:
1→1 Game, 2→2 Brief, 3→5 Map, 4→0 Stats, 5→24 Controller, 6→3 Audio, 7→6 Gallery, 8→4 Display.

## 1. All 55 PS2 screens

Format `action:KEY(text)->target`. Targets are shown only where the action uses them (4/5/6/0x39 go to the
target; 27 is a hard-coded jump to 18). "Reached from (table)" lists the screens whose entries jump here. Code
jumps are listed after the table.

| # | Addr | Title key | Entries | Reached from (table) |
|---|---|---|---|---|
| 0 | 0x601CC0 | FEP_STA (Stats) | 2:FES_PLA(PLAYER); 2:FES_MON(MONEY); 2:FES_WEA(WEAPONS); 2:FES_CRI(CRIMES); 2:FES_GAN(GANGS); 2:FES_ACH(ACHIEVEMENTS); 2:FES_MIS(MISSION); 2:FES_MSC(MISC) | - |
| 1 | 0x601DA0 | FEH_LOA (Game) | 6:FES_LOA(Load Game)->10; 32:FES_NGA(New Game); 6:FES_DEL(Delete Game)->11 | 7,9,10,11,16,34,35,36 |
| 2 | 0x601E80 | FEH_BRI (Brief) | (no entries; progress/custom screen) | - |
| 3 | 0x601F60 | FEH_AUD (Audio) | 35:FEA_OUT(Output); 15:FEA_MUS(Radio); 16:FEA_SFX(SFX); 17:FEA_BAS(Radio EQ); 18:FEA_ART(RADIO AUTO-TUNE); 19:FEA_RSS(Radio station) | - |
| 4 | 0x602040 | FEH_DIS (Display) | 14:FED_BRI(Brightness); 12:FED_SUB(Subtitles); 13:FED_WIS(Widescreen); 29:FED_RDR(RADAR MODE); 30:FED_HUD(HUD MODE); 37:FED_POS(Screen Position) | - |
| 5 | 0x602120 | FEH_MAP (Map) | (no entries; progress/custom screen) | - |
| 6 | 0x602200 | FEH_GAL (Gallery) | (no entries; progress/custom screen) | - |
| 7 | 0x6022E0 | FES_NGA (New Game) | 3:FESZ_QR(Are you sure you want to st~); 5:FEM_NO(No)->1; 22:FEM_YES(Yes) | 8 |
| 8 | 0x6023C0 | FES_NGA (New Game) | 3:FEN_NGS(Please select which new gam~); 6:FEN_NGX(San Andreas (standard game))->7; 33:FEN_MPX(Mission Pack); 33:FEN_MPX(Mission Pack); 33:FEN_MPX(Mission Pack); 33:FEN_MPX(Mission Pack); 33:FEN_MPX(Mission Pack) | - |
| 9 | 0x6024A0 | FES_LMI (Load Mission) | 3:FESZ_QM(Are you sure you want to lo~); 5:FEM_NO(No)->1; 34:FEM_YES(Yes) | - |
| 10 | 0x602580 | FET_LG (Load Game) | 3:FES_SEL(Select save file to load:); 21:FEM_SL1(Save File 1 Not Present); 21:FEM_SL2(Save File 2 Not Present); 21:FEM_SL3(Save File 3 Not Present); 21:FEM_SL4(Save File 4 Not Present); 21:FEM_SL5(Save File 5 Not Present); 21:FEM_SL6(Save File 6 Not Present); 21:FEM_SL7(Save File 7 Not Present); 21:FEM_SL8(Save File 8 Not Present); 6:FESZ_CA(Cancel)->1 | 1,12 |
| 11 | 0x602660 | FES_DEL (Delete Game) | 3:FES_SED(Select save file to delete:); 21:FEM_SL1(Save File 1 Not Present); 21:FEM_SL2(Save File 2 Not Present); 21:FEM_SL3(Save File 3 Not Present); 21:FEM_SL4(Save File 4 Not Present); 21:FEM_SL5(Save File 5 Not Present); 21:FEM_SL6(Save File 6 Not Present); 21:FEM_SL7(Save File 7 Not Present); 21:FEM_SL8(Save File 8 Not Present); 6:FESZ_CA(Cancel)->1 | 1,13 |
| 12 | 0x602740 | FET_LG (Load Game) | 3:FESZ_QL(All unsaved progress in you~); 5:FEM_NO(No)->10; 4:FEM_YES(Yes)->14 | - |
| 13 | 0x602820 | FES_DEL (Delete Game) | 3:FESZ_QD(Are you sure you wish to de~); 5:FEM_NO(No)->11; 4:FEM_YES(Yes)->15 | - |
| 14 | 0x602900 | FET_LG (Load Game) | (no entries; progress/custom screen) | 12 |
| 15 | 0x6029E0 | FES_DEL (Delete Game) | (no entries; progress/custom screen) | 13 |
| 16 | 0x602AC0 | FES_DEL (Delete Game) | 3:FES_DSC(Delete Successful. Select O~); 6:FEM_OK(OK)->1 | - |
| 17 | 0x602BA0 | FET_SG (Save Game) | 3:FES_SES(Select file you wish to sav~); 27:FEM_SL1(Save File 1 Not Present)->18; 27:FEM_SL2(Save File 2 Not Present)->18; 27:FEM_SL3(Save File 3 Not Present)->18; 27:FEM_SL4(Save File 4 Not Present)->18; 27:FEM_SL5(Save File 5 Not Present)->18; 27:FEM_SL6(Save File 6 Not Present)->18; 27:FEM_SL7(Save File 7 Not Present)->18; 27:FEM_SL8(Save File 8 Not Present)->18; 6:FESZ_CA(Cancel)->32 | 18,23,27,32,33 |
| 18 | 0x602C80 | FET_SG (Save Game) | 3:FESZ_QZ(Are you sure you wish to sa~); 5:FEM_NO(No)->17; 4:FEM_YES(Yes)->19 | - |
| 19 | 0x602D60 | FET_SG (Save Game) | (no entries; progress/custom screen) | 18 |
| 20 | 0x602E40 | FET_SG (Save Game) | 3:FES_SSC(Save Successful. Select OK ~); 23:FEM_OK(OK) | - |
| 21 | 0x602F20 | FET_SG (Save Game) | 3:""; 6:FEM_OK(OK)->0 | - |
| 22 | 0x603000 | FET_LG (Load Game) | 3:""; 6:FEM_OK(OK)->0 | - |
| 23 | 0x6030E0 | FET_SG (Save Game) | 3:FES_CHE(Warning! One or more cheats~); 6:FEM_OK(OK)->17 | - |
| 24 | 0x6031C0 | FEH_CON (Controller) | 8:FEC_CDP(Controller Type); 36:FEC_VIB(Vibration); 7:FEC_ILU(Invert Look) | - |
| 25 | 0x6032A0 | FET_SG (Save Game) | 3:SLONNF(The MC in slot1 is unformat~); 6:FEM_NO(No)->32; 38:FEM_YES(Yes) | - |
| 26 | 0x603380 | FEH_GAL (Gallery) | 3:SLONNF(The MC in slot1 is unformat~); 6:FEM_NO(No)->44; 38:FEM_YES(Yes) | - |
| 27 | 0x603460 | FET_SG (Save Game) | 3:FES_FMS(Format Successful. Select O~); 6:FEM_OK(OK)->17 | - |
| 28 | 0x603540 | FET_SG (Save Game) | 3:FESZ_FF(Format Failed! Please check~); 6:FEM_OK(OK)->32 | - |
| 29 | 0x603620 | FET_SG (Save Game) | (no entries; progress/custom screen) | - |
| 30 | 0x603700 | FET_SG (Save Game) | 3:SLNSP(Insufficient free space on ~); 6:FEM_OK(OK)->32 | - |
| 31 | 0x6037E0 | FET_SG (Save Game) | 3:SLONDR(Insufficient free space on ~); 6:FEM_OK(OK)->32 | - |
| 32 | 0x6038C0 | FET_SG (Save Game) | 3:FES_SCG(Do you wish to save the cur~); 6:GMSAVE(Save Game)->17; 23:FESZ_CA(Cancel) | 17,25,28,30,31 |
| 33 | 0x6039A0 | FET_SG (Save Game) | 3:FES_NOC(MC is not inserted into slo~); 6:FESZ_CA(Cancel)->17 | - |
| 34 | 0x603A80 | FEH_LOA (Game) | 3:FES_NOC(MC is not inserted into slo~); 6:FESZ_CA(Cancel)->1 | - |
| 35 | 0x603B60 | FES_LOA (Load Game) | 3:FES_NOC(MC is not inserted into slo~); 6:FESZ_CA(Cancel)->1 | - |
| 36 | 0x603C40 | FES_DEL (Delete Game) | 3:FES_NOC(MC is not inserted into slo~); 6:FESZ_CA(Cancel)->1 | - |
| 37 | 0x603D20 | FEH_GAL (Gallery) | 3:""; 6:FEM_OK(OK)->0 | - |
| 38 | 0x603E00 | FEH_GAL (Gallery) | (no entries; progress/custom screen) | - |
| 39 | 0x603EE0 | FEH_GAL (Gallery) | 3:FES_PMM(Photo ready to be copied...~); 56:FESZ_CA(Cancel); 55:FEM_OK(OK) | - |
| 40 | 0x603FC0 | FEH_GAL (Gallery) | (no entries; progress/custom screen) | 54 |
| 41 | 0x6040A0 | FEH_GAL (Gallery) | (no entries; progress/custom screen) | 46 |
| 42 | 0x604180 | FEH_GAL (Gallery) | (no entries; progress/custom screen) | 47 |
| 43 | 0x604260 | FEH_GAL (Gallery) | (no entries; progress/custom screen) | 48 |
| 44 | 0x604340 | FEH_GAL (Gallery) | (no entries; progress/custom screen) | 26,53,54 |
| 45 | 0x604420 | FEH_GAL (Gallery) | 3:FEG_DL3(Do you wish to delete just ~); 6:FEG_DL4(One photo)->46; 6:FEG_DL5(All photos)->47; 56:FESZ_CA(Cancel) | - |
| 46 | 0x604500 | FEH_GAL (Gallery) | 3:FEG_DL2(Are you sure you wish to de~); 56:FEM_NO(No); 4:FEM_YES(Yes)->41 | 45 |
| 47 | 0x6045E0 | FEH_GAL (Gallery) | 3:FEG_DL1(Are you sure you wish to de~); 56:FEM_NO(No); 4:FEM_YES(Yes)->42 | 45 |
| 48 | 0x6046C0 | FEH_GAL (Gallery) | 3:FES_PM1(Are you sure you wish to co~); 56:FEM_NO(No); 4:FEM_YES(Yes)->43 | - |
| 49 | 0x6047A0 | FEH_GAL (Gallery) | 3:FES_NOC(MC is not inserted into slo~); 40:FESZ_CA(Cancel) | - |
| 50 | 0x604880 | FEH_GAL (Gallery) | 3:FES_NOC(MC is not inserted into slo~); 40:FESZ_CA(Cancel) | - |
| 51 | 0x604960 | FEH_GAL (Gallery) | 3:FES_NOC(MC is not inserted into slo~); 40:FESZ_CA(Cancel) | - |
| 52 | 0x604A40 | FEH_GAL (Gallery) | 3:FES_SSC(Save Successful. Select OK ~); 40:FEM_OK(OK) | - |
| 53 | 0x604B20 | FEH_GAL (Gallery) | 3:FES_CMP(Save failed! Check the MC i~); 6:FEM_OK(OK)->44 | - |
| 54 | 0x604C00 | FEH_GAL (Gallery) | 3:FEG_OVR(Are you sure you wish to ov~); 6:FEM_NO(No)->44; 4:FEM_YES(Yes)->40 | - |

**Code-driven transitions** (not in the table):
- **0x23A0B0, on select.** New Game (action 32) → 8 (a mission pack file exists) or 7. Mission pack (33) → 9.
  Load slot (21) → 12, only if slot state ∉ {1, 2}. Delete slot (21) → 13, only if slot state ≠ 1. Save slot
  (27) → 18. Format Yes (38) → 29. Gallery (55) → 40 or 6.
- **0x23D1C0, the MC state pump.** 14 → menu close + load, or error template 21. 15 → 16, or 21. 19 → 20, or
  error template 22. 29 → 19 (save mode) or 40, or error template 37/22. 33/34/35/36 → 32/1/10/11 when a card
  appears. 40–43 → 52/53/50/51/39/37.
- **0x23FEA0, the card watcher (every 200 ms).**
  - Card status 0 (no card): save mode → 33; from 10/12 → 35; from 8/9 → 34; from 11/13 → 36; gallery
    screens → 49/50/51.
  - Status 1 (unformatted): save mode on page 17 → 25.
  - Status 0xF: → 31. Status 8 or 0x18: → 30.
- **0x23AE00, save point.** FEM+0x6B (0x70050B) → +0x110 = 1, then page 32, or page 23 if cheats were used
  (`gp+0x1A18`).

**Empty screens** are progress or custom pages drawn by code:
- 2 Brief and 5 Map
- 6 Gallery view and 38 (camera)
- 14 loading, 15 deleting, 19 saving, 29 formatting
- 40 photo-save, 41 delete-one, 42 delete-all, 43 copy
- 44 (alias that `SwitchToNewScreen` turns into 38/39)

### PS2 vs PC (PC: 42 screens, 0x8CE008, stride 0xE2 with prev/parent bytes)

| Group | PS2 | PC |
|---|---|---|
| Shared | 0 Stats, 1 Game (Load/New/Delete), 2 Brief, 3 Audio, 4 Display, 5 Map, 7–9 new game / mission pack, 10–16 load/delete flow, 17–20 save flow, 21/22 message templates, 23 cheat warning | 0–5 and 6–22 (from 6 on, the PC number is one lower: PC 6 = PS2 7 … PC 22 = PS2 23) |
| **PS2-only** | 6 Gallery and 37–54 gallery photo/card screens; 24 Controller (type, vibration, invert); **memory card: 25, 26 unformatted → format?, 27 format OK, 28 format failed, 29 formatting, 30 SLNSP / 31 SLONDR insufficient space, 32 "save current game?", 33–36 no card (save/game/load/delete)**; Display entry `FED_POS` Screen Position (action 37); Audio entry `FEA_OUT` output (35) | – |
| **PC-only** | – | 23–25 restore-defaults confirms; 26 User Tracks (`FEA_MPM`/`FEA_AMS`/`FEA_SCN`); 27 Advanced Display (`FEM_LOD`, `FEM_FRM` frame limiter, `FED_WIS`, `FED_FXQ`, `FED_MIP`, `FED_AAS`, `FED_RES`); 28 Language; 29–32 PC save/load errors; 33 Options hub; **34 Main menu `FEM_MM` (Start/Options/Quit)**; **35 Quit confirm `FET_QG` (Yes = action 53)**; 36–40 controls/redefine/mouse/joypad; 41 Pause `FET_PAU` (Resume … Quit); PC Display also has `MAP_LEG` and `FED_GLS` |

PS2 has **no main-menu or pause page in the table**: both are the tab bar plus page 1 "Game".

## 2. Memory-card screens and states (Tier B success values)

Status codes. **MCERR** is written by MC 0x890250 (`sceMcGetInfo` + sync) and by the per-operation results:

| Value | Meaning |
|---|---|
| **0x1B** | OK |
| 0 | no card |
| 1 | unformatted (−2) |
| 3 | save dir missing (−4) |
| 0xD | format failed |
| 8 / 0xF | SLONDR (no space for a new save) |
| 0x18 | SLNSP |

The text mapping is done by 0x891080, which writes the message pointer to `MC+0xC84`.

Slot table, filled by the populate function:
- `0x83DEF0[8]` slot state (int): 0 = valid, 1 = empty, 2 = corrupt
- names at `0x83DF10` (stride 0x1E)
- date strings at `0x83E0E0` (stride 0x1E)

| Flow / state | Code | Success value to force |
|---|---|---|
| **Card poll / populate slots** (called by nearly every menu path, the 200 ms watchers 0x23FE10/0x23FEA0, front-end open 0x233620, `MemCardAccess` 0x23D1C0) | MC **0x893180**`(MC, 0)` | return **0x1B** (MCERR = 0x1B) and fill the 3 slot arrays from host files. Return 0 → no-card screens 33–36/49–51. 1 → format prompts 25/26. 0xF → 31. 8/0x18 → 30. |
| Boot autoload probe | main 0x246670 → MC **0x890070**`(MC, 0)`. If nonzero, slot = MC 0x892270 (= `gp+0x12C4`) → `gp+0x774`, then jump straight into the load path. | return **0** for a normal boot. Returns 1 only after reading a 0x148-byte header (0x88FE60/0x88FA20/0x88F530/0x88FC00). |
| Boot "Checking memory card" loop (`MCDNCK`/`MCDNSP`/`MCGNDP`, Retry/Continue) | 0x240A10 → MC **0x893860**: 0 = ok, 1/2 = no space, 3 = no card | **Dead in v3.00.** Boot 0x245770 calls it only if 0x2459C0 is nonzero, and 0x2459C0 always returns 0 (`daddu v0,zero,zero` at 0x2459E8). If it is ever reached, force 0x893860 → 0. |
| Card init | 0x2459C0 → MC 0x890060 = `j 0x3D7A80` → 0x534278 (sceMcInit wrapper) | leave as is |
| Load slot (page 14) | 0x23D1C0 case 14 → MC **0x88FC70**`(slot)` (→ 0x88FE60 checksum load) | **nonzero** → message `FELD_WR`, FEM+0x6C = 1, menu closes, restart. 0 → template 21 `FES_LCE`. |
| Load after restart | 0x243150: `mc.nm` → 0x3C7230 (header: MC 0x88FA20 ≠ 0, 0x88FC00 ≠ 0 and `gp+0x12DC` == 0 → 1), then MC **0x88E820** `GenericLoad(&verFlag)` | **nonzero = success** (`FESZ_LS`, reapplies screen position 0x3C7140). 0 → 0x240910 `FES_LOE`/`FES_LOC`, then new game. |
| Save (page 19) | 0x23D1C0 case 19 → MC **0x893EC0**`(MC, slot)` (space check, mkdir, `GenericSave` 0x88E480) | **MCERR == 0x1B** → page 20. Otherwise 0x891080 picks the text → template 22 (`FES_CMP`/`SLONPH`/`SLONDM`/`FES_NIM`). Mission pack: `SCR%d.SCM` must exist. |
| Delete (page 15) | MC **0x8943D0**`(MC, slot, 0)` | **MCERR == 0x1B** → page 16, otherwise template 21 `FES_DEE` |
| Format (page 29) | MC **0x8903C0**`(MC, 0)` | **returns 0x1B** → page 19 (save mode) or 40. 0xD → 37/22 `FESZ_FF`. |
| No-card pages 33–36 | 0x23FE10 (cached 0x893180) | nonzero → auto-continue to 32/1/10/11 |
| Space check (only after a failure) | MC 0x891690(MC, 0, mode): 0 = ok, 1 = gallery, 2 = mpack, 3 = slot | 0 |
| Gallery (`GALLERY.DAT`) | photo count 0x241EF0, MC 0x891500/0x892E50/0x8913F0/0x893CE0 | outside save Tier B |

**Simplest Tier B.** Override the MC-overlay functions 0x893180, 0x88FC70, 0x893EC0, 0x8943D0 and 0x8903C0 to
read and write host files, set MCERR = 0x1B and fill the slot arrays. Also return 0 from 0x890070. Every
menu screen then follows its success path.

These overrides must be registered in the **MC overlay table**: the menu loads `mc.nm` on open (0x23AE00,
strings at 0x666098/0x6660A0).

**Pitfall.** Pages 14, 15, 19 and 29 run their operation on the **second** frame: the latch flags
`gp+0x740/0x738/0x73C/0x734` are set to 1 on the first frame. Keep this one-frame delay.

## 3. Action dispatch and where to add Exit Game

| Function | Address | Confidence |
|---|---|---|
| `CMenuManager::Process` | 0x23A030 → 0x23E260 (map), 0x23EDA0, 0x23D1C0 (MC), 0x23AE00 (open/close: Start, +0x36, +0x37, save menu) | high |
| `UserInput` (pad → nav/select/back, tab bar) | **0x23EDA0** | high |
| `ProcessUserInput` / select dispatch | **0x23A0B0**`(this, down, up, select, ?, leftRight)`. Switch on the entry action. 0x23B400 handles toggles. 0x23B620 handles sliders (14 brightness +0x40 0..384, 15 radio vol +0x59, 16 SFX +0x58). | high |

**Select dispatch in 0x23A0B0.** Action ids:

| Id | Behaviour |
|---|---|
| 4, 5, 6 | go to the target |
| 0x39 | go to the target, reset gallery |
| 0x16 | new game: `RESTART`, 0x23B2F0 sets +0x69/+0x36 |
| 0x17 | close the menu (+0x36 = 1) |
| 0x15 | load/delete slot |
| 0x1B | save slot |
| 0x20 / 0x21 / 0x22 | new game / mission pack / load mission pack |
| 0x25 | screen-position edit |
| 0x26 | format |
| 0x27, 0x28, 0x37, 0x38 | gallery |
| 0x1A | page 3 |

Left/right handling: 0x23 audio output, 0x1D radar, 0x13 radio station (0x23B9B0), 2 stats.

Toggles in 0x23B400:

| Id | Field |
|---|---|
| 0x11 | EQ +0x5A |
| 0x12 | autotune +0x55 |
| 0x24 | vibration +0x24 |
| 8 | controller type +0x35 |
| 7 | invert look `gp+0x7C8` |
| 0x1E | HUD +0x25 |
| 0x0D | widescreen +0x4F |
| 0x1C | map legend +0x4E |
| 0x0C | subtitles +0x48 |
| 0x0B | `gp-0x238C`, not used by any table entry |

**Unknown ids, e.g. 0x3A, fall through harmlessly.**

**There is no Quit anywhere on PS2.** "Resume" is Triangle on the tab bar (0x23EDA0 sets +0x36 = 1;
0x23AE00 closes the menu) or action 0x17. The PS2 GXT has `FEP_QUI` = "Quit Game" (hash 0x14123F80) but no
confirm text (`FEQ_SRE` and `FET_QG` are absent).

**Recommended Exit Game hook** (medium-high confidence). It covers boot and pause, because both use page 1:
1. At init (main `.data`, no overlay needed), write entry 3 of page 1 at **0x601DDE**:
   `3A 'FEP_QUI\0' 00 00 00 0000 0000 01 00`. Entry 4 (0x601DF0) is already zero and ends the list. Then set
   0x6662E0 = −1 to drop the count cache.
2. Override **0x23A0B0**. If `select != 0` and the current entry's action is 0x3A, run the exit confirm (a
   host-side dialog, or rewrite a template screen the way 0x239E60 does, using a host-supplied text key via
   `CText::Get` 0x18ED90). Otherwise call the original.
3. PS2 menu settings are saved only inside save games: `SaveSettings` 0x2412D0 is an empty stub. Exit should
   persist the FEM fields itself if wanted.

## 4. Screen position and other CRT/PS2 options

| Option | Storage | Code | Confidence |
|---|---|---|---|
| **Screen Position** (`FED_POS`, page 4 entry 5, action byte at **0x6020A2**) | X = FEM+0xFC (**0x70059C**), −256..256, step 4 (D-pad L/R). Y = FEM+0x100 (**0x7005A0**), −50..50, step 1 (U/D). Edit mode is +0x176 (0x700616). | Action 0x25 toggles the mode. Page-4 input is in 0x23BA50. Applied through 0x2412E0 → **0x512950**(dx, dy), which adds base `gp+0x167C`/`gp+0x1680` (0x66CEEC/0x66CEF0) and ORs DX (bits 0–11) and DY (bits 12–22) into 8 GS DISPLAY shadows at 0x82A438/460/758/768/788/7B0/7C8/7D8. After a load, 0x3C7140 reapplies it unless both values are −9999. | high |
| Native recommendation | Hide the entry: write 0 to 0x6020A2 (it is the last entry, so this ends the list), then drop the count cache. Make 0x512950 a no-op, or have the GS presenter ignore DISPLAY DX/DY. Force 0x70059C/0x7005A0 to 0 after loads. | | |
| Widescreen | FEM+0x4F (0x7004EF), action 0x0D | 0x23B400 | high |
| Brightness | FEM+0x40 (int 0..384), action 0x0E | 0x23B620 | high |
| Audio output (`FEA_OUT`, PS2-only) | FEM+0x57 (0..2) → 0x581400 | 0x23A0B0 left/right | high |
| Controller type / vibration | +0x35 / +0x24 (vibration pulses through 0x2477A0) | 0x23B400 | high |
| Unreferenced toggle 0x0B | `gp-0x238C` (0x6694E4) → 0x5A0AC0/0x5A0B00 (also on menu close) | 0x23B400, 0x23AE00 | low (purpose unknown) |

After a load, 0x243150 pushes the saved audio settings from 0x7004F5..0x7004FB to the audio manager 0x88A800.

## Open points
- The table targets in templates 21, 22 and 37 are rewritten at run time. A screen dump taken at boot shows
  target 0 for them.
- I did not trace what the boot autoload (0x890070 = 1) is for. It looks like the resume-after-restart or
  mission-pack path (`gp+0x12DC`, `gp+0x12C4`).
- `gp-0x238C` toggle (action 0x0B): purpose unknown.
