#pragma once
#include "galactic_mode.hpp"
#include "galactic_queue_strip.hpp"
#include "planet_hud.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/presentation/ui/build_tray_body.hpp"
#include "eawr/presentation/ui/build_tray_files.hpp"
#include "eawr/presentation/ui/build_tray_geometry.hpp"
#include "eawr/presentation/ui/build_tray_model.hpp"
#include "eawr/presentation/ui/shell_art_edit.hpp"

#include <godot_cpp/classes/canvas_item_material.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/rect2.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <array>
#include <cstddef>
#include <map>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {
class EawrHudButton;
class EawrHudText;
class EawrUiHitMask;

// The galactic build tray (docs/ui/galactic-build-tray.md, GBT-01 to GBT-03, GBT-06, GBT-10). For a planet
// with build choices a handle appears above the bar (`+N` when the bar omits N choices, the caption alone when it
// omits none); the handle opens a panel that grows upward and lists the whole choice list grouped by the model of
// build_tray_model.hpp. The bar, its slot mapping and the choice list are never touched: this only draws on top.
// Entries are copies of the bar's own production button, so they take on the mod's look; the panel wears the bar's
// own shell art and colour, and its close button is the mod's own close button (GBT-07, GBT-10).
//
// Replace bar (GBT-15 to GBT-18, GBT-27, galactic_build_tray_replace.cpp): the tray takes the slots' place, with or
// without a planet selected. It always shows two rows (the handle expands it), is only as wide as they need, keeps the original slot controls alive but unseen
// (stories and tutorials name them), and carries the controls above the bar up on its top edge. Any layout error leaves
// the original bar.
class GalacticBuildTray final {
public:
    GalacticBuildTray();
    ~GalacticBuildTray();

    // Called every HUD update after the bar has been refreshed.
    void service(GalacticMode::State& state);
    // GBT-19: the queue strip stands in for the bar's queue slots while the tray places it.
    [[nodiscard]] bool queue_strip_active() const { return queue_strip_.active(); }
    // GBT-21: what stands behind the strip's "+N" slot under `control`, for its hover card (empty over anything else).
    [[nodiscard]] std::vector<std::pair<sim::galactic::TypeId, std::size_t>> overflow_under(GalacticMode::State& state,
        const godot::Control* control) {
        return queue_strip_.overflow_under(state, control);
    }
    // The queued entry of the strip slot under `control`, for the queue hover. Valid until the next call.
    [[nodiscard]] const viewer::galactic::QueueComponent* queue_row_under(GalacticMode::State& state, const godot::Control* control) {
        return queue_strip_.row_under(state, control);
    }
    [[nodiscard]] godot::Control* queue_slot_holding(const std::uint64_t build_id) const { return queue_strip_.slot_holding(build_id); }
    // GBT-18: moves the planet info button, with the planet card that stands on it, clear of the replacing tray. The
    // planet view's HUD places the button anew in every update, so this runs right after it has done so.
    void lift_planet_info(GalacticMode::State& state);
    // GBT-14: how far the space and the land queue strips are lifted this frame (pixels), for the report.
    [[nodiscard]] const std::array<float, 2>& queue_lifts() const { return lifts_; }

    // The tray entry under `control`, for the hover and encyclopedia lookup. Valid until the next service().
    [[nodiscard]] const viewer::galactic::BuildChoiceComponent* choice_under(const godot::Control* control) const;

    // #8029: the pointer is over one of the tray's own controls (the open panel, its close mark, the handle). The ground
    // input sits above the HUD's input mask and takes the pointer over the planet-view buttons, so it asks this first.
    [[nodiscard]] bool holds(godot::Vector2 point) const;
    // Counts a mouse button, wheel or held-button motion event the planet view received over the tray (it must stay 0).
    void note_world_event(const godot::Ref<godot::InputEvent>& event);

    [[nodiscard]] bool open() const { return open_; }
    // GBT-07: the tray key acts like a click on the handle; it does nothing while no handle is shown (or the HUD is
    // hidden, which hides the handle). `keycode` is the pressed physical key without modifiers. The bound key's name
    // is resolved to a keycode once per binding change; a name the engine does not know falls back to Tab. Returns
    // whether the key was used.
    bool toggle_from_key(std::int64_t keycode);
    [[nodiscard]] bool handle_visible() const;
    [[nodiscard]] std::string report_json() const;

private:
    struct Entry final {
        EawrHudButton* button{};
        EawrHudText* price{};
        viewer::galactic::BuildChoiceComponent choice;
        bool shown{};
    };

