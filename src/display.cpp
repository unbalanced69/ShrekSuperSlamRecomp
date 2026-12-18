// The real-time launcher's picture (src/display.h). Taken from the Kung Fu Fighting port's display.cpp (same engine),
// without its movie backdrop: Shrek's movies reach the screen through the game's own drawing.
#include "display.h"
#include "gs.h"

#include "bozo/render/renderer.h"
#if SHREK_APP
#include "bozo/app/frame_pacer.h"
#include "bozo/app/precise_sleep.h"
#include "bozo/port.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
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
        bool onlineGame = false;
        std::atomic<double> speed{1.0};
    }
#endif

    double clockScale()
    {
#if SHREK_APP
        return speed.load(std::memory_order_relaxed);
#else
        return 1.0;
#endif
    }

    void start(bool online)
    {
        bozo::render::Renderer::instance().setEnabled(true);
#if SHREK_APP
        onlineGame = online;
        if (online)
            pacer().setPaced(false);
#else
        (void)online;
#endif
    }

    void frameEnd(uint64_t gameCycles)
    {
#if SHREK_APP
        // The host's time held to the game's EE time: a frame waits until the host has lived as long as the game spent
        // in it. NGL draws at 60 frames a second in the menus and 30 in the movies and loads (each frame waits for its
        // vblanks on the EE clock); held to 1/60 s a frame, the movies ran at double speed and the sound (made to the EE
        // clock, held to the host's time by the free host) lost half of theirs. The game's own cycles only: what the free
        // host charges the EE clock when it falls behind the host (FreeOptions::hostTimeClock) is the host's time already
        // lived, and waiting for it again slowed the game frame after frame (5 fields a frame).
        //
        // One schedule, never restarted by a late wake-up (restarted from each, the game ran at 58.9 frames a second, its
        // sound 2 % short and the queue dry). On a monitor whose refreshes fit the field within 1 % (60, 59.94, 119, 120,
        // 240 Hz), a field is that many refreshes exactly and frames go out at one point of the refresh, so every picture
        // stays up equally long.
        using Clock = std::chrono::steady_clock;
        using Seconds = std::chrono::duration<double>;
        constexpr double kField = 1.0 / 60.0;
        static Clock::time_point due{};
        // SHREK_SLOW_LOG=ms: each frame whose host work (from the last frame's end to this one) took longer, with the
        // game's EE time in it (finding stutters).
        static const double slowLog = [] { const char *e = std::getenv("SHREK_SLOW_LOG"); return e ? std::atof(e) : 0.0; }();
        static Clock::time_point lastEnd{};
        static uint64_t frameNo = 0;
        ++frameNo;
        if (slowLog > 0.0 && lastEnd != Clock::time_point{})
        {
            const double work = Seconds(Clock::now() - lastEnd).count() * 1000.0;
            if (work > slowLog)
                std::fprintf(stderr, "[shrek:slow] frame %llu: %.1f ms of work, %.1f fields of game time\n",
                             (unsigned long long)frameNo, work, double(gameCycles) / double(bozo::port::kEeClockHz) * 60.0);
        }
        pacer().setCap(0); // the pacer keeps its holds (background, pause) and stats; the schedule is the EE clock's
        pacer().frameEnd();
        const Clock::time_point now = Clock::now();
        const double game = double(gameCycles) / double(bozo::port::kEeClockHz);
        double scale = 1.0, nudge = 0.0;
        const double refresh = double(bozo::app::FramePacer::refreshPeriodNs().load(std::memory_order_relaxed)) * 1e-9;
        if (refresh > 0.0 && !onlineGame)
        {
            const double fieldRefreshes = std::round(kField / refresh);
            const double fit = fieldRefreshes * refresh / kField;
            if (fieldRefreshes >= 1.0 && std::fabs(fit - 1.0) < 0.01)
            {
                scale = 1.0 / fit;
                const Clock::time_point at{std::chrono::nanoseconds(bozo::app::FramePacer::refreshAtNs().load(std::memory_order_relaxed))};
                if (std::chrono::duration<double>(now - at).count() < 0.25)
                {
                    // Towards just before one: the window is then done drawing in the middle of the next, far from
                    // both its ends (5 to 7 ms at 7680x2160 on an RTX 3070). A tenth of the distance a frame.
                    const double phase = Seconds(due - at).count() + game / scale - refresh * 0.85;
                    nudge = -0.1 * (phase - refresh * std::round(phase / refresh));
                }
            }
        }
        speed.store(scale, std::memory_order_relaxed);
        due += std::chrono::duration_cast<Clock::duration>(Seconds(game / scale + nudge));
        // Behind by up to two fields stays owed (a heavy frame, then light ones catch up); more is a load or a slow
        // stretch, not made up. Ahead by more than a quarter second is a pause or a leap: not waited.
        const double ahead = Seconds(due - now).count();
        if (ahead < -2.0 * kField)
            due = now;
        else if (ahead > 0.25)
            due = now + std::chrono::milliseconds(250);
        // At 30 pictures a second (movies) one now and then is a field late and the next a field early (the game filling
        // its sound stream, every 2.6 s): once that has come up, the pictures go out a field behind the schedule, and
        // the next late one is in time.
        static std::array<double, 8> fields{}; // the last frames', this one not among them
        static size_t at = 0;
        static Clock::time_point shown{};
        double sum = 0.0;
        for (const double f : fields)
            sum += f;
        Clock::time_point out = due;
        if (sum > 15.9 && sum < 17.1 && game < 3.1 * kField)
        {
            const Clock::time_point even = shown + std::chrono::duration_cast<Clock::duration>(Seconds(2.0 * kField / scale));
            if (even > due && Seconds(even - due).count() < 1.2 * kField)
                out = even;
        }
        fields[at++ % fields.size()] = game / kField;
        shown = out;
        // Asleep for most of it, awake for the end: a sleep wakes up to a millisecond late.
        if (out - now > std::chrono::milliseconds(2))
            bozo::app::sleepUntil(out - std::chrono::milliseconds(1));
        while (Clock::now() < out)
            std::this_thread::yield();
        // The picture goes out on the schedule too: given out as its frame's work ended, earlier or later by that work,
        // some stayed up a refresh longer than others.
        shrek::gs::frameEnd(true);
        lastEnd = Clock::now();
#else
        (void)gameCycles;
        shrek::gs::frameEnd(true);
#endif
    }
}
