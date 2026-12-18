// Shrek SuperSlam's VIF1 stream and VU1 microprograms, run natively (src/vu1.cpp). Taken from the Kung Fu Fighting
// port (same engine), made resumable: NGL's VIF1 stalls on interrupt-bit VIFcodes and its handler resumes it.
//
// Games draw with VU1 programs they upload (MPG) and feed (UNPACK) through VIF1; the programs send their GS packets
// with XGKICK (PATH1). This reads the VIF1 stream the game's DMA sends and runs the programs with an interpreter,
// their packets going to the GS translator (src/gs.cpp).
//
// Adapted from Shinobido_WOTN_Recomp's runtime/shino_vu.h and runtime/shino_vu1.cpp (MIT licence, copyright (c) 2026
// The Bozos (boubou666, Arzaroth) and Shinobido_WOTN_Recomp contributors; see THIRD_PARTY.md): the interpreter and
// the VIF1 reader, without Shinobido's recompiled programs, native 3D and diagnostics.
#pragma once

#include <cstdint>

struct R5900Context;
#include <string>

namespace shrek::vu1
{
    // VIF1's data, in stream order: codes and their data (a transfer's bytes; a DMA tag's upper words with TTE).
    // Returns the bytes taken: up to and including the first VIFcode with its interrupt bit and its data (`interrupted`
    // set: VIF1 stalls there), else all of them. The rest is given again once the game resumes VIF1 (FBRST.STC).
    uint32_t codes(const uint8_t *data, uint32_t bytes, bool &interrupted);
    // The last MARK VIFcode's immediate: VIF1_MARK.
    uint32_t mark();
    // The running (or last) VU1 program's start and current pair, in bytes (traces).
    uint32_t programStart();
    uint32_t programPc();
    // A VU0 microprogram (VCALLMS / VCALLMSR) run by the same interpreter: VU0's registers from and back to the EE's
    // COP2 state in ctx, its 4 KB data memory (`data`, updated) and code memory (`code`), from byte address pcBytes.
    void runVu0(R5900Context *ctx, uint8_t *data, const uint8_t *code, uint32_t pcBytes);

    // VU0's 4 KB code memory: what runVu0 is given. Two images share it: NGL's, stored by the EE (0x332748, and again by
    // the scene code at 0x12fe00), and Havok's, sent through VIF0 at the start of each physics step (0x3fad30).
    uint8_t *vu0Code();
    // A whole VIF0 transfer: its MPG codes go to vu0Code(). False if it holds a code this does not carry out (NOP and
    // MPG are all the game sends).
    bool vif0(const uint8_t *data, uint32_t bytes);

    // SHREK_VU_DUMP=folder: VU1's memories saved once, with the running program, when something odd is drawn.
    void dump(const char *why);

    // SHREK_GS_STATS=1: the programs run, their pairs and kicks, the instructions refused.
    std::string statsReport();
}