    // What the last layout was made from; an unchanged key and choice list leave the controls as they are.
    struct LayoutKey final {
        std::uint64_t planet{};
        bool space_tab{};
        float ui{};
        godot::Vector2 view;
        godot::Rect2 bar, handle;
        bool replacing{}, expanded{};
        bool row_between{};  // GBT-28
        friend bool operator==(const LayoutKey&, const LayoutKey&) = default;
    };

    // What the handle was last made from; with an unchanged key and choice list the handle and bar box stay as they are.
    struct HandleKey final {
        std::uint64_t planet{};
        bool space_tab{};
        float ui{};
        godot::Vector2 view;
        std::size_t slots{};
        bool replacing{};
        bool empty{};
        friend bool operator==(const HandleKey&, const HandleKey&) = default;
    };

    // What both layouts group and measure (GBT-04 to GBT-06).
    struct Grouping final {
        std::vector<presentation::ui::build_tray::Group> fine, broad;
        std::vector<presentation::ui::build_tray::Group> narrow;  // `fine` as GBT-25 may break it out of `broad`
        presentation::ui::build_tray::PackOptions options;
        presentation::ui::build_tray::Metrics full, compact;  // panel_width is the caller's
        const data::ui::CommandBarComponent* header_component{};
        const data::ui::ShellAnchor* header_anchor{};
    };

    // A control the replacing tray moved: where the bar put it, where it is now and, when it was moved into the tray's
    // layer to draw and take the pointer above the planet view, where it came from.
    struct Moved final {
        godot::Control* control{};
        godot::Vector2 base;
        std::optional<godot::Vector2> applied;
        godot::Node* parent{};
        int index{-1};
        // The bar may place a control again at any time: its new place becomes the base.
        void note() { if (!applied || control->get_position() != *applied) base = control->get_position(); }
        void move_to(const godot::Vector2& target) {
            if (control->get_position() != target) control->set_position(target);
            applied = target;
        }
    };

    void update(GalacticMode::State& state);
    void lift_queue_strips(GalacticMode::State& state);
    void load_layout(GalacticMode::State& state);
    void report_layout_error();
    void load(GalacticMode::State& state);
    // `keep_replaced`: the tray is only laid out again, so the replaced bar stays as it is.
    void hide_all(bool keep_replaced = false);
    void ensure_controls(GalacticMode::State& state);
    [[nodiscard]] godot::Control* tray_layer(GalacticMode::State& state);
    void style_handle(GalacticMode::State& state, const data::ui::CommandBarComponent& component,
        const data::ui::ShellAnchor& anchor);
    void place_handle(GalacticMode::State& state, const godot::Rect2& bar);
    void layout_tray(GalacticMode::State& state, const godot::Rect2& bar);
    // None when the entry template is missing: no tray.
    [[nodiscard]] std::optional<Grouping> group_choices(GalacticMode::State& state, float header_gap_share);
    // A group's header: its class text, else its caption key's text, else words from its name (GBT-05).
    [[nodiscard]] std::string caption_text(const GalacticMode::State& state,
        const presentation::ui::build_tray::Group& group) const;
    // The entries, headers and dividers of a placed panel.
    void show_choices(GalacticMode::State& state, const Grouping& grouping,
        const presentation::ui::build_tray::TrayGeometry& geometry,
        const std::vector<presentation::ui::build_tray::Group>& groups, float entry_scale);
    // The height the tray may grow to above `bottom` (the layout's top limit).
    [[nodiscard]] float free_height(GalacticMode::State& state, float bottom) const;
    void show_panel(GalacticMode::State& state, const godot::Rect2& panel, const godot::Rect2& bar);
    void report_lost(GalacticMode::State& state);

