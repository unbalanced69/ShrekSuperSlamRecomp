// Online play (src/netplay.h). What arrives from the network is checked before it is used: sizes, counts and the names of
// the card files, which are written only under Setup::folder.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "netplay.h"

#include "build_id.h"

#include "bozo/hash.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>
#include <utility>

namespace shrek::net
{
    namespace
    {
        namespace fs = std::filesystem;
        using Clock = std::chrono::steady_clock;
        using std::chrono::milliseconds;

#ifdef _WIN32
        using Socket = SOCKET;
        constexpr Socket kNone = INVALID_SOCKET;
        void closeSocket(Socket s) { closesocket(s); }
        void unblock(Socket s)
        {
            u_long on = 1;
            ioctlsocket(s, FIONBIO, &on);
        }
        bool pending()
        {
            const int e = WSAGetLastError();
            return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
        }
        constexpr int kSendFlags = 0;
        void startup()
        {
            static const int once = [] {
                WSADATA d;
                return WSAStartup(MAKEWORD(2, 2), &d);
            }();
            (void)once;
        }
#else
        using Socket = int;
        constexpr Socket kNone = -1;
        void closeSocket(Socket s) { ::close(s); }
        void unblock(Socket s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK); }
        bool pending() { return errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EAGAIN; }
        constexpr int kSendFlags = MSG_NOSIGNAL;
        void startup() {}
#endif

        struct Handle // a socket, closed when it goes
        {
            Socket s = kNone;
            explicit Handle(Socket v) : s(v) {}
            Handle(const Handle &) = delete;
            Handle &operator=(const Handle &) = delete;
            ~Handle()
            {
                if (s != kNone)
                    closeSocket(s);
            }
            Socket release() { return std::exchange(s, kNone); }
        };

        struct Stopped // cancel()
        {
        };
        struct Failure : std::runtime_error // what() is for the player
        {
            using std::runtime_error::runtime_error;
        };

        constexpr uint32_t kMeet = 0x4E4D5353u; // "SSMN"
        constexpr uint32_t kPlay = 0x4E495353u; // "SSIN"
        constexpr uint32_t kProtocol = 1;
        constexpr uint32_t kMaxFiles = 1024, kMaxBytes = 16u << 20;
        constexpr uint32_t kMinDelay = 2, kMaxDelay = 12; // frames
        constexpr size_t kInputBytes = 18;
        constexpr uint32_t kMaxInputs = 48;               // in one datagram (under 1 KB: whole through any VPN)
        constexpr uint32_t kRing = 256;                   // inputs kept, by frame
        constexpr uint32_t kHashEvery = 15, kHashes = 64; // frames between checksums, how many are kept
        constexpr size_t kHashBytes = 1u << 20;           // of the memory, the next piece each time
        constexpr auto kSilence = milliseconds(10000);    // nothing heard for this long: the other is gone

        enum class Kind : uint8_t { Ping = 1, Pong, Input, Bye };

        struct Writer
        {
            std::vector<uint8_t> d;
            template <class T> void put(T v) { bytes(&v, sizeof v); }
            void bytes(const void *p, size_t n)
            {
                const uint8_t *b = static_cast<const uint8_t *>(p);
                d.insert(d.end(), b, b + n);
            }
        };
        struct Reader
        {
            const uint8_t *p;
            size_t n;
            bool ok = true;
            template <class T> T get()
            {
                T v{};
                if (n < sizeof v)
                {
                    ok = false;
                    return v;
                }
                std::memcpy(&v, p, sizeof v);
                p += sizeof v;
                n -= sizeof v;
                return v;
            }
        };

        bool wait(Socket s, bool write, int ms)
        {
            fd_set set, bad;
            FD_ZERO(&set);
            FD_ZERO(&bad);
            FD_SET(s, &set);
            FD_SET(s, &bad); // Windows reports a refused connection there
            timeval t{};
            t.tv_sec = ms / 1000;
            t.tv_usec = (ms % 1000) * 1000;
            return select(static_cast<int>(s + 1), write ? nullptr : &set, write ? &set : nullptr, &bad, &t) > 0;
        }

        // A connection's whole reads and writes, given up at the deadline or when cancelled.
        struct Stream
        {
            Socket s;
            const std::atomic<bool> &cancelled;
            Clock::time_point until = Clock::now() + std::chrono::seconds(20);

