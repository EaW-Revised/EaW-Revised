#pragma once

// The Godot UI kit (ticket UI-06 #229, docs/ui/ui-layer.md sections 3.2 and
// 3.6). Leaf Controls draw the retail skin from theme items that
// ThemeBuilder (theme_builder.hpp) fills from the GUIDialogs.xml data:
//
// - textures are theme icons named as the skin slots (`Button_Left_Pressed`),
//   already sized to the UI-L3 scale, so a piece draws at its texture size;
// - fonts are theme fonts named as the font roles (`Push_Button`), with
//   `<role>_top` and `<role>_bottom` colours (UI-F4), `<role>_emboss` and
//   `<role>_outline` flags, and `<role>_cell_ascent`/`_cell_descent`: the
//   GDI text cell that places the text as the original does (0: the
//   engine's metrics);
// - the constant `scale_permille` is the UI-L3 scale times 1000, for sizes
//   that are not textures (text emboss and outline, list padding).
//
// Every kit Control starts at the `EawrUi` theme type; a per-dialog or
// per-control skin set is a type variation of it (ThemeModel::variation).
// The frame, button, label, check/radio, slider and bar draw themselves; the
// list, combo and edit keep Godot's ItemList, OptionButton and LineEdit
// behaviour and apply the skin as theme overrides plus a drawn frame.

#include "eawr/presentation/ui/toggle_layout.hpp"

#include <cstdint>

#include <godot_cpp/classes/base_button.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/item_list.hpp>
#include <godot_cpp/classes/line_edit.hpp>
#include <godot_cpp/classes/option_button.hpp>
#include <godot_cpp/classes/popup_menu.hpp>
#include <godot_cpp/classes/range.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/string.hpp>

#include <optional>
#include <string_view>
#include <functional>
#include <memory>
#include <vector>

namespace eawr::presentation::godot_backend {

// Metadata key of the theme builder's empty marker texture (a slot written
// "none" or one that resolves nowhere); kit pieces treat it as absent.
inline constexpr const char* empty_piece_meta = "eawr_empty_piece";

// A state the gallery can pin; automatic follows the pointer and the control.
enum class KitState : int { automatic = -1, normal = 0, hover = 1, pressed = 2, disabled = 3 };

// The resolved look of one font role on one Control.
struct KitTextStyle final {
    godot::Ref<godot::Font> font;
    int size{};
    godot::Color top;
    godot::Color bottom;
    bool emboss{};
    bool outline{};
    // GHUD-S66: a bold request on a lighter face draws the glyphs twice, one pixel apart.
    bool smear{};
    int cell_ascent{};
    int cell_descent{};
    float outline_pixels{2.0F};
};

[[nodiscard]] KitTextStyle kit_text_style(const godot::Control& control, std::string_view role);

// Text drawn into a child canvas item of its owner, so a vertical gradient
// (UI-F4) can use a material without touching the owner's textures.
class KitText final {
public:
    KitText() = default;
    KitText(const KitText&) = delete;
    KitText& operator=(const KitText&) = delete;
    ~KitText();

