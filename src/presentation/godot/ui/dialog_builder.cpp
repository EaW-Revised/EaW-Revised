#include "ui/dialog_builder.hpp"
#include "ui/battle_overlay.hpp"

#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>

#include <algorithm>
#include <cctype>
#include <string_view>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace {

namespace model = presentation::ui;
namespace data = eawr::data::ui;

[[nodiscard]] bool has_style(const data::DialogControl& control, const std::string_view term) {
    return std::any_of(control.style.begin(), control.style.end(),
                       [term](const std::string& written) { return written == term; });
}

[[nodiscard]] bool iequal(const std::string_view left, const std::string_view right) {
    return left.size() == right.size()
        && std::equal(left.begin(), left.end(), right.begin(), [](const char a, const char b) {
               return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
           });
}

[[nodiscard]] std::string kind_of(const data::DialogControl& control) {
    const std::string_view statement = control.statement;
    if (statement == "PUSHBUTTON" || statement == "DEFPUSHBUTTON" || statement == "PUSHBOX") return "button";
    if (statement == "LTEXT" || statement == "RTEXT" || statement == "CTEXT") return "label";
    if (statement == "GROUPBOX") return "group";
    if (statement == "EDITTEXT") return "edit";
    if (statement == "COMBOBOX") return "combo";
    if (statement == "LISTBOX") return "list";
    if (statement != "CONTROL") return {};
    const std::string_view name = control.class_name;
    if (iequal(name, "Button")) {
        for (const std::string_view check : {"BS_AUTOCHECKBOX", "BS_CHECKBOX", "BS_AUTO3STATE", "BS_3STATE"}) {
            if (has_style(control, check)) return "check";
        }
        for (const std::string_view radio : {"BS_AUTORADIOBUTTON", "BS_RADIOBUTTON"}) {
            if (has_style(control, radio)) return "radio";
        }
        return has_style(control, "BS_GROUPBOX") ? "group" : "button";
    }
    if (iequal(name, "msctls_trackbar32")) return "slider";
    if (iequal(name, "msctls_progress32")) return "bar";
    if (iequal(name, "IMEEditBox")) return "edit";
    if (iequal(name, "Static")) return "label";
    return {};
}

[[nodiscard]] String godot_text(const std::string& value) {
    return String::utf8(value.c_str(), static_cast<int64_t>(value.size()));
}

// The frame's left and top thickness on screen, for the UI-L4 margins.
[[nodiscard]] model::FrameBorder frame_border(const model::ThemeModel& theme, const std::string& style) {
    model::FrameBorder border;
    if (const model::ThemeTexture* left = theme.texture(style, "Frame_Left");
        left != nullptr && left->rectangle.width != 0U) {
        border.left = left->rectangle.width * theme.scale_x;
    }
    if (const model::ThemeTexture* top = theme.texture(style, "Frame_Top");
        top != nullptr && top->rectangle.height != 0U) {
        border.top = top->rectangle.height * theme.scale_y;
    }
    return border;
}

} // namespace

