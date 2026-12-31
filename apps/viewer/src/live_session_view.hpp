#pragma once

#include "bookkeeping_trace.hpp"

#include "undrawn_live_log.hpp"
#include "undrawn_live_scope.hpp"
#include "eawr/battle/faction_names.hpp"
#include "eawr/battle/start.hpp"
#include "live_session_options.hpp"
#include "load_job.hpp"
#include "live_session_slots.hpp"
#include "live_tick_reuse.hpp"
#include "hangar_warm_plan.hpp"
#include "live_session_economy_view.hpp"
#include "live_session_lan.hpp"
#include "live_session_report.hpp"
#include "script_sound_silence.hpp"

#include "presentation_constants.hpp"
#include "lan_match.hpp"
#include "eawr/net/match_chat_hub.hpp"

#include "battle_effects.hpp"
#include "battle_scoring.hpp"
#include "debris_props.hpp"
#include "space_environment.hpp"
#include "wreck_end.hpp"
#include "battle_scene.hpp"

#include "eawr/core/result.hpp"
#include "eawr/data/xml_fwd.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/platform/tactical_feed.hpp"
#include "eawr/presentation/animation/land_blend.hpp"
#include "eawr/presentation/animation/land_presence.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/presentation/animation/land_holster.hpp"
#include "eawr/presentation/audio/animation_sfx.hpp"
#include "eawr/presentation/audio/land_ability_cues.hpp"
#include "eawr/presentation/camera/retreat_flight.hpp"
#include "eawr/presentation/effects/light_effect.hpp"
#include "eawr/presentation/live/base_power_clips.hpp"
#include "eawr/presentation/live/base_shield_dome.hpp"
#include "eawr/presentation/live/land_casts.hpp"
#include "eawr/presentation/live/land_transport.hpp"
#include "eawr/presentation/live/space_console.hpp"
#include "eawr/presentation/live/unit_fade.hpp"
#include "eawr/presentation/space/snapshot_index.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "eawr/presentation/ui/ability_buttons.hpp"
#include "eawr/presentation/ui/battle_messages.hpp"
#include "eawr/presentation/ui/battle_results.hpp"
#include "eawr/presentation/ui/cheat_notice.hpp"
#include "eawr/presentation/console/battle.hpp"
#include "eawr/presentation/console/debug_ids.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/gc_battle_colours.hpp"
#include "eawr/presentation/ui/placement_verdict.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "eawr/presentation/ui/production.hpp"
#include "eawr/presentation/ui/team_dock.hpp"
#include "eawr/presentation/ui/mp_roster.hpp"
#include "eawr/presentation/ui/world_ui.hpp"
#include "eawr/presentation/ui/time_controls.hpp"
#include "eawr/presentation/ui/minimap.hpp"
#include "eawr/presentation/ui/occlusion_gate.hpp"
#include "eawr/presentation/ui/occlusion_silhouette.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <array>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace eawr::core::load_profile { struct Recording; }

namespace eawr::skirmish { struct LandContentInputs; }
namespace eawr::presentation::godot_backend {

class BattleSource;
class BattlePreparation;

// `--eawr-live-session m2` on a space map with `--eawr-populate` (#80 part A): the viewer runs
// the authoritative tactical session of the M2 skirmish (plan/phase-2/m2-skirmish.md) and draws
// its units from the session's snapshots. The session steps on its own thread
// (platform::LiveSession, worker 0 of the #276 pool); this class only reads snapshots,
// interpolates between the two newest ticks and hides what the local player does not see
// (TacticalSnapshot::visible_entities). The local player's input goes through order_input()
// into the view's one CommandScheduler (UI-07), which the simulation thread takes from right
// before each step; --eawr-live-order is the debug hook a test injects scripted orders with.
//
// A capture run (no --eawr-camera-interactive) paces the session from the frame count: the
// presentation tick advances --eawr-live-step ticks per frame after the warm-up frames, so a
// frame always shows the same tick whatever the host's speed, and a capture tick must be one a
// frame shows. The interactive view runs the session in real time. When the simulation thread
// fails, the view keeps the last poses and reports the error; a capture run then fails.
//
// `--eawr-live-session replay --eawr-live-replay <file>` (#80) runs a recorded setup and its
// commands instead of the M2 start, such as the #74 duel sim_headless --scenario writes; its
// tables must be the content the replay names. `--eawr-live-reveal on` draws every unit while
// retaining the recorded session's sensors and fog rules.
//
// `--eawr-live-reveal on` also works with `--eawr-live-session m2` (a viewer debug aid, #80): it
// draws every instance regardless of the local player's fog there too, but presentation-only
// (live::interpolate_units' `reveal`), never by touching the m2 session's sensor content, so the
// live AI's decisions, the commands it issues and the session's headless hashes are unaffected.
// Selection and order input still read TacticalSnapshot ownership, not the reveal, so a revealed
// enemy cannot be selected or ordered.
class LiveSessionView final {
public:
    [[nodiscard]] std::uint32_t land_host_slots(sim::tactical::TypeId type) const {
        if (!land_content_) return 0;
        const auto& rows = land_content_->land.garrisons;
        const auto it = std::lower_bound(rows.begin(), rows.end(), type,
            [](const auto& row, const auto key) { return row.type < key; });
        return it != rows.end() && it->type == type && it->data.host ? it->data.slots : 0;
    }
    [[nodiscard]] std::shared_ptr<const sim::tactical::LandTerrain> land_terrain() const {
        return land_content_ ? land_content_->land_terrain : nullptr;
    }
    // MM-23: the static map objects' load-time occupation.
    [[nodiscard]] std::span<const sim::tactical::LandOccupation> land_static_occupations() const {
        if (!land_content_) return {};
        return land_content_->land.occupations;
    }
    [[nodiscard]] std::span<const sim::tactical::LandMovementMask> land_passability_bits() const {
        return land_passability_bits_;
    }
    [[nodiscard]] double land_deploy_radius(const sim::tactical::TacticalInstance& instance) const {
        if (!land_content_) return 0;
        const auto& rules = land_content_->land.reinforcement;
        if (!rules.enabled || !rules.use_points || !is_ally_of_local(instance.owner)) return 0;
        const auto* point = rules.point(instance.type_id);
        return point ? static_cast<double>(point->enabling_radius.raw()) / sim::math::Fixed::scale : 0;
    }
    // MM-21: whether a type is a placed land map object rather than a unit.
    [[nodiscard]] bool land_map_object(const sim::tactical::TypeId type) const { return land_object_names_.contains(type); }
    // No intent leaves the ordinary path in charge. An empty unit list consumes a refused host click.
    [[nodiscard]] std::optional<ui::TacticalIntent> land_garrison_click(const ui::BattleUnit& hit, ui::RightRelease gesture,
        ui::OrderMode mode, ui::Modifiers modifiers, std::span<const sim::EntityId> selected);
    [[nodiscard]] bool land_passenger_exit_open(sim::EntityId host, sim::EntityId occupant) const;
    // LR8-20: whether a click on this body would enter or leave a garrison, for the pointer.
    [[nodiscard]] sim::tactical::LandGarrisonPointer land_garrison_pointer(const ui::BattleUnit& hit,
        std::span<const sim::EntityId> selected) const;
    // LR8-18: an ally's community-property body, which the player may enter but does not own.
    [[nodiscard]] bool land_garrison_allied(const ui::BattleUnit& hit) const;
    [[nodiscard]] bool finished_successfully() const noexcept {
        return finished_ && finish_status_ == "stopped" && simulation_error_.empty() && headless_equal_.value_or(true);
    }
    void prepare_land_models(const vfs::Vfs& files, const data::Catalog& catalog) { prepare_clips(files, catalog); }
    using PreparedBattle = live_session::PreparedBattle;
    // A deep copy of the whole prepared battle (every unit table of the mod): for a hand-off, never for a drawn frame (#12687).
    [[nodiscard]] std::shared_ptr<const PreparedBattle> prepared_battle() const;
    // #76 for the command bar (#454, docs/behaviour/foc-ability-buttons.md): the ability state of a
    // card unit from the latest snapshot's ability status (space-abilities AB-50; a squadron's
    // container stands for its craft, AB-15), and requests issued as ability commands through the
    // order scheduler, so they enter the replay like any order. An unsupported ability shows as
    // disabled. A targeted request (ION_CANNON_SHOT, #561) goes out once the battle input's
    // targeting gave it a target; without one it is refused.
    // #559: a command bar press of an ability's button or hotkey that reached the simulation (FoC
    // plays the unit's voice line for it, battle-audio BA-52); taken once per frame by the sound.
    struct AbilityClick final {
        sim::tactical::AbilityKind ability{sim::tactical::AbilityKind::none};
        bool activate{};                   // switched on (false: off)
        std::vector<sim::EntityId> units;  // the group's card units, in card order
        bool targeted{};                  // BA-53: a confirmed world target, not button arming
    };
    [[nodiscard]] std::vector<AbilityClick> take_ability_clicks() { return std::exchange(ability_clicks_, {}); }
    [[nodiscard]] std::vector<platform::LiveStoryPresentationRequest> take_story_presentation_requests() {
        return session_ ? session_->take_story_presentation_requests() : std::vector<platform::LiveStoryPresentationRequest>{};
    }
    [[nodiscard]] std::vector<platform::LiveSubObjectHideRequest> take_sub_object_hide_requests() {
        return session_ ? session_->take_sub_object_hide_requests() : std::vector<platform::LiveSubObjectHideRequest>{};
    }
    // The battle scripts' object-presentation calls (radar blips, highlights) since the last call, in script order; sounds are
    // take_sound_calls'. Local presentation.
    [[nodiscard]] std::vector<platform::LivePresentationCall> take_presentation_calls() {
        return session_ ? session_->take_presentation_calls() : std::vector<platform::LivePresentationCall>{};
    }

    [[nodiscard]] std::vector<platform::LivePresentationCall> take_sound_calls() {
        return session_ ? session_->take_audio_calls() : std::vector<platform::LivePresentationCall>{};
    }

    std::uint64_t take_sound_drops() { return session_ ? session_->take_presentation_drops() : 0; }

    // The story cinematic camera, screen fade and environment requests of the tactical scripts since the last call, in script
    // order (docs/behaviour/tactical-story-cinematic.md). Local presentation: nothing here is part of the world, replay or a save.
    [[nodiscard]] std::vector<platform::LiveStoryRequest> take_story_requests() {
        return session_ ? session_->take_story_requests() : std::vector<platform::LiveStoryRequest>{};
    }

    class Abilities final : public ui::AbilityState, public ui::AbilityCommands {
    public:
        explicit Abilities(LiveSessionView& view) noexcept : view_(view) {}
        [[nodiscard]] std::optional<ui::UnitAbilityState> state(sim::EntityId unit, std::uint32_t ability) const override;
        void request(const ui::AbilityRequest& request) override;
        [[nodiscard]] std::uint64_t issued() const noexcept { return issued_; }
        [[nodiscard]] std::uint64_t refused() const noexcept { return refused_; }

    private:
        [[nodiscard]] std::optional<ui::UnitAbilityState> land_state(sim::EntityId unit, std::uint32_t ability) const;
        LiveSessionView& view_;
        std::uint64_t issued_{};
        std::uint64_t refused_{};
    };
    [[nodiscard]] std::vector<ui::ObserverOwner> observer_owners() const;
    // #8872: the agreed controller policy the owner rows and colours are built from (the latest snapshot's, else the setup's);
    // null when the battle has none. A new policy means the rows must be rebuilt.
    [[nodiscard]] const sim::tactical::BattleControllerPolicy* roster_policy() const noexcept;
    [[nodiscard]] bool observer_multiplayer() const noexcept { return options_.observer_multiplayer || multiplayer(); }
    [[nodiscard]] bool multiplayer() const noexcept { return options_.lan != nullptr; }
    [[nodiscard]] LanView lan_view() const {
        auto view = options_.lan ? options_.lan->view() : LanView{};
        if (session_ && view.phase != LanPhase::ended)
            if (const auto notice = session_->submission_notice()) {
                view.message = lan_message(view) + "\n" + notice->message;
                view.diagnostic_code = notice->code;
            }
        if (!recovery_input_feedback_.empty() && view.phase != LanPhase::ended && !lan_gameplay_enabled(view)) view.input_feedback = recovery_input_feedback_;
        return view;
    }
    [[nodiscard]] ui::CommandScheduler::IntentEpochScope input_epoch() {
        return options_.lan && session_ && scheduler_ ? scheduler_->capture_intent_epoch()
            : ui::CommandScheduler::IntentEpochScope{};
    }
    void note_native_input(std::uint64_t epoch) {
        if (options_.lan_acceptance && options_.lan && session_)
            options_.lan->note_native_input(session_->completed_tick(), epoch);
    }
    void note_lan_input(std::optional<std::uint64_t> epoch = {}) {
        if (options_.lan_acceptance && options_.lan && session_)
            options_.lan->note_input(epoch.value_or(session_->completed_tick()), frames_, order_tick());
    }
    [[nodiscard]] std::uint64_t order_sequence() const { return scheduler_ ? scheduler_->next_sequence() : 0U; }
    [[nodiscard]] Abilities& abilities() noexcept { return abilities_; }

    using ScheduledOrder = live_session::ScheduledOrder;
    // --eawr-live-input (#82): a player gesture the battle input replays through the viewer's
    // own input path at a presentation tick, so a test drives selection and orders as a player.
    // <tick>:<click|dclick|rclick|hover>:<unit=N|@x,y,z|screen=x,y>[+shift][+ctrl][+alt]
    // <tick>:<hover|click>:icon=N  (the pointer over squadron N's icon, #424)
    // WR-15: <tick>:press:hud=r_RRCC, hover:@x,y,0, release:@x,y,0 drives a held pool drag.
    // <tick>:<hover|click|rclick>:reticle=N:H  (#531: the pointer over the hardpoint reticle of
    //     unit N's hardpoint H, an index in its type's HardPoints list, or `first` for the lowest
    //     one drawn; the reticle must be drawn, so hover the unit first)
    // (hover moves the pointer there; unit=N of a squadron craft points at that craft)
    // <tick>:box:@x,y,z/@x,y,z[+shift]  (a left drag between two source points)
    // <tick>:box:screen=x,y/screen=x,y[+shift]  (the same between two viewport pixels)
    // <tick>:<click|dclick|hover>:card=N[+shift]  (#425: the HUD's unit card in slot N)
    // <tick>:key:<key name>[+shift][+ctrl][+alt]
    // <tick>:mdrag:<dx>,<dy>[+ctrl]  (a middle drag of dx, dy pixels from the viewport centre)
    // <tick>:mclick:centre[+ctrl]    (a middle click at the viewport centre)
    // <tick>:wheel:out             (one outward wheel click at the viewport centre)
    // <tick>:<click|rclick|hover>:ability=N  (#454: the N-th shown ability button)
    // <tick>:<click|rclick>:minimap=x,y, <tick>:box:minimap=x,y/minimap=x,y  (#455: a minimap
    //     point, x and y from -1 to 1 with +y up; a box is a left drag across the minimap)
    // <tick>:<click|rclick|hover>:hud=<pause|fast_forward|resume|quit>  (#459, #453: a time panel
    //     button, the pause banner's Resume Game or the end panel's Quit Game)
    // f<frame> in place of <tick> fires the gesture on that frame after the warm-up instead:
    // a paused battle's presented tick holds, so a gesture that plays again needs a frame.
    // With +ctrl the mouse gestures hold the Ctrl key around the button as a player's hand does:
    // the key's own press, an auto-repeat and its release are events too (#328 camera law).
    using ScriptedInput = live_session::ScriptedInput;
    // A unit the local player sees in the frame just drawn (#82).
    struct VisibleUnit final {
        sim::EntityId entity{};
        std::size_t ship{};
        sim::tactical::TypeId type{};
        sim::tactical::PlayerId owner{};
        bool own{};
        bool hostile{};
        std::array<double, 3> position{};
        double yaw{}; // degrees, (-180, 180]
        bool neutral{}; // WSU-63: owner-directed neutral-prop presentation policy
    };
    using Options = live_session::Options;

    // Consumes one --eawr-live-* argument (and its value). False when `name` is not one;
    // `error` is set when the value is bad.
    static bool parse_argument(std::string_view name, const std::optional<std::string>& value, Options& options,
                               bool& value_used, std::string& error);

    explicit LiveSessionView(Options options);
    ~LiveSessionView();
    LiveSessionView(const LiveSessionView&) = delete;
    LiveSessionView& operator=(const LiveSessionView&) = delete;

    // Read on a worker; parse the returned text on the main thread before land preparation starts.
    [[nodiscard]] static std::pair<bool, std::string> read_land_bindings_text(const std::filesystem::path& path);
    void stage_land_bindings(bool read_ok, std::string text_or_error);

