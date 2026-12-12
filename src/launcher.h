// Shrek SuperSlam's launcher: the screen before the game (in the style of psxrecomp's), in its own window. Home (the
// disc's state and PLAY), Controls and Display (the settings window's tabs: input.ini, video.ini), Disc check (the
// extracted files against the known release) and Debug options (kept in launcher.ini in the user folder).
#pragma once

#include <string>

namespace shrek::launcher
{
    struct Choices
    {
        // Debug options (launcher.ini).
        bool gameOutput = false;  // the game's printf (--printf)
        bool statsReport = false; // the end-of-run report (SHREK_STATS=1)
        bool windowStats = false; // the window's frame timing every 2 s (SHREK_WINDOW_STATS=1)
        std::string captures;     // frames whose picture is saved (SHREK_CAPTURE)
        std::string captureDir;   // where (SHREK_CAPTURE_DIR; empty: the current folder)
    };

    // Shows the launcher until PLAY (true) or the window is closed (false). bozo::app::setIdentity and
    // video::loadAtStartup first. `discDir` and `iso` are the files the game will run from.
    bool run(const std::string &discDir, const std::string &iso, Choices &choices);

    // launcher.ini's debug options, without showing the launcher (a run that skips it).
    Choices saved();
}
