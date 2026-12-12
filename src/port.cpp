// Shrek SuperSlam's port registration: its overrides of the game's own functions (port/overrides.txt lists their
// addresses for bozo-externals, so the generated code calls them). None yet: the first boots find what is needed.
#include "bozo/port.h"

#include <cstdint>

namespace
{
    // VU0's micro memory: NGL uploads its VU0 microcode with EE stores to 0x11000000 at start-up (0x332748).
    alignas(16) uint8_t g_vu0Code[4096];

    void install(bozo::port::Registry &r)
    {
        // The game's DMA waits (bc0f loops): BozoEngine consumes every transfer as it starts, so they read "done".
        r.transfersAlwaysDone();
        // main() (0x2081e0) installs a sync-V callback (0x208168) that counts vblanks, and waits for 128 of them before
        // any frame exists: the callback runs at each vblank's start, as on the console, not at frame ends.
        r.syncVCallbackAtVblank();
        r.vu0CodeMemory(g_vu0Code);
    }
}

BOZO_PORT("DreamWorks Shrek SuperSlam (USA)", "SLUS_211.97", 0x28f1b8u, &install)
