// shrek-recomp: Shrek SuperSlam on BozoEngine's free host. Built with SHREK_APP it opens a window (the game's drawing
// rendered, the PC's keyboard and gamepads as the controller, the sound played); without it, or with --headless, it
// runs as fast as it can with no window, no sound output and no input but a pad script, and reports how far it got.
//
//   shrek-recomp [--disc-dir DIR] [--iso FILE] [--frames N] [--pad-script FILE] [--card-dir DIR] [--printf] [--quiet]
//                [--headless] [--fullscreen] [--no-launcher]
//
// In a window the launcher comes first (src/launcher.cpp: controls, display, disc check, debug options, PLAY), unless
// --no-launcher, SHREK_NO_LAUNCHER=1, a pad script or SHREK_HIDDEN=1 (checks). A start from RecompLauncher opens it too:
// its Mods, Netplay and Memory cards pages are reached nowhere else (the maintainer's choice, over RecompLauncher's
// advice to skip a port's own launcher).
//
// Defaults come from the environment, then from the build: SHREK_DISC_DIR (the folder scripts/disc.py wrote:
// SLUS_211.97, disc.txt), SHREK_ISO (else disc.txt's iso= line), SHREK_FRAMES, SHREK_PAD_SCRIPT, SHREK_CARD_DIR,
// SHREK_PRINTF=1 (the game's printf), SHREK_STATS=1 (a call/io/thread report at the end). See README.
#include "bozo/ee/dispatcher.h"
#include "bozo/host/free_host.h"
#include "bozo/port.h"

#include "display.h"
#include "port.h"
#include "gs.h"
#include "sound.h"
#include "shrek_functions.h"

#if SHREK_APP
#include "launcher.h"
#include "netplay.h"

#include "bozo/app/app.h"
#include "bozo/app/recomp_launcher.h"
#include "bozo/app/audio_device.h"
#include "bozo/app/device_pad.h"
#include "bozo/app/video_settings.h"
#include "bozo/app/window.h"
#endif

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
    std::string env(const char *name, const std::string &fallback = {})
    {
        const char *v = std::getenv(name);
        return v && *v ? std::string(v) : fallback;
    }

    // The disc image disc.py recorded (its iso= line): a 2048-byte image is read where the player keeps it.
    std::string recordedIso(const std::filesystem::path &dir)
    {
        std::ifstream in(dir / "disc.txt");
        for (std::string line; std::getline(in, line);)
            if (line.rfind("iso=", 0) == 0)
            {
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
                    line.pop_back();
                return line.substr(4);
            }
        return (dir / "game.iso").string();
    }

    int usage()
    {
        std::fprintf(stderr, "usage: shrek-recomp [--disc-dir DIR] [--iso FILE] [--frames N] [--pad-script FILE] "
                             "[--card-dir DIR] [--printf] [--quiet] [--headless] [--fullscreen] [--no-launcher]\n");
        return 2;
    }
}

// The sound frames given out so far (SHREK_FRAME_CLOCK's report, src/port.cpp).
std::atomic<uint64_t> shrekAudioFrames{0};

