#pragma once

// #453 and #459: the battle's screen messages over the tactical HUD.
// - the win/lose message (docs/behaviour/battle-end.md BE-02, BE-03): one line in the
//   Win_Lose_Message_Font, centred, its top at 0.4 of the screen height;
// - the pause banner (docs/behaviour/tactical-time-controls.md TM-09, TP-07): the pause text and
//   a Resume Game button in the mounted shell's final show pose;
// - the fullscreen mounted battle result dialog (WBF-44/45), with lifetime loss panes and Exit.
// The overlay covers the viewport and ignores the pointer; only its buttons and the end panel
// (which keeps clicks off the finished battle) take it.

#include "ui/kit.hpp"
#include "ui/dialog_builder.hpp"
#include "eawr/presentation/ui/battle_results.hpp"

#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include <godot_cpp/classes/texture_rect.hpp>

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/canvas_item_material.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/input_event.hpp>

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

// A line of text that takes a left click: pressed and released over it runs its action.
class EawrOverlayButton final : public godot::Control {
    GDCLASS(EawrOverlayButton, godot::Control)

public:
    EawrOverlayButton();
    void activate();
    void set_action(std::function<void()> action) { action_ = std::move(action); }
    // The caption's look and text; the control keeps its rect, the caption is centred in it.
    void set_caption(const KitTextStyle& style, const godot::String& text, float scale);
    // GCF-01: the hover art is added over the button (its RGB, whatever its alpha) unless the component authors
    // Swap_Texture, as on the battle prompt's buttons.
    void set_rollover(const godot::Ref<godot::Texture2D>& texture, bool swap_texture);
    void _gui_input(const godot::Ref<godot::InputEvent>& event) override;
    [[nodiscard]] int presses() const { return presses_; }

protected:
    static void _bind_methods() {}

private:
    KitText text_;
    godot::TextureRect* rollover_{};
    std::function<void()> action_;
    int presses_{};
    bool armed_{};
};

class EawrBattleOverlay final : public godot::Control {
    GDCLASS(EawrBattleOverlay, godot::Control)

public:
    struct Font final {
        godot::Ref<godot::Font> font;
        std::int32_t point_size{};
        bool smear{}; // GHUD-S66: the bold request of a text button line (FontProvider::retail_text)
    };
    struct Style final {
        Font message;        // BE-03: Win_Lose_Message_Font at Win_Lose_Message_Font_Size
        godot::Color win;    // Win_Message_Color
        godot::Color lose;   // Lose_Message_Color
        Font banner;         // TM-09: the pause text's component font
        Font countdown;      // RP-06, WGEP-173: the countdown lines' font (countdown_font)
        godot::Color paused; // Battle_Pending_Message_Color
        Font button;         // the Resume Game button and the end panel's button
        Font native_button;
        bool button_emboss{};
        bool button_outline{};
        struct Mesh final {
            presentation::ui::ShellBlend blend{};
            godot::Ref<godot::Texture2D> texture;
            std::vector<data::ui::ShellTriangle> triangles;
            std::array<float, 2> uv_scroll_rate{0.0F, 0.0F}; // HCB-M1; (0, 0) is a static mesh
        };
        std::vector<Mesh> pause_meshes;
        std::optional<data::ui::ReferenceRect> pause_text;
        std::optional<data::ui::ReferenceRect> pause_button;
        godot::Ref<godot::Texture2D> pause_rollover;
        bool pause_rollover_swap{}; // the Resume component's Swap_Texture
        godot::Color button_colour;
        godot::String win_text;
        godot::String lose_text;
        godot::String victory_title;
        godot::String defeat_title;
        godot::String paused_text;
        godot::String resume_text;
        godot::String quit_text;
        godot::String begin_text;
        godot::String loading_title;
        // The layout's reference space for UI-F1 font sizes.
        std::function<presentation::ui::ReferenceSpace()> space;
        // #10375: the caption look of a project bar's button for a screen height and reference scale (the join buttons').
        std::function<KitTextStyle(float, double)> project_button;
        std::function<BuiltDialog(godot::Vector2)> results_dialog;
        std::function<godot::Ref<godot::Texture2D>(const std::string&)> result_icon;
        std::function<godot::String(const std::string&)> result_name;
        std::function<godot::Ref<godot::Texture2D>(const std::string&)> result_picture;
        godot::String battle_time;
        godot::String exit_text;
        std::function<godot::CanvasLayer*()> save_replay;
    };

