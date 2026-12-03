#ifndef PS2X_HOST_OVERLAY_H
#define PS2X_HOST_OVERLAY_H

// Host overlay hook: one optional callback the presentation loop calls on the window thread, between
// BeginDrawing/EndDrawing, right after the game frame is drawn (and before the debug UI). It receives the
// letterboxed picture rectangle in window pixels, so game glue can draw HUD-like overlays (raylib primitives)
// on top of the game image. Header-only; not included by ps2_runtime.h or any header generated code includes.

#include <atomic>

class PS2Runtime;

namespace ps2x::overlay
{
    using Fn = void (*)(PS2Runtime &, float x, float y, float w, float h);

    inline std::atomic<Fn> &slot()
    {
        static std::atomic<Fn> s_fn{nullptr};
        return s_fn;
    }

    // Any thread. nullptr removes the callback.
    inline void setCallback(Fn fn) { slot().store(fn, std::memory_order_release); }
    inline Fn callback() { return slot().load(std::memory_order_acquire); }
}

#endif
