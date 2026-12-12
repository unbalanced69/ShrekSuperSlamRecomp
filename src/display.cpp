// The real-time launcher's picture (src/display.h). Taken from the Kung Fu Fighting port's display.cpp (same engine),
// without its movie backdrop: Shrek's movies reach the screen through the game's own drawing.
#include "display.h"
#include "gs.h"

#include "bozo/render/renderer.h"
#if SHREK_APP
#include "bozo/app/frame_pacer.h"
#include "bozo/app/precise_sleep.h"
#include "bozo/port.h"

#include <algorithm>
#include <chrono>
#endif

namespace shrek::display
{
#if SHREK_APP
    namespace
    {
        bozo::app::FramePacer &pacer()
        {
            static bozo::app::FramePacer p;
            static const bool paced = (p.setPaced(true), true);
            (void)paced;
            return p;
        }
    }
#endif

    void start() { bozo::render::Renderer::instance().setEnabled(true); }

    void frameEnd(uint64_t gameCycles)
    {
        shrek::gs::frameEnd(true);
#if SHREK_APP
        // The host's time held to the game's EE time: a frame waits until the host has lived as long as the game spent
        // in it. NGL draws at 60 frames a second in the menus and 30 in the movies and loads (each frame waits for its
        // vblanks on the EE clock); held to 1/60 s a frame, the movies ran at double speed and the sound (made to the EE
        // clock, held to the host's time by the free host) lost half of theirs. The game's own cycles only: what the free
        // host charges the EE clock when it falls behind the host (FreeOptions::hostTimeClock) is the host's time already
        // lived, and waiting for it again slowed the game frame after frame (5 fields a frame).
        using Clock = std::chrono::steady_clock;
        static Clock::time_point last{};
        static double ahead = 0.0; // seconds the game's time is ahead of the host's
        pacer().setCap(0); // the pacer keeps its holds (background, pause) and stats; the schedule is the EE clock's
        pacer().frameEnd();
        const Clock::time_point now = Clock::now();
        if (last != Clock::time_point{})
        {
            ahead += double(gameCycles) / double(bozo::port::kEeClockHz) - std::chrono::duration<double>(now - last).count();
            // Behind by up to two fields stays owed (a heavy frame, then light ones catch up); more is a load or a
            // slow stretch, not made up. Ahead by more than a quarter second is a pause or a leap: not waited.
            ahead = std::clamp(ahead, -2.0 / 60.0, 0.25);
            if (ahead > 0.0)
                bozo::app::sleepUntil(now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(ahead)));
        }
        last = Clock::now();
        ahead = std::min(ahead, 0.0); // waited off (from here, the next frame's time counts)
#else
        (void)gameCycles;
#endif
    }
}
