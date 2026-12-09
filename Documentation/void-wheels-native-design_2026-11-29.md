# Void Weapon Wheel and Void Radio Wheel: study and native C++ design

_2026-11-29. Design only: nothing is implemented. Unless marked as confirmed, every PS2 address below comes from
`Analysis\pc10-vs-ps2-mapping_2026-11-28.md` and `Analysis\symmap\ps2_symbols.csv`. "TODO" means the item still
has to be found in Ghidra (`GTA_SA_SLUS20946`)._

## 0. Credits, licensing, method

- **Authors.** Void Weapon Wheel 1.5 is by **VoidTheMage** (libertycity.net/user/void, YouTube
  @VoidTheMage_Mods). Its `Source.txt` points to `github.com/VoidTheMage/VoidWeaponWheel`. Void Radio Wheel
  0.7 BETA is by **void896**, which appears to be the same author.
- **License.** Neither package states a license. I did not open the GitHub repository, because downloading was
  out of scope. **Treat both mods as all rights reserved.**
- **What the port reuses.** The port reimplements only the observed *behaviour* in new C++: slot order, angle
  math, timings and lockout rules. It copies no code, bytecode, textures (`weapvww.txd`, `slotvww.txd`,
  `slotrad.txd`), sounds (`*.mp3`) or text (`WeaponNames.fxt`, `RadioNames*.fxt`). It should credit the author in
  the port's credits and README as "wheel behaviour inspired by Void Weapon Wheel / Void Radio Wheel by
  VoidTheMage". Before shipping any of the mod's assets or literal code, ask the author for permission.
- **How I read them.** The work was read-only. The `.cs` files are compiled CLEO bytecode, not C#. I decoded them
  statically with a PowerShell disassembler written in the session scratchpad. It uses the Sanny Builder opcode
  table `sa.json` already on disk (`Downloads\ProjectEagle_Release\...\.config\sa.json`) and reads each file as
  bytes. I didn't execute or extract anything from the mod folders. The `.asi` was read only for its strings and
  exports. The PC addresses that the mods patch were checked against bytes in `Analysis\pc10\gta_sa_pc10.exe`
  (PE section mapping, read-only).

## 1. Inventory

### Void Weapon Wheel 1.5 (`void-weapon-wheel_1782193618_527119`)
| File | What it is |
|---|---|
| `VoidWeaponWheel_1.5\cleo\VoidWeaponWheel.cs` (10.5 KB) | Logic script `VWWMAIN`: input, lockouts, selection, slow motion, weapon apply. Needs CLEO 4 + CLEO+. |
| `cleo\WeaponWheelUI.cs` (8.4 KB) | Draw script: wheel, icons, ammo, names, filter, sounds. Streamed by the logic script, which passes a shared config block. |
| `cleo\VoidWeaponWheel.asi` (262 KB, native x86, not run) | Exports `Get/SetWeaponWheelState`, `Get/SetCameraControlState`, `Get/SetCanAttackState`, `GetHasPadInHands`, `GetMapPadOneToPadTwo`. Links to GInputSA (`IGInputPad`). Blocks attacking and camera control while the wheel is open, and handles local 2-player. |
| `cleo\VoidWeaponWheel.ini` | About 50 options (keys, slow motion, timings, colours, layout, slot order). Section 2 summarises them. |
| `cleo\cleo_text\WeaponNames.fxt`, `OptionalFiles\LanguageOptions\{EN,PT}` | Weapon names keyed `VWW<type>`. |
| `models\txd\weapvww.txd`, `slotvww.txd`; `OptionalFiles\BorderlessIcons\*`, `Carcer City\*` | Icons and slot art; Carcer City colour preset. |
| `cleo\audio\{open,close,select}VWW.mp3` | Optional custom sounds. By default it uses frontend events instead (see below). |
| `Read-me.txt`, `Leia-me.txt`, `Source.txt` | Credits, install notes, exports API, GitHub link. |

### Void Radio Wheel 0.7 BETA (`void-radio-wheel_1760801428_949046`)
| File | What it is |
|---|---|
| `VoidRadioWheel_0.7(BETA)\cleo\VoidRadioWheel.cs` (31 KB, about 6 KB of code then data) | Logic: input, lockouts, selection, live retune, slow motion, radio code patches. |
| `cleo\RadioWheelUI.cs` (4 KB) | Draw script: 12 or 13 station sprites in a circle, highlight, name text. |
| `cleo\VoidRadioWheel.ini` | Keys, slow motion, timings, layout, `AllowPassengerSetRadio`, `ShowUserTrackRadio`, station→slot order. |
| `cleo\cleo_text\RadioNames(EN).fxt`, `OptionalFiles\LanguageOptions`, `Original Radio Extender\*` | Names and compatibility variants. |
| `models\txd\slotrad.txd`, `cleo\audio\{open,close,select}.mp3` | Station logos and sounds. |

