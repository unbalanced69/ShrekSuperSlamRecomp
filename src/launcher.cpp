// The launcher (src/launcher.h), adapted from the Kung Fu Fighting port's.
#include "launcher.h"

#include "netplay.h"

#include "bozo/app/app.h"
#include "bozo/app/panel.h"
#include "bozo/app/png.h"
#include "bozo/app/video_settings.h"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cstdlib>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <cctype>
#include <functional>
#include <map>
#include <mutex>
#include <sstream>
#include <vector>

namespace shrek::launcher
{
    namespace
    {
        // ---- SHA-1 (the disc check) ----------------------------------------------------------------------------------
        std::string sha1(const std::vector<uint8_t> &data)
        {
            uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
            std::vector<uint8_t> m(data);
            const uint64_t bits = static_cast<uint64_t>(data.size()) * 8u;
            m.push_back(0x80);
            while (m.size() % 64 != 56)
                m.push_back(0);
            for (int i = 7; i >= 0; --i)
                m.push_back(static_cast<uint8_t>(bits >> (i * 8)));
            const auto rol = [](uint32_t x, int n) { return (x << n) | (x >> (32 - n)); };
            for (size_t block = 0; block < m.size(); block += 64)
            {
                uint32_t w[80];
                for (int i = 0; i < 16; ++i)
                    w[i] = (uint32_t(m[block + i * 4]) << 24) | (uint32_t(m[block + i * 4 + 1]) << 16) |
                           (uint32_t(m[block + i * 4 + 2]) << 8) | uint32_t(m[block + i * 4 + 3]);
                for (int i = 16; i < 80; ++i)
                    w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
                uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
                for (int i = 0; i < 80; ++i)
                {
                    uint32_t f, k;
                    if (i < 20)
                        f = (b & c) | (~b & d), k = 0x5A827999u;
                    else if (i < 40)
                        f = b ^ c ^ d, k = 0x6ED9EBA1u;
                    else if (i < 60)
                        f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDCu;
                    else
                        f = b ^ c ^ d, k = 0xCA62C1D6u;
                    const uint32_t t = rol(a, 5) + f + e + k + w[i];
                    e = d, d = c, c = rol(b, 30), b = a, a = t;
                }
                h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
            }
            char out[41];
            for (int i = 0; i < 5; ++i)
                std::snprintf(out + i * 8, 9, "%08x", h[i]);
            return out;
        }

        // ---- Disc check ----------------------------------------------------------------------------------------------
        // The known release's executable (scripts/disc.py KNOWN_SHA1), or another revision's that setup accepted; the modules
        // against what setup recorded.
        constexpr const char *kKnownBoot = "565a94a9ab7d1ad1c51380b9e8da79e85b996d04";
        // (disc.txt names them by their place on the disc, SHREK/<name>; setup keeps them in modules/.)
        constexpr const char *kModules[] = {"IOPRP300.IMG", "LIBSD.IRX",   "SDRDRV.IRX", "SIO2MAN.IRX",
                                            "PADMAN.IRX",   "MTAPMAN.IRX", "MCMAN.IRX",  "MCSERV.IRX"};

        enum class State { Ok, Missing, Mismatch, Unchecked };
        struct FileCheck
        {
            std::string name, against; // against: what the hash is compared with
            uintmax_t bytes = 0;
            std::string sha;
            State state = State::Unchecked;
        };
        struct DiscCheck
        {
            std::vector<FileCheck> files;
            bool ready = false; // everything the game needs is there and matches
            bool otherRevision = false; // setup accepted an executable that is not the known release's
        };

        DiscCheck checkDisc(const std::string &discDir, const std::string &iso)
        {
            namespace fs = std::filesystem;
            const fs::path dir(discDir);
            std::map<std::string, std::string> recorded; // disc.txt: "sha1 NAME HASH"
            if (std::ifstream txt(dir / "disc.txt"); txt)
                for (std::string line; std::getline(txt, line);)
                {
                    std::istringstream in(line);
                    std::string kind, name, hash;
                    if (in >> kind >> name >> hash && kind == "sha1")
                        recorded[name] = hash;
                }
            DiscCheck c;
            const auto add = [&](const std::string &name, const fs::path &path, const std::string &expected, const char *against)
            {
                FileCheck f;
                f.name = name;
                f.against = expected.empty() ? "" : against;
                std::error_code ec;
                if (!fs::exists(path, ec))
                    f.state = State::Missing;
                else
                {
                    f.bytes = fs::file_size(path, ec);
                    std::ifstream in(path, std::ios::binary);
                    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    f.sha = sha1(data);
                    f.state = expected.empty() ? State::Unchecked : f.sha == expected ? State::Ok : State::Mismatch;
                }
                c.files.push_back(f);
            };
            add("SLUS_211.97", dir / "SLUS_211.97", kKnownBoot, "the known release");
            // Another revision, built with SHREK_SKIP_VERIFY=1: disc.py records an executable only when it accepts it.
            if (FileCheck &boot = c.files.back(); boot.state == State::Mismatch)
                if (const auto it = recorded.find(boot.name); it != recorded.end() && it->second == boot.sha)
                {
                    boot.state = State::Ok;
                    boot.against = "setup's record";
                    c.otherRevision = true;
                }
            for (const char *m : kModules)
            {
                const auto it = recorded.find(std::string("SHREK/") + m);
                add(m, dir / "modules" / m, it == recorded.end() ? "" : it->second, "setup's record");
            }
            FileCheck image;
            image.name = "game.iso";
            std::error_code ec;
            if (fs::exists(iso, ec))
            {
                image.bytes = fs::file_size(iso, ec);
                image.state = State::Unchecked; // the whole image is not hashed (a DVD: gigabytes); its files are, above
            }
            else
                image.state = State::Missing;
            c.files.insert(c.files.begin(), image);
            c.ready = std::none_of(c.files.begin(), c.files.end(),
                                   [](const FileCheck &f) { return f.state == State::Missing || f.state == State::Mismatch; });
            return c;
        }

        // ---- launcher.ini ----------------------------------------------------------------------------------------------
        std::filesystem::path iniPath()
        {
            const std::filesystem::path &user = bozo::app::userDirectory();
            return user.empty() ? std::filesystem::path("launcher.ini") : user / "launcher.ini";
        }

        // ---- Memory cards: folders under the user folder --------------------------------------------------------------
        // mc0 and mc1 are the two there have always been; more are made in cards/, each by its name.
        constexpr const char *kNoCard = "none";

        std::filesystem::path cardFolder(const std::string &card)
        {
            const std::filesystem::path &user = bozo::app::userDirectory();
            return user.empty() ? std::filesystem::path(card) : user / card;
        }

        // Letters, digits, spaces, - and _: a name every file system takes, spaces not at its ends.
        bool goodCardName(const std::string &name)
        {
            return !name.empty() && name.size() <= 24 && name.front() != ' ' && name.back() != ' ' &&
                   std::all_of(name.begin(), name.end(), [](char ch) {
                       return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == ' ' || ch == '-' || ch == '_';
                   });
        }

        bool goodCard(const std::string &card)
        {
            return card == kNoCard || card == "mc0" || card == "mc1" || (card.rfind("cards/", 0) == 0 && goodCardName(card.substr(6)));
        }

        std::string cardName(const std::string &card)
        {
            return card == kNoCard ? "No card" : card == "mc0" ? "Card 1" : card == "mc1" ? "Card 2" : card.substr(6);
        }

        struct Save
        {
            std::string title; // icon.sys's, else the folder's name
            uint32_t kilobytes = 0;
        };
        struct Card
        {
            std::string id; // Choices::cards
            std::vector<Save> saves;
            uint32_t usedKilobytes = 0;
        };
        constexpr uint32_t kCardKilobytes = 8192;

        // icon.sys ("PS2D"): the save's title at 0xC0, 68 bytes of Shift-JIS, in practice full-width Latin letters, digits
        // and spaces; its second line starts at the byte offset at 6. Empty when there is something else in it.
        std::string saveTitle(const std::filesystem::path &folder)
        {
            std::ifstream in(folder / "icon.sys", std::ios::binary);
            std::array<uint8_t, 0xC0 + 68> d{};
            if (!in.read(reinterpret_cast<char *>(d.data()), d.size()) || std::memcmp(d.data(), "PS2D", 4) != 0)
                return {};
            const size_t second = d[6] | d[7] << 8;
            std::string out;
            for (size_t i = 0; i < 68 && d[0xC0 + i];)
            {
                const uint8_t a = d[0xC0 + i], b = i + 1 < 68 ? d[0xC0 + i + 1] : 0;
                if (i && i == second && !out.empty() && out.back() != ' ')
                    out += ' ';
                if (a >= 0x20 && a < 0x7F)
                {
                    out += static_cast<char>(a);
                    ++i;
                    continue;
                }
                if (a == 0x82 && b >= 0x4F && b <= 0x58) out += static_cast<char>('0' + b - 0x4F);
                else if (a == 0x82 && b >= 0x60 && b <= 0x79) out += static_cast<char>('A' + b - 0x60);
                else if (a == 0x82 && b >= 0x81 && b <= 0x9A) out += static_cast<char>('a' + b - 0x81);
                else if (a == 0x81 && b == 0x40) out += ' ';
                else if (a == 0x81 && b == 0x44) out += '.';
                else if (a == 0x81 && b == 0x46) out += ':';
                else if (a == 0x81 && (b == 0x5B || b == 0x5D || b == 0x7C)) out += '-';
                else if (a == 0x81 && b == 0x66) out += '\'';
                else return {};
                i += 2;
            }
            return out;
        }

        Card readCard(const std::string &id)
        {
            namespace fs = std::filesystem;
            Card c;
            c.id = id;
            std::error_code ec;
            for (fs::directory_iterator it(cardFolder(id), ec), end; !ec && it != end; it.increment(ec))
            {
                Save s;
                std::error_code each;
                const auto add = [&](const fs::path &file) { s.kilobytes += static_cast<uint32_t>((fs::file_size(file, each) + 1023) / 1024); };
                if (it->is_directory(each))
                {
                    s.kilobytes = 1;
                    s.title = saveTitle(it->path());
                    for (fs::directory_iterator f(it->path(), each), last; !each && f != last; f.increment(each))
                        if (std::error_code kind; f->is_regular_file(kind))
                            add(f->path());
                }
                else
                    add(it->path());
                if (s.title.empty())
                {
                    const auto name = it->path().filename().u8string();
                    s.title.assign(name.begin(), name.end());
                }
                c.usedKilobytes += s.kilobytes;
                c.saves.push_back(std::move(s));
            }
            std::sort(c.saves.begin(), c.saves.end(), [](const Save &a, const Save &b) { return a.title < b.title; });
            return c;
        }

        // Every card there is, the two first ones first; a chosen one whose folder is gone is listed too (empty).
        std::vector<Card> readCards(const Choices &choices)
        {
            namespace fs = std::filesystem;
            std::vector<std::string> ids;
            std::error_code ec;
            for (fs::directory_iterator it(cardFolder("cards"), ec), end; !ec && it != end; it.increment(ec))
            {
                std::error_code kind;
                const auto name = it->path().filename().u8string();
                const std::string id = "cards/" + std::string(name.begin(), name.end());
                if (it->is_directory(kind) && goodCard(id))
                    ids.push_back(id);
            }
            for (const std::string &c : choices.cards)
                if (c.rfind("cards/", 0) == 0 && std::find(ids.begin(), ids.end(), c) == ids.end())
                    ids.push_back(c);
            std::sort(ids.begin(), ids.end());
            ids.insert(ids.begin(), {"mc0", "mc1"});
            std::vector<Card> cards;
            for (const std::string &id : ids)
                cards.push_back(readCard(id));
            return cards;
        }

        // A card into a slot. One card cannot be in both: the other slot then gets the card this one had.
        void insertCard(Choices &choices, size_t slot, const std::string &card)
        {
            if (card != kNoCard && choices.cards[1 - slot] == card)
                choices.cards[1 - slot] = choices.cards[slot];
            choices.cards[slot] = card;
        }

        Choices load()
        {
            Choices c;
            std::ifstream in(iniPath());
            for (std::string line; std::getline(in, line);)
            {
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
                if (key == "game_output")
                    c.gameOutput = value == "1";
                else if (key == "stats_report")
                    c.statsReport = value == "1";
                else if (key == "window_stats")
                    c.windowStats = value == "1";
                else if (key == "captures")
                    c.captures = value;
                else if (key == "capture_dir")
                    c.captureDir = value;
                else if (key == "online_address")
                    c.onlineAddress = value;
                else if (key == "player_name")
                    c.playerName = value.substr(0, 24);
                else if (key == "lobby_name")
                    c.lobbyName = value.substr(0, 64);
                else if (key == "lobby_address")
                    c.lobbyAddress = value;
                else if (key == "lobby_players")
                    c.lobbyPlayers = std::clamp(std::atoi(value.c_str()), 2, 4);
                else if (key == "net_port" && std::atoi(value.c_str()) > 0 && std::atoi(value.c_str()) < 65536)
                    c.netPort = std::atoi(value.c_str());
                else if (key == "net_delay")
                    c.netDelay = std::clamp(std::atoi(value.c_str()), 0, 12);
                else if (key == "unlock_all")
                    c.unlockAll = value == "1";
                else if (key == "aspect" && (value == "4:3" || aspectValue(value) > 0.0f))
                    c.aspect = value;
                else if ((key == "card1" || key == "card2") && goodCard(value))
                    c.cards[key == "card2"] = value;
            }
            if (c.cards[0] == c.cards[1])
                c.cards[1] = kNoCard;
            return c;
        }