    void draw(godot::CanvasItem& owner, const KitTextStyle& style, const godot::String& text, const godot::Rect2& box,
              godot::HorizontalAlignment horizontal, bool centre_vertically, bool wrap, float scale, float alpha);
    // The text's place among its owner's other items and child nodes (a node has its child index). 0 unless set, before
    // the first draw: only an owner whose other items could cover the text needs it.
    void set_draw_index(int index) { draw_index_ = index; }

private:
    int draw_index_{};
    godot::RID item_;
    godot::Ref<godot::ShaderMaterial> material_;
};

// The 16-piece dialog frame around the rect (the pieces sit outside it, the
// background stretches inside), or with `small` the 8-piece frame inside it.
class EawrUiFrame final : public godot::Control {
    GDCLASS(EawrUiFrame, godot::Control)

public:
    EawrUiFrame();
    void set_small(bool small);
    [[nodiscard]] bool is_small() const { return small_; }
    // A small frame without its background fill: the rim alone, as a group box draws.
    void set_rim_only(bool rim_only);
    [[nodiscard]] bool is_rim_only() const { return rim_only_; }
    void _draw() override;

protected:
    static void _bind_methods() {}

private:
    bool small_{};
    bool rim_only_{};
};

// For a root that is scaled by its transform and has oversampling_with_scale enabled: call it right
// after the scale changed. Godot computes a node's oversampling from the transform cached before the
// change, so the text under the root would keep the previous scale's level until the next change.
void refresh_text_oversampling(godot::CanvasItem& root);

struct LetterboxLayout {
    float scale{};
    godot::Vector2 offset;
};
// Uniformly fit a reference canvas, centre this control at whole pixels, and refresh
// its text only when the scale changes. A smaller control keeps the reference scale.
[[nodiscard]] LetterboxLayout fit_letterbox_canvas(godot::Control& canvas, const godot::Vector2& viewport,
                                                  const godot::Vector2& reference);

// Draws a small frame (Small_Frame_*) inside `rect` on `control`'s canvas item.
void draw_small_frame(godot::Control& control, const godot::Rect2& rect, bool background);

// Push button: Button_Left/Middle/Right in the normal, mouse-over, pressed and
// disabled sets, caption in the Push_Button role. By default the pieces retain
// their texture height; bounded dialogs opt into fitting the authored rectangle.
class EawrUiButton final : public godot::BaseButton {
    GDCLASS(EawrUiButton, godot::BaseButton)

public:
    EawrUiButton();
    void set_text(const godot::String& text);
    [[nodiscard]] godot::String get_text() const { return text_; }
    void set_forced_state(KitState state);
    // Bounded dialogs fit the loaded skin and caption inside an authored rectangle.
    void set_fit_to_rect(bool enabled);
    [[nodiscard]] KitState state() const;
    void _draw() override;
    [[nodiscard]] godot::Vector2 _get_minimum_size() const override;

protected:
    static void _bind_methods() {}

private:
    godot::String text_;
    KitState forced_{KitState::automatic};
    bool fit_to_rect_{};
    KitText caption_;
};

// Static text in one font role (Global_Default, L_Text, R_Text, ...) with the
// role's gradient, emboss and outline.
class EawrUiLabel final : public godot::Control {
    GDCLASS(EawrUiLabel, godot::Control)

public:
    EawrUiLabel();
    void set_text(const godot::String& text);
    [[nodiscard]] godot::String get_text() const { return text_; }
    void set_role(const godot::String& role);
    void set_alignment(godot::HorizontalAlignment alignment);
    void set_wrap(bool wrap);
    // The line block sits in the vertical middle of the rectangle instead of at its top.
    void set_centre_vertically(bool centre);
    // Draws the role's glyphs in one flat colour instead of the role's gradient.
    void set_ink(const godot::Color& ink);
    [[nodiscard]] godot::String role() const { return role_; }
    // The lines the text takes at the current width and font (0 with nothing to draw).
    [[nodiscard]] int drawn_lines() const;
    void _draw() override;

protected:
    static void _bind_methods();

private:
    godot::String text_;
    godot::String role_{"Global_Default"};
    bool centre_vertically_{};
    bool has_ink_{};
    godot::Color ink_;
    godot::HorizontalAlignment alignment_{godot::HORIZONTAL_ALIGNMENT_LEFT};
    bool wrap_{true};
    KitText caption_;
};

// Check box (Check_On/Off) or, with `radio`, radio button (Radio_On/Off and
// Radio_Mouse_Over); the caption takes the Global_Default role.
class EawrUiCheck final : public godot::BaseButton {
    GDCLASS(EawrUiCheck, godot::BaseButton)

public:
    EawrUiCheck();
    void set_text(const godot::String& text);
    void set_radio(bool radio);
    // The resource rectangle: it sets the row height (DTG-4), and a zero dimension lets a push-style radio
    // receive clicks on its visible OFF-art glyph (DTG-5).
    void set_authored_size(const godot::Vector2& size);
    // BS_PUSHLIKE: a radio centres its caption on its native glyph; a check fills its rectangle.
    void set_pushlike(bool pushlike);
    void set_forced_state(KitState state);
    [[nodiscard]] KitState state() const;
    void _draw() override;
    [[nodiscard]] godot::Vector2 _get_minimum_size() const override;

protected:
    static void _bind_methods() {}

private:
    // #5345: the glyph box (the OFF art's size, top-left), the one box every state draws in.
    [[nodiscard]] presentation::ui::ToggleBox glyph_box() const;
    godot::String text_;
    bool radio_{};
    std::optional<presentation::ui::ToggleSize> authored_size_; // empty: made by a screen, not by a dialog resource
    bool pushlike_{};
    KitState forced_{KitState::automatic};
    KitText caption_;
};

// Slider (msctls_trackbar32): Dial_Minus, the Dial_Left/Middle/Right track
// with the Dial_Tab thumb, and Dial_Plus. The end buttons step the value.
class EawrUiSlider final : public godot::Range {
    GDCLASS(EawrUiSlider, godot::Range)

public:
    EawrUiSlider();
    void set_forced_states(KitState minus, KitState plus);
    // A button increment independent of Range's value rounding (WSS-25).
    void set_button_step(double value) noexcept { button_step_ = value; }
    void set_dialog_sound(std::function<void(std::string_view)> sound) { dialog_sound_ = std::move(sound); }
    [[nodiscard]] std::uint64_t edit_revision() const noexcept { return edit_revision_; }
    void _draw() override;
    void _gui_input(const godot::Ref<godot::InputEvent>& event) override;
    void _notification(int what);

protected:
    static void _bind_methods() {}

private:
    enum class Part : int { none, minus, track, plus };
    struct Layout final {
        godot::Rect2 minus, track, plus, tab;
    };
    [[nodiscard]] Layout layout() const;
    [[nodiscard]] Part part_at(godot::Vector2 position) const;
    void set_from_track(float x);

