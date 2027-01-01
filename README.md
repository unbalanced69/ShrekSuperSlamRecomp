# Shrek SuperSlam — native PC port (work in progress)

<a href="https://recomplauncher.com/game/shreksuperslamrecomp"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>
<a href="https://quiverlauncher.com/apps/shrek-superslam-shrek-superslam-pc"><img src="https://quiverlauncher.com/badges/available-on-quiver.png" alt="Available on Quiver Launcher" height="48"></a>

A native Windows build of **DreamWorks Shrek SuperSlam (USA, SLUS-21197)** for the PlayStation 2, made by statically
recompiling the game's EE executable to C++ with [BozoEngine](https://github.com/TheBozos/BozoEngine) and linking it
against BozoEngine's runtime, which answers the game's library calls natively (no PS2 hardware is emulated).

**You must supply your own copy of the game.** This repository contains no game data, no executables from the disc and
no code generated from them; everything is rebuilt from your disc image on your machine.

## Status

Playable, still a work in progress (as of 2026-12-18). The launcher opens the game in a window with sound, its movies,
every front-end menu, Story mode with its cutscenes, and the matches, at a steady 60 frames a second on a fast PC.

| Area | State |
|---|---|
| Recompilation | `SLUS_211.97` recompiles completely; the executable ships without symbols, so `port/symbols.txt` names its SDK functions |
| Boot | the intro movies, the front end and every menu; Story mode with its cutscenes, Melee and the other match types |
| Sound | the disc's IOP sound driver (`SDRDRV.IRX`), translated from your disc at build time, on BozoEngine's libsd and mixer: music, voices and effects |
| Movies | decoded natively (FFmpeg) and shown in the window, with their sound |
| Graphics | VIF1, VU0 and VU1 microcode and the GS packets translated natively (`src/gs.cpp`, `src/vu1.cpp`); NGL's VU1 programs translated to C++ from your disc at build time, an interpreter for the rest. The GS translation runs on a thread of its own, so heavy cutscene frames do not stutter. Off-screen draws into the GS memory are sprites only (all NGL's menus use); others are skipped and counted (`SHREK_GS_STATS=1`) |
| Speed | 60 fps in the menus, cutscenes and matches on a fast PC |
| Input | keyboard and gamepads reach the game as its controllers; four players through the multitap; the launcher's Controls page sets them up |
| Saves | memory cards in both slots, chosen in the launcher. They are folders of files, not raw `.mcd` card images (emulators cannot read them directly) |
| Widescreen | 16:9, 16:10, 21:9 and 32:9 from the launcher's Mods page: the game's camera made wider, the HUD kept in shape. Menus whose backdrop is a 3D plane sized for 4:3 keep black corners; online matches are always 4:3 |
| Netplay | up to four PCs, one player each, on a home network, Radmin VPN or Tailscale: lobbies, rooms with chat, kick and seat moves (see "Netplay" below). Checked with up to four copies on one PC; reports from real matches between PCs are welcome. "Online Netplay" (a lobby server, players anywhere without a VPN) is not built yet |
| RecompLauncher | `recomplauncher.json`: the launcher checks your disc and builds the game on your PC |
| Known gaps | VU0 microprograms run on the interpreter with VU1's memory size (no 4 KB wrap) |

## Requirements

Windows 10/11 with:

- **Git** (Git for Windows, whose Git Bash runs the scripts) and **Python 3.8+**;
- a C++20 toolchain, CMake 3.20+ and Ninja — either
  - **Visual Studio 2022** (Build Tools are enough) with *Desktop development with C++* and the
    *C++ Clang tools for Windows* component (the scripts use its clang++, CMake and Ninja), or
  - **MSYS2 UCRT64** with GCC 13+, CMake and Ninja on `PATH`;

  `scripts/toolchain.sh` finds either;
- **FFmpeg** development files for the game's movies: a shared LGPL build with `include/`, `lib/` and `bin/`
  (its DLLs are copied beside the launcher), unpacked anywhere outside the repository. Point `SHREK_FFMPEG_ROOT` at it;
- your own disc image of Shrek SuperSlam (USA): a 2048-byte `.iso`, a `.cue`/`.bin`, or a `.chd`.

