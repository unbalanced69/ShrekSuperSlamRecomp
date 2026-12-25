// Online play (src/netplay.h). What arrives from the network is checked before it is used: sizes, counts, names and the
// names of the card files, which are written only under Setup::folder.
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
#include <cmath>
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
        constexpr uint32_t kAsk = 0x51465353u;  // "SSFQ": a Finder's question
        constexpr uint32_t kTell = 0x52465353u; // "SSFR": a lobby's answer
        constexpr uint32_t kProtocol = 2;
        constexpr uint32_t kMaxFiles = 1024, kMaxBytes = 16u << 20;
        constexpr uint32_t kMaxMessage = 2 * kMaxBytes + (1u << 20); // over the room's connection
        constexpr uint32_t kMinDelay = 2, kMaxDelay = 12; // frames
        constexpr size_t kInputBytes = 18;
        constexpr uint32_t kMaxInputs = 20;               // of one seat in one datagram (three seats: under 1.2 KB, whole through any VPN)
        constexpr size_t kMaxName = 24, kMaxChat = 200;   // bytes
        constexpr uint32_t kRing = 256;                   // inputs kept, by frame
        constexpr uint32_t kHashEvery = 15, kHashes = 64; // frames between checksums, how many are kept
        constexpr size_t kHashBytes = 1u << 20;           // of the memory, the next piece each time
        constexpr auto kSilence = milliseconds(10000);    // nothing heard for this long: the other is gone

        enum class Kind : uint8_t { Ping = 1, Pong, Input, Bye };
        // Over the room's connection.
        enum class Say : uint8_t { Hello = 1, Refused, Welcome, State, Chat, Ping, Kicked, Start, Ready, Go };

        struct Writer
        {
            std::vector<uint8_t> d;
            template <class T> void put(T v) { bytes(&v, sizeof v); }
            void bytes(const void *p, size_t n)
            {
                const uint8_t *b = static_cast<const uint8_t *>(p);
                d.insert(d.end(), b, b + n);
            }
            void text(const std::string &t)
            {
                const uint16_t n = static_cast<uint16_t>(std::min<size_t>(t.size(), 0xFFFF));
                put(n);
                bytes(t.data(), n);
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
            bool bytes(void *out, size_t count)
            {
                if (n < count)
                    return ok = false;
                std::memcpy(out, p, count);
                p += count;
                n -= count;
                return true;
            }
            // At most `most` bytes, made printable (names and chat from another PC).
            std::string text(size_t most)
            {
                const uint16_t count = get<uint16_t>();
                if (!ok || count > n || count > most)
                {
                    ok = false;
                    return {};
                }
                std::string t(reinterpret_cast<const char *>(p), count);
                p += count;
                n -= count;
                for (char &c : t)
                    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F)
                        c = ' ';
                return t;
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
        Address describe(uint32_t ip, const std::string &ipText, const std::string &adapter, int prefix)
        {
            std::string low = adapter;
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::string broadcast;
            if (prefix > 0 && prefix < 31)
            {
                in_addr b{};
                b.s_addr = htonl(ip | (0xFFFFFFFFu >> prefix));
                char t[INET_ADDRSTRLEN] = {};
                inet_ntop(AF_INET, &b, t, sizeof t);
                broadcast = t;
            }
            if (low.find("tailscale") != std::string::npos || (ip & 0xFFC00000u) == 0x64400000u)
                return {ipText, "Tailscale", "", true}; // a tailnet carries no broadcasts
            if (low.find("radmin") != std::string::npos || (ip >> 24) == 26u)
                return {ipText, "Radmin VPN", broadcast, true};
            return {ipText, adapter, broadcast, false};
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
                out.push_back(describe(ntohl(in.sin_addr.s_addr), text(in), name, u->OnLinkPrefixLength));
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
                int prefix = 0;
                if (a->ifa_netmask)
                    prefix = __builtin_popcount(reinterpret_cast<const sockaddr_in *>(a->ifa_netmask)->sin_addr.s_addr);
                out.push_back(describe(ntohl(in.sin_addr.s_addr), text(in), a->ifa_name, prefix));
            }
        freeifaddrs(list);
#endif
        out.erase(std::remove_if(out.begin(), out.end(), [](const Address &a) { return a.ip.rfind("169.254.", 0) == 0; }), out.end());
        std::stable_sort(out.begin(), out.end(), [](const Address &a, const Address &b) { return a.vpn > b.vpn; });
        return out;
    }


    namespace
    {
        // A socket of this game's, not blocking. `port` 0: any. `shared`: several on this PC may take the port (each lobby
        // answers a Finder on kFindPort).
        Socket openSocket(int type, uint16_t port, bool shared = false)
        {
            Handle s(::socket(AF_INET, type, 0));
            if (s.s == kNone)
                throw Failure("This PC's network could not be used.");
            unblock(s.s);
            const int on = 1;
            if (type == SOCK_STREAM)
                setsockopt(s.s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&on), sizeof on);
            else
            {
                setsockopt(s.s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char *>(&on), sizeof on);
#ifdef _WIN32
                // Windows otherwise fails the next read when a datagram was refused (the other PC not listening yet).
                DWORD off = 0, got = 0;
                WSAIoctl(s.s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
#endif
            }
#ifndef _WIN32
            if (type == SOCK_STREAM && port)
                setsockopt(s.s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#endif
            if (shared)
                setsockopt(s.s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&on), sizeof on);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(port);
            // SHREK_NET_BIND=address: the host listens there only (127.0.0.1 for copies on one PC: no firewall question).
            if (const char *only = std::getenv("SHREK_NET_BIND"); port && !shared && only && *only)
                inet_pton(AF_INET, only, &a.sin_addr);
            if (port && ::bind(s.s, reinterpret_cast<const sockaddr *>(&a), sizeof a) != 0)
                throw Failure("Port " + std::to_string(port) + " is in use: is another lobby open on this PC?");
            return s.release();
        }

        // Until any of `sockets` has something to read, or `ms`.
        void waitAny(const std::vector<Socket> &sockets, int ms)
        {
            fd_set set;
            FD_ZERO(&set);
            Socket top = 0;
            for (Socket s : sockets)
                if (s != kNone)
                {
                    FD_SET(s, &set);
                    top = std::max(top, s);
                }
            timeval t{};
            t.tv_sec = ms / 1000;
            t.tv_usec = (ms % 1000) * 1000;
            if (select(static_cast<int>(top + 1), &set, nullptr, nullptr, &t) < 0)
                std::this_thread::sleep_for(milliseconds(ms));
        }

        uint64_t random64()
        {
            std::random_device random;
            return uint64_t(random()) << 32 | random();
        }

        // "ip", "ip:port" or "name:port" as an address (getaddrinfo: a name may take a moment). `shown`: the address part.
        bool resolve(std::string address, uint16_t port, sockaddr_in &out, std::string &shown)
        {
            while (!address.empty() && std::isspace(static_cast<unsigned char>(address.back())))
                address.pop_back();
            while (!address.empty() && std::isspace(static_cast<unsigned char>(address.front())))
                address.erase(address.begin());
            if (const size_t colon = address.find(':'); colon != std::string::npos)
            {
                port = static_cast<uint16_t>(std::strtoul(address.c_str() + colon + 1, nullptr, 10));
                address.resize(colon);
            }
            shown = address;
            if (address.empty() || port == 0)
                return false;
            addrinfo hints{}, *list = nullptr;
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(address.c_str(), nullptr, &hints, &list) != 0 || !list)
                return false;
            std::memcpy(&out, list->ai_addr, sizeof out);
            freeaddrinfo(list);
            out.sin_port = htons(port);
            return true;
        }

        // One end of the room's connection: whole messages ([u32 size][Say][...]) in and out, never blocking.
        struct Conn
        {
            Socket s = kNone;
            std::vector<uint8_t> in, out;
            bool lost = false;

            explicit Conn(Socket v) : s(v) {}
            Conn(const Conn &) = delete;
            Conn &operator=(const Conn &) = delete;
            ~Conn()
            {
                if (s != kNone)
                    closeSocket(s);
            }
            void send(Say what, const Writer &w = {})
            {
                const uint32_t size = static_cast<uint32_t>(w.d.size() + 1);
                const uint8_t *b = reinterpret_cast<const uint8_t *>(&size);
                out.insert(out.end(), b, b + 4);
                out.push_back(static_cast<uint8_t>(what));
                out.insert(out.end(), w.d.begin(), w.d.end());
                flush();
            }
            void flush()
            {
                size_t at = 0;
                while (at < out.size() && !lost)
                {
                    const int part = static_cast<int>(std::min<size_t>(out.size() - at, 65536));
                    const auto n = ::send(s, reinterpret_cast<const char *>(out.data() + at), part, kSendFlags);
                    if (n > 0)
                        at += static_cast<size_t>(n);
                    else if (n < 0 && pending())
                        break;
                    else
                        lost = true;
                }
                out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(at));
            }
            // The next whole message, once it has all come.
            bool next(Say &what, std::vector<uint8_t> &body)
            {
                flush();
                std::array<char, 65536> b;
                while (!lost && in.size() <= kMaxMessage + 5)
                {
                    const auto n = ::recv(s, b.data(), static_cast<int>(b.size()), 0);
                    if (n > 0)
                        in.insert(in.end(), b.data(), b.data() + n);
                    else if (n < 0 && pending())
                        break;
                    else
                        lost = true;
                }
                if (in.size() < 4)
                    return false;
                uint32_t size = 0;
                std::memcpy(&size, in.data(), 4);
                if (size == 0 || size > kMaxMessage)
                {
                    lost = true;
                    return false;
                }
                if (in.size() < 4 + size)
                    return false;
                what = static_cast<Say>(in[4]);
                body.assign(in.begin() + 5, in.begin() + 4 + size);
                in.erase(in.begin(), in.begin() + 4 + size);
                return true;
            }
        };

        void putCards(Writer &w, const std::array<std::vector<CardFile>, 2> &cards, const std::array<bool, 2> &inserted)
        {
            for (bool i : inserted)
                w.put<uint8_t>(i);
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
        }

        std::string seatName(const std::array<std::string, kSeats> &names, int seat)
        {
            if (seat < 0 || seat >= kSeats)
                return "Someone";
            return names[seat].empty() ? "Player " + std::to_string(seat + 1) : names[seat];
        }

        std::string cleanName(std::string n)
        {
            for (char &c : n)
                if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F)
                    c = ' ';
            if (n.size() > kMaxName)
                n.resize(kMaxName);
            while (!n.empty() && n.back() == ' ')
                n.pop_back();
            while (!n.empty() && n.front() == ' ')
                n.erase(n.begin());
            return n.empty() ? "Player" : n;
        }
    }

    int Room::seated() const
    {
        return static_cast<int>(std::count_if(seats.begin(), seats.end(), [](const Seat &s) { return s.state != Seat::State::Open; }));
    }

    // ---- Finding lobbies ----

    struct Finder::Impl
    {
        Socket s = kNone;
        struct Seen
        {
            Lobby lobby;
            uint64_t id = 0;
            Clock::time_point at;
        };
        std::vector<Seen> seen;
        std::deque<std::pair<uint64_t, Clock::time_point>> asked; // question, when
        Clock::time_point askedAt{};
    };

    Finder::Finder() : impl_(std::make_unique<Impl>())
    {
        startup();
        try
        {
            impl_->s = openSocket(SOCK_DGRAM, 0);
        }
        catch (const Failure &)
        {
        }
    }
    Finder::~Finder()
    {
        if (impl_->s != kNone)
            closeSocket(impl_->s);
    }

    void Finder::refresh(const std::vector<std::string> &also)
    {
        Impl &f = *impl_;
        if (f.s == kNone)
            return;
        const auto now = Clock::now();
        f.askedAt = now;
        const uint64_t question = random64();
        f.asked.emplace_back(question, now);
        while (f.asked.size() > 8)
            f.asked.pop_front();
        // A lobby that stopped answering has closed.
        f.seen.erase(std::remove_if(f.seen.begin(), f.seen.end(), [&](const Impl::Seen &s) { return now - s.at > std::chrono::seconds(7); }),
                     f.seen.end());
        std::vector<sockaddr_in> to;
        const auto add = [&](const std::string &where) {
            sockaddr_in a{};
            std::string shown;
            if (!resolve(where, kFindPort, a, shown))
                return;
            a.sin_port = htons(kFindPort); // lobbies answer there, whatever port they play on
            if (std::none_of(to.begin(), to.end(), [&](const sockaddr_in &b) { return a.sin_addr.s_addr == b.sin_addr.s_addr; }))
                to.push_back(a);
        };
        add("255.255.255.255");
        add("127.0.0.1");
        for (const Address &a : addresses())
            if (!a.broadcast.empty())
                add(a.broadcast);
        for (const std::string &a : also)
            add(a);
        Writer w;
        w.put(kAsk);
        w.put(question);
        for (const sockaddr_in &a : to)
            ::sendto(f.s, reinterpret_cast<const char *>(w.d.data()), static_cast<int>(w.d.size()), 0, reinterpret_cast<const sockaddr *>(&a), sizeof a);
    }

    void Finder::poll()
    {
        Impl &f = *impl_;
        if (f.s == kNone)
            return;
        std::array<uint8_t, 512> b;
        for (;;)
        {
            sockaddr_in from{};
            socklen_t n = sizeof from;
            const auto got = ::recvfrom(f.s, reinterpret_cast<char *>(b.data()), static_cast<int>(b.size()), 0, reinterpret_cast<sockaddr *>(&from), &n);
            if (got <= 0)
                return;
            Reader r{b.data(), static_cast<size_t>(got)};
            if (r.get<uint32_t>() != kTell)
                continue;
            const uint64_t question = r.get<uint64_t>();
            const uint32_t protocol = r.get<uint32_t>();
            char build[40] = {};
            r.bytes(build, sizeof build);
            const uint64_t id = r.get<uint64_t>();
            const uint16_t port = r.get<uint16_t>();
            const uint8_t players = r.get<uint8_t>(), most = r.get<uint8_t>(), flags = r.get<uint8_t>();
            Lobby l;
            l.name = r.text(64);
            l.host = r.text(kMaxName);
            const auto asked = std::find_if(f.asked.begin(), f.asked.end(), [&](const auto &q) { return q.first == question; });
            if (!r.ok || asked == f.asked.end() || most > kSeats || players > most)
                continue;
            l.address = text(from) + ":" + std::to_string(port);
            l.players = players;
            l.maxPlayers = most;
            l.password = flags & 1;
            l.open = !(flags & 2) && players < most;
            l.sameBuild = protocol == kProtocol && std::memcmp(build, SHREK_BUILD_ID, 40) == 0;
            l.ping = static_cast<int>(std::chrono::duration_cast<milliseconds>(Clock::now() - asked->second).count());
            const auto known = std::find_if(f.seen.begin(), f.seen.end(), [&](const Impl::Seen &s) { return s.id == id; });
            if (known == f.seen.end())
                f.seen.push_back({l, id, Clock::now()});
            else
            {
                // The same lobby by two ways (this PC's own, a LAN and a VPN): the nearest.
                if (known->at < f.askedAt || l.ping <= known->lobby.ping)
                    known->lobby = l;
                known->at = Clock::now();
            }
        }
    }

    std::vector<Lobby> Finder::lobbies() const
    {
        std::vector<Lobby> out;
        for (const Impl::Seen &s : impl_->seen)
            out.push_back(s.lobby);
        std::stable_sort(out.begin(), out.end(), [](const Lobby &a, const Lobby &b) { return a.ping < b.ping; });
        return out;
    }
    bool Finder::asking() const { return Clock::now() - impl_->askedAt < std::chrono::seconds(1); }

    // ---- The session ----

    struct Session::Impl
    {
        mutable std::mutex textMutex; // message, room, orders
        std::string message;
        Room room;
        struct Order
        {
            enum class What { Chat, Kick, Move, Start } what;
            int a = 0, b = 0;
            std::string text;
        };
        std::vector<Order> orders;
        std::atomic<Phase> phase{Phase::Idle};
        std::atomic<bool> cancelled{false};
        std::thread worker;
        Setup setup;
        LobbySetup lobby;
        bool isHost = false;
        uint32_t delay = kMinDelay;
        int mySeat = 0;
        uint8_t used = 0; // the match's seats, a bit each
        std::array<std::string, kSeats> names;

        // The match.
        Socket udp = kNone;
        uint64_t token = 0;
        std::atomic<bool> stopping{false};
        std::mutex mutex; // everything below
        std::condition_variable arrived;
        struct Peer // a PC this one exchanges inputs with: the host's guests, a guest's host
        {
            int seat = 0;
            sockaddr_in addr{};
            std::array<uint32_t, kSeats> has{}; // the last input of each seat it has
            uint32_t frame = 0;
            int32_t lead = 0; // its frames ahead of the last one it heard from here
            Clock::time_point heard{}, sent{};
            std::deque<std::pair<uint32_t, uint64_t>> hashes;
            uint32_t comparedUpTo = 0;
        };
        std::vector<Peer> peers;
        std::array<std::array<bozo::libs::PadInputState, kRing>, kSeats> inputs{}; // by seat, by frame
        std::array<uint32_t, kSeats> upTo{}; // the last frame with an input (the first `delay` frames have nothing pressed)
        uint32_t frame = 0;
        std::array<uint64_t, kHashes> hashes{};
        uint32_t hashFrame = 0;
        bool gone = false, told = false, fresh = false;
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
        void line(const std::string &from, const std::string &text) // textMutex held
        {
            room.chat.push_back({from, text});
            ++room.chatCount;
            if (room.chat.size() > 200)
                room.chat.erase(room.chat.begin());
        }

        void start(std::function<void()> meet)
        {
            cancelled = stopping = false;
            gone = told = fresh = false;
            frame = hashFrame = 0;
            waits = compared = 0;
            waited = 0;
            token = 0;
            mySeat = 0;
            hashes.fill(0);
            for (auto &seat : inputs)
                seat.fill({});
            upTo.fill(0);
            peers.clear();
            names = {};
            used = 0;
            {
                std::lock_guard lock(textMutex);
                message.clear();
                room = {};
                orders.clear();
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
                    for (int s = 0; s < kSeats; ++s)
                        upTo[s] = delay;
                    for (Peer &p : peers)
                    {
                        p.has.fill(delay);
                        p.heard = Clock::now();
                    }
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

        std::vector<Order> takeOrders()
        {
            std::lock_guard lock(textMutex);
            return std::exchange(orders, {});
        }

        static constexpr const char *kOtherBuild = "The other PC has a different version of the game: everyone needs the same one.";

        static void hello(Writer &w)
        {
            w.put(kMeet);
            w.put(kProtocol);
            w.bytes(SHREK_BUILD_ID, 40);
        }
        // False: not this game at all. `sameBuild`: the same version of it.
        static bool helloFrom(Reader &r, bool &sameBuild)
        {
            if (r.get<uint32_t>() != kMeet)
                return false;
            const uint32_t protocol = r.get<uint32_t>();
            char id[40] = {};
            r.bytes(id, sizeof id);
            sameBuild = protocol == kProtocol && std::memcmp(id, SHREK_BUILD_ID, 40) == 0;
            return r.ok;
        }

        // ---- The host's room ----

        struct Guest
        {
            std::unique_ptr<Conn> conn;
            int seat = -1; // -1: not let in yet
            std::string name;
            uint64_t udpToken = 0;
            sockaddr_in udp{}; // learnt from its pings
            int ping = -1;
            bool ready = false, drop = false;
            Clock::time_point until;
        };

        void hostRoom()
        {
            const int most = std::clamp(lobby.players, 2, kSeats);
            Handle listener(openSocket(SOCK_STREAM, lobby.port));
            Handle datagrams(openSocket(SOCK_DGRAM, lobby.port));
            Socket finding = kNone;
            try
            {
                finding = openSocket(SOCK_DGRAM, kFindPort, true);
            }
            catch (const Failure &)
            {
                std::fprintf(stderr, "[shrek:net] port %u is taken: this lobby is not listed, but it can be joined by address\n", kFindPort);
            }
            Handle findHandle(finding);
            if (::listen(listener.s, 8) != 0)
                throw Failure("This PC could not open a lobby.");
            const uint64_t id = random64();
            const std::string me = cleanName(setup.name);
            int hostSeat = 0;
            std::vector<Guest> guests;
            bool starting = false, dirty = true;
            Clock::time_point startUntil{}, stateAt{};
            std::array<std::vector<CardFile>, 2> cards;
            std::array<bool, 2> inserted{};
            for (uint8_t i = 0; i < 2; ++i)
                if ((inserted[i] = setup.cards[i] != "none"))
                    cards[i] = readCard(i, setup.cards[i]);
            say("Lobby open. Waiting for players...");
            phase = Phase::InRoom;

            const auto taken = [&](int seat) {
                return seat == hostSeat || std::any_of(guests.begin(), guests.end(), [&](const Guest &g) { return g.seat == seat; });
            };
            const auto seated = [&] {
                return 1 + static_cast<int>(std::count_if(guests.begin(), guests.end(), [](const Guest &g) { return g.seat >= 0; }));
            };
            const auto everyone = [&](const std::string &from, const std::string &text) {
                {
                    std::lock_guard lock(textMutex);
                    line(from, text);
                }
                Writer w;
                w.text(from);
                w.text(text);
                for (Guest &g : guests)
                    if (g.seat >= 0)
                        g.conn->send(Say::Chat, w);
            };
            const auto stopStarting = [&](const std::string &why) {
                starting = false;
                for (Guest &g : guests)
                    g.ready = false;
                everyone("", why);
                dirty = true;
            };
            const auto stateOf = [&](int seat) {
                Seat out;
                if (seat == hostSeat)
                {
                    out.state = Seat::State::Host;
                    out.name = me;
                }
                for (const Guest &g : guests)
                    if (g.seat == seat)
                    {
                        out.name = g.name;
                        out.ping = g.ping;
                        out.state = starting && g.ready                  ? Seat::State::Ready
                                    : g.udp.sin_port != 0 && g.ping >= 0 ? Seat::State::Joined
                                                                         : Seat::State::Joining;
                    }
                return out;
            };
            const auto publish = [&] {
                Room r;
                r.name = lobby.name;
                r.maxPlayers = most;
                r.unlockAll = setup.unlockAll;
                r.starting = starting;
                for (int s = 0; s < kSeats; ++s)
                    r.seats[s] = stateOf(s);
                Writer w;
                w.text(r.name);
                w.put<uint8_t>(static_cast<uint8_t>(most));
                w.put<uint8_t>(r.unlockAll);
                w.put<uint8_t>(r.starting);
                for (const Seat &s : r.seats)
                {
                    w.put(static_cast<uint8_t>(s.state));
                    w.text(s.name);
                    w.put(static_cast<int16_t>(std::clamp(s.ping, -1, 9999)));
                }
                for (Guest &g : guests)
                    if (g.seat >= 0)
                    {
                        Writer each = w;
                        each.put<uint8_t>(static_cast<uint8_t>(g.seat));
                        g.conn->send(Say::State, each);
                    }
                std::lock_guard lock(textMutex);
                r.chat = std::move(room.chat);
                r.chatCount = room.chatCount;
                r.hosting = true;
                r.mySeat = hostSeat;
                room = std::move(r);
            };
            const auto remove = [&](size_t i, const std::string &why) {
                const bool wasIn = guests[i].seat >= 0;
                const std::string name = guests[i].name;
                guests.erase(guests.begin() + static_cast<std::ptrdiff_t>(i));
                if (wasIn)
                {
                    everyone("", name + " " + why);
                    if (starting)
                        stopStarting("The match did not start: " + name + " is gone.");
                    dirty = true;
                }
            };

            for (;;)
            {
                if (cancelled)
                    throw Stopped{}; // the connections close: the guests are told
                std::vector<Socket> watch{listener.s, datagrams.s, finding};
                for (const Guest &g : guests)
                    watch.push_back(g.conn->s);
                waitAny(watch, 10);
                const auto now = Clock::now();

                // Someone connects.
                for (;;)
                {
                    sockaddr_in from{};
                    socklen_t n = sizeof from;
                    const Socket c = ::accept(listener.s, reinterpret_cast<sockaddr *>(&from), &n);
                    if (c == kNone)
                        break;
                    unblock(c);
                    const int on = 1;
                    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&on), sizeof on);
                    if (guests.size() >= 12)
                    {
                        closeSocket(c);
                        continue;
                    }
                    Guest g;
                    g.conn = std::make_unique<Conn>(c);
                    g.until = now + std::chrono::seconds(5); // something else that connected does not keep a place
                    guests.push_back(std::move(g));
                }

                // The guests' pings (their way here for the match), a Finder's question.
                std::array<uint8_t, 512> b;
                for (;;)
                {
                    sockaddr_in a{};
                    socklen_t n = sizeof a;
                    const auto got = ::recvfrom(datagrams.s, reinterpret_cast<char *>(b.data()), static_cast<int>(b.size()), 0, reinterpret_cast<sockaddr *>(&a), &n);
                    if (got <= 0)
                        break;
                    Reader r{b.data(), static_cast<size_t>(got)};
                    const uint32_t magic = r.get<uint32_t>();
                    const uint64_t theirs = r.get<uint64_t>();
                    const Kind kind = r.get<Kind>();
                    if (!r.ok || magic != kPlay || kind != Kind::Ping)
                        continue;
                    for (Guest &g : guests)
                        if (g.seat >= 0 && g.udpToken == theirs)
                        {
                            if (g.udp.sin_port == 0)
                                dirty = true;
                            g.udp = a;
                            b[12] = static_cast<uint8_t>(Kind::Pong);
                            ::sendto(datagrams.s, reinterpret_cast<const char *>(b.data()), static_cast<int>(got), 0, reinterpret_cast<const sockaddr *>(&a), sizeof a);
                        }
                }
                while (finding != kNone)
                {
                    sockaddr_in a{};
                    socklen_t n = sizeof a;
                    const auto got = ::recvfrom(finding, reinterpret_cast<char *>(b.data()), static_cast<int>(b.size()), 0, reinterpret_cast<sockaddr *>(&a), &n);
                    if (got <= 0)
                        break;
                    Reader r{b.data(), static_cast<size_t>(got)};
                    const uint32_t magic = r.get<uint32_t>();
                    const uint64_t question = r.get<uint64_t>();
                    if (!r.ok || magic != kAsk)
                        continue;
                    Writer w;
                    w.put(kTell);
                    w.put(question);
                    w.put(kProtocol);
                    w.bytes(SHREK_BUILD_ID, 40);
                    w.put(id);
                    w.put(lobby.port);
                    w.put(static_cast<uint8_t>(seated()));
                    w.put(static_cast<uint8_t>(most));
                    w.put(static_cast<uint8_t>((lobby.password.empty() ? 0 : 1) | (starting ? 2 : 0)));
                    w.text(lobby.name);
                    w.text(me);
                    ::sendto(finding, reinterpret_cast<const char *>(w.d.data()), static_cast<int>(w.d.size()), 0, reinterpret_cast<const sockaddr *>(&a), sizeof a);
                }

                // What each guest says.
                for (Guest &g : guests)
                {
                    Say what;
                    std::vector<uint8_t> body;
                    while (!g.drop && g.conn->next(what, body))
                    {
                        Reader r{body.data(), body.size()};
                        if (g.seat < 0)
                        {
                            bool sameBuild = false;
                            if (what != Say::Hello || !helloFrom(r, sameBuild))
                            {
                                g.drop = true; // not this game
                                break;
                            }
                            const std::string name = cleanName(r.text(kMaxName)), password = r.text(64);
                            Writer w;
                            hello(w);
                            g.conn->send(Say::Hello, w);
                            std::string refused;
                            if (!r.ok || !sameBuild)
                                refused = kOtherBuild;
                            else if (starting)
                                refused = "The lobby's match is starting.";
                            else if (password != lobby.password)
                                refused = password.empty() ? "This lobby needs a password." : "Wrong password.";
                            else if (seated() >= most)
                                refused = "The lobby is full.";
                            if (!refused.empty())
                            {
                                Writer no;
                                no.text(refused);
                                g.conn->send(Say::Refused, no);
                                g.drop = true;
                                break;
                            }
                            for (int s = 0; s < most; ++s)
                                if (!taken(s))
                                {
                                    g.seat = s;
                                    break;
                                }
                            g.name = name;
                            g.udpToken = random64();
                            Writer yes;
                            yes.put(g.udpToken);
                            g.conn->send(Say::Welcome, yes);
                            {
                                // What was said before: the room's last lines.
                                std::lock_guard lock(textMutex);
                                for (size_t l = room.chat.size() > 30 ? room.chat.size() - 30 : 0; l < room.chat.size(); ++l)
                                {
                                    Writer said;
                                    said.text(room.chat[l].from);
                                    said.text(room.chat[l].text);
                                    g.conn->send(Say::Chat, said);
                                }
                            }
                            everyone("", name + " joined.");
                            dirty = true;
                            continue;
                        }
                        if (what == Say::Chat)
                        {
                            const std::string text = r.text(kMaxChat);
                            if (r.ok && !text.empty())
                                everyone(g.name, text);
                        }
                        else if (what == Say::Ping)
                        {
                            const int16_t ping = r.get<int16_t>();
                            if (r.ok)
                            {
                                if ((ping >= 0) != (g.ping >= 0))
                                    dirty = true;
                                g.ping = std::clamp<int>(ping, -1, 9999);
                            }
                        }
                        else if (what == Say::Ready && starting)
                        {
                            g.ready = true;
                            dirty = true;
                        }
                    }
                }
                for (size_t i = guests.size(); i-- > 0;)
                {
                    Guest &g = guests[i];
                    if (g.drop)
                    {
                        g.conn->flush(); // the refusal, if it fits
                        guests.erase(guests.begin() + static_cast<std::ptrdiff_t>(i));
                    }
                    else if (g.conn->lost)
                        remove(i, "left.");
                    else if (g.seat < 0 && now > g.until)
                        guests.erase(guests.begin() + static_cast<std::ptrdiff_t>(i));
                }

                // What the host does in the launcher.
                for (const Order &o : takeOrders())
                    switch (o.what)
                    {
                    case Order::What::Chat:
                        everyone(me, o.text);
                        break;
                    case Order::What::Kick:
                        for (size_t i = 0; i < guests.size(); ++i)
                            if (guests[i].seat == o.a && o.a >= 0)
                            {
                                guests[i].conn->send(Say::Kicked);
                                guests[i].conn->flush();
                                remove(i, "was removed from the lobby.");
                                break;
                            }
                        break;
                    case Order::What::Move:
                    {
                        if (starting || o.a == o.b || o.a < 0 || o.b < 0 || o.a >= most || o.b >= most)
                            break;
                        int *from = o.a == hostSeat ? &hostSeat : nullptr, *to = o.b == hostSeat ? &hostSeat : nullptr;
                        for (Guest &g : guests)
                        {
                            if (g.seat == o.a)
                                from = &g.seat;
                            else if (g.seat == o.b)
                                to = &g.seat;
                        }
                        if (from)
                            *from = o.b;
                        if (to)
                            *to = o.a;
                        dirty = true;
                        break;
                    }
                    case Order::What::Start:
                    {
                        if (starting || seated() < 2)
                            break;
                        // A guest's input goes to the host, then on to the others: the two farthest guests' ways added.
                        std::vector<int> pings;
                        for (const Guest &g : guests)
                            if (g.seat >= 0)
                                pings.push_back(std::max(g.ping, 0));
                        std::sort(pings.rbegin(), pings.rend());
                        const double oneWay = (pings[0] + (pings.size() > 1 ? pings[1] : 0)) / 2.0;
                        delay = setup.delay ? setup.delay : static_cast<uint32_t>(oneWay / (1000.0 / 60.0)) + 2u;
                        delay = std::clamp(delay, kMinDelay, kMaxDelay);
                        token = random64();
                        names = {};
                        names[hostSeat] = me;
                        used = static_cast<uint8_t>(1u << hostSeat);
                        for (const Guest &g : guests)
                            if (g.seat >= 0)
                            {
                                names[g.seat] = g.name;
                                used |= static_cast<uint8_t>(1u << g.seat);
                            }
                        Writer w;
                        w.put(token);
                        w.put(delay);
                        w.put(static_cast<uint8_t>(hostSeat));
                        w.put(used);
                        for (const std::string &n : names)
                            w.text(n);
                        w.put<uint8_t>(setup.unlockAll);
                        putCards(w, cards, inserted);
                        for (Guest &g : guests)
                            if (g.seat >= 0)
                            {
                                Writer each = w;
                                each.put(static_cast<uint8_t>(g.seat));
                                g.conn->send(Say::Start, each);
                            }
                        starting = true;
                        startUntil = now + std::chrono::seconds(60);
                        everyone("", "Starting the match: input delay " + std::to_string(delay) + " frames.");
                        dirty = true;
                        break;
                    }
                    }

                if (starting)
                {
                    if (std::all_of(guests.begin(), guests.end(), [](const Guest &g) { return g.seat < 0 || g.ready; }))
                    {
                        for (Guest &g : guests)
                            if (g.seat >= 0)
                                g.conn->send(Say::Go);
                        for (const auto until = Clock::now() + std::chrono::seconds(2); Clock::now() < until;)
                        {
                            bool left = false;
                            for (Guest &g : guests)
                            {
                                g.conn->flush();
                                left = left || (!g.conn->out.empty() && !g.conn->lost);
                            }
                            if (!left)
                                break;
                            std::this_thread::sleep_for(milliseconds(5));
                        }
                        mySeat = hostSeat;
                        {
                            std::lock_guard lock(mutex);
                            for (const Guest &g : guests)
                                if (g.seat >= 0)
                                {
                                    Peer p;
                                    p.seat = g.seat;
                                    p.addr = g.udp;
                                    peers.push_back(p);
                                }
                            udp = datagrams.release();
                        }
                        publish();
                        say("The match begins: " + std::to_string(seated()) + " players, you are player " + std::to_string(hostSeat + 1) +
                            ", input delay " + std::to_string(delay) + " frames.");
                        return;
                    }
                    if (now > startUntil)
                        stopStarting("The match did not start: not everyone got ready in time.");
                }

                if (dirty || now - stateAt > std::chrono::seconds(1))
                {
                    publish();
                    dirty = false;
                    stateAt = now;
                }
            }
        }

        // ---- A guest's room ----

        void joinRoom(const std::string &address, const std::string &password)
        {
            sockaddr_in to{};
            std::string shown;
            const bool known = resolve(address, kPort, to, shown);
            if (shown.empty())
                throw Failure("Type the host's address first.");
            if (!known)
                throw Failure("There is no PC at \"" + shown + "\". Check the address with the host.");
            say("Connecting to " + shown + "...");
            Handle c(openSocket(SOCK_STREAM, 0));
            if (::connect(c.s, reinterpret_cast<const sockaddr *>(&to), sizeof to) != 0 && pending())
                for (const auto until = Clock::now() + std::chrono::seconds(10); !wait(c.s, true, 100) && Clock::now() < until;)
                    if (cancelled)
                        throw Stopped{};
            sockaddr_in there{};
            socklen_t n = sizeof there;
            if (::getpeername(c.s, reinterpret_cast<sockaddr *>(&there), &n) != 0)
                throw Failure("No answer from " + shown + ". Is the lobby open, are you both on the same network or VPN, and does "
                              "the host's firewall allow the game?");
            Conn conn(c.release());
            {
                Writer w;
                hello(w);
                w.text(cleanName(setup.name));
                w.text(password.substr(0, 64));
                conn.send(Say::Hello, w);
            }
            Handle datagrams(openSocket(SOCK_DGRAM, 0));
            bool answered = false, welcomed = false, warned = false;
            uint64_t udpToken = 0;
            uint32_t pingNumber = 0;
            std::deque<std::pair<uint32_t, Clock::time_point>> pinged;
            std::deque<double> trips;
            Clock::time_point pingAt{}, toldAt{}, welcomedAt{};
            const auto joinedAt = Clock::now();
            int hostSeat = 0;
            for (;;)
            {
                if (cancelled)
                    throw Stopped{};
                waitAny({conn.s, datagrams.s}, 10);
                const auto now = Clock::now();
                Say what;
                std::vector<uint8_t> body;
                while (conn.next(what, body))
                {
                    Reader r{body.data(), body.size()};
                    if (!answered)
                    {
                        bool sameBuild = false;
                        if (what != Say::Hello || !helloFrom(r, sameBuild))
                            throw Failure("That address answers, but it is not this game.");
                        if (!sameBuild)
                            throw Failure(kOtherBuild);
                        answered = true;
                        continue;
                    }
                    switch (what)
                    {
                    case Say::Refused:
                        throw Failure(r.text(200));
                    case Say::Welcome:
                        udpToken = r.get<uint64_t>();
                        welcomed = r.ok;
                        welcomedAt = now;
                        say("In the lobby.");
                        phase = Phase::InRoom;
                        break;
                    case Say::State:
                    {
                        Room got;
                        got.name = r.text(64);
                        got.maxPlayers = std::clamp<int>(r.get<uint8_t>(), 2, kSeats);
                        got.unlockAll = r.get<uint8_t>() != 0;
                        got.starting = r.get<uint8_t>() != 0;
                        for (int s = 0; s < kSeats; ++s)
                        {
                            Seat &seat = got.seats[s];
                            seat.state = static_cast<Seat::State>(std::min<uint8_t>(r.get<uint8_t>(), 4));
                            seat.name = r.text(kMaxName);
                            seat.ping = r.get<int16_t>();
                            if (seat.state == Seat::State::Host)
                                hostSeat = s;
                        }
                        got.mySeat = r.get<uint8_t>();
                        if (!r.ok || got.mySeat >= kSeats)
                            break;
                        std::lock_guard lock(textMutex);
                        got.chat = std::move(room.chat);
                        got.chatCount = room.chatCount;
                        room = std::move(got);
                        break;
                    }
                    case Say::Chat:
                    {
                        const std::string from = r.text(kMaxName), text = r.text(kMaxChat);
                        if (!r.ok)
                            break;
                        std::lock_guard lock(textMutex);
                        line(from, text);
                        break;
                    }
                    case Say::Kicked:
                        throw Failure("The host removed you from the lobby.");
                    case Say::Start:
                    {
                        token = r.get<uint64_t>();
                        delay = r.get<uint32_t>();
                        hostSeat = r.get<uint8_t>();
                        used = r.get<uint8_t>();
                        for (std::string &name : names)
                            name = r.text(kMaxName);
                        setup.unlockAll = r.get<uint8_t>() != 0;
                        const bool first = r.get<uint8_t>() != 0, second = r.get<uint8_t>() != 0;
                        say("Getting the host's memory card...");
                        receiveCards(r, {first, second});
                        mySeat = r.get<uint8_t>();
                        if (!r.ok || delay < kMinDelay || delay > kMaxDelay || hostSeat >= kSeats || mySeat >= kSeats || mySeat == hostSeat ||
                            !(used >> mySeat & 1) || !(used >> hostSeat & 1))
                            throw Failure("The host's message made no sense.");
                        conn.send(Say::Ready);
                        say("Ready. Waiting for the others...");
                        break;
                    }
                    case Say::Go:
                    {
                        if (!token)
                            break;
                        {
                            std::lock_guard lock(mutex);
                            Peer p;
                            p.seat = hostSeat;
                            p.addr = to;
                            peers.push_back(p);
                            udp = datagrams.release();
                        }
                        char text[160];
                        std::snprintf(text, sizeof text, "The match begins: you are player %d. Input delay: %u frames.", mySeat + 1, delay);
                        say(text);
                        return;
                    }
                    default:
                        break;
                    }
                }
                if (conn.lost)
                    throw Failure(welcomed ? "The host closed the lobby." : "The connection to " + shown + " was lost.");
                if (!welcomed && now - joinedAt > std::chrono::seconds(15))
                    throw Failure("No answer from " + shown + ".");
                if (!welcomed)
                    continue;

                for (const Order &o : takeOrders())
                    if (o.what == Order::What::Chat)
                    {
                        Writer w;
                        w.text(o.text);
                        conn.send(Say::Chat, w);
                    }

                // The way to the host over UDP, as the match will go: shown in the room, and the input delay's measure.
                if (now - pingAt > milliseconds(250))
                {
                    pingAt = now;
                    Writer w;
                    w.put(kPlay);
                    w.put(udpToken);
                    w.put(Kind::Ping);
                    w.put(++pingNumber);
                    ::sendto(datagrams.s, reinterpret_cast<const char *>(w.d.data()), static_cast<int>(w.d.size()), 0, reinterpret_cast<const sockaddr *>(&to), sizeof to);
                    pinged.emplace_back(pingNumber, now);
                    while (pinged.size() > 16)
                        pinged.pop_front();
                }
                std::array<uint8_t, 64> b;
                for (;;)
                {
                    const auto got = ::recv(datagrams.s, reinterpret_cast<char *>(b.data()), static_cast<int>(b.size()), 0);
                    if (got <= 0)
                        break;
                    Reader r{b.data(), static_cast<size_t>(got)};
                    const uint32_t magic = r.get<uint32_t>();
                    const uint64_t theirs = r.get<uint64_t>();
                    const Kind kind = r.get<Kind>();
                    const uint32_t number = r.get<uint32_t>();
                    const auto sent = std::find_if(pinged.begin(), pinged.end(), [&](const auto &p) { return p.first == number; });
                    if (!r.ok || magic != kPlay || theirs != udpToken || kind != Kind::Pong || sent == pinged.end())
                        continue;
                    trips.push_back(std::chrono::duration<double, std::milli>(Clock::now() - sent->second).count());
                    pinged.erase(sent);
                    while (trips.size() > 12)
                        trips.pop_front();
                }
                if (now - toldAt > std::chrono::seconds(1))
                {
                    toldAt = now;
                    int ping = -1;
                    if (!trips.empty())
                    {
                        std::vector<double> sorted(trips.begin(), trips.end());
                        std::sort(sorted.begin(), sorted.end());
                        ping = static_cast<int>(std::ceil(sorted[sorted.size() * 3 / 4])); // most are this fast
                    }
                    else if (!warned && now - welcomedAt > std::chrono::seconds(6))
                    {
                        warned = true;
                        say("The game's messages (UDP port " + std::to_string(ntohs(to.sin_port)) +
                            ") do not reach the host: its firewall has to allow the game.");
                    }
                    Writer w;
                    w.put(static_cast<int16_t>(ping));
                    conn.send(Say::Ping, w);
                }
            }
        }

        void receiveCards(Reader &r, const std::array<bool, 2> &inserted)
        {
            if (setup.folder.empty())
                throw Failure("There is no folder for the host's memory card.");
            std::error_code ec;
            for (size_t i = 0; i < 2; ++i)
            {
                const fs::path card = fs::path(setup.folder) / ("card" + std::to_string(i + 1)); // the last match's copy
                fs::remove_all(card, ec);
                setup.cards[i] = inserted[i] ? card.string() : "none";
                if (!inserted[i])
                    continue;
                fs::create_directories(card, ec);
                if (!fs::is_empty(card, ec) || ec)
                    throw Failure("Could not make " + card.string());
            }
            const uint32_t count = r.get<uint32_t>();
            if (!r.ok || count > kMaxFiles)
                throw Failure("The host's memory card has too many files.");
            uint32_t total = 0;
            std::vector<fs::path> made;
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint8_t slot = r.get<uint8_t>(), directory = r.get<uint8_t>(), length = r.get<uint8_t>();
                std::string path(length, '\0');
                r.bytes(path.data(), length);
                const uint32_t bytes = r.get<uint32_t>();
                if (!r.ok || slot > 1 || !inserted[slot] || directory > 1 || !goodPath(path) || bytes > kMaxBytes - total ||
                    (directory && bytes) || bytes > r.n)
                    throw Failure("The host's memory card could not be read.");
                total += bytes;
                const fs::path at = fs::path(setup.cards[slot]) / path; // plain ASCII (goodPath)
                if (directory)
                    fs::create_directories(at, ec);
                else
                {
                    fs::create_directories(at.parent_path(), ec);
                    std::ofstream out(at, std::ios::binary | std::ios::trunc);
                    out.write(reinterpret_cast<const char *>(r.p), static_cast<std::streamsize>(bytes));
                    if (!out)
                        throw Failure("Could not write " + at.string());
                }
                r.p += bytes;
                r.n -= bytes;
                made.push_back(at);
            }
            for (size_t i = 0; i < made.size(); ++i)
                setCreationTime(made[i], 0x01D0000000000000ll + static_cast<int64_t>(i) * 10'000'000);
        }

        // ---- The match ----

        bool inMatch(int seat) const { return seat >= 0 && seat < kSeats && (used >> seat & 1); }

        void leave(const std::string &why, int seatGone) // mutex held
        {
            if (!gone)
            {
                goneWhy = why;
                for (Peer &p : peers) // the others are told (a guest's go through the host)
                        if (p.seat != seatGone)
                            for (int i = 0; i < 3; ++i)
                                transmit(p, Kind::Bye, seatGone);
            }
            gone = true;
            arrived.notify_all();
        }

        void transmit(Peer &p, Kind kind, int seatGone = -1) // mutex held
        {
            Writer w;
            w.put(kPlay);
            w.put(token);
            w.put(kind);
            if (kind == Kind::Bye)
                w.put(static_cast<uint8_t>(seatGone < 0 ? 0xFF : seatGone));
            if (kind == Kind::Input)
            {
                w.put(frame);
                for (uint32_t u : upTo)
                    w.put(u);
                w.put(static_cast<int16_t>(std::clamp(static_cast<int32_t>(frame) - static_cast<int32_t>(p.frame), -1000, 1000)));
                w.put(hashFrame);
                w.put(hashes[hashFrame / kHashEvery % kHashes]);
                // A guest sends its own seat's inputs; the host every seat's but the guest's own.
                const size_t countAt = w.d.size();
                w.put<uint8_t>(0);
                uint8_t blocks = 0;
                for (int s = 0; s < kSeats; ++s)
                {
                    if (!inMatch(s) || s == p.seat || (!isHost && s != mySeat))
                        continue;
                    const uint32_t from = std::min(p.has[s], upTo[s]);
                    const uint32_t count = std::min(upTo[s] - from, kMaxInputs);
                    w.put(static_cast<uint8_t>(s));
                    w.put(from + 1);
                    w.put(static_cast<uint8_t>(count));
                    for (uint32_t f = from + 1; f <= from + count; ++f)
                        putInput(w, inputs[s][f % kRing]);
                    ++blocks;
                }
                w.d[countAt] = blocks;
            }
            ::sendto(udp, reinterpret_cast<const char *>(w.d.data()), static_cast<int>(w.d.size()), 0, reinterpret_cast<const sockaddr *>(&p.addr), sizeof p.addr);
            p.sent = Clock::now();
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
                    for (Peer &p : peers)
                        if (same(a, p.addr))
                            receive(p, Reader{b.data(), static_cast<size_t>(got)});
                }
                if (gone)
                    continue;
                const auto now = Clock::now();
                for (Peer &p : peers)
                    if (now - p.heard > kSilence)
                    {
                        leave(isHost ? "The connection to " + seatName(names, p.seat) + " was lost." : "The connection to the host was lost.", p.seat);
                        break;
                    }
                if (gone)
                    continue;
                // What came from one guest goes on to the others at once; to everyone until they have it all, and as a sign
                // of life while this game loads.
                for (Peer &p : peers)
                    if (fresh || now - p.sent > milliseconds(16))
                        transmit(p, Kind::Input);
                fresh = false;
            }
        }

        void receive(Peer &p, Reader r) // mutex held
        {
            const uint32_t magic = r.get<uint32_t>();
            const uint64_t theirs = r.get<uint64_t>();
            const Kind kind = r.get<Kind>();
            if (!r.ok || magic != kPlay || theirs != token)
                return;
            if (kind == Kind::Bye)
            {
                const uint8_t who = r.get<uint8_t>();
                if (isHost)
                    return leave(seatName(names, p.seat) + " left.", p.seat);
                if (who == 0xFF)
                    return leave("The games no longer match: online play has stopped. Start again from the launcher.", -1);
                return leave(who == p.seat ? "The host left." : seatName(names, who) + " left.", who);
            }
            if (kind != Kind::Input)
                return;
            const uint32_t theirFrame = r.get<uint32_t>();
            std::array<uint32_t, kSeats> has{};
            for (uint32_t &h : has)
                h = r.get<uint32_t>();
            const int16_t theirLead = r.get<int16_t>();
            const uint32_t theirHashFrame = r.get<uint32_t>();
            const uint64_t theirHash = r.get<uint64_t>();
            const uint8_t blocks = r.get<uint8_t>();
            if (!r.ok || blocks > kSeats)
                return;
            p.heard = Clock::now();
            for (int s = 0; s < kSeats; ++s)
                p.has[s] = std::max(p.has[s], std::min(has[s], upTo[s]));
            if (theirFrame >= p.frame)
            {
                p.frame = theirFrame;
                p.lead = theirLead;
            }
            for (uint8_t i = 0; i < blocks; ++i)
            {
                const uint8_t s = r.get<uint8_t>();
                const uint32_t first = r.get<uint32_t>();
                const uint8_t count = r.get<uint8_t>();
                if (!r.ok || count > kMaxInputs || r.n < count * kInputBytes || s >= kSeats)
                    return;
                const bool theirs = isHost ? s == p.seat : (s != mySeat && inMatch(s));
                for (uint8_t k = 0; k < count; ++k)
                {
                    const auto input = getInput(r);
                    if (theirs && first + k == upTo[s] + 1 && upTo[s] < frame + kRing / 2)
                    {
                        inputs[s][++upTo[s] % kRing] = input;
                        fresh = fresh || isHost;
                    }
                }
            }
            if (theirHashFrame && (p.hashes.empty() || p.hashes.back().first < theirHashFrame) && p.hashes.size() < kHashes)
                p.hashes.emplace_back(theirHashFrame, theirHash);
            compare(p);
            arrived.notify_all();
        }

        void compare(Peer &p) // mutex held
        {
            while (!p.hashes.empty() && p.hashes.front().first <= hashFrame)
            {
                const auto [f, h] = p.hashes.front();
                p.hashes.pop_front();
                if (f <= p.comparedUpTo || f % kHashEvery || f + kHashEvery * (kHashes - 1) <= hashFrame)
                    continue; // seen already, or no longer kept
                p.comparedUpTo = f;
                const uint64_t ours = hashes[f / kHashEvery % kHashes];
                if (ours == h)
                {
                    ++compared;
                    continue;
                }
                std::fprintf(stderr, "[shrek:net] the games differ at frame %u (here %016llx, %s's %016llx)\n", f,
                             static_cast<unsigned long long>(ours), seatName(names, p.seat).c_str(), static_cast<unsigned long long>(h));
                leave("The games no longer match: online play has stopped. Start again from the launcher.", -1);
                return;
            }
        }

        bool allArrived(uint32_t now) const // mutex held
        {
            for (int s = 0; s < kSeats; ++s)
                if (inMatch(s) && upTo[s] < now)
                    return false;
            return true;
        }
    };

    Session::Session() : impl_(std::make_unique<Impl>()) {}
    Session::~Session() { end(); }

    void Session::host(const Setup &setup, const LobbySetup &lobby)
    {
        end();
        impl_->setup = setup;
        impl_->lobby = lobby;
        impl_->lobby.name = impl_->lobby.name.substr(0, 64);
        if (impl_->lobby.name.empty())
            impl_->lobby.name = cleanName(setup.name) + "'s Lobby";
        impl_->isHost = true;
        impl_->start([this] { impl_->hostRoom(); });
    }
    void Session::join(const std::string &address, const std::string &password, const Setup &setup)
    {
        end();
        impl_->setup = setup;
        impl_->isHost = false;
        impl_->start([this, address, password] { impl_->joinRoom(address, password); });
    }
    void Session::cancel() { end(); }
    Phase Session::phase() const { return impl_->phase; }
    std::string Session::message() const
    {
        std::lock_guard lock(impl_->textMutex);
        return impl_->message;
    }

    Room Session::room() const
    {
        std::lock_guard lock(impl_->textMutex);
        return impl_->room;
    }
    void Session::chat(const std::string &text)
    {
        if (text.empty() || impl_->phase != Phase::InRoom)
            return;
        std::lock_guard lock(impl_->textMutex);
        impl_->orders.push_back({Impl::Order::What::Chat, 0, 0, text.substr(0, kMaxChat)});
    }
    void Session::kick(int seat)
    {
        std::lock_guard lock(impl_->textMutex);
        impl_->orders.push_back({Impl::Order::What::Kick, seat, 0, {}});
    }
    void Session::move(int from, int to)
    {
        std::lock_guard lock(impl_->textMutex);
        impl_->orders.push_back({Impl::Order::What::Move, from, to, {}});
    }
    bool Session::canStart(std::string &why) const
    {
        const Room r = room();
        if (!r.hosting || impl_->phase != Phase::InRoom)
            return why = "Only the host starts the match.", false;
        if (r.starting)
            return why = "Starting...", false;
        if (r.seated() < 2)
            return why = "Waiting for players to join.", false;
        for (const Seat &s : r.seats)
            if (s.state == Seat::State::Joining)
                return why = "Waiting for " + s.name + "'s connection.", false;
        return true;
    }
    void Session::start()
    {
        std::lock_guard lock(impl_->textMutex);
        impl_->orders.push_back({Impl::Order::What::Start, 0, 0, {}});
    }

    bool Session::hosting() const { return impl_->isHost; }
    int Session::seat() const { return impl_->mySeat; }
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

    double Session::frameEnded(uint64_t frames)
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
            s.inputs[s.mySeat][(now + s.delay) % kRing] = input;
            s.upTo[s.mySeat] = now + s.delay;
            if (now % kHashEvery == 0)
            {
                s.hashes[now / kHashEvery % kHashes] = hash;
                s.hashFrame = now;
                for (Impl::Peer &p : s.peers)
                    s.compare(p);
            }
            if (!s.gone)
            {
                for (Impl::Peer &p : s.peers)
                {
                    s.transmit(p, Kind::Input);
                    // Each PC keeps its own time. Both see the other late by the same trip, so the difference of the two
                    // leads is how far apart they are: the one ahead gives a little back, or it would run into the other's
                    // missing input frame after frame.
                    const int32_t lead = static_cast<int32_t>(now) - static_cast<int32_t>(p.frame);
                    hurrying = hurrying || lead - p.lead > 1;
                }
                const auto from = Clock::now();
                bool said = false;
                while (!s.gone && !s.stopping && !s.allArrived(now))
                {
                    s.arrived.wait_for(lock, milliseconds(50));
                    if (!said && Clock::now() - from > milliseconds(1500) && s.notify)
                    {
                        said = true;
                        std::string who = "the other players";
                        for (int seat = 0; seat < kSeats; ++seat)
                            if (s.inMatch(seat) && s.upTo[seat] < now)
                            {
                                who = seatName(s.names, seat);
                                break;
                            }
                        s.notify("Waiting for " + who + "...");
                    }
                }
                if (const double took = std::chrono::duration<double>(Clock::now() - from).count(); took > 0.001)
                {
                    ++s.waits;
                    hurrying = true;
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
        // The frames keep to a schedule, so a sleep here gave nothing back (the next wait was that much shorter): the
        // schedule itself moves, until this PC's frames no longer begin before the others' inputs are in.
        return hurrying ? 0.001 : 0.0;
    }

    void Session::read(uint32_t frame, int player, bozo::libs::PadInputState &out)
    {
        out = {};
        Impl &s = *impl_;
        if (!s.inMatch(player))
            return; // nobody in that seat
        std::lock_guard lock(s.mutex);
        if (player == s.mySeat || frame <= s.upTo[player])
            out = s.inputs[player][frame % kRing];
        out.connected = true;
    }

    void Session::rumble(int player, bool small, uint8_t large)
    {
        if (impl_->local && player == impl_->mySeat)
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
                for (Impl::Peer &p : s.peers)
                    for (int i = 0; i < 5; ++i)
                        s.transmit(p, Kind::Bye, s.mySeat);
            if (s.frame)
            {
                uint32_t upTo = 0;
                for (const Impl::Peer &p : s.peers)
                    upTo = std::max(upTo, p.comparedUpTo);
                std::fprintf(stderr, "[shrek:net] ended at frame %u: %llu checksums agreed up to frame %u, waited %.2f s in %llu frames\n", s.frame,
                             static_cast<unsigned long long>(s.compared), upTo, s.waited, static_cast<unsigned long long>(s.waits));
            }
        }
        s.finish();
    }
}
