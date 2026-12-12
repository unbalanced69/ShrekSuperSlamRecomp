// Shrek SuperSlam's GS translator: what the game sends the GS, drawn with BozoEngine's native renderer.
//
// BozoEngine has no GS: a port turns its game's drawing into renderer calls. KFF's EAGL and THRASH libraries build
// finished GS packets on the EE (no VU1 microcode: the 3D is transformed on the EE) and send them down the GIF's DMA
// channel (channel 2, PATH3) as source chains and normal transfers. This module watches that channel start
// (Libraries::dmaStarted), walks the chain in guest memory, reads the GIF packets (PACKED, REGLIST and IMAGE) and keeps
// the GS state they set: the drawing registers, and a 4 MB local memory written by the image transfers in the GS's
// own swizzled layouts, from which textures and CLUTs are decoded. Each primitive becomes renderer vertices in GS
// screen space (identity matrix, the GS's Q for perspective), each register state a renderer Material.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace bozo::libs
{
    struct Libraries;
}

namespace shrek::gs
{
    // A guest address range as host memory (null: none there), RAM and scratchpad alike.
    using Memory = std::function<const uint8_t *(uint32_t address, uint32_t size)>;

    // Installs the GIF channel's hook. `draw`: the primitives go to the renderer (a window); without it only the GS
    // state and memory are kept (headless), which still counts the statistics.
    void install(bozo::libs::Libraries &libraries, Memory memory, bool draw);

    // VU1's XGKICK: the GIF packets at `address` (quadwords) of VU1's data memory (PATH1), to the one with EOP.
    void path1(const uint8_t *vuMemory, uint32_t address);
    // The game resumed VIF1 (FBRST.STC) after its interrupt: the stream goes on to the next interrupt or its end.
    void vifResume();
    // A quadword of VIF1's DIRECT / DIRECTHL data (PATH2).
    void directQuadword(const uint8_t *quadword);

    // The game's frame ends: the frame built since the last end is published (unless `publish` is false: a movie
    // picture is shown instead). Called once per game frame.
    void frameEnd(bool publish);

    // SHREK_GS_STATS=1: what the game sent (primitives, registers, targets, texture formats), printed at the end.
    std::string statsReport();
}
