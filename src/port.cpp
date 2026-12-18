// Shrek SuperSlam's port registration: its overrides of the game's own functions (port/overrides.txt lists their
// addresses for bozo-externals, so the generated code calls them).
//
// The game's frame boundary: NGL's flip (0x320e98), which nglListSend (0x330518) calls once a frame after sending the
// frame's display lists. It waits for the flip it queued last frame (a flag at 0x4bbf18 the VBlank handler 0x326810
// clears as it shows the frame), then queues this frame's. The override runs it and ends the game's frame there.
#include "bozo/port.h"
#include "bozo/runtime_api.h"
#include "display.h"
#include "port.h"
#include "gs.h"
#include "vu1.h"
#include "shrek_functions.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

extern std::atomic<uint64_t> shrekAudioFrames;

namespace
{
    constexpr uint32_t kNglFlip = 0x320e98u;

    // The VU0 microprograms of NGL (called with VCALLMS from its scene code, 0x33a97c) and Havok (0x3f7760 on):
    // run by the VU interpreter (src/vu1.cpp). The engine calls the port's program by its entry without the address, so
    // the VCALLMS / VCALLMSR at pc says which.
    void vu0Call(uint8_t *rdram, R5900Context *ctx, Runtime *rt)
    {
        uint32_t word = 0;
        std::memcpy(&word, rdram + (ctx->pc & 0x01FFFFFCu), 4);
        uint32_t address;
        if ((word & 0xFE00003Fu) == 0x4A000038u) // VCALLMS imm15
            address = ((word >> 6) & 0x7FFFu) * 8u;
        else if ((word & 0xFE00003Fu) == 0x4A000039u) // VCALLMSR: CMSAR0
            address = ctx->vu0_cmsar0 * 8u;
        else
            throw std::runtime_error("VU0 microprogram called from a pc that holds no VCALLMS");
        shrek::vu1::runVu0(ctx, bozo_vu0_memory(rt), shrek::vu1::vu0Code(), address);
    }

    bool &unlockEverything()
    {
        static bool on = [] { const char *e = std::getenv("SHREK_UNLOCK_ALL"); return e && *e == '1'; }();
        return on;
    }

    // Widescreen (shrek::port::setAspect).
    std::atomic<float> g_aspect{0.0f};

    // NGL's camera aspect ratio (width over height) setter, 0x338868: f12 stored at 0x49c of its state (in the
    // scratchpad) and the projection rebuilt (0x3335b8). 0x332a60 calls it with 4/3 as each frame's scene starts.
    // Widescreen gives it the wider shape instead (PCSX2's widescreen patch for this disc changes the same float).
    constexpr uint32_t kNglSetAspect = 0x338868u;
    constexpr float kFourThree = 4.0f / 3.0f;

    void nglSetAspect(uint8_t *rdram, R5900Context *ctx, Runtime *rt)
    {
        const float aspect = g_aspect.load(std::memory_order_relaxed);
        float asked = 0.0f;
        std::memcpy(&asked, &ctx->fu[12], 4);
        if (aspect > kFourThree + 0.01f && std::fabs(asked - kFourThree) < 0.001f)
            std::memcpy(&ctx->fu[12], &aspect, 4);
        func_0x338868(rdram, ctx, rt);
    }

    void nglFlip(uint8_t *rdram, R5900Context *ctx, Runtime *rt)
    {
        const uint32_t ra = ctx->r[31].uw[0];
        func_0x320e98(rdram, ctx, rt);
        // SHREK_UNLOCK_ALL=1 (checks of every arena and character): the game's own developer switch, [Game]
        // UnlockEverything in its options table (0x4e2450: bool, "Game", "UnlockEverything", 0x4b754c), which the
        // retail disc has no options file to set. Set every frame; nothing is written to the memory card for it.
        if (unlockEverything())
        {
            const uint32_t on = 1;
            std::memcpy(rdram + 0x4b754cu, &on, 4);
        }
        // SHREK_FRAME_CLOCK=1: every 60 frames, the EE time and vblanks they took (pacing checks).
        static const bool clockLog = [] { const char *e = std::getenv("SHREK_FRAME_CLOCK"); return e && *e == '1'; }();
        if (clockLog)
        {
            static uint64_t frames = 0, lastNow = 0, lastVblanks = 0, lastAudio = 0;
            if (++frames % 60 == 0)
            {
                const uint64_t now = bozo::port::now(rt), vb = bozo::port::vblankCount(rt);
                const uint64_t audio = shrekAudioFrames.load();
                std::fprintf(stderr, "[shrek:clock] frame %llu: 60 frames took %.2f fields of EE time, %llu vblanks, %.2f fields of sound\n",
                             (unsigned long long)frames, double(now - lastNow) / (294912000.0 / 60.0), (unsigned long long)(vb - lastVblanks),
                             double(audio - lastAudio) / 800.0);
                lastAudio = audio;
                lastNow = now;
                lastVblanks = vb;
            }
        }
        // The game's own EE time this frame: from the last frame end (after the host's charge for lag) to this one (before).
        static uint64_t lastAfter = 0;
        const uint64_t before = bozo::port::now(rt);
        const uint64_t gameCycles = lastAfter != 0 && before > lastAfter ? before - lastAfter : 0;
        bozo::port::frameEnd(rt, ctx);
        lastAfter = bozo::port::now(rt);
        if (bozo::port::realTime(rt))
            shrek::display::frameEnd(gameCycles);
        else
            shrek::gs::frameEnd(false);
        ctx->pc = ra;
    }

    void install(bozo::port::Registry &r)
    {
        r.transfersAlwaysDone();
        // main() (0x2081e0) installs a sync-V callback (0x208168) that counts vblanks, and waits for 128 of them before
        // it goes on: the callback has to run at each vblank, not at frame ends.
        r.syncVCallbackAtVblank();
        r.vu0CodeMemory(shrek::vu1::vu0Code());
        for (uint32_t entry = 0; entry < 4096; entry += 8)
            r.vu0Program(entry, &vu0Call);
        r.registerFunction(kNglFlip, &nglFlip);
        r.registerFunction(kNglSetAspect, &nglSetAspect);
    }
}

void shrek::port::unlockAll(bool on) { unlockEverything() = on; }
void shrek::port::setAspect(float aspect)
{
    g_aspect.store(aspect, std::memory_order_relaxed);
    shrek::gs::setAspect(aspect); // the 2D kept in shape, the pictures' shapes
}
void shrek::port::onShowAspect(void (*showAspect)(float)) { shrek::gs::onShowAspect(showAspect); }

BOZO_PORT("DreamWorks Shrek SuperSlam (USA)", "SLUS_211.97", 0x28f1b8u, &install)
