#pragma once

// What the startup picture says while a mod's shaders are prepared for the first time (docs/behaviour/shader-activation.md,
// SAC-19..21). Engine-free: the viewer owns the threads and the labels, this decides when there is something to show and the text.

#include <cstdint>
#include <string>

namespace eawr::presentation::ui {

struct ShaderFirstRunState final {
    std::uint64_t shaders_done{}, shaders_total{}; // effects
    bool translated{};                             // the translator really ran: a stored result does not count
    bool can_store{true};
    std::uint64_t elapsed_ms{};                    // since the work began
};

struct ShaderFirstRunText final {
    std::string title, count, note, button, skip_note;
    double fraction{};
};

// Work that ends sooner is never shown, so a start with everything stored stays silent.
inline constexpr std::uint64_t shader_first_run_show_after_ms = 500;

[[nodiscard]] bool shader_first_run_visible(const ShaderFirstRunState& state) noexcept;
[[nodiscard]] ShaderFirstRunText shader_first_run_text(const ShaderFirstRunState& state);

} // namespace eawr::presentation::ui
