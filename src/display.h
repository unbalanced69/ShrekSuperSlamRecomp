// What Shrek SuperSlam shows in a window (the real-time launcher), at each game frame's end.
#pragma once

#include <cstdint>

namespace shrek::display
{
    // Before the game runs, in a window: the renderer presents what the GS translator gives it.
    void start();
    // The game frame ends (NGL's flip, src/port.cpp), in real time only: the frame's drawing is published (src/gs.cpp)
    // and the frame held to the EE time the game spent in it (`gameCycles`: one field in the menus, two in the movies and
    // loads, as on the console), so the game and its sound keep real time. NVL's movies need nothing of their own: NVL
    // decodes each picture into a texture that NGL draws like any other.
    void frameEnd(uint64_t gameCycles);
}
