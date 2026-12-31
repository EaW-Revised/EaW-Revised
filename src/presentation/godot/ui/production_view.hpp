#pragma once

// #530 (docs/behaviour/space-purchasing.md PU-63 to PU-68): the command bar's station production
// in Godot, besides the build buttons (which take the unit card slots, unit_cards_view.hpp). The
// engine-free presentation::ui production layouts say what to show; this draws it:
//
// - the build queue slots `tqueue00..09`: the queued type's icon (i_button_temporary.tga without
//   one) at its texture's size around the bone, tinted with GameConstants Right_Queue_Tint, and on
//   the front entry of each queue its "<n>%" in the slot's font; a right release on a queued slot
//   cancels that entry (PU-63, PU-64);
// - the credits `Text_Credits_tactical`: the money icon and the whole credits, right-justified
//   (PU-65);
// - the reinforcements button `b_reinforcement`, which opens and closes the reinforcement pane
//   (PU-66, PU-67): the `i_main_reinforce` shell anchored at the top left of the screen, one slot per
//   pooled type with "x<n>", greyed when its population does not fit, the population "<used>/<cap>"
//   and the close button. A left press on an enabled slot starts placing that type (PU-68).

#include "ui/kit.hpp"
#include "ui/build_queue_dial.hpp"
#include "ui/hud_icon_text.hpp"
#include "ui/hud_timer.hpp"

