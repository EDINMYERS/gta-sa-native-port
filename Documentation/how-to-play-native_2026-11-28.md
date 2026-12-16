# How to play GTA San Andreas (native PS2Recomp build) - 2026-11-28

> **Out of date (12-15):** the keyboard tables below predate the PC keybinds. Current controls:
> `controls_2026-12-15.md`. Current settings: the settings section further down.

> **Status warning: the native build has NOT yet been confirmed to boot, and has not reached gameplay.** Nothing below has been tested in
> the running game. Everything about the runtime comes from reading the source code; everything about GTA's
> own controls comes from general knowledge of the PS2 release and is marked as such.

Source examined (read only): `C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp\ps2xRuntime` (file:line references
below are relative to that folder unless they start with `raylib/`, which means the fetched raylib 5.5 source
at `C:\PS2-NATIVE-PORTS\RESEARCH\Tools\PS2Recomp\out\build-rt\_deps\raylib-src\src`; the game build fetches the
same tag, `CMakeLists.txt:79-81`).

Run folder: `C:\PS2-NATIVE-PORTS\GTA-SAN-ANDREAS\Runtime\run_2026-11-28` (see
`runtime-launch-options_2026-11-28.md` for how to start the game).

---

## 0. The three things you must know first

1. **Do NOT press Esc.** Esc is mapped to PS2 Circle, but raylib's default exit key is also Esc, and the
   runtime never changes it, so Esc **closes the game immediately** (no save prompt).
   Evidence: `raylib/rcore.c:664` (`exitKey = KEY_ESCAPE`), no `SetExitKey` anywhere in ps2xRuntime,
   `src/lib/ps2_runtime.cpp:2649-2653` (`WindowShouldClose()` -> `requestStop()`), Esc->Circle at
   `src/lib/ps2_pad.cpp:102`. Use **C** for Circle instead.
2. **Use a gamepad (Xbox-style / XInput) if you possibly can.** With the keyboard there is **no analog stick
   at all** (neither left nor right), and W/A/S/D only act as the D-pad (`src/lib/ps2_pad.cpp:90-120`).
   GTA SA is designed around the analog sticks.
3. **The keyboard is ignored completely while a gamepad is connected** (`src/lib/ps2_pad.cpp:42,46,90`:
   `if (useGamepad) {...} else { keyboard }`). Pick one or the other.

---

## 1. Input: how the PS2 controller is produced

### 1.1 Which code is actually live

There are two mappings in the source; only one is used:

- `scePadRead` / `scePad2Read` (`src/lib/Kernel/Stubs/Pad.cpp:645`, `:924`) both call `readPadPortData`
  (`Pad.cpp:287`). That first asks the runtime pad backend `runtime->padBackend().readState(...)`
  (`Pad.cpp:320`) and only falls back to its own gamepad/keyboard mapping (`Pad.cpp:331-332`) if that fails.
- `PSPadBackend::readState` (`src/lib/ps2_pad.cpp:28-125`) returns `true` whenever the buffer is >= 32 bytes
  (`ps2_pad.cpp:30-31`, `:124`), which is always the case here (`Pad.cpp:319-320`).
- **Result: the live mapping is `src/lib/ps2_pad.cpp`.** The mapping in `Pad.cpp:115-211` (keyboard WASD as
  analog stick, 1/3 as L2/R2, Ctrl as L3/R3) is effectively dead code. Do not trust its comments.

A debug "override" path also exists (`Pad.cpp:306-313`, `setPadOverrideState` `Pad.cpp:1026`), but nothing
in the debug panel calls it; the PAD tab only displays state (`src/lib/ps2_debug_panel.cpp:1423-1482`).

### 1.2 Button / stick table (live mapping)

