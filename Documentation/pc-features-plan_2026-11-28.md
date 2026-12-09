# PC features plan: menus, saves, input, weapon wheel (planning only)

_2026-11-28. Nothing here is implemented. Every guest address or struct offset still has to be found with
Ghidra in this build (SLUS-20946 v3.00). PC-version offsets from mods do not apply to the PS2 build._

## Ground rules this plan follows
- **Keep:** timecyc, colour grading, haze, weather, trails/blur. These come for free while the GS is emulated.
  **Risk:** the planned GPU/upscaled GS backend (roadmap P2a) must still emulate framebuffer feedback (trails,
  heat haze, the PS2 "smear"). Upscaling usually breaks these; test each effect against the native renderer.
- **Keep:** controller feel. The game reads raw 0–255 analog bytes, so its own deadzones, curves and lock-on
  logic stay intact **if the host does not add its own deadzone or curve**. Vibration: the game sends actuator
  bytes through padman; mapping them to XInput rumble still needs checking in `ps2_pad.cpp`.
- **Where changes go:** the game's own code is recompiled, never hand-edited. Behaviour changes are made by
  overriding a guest function at its address (`replaceFunction`/`bindAddressHandler` in
  `Builds\native\gta_sa_*.inc`). New UI (weapon wheel, PC settings) is drawn host-side as a layer over the
  presented frame (ImGui/raylib), and talks to the game through guest memory and overridden functions.

## Memory card: do we need it?
No. The emulated memory card is already a host folder (`Runtime\run_2026-11-28\mc0`); nobody needs a real
card. What remains is the PS2 **UI and state machine** around it: slot pick, "no card", format, space checks.
Two tiers:
1. **Tier A (low risk, first):** make the emulated card always present, formatted and roomy. Point `mc0` at
   `Documents\GTA San Andreas User Files`. Most prompts then never appear, without touching game code.
2. **Tier B:** override the save/load menu states so slot pick, format and "insufficient space" screens are
   skipped outright, and write the save block directly as files.

**Saves stay PS2-format.** They will not be PC `GTASAsf*.b` files, and PC saves will not load: the block
layouts and checksums differ. If PC save compatibility is wanted, that is a separate converter project.
**Gallery photos:** the PS2 version does not save camera photos at all (the PC gallery is a PC-only feature).
Saving `.jpg` photos means hooking the camera snapshot and reading the frame on the host side, so it is a new
feature, not a swap.

## 1. UI screens and menu states: rewrite or delete
Delete (skip the state, or force its success path):
- [ ] Boot memory-card check ("No memory card in MEMORY CARD slot 1", "checking memory card")
- [ ] Load-game slot pick (Slot 1 / Slot 2) and card-select
- [ ] Unformatted-card prompt, "Format?" confirm and format progress
- [ ] "Insufficient free space" warnings (boot, and the save screen)
- [ ] "Do not remove the memory card" overwrite/progress notices: shorten to one "Saving…" line or delete
- [ ] Card-removed-during-save error paths
- [ ] Display menu: screen position/centering sliders and other PS2/CRT-era items (exact item list to be read
      from the PS2 frontend menu tables)
- [ ] Any "choose controller config / input method" lock that needs a menu switch

Rewrite or extend:
- [ ] Save-game screen (save points): list of file slots (local folder), overwrite confirm
- [ ] Load-game screen: file list with date/mission name from the save header
- [ ] Delete-game screen: local files
- [ ] Main menu and pause menu: add **Exit Game** (with confirm; return to desktop cleanly, saving settings)
- [ ] Display settings (new host-side page, written to `settings.ini`): resolution / internal scale,
      aspect ratio (the PS2 widescreen toggle already exists; extend it), AA, draw distance,
      Frame Rate Limit (unlocked/60+ default per request; "30 FPS Classic Cap" toggle), vsync
- [ ] Controls: separate On-Foot and Vehicle key-binding pages, controller layout presets,
      weapon wheel vs classic quick-swap toggle, mouse sensitivity / invert
- [ ] Audio: User Tracks page (rescan, play mode)
- [ ] Button-prompt glyphs: PS2 symbols ↔ keyboard/mouse labels, chosen by the active input device