    // ---- Replace bar (galactic_build_tray_replace.cpp) ----
    [[nodiscard]] bool replace_wanted() const;
    // GBT-15 to GBT-17: lays out the replacing tray; false when it cannot be built (the original bar stays).
    [[nodiscard]] bool layout_replaced(GalacticMode::State& state);
    // Every frame: the unseen slots, the queue strip, the riding controls and the bar art.
    void follow_replaced(GalacticMode::State& state);
    // GBT-15: the queue strip rests on the tray's top edge `edge`, between `left` and `right`, leaving `centre_gap` free
    // in the middle for the handle; returns the strip's height. This is the seam for the tray's own queue strip.
    [[nodiscard]] float place_queue_strip(GalacticMode::State& state, float left, float right, float edge, float centre_gap);
    void remember_queue_buttons(GalacticMode::State& state);
    void follow_slots(GalacticMode::State& state);
    // `strip_top`: the top of the queue strip and the handle.
    void ride_controls(GalacticMode::State& state, float strip_top);
    // GBT-28, GBT-29: finds the row that stands between or under the bar's own queues, again only when the bar or what it shows changed.
    void find_row_between(GalacticMode::State& state, const godot::Rect2& grid);
    // The authored boxes (command bar pixels) of the shown controls that may ride, with their names and controls.
    [[nodiscard]] std::vector<presentation::ui::build_tray::Box> candidate_boxes(GalacticMode::State& state,
        std::vector<std::pair<std::string, godot::Control*>>& visible) const;
    [[nodiscard]] std::uint64_t visible_candidates(std::uint64_t seed) const;
    // GBT-28 holds for a tray as wide as the slot box: a narrowed one (GBT-16, GBT-24) has its middle elsewhere.
    [[nodiscard]] bool beside_row(const float tray_width) const { return row_between_ && tray_width >= full_width_ - 0.5F; }
    // GBT-29: the row under the bar's own queues, on the same terms.
    [[nodiscard]] bool under_row(const float tray_width) const { return row_under_ && tray_width >= full_width_ - 0.5F; }
    // How far the tray's panel and handle push that row up (0 or less).
    [[nodiscard]] float under_row_rise(float margin) const;
    // GBT-18: whether the moved art takes the pointer at `point` (command bar pixels), as the authored art does there.
    [[nodiscard]] bool riding_art_hit(const godot::Vector2& point) const;
    void list_candidates(GalacticMode::State& state);
    void release_riding();
    void draw_riding_art(GalacticMode::State& state, const std::vector<presentation::ui::ShellRect>& bands, float rise);
    void clear_riding_art();
    void restore_bar();
    void place_replaced_handle(GalacticMode::State& state);
    // The box of the production slots as the bar placed them (GBT-17); the slots are remembered on the way.
    [[nodiscard]] std::optional<godot::Rect2> replaced_grid(GalacticMode::State& state, const godot::Vector2& slot_size);
    // GHUDL-24, as the bar's slot: the mouse-over art is added over the card unless the component swaps textures.
    static void set_card_hover(GalacticMode::State& state, EawrHudButton& button,
        const data::ui::CommandBarComponent& component);
    void style_entry(GalacticMode::State& state, Entry& entry, const viewer::galactic::BuildChoiceComponent& choice,
        const godot::Rect2& rect, float entry_scale);
    // GBT-10: the panel's back and frame, from the bar's shell art under and above `bar` (Back_Source Bar) or from
    // Back_Component.
    void draw_backdrop(GalacticMode::State& state, const godot::Rect2& bar);
    void clear_backdrop();
    // GBT-06: the panel's width; Auto is the whole span from the bar box's left edge to the planet info card.
    [[nodiscard]] float panel_width(GalacticMode::State& state, const godot::Rect2& bar) const;
    [[nodiscard]] bool enabled() const;

    GalacticMode::State* state_{};
    // GBT-19 to GBT-23. The replacing tray places it each update (queue_strip_.place with its span and top edge).
    GalacticQueueStrip queue_strip_;
    bool layout_loaded_{};
    std::optional<std::string> layout_error_; // reported on first use, never while the switch is off
    bool layout_error_reported_{};
    bool loaded_{};
    std::optional<presentation::ui::build_tray::TrayLayout> layout_;
    presentation::ui::build_tray::TrayGroups groups_;
    presentation::ui::build_tray::CategoryEnum categories_;
    presentation::ui::build_tray::TypeIndex types_;
    std::size_t type_count_{};

