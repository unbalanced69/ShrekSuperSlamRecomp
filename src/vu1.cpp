// Shrek SuperSlam's VIF1 stream and VU1 microprograms (vu1.h).
//
// Adapted from Shinobido_WOTN_Recomp (runtime/shino_vu.h, runtime/shino_vu1.cpp), MIT licence:
// Copyright (c) 2026 The Bozos (boubou666, Arzaroth) and Shinobido_WOTN_Recomp contributors (THIRD_PARTY.md).
//
// The VU1: 32 vector, 16 integer registers, ACC, Q, P, I, R; one pair a step, the lower instruction reading its
// operands before the upper's result is committed; Q lands 7 pairs after DIV / SQRT (13 for RSQRT) or at WAITQ; the
// MAC flags FMAND / FMEQ / FMOR read are those of 4 pairs earlier; branches have a delay slot; the E bit ends the
// program after the next pair. Floats are the PC's (no PS2 overflow rules beyond clamping to the largest finite).
#include "vu1.h"

#include "bozo/context.h"

#include "gs.h"

#include <algorithm>
#include <array>
#include <set>
#include <chrono>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <string>
#include <utility>
#include <vector>

namespace shrek::vu1
{
    namespace
    {
        // ---- The unit and its operations (shino_vu.h) -------------------------------------------------------------
        struct Vec
        {
            float f[4] = {0, 0, 0, 0}; // x y z w
        };
        // The vector registers: apart, so the generated code keeps them in a local copy (the CPU's own registers) while a
        // piece runs.
        struct Regs
        {
            Vec vf[32];
            Vec acc;
            float q = 0, i = 0;
        };
        struct Unit : Regs
        {
            Unit() { vf[0].f[3] = 1.0f; } // vf0 is the constant (0, 0, 0, 1): writes to it are dropped
            uint16_t vi[16] = {};
            float p = 0;
            uint32_t r = 0x3F800000u;
            uint32_t clip = 0, status = 0;
            uint16_t mac = 0;
            // The pipeline's timing, in cycles (one a pair, more when a pair stalls): a pair issues once the vector
            // registers it reads are written (4 cycles after the writer issued, field by field), and the flags an
            // instruction sets are seen by the FC* / FS* / FM* instructions issued 4 cycles after it. NGL's clipper
            // reads the clip flag 3 pairs after a CLIP, behind a register stall of 2 cycles; its particles read the
            // sign flags of two SUBs 4 pairs after each.
            uint64_t cycle = 0, now = 0;              // the last pair's issue cycle; the running pair's
            std::array<std::array<uint64_t, 4>, 32> ready{}; // when each vf field's pending write lands
            struct Flags { uint64_t at; uint32_t clip, status; uint16_t mac; };
            std::array<Flags, 8> flagRing{}; // the flags after each of the last 8 pairs, and when they are seen
            uint32_t flagAt = 0;
            float pendingQ = 0;
            bool qPending = false; // a DIV / SQRT / RSQRT in flight: Q becomes pendingQ at cycle qAt
            uint64_t qAt = 0;
            float pendingP = 0;
            bool pPending = false; // an EFU operation (ESADD .. EEXP) in flight: P becomes pendingP at cycle pAt
            uint64_t pAt = 0;
            alignas(16) uint8_t mem[16384] = {};
            uint32_t micro[4096] = {}; // 2048 pairs: lower at even, upper at odd
            uint32_t tpc = 0;          // where the last program stopped (MSCNT)
            uint64_t programs = 0, pairs = 0, kicks = 0, refused = 0, unfinished = 0;
            std::array<uint64_t, 0x30> flagOps{}; // FCEQ..FCGET (0x10..0x1C), CLIP as 0x2F
            static constexpr uint32_t qwMask = 0x3FFu;  // its quadwords
            static constexpr uint32_t pcMask = 0x3FF8u; // the code memory's bytes (pairs of 8)
        };

        constexpr float kFloatMax = 3.40282347e38f;
        float asF(uint32_t v) { return std::bit_cast<float>(v); }
        uint32_t asU(float v) { return std::bit_cast<uint32_t>(v); }
        // The VU has no infinities or NaNs: exponent 255 is an ordinary (huge) number. As an operand it stands as the
        // largest finite float of its sign (as PCSX2 clamps), so 0xFFFFFFFF (KFF's guard-band factor) times w is a huge
        // negative number, not NaN; results that overflow saturate the same way.
        float vuF(float v)
        {
            const uint32_t u = asU(v);
            return (u & 0x7F800000u) == 0x7F800000u ? asF((u & 0x80000000u) | 0x7F7FFFFFu) : v;
        }
        float clampF(float v) { return vuF(v); }
        [[gnu::always_inline]] inline __m128 vuV(__m128 v)
        {
            // As integers: a positive number is at most 0x7F7FFFFF, a negative one (unsigned: above every positive one) at
            // most 0xFF7FFFFF.
            const __m128i u = _mm_min_epi32(_mm_castps_si128(v), _mm_set1_epi32(0x7F7FFFFF));
            return _mm_castsi128_ps(_mm_min_epu32(u, _mm_set1_epi32(static_cast<int>(0xFF7FFFFFu))));
        }
        int16_t s16(uint32_t v) { return static_cast<int16_t>(v); }
        // dest bits: x = 8, y = 4, z = 2, w = 1 (instruction bits 24..21)
        bool has(uint32_t dest, int field) { return (dest >> (3 - field)) & 1u; }

        // The lanes a dest field writes (x in lane 0), as masks; and 4 bits reversed (lane order to the MAC's x = bit 3).
        struct LaneMasks
        {
            __m128 m[16];
            uint8_t rev[16];
            LaneMasks()
            {
                for (uint32_t dest = 0; dest < 16; ++dest)
                {
                    alignas(16) uint32_t w[4];
                    for (int f = 0; f < 4; ++f)
                        w[f] = has(dest, f) ? 0xFFFFFFFFu : 0u;
                    m[dest] = _mm_load_ps(reinterpret_cast<const float *>(w));
                    rev[dest] = static_cast<uint8_t>(((dest & 1u) << 3) | ((dest & 2u) << 1) | ((dest & 4u) >> 1) | ((dest & 8u) >> 3));
                }
            }
        };
        const LaneMasks g_lanes;

        [[gnu::always_inline]] inline __m128 destMask(uint32_t dest)
        {
            return _mm_castsi128_ps(_mm_set_epi32(dest & 1u ? -1 : 0, dest & 2u ? -1 : 0, dest & 4u ? -1 : 0, dest & 8u ? -1 : 0));
        }
        [[gnu::always_inline]] inline __m128 blend(uint32_t dest, __m128 value, __m128 old)
        {
            const __m128 m = destMask(dest);
            return _mm_or_ps(_mm_and_ps(m, value), _mm_andnot_ps(m, old));
        }
        [[gnu::always_inline]] inline __m128 blendMask(__m128 m, __m128 a, __m128 b) { return _mm_or_ps(_mm_and_ps(m, a), _mm_andnot_ps(m, b)); }
        [[gnu::always_inline]] inline __m128 negated(__m128 v) { return _mm_xor_ps(v, _mm_set1_ps(-0.0f)); }
        // The VU cuts every result toward zero (TowardZero, set while a program runs), where an overflow comes out as the
        // largest finite number: productV and sumV give it as an infinity, for ACC (accumulate). Told from a product or a
        // sum that is exactly the largest number by doing it again scaled down, which is rare.
        [[gnu::always_inline]] inline __m128 atMost(__m128 r)
        {
            return _mm_cmpeq_ps(_mm_andnot_ps(_mm_set1_ps(-0.0f), r), _mm_set1_ps(3.40282346638528859812e38f));
        }
        [[gnu::noinline]] __m128 overflowed(__m128 r, __m128 scaled, float limit)
        {
            const __m128 over = _mm_cmpge_ps(_mm_andnot_ps(_mm_set1_ps(-0.0f), scaled), _mm_set1_ps(limit));
            const __m128 infinity = _mm_or_ps(_mm_and_ps(r, _mm_set1_ps(-0.0f)), _mm_castsi128_ps(_mm_set1_epi32(0x7F800000)));
            return blendMask(over, infinity, r);
        }
        [[gnu::always_inline]] inline __m128 productV(__m128 a, __m128 b)
        {
            const __m128 r = _mm_mul_ps(a, b);
            if (_mm_movemask_ps(atMost(r))) [[unlikely]]
                return overflowed(r, _mm_mul_ps(_mm_mul_ps(a, _mm_set1_ps(0x1p-32f)), b), 0x1p96f);
            return r;
        }
        [[gnu::always_inline]] inline __m128 sumV(__m128 a, __m128 b)
        {
            const __m128 r = _mm_add_ps(a, b);
            if (_mm_movemask_ps(atMost(r))) [[unlikely]]
                return overflowed(r, _mm_add_ps(_mm_mul_ps(a, _mm_set1_ps(0.5f)), _mm_mul_ps(b, _mm_set1_ps(0.5f))), 0x1p127f);
            return r;
        }
        float product(float a, float b) { return _mm_cvtss_f32(productV(_mm_set1_ps(a), _mm_set1_ps(b))); }
        float sum(float a, float b) { return _mm_cvtss_f32(sumV(_mm_set1_ps(a), _mm_set1_ps(b))); }

        // MXCSR's rounding control (bits 13-14) and denormal bits: toward zero while a program runs, to nearest for what it kicks (the GS's
        // side is the host's own arithmetic).
        struct Rounding
        {
            unsigned saved = _mm_getcsr();
            explicit Rounding(unsigned control) { _mm_setcsr((saved & ~0xE040u) | control); }
            ~Rounding() { _mm_setcsr(saved); }
            Rounding(const Rounding &) = delete;
            Rounding &operator=(const Rounding &) = delete;
        };
        // kNoDenormals: none as operands (bit 6) or results (bit 15) while a VU1 program runs: the VU takes and makes zeros,
        // and a PC takes over a hundred cycles for each.
        constexpr unsigned kTowardZero = 0x6000u, kNearest = 0u, kNoDenormals = 0x8040u;

        // x > y, field by field: `yes`, else `no`. MAX and MINI compare the bits (sign and magnitude), so they carry an
        // integer held in a register, a denormal as a float, unharmed; the PC's would make it zero.
        [[gnu::always_inline]] inline __m128 greaterV(__m128 x, __m128 y, __m128 no, __m128 yes)
        {
            auto key = [](__m128 v) {
                const __m128i u = _mm_castps_si128(v);
                return _mm_xor_si128(u, _mm_srli_epi32(_mm_srai_epi32(u, 31), 1));
            };
            return blendMask(_mm_castsi128_ps(_mm_cmpgt_epi32(key(x), key(y))), yes, no);
        }

        // ACC + p, the second half of MADD / MSUB (p the product, negated for MSUB). The accumulator keeps an overflow as
        // an infinity (the only one kept: every other result saturates to a finite number), since the hardware
        // remembers it: a product that overflows is the result whatever ACC holds, and after an operation on ACC that
        // overflowed the result stays at ACC's largest magnitude, even when a huge product of the other sign is added
        // (the FPU's rule as PCSX2's iFPUd.cpp gives it: adda -MAX, -MAX; madd MAX, 1.0 is -MAX, not 0). Havok's
        // friction (VU0 program 0x500) compares two saturated squares so: with 0, a held weapon's stored friction grew
        // to 3.4e38 and threw the weapon out of the arena when it was dropped.
        [[gnu::always_inline]] inline __m128 accumulate(__m128 acc, __m128 p)
        {
            const __m128 r = sumV(acc, p);
            return blendMask(_mm_cmpunord_ps(r, r), p, r); // infinities of opposite signs: the product's
        }
        float accumulate(float acc, float p)
        {
            const float r = sum(acc, p);
            return r != r ? p : r;
        }
        // STATUS from an operation's MAC flags: Z and S now, and the sticky ZS (bit 6) and SS (bit 7) that stay set
        // until FSSET clears them (clippers test them with FSAND).
        [[gnu::always_inline]] inline void setStatus(Unit &v, uint16_t mac)
        {
            const uint32_t z = (mac & 0xF) ? 1u : 0u, s = (mac & 0xF0) ? 1u : 0u;
            v.status = (v.status & ~3u) | z | (s << 1) | (z << 6) | (s << 7);
        }
        [[gnu::always_inline]] inline void setFlags(Unit &v, uint32_t dest, __m128 r)
        {
            const uint32_t on = static_cast<uint32_t>(_mm_movemask_ps(destMask(dest)));
            const uint32_t zero = static_cast<uint32_t>(_mm_movemask_ps(_mm_cmpeq_ps(r, _mm_setzero_ps()))) & on;
            const uint32_t sign = static_cast<uint32_t>(_mm_movemask_ps(r)) & on;
            const uint16_t mac = static_cast<uint16_t>(g_lanes.rev[zero] | (g_lanes.rev[sign] << 4));
            v.mac = mac;
            setStatus(v, mac);
        }
        Vec itofV(const Vec &s, int n)
        {
            static constexpr float scale[4] = {1.0f, 1.0f / 16.0f, 1.0f / 4096.0f, 1.0f / 32768.0f};
            Vec r;
            for (int f = 0; f < 4; ++f)
                r.f[f] = float(static_cast<int32_t>(asU(s.f[f]))) * scale[n];
            return r;
        }
        Vec ftoiV(const Vec &s, int n)
        {
            static constexpr float scale[4] = {1.0f, 16.0f, 4096.0f, 32768.0f};
            Vec r;
            for (int f = 0; f < 4; ++f)
            {
                const double d = double(s.f[f]) * scale[n];
                const int32_t x = d >= 2147483647.0 ? INT32_MAX : d <= -2147483648.0 ? INT32_MIN : static_cast<int32_t>(d);
                r.f[f] = asF(static_cast<uint32_t>(x));
            }
            return r;
        }
        uint32_t clipV(uint32_t clip, const Vec &Sraw, const Vec &T)
        {
            const float wv = std::fabs(vuF(T.f[3]));
            const Vec S = {{vuF(Sraw.f[0]), vuF(Sraw.f[1]), vuF(Sraw.f[2]), 0.0f}};
            uint32_t bits = 0;
            if (S.f[0] > wv) bits |= 1;
            if (S.f[0] < -wv) bits |= 2;
            if (S.f[1] > wv) bits |= 4;
            if (S.f[1] < -wv) bits |= 8;
            if (S.f[2] > wv) bits |= 16;
            if (S.f[2] < -wv) bits |= 32;
            return ((clip << 6) | bits) & 0xFFFFFFu;
        }