**Recommendation:** put the new PC pages in a host-side menu layer styled like the game, rather than inserting
items into the PS2 frontend tables. The frontend tables are fixed-size and sit in an overlay we can't freely
resize. Only Exit Game and the save/load screens need guest-side hooks.

## 2. Pitfalls in decoupling the memory card from save/load
- **Auto-load on boot:** the boot flow checks the card before the title menu, and the MC overlay (`mc.nm`) is
  loaded for it. Skipping that step can leave state such as "card checked" or "last slot used" uninitialised.
  Later menus then branch on garbage. Force the *success* values rather than skipping the code.
- **Async polling:** the game calls `sceMcGetInfo`/`sceMcOpen`… and then polls `sceMcSync` across frames. A
  state machine may expect "busy" for at least one frame. Returning "done" instantly can skip a state
  transition. Keep at least one busy frame if a screen gets stuck.
- **Error codes:** -2 unformatted, -8 no space, card type, "changed card" flag: each one drives a different
  screen. Return a consistent "PS2 card, formatted, same card, enough space" every time.
- **The code lives in an overlay:** it is only valid while `mc.nm` is loaded, so overrides must be registered
  in the MC overlay table, not in main.
- **Directory layout:** `BASLUS-20946…` save folders, `icon.sys` and icons. The game may verify these exist
  before treating a slot as valid.
- **Integrity:** write to a temp file then rename (the PS2 never had partial writes on power-loss). Keep the
  game's own checksum, and never "fix" it up.
- **Saving during unsafe states:** keep the game's own rules (save points only). Don't add quick-save without
  RE'ing what isn't serialised; mission scripts are the classic corruption source.
- **Two-card assumptions:** slot 2 code paths should report "no card" and never be offered.
- **Paths:** `Documents` may be OneDrive-redirected. Use the Known Folder API, and handle non-ASCII user names.

## 3. Architecture: hot-swappable input and weapon wheel

### Input manager (host side, `ps2_pad.cpp` + a new `input_manager`)
```
 XInput/DirectInput ─┐                ┌─> VirtualPad (what the game reads: buttons + 4 analog bytes)
 Keyboard ───────────┼─> InputManager ┼─> ActiveDevice {Pad | KBM}  ──> glyph set, cursor show/hide
 Mouse ──────────────┘   (per frame)  └─> UI events (wheel open/selection, menu cursor)
```
- **Active device:** the last device with *significant* input. Thresholds: stick beyond its deadzone, trigger
  above 10%, any button, any key, mouse moved more than N px. A ~150 ms hysteresis stops drift from flapping.
  The switch is instant: no menu setting and no lock.
- **Merging:** both devices always feed VirtualPad (OR for buttons, the larger magnitude per axis), so nothing
  breaks mid-switch. Only the glyphs and cursor follow the active device.
- **Mouse look:** mouse delta → right-stick bytes with sensitivity, clamped. True PC-style free aim would need
  game-code changes (the PS2 build has no mouse aim), so treat that as a later item.
- **Bindings:** separate OnFoot and Vehicle maps. The context comes from guest memory (player in vehicle?).
  Presets are stored in `settings.ini`.
- **Menus:** keyboard/pad navigation maps to D-pad/X/Triangle. A mouse pointer in PS2 menus needs the menu
  item rectangles from the frontend, which is an RE task. Until then, mouse = hover-free clicks via keys only.
- **Fix the known caveat:** WASD/arrows currently also press the D-pad (radio/gang commands).

### Weapon wheel (native C++, host-drawn overlay)
State machine:
```
Idle ──hold LB/L1 or Tab (and !locked)──> Opening (time-scale ramp 1.0→~0.3 over ~150 ms)
Opening ─> Open: right stick / mouse delta picks a slice (angle → slot; empty slots skipped; deadzone keeps current)
Open ──release──> Commit: set the current weapon slot (via the game's own weapon-switch path), Closing
Open ──lock condition becomes true / pause / cutscene──> Cancel (no change), Closing
Closing (ramp time scale back to the stored value) ─> Idle
```
- **Reads:** the player ped's weapon slots (13 slots: type, ammo) and the current slot. **Writes:** the
  current-slot change via the same function the L1/R1 cycle calls, so animations and HUD stay consistent.
  Writing the field directly would skip them. The weapon-cycle input is suppressed while the wheel is open.