| PS2 control | Keyboard key | Gamepad (Xbox layout) | Evidence |
|---|---|---|---|
| Cross (X) | **X** or **Space** | **A** | `ps2_pad.cpp:100-101`, `:56-57` |
| Circle | **C** (or Esc - **quits the game, don't**) | **B** | `ps2_pad.cpp:102-103`, `:58-59` |
| Square | **Z** or **Numpad 0** | **X** | `ps2_pad.cpp:104-105`, `:60-61` |
| Triangle | **V** or **Numpad 1** | **Y** | `ps2_pad.cpp:106-107`, `:62-63` |
| L1 | **Q** | **LB** | `ps2_pad.cpp:108-109`, `:64-65` |
| R1 | **E** | **RB** | `ps2_pad.cpp:110-111`, `:66-67` |
| L2 | **Left Shift** | **LT** (digital, on when pulled > 10%) | `ps2_pad.cpp:112-113`, `:68-69`; `raylib/platforms/rcore_desktop_glfw.c:1245` |
| R2 | **Right Shift** | **RT** (digital, > 10%) | `ps2_pad.cpp:114-115`, `:70-71`; `rcore_desktop_glfw.c:1246` |
| L3 (left stick click) | **none** | **Left stick click (LS)** | `ps2_pad.cpp:76-77` (no keyboard line) |
| R3 (right stick click) | **none** | **Right stick click (RS)** | `ps2_pad.cpp:78-79` |
| Start | **Enter** | **Start / Menu** | `ps2_pad.cpp:116-117`, `:72-73` |
| Select | **Tab** | **Back / View** | `ps2_pad.cpp:118-119`, `:74-75` |
| D-pad Up/Down/Left/Right | **Arrow keys** or **W/S/A/D** | **D-pad** | `ps2_pad.cpp:92-99`, `:48-55` |
| Left analog stick | **none** (stays centred) | **Left stick** | `ps2_pad.cpp:81-82,85-86`; keyboard branch never writes data[6..7] |
| Right analog stick | **none** (stays centred) | **Right stick** | `ps2_pad.cpp:83-84,87-88` |

No mouse input is read anywhere in the pad code.

#### Pending integration (branch `gta-sa-input`, patch `agent-patch-input_2026-11-28.patch`)

Not yet in the main checkout; the table above describes the current build. After integration:

| PS2 control | Keyboard key (pending integration) | Change |
|---|---|---|
| Circle | **C** only | Esc removed from Circle (Esc is no longer a game button) |
| L3 | **F** | new (was none) |
| R3 | **R** | new (was none) |
| Left analog stick | **W/A/S/D** (full deflection 0x00/0xFF, centre 0x80) - only when no gamepad is connected | new; W/A/S/D still also press the D-pad |
| Right analog stick | **Arrow keys** (full deflection) - only when no gamepad is connected | new; arrows still also press the D-pad |
| Keyboard + gamepad | Buttons from both are OR'd; keyboard stays active with a pad connected (sticks then come from the pad only) | was: keyboard ignored while a pad is connected |

All other keys are unchanged. F and R did not collide with any existing pad key or runtime hotkey (F1/F12 only).
Note: because W/A/S/D and arrows drive both D-pad and a stick, holding them in-game sends D-pad presses too
(e.g. arrows may trigger D-pad actions such as radio / gang commands while moving the camera).

### 1.3 Details and limitations

- **Gamepad selection:** only raylib gamepad index **0** (`ps2_pad.cpp:41-42`). A second pad is ignored.
- **Analog:** stick value = `128 + axis*127` (`ps2_pad.cpp:85-88`), so full range is about 1..255, centre 128.
  No dead zone is applied by the runtime. The sticks are passed through even when the game has the pad in
  digital mode, but the status byte says digital (0x41) until the game calls `scePadSetMainMode`
  (`Pad.cpp:266`, `:736-753`; pads open digital at `Pad.cpp:631`). GTA SA is expected to switch to analog
  itself (not verified).
- **Pressure-sensitive buttons:** supported only as on/off. When the game enables pressure mode
  (`scePadEnterPressMode`, `Pad.cpp:372-388`), each pressure byte is 0xFF if held, 0x00 if not
  (`Pad.cpp:250-261`, filled at `:273-284`). Triggers are also digital (`rcore_desktop_glfw.c:1245-1246`).
  Anything that depends on "press lightly" (e.g. gentle acceleration, if GTA uses it) will be full-strength.
- **Vibration:** **not implemented.** `scePadSetActDirect` / `scePadSetActAlign` just return 1
  (`Pad.cpp:706-718`); `sceVibSetActParam` comment "No host rumble yet" (`Pad.cpp:974`). No
  `SetGamepadVibration` call exists in ps2xRuntime.
- **Ports / slots:** the stub tracks 2 ports x 1 slot (`Pad.cpp:16-17`, `scePadGetPortMax` = 2 at `:446-451`,
  `scePadGetSlotMax` = 1 at `:463-469`). But the backend ignores port and slot
  (`ps2_pad.cpp:28`, parameters unnamed), so **if the game opens port 1, controller 2 receives exactly the
  same input as controller 1.** Two-player features cannot work. Multitap is not supported.
- **Configurable?** **No.** The mapping is hard-coded. No config file, no environment variable (all
  `getenv` calls are listed in `runtime-launch-options_2026-11-28.md`; none relate to input). Changing a key
  means editing `src/lib/ps2_pad.cpp` and rebuilding. External remappers (e.g. Steam Input, JoyToKey,
  AntiMicroX) that turn keys/mouse into an XInput pad, or a pad into keys, are the only no-rebuild option.
- **Debug panel does not swallow keys:** the pad reads raylib's `IsKeyDown` directly, so typing in the ImGui
  panel also presses game buttons.

---

## 2. GTA San Andreas controls through this mapping

**General knowledge of the PS2 release (default "Setup 1"), not verified in this build and not from the
source code.** Some entries are uncertain and marked "(?)".

### On foot

| Action | PS2 | Gamepad | Keyboard |
|---|---|---|---|
| Walk / run direction | Left stick | Left stick | *(none; D-pad on W/A/S/D may or may not move CJ)* |
| Camera | Right stick | Right stick | *(none)* |
| Sprint (tap) | Cross | A | X / Space |
| Jump / climb | Square | X | Z |
| Attack / fire | Circle | B | C (**not Esc**) |
| Enter / exit vehicle | Triangle | Y | V |
| Aim / target lock | R1 (hold) | RB | E |
| Cycle weapons | L2 / R2 | LT / RT | Left Shift / Right Shift |
| Crouch | L3 | LS click | *(none)* |
| Look behind (?) | R3 | RS click | *(none)* |
| Action / talk / pick up (?) | L1 | LB | Q |
| Gang: recruit / hold (?) | D-pad Up / Down | D-pad | Up / Down arrows |
| Conversation yes / no (?) | D-pad Right / Left | D-pad | Right / Left arrows |
| Change camera view | Select | Back | Tab |
| Pause menu | Start | Start | Enter |

### In a vehicle

| Action | PS2 | Gamepad | Keyboard |
|---|---|---|---|
| Steer | Left stick | Left stick | *(none; D-pad steering not guaranteed)* |
| Accelerate | Cross | A | X / Space |
| Brake / reverse | Square | X | Z |
| Handbrake | R1 | RB | E |
| Fire vehicle weapon / drive-by | Circle | B | C |
| Exit vehicle | Triangle | Y | V |
| Look left / right (both = look back) | L2 / R2 | LT / RT | Left / Right Shift |
| Horn (?) | L3 | LS click | *(none)* |
| Start side mission (taxi, vigilante...) (?) | R3 | RS click | *(none)* |
| Radio station (?) | D-pad Left / Right | D-pad | Left / Right arrows |
| Change camera view | Select | Back | Tab |

Bottom line: **on keyboard you cannot steer smoothly, move the camera, crouch, honk, or start side
missions.** Use a gamepad.

---

## 3. Hotkeys (runtime, not game)

| Key | What it does | Evidence |
|---|---|---|
| **F1** | Show / hide the ImGui "Runtime Debugger" window. It is **visible by default** at start-up; you can also close it with its X button. | `src/lib/ps2_debug_panel.cpp:2209-2212`, `:2222`; `include/ps2_debug_panel.h:19` (`m_visible = true`) |
| **F12** | Screenshot `screenshot000.png`, `001`... saved in the current directory (the run folder). raylib built-in. | `raylib/config.h:62`, `raylib/rcore.c:962` |
| **Ctrl+F12** | Start/stop GIF recording (raylib built-in). | `raylib/config.h:64`, `raylib/rcore.c:964-965` |
| **Esc** | **Quits the game immediately** (and also counts as Circle). | see section 0 |
| Window X button | Quits. | `src/lib/ps2_runtime.cpp:2649-2653` |
| Fullscreen | **F11** switches borderless fullscreen on and off (12-15); `Fullscreen = 1` in settings.ini starts in it. Not Alt+Enter: Enter is Start. | ps2_runtime.cpp render loop |
| Pause | **No runtime pause.** Use the game's own pause (Start / Enter). The debug panel's "Pause capture" checkboxes only pause GS/log history capture, not the game (`ps2_debug_panel.cpp:1608-1610`, `:2054`). | |

The debug panel tabs are CPU, Threads, Kernel, IOP/SIF, RPC History, PAD, File/CD, GS, DMA/IO, Logs, Memory
(`ps2_debug_panel.cpp:2232-2282`). The PAD tab is handy to check that your button presses arrive
(port open, mode, pressure, last buttons).

---

## 4. Memory card / saving

How the `sceMc*` stubs work (`src/lib/Kernel/Stubs/MemoryCard.cpp`):

- **Location:** card 1 (port 0) = `<run folder>\mc0`, card 2 (port 1) = sibling folder `<run folder>\mc1`
  (`MemoryCard.cpp:115-152`; root = ELF folder `\mc0`, `src/lib/ps2_runtime.cpp:1128-1130`, `:1142-1149`).
  For us: `C:\PS2-NATIVE-PORTS\GTA-SAN-ANDREAS\Runtime\run_2026-11-28\mc0`.
- **Format on disk:** plain host folders and files, no `.ps2` card image. A guest path like
  `mc0:/SOMEDIR/FILE` becomes `mc0\SOMEDIR\FILE` (`MemoryCard.cpp:207-253`). You can copy/back up saves with
  Explorer.
- **Auto-create:** `sceMcInit` creates both `mc0` and `mc1` folders if missing (`MemoryCard.cpp:934-935`,
  `:154-158`). `sceMcMkdir` creates sub-folders (`:939-980`); `sceMcOpen` with the create flag creates files,
  but only if the parent folder already exists (`:1005`, `:1019-1022`).
- **Formatted?** Always reported as **formatted** after `sceMcInit` (`:928-932`; default `formatted = true`
  at `:82`). The formatted flag lives only in memory and is not saved to disk.
- **`sceMcGetInfo`** (`:859-912`): for a valid port/slot 0 it writes type = 2 (PS2 card), free = 0x2000
  (8192 clusters, roughly a full 8 MB card), format = 1, result = 0 (success). Only if the game itself calls
  `sceMcUnformat` in this session does it report "unformatted": free = 0, format = 0, result = -2
  (`kMcResultNoFormat`). Invalid port/slot gives result -4. It never returns -1 ("new card inserted"), which
  a real card does on first query; most games accept that.
- **Async model:** every command completes immediately; `sceMcSync` returns 1 with the stored result, or -1
  when nothing is pending (`:1193-1235`).
- **`sceMcGetEntSpace`** always reports 1024 (`:850-857`).
- **Danger:** `sceMcFormat` **deletes the whole `mc0` folder** and recreates it empty
  (`:667-695`, `remove_all` at `:680`). If GTA ever offers to format the card, say **No** unless the folder is
  empty or backed up.

**Will GTA be able to save?** From the code, very likely yes: the card is present, formatted and roomy, and
files/folders are real host files. Not yet tested. If saving fails, check the File/CD and Logs tabs of the
debug panel and look for `[MC]` lines in the stdout log (`MemoryCard.cpp:908`, `:1216`).

---

## 5. Window behaviour

- Window starts at **640x448** (`HOST_WINDOW_WIDTH = FB_WIDTH`, `HOST_WINDOW_HEIGHT =
  DEFAULT_DISPLAY_HEIGHT`, `src/lib/ps2_runtime.cpp:53-54`; values at `:44`, `:46`; 960x544 only on Vita, `:50-51`).
- **Resizable** (`SetConfigFlags(FLAG_WINDOW_RESIZABLE)`, `ps2_runtime.cpp:818`). Drag the edges or click
  Maximise. The picture is scaled to fit, keeping the aspect ratio, centred with black bars
  (`ps2_runtime.cpp:2627-2642`). No V-sync / high-DPI / fullscreen flags are set.
- Frame rate capped at 60 fps by the host loop (`ps2_runtime.cpp:823`).
- **No fullscreen mode or hotkey** (see section 3).
- Audio device is opened at start-up (`ps2_runtime.cpp:820-821`).

---

## 6. Quick start (once it boots)

1. Plug in an Xbox-style controller **before** starting (otherwise keyboard is used).
2. Start the game with `Builds\native\Start-GtaSaNative.ps1` (see `runtime-launch-options_2026-11-28.md`).
3. Press **F1** to hide the debug window.
4. Start = Start button / Enter. Confirm in menus = A / X key. Back = B / **C key** (never Esc).
5. Saves go to `Runtime\run_2026-11-28\mc0`. Back that folder up now and then.
6. Close with the window's X button (or Esc) only after you have saved in-game.

## 7. Known blockers / gaps (input and saving)

| Issue | Impact | Fix needed (code change + rebuild) |
|---|---|---|
| Esc = exit key and Circle | Accidental instant quit | `SetExitKey(KEY_NULL)` after `InitWindow` (`ps2_runtime.cpp:819`) |
| Keyboard has no analog sticks, no L3/R3 | Keyboard play almost impossible | Port the WASD-as-stick idea from `Pad.cpp:195-210` into `ps2_pad.cpp`, add right-stick keys, L3/R3 |
| Keyboard disabled when a pad is connected | Can't mix | Merge both branches in `ps2_pad.cpp` |
| Mapping hard-coded | No rebinding | Add config file / env var |
| Port 1 mirrors port 0 | No second player | Use `port` in `PSPadBackend::readState` |
| No rumble, binary pressure, digital triggers | Minor | `SetGamepadVibration` in vib stubs; use trigger axes |
| `sceMcFormat` wipes `mc0` | Data loss if confirmed | Back up `mc0` |
| No fullscreen hotkey | Fixed 12-15: F11 (borderless) | `ToggleBorderlessWindowed()` in the render loop |

## Settings file (12-15)

The launcher reads `settings.ini` in the run folder (`Runtime\run_2026-11-28`) and writes a commented template there
the first time. Remove the `#` in front of a line to use it:

| Setting | Values | Default |
|---|---|---|
| `MouseSensitivity` | number above 0 | 3.0 |
| `InvertMouseY` | 1 / 0 (F3 also toggles it in game) | 0 |
| `Fps60` | 1 / 0: 60 fps like the PCSX2 patch (cutscenes too, for now); needs a PC that runs the game above 30 fps | 0 |
| `Widescreen` | 1 = always 16:9, 0 = always 4:3; unset follows the Display menu | unset |
| `Fullscreen` | 1 / 0: start in borderless fullscreen (F11 switches while playing) | 0 |
| `NoColorFilter` | 1 / 0: no yellow tint (PCSX2 "Remove Color Filter", PC look) | 0 |
| `NoGhosting` | 1 / 0: no double image from the blur passes, keeps a slight bloom (PCSX2 "Remove Ghosting Effects") | 0 |

Invalid values are ignored with a warning. An environment variable set before launching
(`PS2X_MOUSE_SENS`, `PS2X_MOUSE_INVERT_Y`, `PS2X_GTA_60FPS`, `PS2X_GTA_WIDESCREEN`, `PS2X_FULLSCREEN`, `PS2X_GTA_POSTFX_OFF`, `PS2X_GTA_NO_GHOSTING`) wins over the file.