            void turn(bool write)
            {
                if (cancelled)
                    throw Stopped{};
                if (Clock::now() > until)
                    throw Failure("The other PC stopped answering.");
                wait(s, write, 50);
            }
            void send(const std::vector<uint8_t> &d)
            {
                for (size_t at = 0; at < d.size();)
                {
                    const int part = static_cast<int>(std::min<size_t>(d.size() - at, 65536));
                    const auto n = ::send(s, reinterpret_cast<const char *>(d.data() + at), part, kSendFlags);
                    if (n > 0)
                        at += static_cast<size_t>(n);
                    else if (n < 0 && pending())
                        turn(true);
                    else
                        throw Failure("The connection was lost.");
                }
            }
            void read(void *out, size_t bytes)
            {
                for (size_t at = 0; at < bytes;)
                {
                    const int part = static_cast<int>(std::min<size_t>(bytes - at, 65536));
                    const auto n = ::recv(s, static_cast<char *>(out) + at, part, 0);
                    if (n > 0)
                        at += static_cast<size_t>(n);
                    else if (n < 0 && pending())
                        turn(false);
                    else
                        throw Failure("The connection was lost.");
                }
            }
            template <class T> T get()
            {
                T v{};
                read(&v, sizeof v);
                return v;
            }
        };

        std::string text(const sockaddr_in &a)
        {
            char b[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &a.sin_addr, b, sizeof b);
            return b;
        }
        bool same(const sockaddr_in &a, const sockaddr_in &b)
        {
            return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
        }

        // One name of a card's path: what PS2 saves are called, and every file system takes.
        bool goodName(const std::string &n)
        {
            return !n.empty() && n.size() <= 32 && n.front() != ' ' && n.front() != '.' && n.back() != ' ' && n.back() != '.' &&
                   std::all_of(n.begin(), n.end(), [](char c) {
                       return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                              (c && std::strchr(" -_.()[]!#&+,;=@'~", c));
                   });
        }
        bool goodPath(const std::string &p) // "NAME" or "FOLDER/NAME"
        {
            const size_t slash = p.find('/');
            return slash == std::string::npos ? goodName(p) : goodName(p.substr(0, slash)) && goodName(p.substr(slash + 1));
        }

        struct CardFile
        {
            uint8_t slot = 0;
            bool directory = false;
            int64_t created = 0;
            std::string path;
            std::vector<uint8_t> data;
        };

        // A card lists its files in the order they were made (BozoEngine's McCard): the copy keeps that order.
        int64_t creationTime(const fs::path &p)
        {
#ifdef _WIN32
            WIN32_FILE_ATTRIBUTE_DATA d;
            if (GetFileAttributesExW(p.wstring().c_str(), GetFileExInfoStandard, &d))
                return static_cast<int64_t>(uint64_t(d.ftCreationTime.dwHighDateTime) << 32 | d.ftCreationTime.dwLowDateTime);
#endif
            std::error_code ec;
            return static_cast<int64_t>(fs::last_write_time(p, ec).time_since_epoch().count());
        }
        void setCreationTime(const fs::path &p, int64_t t)
        {
#ifdef _WIN32
            const HANDLE h = CreateFileW(p.wstring().c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                return;
            FILETIME f;
            f.dwLowDateTime = static_cast<DWORD>(t & 0xFFFFFFFF);
            f.dwHighDateTime = static_cast<DWORD>(t >> 32);
            SetFileTime(h, &f, nullptr, nullptr);
            CloseHandle(h);
#else
            std::error_code ec;
            fs::last_write_time(p, fs::file_time_type(fs::file_time_type::duration(t)), ec);
#endif
        }

        std::vector<CardFile> readCard(uint8_t slot, const std::string &folder)
        {
            std::vector<CardFile> files;
            std::error_code ec;
            const fs::path root(folder);
            for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
            {
                CardFile f;
                f.slot = slot;
                std::error_code each;
                f.directory = it->is_directory(each);
                const auto name = fs::relative(it->path(), root, each).generic_u8string();
                f.path.assign(name.begin(), name.end());
                f.created = creationTime(it->path());
                if (!goodPath(f.path))
                    throw Failure("A file on your memory card has a name that cannot be sent: " + f.path);
                if (!f.directory)
                {
                    std::ifstream in(it->path(), std::ios::binary);
                    f.data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                }
                files.push_back(std::move(f));
            }
            std::sort(files.begin(), files.end(), [](const CardFile &a, const CardFile &b) {
                return a.created != b.created ? a.created < b.created : a.path < b.path;
            });
            return files;
        }

        void putInput(Writer &w, const bozo::libs::PadInputState &s)
        {
            w.put(s.buttons);
            w.put(s.rx);
            w.put(s.ry);
            w.put(s.lx);
            w.put(s.ly);
            w.bytes(s.pressure.data(), s.pressure.size());
        }
        bozo::libs::PadInputState getInput(Reader &r)
        {
            bozo::libs::PadInputState s;
            s.connected = true;
            s.buttons = r.get<uint16_t>();
            s.rx = r.get<uint8_t>();
            s.ry = r.get<uint8_t>();
            s.lx = r.get<uint8_t>();
            s.ly = r.get<uint8_t>();
            for (uint8_t &p : s.pressure)
                p = r.get<uint8_t>();
            return s;
        }

        // Tailscale gives 100.64.0.0/10, Radmin VPN 26.0.0.0/8, and each names its adapter.
        Address describe(uint32_t ip, const std::string &ipText, const std::string &adapter)
        {
            std::string low = adapter;
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (low.find("tailscale") != std::string::npos || (ip & 0xFFC00000u) == 0x64400000u)
                return {ipText, "Tailscale", true};
            if (low.find("radmin") != std::string::npos || (ip >> 24) == 26u)
                return {ipText, "Radmin VPN", true};
            return {ipText, adapter, false};
        }
    }