#include "eawr/presentation/ui/fonts.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/production.hpp"

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/texture2d.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {

class EawrProductionPanel final : public godot::Control {
    GDCLASS(EawrProductionPanel, godot::Control)

public:
    // One component's text font and its GDI cell at a glyph height.
    struct TextFont final {
        godot::Ref<godot::Font> font;
        std::function<presentation::ui::TextCell(std::int32_t glyph_height)> cell;
    };
    struct Setup final {
        std::vector<presentation::ui::HudQueueSlot> queue;
        std::optional<presentation::ui::HudIconText> credits;
        godot::Ref<godot::Font> credits_font;
        std::function<presentation::ui::TextCell(std::int32_t)> credits_cell;
        std::optional<presentation::ui::HudIconText> population;
        godot::Ref<godot::Font> population_font;
        std::function<presentation::ui::TextCell(std::int32_t)> population_cell;
        std::optional<presentation::ui::HudIconText> tactical_tech;
        godot::Ref<godot::Font> tech_font;
        std::function<presentation::ui::TextCell(std::int32_t)> tech_cell;
        std::string tech_label;
        std::optional<presentation::ui::HudTimerStyle> reinforcement_counter;
        std::optional<presentation::ui::HudTimerStyle> garrison_respawn_counter;
        std::optional<presentation::ui::HudShellButton> reinforce;
        std::optional<presentation::ui::HudReinforcePane> pane;
        bool land_population_header{};
        std::optional<data::ui::Rgba8> queue_tint; // GameConstants Right_Queue_Tint
        std::function<godot::Ref<godot::Texture2D>(const std::string& texture)> texture;
        // The same lookup without a warning when the texture is missing: FoC names the credits
        // icon i_icon_money_big.tga, which no FoC archive holds (PU-65).
        std::function<godot::Ref<godot::Texture2D>(const std::string& texture)> optional_texture;
        std::function<std::string(const std::string& type)> icon; // a type's Icon_Name
        std::vector<TextFont> queue_fonts; // one per queue slot; empty for a slot without a text
        TextFont pool_font, pane_population_font, close_font;
        std::function<presentation::ui::ShellPlacement()> placement;
        std::function<presentation::ui::ReferenceSpace()> space;
    };
    struct QueueView final {
        std::size_t component{};
        std::string type;
        double progress{1.0};
        std::optional<std::string> percent;
        std::uint64_t entry_id{};
        std::size_t count{1}, hidden{};
        std::int64_t refund{};
        bool stacked{};
        bool operator==(const QueueView&) const = default;
    };
    struct PoolView final {
        std::size_t slot{};
        std::string type;
        std::string text;
        bool enabled{};
        bool operator==(const PoolView&) const = default;
    };
    struct View final {
        std::vector<QueueView> queue;
        std::optional<std::string> credits;
        // #9403: the credits as shown (digit-grouped); empty draws `credits`. The report keeps the plain figure.
        std::string credits_shown;
        std::vector<PoolView> pool;
        std::string population;
        std::string tactical_population;
        std::optional<presentation::ui::TacticalTechView> tactical_tech;
        std::optional<double> reinforcement_progress;
        std::optional<double> garrison_progress;
        std::size_t rows{};
        bool reinforcement_allowed{true}; // WR-07/19: permission, command bar, pending victory
        std::uint64_t notifications{};
        double notification_seconds{};
        std::string refusal; // #7190: the plain label of the reason the simulation refused the last drop; empty for none
        bool operator==(const View&) const = default;
    };

    EawrProductionPanel();
    ~EawrProductionPanel() override;
    void setup(Setup setup);
    void show(const View& view, double seconds = 0.0);
    // A right release on queued component `component` (tqueueNN).
    void set_cancel(std::function<void(std::size_t component, std::uint64_t entry_id)> cancel) { cancel_ = std::move(cancel); }
    // A left press on pool slot `slot` of the open pane.
    void set_pick(std::function<void(std::size_t slot)> pick) { pick_ = std::move(pick); }
    void set_open(std::function<void()> open) { open_ = std::move(open); }
    void set_drag(std::function<void(godot::Vector2)> move, std::function<void(godot::Vector2)> drop,
                  std::function<void(godot::Vector2, bool)> right, std::function<void(double)> wheel = {}) {
        drag_move_ = std::move(move);
        drag_drop_ = std::move(drop);
        drag_right_ = std::move(right);
        drag_wheel_ = std::move(wheel);
    }
    [[nodiscard]] bool pane_open() const noexcept { return pane_open_; }
    // CU-13: an enabled pool slot of the open pane under the pointer, its component authored Drag_And_Drop.
    [[nodiscard]] bool pointer_can_grab() const;
    // WR-93: the reinforcements button, or while the pane is open its close button or one of its shown slots.
    [[nodiscard]] bool returns_drag(const godot::Vector2& point) const;
    void set_pane_open(bool open);
    // PU-70: one press of the reinforcements button (the REINFORCE key): opens or closes the pane while the button is enabled.
    void press_reinforce();
    using Hover = presentation::ui::ProductionHover;
    // PU-73: input admission stays here, beside the pool drag's capture.
    [[nodiscard]] const Hover* hovered_entry() const;

    // Where scripted hud=<name> gestures point: tqueueNN, b_reinforcement, r_close, r_RRCC.
    [[nodiscard]] std::optional<godot::Rect2> control_rect(const std::string& name) const;
    // The "production" object of the HUD report.
    [[nodiscard]] std::string report_json() const;

    bool _has_point(const godot::Vector2& point) const override;
    void _gui_input(const godot::Ref<godot::InputEvent>& event) override;
    void _draw() override;
    void _notification(int what);

protected:
    static void _bind_methods() {}

private:
    enum class Hit : std::uint8_t { queue, reinforce, close, pool };
    std::function<void(godot::Vector2)> drag_move_;
    std::function<void(godot::Vector2)> drag_drop_;
    std::function<void(godot::Vector2, bool)> drag_right_;
    std::function<void(double)> drag_wheel_;
    bool dragging_pool_{};
    struct Target final {
        Hit kind{Hit::queue};
        std::size_t index{};
        std::uint64_t entry_id{};
    };
    [[nodiscard]] godot::Rect2 screen(const data::ui::ReferenceRect& rect) const;
    [[nodiscard]] godot::Rect2 pane_screen(const data::ui::ReferenceRect& rect) const;
    [[nodiscard]] presentation::ui::ShellPlacement pane_placement() const;
    [[nodiscard]] data::ui::ReferenceRect close_rect() const;
    // Whether the open pane's art has a MeshAlphaScroll mesh (HCB-M1), which is redrawn every frame.
    [[nodiscard]] bool pane_scrolls() const;
    [[nodiscard]] std::optional<Target> target_at(const godot::Vector2& point) const;
    // WR-94: the open pane's art, which takes the pointer like any command bar part.
    [[nodiscard]] bool on_pane_art(const godot::Vector2& point) const;
    void refresh_hover();
    [[nodiscard]] godot::Ref<godot::Texture2D> icon_texture(const std::string& type, std::string* name = nullptr) const;
    void draw_text(KitText& text, const TextFont& font, const godot::String& value, const godot::Rect2& box,
                   godot::HorizontalAlignment align, const data::ui::Rgba8& colour, std::int32_t points, bool outline,
                   bool emboss = false);
    void update_text();
    void update_queue_shadows();
    void prepare_art();
    void place_art();
    void show_button(std::size_t layer, bool visible, float level, bool shifted);
    void draw_dial(std::size_t component, double completion);
    [[nodiscard]] bool reinforce_enabled() const noexcept;
    [[nodiscard]] double flash_level() const noexcept;

    Setup setup_;
    View view_;
    bool pane_open_{};
    double effect_time_{}; // seconds on the pane art's scroll clock (HCB-M5)
    std::function<void(std::size_t, std::uint64_t)> cancel_;
    std::function<void(std::size_t)> pick_;
    std::function<void()> open_;
    std::optional<Target> pressed_;
    std::optional<Target> hover_target_;
    presentation::ui::ProductionHoverCache hover_;
    bool pressed_right_{};
    bool hovered_reinforce_{};
    bool hovered_close_{};
    std::array<godot::Ref<godot::Texture2D>, 3> close_art_;
    std::optional<godot::Rect2> close_art_rect_;
    double seconds_{};
    std::optional<double> flash_start_;
    double pressed_seconds_{-1.0};
    godot::RID button_item_;
    godot::RID additive_item_;
    godot::Ref<godot::Material> additive_material_;
    struct ButtonArt {
        godot::RID item;
        godot::Ref<godot::Texture2D> texture;
    };
    std::array<ButtonArt, 6> button_art_;
    struct DialArt {
        godot::RID item;
        godot::Ref<godot::Texture2D> texture;
        godot::Ref<godot::ShaderMaterial> material;
    };
    std::vector<DialArt> dial_art_;
    std::vector<godot::Ref<godot::Texture2D>> queue_icons_;
    struct QueueShadow {
        godot::Ref<godot::Texture2D> texture;
        godot::Vector2 origin;
    };
    std::vector<QueueShadow> queue_shadows_;
    std::vector<godot::Rect2> queue_behind_, shadow_probe_;
    double shadow_delay_{};
    struct CountLabel {
        std::size_t count{}, hidden{};
        godot::Rect2 box;
        bool valid{};
    };
    std::vector<CountLabel> count_labels_;
    bool shadows_dirty_{true};
    BuildQueueDialRenderer dial_renderer_;
    std::optional<presentation::ui::ShellPlacement> art_placement_;
    std::uint64_t art_builds_{};
    std::uint64_t art_frames_{};
    std::uint64_t warmed_art_frames_{};
    std::size_t art_allocations_{};
    std::size_t art_buffer_work_{};
    bool allocation_probe_{};
    bool reinforce_drawn_{};
    bool reinforce_selected_drawn_{};
    bool reinforce_shifted_{};
    bool reinforce_hover_drawn_{};
    bool flash_drawn_{};
    std::uint64_t flashes_started_{};
    std::uint64_t flash_frames_{};
    std::uint32_t dials_drawn_{};
    std::vector<std::unique_ptr<KitText>> queue_texts_, queue_counts_;
    std::vector<std::unique_ptr<KitText>> pool_texts_;
    KitText population_text_;
    godot::Rect2 pane_population_rect_;
    KitText refusal_text_;
    HudIconTextRenderer tactical_credits_;
    HudIconTextRenderer tactical_population_;
    HudIconTextRenderer tactical_tech_;
    std::string tech_text_;
    HudTimerRenderer reinforcement_timer_, garrison_timer_;
    bool garrison_timer_created_{};
    KitText close_text_;
    godot::Vector2 laid_out_{-1.0F, -1.0F};
    std::uint64_t cancels_{};
    std::uint64_t picks_{};
    std::uint64_t toggles_{};
};

} // namespace eawr::presentation::godot_backend
