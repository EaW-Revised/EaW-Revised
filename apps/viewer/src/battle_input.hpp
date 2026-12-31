#pragma once

#include "live_session_view.hpp"
#include "battle_cursor.hpp"
#include "station_cards.hpp"
#include "eawr/presentation/ui/cursors.hpp"
#include "battle_camera.hpp"
#include "battle_scene.hpp"
#include "load_job.hpp"
#include "world_ui_view.hpp"
#include "eawr/presentation/audio/command_cues.hpp"
#include "eawr/diagnostics/owner_census.hpp"

#include "eawr/presentation/camera/controller.hpp"
#include "eawr/presentation/ui/ability_buttons.hpp"
#include "eawr/presentation/ui/beacon_placement.hpp"
#include "eawr/presentation/ui/production.hpp"
#include "eawr/presentation/ui/reinforcement_release.hpp"
#include "eawr/presentation/ui/hero_tray.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/presentation/ui/overview_ui.hpp"
#include "eawr/presentation/ui/ping_arrow.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "eawr/presentation/ui/settings.hpp"
#include "eawr/presentation/ui/special_weapon.hpp"
#include "eawr/presentation/ui/superweapon_switch.hpp"
#include "eawr/presentation/ui/superlaser_switch.hpp"
#include "eawr/presentation/ui/tether_camera.hpp"
#include "eawr/presentation/ui/unit_cards.hpp"

#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace eawr::net { class MatchChatHub; }
namespace eawr::presentation::godot_backend {
class SpacePopulation;

// #82 P2-19: the local player's hands on the live battle (--eawr-live-session). The world layer of
// UI-07: it sees pointer and key events ahead of the space camera, picks and selects the units the
// player sees, and gives orders only through the live session's OrderInput, so they reach the
// simulation as next-tick commands. FoC's contemporary mouse scheme, read in the debug build
// (docs/behaviour/foc-battle-selection.md): left click or drag selects (Shift toggles or adds, Ctrl
// and a double click take the type on screen), right click moves or attacks, S stops, A and M arm
// the attack and move modes, 1..9 and 0 recall control groups (Ctrl assigns, Shift adds the group,
// Alt adds the selection, the same group twice within a second focuses the camera), Insert steps
// through the tactical overview. The drag box is drawn on a canvas item over the view, with FoC's
// selection circles, bars, squadron icons and hardpoint reticles (#424, WorldUiView). A squadron is
// one unit, its team container: its craft pick, select and take orders as the squadron.
class BattleInput final {
public:
    explicit BattleInput(godot::Node3D& host);
    ~BattleInput();
    // #424: resolves the world UI's art and per-type data (after the live view is prepared).
    // With `enqueue` the settings, the world UI, the cursor and the compass are load steps of their own, queued in this
    // order; the filesystem, catalog, live view and shader cache must outlive them.
    void prepare(const vfs::Vfs& filesystem, const data::Catalog& catalog, const LiveSessionView& live,
                 const std::shared_ptr<GodotShaderCache>& shaders, const EnqueueLoadStep* enqueue = nullptr);
    BattleInput(const BattleInput&) = delete;
    BattleInput& operator=(const BattleInput&) = delete;