        // The unit the interpreter runs: VU1, or VU0 while runVu0 runs one of its microprograms.
        Unit g_vu1;
        Unit *g_unit = &g_vu1;
        uint32_t g_programStart = 0, g_pc = 0; // the running program's start and pair (dumps)
        // SHREK_VU_DUMP: the last pairs run (pc, vi1..vi15, clip), printed with the dump.
        struct Step { uint16_t pc; uint16_t vi[16]; uint32_t clip; };
        std::array<Step, 4096> g_steps{};
        uint32_t g_stepAt = 0;
        const bool g_stepTrace = std::getenv("SHREK_VU_DUMP") != nullptr;
        uint64_t g_kickNanos = 0; // time in the GS translator from XGKICKs (part of the programs' time; the stats report)
        // SHREK_VU_STALLS=0: no pair waits for the registers it reads (Unit::cycle); flags are then seen 4 pairs late.
        const bool g_stalls = [] { const char *e = std::getenv("SHREK_VU_STALLS"); return !(e && e[0] == '0'); }();
        Vec &memVec(uint32_t qw) { return *reinterpret_cast<Vec *>((*g_unit).mem + 16 * (qw & Unit::qwMask)); }
        uint32_t &memWord(uint32_t qw, int field) { return reinterpret_cast<uint32_t *>((*g_unit).mem + 16 * (qw & Unit::qwMask))[field]; }

        // ---- The VIF ------------------------------------------------------------------------------------------------
        uint32_t g_mark = 0; // the last MARK VIFcode's immediate (VIF1_MARK)
        struct Vif
        {
            uint32_t cl = 1, wl = 1, mode = 0, mask = 0, row[4] = {}, col[4] = {};
            uint32_t base = 0, offset = 0, tops = 0, top = 0, itops = 0, itop = 0;
            bool dbf = false;
            uint32_t code = 0;         // the command whose data is being gathered
            std::vector<uint8_t> data; // its data so far
            uint32_t need = 0;         // bytes it needs
            std::array<uint64_t, 128> counts{};
        } g_vif;

        // ---- The upper instruction (shino_vu1.cpp's upper / commitUpper) -----------------------------------------
        struct UpperResult
        {
            bool writes = false, toAcc = false, setsMac = false, clip = false;
            uint32_t reg = 0, dest = 0;
            Vec value;
            uint32_t clipValue = 0;
        };

        [[gnu::always_inline]] inline void upperInline(Regs &x, uint32_t w, UpperResult &out)
        {
            Unit &v = (*g_unit);
            const uint32_t dest = (w >> 21) & 0xFu, ft = (w >> 16) & 31u, fs = (w >> 11) & 31u, fd = (w >> 6) & 31u;
            const uint32_t op = w & 0x3Fu, bc = w & 3u;
            Vec S = x.vf[fs], T = x.vf[ft]; // as operands (vuF)
            for (int f = 0; f < 4; ++f)
            {
                S.f[f] = vuF(S.f[f]);
                T.f[f] = vuF(T.f[f]);
            }
            out.dest = dest;
            auto operand = [&](int kind, int f) -> float { // 0 ft, 1 broadcast, 2 q, 3 i
                switch (kind)
                {
                case 0: return T.f[f];
                case 1: return T.f[bc];
                case 2: return vuF(x.q);
                default: return vuF(x.i);
                }
            };
            auto arith = [&](int fn, int kind, bool toAcc, uint32_t reg) {
                out.writes = true;
                out.toAcc = toAcc;
                out.reg = reg;
                out.setsMac = fn <= 4;
                for (int f = 0; f < 4; ++f)
                {
                    const float a = S.f[f], b = operand(kind, f);
                    float r = 0;
                    switch (fn)
                    {
                    case 0: r = sum(a, b); break;
                    case 1: r = sum(a, -b); break;
                    case 2: r = accumulate(x.acc.f[f], product(a, b)); break;
                    case 3: r = accumulate(x.acc.f[f], -product(a, b)); break;
                    case 4: r = product(a, b); break;
                    case 5: r = _mm_cvtss_f32(greaterV(_mm_set_ss(b), _mm_set_ss(a), _mm_set_ss(a), _mm_set_ss(b))); break;
                    default: r = _mm_cvtss_f32(greaterV(_mm_set_ss(b), _mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(a))); break;
                    }
                    out.value.f[f] = toAcc ? r : clampF(r);
                }
            };
            if (op < 0x3C)
            {
                switch (op)
                {
                case 0x00: case 0x01: case 0x02: case 0x03: arith(0, 1, false, fd); return;
                case 0x04: case 0x05: case 0x06: case 0x07: arith(1, 1, false, fd); return;
                case 0x08: case 0x09: case 0x0A: case 0x0B: arith(2, 1, false, fd); return;
                case 0x0C: case 0x0D: case 0x0E: case 0x0F: arith(3, 1, false, fd); return;
                case 0x10: case 0x11: case 0x12: case 0x13: arith(5, 1, false, fd); return;
                case 0x14: case 0x15: case 0x16: case 0x17: arith(6, 1, false, fd); return;
                case 0x18: case 0x19: case 0x1A: case 0x1B: arith(4, 1, false, fd); return;
                case 0x1C: arith(4, 2, false, fd); return; // MULq
                case 0x1D: arith(5, 3, false, fd); return; // MAXi
                case 0x1E: arith(4, 3, false, fd); return; // MULi
                case 0x1F: arith(6, 3, false, fd); return; // MINIi
                case 0x20: arith(0, 2, false, fd); return; // ADDq
                case 0x21: arith(2, 2, false, fd); return; // MADDq
                case 0x22: arith(0, 3, false, fd); return; // ADDi
                case 0x23: arith(2, 3, false, fd); return; // MADDi
                case 0x24: arith(1, 2, false, fd); return; // SUBq
                case 0x25: arith(3, 2, false, fd); return; // MSUBq
                case 0x26: arith(1, 3, false, fd); return; // SUBi
                case 0x27: arith(3, 3, false, fd); return; // MSUBi
                case 0x28: arith(0, 0, false, fd); return; // ADD
                case 0x29: arith(2, 0, false, fd); return; // MADD
                case 0x2A: arith(4, 0, false, fd); return; // MUL
                case 0x2B: arith(5, 0, false, fd); return; // MAX
                case 0x2C: arith(1, 0, false, fd); return; // SUB
                case 0x2D: arith(3, 0, false, fd); return; // MSUB
                case 0x2E: // OPMSUB: fd = ACC - fs.yzx * ft.zxy
                    out.writes = true; out.reg = fd; out.setsMac = true;
                    out.value.f[0] = clampF(accumulate(x.acc.f[0], -product(S.f[1], T.f[2])));
                    out.value.f[1] = clampF(accumulate(x.acc.f[1], -product(S.f[2], T.f[0])));
                    out.value.f[2] = clampF(accumulate(x.acc.f[2], -product(S.f[0], T.f[1])));
                    out.value.f[3] = x.vf[fd].f[3];
                    return;
                case 0x2F: arith(6, 0, false, fd); return; // MINI
                default: ++v.refused; return;
                }
            }
            const uint32_t sp = ((w >> 6) & 0x1Fu) << 2 | (w & 3u);
            switch (sp)
            {
            case 0x00: case 0x01: case 0x02: case 0x03: arith(0, 1, true, 0); return;
            case 0x04: case 0x05: case 0x06: case 0x07: arith(1, 1, true, 0); return;
            case 0x08: case 0x09: case 0x0A: case 0x0B: arith(2, 1, true, 0); return;
            case 0x0C: case 0x0D: case 0x0E: case 0x0F: arith(3, 1, true, 0); return;
            case 0x10: case 0x11: case 0x12: case 0x13: // ITOF0/4/12/15
                out.writes = true; out.reg = ft;
                out.value = itofV(x.vf[fs], static_cast<int>(sp - 0x10));
                return;
            case 0x14: case 0x15: case 0x16: case 0x17: // FTOI0/4/12/15
                out.writes = true; out.reg = ft;
                out.value = ftoiV(S, static_cast<int>(sp - 0x14));
                return;
            case 0x18: case 0x19: case 0x1A: case 0x1B: arith(4, 1, true, 0); return;
            case 0x1C: arith(4, 2, true, 0); return; // MULAq
            case 0x1D: // ABS
                out.writes = true; out.reg = ft;
                for (int f = 0; f < 4; ++f)
                    out.value.f[f] = std::fabs(vuF(x.vf[fs].f[f]));
                return;
            case 0x1E: arith(4, 3, true, 0); return; // MULAi
            case 0x1F: // CLIP: fs.xyz against ft.w
                ++v.flagOps[0x2F];
                out.clip = true;
                out.clipValue = clipV(v.clip, x.vf[fs], x.vf[ft]);
                return;
            case 0x20: arith(0, 2, true, 0); return; // ADDAq
            case 0x21: arith(2, 2, true, 0); return; // MADDAq
            case 0x22: arith(0, 3, true, 0); return; // ADDAi
            case 0x23: arith(2, 3, true, 0); return; // MADDAi
            case 0x24: arith(1, 2, true, 0); return; // SUBAq
            case 0x25: arith(3, 2, true, 0); return; // MSUBAq
            case 0x26: arith(1, 3, true, 0); return; // SUBAi
            case 0x27: arith(3, 3, true, 0); return; // MSUBAi
            case 0x28: arith(0, 0, true, 0); return; // ADDA
            case 0x29: arith(2, 0, true, 0); return; // MADDA
            case 0x2A: arith(4, 0, true, 0); return; // MULA
            case 0x2C: arith(1, 0, true, 0); return; // SUBA
            case 0x2D: arith(3, 0, true, 0); return; // MSUBA
            case 0x2E: // OPMULA: ACC = fs.yzx * ft.zxy
                out.writes = true; out.toAcc = true; out.setsMac = true;
                out.value.f[0] = product(S.f[1], T.f[2]);
                out.value.f[1] = product(S.f[2], T.f[0]);
                out.value.f[2] = product(S.f[0], T.f[1]);
                out.value.f[3] = x.acc.f[3];
                out.dest = 0xE;
                return;
            case 0x2F: return; // NOP
            default: ++v.refused; return;
            }
        }

        void upper(uint32_t w, UpperResult &out) { upperInline(*g_unit, w, out); }

        [[gnu::always_inline]] inline void commitUpperInline(Regs &x, const UpperResult &u)
        {
            Unit &v = (*g_unit);
            if (u.clip)
                v.clip = u.clipValue;
            if (!u.writes)
                return;
            // vf0 keeps its value, but the operation still sets the MAC and status flags: NGL tests a sphere against
            // planes with MADDw vf0 / MSUBw vf0 and reads only the flags (FSAND, FMAND).
            const bool keep = !u.toAcc && u.reg == 0;
            Vec &d = u.toAcc ? x.acc : x.vf[u.reg];
            uint16_t mac = 0;
            for (int f = 0; f < 4; ++f)
                if (has(u.dest, f))
                {
                    if (!keep)
                        d.f[f] = u.value.f[f];
                    if (u.setsMac)
                    {
                        if (u.value.f[f] == 0.0f) mac |= 1u << (3 - f);
                        if (std::signbit(u.value.f[f])) mac |= 1u << (7 - f);
                    }
                }
            if (u.setsMac)
            {
                v.mac = mac;
                setStatus(v, mac);
            }
        }

        void commitUpper(const UpperResult &u) { commitUpperInline(*g_unit, u); }