Neither mod includes source code. Both need CLEO+; SA-MP is detected and can be disabled.

## 2. How the mods work (summary)

### 2.1 Weapon wheel logic (`VWWMAIN`)
1. **Startup.**
   - Loads the `.asi` and reads the ini into a shared struct.
   - Builds a 12-entry *wheel position → weapon slot group* table (`[slots]`). Wheel position 1 is at the top,
     then clockwise in 30° steps. The defaults are pistol, melee, shotgun, SMG, thrown (+detonator),
     special2 (parachute/goggles), fist, gifts, heavy, assault, rifle, special.
   - Detects `KeepNoAmmo.SA.asi`, `GInputSA.asi` and a script named `REAL_M`.
   - Streams the UI script, then patches the game:
     - **0x60D8C6 and 0x60DA85** (inside PC `CPlayerPed::ProcessWeaponSwitch` 0x60D850): two conditional `jz`
       become unconditional `jmp` to the same targets. I confirmed this from the PC bytes. Their effect is that
       the vanilla L2/R2 and mouse-wheel cycling block never runs. The mod does all switching itself.
     - **0x540AE0** → `mov eax,0; ret`. This is a PC `CPad` query that, depending on pad mode (+0x10A), returns
       LeftShoulder1 (modes 0/1), Triangle (mode 2) or Circle (mode 3). The mod forces it to false. Its name is
       TODO in plugin-sdk/gta-reversed.
2. **Per frame.**
   - Finds the player ped (`FindPlayerPed` 0x56E210) and remembers the last non-fist weapon.
   - If the **lockout** test (2.3) fails, it cancels: restores the time scale and camera control, and sets wheel
     state 0.
3. **Open.** The trigger depends on the device:
   - *KBM:* hold `PrimaryKey`/`SecondaryKey` (Tab/Q). Opening is refused while the right mouse button (aim) is
     held.
   - *Pad:* hold the cycle-left shoulder. That is SCM button 5 (LeftShoulder2) in pad config 0. With
     `InvertShoulderButtons` it is RightShoulder2 or LeftShoulder1. Opening is refused while the other "aim"
     shoulder (button 6, RightShoulder1) is held.
   - *Scroll mode:* the mouse wheel opens the wheel in step mode.
   - The wheel opens only after the button is held longer than `DelayToOpenWheel` (150 ms). A shorter tap
     **toggles between the fist and the last held weapon**.
4. **While open.**
   - It sets `ms_fTimeScale` with opcode 015D to `SlowMotionSpeed` (0.25). Scroll mode does this only when
     `SlowMotionWithScroll` is set.
   - It calls `SetCanAttackState(0)` and turns camera control off (`SET_CAMERA_CONTROL 0` plus the ASI), so mouse
     and stick drive the cursor instead of the camera.
   - Its deselect timers use script `TIMERA`, which runs on game time. The mod therefore multiplies them by the
     slow-motion factor.
5. **Selection.**
   - *Mouse:* the mouse delta is accumulated into a normalised direction vector. A new direction is taken only
     when the per-frame movement is above 4.5 and differs from the current one by more than 100. The heading
     from `GET_HEADING_FROM_VECTOR_2D(-x, -y)` gives `pos = floor(heading/30 + 1.5)`, wrapped so 13 becomes 1.
     Slot 1 covers −15°..+15° at the top. If the mouse stays still for `DeselectTimeMouse` (1200 ms), the
     selection is cleared.
   - *Stick:* uses the **right** stick (opcode 0494). It needs a magnitude above 100 (of ±128) and uses the same
     angle formula. After release, the selection clears after `DeselectTimeController` (1000 ms).
   - *Scroll:* ±1 per notch with wrap-around. The wheel closes after `DeselectTimeScroll` (450 ms).
   - *Empty slots:* with `SkipEmptySlots`, an empty wheel position snaps to the nearest occupied position by
     angular distance, searching both directions.
   - *Detonator:* `DetonatorKey` (E), or the pad button while open, flips the "thrown" position between the
     explosive and the detonator (slot 13). With the wheel closed, E is also a hotkey (with camera-mode checks).
6. **Commit (on release).**
   - If a position is selected, it uses `GET_CHAR_WEAPON_IN_SLOT` → **`SET_CURRENT_CHAR_WEAPON` (01B9)**, which
     is PC `CPed::SetCurrentWeapon(eWeaponType)` 0x5E6280.
   - If nothing is selected, it does the fist/last-weapon toggle.
   - Then it restores the time scale **to a hard-coded 1.0**, restores the camera, and calls
     `SetCanAttackState(1)` and `SetWeaponWheelState(0)`.