    // An event for the world layer. True when the battle took it; the camera sees the rest.
    [[nodiscard]] bool ping_input(const godot::Ref<godot::InputEvent>& event, BattleCamera& space);
    [[nodiscard]] bool input(const godot::Ref<godot::InputEvent>& event, LiveSessionView& live,
                             const BattleScene& population, BattleCamera& space);
    // Main thread, while the particle lane runs. The previous frame stays available to input
    // until frame() publishes the new rows after the renderer submit and lane join.
    void prepare_space_picks(const LiveSessionView& live, const BattleScene& population);
    // After the view drew a frame: refreshes the pickable units, drops destroyed ones from the
    // selection, replays due --eawr-live-input gestures through the engine's input queue and
    // redraws the overlay.
    void frame(LiveSessionView& live, const BattleScene& population, BattleCamera& space, bool controls_locked = false);
    // --eawr-perf-trace: where frame() adds its parts (hud_trace::Lap), or null.
    void set_trace_laps(double* slots) noexcept { trace_laps_ = slots; }
    // CU-10: after the live preview evaluated its placement predicate.
    void cursor_frame(const LiveSessionView& live, const BattleCamera& space, double delta, bool capture);
    // Records pointer position ahead of GUI ownership without issuing a world action.
    void observe_pointer(const godot::Ref<godot::InputEvent>& event);
    [[nodiscard]] std::optional<ui::BattleUnit> encyclopedia_unit() const;
    // Focus loss ends a drag without selecting.
    void cancel() noexcept;
    // A window exit keeps an ordinary selection gesture and cancels other pointer actions.
    [[nodiscard]] bool pointer_left();
    // SK-ARR-05: the arrival cinematic clears the local selection.
    void clear_selection() noexcept;
    // BVS-01..BVS-03: the control groups a save keeps, and the ones a loaded battle starts with. The restored groups wait for
    // the battle's first snapshot, which decides who still stands.
    [[nodiscard]] const ui::Selection::Groups& control_groups() const noexcept { return saved_groups_ ? *saved_groups_ : selection_.groups(); }
    void restore_control_groups(ui::Selection::Groups groups) { saved_groups_ = std::move(groups); }
    // The report's "battle_input" member, followed by ",\n".
    void write_report(std::ostream& output, const BattleCamera& space) const;
    // Opt-in main-thread diagnostic at the existing paused/load or frame seam.
    void owner_census(diagnostics::OwnerCensus& output) const noexcept {
        for (const auto& [type, shape] : pick_shapes_) {
            if (!output.step(diagnostics::OwnerCensus::picking)) break;
            static_cast<void>(type);
            output.range(diagnostics::OwnerCensus::picking, &shape, sizeof(PickShape));
            if (shape.mesh) {
                output.vector(diagnostics::OwnerCensus::picking, shape.mesh->triangles);
                output.vector(diagnostics::OwnerCensus::picking, shape.mesh->nodes);
            }
        }
    }
    // #84: what the player's gestures ask the unit responses for (the select, move and attack
    // acknowledgements of FoC's in-battle UI, docs/behaviour/battle-audio.md BA-20 to BA-23), oldest first. The
    // battle audio takes them after each frame.
    struct Acknowledgement final {
        enum class Kind : std::uint8_t { select, move, attack, stop, guard, select_all, select_screen };
        Kind kind{Kind::select};
        std::vector<sim::EntityId> units;  // the selection it speaks for
        sim::EntityId target{sim::invalid_entity_id};
        std::uint32_t hardpoint{sim::tactical::attack_hull};
        audio::CommandCue cue{audio::CommandCue::none};
        std::optional<sim::math::Vec3> destination;
        // HCB-47: the Death Star switch's accepted press: the object type whose own press event plays.
        std::optional<sim::tactical::TypeId> tsw_press;
    };
    [[nodiscard]] std::vector<Acknowledgement> take_acknowledgements();
    // BA-27: mouse and keyboard share the same mode transition and cue.
    bool command_click(ui::OrderMode mode, bool stop, LiveSessionView& live, ui::CommandOrigin origin);
    void negative_feedback();
    [[nodiscard]] ui::SpecialWeaponButton special_weapon_button(const LiveSessionView& live) const;
    bool special_weapon_click(LiveSessionView& live);
    [[nodiscard]] ui::SpecialWeaponButton strike_button(const LiveSessionView& live, sim::tactical::LandStrikeKind kind) const;
    bool strike_click(LiveSessionView& live, sim::tactical::LandStrikeKind kind);
    // HCB-47: the Death Star switch. The view is the presenter's for the local player; the click sends the command and
    // queues the accepted press or the refused cue.
    [[nodiscard]] ui::SuperweaponSwitchView superweapon_switch(const LiveSessionView& live, ui::SuperweaponSwitchArt art);
    bool superweapon_click(LiveSessionView& live, ui::SuperweaponSwitchArt art);
    [[nodiscard]] ui::SuperlaserSwitchView superlaser_switch(const LiveSessionView& live) const;
    bool superlaser_click(LiveSessionView& live);
    bool beacon_click(LiveSessionView& live);
    [[nodiscard]] bool gift_enabled(const LiveSessionView& live) const;
    bool gift_click(sim::SeatId recipient, LiveSessionView& live);
    [[nodiscard]] bool beacon_targeting() const noexcept { return beacon_gate_.armed; }
    [[nodiscard]] double beacon_cooldown() const noexcept { return beacon_gate_.remaining; }
    // How many times TOGGLE_PLAYER_LIST (P by default) was pressed; the host toggles the roster panel on each new press.
    [[nodiscard]] std::uint64_t player_list_presses() const noexcept { return player_list_presses_; }
    [[nodiscard]] bool beacon_enabled(const LiveSessionView& live) const noexcept;

