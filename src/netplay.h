// Online play: two PCs run the same game in step, each sent only the other's controller ("lockstep"). The host is player
// 1 and its memory cards are used (the guest plays on a copy); the guest is player 2. Over any network where the guest can
// reach the host's address: one house, or a VPN such as Tailscale or Radmin VPN. README, "Online play".
//
// The controller read when frame f begins is played at frame f + delay; no PC begins a frame before it has the other's
// input for it. The same inputs on the same frames give the same game (FreeOptions::lockstep: nothing follows the PC's
// clock), which a checksum of the game's memory, exchanged as it runs, confirms.
#pragma once

#include "bozo/libs/pad.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shrek::net
{
    constexpr uint16_t kPort = 21197; // TCP (meeting, the host's cards) and UDP (the match)

    // This PC's IPv4 addresses, those of a VPN first; `network` names what each is on ("Tailscale", "Radmin VPN", else the
    // adapter's own name).
    struct Address
    {
        std::string ip, network;
        bool vpn = false;
    };
    std::vector<Address> addresses();

    struct Setup
    {
        std::array<std::string, 2> cards; // the host's: each slot's folder, or "none"
        std::string folder;               // where a guest keeps its copy of them (card1, card2: made new at each session)
        bool unlockAll = false;           // the host's SHREK_UNLOCK_ALL
        uint32_t delay = 0;               // the guest's: frames (0: from the measured ping)
    };

    enum class Phase { Idle, Working, Ready, Failed };

    class Session final : public bozo::libs::PadInput
    {
    public:
        Session();
        ~Session() override;

        // Meets the other PC, on a thread of its own: phase() goes from Working to Ready or Failed, message() says where it is.
        void host(const Setup &setup, uint16_t port = kPort);
        void join(const std::string &address, const Setup &setup); // "100.64.0.1", "name", "address:port"
        void cancel();
        Phase phase() const;
        std::string message() const;

        // Once Ready.
        bool hosting() const;
        uint32_t delay() const;
        bool unlockAll() const;
        std::string card(size_t slot) const; // the folder to play with, or "none"

        // The match, on the game's thread. `local` is this PC's controller (its player 1); `memory` the game's, for the
        // checksums.
        void begin(bozo::libs::PadInput *local, const uint8_t *memory, size_t bytes, std::function<void(const std::string &)> notify);
        // `frames` have ended: sends this PC's input, waits for the other's. Returns at once when the other has gone.
        void frameEnded(uint64_t frames);
        void read(uint32_t frame, int player, bozo::libs::PadInputState &out) override;
        void rumble(int player, bool small, uint8_t large) override;
        void stop(); // any thread: a waiting frameEnded returns
        void end();  // says goodbye

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };
}
