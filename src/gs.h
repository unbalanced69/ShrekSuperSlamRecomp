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
    // What the game has sent so far handed to the translation's thread (it otherwise goes a few thousand quadwords at a
    // time): before a wait for the frame's end, so that only the end is left to do then.
    void flush();
    // The published frames the thread has finished, and when the last of them went out (steady clock, nanoseconds).
    struct Published
    {
        uint64_t count = 0;
        int64_t at = 0;
    };
    Published published();

    // Widescreen (any thread, live): the picture's shape, width over height (0: the game's 4:3), and who is told the
    // shape of each picture as it is published (bozo::app::setPictureAspect). A frame after one that drew 3D is shown
    // at that shape, its 2D drawn narrower about the centre so the HUD keeps its shapes: textured sprites narrower than
    // the frame drawn after its first 3D (the 3D, whole-screen sprites such as fades and the frame copied for effects,
    // and the 2D under the 3D, backdrops, stay as they are). A frame after a 2D-only one (a menu, a loading picture, a
    // movie) is shown at 4:3. The game's camera is the port's to widen (src/port.cpp).
    void setAspect(float aspect);
    void onShowAspect(void (*showAspect)(float aspect));

    // The translation runs on a thread of its own while the game goes on (as the PS2's GS and the EE overlap): what the
    // game sends is queued, and frameEnd waits only while the thread is more than a frame behind. Not headless, nor
    // with SHREK_GS_STATS=1 or SHREK_GS_SYNC=1 (on the game's thread then). stop: the queue done and the thread ended
    // (when the game has stopped; before statsReport).
    void stop();

    // SHREK_GS_STATS=1: what the game sent (primitives, registers, targets, texture formats), printed at the end.
    std::string statsReport();
}