    godot::Control* layer_{}; // the tray's layer over the HUD shells (#8029)
    godot::Control* panel_{};
    godot::TextureRect* panel_back_{};
    godot::TextureRect* panel_frame_{};
    EawrHudButton* handle_{};
    EawrHudText* handle_text_{};
    // GBT-14: each queue button's place as the bar put it and as last lifted, so a lift never accumulates and a bar
    // that re-places a button (its cached key changed) is followed.
    // Built once from State::queue_buttons (they are made once with the bar); no per-frame allocation or lookup.
    struct Lifted final {
        godot::Control* button{};
        std::size_t domain{};  // index into State::queue_buttons: 0 land, 1 space
        godot::Vector2 base;
        std::optional<godot::Vector2> applied;
    };
    std::vector<Lifted> lifted_;
    std::uint64_t lifted_for_{}; // the instance id of the command bar whose buttons lifted_ holds (no address reuse)
    std::array<float, 2> lifts_{}; // [space, land]
    // The panel's back and frame canvas items (Back_Source Bar), one per sampled shell mesh, in the bar's order.
    std::vector<godot::RID> backdrop_items_;
    // MeshAlphaScroll copies in the backdrop (#10058): each moves with the bar's HUD clock, set every frame.
    std::vector<godot::Ref<godot::ShaderMaterial>> backdrop_scroll_;
    godot::Ref<godot::CanvasItemMaterial> additive_;
    std::string backdrop_source_;        // bar, component or none, for the report
    std::size_t back_layers_{}, frame_layers_{};
    std::size_t back_rows_{}; // rows of the back's art down the panel: 1 = one stretched sample, more = a repeating pattern (#10058)
    godot::Vector2 back_sample_; // the back's sampled span of the bar, screen x (from, to), for the report (#7952)
    std::vector<Entry> entries_;
    std::vector<EawrHudText*> headers_;
    std::vector<godot::TextureRect*> dividers_;
    bool open_{};
    std::size_t omitted_{};
    std::size_t omitted_by_layout_{};
    float header_line_{};  // the line the header labels draw (the strip height at either size step), for the report
    bool compact_{};
    bool broad_rows_{}; // the last layout fell back to the broad category rows (GBT-05, legacy #8361)
    bool handle_docked_{};
    bool dock_warned_{};
    std::uint64_t handle_presses_{};
    std::uint64_t key_presses_{};
    std::uint64_t world_events_over_tray_{}; // #8029
    std::string bound_key_;          // the binding text the keycode below was resolved from
    std::int64_t bound_keycode_{};
    std::size_t groups_shown_{};
    std::size_t rows_shown_{};
    std::size_t entries_shown_{};
    godot::Rect2 panel_rect_, handle_rect_;

    bool replacing_{};          // the replacing tray is up: the slots are unseen
    bool replace_failed_warned_{};
    std::optional<godot::Rect2> grid_;
    std::vector<Moved> slots_;  // the production slot controls; one per State::choice_buttons entry with a control
    std::vector<std::string> slot_names_; // as slots_
    std::uint64_t slots_for_{}; // the instance id of the command bar slots_ was read from
    std::vector<presentation::ui::build_tray::Box> slot_boxes_; // as slots_: what slot_box_ was worked out from
    godot::Vector2 slot_box_size_;
    std::optional<godot::Rect2> slot_box_;
    bool fallback_handle_placed_{}; // the add-on handle of a bar the tray could not replace is placed once per key
    std::vector<Moved> riders_; // the controls riding on the tray
    // The bar's controls that may ride, by anchor name; listed again only when the bar gains controls.
    std::vector<std::pair<std::string, godot::Control*>> candidates_;
    std::uint64_t candidates_for_{};
    std::size_t candidates_buttons_{};
    godot::Control* riding_layer_{};
    EawrUiHitMask* riding_art_{};
    std::vector<godot::RID> riding_items_;
    std::vector<godot::Ref<godot::ShaderMaterial>> riding_scroll_;
    std::uint64_t riding_key_{};
    std::uint64_t row_key_{};
    std::optional<presentation::ui::build_tray::RowBetweenQueues> row_between_; // GBT-28
    std::optional<presentation::ui::build_tray::Box> row_under_; // GBT-29
    std::array<godot::Rect2, 2> joint_sides_; // GBT-29: the same beside the tray, under the ends of a plate that rode up whole
    godot::Rect2 joint_; // GBT-28: the tray's back between its top edge and the row that rode up (command bar pixels)
    std::vector<presentation::ui::ShellRect> ride_holes_;  // authored areas of the art that rode up (shell units)
    std::vector<presentation::ui::build_tray::Box> obstacles_; // what the planet info button clears
    godot::RID arrow_item_;
    std::size_t hidden_{};      // choices the collapsed rows leave out
    std::string shown_count_;   // the replacing handle's "+N"; empty while it shows the arrow
    float border_{}, foot_{}, normal_width_{}, max_width_{}, full_width_{}, strip_height_{}, riding_dy_{}, planet_info_lift_{};
    std::optional<LayoutKey> shown_key_;
    std::optional<HandleKey> handle_key_;
    std::vector<viewer::galactic::BuildChoiceComponent> handle_choices_;
    std::optional<godot::Rect2> bar_;
    std::optional<std::pair<std::uint64_t, std::size_t>> lost_reported_;
    std::vector<viewer::galactic::BuildChoiceComponent> shown_choices_;
};

} // namespace eawr::presentation::godot_backend