    // Builds tick zero of the fixture from the mounted FoC view (skirmish::build_start) and
    // the placed ships that draw its units. False with `failure` set otherwise.
    [[nodiscard]] bool prepare(const vfs::Vfs& filesystem, const data::Catalog& catalog, std::string_view map_path,
                               std::string& failure);
    // prepare() as load steps queued on `queue` (the attract load): true when queued; a step that fails calls `fail`
    // with its text and returns that result. `filesystem` and `catalog` must outlive the steps.
    [[nodiscard]] bool prepare_in_steps(const vfs::Vfs& filesystem, const data::Catalog& catalog,
                                        std::string_view map_path, std::string& failure,
                                        const EnqueueLoadStep& queue, std::function<bool(const std::string&)> fail);
    [[nodiscard]] const std::vector<BattleScene::PlacedUnit>& placed_ships() const noexcept {
        return placed_ships_;
    }
    [[nodiscard]] const std::vector<std::uint32_t>& session_records() const noexcept { return session_records_; }
    [[nodiscard]] const std::vector<std::uint32_t>& land_session_records() const noexcept { return land_session_records_; }
    [[nodiscard]] const auto& land_point_records() const noexcept { return land_point_records_; }
    // TSW-15: the battle's super weapon setup (the target props), null when it has no super weapon object.
    [[nodiscard]] const sim::tactical::TswSetup* tsw_setup() const noexcept { return setup_ && setup_->tsw ? &*setup_->tsw : nullptr; }
    // WST-146: the local player is the galaxy's tutorial player (its battle has no time controls).
    [[nodiscard]] bool tutorial_player() const noexcept {
        if (!setup_ || !setup_->campaign) return false;
        const auto& rows = setup_->campaign->players;
        return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.player == player_ && row.tutorial; });
    }
    // The factions of the battle's seats, each once: their hyperspace arrival sounds are read before Begin.
    [[nodiscard]] std::vector<std::string> seat_factions() const {
        std::set<std::string> names;
        if (setup_) for (const auto& player : setup_->players) if (auto name = player_faction(player.player_id); !name.empty()) names.insert(std::move(name));
        return {names.begin(), names.end()};
    }
    // Presentation preload seeds: initial/contained force, both reserve bars,
    // and the authored purchase/upgrade closure of reachable producers.
    [[nodiscard]] std::set<sim::tactical::TypeId> audio_preload_types() const {
        std::set<sim::tactical::TypeId> types;
        if (!setup_) return types;
        if (!options_.audio_preload) {
            // Diagnostic control: retain the former initial/local-reserve seeds.
            for (const auto& unit : setup_->units) types.insert(unit.type_id);
            if (setup_->campaign) for (const auto& reserve : setup_->campaign->reserves) {
                if (reserve.owner != player_ || reserve.restricted) continue;
                types.insert(reserve.type);
                if (reserve.purchase_type) types.insert(reserve.purchase_type);
            }
            return types;
        }
        const auto contained = [&types](auto&& self, const auto& objects) -> void {
            for (const auto& object : objects) {
                types.insert(object.type_id);
                self(self, object.members);
            }
        };
        for (const auto& unit : setup_->units) {
            types.insert(unit.type_id);
            if (unit.purchase_type) types.insert(unit.purchase_type);
            contained(contained, unit.contained);
        }
        if (setup_->campaign) for (const auto& reserve : setup_->campaign->reserves) {
            if (reserve.restricted) continue;
            types.insert(reserve.type);
            if (reserve.purchase_type) types.insert(reserve.purchase_type);
            contained(contained, reserve.contained);
        }
        bool changed = true;
        while (changed) {
            const auto before = types.size();
            for (const auto& menu : economy_.menus) if (types.contains(menu.station)) {
                if (menu.next_level) types.insert(menu.next_level);
                for (const auto& option : menu.options) types.insert(option.type);
            }
            for (const auto& hero : economy_.heroes) if (types.contains(hero.purchase)) {
                types.insert(hero.deployed);
                for (const auto& rider : hero.riders) types.insert(rider.type);
            }
            changed = before != types.size();
        }
        return types;
    }

    // The local player's faction as the start names it (Empire, Rebel, ...); for a replay, the playable
    // faction whose ID the player carries. Empty before prepare().
    [[nodiscard]] std::string local_faction() const;
    // #455: a player's lobby colour (SK-12; nothing for a non-lobby player or in a replay), and its team.
    [[nodiscard]] std::optional<std::array<std::uint8_t, 3>> player_colour(sim::tactical::PlayerId player) const;
    // #3076 (WU-21, WSU-31): the owner's UI tint: its lobby colour in a skirmish, its faction's `Color`
    // in a campaign battle.
    [[nodiscard]] std::optional<std::array<std::uint8_t, 3>> owner_ui_colour(sim::tactical::PlayerId player) const;
    [[nodiscard]] ui::TacticalColourInput tactical_colour_input(sim::tactical::PlayerId player) const;
    // OS-01 to OS-05 (docs/behaviour/occlusion-silhouettes.md): the silhouette a live unit of `type` owned by `owner` shows
    // behind other geometry, or nothing. OS-R3 also uses the chosen player colour in a played land skirmish.
    [[nodiscard]] std::optional<ui::OcclusionSilhouetteStyle> occlusion_silhouette_style(
        sim::tactical::TypeId type, sim::tactical::PlayerId owner) const;
    // OS-08: the map's own models that can stand between a unit and the camera, and where the camera is (source coordinates)
    // when the next frame is made.
    void set_silhouette_scenery(std::vector<ui::OcclusionGate::Blocker> scenery) { silhouette_gate_.set_scenery(std::move(scenery)); }
    void set_silhouette_eye(const ui::Vec3f& eye) noexcept { silhouette_eye_ = eye; }
    // Legacy #9305: the colour of the drag-select box (retail: the local faction's resolved colour, or Neutral_UI_Color
    // while Use_Neutral_UI_Color is on; the simplified-faction-colours option swaps the faction colour).
    [[nodiscard]] std::optional<std::array<std::uint8_t, 3>> drag_box_colour() const;
    [[nodiscard]] std::optional<std::array<std::uint8_t, 3>> participant_colour(sim::SeatId seat,
        sim::tactical::PlayerId owner) const;
    [[nodiscard]] std::optional<sim::SeatId> beacon_sender(const sim::tactical::BeaconState& beacon) const;
    [[nodiscard]] std::optional<std::array<std::uint8_t, 3>> beacon_colour(const sim::tactical::BeaconState& beacon) const;
    struct SpectatorPing final {
        std::uint32_t seat{};
        std::uint64_t sequence{};
        std::array<float, 3> point{};
        std::array<std::uint8_t, 3> colour{};
        std::string name, beacon_type;
        double age{};
    };
    [[nodiscard]] std::vector<SpectatorPing> spectator_pings() const;
    [[nodiscard]] bool spectator_ping_available() const noexcept {
        return setup_ && !setup_->beacon_rules.empty();
    }
    [[nodiscard]] std::optional<std::array<std::uint8_t, 3>> instance_model_colour(
        const sim::tactical::TacticalInstance& instance, const std::string& object_id) const;
    // #8355: true while the per-player unit colours of a campaign battle are on (read live from the Tweaks choice).
    [[nodiscard]] bool gc_participant_units() const noexcept;
    // #8355: the radar blip colour of a unit; empty unless the per-player unit colours are on, so the blip then
    // matches the model, and otherwise keeps its faction look.
    [[nodiscard]] std::optional<std::array<std::uint8_t, 3>> minimap_unit_colour(
        const sim::tactical::TacticalInstance& instance, const std::string& object_id) const;
    // WGT-120: neutral owners always use nonzero type/faction No_Colorization_Color;
    // other owners use lobby colour in skirmish and type/faction colour in campaign.
    [[nodiscard]] bool model_uses_player_colour(sim::tactical::PlayerId player) const noexcept;
    // Whether this battle runs with team colours at all; the map's own objects follow it (scene::BuildInput::player_colours).
    [[nodiscard]] bool player_colours() const noexcept { return colorization_enabled_; }
    [[nodiscard]] std::optional<std::array<std::uint8_t, 3>> model_colour(sim::tactical::PlayerId player,
                                                                          const std::string& object_id) const;
    // #3150: model_colour for an instance's type (the pad capture and construction tints).
    [[nodiscard]] std::optional<std::array<std::uint8_t, 3>> model_colour_of_type(sim::tactical::PlayerId player,
                                                                                  sim::tactical::TypeId type_id) const;
    [[nodiscard]] std::optional<sim::tactical::TeamId> team_of(sim::tactical::PlayerId player) const;
    // A start player's faction name (Rebel, Neutral, Pirates, ...); empty in a replay or for another ID.
    [[nodiscard]] std::string player_faction(sim::tactical::PlayerId player) const;

    // Starts the simulation thread and queues the --eawr-live-order orders.
    [[nodiscard]] bool start(std::string& failure);
    // start() in two parts: begin_start does the main-thread work and, with `offload`, runs the session's own start (the
    // world build and the AI host's Lua start) on a worker; finish_start joins it and does the rest (failure reporting,
    // the loaded battle's scheduler, the queued debug orders). `start_ready` is true when finish_start will not wait.
    // The view's destructor joins a start still running. Main thread only.
    [[nodiscard]] bool begin_start(std::string& failure, bool offload);
    [[nodiscard]] bool start_pending() const noexcept;
    [[nodiscard]] bool start_ready() const;
    [[nodiscard]] bool finish_start(std::string& failure);
    // The local player's order input on the view's CommandScheduler (UI-07; selection and
    // clicks come with #82). Main thread only; null before start().
    [[nodiscard]] ui::CommandSink* command_sink() noexcept { return input_sink_ ? input_sink_.get() : scheduler_.get(); }
    void discard_unit_orders(const sim::EntityId entity) {
        if (scheduler_) scheduler_->discard_unit_orders(entity);
    }
    [[nodiscard]] sim::SeatId local_controller_seat() const noexcept { return options_.controller_seat; }
    // #8182: a non-commandable battle view (a spectator): no selection, no orders, no order controls.
    [[nodiscard]] bool view_only() const noexcept { return options_.view_only; }
    [[nodiscard]] bool controller_policy_enabled() const noexcept {
        return battle_frame_.latest && battle_frame_.latest->controller_policy().has_value();
    }
    // #10601: the local seat's side is played by several humans (gifting exists). A 1 against 1 has a policy too.
    [[nodiscard]] bool controller_side_shared() const noexcept {
        if (!controller_policy_enabled()) return false;
        const auto& seats = battle_frame_.latest->controller_policy()->seats;
        const auto local = std::find_if(seats.begin(), seats.end(),
            [&](const auto& row) { return row.seat == options_.controller_seat; });
        return local != seats.end() && std::count_if(seats.begin(), seats.end(), [&](const auto& row) {
            return row.player == local->player && row.kind == sim::SeatKind::human;
        }) > 1;
    }
    [[nodiscard]] bool can_control(const sim::tactical::TacticalInstance& instance) const noexcept;
    // #8822 row 6: whether this seat hears the speech feedback of an ability on `instance`: the controlling seat (a co-op
    // mate or a joiner hears its own units), or the viewer's own battle player when no controller policy is published.
    [[nodiscard]] bool hears_unit_feedback(const sim::tactical::TacticalInstance& instance) const noexcept;
    [[nodiscard]] bool can_control(const sim::EntityId entity) const noexcept {
        if (!controller_policy_enabled()) return true;
        const auto* instance = snapshot_index_.instance(entity);
        return instance && can_control(*instance);
    }
    [[nodiscard]] const std::vector<ui::ObserverOwner>& gift_recipients() const;
    [[nodiscard]] ui::OrderInput* order_input() noexcept { return order_input_.get(); }
    [[nodiscard]] const ui::OrderInput* order_input() const noexcept { return order_input_.get(); }
    [[nodiscard]] bool beacon_available() const noexcept {
        return phase_ == Phase::running && scheduler_ && setup_ && std::any_of(setup_->beacon_rules.begin(),
            setup_->beacon_rules.end(), [this](const auto& rule) { return rule.player == player_; });
    }
    bool place_beacon(const sim::math::Vec3& position) {
        if (options_.view_only || !beacon_available()) return false; // #8182: a watched battle issues no order
        ui::TacticalIntent intent;
        intent.verb = ui::TacticalVerb::beacon;
        intent.destination = position;
        return static_cast<bool>(command_sink()->issue(intent));
    }
    [[nodiscard]] std::vector<sim::tactical::BeaconState> visible_beacons() const {
        return battle_frame_.latest ? battle_frame_.latest->visible_beacons(player_)
            : std::vector<sim::tactical::BeaconState>{};
    }
    [[nodiscard]] std::string beacon_type(const sim::tactical::TypeId type) const {
        if (setup_) for (const auto& rule : setup_->beacon_rules) {
            const auto ship = beacon_ships_.find(rule.player);
            if (rule.type == type && ship != beacon_ships_.end()) return placed_ships_[ship->second].object_id;
        }
        return {};
    }
    [[nodiscard]] const Options& options() const noexcept { return options_; }
    // R-SEL-03: the map light the land battle started in, read when the session starts.
    [[nodiscard]] std::uint32_t land_light() const noexcept { return land_light_; }
    // The tick an order issued now is stamped for (UI-07 scheduler's open tick; the report's evidence).
    [[nodiscard]] std::uint64_t order_tick() const { return scheduler_ ? scheduler_->open_tick() : 0U; }
    [[nodiscard]] bool has_bombardment() const noexcept {
        return land_content_ && setup_ && (!setup_->match_policy || setup_->match_policy->allow_superweapons)
            && land_content_->land.bombardment.row(player_) != nullptr;
    }
    [[nodiscard]] bool land_strike_prevented(const sim::tactical::LandStrikePayload& strike) const {
        return land_content_ && battle_frame_.latest
            && land_content_->land.bombing.prevents_strike(*battle_frame_.latest, player_, strike);
    }
    [[nodiscard]] sim::tactical::PlayerId local_player() const noexcept { return player_; }
    // BA-71: battle parties come from retained setup metadata, including replays.
    [[nodiscard]] bool battle_participant(sim::tactical::PlayerId owner) const noexcept {
        if (!setup_) return false;
        for (const auto& player : setup_->players) {
            if (player.player_id == owner) return player.commandable();
        }
        return false;
    }
    [[nodiscard]] const battle::BattleStart* start_data() const noexcept { return start_ ? &*start_ : nullptr; }
    // The tick the last frame drew (fractional between ticks).
    [[nodiscard]] double presented_tick() const noexcept { return presented_tick_; }
    // #8058 P3: the last frame wanted a tick past the newest published one (the sim did not publish in time; the picture held).
    [[nodiscard]] bool frame_stale() const noexcept { return frame_stale_; }
    // WU-60: the local player just ordered an attack (or a targeted ability) on `target`: flash it, and every member
    // of its squadron. Presentation only.
    void flash_order_target(sim::EntityId target);
    // WSU-65: the bodies the pointer is on, for the next frame's light. Presentation only.
    void set_hover_highlight(std::vector<sim::EntityId> bodies) noexcept { hover_targets_ = std::move(bodies); }
    [[nodiscard]] std::uint64_t order_flashes_started() const noexcept { return order_flashes_started_; }
    struct ClockTrace final {
        double newest{}, before{}, after{}, advance{}, delta{}, rate{}, target_rate{};
        bool valid{}, running{};
        // steady_clock microseconds: this frame's start and the newest published tick's time (report path only).
        double frame_us{}, newest_published_us{};
    };
    [[nodiscard]] const ClockTrace& clock_trace() const noexcept { return clock_trace_; }
    // Every live frame so far, warm-up included.
    [[nodiscard]] std::uint64_t live_frames() const noexcept { return frames_; }
    // Unique per view in this process: a later battle can get the address of an earlier one.
    [[nodiscard]] std::uint64_t serial() const noexcept { return serial_; }
    // The frames shown after the warm-up (scripted f<frame> gestures count these).
    [[nodiscard]] std::uint64_t shown_frames() const noexcept {
        return frames_ > options_.warmup_frames ? frames_ - options_.warmup_frames : 0U;
    }
    // #459: the time panel (docs/behaviour/tactical-time-controls.md). The buttons change only
    // when ticks run (TP-01, TP-02); each change enters the time track (TP-04). Main thread.
    [[nodiscard]] const ui::TimeControls& time() const noexcept { return time_; }
    // #5355: a LAN GC battle child's agreed clock (absent in solo and skirmish) as frame synchronization last read it,
    // and the fast-forward button state derived there: pressed while the agreed tactical rate, or the request still in
    // flight, is the shared 2x. The HUD reads these cached values and never queries the feed (no owner lock per refresh).
    [[nodiscard]] const std::optional<platform::TacticalFeed::AgreedPacing>& agreed_pacing() const noexcept { return agreed_pace_; }
    [[nodiscard]] bool shared_fast_forward_pressed() const noexcept { return shared_fast_forward_pressed_; }
    void press_pause();
    // FC-R03: while a campaign retreat cinematic plays, the battle runs at 30 logical frames per second whatever the
    // speed step or fast forward say. Ignored for a shared clock (LAN, lockstep): its agreed rate is not ours to change.
    void set_cinematic_pacing(bool on);
    bool request_speed(std::uint32_t step);
    void press_fast_forward();
    void resume();
    enum class Phase : std::uint8_t { loading, ready, running, quitting, results, returning };
    [[nodiscard]] Phase phase() const noexcept { return phase_; }
    // WBF-05/10: called after scene, camera and HUD finalization, never by the builder.
    void loading_complete();
    void begin();
    // #453 (docs/behaviour/battle-end.md): the local player's result from the first frame that
    // carries the outcome, and the frame that reached end_tick, where the session halts.
    using BattleEnd = live_session::BattleEnd;
    [[nodiscard]] const std::optional<BattleEnd>& battle_end() const noexcept { return battle_end_; }
    [[nodiscard]] const ui::BattleResults& results() const noexcept { return results_; }
    // DC-4 #8372: whether this battle has used debug commands (the HUD's CHEATS marker); read off the latest snapshot.
    [[nodiscard]] bool cheats_used() const noexcept { return cheats_used_; }
    // DC-7 #8374: a multiplayer battle whose agreed setup (the lobby host's switch) permits cheats: the HUD says "Cheats allowed".
    // A battle of a multiplayer campaign says it too. Single player always permits them and shows nothing until one is used.
    [[nodiscard]] ui::CheatNotice cheat_notice() const noexcept {
        return ui::cheat_notice(observer_multiplayer(), setup_ && setup_->debug_permitted, cheats_used_);
    }
    [[nodiscard]] bool cheats_allowed_line() const noexcept {
        return ui::cheat_notice(observer_multiplayer(), setup_ && setup_->debug_permitted, false) == ui::CheatNotice::allowed;
    }
    // DC-6 viewer attachment (#9035, #8991): the console's battle facts from this view (local player, players, spawnable
    // types, the units the local player sees, the selection, the open tick, the agreed debug permission, the sequences of
    // the local player's order scheduler). False while this view takes no orders: loading, results, a replay or a
    // watched battle. The map mode adds the cursor and camera points.
    // #10547: `selection` is the battle input's current one. The order input's copy is only refreshed when an order is sent.
    [[nodiscard]] bool console_facts(presentation::console::BattleFacts& facts, std::span<const sim::EntityId> selection);
    // #10014: the debug ID viewer's battle half. `debug_ids_live` is console_facts' own rule (a live battle that takes orders:
    // not loading, a replay or a watched battle) together with the agreed debug permission (single player; a multiplayer room
    // only when the host allowed cheats). `debug_id_subject` names a unit the caller took from the fog-filtered pick list: the
    // type's name as the console shows it and its faction; nothing for an entity this view does not hold.
    [[nodiscard]] bool debug_ids_live() const noexcept {
        return phase_ == Phase::running && scheduler_ && setup_ && setup_->debug_permitted && (!replay_ || options_.borrowed_feed)
            && !options_.view_only;
    }
    [[nodiscard]] std::optional<presentation::console::DebugIdEntry> debug_id_subject(sim::EntityId entity) const;
    // The line the map mode drew last (empty: none), for the report only.
    void note_debug_id_line(std::string line) { debug_id_line_ = std::move(line); }
    void note_debug_id_copy(std::string id) { debug_id_copied_ = std::move(id); ++debug_id_copies_; }
    // Queues the console's debug commands on the local player's order scheduler (the path orders take).
    [[nodiscard]] bool console_submit(std::vector<sim::tactical::PlayerCommand> commands);
    // `speed`: a rate of the speed steps (10 20 30 45 60) or fast forward (120); in multiplayer the shared request.
    [[nodiscard]] std::vector<std::string> console_refusals(); // #9969: later refusals of this seat's queued console commands
    [[nodiscard]] bool console_speed(std::uint32_t rate);
    // WBF-43/48: active Quit records an intentional departure; results Exit returns to staging.
    void quit();
    // The in-game menu's confirmed Quit Game: quit(), reporting whether it took effect. False when the
    // battle cannot be left yet (still loading).
    [[nodiscard]] bool leave();
    // #3989: a player's save of this battle (docs/checkpoint-format.md "Skirmish battle saves"). Only a
    // local single-player space skirmish with the AI host saves: not LAN, not an observed or replayed
    // battle, not a campaign's or a land battle.
    [[nodiscard]] bool can_save() const noexcept;
    // Frame thread: starts a save named `name` in `directory` with the view's `hints` (section 0x8000).
    // The simulation thread takes the battle between two ticks (also while paused) and hands the bytes
    // back; service_save() then gives them to a disk worker. False when this battle cannot save or a save
    // is still running. The outcome is save_status() once the file is written or refused.
    [[nodiscard]] bool save_game(std::filesystem::path directory, std::string name, bool overwrite,
                                 std::vector<std::uint8_t> hints);
    // Frame thread, every frame: moves a running save on. True on the frame a save ended.
    bool service_save();
    [[nodiscard]] core::Result<std::string> save_scoring();
    struct SaveStatus final {
        bool running{};
        std::uint64_t written{}, failed{};
        std::string last_name, last_problem; // the last ended save; the problem is empty when it was written
        std::uint64_t last_tick{};
    };
    [[nodiscard]] const SaveStatus& save_status() const noexcept { return save_status_; }
    // The units the last frame drew for the local player (#82 selection and orders).
    [[nodiscard]] const std::vector<VisibleUnit>& visible_units() const noexcept { return visible_; }
    // TSC-06: where the last frame posed a unit, by its ID or by the script reference a direct creation gave it, whether or not
    // the local player sees it (fog, a script hide): what a story cinematic key attached to it follows. Nothing for a unit the
    // frame did not pose.
    struct UnitPose final {
        std::array<double, 3> position{};
        // The drawn model transform without its translation (live::drawn_model_axes), the type's own scale included.
        std::optional<std::array<std::array<double, 3>, 3>> transform;
        double z_adjust{}; // the type's Ranged_Target_Z_Adjust
    };
    [[nodiscard]] std::optional<UnitPose> unit_pose(sim::EntityId entity) const;
    struct RadarMemory final {
        sim::tactical::TypeId type{};
        sim::tactical::PlayerId owner{};
        std::array<double, 3> position{};
        double yaw{};
        std::array<double, 2> world_half_size{};
        bool capture_point{};
        bool retained_model{};
    };
    [[nodiscard]] const std::map<sim::EntityId, RadarMemory>& radar_memories() const noexcept { return radar_memories_; }
    struct LandPickModel {
        std::shared_ptr<ui::PickMesh> mesh;
        float sphere_radius{};
        bool selectable{}, selection_denied{}, mouse_sensitive{};
    };
    [[nodiscard]] const auto& land_pick_models() const noexcept { return land_pick_models_; }
    // MM-24: standalone land capture models can lack a unit-table row. Only build
    // pads inherit the empty-pad display gate after leaving neutral ownership.
    [[nodiscard]] bool standalone_land_point(sim::tactical::TypeId type) const {
        if (!land_content_ || !land_capture_models_.contains(type)) return false;
        const auto* point = economy_.pads.point(type);
        return point && point->captures && !point->build_pad;
    }
    [[nodiscard]] presentation::ui::MinimapLiveState radar_state(sim::EntityId entity) const {
        presentation::ui::MinimapLiveState state;
        const auto* instance = snapshot_index_.instance(entity);
        state.alive = instance != nullptr;
        state.limbo = instance && instance->arrival_hidden();
        // MM-12 / TL-14: a model a script hid gets no live blip either.
        const bool standalone_point = instance && standalone_land_point(instance->type_id);
        state.model_hidden = snapshot_index_.is_script_hidden(entity) || (!standalone_point && !pad_visible(entity));
        state.radar_faded = !options_.reveal && !fade_.opacity(entity).has_value();
        state.replay = options_.fixture == "replay";
        state.locally_visible = options_.reveal || std::binary_search(snapshot_index_.visible().begin(),
            snapshot_index_.visible().end(), entity);
        // WNO-41: a fogged type may still show, but never a stealthed enemy or an unseen script-hidden object.
        state.stealthed = instance && instance->stealth_invisible;
        if (instance && instance->script_hidden && !state.locally_visible) state.limbo = true;
        return state;
    }
    [[nodiscard]] const sim::tactical::PadView* pad_view(sim::EntityId entity) const noexcept;
    // #7192: whether the entity has a model slot of its own (a structure the map composes statically has none); report only.
    [[nodiscard]] bool has_model_slot(const sim::EntityId entity) const { return land_ship_of(entity).has_value(); }
    [[nodiscard]] std::optional<std::size_t> model_slot(const sim::EntityId entity) const { return land_ship_of(entity); }
    // #7192: the capture colorization this pad's model was last given (report only), or null.
    [[nodiscard]] const std::array<float, 3>* pad_tint(const sim::EntityId entity) const noexcept {
        const auto found = pad_tints_.find(entity);
        return found == pad_tints_.end() ? nullptr : &found->second;
    }
    // WBP-55: the clip a capture point's crest was last given, as "idle:<faction>" or "transition:<faction>" (report only).
    [[nodiscard]] std::string pad_crest(const sim::EntityId entity) const {
        const auto found = pad_clips_.find(entity);
        if (found == pad_clips_.end()) return {};
        const std::string faction = player_faction(found->second.faction_of);
        return (found->second.transition ? "transition:" : "idle:") + (faction.empty() ? std::string("Neutral") : faction);
    }
    // K1203: the capture rule the session holds for a type (report only), or null.
    [[nodiscard]] const sim::tactical::CaptureProfile* capture_profile(sim::tactical::TypeId type) const noexcept {
        return economy_.pads.point(type);
    }
    [[nodiscard]] bool pad_visible(sim::EntityId entity) const noexcept;
    [[nodiscard]] bool pad_action_allowed(sim::EntityId entity) const;
    // WLAB-17: a mobile member whose type builds while deployed (no build pad of its own).
    [[nodiscard]] bool mobile_builder(sim::tactical::TypeId type) const {
        return land_content_ && land_content_->land.builder_sellers.contains(type);
    }
    // A click or selection names the company; the order and the cards belong to its building member.
    [[nodiscard]] std::optional<sim::EntityId> builder_member(sim::EntityId entity) const {
        const auto builds = [&](const sim::EntityId id) {
            const auto* body = snapshot_index_.instance(id);
            return body && mobile_builder(body->type_id);
        };
        if (builds(entity)) return entity;
        if (const auto squad = squadron_members_.find(entity); squad != squadron_members_.end())
            for (const auto member : squad->second) if (builds(member)) return member;
        return std::nullopt;
    }
    [[nodiscard]] sim::EntityId company_of(sim::EntityId member) const {
        const auto found = squadron_of_.find(member);
        return found == squadron_of_.end() ? member : found->second;
    }
    [[nodiscard]] sim::EntityId pad_selection_target(sim::EntityId entity) const noexcept;
    [[nodiscard]] const sim::tactical::ConstructionState* pad_construction(sim::EntityId child) const noexcept;
    // #558: what the ticks completed after `after` cost the simulation thread (empty before the
    // session runs); the performance overlay's tick-cost source.
    [[nodiscard]] std::vector<platform::LiveTickCost> tick_costs_after(std::uint64_t after) const;
    // #8058: the session's diagnostics feed (null without a session or for a borrowed feed); the hub's source.
    [[nodiscard]] core::perf_diag::SimFeed* perf_feed() noexcept { return session_ ? session_->perf_feed() : nullptr; }
    // #535: the unit's fog fade opacity this frame (space-fog-presentation.md FW-16 to FW-18); 1
    // when it is not fading (or the fade is off, --eawr-live-reveal).
    [[nodiscard]] float unit_opacity(const sim::EntityId entity) const noexcept {
        return fade_.opacity(entity).value_or(1.0F) * retreat_flight_opacity(entity);
    }
    // #4444 (FS-R07, FC-R04, FC-R05, RC-07): the drawn escape flight of a campaign retreat cinematic. While set, the
    // retreating ships are drawn staged around the entry marker and flown along the departure direction by the
    // simulation's cinematic frame (the simulation keeps them in place); `eye` is the cinematic camera's ship-shot
    // position, the point the object fade is measured from. Presentation only: no simulation state is read or written.
    struct RetreatFlightSetup final {
        presentation::camera::RetreatFlightGeometry geometry;
        presentation::camera::RetreatFlightRates rates;
        std::array<float, 3> eye{};
        float fade_begin{};
        float fade_end{};
    };
    void set_retreat_flight(std::optional<RetreatFlightSetup> setup);
    // RC-07 already applies the distance fade to these slots, including launched squadron members.
    [[nodiscard]] std::set<std::size_t> retreat_flight_slots() const {
        std::set<std::size_t> slots;
        for (const auto& member : retreat_flight_.plan)
            if (const auto ship = composed_ship(member.id)) slots.insert(*ship);
        return slots;
    }
    [[nodiscard]] bool retreat_flight_active() const noexcept { return retreat_flight_.setup.has_value(); }
    // FC-R05: the engine brightness a flying ship shows this frame, nullopt while the ship's own stands.
    [[nodiscard]] std::optional<float> engine_brightness_override(const sim::EntityId entity) const noexcept {
        const auto found = retreat_flight_.brightness.find(entity);
        return found == retreat_flight_.brightness.end() ? std::nullopt : std::optional<float>(found->second);
    }
    // FC-R05: a ship that began its accelerated flight since the last call (the jump sound's moment).
    struct RetreatJump final {
        sim::EntityId entity{};
        sim::tactical::TypeId type{};
        sim::tactical::PlayerId owner{};
        std::array<double, 3> position{};
    };
    [[nodiscard]] std::vector<RetreatJump> take_retreat_jumps() const { return std::exchange(retreat_flight_.jumps, {}); }
    // Whether every entity the session holds is still standing (destroyed units leave it).
    [[nodiscard]] const std::vector<sim::EntityId>& alive_units() const noexcept { return snapshot_index_.alive(); }
    [[nodiscard]] const std::vector<sim::EntityId>& sensor_visible_units() const noexcept { return snapshot_index_.visible(); }
    [[nodiscard]] bool reveal_all() const noexcept { return options_.reveal; }
    // #10794: the multiplayer console reveal. It only changes what is drawn; picking, orders and the simulation keep the
    // local player's real sight.
    void set_local_reveal(bool shown) noexcept { options_.reveal = local_reveal_ = shown; }
    [[nodiscard]] bool local_reveal() const noexcept { return local_reveal_; }
    [[nodiscard]] std::span<const sim::EntityId> unfogged_map_props() const noexcept { return unfogged_map_props_; }
    // One presentation frame: poses the population's live ships and says whether to capture.
    // After a simulation failure it keeps the last poses and carries the error instead. A unit
    // the session destroyed is replaced by its death clone playing its death clip (#81).
    [[nodiscard]] core::Result<BattleScene::Update> frame(BattleScene& population, GodotRenderer& renderer,
                                                      double delta);
    // #421: where death clone `ship` stands at presented tick `tick` and its death clip's frame
    // there, as frame() draws it. Nullopt when the ship is no clone frame() shows, or when at
    // that tick it had not appeared yet or had faded out. `death` is empty for a clone whose clip
    // did not start (it keeps its pose).
    using CloneFrame = live_session::CloneFrame;
    [[nodiscard]] std::optional<double> clone_birth_tick(std::size_t ship) const;
    // Where the death clone of a dead unit lies; nullopt when none is drawn.
    [[nodiscard]] std::optional<std::array<double, 3>> clone_point(sim::EntityId unit) const;
    [[nodiscard]] std::optional<CloneFrame> clone_frame(const BattleScene& population, std::size_t ship,
                                                        double tick) const;
    // #429: retires the ships of the clones frame() stopped drawing. The map mode calls it once
    // the unit emitters have run the frame's samples, a stall's catch-up included, in which such
    // a clone may still have stood; frame() calls it first in case the last frame did not.
    void retire_clones(BattleScene& population, GodotRenderer& renderer,
        const std::function<bool(std::size_t)>& terminal_ready = {});
    // L1.1: the ships retire_clones() will retire, so the frame's readers that now run before it treat them as
    // already gone (what retiring first used to make them answer).
    [[nodiscard]] std::vector<std::size_t> retiring_ships() const;
    // The slots whose death clone plays or retires this frame, ascending: the only ones clone_frame answers for.
    [[nodiscard]] std::vector<std::size_t> clone_ships() const;
    // Stops the session, checks its hashes against a headless run of its recording and writes
    // the requested hash and replay files. Idempotent.
    void finish();
    // #10067: finish() for a quit that leaves the view alive: also stops a session whose start finish_start has not
    // taken over yet (waits for that start).
    void stop_for_quit();
    [[nodiscard]] std::vector<std::uint8_t> finished_replay_bytes(std::string& error);
    [[nodiscard]] std::vector<std::uint8_t> finished_session_replay_bytes(std::string& error);
    // #615: once the simulation thread failed, writes the session's replay through the failed
    // tick beside Godot's log, so the failure replays headless. Once per session.
    void save_failure_replay();
    // The report's "live_session" member, followed by ",\n".
    void write_report(std::ostream& output) const;
    [[nodiscard]] std::string slotless_report_rows() const;

    // What the battle effects (#80) read after each frame(): the two snapshots the poses
    // interpolate, the blend, the events of the ticks newly reached by this frame (oldest first,
    // from the session's event log, so a stall longer than the snapshot history loses none) and
    // where the units the local player sees stand.
    struct BattleFrame final {
        std::shared_ptr<const sim::tactical::TacticalSnapshot> previous;
        std::shared_ptr<const sim::tactical::TacticalSnapshot> latest;
        double alpha{};
        std::vector<platform::LiveTickEvents> reached;
        double presented_tick{};
        // Counts the frames that filled this structure: a frame() that failed or left the battle early keeps the old number.
        std::uint64_t number{};
        // #494: the local player's fog cells after `latest`'s tick, or null in a battle without fog.
        std::shared_ptr<const platform::LiveFog> fog;
    };
    void trace_frames(bool enabled) noexcept { trace_frames_ = enabled; }
    // Frame trace only: the units that entered the battle since the previous call (the first call counts the start
    // force), how many of their types this battle had not held before, and their names ('*' marks such a type).
    struct TraceArrivals final {
        std::size_t units{}, new_types{};
        std::string names;
    };
    [[nodiscard]] TraceArrivals trace_arrivals();
    [[nodiscard]] double bookkeeping_ms() const noexcept { return bookkeeping_ms_; }
    [[nodiscard]] const bookkeeping_trace::Laps& bookkeeping_laps() const noexcept { return bookkeeping_laps_; }
    [[nodiscard]] std::size_t frame_slots_grown() const noexcept { return arrival_slots_.frame_grown; }
    [[nodiscard]] double slot_growth_ms() const noexcept { return arrival_slots_.growth_ms; }
    [[nodiscard]] std::size_t preload_fallbacks() const noexcept {
        return arrival_slots_.warm_fallbacks.size() + static_cast<std::size_t>(arrival_slots_.warm_out_of_memory);
    }
    [[nodiscard]] std::uint64_t frame_launch_read_bytes() const noexcept { return arrival_slots_.frame_launch_read_bytes; }
    [[nodiscard]] double hangar_warm_ms() const noexcept { return arrival_slots_.hangar_frame_ms; }
    [[nodiscard]] std::size_t hangar_warm_slots() const noexcept { return arrival_slots_.hangar_frame_slots; }
    [[nodiscard]] bool warm_campaign_slots(BattleScene&, GodotRenderer&);
    [[nodiscard]] double pose_ms() const noexcept { return pose_ms_; }
    [[nodiscard]] double opacity_ms() const noexcept { return opacity_ms_; }
    // Sub-laps of compose_frame_projectiles (--eawr-perf-trace): the per-tick observe loop, the final observe, the opacity pass.
    [[nodiscard]] double projectile_observe_ticks_ms() const noexcept { return projectile_observe_ticks_ms_; }
    [[nodiscard]] double projectile_observe_final_ms() const noexcept { return projectile_observe_final_ms_; }
    [[nodiscard]] double projectile_opacity_ms() const noexcept { return projectile_opacity_ms_; }
    [[nodiscard]] double tick_wait_ms() const noexcept { return tick_wait_ms_; }
    [[nodiscard]] double live_frame_ms() const noexcept { return live_frame_ms_; }
    [[nodiscard]] double session_tail_ms() const noexcept { return session_tail_ms_; }
    [[nodiscard]] std::optional<BattleScene::LivePose> land_birth_pose(sim::EntityId entity,
        const sim::tactical::TacticalSnapshot& birth) const;
    struct InfantryAim {
        std::optional<float> yaw;
        std::optional<std::uint32_t> bone;
        sim::EntityId target{};
        bool fired{};
    };
    [[nodiscard]] const InfantryAim* infantry_aim(sim::EntityId entity, std::uint64_t tick) const noexcept {
        const auto row = land_playback_.find(entity);
        return row != land_playback_.end() && row->second.tick == tick && row->second.aim.yaw ? &row->second.aim : nullptr;
    }
    // WLAN-23: a land unit's draw and holster cues of the motion ticks after `tick`.
    [[nodiscard]] std::span<const animation::HolsterCue> land_holster_cues_after(sim::EntityId entity,
                                                                               std::uint64_t tick) const noexcept;
    // WLAN-25: the unit's engine loops may not start.
    [[nodiscard]] bool land_engine_loops_blocked(sim::EntityId entity) const noexcept;
    [[nodiscard]] bool land_deployed_gait(sim::EntityId entity) const noexcept {
        const auto row = land_playback_.find(entity);
        return row != land_playback_.end() && row->second.deployed_gait;
    }
    [[nodiscard]] std::size_t land_flybys_after(sim::EntityId entity, std::uint64_t tick) const noexcept {
        const auto row = land_playback_.find(entity);
        if (row == land_playback_.end()) return 0;
        const auto& starts = row->second.flight.starts;
        return static_cast<std::size_t>(starts.end() - std::upper_bound(starts.begin(), starts.end(), tick));
    }
    // The playback each motion tick advanced a member's clip by, for animation-driven sound (AnimationSFXMaps.txt).
    struct LandClipSpan {
        std::uint64_t tick{};
        const std::string* clip{}; // lowercase .ala stem
        audio::AnimationClipSpan span;
    };
    // AnimationSFXMaps.txt rows of a death clip (ground slam, fall): the clone's clip span at the body.
    struct DeathClipSpan {
        std::uint64_t sequence{};
        sim::EntityId unit{}; // the destroyed unit whose clone plays
        const std::string* clip{}; // lowercase .ala stem
        audio::AnimationClipSpan span;
        sim::math::Vec3 position{};
    };
    [[nodiscard]] std::span<const DeathClipSpan> death_clip_spans_after(const std::uint64_t sequence) const noexcept {
        const auto first = std::upper_bound(death_clip_spans_.begin(), death_clip_spans_.end(), sequence,
            [](std::uint64_t at, const DeathClipSpan& item) { return at < item.sequence; });
        return {death_clip_spans_.data() + (first - death_clip_spans_.begin()),
            static_cast<std::size_t>(death_clip_spans_.end() - first)};
    }
    // The same for a landing transport's LAND and TAKEOFF clips.
    struct TransportClipSpan {
        std::uint64_t sequence{};
        live::LandTransportClipSpan clip;
    };
    [[nodiscard]] std::span<const TransportClipSpan> transport_clip_spans_after(const std::uint64_t sequence) const noexcept {
        const auto first = std::upper_bound(transport_clip_spans_.begin(), transport_clip_spans_.end(), sequence,
            [](std::uint64_t at, const TransportClipSpan& item) { return at < item.sequence; });
        return {transport_clip_spans_.data() + (first - transport_clip_spans_.begin()),
            static_cast<std::size_t>(transport_clip_spans_.end() - first)};
    }
    // UA-07: the draw that picks one of `unit`'s Death_Clone alternatives; the wreck and its effects share it.
    [[nodiscard]] std::uint64_t death_clone_draw(sim::EntityId unit, std::uint64_t death_tick) const;
    // UA-17: wrecks that left where the player could see them, oldest first.
    [[nodiscard]] std::span<const WreckEnd> wreck_ends_after(const std::uint64_t sequence) const noexcept {
        if (wreck_ends_.empty()) return {};
        const auto first = std::upper_bound(wreck_ends_.begin(), wreck_ends_.end(), sequence,
            [](std::uint64_t at, const WreckEnd& item) { return at < item.sequence; });
        return {wreck_ends_.data() + (first - wreck_ends_.begin()), static_cast<std::size_t>(wreck_ends_.end() - first)};
    }
    [[nodiscard]] std::span<const LandClipSpan> land_clip_spans_after(sim::EntityId entity, std::uint64_t tick) const noexcept {
        const auto row = land_playback_.find(entity);
        if (row == land_playback_.end()) return {};
        const auto& spans = row->second.clip_spans;
        const auto first = std::upper_bound(spans.begin(), spans.end(), tick,
            [](std::uint64_t at, const LandClipSpan& item) { return at < item.tick; });
        return {&*first, static_cast<std::size_t>(spans.end() - first)};
    }
    // `type` and `layer` name a clip type and its index together (live::clip_variant).
    struct LandAnimationSample {
        std::size_t type;
        float rate;
        std::uint64_t position;
        std::optional<std::size_t> layer;
        std::uint64_t layer_position;
    };
    [[nodiscard]] std::optional<LandAnimationSample> land_animation_sample(sim::EntityId entity) const noexcept {
        const auto found = land_playback_.find(entity);
        return found != land_playback_.end() && found->second.initialized
            ? std::optional(LandAnimationSample{found->second.type, found->second.rate, found->second.position,
                found->second.layer, found->second.layer_position}) : std::nullopt;
    }
    [[nodiscard]] double clip_pose_ms() const noexcept { return clip_pose_ms_; }
    [[nodiscard]] const space::SnapshotIndex& snapshot_index() const noexcept { return snapshot_index_; }
    void set_pose_workers(const particles::StepExecutor* workers) noexcept { pose_workers_ = workers; }
    [[nodiscard]] const BattleFrame& battle_frame() const noexcept { return battle_frame_; }
    [[nodiscard]] std::shared_ptr<const platform::LiveFog> fog_at(std::uint64_t tick) const {
        return session_ ? session_->fog_at(tick) : nullptr;
    }
    [[nodiscard]] ui::TeamResearchView team_research_view() const noexcept {
        const auto& snapshot = battle_frame_.latest;
        if (!snapshot) return {{}, {}, player_, 0};
        // WPR-72: land production displays the presented frame, which can trail the
        // latest ledger by one tick. Keep purchases, cancels and completions authoritative.
        const auto progress_tick = land_content_
            ? static_cast<std::uint64_t>(std::max(0.0, presented_tick()))
            : snapshot->completed_tick();
        return {snapshot->economy(), snapshot->relations(), player_, progress_tick};
    }
    // The multiplayer roster rows (mp_roster.hpp): the session's seats and the latest snapshot, display only. Empty for a
    // single-player or replay session and before the first snapshot. Allied credits are a display filter (skirmish only).
    [[nodiscard]] std::vector<ui::mp_roster::Row> roster_rows() const {
        const auto& snapshot = battle_frame_.latest;
        if (!multiplayer() || !snapshot) return {};
        const auto lan = lan_view();
        if (lan.roster.size() < 2) return {};
        std::vector<ui::mp_roster::SeatInfo> seats;
        seats.reserve(lan.roster.size());
        for (const auto& seat : lan.roster)
            seats.push_back({seat.player, seat.name, seat.faction, seat.team, seat.local, seat.departed, seat.rtt_ms, false});
        auto eliminated = ui::mp_roster::eliminated_players(*snapshot);
        for (const auto player : options_.roster_fixture_out) eliminated.push_back(player);
        std::sort(eliminated.begin(), eliminated.end());
        auto rows = ui::mp_roster::build_rows({seats, snapshot->relations(), snapshot->economy(), eliminated, player_, true});
        if (start_) ui::mp_roster::apply_start_factions(rows, start_->players);
        for (auto& row : rows) {
            row.colour = player_colour(row.player);
            if (!row.colour) {
                const auto seat = std::find_if(lan.roster.begin(), lan.roster.end(), [&](const auto& entry) { return entry.player == row.player; });
                if (seat != lan.roster.end() && seat->colour < lobby_palette_.size()) row.colour = lobby_palette_[seat->colour];
            }
            row.host = !lan.roster.empty() && lan.roster.front().player == row.player;
        }
        if (start_) for (const auto& player : start_->players) {
            if (!player.lobby || player.human) continue;
            if (std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.player == player.player.player_id; })) continue;
            ui::mp_roster::Row row;
            row.player = player.player.player_id;
            row.faction = player.faction;
            row.team = player.player.team_id;
            row.has_team = true;
            row.ai = true;
            row.colour = player_colour(row.player);
            rows.push_back(std::move(row));
        }
        return rows;
    }
    [[nodiscard]] const RenderClock& render_clock() const noexcept { return render_clock_; }
    [[nodiscard]] std::optional<BattleEffects::UnitFrame> unit_frame(sim::EntityId entity) const;
    [[nodiscard]] bool script_sound_silent(sim::EntityId entity, bool fallback) const {
        return script_sound_silence_.silent(entity, fallback);
    }
    // WBS-03: the highest damage stage a composed unit of the type has a model part for; empty when it has none or no such
    // unit was composed yet.
    [[nodiscard]] std::optional<std::uint32_t> damage_stage_highest(sim::tactical::TypeId type) const {
        const auto found = damage_stage_highest_.find(type);
        return found == damage_stage_highest_.end() ? std::nullopt : found->second;
    }
    // Report path only (--eawr-perf-movers): the content name of a unit type, empty while the type table is not indexed yet
    // or for a type that is not a unit. Not hashed, saved or replayed.
    [[nodiscard]] std::string unit_type_name(sim::tactical::TypeId type) const {
        const auto found = presentation_types_.find(type);
        if (found != presentation_types_.end()) return found->second->id;
        const auto object = land_object_names_.find(type);
        return object == land_object_names_.end() ? std::string{} : object->second;
    }
    // This frame's unit poses, ascending by entity, for a caller that walks them in step with the ascending instances.
    [[nodiscard]] const std::map<sim::EntityId, BattleEffects::UnitFrame>& unit_frames() const noexcept { return unit_frames_; }
    // The light scale this frame draws the unit with (its flashes, pulses and tints).
    [[nodiscard]] std::array<float, 3> unit_light(const sim::EntityId entity) const noexcept {
        for (const auto& [unit, light] : lit_units_) if (unit == entity) return light;
        return {1.0F, 1.0F, 1.0F};
    }
    [[nodiscard]] std::optional<std::size_t> composed_ship(sim::EntityId entity) const noexcept {
        if (const auto found = ship_of_entity_.find(entity); found != ship_of_entity_.end()) return found->second;
        if (const auto found = launched_ship_of_entity_.find(entity); found != launched_ship_of_entity_.end()) return found->second;
        return std::nullopt;
    }
    // The session's snapshot of `tick` while its history still holds it (#406: the unit emitters
    // place each sample a stalled frame catches up on at that sample's own tick); null otherwise.
    [[nodiscard]] std::shared_ptr<const sim::tactical::TacticalSnapshot> snapshot_at(std::uint64_t tick) const;
    // L1.2: the history as of now, one lock; empty without a session. Read it with platform::LiveSession::snapshot_in.
    [[nodiscard]] platform::LiveSession::SnapshotHistory history_copy() const;
    // Land movement debug overlay: a read-only copy, null in a space battle or while the session is busy.
    [[nodiscard]] std::shared_ptr<const sim::tactical::LandOverlayData> land_overlay() const;
    // #12420: the feed's copies for the console's `collision` and `navmesh` overlays (LiveSession has the contract).
    [[nodiscard]] std::shared_ptr<const sim::tactical::CollisionOverlayData> collision_overlay(
        sim::tactical::CollisionOverlayFilter filter, std::optional<std::uint64_t> drawn_tick) const;
    [[nodiscard]] std::shared_ptr<const sim::tactical::LandNavOverlayData> land_nav_overlay(
        sim::tactical::LandNavLayer layer, std::optional<std::uint64_t> drawn_revision) const;
    [[nodiscard]] std::optional<sim::tactical::LandNavLayer> land_nav_layer(sim::EntityId object) const;
    [[nodiscard]] bool follow_land_nav_layer(std::span<const sim::EntityId> selection, bool wait,
        std::optional<sim::tactical::LandNavLayer>& layer) const;
    // #425: the squadron `craft` flies in (its container and launch roster), or null. #518: a
    // squadron a spawner launches registers when a snapshot first lists it, like the setup's; a
    // craft keeps its squadron for life.
    [[nodiscard]] const sim::tactical::Squadron* squadron_of(sim::EntityId craft) const noexcept;
    // #530 (docs/behaviour/space-purchasing.md PU-60 to PU-68): the session's economy rules (empty
    // in a battle without them), the local player's economy in the latest snapshot, and the
    // command bar's buy, cancel and reinforce requests. They go through the order scheduler like any
    // order, so they reach the simulation at a tick boundary and enter the replay.
    [[nodiscard]] const sim::tactical::EconomyRules& economy() const noexcept { return economy_; }
    [[nodiscard]] const sim::tactical::VictoryRules& victory() const noexcept { return victory_; }
    // The nested handler a land heal_pulse names by slot, or null.
    [[nodiscard]] const sim::tactical::SpecialAbilityProfile* land_special_handler(const sim::tactical::TypeId type,
                                                                                 const std::uint32_t slot) const noexcept {
        const auto* profile = land_content_ ? land_content_->abilities.find(type) : nullptr;
        return profile && slot < profile->special.size() ? &profile->special[slot] : nullptr;
    }
    [[nodiscard]] const sim::tactical::EconomyView* local_economy() const;
    [[nodiscard]] ui::PoolPopulation pool_population(const sim::tactical::EconomyView& ledger) const {
        if (!standalone_land_session_ || !battle_frame_.latest || !land_content_)
            return {ledger.population, ledger.population};
        const auto& rules = land_content_->land.reinforcement;
        const auto reserved = standalone_land_session_->land_reserved_population_at(
            battle_frame_.latest->completed_tick(), player_, land_content_->land);
        return ui::land_pool_population(ledger, reserved, rules.cap(player_), rules.allow_fraction);
    }
    // SND-39: no room is left for the local player's reinforcements. On land the room follows the points held in `at`.
    [[nodiscard]] bool population_full(const sim::tactical::EconomyView& ledger, const sim::tactical::TacticalSnapshot& at) const {
        const auto* rules = land_content_ ? &land_content_->land.reinforcement : nullptr;
        const auto curve = rules ? rules->cap(player_) : std::nullopt;
        if (!curve) return ledger.population >= ledger.population_cap;
        return static_cast<std::int64_t>(pool_population(ledger).displayed) >= ui::land_population_ceiling(*rules, at.instances(), *curve,
            [&](const sim::tactical::PlayerId owner) { return owner == player_ || (rules->multiplayer && is_ally_of_local(owner)); });
    }
    [[nodiscard]] bool command_pending(const ui::TacticalIntent& intent) const { return scheduler_ && scheduler_->consumed(intent); }
    [[nodiscard]] std::uint64_t pending_revision() const { return scheduler_ ? scheduler_->reservation_revision() : 0; }
    [[nodiscard]] const sim::tactical::GarrisonTimerView* local_garrison_timer() const noexcept;
    [[nodiscard]] std::uint64_t reinforcement_notifications() const noexcept { return reinforcement_notifications_; }
    [[nodiscard]] double reinforcement_notification_tick() const noexcept { return reinforcement_notification_tick_; }
    // Pass the selected station for ordinary purchases, invalid_entity_id for pad construction.
    [[nodiscard]] ui::BuildOptionState build_menu_state(const sim::tactical::BuildOption& option, sim::EntityId producer) const;
    // The local player's faction ID in the setup (the station menus' key), or nothing.
    [[nodiscard]] std::optional<sim::tactical::FactionId> local_faction_id() const noexcept;
    // The menu a selected producer offers the local buyer. WPR-33/WPR-22: an ordinary (allied) producer
    // lists its OWNER's faction menu, as the session's build gate does; construction pads list the builder's.
    [[nodiscard]] const sim::tactical::StationMenu* producer_menu(const sim::tactical::TacticalInstance& instance) const noexcept;
    [[nodiscard]] bool hardpoint_repair_allowed(sim::EntityId station, std::uint32_t hardpoint) const;
    bool repair_hardpoint(sim::EntityId station, std::uint32_t hardpoint);
    bool buy(sim::EntityId station, sim::tactical::TypeId type);
    bool special_fire(sim::EntityId source, sim::EntityId target);
    // HCB-47: the Death Star switch's request for `stage` on the object; false when the sink refused it or one is pending.
    bool superweapon_request(sim::EntityId unit, sim::tactical::TswStage stage);
    [[nodiscard]] bool pad_sale_allowed(sim::EntityId child, bool single_step = false) const;
    bool sell_pad_structure(sim::EntityId child, bool single_step = false);
    bool cancel_build(sim::tactical::BuildQueue queue, std::uint64_t entry_id);
    bool reinforce(sim::tactical::TypeId type, const sim::math::Vec3& point);
    // WR-X01: EAWR extension, wheel up adds 15 degrees; the local player's choice lasts this battle.
    bool rotate_reinforcement(double detents);
    [[nodiscard]] sim::math::Fixed reinforcement_facing() const noexcept;
    using ReinforcementFeedback = live_session::ReinforcementFeedback;
    void reinforcement_feedback(ReinforcementFeedback::Kind kind, sim::tactical::TypeId type = {});
    [[nodiscard]] std::vector<ReinforcementFeedback> take_reinforcement_feedback() {
        return std::exchange(reinforcement_feedback_, {});
    }
    [[nodiscard]] bool reinforcement_allowed() const;
    [[nodiscard]] bool reinforcement_room(sim::tactical::TypeId type) const;
    // TM-10: a drop made while paused waits for the next tick that runs. Until the snapshot shows
    // it applied, the reserve pane leaves its unit out and counts its population, so the same
    // reserve unit cannot be dropped twice.
    [[nodiscard]] std::vector<sim::tactical::TypeId> reinforcement_pool() const;
    [[nodiscard]] std::vector<sim::tactical::ReserveView> campaign_reinforcement_pool() const;
    [[nodiscard]] bool select_campaign_reinforcement(std::uint64_t token);
    [[nodiscard]] std::size_t pending_reinforcements() const;
    // #7190: a land battle's drop ground, the allied reinforcement points at their enabling radius, from the last published
    // snapshot; empty in space. Presentation input only.
    struct LandDeployRing { double x{}, y{}, radius{}; sim::tactical::TypeId type{}; };
    [[nodiscard]] std::vector<LandDeployRing> land_deploy_rings() const;
    // The object types that enable landing (positive Reinforcement_Enabling_Radius), with their names; empty in space.
    [[nodiscard]] std::vector<std::pair<sim::tactical::TypeId, std::string>> land_deploy_types() const;
    // LDZ-01: the local player's own retreat is counting down or under way.
    [[nodiscard]] bool local_player_retreating() const;
    // #7251: the land members bound to a drawn ship after tick zero (a landed reinforcement company), for the rig report.
    [[nodiscard]] std::size_t land_landed_bound() const noexcept { return land_landed_bound_; }
    // Owner status at the presented whole tick. A slot is a visual only and never binds a unit.
    [[nodiscard]] std::span<const platform::LiveLandTransport> land_transports(std::uint64_t tick) const noexcept {
        if (tick != land_playback_tick_) return {};
        return land_transports_;
    }
    struct LandTransportSlot {
        const units::LandLandingData* data{};
        std::optional<std::size_t> ship; // absent if the mounted type failed to compose
        std::optional<std::size_t> row;  // only while posed in this frame
        std::size_t request{};
    };
    [[nodiscard]] std::span<const LandTransportSlot> land_transport_slots() const noexcept { return land_transport_slots_; }
    [[nodiscard]] const BattleScene::LiveClipPose& transport_request(const LandTransportSlot& slot) const {
        return clip_poses_.at(slot.request);
    }
    // #7190: the simulation's reason for the local player's latest refused reinforcement, and the tick that decided it.
    struct ReinforcementRefusal {
        sim::tactical::RejectReason reason{};
        std::uint64_t tick{};
        bool operator==(const ReinforcementRefusal&) const = default;
    };
    [[nodiscard]] const std::optional<ReinforcementRefusal>& reinforcement_refusal() const noexcept { return reinforcement_refusal_; }
    // WR-13: preview pose input only; simulation is queried through its nonblocking platform seam.
    void placement_preview(std::optional<sim::tactical::TypeId> type, std::optional<sim::math::Vec3> point);
    [[nodiscard]] bool placement_valid() const noexcept { return preview_verdict_.valid() && reinforcement_allowed(); }
    using EconomyRequests = live_session::EconomyRequests;
    [[nodiscard]] const EconomyRequests& economy_requests() const noexcept { return economy_requests_; }
    // Opt-in diagnostic registration; borrows components through the final frame.
    void memory_capacity_probe(std::function<diagnostics::MemoryCapacity()> probe) {
        memory_capacity_probe_ = std::move(probe);
    }
    void owner_census_probe(std::function<void(diagnostics::OwnerCensus&)> probe) {
        owner_census_probe_ = std::move(probe);
    }
    void capture_memory_capacity_post_load(const BattleScene& population);
    // The unit and combat tables the session runs with (prepare() loaded them).
    [[nodiscard]] const units::UnitTables* tables() const noexcept { return tables_.get(); }
    // WDF-05: the space map's box whose low corner starts the fighter grids; the world origin without content.
    [[nodiscard]] sim::tactical::MapBox map_box() const noexcept { return content_ ? content_->map_box : sim::tactical::MapBox{}; }
    [[nodiscard]] const sim::tactical::CombatTable* combat() const noexcept { return content_ ? &content_->combat : nullptr; }
    // The combat rows the presentation resolves weapon looks from: a land battle keeps them in its own content.
    [[nodiscard]] const sim::tactical::CombatTable* effects_combat() const noexcept {
        return land_content_ ? &land_content_->combat : combat();
    }
    // The battle effects' data the preparation ahead of Start made from exactly these tables, once; it may still run.
    [[nodiscard]] std::shared_ptr<BattleEffectsAhead> take_effects_ahead() noexcept { return std::exchange(effects_ahead_, nullptr); }
    [[nodiscard]] const sim::tactical::MotionTable* motion() const noexcept { return content_ ? &content_->motion : nullptr; }
    [[nodiscard]] const sim::tactical::DurabilityTable* durability() const noexcept {
        return content_ ? &content_->durability : nullptr;
    }
    [[nodiscard]] const sim::tactical::DurabilityTable* world_durability() const noexcept {
        return land_content_ ? &land_content_->durability : durability();
    }
    [[nodiscard]] bool show_energy_bars() const noexcept { return show_energy_bars_; }
    // #424: the squadron (team container) of each craft of the registered squadrons (the start's
    // and, #518, the launched ones), and their craft.
    [[nodiscard]] const std::map<sim::EntityId, sim::EntityId>& squadron_of() const noexcept { return squadron_of_; }
    [[nodiscard]] const std::map<sim::EntityId, std::vector<sim::EntityId>>& squadron_members() const noexcept {
        return squadron_members_;
    }
    // #632 (foc-battle-world-ui WU-37, WU-38): whether a squadron came out of a hangar after tick
    // zero, and whether a player is an ally of the local player (the flag shows on allies' icons).
    [[nodiscard]] bool squadron_launched(sim::EntityId container) const;
    // The type of the unit whose hangar launched the craft or ship, for the launch log lines; "unknown" once it is gone.
    [[nodiscard]] std::string launch_carrier(sim::EntityId entity) const;
    [[nodiscard]] bool is_ally_of_local(sim::tactical::PlayerId owner) const;
    // #391: sets up the breakoff props of the session's units as placed ships (after prepare(),
    // before placed_ships() is composed); every frame() then spawns and poses them.
    void attach_debris(DebrisProps& debris);
    // #456: the model projectiles' slots join the placed ships (after attach_debris, before
    // placed_ships() is composed); every frame() then poses the model projectiles in flight.
    void attach_projectile_models(BattleEffects& effects);

    // The error of a frame that failed; in a network battle it also logs why and at which tick the battle ended.
    [[nodiscard]] core::Diagnostic frame_failure(std::string message) const;