    std::vector<Address> addresses()
    {
        startup();
        std::vector<Address> out;
#ifdef _WIN32
        ULONG bytes = 32768, result = ERROR_BUFFER_OVERFLOW;
        std::vector<uint8_t> buffer;
        for (int i = 0; i < 3 && result == ERROR_BUFFER_OVERFLOW; ++i)
        {
            buffer.resize(bytes);
            result = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                          reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()), &bytes);
        }
        if (result != NO_ERROR)
            return out;
        for (auto *a = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()); a; a = a->Next)
        {
            if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
                continue;
            char name[256] = {};
            WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, name, sizeof name - 1, nullptr, nullptr);
            for (auto *u = a->FirstUnicastAddress; u; u = u->Next)
            {
                const auto &in = *reinterpret_cast<const sockaddr_in *>(u->Address.lpSockaddr);
                out.push_back(describe(ntohl(in.sin_addr.s_addr), text(in), name));
            }
        }
#else
        ifaddrs *list = nullptr;
        if (getifaddrs(&list) != 0)
            return out;
        for (ifaddrs *a = list; a; a = a->ifa_next)
            if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && (a->ifa_flags & IFF_UP) && !(a->ifa_flags & IFF_LOOPBACK))
            {
                const auto &in = *reinterpret_cast<const sockaddr_in *>(a->ifa_addr);
                out.push_back(describe(ntohl(in.sin_addr.s_addr), text(in), a->ifa_name));
            }
        freeifaddrs(list);