BuiltDialog build_dialog(const data::Dialog& dialog, const model::ThemeModel& theme, data::TextLookup* text,
                         const model::Placement placement, const bool retail_combos,
                         std::function<void(std::string_view)> sound) {
    BuiltDialog built;
    const std::string frame_style = theme.variation(dialog, nullptr);
    const model::RcRect size{0, 0, dialog.rect.width, dialog.rect.height};
    built.layout = model::place_dialog(size, placement, theme.space, frame_border(theme, frame_style));
    const model::PixelRect& frame_rect = built.layout.frame;
    built.frame = memnew(EawrUiFrame);
    built.frame->set_name(godot_text(dialog.name));
    built.frame->set_theme_type_variation(godot_text(frame_style));
    built.frame->set_position(Vector2(static_cast<float>(frame_rect.x), static_cast<float>(frame_rect.y)));
    built.frame->set_size(Vector2(static_cast<float>(frame_rect.width), static_cast<float>(frame_rect.height)));
    // UI-L7: wider than 16:9 the stretched screen keeps to the safe area, black beside it.
    if (placement == model::Placement::full_screen_stretched && frame_rect.x > 0.0) {
        auto* sides = memnew(ColorRect);
        sides->set_color(Color(0.0F, 0.0F, 0.0F, 1.0F));
        sides->set_draw_behind_parent(true);
        sides->set_position(Vector2(static_cast<float>(-frame_rect.x), 0.0F));
        sides->set_size(Vector2(static_cast<float>(theme.space.viewport.width), static_cast<float>(theme.space.viewport.height)));
        built.frame->add_child(sides);
    }

    for (const data::DialogControl& control : dialog.controls) {
        BuiltGadget gadget;
        gadget.id = control.id_name;
        gadget.statement = control.statement;
        gadget.class_name = control.class_name;
        gadget.kind = kind_of(control);
        gadget.variation = theme.variation(dialog, &control);
        const model::RcRect rc{control.rect.x, control.rect.y, control.rect.width, control.rect.height};
        gadget.rect = model::place_gadget(built.layout, rc);
        const double authored_height = gadget.rect.height;
        if (gadget.kind == "combo") {
            // A combo's `.rc` height includes its drop-down list; closed, it is
            // as high as its text box texture.
            const model::ThemeTexture* box = theme.texture(gadget.variation, "Combo_Box_Text_Box");
            if (box != nullptr && box->rectangle.height != 0U) {
                gadget.rect.height = box->rectangle.height * theme.scale_y;
            }
        }
        if (control.text && !control.text->empty()) {
            gadget.caption = text != nullptr ? data::to_utf8(text->text(*control.text)) : *control.text;
        }
        const String caption = godot_text(gadget.caption);
        Control* made = nullptr;
        if (gadget.kind == "button") {
            auto* button = memnew(EawrUiButton);
            button->set_text(caption);
            made = button;
        } else if (gadget.kind == "check" || gadget.kind == "radio") {
            auto* check = memnew(EawrUiCheck);
            check->set_text(caption);
            check->set_radio(gadget.kind == "radio");
            check->set_pushlike(has_style(control, "BS_PUSHLIKE"));
            made = check;
        } else if (gadget.kind == "label") {
            auto* label = memnew(EawrUiLabel);
            label->set_text(caption);
            label->set_role(godot_text(std::string(data::to_string(data::font_role(control)))));
            label->set_alignment(control.statement == "RTEXT"   ? HORIZONTAL_ALIGNMENT_RIGHT
                                 : control.statement == "CTEXT" ? HORIZONTAL_ALIGNMENT_CENTER
                                                                : HORIZONTAL_ALIGNMENT_LEFT);
            made = label;
        } else if (gadget.kind == "group") {
            // UI-B2: a group box draws its eight rim pieces and no background, so the dialog shows inside it.
            auto* group = memnew(EawrUiFrame);
            group->set_small(true);
            group->set_rim_only(true);
            made = group;
        } else if (gadget.kind == "edit") {
            auto* edit = memnew(EawrUiEdit);
            edit->set_ime(iequal(control.class_name, "IMEEditBox"));
            made = edit;
        } else if (gadget.kind == "combo") {
            // With `retail_combos` a combo keeps the width its resource rectangle gives it (its text
            // clips, as the retail control's does; the box never grows to its longest item) and its list
            // takes the retail list skin (#3167).
            auto* combo = memnew(EawrUiCombo);
            // UI-COMBO-01: the resource rectangle of a combo includes its list, whether or not the
            // resource also writes WS_VSCROLL (the Remake's campaign staging dialog does not, and its
            // list is still bounded by that height in the original). A rectangle that cannot hold one
            // complete row is a closed box and the list keeps the viewport-bounded fallback.
            combo->set_list_height(static_cast<float>(std::max(0.0, authored_height - gadget.rect.height)));
            if (retail_combos) {
                combo->set_fit_to_longest_item(false);
                combo->set_clip_text(true);
                combo->set_retail_list(true);
            }
            made = combo;
        } else if (gadget.kind == "list") {
            made = memnew(EawrUiList);
        } else if (gadget.kind == "slider") {
            auto* slider = memnew(EawrUiSlider);
            slider->set_max(100.0);
            slider->set_dialog_sound(sound);
            made = slider;
        } else if (gadget.kind == "bar") {
            made = memnew(EawrUiBar);
        }
        gadget.control = made;
        if (made != nullptr) {
            made->set_name(godot_text(control.id_name));
            made->set_theme_type_variation(godot_text(gadget.variation));
            const Vector2 authored_size(static_cast<float>(gadget.rect.width), static_cast<float>(gadget.rect.height));
            // Before set_position: that call makes Godot cache the minimum size, and outside the tree the cache is not
            // renewed, so a check box would keep its taller content height (DTG-6).
            auto* check = Object::cast_to<EawrUiCheck>(made);
            if (check != nullptr) check->set_authored_size(authored_size);
            made->set_position(Vector2(static_cast<float>(gadget.rect.x - frame_rect.x),
                                       static_cast<float>(gadget.rect.y - frame_rect.y)));
            if (check == nullptr) made->set_size(authored_size);
            if (has_style(control, "NOT WS_VISIBLE")) made->set_visible(false);
            if (has_style(control, "WS_DISABLED")) {
                if (auto* button = Object::cast_to<BaseButton>(made)) button->set_disabled(true);
                if (auto* edit = Object::cast_to<LineEdit>(made)) edit->set_editable(false);
            }
            built.frame->add_child(made);
            // WGP-184: common dialog events are fixed names, independent of the
            // command-bar component schema. Only the opting-in screen supplies audio.
            if (sound) {
                const auto connect_sound = [&](const char* signal, const char* event, const int arguments = 0) {
                    auto* relay = memnew(EawrOverlayButton);
                    relay->set_name("dialog_sound");
                    relay->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
                    made->add_child(relay);
                    relay->set_action([made, sound, event] {
                        if (!made->is_visible_in_tree()) return;
                        if (const auto* button = Object::cast_to<BaseButton>(made); button && button->is_disabled()) return;
                        sound(event);
                    });
                    auto callback = callable_mp(relay, &EawrOverlayButton::activate);
                    made->connect(signal, arguments ? callback.unbind(arguments) : callback);
                };
                if (Object::cast_to<BaseButton>(made)) {
                    connect_sound("button_down", "GUI_Common_Dialog_Button_Press");
                    connect_sound("mouse_entered", "GUI_Common_Dialog_Button_Hilight");
                }
                if (gadget.kind == "list" || gadget.kind == "combo")
                    connect_sound("item_selected", "GUI_Common_Dialog_Listbox_Entry_Select", 1);
            }
        }
        built.gadgets.push_back(std::move(gadget));
    }
    return built;
}

} // namespace eawr::presentation::godot_backend