    KitState forced_minus_{KitState::automatic};
    KitState forced_plus_{KitState::automatic};
    std::function<void(std::string_view)> dialog_sound_;
    Part hovered_{Part::none};
    Part held_{Part::none};
    std::uint64_t edit_revision_{}; // actual GUI gestures, including unchanged endpoints
    double button_step_{};
};

// Progress bar (msctls_progress32): Progress_Bar_Left, Middle_On up to the
// value and Middle_Off after it (both tiled), Progress_Bar_Right.
class EawrUiBar final : public godot::Range {
    GDCLASS(EawrUiBar, godot::Range)

public:
    EawrUiBar();
    void _draw() override;

protected:
    static void _bind_methods() {}
};

// List box: ItemList with the small frame, the List_Box font and the Scroll_*
// scroll bar, whose Scroll_Tab keeps its size as the original's does. The
// selection bar matches the FoC skirmish-setup capture.
class EawrUiList final : public godot::ItemList {
    GDCLASS(EawrUiList, godot::ItemList)

public:
    EawrUiList();
    // Draws every row's text here, each in its own vertical gradient, selected or not: a row keeps its colours under the
    // selection bar (the engine's list has one flat colour per row and replaces it while the row is selected).
    void set_row_gradients(bool enabled);
    // The row's gradient, kept with the row; a row without one takes the List_Box role's.
    void set_item_gradient(int index, const godot::Color& top, const godot::Color& bottom);
    [[nodiscard]] godot::PackedColorArray get_item_gradient(int index) const; // top and bottom, or empty
    void _draw() override;
    void _notification(int what);

protected:
    static void _bind_methods() {}

private:
    void apply_skin();
    void draw_scroll_tab();
    void draw_rows();
    bool applying_{};
    bool row_gradients_{};
    std::vector<std::unique_ptr<KitText>> rows_; // one per visible row
};

// Combo box: OptionButton on Combo_Box_Text_Box with Combo_Box_Left_Cap and the
// Combo_Box_Popdown_Button states, in the Combo_Box font.
class EawrUiCombo final : public godot::OptionButton {
    GDCLASS(EawrUiCombo, godot::OptionButton)

public:
    EawrUiCombo();
    void set_forced_state(KitState state);
    // The drop-down list as the retail rig capture shows it (rim, translucent backing, list font, no radio
    // mark). Off by default (#3167).
    void set_retail_list(bool retail);
    // UI-COMBO-01: resource height after subtracting the closed text box.
    void set_list_height(float height);
    [[nodiscard]] float get_list_height() const { return list_height_; }
    void _draw() override;
    void _notification(int what);

protected:
    static void _bind_methods() {}

private:
    void apply_skin();
    void apply_retail_list(godot::PopupMenu& popup);
    void scale_retail_list();
    void keep_authored_box();
    float list_height_{};
    int box_height_{};
    KitState forced_{KitState::automatic};
    bool applying_{};
    bool retail_list_{};
};

// Edit box: LineEdit inside the small frame, in the Edit_Box font (or
// IME_Edit_Box with `ime`).
class EawrUiEdit final : public godot::LineEdit {
    GDCLASS(EawrUiEdit, godot::LineEdit)

public:
    EawrUiEdit();
    void set_ime(bool ime);
    // A read-only box that is a control, not a disabled one (a key row that arms on a click): keep its full text colour.
    void set_read_only_full_colour(bool full);
    void _draw() override;
    void _notification(int what);

protected:
    static void _bind_methods() {}

private:
    void apply_skin();
    bool ime_{};
    bool read_only_full_colour_{};
    bool applying_{};
};

// Registers the kit classes with ClassDB (scene initialisation level).
void register_ui_kit_classes();

} // namespace eawr::presentation::godot_backend