7. **UI script.**
   - Draws the background filter and 12 slot sprites at `centre + R·(cos, sin)` with
     `GET_FIXED_XY_ASPECT_RATIO`.
   - Draws the icon by model name + `ICON` from `weapvww.txd` (`CTxdStore`, `RwTexDictionaryFindNamedTexture`).
   - Draws the name `VWW<type>` from the fxt and ammo as "clip  -  total". The clip comes from
     `CWeaponInfo::GetWeaponInfo` 0x743C60 with the ped's weapon skill (call 0x5E3B60).
   - Optional rules: ammo of 10000 or more is hidden, and flamethrower ammo is shown /10.
   - Sounds come from `CAudioEngine::ReportFrontendAudioEvent` (0x506EA0 on `AudioEngine` 0xB6BC90) unless
     custom mp3s are enabled.

### 2.2 Radio wheel logic
- **Patches at start.** These are PC addresses, confirmed from the PC bytes:
  - **0x5405B0 / 0x5405E0** → `return 0`. These are the PC pad tests "DPadUp just down" and "DPadDown just down"
    (+0x10/+0x40 and +0x12/+0x42). The radio code calls them at 0x4EB72A and 0x4EB753. Effect: the vanilla
    D-pad station change is disabled.
  - **0x4EB7E4 NOP×18**: removes a `ReportFrontendAudioEvent(0x22)` call (the retune sound).
  - **0x4EB80D+1, 0x4EB814+1, 0x4EB81C+2 → 0**: sets the retune delays of 4000, 2000 and 1500 ms to zero, so
    the change is instant.
  - **0x4EA044+4**: changes the radio volume used when `CTimer` slow motion is active from −100 dB (muted) to
    −4 dB. It is put back to −100 on close. Without this, the radio is muted during the wheel's slow motion.
  - `RadioWheelUI` **NOPs 0x53E4FA**, the call to `CAudioEngine::DisplayRadioStationName` (0x507030). This hides
    the vanilla station name while the wheel shows its own.
- **Open.** Hold Tab, scroll the mouse wheel, or hold a pad D-pad button: SCM button 9 (DPadDown) in pad config
  0, otherwise 10 (DPadLeft). The 150 ms tap/hold rule applies, and **a tap selects the next station**.
- **Selection.** Same mouse/stick/scroll maths as the weapon wheel:
  - 12 positions at 30°, or 13 positions at 27.69° when User Track Player is shown.
  - Positions come from `[slots]`: PLAYBACK 0, KROSE 1, KDST 2, BOUNCE 3, SFUR 4, RLS 5, OFF 6, RADIOX 7, CSR 8,
    KJAH 9, MASTER 10, WCTR 11, TPLAYER optional.
  - **The station is applied live while hovering**: `SET_RADIO_CHANNEL` (041E) runs whenever the highlighted
    position changes. `GET_RADIO_CHANNEL` (051E) gives the current station when the wheel opens.
- **Slow motion.** Same as the weapon wheel (0.25, restored to 1.0).

### 2.3 Lockout conditions (complete list from the bytecode)
**Weapon wheel**: the wheel can't open, or it closes with no change, when any of these is true.

| # | Check (opcode / memory) | Meaning | PC 1.0 address |
|---|---|---|---|
| W1 | `09E7 NOT IS_PLAYER_CONTROL_ON` | Script or cutscene disabled player controls | `CPad::DisablePlayerControls` Pads+0x10E (0xB73566) |
| W2 | `0256 NOT IS_PLAYER_PLAYING` | Player dead, busted or leaving the game | `CWorld::Players[n].m_nPlayerState` (0xB7CD98 + stride 0x190; field offset TODO) |
| W3 | `044B NOT IS_CHAR_ON_FOOT` | In or entering a vehicle. No wheel in cars, so no drive-by weapon choice. | ped `bInVehicle` / `m_pVehicle` |
| W4 | read ped **+0xFC** ≠ 0 | `CPhysical::m_pAttachedTo` set (attached to a car or object, for example scripted seats and cranes) | ped+0xFC |
| W5 | `GetPad(n)` (0x53FB70) **+0x11D** byte == 1 | **Mission weapon-cycle lock**, set by opcode `0992 SET_PLAYER_CYCLE_WEAPON_BUTTON`. This is the mechanism missions use (OG Loc style restrictions). Vanilla `CycleWeaponLeftJustDown` checks the same byte (confirmed at 0x540610). | Pads+0x11D |
| W6 | `0A0C IS_PLAYER_USING_JETPACK` (unless `AllowOnJetpack`) | Jetpack | jetpack task on the ped |
| W7 | `0E42 IS_CHAR_DOING_TASK_ID 1600` | Mobile phone task (`TASK_COMPLEX_USE_MOBILE_PHONE`) | task manager |
| W8 | `0E42 IS_CHAR_DOING_TASK_ID 1604` | Goggles on/off task (`TASK_COMPLEX_USE_GOGGLES`) | task manager |
| W9 | Script global **$1513** ≠ 0 | Read from `CTheScripts::ScriptSpace` (0xA49960, found through the pointer at 0x468D5E) + 1513×4. **Meaning unknown (TODO).** It is a main.scm flag the author found necessary. | 0xA49960+0x17A4 |
| W10 | Active device = pad **and** Tab/Q/E/mouse wheel pressed | Device-mix guard: KBM keys cancel a pad-opened wheel | – |
| W11 | Aim held: right mouse (VK 2) or pad aim shoulder | Refuse to open while aiming | – |
| W12 | Camera mode of `TheCamera.Cams[0]` (0xB6F1A8, `CCam.Mode` u16) in {5, 7, 8, 46, 51, 53, 65} | Aiming, sniper, rocket, photo camera, heli-cannon and aim-weapon views. **Only used by the detonator hotkey.** The wheel itself does not check it. | 0xB6F1A8 |
| W13 | SA-MP present with `DisableOnSAMP` | – | – |

