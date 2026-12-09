# Void Wheels: PS2 offsets for the design TODOs (SLUS-20946 v3.00), 2026-11-29

This resolves the TODOs in `void-wheels-native-design_2026-11-29.md`. That design doc was not edited.

**Method.** I ran read-only Ghidra headless scripts on both projects (`-readOnly -noanalysis`): PS2 `GTA_SA_SLUS20946` `/SLUS_209.46` and PC `GTA_SA_PC10`. The scripts are DecompileList, DecompRange, RefHisto, OffsetScan, Disasm and GrepCases, and they live only in the session scratchpad. `MAIN.SCM` was read as bytes and not changed. gp = 0x66B870. The decompiler writes `xGp0000NNNN` for gp + NNNN.

Every PS2 task type I checked has the same value as on PC: 0xCA, 0x133–0x135, 0x19F, 0x3F8–0x3FA, 0x3FE, 0x517, 0x518, 0xF1, 0xFE, 0x640–0x643. The PS2 task vtable has an 8-byte header, so `GetTaskType` is at **vtable+0x18** (PC vtable+0x10). The PS2 `GetNext`/sibling slot is vtable+0x10.

## Table

| Item | PC 1.0 addr/offset | PS2 addr/offset | Conf. | Evidence |
|---|---|---|---|---|
| `CWorld::Players[n]` | 0xB7CD98, stride 0x190 | 0x70A160, stride 0x1BC | high | `FindPlayerPed` 0x2640A0 |
| **Player state** `m_nPlayerState` (u8: 0 playing, 1 wasted, 2 busted) | Players+0xDC (0xB7CE74) | **Players+0x108 (0x70A268)** | high | Opcode 0256 handler (PS2 0x30BFD0): `*(u8*)(n*0x1BC+0x70A268)==0`. Opcode 0117-style handler (0x1FE560) tests `==1`. `CGameLogic::Update` (PS2 0x2A0520, PC 0x442AD0) runs its death/arrest logic only when the state is 0, then resets 0x70A268=0 on respawn. On PC the same loop tests 0xB7CE74. |
| Ped state `m_nPedState` (0x36 die, 0x37 dead, 0x3F arrested) | ped+0x530 | **ped+0x568** | high | Same `CGameLogic::Update` loop |
| **In-vehicle flag** (on foot = clear) | ped+0x46C bit 0x100 | **ped+0x4A5 bit 0x01** (u32 ped+0x4A4 & 0x100) | high | `FindPlayerVehicle` 0x263E40 matches PC 0x56E0D0 |
| `CPed::m_pVehicle` | ped+0x58C | **ped+0x5CC** | high | Same function, and `CGameLogic::Update` |
| Remote-control vehicle | Players+0xB0 | Players+0xAC (0x70A20C) | high | `FindPlayerVehicle` |
| **Attached-to** `m_pAttachedTo` | ped+0xFC | **ped+0xFC (unchanged)** | high | First test in `ProcessWeaponSwitch` on both builds (PS2 0x1A3210, PC 0x60D850). Also read by PS2 pad helper 0x249BC0. |
| `CPed::m_pIntelligence` | ped+0x47C | **ped+0x4B4** | high | Passed to `GetTaskJetPack`/`GetTaskUseGun` in 0x1A3210 |
| `CPedIntelligence` → `CTaskManager` | intel+4 | **intel+4** | high | All PS2 getters 0x481840–0x481DA0 pass `param_1+4` |
| `CTaskManager` layout | primary[5] +0x00, secondary[6] +0x14 | same | high | PS2 0x4601C0 `GetTaskSecondary(i)` = `*(tm+0x14+i*4)`. PS2 0x45FE40 `GetActiveTask` loops primary[0..4]. |
| `FindActiveTaskByType(tm,type)` | 0x681740 | **0x45FEF0** | high | Same body: walks the first non-null primary chain, then the 6 secondaries. 159 callers. |
| `FindTaskByType(tm,primarySlot,type)` | 0x6817D0 | **0x460050** | high | `GetTaskHold`-style getter 0x481790 calls it with slots 4/3/1/2. Mission cleanup calls (3, 0x640) on both builds. |
| `GetSimplestActiveTask(tm)` | 0x6819D0 | **0x45FE90** | high | Used by the swim/jetpack/climb getters |
| **Jetpack** `GetTaskJetPack` (type 0x517) | 0x601110 | **0x481B90** (arg = intelligence) | high | Type 0x517. Opcode **0A0C** handler (PS2 0x59A4C0) returns `0x481B90(Players[n].ped->intel) != 0`. |
| **Swim** `GetTaskSwim` (0x518) | 0x601070 | **0x481A70** | high | Simplest active task, type 0x518 |
| **Climb** `GetTaskClimb` (0xFE) | 0x601180 | **0x481C60** | high | Type 0xFE |
| In air (0xF1) | 0x601150 | 0x481C00 | high | Type 0xF1 |
| Fight (0x19F) / UseGun (0x3F9) / Throw (0x3FA) / Hold (0x133) | 0x6010A0 / 0x600F70 / 0x600FB0 / 0x600FF0 | 0x481AD0 / 0x4818B0 / 0x481920 / 0x481990 | high | Same type constants |
| **Phone** task `CTaskComplexUseMobilePhone` (1600 = 0x640) | `FindActiveTaskByType(…,1600)` | **`0x45FEF0(ped+0x4B4 → +4, 0x640)`**. Script cleanup finds it in primary slot 3 with `0x460050(tm,3,0x640)`. | high | PS2 mission cleanup 0x1F5820 (= PC 0x468560) uses `0x460050(intel+4,3,0x640)` and checks type 0x640. `CreateNextSubTask` is 0x422E60 (subtasks 0x641–0x643). |
| **Goggles** task (1604 = 0x644) | `FindActiveTaskByType(…,1604)` | `0x45FEF0(tm,0x644)` | medium | Task numbering is identical, but I didn't locate a goggles task object on PS2 |
| **Enter/exit vehicle** | – | Use `ped+0x568` (ped state) or `0x45FEF0` with the PC enter/leave-car type IDs (unchanged numbering) | low-medium | I didn't decompile a PS2 enter-car task. The ped-state values for enter/exit were not checked. |
| **Mission weapon-cycle lock** | Pads+0x11D | **Pads+0x7D (0x70173D), u8; 1 = cycling disabled** | high | PS2 opcode **0992** handler (0x527B60 switch, code at 0x528DF0): `CollectParameters(2)`, then `GetPad(p0)+0x7D = (p1==0) ? 1 : 0`. So it is `SET_PLAYER_CYCLE_WEAPON_BUTTON(player, enabled)` and the byte means "disabled". Read only by `CycleWeaponLeft/RightJustDown` 0x24A480/0x24A4D0. Cleared by `CPad::Clear` 0x247610 and mission cleanup 0x1F5820, which clears +0x78..+0x7F (= PC +0x118..+0x11F). |
| Controls-disabled word | Pads+0x10E | Pads+0x6E (u16) | high | Note: opcode **09E7** `IS_PLAYER_CONTROL_ON` (PS2 0x59A4C0) tests only **bit 0x20** of Pads+0x6E. The pad functions treat any non-zero value as disabled. |
| **Apply weapon slot** | `ProcessWeaponSwitch` tail → `RemoveWeaponAnims` 0x5F0250 + `MakeChangesForNewWeapon(type)` 0x60B460 | **0x1A3210 applies it.** At LAB_0x1A3650 the tail runs even when no cycle button was pressed. If `playerData(ped+0x4B8)+0x20 != ped+0x758`, it calls `0x306970(-1000.0f, ped, oldSlot)` (`RemoveWeaponAnims`) and then **0x1A3750(ped, chosenSlot)** → 0x1A3790(ped, m_aWeapons[slot].type) (`MakeChangesForNewWeapon`). | high | Decompile of 0x1A3210 against PC 0x60D850. See the caveats below. |
| `CPed::SetCurrentWeapon(slot)` | 0x5E61F0 | **0x1992E0** | high | Body is identical: removes old model 0x198910, writes ped+0x758 and playerData+0x20, adds model 0x198780. The symmap row 0x198780 is wrong: that is the weapon-model add helper (PC 0x5E5ED0). |
| `CPed::SetCurrentWeapon(type)` | 0x5E6280 | **0x1993B0** (inlined slot version) | high | `GetWeaponInfo(type,1)+0x14` = slot, then the same body. 49 callers. |
| `CDarkel::FrenzyOnGoing` | thunk 0x15635C0 | 0x2D18A0 (gp+0xDB8 ∈ {1,4}) | high | First test in 0x1A3210 |
| `CAudioEngine` instance | `AudioEngine` 0xB6BC90 | **0x88A800** | high | Passed as `this` by script handlers |
| `CAERadioTrackManager` instance | 0x8CB6F8 | **0x8824C0** | high | Audio-engine radio wrappers pass 0x8824C0 |
| **Retune to station N** | `CAudioEngine::RetuneRadio` 0x507E10 → 0x4E8290 (writes mgr+0x7C) | **0x581640(0x88A800, id)** → 0x566390 (writes mgr+0x78; while paused it writes mgr+0x74 + time) | high | PS2 opcode **041E** handler (0x32FFB0): `if (p0 != -1) 0x581640(0x88A800, (s8)p0 + 1)`. **Internal ID = script ID + 1** (1 = Playback FM … 11; **12 = radio off** on PS2, because there are no user tracks). Guarded by 0x581BD0 (= PC 0x4DBEC0 check). |
| **Current station** | mgr+0xE9 (`GetCurrentRadioStationID` 0x507040 → 0x4E83F6) | **mgr+0xE1 = 0x8825A1** (s8, -1 is reported as 12). Getter **0x581730** → 0x566780. | high | PS2 opcode **051E** handler (0x3A8060) returns `0x581730(0x88A800) - 1`. The retune check uses +0xE1 the same way PC uses +0xE9. |
| StartRadio(station, bass) | 0x507DC0 → 0x4EB3C0 | 0x581590 → 0x565700(mgr, id, bass(mgr+0xE2), 0) | high | Wrapper shape, and the retune check calls 0x565700 |
| Station retune check (D-pad) | `CAERadioTrackManager` 0x4EB660, tests 0x5405B0/0x5405E0 | **0x567880**. Tests **0x24A400** (next: `+0x10==0 && +0x38!=0`, i.e. DPadUp) and **0x24A440** (prev: DPadDown +0x12/+0x3A). Wraps modulo 12. Retune delays are 1500 ms, then 2000/4000 ms. | high | Same structure as PC. PS2 offsets are PC−8 (+0x68/+0x6C/+0x78/+0xA9/+0xE1/+0xE2). |
| **Vehicle radio type** | `(*0x405B0E())+0x1B` (player-vehicle audio settings) | **`*(u32*)0x66D124` (gp+0x18B4, returned by 0x56F8A0); settings+0x17**: 0 = civilian. | medium-high | PS2 0x56A470 (= the PC gate in 0x4EB660) accepts {0,2,3}. 0x567880 returns early if +0x17 != 0. I didn't recover the per-vehicle offset (PC veh+0x1D3); the PS2 static pointer is what the game itself uses. |
| **Player is driver** | veh+0x460 `m_pDriver` | **veh+0x468** | high | `CGameLogic::Update` on both builds (`veh->driver == player` → clear) |
| **Camera mode** `TheCamera.Cams[ActiveCam].Mode` (u16) | 0xB6F028+0x174+0xC (Cams[0] 0xB6F1A8) | **0x6FF090 + ActiveCam(u8 @0x6FF0E9)×0x238 + 0x180**; Cams[0] = **0x6FF210** | high | PS2 0x21AFE0/0x21B030 read `*(s16*)(cam + ActiveCam*0x238 + 0x180)`. About 50 `lh 0x180(...)` reads in `CCamera` code. Read ActiveCam rather than assuming Cams[0]. |
| Player weapon camera mode (vanilla exclusion) | 0xB6F858 | 0x6FF8C0 | high | 0x1A3210 |
| Script globals `ScriptSpace` | 0xA49960 | **0x6B2770** (probably) | medium | The script init 0x1F8B30 zeroes from 0x6B2770 |
| **Script global $1513** | ScriptSpace+0x17A4 | **unresolved / likely unused** | – | `MAIN.SCM` (`Runtime\run_2026-11-28\DATA\SCRIPT`, 3,133,206 B; header `02 00 01 10 AB 00 00` = globals area 0xAB10 B) has **0** occurrences of `02 A4 17`. PS2 v3.00 never addresses $1513 as a plain global. Naming the variable needs a PC 1.0 `main.scm`, which this project doesn't have (only the exe). Suggest dropping W9 on PS2 or mapping it by meaning once it is identified. |