        bool save(const Choices &c)
        {
            std::ofstream out(iniPath());
            out << "# Shrek SuperSlam's launcher: the memory cards in the two slots, the host last joined, debug options\n"
                << "card1=" << c.cards[0] << "\n"
                << "card2=" << c.cards[1] << "\n"
                << "online_address=" << c.onlineAddress << "\n"
                << "player_name=" << c.playerName << "\n"
                << "lobby_name=" << c.lobbyName << "\n"
                << "lobby_address=" << c.lobbyAddress << "\n"
                << "lobby_players=" << c.lobbyPlayers << "\n"
                << "net_port=" << c.netPort << "\n"
                << "net_delay=" << c.netDelay << "\n"
                << "game_output=" << (c.gameOutput ? 1 : 0) << "\n"
                << "stats_report=" << (c.statsReport ? 1 : 0) << "\n"
                << "window_stats=" << (c.windowStats ? 1 : 0) << "\n"
                << "captures=" << c.captures << "\n"
                << "capture_dir=" << c.captureDir << "\n"
                << "unlock_all=" << (c.unlockAll ? 1 : 0) << "\n"
                << "aspect=" << c.aspect << "\n";
            return static_cast<bool>(out);
        }

        // ---- Look: psxrecomp's dark navy and blue ------------------------------------------------------------------
        const ImVec4 kBackground{0.035f, 0.047f, 0.082f, 1.0f};
        const ImVec4 kPanel{0.063f, 0.082f, 0.133f, 1.0f};
        const ImVec4 kPanelHover{0.090f, 0.118f, 0.188f, 1.0f};
        const ImVec4 kBorder{0.165f, 0.204f, 0.290f, 1.0f};
        const ImVec4 kAccent{0.200f, 0.490f, 1.000f, 1.0f};
        const ImVec4 kAccentHover{0.290f, 0.560f, 1.000f, 1.0f};
        const ImVec4 kText{0.890f, 0.910f, 0.950f, 1.0f};
        const ImVec4 kDim{0.560f, 0.600f, 0.680f, 1.0f};
        const ImVec4 kGood{0.340f, 0.800f, 0.470f, 1.0f};
        const ImVec4 kBad{1.000f, 0.420f, 0.420f, 1.0f};

        // After the panel's own set-up, which scaled the sizes to the monitor: these are scaled the same.
        void applyStyle(float scale)
        {
            ImGuiStyle &s = ImGui::GetStyle();
            s.WindowRounding = 0.0f;
            s.ChildRounding = 8.0f;
            s.FrameRounding = 5.0f;
            s.PopupRounding = 6.0f;
            s.GrabRounding = 4.0f;
            s.ChildBorderSize = 1.0f;
            s.FrameBorderSize = 1.0f;
            s.FramePadding = ImVec2(12.0f * scale, 7.0f * scale);
            s.ItemSpacing = ImVec2(12.0f * scale, 10.0f * scale);
            ImVec4 *c = s.Colors;
            c[ImGuiCol_WindowBg] = kBackground;
            c[ImGuiCol_ChildBg] = kPanel;
            c[ImGuiCol_PopupBg] = kPanel;
            c[ImGuiCol_Border] = kBorder;
            c[ImGuiCol_Text] = kText;
            c[ImGuiCol_TextDisabled] = kDim;
            c[ImGuiCol_FrameBg] = kPanelHover;
            c[ImGuiCol_FrameBgHovered] = ImVec4(0.12f, 0.16f, 0.25f, 1.0f);
            c[ImGuiCol_FrameBgActive] = ImVec4(0.14f, 0.19f, 0.30f, 1.0f);
            c[ImGuiCol_Button] = kPanelHover;
            c[ImGuiCol_ButtonHovered] = ImVec4(0.13f, 0.18f, 0.29f, 1.0f);
            c[ImGuiCol_ButtonActive] = ImVec4(0.16f, 0.22f, 0.36f, 1.0f);
            c[ImGuiCol_Header] = ImVec4(0.12f, 0.17f, 0.28f, 1.0f);
            c[ImGuiCol_HeaderHovered] = ImVec4(0.15f, 0.21f, 0.34f, 1.0f);
            c[ImGuiCol_HeaderActive] = ImVec4(0.18f, 0.25f, 0.40f, 1.0f);
            c[ImGuiCol_CheckMark] = kAccent;
            c[ImGuiCol_SliderGrab] = kAccent;
            c[ImGuiCol_SliderGrabActive] = kAccentHover;
            c[ImGuiCol_Separator] = kBorder;
            c[ImGuiCol_Tab] = kPanel;
            c[ImGuiCol_TabHovered] = kPanelHover;
            c[ImGuiCol_TabSelected] = ImVec4(0.12f, 0.17f, 0.28f, 1.0f);
            c[ImGuiCol_TableHeaderBg] = kPanelHover;
            c[ImGuiCol_TableBorderStrong] = kBorder;
            c[ImGuiCol_TableBorderLight] = kBorder;
            c[ImGuiCol_NavCursor] = kAccent;
            c[ImGuiCol_TitleBg] = ImVec4(0.16f, 0.29f, 0.50f, 1.0f); // the netplay dialogs' bar
            c[ImGuiCol_TitleBgActive] = ImVec4(0.16f, 0.29f, 0.50f, 1.0f);
            c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.55f, 0.58f, 0.64f, 0.45f);
            s.WindowTitleAlign = ImVec2(0.0f, 0.5f);
        }

        // The PlayStation's four shapes, as psxrecomp's header has them.
        void drawShapes(ImVec2 at, float size)
        {
            ImDrawList *d = ImGui::GetWindowDrawList();
            const float h = size * 0.5f, r = size * 0.21f, t = 1.6f;
            const ImU32 pink = IM_COL32(236, 120, 196, 255), green = IM_COL32(80, 205, 170, 255),
                        red = IM_COL32(240, 96, 96, 255), blue = IM_COL32(110, 150, 255, 255);
            const ImVec2 tl(at.x + h * 0.5f, at.y + h * 0.5f), tr(at.x + h * 1.5f, at.y + h * 0.5f),
                bl(at.x + h * 0.5f, at.y + h * 1.5f), br(at.x + h * 1.5f, at.y + h * 1.5f);
            d->AddRect(ImVec2(tl.x - r, tl.y - r), ImVec2(tl.x + r, tl.y + r), pink, 0.0f, 0, t);
            d->AddTriangle(ImVec2(tr.x, tr.y - r), ImVec2(tr.x - r, tr.y + r), ImVec2(tr.x + r, tr.y + r), green, t);
            d->AddLine(ImVec2(bl.x - r, bl.y - r), ImVec2(bl.x + r, bl.y + r), blue, t);
            d->AddLine(ImVec2(bl.x - r, bl.y + r), ImVec2(bl.x + r, bl.y - r), blue, t);
            d->AddCircle(br, r, red, 0, t);
        }

        void accentLine()
        {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            ImDrawList *d = ImGui::GetWindowDrawList();
            d->AddRectFilled(p, ImVec2(p.x + w, p.y + 2.0f), ImGui::GetColorU32(kBorder));
            d->AddRectFilled(p, ImVec2(p.x + w * 0.5f, p.y + 2.0f), ImGui::GetColorU32(kAccent));
            ImGui::Dummy(ImVec2(w, 4.0f));
        }