#endif
        out.erase(std::remove_if(out.begin(), out.end(), [](const Address &a) { return a.ip.rfind("169.254.", 0) == 0; }), out.end());
        std::stable_sort(out.begin(), out.end(), [](const Address &a, const Address &b) { return a.vpn > b.vpn; });
        return out;
    }

    struct Session::Impl
    {
        // Meeting.
        mutable std::mutex textMutex;
        std::string message;
        std::atomic<Phase> phase{Phase::Idle};
        std::atomic<bool> cancelled{false};
        std::thread worker;
        Setup setup;
        bool isHost = false;
        uint32_t delay = kMinDelay;

        // The match.
        Socket udp = kNone;
        sockaddr_in peer{};
        uint64_t token = 0;
        std::atomic<bool> stopping{false};
        std::mutex mutex; // everything below
        std::condition_variable arrived;
        std::array<bozo::libs::PadInputState, kRing> remote{}, mine{}; // by frame
        uint32_t remoteUpTo = 0, mineUpTo = 0; // the last frame with an input (the first `delay` frames have nothing pressed)
        uint32_t peerHas = 0;                  // the last of mine the other has
        uint32_t frame = 0, peerFrame = 0;
        int32_t lead = 0, peerLead = 0; // frames ahead of the last one the other was heard at
        std::array<uint64_t, kHashes> hashes{};
        uint32_t hashFrame = 0;
        std::deque<std::pair<uint32_t, uint64_t>> peerHashes;
        Clock::time_point heard{}, sent{};
        bool gone = false, told = false;
        std::string goneWhy;
        bozo::libs::PadInput *local = nullptr;
        const uint8_t *memory = nullptr;
        size_t memoryBytes = 0;
        std::function<void(const std::string &)> notify;
        uint64_t waits = 0, compared = 0;
        double waited = 0;

        void say(const std::string &m)
        {
            std::fprintf(stderr, "[shrek:net] %s\n", m.c_str());
            std::lock_guard lock(textMutex);
            message = m;
        }

        void start(std::function<void()> meet)
        {
            cancelled = stopping = false;
            gone = told = false;
            frame = peerFrame = hashFrame = 0;
            lead = peerLead = 0;
            waits = compared = 0;
            comparedUpTo = 0;
            waited = 0;
            peerHashes.clear();
            hashes.fill(0);
            remote.fill({});
            mine.fill({});
            peer = {};
            {
                std::lock_guard lock(textMutex);
                message.clear();
            }
            phase = Phase::Working;
            worker = std::thread([this, meet = std::move(meet)] {
                startup();
                try
                {
                    meet();
                }
                catch (const Stopped &)
                {
                    phase = Phase::Idle;
                    return;
                }
                catch (const std::exception &e)
                {
                    say(e.what());
                    phase = Phase::Failed;
                    return;
                }
                {
                    std::lock_guard lock(mutex);
                    remoteUpTo = mineUpTo = peerHas = delay;
                    heard = Clock::now();
                }
                phase = Phase::Ready;
                listen();
            });
        }

        void finish()
        {
            cancelled = stopping = true;
            arrived.notify_all();
            if (worker.joinable())
                worker.join();
            if (udp != kNone)
                closeSocket(std::exchange(udp, kNone));
            phase = Phase::Idle;
        }

        // ---- Meeting ----

        Socket open(int type, uint16_t port)
        {
            Handle s(::socket(AF_INET, type, 0));
            if (s.s == kNone)
                throw Failure("This PC's network could not be used.");
            unblock(s.s);
            const int on = 1;
            if (type == SOCK_STREAM)
                setsockopt(s.s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&on), sizeof on);
#ifdef _WIN32
            else
            {
                // Windows otherwise fails the next read when a datagram was refused (the other PC not listening yet).
                DWORD off = 0, got = 0;
                WSAIoctl(s.s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
            }
#else
            if (type == SOCK_STREAM && port)
                setsockopt(s.s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#endif
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(port);
            // SHREK_NET_BIND=address: the host listens there only (127.0.0.1 for two copies on one PC: no firewall question).
            if (const char *only = std::getenv("SHREK_NET_BIND"); port && only && *only)
                inet_pton(AF_INET, only, &a.sin_addr);
            if (port && ::bind(s.s, reinterpret_cast<const sockaddr *>(&a), sizeof a) != 0)
                throw Failure("Port " + std::to_string(port) + " is in use: is another game being hosted on this PC?");
            return s.release();
        }

        void hello(Stream &t)
        {
            Writer w;
            w.put(kMeet);
            w.put(kProtocol);
            w.bytes(SHREK_BUILD_ID, 40);
            t.send(w.d);
        }
        // False: not this game at all. `sameBuild`: the same version of it.
        bool helloFrom(Stream &t, bool &sameBuild)
        {
            if (t.get<uint32_t>() != kMeet)
                return false;
            const uint32_t protocol = t.get<uint32_t>();
            char id[40];
            t.read(id, sizeof id);
            sameBuild = protocol == kProtocol && std::memcmp(id, SHREK_BUILD_ID, 40) == 0;
            return true;
        }
        static constexpr const char *kOtherBuild = "The other PC has a different version of the game: both need the same one.";

        void meetAsHost(uint16_t port)
        {
            Handle listener(open(SOCK_STREAM, port));
            Handle datagrams(open(SOCK_DGRAM, port));
            if (::listen(listener.s, 1) != 0)
                throw Failure("This PC could not wait for the other one.");
            std::array<std::vector<CardFile>, 2> cards;
            for (uint8_t i = 0; i < 2; ++i)
                if (setup.cards[i] != "none")
                    cards[i] = readCard(i, setup.cards[i]);
            say("Waiting for the other player to join...");
            for (;;)
            {
                if (cancelled)
                    throw Stopped{};
                if (!wait(listener.s, false, 100))
                    continue;
                sockaddr_in from{};
                socklen_t n = sizeof from;
                Handle c(::accept(listener.s, reinterpret_cast<sockaddr *>(&from), &n));
                if (c.s == kNone)
                    continue;
                unblock(c.s);
                bool known = false;
                try
                {
                    Stream t{c.s, cancelled};
                    t.until = Clock::now() + std::chrono::seconds(5); // something else that connected does not hold the door
                    bool sameBuild = false;
                    if (!helloFrom(t, sameBuild))
                        continue;
                    known = true;
                    hello(t);
                    if (!sameBuild)
                        throw Failure(kOtherBuild);
                    say("Someone is joining from " + text(from) + "...");
                    t.until = Clock::now() + std::chrono::seconds(60);
                    std::random_device random;
                    token = uint64_t(random()) << 32 | random();
                    t.send(invitation(cards));
                    answer(t, datagrams.s, from);
                    udp = datagrams.release();
                    say("Connected to " + text(from) + ". Input delay: " + std::to_string(delay) + " frames.");
                    return;
                }
                catch (const Failure &e)
                {
                    peer = {};
                    if (known)
                        say(std::string(e.what()) + " Waiting for a player to join...");
                }
            }
        }

        std::vector<uint8_t> invitation(const std::array<std::vector<CardFile>, 2> &cards)
        {
            Writer w;
            w.put(token);
            w.put<uint8_t>(setup.unlockAll);
            for (const std::string &card : setup.cards)
                w.put<uint8_t>(card != "none");
            w.put(static_cast<uint32_t>(cards[0].size() + cards[1].size()));
            for (const auto &card : cards)
                for (const CardFile &f : card)
                {
                    w.put(f.slot);
                    w.put<uint8_t>(f.directory);
                    w.put(static_cast<uint8_t>(f.path.size()));
                    w.bytes(f.path.data(), f.path.size());
                    w.put(static_cast<uint32_t>(f.data.size()));
                    w.bytes(f.data.data(), f.data.size());
                }
            return std::move(w.d);
        }

        // The guest measures the way over UDP (its address there is learnt from its pings), then says the delay it chose.
        void answer(Stream &t, Socket datagrams, const sockaddr_in &from)
        {
            std::array<uint8_t, 4> chosen{};
            for (size_t got = 0; got < chosen.size();)
            {
                const auto r = ::recv(t.s, reinterpret_cast<char *>(chosen.data() + got), static_cast<int>(chosen.size() - got), 0);
                if (r > 0)
                    got += static_cast<size_t>(r);
                else if (r == 0 || !pending())
                    throw Failure("The other player left.");
                pong(datagrams, from);
                if (cancelled)
                    throw Stopped{};
                if (Clock::now() > t.until)
                    throw Failure("The other PC stopped answering.");
                if (got < chosen.size())
                    wait(datagrams, false, 5);
            }
            std::memcpy(&delay, chosen.data(), 4);
            if (delay < kMinDelay || delay > kMaxDelay || peer.sin_port == 0)
                throw Failure("The other PC's answer made no sense.");
            t.send({1});
        }

        void pong(Socket s, const sockaddr_in &from)
        {
            std::array<uint8_t, 64> b;
            for (;;)
            {
                sockaddr_in a{};
                socklen_t n = sizeof a;
                const auto got = ::recvfrom(s, reinterpret_cast<char *>(b.data()), static_cast<int>(b.size()), 0, reinterpret_cast<sockaddr *>(&a), &n);
                if (got <= 0)
                    return;
                Reader r{b.data(), static_cast<size_t>(got)};
                const uint32_t magic = r.get<uint32_t>();
                const uint64_t theirs = r.get<uint64_t>();
                const Kind kind = r.get<Kind>();
                if (!r.ok || magic != kPlay || theirs != token || kind != Kind::Ping || a.sin_addr.s_addr != from.sin_addr.s_addr)
                    continue;
                peer = a;
                b[12] = static_cast<uint8_t>(Kind::Pong);
                ::sendto(s, reinterpret_cast<const char *>(b.data()), static_cast<int>(got), 0, reinterpret_cast<const sockaddr *>(&a), sizeof a);
            }
        }

        void meetAsGuest(std::string address)
        {
            while (!address.empty() && std::isspace(static_cast<unsigned char>(address.back())))
                address.pop_back();
            while (!address.empty() && std::isspace(static_cast<unsigned char>(address.front())))
                address.erase(address.begin());
            uint16_t port = kPort;
            if (const size_t colon = address.find(':'); colon != std::string::npos)
            {
                port = static_cast<uint16_t>(std::strtoul(address.c_str() + colon + 1, nullptr, 10));
                address.resize(colon);
            }
            if (address.empty() || port == 0)
                throw Failure("Type the host's address first.");
            say("Connecting to " + address + "...");
            addrinfo hints{}, *list = nullptr;
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(address.c_str(), nullptr, &hints, &list) != 0 || !list)
                throw Failure("There is no PC at \"" + address + "\". Check the address with the host.");
            sockaddr_in to{};
            std::memcpy(&to, list->ai_addr, sizeof to);
            freeaddrinfo(list);
            to.sin_port = htons(port);
            Handle c(open(SOCK_STREAM, 0));
            if (::connect(c.s, reinterpret_cast<const sockaddr *>(&to), sizeof to) != 0 && pending())
                for (const auto until = Clock::now() + std::chrono::seconds(10); !wait(c.s, true, 100) && Clock::now() < until;)
                    if (cancelled)
                        throw Stopped{};
            sockaddr_in there{};
            socklen_t n = sizeof there;
            if (::getpeername(c.s, reinterpret_cast<sockaddr *>(&there), &n) != 0)
                throw Failure("No answer from " + address + ". Is the host waiting, are you both on the same VPN, and does the "
                              "host's firewall allow the game?");
            Stream t{c.s, cancelled};
            hello(t);
            bool sameBuild = false;
            if (!helloFrom(t, sameBuild))
                throw Failure("That address answers, but it is not this game.");
            if (!sameBuild)
                throw Failure(kOtherBuild);
            say("Getting the host's memory card...");
            t.until = Clock::now() + std::chrono::seconds(60);
            token = t.get<uint64_t>();
            setup.unlockAll = t.get<uint8_t>() != 0;
            const bool first = t.get<uint8_t>() != 0, second = t.get<uint8_t>() != 0;
            receiveCards(t, {first, second});

            Handle datagrams(open(SOCK_DGRAM, 0));
            peer = to;
            const double ping = measure(datagrams.s, port);
            delay = setup.delay ? setup.delay : static_cast<uint32_t>(ping / 2.0 / (1000.0 / 60.0)) + 2u;
            delay = std::clamp(delay, kMinDelay, kMaxDelay);
            Writer w;
            w.put(delay);
            t.send(w.d);
            if (t.get<uint8_t>() != 1)
                throw Failure("The host did not start the game.");
            udp = datagrams.release();
            char line[160];
            std::snprintf(line, sizeof line, "Connected. Ping %.0f ms, input delay: %u frames.", ping, delay);
            say(line);
        }

        // The way there and back in ms, over UDP as the match goes.
        double measure(Socket s, uint16_t port)
        {
            std::vector<double> trips;
            const auto until = Clock::now() + std::chrono::seconds(6);
            for (uint32_t i = 0; trips.size() < 20 && Clock::now() < until; ++i)
            {
                if (cancelled)
                    throw Stopped{};
                Writer w;
                w.put(kPlay);
                w.put(token);
                w.put(Kind::Ping);
                w.put(i);
                const auto at = Clock::now();
                ::sendto(s, reinterpret_cast<const char *>(w.d.data()), static_cast<int>(w.d.size()), 0, reinterpret_cast<const sockaddr *>(&peer), sizeof peer);
                for (const auto next = at + milliseconds(300); Clock::now() < next;)
                {
                    std::array<uint8_t, 64> b;
                    wait(s, false, 20);
                    const auto got = ::recv(s, reinterpret_cast<char *>(b.data()), static_cast<int>(b.size()), 0);
                    if (got <= 0)
                        continue;
                    Reader r{b.data(), static_cast<size_t>(got)};
                    const uint32_t magic = r.get<uint32_t>();
                    const uint64_t theirs = r.get<uint64_t>();
                    const Kind kind = r.get<Kind>();
                    const uint32_t number = r.get<uint32_t>();
                    if (!r.ok || magic != kPlay || theirs != token || kind != Kind::Pong || number != i)
                        continue;
                    trips.push_back(std::chrono::duration<double, std::milli>(Clock::now() - at).count());
                    std::this_thread::sleep_for(milliseconds(20));
                    break;
                }
            }
            if (trips.size() < 5)
                throw Failure("Connected, but the game's messages (UDP port " + std::to_string(port) + ") do not get through: the host's "
                              "firewall has to allow the game.");
            std::sort(trips.begin(), trips.end());
            return trips[trips.size() * 3 / 4]; // most are this fast
        }

        void receiveCards(Stream &t, const std::array<bool, 2> &inserted)
        {
            if (setup.folder.empty())
                throw Failure("There is no folder for the host's memory card.");
            std::error_code ec;
            for (size_t i = 0; i < 2; ++i)
            {
                const fs::path card = fs::path(setup.folder) / ("card" + std::to_string(i + 1)); // the last session's copy
                fs::remove_all(card, ec);
                setup.cards[i] = inserted[i] ? card.string() : "none";
                if (!inserted[i])
                    continue;
                fs::create_directories(card, ec);
                if (!fs::is_empty(card, ec) || ec)
                    throw Failure("Could not make " + card.string());
            }
            const uint32_t count = t.get<uint32_t>();
            if (count > kMaxFiles)
                throw Failure("The host's memory card has too many files.");
            uint32_t total = 0;
            std::vector<fs::path> made;
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint8_t slot = t.get<uint8_t>(), directory = t.get<uint8_t>(), length = t.get<uint8_t>();
                std::string path(length, '\0');
                t.read(path.data(), length);
                const uint32_t bytes = t.get<uint32_t>();
                if (slot > 1 || !inserted[slot] || directory > 1 || !goodPath(path) || bytes > kMaxBytes - total || (directory && bytes))
                    throw Failure("The host's memory card could not be read.");
                total += bytes;
                std::vector<uint8_t> data(bytes);
                t.read(data.data(), data.size());
                const fs::path at = fs::path(setup.cards[slot]) / path; // plain ASCII (goodPath)
                if (directory)
                    fs::create_directories(at, ec);
                else
                {
                    fs::create_directories(at.parent_path(), ec);
                    std::ofstream out(at, std::ios::binary | std::ios::trunc);
                    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
                    if (!out)
                        throw Failure("Could not write " + at.string());
                }
                made.push_back(at);
            }
            for (size_t i = 0; i < made.size(); ++i)
                setCreationTime(made[i], 0x01D0000000000000ll + static_cast<int64_t>(i) * 10'000'000);
        }

        // ---- The match ----

        void leave(const std::string &why) // mutex held
        {
            if (!gone)
                goneWhy = why;
            gone = true;
            arrived.notify_all();
        }

        void transmit(Kind kind) // mutex held
        {
            Writer w;
            w.put(kPlay);
            w.put(token);
            w.put(kind);
            if (kind == Kind::Input)
            {
                const uint32_t first = peerHas + 1, count = std::min(mineUpTo - peerHas, kMaxInputs);
                w.put(frame);
                w.put(remoteUpTo);
                w.put(static_cast<int16_t>(std::clamp(lead, -1000, 1000)));
                w.put(hashFrame);
                w.put(hashes[hashFrame / kHashEvery % kHashes]);
                w.put(first);
                w.put(static_cast<uint8_t>(count));
                for (uint32_t f = first; f < first + count; ++f)
                    putInput(w, mine[f % kRing]);
            }
            ::sendto(udp, reinterpret_cast<const char *>(w.d.data()), static_cast<int>(w.d.size()), 0, reinterpret_cast<const sockaddr *>(&peer), sizeof peer);
            sent = Clock::now();
        }

        void listen()
        {
            std::array<uint8_t, 2048> b;
            while (!cancelled)
            {
                const bool some = wait(udp, false, 8);
                std::lock_guard lock(mutex);
                while (some)
                {
                    sockaddr_in a{};
                    socklen_t n = sizeof a;
                    const auto got = ::recvfrom(udp, reinterpret_cast<char *>(b.data()), static_cast<int>(b.size()), 0, reinterpret_cast<sockaddr *>(&a), &n);
                    if (got <= 0)
                        break;
                    if (same(a, peer))
                        receive(Reader{b.data(), static_cast<size_t>(got)});
                }
                if (gone)
                    continue;
                const auto now = Clock::now();
                if (now - heard > kSilence)
                    leave("The connection to the other player was lost.");
                else if (now - sent > milliseconds(16))
                    transmit(Kind::Input); // until the other has them all, and a sign of life while this game loads
            }
        }

        void receive(Reader r) // mutex held
        {
            const uint32_t magic = r.get<uint32_t>();
            const uint64_t theirs = r.get<uint64_t>();
            const Kind kind = r.get<Kind>();
            if (!r.ok || magic != kPlay || theirs != token)
                return;
            if (kind == Kind::Bye)
                return leave("The other player left.");
            if (kind != Kind::Input)
                return;
            const uint32_t theirFrame = r.get<uint32_t>(), has = r.get<uint32_t>();
            const int16_t theirLead = r.get<int16_t>();
            const uint32_t theirHashFrame = r.get<uint32_t>();
            const uint64_t theirHash = r.get<uint64_t>();
            const uint32_t first = r.get<uint32_t>(), count = r.get<uint8_t>();
            if (!r.ok || count > kMaxInputs || r.n != count * kInputBytes || has > mineUpTo)
                return;
            heard = Clock::now();
            peerHas = std::max(peerHas, has);
            if (theirFrame >= peerFrame)
            {
                peerFrame = theirFrame;
                peerLead = theirLead;
            }
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto input = getInput(r);
                if (first + i == remoteUpTo + 1 && remoteUpTo < frame + kRing / 2)
                    remote[++remoteUpTo % kRing] = input;
            }
            if (theirHashFrame && (peerHashes.empty() || peerHashes.back().first < theirHashFrame) && peerHashes.size() < kHashes)
                peerHashes.emplace_back(theirHashFrame, theirHash);
            compare();
            arrived.notify_all();
        }

        uint32_t comparedUpTo = 0;
        void compare() // mutex held
        {
            while (!peerHashes.empty() && peerHashes.front().first <= hashFrame)
            {
                const auto [f, h] = peerHashes.front();
                peerHashes.pop_front();
                if (f <= comparedUpTo || f % kHashEvery || f + kHashEvery * (kHashes - 1) <= hashFrame)
                    continue; // seen already, or no longer kept
                comparedUpTo = f;
                const uint64_t ours = hashes[f / kHashEvery % kHashes];
                if (ours == h)
                {
                    ++compared;
                    continue;
                }
                std::fprintf(stderr, "[shrek:net] the games differ at frame %u (here %016llx, there %016llx)\n", f,
                             static_cast<unsigned long long>(ours), static_cast<unsigned long long>(h));
                leave("The two games no longer match: online play has stopped. Start again from the launcher.");
            }
        }
    };

    Session::Session() : impl_(std::make_unique<Impl>()) {}
    Session::~Session() { end(); }

    void Session::host(const Setup &setup, uint16_t port)
    {
        end();
        impl_->setup = setup;
        impl_->isHost = true;
        impl_->start([this, port] { impl_->meetAsHost(port); });
    }
    void Session::join(const std::string &address, const Setup &setup)
    {
        end();
        impl_->setup = setup;
        impl_->isHost = false;
        impl_->start([this, address] { impl_->meetAsGuest(address); });
    }
    void Session::cancel() { end(); }
    Phase Session::phase() const { return impl_->phase; }
    std::string Session::message() const
    {
        std::lock_guard lock(impl_->textMutex);
        return impl_->message;
    }
    bool Session::hosting() const { return impl_->isHost; }
    uint32_t Session::delay() const { return impl_->delay; }
    bool Session::unlockAll() const { return impl_->setup.unlockAll; }
    std::string Session::card(size_t slot) const { return impl_->setup.cards[slot]; }

    void Session::begin(bozo::libs::PadInput *local, const uint8_t *memory, size_t bytes, std::function<void(const std::string &)> notify)
    {
        impl_->local = local;
        impl_->memory = memory;
        impl_->memoryBytes = bytes;
        impl_->notify = std::move(notify);
    }

    void Session::frameEnded(uint64_t frames)
    {
        Impl &s = *impl_;
        const uint32_t now = static_cast<uint32_t>(frames);
        bozo::libs::PadInputState input;
        if (s.local)
            s.local->read(now + s.delay, 0, input);
        uint64_t hash = 0;
        if (now % kHashEvery == 0 && s.memoryBytes >= kHashBytes)
            hash = bozo::hash::xxh64(s.memory + now / kHashEvery % (s.memoryBytes / kHashBytes) * kHashBytes, kHashBytes, now);
        bool hurrying = false;
        std::string tell;
        {
            std::unique_lock lock(s.mutex);
            s.frame = now;
            s.mine[(now + s.delay) % kRing] = input;
            s.mineUpTo = now + s.delay;
            if (now % kHashEvery == 0)
            {
                s.hashes[now / kHashEvery % kHashes] = hash;
                s.hashFrame = now;
                s.compare();
            }
            if (!s.gone)
            {
                s.lead = static_cast<int32_t>(now) - static_cast<int32_t>(s.peerFrame);
                s.transmit(Kind::Input);
                // Each PC keeps its own time. Both see the other late by the same trip, so the difference of the two leads
                // is how far apart they are: the one ahead gives a little back, or it would run into the other's missing
                // input frame after frame.
                hurrying = s.lead - s.peerLead > 1;
                const auto from = Clock::now();
                bool said = false;
                while (!s.gone && !s.stopping && s.remoteUpTo < now)
                {
                    s.arrived.wait_for(lock, milliseconds(50));
                    if (!said && Clock::now() - from > milliseconds(1500) && s.notify)
                    {
                        said = true;
                        s.notify("Waiting for the other player...");
                    }
                }
                if (const double took = std::chrono::duration<double>(Clock::now() - from).count(); took > 0.001)
                {
                    ++s.waits;
                    s.waited += took;
                }
            }
            if (s.gone && !s.told)
            {
                s.told = true;
                tell = s.goneWhy;
            }
        }
        if (!tell.empty())
        {
            std::fprintf(stderr, "[shrek:net] frame %u: %s\n", now, tell.c_str());
            if (s.notify)
                s.notify(tell);
        }
        if (hurrying)
            std::this_thread::sleep_for(milliseconds(1));
    }

    void Session::read(uint32_t frame, int player, bozo::libs::PadInputState &out)
    {
        out = {};
        if (player > 1)
            return;
        Impl &s = *impl_;
        std::lock_guard lock(s.mutex);
        if ((player == 0) == s.isHost)
            out = s.mine[frame % kRing];
        else if (frame <= s.remoteUpTo)
            out = s.remote[frame % kRing];
        out.connected = true;
    }

    void Session::rumble(int player, bool small, uint8_t large)
    {
        if (impl_->local && player == (impl_->isHost ? 0 : 1))
            impl_->local->rumble(0, small, large);
    }

    void Session::stop()
    {
        impl_->stopping = true;
        impl_->arrived.notify_all();
    }

    void Session::end()
    {
        Impl &s = *impl_;
        if (s.phase == Phase::Ready && s.udp != kNone)
        {
            std::lock_guard lock(s.mutex);
            if (!s.gone)
                for (int i = 0; i < 5; ++i)
                    s.transmit(Kind::Bye);
            if (s.frame)
                std::fprintf(stderr, "[shrek:net] ended at frame %u: %llu checksums agreed up to frame %u, waited %.2f s in %llu frames\n", s.frame,
                             static_cast<unsigned long long>(s.compared), s.comparedUpTo, s.waited, static_cast<unsigned long long>(s.waits));
        }
        s.finish();
    }
}