## Caveats for the weapon path (0x1A3210)

- The early block, including the cycle input and the out-of-ammo auto-switch, runs only if all of these hold: `FrenzyOnGoing()==0`, `ped+0xFC==0` (not attached), and no jetpack task. The final apply at 0x1A3650 runs regardless.
- **The out-of-ammo block can overwrite the chosen slot.** If the *current* weapon's `m_nTotalAmmo` (slot +0xC, i.e. ped+0x5EC+slot*0x1C) is below 1, the game picks a lower slot.
- **The apply is deferred, not dropped, while `GetTaskUseGun` (0x4818B0) is active.** This applies when its +0x10 state is 2 or 3, or when the state is 4 and +0x2C != 0. Writing `playerData+0x20` and letting 0x1A3210 apply it on a later frame is therefore safe.
- `ped+0x75C != 0` (PC +0x71C) or playerData flags +0x34 bit 3 / +0x35 bit 3 / +0x85 skip only the cycle input.

## Lockout summary (replaces the TODO items in §4.5)

- Player not playing: `u8 @0x70A268 != 0` (Players[0]). Ped dead or arrested: `ped+0x568 ∈ {0x36,0x37,0x3F}`.
- On foot: `(u8 @ped+0x4A5 & 1) == 0`. Attached: `u32 @ped+0xFC != 0`.
- Task lockouts: `0x481B90(intel)` jetpack, `0x481A70` swim, `0x481C60` climb, `0x45FEF0(intel+4, 0x640/0x644)` phone/goggles. Here `intel = u32 @ped+0x4B4`. These are guest calls; a host-side read must walk `tm+0x00..0x10` and `tm+0x14..0x28` chains and call vtable+0x18 (`GetTaskType`) and vtable+0x10 (next).
- Radio wheel extras:
  - `u32 @0x66D124 != 0` and `u8 @(that)+0x17 == 0` (civilian radio)
  - `u32 @(ped+0x5CC)+0x468 == ped` (driver)
  - Commit with `0x581640(0x88A800, scriptId+1)`
  - Current station = `s8 @0x8825A1` (internal: 1..11, 12 = off)