int main(int argc, char **argv)
{
    std::string discDir = env("SHREK_DISC_DIR", SHREK_DEFAULT_DISC_DIR);
    std::string iso = env("SHREK_ISO");
    bozo::host::FreeOptions opt;
    opt.frames = static_cast<uint32_t>(std::strtoul(env("SHREK_FRAMES", "0").c_str(), nullptr, 0));
    opt.padScript = env("SHREK_PAD_SCRIPT");
    opt.cardDir = env("SHREK_CARD_DIR");
    opt.printGameOutput = env("SHREK_PRINTF") == "1";
    bool headless = !SHREK_APP || env("SHREK_HEADLESS") == "1";
    bool fullscreen = false;
    bool noLauncher = env("SHREK_NO_LAUNCHER") == "1";
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto value = [&](std::string &out) {
            if (i + 1 >= argc)
                return false;
            out = argv[++i];
            return true;
        };
        std::string v;
        if (a == "--disc-dir" && value(v))
            discDir = v;
        else if (a == "--iso" && value(v))
            iso = v;
        else if (a == "--frames" && value(v))
            opt.frames = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 0));
        else if (a == "--pad-script" && value(v))
            opt.padScript = v;
        else if (a == "--card-dir" && value(v))
            opt.cardDir = v;
        else if (a == "--printf")
            opt.printGameOutput = true;
        else if (a == "--quiet")
            opt.quiet = true;
        else if (a == "--headless")
            headless = true;
        else if (a == "--fullscreen")
            fullscreen = true;
        else if (a == "--no-launcher")
            noLauncher = true;
        else
            return usage();
    }
    const std::filesystem::path dir(discDir);
    opt.elf = (dir / "SLUS_211.97").string();
    opt.iso = iso.empty() ? recordedIso(dir) : iso;
    opt.symbolMap = SHREK_SYMBOL_MAP;
    for (size_t i = 0; i < opt.playerScripts.size(); ++i) // players 2-4, for checks: SHREK_PAD2_SCRIPT...
        opt.playerScripts[i] = env(("SHREK_PAD" + std::to_string(i + 2) + "_SCRIPT").c_str());
    opt.advanceLibrariesWhileStalled = true;
    // In a window the game runs on the host's clock: its frames held to 60 a second (src/display.cpp), the EE clock
    // charged when it falls behind (so the sound keeps real time through a slow frame).
    opt.realTime = !headless;
    opt.hostTimeClock = !headless;
    opt.profileIo = env("SHREK_PROFILE_IO") == "1";
    // Debug options: the environment's, and in a window the launcher's (launcher.ini) on top.
    bool statsReport = env("SHREK_STATS") == "1";
    bool windowStats = env("SHREK_WINDOW_STATS") == "1";
    std::string captures = env("SHREK_CAPTURE"), captureDir = env("SHREK_CAPTURE_DIR");
    // SHREK_CARD1 / SHREK_CARD2: the folder of the card in that slot, or "none" (over the launcher's choice, and for
    // checks, which otherwise have two fresh cards in memory).
    std::array<std::string, 2> cards{env("SHREK_CARD1"), env("SHREK_CARD2")};
