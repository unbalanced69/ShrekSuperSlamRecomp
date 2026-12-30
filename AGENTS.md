# AGENTS.md

Guidance for AI coding agents (and people) working on this repository: a native Windows port of Shrek SuperSlam (PS2, USA,
SLUS-21197) made by static recompilation on [BozoEngine](https://github.com/TheBozos/BozoEngine). Read `README.md` for
what the port does; this file is how to work on it.

## Hard rules

1. **No game data in any repository, ever.** No disc images, extracted files, executables, BIOS dumps, generated code,
   screenshots, captures, audio dumps or memory cards. `disc/`, `build*/`, `generated/`, `work/` are ignored; the
   pre-commit hook (`scripts/hooks/pre-commit`, installed by `git config core.hooksPath scripts/hooks`) refuses game data
   by extension and size. Never bypass it.
2. **Never hand-edit generated code.** Everything under `build/generated/` is rebuilt from the disc. Fix the symbol map
   (`port/symbols.txt`), the overrides (`port/overrides.txt` + `src/port.cpp`), the recompiler or the runtime instead, so
   the fix is general.
3. **Framework fixes go in the engine**, `ps2recomp/` (a submodule on branch `feature/shrek-superslam-support` of the
   maintainer's BozoEngine fork). Commit and push the engine first, then commit the new submodule pointer here.
4. **Cap build parallelism** at about one job per 4 GB of RAM (`-j 8` on 32 GB). After every build check that no
   clang/ninja/cmake processes are left running.
5. **Ask before** committing, pushing, creating remote repositories, rewriting history or anything else hard to undo,
   unless the maintainer has asked for exactly that.
6. **Never test on the maintainer's real save or settings** (`%APPDATA%\ShrekSuperSlam_Recomp`): give every test run its
   own `PS2X_USER_DIR`. Stop only processes you started.

## Build

```sh
. scripts/toolchain.sh            # puts clang++, cmake and ninja on PATH (Visual Studio Build Tools, or MSYS2 GCC)
cmake --build build --target shrek-recomp -j 8
```

First time: `scripts/setup.sh "/path/to/your.iso"` (extracts the disc into `disc/`, configures and builds). Run
`cmake --build` only with the toolchain sourced: without it a re-configure fails and empties `build/CMakeCache.txt`; if
that happens, re-run setup.sh's `cmake -S . -B build -G Ninja ...` line. The running exe locks the build: close it first.

## Run and check

- `./shrek.sh` — the launcher, then the game.
- `./shrek.sh --headless --frames N --pad-script FILE` — no window; a scripted controller.
- Useful switches (all in README's "Run" table): `PS2X_USER_DIR` (test folder), `SHREK_HIDDEN=1` (hidden window),
  `PS2X_AUDIO_MUTE=1`, `SHREK_CAPTURE=frames` + `SHREK_CAPTURE_DIR`, `SHREK_WINDOW_STATS=1`, `SHREK_STATS=1`,
  `PS2X_PROFILE=from:to:file`, `SHREK_ASPECT=16:9`.
- Launcher pictures: `SHREK_LAUNCHER_PAGE=...`, `SHREK_LAUNCHER_NET=...`, `SHREK_LAUNCHER_CLICKS=x,y;...`,
  `SHREK_LAUNCHER_SHOT=file.png`, `SHREK_LAUNCHER_WAIT=frames`. `SHREK_LAUNCHER_PADS=ps5,xbox`
  plugs in virtual gamepads. A click on a player opens its controller list, and the next click only closes it.
- Online without the launcher: `SHREK_NET=host` / `SHREK_NET=join:127.0.0.1` with `SHREK_NET_BIND=127.0.0.1`,
  `SHREK_NET_PLAYERS=2..4`, `SHREK_NET_NAME`, `SHREK_NET_PASSWORD`, `SHREK_NET_MOVE=from:to`, `SHREK_NET_SAY=text`.
  A good online check: a host and 1-3 guests on this PC, hidden, same `--frames` and `SHREK_CAPTURE`; every
  `[shrek:net] ended ... checksums agreed` line must show no mismatch and the captures must be byte-identical.

Verify a change by running the game, not only by building: compare captures and logs before and after.

## Layout

| Path | What |
|---|---|
| `src/main.cpp` | start-up: options, launcher, online session, the game loop |
| `src/port.cpp`, `port/overrides.txt` | replacements of game functions (frame end, widescreen aspect, ...) |
| `src/gs.cpp`, `src/vu1.cpp` | VIF/VU interpreter and the GS translator (runs on its own thread) |
| `src/display.cpp`, `src/sound.cpp` | frame pacing; the disc's sound driver on BozoEngine's libsd |
| `src/launcher.cpp` | the launcher: Home, pages, Mods, Netplay (ImGui on SDL3) |
| `src/netplay.cpp` | lobbies (UDP 21198 broadcast), rooms (TCP), lockstep match through the host (UDP) |
| `scripts/` | setup, toolchain, symbol map, VU1 generator, release packaging, the pre-commit hook |
| `work/` | ignored scratch: logs, captures, test scripts, `work/NOTES.md` (the running log of findings) |

## Working notes

- `work/NOTES.md` (local, ignored) holds the history of findings and checks: read it first when it exists, add to it
  when you learn something non-obvious.
- Fixes may be borrowed from the Kung Fu Fighting port (the sibling repository this one was copied from).
- Commit messages: what changed and why, in plain words; end with the co-author line your tool asks for.

## Current state (2026-12-18)

Playable: menus, Story with cutscenes, matches, sound, saves, 4 players, widescreen, Mods page, Netplay with rooms of up
to four PCs. Open: raw `.mcd` cards, CHD discs, widescreen menu backdrops, a lobby server for "Online Netplay", and
online play checked only between copies on one PC so far. See README's "Known gaps".