The window's libraries, SDL3 and Dear ImGui, are downloaded the first time the build is configured (BozoEngine's
pinned releases); `SHREK_APP=0` builds without them (no window).

## Build

**The easy way (Windows):** download or clone this repository and double-click **`Setup.cmd`**. It:

1. checks for Git for Windows, Python and Visual Studio's C++ Clang tools, and offers to install what is missing
   (with winget, or by opening its download page);
2. asks for your disc image in a file window (next time it offers the same one);
3. finds FFmpeg's development files, or offers to download the LGPL shared build into `ffmpeg\` here (about 90 MB);
4. builds the game (the first build takes a while; later runs only rebuild what changed);
5. offers Start menu and desktop shortcuts to the game.

Put the folder somewhere plain, such as `C:\Games\ShrekSuperSlam`: builds in OneDrive or Program Files often fail (Setup
warns). Run it again after updating the repository. Its options (`-Disc`, `-FFmpeg`, `-Shortcuts yes|no`, `-Jobs`) are at the top
of `scripts/setup-windows.ps1`.

**By hand**, from Git Bash:

```sh
git clone --recurse-submodules <this repository> shrek-superslam-recomp
cd shrek-superslam-recomp
SHREK_FFMPEG_ROOT=/path/to/ffmpeg scripts/setup.sh "/path/to/DreamWorks Shrek - SuperSlam (USA).iso"
```

`setup.sh` accepts a 2048-byte `.iso` (read where it is, recorded in `disc/disc.txt`), a `.cue`, a `.bin` or a
`.chd` (unpacked to `disc/game.iso`, about 1.8 GB, by a small reader made with libchdr, downloaded that once). It:

1. fetches BozoEngine (the `ps2recomp` submodule) if needed;
2. extracts `SLUS_211.97` and the IOP modules into `disc/`, checking their SHA-1s against the known release;
3. builds the recompiler, recompiles the executable into `build/generated/` (about 76 MB of C++), translates NGL's VU1
   microcode (listed in `port/vu1_programs.txt`, read by `scripts/vu1gen.py`), and builds `build/shrek-recomp`.

