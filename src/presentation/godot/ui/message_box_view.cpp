#include "ui/message_box_view.hpp"

#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/rich_text_label.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <algorithm>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace {

namespace model = presentation::ui;

[[nodiscard]] String godot_text(const std::string& value) {
    return String::utf8(value.c_str(), static_cast<int64_t>(value.size()));
}

// A key from the text database, or the literal as written.
[[nodiscard]] String resolved(data::ui::TextLookup* text, const std::string& value) {
    if (text == nullptr || value.empty()) return godot_text(value);
    return godot_text(data::ui::to_utf8(text->text(value)));
}

[[nodiscard]] const BuiltGadget* gadget_named(const BuiltDialog& built, const std::string& id) {
    for (const BuiltGadget& gadget : built.gadgets) {
        if (gadget.id == id) return &gadget;
    }
    return nullptr;
}

} // namespace

void EawrMessageBox::_bind_methods() {
    ADD_SIGNAL(MethodInfo("result_chosen", PropertyInfo(Variant::INT, "result")));
}

String EawrMessageBox::line_text(const std::string& control) const {
    const auto* found = gadget_named(built_, control);
    const auto* label = found ? Object::cast_to<EawrUiLabel>(found->control) : nullptr;
    return label ? label->get_text() : String();
}

bool EawrMessageBox::open(Node& parent, const MessageBoxContext& context, const model::MessageBoxRequest& request) {
    plan_ = model::plan_message_box(request);
    if (!plan_.valid()) {
        failure_ = plan_.problem;
        return false;
    }
    if (context.catalog == nullptr || context.theme_model == nullptr) {
        failure_ = "the box has no dialog catalogue or theme";
        return false;
    }
    const data::ui::Dialog* dialog = context.catalog->script.find(plan_.dialog);
    if (dialog == nullptr) {
        failure_ = "dialog " + plan_.dialog + " is not in the catalogue";
        return false;
    }
    built_ = build_dialog(*dialog, *context.theme_model, context.text, model::Placement::centre);

    // The caption and the lines the request carries; a line the request leaves empty is blanked,
    // because the dialog's gadget holds a placeholder.
    const auto set_label = [&](const std::string& id, const std::string& value, const bool literal = false) {
        if (const BuiltGadget* gadget = gadget_named(built_, id)) {
            if (auto* label = Object::cast_to<EawrUiLabel>(gadget->control))
                label->set_text(literal ? godot_text(value) : resolved(context.text, value));
        }
    };
    set_label(plan_.caption_control, plan_.caption);
    for (const std::string_view id : {"IDC_USER_TEXT_STRING_1", "IDC_USER_TEXT_STRING_2", "IDC_USER_TEXT_STRING_3"}) {
        set_label(std::string(id), {});
    }
    for (const auto& [id, value] : plan_.lines) set_label(id, value,
        std::find(plan_.literal_line_controls.begin(), plan_.literal_line_controls.end(), id) != plan_.literal_line_controls.end());

    for (const model::PlannedBoxButton& planned : plan_.buttons) {
        const BuiltGadget* gadget = gadget_named(built_, planned.control);
        auto* button = gadget != nullptr ? Object::cast_to<EawrUiButton>(gadget->control) : nullptr;
        if (button == nullptr) {
            failure_ = "dialog " + plan_.dialog + " has no button " + planned.control;
            return false;
        }
        button->set_text(resolved(context.text, planned.text));
        button->connect("pressed", callable_mp(this, &EawrMessageBox::choose).bind(static_cast<int64_t>(planned.result)));
    }

    set_process_input(true);
    set_layer(layer_index);
    set_name(godot_text(plan_.dialog));
    modal_ = memnew(EawrUiModalLayer);
    modal_->set_position(Vector2());
    modal_->set_size(context.viewport_size);
    modal_->set_theme(context.theme);
    add_child(modal_);
    modal_->add_child(built_.frame);
    parent.add_child(this);
    fit_frame_ = context.fit_frame;
    if (fit_frame_) {
        fit_frame_(*built_.frame);
        set_process(true);
    }
    return true;
}

