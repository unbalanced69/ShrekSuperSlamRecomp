// Online play: up to four PCs run the same game in step, each sent only the others' controllers ("lockstep"). One PC
// hosts a lobby; the others find it on their network (Finder) or join it by address, and wait in its room, where
// everyone sees who is seated and can chat, until the host starts the match. Each PC is one player: its seat in the room
// (the host can move people between seats). The host's memory cards are used: every other PC plays on a copy. Over any
// network where the others can reach the host's address: one house, or a VPN such as Tailscale or Radmin VPN. README,
// "Online play".
//
// The match: the controller read when frame f begins is played at frame f + delay; no PC begins a frame before it has
// everyone's input for it. The guests send theirs to the host, which passes each on to the others. The same inputs on
// the same frames give the same game (FreeOptions::lockstep: nothing follows the PC's clock), which a checksum of the
// game's memory, exchanged as it runs, confirms.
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
    constexpr uint16_t kPort = 21197;     // TCP (the room) and UDP (the match): the host's, which can be changed
    constexpr uint16_t kFindPort = 21198; // UDP: every lobby on this PC answers a Finder's question here
    constexpr int kSeats = 4;             // the game's players, with a multitap

    // This PC's IPv4 addresses, those of a VPN first; `network` names what each is on ("Tailscale", "Radmin VPN", else the
    // adapter's own name); `broadcast` reaches every PC on that network ("" for none).
    struct Address
    {
        std::string ip, network, broadcast;
        bool vpn = false;
    };
    std::vector<Address> addresses();

    // This player's.
    struct Setup
    {
        std::string name;                 // shown to the others
        std::array<std::string, 2> cards; // the host's: each slot's folder, or "none"
        std::string folder;               // where a guest keeps its copy of them (card1, card2: made new at each match)
        bool unlockAll = false;           // the host's SHREK_UNLOCK_ALL
        uint32_t delay = 0;               // the host's: frames (0: from the measured pings)
    };

    // The host's lobby.
    struct LobbySetup
    {
        std::string name;
        std::string password; // "" for none
        int players = kSeats; // 2-4
        uint16_t port = kPort;
    };

    // A lobby a Finder heard of.
    struct Lobby
    {
        std::string name, host; // the lobby's, its host's
        std::string address;    // "ip:port", as Session::join takes it
        int players = 0, maxPlayers = 0;
        int ping = -1;          // ms
        bool password = false;
        bool sameBuild = true;  // false: another version of the game (it cannot be joined)
        bool open = true;       // false: full, or its match has begun
    };

    // Asks the networks this PC is on (and `also`: addresses broadcast does not reach, such as a Tailscale friend's) which
    // lobbies there are. refresh() asks; poll() (each frame) collects the answers.
    class Finder
    {
    public:
        Finder();
        ~Finder();
        void refresh(const std::vector<std::string> &also = {});
        void poll();
        std::vector<Lobby> lobbies() const; // nearest first
        bool asking() const;                // within a second of refresh()

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };

    // The room as one PC sees it.
    struct Seat
    {
        enum class State : uint8_t { Open, Host, Joining, Joined, Ready };
        State state = State::Open;
        std::string name;
        int ping = -1; // ms, to the host
    };
    struct ChatLine
    {
        std::string from; // "": a message from the room itself ("Shrek joined.")
        std::string text;
    };
    struct Room
    {
        std::string name;
        int maxPlayers = kSeats;
        bool hosting = false, unlockAll = false, starting = false;
        int mySeat = -1;
        std::array<Seat, kSeats> seats;
        std::vector<ChatLine> chat;
        uint32_t chatCount = 0; // grows with each line (the window's scroll follows it)
        int seated() const;
    };

    enum class Phase { Idle, Working, InRoom, Ready, Failed };

    class Session final : public bozo::libs::PadInput
    {
    public:
        Session();
        ~Session() override;

        // On a thread of its own: phase() goes from Working to InRoom (or Failed), then to Ready when the host starts the
        // match; message() says where it is.
        void host(const Setup &setup, const LobbySetup &lobby);
        void join(const std::string &address, const std::string &password, const Setup &setup); // "100.64.0.1", "name:port"
        void cancel(); // leaves the room
        Phase phase() const;
        std::string message() const;

        // In the room.
        Room room() const;
        void chat(const std::string &text);
        // The host's.
        void kick(int seat);
        void move(int from, int to);
        bool canStart(std::string &why) const;
        void start();

        // Once Ready.
        bool hosting() const;
        int seat() const; // this PC's player (0-3)
        uint32_t delay() const;
        bool unlockAll() const;
        std::string card(size_t slot) const; // the folder to play with, or "none"

        // The match, on the game's thread. `local` is this PC's controller (its player 1); `memory` the game's, for the
        // checksums.
        void begin(bozo::libs::PadInput *local, const uint8_t *memory, size_t bytes, std::function<void(const std::string &)> notify);
        // `frames` have ended: sends this PC's input, waits for the others'. Returns at once when someone has gone.
        // The result: the seconds this PC's frames are to be put back, a little a frame while it runs ahead.
        double frameEnded(uint64_t frames);
        void read(uint32_t frame, int player, bozo::libs::PadInputState &out) override;
        void rumble(int player, bool small, uint8_t large) override;
        void stop(); // any thread: a waiting frameEnded returns
        void end();  // says goodbye

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };
}
