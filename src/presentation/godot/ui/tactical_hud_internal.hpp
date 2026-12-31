#pragma once
#include <array>
#include "ui/movie_player.hpp"
#include "tactical_hud.hpp"
#include "tactical_hud_advisor.hpp"
#include "tactical_texture_lookup.hpp"
#include "ui/hud_icon_text.hpp"

#include "perf_overlay_view.hpp"

#include "ui/theme_builder.hpp"
#include "ui/portrait_cell.hpp"
#include "mp_roster_board.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/ui/movie_letterbox.hpp"
#include "eawr/presentation/ui/screen_fade.hpp"
#include "eawr/presentation/ui/battle_messages.hpp"
#include "eawr/presentation/ui/fonts.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/flash_wave.hpp"
#include "eawr/presentation/ui/beacon_placement.hpp"
#include "eawr/presentation/ui/icon_fit.hpp"
#include "eawr/presentation/ui/mesh_hit.hpp"
#include "eawr/presentation/ui/project_hud.hpp"
#include "eawr/presentation/ui/theme.hpp"

#include <godot_cpp/classes/canvas_item_material.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/theme.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/nine_patch_rect.hpp>
#include <godot_cpp/classes/scroll_container.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <godot_cpp/classes/color_rect.hpp>
#include <cmath>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace model = presentation::ui;

// HCB-63 / CARD-4: the horizontal bar narrows its overlay without moving its left edge.
class EawrSuperlaserBar final : public TextureButton {
    GDCLASS(EawrSuperlaserBar, TextureButton)
public:
    std::vector<Ref<Texture2D>> backs, overlays;
    std::int32_t max_level{};
    bool smooth{};
    double completion{};
    Vector2 reference_size;
    void _draw() override {
        if (reference_size.x <= 0 || reference_size.y <= 0) return;
        const Vector2 scale = get_size() / reference_size;
        const auto draw = [&](const Ref<Texture2D>& texture, const bool narrow) {
            if (texture.is_null()) return;
            Vector2 size = texture->get_size() * scale;
            const Vector2 position = (get_size() - size) / 2.0F;
            if (narrow) size.x *= static_cast<float>(std::clamp(completion, 0.0, 1.0));
            if (size.x > 0 && size.y > 0) draw_texture_rect(texture, Rect2(position, size), false);
        };
        if (!backs.empty()) draw(backs[std::min(backs.size() - 1, static_cast<std::size_t>(std::max(0, max_level)))], false);
        if (!overlays.empty()) {
            const auto level = static_cast<std::size_t>(std::clamp(completion, 0.0, 1.0) * std::max(0, max_level));
            draw(overlays[std::min(overlays.size() - 1, level)], smooth);
        }
    }
protected:
    static void _bind_methods() {}
};

class EawrSpecialWeaponDial final : public Control {
    GDCLASS(EawrSpecialWeaponDial, Control)
public:
    Ref<Texture2D> texture;
    double completion{1.0};
    void _draw() override {
        if (texture.is_null() || completion >= 1.0) return;
        // WSW-29 / ABE-7: reuse the command bar's clockwise recharge fan.
        static const std::array<Vector2, 9> rim{{{0.5F, 0}, {1, 0}, {1, 0.5F}, {1, 1}, {0.5F, 1},
            {0, 1}, {0, 0.5F}, {0, 0}, {0.5F, 0}}};
        const double eighths = std::clamp(completion, 0.0, 1.0) * 8.0;
        const auto first = static_cast<std::size_t>(std::floor(eighths));
        const float part = static_cast<float>(eighths - static_cast<double>(first));
        PackedVector2Array points, uvs;
        const auto add = [&](Vector2 uv) { uvs.push_back(uv); points.push_back(uv * get_size()); };
        add({0.5F, 0.5F});
        add(rim[first].lerp(rim[first + 1], part));
        for (auto i = first + 1; i < rim.size(); ++i) add(rim[i]);
        PackedColorArray colours;
        colours.push_back(Color(1, 1, 1, 1));
        draw_polygon(points, colours, uvs, texture);
    }
protected:
    static void _bind_methods() {}
};

// Prepared art from the caller's UI resource context. Lookup and lifetime remain
// with that context; authored state/portrait/overlay wiring is common to both modes.
struct HudButtonArt final {
    Ref<Texture2D> normal, hover, pressed, disabled;
    struct Portrait final {
        Ref<Texture2D> texture;
        bool click_shift{};
        bool shared_cell{};
    };
    struct Overlays final {
        Ref<Texture2D> hover, selected, disabled;
        bool selected_additive{};
        bool hover_additive{};
    };
    std::optional<Portrait> portrait;
    std::optional<Overlays> overlays;
};

// #9090: canvas-pixel discs (xy centre, z radius) set as meta on an ancestor cover the controls below it: the covered
// part of a control takes no pointer, the part still drawn does.
inline constexpr const char* occluder_discs_meta = "eawr_occluder_discs";

[[nodiscard]] inline bool under_occluder(const Control& control, const Vector2& local) {
    const StringName key(occluder_discs_meta);
    for (const Node* node = control.get_parent(); node != nullptr; node = node->get_parent()) {
        if (!node->has_meta(key)) continue;
        const PackedVector4Array discs = node->get_meta(key);
        const Vector2 point = control.get_global_transform().xform(local);
        for (const Vector4& disc : discs)
            if (point.distance_squared_to(Vector2(disc.x, disc.y)) < disc.z * disc.z) return true;
        return false;
    }
    return false;
}