private:
    void synchronize_frame_lan();
    void register_frame_squadrons(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& previous,
        const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest);
    void collect_frame_events(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        std::optional<std::uint64_t>& lost_through);
    void observe_frame_ability_lights(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest);
    void observe_frame_outcome(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest);
    void publish_frame_snapshot(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& previous,
        const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        double alpha,
        const std::optional<std::uint64_t>& lost_through);
    void index_frame_construction(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest);
    std::optional<core::Diagnostic> remember_frame_fog(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population,
        GodotRenderer& renderer,
        const std::vector<sim::EntityId>& visible_now,
        const std::vector<sim::EntityId>& drawn_now,
        std::vector<sim::EntityId>& immediate,
        std::vector<live::FogGhosts::Observation>& observations);
    void advance_frame_visibility(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        const std::vector<sim::EntityId>& alive_now,
        const std::vector<sim::EntityId>& drawn_now,
        const std::vector<sim::EntityId>& immediate);
    void collect_frame_fades(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        const std::vector<sim::EntityId>& drawn_now,
        std::vector<sim::EntityId>& fading_entities);
    void bind_frame_units(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        const std::vector<live::LiveUnitPose>& poses,
        const std::vector<live::LiveUnitPose>& spinning,
        const std::vector<sim::EntityId>& visible_now);
    std::optional<core::Diagnostic> compose_frame_units(BattleScene& population,
        const std::vector<live::LiveUnitPose>& poses,
        const std::vector<live::LiveUnitPose>& spinning,
        std::vector<BattleScene::LivePose>& live,
        std::vector<BattleScene::LiveClipPose>& clip_poses);
    void compose_frame_wrecks(BattleScene& population,
        GodotRenderer& renderer,
        std::vector<BattleScene::LivePose>& live,
        std::vector<BattleScene::LiveClipPose>& clip_poses);
    void compose_frame_projectiles(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& previous,
        const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population,
        GodotRenderer& renderer,
        std::vector<BattleScene::LivePose>& live);
    std::optional<core::Diagnostic> compose_frame_preview(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population,
        GodotRenderer& renderer,
        std::vector<BattleScene::LivePose>& live);
    void compose_frame_beacons(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        std::vector<BattleScene::LivePose>& live);
    void apply_frame_opacity(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population,
        GodotRenderer& renderer,
        const std::vector<live::LiveUnitPose>& poses,
        std::map<sim::EntityId, std::array<float, 3>>& visual_scales);
    void apply_frame_shield_flashes(BattleScene& population,
        GodotRenderer& renderer,
        const std::map<sim::EntityId, std::array<float, 3>>& visual_scales, double delta);
    void publish_frame_instances(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population,
        GodotRenderer& renderer,
        const std::vector<live::FogGhosts::Observation>& observations,
        BattleScene::Update& update);
    std::optional<core::Diagnostic> schedule_frame_capture(BattleScene::Update& update);

    void write_report_identity(std::ostream& output) const;
    void write_report_carrier_riders(std::ostream& output) const;
    void write_report_results(std::ostream& output) const;
    void write_report_intentional_quits(std::ostream& output) const;
    void write_report_beacons(std::ostream& output) const;
    void write_report_runtime(std::ostream& output) const;
    void write_report_slots(std::ostream& output) const;
    void write_report_squadrons(std::ostream& output) const;
    void write_report_frame_progress_and_visibility(std::ostream& output) const;
    void capture_memory_capacity(const BattleScene& population);
    void capture_memory_capacity_600(const BattleScene& population);
    [[nodiscard]] std::string memory_capacity_snapshot(const BattleScene& population,
        const char* boundary, double presented_tick, std::uint64_t snapshot_tick, bool include_owner_census) const;
    std::string memory_capacity_report_;
    std::string memory_capacity_600_report_;
    std::string memory_capacity_post_load_report_;
    std::function<diagnostics::MemoryCapacity()> memory_capacity_probe_;
    std::function<void(diagnostics::OwnerCensus&)> owner_census_probe_;
    void write_report_fog(std::ostream& output) const;
    void write_report_battle_start(std::ostream& output) const;
    void write_report_time_controls(std::ostream& output) const;
    void write_report_light_effects(std::ostream& output) const;
    void write_report_visibility_blends(std::ostream& output) const;
    void write_report_own_units(std::ostream& output) const;
    void write_report_object_turrets(std::ostream& output) const;
    void write_report_launch_colours(std::ostream& output) const;
    void write_report_hostile_units(std::ostream& output) const;
    void write_report_orders(std::ostream& output) const;
    void write_report_first_hits(std::ostream& output) const;
    void write_report_rejected_orders(std::ostream& output) const;
    void write_report_ai(std::ostream& output) const;
    void write_report_ability_effects(std::ostream& output) const;
    void write_report_pads(std::ostream& output) const;
    void write_report_economy(std::ostream& output) const;
    void write_report_placement_preview(std::ostream& output) const;
    void write_report_arrivals(std::ostream& output) const;
    void write_report_death_clones(std::ostream& output) const;
    void write_report_spin_away(std::ostream& output) const;
    void write_report_event_gaps(std::ostream& output) const;
    void write_report_final_state(std::ostream& output) const;
    void write_report_battle_end(std::ostream& output) const;
    void write_report_status(std::ostream& output) const;

    [[nodiscard]] bool prepare_head(const vfs::Vfs& filesystem, std::string_view map_path, std::string& failure,
                                    const BattleSource*& source);
    [[nodiscard]] bool prepare_tail(const vfs::Vfs& filesystem, const data::Catalog& catalog, std::string_view map_path,
                                    std::optional<battle::ArrivalPlan>& selected_arrivals, std::string& failure);
    struct TailTask;
    [[nodiscard]] TailTask prepare_tail_task(const vfs::Vfs& filesystem, const data::Catalog& catalog,
                                              std::string map_path, std::optional<battle::ArrivalPlan>& selected_arrivals,
                                              std::string& failure);
    // FW-30: whether the type's fog copy takes the neutral look, and the neutral idle poses of those copies.
    [[nodiscard]] bool fog_capture_point(const units::UnitType& type) const;
    [[nodiscard]] bool prepare_neutral_fog_poses(const vfs::Vfs& filesystem, const data::Catalog& catalog, std::string& failure);
    void begin_source(BattlePreparation& prepared);
    void end_source(BattlePreparation& prepared, std::optional<battle::ArrivalPlan>& arrivals);
    [[nodiscard]] bool prepare_source(const BattleSource& source, const vfs::Vfs& filesystem,
        const data::Catalog& catalog, std::string_view map_path, std::optional<battle::ArrivalPlan>& arrivals,
        std::string& failure);
    // #459: hands the time panel's state to the session (pause, target rate).
    void apply_time();

    [[nodiscard]] bool prepare_land(const vfs::Vfs&, const data::Catalog&, std::string_view, std::string&);
    // WGT-120: the neutral owners and the types' own colours (space prepare_tail and land prepare_land).
    void prepare_no_colorization(const data::Catalog& catalog);
    // HCB-12 / #9426: the beacon model slots of the setup's beacon rules (space prepare_tail and land prepare_land).
    // A type the catalog lacks gets no slot and is reported once (owner rule 12-08); never a start failure.
    void prepare_beacon_models(const data::Catalog*);
    void bind_land_roster(const platform::LiveSession&);
    void advance_land_playback(BattleScene&, const platform::LiveLandMotion&);
    std::optional<sim::tactical::TacticalContent> land_content_;
    Options options_;
    std::shared_ptr<skirmish::LandContentInputs> staged_land_bindings_;
    std::string staged_land_bindings_error_;
    bool land_bindings_staged_{};
    std::optional<battle::BattleStart> start_;
    // #79: the FoC AI beside the world (m2 with the AI on), and the players it runs.
    std::shared_ptr<const platform::LiveScripts> ai_scripts_;
    std::vector<sim::tactical::PlayerId> ai_players_;
    // --eawr-live-ai has no effect outside the live m2/skirmish starts (report row + warning).
    bool ai_flag_ignored_{};
    bool frame_stale_{};
    bool show_energy_bars_{};
    std::optional<sim::tactical::TacticalSetup> setup_;
    std::map<sim::tactical::PlayerId, std::size_t> beacon_ships_;
    std::vector<std::array<std::uint8_t, 3>> ping_palette_;
    std::optional<sim::tactical::TacticalReplay> replay_;
    std::shared_ptr<const units::UnitTables> tables_;
    std::map<sim::tactical::TypeId, const units::UnitType*> presentation_types_;
    std::map<sim::EntityId, sim::tactical::ConstructionState> presented_construction_;
    std::shared_ptr<const sim::tactical::TacticalSnapshot> construction_snapshot_;
    std::set<sim::EntityId> traced_units_;          // trace_arrivals only
    std::set<sim::tactical::TypeId> traced_types_;  // trace_arrivals only
    std::map<sim::EntityId, sim::EntityId> construction_successors_;
    std::map<sim::EntityId, std::array<float, 3>> pad_tints_;
    // #9390: the hologram fill a capture point shows (debug build hologram fill); present once a capture began there,
    // because retail writes the hologram only while a transition runs and keeps the last value.
    std::map<sim::EntityId, float> pad_hologram_fills_;
    // #9390: a capture point's last transition and whether it was advancing toward its target or falling back (the
    // capture service's fill follows the owner it moves toward this step).
    struct PadCaptureProgress {
        double last{};
        bool advancing{true};
    };
    std::map<sim::EntityId, PadCaptureProgress> pad_capture_progress_;
    std::map<sim::EntityId, ui::CapturePointClip> pad_clips_; // WBP-55
    std::map<sim::EntityId, std::uint64_t> pad_empty_since_; // WBP-32 presentation epochs
    std::shared_ptr<const skirmish::SessionContent> content_;
    std::shared_ptr<BattleEffectsAhead> effects_ahead_; // until take_effects_ahead()
    sim::tactical::VictoryRules victory_; // #77: the start's victory rules
    sim::tactical::EconomyRules economy_; // #530: the start's economy
    EconomyRequests economy_requests_;
    // The session's command source reads the scheduler on the simulation thread: both are
    // declared before session_, which is stopped and destroyed first.
    std::shared_ptr<ui::CommandScheduler> scheduler_;
    std::unique_ptr<ui::OrderInput> order_input_;
    std::unique_ptr<ui::CommandSink> input_sink_;
    std::string recovery_input_feedback_;
    std::shared_ptr<platform::TacticalFeed> session_;
    struct GarrisonPointer { // the last answer, kept while the battle steps
        sim::EntityId body{};
        std::vector<sim::EntityId> selected;
        sim::tactical::LandGarrisonPointer answer{};
    };
    mutable GarrisonPointer garrison_pointer_;
    // Owned by session_'s standalone feed for the lifetime of this view.
    const platform::LiveSession* standalone_land_session_{};
    std::uint32_t land_light_{};
    std::vector<BattleScene::PlacedUnit> placed_ships_;
    struct LandPlayback {
        sim::tactical::TypeId member_type{};
        [[nodiscard]] bool deployment_clip() const noexcept {
            namespace clips = animation::clip_types;
            return type == clips::deploy || type == clips::undeploy || type == clips::rope_drop
                || type == clips::troopdrop || type == clips::rope_lift
                || type == clips::ropeslide || type == clips::ropeland;
        }
        animation::LandClip active{animation::LandClip::idle};
        animation::LandTurnPhase phase{animation::LandTurnPhase::main};
        std::size_t type{}, outgoing_type{};
        std::uint64_t position{}, outgoing_position{}, tick{};
        animation::LandBlend blend;
        float facing{}, roll{}, rate{1}, outgoing_rate{1};
        bool initialized{}, turning{}, loop{true}, outgoing_loop{true}, returned_to_idle{};
        std::optional<std::uint64_t> cast; // WLAB-42/56/67/68: the first service of the cast whose clip plays
        bool saber_released{};
        units::LandLocomotionData data;
        std::optional<std::array<float, 3>> rope_position;
        bool troop_deployment{};
        bool deployed_gait{}; // LDA-06. Includes the arrival sample, even when its speed has reached zero.
        const std::vector<std::string>* drop_attachments{}; // immutable unit table
        bool team{}, bike{}, infantry{}, flyer{};
        struct Flight {
            std::uint64_t tick{};
            std::vector<std::uint64_t> starts;
            sim::math::Fixed facing{};
            bool sampled{}, path{};
        } flight;
        InfantryAim aim;
        std::vector<LandClipSpan> clip_spans; // bounded by the motion catch-up window
        std::uint64_t shot_seen{~std::uint64_t{}}; // the last shot tick this member's clip choice has reacted to
        // UA-15: the firing layer at `tick` (its clip and position); none between shots and for a type without one.
        std::optional<std::size_t> layer;
        std::uint64_t layer_position{};
        std::optional<std::uint64_t> layer_shot; // kept apart: a deployed member forgets its shot for the clips below
    };
    std::map<sim::EntityId, LandPlayback> land_playback_;
    // #7251: the clip data a member of this type plays (the start roster and a landed company share it).
    void bind_duel_clips(BattleScene::PlacedUnit& ship) const;
    void init_land_playback(LandPlayback&, sim::tactical::TypeId) const;
    // WLAN-20..26: each HOLSTER_WEAPON member's weapon (view state, never saved).
    struct LandHolster {
        const animation::HolsterType* type{};
        animation::HolsterState state;
        bool bone{};
        std::uint64_t tick{};
        std::vector<animation::HolsterCue> cues; // the recent ones, ascending tick
    };
    std::map<sim::EntityId, LandHolster> land_holster_;
    std::map<std::string, animation::HolsterType, std::less<>> land_holster_types_;
    std::map<sim::tactical::TypeId, const animation::HolsterType*> land_holster_type_ids_;
    const animation::HolsterType* land_holster_type(sim::tactical::TypeId id);
    void advance_land_holster(const BattleScene&, const platform::LiveLandMotion&);
    // The bone and translation a member's clip pose takes; none without HOLSTER_WEAPON or the bone.
    void land_holster_pose(const BattleScene&, std::size_t ship, sim::EntityId, sim::tactical::TypeId,
                           BattleScene::LiveClipPose&);
    // #7251: a member that exists after tick zero (a reinforcement company that landed) gets a drawn ship, its squad entry and its
    // playback state, exactly as the start roster's members do. False: not bound yet (no slot composed); tried again next frame.
    bool bind_landed_member(const platform::LiveLandMemberMotion&);
    [[nodiscard]] std::optional<std::size_t> land_ship_of(sim::EntityId) const;
    std::size_t land_landed_bound_{};
    std::map<sim::EntityId, std::uint64_t> land_last_shot_;
    std::uint64_t land_playback_tick_{};
    // WLAN-14..19: presence-induced idle clips (view state, never saved).
    std::map<std::string, animation::PresenceType, std::less<>> land_presence_types_;
    std::map<sim::tactical::TypeId, const animation::PresenceType*> land_presence_type_ids_;
    std::map<sim::EntityId, animation::PresenceMemory> land_presence_;
    std::map<sim::EntityId, std::size_t> land_presence_wanted_;
    std::set<sim::EntityId> land_presence_held_;
    std::map<sim::EntityId, std::size_t> land_presence_playing_;
    std::optional<std::uint64_t> land_presence_tick_;
    double land_presence_relaxation_{};
    const animation::PresenceType* land_presence_type(const std::string& name);
    const animation::PresenceType* land_presence_type(sim::tactical::TypeId id);
    void advance_land_presence(const platform::LiveLandMotion&, const sim::tactical::TacticalSnapshot*);
    void bind_presence_owner(live_session::ActiveClone&) const;
    [[nodiscard]] bool land_presence_idle(const BattleScene&, std::size_t ship, sim::EntityId, LandPlayback&,
        animation::LandClipChoice&, std::size_t& selected, bool finished, bool idle_wrapped);
    std::vector<platform::LiveLandMotion> land_motion_buffer_;
    std::vector<platform::LiveLandTransport> land_transports_;
    std::vector<LandTransportSlot> land_transport_slots_;
    std::optional<std::size_t> grow_land_transport(const units::LandLandingData&, std::optional<std::size_t> recipe);
    void compose_land_transports(BattleScene&, std::vector<BattleScene::LivePose>&,
        std::vector<BattleScene::LiveClipPose>&);
    float land_speed_multiplier_{};
    bool land_playback_started_{};
    std::vector<std::uint32_t> session_records_;
    std::vector<sim::EntityId> unfogged_map_props_;
    std::vector<sim::EntityId> draw_visibility_;
    std::uint64_t reinforcement_notifications_{};
    std::optional<ReinforcementRefusal> reinforcement_refusal_;
    std::optional<sim::tactical::Event> last_strike_;
    std::vector<ReinforcementFeedback> reinforcement_feedback_;
    double reinforcement_notification_tick_{};
    std::map<sim::EntityId, std::size_t> ship_of_entity_;
    // #79: model slots for the craft the SK-23 launches bring in after tick zero, composed with
    // the start. A launched craft takes the first free slot of its type when it first shows,
    // and with it the slot's death clone (#458), if its type has one.
    using LaunchSlot = live_session::LaunchSlot;
    std::vector<LaunchSlot> launch_slots_;
    live::LaunchSlotIndex slot_index_;  // synced from launch_slots_ before each lookup
    live::SlotRelease slot_release_;
    // #11183 follow-up: what bind and compose look up for a standing unit, once per snapshot (space battles only:
    // land playback rebinds members between ticks). Positions, angles and clip times are read every frame.
    struct BoundUnit final {
        std::size_t ship{};
        bool shown{}, hostile{}, neutral{};
    };
    struct ComposedUnit final {
        std::size_t ship{};
        const sim::tactical::PadView* pad{};  // into the memo's snapshot
        const sim::tactical::ConstructionState* construction{};  // into presented_construction_, rebuilt per snapshot
        bool drawn{};
    };
    live::TickMemo<BoundUnit> bound_memo_;
    live::TickMemo<ComposedUnit> composed_memo_;
    // The last frame's unit poses: the next frame's poses take over their buffers.
    std::vector<BattleScene::LivePose> spent_poses_;
    std::vector<sim::EntityId> fading_entities_;
    std::shared_ptr<std::map<std::uint64_t, std::shared_ptr<const platform::LiveFog>>> projectile_fog_samples_;
    using PlacementClone = live_session::PlacementClone;
    std::vector<PlacementClone> placement_clones_;
    std::optional<sim::tactical::TypeId> preview_type_;
    std::optional<sim::math::Fixed> deployment_facing_;
    std::uint64_t deployment_token_{};
    [[nodiscard]] const sim::tactical::ReserveView* campaign_reserve(sim::tactical::TypeId type) const noexcept;
    std::optional<sim::math::Vec3> preview_point_;
    ui::PlacementVerdict preview_verdict_; // #10000: the last real verdict, kept until the new point answers
    mutable live_session::PendingEconomy pending_economy_state_;
    [[nodiscard]] std::uint32_t population_of(sim::tactical::TypeId type) const noexcept;
    std::array<std::array<float, 3>, 2> preview_colours_{};
    std::uint64_t preview_frames_{};
    std::uint64_t preview_queries_{};
    std::optional<std::uint64_t> preview_checked_tick_;
    std::vector<std::string> preview_rows_;
    std::size_t slots_released_{};  // slots freed by a unit leaving the snapshot (report: slots_released)
    live_session::ArrivalSlotState arrival_slots_;
    // `--eawr-live-hashes` runs only (report row draw_digest): one digest of the visible units and drawn poses
    // (model slots included) per tick, and of the slot plan at the end. Visible doubles and clip blend floats use
    // hundredths; fixed-point poses stay exact. Keep the last frame per tick, stable at integral presented_tick.
    // Frame and interpolation metadata are informational only.
    using DrawDigestRow = live_session::DrawDigestRow;
    std::vector<DrawDigestRow> draw_digest_rows_;
    void record_draw_digest(const std::vector<BattleScene::LivePose>& drawn,
                            const std::vector<BattleScene::LiveClipPose>& clips, std::uint64_t tick);
    [[nodiscard]] std::string draw_digest_report() const;
    // #3957: the live units of (owner, type) that found no launch slot, so were simulated but not drawn (report: slotless).
    std::map<std::pair<sim::tactical::PlayerId, sim::tactical::TypeId>, std::set<sim::EntityId>> slotless_hits_;
    // #8799: godot.log bookkeeping for units without a drawn slot.
    UndrawnLiveLog undrawn_log_;
    UndrawnElsewhere undrawn_elsewhere_; // land only: objects drawn without a slot of their own
    void bind_debris(sim::EntityId entity, std::size_t ship);
    void note_slotless(sim::EntityId entity, sim::tactical::TypeId type, sim::tactical::PlayerId owner);
    void note_growth_failed(const std::string& type_name, sim::EntityId entity);
    void note_undrawn(const std::string& type_name, UndrawnRow row, sim::EntityId entity, const std::string& detail);
    std::map<sim::EntityId, std::size_t> launched_ship_of_entity_;
    std::map<sim::EntityId, sim::tactical::PlayerId> owner_of_entity_;
    std::map<sim::EntityId, sim::EntityId> squadron_of_;
    std::map<sim::EntityId, std::vector<sim::EntityId>> squadron_members_;
    std::map<sim::EntityId, sim::tactical::Squadron> squadrons_;  // by container, as first registered
    std::map<sim::EntityId, std::uint64_t> squadron_seen_;       // the tick of the snapshot that first listed it
    std::map<sim::EntityId, BattleEffects::UnitFrame> unit_frames_;
    std::vector<std::pair<sim::EntityId, std::array<float, 3>>> lit_units_; // this frame's units whose light scale is not one
    std::map<sim::tactical::TypeId, std::optional<std::uint32_t>> damage_stage_highest_; // WBS-03
    ScriptSoundSilence script_sound_silence_; // TL-14, TL-17, WR-37
    std::map<std::pair<sim::EntityId, std::string>, platform::LiveSubObjectHideRequest> pending_sub_object_hides_;
    // #427 BP-21: per unit, the presented tick its last shield colour flash started at, while
    // the flash runs; how many flashes started.
    presentation_constants::Flash shield_flash_constants_;
    std::uint64_t shield_flash_samples_{};
    std::array<float, 3> max_shield_flash_scale_{1.0F, 1.0F, 1.0F};
    std::map<sim::EntityId, double> shield_flash_start_;
    // WU-60: the local player's attack order flashes its target (a squadron: every member). Per craft or ship, the
    // elapsed unscaled render seconds, independent of game speed/pause. WU-61 gates are keyed by squadron root or hull;
    // both maps empty (no per-frame work) after the last burst and its quiet interval finish.
    presentation_constants::OrderFlash order_flash_constants_;
    float hover_highlight_scale_{1.5F};
    live::HoverHighlight hover_highlight_;
    std::vector<sim::EntityId> hover_targets_;
    std::map<sim::EntityId, double> order_flash_elapsed_;
    std::map<sim::EntityId, presentation_constants::OrderFlashGate> order_flash_gates_;
    std::uint64_t order_flashes_started_{};
    std::uint64_t order_flash_samples_{};
    // #10666, report only: the first units (at most flash_drawn_limit each) whose flash reached drawn pieces, the
    // shield flash with the tick it was first drawn at. The counters above rise even when nothing is drawn.
    static constexpr std::size_t flash_drawn_limit = 64;
    std::set<sim::EntityId> order_flash_drawn_;
    std::map<sim::EntityId, std::uint64_t> shield_flash_drawn_;
    float max_order_flash_multiplier_{1.0F};
    // Evidence: the first ship pieces given a non-unit light scale (arrival ramp, nebula, cloak, flash), with the value the rendering
    // server holds for the piece's instance read back from the renderer.
    struct UploadedLightScaleSample final {
        sim::EntityId piece{};
        std::array<float, 3> requested{};
        std::array<float, 3> uploaded{};
    };
    std::vector<UploadedLightScaleSample> uploaded_light_scale_samples_;
    // WSD-02/WSD-08: each SELF_DESTRUCT unit's light effect (a red linear pulse over twice the
    // countdown, a colour flash for the remaining share on a cancel), from the frozen ability
    // snapshot only. Dropped with the unit; the report keeps what it showed.
    struct SelfDestructLight final {
        light_effect::State state;
        bool active{};
        std::uint32_t remaining{};
        std::uint64_t started{};
    };
    std::map<sim::EntityId, SelfDestructLight> self_destruct_lights_;
    std::map<sim::EntityId, light_effect::State> healing_lights_;
    live::LandCastStarts land_cast_lights_;
    std::map<live::LandCastKey, sim::tactical::AbilityLook> land_cast_looks_; // filled at the first cast
    audio::LandAbilityCues land_ability_lights_; // WLAB-86
    // WLAB-87: the light of a cast on a victim it killed, by the unit whose death clone shows it.
    std::map<sim::EntityId, light_effect::State> clone_lights_;
    std::uint64_t clone_light_samples_{};
    struct HealingLightSample final {
        sim::EntityId entity{};
        double frame{}, birth{};
        light_effect::Kind kind{};
        std::uint32_t pulses{};
        std::array<float, 3> scale{};
    };
    std::vector<HealingLightSample> healing_light_samples_;
    std::uint64_t self_destruct_pulses_{};
    std::uint64_t self_destruct_cancels_{};
    std::uint64_t self_destruct_light_samples_{};
    float max_self_destruct_light_red_{};

    std::uint64_t shield_flashes_{};
    // #862 (space-abilities AB-63 to AB-65, space-damage IS-03): per frame's newest tick, each
    // squadron container's ION_CANNON_SHOT switch-ons (first and last tick seen on) and each
    // stunned unit's first stunned tick and most stun frames left seen, for the report.
    using IonShotRow = live_session::IonShotRow;
    using IonStunRow = live_session::IonStunRow;
    std::map<sim::EntityId, IonShotRow> ion_shot_rows_;
    std::map<sim::EntityId, IonStunRow> ion_stun_rows_;
    BattleFrame battle_frame_;
    RenderClock render_clock_;
    std::uint64_t reached_tick_{};
    // Ticks whose events the event log had dropped before a frame reached them (report rows).
    std::vector<std::string> event_gap_rows_;
    // #497: the tick of each shooter's first hit on each target the frames reached (report only;
    // at most first_hits_limit pairs).
    std::map<std::pair<sim::EntityId, sim::EntityId>, std::uint64_t> first_hits_;
    std::map<sim::tactical::PlayerId, sim::tactical::TeamId> team_of_player_;
    std::vector<VisibleUnit> visible_;
    mutable std::optional<sim::tactical::BattleControllerPolicy> gift_policy_;
    mutable std::vector<ui::ObserverOwner> gift_roster_;
    space::SnapshotIndex snapshot_index_;
    std::vector<live::LiveUnitPose> poses_;
    // #4444: the drawn retreat escape flight (set_retreat_flight). `plan` is built when the escape is first seen with a
    // setup in place and dropped when the escape ends; the maps are this frame's per-ship results.
    struct RetreatFlightState final {
        std::optional<RetreatFlightSetup> setup;
        bool planned{};
        std::vector<presentation::camera::RetreatFlightShip> plan;
        std::map<sim::EntityId, std::size_t> order;
        std::map<sim::EntityId, float> opacity;
        std::map<sim::EntityId, float> brightness;
        std::set<sim::EntityId> jumped;
        mutable std::vector<RetreatJump> jumps; // drained by the audio, which reads the view const
    } retreat_flight_;
    // What the drawn flight did over the run (the report's `retreat_flight`): never reset with the flight itself.
    struct RetreatFlightReport final {
        std::size_t ships_max{};
        float distance_max{};
        float opacity_min{1.0F};
        std::size_t jumps{};
        std::size_t brightened_max{};
        std::uint32_t frame_max{};
    } retreat_flight_report_;
    [[nodiscard]] float retreat_flight_opacity(const sim::EntityId entity) const noexcept {
        const auto found = retreat_flight_.opacity.find(entity);
        return found == retreat_flight_.opacity.end() ? 1.0F : found->second;
    }
    void apply_retreat_flight(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population, std::vector<live::LiveUnitPose>& poses);
    std::vector<BattleScene::LivePose> live_poses_;
    std::vector<BattleScene::LiveClipPose> clip_poses_;
    const particles::StepExecutor* pose_workers_{};
    // #535: the local player's per-unit fog fade (space-fog-presentation.md FW-16 to FW-18),
    // and the ticks it has already run through (frame() may see the same tick more than once
    // while paused).
    live::UnitFade fade_;
    live::FogGhosts fog_ghosts_;
    std::map<sim::EntityId, RadarMemory> radar_memories_;
    std::vector<sim::EntityId> fog_immediate_;
    std::vector<live::FogGhosts::Observation> fog_observations_;
    std::optional<std::array<float, 3>> neutral_fog_colour_;
    // #3076: Factions.xml `Color` / `No_Colorization_Color`, and the types' own nonzero
    // `No_Colorization_Color`. Colorization is off outside a skirmish (campaign battles).
    presentation::ui::MinimapSettings faction_colours_;
    battle::FactionNames faction_names_; // the loaded data's factions, for a replay's players (#4006)
    // The data's multiplayer lobby palette (`MP_Color_*`): the colours of the mates past a faction's co-op list.
    std::vector<presentation::ui::BattleRgb> lobby_palette_;
    void ensure_gc_seat_colours() const;
    // Whether `instance` is an allied shared structure or pad the local seat may order (and hear).
    [[nodiscard]] bool shared_authority(const sim::tactical::TacticalInstance& instance) const noexcept;
    // Test hook (#8355): EAWR_GC_COLOURS_TOGGLE="<tick>:<0|1>" flips the Tweaks choice once, mid-battle.
    void apply_gc_colour_toggle();
    std::optional<std::pair<double, int>> gc_colour_toggle_;
    bool gc_follow_mate_{}; // Test hook (#8355): EAWR_GC_COLOURS_FOLLOW_MATE=1 frames the first team mate's unit.
    std::string gc_colours_before_toggle_; // JSON rows of the model colours the frame before the flip
    // #8822: the split-side colours, a table by side that is the same on every peer and from every viewer. Built on first use
    // once the start names the factions; rebuilt when the controller policy changes (GCC-08).
    mutable presentation::ui::GcSideColours gc_side_colours_;
    mutable bool gc_seat_colours_ready_{};
    // GCC-08: the colour seats with the live departures applied, and the controller policy they were built from.
    mutable std::vector<sim::galactic::Seat> gc_live_seats_;
    mutable std::optional<sim::tactical::BattleControllerPolicy> gc_seat_policy_;
    // #8872: the policy the colour table was built from (the lobby fallback when none is published) and the viewer's own battle
    // side in it; the test report names seats by this side.
    mutable std::optional<sim::tactical::BattleControllerPolicy> gc_table_policy_;
    mutable sim::tactical::PlayerId gc_view_side_{};
    mutable const sim::tactical::TacticalSnapshot* gc_seat_frame_{};
    std::map<std::string, std::array<std::uint8_t, 3>> type_no_colorization_;
    bool colorization_enabled_{true};
    std::set<sim::tactical::PlayerId> neutral_model_owners_; // WGT-120: cached from authored faction neutrality
    // OS-01: enabled types and the last overlay sent for each composed slot. Land slots can be rebound.
    std::set<sim::tactical::TypeId> silhouette_types_;
    ui::MinimapSettings silhouette_settings_; // the game constant and the faction colours the silhouettes read (land loads its own)
    struct SentSilhouette {
        sim::EntityId entity;
        ui::OcclusionSilhouetteStyle style;
        bool shown{true}; // OS-08: what the renderer was last told
    };
    std::map<std::size_t, SentSilhouette> silhouette_sent_;
    std::vector<std::pair<sim::tactical::PlayerId, std::optional<ui::OcclusionSilhouetteStyle>>> silhouette_frame_styles_;
    ui::OcclusionGate silhouette_gate_;
    std::optional<ui::Vec3f> silhouette_eye_;
    // Read when a live unit of the type is first seen; null for a type that carries silhouettes or has no collidable mesh.
    std::map<sim::tactical::TypeId, std::shared_ptr<const ui::PickMesh>> silhouette_blockers_;
    std::map<sim::tactical::TypeId, std::vector<animation::BonePose>> neutral_fog_poses_;
    std::map<sim::tactical::TypeId, std::pair<bool, bool>> fog_memory_types_;
    std::vector<sim::RenderInstance> fog_ghost_instances_;
    std::vector<std::string> fog_ghost_rows_;
    std::map<sim::EntityId, std::tuple<bool, bool, std::size_t>> fog_ghost_logged_states_;
    std::uint64_t fog_ghost_logged_tick_{std::numeric_limits<std::uint64_t>::max()};
    std::map<sim::EntityId, live::NebulaBlend> nebula_blends_;
    std::map<sim::EntityId, live::StealthBlend> stealth_blends_;
    live_session::LanTiming lan_timing_;
    std::optional<std::uint64_t> nebula_blend_tick_;
    std::uint64_t nebula_blend_missing_ticks_{};
    data::ui::Rgba8 nebula_colour_{255, 255, 255, 64};
    std::optional<double> fade_presented_tick_;
    std::size_t fading_units_{};
    // #535: one row a fading entity every reached tick (fading_log_limit rows), so a test can
    // read a unit's opacity across several ticks in one report, without a rerun a tick (K-4).
    std::vector<std::string> fading_log_rows_;
    std::uint64_t fading_logged_tick_{~std::uint64_t{}};
    sim::tactical::PlayerId player_{};
    std::uint64_t frames_{};
    std::uint64_t serial_{};
    double presented_tick_{};
    std::uint64_t latest_tick_{};
    std::size_t visible_units_{};
    std::size_t hidden_units_{};
    bool cheats_used_{};
    bool local_reveal_{}; // #10794
    // DC-6 #9035: the console's sequence source on scheduler_ (local player only) and the spawnable types, built once.
    struct ConsoleSequences final : presentation::console::SequenceSource {
        ui::CommandScheduler* scheduler{};
        sim::tactical::PlayerId player{};
        [[nodiscard]] std::uint64_t next(sim::tactical::PlayerId issuer) override;
    };
    ConsoleSequences console_sequences_;
    std::uint64_t console_logged_uses_{}; // the debug-command count last logged
    std::size_t console_refusals_seen_{}; // #9969: rejected_orders() rows already read for the console
    // DC-7 #8374: a watched replay's per-cheat announcements: a local-only chat hub (the window shows its lines, nothing is
    // sent) fed from the replay's executed debug commands; `replay_cheat_cursor_` is the next debug ordinal to announce.
    std::shared_ptr<net::MatchChatHub> replay_chat_;
    std::uint64_t replay_cheat_cursor_{};
    void announce_replay_cheats();
    std::optional<std::vector<presentation::console::BattleType>> console_types_;
    // The console's display names (the active mod's text database), read once when the battle is prepared.
    std::map<std::string, std::string, std::less<>> console_type_display_;
    std::string debug_id_copied_; // #10014: the id the last copy chord put on the clipboard (report only)
    std::uint32_t debug_id_copies_{};
    std::string debug_id_line_; // #10014: the ID viewer line shown at the pointer now (report only)
    std::map<sim::tactical::PlayerId, std::string> console_faction_display_;
    std::string console_unnamed_label_;
    presentation::console::PlayerWords console_words_; // the words of a slot's `AI, team 1` label, from the text database
    void prepare_console_names(const vfs::Vfs& filesystem, const data::Catalog& catalog);
    // OS-01: the types whose Occlusion_Silhouette_Enabled tag is on (empty while the game constant is off).
    void prepare_occlusion_silhouettes(const data::Catalog& catalog, const ui::MinimapSettings& settings);
    // OS-07, OS-08: this frame's live units that can hide others.
    void begin_silhouette_frame(const BattleScene& population, const std::vector<live::LiveUnitPose>& poses);
    [[nodiscard]] const std::shared_ptr<const ui::PickMesh>& silhouette_blocker(sim::tactical::TypeId type);
    std::size_t next_capture_{};
    std::size_t next_capture_frame_{};
    bool finished_{};
    std::string finish_status_{"not_finished"};
    std::optional<bool> headless_equal_;
    std::vector<std::string> hashes_;
    // Skirmish battle saves: the tick a loaded battle started at (0 for a fresh one); the next frame composes
    // every arrival at once; why --eawr-live-save-at wrote nothing (set on the simulation thread, read after stop()).
    std::uint64_t loaded_tick_{};
    bool unbounded_arrivals_{};
    std::shared_ptr<std::optional<std::string>> save_error_;
    // #3989: the running player's save. `pending_save_` is shared with the simulation thread's sink (its own
    // mutex); `save_write_` is the disk worker's result; both are read and reset on the frame thread only.
    struct PendingSave;
    std::shared_ptr<PendingSave> pending_save_;
    std::future<core::Result<void>> save_write_;
    SaveStatus save_status_;
    std::string failure_;
    // The simulation thread's failure, once it stopped.
    std::string simulation_error_;
    // #615: the failure replay's path, or why it was not written; empty until a failure.
    bool failure_replay_tried_{};
    std::string failure_replay_;
    std::string failure_replay_error_;
    // #77: the battle's outcome, from the first presented snapshot that carries one.
    std::optional<sim::tactical::BattleOutcome> outcome_;
    // #459: the time panel, and the driven presentation clock's current segment (TP-06): from
    // the frame `driven_origin_frame_` on, the tick advances step x factor per frame.
    ui::TimeControls time_;
    ui::SharedSpeedRequest shared_speed_; // #5355: one agreed speed request in flight
    std::optional<platform::TacticalFeed::AgreedPacing> agreed_pace_; // read once per frame in synchronize_frame_lan
    bool shared_fast_forward_pressed_{};
    double driven_factor_{1.0};
    double driven_origin_tick_{};
    std::uint64_t driven_origin_frame_{};
    double driven_base_{};
    std::uint64_t last_shown_{};
    // #453.
    std::optional<BattleEnd> battle_end_;
    bool quit_{};
    bool conflict_gone_logged_{}; // #8449: the feed answered an empty frame (its conflict is no longer current)
    // This seat issued its own deliberate Quit: the link ending afterwards is its own doing, never a connection loss.
    bool local_quit_issued_{};
    Phase phase_{Phase::loading};
    std::optional<std::uint64_t> ready_tick_;
    std::optional<std::uint64_t> begin_tick_;
    std::optional<std::uint64_t> begin_frame_;
    std::optional<std::chrono::steady_clock::time_point> battle_clock_start_;
    ui::BattleResults results_;
    std::array<std::string, 2> result_pictures_; // WBF-54: win, loss; resolved once at preparation.
    std::shared_ptr<BattleScoring> scoring_;
    std::string scoring_failure_;

    // #81 (docs/behaviour/unit-animation.md): each start unit's death clone, a placed ship
    // shown from the frame its unit is destroyed, at the unit's last drawn pose, playing
    // its Specific_Death_Anim_Type clip (DIE) on the presentation clock, or keeping its pose
    // when that clip cannot start. The simulation never sees it.
    using DeathClone = live_session::DeathClone;
    using ActiveClone = live_session::ActiveClone;
    // The death clip frame `tick` whole ticks after the clone appeared; nullopt when the clone
    // is removed at once (its clip did not start and it has Remove_Upon_Death).
    [[nodiscard]] static std::optional<animation::DeathFrame> clone_death_frame(
        const DeathClone& clone, const animation::Player* player, std::uint64_t tick);
    // Sets up the death clones and the unit_clips report rows (end of prepare()).
    void prepare_clips(const vfs::Vfs& filesystem, const data::Catalog& catalog);
    // The death clone of placed ship `source` (a unit of type `unit_type`), its clip variant drawn
    // from `variant_key`: its report row, and its own placed ship appended when it is drawn.
    // Nullopt when the type has no Death_Clone, or the clone is not drawn. Without `clone_draw` (before the death) a land
    // battle spreads the alternatives over `variant_key`, so several are composed at load; space takes the first.
    [[nodiscard]] std::optional<DeathClone> prepare_death_clone(const vfs::Vfs& filesystem, const data::Catalog& catalog,
                                                                std::size_t source, std::uint64_t variant_key,
        sim::tactical::DamageKind kind = sim::tactical::DamageKind::unspecified, std::optional<std::uint64_t> clone_draw = std::nullopt);
    // UA-07: the clone of `unit` (placed ship `pose.ship`) for its killing blow, in place of the prepared one when the kind
    // names another entry or the draw picks another alternative. Composed at the first such death; later ones reuse or
    // copy it.
    void bind_death_clone(sim::EntityId unit, const BattleScene::LivePose& pose, sim::tactical::DamageKind kind, std::uint64_t death_tick);
    // A battle restored from a save re-simulates to its saved tick, so the rosters its carriers hold are only known from
    // the first snapshot. Before the loading screen's Begin, extend the launch plan with every authored tier up to each
    // owner's current tech for the carriers present, then add the missing recipes and warm copies through the same path.
    void warm_live_rosters(BattleScene& population, GodotRenderer& renderer, const sim::tactical::TacticalSnapshot& snapshot);
    bool warm_recipe_read_{}; // set while warm_live_rosters reads a missing recipe: planned work, not a fallback
    // #5097 PR 2: the hangars of the ships queued, pooled or called in (any owner) are warmed while the ship is still on
    // its way, in the frames of its build or reinforcement delay: a worker reads the models and textures of every craft
    // the hangar launches, then the main thread makes the slots (GPU upload only) a few per frame.
    struct HangarWarmJob final {
        sim::tactical::PlayerId owner{};
        std::string craft;                              // the craft type's object id
        std::size_t slots{};                            // slots of this owner and craft a full launch needs
        std::size_t added{};                            // slots this job made
        std::size_t have{};                             // slots that existed when it was planned
        std::uint64_t ticket{};                         // the scene's read-ahead of the recipe (0: none)
        std::size_t waited{};                           // frames spent waiting for the read-ahead
        std::vector<BattleScene::PlacedUnit> staged;    // the hull and death clone the recipe will compose
        bool started{};
        // The recipe's compose runs a few steps a frame (BattleScene::begin_live_append) while `composing`.
        bool composing{};
        std::size_t first_ship{}, slot_index{};         // the staged hull's ship and launch slot
        std::size_t compose_steps_frames{};             // frames that ran compose steps
        double compose_ms{}, compose_worst_ms{};        // main-thread time of those steps, and the worst frame
        std::uint64_t compose_read_bytes{};
        std::shared_ptr<core::load_profile::Recording> phases; // trace only: where the time went
        // #10181: a console spawn's own model, or a craft of a console-spawned carrier. Such a job goes ahead of the
        // others, and the units of its type wait for it instead of building their model in the frame they appear.
        bool urgent{};
        sim::EntityId console_entity{};                 // the spawned entity the model is composed for (0: a hangar craft)
        std::size_t age_frames{};                       // frames since a console spawn asked for the model
        std::chrono::steady_clock::time_point asked{};  // and when it did
    };
    std::deque<HangarWarmJob> hangar_warm_jobs_;
    std::set<sim::EntityId> console_planned_; // #10181: console-spawned entities plan_console_warm has looked at
    HangarWarmSeen hangar_warm_seen_;
    std::map<sim::tactical::TypeId, const units::UnitType*> hangar_names_;
    // The carriers on the field at the last look, per owner, type and tech level: a change plans their hangars together.
    std::map<std::tuple<sim::tactical::PlayerId, sim::tactical::TypeId, std::uint32_t>, std::size_t> hangar_field_;
    std::uint64_t hangar_field_tick_{};
    [[nodiscard]] std::optional<CampaignWarmType> hangar_of(sim::tactical::PlayerId owner, const std::string& name,
                                                            std::uint32_t tech) const;
    void plan_field_hangar_warm(const sim::tactical::TacticalSnapshot& snapshot);
    // Texture look-ahead: the object types that queues, pools and hangars will put on the field.
    void want_textures(sim::tactical::PlayerId owner, const std::string& name, std::uint32_t tech);
    // The same for what stands on the field already: under fog nothing is drawn, so nothing else asks for it before the
    // frame that shows it.
    void want_field_textures(const sim::tactical::TacticalSnapshot& snapshot);
    std::set<sim::tactical::TypeId> texture_field_; // types asked for
    std::uint64_t texture_field_tick_{};
    std::set<std::string> texture_wanted_;
    std::pair<std::size_t, std::size_t> texture_asked_{}; // wanted types and placed ships at the last request
    void queue_hangar_job(const HangarWarmWant& want, bool urgent = false);
    // #10181: the hull and death clone a recipe of `craft` composes (the read-ahead's input).
    [[nodiscard]] std::vector<BattleScene::PlacedUnit> staged_recipe(const std::string& craft) const;
    // #10181: build the model of every new console spawn that has none to copy over frames, ahead of the other jobs.
    void plan_console_warm(const sim::tactical::TacticalSnapshot& snapshot);
    // #10181: `job` goes ahead of the jobs that have not started: console spawns first, then spawned carriers' craft.
    void insert_urgent_job(HangarWarmJob job);
    // #10181: mark a job already waiting for (owner, craft) urgent and move it up. False when there is none.
    bool hurry_hangar_job(sim::tactical::PlayerId owner, const std::string& craft, sim::EntityId console_entity);
    // #10181: a slot of (owner, craft) whose model is composed, so a further unit can copy it.
    [[nodiscard]] std::optional<std::size_t> composed_recipe_slot(sim::tactical::PlayerId owner, const std::string& craft) const;
    // #10181: the model of (owner, type) is being built over frames: its units are drawn when it is done.
    [[nodiscard]] bool model_pending(sim::tactical::PlayerId owner, sim::tactical::TypeId type) const;
    void pump_hangar_warm(BattleScene& population, GodotRenderer& renderer, const sim::tactical::TacticalSnapshot& snapshot);
    void plan_hangar_warm_for(const units::UnitType& type, sim::tactical::PlayerId owner, std::uint32_t tech);
    [[nodiscard]] std::optional<std::size_t> hangar_recipe_slot(sim::tactical::PlayerId owner, const std::string& craft) const;
    [[nodiscard]] bool append_recipe_copy(BattleScene& population, GodotRenderer& renderer, std::size_t recipe_index);
    void adopt_composed_slots(std::span<const BattleScene::PlacedUnit> composed);
    [[nodiscard]] bool takes_projectile_slot(std::size_t ship) const;
    // `selected` is the arrival plan the source chose; the slots below only add to it.
    void prepare_launch_slots(const vfs::Vfs& filesystem, const data::Catalog& catalog,
                              std::optional<battle::ArrivalPlan> selected);
    void add_launch_slot(const vfs::Vfs&, const data::Catalog&, const std::string&,
                         const battle::StartUnit&, const std::optional<battle::LobbyColour>&,
                         sim::tactical::TypeId required_station = 0, bool ability_proxy_owner = false,
                         std::string_view source = "launch");
    void note_spawned(sim::tactical::TypeId type) const;
    void note_preload_fallback(sim::tactical::PlayerId owner, const std::string& type, std::string_view reason,
        std::string_view carrier = {});
    // `stepped` (a read-ahead ticket, 0 = none): stage the slot and begin its compose as steps the caller runs
    // (BattleScene::step_live_append) instead of composing in this call; the slot stays reserved until they finish.
    [[nodiscard]] std::optional<std::size_t> grow_launch_slot(sim::EntityId, sim::tactical::TypeId,
                                                           sim::tactical::PlayerId,
                                                           std::optional<std::uint64_t> stepped = std::nullopt);
    // A slot whose unit is no longer in the tactical snapshot, and whose death clone (if any) has
    // left, is free for the next unit of its type (space-purchasing PU-G25).
    void release_dead_slots(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest);
    // #424, #518: the squadron selects and orders as one unit, its team container, from the first
    // snapshot that lists it; its roster stays the one it had then.
    void register_squadron(const sim::tactical::Squadron& squadron, std::uint64_t tick);
    // The composed ship of a live unit: a start unit's, or a launched craft's slot (bound on
    // first sight); nothing for a unit without a model.
    [[nodiscard]] std::optional<std::size_t> ship_of(sim::EntityId entity, sim::tactical::TypeId type,
                                                  sim::tactical::PlayerId owner);
    // The types of every launch slot (launch_slots_ only grows, in add_launch_slot) and the (owner, TypeId) of every
    // `launch` row of the arrival plan (rows change only in prepare_launch_slots). TypeId is the CRC the original any_of
    // compared, so collisions behave exactly as before.
    std::set<sim::tactical::TypeId> launch_slot_types_;
    // #6992: a land session's structure types a pad can complete into (under construction, finished). Such an entity appears
    // after tick zero without a planned slot; grow_launch_slot gives it one, unbudgeted, so it is drawn and pickable at once.
    std::set<sim::tactical::TypeId> land_structure_types_;
    // A placed capture point composes by object name so its live colour follows the new owner.
    std::map<sim::tactical::TypeId, std::string> land_capture_models_;
    std::map<sim::tactical::TypeId, LandPickModel> land_pick_models_;
    std::map<sim::EntityId, sim::tactical::TypeId> land_reinforcement_stations_;
    // Display-only reinforcement slots by ship index. Keep the marker until its replacement passes scene admission.
    std::map<std::size_t, std::uint32_t> land_point_records_;
    std::vector<sim::tactical::LandMovementMask> land_passability_bits_;
    std::map<sim::tactical::TypeId, std::string> land_object_names_; // every static row's name, for the report and the undrawn log
    // #7251: member types eligible for growing slots, including the local console's companies.
    std::set<sim::tactical::TypeId> land_member_types_;
    std::set<sim::tactical::TypeId> land_bomber_types_; // LC-60: drawn from the frame a run creates them
    std::vector<sim::tactical::TypeId> land_console_only_; // sorted, no placement previews
    std::vector<std::uint32_t> land_session_records_; // #6992: map records of the structures the session draws
    std::set<std::pair<sim::tactical::PlayerId, sim::tactical::TypeId>> launch_demand_;
    std::set<std::pair<sim::tactical::PlayerId, sim::tactical::TypeId>> survivor_demand_;
    // #9156: the entities a console spawn created (a squadron's craft included), read from the script reference each carries
    // in the snapshot, so every peer of a shared battle draws them, not only the one that typed the line. grow_launch_slot
    // gives such an entity a slot, whatever the owner's menu or the budget say (#10181: composed over frames when its owner
    // has no model of the type to copy); the demand is the entity's
    // own, so a later menu purchase of the same (owner, type) still goes through the purchase gate.
    std::set<sim::EntityId> console_spawned_;
    // What a console spawn of the type creates and draws in space; both true while the data is not bound yet.
    [[nodiscard]] presentation::live::SpaceConsoleBody space_console_body(const units::UnitType& type) const;
    void prepare_survivor_slots(const vfs::Vfs&, const data::Catalog&);
    bool launch_demand_valid_{};
    [[nodiscard]] bool launch_demanded(sim::tactical::PlayerId owner, sim::tactical::TypeId type);
    [[nodiscard]] bool container_without_slot(sim::tactical::TypeId type) const;
    std::optional<double> infantry_death_persistence_;
    std::map<sim::EntityId, DeathClone> death_clones_;
    std::set<sim::EntityId> pad_built_units_; // UA-13: every structure seen on a build pad, finished or not, and the pads built on
    // #76 AB-31 (UA-06): a SPOILER_LOCK craft's S-foil clip. `alternate` is UNDEPLOY (off) rather
    // than DEPLOY (on); it runs from `start_frame` at the presentation tick `since`. Before the
    // first switch no clip runs and the craft keeps its bind pose.
    using SFoil = live_session::SFoil;
    std::map<sim::EntityId, SFoil> sfoils_;
    live::BasePowerClips base_power_clips_; // UA-05: power-down and power-up clips, fed by every published tick
    live::BaseShieldClips base_shield_clips_; // LBS-12: shield changes can follow a power change by several seconds.
    // #76: the command bar's view of abilities reads the newest snapshot frame() reached.
    std::shared_ptr<const sim::tactical::TacticalSnapshot> ability_snapshot_;
    std::uint64_t ability_ends_logged_{}; // AB-51: the completed tick whose ability ends are in the log
    std::vector<AbilityClick> ability_clicks_;
    Abilities abilities_{*this};
    std::uint64_t sfoil_switches_{};
    std::uint64_t laser_clip_poses_{}; // #6554: frames a SUPER_LASER unit was posed by its attack clip
    std::uint64_t laser_clip_poses_before_fire_{}; // ... of which before the fire stage
    // #458: the launch slots' death clones, handed to death_clones_ when a craft binds its slot.
    std::vector<DeathClone> launch_clones_;
    std::vector<std::size_t> damage_clone_ships_; // UA-07: the placed ships bind_death_clone made, parked between deaths
    // The clones shown now; one leaves (its ship retired) when it is removed or has faded out.
    std::vector<ActiveClone> active_clones_;
    void record_death_sounds(ActiveClone& active, const std::string& clip, const animation::ClipPosition& position);
    std::vector<DeathClipSpan> death_clip_spans_; // newest last, bounded
    void record_transport_sounds(const platform::LiveLandMotion& motion);
    live::LandTransportClips transport_clips_;
    std::vector<platform::LiveLandTransport> transport_clip_rows_; // scratch
    std::vector<TransportClipSpan> transport_clip_spans_; // newest last, bounded
    std::uint64_t transport_clip_sequence_{};
    std::uint64_t death_clip_sequence_{};
    // UA-17: notes the end of a wreck that has end effects, or of one its type removes the moment it appears.
    void record_wreck_end(const BattleScene& population, const ActiveClone& active);
    // Clip availability and a declared index are fixed for a wreck type in this battle.
    // Parked and copied launch slots share this decision even when there is no model slot.
    std::map<std::string, bool> instant_wrecks_;  // value says whether it has closing effects
    void push_wreck_end(sim::EntityId unit, const std::string& type, double presented_tick, const BattleScene::LivePose& pose);
    std::vector<WreckEnd> wreck_ends_; // one frame, newest last
    std::uint64_t wreck_end_sequence_{};
    std::set<std::string> death_clip_stems_; // node-stable
    // Clones frame() stopped drawing this frame; their ships are retired by retire_clones().
    std::vector<ActiveClone> retiring_clones_;
    // Hidden clones release render state at once, and their source slot returns to the pool. The shadow pool
    // keeps these units' slots reserved for the session, so a reused slot still draws its particle seeds and idle
    // start from the slot the reservation policy would have given the unit (#4218).
    std::set<sim::EntityId> terminal_source_leases_;
    std::map<sim::EntityId, live_session::SlotIdentity> slot_identity_of_entity_;
    std::size_t identity_fallbacks_{}, identity_undrawn_{}, identity_both_undrawn_{}, shadow_held_{}, shadow_peak_{}, real_peak_{};
    LaunchSlot& bind_slot_identity(sim::EntityId entity, LaunchSlot& real, sim::tactical::TypeId type, sim::tactical::PlayerId owner);
    std::vector<std::string> retired_clone_rows_;
    bool trace_frames_{};
    ClockTrace clock_trace_{};
    double bookkeeping_ms_{};
    bookkeeping_trace::Laps bookkeeping_laps_{};
    double pose_ms_{};
    double opacity_ms_{};
    double projectile_observe_ticks_ms_{};
    double projectile_observe_final_ms_{};
    double projectile_opacity_ms_{};
    double tick_wait_ms_{};
    double live_frame_ms_{};
    double session_tail_ms_{};
    double clip_pose_ms_{};
    std::map<sim::EntityId, BattleScene::LivePose> last_poses_;
    // Report rows: the clips each start unit type's model has, and each clone set up.
    std::vector<std::string> unit_clip_rows_;
    std::vector<std::string> death_clone_rows_;
    // #530: the hyperspace arrivals seen (evidence for the report).
    using ArrivalRow = live_session::ArrivalRow;
    std::map<sim::EntityId, ArrivalRow> arrivals_;
    // #391: the breakoff props (map mode owns them); null without.
    DebrisProps* debris_{};
    // #447 report: each spin-away the frames reached (the ticks of its start and end events) and
    // the most spinning craft one frame drew.
    using SpinRow = live_session::SpinRow;
    std::map<sim::EntityId, SpinRow> spin_rows_;
    std::size_t spinning_drawn_max_{};
    std::size_t spinning_ships_max_{}; // of those, the most with a composed ship (start or launched)
    BattleEffects* projectile_models_{};
    // begin_start's result: the started session (empty until joined, and for a borrowed feed), and whether it loads a save.
    bool start_loading_{};
    // The notes an offloaded start reported (published by finish_start) and the sink they go to.
    std::shared_ptr<std::vector<std::vector<core::LoadNote>>> start_notes_;
    std::function<void(std::span<const core::LoadNote>)> start_note_sink_;
    std::optional<core::Result<std::unique_ptr<platform::LiveSession>>> start_result_;
    // Declared last: destroyed first, so a worker still starting the session is joined before anything it reads goes.
    std::future<core::Result<std::unique_ptr<platform::LiveSession>>> start_future_;
};

} // namespace eawr::presentation::godot_backend
