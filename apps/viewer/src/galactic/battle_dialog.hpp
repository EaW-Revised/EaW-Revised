#pragma once
#include "battle_dialog_model.hpp"
#include "forecast_card.hpp"
#include <godot_cpp/classes/base_button.hpp>
#include <godot_cpp/classes/font.hpp>
#include "pending_battle_hud.hpp"
#include "ui/dialog_builder.hpp"
#include "ui/battle_overlay.hpp"
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/label.hpp>
#include <map>
#include <memory>
#include <string>

namespace eawr::presentation::godot_backend {

// Presentation adapter: mounted dialog geometry/skin, conflict-scoped callbacks.
// The caller owns pause lifetime, authoritative choices and summary music.
class BattleDialog final {
public:
    struct Style {
        std::function<BuiltDialog(std::string_view, godot::Vector2)> dialog;
        std::function<BuiltPendingBattleHud(godot::Vector2, bool, bool, bool, bool)> pending; // size, single, passive, join, land
        std::function<std::string(std::string_view)> text;
        std::function<godot::Ref<godot::Texture2D>(std::string_view)> texture;
        std::function<void(bool, bool)> pending_click_sound;
        campaign::ForecastDisplay skin;
        godot::Ref<godot::Font> face, verdict_face, count_face;
        godot::Color ink{1, 1, 1};
        float body_underlay{};
        bool plain_headers{};
        std::function<std::optional<godot::Vector2>()> advisor_point;
        std::function<void(bool)> card_sound;
        std::function<std::string(std::string_view)> forecast_text;
    };
    BattleDialog(godot::Control& parent, Style style,
        std::function<bool(std::uint64_t, viewer::galactic::BattleChoice)> choice);
    ~BattleDialog();
    void forecast_status(std::uint64_t conflict, std::string_view status);
    void present(viewer::galactic::BattleDialogView view);
    // #10366: a loaded game is a new timeline; forget the shown prompt and its press state, also for the same conflict id.
    void restart();
    void service_layout(double delta = 0, bool menu_open = false);
    [[nodiscard]] bool forecast_visible() const { return forecast_panel_ && forecast_panel_->is_visible_in_tree(); }
    [[nodiscard]] const campaign::ForecastTicket& drawn_forecast() const { return drawn_; }
    [[nodiscard]] bool visible() const;
    [[nodiscard]] bool blocks_world(godot::Vector2 point) const;
    // The local watch control reuses an authored join-button rectangle.
    [[nodiscard]] const viewer::galactic::BattleDialogView& view() const { return view_; }
    [[nodiscard]] std::string report_json() const;
    void scroll(std::size_t side, double value);
    // Keyboard and acceptance drivers share the button's permission/latch.
    void activate(viewer::galactic::BattleChoice choice, bool pointer_choice = false);
    // #8802: a press on a disabled prompt button (Godot never emits `pressed` for it); `choice` is a BattleChoice value.
    void disabled_press(godot::Ref<godot::InputEvent> event, int64_t choice);
    // #8802: told of every press the dialog did not dispatch (conflict, choice, already sent) for the vote trace.
    void set_refused_press(std::function<void(std::uint64_t, viewer::galactic::BattleChoice, bool)> refused) { refused_ = std::move(refused); }
private:
    void show_notice();
    void refresh_forecast();
    void service_forecast(double delta, bool menu_open);
    viewer::galactic::ForecastHover hover_;
    campaign::ForecastTicket drawn_;
    godot::BaseButton* forecast_button_{};
    std::uint64_t forecast_conflict_{};
    std::string_view ticket_status_, card_status_;
    void card_status(std::string_view stage);
    bool forecast_dirty_{};
    godot::Control* forecast_panel_{};
    void rebuild();
    std::vector<BuiltGadget>& gadgets();
    const std::vector<BuiltGadget>& gadgets() const;
    void refresh();
    void toggle_advanced();
    void caption(BuiltGadget& gadget, std::string_view value);
    Style style_;
    std::function<bool(std::uint64_t, viewer::galactic::BattleChoice)> choice_;
    std::function<void(std::uint64_t, viewer::galactic::BattleChoice, bool)> refused_;
    // #10375: the conflict whose prompt this seat dismissed with "Stay out" or "Watch battle".
    std::uint64_t dismissed_conflict_{};
    viewer::galactic::BattleClickRefusal pressed_refusal_{}; // #8802: the reason of the last dead press of this prompt
    godot::Control* root_{};
    godot::Label* advisor_{};
    std::optional<BuiltDialog> dialog_;
    std::optional<BuiltPendingBattleHud> pending_;
    std::vector<EawrOverlayButton*> relays_;
    viewer::galactic::BattleDialogView view_;
    std::array<std::size_t, 2> scroll_{};
    std::array<std::array<EawrUiLabel*, 5>, 2> hero_counts_{};
    std::array<std::array<EawrUiLabel*, 12>, 2> unit_counts_{};
    godot::Vector2 size_;
    double listed_at_{-1};
    bool advanced_{true}, submitted_{};
    bool summary_rows_dirty_{true};
    std::map<std::string, std::string> graph_state_; // last applied centre-graph key per graph (change-gated)
    std::uint64_t summary_refreshes_{};
    std::uint64_t choices_{}, rebuilds_{}, dead_presses_{}; // #8802: presses the dialog explained instead of dispatching
};
}