// The options button: the component's four state textures. P2-20a only counts
// presses and runs its action, the in-game menu. The control spans the drawn art
// quad, but only its component's mesh rect takes the pointer (hover and click),
// as FoC picks the shell mesh, not the art (docs/ui/ui-layer.md 1.3).
class EawrHudButton final : public TextureButton {
    GDCLASS(EawrHudButton, TextureButton)

public:
    EawrHudButton() {
        set_ignore_texture_size(true);
        set_stretch_mode(STRETCH_SCALE);
        set_focus_mode(FOCUS_NONE);
        set_mouse_filter(MOUSE_FILTER_STOP);
    }
    void setup_art(const HudButtonArt& art) {
        set_texture_normal(art.normal);
        set_texture_hover(art.hover);
        set_texture_pressed(art.pressed);
        set_texture_disabled(art.disabled);
        if (art.portrait) {
            set_order_icon(art.portrait->texture, art.portrait->click_shift);
            set_portrait_cell_enabled(art.portrait->shared_cell);
        }
        if (art.overlays) set_special_overlays(art.overlays->hover, art.overlays->selected,
            art.overlays->disabled, art.overlays->selected_additive, art.overlays->hover_additive);
    }
    void _pressed() override {
        if (is_disabled() || (!stood_in_ && !is_visible_in_tree()) || (get_viewport() && get_viewport()->gui_is_dragging())) return;
        ++presses_;
        // WGP-182: right-only controls have a right handler; other controls use left release.
        const auto& cue = get_button_mask() == MOUSE_BUTTON_MASK_RIGHT ? right_click_sfx_ : click_sfx_;
        if (sound_ && !cue.empty()) sound_(cue);
        if (action_) action_();
        else UtilityFunctions::print("[eawr-hud] options pressed (no handler)");
    }
    // #5922 (WST-37): a control that answers only a right release (a queue slot cancels on it) still raises the story click on
    // the generic rule's left release, inside the control: a plot's STORY_CLICK_GUI hears a left click on any command-bar button,
    // and no walked rule says a right release raises it. Not run for a forced press, which does not come through the pointer.
    void set_left_release_action(std::function<void()> action) {
        if (!left_release_action_ && action) connect("gui_input", callable_mp(this, &EawrHudButton::left_release_input));
        left_release_action_ = std::move(action);
    }
    void left_release_input(const Ref<InputEvent>& event) {
        const auto* click = Object::cast_to<InputEventMouseButton>(event.ptr());
        if (!click || click->get_button_index() != MOUSE_BUTTON_LEFT || click->is_pressed() || !left_release_action_) return;
        if (is_disabled() || !is_visible_in_tree() || (get_viewport() && get_viewport()->gui_is_dragging())) return;
        if (Rect2(Vector2(), get_size()).has_point(click->get_position())) left_release_action_();
    }
    // #459: what a press does (the time panel's buttons and the options button).
    void set_down_action(std::function<void()> action) {
        if (!down_action_) connect("button_down", callable_mp(this, &EawrHudButton::on_button_down));
        down_action_ = std::move(action);
    }
    void on_button_down() { if (down_action_) down_action_(); }
    void set_action(std::function<void()> action) { action_ = std::move(action); }
    // #5857 (WST-75): the press a FORCE_CLICK_GUI reward makes. It takes the human press's path, minus the pointer: a
    // toggle control changes its pressed state first, then the same action runs. A disabled or hidden control ignores it,
    // unless another control stands in for it on screen (`stood_in`: the build tray's queue strip for the bar's slots).
    void activate(const bool stood_in = false) {
        if (is_disabled() || (!stood_in && !is_visible_in_tree())) return;
        if (is_toggle_mode()) set_pressed_no_signal(!is_pressed());
        stood_in_ = stood_in;
        _pressed();
        stood_in_ = false;
    }
    // #3075: the authored Click_SFX / Mouse_Over_SFX names and the owner's SFX sink.
    void set_sounds(std::string click, std::string mouse_over, std::function<void(const std::string&)> sound, std::string right_click = {}) {
        if (!sound_ && sound) connect("mouse_entered", callable_mp(this, &EawrHudButton::hover_sound));
        click_sfx_ = std::move(click); mouse_over_sfx_ = std::move(mouse_over);
        right_click_sfx_ = std::move(right_click); sound_ = std::move(sound);
    }
    void set_sounds(const data::ui::CommandBarComponent& component, std::function<void(const std::string&)> sound) {
        set_sounds(std::string(component.text(data::ui::Field::click_sfx)),
            std::string(component.text(data::ui::Field::mouse_over_sfx)), std::move(sound),
            std::string(component.text(data::ui::Field::right_click_sfx)));
    }
    void set_order_icon(const Ref<Texture2D>& texture, bool shift) {
        order_icon_ = memnew(TextureRect);
        order_icon_->set_mouse_filter(MOUSE_FILTER_IGNORE);
        order_icon_->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
        order_icon_->set_stretch_mode(TextureRect::STRETCH_SCALE);
        order_icon_->set_anchors_and_offsets_preset(PRESET_FULL_RECT);
        order_icon_->set_texture(texture);
        add_child(order_icon_);
        order_shift_ = shift;
        connect("button_down", callable_mp(this, &EawrHudButton::order_down));
        connect("button_up", callable_mp(this, &EawrHudButton::order_up));
    }
    void set_order_selected(bool selected) {
        order_selected_ = selected;
        set_pressed_no_signal(selected);
        shift_order_icon(selected);
        refresh_special_overlay();
    }
    // `selected_additive`: a component without Selected_Alpha adds its selected art instead of
    // blending it (PU-70), so the icon under it stays visible.
    void set_special_overlays(const Ref<Texture2D>& hover, const Ref<Texture2D>& selected, const Ref<Texture2D>& disabled,
                              bool selected_additive = false, bool hover_additive = false) {
        // A restyle calls this again (the build tray's handle, #10764): the art is replaced, the layer and its
        // connections are made once.
        special_hover_ = hover; special_selected_ = selected; special_disabled_ = disabled;
        special_hover_additive_.unref(); special_additive_.unref();
        if (hover_additive && hover.is_valid()) {
            // GCF-01: add authored RGB, independently of the rollover's stored alpha.
            // get_image returns the texture's image copy; keep the shared source texture unchanged.
            auto image = hover->get_image();
            if (image.is_valid()) {
                image->convert(Image::FORMAT_RGB8);
                special_hover_ = ImageTexture::create_from_image(image);
            }
            special_hover_additive_.instantiate();
            special_hover_additive_->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
        }
        if (selected_additive) {
            special_additive_.instantiate();
            special_additive_->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
        }
        if (!special_overlay_) {
            special_overlay_ = memnew(TextureRect);
            special_overlay_->set_mouse_filter(MOUSE_FILTER_IGNORE);
            special_overlay_->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
            special_overlay_->set_stretch_mode(TextureRect::STRETCH_SCALE);
            add_child(special_overlay_);
            special_overlay_->set_anchors_and_offsets_preset(PRESET_FULL_RECT);
            for (const char* signal : {"mouse_entered", "mouse_exited", "button_down", "button_up"})
                connect(signal, callable_mp(this, &EawrHudButton::refresh_special_overlay));
        }
        refresh_special_overlay();
    }
    // #10333: a button whose art authors no state pictures (the planet finder copies the zoom button, which has none) still shows
    // its state: the icon is tinted by the pointer over it, the press and the disabled look. Opt-in; a redraw follows each change.
    void set_icon_feedback(const Color& hover, const Color& pressed, const Color& disabled) {
        if (!icon_feedback_) connect("draw", callable_mp(this, &EawrHudButton::refresh_icon_feedback));
        icon_feedback_ = std::array<Color, 3>{hover, pressed, disabled};
        refresh_icon_feedback();
    }
    void refresh_icon_feedback() {
        if (!icon_feedback_ || !order_icon_) return;
        const auto& tint = *icon_feedback_;
        const auto mode = get_draw_mode(); // a press in progress is a draw mode: is_pressed() is for toggles
        const bool down = order_selected_ || is_pressed() || mode == DRAW_PRESSED || mode == DRAW_HOVER_PRESSED;
        order_icon_->set_self_modulate(looks_disabled() ? tint[2] : down ? tint[1] : hovered() ? tint[0] : Color(1, 1, 1, 1));
    }
    void set_cooldown(double seconds) {
        if (!cooldown_label_) {
            cooldown_label_ = memnew(Label);
            cooldown_label_->set_mouse_filter(MOUSE_FILTER_IGNORE);
            cooldown_label_->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_CENTER);
            cooldown_label_->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
            add_child(cooldown_label_);
            cooldown_label_->set_anchors_and_offsets_preset(PRESET_FULL_RECT);
        }
        const auto display = model::beacon_cooldown_label(seconds);
        cooldown_label_->set_visible(display.has_value());
        if (display) cooldown_label_->set_text(String::num_int64(*display));
    }
    [[nodiscard]] bool cooldown_visible() const { return cooldown_label_ && cooldown_label_->is_visible_in_tree(); }
    [[nodiscard]] String cooldown_text() const { return cooldown_label_ ? cooldown_label_->get_text() : String(); }
    void set_special_disabled(bool disabled) { set_disabled(disabled); refresh_special_overlay(); sync_kit_face(); }
    // #9260: a kit push button (the active mod's Button_Left/Middle/Right set) drawn over this control. This control keeps the
    // hit rect, the press, the sounds and the state; the face never takes the pointer and is forced to the state drawn here.
    void set_kit_face(EawrUiButton* face) {
        kit_face_ = face;
        face->set_mouse_filter(MOUSE_FILTER_IGNORE);
        face->set_fit_to_rect(true);
        add_child(face);
        face->set_anchors_and_offsets_preset(PRESET_FULL_RECT);
        for (const char* signal : {"mouse_entered", "mouse_exited", "button_down", "button_up"})
            connect(signal, callable_mp(this, &EawrHudButton::sync_kit_face));
        sync_kit_face();
    }
    [[nodiscard]] bool has_kit_face() const { return kit_face_ != nullptr; }
    void set_kit_text(const String& text) { if (kit_face_) kit_face_->set_text(text); }
    // The width the kit face needs for its caption between the end caps (0 without a face).
    [[nodiscard]] float kit_text_width() const { return kit_face_ ? kit_face_->get_minimum_size().x : 0.0F; }
    void sync_kit_face() {
        if (!kit_face_) return;
        kit_face_->set_forced_state(looks_disabled() ? KitState::disabled : order_selected_ || is_pressed() ? KitState::pressed
            : is_hovered() ? KitState::hover : KitState::normal);
    }
    // The Death Star switch: drawn as disabled (no hover art or hover sound) but still takes the click, so its handler can
    // answer a pull of the lever that cannot start anything (HCB-47).
    void set_special_soft_disabled(bool disabled) { soft_disabled_ = disabled; set_disabled(false); refresh_special_overlay(); }
    // GHUD-S73: an authored state quad can differ from the retained icon's size.
    void set_special_overlay_box(const Rect2& box) {
        if (!special_overlay_) return;
        special_overlay_->set_anchors_preset(PRESET_TOP_LEFT);
        special_overlay_->set_position(box.position); special_overlay_->set_size(box.size);
    }
    // Opt-in for controls whose state textures have independent native dimensions.
    void set_special_overlay_natural_scale(float scale) {
        special_overlay_scale_ = scale;
        refresh_special_overlay();
    }
    // WSU-60: the button sits on whole pixels; `fraction` is where its authored rectangle really starts from there, so
    // the natural-size state art, centred on that rectangle, snaps as its own quad. No value: the art is not snapped.
    void set_special_overlay_pixel_align(const std::optional<Vector2> fraction) {
        if (overlay_align_ == fraction) return;
        overlay_align_ = fraction;
        refresh_special_overlay();
    }
    [[nodiscard]] Rect2 special_overlay_rect() const {
        return special_overlay_ ? special_overlay_->get_global_rect() : Rect2{};
    }
    void set_order_shift_pixels(float pixels) { order_shift_pixels_ = pixels; }
    void set_icon_texture(const Ref<Texture2D>& texture) {
        if (order_icon_) order_icon_->set_texture(texture);
        refit_icon();
        if (portrait_cell_) queue_redraw();
    }
    // #8366 (#7956): the one fit rule for a slot's icon (presentation::ui::fit_icon_rect): the icon keeps its aspect
    // ratio and is centred in the button; `mode` and `scale` (the authored Scale times the viewport scale) say how big.
    // It follows the button's size and the icon, so call it once, with the slot's rule.
    void set_icon_fit(const presentation::ui::IconFitMode mode, const float scale = 1.0F) {
        icon_fit_ = IconFit{mode, scale};
        refit_icon();
    }
    [[nodiscard]] Ref<Texture2D> icon_texture() const { return order_icon_ ? order_icon_->get_texture() : Ref<Texture2D>(); }
    // Keep the button's existing hit mask and press/drag ownership; share its drawing cell.
    void set_portrait_cell_enabled(bool enabled) {
        portrait_cell_ = enabled;
        if (order_icon_) order_icon_->set_visible(!enabled);
        queue_redraw();
    }
    void set_cell_text(PortraitCellRenderer::Text text) { cell_text_ = std::move(text); queue_redraw(); }
    [[nodiscard]] String cell_text() const { return cell_text_ ? cell_text_->value : String{}; }
    // Caller-prepared icon geometry also stays on the native child for inspection.
    void set_cell_portrait_box(const Rect2& box) {
        if (!order_icon_) return;
        cell_portrait_box_ = box;
        order_icon_->set_anchors_preset(PRESET_TOP_LEFT);
        order_icon_->set_position(box.position); order_icon_->set_size(box.size);
        if (portrait_cell_) queue_redraw();
    }
    [[nodiscard]] Rect2 cell_portrait_box() const {
        return order_icon_ ? Rect2(order_icon_->get_position(), order_icon_->get_size()) : Rect2{};
    }
    [[nodiscard]] Rect2 cell_text_box() const { return cell_text_ ? cell_text_->box : Rect2{}; }
    // Natural-size state quads are independent of a cell's linked hit region.
    void set_cell_state_art(HudButtonArt art, Vector2 centre, float scale) {
        cell_art_ = CellArt{std::move(art), centre, scale};
        set_texture_normal({}); set_texture_hover({}); set_texture_pressed({}); set_texture_disabled({});
        queue_redraw();
    }
    [[nodiscard]] bool shared_cell() const { return portrait_cell_; }
    // The hover/selected/disabled art layer. It is a state of the resting button, not part of its picture.
    [[nodiscard]] bool is_state_art(const Node* child) const { return child && child == special_overlay_; }
    void copy_cell_drawing_to(EawrHudButton& target, std::optional<String> count = {}, bool base_only = false,
        bool draw_base = true) const {
        if (!order_icon_) return;
        target.set_order_icon(base_only ? Ref<Texture2D>{} : order_icon_->get_texture(), false);
        target.set_portrait_cell_enabled(portrait_cell_);
        target.set_cell_portrait_box(cell_portrait_box());
        if (cell_text_ && !base_only) {
            auto text = *cell_text_;
            if (count) text.value = *count;
            target.set_cell_text(std::move(text));
        }
        if (cell_art_ && draw_base) {
            HudButtonArt art;
            art.normal = count || base_only ? cell_art_->art.normal : cell_state_texture();
            target.set_cell_state_art(std::move(art), cell_art_->centre, cell_art_->scale);
        }
    }
    void set_cell_progress(std::optional<PortraitCellRenderer::Progress> progress) {
        cell_progress_ = std::move(progress); queue_redraw();
    }
    void _draw() override {
        sync_kit_face();
        if (!portrait_cell_ || !order_icon_) return;
        if (cell_art_) {
            const auto texture = cell_state_texture();
            if (texture.is_valid()) {
                const auto size = texture->get_size() * cell_art_->scale;
                draw_texture_rect(texture, Rect2(cell_art_->centre - size * 0.5F, size), false);
            }
        }
        PortraitCellRenderer::draw_portrait(*this, order_icon_->get_texture(),
            Rect2(order_icon_->get_position(), order_icon_->get_size()), Color(1, 1, 1, 1), cell_progress_);
        if (cell_text_) cell_renderer_.draw_text(*this, *cell_text_);
        draw_cell_overlay();
    }
    // A pointer surface laid over the button (a drag source, the ground layout's input) reports the hover the button
    // cannot see itself; the state art follows either.
    void set_external_hover(const bool hovered) {
        if (external_hover_ == hovered) return;
        external_hover_ = hovered;
        refresh_special_overlay();
        if (portrait_cell_) queue_redraw();
    }
    [[nodiscard]] bool hovered() const { return is_hovered() || external_hover_; }
    [[nodiscard]] int presses() const { return presses_; }
    // HCB-12g: the layers a scripted case can read back: the icon child's texture, and which state
    // art is over it ("none", "hover", "selected" or "disabled").
    [[nodiscard]] bool icon_shown() const { return order_icon_ != nullptr && order_icon_->get_texture().is_valid(); }
    [[nodiscard]] const char* overlay_name() const {
        if (special_overlay_ == nullptr) return "none";
        return looks_disabled() ? "disabled" : order_selected_ || is_pressed() ? "selected" : hovered() ? "hover" : "none";
    }
    // The state the button draws, for authored art too (overlay_name only knows the stock overlay layer).
    [[nodiscard]] const char* visual_state() const {
        return looks_disabled() ? "disabled" : order_selected_ || is_pressed() ? "pressed" : hovered() ? "hover" : "normal";
    }
    void set_flash_texture(const Ref<Texture2D>& texture) {
        flash_ = memnew(TextureRect);
        flash_->set_mouse_filter(MOUSE_FILTER_IGNORE);
        flash_->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
        flash_->set_anchors_and_offsets_preset(PRESET_FULL_RECT);
        flash_->set_texture(texture);
        Ref<CanvasItemMaterial> material;
        material.instantiate();
        material->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
        flash_->set_material(material);
        flash_->hide();
        add_child(flash_);
    }
    // An authored flash quad can differ from the retained icon's size (g_radar_blip: 16x16 over a 12x12 dot).
    void set_flash_box(const Rect2& box) {
        if (!flash_) return;
        flash_->set_anchors_preset(PRESET_TOP_LEFT);
        flash_->set_position(box.position); flash_->set_size(box.size);
    }
    // The size of the picture the flash shows; zero without one.
    [[nodiscard]] Vector2 flash_art_size() const {
        return flash_ && flash_->get_texture().is_valid() ? flash_->get_texture()->get_size() : Vector2{};
    }
    [[nodiscard]] Rect2 flash_rect() const { return flash_ ? flash_->get_global_rect() : Rect2{}; }
    // One frame of a flash its caller times: the additive flash art at `level` (1 full, 0 gone). False without such art.
    bool set_flash_level(const float level) {
        if (!flash_ || flash_->get_texture().is_null()) return false;
        if (flashing_) return true;
        flash_->set_self_modulate(Color(level, level, level, 1.0F));
        flash_->set_visible(level > 0.0F);
        return true;
    }
    [[nodiscard]] bool flash_shown() const { return flash_ != nullptr && flash_->is_visible(); }
    void set_flashing(const bool on) {
        if (flashing_ == on) return;
        flashing_ = on;
        flash_wave_.reset();
        set_process(on);
        if (flash_ != nullptr) flash_->set_visible(on);
    }
    void _notification(const int what) {
        if (what == NOTIFICATION_RESIZED) refit_icon();
        if (what == NOTIFICATION_PREDELETE && cell_overlay_item_.is_valid()) {
            if (auto* server = RenderingServer::get_singleton()) server->free_rid(cell_overlay_item_);
            cell_overlay_item_ = RID();
        }
        if (what != NOTIFICATION_PROCESS || !flashing_ || flash_ == nullptr) return;
        // TM-08: additive flash art fades every half second even while the sim is stopped.
        flash_wave_.advance(get_process_delta_time());
        const float level = flash_wave_.level();
        flash_->set_self_modulate(Color(level, level, level, 1.0F));
    }
    // The interactive rect in the button's local coordinates.
    void set_hit_rect(const Rect2& rect) { hit_rect_ = rect; }
    [[nodiscard]] const Rect2& hit_rect() const { return hit_rect_; }
    // HCB-66: the mesh inside the hit rectangle, three local corners a triangle; empty keeps the whole rectangle.
    void set_hit_mesh(std::vector<std::array<float, 2>> mesh) { hit_mesh_ = std::move(mesh); }
    bool _has_point(const Vector2& point) const override {
        return hit_rect_.has_point(point)
            && (hit_mesh_.empty() || presentation::ui::triangle_list_contains(hit_mesh_, point.x, point.y))
            && !under_occluder(*this, point);
    }

