// Shrek SuperSlam's IOP sound on BozoEngine's native IOP host (BozoEngine docs/native-irx.md). Taken from the Kung Fu
// Fighting port's sound.cpp (same engine), with SDRDRV in place of EA's SNDDRV.
//
// The EE side loads LIBSD and SDRDRV from the disc and drives libsd remotely: libsdr's sceSdRemoteInit binds SDRDRV's
// RPC server, sceSdRemote sends it one libsd call at a time (sDriver.cpp). Here:
//  - SDRDRV.IRX is the disc's module translated at build time (shrekSdrdrvImage, CMakeLists.txt), started when the game
//    loads it; LIBSD is BozoEngine's native libsd (the module's libsd imports reach it); the pad and memory card
//    modules (answered on the EE side) are accepted without running anything.
//  - EE -> IOP: SIF RPC calls reach the module's registered server; sceSifSetDma's data goes to IOP memory.
#include "sound.h"

#include "bozo/ee/dispatcher.h"
#include "bozo/libs/libraries.h"
#include "bozo/native/compiled_libraries.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>

bozo::native::irx::Image shrekSdrdrvImage();

namespace shrek
{
    namespace
    {
        constexpr uint32_t kHeapStart = SHREK_SDRDRV_BASE + 0x10000u; // above SDRDRV's image

        std::string upper(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            return s;
        }
    }

    struct Sound::Impl
    {
        bozo::libs::Libraries &libraries;
        bozo::native::irx::CompiledLibraries iop;
        std::string driverName;
        int32_t moduleIds = 0;

        explicit Impl(bozo::libs::Libraries &l) : libraries(l), iop(l, kHeapStart)
        {
            bozo::native::irx::Image image = shrekSdrdrvImage();
            driverName = image.name;
            iop.addImage(std::move(image));
            iop.useReadyAudioCompletionsAfterImports();

            auto &sif = l.sif;
            sif.moduleLoader = [this](const std::string &path) -> int32_t {
                const std::string name = upper(path);
                if (name.find("SDRDRV.IRX") != std::string::npos)
                {
                    const int32_t result = iop.startImage(driverName);
                    std::fprintf(stderr, "[shrek:sound] SDRDRV.IRX started natively (%d)\n", result);
                    if (result < 0)
                        return result;
                }
                return ++moduleIds;
            };
            sif.resetProvider = [this] {
                iop.reset();
                moduleIds = 0;
            };
            sif.transfer = [this](uint32_t address, const uint8_t *data, uint32_t bytes) {
                iop.writeBuffer(address, data, bytes);
                if (auto *d = libraries.dispatcher())
                    iop.advanceTo(d->now());
            };
            sif.allocateBuffer = [this](uint32_t bytes) { return iop.allocateBuffer(bytes); };
            sif.freeBuffer = [this](uint32_t address) { return iop.freeBuffer(address); };
            sif.sendCommand = [this](uint32_t command, std::span<const uint8_t> packet) {
                return iop.submitCommand(command & 0x7FFFFFFFu, packet);
            };
            l.audioProvider = [this](uint64_t eeCycle) { return iop.advanceTo(eeCycle); };
        }
    };

    Sound::Sound(bozo::libs::Libraries &libraries) : impl_(std::make_unique<Impl>(libraries)) {}
    Sound::~Sound() = default;
}
