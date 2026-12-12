// The real-time launcher's picture (src/display.h). Taken from the Kung Fu Fighting port's display.cpp (same engine),
// without its movie backdrop: Shrek's movies reach the screen through the game's own drawing.
#include "display.h"
#include "gs.h"

#include "bozo/render/renderer.h"
#if SHREK_APP
#include "bozo/app/frame_pacer.h"
#endif

namespace shrek::display
{
#if SHREK_APP
    namespace
    {
        bozo::app::FramePacer &pacer()
        {
            static bozo::app::FramePacer p;
            static const bool paced = (p.setPaced(true), true);
            (void)paced;
            return p;
        }
    }
#endif

    void start() { bozo::render::Renderer::instance().setEnabled(true); }

    void frameEnd()
    {
        shrek::gs::frameEnd(true);
#if SHREK_APP
        pacer().frameEnd(); // a headless build has no window and never runs in real time
#endif
    }
}