protected:
    static void _bind_methods() {
        ClassDB::bind_method(D_METHOD("set_portrait_cell_enabled", "enabled"), &EawrHudButton::set_portrait_cell_enabled);
    }

private:
    struct IconFit final { presentation::ui::IconFitMode mode{}; float scale{1.0F}; };
    void refit_icon() {
        if (!icon_fit_ || !order_icon_) return;
        const auto texture = order_icon_->get_texture();
        if (texture.is_null()) return;
        const auto box = presentation::ui::fit_icon_rect(get_size().x, get_size().y,
            static_cast<float>(texture->get_width()), static_cast<float>(texture->get_height()),
            icon_fit_->scale, icon_fit_->mode);
        set_cell_portrait_box(Rect2(box.x, box.y, box.width, box.height));
    }
    std::optional<IconFit> icon_fit_;
    struct CellArt final { HudButtonArt art; Vector2 centre; float scale{1.0F}; };
    [[nodiscard]] Ref<Texture2D> cell_state_texture() const {
        const auto& art = cell_art_->art;
        if (is_disabled()) return art.disabled.is_valid() ? art.disabled : art.normal;
        return art.normal;
    }
    // GHUDL-22: selection and hover add their art over the frame and the icon instead of replacing the frame.
    [[nodiscard]] Ref<Texture2D> cell_overlay_texture() const {
        if (!cell_art_ || is_disabled()) return {};
        if (order_selected_ || is_pressed()) return cell_art_->art.pressed;
        return hovered() ? cell_art_->art.hover : Ref<Texture2D>{};
    }
    // The overlay is additive (the authored art has no alpha): a child canvas item with its own blend, drawn after the cell.
    void draw_cell_overlay() {
        auto* server = RenderingServer::get_singleton();
        if (!cell_overlay_item_.is_valid()) {
            cell_overlay_item_ = server->canvas_item_create();
            server->canvas_item_set_parent(cell_overlay_item_, get_canvas_item());
            cell_overlay_material_.instantiate();
            cell_overlay_material_->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
            server->canvas_item_set_material(cell_overlay_item_, cell_overlay_material_->get_rid());
        }
        server->canvas_item_clear(cell_overlay_item_);
        const auto overlay = cell_overlay_texture();
        if (!cell_art_ || overlay.is_null()) return;
        const auto size = overlay->get_size() * cell_art_->scale;
        server->canvas_item_add_texture_rect(cell_overlay_item_, Rect2(cell_art_->centre - size * 0.5F, size), overlay->get_rid());
    }
    std::optional<CellArt> cell_art_;
    RID cell_overlay_item_;
    Ref<CanvasItemMaterial> cell_overlay_material_;
    bool external_hover_{};
    void refresh_special_overlay() {
        if (!special_overlay_) return;
        const bool selected = !looks_disabled() && (order_selected_ || is_pressed());
        special_overlay_->set_texture(looks_disabled() ? special_disabled_
            : selected ? special_selected_ : hovered() ? special_hover_ : Ref<Texture2D>());
        if (special_overlay_scale_) {
            const auto texture = special_overlay_->get_texture();
            const Vector2 size = texture.is_valid() ? texture->get_size() * *special_overlay_scale_ : Vector2{};
            special_overlay_->set_anchors_preset(PRESET_TOP_LEFT);
            Vector2 position = (get_size() - size) * 0.5F;
            if (overlay_align_) {
                const Vector2 at = *overlay_align_ + position;
                const auto quad = presentation::ui::pixel_aligned({at.x, at.y, size.x, size.y});
                position = Vector2(static_cast<float>(quad.x), static_cast<float>(quad.y));
            }
            special_overlay_->set_position(position);
            special_overlay_->set_size(size);
        }
        special_overlay_->set_material(selected ? special_additive_
            : !looks_disabled() && hovered() ? special_hover_additive_ : Ref<CanvasItemMaterial>());
    }
    std::optional<float> special_overlay_scale_;
    std::optional<Vector2> overlay_align_;
    std::optional<std::array<Color, 3>> icon_feedback_;
    TextureRect* special_overlay_{};
    Label* cooldown_label_{};
    Ref<CanvasItemMaterial> special_additive_;
    Ref<CanvasItemMaterial> special_hover_additive_;
    Ref<Texture2D> special_hover_, special_selected_, special_disabled_;
    void shift_order_icon(bool down) {
        if (!order_icon_) return;
        const float shift = down && order_shift_ ? order_shift_pixels_ : 0.0F;
        if (cell_portrait_box_) {
            order_icon_->set_position(cell_portrait_box_->position + Vector2(0, shift));
            order_icon_->set_size(cell_portrait_box_->size);
        } else {
            order_icon_->set_offset(SIDE_TOP, shift);
            order_icon_->set_offset(SIDE_BOTTOM, shift);
        }
        if (portrait_cell_) queue_redraw();
    }
    void order_down() { shift_order_icon(true); }
    void order_up() { shift_order_icon(order_selected_); }
    TextureRect* order_icon_{};
    std::optional<Rect2> cell_portrait_box_;
    bool portrait_cell_{};
    PortraitCellRenderer cell_renderer_;
    std::optional<PortraitCellRenderer::Text> cell_text_;
    std::optional<PortraitCellRenderer::Progress> cell_progress_;
    bool order_shift_{};
    bool order_selected_{};
    float order_shift_pixels_{1.0F};
    int presses_{};
    bool stood_in_{};
    TextureRect* flash_{};
    bool flashing_{};
    model::FlashWave flash_wave_;
    Rect2 hit_rect_;
    std::vector<std::array<float, 2>> hit_mesh_;
    EawrUiButton* kit_face_{};
    bool soft_disabled_{};
    [[nodiscard]] bool looks_disabled() const { return is_disabled() || soft_disabled_; }
    std::function<void()> action_, down_action_;
    std::function<void()> left_release_action_;
    // #3075: once per hover entry, only from the normal state (not disabled or selected).
    void hover_sound() {
        if (sound_ && !mouse_over_sfx_.empty() && !looks_disabled() && is_visible_in_tree() && !order_selected_ && !is_pressed()) sound_(mouse_over_sfx_);
    }
    std::string click_sfx_, mouse_over_sfx_, right_click_sfx_;
    std::function<void(const std::string&)> sound_;
};