    // #425: the selection as the command bar's unit cards (unit_cards.hpp), rebuilt every frame and
    // after input changes the selection. `slots` is the HUD shell's card slot count (24 in FoC).
    void set_card_slots(std::size_t slots) noexcept { card_slots_ = slots; }
    void set_world_group_fonts(godot::Ref<godot::Font> icon, godot::Ref<godot::Font> bracket) {
        world_ui_->set_group_fonts(std::move(icon), std::move(bracket));
    }
    [[nodiscard]] std::span<const ui::CardUnit> card_units() const noexcept { return card_units_; }
    // #4919: the allied structure the cards currently inspect; its card carries health only.
    [[nodiscard]] std::optional<sim::EntityId> inspected() const noexcept { return inspect_; }
    [[nodiscard]] const ui::CardLayout& card_layout() const noexcept { return card_layout_; }
    // #944 (WHE-44): the heroes both sides show in the battle hero tray, recollected when the published
    // snapshot or the tables change (presentation only). `hero_revision` moves only when the roster does,
    // so the HUD rebuilds its icons only then.
    void refresh_heroes(const LiveSessionView& live);
    [[nodiscard]] const ui::HeroRoster& hero_roster() const noexcept { return hero_roster_; }
    [[nodiscard]] std::uint64_t hero_revision() const noexcept { return hero_revision_; }
    void hero_click(sim::EntityId hero, bool hostile, bool right, bool double_click,
                    LiveSessionView& live, BattleCamera& space);
    // A left release on the card in `slot` (CARD-5): Shift deselects.
    // True when the selection changed.
    bool card_click(std::size_t slot, bool shift, const LiveSessionView& live);
    // LC-98: the click on a garrison occupant's card.
    bool release_occupant(sim::EntityId host, sim::EntityId occupant, LiveSessionView& live);
    // #530 (docs/behaviour/space-purchasing.md PU-60 to PU-62): the first selected unit of the local
    // player whose type has a build menu for its faction switches the card slots to that station's
    // build buttons (no cards, no ability buttons). A left release on an enabled button buys its type
    // at the station; a disabled one does nothing.
    [[nodiscard]] std::optional<sim::EntityId> production_station() const noexcept {
        return pad_palette_.entity() ? pad_palette_.entity() : production_station_;
    }
    [[nodiscard]] std::span<const ui::BuildButton> build_buttons() const noexcept { return build_buttons_; }
    bool build_click(std::size_t slot, LiveSessionView& live);
    // WR-11/15: a pool press begins placement; a release over the battle drops on Z=0 and ends placement.
    void begin_placement(sim::tactical::TypeId type, LiveSessionView& live);
    void cancel_placement(LiveSessionView& live);
    void placement_move(std::array<float, 2> point) { pointer_ = point; }
    // WR-93, WR-94: the pool drag's left release. A HUD part under the pointer keeps it from the battle behind.
    void placement_drop(std::array<float, 2> point, LiveSessionView& live) {
        pool_drag_ = false;
        if (!placing_ || live.view_only()) return;
        switch (ui::reinforcement_drop(surface_at(point))) {
        case ui::DropOutcome::deploy: left_release(point, {}, live); break;
        case ui::DropOutcome::cancel: cancel_placement(live); break;
        case ui::DropOutcome::hold: placement_held_ = true; note("reinforce held: released on the HUD"); break;
        }
    }
    // WR-96: a right button press or release while the pool's drag holds the mouse.
    void placement_right(std::array<float, 2> point, bool pressed, LiveSessionView& live);
    // WR-94: the unit stayed on the pointer after its release; the pool no longer holds the mouse.
    [[nodiscard]] bool placement_held() const noexcept { return placement_held_; }
    // WR-95: a new pool press takes the held unit's place, without the cancel cue.
    void replace_held() noexcept { if (placement_held_) { placing_.reset(); placement_held_ = false; } }
    void set_drop_surface(std::function<ui::DropSurface(std::array<float, 2>)> probe) { drop_surface_ = std::move(probe); }
    [[nodiscard]] std::optional<sim::math::Vec3> placement_point() const;
    // DC-6 #9035: the developer console's `cursor` and `camera` points on the battle plane: the ground under the pointer, and
    // the ground at the centre of the drawn view. Empty without a pointer, a drawn frame or a ground hit.
    [[nodiscard]] std::optional<sim::math::Vec3> cursor_point() const;
    [[nodiscard]] std::optional<sim::math::Vec3> view_centre_point() const;
    [[nodiscard]] std::optional<sim::tactical::TypeId> placing() const noexcept { return placing_; }
    // Where a scripted `card=N` gesture points: the HUD's card centre in viewport pixels.
    // #459, #453: where a named HUD control's centre is (scripted hud=<name> gestures).
    void set_ping_view(std::function<ui::PixelRect()> view) { ping_view_ = std::move(view); }
    void set_hud_point(std::function<std::optional<std::array<float, 2>>(const std::string&)> point) {
        hud_point_ = std::move(point);
    }
    void set_card_point(std::function<std::optional<std::array<float, 2>>(std::size_t)> point) {
        card_point_ = std::move(point);
    }
    // #454 (docs/behaviour/foc-ability-buttons.md): the selection's ability buttons and card marks,
    // rebuilt with the cards. A button release or an ability hotkey becomes an AbilityRequest for the
    // AbilityCommands sink. Until the simulation has ability state (#76) the state is the stand-in
    // ui::ReadyAbilities and the sink only adds a report line; set_abilities() takes #76's instead.
    [[nodiscard]] const ui::AbilityBar& ability_bar() const noexcept { return ability_bar_; }
    void set_ability_icon(std::function<std::string_view(const ui::CardUnit&, bool)> icon) {
        ability_icon_ = std::move(icon);
    }
    bool ability_click(std::size_t index, bool right, const LiveSessionView& live);
    void set_abilities(const ui::AbilityState* state, ui::AbilityCommands* commands) noexcept {
        ability_state_ = state;
        ability_commands_ = commands;
    }
    // Where a scripted `ability=N` gesture points: the N-th shown button's centre in viewport pixels.
    void set_ability_point(std::function<std::optional<std::array<float, 2>>(std::size_t)> point) {
        ability_point_ = std::move(point);
    }
    // #455 (docs/behaviour/foc-minimap.md): whether the local player has `entity` selected; where the
    // rays through the drawn frame's viewport corners (top-left, top-right, bottom-right,
    // bottom-left) meet the plane z = `height` in source X/Y, a ray that misses it giving its far
    // point (MM-09); and a right click on the minimap, which orders the selection to the source
    // point as a right click on empty space does (MM-11). True when an order was issued.
    void follow_waypoint_lighting(const GodotRenderer& renderer) { world_ui_->follow_waypoint_lighting(renderer); }
    // OPC-18: a battle script's Highlight / Highlight_Small call; false for any other call.
    bool script_highlight(const platform::LivePresentationCall& call) { return world_ui_->stage_script_highlight(call); }
    [[nodiscard]] bool selected(sim::EntityId entity) const { return selection_.contains(entity); }
    // The player's current selection, however it was made (click, box, group, Select All, card).
    [[nodiscard]] const std::vector<sim::EntityId>& selection() const noexcept { return selection_.units(); }
    [[nodiscard]] bool local_order_selection(const LiveSessionView& live) const;
    // #10014: the pointer the pick used this frame, in viewport pixels (a scripted hover included).
    [[nodiscard]] std::optional<std::array<float, 2>> pointer() const noexcept { return pointer_; }
    [[nodiscard]] std::optional<sim::EntityId> hovered_subject() const {
        if (!hovered_ || *hovered_ >= units_.size()) return std::nullopt;
        const auto& unit = units_[*hovered_];
        return unit.part ? unit.part : unit.entity;
    }
    [[nodiscard]] std::optional<std::array<std::array<double, 2>, 4>> ground_corners(double height) const;
    void land_minimap_look(double x, double y, bool double_click, const LiveSessionView& live, BattleCamera& view);
    bool minimap_move(double x, double y, bool double_click, LiveSessionView& live);
    // TT-6..TT-13 (#9832, docs/behaviour/tactical-camera-tether.md): the tether camera keeps the tactical camera looking at the
    // first selected unit. update_tether runs once per frame after the live step has composed the unit's presented position,
    // before the frame is drawn; a minimap press ends it only as a double click (TT-10).
    // Returns whether it moved the camera this frame.
    bool update_tether(const LiveSessionView& live, BattleCamera& space);
    // Where the tethered unit stands this frame (source x, y): its presented pose, else the mean of a squadron's craft.
    [[nodiscard]] std::optional<std::array<double, 2>> tether_position(const LiveSessionView& live, sim::EntityId entity) const;
    void tether_minimap_click(const bool double_click) noexcept { tether_.minimap_click(double_click); }
    void tether_follow(const sim::EntityId entity) noexcept { tether_.follow(entity); } // OPC-20
    [[nodiscard]] const ui::TetherCamera& tether() const noexcept { return tether_; }
    // OF-01: one local presentation acknowledgement for an admitted destination order.
    using MoveFeedback = std::function<void(const sim::math::Vec3&, ui::OrderMode, bool, std::uint64_t)>;
    void set_move_feedback(MoveFeedback feedback) { move_feedback_ = std::move(feedback); }
    // Where a scripted `minimap=x,y` gesture points: the minimap point (x, y from -1 to 1) in
    // viewport pixels.
    void set_minimap_point(std::function<std::optional<std::array<float, 2>>(double, double)> point) {
        minimap_point_ = std::move(point);
    }
    // #848 (docs/behaviour/foc-battle-selection.md V-5d, V-5e): what the overview state lets the
    // world layer draw; set each frame before frame(). `probe` gives the HUD's state as a JSON object
    // for the report's overview samples, taken the frame after each wheel or overview key gesture.
    void set_overview_ui(const ui::OverviewUi& value) { overview_ui_ = value; }
    void set_overview_probe(std::function<std::string()> probe) { overview_probe_ = std::move(probe); }
    // REINFORCE and MISSION_HOLOCRON keys (the key map): what the HUD's reinforcements and holocron buttons do.
    void set_reinforce_key(std::function<void()> press) { reinforce_key_ = std::move(press); }
    void set_holocron_key(std::function<void()> press) { holocron_key_ = std::move(press); }
    // CU-13: whether the HUD control under the pointer can be grabbed (the reinforcement pool's slots).
    void set_grab_probe(std::function<bool()> probe) { grab_probe_ = std::move(probe); }

private:
    void prepare_settings(const vfs::Vfs& filesystem);
    void prepare_world_ui(const vfs::Vfs& filesystem, const data::Catalog& catalog, const LiveSessionView& live,
                          const std::shared_ptr<GodotShaderCache>& shaders, const EnqueueLoadStep* enqueue);
    void prepare_cursor(const vfs::Vfs& filesystem, const EnqueueLoadStep* enqueue);
    void prepare_compass(const vfs::Vfs& filesystem, const data::Catalog& catalog, const LiveSessionView& live,
                         const std::shared_ptr<GodotShaderCache>& shaders, const EnqueueLoadStep* enqueue);
    ui::PlayerSettings selection_fallback_{};
    struct Drag final {
        std::array<float, 2> start{};
        std::array<float, 2> end{};
        bool moved{};
    };
    [[nodiscard]] bool targeting() const;
    [[nodiscard]] bool land_targeting() const;
    [[nodiscard]] ui::SelectionDrag selection_drag(std::array<float, 2> end) const;
    void collect_pick_units(const LiveSessionView& live, const BattleScene& population,
                            std::vector<ui::BattleUnit>& rows) const;
    void refresh_pick_units(const LiveSessionView& live, const BattleScene& population, bool presented);
    void refresh(LiveSessionView& live, const BattleScene& population, const BattleCamera& space, bool presented = false);
    [[nodiscard]] std::optional<ui::PickRay> ray(float x, float y) const;
    [[nodiscard]] std::optional<std::array<float, 2>> project(const ui::Vec3f& source) const;
    [[nodiscard]] std::optional<std::array<float, 2>> project_ping(const ui::Vec3f& source) const;
    [[nodiscard]] ui::ScreenRect viewport_rect() const;
    // WSU-38: the craft type of the leader of the local player's squadron `squadron` (its first
    // live craft in roster order, else the squadron's own type), or nothing for another player's.
    [[nodiscard]] std::optional<sim::tactical::TypeId> own_squadron_leader_type(sim::EntityId squadron) const;
    [[nodiscard]] double logical_frame(const LiveSessionView& live) const;
    void left_release(std::array<float, 2> at, ui::Modifiers modifiers, LiveSessionView& live);
    [[nodiscard]] ui::DropSurface surface_at(std::array<float, 2> at) const {
        return drop_surface_ ? drop_surface_(at) : ui::DropSurface::world;
    }
    // WR-15: asks for arrival at the pointer's point on the battle plane; false when nothing was asked.
    bool deploy_placement(std::array<float, 2> at, sim::tactical::TypeId type, LiveSessionView& live);
    void right_release(std::array<float, 2> at, ui::Modifiers modifiers, LiveSessionView& live);
    [[nodiscard]] bool key(std::int64_t code, ui::Modifiers modifiers, LiveSessionView& live, BattleCamera& space);
    void replay(const LiveSessionView::ScriptedInput& scripted, LiveSessionView& live);
    std::uint64_t acceptance_next_tick_{120};
    unsigned acceptance_stage_{};
    std::optional<sim::EntityId> acceptance_unit_;
    std::optional<std::uint64_t> acceptance_sequence_;
    bool acceptance_approached_{};
    std::string acceptance_recovery_target_;
    ui::Vec3f acceptance_recovery_anchor_{};
    struct AcceptanceAttempt { std::uint64_t tick{}; unsigned stage{}; std::string result; std::size_t candidates{}; };
    std::vector<AcceptanceAttempt> acceptance_attempts_;
    // #5217: the host viewport's final (content-scale) transform; identity without a viewport.
    [[nodiscard]] std::array<float, 6> final_transform() const;
    // A scripted middle-button gesture: Ctrl key, button and motion events through the engine queue.
    void replay_middle(const LiveSessionView::ScriptedInput& scripted, const std::string& name);
    void draw();
    void compass_frame(const LiveSessionView& live);
    void hide_compass() noexcept;
    // #9031: Options > Game's right-button scroll and both-buttons rotate, read from the saved settings.
    [[nodiscard]] bool saved_both_buttons_rotate() const noexcept;
    [[nodiscard]] bool saved_right_button_scroll() const noexcept;
    void note(std::string text);
    // #424: the unit or craft under the pointer, unless the pointer is over a squadron icon.
    void update_hover();
    // A click on an enabled repair reticle: orders the repair and asks for its cue.
    bool repair_click(std::array<float, 2> at, LiveSessionView& live);
    void acknowledge(Acknowledgement::Kind kind, sim::EntityId target = sim::invalid_entity_id,
                     std::uint32_t hardpoint = sim::tactical::attack_hull,
                     std::optional<sim::math::Vec3> destination = std::nullopt);
    [[nodiscard]] std::vector<sim::EntityId> controlled_selection(const LiveSessionView& live) const;
    void refresh_cards(const LiveSessionView& live);
    void refresh_hero_types(const units::UnitTables* tables);
    void follow(const LiveSessionView& live, BattleCamera& space);

