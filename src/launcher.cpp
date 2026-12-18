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
        // The known release's executable (scripts/disc.py KNOWN_SHA1); the modules against what setup recorded.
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
            case Page::Online: return "PLAY ONLINE";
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
        int clickFrame = 0;
        std::string debugStatus, cardStatus;
        std::vector<Card> cards = readCards(choices);
        std::array<char, 25> newCard{};
        // Online: this PC's addresses (looked at again every 2 s on the page: a VPN that connects), the host's typed in.
        std::vector<net::Address> addresses = net::addresses();
        uint64_t addressesAt = SDL_GetTicks();
        std::array<char, 64> hostAddress{};
        std::snprintf(hostAddress.data(), hostAddress.size(), "%s", choices.onlineAddress.c_str());
        std::string copied;
        // The cards and the host's address are kept as soon as they are chosen, without the debug options being edited.
        const auto keepCards = [&] {
            Choices kept = load();
            kept.cards = choices.cards;
            kept.onlineAddress = choices.onlineAddress;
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
                    !panel.holdsKeyboard())
                    page = Page::Home, focusPlay = true;
            }
            if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) && session.phase() != net::Phase::Ready)
            {
                SDL_Delay(50);
                continue;
            }
            if (session.phase() == net::Phase::Ready)
                break; // met: into the game
            if (!clicks.empty() && ++clickFrame >= 10)
            {
                const int step = clickFrame - 10, index = step / 8;
                if (index < static_cast<int>(clicks.size()))
                {
                    ImGuiIO &io = ImGui::GetIO();
                    const float s = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
                    const ImVec2 at(clicks[index].x / s, clicks[index].y / s);
                    if (step % 8 == 0)
                        io.AddMousePosEvent(at.x, at.y);
                    else if (step % 8 == 2)
                        io.AddMouseButtonEvent(0, true);
                    else if (step % 8 == 4)
                        io.AddMouseButtonEvent(0, false);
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
                if (page != Page::Home)
                {
                    const float w = 90.0f * scale;
                    ImGui::SetCursorScreenPos(ImVec2(head.x + ImGui::GetContentRegionAvail().x - w, head.y + 4.0f * scale));
                    if (ImGui::Button("< Back", ImVec2(w, 0)))
                        page = Page::Home, focusPlay = true;
                    ImGui::SetCursorScreenPos(ImVec2(head.x, head.y + 58.0f * scale));
                }
                else
                {
                    // Mods, in the top right corner.
                    const float w = 90.0f * scale;
                    ImGui::SetCursorScreenPos(ImVec2(head.x + ImGui::GetContentRegionAvail().x - w, head.y + 4.0f * scale));
                    if (ImGui::Button("Mods", ImVec2(w, 0)))
                        page = Page::Mods, packages = readPackages();
                    ImGui::SetCursorScreenPos(ImVec2(head.x, head.y + 58.0f * scale));
                }
                accentLine();
                if (page != Page::Home)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
                    ImGui::TextUnformatted(pageName(page));
                    ImGui::PopStyleColor();
                }

                if (page != Page::Online && session.phase() != net::Phase::Idle)
                    session.cancel(); // left the page
                const float footer = 66.0f * scale;
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                    page == Page::Home ? ImVec2(0.0f, 0.0f) : ImVec2(18.0f * scale, 14.0f * scale));
                ImGui::BeginChild("page", ImVec2(0, -footer), ImGuiChildFlags_AlwaysUseWindowPadding,
                                  page == Page::Home ? ImGuiWindowFlags_NoBackground : ImGuiWindowFlags_None);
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
                    ImGui::TextUnformatted(disc.ready ? "Your copy's files are all there and match the known release."
                                                      : "Some files are missing or differ: see Disc check.");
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
                    if (card("online", "Play online", "With a friend on another PC, over Tailscale or Radmin VPN.", size))
                        page = Page::Online;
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
                    if (SDL_GetTicks() - addressesAt > 2000)
                    {
                        addresses = net::addresses();
                        addressesAt = SDL_GetTicks();
                    }
                    const net::Phase phase = session.phase();
                    const bool busy = phase == net::Phase::Working;
                    const auto setup = [&] {
                        net::Setup s;
                        s.cards = cardFolders(choices);
                        s.folder = cardFolder("online").string();
                        const char *all = std::getenv("SHREK_UNLOCK_ALL");
                        s.unlockAll = (all && *all == '1') || choices.unlockAll;
                        return s;
                    };
                    const float gap = ImGui::GetStyle().ItemSpacing.x;
                    const ImVec2 panelSize((ImGui::GetContentRegionAvail().x - gap) * 0.5f, 236.0f * scale);
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, kBackground);
                    ImGui::BeginChild("host", panelSize, ImGuiChildFlags_Borders);
                    ImGui::TextColored(kAccent, "HOST A GAME");
                    ImGui::TextWrapped("You are player 1, with your memory card. Give your friend one of these addresses:");
                    ImGui::BeginChild("addresses", ImVec2(0, 92.0f * scale), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
                    for (size_t i = 0; i < addresses.size(); ++i)
                    {
                        const net::Address &a = addresses[i];
                        ImGui::PushID(static_cast<int>(i));
                        if (ImGui::SmallButton(copied == a.ip ? "Copied" : "Copy"))
                        {
                            SDL_SetClipboardText(a.ip.c_str());
                            copied = a.ip;
                        }
                        ImGui::PopID();
                        ImGui::SameLine();
                        ImGui::TextUnformatted(a.ip.c_str());
                        ImGui::SameLine();
                        if (a.vpn)
                            ImGui::TextColored(kGood, "%s", a.network.c_str());
                        else
                            ImGui::TextDisabled("%s: same network only", a.network.c_str());
                    }
                    if (addresses.empty())
                        ImGui::TextDisabled("This PC is on no network.");
                    ImGui::EndChild();
                    ImGui::BeginDisabled(busy || !disc.ready);
                    if (ImGui::Button("Host game", ImVec2(150.0f * scale, 0)))
                        session.host(setup());
                    ImGui::EndDisabled();
                    ImGui::EndChild();
                    ImGui::SameLine();
                    ImGui::BeginChild("join", panelSize, ImGuiChildFlags_Borders);
                    ImGui::PopStyleColor();
                    ImGui::TextColored(kAccent, "JOIN A GAME");
                    ImGui::TextWrapped("You are player 2, on a copy of the host's memory card: your own is not touched.");
                    ImGui::BeginDisabled(busy || !disc.ready);
                    ImGui::SetNextItemWidth(-1.0f);
                    const bool entered = ImGui::InputTextWithHint("##address", "The host's address, as 100.101.102.103", hostAddress.data(),
                                                                  hostAddress.size(), ImGuiInputTextFlags_EnterReturnsTrue);
                    if (ImGui::Button("Join game", ImVec2(150.0f * scale, 0)) || entered)
                    {
                        choices.onlineAddress = hostAddress.data();
                        keepCards();
                        session.join(choices.onlineAddress, setup());
                    }
                    ImGui::EndDisabled();
                    ImGui::EndChild();

                    const std::string message = session.message();
                    if (busy)
                    {
                        if (ImGui::Button("Cancel"))
                            session.cancel();
                        ImGui::SameLine();
                    }
                    if (phase != net::Phase::Idle && !message.empty())
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, phase == net::Phase::Failed ? kBad : kText);
                        ImGui::TextWrapped("%s", message.c_str());
                        ImGui::PopStyleColor();
                    }
                    ImGui::SeparatorText("Playing over the internet");
                    ImGui::TextWrapped("Both PCs need the same VPN: Tailscale (share your PC with your friend, or be in one tailnet) or "
                                       "Radmin VPN (join one network). Both need the same version of this game and their own disc.");
                    if (ImGui::Button("Get Tailscale"))
                        SDL_OpenURL("https://tailscale.com/download");
                    ImGui::SameLine();
                    if (ImGui::Button("Get Radmin VPN"))
                        SDL_OpenURL("https://www.radmin-vpn.com/");
                    ImGui::SameLine();
                    ImGui::TextDisabled("If Windows asks about the firewall, allow the game.");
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
                                       "against the known release, the IOP modules against what setup recorded.");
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
                    ImGui::TextDisabled("To use another copy, run scripts/setup.sh with its .cue, .bin or .iso.");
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
                         "Online, the host's choice counts for both players.",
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

                // Footer: the line, then PLAY at the bottom right.
                accentLine();
                const ImVec2 play_size(190.0f * scale, 44.0f * scale);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - play_size.x);
                ImGui::BeginDisabled(!disc.ready || page == Page::Online); // there, Host and Join start it
                if (focusPlay && page == Page::Home)
                {
                    ImGui::SetKeyboardFocusHere();
                    focusPlay = false;
                }
                if (bigButton(disc.ready ? "PLAY" : "PLAY (disc not ready)", play_size))
                    play = true;
                ImGui::EndDisabled();
                ImGui::End();
            });
            if (autoplay && shotFrames == 0 && disc.ready)
                play = true;
            if (shot && *shot && ++shotFrames == 10 + 8 * static_cast<int>(clicks.size()) + 6)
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
        SDL_DestroyWindow(window);
        return play;
    }
}
