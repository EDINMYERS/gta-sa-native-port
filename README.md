# GTA San Andreas native PC port

Project files for the native Windows port of the PS2 version, built on a PS2Recomp fork.

- `Builds/native/` launcher, A/B scripts, hand-written glue (`*.inc`), CMake project.
- `Documentation/` status board (`OPEN-ISSUES_2026-11-29.md`), design notes, patches.
- `Tools/strata/` local-model worker setup (Aider / OpenCode against Strata; keys come from env vars).
- Runtime fork: branch `runtime` of this repo (PS2Recomp `gta-sa-local`).

No game data and no code generated from the game is stored here. You need your own copy of the game to build it.
