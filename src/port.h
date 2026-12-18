// The port's switches (src/port.cpp).
#pragma once

namespace shrek::port
{
    // Every arena and character open, as SHREK_UNLOCK_ALL=1 (over it: in a match online the host's choice counts).
    void unlockAll(bool on);

    // Widescreen (any thread, live): the picture's shape, width over height (16/9, 21/9, 32/9; 0 or 4/3 the game's
    // own 4:3). The game's camera made that wide (its aspect ratio, the one its renderer keeps), the 2D kept in shape
    // and `showAspect` told the shape of each picture published (shrek::gs::setAspect): the wide one while the game
    // draws 3D, 0 (4:3) for its 2D-only pictures (menus, loading pictures, movies).
    void setAspect(float aspect);
    void onShowAspect(void (*showAspect)(float aspect));
}
