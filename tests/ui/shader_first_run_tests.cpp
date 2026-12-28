// What the startup picture says while a mod's shaders are prepared (docs/behaviour/shader-activation.md, SAC-19..21).

#include "eawr/presentation/ui/shader_first_run.hpp"
#include "ui_test_support.hpp"

#include <iostream>
#include <string>

namespace {
namespace ui = eawr::presentation::ui;
void expect(const bool condition, const std::string& message) { eawr::test::ui::expect(condition, message.c_str()); }

void everything_stored_stays_silent() {
    ui::ShaderFirstRunState state;
    state.elapsed_ms = 60'000;
    expect(!ui::shader_first_run_visible(state), "nothing to translate: silent however long the start takes");
    state.shaders_done = 2; state.shaders_total = 4;
    expect(!ui::shader_first_run_visible(state), "stored shaders that are only loaded: silent");
    state.translated = true;
    expect(ui::shader_first_run_visible(state), "a shader that is really translated is shown");
}

void short_work_stays_silent() {
    ui::ShaderFirstRunState state;
    state.shaders_total = 3; state.translated = true; state.elapsed_ms = 499;
    expect(!ui::shader_first_run_visible(state), "half a second of work is not shown");
    state.elapsed_ms = 500;
    expect(ui::shader_first_run_visible(state), "longer work is");
}

void text_counts_what_is_done() {
    ui::ShaderFirstRunState state;
    state.shaders_done = 2; state.shaders_total = 4;
    const auto text = ui::shader_first_run_text(state);
    expect(text.title == "Preparing this mod's shaders" && text.count == "Translating shaders: 2 of 4" && text.fraction == 0.5, "the bar follows the count");
    expect(text.note == "This happens once per mod version. The result is kept for the next start.", "it says that it happens once");
    expect(text.button == "Skip for now" && text.skip_note == "If you skip, some parts of this mod stay invisible until the next start.", "and what a skip costs");
    state.can_store = false;
    expect(ui::shader_first_run_text(state).note == "The result cannot be saved on this PC, so this happens at every start.", "no promise that cannot be kept");
    state.shaders_done = 7;
    expect(ui::shader_first_run_text(state).count == "Translating shaders: 4 of 4" && ui::shader_first_run_text(state).fraction == 1.0, "never past the total");
    expect(ui::shader_first_run_text({}).fraction == 0.0, "nor is there a share of nothing");
}
} // namespace

int main() {
    everything_stored_stays_silent();
    short_work_stays_silent();
    text_counts_what_is_done();
    if (eawr::test::ui::failures() != 0) {
        std::cerr << eawr::test::ui::failures() << " shader first run contract(s) failed\n";
        return 1;
    }
    std::cout << "shader first run contracts passed\n";
    return 0;
}
