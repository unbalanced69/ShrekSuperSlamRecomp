**Windows 10/11 x64 build kit.** It contains no game code or data: it builds Shrek SuperSlam from your own disc image.

1. Download `ShrekSuperSlam-Recomp-v@VERSION@-Windows-x64.zip` and unzip it to a plain folder (for example `C:\Games\ShrekSuperSlam`).
2. Double-click **Setup.cmd** and choose your Shrek SuperSlam (USA, SLUS-21197) disc image (`.iso`, `.cue` + `.bin`, or `.chd`). Setup checks the tools it needs (Git, Python, Visual Studio's C++ Clang tools) and offers to install what is missing. The first build takes a while.
3. Start the game with the **Shrek SuperSlam** shortcut. Or add the game to [RecompLauncher](https://recomplauncher.com), which builds and starts it for you.

Saves and settings live in `%APPDATA%\ShrekSuperSlam_Recomp`, so updating is just a newer kit and Setup.cmd again.

**In @VERSION@**

- Playing with the keyboard or mouse while a gamepad is connected: a gamepad resting a little off the middle no longer takes that from a held key, so a held direction is always a full push.
- Online: everyone in a room needs this version.

**In 0.1.5**

- Setup and RecompLauncher take a `.chd` disc image too. It is unpacked into the game's folder (about 1.8 GB more).
- Another revision of the USA disc, built with `SHREK_SKIP_VERIFY=1`, no longer leaves the launcher at "Disc not ready" with PLAY disabled. Such a revision is untested, and online rooms need everyone on the same one.
- Setup no longer crashes on a disc path with letters outside the PC's language, and RecompLauncher shows the real reason when a disc is refused.
- Online: everyone in a room needs this version.

**In 0.1.4**

- Gamepad sticks: a small dead zone, so a worn stick's drift no longer moves the character, and a push counts as full a little before the stick's edge, which many modern sticks never quite reach.
- The launcher's menus have a larger dead zone: a drifting stick no longer scrolls the page.
- Two new sliders on the Controls page set them for each player: Stick dead zone and Full push at.
- Online: everyone in a room needs this version.

**In 0.1.3**

- A new Controls page, in the launcher and in the game's settings (F2): the keyboard and every connected gamepad listed with who plays on it, one device's buttons at a time on a redrawn controller, and Nintendo names for Switch controllers.
- The rumble test works in the launcher.
- The launcher's window stays until the game's is open, so the game has the keyboard straight away.

**In 0.1.2**

- Matches no longer drop frames for seconds at a time in some scenes at high resolutions (a picture there took 27 ms at 7680x2160 on an RTX 3070, now 11 ms).
- Less input lag: the game reads the buttons as late as it safely can. Menus gain the most.
- Less input lag online too (about 15 ms), and a PC that gets ahead of the others no longer waits on every frame for the rest of the match. Everyone in a room needs this version.
- Widescreen and ultrawide: the left and right arrows of the character select sit beside "Team" again.

**In 0.1.1**

- Started from RecompLauncher, the game now opens its own launcher first (in desktop and Big Picture modes), so Mods, Netplay and Memory cards can be reached from there too.
- Widescreen and ultrawide: the menu scroll no longer shows scrambled pieces for a few frames after backing out of the multiplayer character select.

**In 0.1.0**

- The first release: the whole game playable (Story with its cutscenes, Melee and the other modes), sound and movies, memory cards in both slots, four players, the PlayStation-style launcher with a Mods page (widescreen and ultrawide, texture packs, Unlock Everything) and Netplay (lobbies, rooms of up to four PCs, chat).
- Setup.cmd: one double-click from your disc image to the game.
