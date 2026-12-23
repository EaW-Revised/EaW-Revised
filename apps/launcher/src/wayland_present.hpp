#pragma once

// Linux, Wayland: Mesa's Vulkan swapchain paces FIFO presents with Wayland commit timing (wp_commit_timer_v1 next to
// wp_fifo_v1). With mutter 50.5 and Mesa 26.2.3 the compositor stopped applying those commits, so no buffer came back and
// the game's render thread waited forever in the image acquire; with Mesa's commit timing off (FIFO kept) the same runs
// played (apps/launcher/README.md, "Wayland"). The launcher turns it off for its children unless the player set the
// variable themselves (an empty value included).

namespace eawr::launcher {

inline constexpr const char* kMesaWsiDebugVariable = "MESA_VK_WSI_DEBUG";
inline constexpr const char* kMesaWsiNoCommitTiming = "nowlts";

[[nodiscard]] inline bool wants_mesa_commit_timing_off(const char* wayland_display, const char* mesa_wsi_debug) {
    return mesa_wsi_debug == nullptr && wayland_display != nullptr && *wayland_display != '\0';
}

} // namespace eawr::launcher
