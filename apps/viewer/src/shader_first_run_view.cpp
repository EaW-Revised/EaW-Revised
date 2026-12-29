#include "shader_first_run_view.hpp"
#include "console_gate.hpp"
#include "viewer_path.hpp"
#include "viewer_log_path.hpp"
#include "eawr/core/diagnostic.hpp"
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/style_box_flat.hpp>
#include <godot_cpp/classes/v_box_container.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <exception>
#include <filesystem>
#include <system_error>
#include <utility>

namespace eawr::presentation::godot_backend {
namespace {
godot::String text(const std::string& value) { return godot::String::utf8(value.c_str(), static_cast<std::int64_t>(value.size())); }
} // namespace

ShaderFirstRun::ShaderFirstRun(godot::Node3D& host, godot::CanvasLayer& picture, std::shared_ptr<const vfs::Vfs> mounted,
    std::vector<vfs::LayerRoot> roots, std::string profile, std::shared_ptr<GodotShaderCache> shaders)
    : host_(host), picture_(picture), mounted_(std::move(mounted)), roots_(std::move(roots)), profile_(std::move(profile)),
      shaders_(std::move(shaders)) {
    const auto arguments = godot::OS::get_singleton()->get_cmdline_user_args();
    for (std::int64_t index = 0; index + 1 < arguments.size(); ++index) {
        if (arguments[index] == godot::String("--eawr-shader-first-run-capture")) capture_folder_ = arguments[index + 1].utf8().get_data();
        if (arguments[index] == godot::String("--eawr-shader-first-run-skip")) skip_at_ = arguments[index + 1].to_int();
    }
    selection_ = std::async(std::launch::async, [this] {
        return select_mod_shaders(scene::TranslationPolicy::gaps, *mounted_);
    });
}

ShaderFirstRun::~ShaderFirstRun() {
    if (selection_.valid()) selection_.wait();
}

bool ShaderFirstRun::step() {
    if (phase_ == Phase::clearing) phase_ = Phase::done;
    if (phase_ == Phase::done) return false;
    const auto now = std::chrono::steady_clock::now();
    longest_frame_ = std::max(longest_frame_, now - last_frame_);
    last_frame_ = now;
    ++frames_;
    try {
        capture();
        if (skip_asked()) {
            godot::UtilityFunctions::print(text("EAWR shader gaps: skipped by the player; what is done is kept"));
            owner_.cancel();
            finish();
        } else advance();
    } catch (const std::exception& error) {
        // The mod is drawn as with translation off; the start itself goes on.
        godot::UtilityFunctions::printerr(viewer_log_text(std::string("EAWR shader gaps: stopped: ") + error.what()));
        owner_.cancel();
        finish();
    }
    return phase_ != Phase::done;
}

void ShaderFirstRun::advance() {
    if (phase_ == Phase::reading) {
        if (selection_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const auto selection = selection_.get();
            if (!selection.any() && selection.filters.empty()) { finish(); return; }
            const auto started = begin_mod_shaders(owner_, *mounted_, roots_, profile_, host_, shaders_, selection);
            if (!started) {
                godot::UtilityFunctions::printerr(text(core::format_diagnostic(started.error())));
                finish();
                return;
            }
            if (!selection.any()) { finish(); return; }
            phase_ = Phase::translating; // the first step runs in the next frame, after this one drew the new count
        }
    } else if (step_for(std::chrono::milliseconds(8))) {
        if (const auto& report = owner_.report(); report && report->note) godot::UtilityFunctions::printerr(text(report->note->text));
        finish();
        return;
    }
    show();
}

// Short steps share a frame, so a start does not wait for the display after each of them.
bool ShaderFirstRun::step_for(const std::chrono::milliseconds share) {
    const auto until = std::chrono::steady_clock::now() + share;
    do {
        if (owner_.step(1U)) return true;
    } while (std::chrono::steady_clock::now() < until);
    return false;
}

void ShaderFirstRun::finish() {
    // The setup screen's load follows in one long frame: draw the picture without the text first.
    phase_ = panel_ ? Phase::clearing : Phase::done;
    const auto milliseconds = [](const std::chrono::steady_clock::duration value) {
        return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(value).count());
    };
    const auto now = std::chrono::steady_clock::now();
    godot::UtilityFunctions::print(text("EAWR shader first run: shown=" + std::string(panel_ ? "1" : "0") + " translations="
        + std::to_string(owner_.work().translations) + " frames=" + std::to_string(frames_) + " longest_frame_ms="
        + milliseconds(std::max(longest_frame_, now - last_frame_)) + " total_ms=" + milliseconds(now - started_)
        + " translate_ms=" + std::to_string(owner_.times().translate_us.load() / 1000U) + " make_ms=" + std::to_string(owner_.times().make_us / 1000U)
        + " draw_ms=" + std::to_string(owner_.times().draw_us / 1000U) + " together=" + std::to_string(owner_.times().together)));
    if (panel_) panel_->queue_free();
    panel_ = nullptr; count_ = nullptr; bar_ = nullptr; skip_ = nullptr;
}

void ShaderFirstRun::show() {
    const auto effects = owner_.effect_count();
    state_.shaders_done = effects.done;
    state_.shaders_total = effects.total;
    state_.translated = owner_.work().translations != 0U || owner_.work().source_compilations != 0U
        || owner_.translating();
    state_.elapsed_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started_).count());
    if (!panel_) {
        if (!presentation::ui::shader_first_run_visible(state_)) return;
        state_.can_store = owner_.can_store();
        build();
    }
    const auto lines = presentation::ui::shader_first_run_text(state_);
    if (const auto value = text(lines.count); count_->get_text() != value) count_->set_text(value);
    bar_->set_value(lines.fraction);
    if (drawn_step_.empty()) {
        drawn_step_ = "translating";
        step_shown_ = std::chrono::steady_clock::now();
    }
}

