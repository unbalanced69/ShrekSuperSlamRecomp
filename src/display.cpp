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

    static std::function<double()> afterWait;
    void onWaited(std::function<double()> waited) { afterWait = std::move(waited); }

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
        const auto waitUntil = [](Clock::time_point when)
        {
            if (when - Clock::now() > std::chrono::milliseconds(2))
                bozo::app::sleepUntil(when - std::chrono::milliseconds(1));
            while (Clock::now() < when)
                std::this_thread::yield();
        };
        shrek::gs::flush();
        waitUntil(out);
        // The picture goes out on the schedule too: given out as its frame's work ended, earlier or later by that work,
        // some stayed up a refresh longer than others.
        shrek::gs::frameEnd(true);

        // The next frame begun late: the game reads the pad as a frame begins, so the time a light frame leaves is waited
        // before it, not after its work (the buttons aged by that wait before their picture went out). It begins early
        // enough for the longest of the last two seconds' frames and 3 ms more. A frame's length is to the end of its
        // work, or to its picture's going out when the translation's thread was still at it past its time. Not for a
        // second after a frame that was late, nor while the frames are not a field each (movies, loads), nor online
        // (the players' inputs are exchanged ahead). SHREK_LATE_START=0: never.
        static const bool lateStart = [] { const char *e = std::getenv("SHREK_LATE_START"); return !(e && *e == '0'); }();
        struct Begun
        {
            Clock::time_point start, out;
        };
        static std::array<Begun, 8> begun{}; // the last frames, by their number
        static std::array<double, 120> works{};
        static size_t workAt = 0;
        static uint64_t seenOut = 0;
        static int hold = 60; // frames until the next may begin late
        begun[frameNo % begun.size()] = {lastEnd, out};
        works[workAt++ % works.size()] = lastEnd == Clock::time_point{} ? 0.0 : Seconds(now - lastEnd).count();
        const bool steady = std::fabs(sum - 8.0) < 0.2 && std::fabs(game / kField - 1.0) < 0.1;
        bool wasLate = !steady || Seconds(now - out).count() > 0.0005;
        if (const shrek::gs::Published p = shrek::gs::published(); p.count > seenOut && p.count + begun.size() > frameNo)
        {
            seenOut = p.count;
            const Begun &b = begun[p.count % begun.size()];
            const Clock::time_point at{std::chrono::nanoseconds(p.at)};
            if (Seconds(at - b.out).count() > 0.001)
            {
                works[workAt++ % works.size()] = Seconds(at - b.start).count();
                wasLate = wasLate || Seconds(at - b.out).count() > 0.004;
            }
        }
        hold = wasLate ? 60 : std::max(0, hold - 1);
        if (lateStart && !onlineGame && hold == 0)
        {
            const double spare = kField / scale - *std::max_element(works.begin(), works.end()) - 0.003;
            if (spare > 0.001)
                waitUntil(out + std::chrono::duration_cast<Clock::duration>(Seconds(std::min(spare, 0.012))));
        }
        if (afterWait)
            due += std::chrono::duration_cast<Clock::duration>(Seconds(afterWait()));
        lastEnd = Clock::now();
#else
        (void)gameCycles;
        shrek::gs::frameEnd(true);
#endif
    }
}
