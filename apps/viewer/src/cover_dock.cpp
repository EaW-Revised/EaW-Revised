#include "polled_pointer.hpp"

#ifdef __APPLE__
#include <CoreGraphics/CGWindowLevel.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace eawr::presentation::godot_backend {

#ifdef __APPLE__

void cover_dock() {
    static bool raised = false;
    auto* display = godot::DisplayServer::get_singleton();
    if (display == nullptr) return;
    const bool wanted = window_above_dock(pointer_window_mode(display->window_get_mode()), display->window_is_focused());
    if (!wanted && !raised) return;
    const auto window = reinterpret_cast<id>(display->window_get_native_handle(godot::DisplayServer::WINDOW_HANDLE));
    if (window == nullptr) return;
    const long level = wanted ? CGWindowLevelForKey(kCGDockWindowLevelKey) + 1L : CGWindowLevelForKey(kCGNormalWindowLevelKey);
    // Compared every frame: the end of the full-screen animation may set the level again.
    if (reinterpret_cast<long (*)(id, SEL)>(objc_msgSend)(window, sel_registerName("level")) != level)
        reinterpret_cast<void (*)(id, SEL, long)>(objc_msgSend)(window, sel_registerName("setLevel:"), level);
    raised = wanted;
}

#else

void cover_dock() {}

#endif

} // namespace eawr::presentation::godot_backend