#if SHREK_APP
    // Online play: met in the launcher, or with SHREK_NET=host / SHREK_NET=join:ADDRESS (no launcher).
    shrek::net::Session session;
    bool online = false;
    const std::string netWish = env("SHREK_NET");
    bozo::app::Identity id;
    id.title = "Shrek SuperSlam";
    id.folder = "ShrekSuperSlam_Recomp"; // %APPDATA%\ShrekSuperSlam_Recomp: input.ini, video.ini, launcher.ini, mc0/mc1, logs
    id.bootElf = "SLUS_211.97";
    if (!headless)
    {
        bozo::app::setIdentity(id);
        bozo::app::startLogging();
        bozo::app::video::loadAtStartup(1280, 960);
        if (fullscreen)
            bozo::app::video::edited().mode = bozo::app::video::WindowMode::Fullscreen;
        shrek::launcher::Choices c;
        if (!netWish.empty() || noLauncher || !opt.padScript.empty() || env("SHREK_HIDDEN") == "1")
            c = shrek::launcher::saved();
        else if (!shrek::launcher::run(discDir, opt.iso, c, session))
            return 0; // the launcher closed without PLAY
        opt.printGameOutput = opt.printGameOutput || c.gameOutput;
        statsReport = statsReport || c.statsReport;
        windowStats = windowStats || c.windowStats;
        if (c.unlockAll)
            shrek::port::unlockAll(true); // the launcher's Mods page
        // Widescreen (the Mods page; SHREK_ASPECT=16:9|16:10|21:9|32:9 over it, checks): the window shows each picture
        // at the shape the port says (4:3 for the game's 2D-only pictures).
        shrek::port::setAspect(shrek::launcher::aspectValue(env("SHREK_ASPECT").empty() ? c.aspect : env("SHREK_ASPECT")));
        shrek::port::onShowAspect(&bozo::app::setPictureAspect);
        // The launcher's cards when playing (saves kept between runs); --card-dir and a pad script (a check) go without.
        if (const std::filesystem::path &user = bozo::app::userDirectory(); opt.cardDir.empty() && opt.padScript.empty() && !user.empty())
            for (size_t p = 0; p < cards.size(); ++p)
                if (cards[p].empty())
                    cards[p] = shrek::launcher::cardFolders(c)[p];
        if (!netWish.empty())
        {
            // SHREK_NET_NAME: the name shown in the room; SHREK_NET_PASSWORD; SHREK_NET_PLAYERS: the host starts the match
            // once that many are in its room (2-4, default 2; 9: never, for checks of a room).
            shrek::net::Setup setup;
            setup.name = env("SHREK_NET_NAME", netWish == "host" ? "Host" : "Guest");
            setup.cards = {cards[0].empty() ? "none" : cards[0], cards[1].empty() ? "none" : cards[1]};
            setup.folder = (bozo::app::userDirectory() / "online").string();
            setup.unlockAll = env("SHREK_UNLOCK_ALL") == "1" || c.unlockAll;
            setup.delay = static_cast<uint32_t>(std::strtoul(env("SHREK_NET_DELAY", "0").c_str(), nullptr, 0));
            const int wanted = std::atoi(env("SHREK_NET_PLAYERS", "2").c_str());
            const int players = wanted > shrek::net::kSeats ? 99 : std::clamp(wanted, 2, shrek::net::kSeats);
            if (netWish.rfind("join:", 0) == 0)
                session.join(netWish.substr(5), env("SHREK_NET_PASSWORD"), setup);
            else
            {
                shrek::net::LobbySetup lobby;
                lobby.players = shrek::net::kSeats;
                lobby.name = env("SHREK_NET_LOBBY");
                lobby.password = env("SHREK_NET_PASSWORD");
                session.host(setup, lobby);
            }
            // SHREK_NET_SAY: a line said in the room's chat once there; SHREK_NET_MOVE=from:to (seats 1-4): the host moves a
            // player before starting (checks of the room).
            std::string say = env("SHREK_NET_SAY");
            int moveFrom = 0, moveTo = 0;
            std::sscanf(env("SHREK_NET_MOVE").c_str(), "%d:%d", &moveFrom, &moveTo);
            for (bool started = false;
                 session.phase() == shrek::net::Phase::Working || session.phase() == shrek::net::Phase::InRoom;)
            {
                if (!say.empty() && session.phase() == shrek::net::Phase::InRoom && session.room().mySeat >= 0)
                    session.chat(say), say.clear();
                std::string why;
                const shrek::net::Room room = session.room();
                if (!started && room.seated() >= players && moveFrom > 0 && moveTo > 0 && moveFrom <= shrek::net::kSeats &&
                    moveTo <= shrek::net::kSeats)
                {
                    if (room.seats[moveTo - 1].state == shrek::net::Seat::State::Open)
                    {
                        session.move(moveFrom - 1, moveTo - 1);
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        continue;
                    }
                    moveFrom = moveTo = 0; // moved
                }
                if (!started && room.seated() >= players && session.canStart(why))
                    session.start(), started = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (session.phase() != shrek::net::Phase::Ready)
                return 1;
        }
        online = session.phase() == shrek::net::Phase::Ready;
        if (online)
        {
            opt.lockstep = true;
            opt.cardDir.clear();
            cards = {session.card(0), session.card(1)};
            shrek::port::unlockAll(session.unlockAll());
            // The camera's shape moves its framing (it zooms to keep the fighters in view), so the game would play
            // differently on two PCs with different shapes: online matches are 4:3.
            shrek::port::setAspect(0.0f);
        }
        if (captures.empty())
            captures = c.captures;
        if (captureDir.empty())
            captureDir = c.captureDir;
    }
#endif
    for (const std::string &f : {opt.elf, opt.iso})
        if (!std::filesystem::exists(f))
        {
            std::fprintf(stderr, "shrek-recomp: %s is missing: run scripts/setup.sh with your own disc image\n", f.c_str());
            return 1;
        }

    bozo::host::FreeHost host(opt);
    bozo::ee::Dispatcher d(host);
    d.setFunctions(shrek_function_table, shrek_function_count, shrek_resume_table, shrek_resume_count);
    bozo::port::Registry registry;
    if (const bozo::port::Port *p = bozo::port::port(); p && p->install)
        p->install(registry);
    const auto missing = bozo::port::undeclared(registry, shrek_external_table, shrek_external_count);
    for (uint32_t a : missing)
        std::fprintf(stderr, "shrek-recomp: override 0x%x is not an external of the generated code (port/overrides.txt)\n", a);
    if (!missing.empty())
        return 1;
    std::string error;
    if (!host.setUp(d, shrek_external_table, shrek_external_count, &registry, error))
    {
        std::fprintf(stderr, "shrek-recomp: %s\n", error.c_str());
        return 1;
    }
    // NVL (the movie player) feeds the IPU itself, 256 KB of an .M2V file a channel 4 transfer from its Nodata callback,
    // paces itself and reads libmpeg's SDK results: the native decoder takes the IPU's input (libraries.md section 9).
    host.libraries().mpegOptions.ipuInput = true;
    // Disc reads take the PC's time, not a PS2 drive's: charged to the thread that asks, NVL's 256 KB reads stopped every
    // movie for three fields twice a second (the picture held, the sound dry), and loads froze it for longer.
    host.libraries().cd.driveTime = false;
    host.libraries().mpegOptions.referenceLayout = false;
    host.libraries().mpegOptions.paced = false;
    host.libraries().mpegOptions.sdkNodata = true;
    // The memory cards: each slot's own folder or none, else --card-dir's, else fresh cards in memory.
    for (size_t p = 0; p < cards.size(); ++p)
        if (cards[p] == "none")
            host.libraries().mc.inserted[p] = false;
        else
            host.libraries().mc.portDirectory[p] = cards[p];
    // The IOP's sound: SDRDRV translated, on the native libsd and mixer (src/sound.cpp).
    shrek::Sound sound(host.libraries());
    // SHREK_AUDIO_DUMP=file: the mixer's output, also written there (raw 48 kHz stereo 16-bit; headless too).
    static std::FILE *audioDump = [] { const char *e = std::getenv("SHREK_AUDIO_DUMP"); return e && *e ? std::fopen(e, "wb") : nullptr; }();
    if (audioDump)
        host.onAudio = [](uint64_t, const int16_t *samples, size_t count) {
            std::fwrite(samples, sizeof(int16_t), count * 2, audioDump);
            shrekAudioFrames += count;
        };
    // The game's VIF1/GIF DMA: VIF1's stream (with its interrupt handshake) and VU1 run, the GS packets translated
    // (src/gs.cpp, src/vu1.cpp); headless, the GS state is kept and nothing drawn. SHREK_GS=0: none of it.
    if (env("SHREK_GS") != "0")
        shrek::gs::install(host.libraries(), [&d](uint32_t a, uint32_t n) -> const uint8_t * { return d.runtime().memory.hostPointer(a, n); },
                           !headless);
    // SHREK_IPU_DUMP=file: every transfer the game starts to the IPU (NVL's movie data), its bytes appended, and each
    // one's address and size on stderr (comparing the stream with the disc's .M2V).
    if (const std::string dump = env("SHREK_IPU_DUMP"); !dump.empty())
    {
        auto previous = host.libraries().dmaStarted;
        host.libraries().dmaStarted = [previous, dump, &d](uint32_t channel, const bozo::libs::IoState::Channel &c) {
            if (channel == 4 && (c.chcr & 0xCu) == 0)
            {
                static uint64_t at = 0;
                std::fprintf(stderr, "[shrek:ipu] stream %08llx: %u bytes from %08x\n", static_cast<unsigned long long>(at), c.qwc * 16u, c.madr);
                if (const uint8_t *p = d.runtime().memory.hostPointer(c.madr, c.qwc * 16u))
                    if (std::FILE *f = std::fopen(dump.c_str(), at ? "ab" : "wb"))
                    {
                        std::fwrite(p, 1, c.qwc * 16u, f);
                        std::fclose(f);
                    }
                at += c.qwc * 16u;
            }
            if (previous)
                previous(channel, c);
        };
    }
    const auto t0 = std::chrono::steady_clock::now();
    uint64_t frames = 0;
#if SHREK_APP
    if (!headless)
    {
        shrek::display::start(online);
        // The PC's keyboard and gamepads as the controllers (input.ini), unless a pad script plays player 1.
        bozo::app::DevicePad pad;
        if (opt.padScript.empty())
            host.libraries().pad.input = &pad;
        if (online)
        {
            session.begin(host.libraries().pad.input, d.runtime().memory.flat(), 32u << 20, [](const std::string &m) { bozo::app::notify(m); });
            host.libraries().pad.input = &session;
            // The inputs exchanged once the frame's wait is over, not before it: read before, this PC's buttons were up
            // to a frame older. Every PC sends and needs them that much later alike, so they have as long to arrive.
            shrek::display::onWaited([&session, &host] { return session.frameEnded(host.framesEnded()); });
        }
        else
            host.onFrame = [&host](uint64_t, const R5900Context *) { host.setHostTimeScale(shrek::display::clockScale()); };
        bozo::app::AudioOptions audioOptions;
        // A movie is 30 pictures a second and its sound comes a picture at a time, 33 ms of it: the usual 32 ms queue ran
        // dry between two of them.
        audioOptions.latencyMs = 64.0;
        audioOptions.maxQueueMs = 140.0;
        audioOptions.stats = windowStats; // the sound queue's state every 2 s too
        bozo::app::AudioDevice audio(audioOptions);
        if (!audio.open())
            std::fprintf(stderr, "shrek-recomp: no sound device: running without sound\n");
        host.onAudio = [&audio](uint64_t, const int16_t *samples, size_t count) {
            if (audioDump)
                std::fwrite(samples, sizeof(int16_t), count * 2, audioDump);
            shrekAudioFrames += count;
            audio.push(samples, count);
        };
        bozo::app::WindowOptions w;
        w.title = id.title;
        w.videoSettings = true; // video.ini (F2's Video tab) and --fullscreen over it
        w.stats = windowStats;
        w.onOpened = shrek::launcher::handOver;
        // SHREK_CAPTURE=300,900: the picture saved as a PNG after those game frames (SHREK_CAPTURE_DIR, else the current
        // folder); SHREK_HIDDEN=1: no window shown, the renderer's picture captured (checks). Captures are pictures of
        // the game: keep them out of the repository.
        for (std::string list = captures; !list.empty();)
        {
            const size_t comma = list.find(',');
            w.captureFrames.push_back(std::strtoull(list.substr(0, comma).c_str(), nullptr, 0));
            list = comma == std::string::npos ? std::string() : list.substr(comma + 1);
        }
        w.captureDir = captureDir;
        w.hidden = w.captureScene = env("SHREK_HIDDEN") == "1";
        bozo::app::Game game;
        game.run = [&] {
            frames = host.run();
            shrek::gs::stop(); // the translation's thread done before the window and the renderer go
            return 0;
        };
        game.stop = [&host, &session] {
            host.requestStop();
            session.stop();
        };
        game.framesEnded = [&host] { return host.framesEnded(); };
        if (bozo::app::runWindow(w, game, &pad) == 3)
        {
            std::fprintf(stderr, "shrek-recomp: the window could not be opened (OpenGL 3.3 needed); --headless runs without\n");
            return 1;
        }
        host.libraries().pad.input = nullptr;
        session.end();
        audio.close();
    }
    else
#endif
        frames = host.run();
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const bozo::host::FreeStats &s = host.stats();
    if (statsReport)
    {
        const bozo::ee::Kernel &k = d.kernel();
        std::fprintf(stderr, "shrek-recomp: vblanks %u\n", k.vblankCount());
        std::vector<std::pair<uint64_t, std::pair<uint32_t, uint32_t>>> sites;
        for (const auto &[site, n] : s.ioSites)
            sites.emplace_back(n[0] + n[1], site);
        std::sort(sites.rbegin(), sites.rend());
        for (size_t i = 0; i < sites.size() && i < 12; ++i)
            std::fprintf(stderr, "shrek-recomp: io x%llu at 0x%x (%s) address 0x%x\n", static_cast<unsigned long long>(sites[i].first),
                         sites[i].second.first, host.functionAt(sites[i].second.first).c_str(), sites[i].second.second);
        for (const auto &[id, t] : k.threads())
        {
            const R5900Context &c = t->frames.back()->ctx;
            std::fprintf(stderr, "shrek-recomp: thread %d priority %u depth %u pc %s ra %s\n", id, t->priority, t->depth(),
                         host.functionAt(c.pc).c_str(), host.functionAt(c.r[31].uw[0]).c_str());
        }
        std::vector<std::pair<uint64_t, const char *>> byName;
        for (const auto &[name, count] : s.libraryByName)
            byName.emplace_back(count, name);
        std::sort(byName.rbegin(), byName.rend());
        for (const auto &[count, name] : byName)
            std::fprintf(stderr, "shrek-recomp: library %-28s x%llu\n", name, static_cast<unsigned long long>(count));
    }
    shrek::gs::stop();
    if (const std::string gsReport = shrek::gs::statsReport(); !gsReport.empty())
        std::fputs(gsReport.c_str(), stderr);
    std::fprintf(stderr, "shrek-recomp: %llu frames in %.2f s; end: %s\n", static_cast<unsigned long long>(frames), secs,
                 host.endReason().c_str());
    std::fprintf(stderr, "shrek-recomp: calls: library %llu, kernel %llu, override %llu, vu0 %llu; io %llu (unknown %llu)\n",
                 (unsigned long long)s.libraryCalls, (unsigned long long)s.kernelCalls, (unsigned long long)s.overrideCalls,
                 (unsigned long long)s.vu0Calls, (unsigned long long)s.ioAccesses, (unsigned long long)s.ioUnknown);
    for (const auto &[name, count] : s.unanswered)
        std::fprintf(stderr, "shrek-recomp: UNANSWERED %s x%llu\n", name.c_str(), (unsigned long long)count);
    const bool ok = s.unanswered.empty() && host.endReason().rfind("FAULT", 0) != 0;
    return ok ? 0 : 1;
}