struct TacticalHud::State final {
    explicit State(Options value);

    Options options;
    std::string failure;
    std::string shell_model;
    std::string atlas_path;
    model::HudShell shell;
    model::ProjectHudDefinitions project_hud;
    std::vector<model::HudComponent> project_hud_anchors;
    bool gift_dock_warning{};
    std::optional<model::ReferencePoint> movie_bone;
    CommandBarMovie command_bar_movie;
    model::PlanetName planet;
    std::shared_ptr<FontProvider> fonts;
    std::array<Ref<Font>, 2> world_group_fonts;
    std::optional<TacticalHud::StoryTextLook> story_text_look;
    std::optional<TacticalHud::ObjectivePanelLook> objective_panel_look;
    EawrHudButton* story_arc_button{}; // WGP-212: the holocron
    std::function<void()> story_arc_handler;
    model::ResolvedFont planet_face;
    std::optional<assets::MegaTextureAtlas> atlas;
    std::unique_ptr<UiTextures> textures;
    std::vector<std::string> mesh_textures;   // "name: origin" per drawn mesh
    std::vector<std::string> button_textures; // "state: origin" for the options button
    struct PanelArt final {
        std::string name;
        std::string texture;
        std::string origin;
        data::ui::ReferenceRect quad; // shell units
    };
    std::vector<PanelArt> panel;
    std::vector<core::Diagnostic> diagnostics;
    std::size_t faceplates{};
    EawrUiHitMask* mask{};
    EawrTacticalHud* hud{};
    model::TeamDockModel team_dock;
    model::TeamDockPolicy team_dock_policy;
    Control* team_dock_group{};
    Vector2 team_dock_viewport;
    std::size_t team_dock_drawn_rows{};
    std::vector<model::TeamResearchType> team_dock_types;
    std::array<Ref<Texture2D>, 4> team_dock_frames;
    Ref<Texture2D> team_dock_build;
    model::ResolvedFont team_dock_face;
    KitTextStyle team_dock_text;
    Vector2 team_dock_text_offset;
    float team_dock_scale{1.0F};
    float team_dock_icon_scale{0.8F};
    bool team_dock_hover{};
    bool team_dock_encyclopedia{};
    std::optional<std::uint64_t> team_dock_hover_order;
    void build_team_dock(const data::ui::CommandBarCatalog& catalog);
    struct TeamDockCell {
        EawrHudButton* button{};
        Ref<Texture2D> icon;
        std::optional<model::TeamDockRow> row;
    };
    std::vector<TeamDockCell> team_dock_cells;
    // The multiplayer roster (mp_roster.hpp): the shared board draws it over the mod's tray frame art.
    MpRosterBoard mp_roster_board;
    std::map<std::string, Ref<Texture2D>, std::less<>> mp_roster_icons; // faction name -> authored icon (null: text fallback)
    // What the board asks this HUD for: its command-bar textures, fonts, faction icons and the team dock's rectangle.
    class MpRosterHost final : public MpRosterBoard::Host {
    public:
        explicit MpRosterHost(State& state) : state_(state) {}
        Ref<Texture2D> texture(const std::string& name) override;
        FontProvider& fonts() override;
        Ref<Texture2D> faction_icon(const std::string& faction) override;
        std::optional<Rect2> anchor(const std::string& name) override;
    private:
        State& state_;
    };
    void build_mp_roster(const data::ui::CommandBarCatalog& catalog, const vfs::Vfs& filesystem);
    EawrHudButton* options_button{};
    EawrHudButton* movie_button{};
    EawrHudButton* gift_button{};
    ScrollContainer* gift_scroll{};
    Control* gift_list{};
    Vector2 gift_viewport{-1, -1};
    bool gift_drawn_enabled{}, gift_drawn_open{};
    struct GiftCell { EawrHudButton* button{}; Label* label{}; sim::SeatId seat{}; };
    // #9260: how the Gift control is drawn: "kit" (the mod's push button), "authored" (EawrHud.xml art) or "stock" (command-bar blank).
    const char* gift_look{"none"};
    bool gift_kit_warning{};
    std::function<Ref<Theme>(Vector2)> kit_theme; // the active mod's kit theme at a viewport size; empty without the dialog skin
    Ref<Theme> gift_theme;
    Vector2 gift_theme_size{-1, -1};
    std::vector<GiftCell> gift_cells;
    std::vector<model::ObserverOwner> gift_recipients;
    std::function<void(sim::SeatId)> gift_handler;
    bool gift_open{};
    bool gift_enabled{};
    bool gift_policy{};
    bool view_only{}; // #8182: a spectator's battle view: no order controls
    model::ProjectHudLayoutWatch gift_layout;
    std::uint64_t gift_presses{}, gift_submissions{};
    EawrHudButton* beacon_button{};
    std::function<void()> beacon_handler;
    Control* movie_bands{};
    ColorRect* fade_rect{};          // TSC-11: a tactical script's screen fade
    model::ScreenFade script_fade;
    bool interface_hidden{};         // TOGGLE_INTERFACE: the player hid the command bar and the radar
    bool story_gui_hidden{};         // TSC-01: a story cinematic is running
    std::optional<float> movie_height;
    std::function<void()> movie_handler;
    std::function<void(const std::string&)> click_listener; // WST-37
    void clicked(const std::string& control) const { if (click_listener) click_listener(control); }
    std::function<void()> options_handler;
    model::CinematicBands bands; // the battle camera's and a tactical script's letterbox request (legacy #6634)
    // #459: the time panel's live buttons, and #453/#459's overlay.
    EawrHudButton* pause_button{};
    EawrHudButton* fast_forward_button{};
    EawrBattleOverlay* overlay{};
    TacticalHud::TimeHandlers time_handlers;
    TacticalHud::ReplayWriter replay_writer, session_replay_writer;
    std::function<void(std::string_view)> order_handler;
    std::map<std::string, EawrHudButton*, std::less<>> order_buttons;
    EawrHudButton* special_button{};
    EawrSpecialWeaponDial* special_dial{};
    model::SpecialWeaponButton special_view;
    std::function<void()> special_handler;
    std::string special_icon;
    EawrHudButton* retreat_button{};
    EawrSpecialWeaponDial* retreat_dial{};
    model::RetreatButtonView retreat_view;
    std::function<void()> retreat_handler;
    // HCB-47: the Death Star switch (icons[0] the base art, then the alternates), its readout and the three tooltip keys.
    EawrHudButton* pb_button{};
    EawrSuperlaserBar* pb_bar{};
    Ref<Texture2D> pb_base, pb_ready;
    model::SpecialWeaponButton pb_view;
    std::function<void()> pb_handler;
    EawrHudButton* sl_button{};
    EawrHudButton* sl_card{};
    EawrSuperlaserBar* sl_bar{};
    EawrSpecialWeaponDial* sl_dial{};
    Ref<Texture2D> sl_base, sl_ready;
    model::SuperlaserSwitchView sl_view;
    std::function<void()> sl_handler;
    EawrHudButton* ds_button{};
    std::vector<Ref<Texture2D>> ds_icons;
    Control* ds_readout{};
    EawrHudText* ds_label{};      // the countdown text band, placed by the layout hook
    TextureRect* ds_dial{};       // the component's dial art at its texel size times the shell scale
    Rect2 ds_dial_rect, ds_text_rect; // the last placed rects, for the report
    int ds_pixels{};              // the glyph height of the last layout
    model::SuperweaponSwitchView ds_view;
    std::function<void()> ds_handler;
    std::array<std::string, 3> ds_tooltips;
    TacticalHud::TimeView time_view;
    bool time_view_set{};
    // #848 V-5b: an overview level is on.
    bool overview{};
    model::BattleMessageLooks message_looks;
    std::vector<std::string> time_textures; // "button state: texture (origin)"
    // #425: the unit cards, and what they look up: object types (Icon_Name, Text_ID), the text DB
    // and the command bar's textures, each decoded once.
    EawrUnitCards* cards{};
    AdvisorPopup advisor; // WGUI-66..69: the battle's advisor text popup
    // #944: the battle hero tray.
    EawrHeroTray* heroes{};
    std::optional<std::pair<std::uint64_t, std::string>> world_hover;
    std::optional<EawrProductionPanel::Hover> production_hover;
    std::string ability_hover_type;
    std::uint32_t ability_hover_kind{};
    std::size_t ability_hover_component{};
    const data::Catalog* objects{};
    std::optional<data::ui::TextDatabase> text_database;
    model::StandaloneTextures standalone;
    model::StandaloneTextures quiet_standalone;
    std::map<std::string, Ref<Texture2D>, std::less<>> card_textures;
    std::map<std::string, Ref<Texture2D>, std::less<>> optional_card_textures;
    std::map<std::string, std::pair<std::string, String>, std::less<>> card_types; // Icon_Name, display name
    // This cache belongs to one HUD and is rebuilt with it for each battle.
    std::map<std::string, std::map<std::uint32_t, std::string>, std::less<>> ability_icons;
    model::ResolvedFont card_face;
    std::map<std::string, model::UnitCardLooks, std::less<>> encyclopedia_types;
    const model::UnitCardLooks& encyclopedia_type(const std::string& type);
    const std::pair<std::string, String>& card_type(const std::string& type);
    // A command bar texture (the atlas, then files) at texel size, decoded once; null when missing.
    Ref<Texture2D> command_texture(const std::string& name, const std::string& use, bool quiet = false,
                                   TacticalAssetRequirement requirement = TacticalAssetRequirement::required);
    // #454: the ability buttons.
    EawrAbilityButtons* abilities{};
    // #530: the build queue, the credits and the reinforcement pane.
    EawrProductionPanel* production{};
    // #9404: the Mission Objectives panel.
    EawrObjectivePanel* objectives{};
    // #455: the minimap and its model state.
    EawrMinimap* minimap{};
    model::MinimapSettings minimap_settings;
    model::MinimapFog minimap_fog;
    model::MinimapExtents minimap_extents;
    std::map<std::string, model::MinimapTypeLooks, std::less<>> minimap_types;
    std::function<void(double, double, bool)> minimap_look;
    std::function<void(double, double, bool)> minimap_move;
    int world_presses{};
    struct Probe final {
        std::string name;
        Vector2 point;
        bool hud_hit{};
        int world{};
        int button{};
    };
    std::vector<Probe> probes;
    bool probed{};
    // HCB-47: the clicks the switch's handler answered by feedback (none, press, negative), and the pointer probe over the
    // lever panel (name, point, presses the switch counted).
    std::array<int, 3> ds_feedback{};
    struct DsProbe final {
        std::string name;
        Vector2 point;
        int presses{};
    };
    std::vector<DsProbe> ds_probes;

    void run_probe();
    void run_switch_probe();

    void warn(std::string code, std::string message, std::string path = {});
};

namespace tactical_hud_detail {
[[nodiscard]] String text(const std::string_view value);
[[nodiscard]] Rect2 rect2(const model::PixelRect& rect);
[[nodiscard]] Color colour(const data::ui::Rgba8& value);
} // namespace tactical_hud_detail

} // namespace eawr::presentation::godot_backend
