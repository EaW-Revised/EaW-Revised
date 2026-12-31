#pragma once

#include "map_input.hpp"
#include "galactic_lan_hud.hpp"

#include "eawr/campaign/campaign_switch.hpp"
#include "eawr/platform/campaign_end_view.hpp"
#include "eawr/mods/save_description.hpp"
#include "eawr/presentation/ui/front_end.hpp"

#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/node3d.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::console { class BattleLink; class GalaxyLink; }

namespace eawr::presentation::godot_backend {

// The galactic mode (`--eawr-galactic <campaign>`, docs/galactic-architecture.md
// section 9): the galaxy scene of one snapshot as seen from one local seat:
// planets at their positions with their models, trade-route lines, fleet
// markers in orbit and in transit, ownership colours and a basic orbit camera.
// It owns its renderer, VFS mount and frame loop and parses its own options,
// like the unit mode. One LiveGameSession publishes immutable galaxy snapshots;
// seat-issued commands enter its inbox. The opt-in synthetic battle harness
// presents that same owner's retained child through the tactical view (ADR-019).
//
// With --eawr-capture it draws, captures, writes the report and exits.
// Without it the window stays open: WASD/arrows and right-drag pan, left-click
// selects, double-click toggles planet focus, wheel enters/leaves focus or the
// advanced-map state, Home restores overview (project bindings).
class GalacticHudFixture;
struct GalacticLaunch;
class GalacticSeatDoor;
struct BattleContent;
struct SoloRequest;
class SoloPreparation;

class GalacticMode final {
public:
    struct Options final {
        bool modern_auto_resolve{}, auto_resolve_explicit{};
        std::shared_ptr<GalacticLanMatch> lan_match;
        std::shared_ptr<GalacticSeatDoor> lan_door; // the host of an online match: who asks to join
        std::shared_ptr<GalacticLaunch> lan_start;
        std::vector<viewer::galactic::LanPlayer> lan_players;
        std::vector<viewer::galactic::LanFaction> lan_factions; // of the campaign, for a newcomer's name line
        std::filesystem::path lan_acceptance_directory;
        std::string campaign;
        // The staging dialog's level (easy, normal or hard; empty reads normal): a fresh solo start maps it to the
        // campaign's difficulty adjustment (CGS-26). A restored save keeps the adjustment it was saved with.
        std::string difficulty_level;
        std::optional<presentation::ui::CampaignStartRequest::Economy> custom_economy{};
        std::optional<std::int64_t> handoff_tech{};
        std::filesystem::path game_root;
        std::filesystem::path mod_root;
        // Supplied by the mount owner when portable launcher records are available.
        std::optional<mods::ModDescription> mounted_mods;
        // The solo setup screen's already validated immutable mount/catalogue snapshot.
        // Direct starts and restores keep their independent fresh-load path.
        std::shared_ptr<const BattleContent> setup_content;
        // Win 9: the preparation the selection screen may already be running for the chosen campaign.
        std::shared_ptr<SoloPreparation> prepared_campaign;
        // The local seat (ADR-020); 0 picks the snapshot's first active human seat.
        std::uint32_t seat{};
        bool seat_invalid{};
        bool coop_preview{}; // Explicit multi-human presentation qualification.
        std::uint32_t focus_planet{};
        std::uint32_t center_planet{}; // Capture: center the overview without changing its zoom.
        bool dismiss_story{}; // Capture: close the intro summary dialog before the frame is taken.
        bool advanced_map{}; // Capture: open the advanced planetary map on the focus planet (second zoom-in).
        std::uint32_t zoom_probe_planet{}; // Opt-in GPU continuity qualification.
        bool layer_bypass{true}; // #10790: a layer with nothing in it is left out of the chain; "no" keeps all four (A/B diagnostic).
        bool zoom_timing{}; // Opt-in per-frame main-thread attribution in the report.
        std::uint32_t flight_milliseconds{};
        bool camera_options_invalid{};
        bool paused{};
        std::string hud_fixture; // Capture command-line input, resolved to a provider.
        std::shared_ptr<GalacticHudFixture> hud_provider;
        // Qualification hook: queue one admitted offer of this object type for the local player at start.
        std::string queue_type;
        std::uint32_t queue_planet{}; // 0 = first planet the local player is offered the type on
        bool red_green_routes{}; // Profile adapter seam; explicit in synthetic captures.
        unsigned map_filters{}; // Capture seam: the galactic filter bits switched on at start (1 credits, 2 levels, 4 abilities); the retail start is 0.
        bool native_ai{true}; // --eawr-galactic-ai on|off: fresh campaign install, default on.
        bool native_ai_invalid{};
        bool model_cache_budget_off{}; // Hidden same-binary RAM/launch qualification control.
        bool model_cache_budget_invalid{};
        bool gc_prep_trim_off{}; // --eawr-gc-prep-trim on|off: trim the model LRU at the end of preparation, default on.
        bool gc_prep_trim_invalid{};
        bool galactic_reveal{}; // --eawr-galactic-reveal on|off: draw-only fog reveal, default off (#3931).
        bool galactic_reveal_invalid{};
        bool no_fog{}; // --eawr-no-fog: the launcher's "Fog of war: off"; implies galactic_reveal, refused in multiplayer
        // --eawr-galactic-hud-verify yes (#4331): after every publication the HUD facts are rebuilt from nothing and compared with
        // the retained ones, and an unchanged command bar or weapon-action key still runs its full update and must change nothing.
        // Mismatches are counted in the report. Qualification only; it costs the work the retained state saves.
        bool hud_verify{};
        bool all_ai_capture{}; // Capture-only: preserve the camera perspective, replace simulation human seats.
        bool proof_options_invalid{};
        std::optional<std::uint64_t> capture_seed{};
        std::uint64_t simulation_ticks{1}; // driven capture target; never a render-frame clock
        std::filesystem::path report_path;
        std::filesystem::path capture_path;
        // Foundation harness: synthetic conflict on the M2 map, then return.
        bool synthetic_battle{};
        std::string space_cycle_proof; // opt-in ordinary-command GPU acceptance
        std::uint32_t battle_ready_delay_ms{}; // #8449 test only (--eawr-galactic-battle-ready-delay-ms): the loaded battle waits this long before reporting ready
        // Eye-check proof beside --eawr-galactic-space-proof: capture a lit frame per arrival cinematic frame; "defender"
        // forces the defender shot (SK-ARR-04) so one proof battle shows both. Empty: nothing captured, no role forced.
        std::string arrival_proof;
        bool battle_invalid{};
        std::uint64_t battle_frames{120};
        std::uint32_t battle_cycles{1};
        // Save repository (`--eawr-galactic-save-dir`); empty is the viewer's user-data saves.
        std::filesystem::path save_directory;
        // #3035: start from a save (`--eawr-galactic-restore <name>`). The save's own campaign
        // identity prepares the campaign; an empty directory is the repository above, which a
        // restored campaign then saves into. Any refusal fails ready() with failure() set.
        struct RestoreSave {
            std::filesystem::path directory;
            std::string name;
        };
        std::optional<RestoreSave> restore_save;
    };

