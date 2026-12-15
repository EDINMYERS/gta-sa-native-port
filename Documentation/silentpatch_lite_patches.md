# SilentPatch Lite fixes (recompiler patches)

```toml
# Append to Analysis/PS2Recomp/gta_sa_config_main_ovl_stubs.toml, then Regen-Diff.ps1 and -Apply (19 generated files change).
# SilentPatch Lite fixes for v3.00 (DanielSantos / kesterstudios pnach); originals verified in SLUS_209.46.
[patches]
instructions = [
    { address = "0x4A4D94", value = "0x34630002" }, # license plates: linear filtering (ori v1,1 -> 2)
    { address = "0x59DFEC", value = "0x24060001" }, # cheat melee ammo 1: knife
    { address = "0x59E0F8", value = "0x24060001" }, # knife
    { address = "0x59E2C0", value = "0x24060001" }, # chainsaw
    { address = "0x59E394", value = "0x24060001" }, # chainsaw
    { address = "0x59FDDC", value = "0x24060001" }, # parachute
    { address = "0x59FB1C", value = "0x24060001" }, # katana
    { address = "0x295C00", value = "0x2C61FFFF" }, # 014C cargen counter: slti -> sltiu
    { address = "0x295C04", value = "0x10000004" }, # 014C cargen counter: beqz -> b
    { address = "0x2E42FC", value = "0x00000000" }, # Pay n Spray: do not clean the car before the doors close
    { address = "0x407464", value = "0x00000000" }, # muzzle flash from the last bullet
    { address = "0x2AE4B0", value = "0x00000000" }, # help boxes can show with a big message
    { address = "0x2AAC54", value = "0x00000000" }, # weapon icon fix (crosshair z-write state)
    { address = "0x2AB394", value = "0x00000000" }, # weapon icon fix
    { address = "0x2AB3C4", value = "0x00000000" }, # weapon icon fix
]

```
