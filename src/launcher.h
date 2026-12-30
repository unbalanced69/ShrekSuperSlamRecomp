// Shrek SuperSlam's launcher: the screen before the game (in the style of psxrecomp's), in its own window. Home (the
// disc's state and PLAY), Controls and Display (the settings window's tabs: input.ini, video.ini), Disc check (the
// extracted files against the known release), Netplay (lobbies on the network, a room of up to four PCs: src/netplay.h), Memory cards (the card in each of the two slots) and Debug options (both
// kept in launcher.ini in the user folder). Mods (the button at the top right): the port's optional features, each on or off
// with its options (video.ini and launcher.ini), and the texture packs installed in the user folder's mods/.
#pragma once

#include <array>
#include <string>

struct SDL_Window;

namespace shrek::net
{
    class Session;
}

namespace shrek::launcher
{
    struct Choices
    {
        // The card in each memory card slot: a folder under the user folder ("mc0", "mc1", "cards/<name>"), or "none" (the
        // slot is empty).
        std::array<std::string, 2> cards{"mc0", "mc1"};
        // Netplay (launcher.ini): the address last joined directly, this player's name in rooms ("": the PC's user name), the
        // lobby last hosted (its name, its seats, the address shown to friends), the port lobbies are hosted on, and the
        // input delay in frames (0: from the pings).
        std::string onlineAddress;
        std::string playerName, lobbyName, lobbyAddress;
        int lobbyPlayers = 4;
        int netPort = 21197;
        int netDelay = 0;
        // Debug options (launcher.ini).
        bool gameOutput = false;  // the game's printf (--printf)
        bool statsReport = false; // the end-of-run report (SHREK_STATS=1)
        bool windowStats = false; // the window's frame timing every 2 s (SHREK_WINDOW_STATS=1)
        std::string captures;     // frames whose picture is saved (SHREK_CAPTURE)
        std::string captureDir;   // where (SHREK_CAPTURE_DIR; empty: the current folder)
        // Mods (launcher.ini): the game's own developer switch that unlocks every arena and character (as SHREK_UNLOCK_ALL=1;
        // nothing about it is written to the memory card).
        bool unlockAll = false;
        // Widescreen: the picture's shape while the game draws 3D ("4:3", the game's own, "16:9", "16:10", "21:9" or
        // "32:9"); aspectValue gives it as width over height.
        std::string aspect = "4:3";
    };

    // A Choices::aspect as width over height (4:3 and anything unknown: 0, the game's own).
    float aspectValue(const std::string &aspect);

    // Shows the launcher until PLAY (true) or the window is closed (false). bozo::app::setIdentity and
    // video::loadAtStartup first. `discDir` and `iso` are the files the game will run from. A match met on the Online
    // page counts as PLAY: `session` is then Ready.
    bool run(const std::string &discDir, const std::string &iso, Choices &choices, net::Session &session);

    // The game's window is open: the launcher's, kept since PLAY so the keyboard stays with this program, hands it the
    // focus and closes. Nothing to do when the launcher did not run.
    void handOver(SDL_Window *game);

    // The choices' cards as folders ("none": an empty slot).
    std::array<std::string, 2> cardFolders(const Choices &choices);

    // launcher.ini's debug options, without showing the launcher (a run that skips it).
    Choices saved();
}
