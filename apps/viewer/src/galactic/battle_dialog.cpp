#include "battle_dialog.hpp"
#include "galactic_mode_internal.hpp"
#include "settings_store.hpp"
#include "ui/hud_icon_text.hpp"
#include "ui/tactical_hud_internal.hpp"
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/item_list.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/v_scroll_bar.hpp>
#include <godot_cpp/classes/style_box_texture.hpp>
#include <godot_cpp/core/binder_common.hpp>
#include <godot_cpp/classes/atlas_texture.hpp>
#include <godot_cpp/classes/canvas_item_material.hpp>
#include <godot_cpp/classes/polygon2d.hpp>
#include <godot_cpp/classes/text_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <sstream>

using namespace godot;
namespace eawr::presentation::godot_backend {
namespace {
using namespace viewer::galactic;
void scroll_changed(double value, int64_t address, int64_t side) {
    reinterpret_cast<BattleDialog*>(address)->scroll(static_cast<std::size_t>(side), value);
}
void disabled_press_changed(Ref<InputEvent> event, int64_t address, int64_t choice) {
    reinterpret_cast<BattleDialog*>(address)->disabled_press(std::move(event), choice);
}
void veil_button(BaseButton& button, const bool shown) {
    static const NodePath veil_path("join_closed_veil");
    auto* veil = Object::cast_to<ColorRect>(button.get_node_or_null(veil_path));
    if (!veil) {
        veil = memnew(ColorRect);
        veil->set_name("join_closed_veil");
        veil->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        veil->set_color(Color(0.10F, 0.10F, 0.10F, 0.62F));
        button.add_child(veil);
        veil->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    }
    veil->set_visible(shown);
}
std::string phase_name(BattleDialogPhase phase) {
    switch (phase) {
    case BattleDialogPhase::hidden: return "hidden";
    case BattleDialogPhase::choice: return "choice";
    case BattleDialogPhase::progress: return "progress";
    case BattleDialogPhase::summary: return "summary";
    }
    return "hidden";
}
}

BattleDialog::BattleDialog(Control& parent, Style style,
    std::function<bool(std::uint64_t, viewer::galactic::BattleChoice)> choice)
    : style_(std::move(style)), choice_(std::move(choice)) {
    root_ = memnew(Control);
    parent.add_child(root_);
    root_->set_name("CampaignBattleDialog");
    root_->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    // GHUD-S75: the pending choice owns the foreground, including a fleet
    // drag preview (the drag receiver uses absolute Z 100).
    root_->set_z_as_relative(false);
    root_->set_z_index(110);
    root_->set_mouse_filter(Control::MOUSE_FILTER_STOP);
    advisor_ = memnew(Label); root_->add_child(advisor_);
    advisor_->set_z_index(1);
    advisor_->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    advisor_->add_theme_color_override("font_color", Color(1, 24.0F / 255, 39.0F / 255)); // WAR-64
    root_->hide();
}
BattleDialog::~BattleDialog() {
    // The owning State tears down before its parent node.
    if (root_) memdelete(root_);
}
bool BattleDialog::visible() const {
    return view_.phase != viewer::galactic::BattleDialogPhase::hidden
        && !viewer::galactic::battle_join_prompt_dismissed(view_, dismissed_conflict_);
}
bool BattleDialog::blocks_world(Vector2 point) const {
    if (!visible() || !root_->is_visible_in_tree()) return false;
    if (view_.phase != viewer::galactic::BattleDialogPhase::choice) return true;
    if (!pending_) return false;
    const auto local = point - root_->get_global_position();
    // The "Spectate" button hangs under the shell (no shell art), so it blocks the world on its own rectangle.
    for (const auto& gadget : pending_->gadgets)
        if ((gadget.id == "stay_out" || gadget.id == "pending_retreat") && gadget.control && gadget.control->is_visible()
            && Rect2(gadget.control->get_position(), gadget.control->get_size()).has_point(local)) return true;
    return pending_->surface && pending_->surface->hit(local.x, local.y);
}
std::vector<BuiltGadget>& BattleDialog::gadgets() { return pending_ ? pending_->gadgets : dialog_->gadgets; }
const std::vector<BuiltGadget>& BattleDialog::gadgets() const { return pending_ ? pending_->gadgets : dialog_->gadgets; }
void BattleDialog::restart() {
    hover_ = {}; drawn_.reset();
    view_ = {};
    submitted_ = false; scroll_ = {}; listed_at_ = -1; dismissed_conflict_ = 0;
    pressed_refusal_ = viewer::galactic::BattleClickRefusal::none;
    root_->hide();
}
void BattleDialog::present(viewer::galactic::BattleDialogView view) {
    // DEV-43: a solo prompt's Retreat button follows the local tweak; changing it in Options shows on the next frame.
    if (!view.pending_multiplayer) {
        const auto* saved = ActiveSettings::get();
        view.solo_pending_retreat = saved ? saved->gameplay.pending_retreat_button : eawr::campaign::pending_retreat_default_on;
    }
    viewer::galactic::keep_land_prompt(view, view_);
    if (view == view_ && size_ == root_->get_size()) return;
    summary_rows_dirty_ = true;
    const bool changed = view.conflict != view_.conflict || view.phase != view_.phase || view.single_button != view_.single_button
        || view.land_prompt != view_.land_prompt || view.join != view_.join || view.join_waiting != view_.join_waiting || view.passive != view_.passive;
    if (changed) { submitted_ = false; scroll_ = {}; listed_at_ = -1; pressed_refusal_ = viewer::galactic::BattleClickRefusal::none; }
    if (view.choice_ready && (view.response_revision != view_.response_revision
        || (!view_.choice_ready && view.choice_ready) || view.refusal != view_.refusal)) submitted_ = false;
    if (viewer::galactic::battle_join_latch_clears(view_, view)) submitted_ = false;
    viewer::galactic::refresh_drawn_forecast(drawn_, view_, view);
    if (changed) hover_ = {};
    view_ = std::move(view);
    // A dead press explains itself until the view changes; a button that works again clears its transient reason.
    if ((view_.land_prompt || view_.fight_refusal == viewer::galactic::BattleClickRefusal::none) && view_.auto_refusal == viewer::galactic::BattleClickRefusal::none
        && pressed_refusal_ != viewer::galactic::BattleClickRefusal::already_sent) pressed_refusal_ = viewer::galactic::BattleClickRefusal::none;
    show_notice();
    advisor_->set_position(Vector2(16, 4));
    advisor_->set_size(Vector2(root_->get_size().x - 32, 30));
    root_->set_visible(visible() && (view_.phase != viewer::galactic::BattleDialogPhase::choice
        || (view_.pending_visible && !(submitted_ && !view_.pending_multiplayer))));
    root_->set_mouse_filter(view_.phase == viewer::galactic::BattleDialogPhase::choice ? Control::MOUSE_FILTER_IGNORE : Control::MOUSE_FILTER_STOP);
    if (!visible()) return;
    if (changed || (!dialog_ && !pending_) || size_ != root_->get_size()) rebuild();
    refresh();
}
// #8802: the advisor line of the prompt: the authored advisor lines, the session's refusal, then the sentence for a button
// that does nothing (standing while it stays dead, or the reason of the last dead press).
void BattleDialog::show_notice() {
    using namespace viewer::galactic;
    std::string advisor_text;
    const auto append = [&](std::string_view line) {
        if (line.empty()) return;
        if (!advisor_text.empty()) advisor_text += '\n';
        advisor_text += line;
    };
    for (const auto& line : view_.advisor) append(line);
    append(view_.refusal);
    if (view_.forecast_changed) {
        const auto key = campaign::forecast_changed;
        const auto message = style_.forecast_text ? style_.forecast_text("changed") : std::string{};
        append(message.empty() || message == key.key ? key.english : std::string_view(message));
    }
    advisor_->set_clip_text(view_.forecast_changed);
    advisor_->set_text_overrun_behavior(view_.forecast_changed ? TextServer::OVERRUN_TRIM_ELLIPSIS : TextServer::OVERRUN_NO_TRIMMING);
    if (view_.phase == BattleDialogPhase::choice) {
        const auto standing = battle_prompt_notice_key(view_);
        const auto key = !standing.empty() ? standing : battle_refusal_text_key(pressed_refusal_);
        if (!key.empty() && style_.text) append(style_.text(key));
    }
    advisor_->set_text(String::utf8(advisor_text.c_str()));
}
void BattleDialog::service_layout(double delta, bool menu_open) {
    if (!visible()) return;
    // GUI picking uses sibling order. Later fleet publications add controls
    // after the dialog; keep its choices in front for input as well as art.
    if (auto* parent = root_->get_parent(); parent && root_->get_index() + 1 != parent->get_child_count())
        parent->move_child(root_, parent->get_child_count() - 1);
    if (size_ != root_->get_size()) {
        advisor_->set_size(Vector2(root_->get_size().x - 32, 30));
        rebuild(); refresh();
    }
    service_forecast(delta, menu_open);
}
void BattleDialog::caption(BuiltGadget& gadget, std::string_view value) {
    const String text = String::utf8(value.data(), static_cast<int64_t>(value.size()));
    if (auto* label = Object::cast_to<EawrHudText>(gadget.control)) {
        label->set_text(text); label->set_meta("battle_caption", text);
        const Vector2 anchor = label->get_meta("battle_text_anchor");
        const auto alignment = label->get_horizontal_alignment();
        const float width = label->get_minimum_size().x;
        const float shift = alignment == HORIZONTAL_ALIGNMENT_LEFT ? 0.0F
            : alignment == HORIZONTAL_ALIGNMENT_RIGHT ? width : width * 0.5F;
        label->set_size(Vector2(width, label->get_size().y));
        label->set_position(anchor - Vector2(shift, label->get_size().y * 0.5F));
    }
    if (auto* label = Object::cast_to<EawrUiLabel>(gadget.control)) {
        label->set_text(text); label->set_meta("battle_caption", text);
        if (pending_ && gadget.rect.width == 0) {
            const auto font = label->get_theme_font("Global_Default");
            const auto pixels = label->get_theme_font_size("Global_Default");
            const auto extent = font->get_string_size(text, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels);
            label->set_position(Vector2(static_cast<float>(gadget.rect.x) - extent.x / 2, static_cast<float>(gadget.rect.y)));
            label->set_size(extent);
        }
    }
    if (auto* button = Object::cast_to<EawrUiButton>(gadget.control)) {
        button->set_text(text); button->set_meta("battle_caption",text);
    }
}
void BattleDialog::activate(viewer::galactic::BattleChoice choice, bool pointer_choice) {
    using namespace viewer::galactic;
    const bool bystander_choice = choice == BattleChoice::stay_out;
    const bool join_choice = choice == BattleChoice::join_first || choice == BattleChoice::join_second || bystander_choice;
    // A passive prompt (#8353) is view only and never involved: it answers nothing.
    const bool allowed = (join_choice && battle_join_enabled(view_, submitted_, choice)) || (view_.involved && !view_.passive && !join_choice && ((view_.phase == BattleDialogPhase::choice && view_.choice_ready &&
        ((choice == BattleChoice::fight && view_.fight_allowed && view_.tactical_available) ||
         (choice == BattleChoice::auto_resolve && view_.auto_allowed) ||
         (choice == BattleChoice::retreat && pending_retreat_enabled(view_, submitted_)))) ||
        (view_.phase == BattleDialogPhase::progress && choice == BattleChoice::retreat && view_.retreat_allowed) ||
        (view_.phase == BattleDialogPhase::summary && (choice == BattleChoice::continue_galaxy
            || (choice == BattleChoice::invade && !view_.auto_resolved && view_.won && view_.invasion_fleet && view_.invasion_planet)))));
    if (!allowed || submitted_ || (!dialog_ && !pending_)) {
        // #8802: a dead press on the prompt says why, and the vote trace logs it.
        const bool timed_out = join_choice && view_.join && view_.join_closed && !bystander_choice;
        const auto reason = join_choice ? (view_.join ? (timed_out ? BattleClickRefusal::timeout_passed
                                                                   : submitted_ ? BattleClickRefusal::already_sent : BattleClickRefusal::unavailable)
                                                       : BattleClickRefusal::none)
                                        : battle_press_refusal(view_, choice, submitted_);
        if (reason != BattleClickRefusal::none) {
            pressed_refusal_ = reason;
            ++dead_presses_;
            show_notice();
            if (refused_) refused_(view_.conflict, choice, reason == BattleClickRefusal::already_sent);
        }
        return;
    }
    ++choices_;
    for (auto& gadget : gadgets()) if (auto* button = Object::cast_to<BaseButton>(gadget.control))
        if (gadget.id != "IDC_ADVANCED_RESOLVE_INFO") button->set_disabled(true);
    // Copy identity before dispatch; the owner can immediately publish a new view.
    const auto id = view_.conflict;
    const bool pending_choice = view_.phase == BattleDialogPhase::choice;
    const bool single_player = !view_.pending_multiplayer;
    const bool single_button = view_.single_button;
    const auto dispatch = choice_;
    if (!dispatch_battle_choice(submitted_, id, choice, dispatch)) refresh();
    else if (pending_choice) {
        if (pointer_choice && style_.pending_click_sound)
            style_.pending_click_sound(single_button, choice == BattleChoice::fight || choice == BattleChoice::join_first
                || bystander_choice);
        if (single_player && view_.conflict == id && view_.phase == BattleDialogPhase::choice) root_->hide();
        // #10375: "Stay out" closes the prompt for the rest of this battle.
        if (bystander_choice && view_.join && view_.conflict == id) { dismissed_conflict_ = id; root_->hide(); }
    }
}
void BattleDialog::disabled_press(Ref<InputEvent> event, int64_t choice) {
    using namespace viewer::galactic;
    Ref<InputEventMouseButton> mouse = event;
    if (mouse.is_null() || !mouse->is_pressed() || mouse->get_button_index() != MOUSE_BUTTON_LEFT) return;
    const auto first = static_cast<BattleChoice>(choice);
    const bool bystander = first == BattleChoice::stay_out;
    const auto wanted = bystander ? first
        : view_.join ? (first == BattleChoice::fight ? BattleChoice::join_first : BattleChoice::join_second) : first;
    const std::string_view id = bystander ? "stay_out" : first == BattleChoice::fight ? "fight" : "auto";
    for (auto& gadget : gadgets()) {
        if (gadget.id != id) continue;
        // An enabled button emits `pressed` itself and reaches activate() through its relay.
        if (auto* button = Object::cast_to<BaseButton>(gadget.control); button && button->is_disabled()) activate(wanted, true);
        return;
    }
}
void BattleDialog::toggle_advanced() {
    advanced_ = !advanced_; listed_at_ = -1;
    rebuild(); refresh(); // WAR-66: switching creates the other resource.
}
void BattleDialog::scroll(std::size_t side, double value) {
    if (side >= 2) return;
    const auto next = static_cast<std::size_t>(std::max(0.0, value));
    if (scroll_[side] == next) return;
    scroll_[side] = next; summary_rows_dirty_ = true;
    refresh();
}
void BattleDialog::rebuild() {
    summary_rows_dirty_ = true;
    forecast_button_ = nullptr;
    forecast_panel_ = nullptr; // owned by the outgoing pending frame
    graph_state_.clear(); // the graph controls are rebuilt
    using namespace viewer::galactic;
    if (dialog_ && dialog_->frame) {
        dialog_->frame->hide(); dialog_->frame->queue_free();
    }
    if (pending_ && pending_->frame) { pending_->frame->hide(); pending_->frame->queue_free(); }
    // A rebuild can run inside this relay's callback; leave its function alive
    // until deferred deletion instead of destroying the executing closure.
    for (auto* relay : relays_) relay->queue_free();

    relays_.clear(); dialog_.reset(); pending_.reset(); hero_counts_ = {}; unit_counts_ = {}; size_ = root_->get_size();
    if (view_.phase == BattleDialogPhase::choice) {
        const auto build = [&](bool single) {
            return style_.pending ? style_.pending(size_, single, view_.passive, view_.join && !view_.join_waiting, view_.land_prompt) : BuiltPendingBattleHud{};
        };
        // #14112: a land prompt has one choice of its own, so it takes the shell with one button; a mod without a usable one
        // shows the ordinary shell's Auto-Resolve.
        auto built = build(view_.single_button || view_.land_prompt);
        if (view_.land_prompt) {
            const std::string_view needed = view_.passive ? "pending_title" : "auto";
            if (std::none_of(built.gadgets.begin(), built.gadgets.end(), [&](const auto& gadget) { return gadget.id == needed; })) {
                if (built.frame) memdelete(built.frame);
                built = build(false);
            }
        }
        if (!built.frame) return;
        pending_ = std::move(built); root_->add_child(pending_->frame);
        // "Call off the attack" is longer than the captions the shell's buttons are made for: its button grows about its centre.
        if (view_.land_prompt) for (auto& gadget : pending_->gadgets) {
            auto* button = gadget.id == "pending_retreat" ? Object::cast_to<EawrHudButton>(gadget.control) : nullptr;
            if (!button) continue;
            const Vector2 size = button->get_size();
            const float width = std::max(size.x, std::ceil(button->kit_text_width()));
            const float shift = (width - size.x) / 2;
            button->set_position(button->get_position() - Vector2(shift, 0));
            button->set_size(Vector2(width, size.y));
            button->set_hit_rect({{}, button->get_size()});
            gadget.rect.x -= shift; gadget.rect.width = width;
        }
    } else {
        const auto resource = view_.phase == BattleDialogPhase::summary ? "IDD_BATTLE_END_DIALOG"
            : advanced_ ? "IDD_AUTO_RESOLVE_DIALOG" : "IDD_AUTO_RESOLVE_DIALOG_LITE";
        auto built = style_.dialog(resource, size_);
        if (!built.frame) return;
        dialog_ = std::move(built); root_->add_child(dialog_->frame);
    }
    listed_at_ = -1; // WAR-122: newly created bars/lists sample even at unchanged logical time.
    ++rebuilds_;

    if (view_.phase == BattleDialogPhase::summary) {
        // WGP-34: the original's campaign summary draws no efficiency percentages (retail GC summaries, 2026-12-09:
        // a won, a lost and an auto-resolved battle show title, location, battle time and the two loss panes only).
        if (!view_.picture.empty()) {
            auto* picture = memnew(TextureRect); dialog_->frame->add_child(picture);
            picture->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            picture->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
            picture->set_stretch_mode(TextureRect::STRETCH_KEEP_ASPECT_CENTERED);
            const Vector2 area = dialog_->frame->get_size();
            picture->set_position(Vector2(area.x * .78F, area.y * .02F));
            picture->set_size(Vector2(area.x * .15F, area.y * .17F));
            picture->set_texture(style_.texture(view_.picture));
        }
    }
    auto action = [&](BuiltGadget& gadget, std::function<void()> callback) {
        auto* button = Object::cast_to<BaseButton>(gadget.control);
        if (!button) return;
        auto* relay = memnew(EawrOverlayButton); root_->add_child(relay); relay->hide();
        relay->set_action(std::move(callback)); relays_.push_back(relay);
        button->connect("pressed", callable_mp(relay, &EawrOverlayButton::activate));
    };
    for (auto& gadget : gadgets()) {
        if (gadget.class_name == "PETROGLYPH_DIALOG_IMAGE") {
            auto* image = memnew(TextureRect);
            image->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
            // WBF-45b: the results screen's images fill their authored rectangles.
            if (view_.phase != BattleDialogPhase::summary)
                image->set_stretch_mode(TextureRect::STRETCH_KEEP_ASPECT_CENTERED);
            else if (gadget.id == "IDC_RIGHT_ARROW1" || gadget.id == "IDC_RIGHT_ARROW2")
                image->set_texture(style_.texture("i_tree_arrow_right.tga"));
            image->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            image->set_position(Vector2(static_cast<float>(gadget.rect.x), static_cast<float>(gadget.rect.y))
                - dialog_->frame->get_position());
            image->set_size(Vector2(static_cast<float>(gadget.rect.width), static_cast<float>(gadget.rect.height)));
            dialog_->frame->add_child(image); gadget.control = image;
            for (std::size_t side = 0; side < 2; ++side) for (std::size_t index = 0; index < 5; ++index) {
                const auto prefix = side == 0 ? "IDC_YOUR_HERO" : "IDC_ENEMY_HERO";
                if (gadget.id != prefix + std::to_string(index)) continue;
                // WGP-116: the authored hero image has no separate count
                // gadget. Keep its caption within that image's rectangle.
                auto* count = memnew(EawrUiLabel); image->add_child(count);
                count->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
                count->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
                hero_counts_[side][index] = count;
            }
            // WGP-84: a unit row's count is its icon's caption, as for a hero; the row's name gadget holds the display name.
            for (std::size_t side = 0; side < 2; ++side) for (std::size_t index = 0; index < 12; ++index) {
                const auto prefix = side == 0 ? "IDC_YOUR_UNIT" : "IDC_ENEMY_UNIT";
                if (gadget.id != prefix + std::to_string(index)) continue;
                auto* count = memnew(EawrUiLabel); image->add_child(count);
                count->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
                count->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
                unit_counts_[side][index] = count;
            }
        }
        if (!gadget.control) continue;
        if (gadget.id == "IDC_ADVANCED_RESOLVE_INFO") {
            auto* check = Object::cast_to<BaseButton>(gadget.control);
            if (check) check->set_pressed_no_signal(advanced_);
            action(gadget, [this] { toggle_advanced(); });
        } else if (gadget.id == "IDC_LAND_INVADE_BUTTON") action(gadget, [this] { activate(BattleChoice::invade); });
        else if (gadget.id == "IDC_WITHDRAW_BUTTON" || gadget.id == "retreat" || gadget.id == "pending_retreat")
            action(gadget, [this] { activate(BattleChoice::retreat); });
        else if (gadget.id == "IDC_CONTINUE_BUTTON") {
            caption(gadget, style_.text("TEXT_BUTTON_RETURN_TO_GALACTIC"));
            action(gadget, [this] { activate(BattleChoice::continue_galaxy); });
        } else if (gadget.id == "fight" || gadget.id == "auto") {
            if (gadget.id == "auto") forecast_button_ = Object::cast_to<BaseButton>(gadget.control);
            const auto choice = gadget.id == "fight" ? BattleChoice::fight : BattleChoice::auto_resolve;
            action(gadget, [this, choice] {
                activate(view_.join ? (choice == BattleChoice::fight ? BattleChoice::join_first : BattleChoice::join_second) : choice, true);
            });
            // #8802: Godot swallows a click on a disabled button; listen to it so the press is logged and explained.
            gadget.control->connect("gui_input", callable_mp_static(&disabled_press_changed)
                .bind(reinterpret_cast<int64_t>(this), static_cast<int64_t>(choice)));
        }
        else if (gadget.id == "stay_out") {
            action(gadget, [this] { activate(BattleChoice::stay_out, true); });
            gadget.control->connect("gui_input", callable_mp_static(&disabled_press_changed)
                .bind(reinterpret_cast<int64_t>(this), static_cast<int64_t>(BattleChoice::stay_out)));
        }
        else if (gadget.id == "IDC_YOUR_SCROLLBAR" || gadget.id == "IDC_ENEMY_SCROLLBAR") {
            const std::size_t side = gadget.id == "IDC_YOUR_SCROLLBAR" ? 0 : 1;
            const auto position = gadget.control->get_position(); const auto size = gadget.control->get_size();
            gadget.control->queue_free();
            auto* bar = memnew(VScrollBar); dialog_->frame->add_child(bar); gadget.control = bar;
            bar->set_theme_type_variation(String(gadget.variation.c_str()));
            for (const auto& [name, slot] : {std::pair{"decrement", "Scroll_Up_Button"},
                std::pair{"decrement_highlight", "Scroll_Up_Button_Mouse_Over"},
                std::pair{"decrement_pressed", "Scroll_Up_Button_Pressed"},
                std::pair{"increment", "Scroll_Down_Button"},
                std::pair{"increment_highlight", "Scroll_Down_Button_Mouse_Over"},
                std::pair{"increment_pressed", "Scroll_Down_Button_Pressed"}})
                bar->add_theme_icon_override(name, bar->get_theme_icon(slot, String(gadget.variation.c_str())));
            for (const auto& [name, slot] : {std::pair{"scroll", "Scroll_Middle"},
                std::pair{"scroll_focus", "Scroll_Middle"}, std::pair{"grabber", "Scroll_Tab"},
                std::pair{"grabber_highlight", "Scroll_Tab"}, std::pair{"grabber_pressed", "Scroll_Tab"}}) {
                Ref<StyleBoxTexture> skin; skin.instantiate();
                skin->set_texture(bar->get_theme_icon(slot, String(gadget.variation.c_str())));
                bar->add_theme_stylebox_override(name, skin);
            }
            bar->set_position(position); bar->set_size(size); bar->set_step(1);
            bar->set_max(static_cast<double>(presentation::ui::loss_scroll_max(view_.results.losses[side].size())));
            bar->set_page(0);
            bar->connect("value_changed", callable_mp_static(&scroll_changed)
                .bind(reinterpret_cast<int64_t>(this), static_cast<int64_t>(side)));
            bar->set_visible(presentation::ui::loss_scroll_max(view_.results.losses[side].size()) != 0);
        }
    }
}
void BattleDialog::refresh() {
    using namespace viewer::galactic;
    if (!dialog_ && !pending_) return;
    if (view_.phase == BattleDialogPhase::summary) {
        if (!summary_rows_dirty_) return;
        ++summary_refreshes_;
    }
    const bool relist = listed_at_ < 0 || view_.elapsed_seconds < listed_at_ || view_.elapsed_seconds - listed_at_ >= 1.0;
    for (auto& gadget : gadgets()) {
        auto* control = gadget.control;
        if (!control) continue;
        const auto& id = gadget.id;
        if (id == "IDC_CLOSE_BUTTON" || id == "IDC_SAVE_REPLAY_BUTTON"
            || id == "IDC_COUNTDOWN_TIMER") { control->hide(); continue; }
        if (id == "IDC_STATIC_BOUNTY") {
            const bool shown=view_.phase == BattleDialogPhase::summary && campaign_bounty_visible(view_.bounty);
            control->set_visible(shown); caption(gadget,shown ? view_.bounty->caption : ""); continue;
        }
        if (id == "IDC_LAND_INVADE_BUTTON") control->set_visible(!view_.auto_resolved && view_.won && view_.invasion_fleet && view_.invasion_planet);
        if (id == "IDC_WITHDRAW_BUTTON" || id == "retreat") control->set_visible(view_.involved);
        if (id == "pending_retreat") {
            control->set_visible(pending_retreat_visible(view_));
            if (auto* button = Object::cast_to<EawrHudButton>(control)) {
                button->set_special_disabled(!pending_retreat_enabled(view_, submitted_));
                button->set_tooltip_text(String::utf8(pending_retreat_tooltip(view_, style_.text).c_str()));
            }
            continue;
        }
        if (id == "stay_out_caption") {
            control->set_visible(view_.join && !view_.join_waiting);
            caption(gadget, battle_stay_out_caption(style_.text));
            control->set_modulate(battle_join_enabled(view_, submitted_, BattleChoice::stay_out)
                ? Color(1, 1, 1, 1) : Color(0.55F, 0.55F, 0.55F, 1.0F));
            continue;
        }
        if (id == "stay_out") {
            control->set_visible(view_.join && !view_.join_waiting);
            if (auto* button = Object::cast_to<EawrHudButton>(control)) {
                button->set_special_disabled(!battle_join_enabled(view_, submitted_, BattleChoice::stay_out));
                const String caption = String::utf8(battle_stay_out_caption(style_.text).c_str());
                button->set_kit_text(caption);
                button->set_meta("battle_caption", caption);
                button->set_tooltip_text(String::utf8(battle_stay_out_tooltip(style_.text).c_str()));
                // The shell's button art has no disabled state of its own: the join buttons' dark veil.
                if (!button->has_kit_face()) veil_button(*button, !battle_join_enabled(view_, submitted_, BattleChoice::stay_out));
            }
            continue;
        }
        if (id == "fight" || id == "fight_caption") control->show();
        if (id == "auto" || id == "auto_caption") control->set_visible(!view_.single_button);
        if (view_.join && (id == "fight" || id == "auto")) {
            // D11: the two buttons of the pending shell join the player team (left) or the other side (right).
            const String join_text = String::utf8(battle_join_caption(view_, id == "fight" ? 0U : 1U, style_.text).c_str());
            control->set_meta("battle_caption", join_text);
        }
        if (view_.join_waiting && (id == "fight" || id == "auto" || id == "fight_caption" || id == "auto_caption")) {
            control->hide(); continue; // #8821: nothing to choose while the other seats choose
        }
        if (view_.join && (id == "fight_caption" || id == "auto_caption")) {
            caption(gadget, battle_join_caption(view_, id == "fight_caption" ? 0U : 1U, style_.text));
            // #9966: after the timeout the join captions are greyed with their buttons.
            control->set_modulate(view_.join_closed ? Color(0.55F, 0.55F, 0.55F, 1.0F) : Color(1, 1, 1, 1));
        }
        if (auto* button = Object::cast_to<BaseButton>(control)) {
            if (view_.join && (id == "fight" || id == "auto")) {
                const bool off = !battle_join_enabled(view_, submitted_, id == "fight" ? BattleChoice::join_first : BattleChoice::join_second);
                // #9966: the shell's own disabled art (the same one the third button and the retreat button use), no hover.
                if (auto* hud_button = Object::cast_to<EawrHudButton>(button)) hud_button->set_special_disabled(off);
                else button->set_disabled(off);
                // The shell authors no disabled art for these two buttons, so a timed-out prompt greys them with a dark veil
                // (never over the hit rect's input: the veil ignores the pointer, and a disabled button shows no hover).
                veil_button(*button, view_.join_closed && off);
            }
            else if (id == "fight") button->set_disabled(submitted_ || !view_.choice_ready || !view_.fight_allowed || !view_.tactical_available);
            if (id == "auto" && !view_.join) button->set_disabled(!battle_auto_enabled(view_, submitted_));
            if (id == "retreat" || id == "IDC_WITHDRAW_BUTTON")
                button->set_disabled(submitted_ || !view_.retreat_allowed);
        }
        if (relist && (id == "IDC_AUTO_RESOLVE_PROGRESS_DEFENDER" || id == "IDC_AUTO_RESOLVE_PROGRESS_INVADER")) {
            if (auto* bar = Object::cast_to<Range>(control)) {
                bar->set_min(0); bar->set_max(1); bar->set_step(0);
                bar->set_value(auto_resolve_progress(view_.elapsed_seconds, view_.display_seconds));
            }
        }
        if (id == "IDC_DEFENDING_FORCES_LIST" || id == "IDC_INVADING_FORCES_LIST") {
            const std::size_t side = id == "IDC_DEFENDING_FORCES_LIST" ? 0 : 1;
            if (relist) if (auto* list = Object::cast_to<ItemList>(control)) {
                list->clear();
                if (view_.involved) for (const auto& name : view_.sides[side].combatants) {
                    const auto index = list->add_item(String(name.c_str()));
                    const auto& colour = view_.sides[side].resolved_colour();
                    list->set_item_custom_fg_color(index, Color(colour[0], colour[1], colour[2]));
                }
            }
        }
        if (id == "graph_left" || id == "graph_right") {
            // WGUI-176: left = the local side, right = its opponent. sides are {defender, invader}.
            const std::size_t local_side = view_.local_invader ? 1U : 0U;
            // A joining seat has no side of its own: left = the player team, right = the other side.
            const auto& side = view_.join ? view_.join_sides[id == "graph_left" ? 0U : 1U]
                : view_.sides[id == "graph_left" ? local_side : 1U - local_side];
            // Only a changed graph state is applied again (no per-refresh string, texture and layout work).
            const auto graph_size = control->get_size();
            const std::string graph_key = std::to_string(view_.involved || view_.join || view_.passive) + '|' + std::to_string(side.units) + '|' + side.best_icon
                + '|' + std::to_string(side.resolved_colour()[0]) + ',' + std::to_string(side.resolved_colour()[1]) + ',' + std::to_string(side.resolved_colour()[2])
                + '|' + std::to_string(graph_size.x) + 'x' + std::to_string(graph_size.y);
            if (auto& applied = graph_state_[id]; applied == graph_key) continue;
            else applied = graph_key;
            const PackedStringArray stacks = control->get_meta("graph_stacks", PackedStringArray());
            const bool shown = (view_.involved || view_.join || view_.passive) && side.units > 0 && !stacks.is_empty();
            control->set_visible(shown);
            if (!shown) continue;
            const float scale = control->get_meta("graph_scale", 1.0F);
            const float icon_scale = control->get_meta("graph_icon_scale", 1.0F);
            const float layer = control->get_meta("graph_layer", 0.0F);
            const auto index = stack_texture_index(side.units, static_cast<std::size_t>(stacks.size()));
            auto* stack = control->get_child_count() > 1 ? Object::cast_to<TextureRect>(control->get_child(0)) : nullptr;
            auto* ship = control->get_child_count() > 1 ? Object::cast_to<TextureRect>(control->get_child(1)) : nullptr;
            if (!stack || !ship) continue;
            const auto stack_texture = style_.texture(std::string(stacks[static_cast<int64_t>(index)].utf8().get_data()));
            stack->set_texture(stack_texture);
            const Vector2 stack_size = stack_texture.is_valid() ? stack_texture->get_size() * scale : Vector2{};
            const Vector2 centre = control->get_size() * 0.5F;
            stack->set_size(stack_size); stack->set_position(centre - stack_size * 0.5F);
            // The side's faction colour tints the stack; the ship stays natural colour.
            stack->set_self_modulate(Color(side.resolved_colour()[0], side.resolved_colour()[1], side.resolved_colour()[2]));
            const auto ship_texture = side.best_icon.empty() ? Ref<Texture2D>{} : style_.texture(side.best_icon);
            ship->set_texture(ship_texture);
            ship->set_visible(ship_texture.is_valid());
            if (ship_texture.is_valid()) {
                const Vector2 ship_size = ship_texture->get_size() * icon_scale * scale;
                // Each stack layer lifts the ship by Offset X, as on the galaxy stack icons.
                ship->set_size(ship_size);
                ship->set_position(centre - ship_size * 0.5F - Vector2(0, layer * static_cast<float>(index) * scale));
            }
            continue;
        }
        if (id == "IDC_STATIC_MEDIUM") caption(gadget, view_.involved ? view_.planet : "");
        if (id == "pending_title") caption(gadget, viewer::galactic::pending_battle_title(view_, style_.text));
        if (view_.phase == BattleDialogPhase::progress && id == "IDC_STATIC") {
            // Built captions already passed through the mounted text database.
            const std::size_t side = gadget.caption == style_.text("TEXT_DEFENDING_FORCES") ? 0 : 1;
            caption(gadget, view_.involved ? view_.sides[side].name : "");
            const auto& colour = view_.sides[side].colour;
            control->add_theme_color_override("L_Text_top", Color(colour[0], colour[1], colour[2]));
            control->add_theme_color_override("L_Text_bottom", Color(colour[0], colour[1], colour[2]));
        }
        if (auto* image = Object::cast_to<TextureRect>(control)) {
            std::string texture;
            if (id == "IDC_DEFENDER_ICON" && view_.involved) texture = view_.sides[0].icon;
            if (id == "IDC_INVADER_ICON" && view_.involved) texture = view_.sides[1].icon;
            // WAR-66: the full resource's misspelled invader slot stays blank.
            if (id == "IDC_INVADERL_ICON") texture.clear();
            for (std::size_t side = 0; side < 2; ++side) {
                const std::string prefix = side == 0 ? "IDC_YOUR_" : "IDC_ENEMY_";
                for (std::size_t index = 0; index < 12; ++index) {
                    if (id != prefix + "UNIT" + std::to_string(index)) continue;
                    const auto& losses = view_.results.losses[side];
                    const auto row = index + scroll_[side];
                    if (row < losses.size()) texture = losses[row].type;
                    if (view_.phase == BattleDialogPhase::summary) {
                        const auto count = row < losses.size() ? campaign_loss_count(losses[row].count) : std::string{};
                        if (unit_counts_[side][index]) unit_counts_[side][index]->set_text(String(count.c_str()));
                        control->set_meta("battle_caption", String(count.c_str()));
                    }
                }
                for (std::size_t index = 0; index < 5; ++index)
                    if (id == prefix + "HERO" + std::to_string(index)) {
                        const auto& heroes = view_.results.heroes[side];
                        if (view_.phase == BattleDialogPhase::summary) {
                            const auto count = index < heroes.size() ? campaign_loss_count(heroes[index].count) : std::string{};
                            if (hero_counts_[side][index]) hero_counts_[side][index]->set_text(String(count.c_str()));
                            control->set_meta("battle_caption", String(count.c_str()));
                        }
                        if (index < heroes.size()) texture = heroes[index].type;
                    }
            }
            image->set_texture(texture.empty() ? Ref<Texture2D>{} : style_.texture(texture));
            image->set_visible(!texture.empty());
            if (id == "IDC_DEFENDER_ICON" || id == "IDC_INVADER_ICON") {
                const auto& colour = view_.sides[id == "IDC_DEFENDER_ICON" ? 0 : 1].resolved_colour();
                image->set_modulate(Color(colour[0], colour[1], colour[2]));
            }
        }
        if (view_.phase == BattleDialogPhase::summary) {
            if (id == "IDC_CONTINUE_BUTTON") caption(gadget,style_.text("TEXT_BUTTON_RETURN_TO_GALACTIC"));
            if (id == "IDC_TITLE_STATIC") caption(gadget, style_.text(view_.won ? "TEXT_WIN_BATTLE" : "TEXT_LOST_BATTLE"));
            if (id == "IDC_TIME_STATIC") caption(gadget, style_.text("TEXT_BATTLE_TIME") + " "
                + presentation::ui::battle_time_text(view_.results.elapsed_milliseconds));
            if (id == "IDC_BATTLE_END_PLANET_STATIC") caption(gadget, view_.planet);
            for (std::size_t side = 0; side < 2; ++side) for (std::size_t index = 0; index < 12; ++index) {
                const auto prefix = side == 0 ? "IDC_YOUR_UNIT_NAME" : "IDC_ENEMY_UNIT_NAME";
                if (id != prefix + std::to_string(index)) continue;
                const auto row = index + scroll_[side];
                const auto& losses = view_.results.losses[side];
                caption(gadget, row < losses.size() ? losses[row].name : "");
            }
        }
    }
    if (pending_) forecast_dirty_ = true;
    if (relist) listed_at_ = view_.elapsed_seconds;
    summary_rows_dirty_ = false;
}
// Log transitions only. Neither ticket contents nor enemy observations belong in the log.
void BattleDialog::forecast_status(std::uint64_t conflict, std::string_view status) {
    if (forecast_conflict_ == conflict && ticket_status_ == status) return;
    forecast_conflict_ = conflict;
    ticket_status_ = status;
    card_status_ = {};
    UtilityFunctions::print(String::utf8(("Forecast ticket: " + std::string(status)).c_str()));
}

void BattleDialog::card_status(std::string_view stage) {
    if (card_status_ == stage) return;
    card_status_ = stage;
    UtilityFunctions::print(String::utf8(("Forecast card: " + std::string(stage)).c_str()));
}

void BattleDialog::service_forecast(double delta, bool menu_open) {
    if (!pending_ || !forecast_button_ || (!view_.forecast && !view_.forecast_waiting) || !root_->is_visible_in_tree()) {
        if (pending_) card_status(!forecast_button_ ? "no button" : !root_->is_visible_in_tree() ? "prompt hidden" : "off");
        if (forecast_panel_) forecast_panel_->hide();
        hover_ = {};
        return;
    }
    const auto& skin = style_.skin;
    // A private desktop can deliver a GUI hover without moving the system cursor.
    const bool inside = skin.trigger == "always" || (forecast_button_->is_visible_in_tree()
        && (forecast_button_->is_hovered() || forecast_button_->get_viewport()->gui_get_hovered_control() == forecast_button_));
    const auto previous = hover_.opacity;
    hover_.advance(inside, delta * 1000, skin, menu_open);
    if (!previous && !hover_.opacity) {
        card_status(inside ? "opening delay" : "not hovered");
        return;
    }
    if (hover_.opacity == 0) {
        if (forecast_panel_) forecast_panel_->hide();
        if (style_.card_sound) style_.card_sound(false);
        return;
    }
    if (forecast_dirty_ || !forecast_panel_) refresh_forecast();
    if (!forecast_panel_) { card_status("no panel"); return; }
    card_status(view_.forecast_waiting ? "visible waiting" : "visible ready");
    if (!previous && style_.card_sound) style_.card_sound(true);
    if (!forecast_panel_->is_visible()) forecast_panel_->show();
    if (previous != hover_.opacity || previous < 1)
        forecast_panel_->set_modulate(Color(1, 1, 1, static_cast<float>(hover_.opacity)));
    drawn_ = view_.forecast;
}

void BattleDialog::refresh_forecast() {
    using namespace viewer::galactic;
    if (forecast_panel_) {
        forecast_panel_->hide();
        forecast_panel_->queue_free();
    }
    forecast_dirty_ = false;
    const auto& s = style_.skin;
    const auto disclosure = forecast_disclosure(view_, s);
    const bool concealed = disclosure.hidden;
    const auto* ticket = view_.forecast.get();
    const auto ours = forecast_grid(ticket ? ticket->player.units.size() : 0, s);
    const auto theirs = forecast_grid(disclosure.cells, s);
    const auto rows = static_cast<int>(std::max(ours.rows, theirs.rows));
    const float w = static_cast<float>(s.width);
    const float h = static_cast<float>(s.min_height + (rows - 1) * s.row_step);
    const auto anchor = s.anchor == "droid" && style_.advisor_point ? style_.advisor_point() : std::nullopt;
    if (s.anchor == "droid" && !anchor)
        UtilityFunctions::print("Forecast card: no advisor anchor, using button");
    const float inset = static_cast<float>(s.safe_inset);
    float bottom = 0;
    for (const auto& gadget : pending_->gadgets)
        if (gadget.control && gadget.control->is_visible())
            bottom = std::max(bottom, gadget.control->get_position().y + gadget.control->get_size().y);
    const float available = anchor ? anchor->y : size_.y - bottom - s.button_gap;
    const auto scale = forecast_scale(s, size_.x, size_.y, available, h);
    const auto button = forecast_button_->get_rect().get_center();
    Vector2 origin = anchor ? *anchor - Vector2(0, h * scale) : Vector2(button.x - w * scale / 2, bottom + s.button_gap);
    origin.x = std::clamp(origin.x + s.offset_x * scale, inset, std::max(inset, size_.x - w * scale - inset));
    origin.y = std::clamp(origin.y + s.offset_y * scale, inset, std::max(inset, size_.y - h * scale - inset));
    auto* panel = memnew(Control);
    forecast_panel_ = panel;
    pending_->frame->add_child(panel);
    panel->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    panel->set_name("AutoResolveForecast");
    panel->set_size(Vector2(w, h));
    panel->set_position(origin);
    panel->set_scale(Vector2(scale, scale));

    const auto image = [&](const std::string& name, Rect2 box, bool fit = false, float alpha = 1.0F) -> TextureRect* {
        if (!style_.texture || name.empty() || box.size.x <= 0 || box.size.y <= 0) return nullptr;
        auto* node = memnew(TextureRect);
        panel->add_child(node);
        node->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        node->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
        if (fit) node->set_stretch_mode(TextureRect::STRETCH_KEEP_ASPECT_CENTERED);
        node->set_texture(style_.texture(name));
        node->set_position(box.position);
        node->set_size(box.size);
        node->set_modulate(Color(1, 1, 1, alpha));
        return node;
    };
    const Rect2 body(0, 0, w, h);
    if (auto* glow = image(s.glow, body.grow(static_cast<float>(s.glow_grow)))) {
        Ref<CanvasItemMaterial> additive;
        additive.instantiate();
        additive->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
        glow->set_material(additive);
        glow->set_modulate(popup_glow_tint(1));
    }
    image(s.edge, body.grow(static_cast<float>(s.edge_grow)));
    if (style_.body_underlay > 0) image(s.body, body, false, style_.body_underlay);
    auto* background = image(s.body, body, false, s.body_opacity * .01F);
    if (!background || background->get_texture().is_null())
        UtilityFunctions::print("Forecast card: no body texture");
    if (anchor) {
        PackedVector2Array points;
        PackedColorArray colours;
        popup_connector(body, static_cast<float>(s.reference_height) / 800.0F, 1, points, colours);
        auto* beam = memnew(Polygon2D);
        panel->add_child(beam);
        beam->set_polygon(points);
        beam->set_vertex_colors(colours);
    }
    enum class CardFace { header, verdict, count };
    const auto label = [&](float x, float y, float width, const std::string& value, int pixels,
                           HorizontalAlignment align, Color ink, CardFace role = CardFace::header) {
        if (value.empty() || width <= 0) return;
        auto* node = memnew(Label);
        panel->add_child(node);
        node->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        node->set_text_overrun_behavior(TextServer::OVERRUN_NO_TRIMMING);
        node->set_horizontal_alignment(align);
        node->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
        const auto& face = role == CardFace::verdict ? style_.verdict_face
            : role == CardFace::count ? style_.count_face : style_.face;
        if (face.is_valid()) node->add_theme_font_override("font", face);
        const int outline = role == CardFace::count ? s.outline : 0;
        node->add_theme_font_size_override("font_size", pixels);
        node->add_theme_color_override("font_color", ink);
        if (outline) {
            node->add_theme_constant_override("outline_size", outline);
            node->add_theme_color_override("font_outline_color", Color(0, 0, 0));
        }
        node->set_text(String::utf8(value.c_str()).replace("\n", " ").replace("\r", " "));
        const auto natural = node->get_combined_minimum_size();
        const auto height = static_cast<float>(role == CardFace::count ? s.count_height : s.header_height);
        const auto fit = forecast_label_scale(width, height, natural.x, natural.y);
        node->set_scale(Vector2(fit, fit));
        node->set_position(Vector2(x, y - natural.y * fit / 2));
        node->set_size(Vector2(width / fit, natural.y));
    };
    const auto translate = [&](campaign::ForecastText entry) {
        if (entry.key.empty()) return std::string{};
        const auto value = style_.text ? style_.text(entry.key) : std::string{};
        return value.empty() || value == entry.key ? std::string(entry.english) : value;
    };
    const auto text = [&](std::string_view slot, std::string_view key = {}, const std::string& replacement = {}) {
        std::string value = style_.forecast_text ? style_.forecast_text(slot) : std::string(slot);
        if (!key.empty()) if (const auto at = value.find(key); at != std::string::npos) value.replace(at, key.size(), replacement);
        return value;
    };
    const auto ink = style_.ink;
    const auto muted = ink * Color(s.muted_percent * .01F, s.muted_percent * .01F, s.muted_percent * .01F);
    const auto left = HORIZONTAL_ALIGNMENT_LEFT, right = HORIZONTAL_ALIGNMENT_RIGHT, centre = HORIZONTAL_ALIGNMENT_CENTER;
    const float pad = static_cast<float>(s.heading_x);
    const float width = w - 2 * pad;
    float verdict_x = static_cast<float>(s.verdict_x);
    const auto heading = text("heading");
    if (style_.face.is_valid()) verdict_x = std::max(verdict_x, std::min(w / 2,
        pad + style_.face->get_string_size(String::utf8(heading.c_str()), left, -1, s.label_size).x + s.header_inset));
    label(pad, s.heading_y, verdict_x - pad - s.header_inset, heading, s.label_size, left, muted);
    if (!ticket) {
        label(pad, s.loss_y, width, text("wait"), s.label_size, centre, ink);
        return;
    }
    label(verdict_x, s.heading_y, w - verdict_x - pad, translate(ticket->verdict), s.verdict_size, left, ink, CardFace::verdict);
    const bool stronger = ticket->player.strength_share > ticket->enemy.strength_share;
    const auto word = concealed ? "uncertain" : ticket->even ? "even" : stronger ? "stronger" : "weaker";
    const auto comment = concealed ? std::string{} : translate(disclosure.comment);
    const float word_width = comment.empty() ? width : static_cast<float>(s.strength_width);
    label(pad, s.comment_y, width - word_width - s.header_inset, comment, s.label_size, left, muted);
    label(w - pad - word_width, s.comment_y, word_width, text("strength", "{word}", text(word)), s.label_size, right, ink);
    const auto share = static_cast<double>(ticket->player.strength_share.raw()) / sim::math::Fixed::scale;
    const auto track = [&](const std::string& name, float x, float length, float alpha = 1) {
        image(name, Rect2(pad + x, s.bar_y, length, s.bar_height), false, alpha);
    };
    if (!concealed || s.without_intel == "range") track(s.track, 0, width);
    if (!concealed) track(ticket->even ? s.even : stronger ? s.stronger : s.weaker, 0, width * static_cast<float>(share));
    else if (s.without_intel == "range") {
        const auto zone = forecast_interval(share, view_.conflict, static_cast<int>(width),
            disclosure.partial ? s.partial_half_pp : s.unknown_half_pp);
        track(s.blue, 0, zone.solid);
        track(s.blue, zone.solid, zone.end - zone.solid, s.zone_percent * .01F);
    }
    const auto ours_loss = text("yours", "{band}", translate(ticket->player.losses));
    const auto their_loss = text("enemy", "{band}", concealed ? text("unknown") : translate(disclosure.losses));
    const auto slot_width = [&](const std::string& value) {
        const float limit = static_cast<float>(s.loss_width);
        if (!style_.face.is_valid()) return limit;
        return std::min(limit, std::ceil(style_.face->get_string_size(
            String::utf8(value.c_str()), left, -1, s.label_size).x) + s.header_inset);
    };
    const float own_slot = slot_width(ours_loss), enemy_slot = slot_width(their_loss);
    label(pad, s.loss_y, own_slot, ours_loss, s.label_size, left, ink);
    label(pad + own_slot, s.loss_y, width - own_slot - enemy_slot, text("expected_losses"), s.label_size, centre, muted);
    label(w - pad - enemy_slot, s.loss_y, enemy_slot, their_loss, s.label_size, right, ink);
    image(s.divider, Rect2(s.padding, s.divider_y, w - 2 * s.padding, s.divider_height));
    for (const bool enemy : {false, true}) {
        const auto grid = enemy ? theirs : ours;
        const int stride = style_.plain_headers && s.cells_across > 1
            ? std::clamp((s.column_step - s.unframed_gap - s.icon_size) / (s.cells_across - 1),
                std::min(s.icon_size, s.cell_step), s.cell_step) : s.cell_step;
        const float x = static_cast<float>(s.padding + (enemy ? s.column_step : 0));
        const float column = w - 2 * s.padding - s.column_step;
        const bool badge = enemy && disclosure.population > 0;
        const float title_y = s.header_y + s.header_height * .5F;
        const float indent = static_cast<float>(s.header_inset + (badge ? s.header_height : 0));
        if (badge && style_.texture) {
            // Preserve the round badge at the left of the strip. Crop the plain
            // right end instead of stretching it to the column width.
            const auto bar = style_.texture(s.population);
            if (bar.is_valid() && bar->get_height() > 0) {
                Ref<AtlasTexture> crop;
                crop.instantiate();
                crop->set_atlas(bar);
                crop->set_region(Rect2(0, 0, column * bar->get_height() / s.header_height, bar->get_height()));
                if (auto* node = image(s.population, Rect2(x, s.header_y, column, s.header_height))) node->set_texture(crop);
            }
            label(x, title_y, s.header_height, std::to_string(disclosure.population),
                s.label_size, centre, Color(1, 215.0F / 255, 56.0F / 255));
        } else image(s.header, Rect2(x, s.header_y, column, s.header_height));
        std::size_t total{};
        if (!enemy) total = forecast_unit_count(ticket->player.units);
        else if (!concealed) total = forecast_unit_count(view_.opposition);
        const std::string title = std::string(view_.pending_land ? "land_" : "") + (enemy ? (concealed ? "enemy_fleet" : total == 1 ? "enemy_single" : "enemy_total")
            : total == 1 ? "own_single" : "own_total");
        label(x + indent, title_y, column - indent, text(title, "{count}", std::to_string(total)), s.label_size, left, ink);
        const auto icon_size = static_cast<float>(s.icon_size);
        for (std::size_t i = 0; i < grid.shown + (grid.omitted ? 1U : 0U); ++i) {
            const float u = x + s.icon_x + (static_cast<int>(i) % s.cells_across) * stride;
            const float v = static_cast<float>(s.first_row_y + (static_cast<int>(i) / s.cells_across) * s.row_step);
            if (i == grid.shown) {
                label(u, v + icon_size / 2, stride, text("more", "{count}", std::to_string(grid.omitted)), s.count_size, centre, ink);
                break;
            }
            const auto& player = ticket->player.units;
            const auto count = enemy ? view_.opposition[i].count : player[i].count;
            const bool hero = enemy ? view_.opposition[i].hero : player[i].hero;
            auto icon = enemy ? view_.opposition[i].icon : i < view_.forecast_icons.size() ? view_.forecast_icons[i] : std::string{};
            if (icon == "i_button_unknown.tga") icon = s.unknown;
            if (icon.empty() || icon == "i_button_temporary.tga") icon = s.missing;
            const Rect2 box(u, v, icon_size, icon_size);
            if (hero) image(s.hero_frame, box, true);
            image(icon, box, true);
            if (hero) image(enemy ? s.enemy_hero : s.own_hero,
                Rect2(u + s.medal_x, v + s.medal_y, s.medal_size, s.medal_size), true);
            if (count > 1) label(u + icon_size - s.count_width, v + icon_size - s.count_height * .5F, s.count_width,
                text("multiplier", "{count}", std::to_string(count)), s.count_size, right, Color(1, 1, 1), CardFace::count);
        }
    }
}

std::string BattleDialog::report_json() const {
    using galactic_detail::json;
    std::ostringstream out;
    out << "{\"phase\":" << json(phase_name(view_.phase)) << ",\"conflict\":" << view_.conflict
        << ",\"advanced\":" << (advanced_ ? "true" : "false") << ",\"mounted\":" << (dialog_ || pending_ ? "true" : "false")
        << ",\"pending_shell\":" << json(pending_ ? pending_->shell : "")
        << ",\"show_animation\":" << json(pending_ ? pending_->animation : "")
        << ",\"animated_pose\":" << (pending_ && pending_->animated_pose ? "true" : "false")
        << ",\"placement_seam\":" << json(pending_ ? "GHUD-S75" : "")
        << ",\"forecast\":" << json(forecast_visible() ? (view_.forecast_waiting ? "waiting" : "ready") : "hidden")
        << ",\"overlay_z\":" << root_->get_z_index()
        << ",\"tactical_admission\":" << viewer::galactic::battle_tactical_report_json(view_, json)
        << ",\"progress\":" << viewer::galactic::auto_resolve_progress(view_.elapsed_seconds, view_.display_seconds)
        << ",\"rebuilds\":" << rebuilds_ << ",\"choices\":" << choices_
        << ",\"dead_presses\":" << dead_presses_
        << ",\"pressed_refusal\":" << json(std::string(viewer::galactic::battle_refusal_name(pressed_refusal_)))
        << ",\"prompt_notice\":" << json(std::string(advisor_->get_text().utf8().get_data()))
        << ",\"summary_refreshes\":" << summary_refreshes_ << ",\"controls\":[";
    std::size_t count{};
    if (dialog_ || pending_) for (const auto& gadget : gadgets()) if (gadget.control) {
        const auto rect = gadget.control->get_global_rect();
        const auto* button = Object::cast_to<BaseButton>(gadget.control);
        const String label_text = gadget.control->get_meta("battle_caption", String());
        out << (count++ ? "," : "") << "{\"name\":" << json(gadget.id)
            << ",\"text\":" << json(std::string(label_text.utf8().get_data()))
            << ",\"visible\":" << (gadget.control->is_visible_in_tree() ? "true" : "false")
            << ",\"disabled\":" << (button && button->is_disabled() ? "true" : "false")
            << ",\"rect\":[" << rect.position.x << ',' << rect.position.y << ',' << rect.size.x << ',' << rect.size.y << "]";
        if (const auto* hud_button = Object::cast_to<EawrHudButton>(gadget.control); hud_button && hud_button->has_kit_face())
            out << ",\"kit_text_width\":" << hud_button->kit_text_width();
        if (auto* list = Object::cast_to<ItemList>(gadget.control)) {
            out << ",\"items\":[";
            for (int item = 0; item < list->get_item_count(); ++item)
                out << (item ? "," : "") << json(std::string(list->get_item_text(item).utf8().get_data()));
            out << ']';
        }
        if (auto* bar = Object::cast_to<Range>(gadget.control)) out << ",\"value\":" << bar->get_value();
        if (const auto* label = Object::cast_to<EawrHudText>(gadget.control)) {
            const Vector2 anchor = label->get_meta("battle_text_anchor");
            out << ",\"text_anchor\":[" << anchor.x << ',' << anchor.y << "]"
                << ",\"alignment\":" << static_cast<int>(label->get_horizontal_alignment());
        }
        out << '}';
    }
    out << "],\"loss_totals\":[" << view_.results.totals[0] << ',' << view_.results.totals[1]
        << "],\"time\":" << json(presentation::ui::battle_time_text(view_.results.elapsed_milliseconds))
        << ",\"auto_resolved\":" << (view_.auto_resolved ? "true" : "false")
        << ",\"bounty_provider_seam\":\"observer local collected tally and faction benefit\""
        << ",\"scoring_provider_seam\":\"scoring-script death projection, scale and score-control outputs\""
        << ",\"advisor\":[";
    for (std::size_t index = 0; index < view_.advisor.size(); ++index) out << (index ? "," : "") << json(view_.advisor[index]);
    out << "]}";
    return out.str();
}
}
