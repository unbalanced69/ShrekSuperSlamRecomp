// What Shrek SuperSlam shows in a window (the real-time launcher), at each game frame's end.
#pragma once

#include <cstdint>
#include <functional>

namespace shrek::display
{
    // Before the game runs, in a window: the renderer presents what the GS translator gives it.
    // `online`: a match with another PC: the window's pause and its hold in the background do not stop the game.
    void start(bool online = false);
    // The game frame ends (NGL's flip, src/port.cpp), in real time only: the frame's drawing is published (src/gs.cpp)
    // and the frame held to the EE time the game spent in it (`gameCycles`: one field in the menus, two in the movies and
    // loads, as on the console), so the game and its sound keep real time. NVL's movies need nothing of their own: NVL
    // decodes each picture into a texture that NGL draws like any other.
    void frameEnd(uint64_t gameCycles);
    // Called at the end of each frameEnd, its wait over and before the next frame begins (set before the game runs).
    // Returns the seconds the schedule is to be put back (online: this PC runs ahead of the others).
    void onWaited(std::function<double()> waited);

    // The game's speed on the host's clock: 1, or a hair under or over while its frames are lined up with the monitor's
    // refreshes (FreeHost::setHostTimeScale).
    double clockScale();
}
