# Shrek SuperSlam — native PC port (work in progress)

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

A native Windows build of **DreamWorks Shrek SuperSlam** (PS2, USA, SLUS-21197), made by statically recompiling the
game's MIPS executable to C++ and linking it against [BozoEngine](https://github.com/TheBozos/BozoEngine)'s runtime. It is
not an emulator. **No game data is in this repository**: you build it from your own copy of the game.

## Status

Early bring-up. In a window the intro movies play and the front end's menus draw in full (VIF1, VU0/VU1 microcode and
the GS packets translated natively; NGL's off-screen passes drawn on the GPU or into the GS memory). Sound plays: the
disc's SDRDRV runs translated on BozoEngine's libsd and mixer. Matches play (checked with a scripted Melee match):
the 3D arenas and characters draw at full speed on a fast PC. See "Known gaps".

## Requirements (Windows)

- Visual Studio 2022 (Build Tools are enough) with the *C++ Clang tools for Windows* component, or MSYS2 UCRT64 GCC 13+
  with CMake and Ninja on PATH. `scripts/toolchain.sh` finds either.
- Git for Windows (its bash runs the scripts), Python 3.8+.
- FFmpeg development files (shared LGPL build: `include/`, `lib/`, `bin/`) for the movies: set `SHREK_FFMPEG_ROOT`.
- Your own disc image of Shrek SuperSlam (USA): a 2048-byte `.iso`, or a `.cue`/`.bin`.

## Build

```sh
git clone --recurse-submodules <this repo> && cd shrek-superslam-recomp
SHREK_FFMPEG_ROOT=/path/to/ffmpeg JOBS=8 scripts/setup.sh "/path/to/DreamWorks Shrek - SuperSlam (USA).iso"
```

`setup.sh` builds the recompiler, extracts `SLUS_211.97` and the IOP modules into `disc/`, checks their SHA-1 against
the known release (`SHREK_SKIP_VERIFY=1` for another revision; expect breakage), recompiles the executable into
`build/generated/` and builds `build/shrek-recomp`. A 2048-byte `.iso` is read where it is (recorded in `disc/disc.txt`).
`JOBS` caps parallel compiles (default: one per 4 GB of RAM; the generated C++ is ~76 MB). The window build fetches
BozoEngine's pinned SDL3 and Dear ImGui at configure time; `SHREK_APP=0` builds a headless-only launcher.

## RecompLauncher

`recomplauncher.json` lets [RecompLauncher](https://recomplauncher.com) set the game up: the player picks their disc
image and an FFmpeg shared build (win64, LGPL) folder, and its setup step (`ShrekSuperSlam.cmd --prepare`, which runs
`scripts/recomplauncher-prepare.sh`) builds the game into the launcher's data folder (`recompdata/`: `disc/`, `build/`,
`user/` for the memory cards, settings and logs). The build needs the same tools as above on the player's PC; it says
which one is missing. After an update it builds again only when the sources or the disc changed. Play starts
`ShrekSuperSlam.cmd`, which runs that build (or `build\shrek-recomp.exe` outside the launcher). The port has no
self-updater. `scripts/package-release.sh v0.1.0` makes the release zip (committed sources only, the two files at its top).

## Run

```sh
./shrek.sh                                  # the launcher, then the game in a window (see Controls)
./shrek.sh --headless --frames 600          # no window, as fast as it runs, then a report
SHREK_STATS=1 ./shrek.sh --headless --frames 600
```