    EawrBattleOverlay();
    ~EawrBattleOverlay();
    void setup(Style style, std::function<void()> resume, std::function<void()> quit);
    // BE-02: the local player's result (true: victory); nullopt hides the message.
    void show_message(std::optional<bool> won);
    void show_paused(bool paused);
    // #10375: a project bar: its notice near white with an outline, its button captioned like the join buttons.
    void set_project_ink(bool project);
    void set_pause_notice(const godot::String& text);
    // Replaces the Resume Game caption under the banner, with its tooltip; an empty text restores it. The button carries
    // the replacement as its "caption" meta and the overlay the notice as "notice", for the GPU cases.
    void set_resume_caption(const godot::String& text, const godot::String& tooltip = godot::String());
    // Whether the Resume Game button takes a press; a refused one is drawn grey (TM-08 tint) and ignores the pointer.
    void set_resume_enabled(bool enabled);
    // RP-06..RP-08: the retreat countdown line at the tactical countdown position; an empty text hides it.
    void show_countdown(const godot::String& text, const godot::Color& colour, double x_share, double y_share);
    // WGEP-173: the strategic map's stacked production countdown lines, the first at (x_share, y_share) and each next one
    // `spacing_share` of the height lower, in the banner font; an empty vector hides them.
    struct CountdownLine {
        godot::String text;
        godot::Color colour;
        friend bool operator==(const CountdownLine&, const CountdownLine&) = default;
    };
    void show_countdown_lines(std::vector<CountdownLine> lines, double x_share, double y_share, double spacing_share);
    void show_begin(bool ready);
    void _input(const godot::Ref<godot::InputEvent>& event) override;
    [[nodiscard]] bool paused_shown() const { return paused_; }
    // #10655: what the shown top bars (shell art, caption and button) cover, in viewport pixels, so that the chat window can
    // stay clear of them. Every overlay counts: the pause, loading, "Spectating" and "Battle in progress" bars.
    [[nodiscard]] static std::optional<godot::Rect2> shown_top_bar();
    // BEP-03: the end panel for the result; nullopt hides it.
    void show_end(std::optional<bool> won);
    void set_results(const presentation::ui::BattleResults& results);
    void allow_save_replay(bool allowed);
    void save_replay();
    void _notification(int what);

    // A shown control's rect in viewport pixels: "message", "resume", "quit" or "end_panel".
    [[nodiscard]] std::optional<godot::Rect2> control_rect(std::string_view name) const;
    [[nodiscard]] std::string report_json() const;

protected:
    static void _bind_methods() {}

private:
    void relayout();
    void layout_countdown();
    void layout_countdown_lines();
    void layout_results();
    void scroll_your(double value);
    void scroll_enemy(double value);
    [[nodiscard]] KitTextStyle text_style(const Font& font, const godot::Color& colour, int& pixels) const;
    [[nodiscard]] float text_width(const Font& font, int pixels, const godot::String& text) const;

    Style style_;
    godot::String pause_notice_;
    godot::String resume_caption_;
    std::optional<bool> message_;
    bool paused_{};
    bool project_ink_{};
    bool resume_enabled_{true};
    bool ready_{};
    std::optional<bool> ended_;
    KitText message_text_;
    KitText banner_text_;
    KitText countdown_text_;
    godot::String countdown_;
    godot::Color countdown_colour_;
    double countdown_x_{}, countdown_y_{};
    godot::Rect2 countdown_rect_;
    int countdown_pixels_{};
    std::vector<CountdownLine> lines_;
    std::deque<KitText> lines_text_; // not movable: a deque grows without moving its elements
    double lines_x_{}, lines_y_{}, lines_spacing_{};
    KitText title_text_;
    godot::Rect2 message_rect_;
    godot::Rect2 banner_rect_;
    godot::Rect2 shell_rect_; // #10655: the drawn bounds of the authored pause shell
    godot::Rect2 panel_rect_;
    int message_pixels_{};
    EawrOverlayButton* resume_{};
    std::function<void()> begin_action_;
    EawrOverlayButton* quit_{};
    godot::Control* panel_{};
    EawrUiLabel* result_status_{};
    double result_losses_top_{};
    std::optional<BuiltDialog> result_dialog_;
    bool save_replay_allowed_{};
    godot::CanvasLayer* save_screen_{};
    int64_t save_screen_id_{};
    presentation::ui::BattleResults results_;
    std::array<std::size_t, 2> result_scroll_{};
    godot::Vector2 laid_out_{-1.0F, -1.0F};
    godot::Vector2 result_built_size_{};
    // Draws the pause shell's meshes at `pause_shell_at_`, or hides them without one.
    void draw_pause_shell();
    std::vector<godot::RID> pause_items_;
    std::optional<presentation::ui::ShellPlacement> pause_shell_at_;
    double pause_effect_time_{}; // seconds on the shell's scroll clock (HCB-M5)
    godot::Ref<godot::CanvasItemMaterial> pause_additive_;
};

} // namespace eawr::presentation::godot_backend