        // ---- Pairs decoded once (the arithmetic on whole vectors, the common lower instructions) ------------------
        enum UpperKind : uint8_t { kUpperScalar, kUpperArith, kUpperNop };
        struct Decoded
        {
            uint32_t lo = 0, up = 0;
            bool valid = false;
            uint8_t kind = kUpperScalar, fn = 0, operand = 0, dest = 0, fs = 0, ft = 0, fd = 0, bc = 0;
            bool toAcc = false, setsMac = false;
            uint8_t xtop = 0, xreg = 0; // 1 XTOP, 2 XITOP into vi[xreg]
            uint8_t efu = 0;            // an EFU operation's latency in cycles (efuLatency), 1 for WAITP
            uint8_t lk = 0, is = 0, it = 0, id = 0, ldest = 0, fsf = 0, ftf = 0;
            __m128 (*arith)(const Regs &, const Decoded &) = nullptr; // kUpperArith: the operation, specialised (arithFor)
            int32_t imm = 0;
            uint32_t target = 0;
            // The vector registers the pair reads and writes, with their fields (bit 0 x .. bit 3 w): the stalls.
            uint8_t clean = 0; // bit 0: the first operand needs no clamping, bit 1: the second (Plan::clean)
            uint8_t readReg[3] = {}, readMask[3] = {}, writeReg[2] = {}, writeMask[2] = {};
        };
        std::array<Decoded, 2048> g_decoded;

        enum LowerKind : uint8_t
        {
            kLowerSlow, kLowerNone, kIadd, kIsub, kIaddi, kIand, kIor, kIaddiu, kIsubiu, kMove, kMr32, kLqi, kSqi, kLqd, kSqd,
            kLq, kSq, kIlw, kIsw, kIlwr, kIswr, kMtir, kMfir, kDiv, kSqrt, kRsqrt, kWaitq, kB, kBal, kJr, kJalr, kIbeq, kIbne,
            kIbltz, kIbgtz, kIblez, kIbgez,
        };

        // How long after an EFU operation P changes, in cycles; 1 marks WAITP, 0 everything else.
        constexpr uint8_t efuLatency(uint32_t sp)
        {
            switch (sp)
            {
            case 0x70: return 11;                       // ESADD
            case 0x71: case 0x72: return 18;            // ERSADD, ELENG
            case 0x73: return 24;                       // ERLENG
            case 0x74: case 0x75: case 0x7D: return 54; // EATANxy, EATANxz, EATAN
            case 0x76: case 0x78: case 0x7A: return 12; // ESUM, ESQRT, ERCPR
            case 0x79: return 18;                       // ERSQRT
            case 0x7B: return 1;                        // WAITP
            case 0x7C: return 29;                       // ESIN
            case 0x7E: return 44;                       // EEXP
            default: return 0;
            }
        }

        constexpr void decodeLower(Decoded &d, uint32_t lo, uint32_t up, uint32_t pc)
        {
            d.is = (lo >> 11) & 31u;
            d.it = (lo >> 16) & 31u;
            d.id = (lo >> 6) & 31u;
            d.ldest = (lo >> 21) & 0xFu;
            d.fsf = (lo >> 21) & 3u;
            d.ftf = (lo >> 23) & 3u;
            const int32_t imm11 = static_cast<int32_t>(lo << 21) >> 21;
            d.target = static_cast<uint32_t>((static_cast<int64_t>(pc) + 8 + static_cast<int64_t>(imm11) * 8) & Unit::pcMask);
            d.lk = kLowerSlow;
            if ((up >> 31) & 1u)
            {
                d.lk = kLowerNone; // LOI: the lower word is I's value
                return;
            }
            if (lo >> 31)
            {
                switch (lo & 0x3Fu)
                {
                case 0x30: d.lk = kIadd; return;
                case 0x31: d.lk = kIsub; return;
                case 0x32: d.lk = kIaddi; d.imm = static_cast<int32_t>(lo << 21) >> 27; return;
                case 0x34: d.lk = kIand; return;
                case 0x35: d.lk = kIor; return;
                default: break;
                }
                if ((lo & 0x3Fu) < 0x3C)
                    return;
                switch (((lo >> 6) & 0x1Fu) << 2 | (lo & 3u))
                {
                case 0x30: d.lk = kMove; return;
                case 0x31: d.lk = kMr32; return;
                case 0x34: d.lk = kLqi; return;
                case 0x35: d.lk = kSqi; return;
                case 0x36: d.lk = kLqd; return;
                case 0x37: d.lk = kSqd; return;
                case 0x38: d.lk = kDiv; return;
                case 0x39: d.lk = kSqrt; return;
                case 0x3A: d.lk = kRsqrt; return;
                case 0x3B: d.lk = kWaitq; return;
                case 0x3C: d.lk = kMtir; return;
                case 0x3D: d.lk = kMfir; return;
                case 0x3E: d.lk = kIlwr; return;
                case 0x3F: d.lk = kIswr; return;
                case 0x68: case 0x69: d.lk = kLowerNone; return; // XTOP / XITOP: the loop
                default: return;
                }
            }
            switch (lo >> 25)
            {
            case 0x00: d.lk = kLq; d.imm = imm11; return;
            case 0x01: d.lk = kSq; d.imm = imm11; return;
            case 0x04: d.lk = kIlw; d.imm = imm11; return;
            case 0x05: d.lk = kIsw; d.imm = imm11; return;
            case 0x08: case 0x09:
                d.lk = (lo >> 25) == 0x08 ? kIaddiu : kIsubiu;
                d.imm = static_cast<int32_t>(((lo >> 10) & 0x7800u) | (lo & 0x7FFu));
                return;
            case 0x20: d.lk = kB; return;
            case 0x21: d.lk = kBal; return;
            case 0x24: d.lk = kJr; return;
            case 0x25: d.lk = kJalr; return;
            case 0x28: d.lk = kIbeq; return;
            case 0x29: d.lk = kIbne; return;
            case 0x2C: d.lk = kIbltz; return;
            case 0x2D: d.lk = kIbgtz; return;
            case 0x2E: d.lk = kIblez; return;
            case 0x2F: d.lk = kIbgez; return;
            default: return;
            }
        }