        bool bigButton(const char *label, ImVec2 size)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kAccentHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, kAccentHover);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            ImGui::PushFont(nullptr, 20.0f);
            const bool pressed = ImGui::Button(label, size);
            ImGui::PopFont();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(4);
            return pressed;
        }

        // A card that opens a page: its title in the accent, a line of text under it.
        bool card(const char *id, const char *title, const char *text, ImVec2 size)
        {
            ImGui::PushID(id);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::PushStyleColor(ImGuiCol_Button, kPanel);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kPanelHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, kPanelHover);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
            const bool pressed = ImGui::Button("##card", size);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(3);
            ImDrawList *d = ImGui::GetWindowDrawList();
            const float u = ImGui::GetStyle().FontScaleDpi; // AddText's sizes are pixels: scaled to the monitor here
            d->AddText(nullptr, 19.0f * u, ImVec2(at.x + 16.0f * u, at.y + 14.0f * u), ImGui::GetColorU32(kAccent), title);
            d->AddText(nullptr, 16.0f * u, ImVec2(at.x + 16.0f * u, at.y + 44.0f * u), ImGui::GetColorU32(kDim), text, nullptr,
                       size.x - 32.0f * u);
            ImGui::PopID();
            return pressed;
        }

        // ---- Netplay ----------------------------------------------------------------------------------------------------
        const ImVec4 kHeaderRow{0.20f, 0.205f, 0.22f, 1.0f};
        const ImVec4 kRed{0.80f, 0.22f, 0.25f, 1.0f};
        const ImVec4 kRedHover{0.88f, 0.30f, 0.32f, 1.0f};

        // The name shown to the others: the one chosen, else the PC's user name.
        std::string playerName(const Choices &c)
        {
            if (!c.playerName.empty())
                return c.playerName;
            for (const char *v : {"USERNAME", "USER"})
                if (const char *name = std::getenv(v); name && *name)
                    return std::string(name).substr(0, 24);
            return "Player";
        }

        bool redButton(const char *label, ImVec2 size)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, kRed);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kRedHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, kRedHover);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
            const bool pressed = ImGui::Button(label, size);
            ImGui::PopStyleColor(4);
            return pressed;
        }
        bool accentButton(const char *label, ImVec2 size)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kAccentHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, kAccentHover);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
            const bool pressed = ImGui::Button(label, size);
            ImGui::PopStyleColor(4);
            return pressed;
        }

        // A boot (the room's Kick) in the square at `at`.
        void drawBoot(ImVec2 at, float w, ImU32 colour)
        {
            const ImVec2 p[] = {{at.x + w * 0.34f, at.y + w * 0.22f}, {at.x + w * 0.52f, at.y + w * 0.22f}, {at.x + w * 0.52f, at.y + w * 0.54f},
                                {at.x + w * 0.74f, at.y + w * 0.60f}, {at.x + w * 0.76f, at.y + w * 0.76f}, {at.x + w * 0.30f, at.y + w * 0.76f},
                                {at.x + w * 0.30f, at.y + w * 0.66f}, {at.x + w * 0.34f, at.y + w * 0.66f}};
            ImGui::GetWindowDrawList()->AddPolyline(p, 8, colour, ImDrawFlags_Closed, 1.4f);
        }

        // Three short lines: a row that can be dragged.
        void drawHandle(ImVec2 centre, float w, ImU32 colour)
        {
            ImDrawList *d = ImGui::GetWindowDrawList();
            for (int i = -1; i <= 1; ++i)
                d->AddLine(ImVec2(centre.x - w * 0.5f, centre.y + i * w * 0.28f), ImVec2(centre.x + w * 0.5f, centre.y + i * w * 0.28f), colour, 2.0f);
        }

        // ---- Mods: texture packs installed in the user folder's mods/ (each a folder of <identity>.png replacements) ----
        struct ModPackage
        {
            std::string name;
            std::filesystem::path folder;
            size_t pictures = 0;
        };

        std::filesystem::path modsFolder() { return bozo::app::userDirectory() / "mods"; }

        std::vector<ModPackage> readPackages()
        {
            std::vector<ModPackage> packages;
            std::error_code ec;
            for (const auto &entry : std::filesystem::directory_iterator(modsFolder(), ec))
            {
                if (!entry.is_directory(ec))
                    continue;
                ModPackage p{entry.path().filename().string(), entry.path(), 0};
                for (auto it = std::filesystem::recursive_directory_iterator(entry.path(), ec);
                     !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
                {
                    std::string ext = it->path().extension().string();
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ext == ".png")
                        ++p.pictures;
                }
                packages.push_back(std::move(p));
            }
            std::sort(packages.begin(), packages.end(), [](const ModPackage &a, const ModPackage &b) { return a.name < b.name; });
            return packages;
        }

        // A folder the player picked, copied into mods/ under its own name (an older copy replaced).
        std::string installPackage(const std::filesystem::path &from)
        {
            std::error_code ec;
            if (!std::filesystem::is_directory(from, ec))
                return "Not a folder: " + from.string();
            const std::filesystem::path to = modsFolder() / from.filename();
            if (std::filesystem::equivalent(from, to, ec))
                return "That folder is already installed.";
            std::filesystem::remove_all(to, ec);
            std::filesystem::create_directories(to, ec);
            std::filesystem::copy(from, to, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, ec);
            if (ec)
                return "Could not copy it into " + to.string() + ": " + ec.message();
            return "Installed " + from.filename().string() + ".";
        }

        // The folder dialog answers on its own thread: its pick waits here for the launcher's loop.
        std::mutex g_pickMutex;
        std::string g_picked;

        void SDLCALL folderPicked(void *, const char *const *files, int)
        {
            if (files && files[0])
            {
                std::lock_guard<std::mutex> lock(g_pickMutex);
                g_picked = files[0];
            }
        }

        bool containsText(const std::string &text, const std::string &needle)
        {
            if (needle.empty())
                return true;
            const auto lower = [](std::string s) {
                std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                return s;
            };
            return lower(text).find(lower(needle)) != std::string::npos;
        }

        // One optional feature: its group and name, what it does, whether it is on, and its options (if any).
        struct Feature
        {
            const char *group;
            const char *name;
            const char *about;
            std::function<bool()> on;
            std::function<void(bool)> set;
            std::function<bool()> options; // draws the options; true when one changed
        };

        // A row of the details' options: the label, then the control at a fixed column.
        bool optionCombo(const char *label, int &index, const char *const *items, int count, float column, float width)
        {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine(column);
            ImGui::SetNextItemWidth(std::min(width, ImGui::GetContentRegionAvail().x - ImGui::GetStyle().WindowPadding.x));
            ImGui::PushID(label);
            const bool changed = ImGui::Combo("##option", &index, items, count);
            ImGui::PopID();
            return changed;
        }

        // A round toggle like the PlayStation launcher's: a filled accent dot when chosen.
        bool roundTab(const char *label, bool chosen, float scale)
        {
            ImGui::PushID(label);
            const float r = 13.0f * scale;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const ImVec2 textSize = ImGui::CalcTextSize(label);
            const bool pressed = ImGui::InvisibleButton("##tab", ImVec2(2.0f * r + 10.0f * scale + textSize.x, 2.0f * r));
            ImDrawList *d = ImGui::GetWindowDrawList();
            const ImVec2 c(at.x + r, at.y + r);
            d->AddCircleFilled(c, r, ImGui::GetColorU32(kPanelHover));
            d->AddCircle(c, r, ImGui::GetColorU32(kBorder), 0, 1.5f);
            if (chosen)
                d->AddCircleFilled(c, r - 4.0f * scale, ImGui::GetColorU32(kAccent));
            d->AddText(ImVec2(at.x + 2.0f * r + 10.0f * scale, c.y - textSize.y * 0.5f), ImGui::GetColorU32(kText), label);
            ImGui::PopID();
            return pressed;
        }

        // A memory card: the PS2's black one with its ridges and label, or the empty slot's outline.
        void drawCard(ImVec2 at, float h, bool inserted)
        {
            ImDrawList *d = ImGui::GetWindowDrawList();
            const float w = h * 0.74f, r = h * 0.06f;
            const ImVec2 end(at.x + w, at.y + h);
            if (!inserted)
            {
                d->AddRectFilled(at, end, ImGui::GetColorU32(kBackground), r);
                d->AddRect(at, end, ImGui::GetColorU32(kBorder), r, 0, h * 0.015f);
                return;
            }
            d->AddRectFilled(at, end, IM_COL32(24, 26, 32, 255), r);
            d->AddRect(at, end, IM_COL32(84, 92, 112, 255), r, 0, h * 0.012f);
            for (int i = 0; i < 5; ++i)
            {
                const float y = at.y + h * (0.07f + 0.035f * static_cast<float>(i));
                d->AddLine(ImVec2(at.x + w * 0.10f, y), ImVec2(end.x - w * 0.10f, y), IM_COL32(58, 63, 78, 255), h * 0.012f);
            }
            const ImVec2 label(at.x + w * 0.12f, at.y + h * 0.32f), labelEnd(end.x - w * 0.12f, at.y + h * 0.74f);
            d->AddRectFilledMultiColor(label, labelEnd, IM_COL32(28, 62, 150, 255), IM_COL32(40, 98, 214, 255),
                                       IM_COL32(20, 44, 112, 255), IM_COL32(14, 30, 82, 255));
            const char *size = "8 MB";
            const float text = h * 0.14f;
            const ImVec2 extent = ImGui::GetFont()->CalcTextSizeA(text, 1e9f, 0.0f, size);
            d->AddText(nullptr, text, ImVec2((label.x + labelEnd.x - extent.x) * 0.5f, (label.y + labelEnd.y - extent.y) * 0.5f),
                       IM_COL32(226, 234, 250, 255), size);
            d->AddTriangleFilled(ImVec2(at.x + w * 0.42f, at.y + h * 0.84f), ImVec2(at.x + w * 0.58f, at.y + h * 0.84f),
                                 ImVec2(at.x + w * 0.5f, at.y + h * 0.91f), IM_COL32(84, 92, 112, 255));
        }

        enum class Page { Home, Controls, Display, Online, Cards, Disc, Debug, Mods };

        const char *pageName(Page p)
        {
            switch (p)
            {
            case Page::Controls: return "CONTROLS";
            case Page::Display: return "DISPLAY";
            case Page::Online: return "NETPLAY";
            case Page::Cards: return "MEMORY CARDS";
            case Page::Disc: return "DISC CHECK";
            case Page::Debug: return "DEBUG OPTIONS";
            case Page::Mods: return "MODS";
            default: return "";
            }
        }
    }

    Choices saved() { return load(); }

    float aspectValue(const std::string &aspect)
    {
        if (aspect == "16:9")
            return 16.0f / 9.0f;
        if (aspect == "16:10")
            return 16.0f / 10.0f;
        if (aspect == "21:9")
            return 21.0f / 9.0f;
        if (aspect == "32:9")
            return 32.0f / 9.0f;
        return 0.0f;
    }

    std::array<std::string, 2> cardFolders(const Choices &choices)
    {
        std::array<std::string, 2> out;
        for (size_t i = 0; i < out.size(); ++i)
            out[i] = choices.cards[i] == kNoCard ? choices.cards[i] : cardFolder(choices.cards[i]).string();
        return out;
    }

    namespace
    {
        SDL_Window *g_kept = nullptr; // the launcher's window between PLAY and the game's window
    }

    void handOver(SDL_Window *game)
    {
        if (!g_kept)
            return;
        // Not over a program the player went to meanwhile.
        if (SDL_GetWindowFlags(g_kept) & SDL_WINDOW_INPUT_FOCUS)
            SDL_RaiseWindow(game);
        SDL_DestroyWindow(g_kept);
        g_kept = nullptr;
    }

    bool run(const std::string &discDir, const std::string &iso, Choices &choices, net::Session &session)
    {
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD))
        {
            std::fprintf(stderr, "shrek-recomp: the launcher could not start SDL: %s\n", SDL_GetError());
            return true; // no launcher: straight to the game, which reports its own window error
        }
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        const float scale = std::clamp(SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay()), 1.0f, 4.0f);
        SDL_Window *window = SDL_CreateWindow("Shrek SuperSlam - Launcher", static_cast<int>(1024 * scale),
                                              static_cast<int>(720 * scale),
                                              SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        SDL_GLContext context = window ? SDL_GL_CreateContext(window) : nullptr;
        if (!window || !context || !SDL_GL_MakeCurrent(window, context))
        {
            std::fprintf(stderr, "shrek-recomp: the launcher window could not open: %s\n", SDL_GetError());
            if (context)
                SDL_GL_DestroyContext(context);
            if (window)
                SDL_DestroyWindow(window);
            return true;
        }
        SDL_GL_SetSwapInterval(1);
        // SHREK_LAUNCHER_PADS=ps5,xbox: virtual gamepads plugged in, to see the Controls page with them (tests).
        if (const char *list = std::getenv("SHREK_LAUNCHER_PADS"); list && *list)
        {
            const std::string names = list;
            for (size_t from = 0; from < names.size();)
            {
                const size_t comma = std::min(names.find(',', from), names.size());
                const bool xbox = names.substr(from, comma - from) == "xbox";
                SDL_VirtualJoystickDesc desc;
                SDL_INIT_INTERFACE(&desc);
                desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
                desc.vendor_id = xbox ? 0x045E : 0x054C;
                desc.product_id = xbox ? 0x02EA : 0x0CE6;
                desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
                desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
                desc.name = xbox ? "Xbox One Controller (test)" : "DualSense Controller (test)";
                desc.Rumble = [](void *, Uint16 low, Uint16 high)
                {
                    std::fprintf(stderr, "shrek-recomp: virtual gamepad rumble %u %u at %llu ms\n", low, high,
                                 static_cast<unsigned long long>(SDL_GetTicks()));
                    return true;
                };
                // SHREK_LAUNCHER_STICK=x,y: their left stick held there, in percent (tests of the dead zone; in the game too).
                desc.Update = [](void *) {
                    static const std::array<int, 2> held = [] {
                        std::array<int, 2> at{};
                        if (const char *e = std::getenv("SHREK_LAUNCHER_STICK"))
                            std::sscanf(e, "%d,%d", &at[0], &at[1]);
                        return at;
                    }();
                    int count = 0;
                    SDL_JoystickID *ids = SDL_GetJoysticks(&count);
                    for (int n = 0; n < count; ++n)
                        if (SDL_Joystick *stick = SDL_IsJoystickVirtual(ids[n]) ? SDL_GetJoystickFromID(ids[n]) : nullptr)
                        {
                            for (int axis = 0; axis < 2; ++axis)
                                SDL_SetJoystickVirtualAxis(stick, axis, static_cast<Sint16>(std::clamp(held[static_cast<size_t>(axis)], -100, 100) * 32767 / 100));
                        }
                    SDL_free(ids);
                };
                if (!SDL_AttachVirtualJoystick(&desc))
                    std::fprintf(stderr, "shrek-recomp: no virtual gamepad: %s\n", SDL_GetError());
                from = comma + 1;
            }
        }
        bozo::app::Panel panel;
        if (!panel.init(window, context))
        {
            SDL_GL_DestroyContext(context);
            SDL_DestroyWindow(window);
            return true;
        }
        // The Controls page offers all four players (the panel's default): the game takes four with a multitap.
        applyStyle(scale);
        // A system font where there is one (Segoe UI on Windows): ImGui's own is a small bitmap font.
        for (const char *font : {"C:/Windows/Fonts/segoeui.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"})
            if (std::error_code ec; std::filesystem::exists(font, ec))
            {
                ImGuiIO &io = ImGui::GetIO();
                if (ImFont *f = io.Fonts->AddFontFromFileTTF(font, 16.0f))
                    io.FontDefault = f;
                break;
            }

        choices = load();
        DiscCheck disc = checkDisc(discDir, iso);
        Page page = Page::Home;
        // SHREK_LAUNCHER_PAGE=controls|display|online|cards|disc|debug|mods: open on that page. SHREK_LAUNCHER_SHOT=<file.png>: save the
        // launcher's picture after a few frames, then close it as if the window were closed (tests, documentation).
        if (const char *open = std::getenv("SHREK_LAUNCHER_PAGE"); open && *open)
        {
            const std::string name = open;
            page = name == "controls" ? Page::Controls : name == "display" ? Page::Display : name == "cards" ? Page::Cards
                 : name == "online"   ? Page::Online
                 : name == "disc"     ? Page::Disc
                 : name == "debug"    ? Page::Debug
                 : name == "mods"     ? Page::Mods     : Page::Home;
        }
        const char *shot = std::getenv("SHREK_LAUNCHER_SHOT");
        // SHREK_LAUNCHER_AUTOPLAY=1: PLAY pressed after a few frames (tests of the way into the game).
        const bool autoplay = std::getenv("SHREK_LAUNCHER_AUTOPLAY") && std::string(std::getenv("SHREK_LAUNCHER_AUTOPLAY")) == "1";
        int shotFrames = 0;
        // SHREK_LAUNCHER_CLICKS=x,y;x,y...: clicks at those points of the window's picture (as SHREK_LAUNCHER_SHOT saves it),
        // one every 8 frames, given to the launcher's UI as the mouse's (tests of its pages); the picture waits for them.
        std::vector<ImVec2> clicks;
        if (const char *list = std::getenv("SHREK_LAUNCHER_CLICKS"); list && *list)
        {
            std::stringstream in(list);
            for (std::string point; std::getline(in, point, ';');)
                if (float x = 0, y = 0; std::sscanf(point.c_str(), "%f,%f", &x, &y) == 2)
                    clicks.emplace_back(x, y);
        }
        constexpr int kClicksFrom = 40;
        int clickFrame = 0;
        std::string debugStatus, cardStatus;
        std::vector<Card> cards = readCards(choices);
        std::array<char, 25> newCard{};
        std::string copied;
        // Netplay: the view (the choice of how, then the lobbies; the room once in one), the lobbies heard of, the dialogs'
        // fields, the chat being typed, and the page Back goes to (the room, from its Settings and Mods).
        enum class NetView { Choose, Lobbies } netView = NetView::Choose;
        net::Finder finder;
        uint64_t foundAt = 0;
        std::string wantPopup, joining;
        std::array<char, 64> lobbyName{}, lobbyPassword{}, joinAddress{}, joinPort{}, joinPassword{}, nameField{}, portField{};
        std::array<char, 201> chatField{};
        int lobbyPlayers = 4, addressIndex = 0;
        uint32_t chatSeen = 0;
        bool chatFocus = false;
        Page back = Page::Home;
        const auto fillNetFields = [&] {
            std::snprintf(lobbyName.data(), lobbyName.size(), "%s",
                          (choices.lobbyName.empty() ? playerName(choices) + "'s Lobby" : choices.lobbyName).c_str());
            std::string address = choices.onlineAddress, port = std::to_string(net::kPort);
            if (const size_t colon = address.find(':'); colon != std::string::npos)
                port = address.substr(colon + 1), address.resize(colon);
            std::snprintf(joinAddress.data(), joinAddress.size(), "%s", address.c_str());
            std::snprintf(joinPort.data(), joinPort.size(), "%s", port.c_str());
            std::snprintf(nameField.data(), nameField.size(), "%s", playerName(choices).c_str());
            std::snprintf(portField.data(), portField.size(), "%d", choices.netPort);
            lobbyPlayers = choices.lobbyPlayers;
        };
        fillNetFields();
        const auto netSetup = [&] {
            net::Setup s;
            s.name = playerName(choices);
            s.cards = cardFolders(choices);
            s.folder = cardFolder("online").string();
            const char *all = std::getenv("SHREK_UNLOCK_ALL");
            s.unlockAll = (all && *all == '1') || choices.unlockAll;
            s.delay = static_cast<uint32_t>(choices.netDelay);
            return s;
        };
        // SHREK_LAUNCHER_NET=lobbies|host|join|settings|room|join:ADDRESS: Netplay opens on that view or dialog, or hosts a
        // lobby / joins one at once (tests, documentation).
        if (const char *net = std::getenv("SHREK_LAUNCHER_NET"); net && *net)
        {
            const std::string v = net;
            page = Page::Online;
            netView = NetView::Lobbies;
            if (v == "host")
                wantPopup = "Host Lobby";
            else if (v == "join")
                wantPopup = "Join Direct";
            else if (v == "settings")
                wantPopup = "Network Settings";
            else if (v == "room")
            {
                net::LobbySetup lobby;
                lobby.name = lobbyName.data();
                lobby.players = choices.lobbyPlayers;
                lobby.port = static_cast<uint16_t>(choices.netPort);
                session.host(netSetup(), lobby);
            }
            else if (v.rfind("join:", 0) == 0)
                session.join(v.substr(5), "", netSetup());
        }
        // SHREK_LAUNCHER_WAIT=frames: the picture waits that much longer (for other PCs to join a room first).
        const int shotWait = std::getenv("SHREK_LAUNCHER_WAIT") ? std::atoi(std::getenv("SHREK_LAUNCHER_WAIT")) : 0;
        // The cards and the host's address are kept as soon as they are chosen, without the debug options being edited.
        const auto keepCards = [&] {
            Choices kept = load();
            kept.cards = choices.cards;
            kept.onlineAddress = choices.onlineAddress;
            kept.playerName = choices.playerName;
            kept.lobbyName = choices.lobbyName;
            kept.lobbyAddress = choices.lobbyAddress;
            kept.lobbyPlayers = choices.lobbyPlayers;
            kept.netPort = choices.netPort;
            kept.netDelay = choices.netDelay;
            if (!save(kept))
                cardStatus = "Could not write " + iniPath().string();
        };
        bool play = false, quit = false, focusPlay = true;
        std::array<char, 256> captures{}, captureDir{};
        // Mods: the tab, the feature shown, the search, the texture packs installed, the last install's outcome.
        bool modPackagesTab = false;
        std::string modChosen = "Unlock Everything";
        std::array<char, 96> modSearch{};
        std::vector<ModPackage> packages = readPackages();
        std::string modStatus;
        // SHREK_LAUNCHER_MOD=<feature name> or "packages": the Mods page opens on it (tests, documentation).
        if (const char *mod = std::getenv("SHREK_LAUNCHER_MOD"); mod && *mod)
            (std::string(mod) == "packages" ? modPackagesTab = true : (modChosen = mod, false));
        std::snprintf(captures.data(), captures.size(), "%s", choices.captures.c_str());
        std::snprintf(captureDir.data(), captureDir.size(), "%s", choices.captureDir.c_str());

        // Back: from the lobbies to the choice of how to play, from a page the room opened to the room, else home.
        const auto goBack = [&] {
            if (page == Page::Online && netView == NetView::Lobbies)
            {
                if (session.phase() != net::Phase::Idle)
                    session.cancel();
                netView = NetView::Choose;
                return;
            }
            page = back;
            back = Page::Home;
            focusPlay = page == Page::Home;
        };

        while (!play && !quit)
        {
            SDL_Event e;
            while (SDL_PollEvent(&e))
            {
                panel.handleEvent(e);
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                    quit = true;
                // Escape (or a gamepad's Circle / B through ImGui) goes back from a page.
                if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE && page != Page::Home &&
                    !panel.holdsKeyboard() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
                    !(page == Page::Online && session.phase() == net::Phase::InRoom)) // a room is left with Leave Lobby
                    goBack();
            }
            if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) && session.phase() != net::Phase::Ready)
            {
                SDL_Delay(50);
                continue;
            }
            if (session.phase() == net::Phase::Ready)
                break; // met: into the game
            if (!clicks.empty() && ++clickFrame >= kClicksFrom)
            {
                // As SDL's events: Dear ImGui's SDL backend puts the real cursor back each frame but while a button it saw
                // go down is held. The window settles first: its opening focus events can drop a click.
                const int step = clickFrame - kClicksFrom, index = step / 8;
                if (index < static_cast<int>(clicks.size()) && (step % 8 == 0 || step % 8 == 4))
                {
                    const float density = std::max(SDL_GetWindowPixelDensity(window), 0.1f);
                    SDL_Event event{};
                    if (step % 8 == 0)
                    {
                        event.type = SDL_EVENT_MOUSE_MOTION;
                        event.motion.windowID = SDL_GetWindowID(window);
                        event.motion.x = clicks[index].x / density;
                        event.motion.y = clicks[index].y / density;
                        SDL_PushEvent(&event);
                        event = {};
                    }
                    event.type = step % 8 == 0 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
                    event.button.windowID = SDL_GetWindowID(window);
                    event.button.button = SDL_BUTTON_LEFT;
                    event.button.down = step % 8 == 0;
                    event.button.x = clicks[index].x / density;
                    event.button.y = clicks[index].y / density;
                    SDL_PushEvent(&event);
                }
            }
            panel.drawPages([&] {
                const ImGuiIO &io = ImGui::GetIO();
                ImGui::SetNextWindowPos(ImVec2(0, 0));
                ImGui::SetNextWindowSize(io.DisplaySize);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28.0f * scale, 22.0f * scale));
                ImGui::Begin("launcher", nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoBringToFrontOnFocus);
                ImGui::PopStyleVar();

                // Header: the shapes, the title, the platform; Back on a page.
                const ImVec2 head = ImGui::GetCursorScreenPos();
                drawShapes(head, 34.0f * scale);
                ImGui::SetCursorScreenPos(ImVec2(head.x + 46.0f * scale, head.y - 4.0f * scale));
                ImGui::PushFont(nullptr, 26.0f * scale);
                ImGui::TextUnformatted("Shrek SuperSlam");
                ImGui::PopFont();
                ImGui::SetCursorScreenPos(ImVec2(head.x + 46.0f * scale, ImGui::GetCursorScreenPos().y - 6.0f * scale));
                ImGui::TextDisabled("PLAYSTATION 2  -  USA, SLUS-21197");
                const bool inRoom = session.phase() == net::Phase::InRoom;
                if (page == Page::Online && inRoom)
                {
                    // The room: the mods this PC plays with, in the top right corner (Back is Leave Lobby).
                    std::vector<std::string> on;
                    namespace video = bozo::app::video;
                    const video::Settings &vs = video::edited();
                    if (!video::texturePackFolder(vs.texturePack).empty())
                        on.push_back("HD Texture Packs");
                    if (vs.textureUpscale.on())
                        on.push_back("Texture Upscaling");
                    if (vs.textureSmoothing > 0)
                        on.push_back("Texture Smoothing");
                    if (vs.sharpPixels)
                        on.push_back("Sharp Pixels");
                    if (vs.antiAliasing > 0)
                        on.push_back("Anti-aliasing");
                    if (vs.frameRate < 0)
                        on.push_back("Monitor Frame Rate");
                    if (choices.unlockAll)
                        on.push_back("Unlock Everything");
                    if (aspectValue(choices.aspect) > 0.0f)
                        on.push_back("Widescreen");
                    const std::string mods = on.empty() ? "Mods: none" : on.size() == 1 ? "Mods: " + on[0]
                                                                         : "Mods: " + on[0] + " +" + std::to_string(on.size() - 1) + " more";
                    const float w = ImGui::CalcTextSize(mods.c_str()).x;
                    ImGui::SetCursorScreenPos(ImVec2(head.x + ImGui::GetContentRegionAvail().x - w, head.y + 10.0f * scale));
                    ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
                    if (ImGui::Selectable(mods.c_str(), false, ImGuiSelectableFlags_None, ImVec2(w, 0)))
                        page = Page::Mods, back = Page::Online, packages = readPackages();
                    ImGui::PopStyleColor();
                    ImGui::SetCursorScreenPos(ImVec2(head.x, head.y + 58.0f * scale));
                }
                else if (page != Page::Home)
                {
                    const float w = 90.0f * scale;
                    if (page == Page::Online)
                    {
                        // This player's name: Network Settings.
                        const float nameWidth = 200.0f * scale;
                        ImGui::SetCursorScreenPos(ImVec2(head.x + ImGui::GetContentRegionAvail().x - w - nameWidth - ImGui::GetStyle().ItemSpacing.x,
                                                         head.y + 4.0f * scale));
                        if (ImGui::Button(playerName(choices).c_str(), ImVec2(nameWidth, 0)))
                            fillNetFields(), wantPopup = "Network Settings";
                    }
                    ImGui::SetCursorScreenPos(ImVec2(head.x + ImGui::GetContentRegionAvail().x - w, head.y + 4.0f * scale));
                    if (ImGui::Button("< Back", ImVec2(w, 0)))
                        goBack();
                    ImGui::SetCursorScreenPos(ImVec2(head.x, head.y + 58.0f * scale));
                }
                else
                {
                    // Mods, in the top right corner.
                    const float w = 90.0f * scale;
                    ImGui::SetCursorScreenPos(ImVec2(head.x + ImGui::GetContentRegionAvail().x - w, head.y + 4.0f * scale));
                    if (ImGui::Button("Mods", ImVec2(w, 0)))
                        page = Page::Mods, back = Page::Home, packages = readPackages();
                    ImGui::SetCursorScreenPos(ImVec2(head.x, head.y + 58.0f * scale));
                }
                accentLine();
                if (page != Page::Home && !(page == Page::Online && inRoom))
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
                    ImGui::TextUnformatted(page == Page::Online && netView == NetView::Lobbies ? "LOBBIES" : pageName(page));
                    ImGui::PopStyleColor();
                }

                // A room stays while its own Settings and Mods pages are open; any other page leaves it.
                if (session.phase() != net::Phase::Idle && page != Page::Online && back != Page::Online)
                    session.cancel();
                const float footer = 66.0f * scale;
                const bool bare = page == Page::Home || page == Page::Online;
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                    page == Page::Home ? ImVec2(0.0f, 0.0f) : page == Page::Online ? ImVec2(0.0f, 10.0f * scale)
                                                                                                    : ImVec2(18.0f * scale, 14.0f * scale));
                ImGui::BeginChild("page", ImVec2(0, -footer), ImGuiChildFlags_AlwaysUseWindowPadding,
                                  bare ? ImGuiWindowFlags_NoBackground : ImGuiWindowFlags_None);
                ImGui::PopStyleVar();
                switch (page)
                {
                case Page::Home:
                {
                    // The disc's state.
                    ImGui::BeginChild("disc", ImVec2(0, 92.0f * scale), ImGuiChildFlags_Borders);
                    ImGui::PushStyleColor(ImGuiCol_Text, disc.ready ? kGood : kBad);
                    ImGui::TextUnformatted(disc.ready ? "Disc ready" : "Disc not ready");
                    ImGui::PopStyleColor();
                    ImGui::TextDisabled("%s", discDir.c_str());
                    ImGui::TextUnformatted(!disc.ready          ? "Some files are missing or differ: see Disc check."
                                           : disc.otherRevision ? "Another revision of the game, which setup accepted. It has not been tested."
                                                                : "Your copy's files are all there and match the known release.");
                    ImGui::EndChild();
                    ImGui::Spacing();
                    const float gap = ImGui::GetStyle().ItemSpacing.x;
                    const float width = ImGui::GetContentRegionAvail().x;
                    const ImVec2 size((width - 2.0f * gap) / 3.0f, 92.0f * scale);
                    if (card("controls", "Controls", "Keyboard and gamepad buttons for each player.", size))
                        page = Page::Controls;
                    ImGui::SameLine();
                    if (card("display", "Display", "Window or full screen, resolution, frame rate.", size))
                        page = Page::Display;
                    ImGui::SameLine();
                    const std::string inSlots = "Slot 1: " + cardName(choices.cards[0]) + "\nSlot 2: " + cardName(choices.cards[1]);
                    if (card("cards", "Memory cards", inSlots.c_str(), size))
                        page = Page::Cards, cards = readCards(choices);
                    if (card("online", "Netplay", "Up to four players on other PCs: your network, Radmin VPN or Tailscale.", size))
                        page = Page::Online, netView = NetView::Choose;
                    ImGui::SameLine();
                    if (card("disc", "Disc check", "Your disc's files against the known release.", size))
                        page = Page::Disc;
                    ImGui::SameLine();
                    if (card("debug", "Debug options", "The game's own log, run statistics, frame captures.", size))
                        page = Page::Debug;
                    ImGui::Spacing();
                    ImGui::PushStyleColor(ImGuiCol_Text, kDim);
                    ImGui::TextWrapped("Work in progress: the menus, the matches, the movies and the sound play; saves go "
                                       "to the memory card in slot 1. See the README's known gaps.");
                    ImGui::TextWrapped("In the game: F11 or Alt+Enter full screen, F2 settings, F12 screenshot, Pause pauses; Esc is Circle.");
                    ImGui::PopStyleColor();
                    break;
                }
                case Page::Controls:
                    panel.drawControlsTab();
                    break;
                case Page::Display:
                    panel.drawVideoTab();
                    break;
                case Page::Online:
                {
                    const net::Phase phase = session.phase();
                    if (phase == net::Phase::InRoom)
                    {
                        // ---- The room: the seats, the notes, the chat ----
                        const net::Room room = session.room();
                        const float gap = 24.0f * scale;
                        const float chatWidth = std::max(300.0f * scale, ImGui::GetContentRegionAvail().x * 0.3f);
                        ImGui::BeginChild("players", ImVec2(ImGui::GetContentRegionAvail().x - chatWidth - gap, 0), ImGuiChildFlags_None,
                                          ImGuiWindowFlags_NoBackground);
                        ImGui::TextColored(kAccent, "PLAYERS");
                        ImGui::SameLine(0.0f, 30.0f * scale);
                        ImGui::TextDisabled("%d / %d seated", room.seated(), room.maxPlayers);
                        const float rowHeight = 44.0f * scale;
                        ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, kHeaderRow);
                        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(8.0f * scale, 0.0f));
                        if (ImGui::BeginTable("seats", 6, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_NoPadOuterX))
                        {
                            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 30.0f * scale);
                            ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed, 60.0f * scale);
                            ImGui::TableSetupColumn("Player", ImGuiTableColumnFlags_WidthStretch);
                            ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 130.0f * scale);
                            ImGui::TableSetupColumn("Latency", ImGuiTableColumnFlags_WidthFixed, 100.0f * scale);
                            ImGui::TableSetupColumn("Kick", ImGuiTableColumnFlags_WidthFixed, 56.0f * scale);
                            ImGui::TableNextRow(ImGuiTableRowFlags_Headers, 34.0f * scale);
                            for (int c = 0; c < 6; ++c)
                            {
                                ImGui::TableSetColumnIndex(c);
                                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 7.0f * scale);
                                ImGui::TableHeader(ImGui::TableGetColumnName(c));
                            }
                            for (int s = 0; s < room.maxPlayers; ++s)
                            {
                                const net::Seat &seat = room.seats[s];
                                const bool taken = seat.state != net::Seat::State::Open;
                                ImGui::PushID(s);
                                ImGui::TableNextRow(ImGuiTableRowFlags_None, rowHeight);
                                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0,
                                                       ImGui::GetColorU32(taken ? kBackground : ImVec4(0.085f, 0.105f, 0.155f, 1.0f)));
                                ImGui::TableSetColumnIndex(0);
                                const float top = ImGui::GetCursorPosY(), middle = top + (rowHeight - ImGui::GetTextLineHeight()) * 0.5f;
                                // The whole row: dragged by the host onto another seat.
                                ImGui::Selectable("##row", false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                                  ImVec2(0, rowHeight));
                                if (room.hosting && taken && ImGui::BeginDragDropSource())
                                {
                                    ImGui::SetDragDropPayload("SEAT", &s, sizeof s);
                                    ImGui::Text("Move %s", seat.name.c_str());
                                    ImGui::EndDragDropSource();
                                }
                                if (room.hosting && ImGui::BeginDragDropTarget())
                                {
                                    if (const ImGuiPayload *p = ImGui::AcceptDragDropPayload("SEAT"))
                                        session.move(*static_cast<const int *>(p->Data), s);
                                    ImGui::EndDragDropTarget();
                                }
                                const ImVec2 cell = ImGui::GetItemRectMin();
                                drawHandle(ImVec2(cell.x + 13.0f * scale, cell.y + rowHeight * 0.5f), 16.0f * scale,
                                           ImGui::GetColorU32(room.hosting && taken ? kDim : kBorder));
                                ImGui::TableSetColumnIndex(1);
                                ImGui::SetCursorPosY(middle);
                                ImGui::Text("P%d", s + 1);
                                ImGui::TableSetColumnIndex(2);
                                ImGui::SetCursorPosY(middle);
                                if (taken)
                                {
                                    ImGui::TextUnformatted(seat.name.c_str());
                                    if (s == room.mySeat)
                                    {
                                        ImGui::SameLine();
                                        ImGui::TextDisabled("(you)");
                                    }
                                }
                                else
                                    ImGui::TextDisabled("Open slot");
                                ImGui::TableSetColumnIndex(3);
                                ImGui::SetCursorPosY(middle);
                                switch (seat.state)
                                {
                                case net::Seat::State::Host: ImGui::TextColored(kGood, "Host"); break;
                                case net::Seat::State::Ready: ImGui::TextColored(kGood, "Ready"); break;
                                case net::Seat::State::Joined: ImGui::TextUnformatted("Joined"); break;
                                case net::Seat::State::Joining: ImGui::TextDisabled("Connecting"); break;
                                default: ImGui::TextDisabled("Waiting"); break;
                                }
                                ImGui::TableSetColumnIndex(4);
                                ImGui::SetCursorPosY(middle);
                                if (taken && seat.ping >= 0)
                                    ImGui::Text("%d ms", seat.ping);
                                else
                                    ImGui::TextDisabled("-");
                                ImGui::TableSetColumnIndex(5);
                                const float side = 34.0f * scale;
                                ImGui::SetCursorPosY(top + (rowHeight - side) * 0.5f);
                                const bool canKick = room.hosting && taken && s != room.mySeat;
                                ImGui::BeginDisabled(!canKick);
                                if (ImGui::Button("##kick", ImVec2(side, side)))
                                    session.kick(s);
                                if (canKick && ImGui::IsItemHovered())
                                    ImGui::SetTooltip("Remove %s from the lobby", seat.name.c_str());
                                ImGui::EndDisabled();
                                drawBoot(ImGui::GetItemRectMin(), side, ImGui::GetColorU32(canKick ? kText : kDim));
                                ImGui::PopID();
                            }
                            ImGui::EndTable();
                        }
                        ImGui::PopStyleVar();
                        ImGui::PopStyleColor();
                        ImGui::Spacing();
                        ImGui::PushTextWrapPos(0.0f);
                        if (room.unlockAll)
                            ImGui::TextColored(kAccent, "Unlock Everything is on for this match (the host's choice): every fighter and arena "
                                                        "is open to everyone.");
                        else
                            ImGui::TextColored(kAccent, "Unlock Everything is off (the host's choice): fighters and arenas are as the host's "
                                                        "memory card has them.");
                        ImGui::Spacing();
                        ImGui::TextColored(kGood, "Everyone plays on a copy of the host's memory card: your own cards are not touched.");
                        ImGui::TextColored(kGood, "Online matches are 4:3, whatever Widescreen is set to.");
                        ImGui::Spacing();
                        ImGui::TextDisabled(room.hosting ? "Drag a row to move a player to another seat." : "The host can move players between seats.");
                        if (room.hosting && !choices.lobbyAddress.empty())
                        {
                            const std::string at = choices.lobbyAddress + ":" + std::to_string(choices.netPort);
                            ImGui::AlignTextToFramePadding();
                            ImGui::TextDisabled("Friends join directly at %s", at.c_str());
                            ImGui::SameLine();
                            if (ImGui::SmallButton(copied == at ? "Copied" : "Copy"))
                                SDL_SetClipboardText(at.c_str()), copied = at;
                        }
                        if (const std::string m = session.message(); m.find("firewall") != std::string::npos)
                            ImGui::TextColored(kBad, "%s", m.c_str());
                        ImGui::PopTextWrapPos();
                        ImGui::EndChild();

                        ImGui::SameLine(0.0f, gap);
                        ImGui::BeginChild("chatSide", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
                        ImGui::TextColored(kAccent, "CHAT");
                        const float inputHeight = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * scale, 12.0f * scale));
                        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * scale);
                        ImGui::BeginChild("lines", ImVec2(0, -inputHeight), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                        ImGui::PopStyleVar(2);
                        ImGui::PushTextWrapPos(0.0f);
                        if (room.chat.empty())
                            ImGui::TextDisabled("Say hello - everyone in the room sees this.");
                        for (const net::ChatLine &l : room.chat)
                        {
                            if (l.from.empty())
                                ImGui::TextDisabled("%s", l.text.c_str());
                            else
                            {
                                ImGui::TextColored(kAccent, "%s:", l.from.c_str());
                                ImGui::SameLine();
                                ImGui::TextUnformatted(l.text.c_str());
                            }
                        }
                        ImGui::PopTextWrapPos();
                        if (room.chatCount != chatSeen)
                        {
                            chatSeen = room.chatCount;
                            ImGui::SetScrollHereY(1.0f);
                        }
                        ImGui::EndChild();
                        const float send = 80.0f * scale;
                        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - send - ImGui::GetStyle().ItemSpacing.x);
                        if (chatFocus)
                            ImGui::SetKeyboardFocusHere(), chatFocus = false;
                        const bool entered = ImGui::InputTextWithHint("##say", "Message the lobby...", chatField.data(), chatField.size(),
                                                                      ImGuiInputTextFlags_EnterReturnsTrue);
                        ImGui::SameLine();
                        if ((ImGui::Button("Send", ImVec2(send, 0)) || entered) && chatField[0])
                        {
                            session.chat(chatField.data());
                            chatField[0] = 0;
                            chatFocus = true;
                        }
                        ImGui::EndChild();
                        break;
                    }

                    if (netView == NetView::Choose)
                    {
                        // ---- How to play ----
                        ImGui::TextDisabled("How do you want to play? You can change this any time by coming back here.");
                        ImGui::Spacing();
                        ImGui::Spacing();
                        const float gap = 34.0f * scale;
                        const ImVec2 size(std::min(560.0f * scale, (ImGui::GetContentRegionAvail().x - gap) * 0.5f), 200.0f * scale);
                        if (card("lan", "LAN / Direct IP",
                                 "Play with someone on your network or VPN (Radmin VPN, Tailscale), or connect straight to an address "
                                 "they give you. No account, no lobby server.",
                                 size))
                            netView = NetView::Lobbies, foundAt = 0;
                        ImGui::SameLine(0.0f, gap);
                        ImGui::BeginDisabled();
                        card("internet", "Online Netplay",
                             "Find players anywhere through a lobby server. Coming later: this port has no lobby server yet, so "
                             "use LAN / Direct IP with a VPN to play over the internet.",
                             size);
                        ImGui::EndDisabled();
                        break;
                    }

                    // ---- The lobbies on this PC's networks ----
                    finder.poll();
                    if (foundAt == 0 || SDL_GetTicks() - foundAt > 3000)
                    {
                        std::vector<std::string> also;
                        if (!choices.onlineAddress.empty())
                            also.push_back(choices.onlineAddress);
                        finder.refresh(also);
                        foundAt = SDL_GetTicks();
                    }
                    const std::vector<net::Lobby> lobbies = finder.lobbies();
                    const bool busy = phase == net::Phase::Working;
                    ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, kHeaderRow);
                    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(8.0f * scale, 0.0f));
                    if (ImGui::BeginTable("lobbies", 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_NoPadOuterX))
                    {
                        ImGui::TableSetupColumn("Lobby", ImGuiTableColumnFlags_WidthStretch);
                        ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthFixed, 130.0f * scale);
                        ImGui::TableSetupColumn("Latency", ImGuiTableColumnFlags_WidthFixed, 130.0f * scale);
                        ImGui::TableSetupColumn("Join", ImGuiTableColumnFlags_WidthFixed, 130.0f * scale);
                        ImGui::TableNextRow(ImGuiTableRowFlags_Headers, 34.0f * scale);
                        for (int c = 0; c < 4; ++c)
                        {
                            ImGui::TableSetColumnIndex(c);
                            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 7.0f * scale);
                            ImGui::TableHeader(ImGui::TableGetColumnName(c));
                        }
                        const float rowHeight = 44.0f * scale;
                        for (size_t i = 0; i < lobbies.size(); ++i)
                        {
                            const net::Lobby &l = lobbies[i];
                            ImGui::PushID(static_cast<int>(i));
                            ImGui::TableNextRow(ImGuiTableRowFlags_None, rowHeight);
                            ImGui::TableSetColumnIndex(0);
                            const float top = ImGui::GetCursorPosY(), middle = top + (rowHeight - ImGui::GetTextLineHeight()) * 0.5f;
                            ImGui::SetCursorPosY(middle);
                            ImGui::TextUnformatted(l.name.c_str());
                            ImGui::SameLine();
                            ImGui::TextDisabled("%s%s", l.password ? "(password)  " : "", ("by " + l.host).c_str());
                            ImGui::TableSetColumnIndex(1);
                            ImGui::SetCursorPosY(middle);
                            ImGui::Text("%d / %d", l.players, l.maxPlayers);
                            ImGui::TableSetColumnIndex(2);
                            ImGui::SetCursorPosY(middle);
                            ImGui::Text("%d ms", std::max(l.ping, 0));
                            ImGui::TableSetColumnIndex(3);
                            ImGui::SetCursorPosY(top + (rowHeight - ImGui::GetFrameHeight()) * 0.5f);
                            ImGui::BeginDisabled(busy || !l.sameBuild || !l.open || !disc.ready);
                            if (ImGui::Button(!l.sameBuild ? "Other version" : !l.open ? "Full" : "Join", ImVec2(-1.0f, 0)))
                            {
                                joining = l.address;
                                if (l.password)
                                    joinPassword[0] = 0, wantPopup = "Lobby password";
                                else
                                    session.join(l.address, "", netSetup());
                            }
                            ImGui::EndDisabled();
                            ImGui::PopID();
                        }
                        ImGui::EndTable();
                    }
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor();
                    ImGui::Spacing();
                    if (lobbies.empty())
                        ImGui::TextUnformatted(finder.asking() ? "Looking for lobbies..." : "No lobbies yet - host one.");
                    ImGui::Spacing();
                    if (phase != net::Phase::Idle)
                    {
                        const std::string m = session.message();
                        if (busy && ImGui::Button("Cancel"))
                            session.cancel();
                        if (busy)
                            ImGui::SameLine();
                        ImGui::PushTextWrapPos(0.0f);
                        ImGui::TextColored(phase == net::Phase::Failed ? kBad : kText, "%s", m.c_str());
                        ImGui::PopTextWrapPos();
                    }
                    ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), ImGui::GetWindowHeight() - 3.2f * ImGui::GetTextLineHeightWithSpacing()));
                    ImGui::PushTextWrapPos(0.0f);
                    ImGui::TextDisabled("Lobbies on your home network and on Radmin VPN show here by themselves. A friend on Tailscale: "
                                        "Join Direct with their address. Everyone needs the same version of this game and their own "
                                        "disc.");
                    ImGui::PopTextWrapPos();
                    break;
                }
                case Page::Cards:
                {
                    const float gap = ImGui::GetStyle().ItemSpacing.x;
                    const ImVec2 panelSize((ImGui::GetContentRegionAvail().x - gap) * 0.5f, 318.0f * scale);
                    for (size_t slot = 0; slot < 2; ++slot)
                    {
                        if (slot)
                            ImGui::SameLine();
                        ImGui::PushID(static_cast<int>(slot));
                        ImGui::PushStyleColor(ImGuiCol_ChildBg, kBackground);
                        ImGui::BeginChild("slot", panelSize, ImGuiChildFlags_Borders);
                        ImGui::PopStyleColor();
                        const std::string chosen = choices.cards[slot];
                        const auto found = std::find_if(cards.begin(), cards.end(), [&](const Card &c) { return c.id == chosen; });
                        const ImVec2 at = ImGui::GetCursorScreenPos();
                        const float height = 120.0f * scale, left = height * 0.74f + 18.0f * scale;
                        drawCard(at, height, chosen != kNoCard);
                        ImGui::SetCursorScreenPos(ImVec2(at.x + left, at.y));
                        ImGui::BeginGroup();
                        ImGui::TextColored(kAccent, "MEMORY CARD SLOT %d", static_cast<int>(slot) + 1);
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::BeginCombo("##card", cardName(chosen).c_str()))
                        {
                            const auto option = [&](const std::string &id, const std::string &label) {
                                if (ImGui::Selectable(label.c_str(), id == chosen) && id != chosen)
                                {
                                    insertCard(choices, slot, id);
                                    cardStatus = cardName(id) + (id == kNoCard ? " in slot " : " is in slot ") + std::to_string(slot + 1) + ".";
                                    keepCards();
                                }
                                if (id == chosen)
                                    ImGui::SetItemDefaultFocus();
                            };
                            for (const Card &c : cards)
                                option(c.id, cardName(c.id) + (choices.cards[1 - slot] == c.id ? "  (in slot " + std::to_string(2 - slot) + ": swaps)" : "") +
                                                 "##" + c.id);
                            option(kNoCard, "No card");
                            ImGui::EndCombo();
                        }
                        if (found != cards.end())
                            ImGui::TextDisabled("%u KB free", kCardKilobytes - std::min(kCardKilobytes, found->usedKilobytes));
                        else
                            ImGui::TextDisabled("The slot is empty.");
                        ImGui::EndGroup();
                        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + height + 12.0f * scale));
                        ImGui::Separator();
                        ImGui::BeginChild("saves", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
                        if (found == cards.end())
                            ImGui::TextWrapped(slot == 0 ? "The game saves to slot 1: with no card here your progress is not kept."
                                                          : "The game does not need a card here.");
                        else if (found->saves.empty())
                            ImGui::TextDisabled("No saves on this card.");
                        else
                            for (const Save &s : found->saves)
                            {
                                ImGui::TextUnformatted(s.title.c_str());
                                ImGui::SameLine();
                                ImGui::TextDisabled("%u KB", s.kilobytes);
                            }
                        ImGui::EndChild();
                        ImGui::EndChild();
                        ImGui::PopID();
                    }
                    ImGui::SetNextItemWidth(260.0f * scale);
                    const bool entered = ImGui::InputTextWithHint("##new", "Name of a new card", newCard.data(), newCard.size(),
                                                                  ImGuiInputTextFlags_EnterReturnsTrue);
                    ImGui::SameLine();
                    if (ImGui::Button("Create card") || entered)
                    {
                        const std::string name = newCard.data(), id = "cards/" + name;
                        std::error_code ec;
                        if (!goodCardName(name))
                            cardStatus = "A card's name is letters, digits, spaces, - and _.";
                        else if (std::filesystem::exists(cardFolder(id), ec))
                            cardStatus = "There is a card called " + name + " already.";
                        else if (!std::filesystem::create_directories(cardFolder(id), ec))
                            cardStatus = "Could not make " + cardFolder(id).string();
                        else
                        {
                            cards = readCards(choices);
                            cardStatus = "Made " + name + ": choose it in slot 1 or 2.";
                            newCard.fill(0);
                        }
                    }
                    if (!cardStatus.empty())
                    {
                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", cardStatus.c_str());
                    }
                    ImGui::TextDisabled("Shrek SuperSlam loads and saves its game on the card in slot 1. Cards are folders in");
                    ImGui::TextDisabled("%s.", bozo::app::userDirectory().string().c_str());
                    break;
                }
                case Page::Disc:
                {
                    ImGui::TextWrapped("The files setup extracted from your disc image, each hashed (SHA-1): the executable "
                                       "against the known release (or setup's record, if setup accepted another revision), "
                                       "the IOP modules against what setup recorded.");
                    if (ImGui::BeginTable("files", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                                          ImGuiTableFlags_SizingStretchProp))
                    {
                        ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthFixed, 130.0f * scale);
                        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 110.0f * scale);
                        ImGui::TableSetupColumn("SHA-1");
                        ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, 200.0f * scale);
                        ImGui::TableHeadersRow();
                        for (const FileCheck &f : disc.files)
                        {
                            ImGui::TableNextRow();
                            ImGui::TableNextColumn();
                            ImGui::TextUnformatted(f.name.c_str());
                            ImGui::TableNextColumn();
                            if (f.state != State::Missing)
                                ImGui::Text("%llu", static_cast<unsigned long long>(f.bytes));
                            ImGui::TableNextColumn();
                            ImGui::TextDisabled("%s", f.sha.empty() ? "-" : f.sha.c_str());
                            ImGui::TableNextColumn();
                            switch (f.state)
                            {
                            case State::Ok: ImGui::TextColored(kGood, "matches %s", f.against.c_str()); break;
                            case State::Missing: ImGui::TextColored(kBad, "missing"); break;
                            case State::Mismatch: ImGui::TextColored(kBad, "differs from %s", f.against.c_str()); break;
                            case State::Unchecked: ImGui::TextDisabled("present"); break;
                            }
                        }
                        ImGui::EndTable();
                    }
                    if (ImGui::Button("Check again"))
                        disc = checkDisc(discDir, iso);
                    ImGui::TextDisabled("To use another copy, run scripts/setup.sh with its .iso, .cue, .bin or .chd.");
                    break;
                }
                case Page::Debug:
                {
                    ImGui::Checkbox("Show the game's own debug output (printf)", &choices.gameOutput);
                    ImGui::Checkbox("Print a report when the game ends (library calls, threads)", &choices.statsReport);
                    ImGui::Checkbox("Print the window's frame timing every 2 seconds", &choices.windowStats);
                    ImGui::SeparatorText("Frame captures");
                    ImGui::SetNextItemWidth(320.0f * scale);
                    ImGui::InputTextWithHint("Frames", "300,900", captures.data(), captures.size());
                    ImGui::SetNextItemWidth(320.0f * scale);
                    ImGui::InputTextWithHint("Folder", "the current folder", captureDir.data(), captureDir.size());
                    ImGui::TextDisabled("The window's picture is saved as a PNG after each frame listed. Captures are pictures "
                                        "of your game: keep them out of any repository.");
                    ImGui::TextDisabled("Output goes to the console and to the logs folder in %s.",
                                        bozo::app::userDirectory().string().c_str());
                    choices.captures = captures.data();
                    choices.captureDir = captureDir.data();
                    if (ImGui::Button("Save"))
                        debugStatus = save(choices) ? "saved to " + iniPath().string() : "could not write " + iniPath().string();
                    if (!debugStatus.empty())
                    {
                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", debugStatus.c_str());
                    }
                    break;
                }
                case Page::Mods:
                {
                    namespace video = bozo::app::video;
                    video::Settings &vs = video::edited();
                    bool videoChanged = false, choicesChanged = false;
                    // A texture pack's video.ini setting: the folder of the package, "" (texture_pack in the user folder) or "off".
                    const auto packOn = [&] { return !video::texturePackFolder(vs.texturePack).empty(); };
                    const std::vector<Feature> features = {
                        {"Cheats", "Unlock Everything",
                         "Every arena and character open from the start: the game's own developer switch, set while you play. "
                         "Nothing about it is written to your memory card, so turning it off puts your own progress back. "
                         "Online, the host's choice counts for everyone.",
                         [&] { return choices.unlockAll; }, [&](bool on) { choices.unlockAll = on, choicesChanged = true; }, nullptr},
                        {"Visual", "HD Texture Packs",
                         "Replaces the game's textures with your own pictures: a pack is a folder of <identity>.png files. Install one "
                         "with Install texture pack, then choose it here. The F2 settings window can dump the game's textures to make one.",
                         packOn,
                         [&](bool on) {
                             vs.texturePack = !on ? std::string("off") : packages.empty() ? std::string() : packages.front().folder.string();
                             videoChanged = true;
                         },
                         [&] {
                             std::vector<std::string> names{"texture_pack (in the user folder)"};
                             int index = 0;
                             for (size_t i = 0; i < packages.size(); ++i)
                             {
                                 names.push_back(packages[i].name);
                                 if (vs.texturePack == packages[i].folder.string())
                                     index = static_cast<int>(i + 1);
                             }
                             std::vector<const char *> items;
                             for (const std::string &n : names)
                                 items.push_back(n.c_str());
                             ImGui::BeginDisabled(!packOn());
                             const bool changed = optionCombo("Pack", index, items.data(), static_cast<int>(items.size()), 260.0f * scale, 300.0f * scale);
                             ImGui::EndDisabled();
                             if (changed)
                                 vs.texturePack = index == 0 ? std::string() : packages[static_cast<size_t>(index - 1)].folder.string();
                             return changed;
                         }},
                        {"Visual", "Texture Upscaling",
                         "Draws the game's textures from copies made two or four times as large, so they stay crisp at high "
                         "resolutions. Edge keeps hard edges sharp; Smooth is bicubic.",
                         [&] { return vs.textureUpscale.on(); },
                         [&](bool on) { vs.textureUpscale.factor = on ? 2 : 1, videoChanged = true; },
                         [&] {
                             static const char *const sizes[] = {"2x", "4x"}, *const filters[] = {"Edge", "Smooth"};
                             int size = vs.textureUpscale.factor >= 4 ? 1 : 0;
                             int filter = vs.textureUpscale.filter == bozo::render::UpscaleFilter::Smooth ? 1 : 0;
                             ImGui::BeginDisabled(!vs.textureUpscale.on());
                             bool changed = optionCombo("Size", size, sizes, 2, 260.0f * scale, 300.0f * scale);
                             changed |= optionCombo("Filter", filter, filters, 2, 260.0f * scale, 300.0f * scale);
                             ImGui::EndDisabled();
                             if (changed)
                             {
                                 vs.textureUpscale.factor = size ? 4 : 2;
                                 vs.textureUpscale.filter = filter ? bozo::render::UpscaleFilter::Smooth : bozo::render::UpscaleFilter::Edge;
                             }
                             return changed;
                         }},
                        {"Visual", "Texture Smoothing",
                         "Stops distant textures shimmering: trilinear filtering, or anisotropic for floors seen at a low angle. "
                         "Off samples them as the PS2 does.",
                         [&] { return vs.textureSmoothing > 0; },
                         [&](bool on) { vs.textureSmoothing = on ? 1 : 0, videoChanged = true; },
                         [&] {
                             static const char *const levels[] = {"Trilinear", "2x anisotropic", "4x anisotropic", "8x anisotropic", "16x anisotropic"};
                             int level = vs.textureSmoothing >= 16 ? 4 : vs.textureSmoothing >= 8 ? 3 : vs.textureSmoothing >= 4 ? 2
                                       : vs.textureSmoothing >= 2 ? 1 : 0;
                             ImGui::BeginDisabled(vs.textureSmoothing == 0);
                             const bool changed = optionCombo("Filtering", level, levels, 5, 260.0f * scale, 300.0f * scale);
                             ImGui::EndDisabled();
                             if (changed)
                                 vs.textureSmoothing = level == 0 ? 1 : 1 << level;
                             return changed;
                         }},
                        {"Visual", "Sharp Pixels",
                         "The menus, the HUD and the fonts magnified evenly, every texel the same width, instead of some a pixel "
                         "wider than others when the window is not a whole multiple of the PS2's picture.",
                         [&] { return vs.sharpPixels; }, [&](bool on) { vs.sharpPixels = on, videoChanged = true; }, nullptr},
                        {"Display", "Widescreen",
                         "Shows more of the arena at the sides, for 16:9, 16:10 and ultrawide (21:9, 32:9) screens: the game's "
                         "camera is made wider, not stretched. The HUD keeps its shape in the middle; the menus, loading "
                         "pictures and movies, made for 4:3, stay 4:3 with black bars, and some menu backdrops end before the "
                         "edges. Online matches are always 4:3, so both players see the same game.",
                         [&] { return aspectValue(choices.aspect) > 0.0f; },
                         [&](bool on) { choices.aspect = on ? "16:9" : "4:3", choicesChanged = true; },
                         [&] {
                             static const char *const shapes[] = {"16:9", "16:10", "21:9 (ultrawide)", "32:9 (super ultrawide)"};
                             static const char *const values[] = {"16:9", "16:10", "21:9", "32:9"};
                             int shape = 0;
                             for (int i = 0; i < 4; ++i)
                                 if (choices.aspect == values[i])
                                     shape = i;
                             ImGui::BeginDisabled(aspectValue(choices.aspect) == 0.0f);
                             const bool changed = optionCombo("Shape", shape, shapes, 4, 260.0f * scale, 300.0f * scale);
                             ImGui::EndDisabled();
                             if (changed)
                                 choices.aspect = values[shape], choicesChanged = true;
                             return false; // not video.ini's
                         }},
                        {"Display", "Anti-aliasing",
                         "Smooths the jagged edges of the 3D with several samples a pixel (MSAA).",
                         [&] { return vs.antiAliasing > 0; },
                         [&](bool on) { vs.antiAliasing = on ? 4 : 0, videoChanged = true; },
                         [&] {
                             static const char *const samples[] = {"2x", "4x", "8x"};
                             int index = vs.antiAliasing >= 8 ? 2 : vs.antiAliasing >= 4 ? 1 : 0;
                             ImGui::BeginDisabled(vs.antiAliasing == 0);
                             const bool changed = optionCombo("Samples", index, samples, 3, 260.0f * scale, 300.0f * scale);
                             ImGui::EndDisabled();
                             if (changed)
                                 vs.antiAliasing = 2 << index;
                             return changed;
                         }},
                        {"Display", "Monitor Frame Rate",
                         "On a monitor faster than 60 Hz, frames are drawn in between the game's so motion looks smoother. The "
                         "game itself still runs at its own 60; the picture is one frame later.",
                         [&] { return vs.frameRate < 0; }, [&](bool on) { vs.frameRate = on ? -1 : 0, videoChanged = true; }, nullptr},
                        {"Diagnostics", "Game Debug Output",
                         "The game's own debug messages, in the console and the log in the logs folder.",
                         [&] { return choices.gameOutput; }, [&](bool on) { choices.gameOutput = on, choicesChanged = true; }, nullptr},
                        {"Diagnostics", "Frame Timing Log",
                         "The frame rate, the frame times and the sound queue, written to the log every 2 seconds: useful in a "
                         "report about stutter or crackling.",
                         [&] { return choices.windowStats; }, [&](bool on) { choices.windowStats = on, choicesChanged = true; }, nullptr},
                    };

                    // The two tabs, then Install, Disable all and the search.
                    if (roundTab("Features", !modPackagesTab, scale))
                        modPackagesTab = false;
                    ImGui::SameLine(0.0f, 24.0f * scale);
                    if (roundTab("Installed packages", modPackagesTab, scale))
                        modPackagesTab = true, packages = readPackages();
                    ImGui::Spacing();
                    if (ImGui::Button("Install texture pack"))
                    {
                        std::error_code ec;
                        std::filesystem::create_directories(modsFolder(), ec);
                        SDL_ShowOpenFolderDialog(folderPicked, nullptr, window, nullptr, false);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Disable all"))
                        for (const Feature &f : features)
                            if (f.on())
                                f.set(false);
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(std::min(440.0f * scale, ImGui::GetContentRegionAvail().x));
                    ImGui::InputTextWithHint("##search", "Search features, groups, packages...", modSearch.data(), modSearch.size());
                    const std::string search = modSearch.data();
                    {
                        std::string picked;
                        {
                            std::lock_guard<std::mutex> lock(g_pickMutex);
                            picked.swap(g_picked);
                        }
                        if (!picked.empty())
                        {
                            modStatus = installPackage(std::filesystem::u8path(picked));
                            packages = readPackages();
                            modPackagesTab = true;
                        }
                    }
                    if (!modStatus.empty())
                        ImGui::TextColored(kDim, "%s", modStatus.c_str());
                    ImGui::Spacing();

                    const float gap = 18.0f * scale;
                    const float listWidth = std::max(260.0f * scale, ImGui::GetContentRegionAvail().x * 0.34f);
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, kBackground);
                    if (!modPackagesTab)
                    {
                        ImGui::BeginChild("features", ImVec2(listWidth, 0), ImGuiChildFlags_Borders);
                        const char *group = nullptr;
                        bool open = true;
                        for (const Feature &f : features)
                        {
                            if (!containsText(f.name, search) && !containsText(f.group, search))
                                continue;
                            if (!group || std::strcmp(group, f.group) != 0)
                            {
                                group = f.group;
                                ImGui::SetNextItemOpen(true, ImGuiCond_Once);
                                open = ImGui::CollapsingHeader(group);
                            }
                            if (!open)
                                continue;
                            ImGui::PushID(f.name);
                            bool on = f.on();
                            if (ImGui::Checkbox("##on", &on))
                                f.set(on), modChosen = f.name;
                            ImGui::SameLine();
                            if (ImGui::Selectable(f.name, modChosen == f.name))
                                modChosen = f.name;
                            ImGui::PopID();
                        }
                        ImGui::EndChild();
                        ImGui::SameLine(0.0f, gap);
                        ImGui::BeginChild("details", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                        for (const Feature &f : features)
                        {
                            if (modChosen != f.name)
                                continue;
                            ImGui::TextColored(kAccent, "%s", f.name);
                            ImGui::SameLine(0.0f, 20.0f * scale);
                            ImGui::TextColored(kDim, "%s", f.group);
                            ImGui::TextColored(kDim, "Built into Shrek SuperSlam Recomp");
                            ImGui::TextColored(f.on() ? kGood : kDim, f.on() ? "On" : "Off");
                            ImGui::TextWrapped("%s", f.about);
                            ImGui::Spacing();
                            ImGui::Separator();
                            ImGui::TextColored(kAccent, "General");
                            ImGui::Separator();
                            if (f.options)
                                videoChanged |= f.options();
                            else
                                ImGui::TextDisabled("Nothing more to set: on or off.");
                        }
                        ImGui::EndChild();
                    }
                    else
                    {
                        ImGui::BeginChild("packages", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                        ImGui::TextColored(kDim, "Texture packs in %s", modsFolder().string().c_str());
                        ImGui::Spacing();
                        bool any = false;
                        for (const ModPackage &p : packages)
                        {
                            if (!containsText(p.name, search))
                                continue;
                            any = true;
                            ImGui::PushID(p.name.c_str());
                            const bool used = packOn() && vs.texturePack == p.folder.string();
                            ImGui::AlignTextToFramePadding();
                            ImGui::TextColored(used ? kAccent : kText, "%s", p.name.c_str());
                            ImGui::SameLine(320.0f * scale);
                            ImGui::TextColored(kDim, "%zu pictures", p.pictures);
                            ImGui::SameLine(480.0f * scale);
                            ImGui::BeginDisabled(used);
                            if (ImGui::Button(used ? "In use" : "Use"))
                                vs.texturePack = p.folder.string(), videoChanged = true;
                            ImGui::EndDisabled();
                            ImGui::SameLine();
                            if (ImGui::Button("Open folder"))
                                SDL_OpenURL(("file:///" + p.folder.generic_string()).c_str());
                            ImGui::PopID();
                        }
                        if (!any)
                            ImGui::TextWrapped(packages.empty() ? "No texture packs installed yet. Install texture pack copies a folder of "
                                                                  "<identity>.png replacements here."
                                                                : "No package matches the search.");
                        ImGui::EndChild();
                    }
                    ImGui::PopStyleColor();
                    if (videoChanged && !video::save())
                        modStatus = "Could not write " + video::configPath();
                    if (choicesChanged && !save(choices))
                        modStatus = "Could not write " + iniPath().string();
                    break;
                }
                }
                ImGui::EndChild();

                // Footer: the line, then PLAY at the bottom right (Netplay: its own buttons).
                accentLine();
                const ImVec2 play_size(190.0f * scale, 44.0f * scale);
                const net::Phase netPhase = session.phase();
                if (page == Page::Online && netPhase == net::Phase::InRoom)
                {
                    const ImVec2 button(150.0f * scale, play_size.y);
                    if (redButton("Leave Lobby", button))
                        session.cancel(), netView = NetView::Lobbies, foundAt = 0;
                    ImGui::SameLine();
                    if (ImGui::Button("Settings", button))
                        page = Page::Controls, back = Page::Online;
                    ImGui::SameLine();
                    if (ImGui::Button("Mods", button))
                        page = Page::Mods, back = Page::Online, packages = readPackages();
                    std::string why;
                    const bool ready = session.canStart(why);
                    ImGui::SameLine();
                    const float whyWidth = ImGui::GetContentRegionAvail().x - play_size.x - ImGui::GetStyle().ItemSpacing.x;
                    const ImVec2 whyAt = ImGui::GetCursorScreenPos();
                    if (!ready && whyWidth > 0.0f)
                    {
                        const ImVec2 textSize = ImGui::CalcTextSize(why.c_str());
                        ImGui::GetWindowDrawList()->AddText(ImVec2(whyAt.x + whyWidth - textSize.x, whyAt.y + (play_size.y - textSize.y) * 0.5f),
                                                            ImGui::GetColorU32(kDim), why.c_str());
                    }
                    ImGui::SetCursorScreenPos(ImVec2(whyAt.x + std::max(whyWidth, 0.0f) + ImGui::GetStyle().ItemSpacing.x, whyAt.y));
                    ImGui::BeginDisabled(!ready);
                    if (bigButton("PLAY", play_size))
                        session.start();
                    ImGui::EndDisabled();
                }
                else if (page == Page::Online && netView == NetView::Lobbies)
                {
                    const ImVec2 button(180.0f * scale, play_size.y);
                    const bool busy = netPhase == net::Phase::Working;
                    ImGui::BeginDisabled(busy || !disc.ready);
                    if (accentButton("Host Lobby", button))
                        fillNetFields(), wantPopup = "Host Lobby";
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    if (ImGui::Button("Network Settings", button))
                        fillNetFields(), wantPopup = "Network Settings";
                    ImGui::SameLine();
                    if (ImGui::Button("Refresh", ImVec2(110.0f * scale, play_size.y)))
                        foundAt = 0;
                    ImGui::SameLine();
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - button.x);
                    ImGui::BeginDisabled(busy || !disc.ready);
                    if (ImGui::Button("Join Direct", button))
                        fillNetFields(), joinPassword[0] = 0, wantPopup = "Join Direct";
                    ImGui::EndDisabled();
                }
                else if (page != Page::Online)
                {
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - play_size.x);
                    ImGui::BeginDisabled(!disc.ready);
                    if (focusPlay && page == Page::Home)
                    {
                        ImGui::SetKeyboardFocusHere();
                        focusPlay = false;
                    }
                    if (bigButton(disc.ready ? "PLAY" : "PLAY (disc not ready)", play_size))
                        play = true;
                    ImGui::EndDisabled();
                }

                // Netplay's dialogs.
                if (!wantPopup.empty())
                    ImGui::OpenPopup(wantPopup.c_str()), wantPopup.clear();
                const auto dialog = [&](const char *name, float width) {
                    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
                    ImGui::SetNextWindowSize(ImVec2(width * scale, 0.0f));
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * scale, 20.0f * scale));
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f * scale);
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(18.0f * scale, 11.0f * scale));
                    const bool open = ImGui::BeginPopupModal(name, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);
                    ImGui::PopStyleVar(3);
                    if (open)
                        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(16.0f * scale, 9.0f * scale));
                    return open;
                };
                const auto label = [](const char *text) {
                    ImGui::Spacing();
                    ImGui::TextDisabled("%s", text);
                };
                const auto endDialog = [] {
                    ImGui::PopStyleVar();
                    ImGui::EndPopup();
                };
                const ImVec2 dialogButton(150.0f * scale, 0.0f);
                if (dialog("Host Lobby", 620.0f))
                {
                    label("Lobby name");
                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::InputText("##name", lobbyName.data(), lobbyName.size());
                    label("Max Players");
                    static const char *const counts[] = {"2", "3", "4"};
                    int count = lobbyPlayers - 2;
                    ImGui::SetNextItemWidth(180.0f * scale);
                    if (ImGui::Combo("##players", &count, counts, 3))
                        lobbyPlayers = count + 2;
                    const std::vector<net::Address> here = net::addresses();
                    std::vector<std::string> shown;
                    for (const net::Address &a : here)
                        shown.push_back(a.network + " (" + a.ip + ")");
                    if (addressIndex >= static_cast<int>(here.size()))
                        addressIndex = 0;
                    for (size_t i = 0; i < here.size(); ++i)
                        if (here[i].ip == choices.lobbyAddress && ImGui::IsWindowAppearing())
                            addressIndex = static_cast<int>(i);
                    const float portWidth = 160.0f * scale, column = ImGui::GetContentRegionAvail().x - portWidth;
                    ImGui::Spacing();
                    const float startX = ImGui::GetCursorPosX();
                    ImGui::TextDisabled("Advertised IP Address");
                    ImGui::SameLine(startX + column);
                    ImGui::TextDisabled("Port");
                    ImGui::SetNextItemWidth(column - ImGui::GetStyle().ItemSpacing.x);
                    if (ImGui::BeginCombo("##address", here.empty() ? "This PC only" : shown[addressIndex].c_str()))
                    {
                        for (size_t i = 0; i < here.size(); ++i)
                            if (ImGui::Selectable(shown[i].c_str(), static_cast<int>(i) == addressIndex))
                                addressIndex = static_cast<int>(i);
                        ImGui::EndCombo();
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::InputText("##port", portField.data(), portField.size(), ImGuiInputTextFlags_CharsDecimal);
                    label("Password (optional)");
                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::InputText("##password", lobbyPassword.data(), lobbyPassword.size(), ImGuiInputTextFlags_Password);
                    ImGui::Spacing();
                    ImGui::Spacing();
                    if (ImGui::Button("Cancel", dialogButton))
                        ImGui::CloseCurrentPopup();
                    ImGui::SameLine();
                    const int port = std::atoi(portField.data());
                    ImGui::BeginDisabled(port <= 0 || port > 65535);
                    if (ImGui::Button("Create Lobby", ImVec2(180.0f * scale, 0.0f)))
                    {
                        choices.lobbyName = lobbyName.data();
                        choices.lobbyPlayers = lobbyPlayers;
                        choices.netPort = port;
                        choices.lobbyAddress = here.empty() ? "" : here[addressIndex].ip;
                        keepCards();
                        net::LobbySetup lobby;
                        lobby.name = choices.lobbyName;
                        lobby.players = lobbyPlayers;
                        lobby.port = static_cast<uint16_t>(port);
                        lobby.password = lobbyPassword.data();
                        session.host(netSetup(), lobby);
                        chatSeen = 0;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                    endDialog();
                }
                if (dialog("Join Direct", 620.0f))
                {
                    const float portWidth = 160.0f * scale, column = ImGui::GetContentRegionAvail().x - portWidth;
                    ImGui::Spacing();
                    const float startX = ImGui::GetCursorPosX();
                    ImGui::TextDisabled("Host's address");
                    ImGui::SameLine(startX + column);
                    ImGui::TextDisabled("Port");
                    ImGui::SetNextItemWidth(column - ImGui::GetStyle().ItemSpacing.x);
                    if (ImGui::IsWindowAppearing())
                        ImGui::SetKeyboardFocusHere();
                    bool go = ImGui::InputTextWithHint("##address", "100.101.102.103", joinAddress.data(), joinAddress.size(),
                                                       ImGuiInputTextFlags_EnterReturnsTrue);
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::InputText("##port", joinPort.data(), joinPort.size(), ImGuiInputTextFlags_CharsDecimal);
                    label("Password (if the lobby has one)");
                    ImGui::SetNextItemWidth(-1.0f);
                    go |= ImGui::InputText("##password", joinPassword.data(), joinPassword.size(),
                                           ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
                    ImGui::Spacing();
                    ImGui::PushTextWrapPos(0.0f);
                    ImGui::TextDisabled("The host's Tailscale, Radmin VPN or home network address: the host sees it in their lobby.");
                    ImGui::PopTextWrapPos();
                    ImGui::Spacing();
                    if (ImGui::Button("Cancel", dialogButton))
                        ImGui::CloseCurrentPopup();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!joinAddress[0]);
                    if ((ImGui::Button("Join", dialogButton) || go) && joinAddress[0])
                    {
                        const std::string port = joinPort[0] ? joinPort.data() : std::to_string(net::kPort);
                        choices.onlineAddress = std::string(joinAddress.data()) + (port == std::to_string(net::kPort) ? "" : ":" + port);
                        keepCards();
                        session.join(std::string(joinAddress.data()) + ":" + port, joinPassword.data(), netSetup());
                        chatSeen = 0;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                    endDialog();
                }
                if (dialog("Lobby password", 520.0f))
                {
                    label("This lobby has a password.");
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::IsWindowAppearing())
                        ImGui::SetKeyboardFocusHere();
                    const bool go = ImGui::InputText("##password", joinPassword.data(), joinPassword.size(),
                                                     ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
                    ImGui::Spacing();
                    if (ImGui::Button("Cancel", dialogButton))
                        ImGui::CloseCurrentPopup();
                    ImGui::SameLine();
                    if (ImGui::Button("Join", dialogButton) || go)
                    {
                        session.join(joining, joinPassword.data(), netSetup());
                        chatSeen = 0;
                        ImGui::CloseCurrentPopup();
                    }
                    endDialog();
                }
                if (dialog("Network Settings", 700.0f))
                {
                    label("Your name (what the others see in the room)");
                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::InputText("##name", nameField.data(), 25);
                    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
                    ImGui::Spacing();
                    ImGui::TextDisabled("Port for hosting");
                    ImGui::SameLine(half + ImGui::GetStyle().ItemSpacing.x + ImGui::GetStyle().WindowPadding.x);
                    ImGui::TextDisabled("Input delay");
                    ImGui::SetNextItemWidth(half);
                    ImGui::InputText("##port", portField.data(), portField.size(), ImGuiInputTextFlags_CharsDecimal);
                    ImGui::SameLine();
                    static const char *const delays[] = {"Automatic (from the ping)", "2 frames", "3 frames", "4 frames", "5 frames", "6 frames",
                                                         "7 frames", "8 frames", "9 frames", "10 frames", "11 frames", "12 frames"};
                    int delayIndex = choices.netDelay < 2 ? 0 : choices.netDelay - 1;
                    ImGui::SetNextItemWidth(half);
                    if (ImGui::Combo("##delay", &delayIndex, delays, 12))
                        choices.netDelay = delayIndex == 0 ? 0 : delayIndex + 1;
                    ImGui::Spacing();
                    ImGui::SeparatorText("Playing over the internet");
                    ImGui::PushTextWrapPos(0.0f);
                    ImGui::TextDisabled("Everyone needs the same VPN: Radmin VPN (join one network: its lobbies are listed by "
                                        "themselves) or Tailscale (share your PC with your friends: they Join Direct with your "
                                        "address). If Windows asks about the firewall, allow the game.");
                    ImGui::PopTextWrapPos();
                    if (ImGui::Button("Get Radmin VPN"))
                        SDL_OpenURL("https://www.radmin-vpn.com/");
                    ImGui::SameLine();
                    if (ImGui::Button("Get Tailscale"))
                        SDL_OpenURL("https://tailscale.com/download");
                    ImGui::SeparatorText("This PC's addresses");
                    const std::vector<net::Address> here = net::addresses();
                    for (size_t i = 0; i < here.size(); ++i)
                    {
                        ImGui::PushID(static_cast<int>(i));
                        if (ImGui::SmallButton(copied == here[i].ip ? "Copied" : "Copy"))
                            SDL_SetClipboardText(here[i].ip.c_str()), copied = here[i].ip;
                        ImGui::SameLine();
                        ImGui::TextUnformatted(here[i].ip.c_str());
                        ImGui::SameLine();
                        ImGui::TextColored(here[i].vpn ? kGood : kDim, "%s", here[i].network.c_str());
                        ImGui::PopID();
                    }
                    if (here.empty())
                        ImGui::TextDisabled("This PC is on no network.");
                    ImGui::Spacing();
                    if (ImGui::Button("Done", dialogButton))
                    {
                        std::string name = nameField.data();
                        while (!name.empty() && name.back() == ' ')
                            name.pop_back();
                        choices.playerName = name == playerName(Choices{}) ? "" : name;
                        if (const int port = std::atoi(portField.data()); port > 0 && port < 65536)
                            choices.netPort = port;
                        keepCards();
                        ImGui::CloseCurrentPopup();
                    }
                    endDialog();
                }
                ImGui::End();
            });
            if (autoplay && shotFrames == 0 && disc.ready)
                play = true;
            if (shot && *shot && ++shotFrames == (clicks.empty() ? 10 : kClicksFrom) + 8 * static_cast<int>(clicks.size()) + 6 + shotWait)
            {
                using ReadPixels = void (*)(int, int, int, int, unsigned, unsigned, void *); // x64: one calling convention
                const auto readPixels = reinterpret_cast<ReadPixels>(SDL_GL_GetProcAddress("glReadPixels"));
                int w = 0, h = 0;
                SDL_GetWindowSizeInPixels(window, &w, &h);
                std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4), rows(pixels.size());
                if (readPixels)
                    readPixels(0, 0, w, h, 0x1908 /* GL_RGBA */, 0x1401 /* GL_UNSIGNED_BYTE */, pixels.data());
                for (int y = 0; y < h; ++y) // GL's rows are bottom-up
                    std::memcpy(&rows[static_cast<size_t>(y) * w * 4], &pixels[static_cast<size_t>(h - 1 - y) * w * 4],
                                static_cast<size_t>(w) * 4);
                const bool ok = bozo::app::writePng(shot, rows.data(), static_cast<uint32_t>(w), static_cast<uint32_t>(h));
                std::fprintf(stderr, "shrek-recomp: launcher picture %s %s\n", ok ? "saved to" : "could not be saved to", shot);
                quit = true;
            }
            SDL_GL_SwapWindow(window);
        }
        if (session.phase() == net::Phase::Ready && !quit)
            play = true;
        if (play)
            save(choices); // the cards, and the debug options as last used
        panel.shutdown();
        SDL_GL_DestroyContext(context);
        if (play)
            g_kept = window; // until the game's window opens (handOver)
        else
            SDL_DestroyWindow(window);
        return play;
    }
}