    // True when the command line asks for this mode (`--eawr-galactic`).
    [[nodiscard]] static bool requested();
    [[nodiscard]] static Options from_command_line();
    // The fresh solo preparation these options would start with this mounted content.
    [[nodiscard]] static SoloRequest solo_request(const Options& options, std::shared_ptr<const BattleContent> content);

    explicit GalacticMode(Options options);
    ~GalacticMode();
    GalacticMode(GalacticMode&&) noexcept;
    GalacticMode& operator=(GalacticMode&&) noexcept;
    GalacticMode(const GalacticMode&) = delete;
    GalacticMode& operator=(const GalacticMode&) = delete;

    // Builds the view, mounts content, uploads and frames. A false return has
    // written the report.
    [[nodiscard]] bool ready(godot::Node3D& host);
    // One frame; returns the exit code once a capture run has written its report.
    [[nodiscard]] std::optional<int> process(double delta);
    // World input the host routes here (interactive runs only).
    void input(const godot::Ref<godot::InputEvent>& event);
    // PS-05: pointer boundaries update text focus before GUI dispatch, including same-frame keys.
    void observe_pointer(const godot::Ref<godot::InputEvent>& event);
    // HUD/widget producers use the same policy and seat-issued sink as world input.
    void input_gates(viewer::galactic::InputGates gates);
    bool select_planet(std::uint64_t planet, bool delayed = false);
    void navigate(viewer::galactic::Navigation direction);
    void select_hero(sim::galactic::TypeId type, bool inactive, bool twice);
    bool widget_drop(const viewer::galactic::DropIntent& intent);
    bool choose_battle(std::uint64_t conflict, bool tactical);
    // #2263 supplies rendered widgets, containment and drop-target resolution.
    bool begin_widget_drag(const viewer::galactic::InputWidget& widget, bool control,
        bool focused_fleet, const std::function<void()>& merge_home);
    bool release_widget_drag(const std::function<std::optional<viewer::galactic::DropIntent>(std::uint64_t)>& resolve);
    bool begin_ground_box(viewer::galactic::PointerPoint point, bool allied, bool valid_index);
    void move_ground_box(viewer::galactic::PointerPoint point);
    bool release_ground_box(std::span<const viewer::galactic::InputWidget> widgets);
    bool radar_click(viewer::galactic::PointerPoint point, float width, float height);
    // End held world input when focus leaves the window or a GUI takes it.
    void cancel_input();
    void focus(bool focused);
    // Pointer capture ended; keyboard pan can continue while the window is focused.
    [[nodiscard]] bool pointer_left();
    // The destination the campaign score published (exit button or Escape); the mode keeps
    // running and only the host decides what it means. Empty until the player chose.
    [[nodiscard]] std::optional<platform::CampaignScoreDestination> score_destination() const;
    // The in-game menu's Quit Game was confirmed; like the score destination, the host decides what
    // leaving means (the main menu when there is one).
    [[nodiscard]] bool leave_requested() const;
    // WST-73: a story's full-screen movie plays and takes every input.
    [[nodiscard]] bool story_movie_playing() const;
    // HCB-69: a story's LOCK_CONTROLS drops this mouse press before the HUD and the map see it.
    [[nodiscard]] bool story_lock_drops(const godot::Ref<godot::InputEvent>& event) const;
    // #12690: a battle of this seat is loading: the event stops here, before the HUD and the map see it.
    [[nodiscard]] bool battle_load_takes(const godot::Ref<godot::InputEvent>& event) const;
    // LOAD_CAMPAIGN (WST-95): the campaign a plot asked to start, already resolved (campaign entry, the faction its player
    // takes, the level), until the host acts. The mode keeps running; the host stops it and starts the target through the
    // setup screen's start path, or calls decline_campaign_switch() to keep this campaign.
    [[nodiscard]] std::optional<campaign::CampaignSwitchTarget> campaign_switch() const;
    void decline_campaign_switch(std::string_view reason);
    // DC-2: what the developer console asks of the running galaxy. `perf_overlay` is the F3 overlay (it also covers a
    // retained child battle); `shown` empty toggles, and the result is empty when none can be drawn.
    struct ConsoleFacts final {
        bool multiplayer{};
        bool battle{}; // a battle of this campaign is on screen
    };
    [[nodiscard]] ConsoleFacts console_facts() const;
    [[nodiscard]] presentation::console::BattleLink* console_battle();
    // DC-5 (#8378): what the galaxy lends the console's phase 1 commands (names, permission, the order path, the reveal).
    [[nodiscard]] presentation::console::GalaxyLink& console_galaxy();
    [[nodiscard]] std::optional<bool> perf_overlay(std::optional<bool> shown);
    // The window closed: an interactive run writes its report.
    void close();
    // close() for a campaign switch: a solo game's stopped session comes back instead of being destroyed here (~0.6 s and
    // ~1.5 GB for a heavy mod). It holds no Godot object, so the caller may destroy it on another thread. Null otherwise.
    [[nodiscard]] std::shared_ptr<void> close_for_switch();
    // Why ready() or a frame failed; empty while running (e.g. a refused restore_save).
    [[nodiscard]] std::string failure() const;
    // Where this campaign writes its report; empty when none was asked for.
    [[nodiscard]] const std::filesystem::path& report_path() const;
    // failure() for a notice the player sees: on one line with its cause, without a path of the player's machine (#12200).
    [[nodiscard]] std::string failure_notice() const;

    struct State;

private:
    std::shared_ptr<void> close_session(bool hand_over);
    std::unique_ptr<State> state_;
};

} // namespace eawr::presentation::godot_backend