        constexpr __m128 (*arithFor(int fn, int operand))(const Regs &, const Decoded &);
        // The upper arithmetic opcodes (0x00..0x2F): {operation, operand} (-1: not arithmetic); the ACC forms with Q/I.
        constexpr int8_t kArithTable[0x30][2] = {
            {0, 1}, {0, 1}, {0, 1}, {0, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {2, 1}, {2, 1}, {2, 1}, {2, 1},
            {3, 1}, {3, 1}, {3, 1}, {3, 1}, {5, 1}, {5, 1}, {5, 1}, {5, 1}, {6, 1}, {6, 1}, {6, 1}, {6, 1},
            {4, 1}, {4, 1}, {4, 1}, {4, 1}, {4, 2}, {5, 3}, {4, 3}, {6, 3}, {0, 2}, {2, 2}, {0, 3}, {2, 3},
            {1, 2}, {3, 2}, {1, 3}, {3, 3}, {0, 0}, {2, 0}, {4, 0}, {5, 0}, {1, 0}, {3, 0}, {-1, 0}, {6, 0}};
        constexpr int8_t kAccQ[8][2] = {{0, 2}, {2, 2}, {0, 3}, {2, 3}, {1, 2}, {3, 2}, {1, 3}, {3, 3}};
        // A pair decoded; constexpr: the generated programs (vu1_programs.inc) decode theirs at compile time.
        // Decoded::readReg / writeReg: which vector registers' fields the pair's instructions read and write.
        constexpr void decodeHazards(Decoded &d, uint32_t lo, uint32_t up)
        {
            auto fields = [](uint32_t dest) -> uint8_t { // the dest bits (x is bit 3) as field bits (x is bit 0)
                return static_cast<uint8_t>(((dest >> 3) & 1u) | ((dest >> 1) & 2u) | ((dest << 1) & 4u) | ((dest << 3) & 8u));
            };
            int reads = 0, writes = 0;
            auto read = [&](uint32_t reg, uint8_t mask) {
                if ((reg & 31u) && mask && reads < 3) { d.readReg[reads] = static_cast<uint8_t>(reg & 31u); d.readMask[reads++] = mask; }
            };
            auto write = [&](uint32_t reg, uint8_t mask) {
                if ((reg & 31u) && mask && writes < 2) { d.writeReg[writes] = static_cast<uint8_t>(reg & 31u); d.writeMask[writes++] = mask; }
            };
            const uint8_t dm = fields((up >> 21) & 0xFu);
            const uint32_t ft = (up >> 16) & 31u, fs = (up >> 11) & 31u, fd = (up >> 6) & 31u, op = up & 0x3Fu;
            if (op < 0x1C) { read(fs, dm); read(ft, static_cast<uint8_t>(1u << (up & 3u))); write(fd, dm); }   // the bc forms
            else if (op < 0x28) { read(fs, dm); write(fd, dm); }                                                 // the Q / I forms
            else if (op == 0x2E) { read(fs, 7); read(ft, 7); write(fd, 7); }                                     // OPMSUB
            else if (op < 0x30) { read(fs, dm); read(ft, dm); write(fd, dm); }
            else if (op >= 0x3C)
            {
                const uint32_t sp = ((up >> 6) & 0x1Fu) << 2 | (up & 3u);
                if (sp <= 0x0F || (sp >= 0x18 && sp <= 0x1B)) { read(fs, dm); read(ft, static_cast<uint8_t>(1u << (up & 3u))); }
                else if (sp <= 0x17 || sp == 0x1D) { read(fs, dm); write(ft, dm); } // ITOF, FTOI, ABS
                else if (sp == 0x1F) { read(fs, 7); read(ft, 8); }                  // CLIP
                else if (sp == 0x2E) { read(fs, 7); read(ft, 7); }                  // OPMULA
                else if (sp >= 0x28 && sp <= 0x2D) { read(fs, dm); read(ft, dm); }
                else if (sp != 0x2F) read(fs, dm);                                    // the ACC Q / I forms
            }
            if ((up >> 31) & 1u)
                return; // LOI: the lower word is data
            const uint8_t lm = fields((lo >> 21) & 0xFu);
            const uint32_t is = (lo >> 11) & 31u, it = (lo >> 16) & 31u;
            const uint8_t sf = static_cast<uint8_t>(1u << ((lo >> 21) & 3u)), tf = static_cast<uint8_t>(1u << ((lo >> 23) & 3u));
            switch (d.lk)
            {
            case kMove: read(is, lm); write(it, lm); break;
            case kMr32: read(is, 15); write(it, lm); break;
            case kLq: case kLqi: case kLqd: case kMfir: write(it, lm); break;
            case kSq: case kSqi: case kSqd: read(is, lm); break;
            case kDiv: case kRsqrt: read(is, sf); read(it, tf); break;
            case kSqrt: read(it, tf); break;
            case kMtir: read(is, sf); break;
            case kLowerSlow: // MFP, and the EFU operations: on a vector's xyz (ESUM's xyzw) or on one field
                if ((lo >> 31) && (lo & 0x3Fu) >= 0x3C)
                {
                    const uint32_t sp = ((lo >> 6) & 0x1Fu) << 2 | (lo & 3u);
                    if (sp == 0x64) write(it, lm);
                    else if (sp >= 0x70 && sp <= 0x75) read(is, sp == 0x74 ? 3 : sp == 0x75 ? 5 : 7);
                    else if (sp == 0x76) read(is, 15);
                    else if (sp >= 0x78 && sp <= 0x7E && sp != 0x7B) read(is, sf);
                }
                break;
            default: break;
            }
        }

        constexpr Decoded decodePair(uint32_t lo, uint32_t up, uint32_t pc)
        {
            Decoded d;
            decodeLower(d, lo, up, pc);
            d.lo = lo;
            d.up = up;
            d.valid = true;
            d.dest = (up >> 21) & 0xFu;
            d.ft = (up >> 16) & 31u;
            d.fs = (up >> 11) & 31u;
            d.fd = (up >> 6) & 31u;
            d.bc = up & 3u;
            auto arith = [&](int fn, int operand, bool toAcc) {
                d.kind = kUpperArith;
                d.fn = static_cast<uint8_t>(fn);
                d.operand = static_cast<uint8_t>(operand);
                d.toAcc = toAcc;
                d.setsMac = fn <= 4;
                d.arith = arithFor(fn, operand);
            };
            const uint32_t op = up & 0x3Fu;
            if (op < 0x3C)
            {
                if (op < 0x30 && kArithTable[op][0] >= 0)
                    arith(kArithTable[op][0], kArithTable[op][1], false);
            }
            else
            {
                const uint32_t sp = ((up >> 6) & 0x1Fu) << 2 | (up & 3u);
                if (sp <= 0x0F)
                    arith(static_cast<int>(sp >> 2), 1, true);
                else if (sp >= 0x18 && sp <= 0x1B)
                    arith(4, 1, true);
                else if (sp == 0x1C) arith(4, 2, true);
                else if (sp == 0x1E) arith(4, 3, true);
                else if (sp >= 0x20 && sp <= 0x27)
                {
                    arith(kAccQ[sp - 0x20][0], kAccQ[sp - 0x20][1], true);
                }
                else if (sp == 0x28) arith(0, 0, true);
                else if (sp == 0x29) arith(2, 0, true);
                else if (sp == 0x2A) arith(4, 0, true);
                else if (sp == 0x2C) arith(1, 0, true);
                else if (sp == 0x2D) arith(3, 0, true);
                else if (sp == 0x2F) d.kind = kUpperNop;
            }
            if ((lo >> 31) && (lo & 0x3Fu) >= 0x3C && !((up >> 31) & 1u))
            {
                const uint32_t lsp = ((lo >> 6) & 0x1Fu) << 2 | (lo & 3u);
                if (lsp == 0x68 || lsp == 0x69)
                {
                    d.xtop = lsp == 0x68 ? 1 : 2;
                    d.xreg = (lo >> 16) & 15u;
                }
                d.efu = efuLatency(lsp);
            }
            decodeHazards(d, lo, up);
            return d;
        }

        // An upper arithmetic instruction, the operation and operand fixed at compile time: one indirect call a pair
        // instead of two switches.
        // Decoded::clean: an operand known to hold no exponent 255 needs no clamping. The operands finite and the rounding
        // toward zero, a sum or a product is finite: only one for ACC has to be told from an overflow, and only what comes
        // of ACC can be infinite.
        template <int Fn, int Operand>
        [[gnu::always_inline]] inline __m128 arithT(const Regs &x, const Decoded &d)
        {
            __m128 a = _mm_loadu_ps(x.vf[d.fs].f);
            if (!(d.clean & 1u))
                a = vuV(a);
            __m128 b;
            if constexpr (Operand == 0) b = _mm_loadu_ps(x.vf[d.ft].f);
            else if constexpr (Operand == 1) b = _mm_set1_ps(x.vf[d.ft].f[d.bc]);
            else if constexpr (Operand == 2) b = _mm_set1_ps(x.q);
            else b = _mm_set1_ps(x.i);
            if (!(d.clean & 2u))
                b = vuV(b);
            if constexpr (Fn == 5) return greaterV(b, a, a, b);
            else if constexpr (Fn == 6) return greaterV(b, a, b, a);
            else if constexpr (Fn == 2 || Fn == 3)
            {
                __m128 p = productV(a, b);
                if constexpr (Fn == 3)
                    p = negated(p);
                const __m128 acc = _mm_loadu_ps(x.acc.f);
                if (d.toAcc)
                    return accumulate(acc, p);
                const __m128 r = _mm_add_ps(acc, p);
                return vuV(blendMask(_mm_cmpunord_ps(r, r), p, r));
            }
            else
            {
                if constexpr (Fn == 1)
                    b = negated(b);
                if (d.toAcc)
                    return Fn == 4 ? productV(a, b) : sumV(a, b);
                return Fn == 4 ? _mm_mul_ps(a, b) : _mm_add_ps(a, b);
            }
        }
        template <int Fn>
        constexpr __m128 (*arithFor(int operand))(const Regs &, const Decoded &)
        {
            switch (operand)
            {
            case 0: return &arithT<Fn, 0>;
            case 1: return &arithT<Fn, 1>;
            case 2: return &arithT<Fn, 2>;
            default: return &arithT<Fn, 3>;
            }
        }
        constexpr __m128 (*arithFor(int fn, int operand))(const Regs &, const Decoded &)
        {
            switch (fn)
            {
            case 0: return arithFor<0>(operand);
            case 1: return arithFor<1>(operand);
            case 2: return arithFor<2>(operand);
            case 3: return arithFor<3>(operand);
            case 4: return arithFor<4>(operand);
            case 5: return arithFor<5>(operand);
            default: return arithFor<6>(operand);
            }
        }

        template <bool Flags = true>
        [[gnu::always_inline]] inline void commitArith(Regs &x, const Decoded &d, __m128 r)
        {
            Unit &v = (*g_unit);
            // vf0: no write, but the flags all the same (commitUpper).
            if (d.toAcc || d.fd != 0)
            {
                float *dst = d.toAcc ? x.acc.f : x.vf[d.fd].f;
                _mm_storeu_ps(dst, blend(d.dest, r, _mm_loadu_ps(dst)));
            }
            if (Flags && d.setsMac)
                setFlags(v, d.dest, r);
        }

        float efuField(const Vec &s, uint32_t w) { return s.f[(w >> 21) & 3u]; }

        // The flags the running pair's FC* / FS* / FM* instruction sees: the newest already landed (Unit::cycle).
        const Unit::Flags &flagsSeen()
        {
            const Unit &v = (*g_unit);
            for (uint32_t k = 1; k < 8; ++k)
            {
                const Unit::Flags &e = v.flagRing[(v.flagAt - k) & 7u];
                if (e.at <= v.now)
                    return e;
            }
            return v.flagRing[v.flagAt & 7u];
        }
        uint32_t clipRead() { return flagsSeen().clip; }

        // The lower instruction of a pair. Returns a branch target (byte address) or -1.
        int64_t lower(uint32_t w, uint32_t pc, bool loi)
        {
            Unit &v = (*g_unit);
            const uint32_t dest = (w >> 21) & 0xFu, it = (w >> 16) & 31u, is = (w >> 11) & 31u, id = (w >> 6) & 31u;
            const int32_t imm11 = static_cast<int32_t>(w << 21) >> 21;
            auto setVi = [&](uint32_t r, uint32_t value) { if (r & 15u) v.vi[r & 15u] = static_cast<uint16_t>(value); };
            auto vi = [&](uint32_t r) -> uint32_t { return v.vi[r & 15u]; };
            auto setVf = [&](uint32_t r, const Vec &value) {
                if (r == 0) return;
                for (int f = 0; f < 4; ++f)
                    if (has(dest, f))
                        v.vf[r].f[f] = value.f[f];
            };
            // The branch target wraps around the code memory.
            const int64_t target = (static_cast<int64_t>(pc) + 8 + static_cast<int64_t>(imm11) * 8) & Unit::pcMask;
            if (loi)
                return -1;
            if (!(w >> 31) && (w >> 25) >= 0x10 && (w >> 25) <= 0x1C)
                ++v.flagOps[w >> 25]; // the lower word is I's value (LOI), not an instruction
            if (w >> 31)
            {
                const uint32_t op = w & 0x3Fu;
                switch (op)
                {
                case 0x30: setVi(id, vi(is) + vi(it)); return -1;                                // IADD
                case 0x31: setVi(id, vi(is) - vi(it)); return -1;                                // ISUB
                case 0x32: setVi(it, vi(is) + (static_cast<int32_t>(w << 21) >> 27)); return -1; // IADDI
                case 0x34: setVi(id, vi(is) & vi(it)); return -1;                                // IAND
                case 0x35: setVi(id, vi(is) | vi(it)); return -1;                                // IOR
                default: break;
                }
                if (op < 0x3C)
                {
                    ++v.refused;
                    return -1;
                }
                const uint32_t sp = ((w >> 6) & 0x1Fu) << 2 | (w & 3u);
                switch (sp)
                {
                case 0x30: setVf(it, v.vf[is]); return -1; // MOVE
                case 0x31: { Vec r; r.f[0] = v.vf[is].f[1]; r.f[1] = v.vf[is].f[2]; r.f[2] = v.vf[is].f[3]; r.f[3] = v.vf[is].f[0]; setVf(it, r); return -1; } // MR32
                case 0x34: setVf(it, memVec(vi(is))); setVi(is, vi(is) + 1); return -1; // LQI
                case 0x35: { Vec &m = memVec(vi(it)); for (int f = 0; f < 4; ++f) if (has(dest, f)) m.f[f] = v.vf[is].f[f]; setVi(it, vi(it) + 1); return -1; } // SQI
                case 0x36: setVi(is, vi(is) - 1); setVf(it, memVec(vi(is))); return -1; // LQD
                case 0x37: { setVi(it, vi(it) - 1); Vec &m = memVec(vi(it)); for (int f = 0; f < 4; ++f) if (has(dest, f)) m.f[f] = v.vf[is].f[f]; return -1; } // SQD
                case 0x38: case 0x39: case 0x3A: // DIV, SQRT, RSQRT
                {
                    const float s = vuF(v.vf[is].f[(w >> 21) & 3u]), t = vuF(v.vf[it].f[(w >> 23) & 3u]);
                    float r;
                    if (sp == 0x38)
                        r = t != 0.0f ? s / t : (std::signbit(s) != std::signbit(t) ? -kFloatMax : kFloatMax);
                    else if (sp == 0x39)
                        r = std::sqrt(std::fabs(t));
                    else
                        r = t != 0.0f ? s / std::sqrt(std::fabs(t)) : kFloatMax;
                    v.pendingQ = clampF(r);
                    v.qPending = true;
                    v.qAt = v.now + (sp == 0x3A ? 13 : 7);
                    return -1;
                }
                case 0x3B: return -1; // WAITQ: the pair waited for Q (pairStep)
                case 0x3C: setVi(it, asU(v.vf[is].f[(w >> 21) & 3u])); return -1;      // MTIR
                case 0x3D: { Vec r; const float x = asF(static_cast<uint32_t>(static_cast<int32_t>(s16(vi(is))))); for (float &f : r.f) f = x; setVf(it, r); return -1; } // MFIR
                case 0x3E: { for (int f = 0; f < 4; ++f) if (has(dest, f)) { setVi(it, memWord(vi(is), f)); break; } return -1; } // ILWR
                case 0x3F: { for (int f = 0; f < 4; ++f) if (has(dest, f)) memWord(vi(is), f) = vi(it); return -1; } // ISWR
                case 0x40: case 0x41: case 0x42: case 0x43: // RNEXT, RGET, RINIT, RXOR
                {
                    if (sp == 0x42) v.r = 0x3F800000u | (asU(v.vf[is].f[(w >> 21) & 3u]) & 0x7FFFFFu);
                    else if (sp == 0x43) v.r = 0x3F800000u | ((v.r ^ asU(v.vf[is].f[(w >> 21) & 3u])) & 0x7FFFFFu);
                    else
                    {
                        if (sp == 0x40) { uint32_t x = v.r & 0x7FFFFFu; x = (x << 1) | (((x >> 4) ^ (x >> 22)) & 1u); v.r = 0x3F800000u | (x & 0x7FFFFFu); }
                        Vec r; for (float &f : r.f) f = asF(v.r); setVf(it, r);
                    }
                    return -1;
                }
                case 0x64: { Vec r; for (float &f : r.f) f = v.p; setVf(it, r); return -1; } // MFP
                case 0x68: case 0x69: return -1; // XTOP, XITOP: the loop reads the double buffer for them
                case 0x6C: // XGKICK: the GS packets at vi(is) of the data memory (PATH1)
                {
                    ++v.kicks;
                    const auto t0 = std::chrono::steady_clock::now();
                    {
                        const Rounding nearest(kNearest);
                        shrek::gs::path1(v.mem, vi(is));
                    }
                    g_kickNanos += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
                    return -1;
                }
                case 0x70: { const Vec &s = v.vf[is]; v.p = s.f[0] * s.f[0] + s.f[1] * s.f[1] + s.f[2] * s.f[2]; return -1; } // ESADD
                case 0x71: { const Vec &s = v.vf[is]; const float d = s.f[0] * s.f[0] + s.f[1] * s.f[1] + s.f[2] * s.f[2]; v.p = d ? 1.0f / d : kFloatMax; return -1; }
                case 0x72: { const Vec &s = v.vf[is]; v.p = std::sqrt(s.f[0] * s.f[0] + s.f[1] * s.f[1] + s.f[2] * s.f[2]); return -1; }
                case 0x73: { const Vec &s = v.vf[is]; const float d = std::sqrt(s.f[0] * s.f[0] + s.f[1] * s.f[1] + s.f[2] * s.f[2]); v.p = d ? 1.0f / d : kFloatMax; return -1; }
                case 0x74: { const Vec &s = v.vf[is]; v.p = std::atan2(s.f[1], s.f[0]); return -1; } // EATANxy
                case 0x75: { const Vec &s = v.vf[is]; v.p = std::atan2(s.f[2], s.f[0]); return -1; } // EATANxz
                case 0x76: { const Vec &s = v.vf[is]; v.p = s.f[0] + s.f[1] + s.f[2] + s.f[3]; return -1; } // ESUM
                case 0x78: v.p = std::sqrt(std::fabs(efuField(v.vf[is], w))); return -1;
                case 0x79: { const float d = std::sqrt(std::fabs(efuField(v.vf[is], w))); v.p = d ? 1.0f / d : kFloatMax; return -1; }
                case 0x7A: { const float d = efuField(v.vf[is], w); v.p = d ? 1.0f / d : kFloatMax; return -1; }
                case 0x7B: return -1; // WAITP
                case 0x7C: v.p = std::sin(efuField(v.vf[is], w)); return -1;
                case 0x7D: v.p = std::atan(efuField(v.vf[is], w)); return -1;
                case 0x7E: v.p = std::exp(-efuField(v.vf[is], w)); return -1;
                default: ++v.refused; return -1;
                }
            }
            const uint32_t op = w >> 25;
            switch (op)
            {
            case 0x00: setVf(it, memVec(vi(is) + imm11)); return -1; // LQ
            case 0x01: { Vec &m = memVec(vi(it) + imm11); for (int f = 0; f < 4; ++f) if (has(dest, f)) m.f[f] = v.vf[is].f[f]; return -1; } // SQ
            case 0x04: { for (int f = 0; f < 4; ++f) if (has(dest, f)) { setVi(it, memWord(vi(is) + imm11, f)); break; } return -1; } // ILW
            case 0x05: { for (int f = 0; f < 4; ++f) if (has(dest, f)) memWord(vi(is) + imm11, f) = vi(it); return -1; } // ISW
            case 0x08: case 0x09: // IADDIU, ISUBIU (imm15)
            {
                const uint32_t imm15 = ((w >> 10) & 0x7800u) | (w & 0x7FFu);
                setVi(it, op == 0x08 ? vi(is) + imm15 : vi(is) - imm15);
                return -1;
            }
            case 0x10: v.vi[1] = (clipRead() & 0xFFFFFFu) == (w & 0xFFFFFFu); return -1;  // FCEQ
            case 0x11: v.clip = w & 0xFFFFFFu; for (Unit::Flags &e : v.flagRing) e.clip = v.clip; return -1; // FCSET
            case 0x12: v.vi[1] = (clipRead() & w & 0xFFFFFFu) != 0; return -1;           // FCAND
            case 0x13: v.vi[1] = ((clipRead() | w) & 0xFFFFFFu) == 0xFFFFFFu; return -1; // FCOR
            case 0x14: case 0x15: case 0x16: case 0x17: // FSEQ, FSSET, FSAND, FSOR (imm12)
            {
                const uint32_t imm12 = ((w >> 10) & 0x800u) | (w & 0x7FFu);
                const uint32_t status = flagsSeen().status;
                if (op == 0x14) setVi(it, (status & 0xFFFu) == imm12);
                else if (op == 0x15)
                {
                    v.status = (v.status & 0x3Fu) | (imm12 & 0xFC0u);
                    for (Unit::Flags &e : v.flagRing) // the sticky flags set now, for the delayed reads too
                        e.status = (e.status & 0x3Fu) | (imm12 & 0xFC0u);
                }
                else if (op == 0x16) setVi(it, status & imm12);
                else setVi(it, status | imm12);
                return -1;
            }
            case 0x18: case 0x1A: case 0x1B: // FMEQ, FMAND, FMOR: the MAC flags landed (flagsSeen)
            {
                const uint16_t mac = flagsSeen().mac;
                if (op == 0x18) setVi(it, vi(is) == mac);
                else if (op == 0x1A) setVi(it, vi(is) & mac);
                else setVi(it, vi(is) | mac);
                return -1;
            }
            case 0x1C: setVi(it, clipRead() & 0xFFFu); return -1; // FCGET
            case 0x20: return target;                           // B
            case 0x21: setVi(it, (pc + 16) / 8); return target; // BAL
            case 0x24: return static_cast<int64_t>(vi(is)) * 8; // JR
            case 0x25: { const uint32_t to = vi(is) * 8; setVi(it, (pc + 16) / 8); return to; } // JALR
            case 0x28: return vi(is) == vi(it) ? target : -1; // IBEQ
            case 0x29: return vi(is) != vi(it) ? target : -1; // IBNE
            case 0x2C: return s16(vi(is)) < 0 ? target : -1;  // IBLTZ
            case 0x2D: return s16(vi(is)) > 0 ? target : -1;  // IBGTZ
            case 0x2E: return s16(vi(is)) <= 0 ? target : -1; // IBLEZ
            case 0x2F: return s16(vi(is)) >= 0 ? target : -1; // IBGEZ
            default: ++v.refused; return -1;
            }
        }

        // The lower instruction from its decoding: the common ones here, the rest through lower().
        // Own: the generated code (VU1, its registers in x); else the running unit's own.
        template <bool Own>
        [[gnu::always_inline]] inline int64_t lowerFast(Regs &x, const Decoded &d, uint32_t lo, uint32_t pc, bool loi)
        {
            Unit &v = Own ? g_vu1 : *g_unit;
            auto vi = [&](uint32_t r) -> uint32_t { return v.vi[r & 15u]; };
            auto setVi = [&](uint32_t r, uint32_t value) { if (r & 15u) v.vi[r & 15u] = static_cast<uint16_t>(value); };
            auto setVf = [&](uint32_t r, __m128 value) {
                if (r == 0) return;
                const __m128 mask = g_lanes.m[d.ldest];
                _mm_storeu_ps(x.vf[r].f, _mm_or_ps(_mm_and_ps(mask, value), _mm_andnot_ps(mask, _mm_loadu_ps(x.vf[r].f))));
            };
            auto store = [&](uint32_t qw, uint32_t r) {
                float *m = memVec(qw).f;
                const __m128 mask = g_lanes.m[d.ldest];
                _mm_storeu_ps(m, _mm_or_ps(_mm_and_ps(mask, _mm_loadu_ps(x.vf[r].f)), _mm_andnot_ps(mask, _mm_loadu_ps(m))));
            };
            auto load = [&](uint32_t qw) { return _mm_loadu_ps(memVec(qw).f); };
            switch (d.lk)
            {
            case kLowerNone: return -1;
            case kIadd: setVi(d.id, vi(d.is) + vi(d.it)); return -1;
            case kIsub: setVi(d.id, vi(d.is) - vi(d.it)); return -1;
            case kIaddi: setVi(d.it, vi(d.is) + static_cast<uint32_t>(d.imm)); return -1;
            case kIand: setVi(d.id, vi(d.is) & vi(d.it)); return -1;
            case kIor: setVi(d.id, vi(d.is) | vi(d.it)); return -1;
            case kIaddiu: setVi(d.it, vi(d.is) + static_cast<uint32_t>(d.imm)); return -1;
            case kIsubiu: setVi(d.it, vi(d.is) - static_cast<uint32_t>(d.imm)); return -1;
            case kMove: setVf(d.it, _mm_loadu_ps(x.vf[d.is].f)); return -1;
            case kMr32: setVf(d.it, _mm_shuffle_ps(_mm_loadu_ps(x.vf[d.is].f), _mm_loadu_ps(x.vf[d.is].f), _MM_SHUFFLE(0, 3, 2, 1))); return -1;
            case kLqi: setVf(d.it, load(vi(d.is))); setVi(d.is, vi(d.is) + 1); return -1;
            case kSqi: store(vi(d.it), d.is); setVi(d.it, vi(d.it) + 1); return -1;
            case kLqd: setVi(d.is, vi(d.is) - 1); setVf(d.it, load(vi(d.is))); return -1;
            case kSqd: setVi(d.it, vi(d.it) - 1); store(vi(d.it), d.is); return -1;
            case kLq: setVf(d.it, load(vi(d.is) + static_cast<uint32_t>(d.imm))); return -1;
            case kSq: store(vi(d.it) + static_cast<uint32_t>(d.imm), d.is); return -1;
            case kIlw: case kIlwr:
            {
                const uint32_t qw = vi(d.is) + (d.lk == kIlw ? static_cast<uint32_t>(d.imm) : 0u);
                for (int f = 0; f < 4; ++f)
                    if (has(d.ldest, f))
                    {
                        setVi(d.it, memWord(qw, f));
                        break;
                    }
                return -1;
            }
            case kIsw: case kIswr:
            {
                const uint32_t qw = vi(d.is) + (d.lk == kIsw ? static_cast<uint32_t>(d.imm) : 0u);
                for (int f = 0; f < 4; ++f)
                    if (has(d.ldest, f))
                        memWord(qw, f) = vi(d.it);
                return -1;
            }
            case kMtir: setVi(d.it, asU(x.vf[d.is].f[d.fsf])); return -1;
            case kMfir: setVf(d.it, _mm_set1_ps(asF(static_cast<uint32_t>(static_cast<int32_t>(s16(vi(d.is))))))); return -1;
            case kDiv: case kSqrt: case kRsqrt:
            {
                const float s = vuF(x.vf[d.is].f[d.fsf]), t = vuF(x.vf[d.it].f[d.ftf]);
                float r;
                if (d.lk == kDiv)
                    r = t != 0.0f ? s / t : (std::signbit(s) != std::signbit(t) ? -kFloatMax : kFloatMax);
                else if (d.lk == kSqrt)
                    r = std::sqrt(std::fabs(t));
                else
                    r = t != 0.0f ? s / std::sqrt(std::fabs(t)) : kFloatMax;
                v.pendingQ = clampF(r);
                v.qPending = true;
                v.qAt = v.now + (d.lk == kRsqrt ? 13 : 7);
                return -1;
            }
            case kWaitq: return -1; // the pair waited for Q (pairStep)
            case kB: return static_cast<int64_t>(d.target);
            case kBal: setVi(d.it, (pc + 16) / 8); return static_cast<int64_t>(d.target);
            case kJr: return static_cast<int64_t>(vi(d.is)) * 8;
            case kJalr: { const uint32_t to = vi(d.is) * 8; setVi(d.it, (pc + 16) / 8); return to; }
            case kIbeq: return vi(d.is) == vi(d.it) ? static_cast<int64_t>(d.target) : int64_t(-1);
            case kIbne: return vi(d.is) != vi(d.it) ? static_cast<int64_t>(d.target) : int64_t(-1);
            case kIbltz: return s16(vi(d.is)) < 0 ? static_cast<int64_t>(d.target) : int64_t(-1);
            case kIbgtz: return s16(vi(d.is)) > 0 ? static_cast<int64_t>(d.target) : int64_t(-1);
            case kIblez: return s16(vi(d.is)) <= 0 ? static_cast<int64_t>(d.target) : int64_t(-1);
            case kIbgez: return s16(vi(d.is)) >= 0 ? static_cast<int64_t>(d.target) : int64_t(-1);
            default:
            {
                // lower() works on the unit: the registers the instruction names go there and back (the flag
                // instructions and XGKICK use none).
                if (!Own || !(lo >> 31) || (((lo >> 6) & 0x1Fu) << 2 | (lo & 3u)) == 0x6C)
                    return lower(lo, pc, loi);
                v.vf[d.is] = x.vf[d.is];
                v.vf[d.it] = x.vf[d.it];
                const int64_t to = lower(lo, pc, loi);
                x.vf[d.it] = v.vf[d.it];
                return to;
            }
            }
        }

        // A program's control state between pairs: the next pc, a taken branch waiting for its delay slot, the E bit's
        // last pair to come, and how many pairs have run (a runaway program stops).
        struct Run
        {
            uint32_t pc = 0;
            int64_t branch = -1;
            bool ending = false;
            uint32_t steps = 0;
            uint64_t pairs = 0; // added to the unit's count when the program stops
            // The generated code's own (pairPlanned): the last pair's issue cycle and the last four's, and the zeros and
            // signs of results whose flags nothing reads, for the sticky status bits.
            uint64_t at = 0, history[4] = {};
            __m128 zeros = _mm_setzero_ps(), signs = _mm_setzero_ps();
        };
        enum Next : int { kSequential = 0, kEnded = 1, kJumped = 2 };

        // One pair: Q's timing, the upper and lower instructions, the flags' history, then the next pc (r.pc).
        // Inlined into the interpreter and into each generated pair (vu1_programs.inc), where d, lo and up are
        // constants and the switches on them fold away.
        // Flags false: the MAC and status flags are not kept (no FS* / FM* in the code memory reads them).
        template <bool Flags = true>
        [[gnu::always_inline]] inline int pairStep(const Decoded &d, uint32_t lo, uint32_t up, uint32_t pc, Run &r)
        {
            Unit &v = (*g_unit);
            ++r.pairs;
            // When the pair issues: the cycle after the last, or later while a vector register it reads is still
            // being written (Unit::cycle). A DIV / SQRT / RSQRT issued while the divider is busy waits for it, and so
            // does a WAITQ: it stalls the whole pair, so the upper instruction beside it reads the new Q (KFF's
            // clipper: WAITQ | MULq interpolating each clipped edge). Then Q's pending result lands.
            uint64_t at = v.cycle + 1;
            if (g_stalls)
                for (int k = 0; k < 3; ++k)
                    if (d.readMask[k])
                        for (int f = 0; f < 4; ++f)
                            if ((d.readMask[k] >> f) & 1u)
                                at = std::max(at, v.ready[d.readReg[k]][f]);
            if (v.qPending && !((up >> 31) & 1u) && (d.lk == kDiv || d.lk == kSqrt || d.lk == kRsqrt || d.lk == kWaitq))
                at = std::max(at, v.qAt);
            // The EFU likewise, let go a cycle before P changes (no pair can read P in that cycle but by MFP, which
            // is a lower instruction as these are). An MFP does not wait: NGL's shell programs start the next ERCPR
            // and then read the last one's result.
            if (v.pPending && d.efu)
                at = std::max(at, v.pAt - 1);
            v.cycle = v.now = at;
            if (v.pPending && at >= v.pAt)
            {
                v.p = v.pendingP;
                v.pPending = false;
            }
            if (v.qPending && at >= v.qAt)
            {
                v.q = v.pendingQ;
                v.qPending = false;
            }
            UpperResult u;
            __m128 arithResult = _mm_setzero_ps();
            const UpperKind kind = static_cast<UpperKind>(d.kind);
            if (kind == kUpperArith)
                arithResult = d.arith(v, d);
            else if (kind == kUpperScalar)
                upper(up, u);
            const bool loi = (up >> 31) & 1u;
            if (d.xtop && d.xreg)
                v.vi[d.xreg] = static_cast<uint16_t>(d.xtop == 1 ? g_vif.top : g_vif.itop);
            if (d.efu > 1 && v.pPending) // the one before lands as this one starts
                v.p = v.pendingP;
            const float heldP = v.p;
            const int64_t to = lowerFast<false>(v, d, lo, pc, loi);
            if (d.efu > 1)
            {
                v.pendingP = std::exchange(v.p, heldP);
                v.pPending = true;
                v.pAt = at + d.efu;
            }
            if (kind == kUpperArith)
                commitArith<Flags>(v, d, arithResult);
            else if (kind == kUpperScalar)
                commitUpper(u);
            v.flagRing[v.flagAt++ & 7u] = Unit::Flags{at + 4, v.clip, v.status, v.mac};
            for (int k = 0; k < 2; ++k)
                if (d.writeMask[k])
                    for (int f = 0; f < 4; ++f)
                        if ((d.writeMask[k] >> f) & 1u)
                            v.ready[d.writeReg[k]][f] = at + 4;
            if (loi)
                v.i = asF(lo);
            v.vi[0] = 0;
            const bool endBit = (up >> 30) & 1u;
            if (r.ending)
            {
                v.tpc = pc + 8;
                return kEnded;
            }
            int next = kSequential;
            if (r.branch >= 0)
            {
                r.pc = static_cast<uint32_t>(r.branch) & Unit::pcMask;
                r.branch = -1;
                next = r.pc == ((pc + 8) & Unit::pcMask) ? kSequential : kJumped;
            }
            else
                r.pc = (pc + 8) & Unit::pcMask;
            if (to >= 0)
                r.branch = to;
            if (endBit)
                r.ending = true;
            return next;
        }

        constexpr uint32_t kRunawayPairs = 1u << 22;

#if SHREK_VU1_COMPILED
        // The programs translated at build time from the disc (tools/vu1gen.py), and which of them are in the code
        // memory now (checked after each MPG): g_compiledAt[pair] runs from that pair while the bytes match.
        struct CompiledBlock
        {
            uint32_t addr, pairs;    // where in the code memory (pairs)
            const uint32_t *words;   // what it holds there
            const uint8_t *entry;    // 1: jumps reach that pair, it can be started from (else the interpreter goes on to one)
            bool (*run)(Run &);      // from r.pc: true at the program's end, false to go on interpreting at r.pc
        };

        // What is known of each pair of a piece when it is generated. A pair is an entry (a label, reached by jumps) or
        // runs only after the one before it: then which of the last three pairs wrote what it reads, whether a branch or
        // the E bit waits, and whether anything sees its flags or its registers' timing are settled here instead of at
        // each run. The results are the interpreter's, bit for bit (SHREK_VU_HASH=1 with and without SHREK_VU_COMPILED=0).
        struct Plan
        {
            uint8_t depth = 0;      // pairs run since the last entry, 3 at most
            uint8_t wait = 0;       // bits 0-2: it reads a field the pair 1, 2, 3 before it writes
            bool afterBranch = false, afterEnd = false;
            bool exit = false;      // another pair than the next may follow, or an entry does: the unit brought up to date
            bool push = false;      // its flags may be read later (the flag ring)
            bool flags = false;     // its MAC flags are seen (else only their sticky part counts)
            bool ready = false;     // a pair after a jump may have to wait for what it writes
            bool setsStatus = false; // FSSET
            uint8_t clean = 0;      // Decoded::clean
        };
        constexpr bool isBranch(const Decoded &d) { return d.lk >= kB; }
        constexpr bool scalarSetsMac(const Decoded &d) // OPMSUB, OPMULA; any other counts as one too
        {
            return d.kind == kUpperScalar && (d.up & 0x3Fu) != 0x3Fu && (d.up & 0x3Fu) != 0x3Du && (d.up & 0x3Fu) != 0x3Cu;
        }
        constexpr bool setsMac(const Decoded &d) { return d.kind == kUpperArith ? d.setsMac : scalarSetsMac(d); }
        template <size_t N>
        constexpr std::array<Plan, N / 2> planPiece(const uint32_t (&words)[N], const uint8_t (&entry)[N / 2], uint32_t addr)
        {
            constexpr size_t n = N / 2;
            std::array<Plan, n> plan{};
            std::array<Decoded, n> d{};
            for (size_t k = 0; k < n; ++k)
                d[k] = decodePair(words[2 * k], words[2 * k + 1], static_cast<uint32_t>((addr + k) * 8));
            auto flagReader = [&](size_t k) { // FC*, FS*, FM*
                return !(d[k].up >> 31) && !(d[k].lo >> 31) && (d[k].lo >> 25) >= 0x10 && (d[k].lo >> 25) <= 0x1C;
            };
            for (size_t k = 0; k < n; ++k)
            {
                Plan &p = plan[k];
                p.depth = entry[k] || k == 0 ? 0 : static_cast<uint8_t>(std::min(plan[k - 1].depth + 1, 3));
                if (p.depth)
                {
                    p.afterBranch = isBranch(d[k - 1]);
                    p.afterEnd = (d[k - 1].up >> 30) & 1u;
                }
                for (size_t j = 1; j <= p.depth; ++j)
                    for (int a = 0; a < 3; ++a)
                        for (int b = 0; b < 2; ++b)
                            if (d[k].readMask[a] & d[k - j].writeMask[b] && d[k].readReg[a] == d[k - j].writeReg[b])
                                p.wait |= static_cast<uint8_t>(1u << (j - 1));
                p.exit = p.depth == 0 || p.afterBranch || p.afterEnd || k + 1 == n || entry[k + 1];
                p.setsStatus = !(d[k].up >> 31) && !(d[k].lo >> 31) && (d[k].lo >> 25) == 0x15;
            }
            for (size_t k = 0; k < n; ++k)
            {
                for (size_t m = k; m < n && m <= k + 4; ++m)
                {
                    if (plan[m].exit && m <= k + 3) plan[k].push = true;
                    if (plan[m].exit && m <= k + 2) plan[k].ready = true;
                    if (m > k && flagReader(m)) plan[k].push = true;
                }
            }
            // The fields that hold an arithmetic result since the last entry (none with exponent 255: each is clamped).
            std::array<uint8_t, 32> clean{};
            for (size_t k = 0; k < n; ++k)
            {
                if (plan[k].depth == 0)
                    clean = {15}; // vf0
                const Decoded &e = d[k];
                if (e.kind == kUpperArith)
                {
                    // Only the fields it writes count: the others' results are dropped.
                    const uint32_t on = ((e.dest >> 3) & 1u) | ((e.dest >> 1) & 2u) | ((e.dest << 1) & 4u) | ((e.dest << 3) & 8u);
                    if ((clean[e.fs] & on) == on) plan[k].clean |= 1u;
                    if (e.operand == 2 || (e.operand == 0 && (clean[e.ft] & on) == on) || (e.operand == 1 && ((clean[e.ft] >> e.bc) & 1u)))
                        plan[k].clean |= 2u; // Q is clamped as it is made
                }
                const uint32_t upWrites = e.kind == kUpperArith && !e.toAcc ? e.fd : 0u;
                for (int b = 0; b < 2; ++b)
                    if (e.writeMask[b])
                    {
                        const uint32_t reg = e.writeReg[b];
                        if (reg == upWrites && b == 0)
                            clean[reg] |= e.writeMask[b];
                        else
                            clean[reg] &= static_cast<uint8_t>(~e.writeMask[b]);
                    }
            }
            for (size_t k = 0; k < n; ++k)
                for (size_t m = k; m < n; ++m)
                {
                    if (m > k && !plan[m].setsStatus && setsMac(d[m]))
                        break;
                    if (plan[m].push || (m > k && plan[m].setsStatus))
                    {
                        plan[k].flags = true;
                        break;
                    }
                }
            return plan;
        }

        constexpr Decoded withClean(Decoded d, uint8_t clean)
        {
            d.clean = clean;
            return d;
        }

        // pairStep for a pair of the generated code (d, p, lo, up and pc constants there).
        [[gnu::always_inline]] inline int pairPlanned(Regs &x, const Decoded &d, const Plan &p, uint32_t lo, uint32_t up, uint32_t pc, Run &r)
        {
            Unit &v = g_vu1;
            ++r.pairs;
            const uint32_t k = pc >> 3;
            uint64_t at = r.at + ((p.wait & 1u) ? 4u : 1u);
            if (p.wait & 2u)
                at = std::max(at, r.history[(k - 2u) & 3u] + 4u);
            if (p.wait & 4u)
                at = std::max(at, r.history[(k - 3u) & 3u] + 4u);
            if (p.depth < 3)
                for (int a = 0; a < 3; ++a)
                    if (d.readMask[a])
                        for (int f = 0; f < 4; ++f)
                            if ((d.readMask[a] >> f) & 1u)
                                at = std::max(at, v.ready[d.readReg[a]][f]);
            const bool loi = (up >> 31) & 1u;
            const bool divider = !loi && (d.lk == kDiv || d.lk == kSqrt || d.lk == kRsqrt || d.lk == kWaitq);
            const bool slow = d.lk == kLowerSlow;
            const UpperKind kind = static_cast<UpperKind>(d.kind);
            if (divider && v.qPending)
                at = std::max(at, v.qAt);
            if (d.efu && v.pPending)
                at = std::max(at, v.pAt - 1);
            r.at = at;
            r.history[k & 3u] = at;
            if (p.exit || divider || slow)
                v.cycle = v.now = at;
            // Q and P land when a pair that reads them, or starts the next, comes.
            if ((slow || d.efu) && v.pPending && at >= v.pAt)
            {
                v.p = v.pendingP;
                v.pPending = false;
            }
            if ((divider || kind == kUpperScalar || (kind == kUpperArith && d.operand == 2)) && v.qPending && at >= v.qAt)
            {
                x.q = v.pendingQ;
                v.qPending = false;
            }
            UpperResult u;
            __m128 result = _mm_setzero_ps();
            if (kind == kUpperArith)
                result = d.arith(x, d);
            else if (kind == kUpperScalar)
                upperInline(x, up, u);
            if (d.xtop && d.xreg)
                v.vi[d.xreg] = static_cast<uint16_t>(d.xtop == 1 ? g_vif.top : g_vif.itop);
            auto sticky = [&] { // the sticky flags of the results since the last whose flags were kept
                const uint32_t z = _mm_movemask_ps(r.zeros) ? 1u : 0u, s = _mm_movemask_ps(r.signs) ? 1u : 0u;
                v.status |= (z << 6) | (s << 7);
                r.zeros = r.signs = _mm_setzero_ps();
            };
            if (p.setsStatus)
                sticky();
            int64_t to = -1;
            if (d.efu > 1)
            {
                if (v.pPending)
                    v.p = v.pendingP;
                const float heldP = v.p;
                to = lowerFast<true>(x, d, lo, pc, loi);
                v.pendingP = std::exchange(v.p, heldP);
                v.pPending = true;
                v.pAt = at + d.efu;
            }
            else
                to = lowerFast<true>(x, d, lo, pc, loi);
            if (kind == kUpperArith)
            {
                if (p.flags && d.setsMac)
                    sticky();
                if (p.flags)
                    commitArith<true>(x, d, result);
                else
                {
                    commitArith<false>(x, d, result);
                    if (d.setsMac)
                    {
                        const __m128 on = destMask(d.dest);
                        r.zeros = _mm_or_ps(r.zeros, _mm_and_ps(on, _mm_cmpeq_ps(result, _mm_setzero_ps())));
                        r.signs = _mm_or_ps(r.signs, _mm_and_ps(on, result));
                    }
                }
            }
            else if (kind == kUpperScalar)
            {
                if (scalarSetsMac(d))
                    sticky();
                commitUpperInline(x, u);
            }
            if (p.push)
                v.flagRing[v.flagAt++ & 7u] = Unit::Flags{at + 4, v.clip, v.status, v.mac};
            if (p.ready)
                for (int a = 0; a < 2; ++a)
                    if (d.writeMask[a])
                        for (int f = 0; f < 4; ++f)
                            if ((d.writeMask[a] >> f) & 1u)
                                v.ready[d.writeReg[a]][f] = at + 4;
            if (loi)
                x.i = asF(lo);
            if ((p.depth == 0 || p.afterEnd) && r.ending)
            {
                v.tpc = pc + 8;
                return kEnded;
            }
            int next = kSequential;
            r.pc = (pc + 8) & Unit::pcMask;
            if ((p.depth == 0 || p.afterBranch) && r.branch >= 0)
            {
                const uint32_t target = static_cast<uint32_t>(r.branch) & Unit::pcMask;
                r.branch = -1;
                next = r.pc == target ? kSequential : kJumped;
                r.pc = target;
            }
            if (isBranch(d) && to >= 0)
                r.branch = to;
            if ((up >> 30) & 1u)
                r.ending = true;
            return next;
        }
#define SHREK_VU1_PAIR(PIECE, K, PC, LO, UP)                                                                                       \
    { \
        static constexpr Plan p = kVu1Plan##PIECE[K]; \
        static constexpr Decoded d = withClean(decodePair(LO, UP, PC), p.clean); \
        switch (pairPlanned(x, d, p, LO, UP, PC, r)) \
        { \
        case kSequential: break; \
        case kEnded: static_cast<Regs &>(g_vu1) = x; rOut = r; return true; \
        default: goto dispatch; \
        } \
    }
#include "vu1_programs.inc"
#undef SHREK_VU1_PAIR
        std::array<bool (*)(Run &), 2048> g_compiledAt{};
        bool g_compiledStale = true;
        uint64_t g_translatedPairs = 0; // VU1 pairs run in the generated code (SHREK_GS_STATS)
        const bool g_compiledOn = [] { const char *e = std::getenv("SHREK_VU_COMPILED"); return !(e && e[0] == '0'); }();
        void refreshCompiled()
        {
            g_compiledStale = false;
            g_compiledAt.fill(nullptr);
            if (!g_compiledOn || g_stepTrace || !g_stalls)
                return;
            // The generated pairs keep the MAC / status / clip flags and the pipeline's timing as the interpreter does
            // (pairPlanned): NGL's programs read them (FSAND, FMAND, FC*).
            for (const CompiledBlock &b : kCompiledBlocks)
                if (std::memcmp(&(*g_unit).micro[b.addr * 2], b.words, b.pairs * 8) == 0)
                    for (uint32_t k = 0; k < b.pairs; ++k)
                        g_compiledAt[b.addr + k] = b.entry[k] ? b.run : nullptr;
        }
#endif

        // A program from pc (bytes) to its end: pair by pair, through the generated code where it matches.
        void interpret(uint32_t pc)
        {
            Unit &v = (*g_unit);
            // NGL's texture unpack needs it: it finds a GS page (FBP) by adding an address, scaled down, to 2.5, and reads
            // the sum's bits as FRAME. Rounded to nearest, a texture past a page's middle was unpacked a page too far.
            const Rounding towardZero(g_unit == &g_vu1 ? kTowardZero | kNoDenormals : kTowardZero);
#if SHREK_VU1_COMPILED
            if (g_compiledStale && g_unit == &g_vu1)
                refreshCompiled();
            const bool compiled = g_unit == &g_vu1; // VU0's programs are interpreted: the table is VU1's code memory
#endif
            Run r;
            r.pc = pc;
            struct Count // the pairs run, however the program stops
            {
                Run &r;
                ~Count() { (*g_unit).pairs += r.pairs; }
            } count{r};
            while (r.steps < kRunawayPairs)
            {
#if SHREK_VU1_COMPILED
                if (bool (*run)(Run &) = compiled ? g_compiledAt[(r.pc >> 3) & 2047u] : nullptr)
                {
                    const uint64_t before = r.pairs;
                    const bool ended = run(r);
                    g_translatedPairs += r.pairs - before;
                    if (ended)
                        return;
                    continue;
                }
#endif
                pc = r.pc;
                ++r.steps;
                const uint32_t lo = v.micro[pc >> 2], up = v.micro[(pc >> 2) + 1];
                g_pc = pc;
                if (g_stepTrace)
                {
                    Step &st = g_steps[g_stepAt++ & 4095u];
                    st.pc = static_cast<uint16_t>(pc);
                    std::memcpy(st.vi, v.vi, sizeof v.vi);
                    st.clip = v.clip;
                }
                Decoded &d = g_decoded[(pc >> 3) & 2047u];
                if (!d.valid || d.lo != lo || d.up != up)
                    d = decodePair(lo, up, pc);
                if (pairStep(d, lo, up, pc, r) == kEnded)
                    return;
            }
            ++v.unfinished;
        }

        uint64_t g_vuNanos = 0; // time spent running programs (the stats report)
        uint64_t g_stateHash = std::getenv("SHREK_VU_HASH") ? 1469598103934665603ull : 0;
        void startProgram(uint32_t pcBytes)
        {
            g_programStart = pcBytes & Unit::pcMask;
            Vif &f = g_vif;
            f.top = f.tops;
            f.itop = f.itops;
            f.dbf = !f.dbf;
            f.tops = f.base + (f.dbf ? f.offset : 0);
            ++(*g_unit).programs;
            (*g_unit).vi[0] = 0;
            const auto t0 = std::chrono::steady_clock::now();
            interpret(pcBytes & Unit::pcMask);
            if ((*g_unit).pPending) // an EFU operation still in flight lands as the program ends
            {
                (*g_unit).p = (*g_unit).pendingP;
                (*g_unit).pPending = false;
            }
            if (g_stateHash) // SHREK_VU_HASH=1: the registers after every program, hashed (translated vs interpreted)
            {
                const Unit &u = *g_unit;
                const auto *b = reinterpret_cast<const uint8_t *>(u.vf);
                for (size_t k = 0; k < sizeof(u.vf); ++k)
                    g_stateHash = (g_stateHash ^ b[k]) * 1099511628211ull;
                for (uint16_t x : u.vi)
                    g_stateHash = (g_stateHash ^ x) * 1099511628211ull;
                g_stateHash = (g_stateHash ^ u.clip ^ (uint64_t(u.mac) << 32)) * 1099511628211ull;
            }
            g_vuNanos += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        }

        // ---- UNPACK -------------------------------------------------------------------------------------------------
        uint32_t unpackBytes(uint32_t code, uint32_t cl, uint32_t wl)
        {
            const uint32_t cmd = (code >> 24) & 0x7Fu, vn = (cmd >> 2) & 3u, vl = cmd & 3u;
            uint32_t num = (code >> 16) & 0xFFu;
            if (!num) num = 256;
            uint32_t reads = num;
            if (wl > cl) // filling: only CL of every WL vectors come from the data
                reads = (num / wl) * cl + std::min(num % wl, cl);
            const uint32_t bits = vl == 3 ? 16 : (32u >> vl) * (vn + 1u);
            return ((reads * bits + 31u) / 32u) * 4u;
        }

        // UNPACK's common case: no mask, MODE 0 (no ROW added) and CL >= WL (vectors written, none filled): each
        // vector from its elements alone, the format fixed at compile time.
        template <uint32_t Vn, uint32_t Vl, bool Usn>
        void unpackPlain(const uint8_t *data, uint32_t addr, uint32_t num, uint32_t cl, uint32_t wl)
        {
            constexpr uint32_t n = Vn + 1, bytes = 4u >> Vl; // elements a vector, bytes an element
            for (uint32_t i = 0; i < num; ++i, data += n * bytes)
            {
                const uint32_t dest = addr + (i / wl) * cl + i % wl;
                uint32_t in[4];
                for (uint32_t e = 0; e < n; ++e)
                {
                    if constexpr (bytes == 4)
                        std::memcpy(&in[e], data + e * 4, 4);
                    else if constexpr (bytes == 2)
                    {
                        uint16_t h;
                        std::memcpy(&h, data + e * 2, 2);
                        in[e] = Usn ? h : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(h)));
                    }
                    else
                        in[e] = Usn ? data[e] : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(data[e])));
                }
                if constexpr (Vn == 0) in[1] = in[2] = in[3] = in[0];
                else if constexpr (Vn == 1) { in[2] = in[0]; in[3] = in[1]; }
                else if constexpr (Vn == 2) in[3] = in[2];
                std::memcpy(&memWord(dest, 0), in, 16);
            }
        }
        template <uint32_t Vn, uint32_t Vl>
        void unpackPlain(bool usn, const uint8_t *data, uint32_t addr, uint32_t num, uint32_t cl, uint32_t wl)
        {
            if (usn)
                unpackPlain<Vn, Vl, true>(data, addr, num, cl, wl);
            else
                unpackPlain<Vn, Vl, false>(data, addr, num, cl, wl);
        }

        void doUnpack(uint32_t code, const uint8_t *data)
        {
            Vif &f = g_vif;
            {
                const uint32_t cmd = (code >> 24) & 0x7Fu, vn = (cmd >> 2) & 3u, vl = cmd & 3u;
                const bool masked = (cmd >> 4) & 1u;
                if (!masked && f.mode == 0 && vl != 3 && std::max(f.cl, 1u) >= std::max(f.wl, 1u))
                {
                    const bool usn = (code >> 14) & 1u;
                    uint32_t num = (code >> 16) & 0xFFu;
                    if (!num) num = 256;
                    const uint32_t addr = (code & 0x3FFu) + (((code >> 15) & 1u) ? f.tops : 0u);
                    const uint32_t cl = std::max(f.cl, 1u), wl = std::max(f.wl, 1u);
                    switch (vn * 4 + vl)
                    {
                    case 0: unpackPlain<0, 0>(usn, data, addr, num, cl, wl); return;
                    case 1: unpackPlain<0, 1>(usn, data, addr, num, cl, wl); return;
                    case 2: unpackPlain<0, 2>(usn, data, addr, num, cl, wl); return;
                    case 4: unpackPlain<1, 0>(usn, data, addr, num, cl, wl); return;
                    case 5: unpackPlain<1, 1>(usn, data, addr, num, cl, wl); return;
                    case 6: unpackPlain<1, 2>(usn, data, addr, num, cl, wl); return;
                    case 8: unpackPlain<2, 0>(usn, data, addr, num, cl, wl); return;
                    case 9: unpackPlain<2, 1>(usn, data, addr, num, cl, wl); return;
                    case 10: unpackPlain<2, 2>(usn, data, addr, num, cl, wl); return;
                    case 12: unpackPlain<3, 0>(usn, data, addr, num, cl, wl); return;
                    case 13: unpackPlain<3, 1>(usn, data, addr, num, cl, wl); return;
                    case 14: unpackPlain<3, 2>(usn, data, addr, num, cl, wl); return;
                    default: break;
                    }
                }
            }
            const uint32_t cmd = (code >> 24) & 0x7Fu, vn = (cmd >> 2) & 3u, vl = cmd & 3u, masked = (cmd >> 4) & 1u;
            const bool usn = (code >> 14) & 1u, flg = (code >> 15) & 1u;
            uint32_t num = (code >> 16) & 0xFFu;
            if (!num) num = 256;
            uint32_t addr = code & 0x3FFu;
            if (flg) addr += f.tops;
            const uint32_t cl = std::max(f.cl, 1u), wl = std::max(f.wl, 1u);
            uint32_t bitPos = 0;
            auto take = [&](uint32_t bits) -> uint32_t {
                // Each size by itself: with the size a variable this was a call to memcpy for every element.
                const uint8_t *at = data + bitPos / 8;
                bitPos += bits;
                if (bits == 32)
                {
                    uint32_t v;
                    std::memcpy(&v, at, 4);
                    return v;
                }
                if (bits == 16)
                {
                    uint16_t v;
                    std::memcpy(&v, at, 2);
                    return v;
                }
                return *at;
            };
            const uint32_t elemBits = vl == 3 ? 16 : 32u >> vl;
            for (uint32_t i = 0; i < num; ++i)
            {
                const uint32_t cycle = i % wl;
                const uint32_t dest = wl <= cl ? addr + (i / wl) * cl + cycle : addr + i;
                const bool fromData = wl <= cl || cycle < cl;
                uint32_t in[4] = {0, 0, 0, 0};
                if (fromData)
                {
                    if (vl == 3)
                    {
                        const uint32_t c = take(16);
                        in[0] = (c & 31u) << 3; in[1] = ((c >> 5) & 31u) << 3; in[2] = ((c >> 10) & 31u) << 3; in[3] = ((c >> 15) & 1u) << 7;
                    }
                    else
                    {
                        const uint32_t n = vn + 1;
                        for (uint32_t e = 0; e < n; ++e)
                        {
                            uint32_t x = take(elemBits);
                            if (elemBits < 32 && !usn)
                                x = static_cast<uint32_t>(static_cast<int32_t>(x << (32 - elemBits)) >> (32 - elemBits));
                            in[e] = x;
                        }
                        if (vn == 0) in[1] = in[2] = in[3] = in[0];
                        else if (vn == 1) { in[2] = in[0]; in[3] = in[1]; }
                        else if (vn == 2) in[3] = in[2];
                    }
                }
                uint32_t *mem = &memWord(dest, 0);
                for (int e = 0; e < 4; ++e)
                {
                    uint32_t m = 0;
                    if (masked)
                        m = (f.mask >> (std::min(cycle, 3u) * 8 + e * 2)) & 3u;
                    else if (!fromData)
                        m = 1; // a filled vector with no mask: ROW
                    uint32_t value = in[e];
                    switch (m)
                    {
                    case 0:
                        if (f.mode == 1) value += f.row[e];
                        else if (f.mode == 2) { value += f.row[e]; f.row[e] = value; }
                        mem[e] = value;
                        break;
                    case 1: mem[e] = f.row[e]; break;
                    case 2: mem[e] = f.col[std::min(cycle, 3u)]; break;
                    default: break; // write-protected
                    }
                }
            }
        }

        void execute(uint32_t code, const uint8_t *data)
        {
            Vif &f = g_vif;
            const uint32_t cmd = (code >> 24) & 0x7Fu, imm = code & 0xFFFFu;
            if (cmd >= 0x60)
            {
                doUnpack(code, data);
                return;
            }
            switch (cmd)
            {
            case 0x01: f.cl = imm & 0xFFu; f.wl = (imm >> 8) & 0xFFu; break;            // STCYCL
            case 0x02: f.offset = imm & 0x3FFu; f.dbf = false; f.tops = f.base; break; // OFFSET
            case 0x03: f.base = imm & 0x3FFu; break;                                   // BASE
            case 0x04: f.itops = imm & 0x3FFu; break;                                  // ITOP
            case 0x05: f.mode = imm & 3u; break;                                       // STMOD
            case 0x14: case 0x15: startProgram(imm * 8u); break;                       // MSCAL, MSCALF
            case 0x17: startProgram((*g_unit).tpc); break;                                  // MSCNT
            case 0x20: std::memcpy(&f.mask, data, 4); break;                           // STMASK
            case 0x30: std::memcpy(f.row, data, 16); break;                            // STROW
            case 0x31: std::memcpy(f.col, data, 16); break;                            // STCOL
            case 0x4A: // MPG: NUM 64-bit words to micro memory at IMM (in pairs)
            {
                uint32_t num = (code >> 16) & 0xFFu;
                if (!num) num = 256;
                for (uint32_t k = 0; k < num; ++k)
                    std::memcpy(&(*g_unit).micro[((imm + k) & 2047u) * 2], data + 8 * k, 8);
#if SHREK_VU1_COMPILED
                g_compiledStale = true;
#endif
                static const char *mpgLog = std::getenv("SHREK_VU_MPGLOG");
                if (mpgLog)
                {
                    // Each distinct upload once: where it goes, its size and its FNV-1a (finding it on the disc).
                    static std::set<std::pair<uint32_t, uint64_t>> seen;
                    uint64_t h = 1469598103934665603ull;
                    for (uint32_t k = 0; k < num * 8; ++k)
                        h = (h ^ data[k]) * 1099511628211ull;
                    if (seen.insert({imm | (num << 16), h}).second)
                        if (std::FILE *f = std::fopen(mpgLog, "a"))
                        {
                            std::fprintf(f, "addr %04x pairs %u fnv %016llx head", imm, num, static_cast<unsigned long long>(h));
                            for (uint32_t k = 0; k < 16; ++k)
                                std::fprintf(f, " %02x", data[k]);
                            std::fprintf(f, "\n");
                            std::fclose(f);
                        }
                }
                break;
            }
            case 0x50: case 0x51: // DIRECT, DIRECTHL: GIF packets (PATH2)
                for (uint32_t at = 0; at + 16 <= f.need; at += 16)
                    shrek::gs::directQuadword(data + at);
                break;
            case 0x07: g_mark = imm; break;                                           // MARK
            default: break; // NOP, FLUSHE, FLUSH, FLUSHA, MSKPATH3
            }
        }

        uint32_t dataBytes(uint32_t code)
        {
            const uint32_t cmd = (code >> 24) & 0x7Fu, imm = code & 0xFFFFu;
            if (cmd >= 0x60)
                return unpackBytes(code, std::max(g_vif.cl, 1u), std::max(g_vif.wl, 1u));
            switch (cmd)
            {
            case 0x20: return 4;
            case 0x30: case 0x31: return 16;
            case 0x4A: { const uint32_t num = (code >> 16) & 0xFFu; return (num ? num : 256u) * 8u; }
            case 0x50: case 0x51: return (imm ? imm : 0x10000u) * 16u;
            default: return 0;
            }
        }
    }

    uint32_t codes(const uint8_t *data, uint32_t bytes, bool &interrupted)
    {
        Vif &f = g_vif;
        interrupted = false;
        for (uint32_t at = 0; at + 4 <= bytes;)
        {
            if (f.need)
            {
                const uint32_t n = std::min(f.need - static_cast<uint32_t>(f.data.size()), bytes - at);
                f.data.insert(f.data.end(), data + at, data + at + n);
                at += n;
                if (f.data.size() == f.need)
                {
                    execute(f.code, f.data.data());
                    f.need = 0;
                    f.data.clear();
                    if (f.code >> 31 && (interrupted = true))
                        return at; // the interrupt bit: VIF1 stalls after the code (and its data)
                }
                continue;
            }
            uint32_t code;
            std::memcpy(&code, data + at, 4);
            at += 4;
            const uint32_t cmd = (code >> 24) & 0x7Fu;
            ++f.counts[cmd >= 0x60 ? 0x60 : cmd];
            f.code = code;
            f.need = dataBytes(code);
            // MPG's and DIRECT's data follow on their boundary: the padding (VIF NOPs) is in the stream as codes.
            if (!f.need)
            {
                execute(code, nullptr);
                if (code >> 31 && (interrupted = true))
                    return at;
            }
            else if (f.need <= bytes - at) // all its data here: run from the stream, not a copy
            {
                execute(code, data + at);
                at += f.need;
                f.need = 0;
                if (code >> 31 && (interrupted = true))
                    return at;
            }
        }
        return bytes;
    }

    uint32_t mark() { return g_mark; }
    uint32_t programStart() { return g_programStart; }
    uint32_t programPc() { return g_pc; }

    namespace
    {
        Unit g_vu0; // VU0 while it runs a microprogram (runVu0)
    }

    uint8_t *vu0Code()
    {
        alignas(16) static uint8_t code[4096];
        return code;
    }

    bool vif0(const uint8_t *data, uint32_t bytes)
    {
        for (uint32_t at = 0; at + 4 <= bytes;)
        {
            uint32_t code;
            std::memcpy(&code, data + at, 4);
            at += 4;
            const uint32_t cmd = (code >> 24) & 0x7Fu;
            if (cmd == 0)
                continue; // NOP
            if (cmd != 0x4A)
                return false;
            const uint32_t size = dataBytes(code);
            if (size > bytes - at)
                return false;
            for (uint32_t k = 0; k < size; k += 8)
                std::memcpy(vu0Code() + (((code & 0xFFFFu) * 8u + k) & 0xFF8u), data + at + k, 8);
            at += size;
        }
        return true;
    }

    void runVu0(R5900Context *ctx, uint8_t *data, const uint8_t *code, uint32_t pcBytes)
    {
        // VU0 in micro mode shares its registers with macro mode (the EE's COP2 state in ctx): loaded, run, written back.
        // Its 4 KB of data and code are copied in and out (the unit's memories are VU1's size: addresses past 4 KB do
        // not wrap as VU0's do, nor reach VU1's registers).
        Unit &u = g_vu0;
        for (int k = 1; k < 32; ++k)
            std::memcpy(u.vf[k].f, ctx->vu0_vf[k].f, 16);
        for (int k = 0; k < 16; ++k)
            u.vi[k] = static_cast<uint16_t>(ctx->vi[k]);
        u.vi[0] = 0;
        for (int f = 0; f < 4; ++f) // macro mode's ACC saturates at 0x7FFFFFFF: the overflow ACC keeps (accumulate)
        {
            const uint32_t bits = asU(ctx->vu0_acc.f[f]);
            u.acc.f[f] = (bits & 0x7FFFFFFFu) == 0x7FFFFFFFu ? asF((bits & 0x80000000u) | 0x7F800000u) : vuF(asF(bits));
        }
        u.q = ctx->vu0_q;
        u.p = ctx->vu0_p;
        u.i = ctx->vu0_i;
        u.r = ctx->vu0_r;
        u.status = ctx->vu0_status;
        u.mac = static_cast<uint16_t>(ctx->vu0_mac);
        u.clip = ctx->vu0_clip_flags;
        u.flagRing.fill(Unit::Flags{u.cycle, u.clip, u.status, u.mac});
        u.qPending = false;
        std::memcpy(u.mem, data, 4096);
        std::memcpy(u.micro, code, 4096);
        Unit *const previous = g_unit;
        g_unit = &u;
        ++u.programs;
        interpret(pcBytes & 0xFF8u);
        g_unit = previous;
        if (u.qPending) // a DIV still in flight lands as the program ends
            u.q = u.pendingQ;
        u.qPending = false;
        for (int k = 1; k < 32; ++k)
            std::memcpy(ctx->vu0_vf[k].f, u.vf[k].f, 16);
        for (int k = 1; k < 16; ++k)
            ctx->vi[k] = u.vi[k];
        for (int f = 0; f < 4; ++f)
        {
            const uint32_t bits = asU(u.acc.f[f]);
            const uint32_t out = (bits & 0x7FFFFFFFu) == 0x7F800000u ? bits | 0x7FFFFFFFu : bits;
            std::memcpy(&ctx->vu0_acc.f[f], &out, 4);
        }
        ctx->vu0_q = u.q;
        ctx->vu0_p = u.p;
        ctx->vu0_i = u.i;
        ctx->vu0_r = u.r;
        ctx->vu0_status = u.status;
        ctx->vu0_mac = u.mac;
        ctx->vu0_clip_flags = u.clip;
        std::memcpy(data, u.mem, 4096);
    }

    void dump(const char *why)
    {
        // SHREK_VU_DUMP=folder: VU1's code and data memory, once, with the program and pc (vu1_micro.bin, vu1_data.bin).
        static bool done = false;
        const char *folder = std::getenv("SHREK_VU_DUMP");
        if (done || !folder || !*folder)
            return;
        done = true;
        const std::string base = folder;
        if (std::FILE *f = std::fopen((base + "/vu1_micro.bin").c_str(), "wb"))
        {
            std::fwrite((*g_unit).micro, 4, 4096, f);
            std::fclose(f);
        }
        if (std::FILE *f = std::fopen((base + "/vu1_data.bin").c_str(), "wb"))
        {
            std::fwrite((*g_unit).mem, 1, sizeof((*g_unit).mem), f);
            std::fclose(f);
        }
        if (std::FILE *f = std::fopen((base + "/vu1_steps.txt").c_str(), "w"))
        {
            for (uint32_t k = 0; k < 4096; ++k)
            {
                const Step &st = g_steps[(g_stepAt + k) & 4095u];
                std::fprintf(f, "%04x", st.pc);
                for (int r = 1; r < 16; ++r)
                    std::fprintf(f, " %x", st.vi[r]);
                std::fprintf(f, " clip %06x\n", st.clip);
            }
            std::fclose(f);
        }
        std::fprintf(stderr, "[shrek:vu1] dumped (%s): program %04x, pc %04x, top %x itop %x\n", why, g_programStart, g_pc, g_vif.top,
                     g_vif.itop);
    }

    std::string statsReport()
    {
        char line[256];
        std::snprintf(line, sizeof(line), "[shrek:vu1] programs %llu, pairs %llu, kicks %llu, refused %llu, unfinished %llu\n",
                      (unsigned long long)(*g_unit).programs, (unsigned long long)(*g_unit).pairs, (unsigned long long)(*g_unit).kicks,
                      (unsigned long long)(*g_unit).refused, (unsigned long long)(*g_unit).unfinished);
        std::string out = line;
        std::snprintf(line, sizeof(line), "[shrek:vu1] time running programs %.2f s (%.2f s of it translating their GS packets; %.1f ns a pair without)\n",
                      g_vuNanos / 1e9, g_kickNanos / 1e9,
                      (*g_unit).pairs ? double(g_vuNanos - g_kickNanos) / double((*g_unit).pairs) : 0.0);
        out += line;
        std::snprintf(line, sizeof(line), "[shrek:vu0] programs %llu, pairs %llu, refused %llu, unfinished %llu\n", (unsigned long long)g_vu0.programs,
                      (unsigned long long)g_vu0.pairs, (unsigned long long)g_vu0.refused, (unsigned long long)g_vu0.unfinished);
        out += line;
        if (g_stateHash)
        {
            std::snprintf(line, sizeof(line), "[shrek:vu1] state hash %016llx\n", (unsigned long long)g_stateHash);
            out += line;
        }
#if SHREK_VU1_COMPILED
        std::snprintf(line, sizeof(line), "[shrek:vu1] pairs run translated %llu (%.1f%%)\n", (unsigned long long)g_translatedPairs,
                      (*g_unit).pairs ? 100.0 * double(g_translatedPairs) / double((*g_unit).pairs) : 0.0);
        out += line;
#endif
        out += "[shrek:vu1] flag ops (10 FCEQ 11 FCSET 12 FCAND 13 FCOR 14-17 FS 18/1a/1b FM 1c FCGET 2f CLIP):";
        for (uint32_t k = 0; k < (*g_unit).flagOps.size(); ++k)
            if ((*g_unit).flagOps[k])
            {
                std::snprintf(line, sizeof(line), " %02x x%llu", k, (unsigned long long)(*g_unit).flagOps[k]);
                out += line;
            }
        out += "\n[shrek:vif1]";
        for (uint32_t cmd = 0; cmd < g_vif.counts.size(); ++cmd)
            if (g_vif.counts[cmd])
            {
                std::snprintf(line, sizeof(line), " %02x x%llu", cmd, (unsigned long long)g_vif.counts[cmd]);
                out += line;
            }
        return out + "\n";
    }
}