- **Time dilation:** scale the game's timescale variable (CTimer). Always restore the *stored* value, not
  1.0, because missions change it too. Restore unconditionally on any exit path, including pause and death.
- **Lockout conditions** (when locked: wheel won't open, or closes with Cancel). These are inspired by what
  wheel mods check; Void Weapon Wheel's own list is still to be confirmed from its source:
  - player controls disabled by a script, or player not controllable
  - cutscene running, or widescreen/cinematic borders on
  - pause/frontend menu, or a phone call
  - player dead, arrested, or in "busted/wasted" fade
  - entering/exiting a vehicle; driver in a vehicle (decide: allow only drive-by-capable weapons)
  - in water/swimming, jetpack, parachute, climbing, mid special animation (goggles on/off, dancing, gym, eating)
  - mission-imposed weapon restrictions (e.g. scripted weapon locks or removed weapons in specific missions).
    These are found by reading which script flag or opcode the mission sets, not by hardcoding mission names.
- **Classic mode:** the toggle keeps L1/R1, D-pad and scroll quick-swap and disables the wheel.

**Void Weapon Wheel / Void Radio Wheel reference:** the user placed both mods (2026-11-28 22:23) in
`Downloads\gta sa dATA FOR PORT\void-weapon-wheel_…` and `…\void-radio-wheel_…` (read-only; do not modify).
**When the game is playable**, read their scripts, extract the lockout list, slot mapping and input handling,
and adapt them as native C++ (weapon wheel as above; radio wheel = same overlay component selecting a radio
station). Not yet read.

## Other requested features: realistic notes
- **Frame rate:** PS2 SA's game logic was tuned for about 25–30 fps. Known high-fps problems (physics,
  animations, swimming/climbing, timers) are likely here too. An unlocked default ships only after the
  measurement plan in `Analysis\modern-features-feasibility_2026-11-28.md`. Until then the safe default is
  the Classic cap.
- **Draw distance:** PS2 LOD/stream distances are tuned to 32 MB RAM. The game heap is already 1.4 MB smaller
  than on PS2 (status file), so raising draw distance needs the heap problem solved first.
- **Resolution/AA:** needs the GPU GS backend (P2a). The current renderer is software at native resolution.
- **User Tracks:** PS2 radio is streamed by IOPAUDIO from `AUDIO\STREAMS`. Plan: a host-side decoder
  (dr_mp3 / stb_vorbis, single-header, MIT/public domain) mixed into the output, plus a hook that adds one
  station to the radio cycle and mutes the IOP stream while it plays. The station list is hardcoded, so the
  extra index needs a hook.

## Using the PC 1.0 version (user-supplied, `Downloads\sa pc hdlm`, read-only)
The PC build is a **reference**, never a replacement. Rule: anything that changes the PS2 look or feel stays PS2.

Taken from PC (as knowledge, reimplemented natively in C++ around the PS2 code; no x86 code is copied):
- Names and addresses: a PC↔PS2 symbol map so PS2 functions can be found and hooked
  (`Analysis\pc10-vs-ps2-mapping_2026-11-28.md`, bulk map in `Analysis\symmap\`).
- Logic of PC-only features to rebuild natively: User Tracks scanning/station, mouse look and aim, Exit Game,
  PC display/controls menu pages, the save-to-folder flow, the gallery photo save, the frame limiter options.
- Behaviour checks while debugging, e.g. comparing what CClothesBuilder or CAnimBlendNode should do.

Not taken from PC (to keep the PS2 identity):
- timecyc, colour grading, haze, weather, trails/motion blur, and any PC post-processing changes.
- PC models/textures/effects and PC audio data. These are in other formats, and they change the look.
- PC pad handling (deadzones, sensitivity, lock-on); the PS2 controller feel stays.
- PC save format: PS2 saves stay PS2 (header 0x148 vs 0x138, fixed 0x31800 size), so the two aren't
  interchangeable.

## Order (after the game is playable)
1. Tier A saves to `Documents` · 2. Exit Game · 3. Input manager (hot-swap, glyphs, fix D-pad caveat) ·
4. Frame-rate measurement, then cap options · 5. Weapon wheel · 6. Tier B save UI · 7. User Tracks ·
8. GPU backend → resolution/AA/aspect · 9. Draw distance.