void ShaderFirstRun::capture() {
    if (capture_folder_.empty() || !panel_ || drawn_step_.empty() || drawn_step_ == captured_step_) return;
    // The render thread may still be a few frames behind: leave the step on screen for a moment first.
    if (std::chrono::steady_clock::now() - step_shown_ < std::chrono::milliseconds(300)) return;
    captured_step_ = drawn_step_;
    std::error_code error;
    std::filesystem::create_directories(ViewerPath(capture_folder_).native(), error);
    const auto image = host_.get_viewport()->get_texture()->get_image();
    if (image.is_valid()) image->save_png(text(capture_folder_ + "/" + drawn_step_ + ".png"));
}

void ShaderFirstRun::build() {
    const auto lines = presentation::ui::shader_first_run_text(state_);
    const float height = std::max(480.0F, static_cast<float>(host_.get_viewport()->get_visible_rect().size.y));
    const auto size = [height](const float share) { return static_cast<std::int32_t>(height * share); };
    auto* shade = memnew(godot::ColorRect);
    panel_ = shade;
    picture_.add_child(shade);
    shade->set_color(godot::Color(0.0F, 0.0F, 0.0F, 0.78F));
    shade->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
    shade->set_anchors_and_offsets_preset(godot::Control::PRESET_BOTTOM_WIDE);
    shade->set_anchor(godot::SIDE_TOP, 0.70F);
    shade->set_offset(godot::SIDE_TOP, 0.0F);
    auto* column = memnew(godot::VBoxContainer);
    shade->add_child(column);
    column->set_anchors_and_offsets_preset(godot::Control::PRESET_FULL_RECT);
    column->set_alignment(godot::BoxContainer::ALIGNMENT_CENTER);
    column->add_theme_constant_override("separation", size(0.008F));
    column->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
    const auto line = [&](const std::string& value, const float share, const godot::Color& colour) {
        auto* label = memnew(godot::Label);
        column->add_child(label);
        label->set_text(text(value));
        label->set_horizontal_alignment(godot::HORIZONTAL_ALIGNMENT_CENTER);
        label->add_theme_font_size_override("font_size", size(share));
        label->add_theme_color_override("font_color", colour);
        return label;
    };
    const godot::Color bright(1.0F, 1.0F, 1.0F), soft(0.80F, 0.84F, 0.90F);
    line(lines.title, 0.034F, bright);
    count_ = line(lines.count, 0.024F, bright);
    bar_ = memnew(godot::ProgressBar);
    column->add_child(bar_);
    bar_->set_min(0.0); bar_->set_max(1.0); bar_->set_step(0.0);
    bar_->set_show_percentage(false);
    bar_->set_custom_minimum_size(godot::Vector2(height * 0.62F, height * 0.014F));
    bar_->set_h_size_flags(godot::Control::SIZE_SHRINK_CENTER);
    line(lines.note, 0.021F, soft);
    skip_ = memnew(godot::Button);
    column->add_child(skip_);
    skip_->set_text(text(lines.button));
    skip_->add_theme_font_size_override("font_size", size(0.021F));
    skip_->set_h_size_flags(godot::Control::SIZE_SHRINK_CENTER);
    skip_->set_toggle_mode(true); // a press stays readable until the next step
    const auto frame = [&](const char* state, const godot::Color& fill, const godot::Color& edge) {
        godot::Ref<godot::StyleBoxFlat> box;
        box.instantiate();
        box->set_bg_color(fill);
        box->set_border_color(edge);
        box->set_border_width_all(std::max(1, size(0.002F)));
        box->set_corner_radius_all(size(0.005F));
        box->set_content_margin(godot::SIDE_LEFT, height * 0.025F);
        box->set_content_margin(godot::SIDE_RIGHT, height * 0.025F);
        box->set_content_margin(godot::SIDE_TOP, height * 0.006F);
        box->set_content_margin(godot::SIDE_BOTTOM, height * 0.006F);
        skip_->add_theme_stylebox_override(state, box);
    };
    const godot::Color quiet(0.16F, 0.18F, 0.22F), lit(0.27F, 0.31F, 0.38F), edge(0.62F, 0.67F, 0.75F);
    frame("normal", quiet, edge);
    frame("hover", lit, bright);
    frame("pressed", lit, bright);
    frame("focus", godot::Color(0.0F, 0.0F, 0.0F, 0.0F), bright);
    line(lines.skip_note, 0.018F, soft);
}

// The button only: Escape counts only while the button has the focus, so no key skips by accident.
bool ShaderFirstRun::skip_asked() {
    if (skip_ && skip_at_ >= 0 && state_.shaders_done >= static_cast<std::uint64_t>(skip_at_)) skip_->set_pressed(true);
    const bool down = skip_ && console_escape_down(godot::Input::get_singleton()->is_physical_key_pressed(godot::KEY_ESCAPE));
    const bool escaped = down && !escape_was_down_ && skip_->has_focus();
    escape_was_down_ = down;
    if (!skip_ || (!skip_->is_pressed() && !escaped)) return false;
    skip_->set_disabled(true);
    return true;
}

} // namespace eawr::presentation::godot_backend