    ui::TetherCamera tether_;
    std::uint64_t tether_focuses_{};
    // Evidence for the report (#9832): one row per frame the tether was on, with the unit's presented position, the camera target
    // the view drew the frame before (so row n+1's target equals row n's unit), and why the tether ended that frame (0: it held).
    struct TetherSample final {
        double tick{};
        std::array<double, 2> unit{};
        std::optional<std::array<float, 3>> drawn_target;
        int ended{};
    };
    static constexpr std::size_t max_tether_samples = 4096;
    std::vector<TetherSample> tether_samples_;
    godot::Node3D* host_{};
    godot::RID canvas_item_;
    std::optional<camera::TacticalFrame> frame_;
    std::array<float, 2> viewport_{};
    std::vector<ui::BattleUnit> units_;
    std::vector<ui::BattleUnit> prepared_picks_;
    std::optional<std::uint64_t> prepared_picks_frame_;
    ui::Selection selection_;
    std::optional<ui::Selection::Groups> saved_groups_; // a loaded battle's, until its first snapshot
    ui::WorldUiSettings world_ui_settings_;
    std::optional<std::uint64_t> controller_tick_;
    std::uint64_t replacement_tick_{};
    std::size_t card_slots_{};
    std::vector<ui::CardUnit> card_units_;
    const units::UnitTables* card_tables_{};
    StationCardAffiliations station_affiliations_;
    std::map<sim::tactical::TypeId, const units::UnitType*> card_types_;
    std::function<std::string_view(const ui::CardUnit&, bool)> ability_icon_;
    std::function<void()> reinforce_key_;
    std::function<void()> holocron_key_;
    std::shared_ptr<const sim::tactical::TacticalSnapshot> cards_snapshot_;
    std::uint64_t cards_pending_revision_{};
    std::vector<sim::EntityId> cards_selection_;
    // #4919: the allied structure under inspection (viewer-local; never in selection_, never sent to the sim).
    std::optional<sim::EntityId> inspect_;
    std::optional<sim::EntityId> cards_inspect_;
    std::size_t cards_slots_{};
    ui::CardLayout card_layout_;
    std::uint64_t card_clicks_{};
    // #944: the hero tray's collection and what it was collected from.
    ui::HeroTypeTable hero_types_;
    const data::Catalog* hero_catalog_{};
    ui::HeroTrayPolicy hero_policy_;
    ui::HeroRoster hero_roster_;
    ui::HeroRoster hero_next_;
    const units::UnitTables* heroes_tables_{};
    std::shared_ptr<const sim::tactical::TacticalSnapshot> heroes_snapshot_;
    std::uint64_t hero_revision_{};
    std::optional<sim::EntityId> production_station_;
    ui::PadPalette pad_palette_;
    std::vector<ui::BuildButton> build_buttons_;
    // Per station menu entry (indexed like the menu, not like the buttons): why its button is enabled or not (report only).
    struct BuildDiagnostic {
        bool available{};
        bool visible{};
        bool enabled{};
        std::uint8_t kind{};
        std::uint8_t queue{};
        std::array<std::int64_t, 4> limits{-1, -1, -1, -1}; // lifetime/current x player/allies; -1 unlimited
        std::size_t prerequisites{};
    };
    std::vector<BuildDiagnostic> build_diagnostics_;
    std::uint64_t build_clicks_{};
    std::uint64_t buys_{};
    std::optional<sim::tactical::TypeId> placing_;
    bool placement_held_{}; // WR-94
    bool pool_drag_{}; // WR-96, CU-13: the left button is still down from the pool press, with or without a unit left
    std::function<ui::DropSurface(std::array<float, 2>)> drop_surface_;
    std::uint64_t placements_{};
    std::uint64_t placements_cancelled_{};
    std::function<std::optional<std::array<float, 2>>(std::size_t)> card_point_;
    std::function<std::optional<std::array<float, 2>>(const std::string&)> hud_point_;
    std::function<ui::PixelRect()> ping_view_;
    std::vector<ui::PingArrowHit> ping_hits_;
    ui::PingArrowFades ping_fades_;
    ui::PingArrowFades spectator_ping_fades_;
    double spectator_ping_last_seconds_{};
    double ping_last_seconds_{};
    ui::PingArrowClick ping_click_;
    std::function<std::optional<std::array<float, 2>>(double, double)> minimap_point_;
    // #454: the ability bar and its stand-ins until #76.
    struct NoteCommands final : ui::AbilityCommands {
        BattleInput* owner{};
        void request(const ui::AbilityRequest& request) override;
    };
    void refresh_abilities(const LiveSessionView& live);
    bool press_ability(std::uint32_t ability, const LiveSessionView& live);
    ui::ReadyAbilities ready_abilities_;
    NoteCommands note_commands_;
    const ui::AbilityState* ability_state_{};
    ui::AbilityCommands* ability_commands_{};
    ui::AbilityBar ability_bar_;
    std::uint64_t ability_requests_{};
    std::uint64_t ability_hotkeys_{};
    std::uint64_t player_list_presses_{};
    std::uint64_t interface_toggles_{}; // TOGGLE_INTERFACE presses
    // #561 (foc-ability-buttons CBA-11): a targeted activation waiting for its target. A left click
    // on an enemy unit sends it with that target; a right click, Esc, or a left click on empty
    // space or an own unit cancels it.
    std::optional<ui::AbilityRequest> ability_target_;
    std::uint64_t ability_targeted_{};
    std::uint64_t ability_target_cancels_{};
    void cancel_ability_target(const char* why);
    void cancel_special_target(const char* why);
    [[nodiscard]] bool special_target_valid(sim::EntityId target, const LiveSessionView& live) const;
    // #7186 (CU-09): the aimed object ability's authored target filter admits `target` (WHE-14). Hover and
    // click share it; no handler or no data admits, the order stays the authority.
    [[nodiscard]] bool ability_filter_admits(sim::EntityId target, const LiveSessionView& live) const;
    std::optional<sim::EntityId> special_target_source_;
    std::optional<sim::tactical::LandStrikeKind> strike_target_;
    struct StrikePoint {
        sim::math::Vec3 point;
        bool valid{};
    };
    [[nodiscard]] std::optional<StrikePoint> strike_point(std::array<float, 2> at, const LiveSessionView& live) const;
    ui::SuperweaponSwitchFired ds_fired_; // HCB-47: the local lever-down latch (never cleared)
    std::uint64_t special_fires_{}, special_cancels_{}, special_invalid_{};
    // CU-12: hover and click share the current simulation's world-point admission.
    [[nodiscard]] std::optional<sim::math::Vec3> ability_point(
        const std::array<float, 2> at, const LiveSessionView& live) const;
    bool ability_demo_{};
    std::function<std::optional<std::array<float, 2>>(std::size_t)> ability_point_;
    std::optional<Drag> left_;
    std::optional<std::array<float, 2>> right_start_;
    bool right_double_click_{};
    ui::Modifiers right_modifiers_{};
    std::optional<ui::PickRay> right_press_ray_; // O-2: the camera ray through the right press
    bool right_press_on_selected_{};             // O-2: the press was on a selected unit (facing-only drag)
    double right_held_seconds_{};
    bool right_press_allows_compass_{};
    std::unique_ptr<GodotRenderer> compass_renderer_;
    std::shared_ptr<const sim::RenderSnapshot> empty_compass_snapshot_{std::make_shared<const sim::RenderSnapshot>()};
    std::unique_ptr<SpacePopulation> compass_population_;
    bool compass_drawn_{};
    std::uint64_t compass_frames_{};
    // #424: the pointer, what it is over and the world UI drawn from it.
    std::optional<std::array<float, 2>> pointer_;
    std::optional<ui::Vec3f> hover_point_;
    std::optional<std::size_t> hovered_;
    std::optional<sim::EntityId> hovered_icon_;
    bool hovered_hostile_{};
    bool hovered_selectable_{};
    bool own_selection_{};
    bool movable_selection_{};
    BattleCursor cursor_;
    ui::CursorHistory cursor_history_;
    std::string cursor_hover_;
    const LiveSessionView* live_{};
    const BattleScene* scene_{};
    [[nodiscard]] std::optional<ui::Vec3f> ground_point(const ui::PickRay& ray) const {
        return scene_ ? scene_->ground_point(ray) : std::nullopt;
    }
    // #665 (WSU-10 to WSU-12): each type's pick volume from the unit tables, loaded once: its
    // collision mesh and its Mouse_Collide_Override_Sphere_Radius.
    struct PickShape {
        std::shared_ptr<ui::PickMesh> mesh; // shared by the types whose collision meshes are the same, boxes included
        float sphere_radius{};
        bool movable{};
        bool selectable{};
        bool selection_denied{};
        bool mouse_sensitive{};
        bool locomotion{};
        bool decoration{};
        bool community_property{};
    };
    // Every type of the mod, asked for once or twice per shown unit and frame.
    std::unordered_map<sim::tactical::TypeId, PickShape> pick_shapes_;
    bool pick_shapes_loaded_{};
    // The report's view of each world double click's pick: every unit whose pick volume or old
    // box the ray met, the contact height on each and the volume it met (mesh, box or sphere).
    struct PickCandidate {
        sim::EntityId entity{};
        sim::EntityId part{};
        std::optional<float> contact_z;
        const char* volume{};
        std::optional<float> box_z;
    };
    std::vector<std::vector<PickCandidate>> double_click_candidates_;
    void record_pick_candidates(const ui::PickRay& pick_ray);
    std::unique_ptr<WorldUiView> world_ui_;
    bool ignore_left_release_{};
    ui::BeaconPlacementGate beacon_gate_;
    std::size_t next_scripted_{};
    // --eawr-live-follow-group: the eased camera focus (source x, y) and the tick it was last moved at.
    std::optional<std::array<double, 2>> follow_;
    double follow_tick_{};
    std::uint64_t follow_moves_{};
    // One past the scripted HUD click whose pointer approach was sent (#459).
    std::size_t approached_{};
    // Evidence for the report: counts and the last gestures, never simulation state.
    std::uint64_t events_{};
    std::uint64_t orders_{};
    std::uint64_t hardpoint_orders_{};  // #531: attack orders that named a hardpoint
    std::uint64_t refused_{};
    std::uint64_t boxes_{};
    std::uint64_t focuses_{};
    std::size_t scripted_fired_{};
    // Where each scripted pointer gesture was pressed on screen, to tell a gesture the HUD took
    // from one the world ignored.
    struct ScriptedPoint final {
        std::string kind;
        std::uint64_t tick{};
        std::array<float, 2> at{};
        std::optional<std::array<float, 2>> to;  // a box's release corner
    };
    std::vector<ScriptedPoint> scripted_points_;
    std::vector<std::string> log_;
    std::vector<Acknowledgement> acknowledgements_;
    MoveFeedback move_feedback_;
    // The drawn camera before a scripted middle gesture and on the frame after it, when the
    // camera has stepped through its events (the report's camera_samples).
    struct CameraSample final {
        std::string label;
        camera::TacticalFrame frame;
    };
    std::vector<CameraSample> camera_samples_;
    std::optional<std::string> camera_sample_pending_;
    struct OverviewSample final {
        std::uint64_t tick{};
        std::string level;
        // #848: what the frame after the gesture drew: the world UI's counts and the probe's HUD state.
        WorldUiView::Drawn drawn;
        std::string hud;
    };
    ui::OverviewUi overview_ui_;
    double* trace_laps_{};
    std::function<std::string()> overview_probe_;
    std::function<bool()> grab_probe_;
    std::vector<OverviewSample> overview_samples_;
    std::optional<std::uint64_t> overview_sample_pending_;
};

} // namespace eawr::presentation::godot_backend
