**Windows 10/11 x64 build kit.** It contains no game code or data: it builds Shrek SuperSlam from your own disc image.

1. Download `ShrekSuperSlam-Recomp-v@VERSION@-Windows-x64.zip` and unzip it to a plain folder (for example `C:\Games\ShrekSuperSlam`).
2. Double-click **Setup.cmd** and choose your Shrek SuperSlam (USA, SLUS-21197) disc image (`.iso`, or `.cue` + `.bin`). Setup checks the tools it needs (Git, Python, Visual Studio's C++ Clang tools) and offers to install what is missing. The first build takes a while.
3. Start the game with the **Shrek SuperSlam** shortcut. Or add the game to [RecompLauncher](https://recomplauncher.com), which builds and starts it for you.

Saves and settings live in `%APPDATA%\ShrekSuperSlam_Recomp`, so updating is just a newer kit and Setup.cmd again.

**In @VERSION@**

- Started from RecompLauncher, the game now opens its own launcher first (in desktop and Big Picture modes), so Mods, Netplay and Memory cards can be reached from there too.
- Widescreen and ultrawide: the menu scroll no longer shows scrambled pieces for a few frames after backing out of the multiplayer character select.

**In 0.1.0**

- The first release: the whole game playable (Story with its cutscenes, Melee and the other modes), sound and movies, memory cards in both slots, four players, the PlayStation-style launcher with a Mods page (widescreen and ultrawide, texture packs, Unlock Everything) and Netplay (lobbies, rooms of up to four PCs, chat).
- Setup.cmd: one double-click from your disc image to the game.