| Variable | Effect |
|---|---|
| `JOBS` | parallel compile jobs (default: one per 4 GB of RAM; the generated C++ is large) |
| `SHREK_SKIP_VERIFY=1` | accept a disc whose files do not match the known release (expect breakage) |
| `SHREK_ENGINE_DIR` | build against another BozoEngine tree instead of the submodule |
| `SHREK_CXX` | the C++ compiler to use (default: `g++` if on `PATH` with CMake and Ninja, else Visual Studio's `clang++`) |
| `SHREK_FFMPEG_ROOT` | **required**: the FFmpeg folder (see Requirements) |
| `SHREK_APP=0` | build without the window (headless only) |

## Run

```sh
./shrek.sh
```

opens the launcher, then the game in a window. From Explorer or PowerShell you can also start `build\shrek-recomp.exe`
directly. Without a window (tests, a quick check), `./shrek.sh --headless --frames 600` runs as fast as it can and exits
with a report (`SHREK_STATS=1` for more).

| Option / variable | Effect |
|---|---|
| `--disc-dir` / `SHREK_DISC_DIR` | folder `setup.sh` wrote (default `disc/`) |
| `--iso` / `SHREK_ISO` | disc image to stream from (default: `disc.txt`'s `iso=`) |
| `--frames` / `SHREK_FRAMES` | stop after N frames (0: run until the game ends) |
| `--pad-script` / `SHREK_PAD_SCRIPT` | scripted controller input (BozoEngine pad script) |
| `--card-dir` / `SHREK_CARD_DIR` | memory card folder (default: the launcher's two cards when playing, fresh cards in memory with a pad script) |
| `SHREK_CARD1`, `SHREK_CARD2` | the folder of the card in that slot, or `none` for an empty slot |
| `SHREK_PAD2_SCRIPT` ... `SHREK_PAD4_SCRIPT` | scripted input for players 2-4 (checks) |
| `SHREK_NET=host`, `SHREK_NET=join:ADDRESS` | online play without the launcher; the host starts once `SHREK_NET_PLAYERS=N` (2-4) are in its room. `SHREK_NET_NAME`, `SHREK_NET_PASSWORD`, `SHREK_NET_LOBBY` (the lobby's name), `SHREK_NET_DELAY=N` (the host's: input delay in frames), `SHREK_NET_BIND=ADDRESS` (the host's: listens there only); checks of the room: `SHREK_NET_SAY=text`, `SHREK_NET_MOVE=from:to` |
| `SHREK_LAUNCHER_NET=lobbies\|host\|join\|settings\|room\|join:ADDRESS` | the launcher opens Netplay on that view or dialog, or hosts / joins at once (with `SHREK_LAUNCHER_SHOT`, `SHREK_LAUNCHER_WAIT=frames`) |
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

### The launcher

The launcher comes first. **Home** shows whether your disc's files are ready, with **PLAY**. Its pages:

- **Controls**: the keyboard and gamepads connected now, and each player's bindings, players 1 to 4 (`input.ini`). Clicking a
  connected device shows its buttons on the controller; a label picks the button to change. Clicking a player lists the
  controllers connected now; Automatic gives player n the nth plugged in.
- **Display**: window or full screen, resolution, render options (`video.ini`).
- **Netplay**: lobbies on your network, a room of up to four PCs with chat (below, "Netplay").
- **Memory cards**: the card in each of the two slots, with its saves and free space, or no card; new cards by name. One
  card cannot be in both slots: choosing it in the other swaps them. The game loads and saves on slot 1. Kept in
  `launcher.ini`.
- **Disc check**: each file setup extracted, hashed (SHA-1): the executable against the known release (or, for another
  revision built with `SHREK_SKIP_VERIFY=1`, against what setup recorded), the IOP modules
  against what setup recorded.
- **Debug options**: the game's own debug output, the end-of-run report, frame timing and frame captures
  (`launcher.ini`).
- **Mods** (the button at the top right): the port's optional features, grouped, each on or off with its options:
  Unlock Everything (the game's own developer switch; nothing about it goes on the memory card), HD texture packs,
  texture upscaling and smoothing, sharp pixels, widescreen (16:9, 16:10, 21:9, 32:9: the game's camera made wider, the HUD
  kept in shape, menus/movies 4:3, online always 4:3; `SHREK_ASPECT` for checks), anti-aliasing, the monitor's frame rate, debug output and frame timing
  (`video.ini`, `launcher.ini`). **Installed packages** lists the texture packs in the user folder's `mods/` (each a
  folder of `<identity>.png` replacements); **Install texture pack** copies a folder there.

Escape or **< Back** returns to Home; a gamepad steers it too. `--no-launcher`, a pad script or `SHREK_HIDDEN=1` go
straight to the game with the saved options. A start from [RecompLauncher](https://recomplauncher.com) opens the
launcher too, in its desktop and Big Picture modes. Settings, saves
and logs are kept in `%APPDATA%\ShrekSuperSlam_Recomp`.

Checks of the launcher: `SHREK_LAUNCHER_PAGE=controls|display|online|cards|disc|debug|mods` opens on a page
(`SHREK_LAUNCHER_MOD=<feature>|packages`: on the Mods page, that one), `SHREK_LAUNCHER_SHOT=file.png` saves its picture and
closes it, `SHREK_LAUNCHER_AUTOPLAY=1` presses PLAY, `SHREK_LAUNCHER_PADS=ps5,xbox` plugs in virtual gamepads (`SHREK_LAUNCHER_STICK=x,y`: their left stick held there, in percent), `SHREK_LAUNCHER_CLICKS=x,y;...` clicks those points of the picture
first.

### Netplay

Up to four PCs, one player each, over the internet or at home. Every PC runs the game in step and sends the others only its
controller. In the launcher: **Netplay**, then **LAN / Direct IP** (the **Online Netplay** card, through a lobby server, is
not there yet).

1. Put everyone on one network: at home nothing is needed; over the internet one VPN, [Radmin VPN](https://www.radmin-vpn.com/)
   (join the same network) or [Tailscale](https://tailscale.com/download) (share your PC with your friends, or one tailnet).
2. The host: **Host Lobby**: its name, 2 to 4 players, the address shown to friends, the port, a password if wanted.
3. The others: the lobby appears in the list by itself on a home network or Radmin VPN (with its players and latency):
   **Join**. Over Tailscale, or for a lobby not listed: **Join Direct** with the host's address.
4. In the room everyone sees the seats (P1 to P4, each one's latency) and can chat. The host can drag a player to another seat
   or kick them (the boot), then presses **PLAY**; every game starts. In the character select each player presses START.

- Your name in rooms, the port lobbies are hosted on and the input delay are in **Network Settings** (or the name button at the
  top right).
- Everyone plays on a copy of the host's memory cards (`online/` in the user folder, made new each match); the guests' own
  cards are not touched. The host's Unlock Everything counts for everyone, and online matches are 4:3.
- Everyone needs the same version of this repository, built from their own disc: it is compared when joining
  (`scripts/buildid.py`); a lobby of another version is listed as such.
- The host's port (21197 unless changed), TCP and UDP, and UDP 21198 for the lobby list. If Windows asks about the firewall,
  allow the game (VPNs often count as public networks).
- The controls answer a little later the longer the way: 2 frames at least, chosen from the pings (a guest's input goes through
  the host to the others). A PC too slow for the game slows everyone. The Pause key does nothing online.
- If someone leaves or their line drops for 10 seconds, the others are told and the game goes on without them.

### RecompLauncher

[RecompLauncher](https://recomplauncher.com) can set the game up and start it (`recomplauncher.json`). It asks for
your disc image and an FFmpeg shared build (win64, LGPL) folder. Its setup step (`ShrekSuperSlam.cmd --prepare`, which
runs `scripts/recomplauncher-prepare.sh`) then builds the game on your PC, the same way `scripts/setup.sh` does. This
needs the same tools as above; it says which one is missing. Everything it writes stays in the launcher's
`recompdata` folder:

- `disc/`: the files read from your disc.
- `build/`: the recompiled game.
- `user/`: memory cards, settings and logs.

After an update it builds again only when the sources or the disc changed. Play starts `ShrekSuperSlam.cmd`, which
runs that build (or `build\shrek-recomp.exe` outside the launcher). The port has no self-updater. The release zip
(see "Releases") holds only committed sources: no game data and no code made from the disc.

### In the window

| Key | Controller |
|---|---|
| Arrows / WASD | D-pad |
| X or Space, C or Esc, Z, V | Cross, Circle, Square, Triangle |
| Q, E, Left Shift, Right Shift | L1, R1, L2, R2 |
| Enter, Tab | Start, Select |

A gamepad works as player 1's controller as soon as it is plugged in; a second one is player 2.
Two sliders on the Controls page set its sticks: **Stick dead zone** (more if the character or a menu moves by itself)
and **Full push at** (less if a full push does not always count as one).
**F11** or
**Alt+Enter** switches full screen, **F2** opens the settings (controls, video), **F12** saves a screenshot, **Pause**
pauses, and the backquote key held fast-forwards. Esc is Circle (back in the menus); closing the window ends the game.

Saves, settings and logs are kept in `%APPDATA%\ShrekSuperSlam_Recomp` (`launcher.ini` too): the memory cards as
folders, `mc0` and `mc1` (Card 1 and Card 2) and `cards/<name>` (one file per card file), the bindings in `input.ini`
(which gamepad plays which player: `[player1] gamepad = 1`), the video settings in `video.ini`.

## Releases

A release is a **build kit**: this repository and BozoEngine's sources, `Setup.cmd` and `START_HERE.txt`, with no game
code or data (`scripts/package_kit.py` refuses anything that looks like it). Players build it from their own disc.

1. Put the new version in `VERSION` (for example `0.2.0`; `0.2.0-beta1` for a test build) and what changed under
   "In @VERSION@" in `packaging/kit/RELEASE_NOTES.md`. Commit and push.
2. Tag that commit and push the tag: `git tag v0.2.0` then `git push origin v0.2.0`.
3. GitHub Actions (`.github/workflows/release.yml`) builds `ShrekSuperSlam-Recomp-v0.2.0-Windows-x64.zip` and publishes
   a GitHub Release with it. A tag with a `-` becomes a pre-release, which RecompLauncher treats as a beta. RecompLauncher
   finds releases through `"repo"` in `recomplauncher.json` and picks the zip by "Windows-x64" in its name.

`scripts/package-release.sh` (or `python scripts/package_kit.py`) makes the same zip in `dist/` locally, to check it
first; the Actions tab's "Run workflow" builds it on GitHub without publishing. Releases that only change documents
need no tag.

## Repository layout

| Path | What |
|---|---|
| `ps2recomp/` | BozoEngine, a git submodule pinned to this game's branch (`feature/shrek-superslam-support`) of the fork [unbalanced69/BozoEngine](https://github.com/unbalanced69/BozoEngine) |
| `CMakeLists.txt` | recompiles the executable at build time and builds the launcher |
| `src/` | `launcher.cpp` (the launcher, adapted from the Kung Fu Fighting port's: its pages, the Mods page and Netplay), `netplay.cpp` (lobbies found by broadcast, the room over TCP, the match in lockstep over UDP through the host, checksums of the game's memory), `port.cpp` (the port's replacements of game functions: NGL's flip ends each frame), `gs.cpp` and `vu1.cpp` (VIF1 with NGL's interrupt handshake, VIF0's microcode uploads, a VU interpreter for VU1 and NGL's and Havok's VU0 programs with pipeline stalls and flag, Q and P timing modelled by cycle, and the GS translator, taken from the Kung Fu Fighting port), `display.cpp` (the window's frame, the game held to 60 frames a second), `sound.cpp` (the disc's `SDRDRV.IRX`, translated at build time, on BozoEngine's native libsd) |
| `port/symbols.txt` | the symbol map: names and addresses of the stripped executable's SDK functions. Maintainers remake it with `scripts/symbolmap.sh <reference.elf>`; hand-checked names are in `port/symbols_reviewed.txt` |
| `port/overrides.txt` | addresses of game functions the port replaces |
| `port/vu1_programs.txt` | where NGL's VU1 microcode is in the executable (offset, size, checksum): no code, only places; pieces not listed are interpreted |
| `Setup.cmd` | the double-click setup (`scripts/setup-windows.ps1`): tools, disc image, FFmpeg, build, shortcuts |
| `scripts/setup.sh` | the one-command build; `disc.py` prepares the disc, `toolchain.sh` finds the compiler, `vu1gen.py` translates the VU1 microcode, `buildid.py` makes the version Netplay compares |
| `recomplauncher.json`, `ShrekSuperSlam.cmd` | RecompLauncher support: the manifest and the start program (`--prepare` runs `scripts/recomplauncher-prepare.sh`) |
| `VERSION`, `packaging/kit/`, `scripts/package_kit.py`, `.github/workflows/release.yml` | releases: the version, the kit's player files and notes, the kit's packer, and the workflow that publishes a tagged release |
| `scripts/hooks/` | the pre-commit hook that refuses game data (installed by `setup.sh`) |
| `AGENTS.md` | how to work on this repository (for people and AI coding agents): the rules, the build, where things are |

## Contributing

- Never commit game data or generated code: `disc/`, `build*/`, `generated/` and `work/` are ignored, and the
  pre-commit hook (`git config core.hooksPath scripts/hooks`; `setup.sh` does it) refuses disc images, PS2 executables
  and modules, images, saves and captures.
- Never hand-edit generated code. Fix the symbol map, the port (`src/`, `port/`), or BozoEngine (on its branch, then
  update the submodule pointer here), so the fix is general.

## Legal

This project is not affiliated with, endorsed or sponsored by DreamWorks, Activision or Shaba Games, or by Sony
Interactive Entertainment. Shrek SuperSlam is their property; "PlayStation" is a trademark of Sony Interactive
Entertainment. No copyrighted game content is distributed here: you must own the game and use your own legally obtained
disc image. `src/vu1.cpp` is adapted from [Shinobido_WOTN_Recomp](https://github.com/TheBozos/Shinobido_WOTN_Recomp),
MIT licence, copyright (c) 2026 The Bozos (boubou666, Arzaroth) and Shinobido_WOTN_Recomp contributors; its notice is
in `THIRD_PARTY.md`.
