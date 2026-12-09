#pragma once

// The runtime message and confirm box (MNU-42, docs/ui/menu-screens.md): a modal CanvasLayer that
// builds one of the retail box dialogs through the dialog builder with the retail skin, fills the
// caption, lines and buttons from a MessageBoxRequest and reports the chosen result through the
// `result_chosen` signal. It blocks pointer input to everything under it with the kit's modal
// layer (UI-I1) and the host drops keys while it is visible; Esc gives the request's cancel result.

#include "ui/dialog_builder.hpp"
#include "ui/input_routing.hpp"

#include "eawr/data/ui/dialog_catalog.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/ui/message_box.hpp"
#include "eawr/presentation/ui/theme.hpp"

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/theme.hpp>

#include <memory>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {

// What a box needs from the screen that raises it. The pointers outlive every open box.
struct MessageBoxContext final {
    const data::ui::DialogCatalog* catalog{};
    const presentation::ui::ThemeModel* theme_model{};
    data::ui::TextLookup* text{}; // null shows the keys and literals as written
    godot::Ref<godot::Theme> theme;
    godot::Vector2 viewport_size;
    // #9453: set by a screen that is laid out in the shell's reference canvas. A plain function, called with the box's frame once the box
    // is open and every frame it stays open, so the frame follows the window (uniform letterbox scale, centred). Empty
    // leaves the frame where the dialog's own placement put it (the in-game screens). The modal backdrop behind the
    // frame covers the window either way.
    void (*fit_frame)(godot::Control&){};
};

class EawrMessageBox final : public godot::CanvasLayer {
    GDCLASS(EawrMessageBox, godot::CanvasLayer)

public:
    static constexpr int layer_index = 100;

    EawrMessageBox() = default;

    // Builds the box and adds it under `parent`. A false return leaves it unopened with the reason
    // in failure(); the caller frees it.
    [[nodiscard]] bool open(godot::Node& parent, const MessageBoxContext& context,
                            const presentation::ui::MessageBoxRequest& request);

    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    [[nodiscard]] const presentation::ui::MessageBoxPlan& plan() const noexcept { return plan_; }
    [[nodiscard]] godot::Control* button(const std::string& control) const;
    [[nodiscard]] godot::String line_text(const std::string& control) const;
    [[nodiscard]] godot::Control* modal() const noexcept { return modal_; }
    [[nodiscard]] godot::Control* frame() const noexcept { return built_.frame; }
    void set_scrollable_text(const std::string& text);

    // Chooses a result as a click on its button does: emits `result_chosen`, then frees the box.
    void choose(int64_t result);
    // What the box answered, readable until it is freed at the end of the frame that chose (the front end polls it).
    [[nodiscard]] bool chosen() const noexcept { return chosen_; }
    // choose() also stores the result here, before the box frees itself: a caller that cannot hold a Godot slot
    // (the front end's plain state) takes the answer from its own storage, however its frame order falls. The box
    // shares the storage, so a caller that is torn down while the box is open leaves nothing dangling (#9453).
    void set_result_sink(std::shared_ptr<int64_t> sink) noexcept { result_sink_ = std::move(sink); }
    [[nodiscard]] bool has_result_sink() const noexcept { return result_sink_ != nullptr; }
    [[nodiscard]] int64_t result() const noexcept { return result_; }

    void _input(const godot::Ref<godot::InputEvent>& event) override;
    void _process(double delta) override;

protected:
    static void _bind_methods();

private:
    presentation::ui::MessageBoxPlan plan_;
    BuiltDialog built_;
    EawrUiModalLayer* modal_{};
    std::string failure_;
    bool chosen_{};
    std::shared_ptr<int64_t> result_sink_;
    void (*fit_frame_)(godot::Control&){};
    int64_t result_{};
};

void register_message_box_classes();

} // namespace eawr::presentation::godot_backend
