// Shrek SuperSlam's port registration: its overrides of the game's own functions (port/overrides.txt lists their
// addresses for bozo-externals, so the generated code calls them).
//
// The game's frame boundary: NGL's flip (0x320e98), which nglListSend (0x330518) calls once a frame after sending the
// frame's display lists. It waits for the flip it queued last frame (a flag at 0x4bbf18 the VBlank handler 0x326810
// clears as it shows the frame), then queues this frame's. The override runs it and ends the game's frame there.
#include "bozo/port.h"
#include "gs.h"
#include "shrek_functions.h"

#include <cstdint>

namespace
{
    constexpr uint32_t kNglFlip = 0x320e98u;

    // VU0's micro memory: NGL uploads its VU0 microcode with EE stores to 0x11000000 at start-up (0x332748).
    alignas(16) uint8_t g_vu0Code[4096];

    void nglFlip(uint8_t *rdram, R5900Context *ctx, Runtime *rt)
    {
        const uint32_t ra = ctx->r[31].uw[0];
        func_0x320e98(rdram, ctx, rt);
        bozo::port::frameEnd(rt, ctx);
        shrek::gs::frameEnd(false);
        ctx->pc = ra;
    }

    void install(bozo::port::Registry &r)
    {
        r.transfersAlwaysDone();
        // main() (0x2081e0) installs a sync-V callback (0x208168) that counts vblanks, and waits for 128 of them before
        // it goes on: the callback has to run at each vblank, not at frame ends.
        r.syncVCallbackAtVblank();
        r.vu0CodeMemory(g_vu0Code);
        r.registerFunction(kNglFlip, &nglFlip);
    }
}

BOZO_PORT("DreamWorks Shrek SuperSlam (USA)", "SLUS_211.97", 0x28f1b8u, &install)