| Option / variable | Meaning |
|---|---|
| `--disc-dir` / `SHREK_DISC_DIR` | folder `setup.sh` wrote (default `disc/`) |
| `--iso` / `SHREK_ISO` | disc image to stream from (default: `disc.txt`'s `iso=`) |
| `--frames` / `SHREK_FRAMES` | stop after N frames (0: run until the game ends) |
| `--pad-script` / `SHREK_PAD_SCRIPT` | scripted controller input (BozoEngine pad script) |
| `--card-dir` / `SHREK_CARD_DIR` | memory card folder (default: the launcher's two cards when playing, fresh cards in memory with a pad script) |
| `SHREK_CARD1`, `SHREK_CARD2` | the folder of the card in that slot, or `none` for an empty slot |
| `SHREK_PAD2_SCRIPT` ... `SHREK_PAD4_SCRIPT` | scripted input for players 2-4 (checks) |
| `SHREK_NET=host`, `SHREK_NET=join:ADDRESS` | online play without the launcher; `SHREK_NET_DELAY=N` (the guest's) sets the input delay in frames, `SHREK_NET_BIND=ADDRESS` (the host's) listens there only |
| `--printf` / `SHREK_PRINTF=1` | print the game's own debug output |
| `--headless` / `SHREK_HEADLESS=1` | no window, no sound output, no input but a pad script |
| `--fullscreen` | start fullscreen (otherwise `video.ini`, edited with F2) |
| `--no-launcher` / `SHREK_NO_LAUNCHER=1` | straight to the game with the launcher's saved options |
| `SHREK_CAPTURE=300,900`, `SHREK_CAPTURE_DIR` | save the picture as a PNG after those frames (keep captures out of the repo) |
| `SHREK_HIDDEN=1` | with captures: render without showing the window (checks) |
| `SHREK_WINDOW_STATS=1` | frame rate, frame times and the sound queue every 2 s |
| `SHREK_AUDIO_DUMP=file` | also write the sound there (raw 48 kHz stereo 16-bit; headless too) |
| `SHREK_FRAME_CLOCK=1` | every 60 frames, the EE time, vblanks and sound they took (pacing checks) |
| `SHREK_STATS=1` | report threads, I/O sites and library calls at the end |
| `SHREK_PROFILE_IO=1` | count I/O accesses per site (with `SHREK_STATS`) |
| `SHREK_GS=0` | skip the VIF1/VU1/GS model (debugging only: NGL then times out on VIF1) |
| `SHREK_GS_STATS=1` | report VIF1 interrupts, VU1 programs, GS packets and primitives at the end |
| `SHREK_GS_DMA=N`, `SHREK_GS_TRACE=N`, `SHREK_GS_UPLOADS=N`, `SHREK_GS_TRACE_AT=frame` | trace N DMA tags / primitives / image uploads from a frame (in a window) |
| `SHREK_GS_NO_AUX=1` | leave out draws into the picture from off-screen images (NGL's glow) |
| `SHREK_GS_DUMP=folder` | write the first 200 textures decoded (from `SHREK_GS_TRACE_AT`) as PNGs |
| `SHREK_VU_DUMP=folder`, `SHREK_GS_DUMP_PROG=hex` | write VU1's code and data memory at that VU1 program's first traced draw |
| `SHREK_VU_COMPILED=0` | interpret the VU1 microcode instead of running the translated code (comparisons) |
| `SHREK_VU_HASH=1` | with `SHREK_GS_STATS=1`: a hash of VU1's registers after every program (translated vs interpreted) |
| `SHREK_VU_MPGLOG=file` | log every distinct VU1 microcode upload (finding new pieces for `port/vu1_programs.txt`) |
| `SHREK_GS_CHECK_REUSE=1` | with `SHREK_GS_STATS=1`: decode every texture reused from unchanged bytes anyway and count differences |
| `SHREK_VU_STALLS=0` | no VU pipeline stalls (flags then seen 4 instruction pairs late; for comparisons) |
| `SHREK_IPU_DUMP=file` | write the movie data the game sends to the IPU (compare it with the disc's `.M2V`) |
| `SHREK_UNLOCK_ALL=1` | turn on the game's own developer switch that unlocks every arena and character (checks; not saved to the card) |
| `PS2X_USER_DIR=folder` | use that folder instead of `%APPDATA%\ShrekSuperSlam_Recomp` (tests) |

## Online play

Two PCs, one player each, over the internet or at home. Both run the game in step and send each other only the controller.

1. Put both PCs on one VPN: [Tailscale](https://tailscale.com/download) (share your PC with your friend, or use one tailnet) or
   [Radmin VPN](https://www.radmin-vpn.com/) (join the same network). In one house no VPN is needed.
2. The host: launcher, Play online, Host game, and tells the other player the address shown beside the VPN's name.
3. The guest: Play online, the address, Join game. Both games start. In the character select the guest presses START to join.

- The host is player 1 and plays with their own memory cards. The guest is player 2 on a copy of them (`online/` in the user
  folder, made new each time); the guest's own cards are not touched.
- Both need the same version of this repository, built from their own disc: it is compared when they meet (`scripts/buildid.py`).
- Port 21197, TCP and UDP. If Windows asks about the firewall on the host, allow the game (VPNs often count as public networks).
- The controls answer a little later the longer the way: 2 frames at least, chosen from the ping. A PC too slow for the game slows
  both. The Pause key does nothing online (the game's own START pause does).
- If the other player leaves or the line drops for 10 seconds, the game says so and goes on alone.

## Launcher

In a window the launcher comes first. **Home** shows whether your disc's files are ready, with **PLAY**. Its pages:

- **Controls**: each player's keyboard and gamepad bindings, players 1 to 4 (`input.ini`). Clicking a player lists the
  controllers connected now; Automatic gives player n the nth plugged in.
- **Display**: window or full screen, resolution, render options (`video.ini`).
- **Play online**: host or join a match with another PC (below, "Online play").
- **Memory cards**: the card in each of the two slots, with its saves and free space, or no card; new cards by name. One
  card cannot be in both slots: choosing it in the other swaps them. The game loads and saves on slot 1. Kept in
  `launcher.ini`.
- **Disc check**: each file setup extracted, hashed (SHA-1): the executable against the known release, the IOP modules
  against what setup recorded.
- **Debug options**: the game's own debug output, the end-of-run report, frame timing and frame captures
  (`launcher.ini`).
- **Mods** (the button at the top right): the port's optional features, grouped, each on or off with its options:
  Unlock Everything (the game's own developer switch; nothing about it goes on the memory card), HD texture packs,
  texture upscaling and smoothing, sharp pixels, widescreen (16:9, 16:10, 21:9, 32:9: the game's camera made wider, the HUD
  kept in shape, menus/movies 4:3, online always 4:3; `SHREK_ASPECT` for checks), anti-aliasing, the monitor's frame rate, debug output and frame timing
  (`video.ini`, `launcher.ini`). **Installed packages** lists the texture packs in the user folder's `mods/` (each a
  folder of `<identity>.png` replacements); **Install texture pack** copies a folder there.

Escape or **< Back** returns to Home; a gamepad steers it too. `--no-launcher`, a pad script, `SHREK_HIDDEN=1` or a
start from [RecompLauncher](https://recomplauncher.com) go straight to the game with the saved options.
`SHREK_LAUNCHER_PAGE=controls|display|online|cards|disc|debug|mods` opens on a page (`SHREK_LAUNCHER_MOD=<feature>|packages`: on
the Mods page, that one), `SHREK_LAUNCHER_SHOT=file.png` saves its picture and closes it, `SHREK_LAUNCHER_AUTOPLAY=1` presses
PLAY, `SHREK_LAUNCHER_CLICKS=x,y;...` clicks those points of the picture first (checks; with `SDL_WINDOW_ACTIVATE_WHEN_SHOWN=0`,
or the real mouse's position wins).

## Controls

| Keyboard | PS2 controller |
|---|---|
| Arrow keys or W A S D | D-pad |
| X or Space, C or Esc, Z, V | Cross, Circle, Square, Triangle |
| Q, E, Left Shift, Right Shift | L1, R1, L2, R2 |
| Enter, Tab | Start, Select |

A gamepad works as player 1's controller as soon as it is plugged in; a second one is player 2. **F11** or
**Alt+Enter** switches full screen, **F2** opens the settings (controls, video), **F12** saves a screenshot, **Pause**
pauses, and the backquote key held fast-forwards. Esc is Circle (back in the menus); closing the window ends the game.

Saves, settings and logs are kept in `%APPDATA%\ShrekSuperSlam_Recomp` (`launcher.ini` too): the memory cards as folders, `mc0` and `mc1`
(Card 1 and Card 2) and `cards/<name>` (one file per card file), the bindings in `input.ini` (which gamepad plays which player: `[player1] gamepad = 1`),
the video settings in `video.ini`.

## How it fits together

- `ps2recomp/` — BozoEngine, pinned on the branch `feature/shrek-superslam-support`.
- `port/symbols.txt` — the executable ships without symbols; this map names its SDK functions (names and addresses only).
  Maintainers remake it with `scripts/symbolmap.sh <reference.elf>`; hand-checked names are in `port/symbols_reviewed.txt`.
- `port/overrides.txt`, `src/port.cpp` — the port's replacements of game functions (NGL's flip ends each frame).
- `src/gs.cpp`, `src/vu1.cpp` — VIF1 (with NGL's interrupt handshake), VIF0's microcode uploads, a VU
  interpreter (VU1, and NGL's and Havok's VU0 programs; pipeline stalls, flag, Q and P timing modelled by cycle) and the GS translator, taken
  from the Kung Fu Fighting port (the VU interpreter's origin is in `THIRD_PARTY.md`).
- `src/launcher.cpp` — the launcher, adapted from the Kung Fu Fighting port's.
- `scripts/vu1gen.py`, `port/vu1_programs.txt` — NGL's VU1 microcode, translated to C++ at build time from your copy
  of the executable (the list holds only places and checksums); pieces not listed are interpreted.
- `src/display.cpp` — the window's frame: the GS translator's picture published, the game held to 60 frames a second.
- `src/sound.cpp` — the disc's SDRDRV.IRX, translated to C++ at build time, on BozoEngine's native libsd.
- Generated code is never edited or committed: fixes go into the symbol map, the port, or the engine.

## Known gaps

- Off-screen draws into the GS memory are sprites only (all NGL's menus use); others are skipped and counted
  (`SHREK_GS_STATS=1`).
- Memory cards are folders of files, not raw `.mcd` card images (emulators cannot read them directly).
- VU0 microprograms run on the interpreter with VU1's memory size (no 4 KB wrap).

## Contributing

Install the hook that refuses game data: `git config core.hooksPath scripts/hooks` (`setup.sh` does it). Never commit
anything from `disc/`, `build/` or `work/`, nor images, executables, modules, saves or captures.

## Legal

Not affiliated with or endorsed by DreamWorks, Activision or Shaba Games. Shrek SuperSlam is their property. This
repository contains no game code or data; you must supply your own legally obtained copy of the game.
