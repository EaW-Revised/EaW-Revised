#include "eawr/presentation/ui/shader_first_run.hpp"

#include <algorithm>

namespace eawr::presentation::ui {

bool shader_first_run_visible(const ShaderFirstRunState& state) noexcept {
    return state.translated && state.elapsed_ms >= shader_first_run_show_after_ms;
}

ShaderFirstRunText shader_first_run_text(const ShaderFirstRunState& state) {
    ShaderFirstRunText text;
    text.title = "Preparing this mod's shaders";
    const std::uint64_t done = std::min(state.shaders_done, state.shaders_total);
    text.count = "Translating shaders: " + std::to_string(done) + " of " + std::to_string(state.shaders_total);
    text.fraction = state.shaders_total == 0 ? 0.0 : static_cast<double>(done) / static_cast<double>(state.shaders_total);
    text.note = state.can_store ? "This happens once per mod version. The result is kept for the next start."
                                : "The result cannot be saved on this PC, so this happens at every start.";
    text.button = "Skip for now";
    text.skip_note = "If you skip, some parts of this mod stay invisible until the next start.";
    return text;
}

} // namespace eawr::presentation::ui