**Not checked by the weapon wheel at all:**
- cutscene flag (covered indirectly by W1, because cutscenes set DisablePlayerControls)
- widescreen borders
- pause menu (scripts don't run while paused)
- swimming, climbing, parachuting
- specific mission names: there is no OG Loc or other mission-specific code; missions are covered only by W1, W5
  and W9

**Radio wheel**: it can't open, or it closes, when any of these is true.

| # | Check | Meaning | PC address |
|---|---|---|---|
| R1 | `0449 NOT IS_CHAR_SITTING_IN_ANY_CAR` | On foot | – |
| R2 | `046C GET_DRIVER_OF_CAR` ≠ player (unless `AllowPassengerSetRadio`) | Passenger | `CVehicle::m_pDriver` |
| R3 | vehicle **+0x138 +0x80 +0x1B** byte ≠ 0 | `m_vehicleAudio` → `tVehicleAudioSettings.RadioType` ≠ civilian (emergency, special, no radio) | veh+0x1D3 |
| R4 | `09E7 NOT IS_PLAYER_CONTROL_ON 0` | As W1 | as W1 |
| R5 | `0256 NOT IS_PLAYER_PLAYING 0` | As W2 | as W2 |
| R6 | Camera mode at 0xB6F1A8 in {5, 7, 8, 46, 51, 53, 65} | Aiming or drive-by views | 0xB6F1A8 |
| R7 | Right mouse held / KBM-vs-pad guards, SA-MP | As W10, W11, W13 | – |

**Mode names:** these follow the community `eCamMode` list and are not verified here: 7 sniper, 8 rocket launcher,
46 photo camera, 51 heli-cannon 1st person, 53 aim weapon, 65 aim weapon attached. Mode 5 is unclear.

## 3. PS2 mapping

| Item | PC | PS2 (SLUS-20946 v3.00) | Status |
|---|---|---|---|
| Time scale `ms_fTimeScale` | 0xB7CB64 | **0x66C1A8** (gp+0x938) | high |
| User/code pause | 0xB7CB49 / 48 | 0x66C1BC / 0x66C1C0 | high |
| `GetIsSlowMotionActive` (radio mute source) | ~0x561AD0 (called at 0x4EA03A) | 0x27B950 | high (function); TODO: find its caller in the PS2 radio volume code |
| Weapon slots `m_aWeapons[13]` (0x1C each) | ped+0x5A0 | **ped+0x5E0** | high (CWeapon field layout type/state/clip/total at +0/+4/+8/+0xC assumed, TODO verify) |
| Active slot | ped+0x718 | **ped+0x758** | high |
| `m_pPlayerData` → `m_nChosenWeapon` (+0x20) | ped+0x480 | **ped+0x4B8** → +0x20 | high |
| `ProcessWeaponSwitch` | 0x60D850 | **0x1A3210** | high |
| `CPed::SetCurrentWeapon(eWeaponType)` (what 01B9 calls) | 0x5E6280 | **0x1993B0** | medium (symmap) |
| `CPed::SetCurrentWeapon(slot)` | 0x5E61F0 | 0x198780 (symmap, low) or candidates 0x1992E0 / 0x199C50 / 0x199DE0 / 0x199EA0 | TODO confirm |
| `CWeaponInfo::GetWeaponInfo` (clip size) | 0x743C60 | 0x1410B0 | high |
| `GetWeaponSkill` | 0x5E3B60 | TODO (symmap row 0x19A1C0 ↔ pc 0x5E3B60, low) | low |
| `FindPlayerPed` | 0x56E210 | 0x2640A0 | high |
| `FindPlayerVehicle` (W3/R1) | 0x56E0D0 | 0x263E40 | medium |
| `CWorld::Players`, PlayerInFocus | 0xB7CD98 (0x190), 0xB7CD74 | 0x70A160 (stride 0x1BC), 0x66C1F4 | high; **`m_nPlayerState` offset TODO** (W2) |
| `CPad::GetPad`, `Pads[]` | 0x53FB70, 0xB73458 (0x134) | 0x248ED0, **0x7016C0 (stride 0x94)** | high |
| DisablePlayerControls (W1, R4) | Pads+0x10E | **Pads+0x6E (0x70172E)**, u16. Cutscenes set bit 0x80. | high |
| Cycle-weapon disable (W5) | Pads+0x11D | **Pads+0x7D (0x70173D)** | high (doc: "second byte also blocks cycling") |
| `CycleWeaponLeft/RightJustDown` | 0x540610 / 0x540640 | **0x24A480 / 0x24A4D0** | high |
| D-pad station up/down tests | 0x5405B0 / 0x5405E0 | Between 0x249BC0 (= pc 0x540180) and 0x24A480. TODO: find the two DPad JustDown functions and their radio caller. | TODO |
| PC 0x540AE0 (LS1/Triangle/Circle query) | 0x540AE0 | Just after 0x24ABC0 (= pc 0x540A70). TODO. Probably not needed (see 4.4). | TODO |
| `CCam.Mode` of Cams[0] (W12/R6) | 0xB6F1A8 | **0x6FF210** (= 0x6FF090 + 0x174 + 0xC, if the CCam layout matches; the stride 0x238 does) | medium |
| Player weapon camera mode (vanilla switch exclusion) | 0xB6F858 (TheCamera+0x830) | **0x6FF8C0** | high |
| Cutscene running | 0xB5F851 | **0x66C7F8** | medium-high |
| Widescreen borders | 0xB6F065 | **0x6FF0CD** | high |
| Pause/frontend | `FrontEndMenuManager` 0xBA6748 | 0x7004A0; `m_bMenuActive` offset TODO | TODO |
| Attached-to entity (W4) | ped+0xFC | TODO. Fields below +0x47C may not have shifted; check ped+0xFC is `m_pAttachedTo` in PS2 `CPhysical::AttachEntityTo…` writers. | TODO |
| Jetpack (W6) | opcode 0A0C → ped intelligence jetpack task | TODO: jetpack task type and `CTaskManager::FindActiveTaskByType`. The symmap row 0x4CD6C0 has the 'jetpack' string. | TODO |
| Phone task 1600 / goggles 1604 (W7, W8) | task manager | PS2 phone task 0x422E60 uses the same task-type switch (0xCA, 0x641–0x643). TODO: `FindActiveTaskByType` and the intelligence/task-manager offsets on the PS2 `CPed`. | TODO |
| Script global $1513 (W9) | ScriptSpace 0xA49960 | **Not referenced in the PS2 `MAIN.SCM`.** I searched for global-variable operand 0x17A4 (type 0x02) and found 0 hits. PS2 v3.00 numbers its globals differently. TODO: name $1513 in PC 1.0 main.scm, then find the matching PS2 global and the PS2 `ScriptSpace` address (symmap: PS2 0x1F8B30 = pc 0x468D5D, the script loader that references ScriptSpace). | TODO |
| Vehicle radio type (R3) | veh+0x138+0x80+0x1B | TODO: PS2 `CVehicle::m_vehicleAudio` offset and `tVehicleAudioSettings` layout | TODO |
| Driver (R2) | `CVehicle::m_pDriver` | TODO offset (or compare `FindPlayerVehicle` with the player-is-driver flag) | TODO |
| Set/get radio station (041E / 051E) | `CAudioEngine::RetuneRadio` / `GetCurrentRadioStationID` (plugin-sdk names; PC addresses not verified here) | TODO: find through the PS2 script-command handlers for 041E/051E in `CRunningScript::ProcessCommands1000To1099` / `1300To1399` | TODO |
| Radio station name HUD | `DisplayRadioStationName` 0x507030 | TODO (not needed: keep the PS2 HUD) | – |
| Frontend sounds | `ReportFrontendAudioEvent` 0x506EA0, `AudioEngine` 0xB6BC90 | TODO (optional) | – |

**Mission locks on PS2** are the same mechanism, because `main.scm` sets Pads+0x7D through the same opcode 0992.
No mission names are hard-coded: W1, W5, the cutscene flag and (once identified) W9 cover OG Loc-style
restrictions.

## 4. Native C++ design

### 4.1 Placement and threading
- **Host overlay.** `WheelOverlay::draw()` is registered as an extra draw callback in the presentation loop
  (`ps2_runtime.cpp`, after `DrawTexturePro(frameTex, …, dstRect)`, next to `m_debugUiDrawCallback`). It is drawn
  with raylib primitives in the `dstRect` coordinate space, so the layout scales with the PS2 frame and the
  widescreen setting.
- **Guest side: game thread only.** Every guest read and write happens in one per-frame tick that runs **on the
  EE thread**: a wrapper registered with `replaceFunction` around `CPlayerPed::ProcessWeaponSwitch` 0x1A3210
  (weapon). For radio, a wrapper on `CTimer::Update` 0x27B500 runs once per game frame. The tick fills a
  `WheelSnapshot` (slots, ammo, current slot, station, lock reasons) in a double buffer. The render thread only
  reads that snapshot, so there are no races with guest RAM. Input events go the other way through a small
  lock-free queue.
- **Settings.** `settings.ini` `[Wheel]`:
  - `Mode = Wheel | Classic`. Classic is the requested quick-swap toggle: the wheels are fully disabled and
    L2/R2/D-pad behave exactly as on PS2.
  - Also `RadioWheel`, `SlowMotion`, `SlowMotionScale = 0.25`, `HoldDelayMs = 150`, `TapAction = ClassicCycle |
    FistToggle`, `SkipEmpty`, `SlotOrder`.

### 4.2 State machine (shared by both wheels)
```
Idle ──trigger down && !locked──> HoldPending (t0 = host time)
HoldPending ──release before HoldDelayMs──> Tap (weapon: TapAction; radio: next station via vanilla input) ─> Idle
HoldPending ──held ≥ HoldDelayMs && !locked──> Opening (store guest timeScale; ramp to scale over ~120 ms)
Opening/Open ──stick/mouse──> update highlighted slot (angle → slot; skip empty; deadzone keeps last)
Open ──release──> Commit (apply selection on the next game tick) ─> Closing
Any ──locked / pause / cutscene / death / device-lost / window focus lost──> Cancel (no change) ─> Closing
Closing (ramp back to the stored scale, ~80 ms; unconditional restore if interrupted) ─> Idle
```
- **Timers use host wall-clock time**, not game time. This avoids the mod's "multiply by slow-motion factor"
  workaround.
- **Selection angle.** For an input vector (x, y) with screen-up as −y:
  `angle = atan2(x, −y)` (clockwise from top), and `slot = int(floor(angle/step + 0.5)) mod N`.
  - N = 12 for weapons. Radio uses N = 12, or 13 when the port's User Tracks station exists.
  - Pad: right stick magnitude > 100/128, reading the **raw** bytes with no extra host deadzone. On release, keep
    the highlight; the 1000 ms auto-clear is optional.
  - Mouse: accumulate the delta into a virtual cursor clamped to the radius. A slot is highlighted beyond 25% of
    the radius.
  - Empty slots: snap to the nearest occupied slot by angular distance, both directions (same rule as the mod).
- **Weapon layout.** Same 12 *slot groups* as the mod's default order. Shared positions use a secondary toggle:
  thrown/detonator, and parachute/goggles.
  - The detonator toggle maps to pad **Square** while open (configurable). That keeps it off the shoulders.

### 4.3 Per-frame data (weapon wheel)
**Reads (game tick):**
- `ped = FindPlayerPed` (or the Players[PlayerInFocus] ped)
- for i in 0..12: `ped+0x5E0+i*0x1C` → type, state, clip, total
- `ped+0x758` (active slot)
- `ped+0x4B8→+0x20` (chosen weapon)
- the lock inputs from 4.5
- clip size from `GetWeaponInfo` (0x1410B0), as a guest call or a cached table read once per weapon type

**Writes (only on Commit, inside the `ProcessWeaponSwitch` wrapper, before calling the original):**
- Write the target slot to `m_nChosenWeapon` (playerData+0x20).
- Then let the original 0x1A3210 apply it, so animations, HUD and the `m_nChosenWeapon` bookkeeping stay
  vanilla.
- **TODO (Ghidra):** confirm that the PS2 0x1A3210 tail switches to `m_nChosenWeapon` when it differs from
  ped+0x758, with no cycle input.
- Fallback: call the PS2 `SetCurrentWeapon(type)` 0x1993B0 (medium; confirm first) from the same wrapper.
- Never write ped+0x758 directly.

### 4.4 Input hijacking
The cheapest and safest option is to **filter host-side**, in the InputManager that builds the VirtualPad
(`ps2_pad.cpp`), so no guest code is involved.

| State | What the game sees |
|---|---|
| HoldPending (weapon trigger = L2 by default) | L2 is withheld. On a tap, one synthetic L2 press is injected for 2 frames, so the PS2 `CycleWeaponLeftJustDown` fires once: **classic feel, delayed by HoldDelayMs**. `TapAction = FistToggle` gives the mod's behaviour instead. |
| Open (weapon) | L2, R2, right stick (centred at 0x80), fire (Circle), aim (R1) and D-pad are zeroed. Mouse delta goes to the wheel, not to the right stick. |
| Open (radio) | D-pad Up/Down (station change), right stick and L2/R2 are zeroed. Driving inputs (X, Square, left stick) still pass through, so the car is not abandoned in slow motion. |
| Classic mode | Nothing is filtered. |

**Belt and braces (optional):**
- While the wheel is open, `replaceFunction` 0x24A480 and 0x24A4D0 to return 0, and do the same for the PS2
  D-pad station tests once they are found.
- This also covers script-driven or KBM paths that bypass the VirtualPad.
- PC 0x540AE0's PS2 twin isn't needed once inputs are filtered.

**Mod triggers vs PS2 triggers.** The mod's KBM keys (Tab/Q) map onto the same state machine through the input
manager's bindings. Because the user's input-manager plan feeds keyboard into the D-pad, the radio hold key needs
a dedicated binding, not D-pad emulation.

### 4.5 Lockouts on PS2 (evaluated every game tick; any true = locked)
1. `u16 @0x70172E (Pad0+0x6E) != 0`: controls disabled (W1/R4, includes cutscene bit 0x80).
2. `u8 @0x70173D (Pad0+0x7D) != 0`: mission cycle lock (W5). Weapon wheel only.
3. `u8 @0x66C7F8 != 0` (cutscene running) or `u8 @0x6FF0CD != 0` (cinematic borders).
4. Game paused: `@0x66C1BC` or `@0x66C1C0`, or frontend menu active (TODO offset).
5. Player state is not "playing", or the ped is dead or busted (TODO: Players[]+state offset, or ped health ≤ 0 as
   an interim).
6. Weapon wheel only:
   - in a vehicle (`FindPlayerVehicle` 0x263E40 ≠ 0, or the ped in-vehicle flag)
   - attached entity (TODO)
   - jetpack (TODO)
   - phone 1600 or goggles 1604 task (TODO)
   - **added beyond the mod:** swimming, climbing, parachute and entering/exiting a vehicle (task-type checks,
     TODO)
   - camera mode @0x6FF8C0 in the vanilla `ProcessWeaponSwitch` exclusion list (0x22, 7, 8, 0x33, 0x2E, …)
7. Radio wheel only: in a vehicle, player is the driver (unless `AllowPassengerRadio`), vehicle radio type is
   civilian (TODO offsets), and camera mode is not aim/drive-by.
8. W9 `$1513` equivalent once identified (TODO).
9. Host: window unfocused, or the active device changed mid-wheel. Each lock reason shows in the debug panel.

### 4.6 Time scale
- **On Opening:** `stored = read f32 @0x66C1A8`. Set the target to `min(stored, SlowMotionScale)`, and ramp each
  tick.
- **Every tick while open:** if the guest value ≠ the value we last wrote, a mission or script changed it. In that
  case set `stored` to the new value and stop writing (hand control back).
- **On Closing/Cancel, and on every exit path:** write `stored` back. Exit paths include pause, death, cutscene,
  window close, settings change and save load. This is guarded by an RAII `TimeScaleLease`, and a watchdog in the
  tick restores it if the wheel state is Idle but the lease is still held.
- **Never write 1.0 blindly.** The mod writes 1.0, which can break missions that run their own slow motion.
- **Radio side effect:** PS2 audio may mute the radio while `GetIsSlowMotionActive` (0x27B950) is true, like PC
  0x4EA044. TODO: find the PS2 radio-volume caller. Choices:
  - (a) skip slow motion for the radio wheel by default. This is recommended: no live preview is needed, see
    below.
  - (b) wrap 0x27B950 only for that call site through `bindAddressHandler`.

### 4.7 Radio station selection on PS2
- **How the PS2 game changes stations.** In a car, the pad station tests (the PS2 twins of PC DPadUp/Down
  JustDown) feed the radio track manager. It steps ±1 through the station list, skipping stations that aren't
  available (UserTracks is absent on PS2). It plays the retune sound and waits a retune delay (PC: 1500–4000 ms)
  while IOPAUDIO seeks the new stream on the DVD. The HUD then shows the station name. Scripts use 041E, which
  calls `RetuneRadio(id)` directly.
- **Station IDs** (same as PC minus user tracks): 0 Playback FM, 1 K-Rose, 2 K-DST, 3 Bounce FM, 4 SF-UR, 5 Radio
  Los Santos, 6 Radio X, 7 CSR 103.9, 8 K-Jah West, 9 Master Sounds 98.3, 10 WCTR, 12 = off. Slot order defaults
  to the mod's ini order (OFF at position 6).
- **Plan:**
  - Commit **on release**, not on hover. The mod's live retune relies on zeroed retune delays; on PS2 each retune
    is a DVD stream seek, and a stream of seeks would stutter IOPAUDIO.
  - Apply the commit in the game tick by calling the PS2 `RetuneRadio` (TODO address, found through the 041E
    handler).
  - Interim fallback before that is found: inject N synthetic "next station" presses, one per 2 frames, into the
    VirtualPad.
  - **Keep** the PS2 retune noise, delay and HUD station name (PS2 look). Don't port the mod's patches that zero
    the delays, mute the retune sound or hide the name.
  - An optional "fast retune" toggle can come later, after testing IOP streaming.
- **User Tracks:** when the planned host-side User Tracks station lands, it takes the 13th position, which matches
  the mod's `ShowUserTrackRadio`.

### 4.8 Drawing (PS2 look)
- The wheel is drawn host-side with raylib:
  - a translucent dark disc
  - 12 segments
  - the highlight in the PS2 HUD palette (the mod's default accent 159,207,114 is close to the SA HUD green)
  - weapon name and ammo text in a pricedown-style or GTA-HUD-like font
- **Icons:** extract the weapon icon textures from the user's own disc (`models\hud.txd` or the equivalent PS2
  TXD) at first run into a host texture cache. Never ship the mod's `weapvww.txd`. Radio logos are not in the PS2
  HUD, so use station-name text, or icons the user extracts.
- **Weapon names:** the port's own string table, keyed by weapon type (GXT keys from the PS2 text if suitable).
  The mod's fxt text is not copied.
- **Ammo display rules** (reimplemented): "clip – total" for clip weapons, total only for others, hidden for
  ≥ 10000, and flamethrower shown /10.
- **Sounds:** PS2 frontend sounds through the guest audio (TODO address), or none. No mod mp3s.

## 5. Test plan
1. **Unit tests (host, no game):**
   - angle → slot for N = 12 and 13, including boundaries at ±15° and the wrap
   - nearest-occupied search
   - tap/hold timing
   - `TimeScaleLease` restores on every exit path, including an exception or stop
   - stored-value adoption when the guest changes the scale
2. **Address checks (Ghidra, before coding):** confirm each TODO in section 3, especially:
   - the 0x1A3210 tail that applies `m_nChosenWeapon`
   - Pads+0x7D written by the 0992 handler
   - the CCam Mode offset
   - Players[] state offset
   - the PS2 `RetuneRadio` and D-pad station tests
3. **In-game smoke tests** (debug panel shows lock reasons, stored and current time scale, chosen and active
   slot):
   - On foot: open, select each of the 12 groups with the stick and the mouse, release. The weapon, HUD icon and
     draw animation match an L2/R2 switch.
   - Tap L2 or R2 in Wheel mode → exactly one classic cycle step. Classic mode → identical to the unmodified
     build.
   - Empty slots are skipped. Thrown/detonator toggle after a satchel throw. Parachute vs goggles.
   - Fire, aim and camera don't react while the wheel is open. No stray shot on release.
   - Lockouts:
     - mission start and end cutscenes
     - a mission that calls 0992 (find one by searching `MAIN.SCM` for opcode 0992), and the OG Loc missions
     - phone call (Sweet's calls)
     - goggles on/off
     - jetpack
     - swimming
     - entering a car mid-hold (must cancel)
     - Wasted/Busted while open
     - pause while open
     - save and load while open
   - Time scale:
     - a mission with its own slow motion: the scale must return to the mission's value, not 1.0
     - pause/unpause while open: no stuck slow motion
     - measure that physics and animations look right at 0.25
   - Radio:
     - driver: select each station. The retune noise and HUD name appear (PS2 behaviour), and there is no audio
       stutter.
     - passenger, police car and bike/no-radio vehicle → locked
     - radio off → on
     - with User Tracks later: the 13-slot layout
   - Device hot-swap: open with the pad and move the mouse; open with Tab and touch the stick.
   - Widescreen on/off and window resize: the wheel stays centred and round.
4. **Regression:**
   - 30-minute free-roam soak with frequent opening, plus a replay of a mission set
   - compare save files written after wheel use against a classic-mode run: same weapon state, no extra fields
     touched
