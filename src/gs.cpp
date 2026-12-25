// Shrek SuperSlam's GS translator (gs.h): the GIF channel's packets as native renderer draws.
#include "gs.h"
#include "vu1.h"

#include "bozo/ee/dispatcher.h"
#include "bozo/ee/kernel.h"
#include "bozo/libs/libraries.h"
#include "bozo/render/png_write.h"
#include "bozo/render/renderer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace shrek::gs
{
    namespace
    {
        namespace render = bozo::render;

        // ---- The GS's local memory: 4 MB, its pixels swizzled by format (pages of 8 KB, blocks of 256 bytes) ----

        constexpr uint32_t kMemoryBytes = 4u * 1024u * 1024u;
        constexpr uint32_t kPageBytes = 8192u;
        constexpr uint32_t kPages = kMemoryBytes / kPageBytes;

        enum Psm : uint32_t
        {
            CT32 = 0x00, CT24 = 0x01, CT16 = 0x02, CT16S = 0x0A, T8 = 0x13, T4 = 0x14, T8H = 0x1B, T4HL = 0x24,
            T4HH = 0x2C, Z32 = 0x30, Z24 = 0x31, Z16 = 0x32, Z16S = 0x3A,
        };

        // The blocks' order in a page and the pixels' order in a block, per format (the GS's tables, [y][x]).
        constexpr uint8_t kBlock32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23},
                                            {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
        constexpr uint8_t kBlock16[8][4] = {{0, 2, 8, 10},    {1, 3, 9, 11},    {4, 6, 12, 14},   {5, 7, 13, 15},
                                            {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
        constexpr uint8_t kBlock16S[8][4] = {{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27},
                                             {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}};
        constexpr uint8_t kBlock8[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23},
                                           {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
        constexpr uint8_t kBlock4[8][4] = {{0, 2, 8, 10},    {1, 3, 9, 11},    {4, 6, 12, 14},   {5, 7, 13, 15},
                                           {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
        constexpr uint8_t kColumn32[8][8] = {
            {0, 1, 4, 5, 8, 9, 12, 13},         {2, 3, 6, 7, 10, 11, 14, 15},       {16, 17, 20, 21, 24, 25, 28, 29},
            {18, 19, 22, 23, 26, 27, 30, 31},   {32, 33, 36, 37, 40, 41, 44, 45},   {34, 35, 38, 39, 42, 43, 46, 47},
            {48, 49, 52, 53, 56, 57, 60, 61},   {50, 51, 54, 55, 58, 59, 62, 63}};
        constexpr uint8_t kColumn16[8][16] = {
            {0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27},
            {4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31},
            {32, 34, 40, 42, 48, 50, 56, 58, 33, 35, 41, 43, 49, 51, 57, 59},
            {36, 38, 44, 46, 52, 54, 60, 62, 37, 39, 45, 47, 53, 55, 61, 63},
            {64, 66, 72, 74, 80, 82, 88, 90, 65, 67, 73, 75, 81, 83, 89, 91},
            {68, 70, 76, 78, 84, 86, 92, 94, 69, 71, 77, 79, 85, 87, 93, 95},
            {96, 98, 104, 106, 112, 114, 120, 122, 97, 99, 105, 107, 113, 115, 121, 123},
            {100, 102, 108, 110, 116, 118, 124, 126, 101, 103, 109, 111, 117, 119, 125, 127}};
        constexpr uint8_t kColumn8[16][16] = {
            {0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54},
            {8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62},
            {33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23},
            {41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31},
            {96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86},
            {104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94},
            {65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119},
            {73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127},
            {128, 132, 144, 148, 160, 164, 176, 180, 130, 134, 146, 150, 162, 166, 178, 182},
            {136, 140, 152, 156, 168, 172, 184, 188, 138, 142, 154, 158, 170, 174, 186, 190},
            {161, 165, 177, 181, 129, 133, 145, 149, 163, 167, 179, 183, 131, 135, 147, 151},
            {169, 173, 185, 189, 137, 141, 153, 157, 171, 175, 187, 191, 139, 143, 155, 159},
            {224, 228, 240, 244, 192, 196, 208, 212, 226, 230, 242, 246, 194, 198, 210, 214},
            {232, 236, 248, 252, 200, 204, 216, 220, 234, 238, 250, 254, 202, 206, 218, 222},
            {193, 197, 209, 213, 225, 229, 241, 245, 195, 199, 211, 215, 227, 231, 243, 247},
            {201, 205, 217, 221, 233, 237, 249, 253, 203, 207, 219, 223, 235, 239, 251, 255}};
        constexpr uint16_t kColumn4Half[8][32] = {
            {0, 8, 32, 40, 64, 72, 96, 104, 2, 10, 34, 42, 66, 74, 98, 106, 4, 12, 36, 44, 68, 76, 100, 108, 6, 14, 38, 46, 70, 78, 102, 110},
            {16, 24, 48, 56, 80, 88, 112, 120, 18, 26, 50, 58, 82, 90, 114, 122, 20, 28, 52, 60, 84, 92, 116, 124, 22, 30, 54, 62, 86, 94, 118, 126},
            {65, 73, 97, 105, 1, 9, 33, 41, 67, 75, 99, 107, 3, 11, 35, 43, 69, 77, 101, 109, 5, 13, 37, 45, 71, 79, 103, 111, 7, 15, 39, 47},
            {81, 89, 113, 121, 17, 25, 49, 57, 83, 91, 115, 123, 19, 27, 51, 59, 85, 93, 117, 125, 21, 29, 53, 61, 87, 95, 119, 127, 23, 31, 55, 63},
            {192, 200, 224, 232, 128, 136, 160, 168, 194, 202, 226, 234, 130, 138, 162, 170, 196, 204, 228, 236, 132, 140, 164, 172, 198, 206, 230, 238, 134, 142, 166, 174},
            {208, 216, 240, 248, 144, 152, 176, 184, 210, 218, 242, 250, 146, 154, 178, 186, 212, 220, 244, 252, 148, 156, 180, 188, 214, 222, 246, 254, 150, 158, 182, 190},
            {129, 137, 161, 169, 193, 201, 225, 233, 131, 139, 163, 171, 195, 203, 227, 235, 133, 141, 165, 173, 197, 205, 229, 237, 135, 143, 167, 175, 199, 207, 231, 239},
            {145, 153, 177, 185, 209, 217, 241, 249, 147, 155, 179, 187, 211, 219, 243, 251, 149, 157, 181, 189, 213, 221, 245, 253, 151, 159, 183, 191, 215, 223, 247, 255}};

        struct LocalMemory
        {
            std::vector<uint8_t> bytes = std::vector<uint8_t>(kMemoryBytes);
            std::array<uint32_t, kPages> generation{}; // bumped by every write to the page (decoded textures check it)

            static uint32_t pageWidth(uint32_t bw) { return std::max(bw, 1u); }

            // The byte offset of 32-bit pixel (x, y) in a buffer at block bp, bw x 64 pixels wide.
            static uint32_t word32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
            {
                const uint32_t page = (x >> 6) + (y >> 5) * pageWidth(bw);
                return ((bp * 64u + page * 2048u + kBlock32[(y >> 3) & 3][(x >> 3) & 7] * 64u + kColumn32[y & 7][x & 7]) * 4u) &
                       (kMemoryBytes - 1);
            }
            static uint32_t half16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, bool s)
            {
                const uint32_t page = (x >> 6) + (y >> 6) * pageWidth(bw);
                const uint32_t block = s ? kBlock16S[(y >> 3) & 7][(x >> 4) & 3] : kBlock16[(y >> 3) & 7][(x >> 4) & 3];
                return (((bp * 64u + page * 2048u + block * 64u) * 2u + kColumn16[y & 7][x & 15]) * 2u) & (kMemoryBytes - 1);
            }
            static uint32_t byte8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
            {
                const uint32_t page = (x >> 7) + (y >> 6) * pageWidth(bw >> 1);
                return ((bp * 64u + page * 2048u + kBlock8[(y >> 4) & 3][(x >> 4) & 7] * 64u) * 4u + kColumn8[y & 15][x & 15]) &
                       (kMemoryBytes - 1);
            }
            // A nibble's index (two a byte, the low one first).
            static uint32_t nibble4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
            {
                const uint32_t page = (x >> 7) + (y >> 7) * pageWidth(bw >> 1);
                const uint32_t column = kColumn4Half[y & 7][x & 31] + ((y & 8u) ? 256u : 0u);
                return ((bp * 64u + page * 2048u + kBlock4[(y >> 4) & 7][(x >> 5) & 3] * 64u) * 8u + column) & (kMemoryBytes * 2 - 1);
            }

            void touch(uint32_t offset) { ++generation[(offset / kPageBytes) % kPages]; }

            uint32_t read(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) const
            {
                switch (psm)
                {
                case CT32: case CT24: case Z32: case Z24: case T8H: case T4HL: case T4HH:
                {
                    uint32_t w;
                    std::memcpy(&w, &bytes[word32(bp, bw, x, y)], 4);
                    if (psm == T8H)
                        return w >> 24;
                    if (psm == T4HL)
                        return (w >> 24) & 0xF;
                    if (psm == T4HH)
                        return w >> 28;
                    return w;
                }
                case CT16: case CT16S: case Z16: case Z16S:
                {
                    uint16_t h;
                    std::memcpy(&h, &bytes[half16(bp, bw, x, y, psm == CT16S || psm == Z16S)], 2);
                    return h;
                }
                case T8:
                    return bytes[byte8(bp, bw, x, y)];
                case T4:
                {
                    const uint32_t n = nibble4(bp, bw, x, y);
                    return (bytes[n >> 1] >> ((n & 1u) * 4u)) & 0xFu;
                }
                default:
                    return 0;
                }
            }

            void write(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v)
            {
                switch (psm)
                {
                case CT32: case Z32:
                {
                    const uint32_t o = word32(bp, bw, x, y);
                    std::memcpy(&bytes[o], &v, 4);
                    touch(o);
                    break;
                }
                case CT24: case Z24:
                {
                    const uint32_t o = word32(bp, bw, x, y);
                    std::memcpy(&bytes[o], &v, 3);
                    touch(o);
                    break;
                }
                case T8H: case T4HL: case T4HH:
                {
                    const uint32_t o = word32(bp, bw, x, y);
                    if (psm == T8H)
                        bytes[o + 3] = static_cast<uint8_t>(v);
                    else if (psm == T4HL)
                        bytes[o + 3] = static_cast<uint8_t>((bytes[o + 3] & 0xF0u) | (v & 0xFu));
                    else
                        bytes[o + 3] = static_cast<uint8_t>((bytes[o + 3] & 0x0Fu) | ((v & 0xFu) << 4));
                    touch(o);
                    break;
                }
                case CT16: case CT16S: case Z16: case Z16S:
                {
                    const uint32_t o = half16(bp, bw, x, y, psm == CT16S || psm == Z16S);
                    const uint16_t h = static_cast<uint16_t>(v);
                    std::memcpy(&bytes[o], &h, 2);
                    touch(o);
                    break;
                }
                case T8:
                {
                    const uint32_t o = byte8(bp, bw, x, y);
                    bytes[o] = static_cast<uint8_t>(v);
                    touch(o);
                    break;
                }
                case T4:
                {
                    const uint32_t n = nibble4(bp, bw, x, y);
                    uint8_t &b = bytes[n >> 1];
                    b = (n & 1u) ? static_cast<uint8_t>((b & 0x0Fu) | ((v & 0xFu) << 4)) : static_cast<uint8_t>((b & 0xF0u) | (v & 0xFu));
                    touch(n >> 1);
                    break;
                }
                default:
                    break;
                }
            }
        };

        uint32_t bitsPerPixel(uint32_t psm)
        {
            switch (psm)
            {
            case CT32: case Z32: case T8H: case T4HL: case T4HH: return 32;
            case CT24: case Z24: return 24;
            case CT16: case CT16S: case Z16: case Z16S: return 16;
            case T8: return 8;
            case T4: return 4;
            default: return 32;
            }
        }

        uint64_t bitsOf(uint64_t v, int at, int count) { return (v >> at) & ((count >= 64) ? ~0ull : ((1ull << count) - 1)); }

        // ---- GS registers ----

        constexpr uint32_t kNoFbp = 0xFFFFFFFFu;

        struct Context
        {
            uint64_t tex0 = 0, tex1 = 0, clamp = 0, xyoffset = 0, scissor = 0, alpha = 0, test = 0, frame = 0, zbuf = 0, fba = 0;
            uint64_t miptbp1 = 0, miptbp2 = 0;
        };

        struct VertexIn
        {
            int32_t x = 0, y = 0; // 12.4 fixed point
            uint32_t z = 0;
            uint32_t rgba = 0;
            float q = 1.0f, s = 0, t = 0;
            uint32_t u = 0, v = 0; // 10.4 fixed point
            uint32_t fog = 0xFF;
        };

        struct Stats
        {
            uint64_t chains = 0, normal = 0, qwords = 0, packets = 0, imageQwords = 0, uploads = 0, copies = 0;
            uint64_t prims[8] = {}, primTextured = 0, primBlended = 0, vertices = 0, draws = 0, published = 0;
            uint64_t vifTransfers = 0, kicks = 0, gifReleases = 0, previousFrameDraws = 0, softwareDraws = 0, depthAliasDraws = 0, textureReuses = 0, reuseChecks = 0, reuseDifferences = 0, vifInterrupts = 0, vifStartedStalled = 0;
            std::map<uint32_t, uint64_t> vifCodes;
            std::map<uint32_t, uint64_t> registers, fbps, texPsm, uploadPsm, flags;
            std::map<std::string, uint64_t> notes;
        };

        // A decoded texture, by its TEX0 (and CLUT): redone when a page it came from was written since.
        struct CachedTexture
        {
            std::shared_ptr<render::Texture> texture;
            std::vector<std::pair<uint32_t, uint32_t>> pages; // (page, generation)
            uint32_t clutVersion = 0;
            uint64_t lastUsed = 0;
            // The last decodes of this texture by their bytes (hashed): NGL uploads its textures again and again into
            // the same GS memory, so a texture whose pages were written keeps its decode, and the GPU its copy, while
            // the bytes are the same; a slot taking turns between a few textures keeps each. Each variant has its own
            // GPU key (the texture's key and its index), so a new content takes the least recently used variant's
            // place, on the GPU too: at most kVariants copies a texture.
            static constexpr uint32_t kVariants = 4;
            struct Variant { uint64_t content = 0; std::shared_ptr<render::Texture> texture; uint64_t lastUsed = 0; };
            std::array<Variant, kVariants> variants;
        };

        struct State
        {
            bozo::libs::Libraries *libraries = nullptr;
            Memory memory;
            bool draw = false;
            bool stats = false;
            Stats counts;

            LocalMemory local;
            Context ctx[2];
            uint64_t prim = 0, prmode = 0, prmodecont = 1, texclut = 0, texa = 0, fogcol = 0, dthe = 0, colclamp = 1, pabe = 0;
            uint64_t bitbltbuf = 0, trxpos = 0, trxreg = 0, trxdir = 0;
            VertexIn current;
            float internalQ = 1.0f;
            std::vector<VertexIn> queue;
            uint32_t fanFirst = 0;

            // The image transfer under way (TRXDIR 0): where the next pixel goes.
            bool transferring = false;
            uint32_t tx = 0, ty = 0;
            // The host-to-local transfer under way: BITBLTBUF's destination, TRXPOS's, TRXREG's (read at its start).
            struct Transfer { uint32_t dbp = 0, dbw = 0, dpsm = 0, dsax = 0, dsay = 0, w = 0, h = 0; } trx;
            std::vector<uint8_t> pendingBytes; // a 24-bit transfer's bytes across qwords

            // The CLUT as loaded (TEX0.CLD), 256 entries, RGBA (R low, alpha in GS units).
            std::array<uint32_t, 256> clut{};
            uint32_t clutVersion = 0;

            std::unordered_map<uint64_t, CachedTexture> textures;
            uint64_t frameSerial = 0;
            uint64_t triangles = 0;     // drawn into the screen this frame (widescreen: frames with 3D)
            std::map<uint32_t, uint64_t> drawnFbps; // primitives drawn into each frame buffer (FBP) this frame
            std::map<uint32_t, uint64_t> lastFbps;  // and in the frame before

            // The frame being built.
            bool frameBegun = false;
            std::vector<render::Vertex> batch;
            render::Material batchMaterial;
            std::array<uint8_t, sizeof(render::Material)> batchBytes{};
            std::shared_ptr<const render::Texture> batchTexture;
            bool batchOpen = false;
            // The buffer this frame is drawn into (the first draw into a screen-sized buffer that is not its own Z
            // buffer) and the last frame's: the picture the renderer draws, and its previous presentation.
            uint32_t mainFbp = kNoFbp, lastMainFbp = kNoFbp;
            uint64_t mainFrame = 0, mainZbuf = 0; // its FRAME and ZBUF registers (the Z buffer the GPU's depth stands for)
            // The contexts the last two frames' buffers were first drawn with (0: the last frame's): NGL draws into two
            // buffers in turn, so a frame that starts on its Z buffer is drawn into [1]'s.
            struct Screen { uint32_t fbp = kNoFbp; Context c; };
            std::array<Screen, 2> screens;
            Screen thisScreen;
            // What stays in the frame buffers (keepPicture): how this frame starts, and the picture kept, its vertices
            // from the frame's corner.
            enum class Start { Unknown, Cleared, OverDepthClear, OverPicture } start = Start::Unknown;
            struct Kept
            {
                render::Material material;
                std::vector<render::Vertex> vertices;
                std::shared_ptr<const render::Texture> texture;
                float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            };
            std::vector<Kept> kept;    // the picture a frame with no colour clear is drawn over
            std::vector<Kept> keeping; // such a frame's own draws
            size_t keptVertices = 0;
            // Off-screen buffers the GPU holds (FBP -> the renderer's auxiliary image, and the frame it was last drawn):
            // those drawn from the frame or from another of them (NGL's glow: the frame shrunk through 256 x 224 ...
            // 32 x 28 and added back). Other off-screen draws are made into the GS memory (src: softwareDraw), where the
            // game reads them back as textures (NGL builds the menus' parchment from 8-bit pieces drawn as 32-bit).
            struct Aux
            {
                uint8_t image = 0;
                uint64_t used = 0;
                uint64_t drawn = 0; // the last frame a draw from an image the GPU holds went into it
            };
            std::map<uint32_t, Aux> aux;
            // The GS's texture cache for draws into the GS memory: a texture as first read since the last TEXFLUSH.
            // NGL's parchment unpack reads blocks its own earlier sprites have overwritten, and relies on the cache.
            std::unordered_map<uint64_t, std::shared_ptr<const render::Texture>> textureCache;
            uint64_t texflushes = 0;
            render::Screen screen;
            uint32_t clearColour = 0;
        };

        State *g = nullptr;
        // Widescreen (setAspect): the shape asked for, who is told each picture's, and (the translation's own) whether
        // this frame is drawn and shown wide, its 2D that much narrower.
        std::atomic<float> g_aspect{0.0f};
        std::atomic<void (*)(float)> g_showAspect{nullptr};
        bool g_wideNow = false;
        float g_wideSqueeze = 1.0f;
        bool g_toVif = false; // the transfer under way is VIF1's (channel 1)

        void note(const char *what)
        {
            if (g->stats)
                ++g->counts.notes[what];
        }

        // ---- Textures ----

        uint32_t expand16(uint32_t c, bool alphaBit, uint64_t texa)
        {
            const uint32_t r = (c & 0x1Fu) << 3, gg = ((c >> 5) & 0x1Fu) << 3, b = ((c >> 10) & 0x1Fu) << 3;
            const bool aem = bitsOf(texa, 15, 1) != 0;
            uint32_t a = (c & 0x8000u) ? static_cast<uint32_t>(bitsOf(texa, 32, 8)) : static_cast<uint32_t>(bitsOf(texa, 0, 8));
            if (!alphaBit)
                a = static_cast<uint32_t>(bitsOf(texa, 0, 8));
            if (aem && (c & 0x7FFFu) == 0 && !(c & 0x8000u))
                a = 0;
            return r | (gg << 8) | (b << 16) | (a << 24);
        }

        uint32_t colour24(uint32_t c, uint64_t texa)
        {
            const bool aem = bitsOf(texa, 15, 1) != 0;
            const uint32_t a = (aem && (c & 0xFFFFFFu) == 0) ? 0u : static_cast<uint32_t>(bitsOf(texa, 0, 8));
            return (c & 0xFFFFFFu) | (a << 24);
        }

        // TEX0's CLUT load (CLD): the palette read from local memory at CBP into the CLUT buffer.
        void loadClut(uint64_t tex0)
        {
            const uint32_t psm = static_cast<uint32_t>(bitsOf(tex0, 20, 6));
            const uint32_t cld = static_cast<uint32_t>(bitsOf(tex0, 61, 3));
            if (cld == 0 || (psm != T8 && psm != T4 && psm != T8H && psm != T4HL && psm != T4HH))
                return;
            const uint32_t cbp = static_cast<uint32_t>(bitsOf(tex0, 37, 14));
            const uint32_t cpsm = static_cast<uint32_t>(bitsOf(tex0, 51, 4));
            const uint32_t csm = static_cast<uint32_t>(bitsOf(tex0, 55, 1));
            const uint32_t csa = static_cast<uint32_t>(bitsOf(tex0, 56, 5));
            const bool eight = psm == T8 || psm == T8H;
            const uint32_t count = eight ? 256u : 16u;
            const std::array<uint32_t, 256> before = g->clut;
            if (csm != 0)
                note("CLUT CSM2");
            for (uint32_t i = 0; i < count; ++i)
            {
                uint32_t x, y;
                if (eight)
                {
                    // CSM1: 16 x 16, entries 8-15 and 16-23 of each 32 swapped in the layout.
                    const uint32_t j = (i & ~0x18u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
                    x = j & 15u;
                    y = j >> 4;
                }
                else
                {
                    x = i & 7u;
                    y = i >> 3;
                }
                uint32_t c;
                if (cpsm == CT32 || cpsm == CT24)
                    c = g->local.read(CT32, cbp, 1, x, y);
                else
                    c = expand16(g->local.read(cpsm == CT16S ? CT16S : CT16, cbp, 1, x, y), true, g->texa);
                const uint32_t slot = eight ? i : ((csa & (cpsm == CT32 ? 15u : 31u)) * 16u + i) & 255u;
                g->clut[slot] = c;
            }
            if (before != g->clut)
            {
                // The palette's own version: a texture decoded with an equal palette is used again.
                uint64_t h = 1469598103934665603ull;
                for (uint32_t c : g->clut)
                    h = (h ^ c) * 1099511628211ull;
                g->clutVersion = static_cast<uint32_t>(h ^ (h >> 32));
            }
        }

        std::shared_ptr<const render::Texture> texture(uint64_t tex0, uint64_t &key)
        {
            const uint32_t tbp = static_cast<uint32_t>(bitsOf(tex0, 0, 14));
            const uint32_t tbw = static_cast<uint32_t>(bitsOf(tex0, 14, 6));
            const uint32_t psm = static_cast<uint32_t>(bitsOf(tex0, 20, 6));
            const uint32_t tw = std::min<uint32_t>(static_cast<uint32_t>(bitsOf(tex0, 26, 4)), 10u);
            const uint32_t th = std::min<uint32_t>(static_cast<uint32_t>(bitsOf(tex0, 30, 4)), 10u);
            const uint32_t tcc = static_cast<uint32_t>(bitsOf(tex0, 34, 1));
            const uint32_t csa = static_cast<uint32_t>(bitsOf(tex0, 56, 5));
            const bool indexed = psm == T8 || psm == T4 || psm == T8H || psm == T4HL || psm == T4HH;
            const uint32_t width = 1u << tw, height = 1u << th;
            key = (tex0 & 0x3FFFFFFFFull) ^ (static_cast<uint64_t>(tcc) << 40) ^ (g->texa << 44) ^
                  (indexed ? (static_cast<uint64_t>(g->clutVersion) << 48) ^ (static_cast<uint64_t>(csa) << 41) : 0ull);
            key = key * 0x9E3779B97F4A7C15ull + 1;
            // The bytes of the texture's pages, hashed (CachedTexture::variants).
            auto contentKey = [&](const std::vector<std::pair<uint32_t, uint32_t>> &pages) {
                // Four at a time, each its own chain: one after the other, a multiplication waited for the last.
                uint64_t h[4] = {key, key + 1, key + 2, key + 3};
                for (const auto &[page, gen] : pages)
                {
                    const uint8_t *b = &g->local.bytes[static_cast<size_t>(page) * kPageBytes];
                    for (uint32_t k = 0; k < kPageBytes; k += 32)
                    {
                        uint64_t w[4];
                        std::memcpy(w, b + k, 32);
                        for (int lane = 0; lane < 4; ++lane)
                            h[lane] = (h[lane] ^ w[lane]) * 0x100000001B3ull + (h[lane] >> 29);
                    }
                }
                uint64_t all = h[0];
                for (int lane = 1; lane < 4; ++lane)
                    all = (all ^ h[lane]) * 0x9E3779B97F4A7C15ull + (all >> 29);
                return all | 1u; // never 0 (the renderer's "no key")
            };
            std::shared_ptr<render::Texture> reused; // SHREK_GS_CHECK_REUSE: the decode that would have been used
            auto it = g->textures.find(key);
            if (it != g->textures.end())
            {
                bool fresh = true;
                for (const auto &[page, gen] : it->second.pages)
                    if (g->local.generation[page] != gen)
                    {
                        fresh = false;
                        break;
                    }
                it->second.lastUsed = g->frameSerial;
                if (fresh)
                {
                    key = it->second.texture->key;
                    return it->second.texture;
                }
                // Written since: a decode of the same bytes (this one, or an earlier) used again. SHREK_GS_CHECK_REUSE=1:
                // decoded anyway and compared (the stats count differences).
                static const bool checkReuse = [] { const char *e = std::getenv("SHREK_GS_CHECK_REUSE"); return e && *e == '1'; }();
                const uint64_t content = contentKey(it->second.pages);
                for (CachedTexture::Variant &variant : it->second.variants)
                    if (variant.texture && variant.content == content)
                    {
                        if (checkReuse)
                        {
                            reused = variant.texture;
                            break;
                        }
                        for (auto &[page, gen] : it->second.pages)
                            gen = g->local.generation[page];
                        it->second.texture = variant.texture;
                        variant.lastUsed = g->frameSerial;
                        key = variant.texture->key;
                        if (g->stats)
                            ++g->counts.textureReuses;
                        return variant.texture;
                    }
            }

            auto t = std::make_shared<render::Texture>();
            t->width = width;
            t->height = height;
            t->key = key;
            t->rgba.resize(static_cast<size_t>(width) * height);
            std::vector<uint32_t> touched;
            const uint32_t sampleStep = std::max(1u, std::min(width, height) / 8u);
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x)
                {
                    const uint32_t raw = g->local.read(psm, tbp, tbw, x, y);
                    uint32_t c;
                    switch (psm)
                    {
                    case CT32: c = raw; break;
                    case CT24: c = colour24(raw, g->texa); break;
                    case CT16: case CT16S: c = expand16(raw, true, g->texa); break;
                    default: c = g->clut[indexed && (psm == T4 || psm == T4HL || psm == T4HH) ? ((csa * 16u + raw) & 255u) : (raw & 255u)]; break;
                    }
                    t->rgba[static_cast<size_t>(y) * width + x] = c;
                    if ((x % sampleStep) == 0 && (y % sampleStep) == 0)
                    {
                        uint32_t off;
                        switch (bitsPerPixel(psm))
                        {
                        case 16: off = LocalMemory::half16(tbp, tbw, x, y, psm == CT16S); break;
                        case 8: off = LocalMemory::byte8(tbp, tbw, x, y); break;
                        case 4: off = LocalMemory::nibble4(tbp, tbw, x, y) >> 1; break;
                        default: off = LocalMemory::word32(tbp, tbw, x, y); break;
                        }
                        touched.push_back(off / kPageBytes);
                    }
                }
            // The texture's pages (and the corners'), with their generations now.
            std::sort(touched.begin(), touched.end());
            touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
            CachedTexture &cached = g->textures[key];
            cached.pages.clear();
            for (uint32_t p : touched)
                cached.pages.emplace_back(p % kPages, g->local.generation[p % kPages]);
            static uint64_t versions = 0;
            t->version = ++versions;
            {
                // The variant this decode takes: the one with its bytes (SHREK_GS_CHECK_REUSE), an empty one, or the
                // least recently used.
                const uint64_t content = contentKey(cached.pages);
                uint32_t slot = 0;
                for (uint32_t k = 0; k < CachedTexture::kVariants; ++k)
                {
                    const CachedTexture::Variant &v = cached.variants[k];
                    if (v.texture && v.content == content)
                    {
                        slot = k;
                        break;
                    }
                    if (!v.texture || (cached.variants[slot].texture && v.lastUsed < cached.variants[slot].lastUsed))
                        slot = k;
                }
                t->key = (key ^ (static_cast<uint64_t>(slot + 1) * 0xD6E8FEB86659FD93ull)) | 1u; // never 0 (the renderer's "no key")
                cached.variants[slot] = CachedTexture::Variant{content, t, g->frameSerial};
            }
            cached.texture = t;
            cached.lastUsed = g->frameSerial;
            if (reused && g->stats)
            {
                ++g->counts.reuseChecks;
                if (reused->rgba != t->rgba)
                    ++g->counts.reuseDifferences;
            }
            key = t->key;
            if (g->stats)
                ++g->counts.texPsm[psm];
            // SHREK_GS_DUMP=folder: each texture decoded, as a PNG (alpha doubled to bytes), the first 200 (from frame
            // SHREK_GS_TRACE_AT).
            static const char *dump = std::getenv("SHREK_GS_DUMP");
            static const uint64_t dumpAt = [] { const char *t = std::getenv("SHREK_GS_TRACE_AT"); return t ? std::strtoull(t, nullptr, 10) : 0ull; }();
            static int dumped = 0;
            if (dump && *dump && dumped < 200 && g->frameSerial >= dumpAt)
            {
                std::vector<uint8_t> px(t->rgba.size() * 4);
                for (size_t i = 0; i < t->rgba.size(); ++i)
                {
                    const uint32_t c = t->rgba[i];
                    px[i * 4] = static_cast<uint8_t>(c);
                    px[i * 4 + 1] = static_cast<uint8_t>(c >> 8);
                    px[i * 4 + 2] = static_cast<uint8_t>(c >> 16);
                    px[i * 4 + 3] = static_cast<uint8_t>(std::min(255u, (c >> 24) * 2u));
                }
                char name[512];
                std::snprintf(name, sizeof(name), "%s/tex_%03d_psm%02x_%llx.png", dump, dumped++, psm,
                              static_cast<unsigned long long>(tex0 & 0x3FFFFFFFFull));
                bozo::render::writePng(name, px.data(), t->width, t->height, true);
            }
            return t;
        }

        // ---- Drawing ----

        // The game clears its frame buffers only when it draws a scene. A loading screen's picture is drawn with no
        // colour clear (a Z clear, then the picture) into both buffers; while the level loads, NGL's async renderer
        // adds the running figure alone to each in turn, over what is there. The renderer starts each frame empty, so
        // the draws of such a picture are kept (its Z clears too: the figure is tested against the depth they leave), and a
        // frame with no colour clear is drawn over them. A draw at the same place as one of an earlier frame takes its
        // place (the figure's next step).
        void keepPicture()
        {
            using Start = State::Start;
            const render::Material &m = g->batchMaterial;
            if ((g->start != Start::OverDepthClear && g->start != Start::OverPicture) || m.target != 0 || m.fromFrame != 0)
                return;
            if ((m.colourMask & 7u) == 0 && !m.depthWrite)
                return; // the frame's alpha alone: not seen
            constexpr size_t kMost = 30000; // vertices: a picture's few hundred, not a scene
            State::Kept k;
            k.material = m;
            k.vertices = g->batch;
            k.texture = g->batchTexture;
            for (size_t i = 0; i < k.vertices.size(); ++i)
            {
                render::Vertex &v = k.vertices[i];
                v.x -= g->screen.originX;
                v.y -= g->screen.originY;
                k.x0 = i ? std::min(k.x0, v.x) : v.x;
                k.x1 = i ? std::max(k.x1, v.x) : v.x;
                k.y0 = i ? std::min(k.y0, v.y) : v.y;
                k.y1 = i ? std::max(k.y1, v.y) : v.y;
            }
            if (g->keptVertices + k.vertices.size() > kMost)
            {
                note("picture too large to keep");
                g->start = Start::Cleared;
                return;
            }
            g->keptVertices += k.vertices.size();
            g->keeping.push_back(std::move(k));
        }

        // The frame ends: its draws join the kept picture, or take its place when they cover the screen (two pictures
        // side by side do, so by area); after a colour clear nothing is kept.
        void endPicture()
        {
            using Start = State::Start;
            if (g->start == Start::Cleared)
                g->kept.clear();
            else if (g->start != Start::Unknown)
            {
                float area = 0;
                for (const State::Kept &k : g->keeping)
                    if (k.material.colourMask & 7u)
                        area += std::max(0.0f, std::min(k.x1, g->screen.width) - std::max(k.x0, 0.0f)) *
                                std::max(0.0f, std::min(k.y1, g->screen.height) - std::max(k.y0, 0.0f));
                if (g->start == Start::OverDepthClear && area >= g->screen.width * g->screen.height)
                    g->kept = std::move(g->keeping);
                else
                {
                    const size_t before = g->kept.size();
                    std::vector<bool> taken(before, false);
                    for (State::Kept &k : g->keeping)
                    {
                        size_t i = 0;
                        for (; i < before; ++i)
                        {
                            const State::Kept &old = g->kept[i];
                            if (!taken[i] && old.x0 == k.x0 && old.y0 == k.y0 && old.x1 == k.x1 && old.y1 == k.y1 &&
                                old.material.colourMask == k.material.colourMask)
                                break;
                        }
                        if (i < before)
                        {
                            taken[i] = true;
                            g->kept[i] = std::move(k);
                        }
                        else
                            g->kept.push_back(std::move(k));
                    }
                }
            }
            g->keeping.clear();
            g->keptVertices = 0;
            for (const State::Kept &k : g->kept)
                g->keptVertices += k.vertices.size();
            g->start = Start::Unknown;
        }

        void drawKeptPicture()
        {
            static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            render::Renderer &r = render::Renderer::instance();
            std::vector<render::Vertex> vertices;
            for (const State::Kept &k : g->kept)
            {
                vertices = k.vertices;
                for (render::Vertex &v : vertices)
                {
                    v.x += g->screen.originX;
                    v.y += g->screen.originY;
                }
                render::Material m = k.material;
                m.frameWidth = static_cast<uint32_t>(g->screen.width);
                m.frameHeight = static_cast<uint32_t>(g->screen.height);
                if (k.texture)
                    r.draw(m, identity, vertices.data(), static_cast<uint32_t>(vertices.size()), k.texture);
                else
                    r.draw(m, identity, vertices.data(), static_cast<uint32_t>(vertices.size()));
            }
        }

        void flushBatch()
        {
            if (!g->batchOpen || g->batch.empty())
            {
                g->batchOpen = false;
                g->batch.clear();
                return;
            }
            keepPicture();
            static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            render::Renderer &r = render::Renderer::instance();
            if (g->batchTexture)
                r.draw(g->batchMaterial, identity, g->batch.data(), static_cast<uint32_t>(g->batch.size()), g->batchTexture);
            else
                r.draw(g->batchMaterial, identity, g->batch.data(), static_cast<uint32_t>(g->batch.size()));
            if (g->stats)
                ++g->counts.draws;
            g->batch.clear();
            g->batchOpen = false;
        }

        render::Material::AlphaFunc alphaFunc(uint32_t atst)
        {
            using F = render::Material::AlphaFunc;
            static const F map[8] = {F::Never, F::Always, F::Less, F::LessEqual, F::Equal, F::GreaterEqual, F::Greater, F::NotEqual};
            return map[atst & 7u];
        }

        // The primitive's attributes (PRIM itself, or PRMODE when PRMODECONT.AC is 0).
        uint64_t attributes() { return (g->prmodecont & 1u) ? g->prim : g->prmode; }

        bool beginFrameIfNeeded(const Context &c)
        {
            if (g->frameBegun)
                return true;
            render::Screen screen;
            screen.originX = static_cast<float>(bitsOf(c.xyoffset, 0, 16)) / 16.0f;
            screen.originY = static_cast<float>(bitsOf(c.xyoffset, 32, 16)) / 16.0f;
            // The frame's size: its buffer's width (FRAME.FBW, in 64 pixels) and the scissor's height. NGL draws into
            // 512 x 448 buffers (FBW 8; the display stretches them to the screen); KFF's are 640 wide.
            const uint32_t fbw = static_cast<uint32_t>(bitsOf(c.frame, 16, 6)) * 64u;
            const uint32_t scissorHeight = static_cast<uint32_t>(bitsOf(c.scissor, 48, 11)) + 1u;
            screen.width = fbw >= 256 && fbw <= 1024 ? static_cast<float>(fbw) : 640.0f;
            screen.height = scissorHeight >= 200 && scissorHeight <= 512 ? static_cast<float>(scissorHeight) : 448.0f;
            const uint32_t zpsm = static_cast<uint32_t>(bitsOf(c.zbuf, 24, 4));
            screen.depthMax = zpsm == 0 ? 4294967295.0f : zpsm == 1 ? 16777215.0f : 65535.0f;
            g->screen = screen;
            render::Renderer::instance().beginFrame(screen);
            g->frameBegun = true;
            return true;
        }

        // The auxiliary image holding off-screen buffer fbp (0: none), given one when `make` (the least recently used
        // given up when all 14 are taken).
        uint8_t auxImage(uint32_t fbp, bool make)
        {
            if (auto it = g->aux.find(fbp); it != g->aux.end())
            {
                it->second.used = g->frameSerial;
                return it->second.image;
            }
            if (!make)
                return 0;
            uint16_t taken = 0;
            for (const auto &[f, a] : g->aux)
                taken = static_cast<uint16_t>(taken | (1u << a.image));
            uint8_t image = 0;
            for (uint8_t n = 1; n < render::Material::kAuxiliaryImages && !image; ++n)
                if (n != render::Material::kPreviousFrame && !(taken & (1u << n)))
                    image = n;
            if (!image)
            {
                auto oldest = g->aux.begin();
                for (auto it = g->aux.begin(); it != g->aux.end(); ++it)
                    if (it->second.used < oldest->second.used)
                        oldest = it;
                image = oldest->second.image;
                g->aux.erase(oldest);
                note("auxiliary images all taken (oldest reused)");
            }
            g->aux[fbp] = State::Aux{image, g->frameSerial};
            return image;
        }

        // GS memory written (an image transfer, a software draw): the GPU's copies of buffers there are stale.
        void forgetAux(uint32_t firstBlock, uint32_t blocks)
        {
            const uint32_t first = firstBlock / 32u, last = (firstBlock + std::max(blocks, 1u) - 1u) / 32u;
            for (auto it = g->aux.begin(); it != g->aux.end();)
                it = it->first >= first && it->first <= last ? g->aux.erase(it) : std::next(it);
        }

        // An off-screen draw into the GS memory, as the GS makes it: sprites only (NGL's are), nearest texels, the GS
        // blend, FBMSK. The texture's colours are its decoded RGBA (CLUT applied), so an 8-bit texture drawn as 32-bit
        // writes its palette's colours, as on the GS.
        void softwareDraw(const VertexIn *v, uint32_t count, uint32_t type, const Context &c, bool tme, bool fst, bool abe)
        {
            if (type != 6 || count != 2)
            {
                note("off-screen non-sprite into GS memory (skipped)");
                return;
            }
            const uint32_t fbp = static_cast<uint32_t>(bitsOf(c.frame, 0, 9)), fbw = static_cast<uint32_t>(bitsOf(c.frame, 16, 6));
            const uint32_t fpsm = static_cast<uint32_t>(bitsOf(c.frame, 24, 6));
            const uint32_t fbmsk = static_cast<uint32_t>(bitsOf(c.frame, 32, 32));
            if (fpsm != CT32 && fpsm != CT24 && fpsm != CT16 && fpsm != CT16S)
            {
                note("off-screen draw format (skipped)");
                return;
            }
            const int32_t ox = static_cast<int32_t>(bitsOf(c.xyoffset, 0, 16)), oy = static_cast<int32_t>(bitsOf(c.xyoffset, 32, 16));
            int32_t X0 = v[0].x - ox, Y0 = v[0].y - oy, X1 = v[1].x - ox, Y1 = v[1].y - oy; // 12.4, window
            const bool flipX = X1 < X0, flipY = Y1 < Y0;
            const int32_t xa = std::min(X0, X1), xb = std::max(X0, X1), ya = std::min(Y0, Y1), yb = std::max(Y0, Y1);
            int32_t px0 = (xa + 15) >> 4, px1 = (xb + 15) >> 4, py0 = (ya + 15) >> 4, py1 = (yb + 15) >> 4; // [p0, p1)
            px0 = std::max<int32_t>(px0, static_cast<int32_t>(bitsOf(c.scissor, 0, 11)));
            px1 = std::min<int32_t>(px1, static_cast<int32_t>(bitsOf(c.scissor, 16, 11)) + 1);
            py0 = std::max<int32_t>(py0, static_cast<int32_t>(bitsOf(c.scissor, 32, 11)));
            py1 = std::min<int32_t>(py1, static_cast<int32_t>(bitsOf(c.scissor, 48, 11)) + 1);
            if (px0 >= px1 || py0 >= py1)
                return;
            std::shared_ptr<const render::Texture> tex;
            float u0 = 0, u1 = 0, v0 = 0, v1 = 0; // texels at the sprite's left/right, top/bottom edges
            if (tme)
            {
                const uint64_t cacheKey = ((c.tex0 & 0x3FFFFFFFFull) ^ (bitsOf(c.tex0, 56, 5) << 36) ^
                                           (static_cast<uint64_t>(g->clutVersion) << 42)) * 0x9E3779B97F4A7C15ull ^ g->texa;
                if (auto it = g->textureCache.find(cacheKey); it != g->textureCache.end())
                    tex = it->second;
                else
                {
                    uint64_t key = 0;
                    tex = texture(c.tex0, key);
                    g->textureCache[cacheKey] = tex;
                }
                const float tw = static_cast<float>(tex->width), th = static_cast<float>(tex->height);
                auto edge = [&](const VertexIn &in, float &u, float &vv) {
                    if (fst)
                    {
                        u = static_cast<float>(in.u) / 16.0f;
                        vv = static_cast<float>(in.v) / 16.0f;
                    }
                    else
                    {
                        const float q = in.q != 0.0f ? in.q : 1.0f;
                        u = in.s / q * tw;
                        vv = in.t / q * th;
                    }
                };
                edge(v[flipX ? 1 : 0], u0, v0);
                float tmp;
                edge(v[flipX ? 0 : 1], u1, tmp);
                edge(v[flipY ? 1 : 0], tmp, v0);
                edge(v[flipY ? 0 : 1], tmp, v1);
            }
            const uint32_t colour = v[1].rgba;
            const uint32_t tfx = static_cast<uint32_t>(bitsOf(c.tex0, 35, 2));
            const bool tcc = bitsOf(c.tex0, 34, 1) != 0;
            const uint32_t wms = static_cast<uint32_t>(bitsOf(c.clamp, 0, 2)), wmt = static_cast<uint32_t>(bitsOf(c.clamp, 2, 2));
            const uint32_t ba = static_cast<uint32_t>(bitsOf(c.alpha, 0, 2)), bb = static_cast<uint32_t>(bitsOf(c.alpha, 2, 2));
            const uint32_t bc = static_cast<uint32_t>(bitsOf(c.alpha, 4, 2)), bd = static_cast<uint32_t>(bitsOf(c.alpha, 6, 2));
            const int32_t fix = static_cast<int32_t>(bitsOf(c.alpha, 32, 8));
            const bool ate = bitsOf(c.test, 0, 1) != 0;
            const uint32_t atst = static_cast<uint32_t>(bitsOf(c.test, 1, 3)), aref = static_cast<uint32_t>(bitsOf(c.test, 4, 8));
            const float spanX = static_cast<float>(xb - xa) / 16.0f, spanY = static_cast<float>(yb - ya) / 16.0f;
            auto channel = [](uint32_t p, int k) { return static_cast<int32_t>((p >> (8 * k)) & 0xFFu); };
            for (int32_t y = py0; y < py1; ++y)
                for (int32_t x = px0; x < px1; ++x)
                {
                    uint32_t src = colour;
                    if (tex)
                    {
                        const float fx = (static_cast<float>(x) - static_cast<float>(xa) / 16.0f) / std::max(spanX, 1e-6f);
                        const float fy = (static_cast<float>(y) - static_cast<float>(ya) / 16.0f) / std::max(spanY, 1e-6f);
                        int32_t tu = static_cast<int32_t>(std::floor(u0 + (u1 - u0) * fx));
                        int32_t tv = static_cast<int32_t>(std::floor(v0 + (v1 - v0) * fy));
                        const int32_t w = static_cast<int32_t>(tex->width), h = static_cast<int32_t>(tex->height);
                        tu = wms == 1 || wms == 2 ? std::clamp(tu, 0, w - 1) : ((tu % w) + w) % w;
                        tv = wmt == 1 || wmt == 2 ? std::clamp(tv, 0, h - 1) : ((tv % h) + h) % h;
                        const uint32_t t = tex->rgba[static_cast<size_t>(tv) * tex->width + static_cast<size_t>(tu)];
                        uint32_t out = 0;
                        for (int k = 0; k < 3; ++k)
                        {
                            const int32_t tc = channel(t, k), vc = channel(colour, k);
                            const int32_t r = tfx == 1 ? tc : std::min(255, (tc * vc) >> 7) + (tfx >= 2 ? channel(colour, 3) : 0);
                            out |= static_cast<uint32_t>(std::min(255, r)) << (8 * k);
                        }
                        const int32_t ta = channel(t, 3), va = channel(colour, 3);
                        const int32_t a = !tcc ? va : tfx == 0 ? std::min(255, (ta * va) >> 7) : tfx == 2 ? std::min(255, ta + va) : ta;
                        src = out | (static_cast<uint32_t>(a) << 24);
                    }
                    const uint32_t as = src >> 24;
                    if (ate)
                    {
                        bool pass = true;
                        switch (atst)
                        {
                        case 0: pass = false; break;
                        case 2: pass = as < aref; break;
                        case 3: pass = as <= aref; break;
                        case 4: pass = as == aref; break;
                        case 5: pass = as >= aref; break;
                        case 6: pass = as > aref; break;
                        case 7: pass = as != aref; break;
                        default: break;
                        }
                        if (!pass)
                            continue;
                    }
                    const uint32_t old = g->local.read(fpsm, fbp * 32u, fbw, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                    uint32_t dst = old;
                    if (fpsm == CT16 || fpsm == CT16S)
                        dst = expand16(old, true, 0x0000008000000080ull); // A 1 -> 0x80
                    uint32_t result = src;
                    if (abe)
                    {
                        result = src & 0xFF000000u;
                        const int32_t ad = channel(dst, 3);
                        const int32_t cf = bc == 0 ? static_cast<int32_t>(as) : bc == 1 ? ad : fix;
                        for (int k = 0; k < 3; ++k)
                        {
                            const int32_t cs = channel(src, k), cd = channel(dst, k);
                            const int32_t A = ba == 0 ? cs : ba == 1 ? cd : 0, B = bb == 0 ? cs : bb == 1 ? cd : 0;
                            const int32_t D = bd == 0 ? cs : bd == 1 ? cd : 0;
                            const int32_t r = std::clamp(((A - B) * cf >> 7) + D, 0, 255);
                            result |= static_cast<uint32_t>(r) << (8 * k);
                        }
                    }
                    if (fpsm == CT16 || fpsm == CT16S)
                    {
                        result = ((result >> 3) & 0x1Fu) | (((result >> 11) & 0x1Fu) << 5) | (((result >> 19) & 0x1Fu) << 10) |
                                 ((result >> 31) << 15);
                        const uint32_t m16 = ((fbmsk >> 3) & 0x1Fu) | (((fbmsk >> 11) & 0x1Fu) << 5) | (((fbmsk >> 19) & 0x1Fu) << 10) |
                                             ((fbmsk >> 31) << 15);
                        result = (old & m16) | (result & ~m16);
                    }
                    else
                        result = (old & fbmsk) | (result & ~fbmsk);
                    g->local.write(fpsm, fbp * 32u, fbw, static_cast<uint32_t>(x), static_cast<uint32_t>(y), result);
                }
            if (g->stats)
                ++g->counts.softwareDraws;
        }

        // An untextured sprite into another buffer whose colour or Z lands in the frame's Z buffer: there it is depth, and
        // the GPU's depth buffer stands for that memory. NGL clears its 512 x 448 Z24 buffer (ZBP 0) after the sky with
        // one 512 x 224 pass: colour 1 into FBP 0 (Z rows 0-223, as CT32 over Z24 bytes) and Z 1 into ZBP 0x38 (rows
        // 224-447). Written to the GPU's depth as a depth-only sprite at those rows; the draw itself goes on as before.
        // Same buffer width only (the rows then follow from the page offset); a constant value, so the CT32 and Z page
        // layouts need no mapping.
        void depthAlias(const VertexIn *v, const Context &c)
        {
            const uint32_t mainZbp = static_cast<uint32_t>(bitsOf(g->mainZbuf, 0, 9));
            const uint32_t width = static_cast<uint32_t>(bitsOf(g->mainFrame, 16, 6)); // in 64-pixel units: pages a row
            const uint32_t zpsm = static_cast<uint32_t>(bitsOf(g->mainZbuf, 24, 4));
            const uint32_t zMax = zpsm == 0 ? 0xFFFFFFFFu : zpsm == 1 ? 0xFFFFFFu : 0xFFFFu;
            if (width == 0 || bitsOf(c.frame, 16, 6) != width || zpsm > 2)
                return;
            const uint32_t rows = static_cast<uint32_t>(g->screen.height), pages = (rows + 31u) / 32u * width;
            // The pieces: the colour (CT32 / CT24, its RGB the Z's bytes) and the draw's own Z (written, any test).
            struct Piece { uint32_t base; uint32_t value; } pieces[2];
            int n = 0;
            const uint32_t fpsm = static_cast<uint32_t>(bitsOf(c.frame, 24, 6));
            const uint32_t fbp = static_cast<uint32_t>(bitsOf(c.frame, 0, 9));
            if ((fpsm == CT32 || fpsm == CT24) && zpsm != 2 && bitsOf(c.frame, 32, 32) == 0)
                pieces[n++] = Piece{fbp, v[1].rgba};
            const uint32_t zbp = static_cast<uint32_t>(bitsOf(c.zbuf, 0, 9)), dzpsm = static_cast<uint32_t>(bitsOf(c.zbuf, 24, 4));
            if (bitsOf(c.test, 16, 1) && bitsOf(c.test, 17, 2) == 1 && !bitsOf(c.zbuf, 32, 1) && (dzpsm == 2) == (zpsm == 2))
                pieces[n++] = Piece{zbp, v[1].z};
            const int32_t ox = static_cast<int32_t>(bitsOf(c.xyoffset, 0, 16)), oy = static_cast<int32_t>(bitsOf(c.xyoffset, 32, 16));
            int32_t x0 = (std::min(v[0].x, v[1].x) - ox + 15) >> 4, x1 = (std::max(v[0].x, v[1].x) - ox + 15) >> 4;
            int32_t y0 = (std::min(v[0].y, v[1].y) - oy + 15) >> 4, y1 = (std::max(v[0].y, v[1].y) - oy + 15) >> 4;
            x0 = std::max<int32_t>(x0, static_cast<int32_t>(bitsOf(c.scissor, 0, 11)));
            x1 = std::min<int32_t>(x1, static_cast<int32_t>(bitsOf(c.scissor, 16, 11)) + 1);
            y0 = std::max<int32_t>(y0, static_cast<int32_t>(bitsOf(c.scissor, 32, 11)));
            y1 = std::min<int32_t>(y1, static_cast<int32_t>(bitsOf(c.scissor, 48, 11)) + 1);
            if (x0 >= x1 || y0 >= y1)
                return;
            for (int k = 0; k < n; ++k)
            {
                const Piece &p = pieces[k];
                if (p.base < mainZbp || p.base >= mainZbp + pages || (p.base - mainZbp) % width != 0)
                    continue;
                const int32_t shift = static_cast<int32_t>((p.base - mainZbp) / width * 32u);
                const int32_t top = std::min<int32_t>(y0 + shift, static_cast<int32_t>(rows)), bottom = std::min<int32_t>(y1 + shift, static_cast<int32_t>(rows));
                if (top >= bottom)
                    continue;
                render::Material m;
                m.textured = false;
                m.directColour = true;
                m.blend = render::Material::Blend::Opaque;
                m.depthTest = false;
                m.depthWrite = true;
                m.colourMask = 0;
                m.frameWidth = static_cast<uint32_t>(g->screen.width);
                m.frameHeight = static_cast<uint32_t>(g->screen.height);
                auto corner = [&](int32_t x, int32_t y) {
                    render::Vertex o;
                    o.x = static_cast<float>(x) + g->screen.originX;
                    o.y = static_cast<float>(y) + g->screen.originY;
                    o.z = static_cast<float>(p.value & zMax);
                    return o;
                };
                flushBatch();
                std::memcpy(g->batchBytes.data(), &m, sizeof(m));
                g->batchMaterial = m;
                g->batchTexture = nullptr;
                g->batchOpen = true;
                const render::Vertex q0 = corner(x0, top), q1 = corner(x1, top), q2 = corner(x0, bottom), q3 = corner(x1, bottom);
                g->batch.insert(g->batch.end(), {q0, q1, q2, q1, q3, q2});
                flushBatch();
                if (g->stats)
                    ++g->counts.depthAliasDraws;
            }
        }

        // One primitive's vertices (a triangle's three, a sprite's two, a line's two), drawn.
        void emit(const VertexIn *v, uint32_t count, uint32_t type)
        {
            const uint64_t a = attributes();
            const bool iip = bitsOf(a, 3, 1) != 0, tme = bitsOf(a, 4, 1) != 0, fge = bitsOf(a, 5, 1) != 0, abe = bitsOf(a, 6, 1) != 0;
            const bool fst = bitsOf(a, 8, 1) != 0;
            const Context &c = g->ctx[bitsOf(a, 9, 1)];
            if (g->stats)
            {
                ++g->counts.prims[type & 7u];
                g->counts.primTextured += tme;
                g->counts.primBlended += abe;
                g->counts.vertices += count;
                ++g->counts.fbps[static_cast<uint32_t>(bitsOf(c.frame, 0, 9))];
            }
            const uint32_t fbp = static_cast<uint32_t>(bitsOf(c.frame, 0, 9));
            ++g->drawnFbps[fbp];
            // A Z clear: NGL's writes a colour into the Z buffer's first half and Z into the second, so its ZBP lies
            // inside the rows its FRAME covers, which a screen's never does. When it comes first, the frame's buffer is
            // the one of two frames ago.
            const uint32_t fbw = static_cast<uint32_t>(bitsOf(c.frame, 16, 6));
            const uint32_t zbp = static_cast<uint32_t>(bitsOf(c.zbuf, 0, 9));
            const bool zClear = type == 6 && !tme && fbw >= 4 && zbp > fbp && zbp < fbp + (448u + 31u) / 32u * fbw;
            const bool zClearFirst = zClear && g->mainFbp == kNoFbp && g->screens[1].fbp != kNoFbp;
            if (zClearFirst)
            {
                g->thisScreen = g->screens[1];
                g->mainFbp = g->thisScreen.fbp;
                g->mainFrame = g->thisScreen.c.frame;
                g->mainZbuf = g->thisScreen.c.zbuf;
            }
            else if (g->mainFbp == kNoFbp && !zClear)
            {
                const uint32_t scissorW = static_cast<uint32_t>(bitsOf(c.scissor, 16, 11) - bitsOf(c.scissor, 0, 11)) + 1u;
                const uint32_t scissorH = static_cast<uint32_t>(bitsOf(c.scissor, 48, 11) - bitsOf(c.scissor, 32, 11)) + 1u;
                if (fbp != static_cast<uint32_t>(bitsOf(c.zbuf, 0, 9)) && scissorW >= 256 && scissorH >= 200 && bitsOf(c.frame, 16, 6) >= 4)
                {
                    g->mainFbp = fbp;
                    g->mainFrame = c.frame;
                    g->mainZbuf = c.zbuf;
                    g->thisScreen = State::Screen{fbp, c};
                }
            }
            if (!g->draw)
                return;
            if (type == 0)
            {
                note("points (skipped)");
                return;
            }
            beginFrameIfNeeded(g->mainFbp != kNoFbp ? g->thisScreen.c : c);
            const bool toMain = g->mainFbp == kNoFbp || fbp == g->mainFbp;
            if (toMain && type >= 3 && type <= 5)
                ++g->triangles;
            // How the frame starts (keepPicture). A colour clear: an opaque untextured sprite the frame's height.
            if (zClearFirst)
            {
                g->start = State::Start::OverDepthClear;
                drawKeptPicture();
            }
            else if (toMain && (g->start == State::Start::Unknown || g->start == State::Start::OverDepthClear))
            {
                const int32_t oy = static_cast<int32_t>(bitsOf(c.xyoffset, 32, 16));
                const bool clear = type == 6 && !tme && !abe && std::min(v[0].y, v[1].y) - oy <= 0 &&
                                   std::max(v[0].y, v[1].y) - oy >= static_cast<int32_t>(g->screen.height) * 16;
                if (clear)
                    g->start = State::Start::Cleared;
                else if (g->start == State::Start::Unknown)
                {
                    g->start = State::Start::OverPicture;
                    drawKeptPicture();
                }
            }
            if (!toMain && type == 6 && count == 2 && !tme)
                depthAlias(v, c);
            // A texture at a buffer the GPU holds: the frame so far (0), the last frame (kPreviousFrame), an auxiliary
            // image. -1: one in the GS memory.
            const uint32_t sourceTbp = static_cast<uint32_t>(bitsOf(c.tex0, 0, 14));
            int gpuSource = -1;
            if (tme && (sourceTbp & 31u) == 0)
            {
                const uint32_t src = sourceTbp / 32u;
                if (src == g->mainFbp)
                    gpuSource = 0;
                else if (src == g->lastMainFbp && src != fbp)
                    gpuSource = render::Material::kPreviousFrame;
                else if (const uint8_t image = auxImage(src, false))
                    gpuSource = image;
            }
            // SHREK_GS_NO_AUX=1: draws into the frame from auxiliary images left out (to see a pass's effect).
            static const bool noAux = [] { const char *e = std::getenv("SHREK_GS_NO_AUX"); return e && *e == '1'; }();
            if (noAux && toMain && gpuSource > 0 && gpuSource != render::Material::kPreviousFrame)
                return;
            uint8_t target = 0;
            if (!toMain)
            {
                // The GPU's copy of a buffer stands for its GS memory only while the game keeps drawing into it from
                // images the GPU holds (a glow pass's buffers, every frame). NGL's buffers move as its textures come and
                // go (each frame while a menu changes), and the page may hold anything then: the character icons it
                // builds from 8-bit tiles, a menu's textures. So a draw from the GS memory goes there when the copy was
                // not drawn so since the last frame, or, textured (a glow pass draws none so: its clears are plain),
                // not this frame. (Widescreen showed it: a glow buffer left at an icon's page, a scroll scrambled.)
                if (auto it = g->aux.find(fbp);
                    gpuSource < 0 && it != g->aux.end() && (tme ? it->second.drawn != g->frameSerial : it->second.drawn + 1 < g->frameSerial))
                    g->aux.erase(it);
                if (gpuSource < 0 && !auxImage(fbp, false))
                {
                    flushBatch();
                    softwareDraw(v, count, type, c, tme, fst, abe);
                    return;
                }
                target = auxImage(fbp, true);
                if (gpuSource >= 0)
                    g->aux[fbp].drawn = g->frameSerial;
            }
            if (type == 5)
                for (uint32_t k = 0; k < count; ++k)
                    if ((v[k].z > 0xF00000u && bitsOf(c.zbuf, 24, 4) == 2) || v[k].x < 1600 * 16 || v[k].x > 2500 * 16)
                        shrek::vu1::dump("triangle fan vertex beyond the frustum");
            if (type == 4 && count == 3)
            {
                // A triangle whose depths mix wrapped-negative (behind the camera) and ordinary ones: one the clipper
                // should have clipped (SHREK_VU_DUMP: VU1 dumped there).
                bool behind = false, front = false;
                for (uint32_t k = 0; k < count; ++k)
                    (v[k].z >= 0xFF000000u ? behind : front) |= v[k].z >= 0xFF000000u || v[k].z < 0x01000000u;
                if (behind && front)
                    shrek::vu1::dump("triangle strip vertex behind the camera");
            }

            // The draw's material.
            render::Material m;
            const uint64_t test = c.test;
            const uint32_t ztst = static_cast<uint32_t>(bitsOf(test, 17, 2));
            const bool zte = bitsOf(test, 16, 1) != 0;
            m.depthTest = zte && ztst >= 2;
            m.depthGreater = ztst == 3;
            m.depthWrite = zte && bitsOf(c.zbuf, 32, 1) == 0 && ztst != 0;
            if (zte && ztst == 0)
                return; // never passes
            if (bitsOf(test, 0, 1))
            {
                const uint32_t atst = static_cast<uint32_t>(bitsOf(test, 1, 3));
                const uint32_t afail = static_cast<uint32_t>(bitsOf(test, 12, 2));
                if (atst == 0 && afail != 0)
                {
                    // Never passes, but AFAIL keeps part of the write: FB_ONLY (colour, no depth), ZB_ONLY, RGB_ONLY.
                    if (afail == 2)
                        return;
                    m.depthWrite = false;
                    if (afail == 3)
                        m.colourMask = 0x7;
                }
                else if (atst != 1)
                {
                    m.alphaTest = true;
                    m.alphaFunc = alphaFunc(atst);
                    m.alphaRef = static_cast<uint8_t>(bitsOf(test, 4, 8));
                    if (afail == 1)
                        note("alpha test AFAIL FB_ONLY (approximated)");
                }
            }
            if (bitsOf(test, 14, 1))
                m.destinationAlpha = bitsOf(test, 15, 1) ? render::Material::DestinationAlpha::Set : render::Material::DestinationAlpha::Clear;
            if (abe)
            {
                m.gsBlend = true;
                m.blend = render::Material::Blend::Alpha;
                m.blendA = static_cast<uint8_t>(bitsOf(c.alpha, 0, 2));
                m.blendB = static_cast<uint8_t>(bitsOf(c.alpha, 2, 2));
                m.blendC = static_cast<uint8_t>(bitsOf(c.alpha, 4, 2));
                m.blendD = static_cast<uint8_t>(bitsOf(c.alpha, 6, 2));
                m.blendFix = static_cast<uint8_t>(bitsOf(c.alpha, 32, 8));
            }
            else
                m.blend = render::Material::Blend::Opaque;
            m.frameAlpha = true;
            const uint32_t fbmsk = static_cast<uint32_t>(bitsOf(c.frame, 32, 32));
            uint8_t mask = 0;
            for (int ch = 0; ch < 4; ++ch)
                if (((fbmsk >> (ch * 8)) & 0xFFu) != 0xFFu)
                    mask |= static_cast<uint8_t>(1u << ch);
            m.colourMask = static_cast<uint8_t>(m.colourMask & mask);
            if (m.colourMask == 0 && !m.depthWrite)
                return;
            m.fog = fge;
            m.fogColour = static_cast<uint32_t>(g->fogcol & 0xFFFFFFu);
            m.lines = type == 1 || type == 2;
            m.useQ = tme && !fst;

            std::shared_ptr<const render::Texture> tex;
            float tw = 1.0f, th = 1.0f;
            float stScaleU = 1.0f, stScaleV = 1.0f; // STQ's 0..1 over the texture, to the previous frame's 0..1
            // A texture at a buffer the GPU holds: sampled from the renderer's image, its u, v over the frame's size.
            const bool previousFrame = gpuSource >= 0;
            m.target = target;
            if (previousFrame)
            {
                m.textured = true;
                m.fromFrame = 1;
                m.source = static_cast<uint8_t>(gpuSource);
                m.frameAverage = gpuSource == 0; // the frame shrunk: its pixels averaged
                m.frameSourceAlpha = gpuSource == 0; // the frame's alpha as NGL set it (its glow is Cs x As)
                m.textureAlpha = bitsOf(c.tex0, 34, 1) != 0;
                static const render::Material::TextureFunction tfx[4] = {
                    render::Material::TextureFunction::Modulate, render::Material::TextureFunction::Decal,
                    render::Material::TextureFunction::Highlight, render::Material::TextureFunction::Highlight2};
                m.textureFunction = tfx[bitsOf(c.tex0, 35, 2)];
                m.nearest = bitsOf(c.tex1, 5, 1) == 0;
                m.clampU = m.clampV = true;
                tw = g->screen.width;
                th = g->screen.height;
                stScaleU = static_cast<float>(1u << std::min<uint32_t>(static_cast<uint32_t>(bitsOf(c.tex0, 26, 4)), 10u)) / tw;
                stScaleV = static_cast<float>(1u << std::min<uint32_t>(static_cast<uint32_t>(bitsOf(c.tex0, 30, 4)), 10u)) / th;
                if (g->stats)
                    ++g->counts.previousFrameDraws;
            }
            else if (tme)
            {
                uint64_t key = 0;
                tex = texture(c.tex0, key);
                m.textured = true;
                m.tex0 = key;
                m.textureAlpha = bitsOf(c.tex0, 34, 1) != 0;
                static const render::Material::TextureFunction tfx[4] = {
                    render::Material::TextureFunction::Modulate, render::Material::TextureFunction::Decal,
                    render::Material::TextureFunction::Highlight, render::Material::TextureFunction::Highlight2};
                m.textureFunction = tfx[bitsOf(c.tex0, 35, 2)];
                m.nearest = bitsOf(c.tex1, 5, 1) == 0;
                const uint32_t wms = static_cast<uint32_t>(bitsOf(c.clamp, 0, 2)), wmt = static_cast<uint32_t>(bitsOf(c.clamp, 2, 2));
                m.clampU = wms == 1 || wms == 2;
                m.clampV = wmt == 1 || wmt == 2;
                if (wms >= 2 || wmt >= 2)
                    note("CLAMP region modes (approximated)");
                tw = static_cast<float>(tex->width);
                th = static_cast<float>(tex->height);
            }
            else
            {
                m.textured = false;
                m.directColour = true; // untextured colour is the GS's bytes (0xFF white), not 0x80-unit modulation
            }
            m.frameWidth = static_cast<uint32_t>(g->screen.width);
            m.frameHeight = static_cast<uint32_t>(g->screen.height);

            // The vertices: GS primitive coordinates (over 16) and Z; colour flat from the last vertex unless IIP. Each
            // primitive is placed by its own context's XYOFFSET, mapped to the frame's: NGL clears with offset 0 and
            // draws with (1792, 1824) in the same frame (the frame takes its origin from its first primitive).
            const float shiftX = g->screen.originX - static_cast<float>(bitsOf(c.xyoffset, 0, 16)) / 16.0f;
            const float shiftY = g->screen.originY - static_cast<float>(bitsOf(c.xyoffset, 32, 16)) / 16.0f;
            // Widescreen: a sprite of the 2D (narrower than the frame) into the screen, drawn narrower about the centre.
            float squeeze = g_wideSqueeze;
            // Not the screen's effect passes: strips that copy the frame or an image the GPU holds (a glow drawn back over
            // the frame), and untextured ones (its masks). Nor the 2D before the frame's first 3D: a backdrop (a menu's
            // sky), stretched to the wider picture's edges.
            // Mirrored or turned 2D comes as triangles (the character select's left and right arrows), told from 3D and its
            // flat particles by the depth of NGL's front layer, 0xFFFFF0, at every corner.
            const auto frontLayer = [&]
            {
                for (size_t k = 0; k < static_cast<size_t>(count); ++k)
                    if (v[k].z < 0xFFFFF0u || v[k].z != v[0].z || v[k].q != 1.0f)
                        return false;
                return true;
            };
            if (squeeze != 1.0f && !(toMain && tme && gpuSource < 0 && g->triangles > 0 &&
                                     ((type == 6 && count == 2) || (type >= 3 && type <= 5 && count == 3 && frontLayer())) &&
                                     std::abs(v[1].x - v[0].x) < static_cast<int32_t>(g->screen.width * 16.0f * 0.9f)))
                squeeze = 1.0f;
            const float centreX = g->screen.originX + g->screen.width * 0.5f;
            auto out = [&](const VertexIn &in, const VertexIn &colourFrom) {
                render::Vertex o;
                o.x = static_cast<float>(in.x) / 16.0f + shiftX;
                if (squeeze != 1.0f)
                    o.x = centreX + (o.x - centreX) * squeeze;
                o.y = static_cast<float>(in.y) / 16.0f + shiftY;
                // The GS clamps Z to the Z buffer format's largest value (Z16: 65535; KFF's near vertices reach 2^24).
                const uint32_t zpsm = static_cast<uint32_t>(bitsOf(c.zbuf, 24, 4));
                const uint32_t zMax = zpsm == 0 ? 0xFFFFFFFFu : zpsm == 1 ? 0xFFFFFFu : 0xFFFFu;
                o.z = static_cast<float>(std::min(in.z, zMax));
                o.rgba = (iip ? in : colourFrom).rgba;
                o.fog = static_cast<float>(in.fog) / 255.0f;
                if (tme)
                {
                    if (fst)
                    {
                        o.u = static_cast<float>(in.u) / 16.0f / tw;
                        o.v = static_cast<float>(in.v) / 16.0f / th;
                        o.q = 1.0f;
                    }
                    else
                    {
                        const float q = in.q != 0.0f ? in.q : 1.0f;
                        o.u = in.s / q * stScaleU;
                        o.v = in.t / q * stScaleV;
                        o.q = q;
                    }
                }
                return o;
            };

            // A new batch when the state changes (the material's bytes compared: no copy, no hash a primitive).
            if (!g->batchOpen || g->batchTexture != tex || std::memcmp(&m, g->batchBytes.data(), sizeof(m)) != 0)
            {
                flushBatch();
                std::memcpy(g->batchBytes.data(), &m, sizeof(m)); // its bytes as they are (padding too)
                g->batchMaterial = m;
                g->batchTexture = tex;
                g->batchOpen = true;
            }

            static int traceLeft = [] { const char *t = std::getenv("SHREK_GS_TRACE"); return t ? std::atoi(t) : 0; }();
            static const uint64_t traceAt = [] { const char *t = std::getenv("SHREK_GS_TRACE_AT"); return t ? std::strtoull(t, nullptr, 10) : 0ull; }();
            if (traceLeft > 0 && g->frameSerial >= traceAt)
            {
                --traceLeft;
                std::fprintf(stderr,
                             "[shrek:gs] prim %u ctx %u fbp 0x%x psm 0x%x (%d,%d z%u)-(%d,%d z%u) rgba %08x tme %d fst %d abe %d "
                             "test %llx zbuf %llx alpha %llx tex0 %llx xyoff %llx scissor %llx depth %d/%d mask %x vu1 %x@%x\n",
                             type, static_cast<unsigned>(bitsOf(a, 9, 1)), fbp, static_cast<unsigned>(bitsOf(c.frame, 24, 6)),
                             v[0].x / 16, v[0].y / 16, v[0].z, v[count - 1].x / 16, v[count - 1].y / 16, v[count - 1].z,
                             v[count - 1].rgba, tme, fst, abe, (unsigned long long)c.test, (unsigned long long)c.zbuf,
                             (unsigned long long)c.alpha, (unsigned long long)c.tex0, (unsigned long long)c.xyoffset,
                             (unsigned long long)c.scissor, m.depthTest, m.depthWrite, m.colourMask,
                             shrek::vu1::programStart(), shrek::vu1::programPc());
                for (uint32_t k = 0; k < count; ++k)
                    std::fprintf(stderr, "    v%u (%.1f,%.1f z%u) rgba %08x st %g %g q %g uv %u %u\n", k, v[k].x / 16.0, v[k].y / 16.0,
                                 v[k].z, v[k].rgba, v[k].s, v[k].t, v[k].q, v[k].u, v[k].v);
                // SHREK_VU_DUMP=folder with SHREK_GS_DUMP_PROG=start: VU1's memory, once, at that program's first traced draw.
                static const long dumpProg = [] { const char *e = std::getenv("SHREK_GS_DUMP_PROG"); return e ? std::strtol(e, nullptr, 16) : -1l; }();
                if (dumpProg >= 0 && shrek::vu1::programStart() == static_cast<uint32_t>(dumpProg))
                    shrek::vu1::dump("traced draw of SHREK_GS_DUMP_PROG");
            }
            if (type == 6)
            {
                // A sprite: two corners, the second's colour and Z.
                VertexIn a0 = v[0], a1 = v[1];
                VertexIn b0 = a1, b1 = a0; // (x1, y0) and (x0, y1)
                b0.x = a1.x; b0.y = a0.y; b0.u = a1.u; b0.v = a0.v; b0.s = a1.s; b0.t = a0.t;
                b1.x = a0.x; b1.y = a1.y; b1.u = a0.u; b1.v = a1.v; b1.s = a0.s; b1.t = a1.t;
                a0.z = b0.z = b1.z = a1.z;
                const VertexIn &cf = v[1];
                render::Vertex q0 = out(a0, cf), q1 = out(b0, cf), q2 = out(b1, cf), q3 = out(a1, cf);
                q0.rgba = q1.rgba = q2.rgba = q3.rgba = cf.rgba;
                g->batch.insert(g->batch.end(), {q0, q1, q2, q1, q3, q2});
            }
            else if (count == 3)
            {
                const VertexIn &cf = v[2];
                g->batch.push_back(out(v[0], cf));
                g->batch.push_back(out(v[1], cf));
                g->batch.push_back(out(v[2], cf));
            }
            else if (count == 2)
            {
                const VertexIn &cf = v[1];
                g->batch.push_back(out(v[0], cf));
                g->batch.push_back(out(v[1], cf));
            }
        }

        // A vertex in (XYZ2 / XYZF2 draw; XYZ3 / XYZF3 only queue it).
        void vertexKick(bool drawing)
        {
            const VertexIn &in = g->current;
            const uint32_t type = static_cast<uint32_t>(bitsOf(g->prim, 0, 3));
            g->queue.push_back(in);
            const size_t n = g->queue.size();
            auto drop = [&](size_t k) { g->queue.erase(g->queue.begin(), g->queue.begin() + static_cast<long>(k)); };
            switch (type)
            {
            case 0: // point
                if (drawing)
                    emit(&g->queue[0], 1, type);
                g->queue.clear();
                break;
            case 1: // line
                if (n == 2)
                {
                    if (drawing)
                        emit(g->queue.data(), 2, type);
                    g->queue.clear();
                }
                break;
            case 2: // line strip
                if (n == 2)
                {
                    if (drawing)
                        emit(g->queue.data(), 2, type);
                    drop(1);
                }
                break;
            case 3: // triangle
                if (n == 3)
                {
                    if (drawing)
                        emit(g->queue.data(), 3, type);
                    g->queue.clear();
                }
                break;
            case 4: // triangle strip
                if (n == 3)
                {
                    if (drawing)
                        emit(g->queue.data(), 3, type);
                    drop(1);
                }
                break;
            case 5: // triangle fan
                if (n == 3)
                {
                    if (drawing)
                        emit(g->queue.data(), 3, type);
                    g->queue.erase(g->queue.begin() + 1);
                }
                break;
            case 6: // sprite
                if (n == 2)
                {
                    if (drawing)
                        emit(g->queue.data(), 2, type);
                    g->queue.clear();
                }
                break;
            default:
                g->queue.clear();
                break;
            }
        }

        // ---- Image transfers ----

        void startTransfer()
        {
            const uint32_t dir = static_cast<uint32_t>(bitsOf(g->trxdir, 0, 2));
            g->pendingBytes.clear();
            // SHREK_GS_UPLOADS=N (with SHREK_GS_TRACE_AT=frame): N image transfers printed.
            static int uploadTrace = [] { const char *t = std::getenv("SHREK_GS_UPLOADS"); return t ? std::atoi(t) : 0; }();
            static const uint64_t uploadAt = [] { const char *t = std::getenv("SHREK_GS_TRACE_AT"); return t ? std::strtoull(t, nullptr, 10) : 0ull; }();
            if (uploadTrace > 0 && g->frameSerial >= uploadAt)
            {
                --uploadTrace;
                std::fprintf(stderr, "[shrek:gs] transfer dir %u %s dbp 0x%x dbw %u dpsm 0x%x at (%u,%u) size %ux%u\n", dir,
                             g_toVif ? "path2" : "path3", static_cast<unsigned>(bitsOf(g->bitbltbuf, 32, 14)),
                             static_cast<unsigned>(bitsOf(g->bitbltbuf, 48, 6)), static_cast<unsigned>(bitsOf(g->bitbltbuf, 56, 6)),
                             static_cast<unsigned>(bitsOf(g->trxpos, 32, 11)), static_cast<unsigned>(bitsOf(g->trxpos, 48, 11)),
                             static_cast<unsigned>(bitsOf(g->trxreg, 0, 12)), static_cast<unsigned>(bitsOf(g->trxreg, 32, 12)));
            }
            if (dir == 0)
            {
                // The pages written are the GS memory's again (a buffer the GPU held there is stale).
                const uint32_t dbp = static_cast<uint32_t>(bitsOf(g->bitbltbuf, 32, 14));
                const uint32_t dpsm = static_cast<uint32_t>(bitsOf(g->bitbltbuf, 56, 6));
                const uint32_t bits = dpsm == T4 || dpsm == T4HL || dpsm == T4HH ? 4u : dpsm == T8 || dpsm == T8H ? 8u
                                      : (dpsm & 0x2u) ? 16u : 32u;
                const uint64_t bytes = bitsOf(g->trxreg, 0, 12) * bitsOf(g->trxreg, 32, 12) * bits / 8u;
                forgetAux(dbp, static_cast<uint32_t>((bytes + 255u) / 256u));
                g->trx = State::Transfer{dbp, static_cast<uint32_t>(bitsOf(g->bitbltbuf, 48, 6)), dpsm,
                                         static_cast<uint32_t>(bitsOf(g->trxpos, 32, 11)), static_cast<uint32_t>(bitsOf(g->trxpos, 48, 11)),
                                         static_cast<uint32_t>(bitsOf(g->trxreg, 0, 12)), static_cast<uint32_t>(bitsOf(g->trxreg, 32, 12))};
                g->transferring = true;
                g->tx = 0;
                g->ty = 0;
                if (g->stats)
                {
                    ++g->counts.uploads;
                    ++g->counts.uploadPsm[static_cast<uint32_t>(bitsOf(g->bitbltbuf, 56, 6))];
                }
            }
            else if (dir == 2)
            {
                // Local to local: the rectangle copied pixel by pixel in the source's format.
                const uint32_t sbp = static_cast<uint32_t>(bitsOf(g->bitbltbuf, 0, 14)), sbw = static_cast<uint32_t>(bitsOf(g->bitbltbuf, 16, 6));
                const uint32_t spsm = static_cast<uint32_t>(bitsOf(g->bitbltbuf, 24, 6));
                const uint32_t dbp = static_cast<uint32_t>(bitsOf(g->bitbltbuf, 32, 14)), dbw = static_cast<uint32_t>(bitsOf(g->bitbltbuf, 48, 6));
                const uint32_t dpsm = static_cast<uint32_t>(bitsOf(g->bitbltbuf, 56, 6));
                const uint32_t ssax = static_cast<uint32_t>(bitsOf(g->trxpos, 0, 11)), ssay = static_cast<uint32_t>(bitsOf(g->trxpos, 16, 11));
                const uint32_t dsax = static_cast<uint32_t>(bitsOf(g->trxpos, 32, 11)), dsay = static_cast<uint32_t>(bitsOf(g->trxpos, 48, 11));
                const uint32_t w = static_cast<uint32_t>(bitsOf(g->trxreg, 0, 12)), h = static_cast<uint32_t>(bitsOf(g->trxreg, 32, 12));
                std::vector<uint32_t> pixels(static_cast<size_t>(w) * h);
                for (uint32_t y = 0; y < h; ++y)
                    for (uint32_t x = 0; x < w; ++x)
                        pixels[static_cast<size_t>(y) * w + x] = g->local.read(spsm, sbp, sbw, (ssax + x) & 2047u, (ssay + y) & 2047u);
                for (uint32_t y = 0; y < h; ++y)
                    for (uint32_t x = 0; x < w; ++x)
                        g->local.write(dpsm, dbp, dbw, (dsax + x) & 2047u, (dsay + y) & 2047u, pixels[static_cast<size_t>(y) * w + x]);
                if (g->stats)
                    ++g->counts.copies;
                g->transferring = false;
            }
            else
            {
                note("local-to-host transfer (ignored)");
                g->transferring = false;
            }
        }

        // n pixels of the transfer's row written: the position moves on (the transfer ends after its last row).
        void transferAdvance(uint32_t n)
        {
            if ((g->tx += n) >= g->trx.w)
            {
                g->tx = 0;
                if (++g->ty >= g->trx.h)
                    g->transferring = false;
            }
        }

        void transferPixel(uint32_t v)
        {
            const State::Transfer &t = g->trx;
            if (!g->transferring || t.w == 0 || g->ty >= t.h)
                return;
            g->local.write(t.dpsm, t.dbp, t.dbw, (t.dsax + g->tx) & 2047u, (t.dsay + g->ty) & 2047u, v);
            if (++g->tx >= t.w)
            {
                g->tx = 0;
                if (++g->ty >= g->trx.h)
                    g->transferring = false;
            }
        }

        void imageData(const uint8_t *q)
        {
            if (g->stats)
                ++g->counts.imageQwords;
            if (!g->transferring)
                return;
            const uint32_t psm = static_cast<uint32_t>(bitsOf(g->bitbltbuf, 56, 6));
            switch (bitsPerPixel(psm))
            {
            case 32:
            {
                // CT32, 4 pixels of a row from a 4-pixel boundary: one block's column row, its offsets from the table.
                const State::Transfer &t = g->trx;
                const uint32_t x = (t.dsax + g->tx) & 2047u, y = (t.dsay + g->ty) & 2047u;
                if (psm == CT32 && (x & 3u) == 0 && g->tx + 4u <= t.w && g->ty < t.h)
                {
                    const uint32_t base = LocalMemory::word32(t.dbp, t.dbw, x, y) - kColumn32[y & 7u][x & 7u] * 4u;
                    for (uint32_t i = 0; i < 4; ++i)
                        std::memcpy(&g->local.bytes[(base + kColumn32[y & 7u][(x + i) & 7u] * 4u) & (kMemoryBytes - 1)], q + i * 4, 4);
                    g->local.touch((base + kColumn32[y & 7u][x & 7u] * 4u) & (kMemoryBytes - 1));
                    transferAdvance(4);
                    break;
                }
                for (int i = 0; i < 4; ++i)
                {
                    uint32_t w;
                    std::memcpy(&w, q + i * 4, 4);
                    transferPixel(w);
                }
                break;
            }
            case 24:
                g->pendingBytes.insert(g->pendingBytes.end(), q, q + 16);
                while (g->pendingBytes.size() >= 3)
                {
                    transferPixel(g->pendingBytes[0] | (g->pendingBytes[1] << 8) | (g->pendingBytes[2] << 16));
                    g->pendingBytes.erase(g->pendingBytes.begin(), g->pendingBytes.begin() + 3);
                }
                break;
            case 16:
                for (int i = 0; i < 8; ++i)
                    transferPixel(static_cast<uint32_t>(q[i * 2] | (q[i * 2 + 1] << 8)));
                break;
            case 8:
            {
                // PSMT8, 16 pixels of one row starting on a 16-pixel boundary: one block, its column offsets from the
                // table (the streamed 128 x 128 textures go this way). Otherwise pixel by pixel.
                const uint32_t dbp = g->trx.dbp, dbw = g->trx.dbw, w = g->trx.w, h = g->trx.h;
                const uint32_t x = (g->trx.dsax + g->tx) & 2047u, y = (g->trx.dsay + g->ty) & 2047u;
                if (psm == T8 && (x & 15u) == 0 && x + 16u <= 2048u && g->tx + 16u <= w && g->ty < h)
                {
                    const uint32_t base = LocalMemory::byte8(dbp, dbw, x, y) - kColumn8[y & 15u][0];
                    uint8_t *block = &g->local.bytes[base & (kMemoryBytes - 1)]; // 256 bytes that do not wrap
                    const uint8_t *at = kColumn8[y & 15u];
                    for (uint32_t i = 0; i < 16; ++i)
                        block[at[i]] = q[i];
                    g->local.touch(base & (kMemoryBytes - 1));
                    if ((g->tx += 16u) >= w)
                    {
                        g->tx = 0;
                        if (++g->ty >= h)
                            g->transferring = false;
                    }
                    break;
                }
                for (int i = 0; i < 16; ++i)
                    transferPixel(q[i]);
                break;
            }
            case 4:
            {
                // PSMT4, 32 pixels of a row from a 32-pixel boundary: one block's row, its nibbles from the table.
                const State::Transfer &t = g->trx;
                const uint32_t x = (t.dsax + g->tx) & 2047u, y = (t.dsay + g->ty) & 2047u;
                if (psm == T4 && (x & 31u) == 0 && g->tx + 32u <= t.w && g->ty < t.h)
                {
                    const uint32_t column = (y & 8u) ? 256u : 0u;
                    const uint32_t base = LocalMemory::nibble4(t.dbp, t.dbw, x, y) - kColumn4Half[y & 7u][0] - column;
                    // Half a block (128 bytes) that does not wrap; a row's nibbles are all low ones or all high ones.
                    uint8_t *half = &g->local.bytes[((base + column) & (kMemoryBytes * 2 - 1)) >> 1];
                    const uint16_t *at = kColumn4Half[y & 7u];
                    const bool high = at[0] & 1u;
                    for (uint32_t i = 0; i < 16; ++i)
                    {
                        const uint8_t two = q[i];
                        uint8_t &a = half[at[2 * i] >> 1], &b = half[at[2 * i + 1] >> 1];
                        a = high ? static_cast<uint8_t>((a & 0x0Fu) | (two << 4)) : static_cast<uint8_t>((a & 0xF0u) | (two & 0xFu));
                        b = high ? static_cast<uint8_t>((b & 0x0Fu) | (two & 0xF0u)) : static_cast<uint8_t>((b & 0xF0u) | (two >> 4));
                    }
                    g->local.touch(((base + kColumn4Half[y & 7u][0] + column) & (kMemoryBytes * 2 - 1)) >> 1);
                    transferAdvance(32);
                    break;
                }
                for (int i = 0; i < 16; ++i)
                {
                    transferPixel(q[i] & 0xFu);
                    transferPixel(q[i] >> 4);
                }
                break;
            }
            }
        }

        // ---- Register writes ----

        void writeRegister(uint32_t reg, uint64_t v)
        {
            if (g->stats)
                ++g->counts.registers[reg];
            switch (reg)
            {
            case 0x00: // PRIM
                g->prim = v;
                g->queue.clear();
                break;
            case 0x01: // RGBAQ
                g->current.rgba = static_cast<uint32_t>(v);
                {
                    const uint32_t qb = static_cast<uint32_t>(v >> 32);
                    float q;
                    std::memcpy(&q, &qb, 4);
                    g->current.q = q;
                }
                break;
            case 0x02: // ST
            {
                const uint32_t sb = static_cast<uint32_t>(v), tb = static_cast<uint32_t>(v >> 32);
                std::memcpy(&g->current.s, &sb, 4);
                std::memcpy(&g->current.t, &tb, 4);
                break;
            }
            case 0x03: // UV
                g->current.u = static_cast<uint32_t>(bitsOf(v, 0, 14));
                g->current.v = static_cast<uint32_t>(bitsOf(v, 16, 14));
                break;
            case 0x04: // XYZF2
            case 0x0C: // XYZF3
                g->current.x = static_cast<int32_t>(bitsOf(v, 0, 16));
                g->current.y = static_cast<int32_t>(bitsOf(v, 16, 16));
                g->current.z = static_cast<uint32_t>(bitsOf(v, 32, 24));
                g->current.fog = static_cast<uint32_t>(bitsOf(v, 56, 8));
                vertexKick(reg == 0x04);
                break;
            case 0x05: // XYZ2
            case 0x0D: // XYZ3
                g->current.x = static_cast<int32_t>(bitsOf(v, 0, 16));
                g->current.y = static_cast<int32_t>(bitsOf(v, 16, 16));
                g->current.z = static_cast<uint32_t>(bitsOf(v, 32, 32));
                vertexKick(reg == 0x05);
                break;
            case 0x06: case 0x07: // TEX0
                g->ctx[reg - 0x06].tex0 = v;
                loadClut(v);
                break;
            case 0x08: case 0x09: g->ctx[reg - 0x08].clamp = v; break;
            case 0x0A: g->current.fog = static_cast<uint32_t>(bitsOf(v, 56, 8)); break;
            case 0x14: case 0x15: g->ctx[reg - 0x14].tex1 = v; break;
            case 0x16: case 0x17: // TEX2: TEX0's palette fields only
            {
                uint64_t &t = g->ctx[reg - 0x16].tex0;
                const uint64_t mask = (0x3Full << 20) | (0xFFFFFFFull << 37) | (0x7ull << 61);
                t = (t & ~mask) | (v & mask);
                loadClut(t);
                break;
            }
            case 0x18: case 0x19: g->ctx[reg - 0x18].xyoffset = v; break;
            case 0x1A: g->prmodecont = v; break;
            case 0x1B: g->prmode = v; break;
            case 0x1C: g->texclut = v; break;
            case 0x34: case 0x35: g->ctx[reg - 0x34].miptbp1 = v; break;
            case 0x36: case 0x37: g->ctx[reg - 0x36].miptbp2 = v; break;
            case 0x3B: g->texa = v; break;
            case 0x3F: // TEXFLUSH
                g->textureCache.clear();
                ++g->texflushes;
                break;
            case 0x3D: g->fogcol = v; break;
            case 0x40: case 0x41: g->ctx[reg - 0x40].scissor = v; break;
            case 0x42: case 0x43: g->ctx[reg - 0x42].alpha = v; break;
            case 0x45: g->dthe = v; break;
            case 0x46: g->colclamp = v; break;
            case 0x47: case 0x48: g->ctx[reg - 0x47].test = v; break;
            case 0x49: g->pabe = v; break;
            case 0x4A: case 0x4B: g->ctx[reg - 0x4A].fba = v; break;
            case 0x4C: case 0x4D: g->ctx[reg - 0x4C].frame = v; break;
            case 0x4E: case 0x4F: g->ctx[reg - 0x4E].zbuf = v; break;
            case 0x50: g->bitbltbuf = v; break;
            case 0x51: g->trxpos = v; break;
            case 0x52: g->trxreg = v; break;
            case 0x53: g->trxdir = v; startTransfer(); break;
            case 0x54: // HWREG: two 32-bit pixels of the transfer
            {
                note("HWREG writes");
                transferPixel(static_cast<uint32_t>(v));
                transferPixel(static_cast<uint32_t>(v >> 32));
                break;
            }
            default:
                break;
            }
        }

        // ---- GIF packets ----

        void packedRegister(uint32_t reg, const uint8_t *q)
        {
            uint64_t lo, hi;
            std::memcpy(&lo, q, 8);
            std::memcpy(&hi, q + 8, 8);
            switch (reg)
            {
            case 0x01: // RGBAQ: R, G, B, A in the four words' low bytes; Q from the last ST
            {
                const uint32_t r = q[0], gg = q[4], b = q[8], a = q[12];
                g->current.rgba = r | (gg << 8) | (b << 16) | (a << 24);
                g->current.q = g->internalQ;
                if (g->stats)
                    ++g->counts.registers[0x01];
                break;
            }
            case 0x02: // ST: S, T, and Q kept for the next RGBAQ
            {
                std::memcpy(&g->current.s, q, 4);
                std::memcpy(&g->current.t, q + 4, 4);
                std::memcpy(&g->internalQ, q + 8, 4);
                if (g->stats)
                    ++g->counts.registers[0x02];
                break;
            }
            case 0x03: // UV
                writeRegister(0x03, (lo & 0x3FFFu) | ((static_cast<uint64_t>(static_cast<uint32_t>(lo >> 32) & 0x3FFFu)) << 16));
                break;
            case 0x04: // XYZF2 (ADC, bit 111, makes it XYZF3), XYZF3: the packed layout
            case 0x0C:
            {
                const uint64_t x = lo & 0xFFFFu, y = (lo >> 32) & 0xFFFFu;
                const uint64_t z = (hi >> 4) & 0xFFFFFFu, f = (hi >> 36) & 0xFFu;
                const bool adc = reg == 0x0C || ((hi >> 47) & 1u);
                writeRegister(adc ? 0x0C : 0x04, x | (y << 16) | (z << 32) | (f << 56));
                break;
            }
            case 0x05: // XYZ2 (ADC makes it XYZ3), XYZ3
            case 0x0D:
            {
                const uint64_t x = lo & 0xFFFFu, y = (lo >> 32) & 0xFFFFu, z = hi & 0xFFFFFFFFu;
                const bool adc = reg == 0x0D || ((hi >> 47) & 1u);
                writeRegister(adc ? 0x0D : 0x05, x | (y << 16) | (z << 32));
                break;
            }
            case 0x0A: // FOG
                writeRegister(0x0A, ((hi >> 36) & 0xFFu) << 56);
                break;
            case 0x0E: // A+D
                writeRegister(static_cast<uint32_t>(hi & 0xFFu), lo);
                break;
            case 0x0F: // NOP
                break;
            default:
                writeRegister(reg, lo);
                break;
            }
        }

        // A run of qwords for the GIF (one transfer's data, in order). Returns false at a packet's end with EOP.
        struct GifReader
        {
            uint64_t tagLo = 0, tagHi = 0;
            uint32_t loopsLeft = 0, regIndex = 0, nreg = 0, flg = 0;
            bool inPacket = false;
            uint64_t pendingReglist = 0; // REGLIST: the 64-bit half not used yet
            bool regHalf = false;

            void qword(const uint8_t *q)
            {
                if (!inPacket || loopsLeft == 0)
                {
                    std::memcpy(&tagLo, q, 8);
                    std::memcpy(&tagHi, q + 8, 8);
                    loopsLeft = static_cast<uint32_t>(bitsOf(tagLo, 0, 15));
                    nreg = static_cast<uint32_t>(bitsOf(tagLo, 60, 4));
                    if (nreg == 0)
                        nreg = 16;
                    flg = static_cast<uint32_t>(bitsOf(tagLo, 58, 2));
                    regIndex = 0;
                    inPacket = loopsLeft != 0;
                    if (g->stats)
                        ++g->counts.packets, ++g->counts.flags[flg];
                    if (bitsOf(tagLo, 46, 1) && flg != 2) // PRE: PRIM from the tag
                        writeRegister(0x00, bitsOf(tagLo, 47, 11));
                    return;
                }
                switch (flg)
                {
                case 0: // PACKED
                    packedRegister(static_cast<uint32_t>((tagHi >> (regIndex * 4)) & 0xFu), q);
                    if (++regIndex >= nreg)
                    {
                        regIndex = 0;
                        --loopsLeft;
                    }
                    break;
                case 1: // REGLIST: two 64-bit registers a qword
                    for (int half = 0; half < 2 && loopsLeft; ++half)
                    {
                        uint64_t v;
                        std::memcpy(&v, q + half * 8, 8);
                        const uint32_t reg = static_cast<uint32_t>((tagHi >> (regIndex * 4)) & 0xFu);
                        if (reg != 0x0E && reg != 0x0F)
                            writeRegister(reg, v);
                        if (++regIndex >= nreg)
                        {
                            regIndex = 0;
                            --loopsLeft;
                        }
                    }
                    break;
                default: // IMAGE (and the disabled 3)
                    imageData(q);
                    --loopsLeft;
                    break;
                }
                if (loopsLeft == 0)
                    inPacket = false;
            }
        };

        GifReader g_reader;     // PATH3: the GIF channel
        GifReader g_vifReader;  // PATH2: VIF1's DIRECT / DIRECTHL data
        GifReader g_vuReader;   // PATH1: VU1's XGKICK

        // What the game sends the GS, to the translation (on its thread, or at once: see feed below).
        enum Feed : uint32_t { kPath3, kPath2, kPath1, kPath1Packet, kFrameEnd };
        void feed(Feed kind, const uint8_t *quadword, uint32_t arg = 0);
        void translate(Feed kind, const uint8_t *quadword, uint32_t arg);

        // VIF1's stream, gathered as its DMA chain is walked (the data as it was when the transfer started), and fed to
        // the VIF1 reader until a VIFcode with its interrupt bit: VIF1 stalls there with VIF1_MARK set and raises
        // INTC 5; NGL's handler reads the MARK, runs its callback and resumes VIF1 with FBRST.STC (vifFbrst).
        std::vector<uint8_t> g_vifStream;
        size_t g_vifAt = 0;
        bool g_vifStalled = false;

        void sendQwords(uint32_t address, uint32_t count, bool spr)
        {
            if (count == 0)
                return;
            const uint32_t guest = spr ? (0x70000000u | (address & 0x3FF0u)) : (address & 0x1FFFFFF0u);
            const uint8_t *p = g->memory(guest, count * 16u);
            if (!p)
            {
                note("transfer from memory not readable");
                return;
            }
            if (g->stats)
                g->counts.qwords += count;
            if (g_toVif)
            {
                g_vifStream.insert(g_vifStream.end(), p, p + count * 16u);
                return;
            }
            for (uint32_t i = 0; i < count; ++i)
                feed(kPath3, p + i * 16u);
        }

        // A source chain being walked: where its next tag is, its call stack. KFF's GIF chains stop at an IRQ tag after
        // each texture (TIE): EAGL's InterruptHandlerGIF restarts the chain once VIF1 has stalled on a VIFcode's
        // interrupt bit too, so each texture is uploaded just before the draws that use it. BozoEngine models neither
        // stall, so the GIF chain is held here at each IRQ and taken on to its next IRQ when VIF1 interrupts (vifInterrupt).
        struct Chain
        {
            uint32_t tadr = 0;
            uint32_t stack[2] = {};
            int depth = 0;
            bool tte = false, tie = false;
        };
        Chain g_gifHeld;          // the GIF chain stopped at an IRQ tag, with more to come
        bool g_gifHolding = false;

        // Walks a chain until its end (false) or an IRQ tag with TIE (true: `c` is where it goes on).
        bool walkChain(Chain &c)
        {
            for (int steps = 0; steps < 100000; ++steps)
            {
                uint32_t &tadr = c.tadr;
                const bool tagSpr = (tadr >> 31) != 0;
                const uint8_t *t = g->memory(tagSpr ? (0x70000000u | (tadr & 0x3FF0u)) : (tadr & 0x1FFFFFF0u), 16);
                if (!t)
                {
                    note("DMA tag not readable");
                    return false;
                }
                uint64_t tag;
                std::memcpy(&tag, t, 8);
                const uint32_t qwc = static_cast<uint32_t>(tag & 0xFFFFu);
                const uint32_t id = static_cast<uint32_t>((tag >> 28) & 7u);
                const bool irq = (tag >> 31) & 1u;
                const uint32_t addr = static_cast<uint32_t>((tag >> 32) & 0x7FFFFFF0u);
                const bool spr = (tag >> 63) & 1u;
                bool end = false;
                // SHREK_GS_DMA=N (with SHREK_GS_TRACE_AT=frame): N chain tags printed.
                static int dmaTrace = [] { const char *e = std::getenv("SHREK_GS_DMA"); return e ? std::atoi(e) : 0; }();
                static const uint64_t dmaAt = [] { const char *e = std::getenv("SHREK_GS_TRACE_AT"); return e ? std::strtoull(e, nullptr, 10) : 0ull; }();
                if (dmaTrace > 0 && g->frameSerial >= dmaAt)
                {
                    --dmaTrace;
                    static const char *const kIds[8] = {"refe", "cnt", "next", "ref", "refs", "call", "ret", "end"};
                    std::fprintf(stderr, "[shrek:dma] ch%u %s tadr %08x %-4s qwc %4u addr %08x irq %d tie %d depth %d\n", g_toVif ? 1u : 2u,
                                 steps ? "  " : "->", tadr, kIds[id], qwc, addr, irq, c.tie, c.depth);
                }
                if (g_toVif && c.tte)
                    g_vifStream.insert(g_vifStream.end(), t + 8, t + 16); // the tag's upper words: VIF codes
                switch (id)
                {
                case 0: // refe
                    sendQwords(addr, qwc, spr);
                    end = true;
                    break;
                case 1: // cnt
                    sendQwords(tadr + 16, qwc, tagSpr);
                    tadr = tadr + 16 + qwc * 16;
                    break;
                case 2: // next
                    sendQwords(tadr + 16, qwc, tagSpr);
                    tadr = addr | (spr ? 0x80000000u : 0u);
                    break;
                case 3: // ref
                case 4: // refs
                    sendQwords(addr, qwc, spr);
                    tadr += 16;
                    break;
                case 5: // call
                    sendQwords(tadr + 16, qwc, tagSpr);
                    if (c.depth >= 2)
                    {
                        note("DMA call too deep");
                        return false;
                    }
                    c.stack[c.depth++] = tadr + 16 + qwc * 16;
                    tadr = addr | (spr ? 0x80000000u : 0u);
                    break;
                case 6: // ret
                    sendQwords(tadr + 16, qwc, tagSpr);
                    if (c.depth == 0)
                        end = true;
                    else
                        tadr = c.stack[--c.depth];
                    break;
                default: // end
                    sendQwords(tadr + 16, qwc, tagSpr);
                    end = true;
                    break;
                }
                if (end)
                    return false;
                if (irq && c.tie)
                    return true;
            }
            note("DMA chain too long");
            return false;
        }

        // The held GIF chain on to its next IRQ (or its end).
        void releaseGif()
        {
            if (!g_gifHolding)
                return;
            const bool wasVif = g_toVif;
            g_toVif = false;
            g_gifHolding = walkChain(g_gifHeld);
            g_toVif = wasVif;
            if (g->stats)
                ++g->counts.gifReleases;
        }

        void pumpVif()
        {
            while (g_vifAt < g_vifStream.size())
            {
                const uint32_t left = static_cast<uint32_t>(g_vifStream.size() - g_vifAt);
                bool interrupted = false;
                g_vifAt += shrek::vu1::codes(g_vifStream.data() + g_vifAt, left, interrupted);
                if (interrupted)
                {
                    g_vifStalled = true;
                    if (g->stats)
                        ++g->counts.vifInterrupts;
                    g->libraries->io.vifMark[1] = shrek::vu1::mark() & 0xFFFFu;
                    releaseGif(); // the GIF chain held at an IRQ tag goes on (KFF's EAGL handshake)
                    if (bozo::ee::Dispatcher *d = g->libraries->dispatcher())
                        d->kernel().irq(false, 5); // INTC_VIF1
                    return;
                }
            }
            g_vifStream.clear();
            g_vifAt = 0;
        }

        // Channel 1 or 2 starts: a normal transfer (MADR, QWC) or a source chain from TADR.
        void transfer(const bozo::libs::IoState::Channel &c)
        {
            const uint32_t mode = (c.chcr >> 2) & 3u;
            if (mode == 0)
            {
                if (g->stats)
                    ++g->counts.normal;
                sendQwords(c.madr, c.qwc, (c.madr >> 31) != 0);
                return;
            }
            if (mode != 1)
            {
                note("GIF interleave mode (ignored)");
                return;
            }
            if (g->stats)
                ++g->counts.chains;
            // QWC is not read: BozoEngine completes transfers at once without counting it down, so it still holds the
            // last normal transfer's size (KFF starts its chains with TADR and CHCR alone, QWC 0 on the console).
            Chain chain;
            chain.tadr = c.tadr;
            chain.tie = (c.chcr >> 7) & 1u;
            chain.tte = (c.chcr >> 6) & 1u;
            if (g_toVif)
            {
                walkChain(chain); // VIF1 does not stop at IRQ tags here (its handshake is the VIFcode interrupt)
                return;
            }
            // A new GIF chain: what the last one still held goes first (nothing interrupted VIF1 for it).
            while (g_gifHolding)
                releaseGif();
            if (walkChain(chain))
            {
                g_gifHeld = chain;
                g_gifHolding = true;
            }
        }

        void onDma(uint32_t channel, const bozo::libs::IoState::Channel &c)
        {
            if (channel == 0)
            {
                // VIF0: gathered like VIF1's stream, apart from what VIF1 still holds, then read at once.
                std::vector<uint8_t> stream;
                std::swap(stream, g_vifStream);
                const bool wasVif = std::exchange(g_toVif, true);
                transfer(c);
                g_toVif = wasVif;
                std::swap(stream, g_vifStream);
                if (!shrek::vu1::vif0(stream.data(), static_cast<uint32_t>(stream.size())))
                    note("VIF0 code not carried out");
            }
            else if (channel == 2)
            {
                g_toVif = false;
                transfer(c);
            }
            else if (channel == 1)
            {
                g_toVif = true;
                if (g->stats)
                    ++g->counts.vifTransfers;
                if (g_vifStalled && g->stats)
                    ++g->counts.vifStartedStalled; // a new transfer while VIF1 waits: queued behind the rest
                transfer(c);
                g_toVif = false;
                if (!g_vifStalled)
                    pumpVif();
            }
        }
    }

    void frameEndNow(bool publish);

    namespace
    {
        void translate(Feed kind, const uint8_t *q, uint32_t arg)
        {
            switch (kind)
            {
            case kPath3: g_reader.qword(q); break;
            case kPath2: g_vifReader.qword(q); break;
            case kPath1: g_vuReader.qword(q); break;
            case kPath1Packet: g_vuReader.inPacket = false; break;
            case kFrameEnd: frameEndNow(arg != 0); break;
            }
        }

        // The translation's thread (gs.h): the game's thread gathers what it sends in `gathering` and hands it over a
        // few thousand quadwords at a time and at each frame end; the thread translates the batches in order. At a frame
        // end the game waits while the thread has an earlier frame still to finish, so it is at most a frame behind.
        struct Command
        {
            Feed kind;
            uint32_t arg;
            uint8_t q[16];
        };
        struct Worker
        {
            std::mutex m;
            std::condition_variable work, done;
            std::deque<std::vector<Command>> batches;
            std::vector<std::vector<Command>> spare;
            std::vector<Command> gathering;
            int framesQueued = 0;
            Published published;
            bool stopping = false;
            std::thread thread;

            void handOver()
            {
                if (gathering.empty())
                    return;
                std::vector<Command> next;
                {
                    std::lock_guard<std::mutex> lock(m);
                    batches.push_back(std::move(gathering));
                    if (!spare.empty())
                    {
                        next = std::move(spare.back());
                        spare.pop_back();
                    }
                }
                work.notify_one();
                gathering = std::move(next);
                gathering.clear();
                gathering.reserve(4096);
            }

            void run()
            {
                for (;;)
                {
                    std::vector<Command> batch;
                    {
                        std::unique_lock<std::mutex> lock(m);
                        work.wait(lock, [&] { return stopping || !batches.empty(); });
                        if (batches.empty())
                            return;
                        batch = std::move(batches.front());
                        batches.pop_front();
                    }
                    for (const Command &c : batch)
                    {
                        translate(c.kind, c.q, c.arg);
                        if (c.kind == kFrameEnd)
                        {
                            std::lock_guard<std::mutex> lock(m);
                            if (c.arg)
                                published = {published.count + 1,
                                             std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                 std::chrono::steady_clock::now().time_since_epoch()).count()};
                            --framesQueued;
                            done.notify_all();
                        }
                    }
                    batch.clear();
                    std::lock_guard<std::mutex> lock(m);
                    spare.push_back(std::move(batch));
                }
            }
        };
        Worker *g_worker = nullptr;

        void feed(Feed kind, const uint8_t *q, uint32_t arg)
        {
            if (!g_worker)
            {
                translate(kind, q, arg);
                return;
            }
            Command &c = g_worker->gathering.emplace_back();
            c.kind = kind;
            c.arg = arg;
            if (q)
                std::memcpy(c.q, q, 16);
            if (kind == kFrameEnd)
            {
                {
                    std::lock_guard<std::mutex> lock(g_worker->m);
                    ++g_worker->framesQueued;
                }
                g_worker->handOver();
                std::unique_lock<std::mutex> lock(g_worker->m);
                g_worker->done.wait(lock, [] { return g_worker->framesQueued <= 1; });
            }
            else if (g_worker->gathering.size() >= 4096)
                g_worker->handOver();
        }
    }

    void flush()
    {
        if (g_worker)
            g_worker->handOver();
    }
    Published published()
    {
        if (!g_worker)
            return {};
        std::lock_guard<std::mutex> lock(g_worker->m);
        return g_worker->published;
    }

    void stop()
    {
        if (!g_worker)
            return;
        Worker *w = g_worker;
        w->handOver();
        {
            std::lock_guard<std::mutex> lock(w->m);
            w->stopping = true;
        }
        w->work.notify_one();
        if (w->thread.joinable())
            w->thread.join();
        g_worker = nullptr; // (left allocated: nothing else holds it)
    }

    uint64_t g_dmaNanos = 0; // time in the DMA hook (VIF, VU1, GS translation; the stats report)
    void install(bozo::libs::Libraries &libraries, Memory memory, bool draw)
    {
        static State state;
        g = &state;
        g->libraries = &libraries;
        g->memory = std::move(memory);
        g->draw = draw;
        const char *s = std::getenv("SHREK_GS_STATS");
        g->stats = s && std::string(s) == "1";
        const char *sync = std::getenv("SHREK_GS_SYNC");
        if (draw && !g->stats && !(sync && *sync == '1') && !g_worker)
        {
            g_worker = new Worker;
            g_worker->gathering.reserve(4096);
            g_worker->thread = std::thread([] { g_worker->run(); });
        }
        libraries.dmaStarted = [](uint32_t channel, const bozo::libs::IoState::Channel &c) {
            const auto t0 = std::chrono::steady_clock::now();
            onDma(channel, c);
            g_dmaNanos += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        };
        // VIF1 resumes on FBRST.STC (bit 3) after an interrupt; a reset (bit 0) drops what it had left (NGL's DMA
        // timeout path resets VIF1 and GIF).
        libraries.vifFbrst = [](uint32_t vif, uint32_t value) {
            if (vif != 1)
                return;
            if (value & 1u)
            {
                g_vifStream.clear();
                g_vifAt = 0;
                g_vifStalled = false;
                return;
            }
            if (value & 8u)
                vifResume();
        };
    }

    void path1(const uint8_t *vuMemory, uint32_t address)
    {
        // An XGKICK: GIF packets from VU1 data memory (1024 quadwords, wrapping) up to the tag with EOP.
        if (!g)
            return;
        if (g->stats)
            ++g->counts.kicks;
        for (int packets = 0; packets < 256; ++packets)
        {
            const uint8_t *tag = vuMemory + 16 * (address & 0x3FFu);
            uint64_t lo;
            std::memcpy(&lo, tag, 8);
            const uint32_t loops = lo & 0x7FFFu, flg = (lo >> 58) & 3u, nreg = (lo >> 60) ? uint32_t(lo >> 60) : 16u;
            const uint32_t qwords = flg == 0 ? loops * nreg : flg == 1 ? (loops * nreg + 1) / 2 : loops;
            feed(kPath1Packet, nullptr);
            feed(kPath1, tag);
            for (uint32_t i = 1; i <= qwords; ++i)
                feed(kPath1, vuMemory + 16 * ((address + i) & 0x3FFu));
            address += qwords + 1;
            if ((lo >> 15) & 1u)
                break;
        }
    }

    void vifResume()
    {
        if (!g || !g_vifStalled)
            return;
        g_vifStalled = false;
        pumpVif();
    }

    void directQuadword(const uint8_t *quadword)
    {
        if (g)
            feed(kPath2, quadword);
    }

    void frameEnd(bool publish)
    {
        if (g)
            feed(kFrameEnd, nullptr, publish ? 1u : 0u);
    }

    void frameEndNow(bool publish)
    {
        if (!g)
            return;
        ++g->frameSerial;
        const bool had3D = g->triangles >= 16;
        g->triangles = 0;
        // Widescreen: this picture shown at the shape its 2D was drawn for; the next drawn wide if this one had 3D.
        const float aspect = g_aspect.load(std::memory_order_relaxed);
        const bool wide = aspect > 4.0f / 3.0f + 0.01f;
        if (auto *show = g_showAspect.load(std::memory_order_relaxed); show && publish)
            show(g_wideNow && wide ? aspect : 0.0f);
        g_wideNow = wide && had3D;
        g_wideSqueeze = g_wideNow ? (4.0f / 3.0f) / aspect : 1.0f;
        flushBatch();
        g->lastFbps = std::move(g->drawnFbps);
        g->drawnFbps.clear();
        g->textureCache.clear();
        if (g->mainFbp != kNoFbp)
        {
            g->lastMainFbp = g->mainFbp;
            if (g->thisScreen.fbp != g->screens[0].fbp)
                g->screens[1] = g->screens[0];
            g->screens[0] = g->thisScreen;
        }
        g->mainFbp = kNoFbp;
        endPicture();
        if (g->frameBegun)
        {
            render::Renderer &r = render::Renderer::instance();
            if (publish)
            {
                r.endFrame();
                if (g->stats)
                    ++g->counts.published;
            }
            g->frameBegun = false;
        }
        // Old textures out (a minute unused).
        if ((g->frameSerial & 255u) == 0)
        {
            for (auto it = g->textures.begin(); it != g->textures.end();)
                it = g->frameSerial - it->second.lastUsed > 3600 ? g->textures.erase(it) : std::next(it);
        }
    }

    void setAspect(float aspect) { g_aspect.store(aspect, std::memory_order_relaxed); }
    void onShowAspect(void (*showAspect)(float)) { g_showAspect.store(showAspect, std::memory_order_relaxed); }

    std::string statsReport()
    {
        if (!g || !g->stats)
            return {};
        const Stats &s = g->counts;
        std::string out;
        char line[256];
        std::snprintf(line, sizeof(line), "[shrek:gs] time in DMA (VIF, VU1, GS) %.2f s\n", g_dmaNanos / 1e9);
        out += line;
        std::snprintf(line, sizeof(line),
                      "[shrek:gs] chains %llu, normal transfers %llu, qwords %llu, GIF tags %llu, image qwords %llu, uploads %llu, copies %llu\n",
                      (unsigned long long)s.chains, (unsigned long long)s.normal, (unsigned long long)s.qwords,
                      (unsigned long long)s.packets, (unsigned long long)s.imageQwords, (unsigned long long)s.uploads,
                      (unsigned long long)s.copies);
        out += line;
        static const char *names[8] = {"point", "line", "linestrip", "triangle", "tristrip", "trifan", "sprite", "?"};
        out += "[shrek:gs] primitives:";
        for (int i = 0; i < 8; ++i)
            if (s.prims[i])
                out += std::string(" ") + names[i] + " " + std::to_string(s.prims[i]);
        out += ", textured " + std::to_string(s.primTextured) + ", blended " + std::to_string(s.primBlended) + ", draws " +
               std::to_string(s.draws) + ", frames published " + std::to_string(s.published) + ", textures cached " +
               std::to_string(g->textures.size()) + "\n";
        auto map = [&](const char *title, const std::map<uint32_t, uint64_t> &m) {
            out += std::string("[shrek:gs] ") + title + ":";
            for (const auto &[k, n] : m)
            {
                std::snprintf(line, sizeof(line), " 0x%x x%llu", k, (unsigned long long)n);
                out += line;
            }
            out += "\n";
        };
        map("GIF modes (0 packed, 1 reglist, 2 image)", s.flags);
        out += "[shrek:gs] VIF1 transfers " + std::to_string(s.vifTransfers) + "\n";
        out += "[shrek:gs] VIF1 interrupts " + std::to_string(s.vifInterrupts) + ", transfers started while stalled " +
               std::to_string(s.vifStartedStalled) + "\n";
        out += "[shrek:gs] XGKICKs " + std::to_string(s.kicks) + ", GIF chain releases " + std::to_string(s.gifReleases) +
               ", draws from GPU images " + std::to_string(s.previousFrameDraws) + ", off-screen sprites into GS memory " +
               std::to_string(s.softwareDraws) + ", into its Z buffer " + std::to_string(s.depthAliasDraws) + ", auxiliary images " + std::to_string(g->aux.size()) +
               ", TEXFLUSH " + std::to_string(g->texflushes) + "\n" + shrek::vu1::statsReport();
        map("registers", s.registers);
        map("frame buffers (FBP)", s.fbps);
        out += "[shrek:gs] textures decoded again from rewritten pages: none (same bytes, decode reused) " +
               std::to_string(s.textureReuses) + (s.reuseChecks ? ", checked " + std::to_string(s.reuseChecks) + " (differing " +
               std::to_string(s.reuseDifferences) + ")" : std::string()) + "\n";
        map("texture formats", s.texPsm);
        map("upload formats", s.uploadPsm);
        for (const auto &[what, n] : s.notes)
            out += "[shrek:gs] " + what + ": " + std::to_string(n) + "\n";
        return out;
    }
}