Control* EawrMessageBox::button(const std::string& control) const {
    const BuiltGadget* gadget = gadget_named(built_, control);
    return gadget != nullptr ? gadget->control : nullptr;
}

void EawrMessageBox::set_scrollable_text(const std::string& text) {
    const auto* first = gadget_named(built_, "IDC_USER_TEXT_STRING_1");
    const auto* left = gadget_named(built_, "IDC_DIALOG_BOX_BUTTON_LEFT");
    if (!left || !left->control) return;
    const auto position = first && first->control ? first->control->get_position()
        : Vector2(built_.frame->get_size().x * 0.05F, built_.frame->get_size().y * 0.28F);
    const auto bottom = left->control->get_position().y;
    auto* content = memnew(RichTextLabel);
    content->set_position(position);
    const float width = first && first->control ? first->control->get_size().x : built_.frame->get_size().x * 0.9F;
    content->set_size(Vector2(width, std::max(0.0F, bottom - position.y)));
    content->set_text(godot_text(text));
    built_.frame->add_child(content);
    const auto style = kit_text_style(first && first->control ? *first->control : *built_.frame, "Global_Default");
    if (style.font.is_valid()) content->add_theme_font_override("normal_font", style.font);
    if (style.size > 0) content->add_theme_font_size_override("normal_font_size", style.size);
    content->add_theme_color_override("default_color", style.top);
    for (const char* id : {"IDC_USER_TEXT_STRING_1", "IDC_USER_TEXT_STRING_2", "IDC_USER_TEXT_STRING_3"})
        if (const auto* gadget = gadget_named(built_, id); gadget && gadget->control) gadget->control->hide();

    // #8854: a long list grows the box instead of scrolling in a few lines. The frame grows downward by what the text
    // lacks, up to a share of the 720-pixel canvas, and the controls below the text (the buttons) move down with it;
    // only a list longer than that maximum scrolls.
    constexpr float max_frame_height = 640.0F;
    constexpr float margin = 8.0F;
    const float room = std::max(0.0F, bottom - position.y);
    const float needed = static_cast<float>(content->get_content_height()) + margin;
    const float frame_height = built_.frame->get_size().y;
    const float extra = std::min(needed - room, std::max(0.0F, max_frame_height - frame_height));
    if (extra <= 0.0F) return;
    built_.frame->set_size(Vector2(built_.frame->get_size().x, frame_height + extra));
    for (const BuiltGadget& gadget : built_.gadgets)
        if (gadget.control != nullptr && gadget.control != content && gadget.control->get_position().y >= bottom - 0.5F)
            gadget.control->set_position(gadget.control->get_position() + Vector2(0.0F, extra));
    content->set_size(Vector2(width, room + extra));
    // The letterbox hook (front end) centres the frame itself every frame; without it keep the box where it was centred.
    if (!fit_frame_) built_.frame->set_position(built_.frame->get_position() - Vector2(0.0F, extra * 0.5F));
}

void EawrMessageBox::choose(const int64_t result) {
    if (chosen_) return;
    chosen_ = true;
    result_ = result;
    if (result_sink_) *result_sink_ = result;
    emit_signal("result_chosen", result);
    queue_free();
}

void EawrMessageBox::_process(double) {
    if (chosen_ || !fit_frame_ || built_.frame == nullptr) return;
    fit_frame_(*built_.frame);
}

void EawrMessageBox::_input(const Ref<InputEvent>& event) {
    if (chosen_ || modal_ == nullptr) return;
    const auto* key = Object::cast_to<InputEventKey>(event.ptr());
    if (key == nullptr || !key->is_pressed() || key->is_echo() || key->get_keycode() != KEY_ESCAPE) return;
    // Esc is the box's whether or not it has a cancel button: it never reaches the world.
    if (Viewport* viewport = get_viewport()) viewport->set_input_as_handled();
    if (const std::optional<int> result = plan_.escape_result()) choose(*result);
}

void register_message_box_classes() { GDREGISTER_CLASS(EawrMessageBox); }

} // namespace eawr::presentation::godot_backend
