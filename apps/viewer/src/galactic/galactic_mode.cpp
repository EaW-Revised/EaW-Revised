#include "eawr/core/perf_diag/feed_writer.hpp"
#include "../frame_diag.hpp"
#include "../camera_input.hpp"
#include "galactic_mouse_drag.hpp"
#include "../root_resize_settle.hpp"
#include "../shown_pictures.hpp"
#include "../match_chat_overlay.hpp"
#include "../key_map_input.hpp"
#include "../debug_id_input.hpp"
#include "eawr/net/match_chat_hub.hpp"
#include "eawr/presentation/ui/ping_arrow.hpp"
#include "eawr/presentation/ui/flash_wave.hpp"
#include "../edge_pointer.hpp"
#include "../polled_pointer.hpp"
#include "../viewer_load_notes.hpp"
#include "../bink_child.hpp"
#include "../viewer_profile_arguments.hpp"
#include "../texture_census_journal.hpp"
#include "../engine_guard_startup.hpp"
#include "live_battle_bounty.hpp"
#include "galactic_mode_internal.hpp"
#include "eawr/platform/campaign_loading_box.hpp"
#include "save_dialog_model.hpp"
#include "campaign_seed.hpp"
#include "solo_preparation.hpp"
#include <set>
#include <thread>
#include "planet_thumbnails.hpp"
#include "galactic_error_log.hpp"
#include "render_profile_viewport.hpp"
#include "save_input.hpp"
#include "capture_viewport.hpp"
#include "viewer_path.hpp"
#include "auto_summary_hint.hpp"
#include "live_battle_dialog_view.hpp"
#include "galactic_mode_seats.hpp"
#include "galactic_reveal.hpp"
#include "no_fog_option.hpp"
#include "native_ai_flag.hpp"
#include "galactic_launch.hpp"
#include "galactic_lobby_backend.hpp"
#include "galaxy_asset_ahead.hpp"
#include "ui/input_routing.hpp"
#include "settings_store.hpp"
#include "../viewer_log_path.hpp"

#include "eawr/campaign/auto_resolve_fingerprint.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/text.hpp"
#include "eawr/net/galactic_lobby.hpp"
#include "eawr/presentation/ui/cursors.hpp"
#include "eawr/presentation/ui/selection.hpp"

#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/theme_db.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cmath>
#include <numbers>
#include <fstream>
#include <limits>
#include <utility>

using namespace godot;

namespace eawr::presentation::godot_backend {

using namespace galactic_detail;

namespace {

// The saved Options > Game choice; the retail default is on.
[[nodiscard]] bool absolute_scrolling() {
    const auto* saved = ActiveSettings::get();
    return !saved || saved->gameplay.absolute_scrolling;
}
// Project keyboard-pan binding; retail pan speed remains unverified.
// #6291 / DEV-13: THE Space binding, read from Options > Tweaks "Space pauses the galactic game" when the key is used. Off = the original's: Space starts the galactic cinematic tour (docs/behaviour/walks/gc-cinematic-tour.md) and does not
// pause; on = Space only pauses, and the tour stays on the camera button.
galactic_view::SpaceKey space_key() {
    const auto* saved = ActiveSettings::get();
    return galactic_view::space_key(saved && saved->gameplay.space_pauses_galactic);
}
const presentation::ui::PlayerSettings& player_keys() {
    static const presentation::ui::PlayerSettings defaults{};
    const auto* saved = ActiveSettings::get();
    return saved ? *saved : defaults;
}
constexpr float keyboard_pan_fraction = 0.8F;
constexpr double keyboard_pan_max_delta = 0.1;
}

platform::LiveGameFrame GalacticMode::State::battle_dialog_frame() const {
    if (!game) return {};
    auto frame = galaxy ? game->frame(sim::SeatId{galaxy->local.seat}) : game->frame();
    return galactic_view::frame_with_auto_summary(std::move(frame), restored_auto_summary);
}
static bool fixed_solo_run(const GalacticMode::Options& options) {
    return !options.capture_path.empty() || !options.space_cycle_proof.empty() || options.synthetic_battle
        || options.hud_provider != nullptr || !options.queue_type.empty()
        || eawr::presentation::godot_backend::lab_environment();
}

SoloRequest GalacticMode::solo_request(const Options& options, std::shared_ptr<const BattleContent> content) {
    SoloRequest request;
    request.space_fleet_grouping = local_fleet_grouping();
    request.content = std::move(content);
    request.campaign = options.campaign;
    request.difficulty_level = options.difficulty_level;
    request.economy = options.custom_economy;
    request.seat = options.seat;
    request.coop_preview = options.coop_preview;
    request.native_ai = options.native_ai;
    request.all_ai = options.all_ai_capture;
    request.fixed_run = fixed_solo_run(options);
    request.requested_seed = options.capture_seed;
    return request;
}

bool GalacticMode::State::build_view() {
    ping_data_loaded = false;
    ping_gate = {};
    ping_lifetime.reset();
    ping_lifetimes.clear();
    ping_heard.clear();
    local_pings.clear();
    if (filesystem) scene::VfsAssetCache(*filesystem).begin_galactic_preparation();
    enable_galactic_memory_census(*this);
    if (options.native_ai_invalid) {
        failure = "--eawr-galactic-ai expects on or off";
        return false;
    }
    if (options.model_cache_budget_invalid) {
        failure = "--eawr-gc-model-cache-budget expects on or off";
        return false;
    }
    if (options.gc_prep_trim_invalid) {
        failure = "--eawr-gc-prep-trim expects on or off";
        return false;
    }
    if (options.galactic_reveal_invalid) {
        failure = "--eawr-galactic-reveal expects on or off";
        return false;
    }
    if (options.proof_options_invalid || (options.all_ai_capture && (interactive || options.paused
        || options.coop_preview || options.synthetic_battle || options.restore_save
        || !options.space_cycle_proof.empty() || !options.queue_type.empty()
        || options.campaign == galactic_view::synthetic_campaign))) {
        failure = "all-AI proof requires an unpaused authored campaign capture without command fixtures or restore";
        return false;
    }
    if (options.seat_invalid) {
        failure = "--eawr-galactic-seat expects a seat ID from 1 to 4294967295";
        return false;
    }
    if (options.camera_options_invalid) {
        failure = "galactic focus, center, zoom-probe and flight-ms options require unsigned integer values";
        return false;
    }
    if (options.battle_invalid) {
        failure = "--eawr-galactic-battle expects synthetic and --eawr-galactic-battle-frames expects 1..3600; --eawr-galactic-battle-cycles expects 1..8";
        return false;
    }
    if (!options.space_cycle_proof.empty() && (options.campaign == galactic_view::synthetic_campaign
        || options.synthetic_battle || options.paused || options.coop_preview
        || (options.space_cycle_proof != "win" && options.space_cycle_proof != "retreat"
            && options.space_cycle_proof != "save" && options.space_cycle_proof != "prompt-save"
            && options.space_cycle_proof != "loss"))) {
        failure = "Space cycle proof requires an unpaused single-player authored campaign and mode win, retreat, loss, save or prompt-save";
        return false;
    }
    if (!options.arrival_proof.empty() && (options.space_cycle_proof.empty()
        || (options.arrival_proof != "attacker" && options.arrival_proof != "defender"))) {
        failure = "The arrival proof needs --eawr-galactic-space-proof and the mode attacker or defender";
        return false;
    }
    galactic_view::GalaxySnapshotStub snapshot = galactic_view::synthetic_galaxy();
    galaxy_setup = galactic_view::synthetic_live_setup();
    // The synthetic galaxy's AI seat is a selectable local seat too (the Underworld command bar): the session publishes a
    // view only to a human seat, so the seat the run observes from is seated as the human it is here.
    if (options.seat != 0) {
        for (auto& seat : galaxy_setup.seats)
            if (seat.seat_id == sim::SeatId{options.seat} && seat.active && seat.kind != sim::SeatKind::human) {
                seat.kind = sim::SeatKind::human;
                seat.human_side_id = seat.player;
            }
        for (auto& seat : snapshot.seats) if (seat.id == options.seat && seat.active) seat.human = true;
    }
    if (options.hud_provider && !options.hud_provider->configure_scene(*this, snapshot)) return false;
    if (filesystem) {
        std::optional<core::gc_load::Scope> step(std::in_place, "gc.build_view.catalog");
        auto catalog = audio_catalog;
        if (!catalog) {
            data::LoadOptions load_options;
            load_options.parse_unregistered_xml = false; // as the setup's catalog, which this path normally reuses
            auto loaded = data::load_catalog_strict(*filesystem, profile == "remake" ? data::Profile::remake
                : (profile == "foc" ? data::Profile::foc : data::Profile::eaw), load_options);
            if (!loaded) { failure = core::format_diagnostic(loaded.error()); return false; }
            publish_viewer_load_notes(std::move(loaded.value().notes), layers);
            catalog = std::make_shared<const data::Catalog>(std::move(loaded).value().catalog);
        } else {
            core::gc_load::trace.mark("gc.build_view.reused_catalog");
        }
        marker_catalog = catalog;
        step.emplace("gc.build_view.galactic_data");
        auto loaded_tables = data::galactic::shared_galactic_data(*filesystem, *catalog);
        if (!loaded_tables) { failure = core::format_diagnostic(loaded_tables.error()); return false; }
        const auto tables = std::move(loaded_tables).value();
        const bool synthetic = options.campaign == galactic_view::synthetic_campaign;
        if (const auto* rules = synthetic ? nullptr : tables->campaign(options.campaign))
            story_campaign = rules->is_story_campaign.value_or(false);
        step.emplace("gc.build_view.art_and_scene");
        production_art = galactic_view::shared_production_art(*filesystem, *catalog);
        if (synthetic && tables->campaigns.empty()) { failure = "no campaign provides galactic art settings"; return false; }
        std::optional<std::string_view> multiplayer_observer_faction;
        if (options.lan_start) {
            const auto local = options.lan_start->snapshot(sim::SeatId{options.seat});
            const auto bindings = options.lan_start->plan->player_bindings();
            const auto binding = std::find_if(bindings.begin(), bindings.end(), [&](const auto& row) {
                return local && local->view_player() && row.active && row.player.player_id == local->view_player();
            });
            if (binding == bindings.end() || binding->faction.empty()) {
                // #9637: name the seat, its view player and every binding row checked, so a field report is diagnosable.
                std::string detail = options.lan_start->view_problem(sim::SeatId{options.seat});
                if (detail.empty()) detail = "seat " + std::to_string(options.seat) + ": its view player has no active bound faction";
                failure = "multiplayer scene requires an active local observer faction (" + detail + ")";
                return false;
            }
            multiplayer_observer_faction = binding->faction;
        }
        auto scene = galactic_view::load_scene_content(*filesystem, *catalog, *tables,
            synthetic ? tables->campaigns.front().name : options.campaign, multiplayer_observer_faction);
        if (!scene) { failure = core::format_diagnostic(scene.error()); return false; }
        step.reset();
        content.emplace(std::move(scene.value()));
        if (synthetic) { content->art.clear(); content->snapshot = snapshot; content->route_styles.clear(); }
        else {
            // #4575: an online match numbers its players by the lobby roster, not by the catalog's faction order.
            if (options.lan_start) {
                std::vector<std::pair<galactic_view::PlayerId, std::string>> roster;
                for (const auto& binding : options.lan_start->plan->player_bindings())
                    roster.emplace_back(binding.player.player_id, binding.faction);
                galactic_view::rebind_players(*content, roster);
            }
            snapshot = content->snapshot;
            campaign::CampaignSetupOptions setup_options;
            setup_options.auto_resolve_selection = restore_auto_resolve;
            if (!options.restore_save && !options.lan_start) {
                const auto* saved = ActiveSettings::get();
                const bool modern = options.auto_resolve_explicit ? options.modern_auto_resolve
                    : options.modern_auto_resolve || (saved && saved->gameplay.modern_auto_resolve);
                if (modern) setup_options.auto_resolve_selection.solver = sim::galactic::AutoResolveSolverId::modern;
                if (saved) setup_options.auto_resolve_selection.difficulty_modifiers = saved->gameplay.auto_resolve_difficulty;
                if (modern) setup_options.auto_resolve_selection.fingerprint = campaign::auto_resolve_file_fingerprint(*filesystem);
            }
            setup_options.space_fleet_grouping = restore_grouping.value_or(local_fleet_grouping());
            setup_options.debug_spawn_types = true; // the console's spawn can name every type of the campaign
            // Win 9: the preparation the selection screen ran for exactly this request, with the seed it drew.
            std::optional<SoloPrepared> ahead;
            if (!options.lan_start && !options.restore_save && !synthetic && options.setup_content
                && filesystem == options.setup_content->filesystem && catalog == options.setup_content->catalog) {
                const core::gc_load::Scope taken("gc.build_view.take_ahead");
                if (options.prepared_campaign && setup_options.auto_resolve_selection == sim::galactic::AutoResolveSelection{})
                    ahead = options.prepared_campaign->take(solo_request(options, options.setup_content));
            }
            // #10153 (WGS-03/134): a campaign this PC starts draws its seed here, once. A restore prepares with the saved seed;
            // captures, proofs, fixtures and automation runs keep fixed ones. A network match is built from the host's plan below.
            if (!options.lan_start) {
                setup_options.seed = ahead ? ahead->seed : viewer::galactic::local_campaign_seed(
                    {restore_seed, options.capture_seed, options.all_ai_capture, fixed_solo_run(options)},
                    [] { return net::draw_galactic_session_seed(); });
                UtilityFunctions::print("EAWR galactic: campaign seed ", static_cast<int64_t>(setup_options.seed));
            }
            if (restore_campaign) setup_options.custom = restore_campaign->custom;
            else if (options.custom_economy) setup_options.custom = solo_custom_options(*options.custom_economy);
            // #9794: an online campaign reads the live seat table, as the lobby checked it; the plan's setup table lacks every seat
            // that joined a loaded save.
            const auto observer = options.lan_start
                ? galactic_view::lan_campaign_observer(snapshot, options.lan_start->seats(), options.seat)
                : galactic_view::configure_campaign_seats(snapshot, options.seat, options.coop_preview);
            if (!observer) {
                failure = "campaign requires an active human observer seat";
                // #9794: name the seat, its player and faction and every row checked, as the lobby does (#9637).
                if (options.lan_start) {
                    auto detail = options.lan_start->view_problem(sim::SeatId{options.seat});
                    if (detail.empty()) detail = "seat " + std::to_string(options.seat) + " is not an active human seat of the agreed session";
                    failure += " (" + detail + ")";
                }
                return false;
            }
            if (const auto* refusal = galactic_view::reveal_refusal(options.galactic_reveal,
                    static_cast<std::size_t>(std::count_if(snapshot.seats.begin(), snapshot.seats.end(),
                        [](const auto& seat) { return seat.human && seat.active; })),
                    options.no_fog, options.lan_start != nullptr)) {
                failure = refusal;
                return false;
            }
            auto roster = [&] {
                const core::gc_load::Scope binding("gc.build_view.campaign_roster");
                return bind_campaign_roster(setup_options, snapshot, *tables, *catalog, options.campaign, options.all_ai_capture);
            }();
            if (restore_campaign && !restore_campaign->player_names.empty()) {
                for (auto& player : setup_options.players) {
                    const auto named = std::find_if(restore_campaign->player_names.begin(), restore_campaign->player_names.end(),
                        [&](const auto& value) { return value.first == player.player.player_id; });
                    if (named == restore_campaign->player_names.end()) { failure = "saved player name missing"; return false; }
                    player.display_name = named->second;
                }
            }
            if (neutral_owner == 0) neutral_owner = static_cast<decltype(neutral_owner)>(roster.neutral_owner);
            const auto& types = roster.types;
            production_names.insert(roster.type_names.begin(), roster.type_names.end());
            // WGUI-72..74: without display traits an enemy group stays a bare count (no icon), so supply one per type
            // from its authored object (hero class, maximum health), as the local cards already know them.
            fleet_display_traits = galactic_view::live_fleet_display_traits(production_names, production_art);
            setup_options.solo_reference_human = observer->player;
            prepare_asset_ahead(snapshot);
            if (!options.lan_start) {
                // CGS-26: a fresh solo start runs at the staging level's adjustment of this campaign's AI types (empty level:
                // Normal, which the preview and direct starts use). A restored save already holds its saved adjustment.
                if (ahead) difficulty = ahead->difficulty;
                else if (!options.restore_save)
                    difficulty = solo_campaign_difficulty(*filesystem, *tables, options.campaign,
                        options.difficulty_level);
                const core::gc_load::Scope prepare("gc.build_view.sp_campaign_prepare");
                if (ahead) {
                    UtilityFunctions::print("EAWR galactic: campaign prepared ahead");
                    campaign_root = std::move(ahead->campaign);
                    if (asset_ahead) asset_ahead->space_entry_joined();
                } else {
                    auto created = platform::PreparedLiveCampaign::create(filesystem, *catalog,
                        *tables, types, options.campaign, setup_options, difficulty, options.native_ai || options.all_ai_capture,
                        {300, 1, 3, 3, 300, 1}, false, asset_ahead.get());
                    if (!created) { failure = core::format_diagnostic(created.error()); return false; }
                    campaign_root = std::move(created).value();
                }
            }
            // Diagnostic only: an early preparation and Start's own give the same digest for the same seed.
            if (campaign_root && viewer_profile_arguments().has("--eawr-gc-state-digest"))
                UtilityFunctions::print("EAWR galactic: start state ", String::utf8(campaign_root->state_sha256().c_str()));
            if (options.handoff_tech) {
                if (options.lan_start || options.restore_save || !campaign_root) {
                    failure = "A handoff technology override requires a fresh solo campaign."; return false;
                }
                if (auto applied = campaign_root->apply_handoff_starting_tech(*options.handoff_tech); !applied) {
                    failure = core::format_diagnostic(applied.error()); return false;
                }
            }
            native_ai_installed = options.lan_start ? options.lan_start->native_ai_installed() : campaign_root->native_ai_installed();
            // A restored save would start its counters mid-game; report whole-game activity only.
            ai_activity = native_ai_installed && !options.restore_save;
            capture_metrics.neutral_owner = static_cast<sim::galactic::PlayerId>(neutral_owner);
            const auto& planned = options.lan_start ? *options.lan_start->plan : campaign_root->plan();
            if (!options.lan_start && !options.restore_save && native_ai_installed) {
                // Report what the runtime installed, not every non-neutral AI seat.
                std::string names;
                for (const auto& installed : campaign_root->native_ai_players()) {
                    const auto binding = std::find_if(planned.player_bindings().begin(), planned.player_bindings().end(),
                        [&](const auto& player) { return player.active && player.player.player_id == installed.player; });
                    if (binding == planned.player_bindings().end()) continue;
                    native_ai_players.push_back({installed.player, binding->faction, installed.player_type});
                    names += (names.empty() ? "" : ", ") + binding->faction + "=" + installed.player_type;
                }
                UtilityFunctions::print("EAWR galactic: native AI on for ", static_cast<int64_t>(native_ai_players.size()),
                    " AI players (", String::utf8(names.c_str()), ")");
            } else if (!options.lan_start && !options.restore_save) {
                UtilityFunctions::print("EAWR galactic: native AI off");
            }
            galaxy_setup = options.lan_start ? options.lan_start->layout() : campaign_root->layout();
            for (const auto& location : planned.locations()) {
                if (!location.planet) continue;
                const auto* source = tables->planet(location.original_type);
                if (!source) continue;
                const auto display_value = [](const sim::math::Fixed value) {
                    return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
                };
                if (source->planet_credit_value)
                    basic_planet_income.emplace(location.planet->id, display_value(*source->planet_credit_value));
                if (source->planet_destroyed_credit_value)
                    destroyed_planet_income.emplace(location.planet->id, display_value(*source->planet_destroyed_credit_value));
            }
            // WGS-01a: associate authored names with graph IDs; art receives private display
            // IDs above the graph frontier and is explicitly excluded from simulation state.
            auto next_art = (galactic_view::ObjectId{1} << 63);
            std::map<galactic_view::ObjectId, galactic_view::PlanetArt> remapped_art;
            std::map<galactic_view::ObjectId, galactic_view::ObjectId> remapped_planets;
            const auto equal_name = [](const std::string_view a, const std::string_view b) {
                return core::iequals(a, b);
            };
            for (auto& planet : snapshot.planets) {
                const auto location = std::find_if(planned.locations().begin(), planned.locations().end(),
                    [&](const auto& row) { return equal_name(row.original_type, planet.name); });
                if (location == planned.locations().end()) { failure = "scene object has no campaign location"; return false; }
                const auto old_id = planet.id;
                planet.id = location->planet ? location->planet->id : next_art++;
                if (location->planet) remapped_planets.emplace(old_id, planet.id);
                if (!location->planet) scene_objects.push_back(planet.id);
                remapped_art.emplace(planet.id, content->art.at(old_id));
            }
            content->art = std::move(remapped_art);
            // Authored styles use the scene's display IDs; the live graph has its own IDs.
            std::map<galactic_view::ObjectId, std::string> remapped_styles;
            for (const auto& old_route : snapshot.routes) {
                if (!remapped_planets.contains(old_route.from) || !remapped_planets.contains(old_route.to)) continue;
                const auto from = remapped_planets.at(old_route.from);
                const auto to = remapped_planets.at(old_route.to);
                const auto route = std::find_if(galaxy_setup.routes.begin(), galaxy_setup.routes.end(),
                    [&](const auto& candidate) {
                        return !remapped_styles.contains(candidate.id)
                            && ((candidate.from == from && candidate.to == to)
                                || (candidate.from == to && candidate.to == from));
                    });
                if (route != galaxy_setup.routes.end()) {
                    const auto style = content->route_styles.find(old_route.id);
                    remapped_styles.emplace(route->id, style == content->route_styles.end() ? "DEFAULT" : style->second);
                }
            }
            content->route_styles = std::move(remapped_styles);
            snapshot.routes.clear();
            for (const auto& route : galaxy_setup.routes) snapshot.routes.push_back({route.id, route.from, route.to});
            content->snapshot = snapshot;
            content->diagnostics.push_back("live campaign initialized with authored starting forces and political control");
        }
        audio_catalog = std::move(catalog);
    } else if (options.campaign != galactic_view::synthetic_campaign) {
        failure = "a campaign scene requires installed game data";
        return false;
    }
    galactic_view::SeatId seat = options.seat;
    if (seat == 0) {
        for (const galactic_view::StubSeat& candidate : snapshot.seats) {
            if (candidate.human && candidate.active && (seat == 0 || candidate.id < seat)) seat = candidate.id;
        }
    }
    const auto first_publication = options.lan_start ? options.lan_start->snapshot(sim::SeatId{seat}) : campaign_root && options.galactic_reveal
        ? galactic_view::reveal_snapshot(campaign_root->snapshot()) : campaign_root ? campaign_root->snapshot() : nullptr;
    if ((options.lan_start || campaign_root) && !first_publication) {
        failure = "The selected campaign seat has no view.";
        return false;
    }
    auto built = (options.lan_start || campaign_root) ? galactic_view::build_live_view(*first_publication,
        snapshot, seat, neutral_owner, scene_objects,
        {galactic_view::live_fleet_visibility(*first_publication), {}, options.all_ai_capture || options.galactic_reveal, options.galactic_reveal}) : galactic_view::build_view(snapshot, seat);
    if (!built.view) {
        failure = built.failure;
        return false;
    }
    metadata = std::move(snapshot);
    galaxy = std::move(built.view);
    if (options.hud_provider && !options.hud_provider->configure_setup(*this)) return false;

    if (content) {
        for (auto& planet : galaxy->planets) {
            galactic_view::update_affiliation(affiliations[planet.id],
                galactic_view::affiliation_for_owner(*content, planet.owner));
            if (options.campaign != galactic_view::synthetic_campaign) {
                planet.colour = affiliations[planet.id].primary;
                if (!planet.owner) planet.owner_faction = affiliations[planet.id].faction;
            }
        }
    }
    return true;
}

void GalacticMode::State::finish_galaxy_upload() {
    TextureCensusJournal::snapshot("galactic_ready");
    capture_galactic_memory(*this, "post_load", true);
    if (filesystem && !prep_trim.started) {
        prep_trim.started = true;
        prep_trim.unique_loads_at_start = scene::VfsAssetCache(*filesystem).model_stats().unique_loads;
    }
    // Preparation has copied its simulation inputs and uploaded galaxy/UI art.
    // Bound only the VFS LRU; later battles reopen sharing inside their LOAD gate.
    if (filesystem) scene::VfsAssetCache(*filesystem).begin_galactic_gameplay(
        options.model_cache_budget_off ? std::numeric_limits<std::uint64_t>::max() : scene::default_model_cache_budget_bytes);
}

bool GalacticMode::State::start_game(platform::LiveGameSession::Options live_options, Opening* opening) {
    configure_galactic_error_logging(live_options);
    live_options.load_note_sink = [](std::span<const core::LoadNote> notes) {
        publish_viewer_load_notes({notes.begin(), notes.end()}, {}, true);
    };
    if (opening) live_options.await_presentation = true;
    else finish_galaxy_upload();
    // #9181: the galaxy, its space and land battles and every handoff between them share one chat window.
    if (options.lan_match) EawrMatchChat::ensure(filesystem, {});
    if (!options.lan_acceptance_directory.empty()) {
        if (!options.lan_match || !options.lan_start) { failure = "GC acceptance needs an agreed lobby launch"; return false; }
        options.lan_match->configure_acceptance(options.lan_acceptance_directory, options.campaign, options.mod_root.empty(),
            options.lan_start->options.difficulty, options.lan_start->difficulty_level);
    }
    if (options.hud_provider && !options.hud_provider->configure_score(*this, live_options)) return false;
    configure_save_repository(live_options, options);
    const bool transit_fixture = fixture_enabled(GalacticHudFixture::Feature::driven_transit);
    // A saved Options > simulation threads choice applies to the galactic session too (and so to the battles it runs);
    // 0 stays Automatic (LiveSession::game_worker_count).
    live_options.workers = presentation::ui::saved_thread_count(
        ActiveSettings::get() ? ActiveSettings::get()->video.simulation_threads : 0,
        platform::LiveSession::game_worker_count());
    if (interactive) live_options.interactive_seat = sim::SeatId{galaxy->local.seat};
    // AB-45: a solo campaign's battles follow the local profile; a multiplayer one already holds the room's agreed list.
    if (!options.lan_start && local_manual_abilities())
        live_options.manual_ability_players = {galaxy->local.player};
    live_options.pacing = interactive && !transit_fixture ? platform::LiveGameSession::Pacing::real_time
        : platform::LiveGameSession::Pacing::driven;
    live_options.story_movies = live_options.pacing == platform::LiveGameSession::Pacing::real_time; // a driven capture plays none
    configure_galactic_tick_hash(live_options, live_options.pacing == platform::LiveGameSession::Pacing::real_time && !options.lan_start,
        options.all_ai_capture); // #8432
    auto started = options.lan_start ? options.lan_start->start(std::move(live_options))
        : campaign_root ? platform::LiveGameSession::start(std::move(campaign_root), std::move(live_options))
        : platform::LiveGameSession::start(galaxy_setup, std::move(live_options));
    if (!started) { failure = core::format_diagnostic(started.error()); return false; }
    if (opening) {
        opening->session = std::move(started).value();
        apply_saved_galactic_speed(*opening->session);
        opening->initial = opening->session->frame(sim::SeatId{galaxy->local.seat});
        opening->session->begin_opening();
        return true;
    }
    game = std::move(started).value();
    return attach_game();
}

bool GalacticMode::State::attach_game(const platform::LiveGameFrame* initial) {
    reset_story_gui(); // a new owner's presentation feed starts at cursor zero
    if (story_text) story_text->reset(); if (story_summary) story_summary->reset(); tour.reset(); story_hud.reset(); map_input.combine_off_for.reset(); map_input.gates.selection_locked = false; destruction_hud.forced.clear(); story_feed.reset(); tutorial_arrows.arrows.clear(); tutorial_planet_points.clear(); story_hud_ticks = 0; story_hud_reported.clear(); // a new session starts with no story lock or flash
    campaign_root.reset();
    owner_lifetime = game->lifetime();
    add_story_controls(nullptr); // #5857: controls the loaded plots listen to, known only now that the session exists
    if (!initial) apply_saved_galactic_speed(*game);
    if (options.all_ai_capture || ai_activity) {
        const auto first = initial ? *initial : game->frame(sim::SeatId{galaxy->local.seat});
        if (first.latest) capture_metrics.observe(first, {});
    }
    if (options.paused) {
        request_pause(true);
        // Driven sessions admit input at their explicit target; tick zero is not paused yet.
        if (!interactive || fixture_enabled(GalacticHudFixture::Feature::driven_transit)) game->advance_to(1);
        if (!game->wait_for(1, std::chrono::seconds(5))) {
            failure = "initial galaxy pause was not published";
            return false;
        }
    }
    if (options.hud_provider && !options.hud_provider->start_session(*this)) return false;
    if (options.hud_provider && !options.hud_provider->run_score_ledger(*this)) return false;
    if (!options.queue_type.empty() && !queue_requested_build()) return false;
    if (options.hud_provider && !options.hud_provider->prepare_ability(*this)) return false;
    // The tick-zero view can already have a live story feed. Let the first process call
    // service it after audio setup and the opening wait, including the page's pause order.
    return refresh_game(initial != nullptr, initial);
}

bool GalacticMode::State::queue_requested_build() {
    // Qualification hook: the ordinary purchase command, issued once for the local seat.
    if (!interactive) game->advance_to(1);
    if (!game->wait_for(1, std::chrono::seconds(5))) {
        failure = "queue hook: the first galaxy frame was not published";
        return false;
    }
    const auto frame = game->frame(sim::SeatId{galaxy->local.seat});
    if (!frame.latest) { failure = "queue hook: no published frame"; return false; }
    const auto same_name = [](std::string_view left, std::string_view right) {
        return std::equal(left.begin(), left.end(), right.begin(), right.end(), [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
        });
    };
    for (const auto& offer : frame.latest->production_offers()) {
        if (offer.player != galaxy->local.player
            || (options.queue_planet != 0 && offer.planet != options.queue_planet)) continue;
        const auto name = production_names.find(offer.type);
        if (name == production_names.end() || !same_name(name->second, options.queue_type)) continue;
        if (offer.admission != sim::galactic::ProductionAdmission::allowed) continue;
        const auto target = frame.session_tick + 1;
        // WGEP-97: the hook stands for the build-button submission; audio starts after setup.
        queued_underway = name->second;
        game->submit(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat},
            sim::galactic::ProductionCommand{offer.planet, offer.type, sim::galactic::ProductionAction::buy,
                offer.domain, 0}, {}});
        ++submitted_orders;
        if (!interactive) {
            game->advance_to(target);
            if (!game->wait_for(target, std::chrono::seconds(5))) {
                failure = "queue hook: the purchase was not published";
                return false;
            }
        }
        return true;
    }
    // Say what the offers of that type were, so a refused purchase names its admission (an enum value of ProductionAdmission).
    std::string seen;
    for (const auto& offer : frame.latest->production_offers()) {
        const auto name = production_names.find(offer.type);
        if (offer.player != galaxy->local.player || name == production_names.end() || !same_name(name->second, options.queue_type)) continue;
        seen += " [planet " + std::to_string(offer.planet) + " admission " + std::to_string(static_cast<unsigned>(offer.admission)) + "]";
    }
    failure = "queue hook: no admitted offer of " + options.queue_type + " for the local player" + (seen.empty() ? " (no offer of that type at all)" : seen);
    return false;
}

sim::math::Fixed GalacticMode::State::strategic_speed_now() const {
    if (submitted_strategic_speed && submitted_speed_snapshot == displayed_snapshot) return *submitted_strategic_speed;
    return displayed_snapshot ? displayed_snapshot->clock().strategic_speed : sim::math::Fixed::from_raw(sim::math::Fixed::scale);
}

bool GalacticMode::State::fast_forward_shown_pressed(const sim::galactic::GalacticClock& clock) const {
    if (!fast_forward_factor) return false;
    if (const auto pending = speed_guard.target()) return *pending == fast_forward_factor->raw();
    return clock.strategic_speed == *fast_forward_factor;
}

void GalacticMode::State::apply_saved_galactic_speed(platform::LiveGameSession& session) {
    // SP: the local setting. MP: the host's setting only, through the same agreed SetSpeed order (every peer applies it at the
    // same tick; a guest never sends its own, so there is one order and no clock-limiter spend on the others).
    const auto* saved = ActiveSettings::get();
    if (!saved) return;
    platform::GalacticStartSpeedInput input;
    input.interactive = interactive;
    input.restored_save = options.restore_save.has_value();
    input.start_tick = session.completed_tick(); // nonzero for a saved room resumed over LAN/online
    input.multiplayer = options.lan_start != nullptr;
    if (options.lan_start) {
        const auto& launch = *options.lan_start;
        input.host = std::any_of(launch.roster.seats.begin(), launch.roster.seats.end(), [&](const net::LobbySeat& row) {
            return row.peer == launch.roster.host && row.seat.value == launch.seat; });
    }
    input.saved_step = saved->gameplay.strategic_speed;
    const auto step = platform::galactic_start_speed_step(input);
    if (!step) return;
    session.set_galactic_speed_step(sim::SeatId{galaxy->local.seat}, *step);
    ++submitted_orders;
}

void GalacticMode::State::apply_options_galactic_speed(const int before, const int after) {
    // The same SetSpeed order set_galactic_speed_step sends (galactic_speed_step_factor), through the clock bar's submit: in a
    // multiplayer game it is one agreed order under the clock bar's guard, the same rule as a clock-bar press. A step outside
    // 0..4 leaves the speed unchanged, as retail does (WGM-119); an unchanged step sends nothing (galactic_options_speed_step,
    // unit-tested headless).
    if (!game || !galaxy) return;
    const auto step = platform::galactic_options_speed_step(before, after);
    if (!step) return;
    submit_strategic_speed(platform::galactic_speed_step_factor(*step));
}

bool GalacticMode::State::simplified_faction_colours() const {
    const auto* saved = ActiveSettings::get();
    return options.red_green_routes || (saved && saved->gameplay.simplified_faction_colours);
}

std::optional<galactic_view::Rgb> GalacticMode::State::owner_display_colour(const galactic_view::PlayerId owner) const {
    if (!content) return std::nullopt;
    return galactic_view::resolved_owner_colour(*content, owner, galaxy ? galaxy->local.player : galactic_view::PlayerId{},
        simplified_faction_colours());
}

galactic_view::Rgb GalacticMode::State::fleet_display_colour(const galactic_view::FleetMarker& marker) const {
    if (content && (simplified_faction_colours() || content->tutorial))
        if (const auto resolved = owner_display_colour(marker.owner)) return *resolved;
    return marker.colour;
}

void GalacticMode::State::apply_options_faction_colours() {
    if (!galaxy) return;
    // The fleet stack icons keep what they were last given; the next projection repaints them in the new colours.
    for (auto& [key, badge] : fleet_badges) badge.shown_owner.reset();
    ++battle_metadata_generation; // The pending-battle and auto-resolve dialogs rebuild their faction colours.
    hud_facts_snapshot.reset();
    hud_label_content_versions.clear();
    planet_hover_key.reset();
    if (route_styles) {
        const auto observed = local_observation_index();
        for (const auto& route : galaxy->routes) {
            const auto line = route_lines.find(route.id);
            const auto a = std::find_if(galaxy->planets.begin(), galaxy->planets.end(),
                [&](const auto& planet) { return planet.id == route.from; });
            const auto b = std::find_if(galaxy->planets.begin(), galaxy->planets.end(),
                [&](const auto& planet) { return planet.id == route.to; });
            if (line == route_lines.end() || a == galaxy->planets.end() || b == galaxy->planets.end()) continue;
            const auto owners = route_owners(*a, *b, &observed);
            const auto zoom = line->second.zoom();
            if (line->second.set_type(galactic_view::route_type(owners, simplified_faction_colours(),
                route_styles->good_faction, route_styles->evil_faction))) {
                static_cast<void>(line->second.set_zoom(zoom == 0.0F ? 1.0F : 0.0F));
                static_cast<void>(line->second.set_zoom(zoom));
            }
        }
    }
    // WGUI-187-S6: the fleet models carry the resolver colour too; repaint them under the new option state.
    if (renderer && refresh_model_instances()) submit();
    update_hud();
}

void GalacticMode::State::submit_strategic_speed(const sim::math::Fixed factor) {
    if (battle_load_holds_orders()) return; // #12690
    // #5355: a second press before the agreed snapshot answers would spend the shared speed budget twice.
    if (options.lan_match && !speed_guard.begin(strategic_speed_now().raw(), factor.raw(), options.lan_match->view().completed_tick))
        return;
    game->submit(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat}, sim::galactic::SetSpeed{false, factor}, {}});
    ++submitted_orders;
    if (options.lan_match) return; // The agreed snapshot is the only LAN clock authority.
    submitted_strategic_speed = factor;
    submitted_speed_snapshot = displayed_snapshot;
}

void GalacticMode::State::set_perf_overlay(const bool shown) {
    if (perf == nullptr) {
        if (!shown || host == nullptr) return;
        // Above the HUD (canvas layer 1) and the battle overlays, in the HUD's face (the engine font without a cache).
        auto* layer = memnew(CanvasLayer);
        layer->set_name("EawrPerfOverlayLayer");
        layer->set_layer(100);
        perf = memnew(EawrPerfOverlay);
        perf->set_name("EawrPerfOverlay");
        Ref<Font> font;
        std::string face = "engine font";
        if (hud_fonts) {
            const presentation::ui::ResolvedFont resolved = hud_fonts->resolve({"EmpireAtWar-Medium", 7}, "ENGLISH");
            font = hud_fonts->font(resolved);
            if (!resolved.face.empty()) face = resolved.face;
        }
        perf->setup(font, face);
        layer->add_child(perf);
        host->add_child(layer);
    }
    perf->set_shown(shown);
}

void GalacticMode::State::sync_net_perf(const double delta) {
    if (!options.lan_match || !game) return;
    const GalacticLanView lan = options.lan_match->view();
    if (lan.phase == GalacticLanPhase::ended || lan.phase == GalacticLanPhase::connecting) return;
    if (delta > 0.0) net_stats.record_frame(delta);
    for (const platform::LiveTickCost& cost : game->tick_costs_after(net_last_tick)) {
        net_last_tick = cost.tick;
        net_stats.record_tick({cost.tick, cost.total_ms, {}});
    }
    const presentation::ui::PerfSummary summary = net_stats.summary();
    presentation::ui::NetPerfReport report;
    report.seat = lan.net_seat;
    report.peers = lan.net_peers;
    report.stall = lan.net_stall;
    report.input_delay_ticks = lan.net_input_delay;
    report.lead_ticks = lan.net_lead_ticks;
    report.local_tick_ms = lan.net_local_tick_ms;
    report.max_poll_gap_ms = lan.net_poll_gap_ms;
    report.tick_ms = lan.net_tick_ms;
    report.frame_ms = summary.frame_avg_ms;
    report.sim_ms = summary.tick_avg_ms;
    net_report = std::move(report);
    // Every 5 s, so a log read after the fact shows game against network for the whole match.
    net_log_clock += delta;
    if (net_log_clock >= presentation::ui::net_perf_log_seconds) {
        net_log_clock = 0.0;
        const std::string line = presentation::ui::net_summary_line(*net_report);
        UtilityFunctions::print(String::utf8(line.data(), static_cast<int64_t>(line.size())));
    }
}

void GalacticMode::State::sync_perf_overlay() {
    if (perf != nullptr) perf->set_network(net_report);
    // #8058 P4: the diagnostics hub runs only while the overlay is shown (or a recorded run asks for it).
    DiagHubHost& host = DiagHubHost::instance();
    host.request(DiagOwner::galactic, core::perf_diag::Consumer::overlay, perf != nullptr && perf->shown());
    diag_binding.sync(game ? &game->perf_feed() : nullptr, "galactic");
    host.pump();
    if (perf != nullptr) perf->set_diag(perf->shown() ? &host.hub().view() : nullptr);
    if (perf == nullptr || !perf->shown()) return;
    // #6846: what the session has degraded so far, read once a second (a copy under the ledger's short lock).
    if (const auto now = std::chrono::steady_clock::now(); now - perf_degradation_at >= std::chrono::seconds(1)) {
        perf_degradation_at = now;
        perf->set_degradation(core::degradation::overlay_line(core::degradation::snapshot()));
    }
    std::vector<presentation::ui::PerfTick> ticks;
    if (game) {
        // After a hidden spell the old ticks are skipped, not drawn as one burst.
        const bool rebase = perf->wants_rebase();
        for (const platform::LiveTickCost& cost : game->tick_costs_after(perf_last_tick)) {
            perf_last_tick = cost.tick;
            if (rebase) continue;
            presentation::ui::PerfTick tick{cost.tick, cost.total_ms, {}};
            for (const platform::LivePhaseCost& phase : cost.phases) tick.phases.push_back({phase.name, phase.ms});
            ticks.push_back(std::move(tick));
        }
        if (displayed_snapshot) {
            const auto& clock = displayed_snapshot->clock();
            const double factor = static_cast<double>(clock.strategic_speed.raw()) / static_cast<double>(sim::math::Fixed::scale);
            perf->set_clock(factor, factor * static_cast<double>(sim::galactic::galactic_frames_per_second), clock.pause_depth != 0);
        }
    }
    perf->frame(ticks, std::nullopt, game != nullptr);
}

std::string GalacticMode::State::perf_report_json() const {
    if (perf != nullptr) return perf->report_json();
    return std::string("{\"key\": \"") + EawrPerfOverlay::key_name + "\", \"shown\": false}";
}

void GalacticMode::State::observe_player_pause() {
    const std::uint32_t depth = displayed_snapshot ? displayed_snapshot->clock().pause_depth : 0U;
    // A match shares its pause: a menu that pauses it shows the banner to every seat, as before.
    const bool window = !options.lan_match && ((story_summary && story_summary->holds_galactic_pause())
        || (save_controls && save_controls->holds_galactic_pause()));
    // Only the display discounts plot pauses. The play control still resumes the actual paused clock (WST-49).
    player_pause.observe(depth, window, game && galaxy ? game->frame(sim::SeatId{galaxy->local.seat}).session_tick : 0U,
        published_story_pause);
}

void GalacticMode::State::toggle_pause() { request_pause(!pause_guard.shown(paused)); }

void GalacticMode::State::request_pause(const bool value) {
    // #7798: a pending battle prompt keeps the galaxy frozen until the player decides; no key, button or banner resumes it.
    // A LAN match takes the same gate: a refused resume must not reserve the pause guard, which only a published state or a rejection event clears.
    if (!galactic_view::pause_request_admitted(value, battle_dialog && battle_dialog->visible())) return;
    if (!game || battle_load_holds_orders()) return; // #12690
    // The latch is released by the agreed state, a refusal of this seat or one answer window of session ticks (#7973).
    const auto press_tick = game->frame(sim::SeatId{galaxy->local.seat}).session_tick;
    const bool sent = pause_guard.begin(paused, value, press_tick);
    if (options.lan_match) UtilityFunctions::print("EAWR net event=pause-press tick=", static_cast<std::int64_t>(press_tick),
        " agreed=", paused ? "paused" : "running", " target=", value ? "pause" : "resume", " outcome=", sent ? "sent" : "in-flight");
    if (!sent) return;
    // WGM-05/06: input enters the session as a seat-issued nested pause/resume command.
    // TM-05: pausing from fast forward ends it first, so play resumes at the normal speed.
    // The displayed snapshot can lag a press in the same frame, so submit 1x whenever the factor exists (a no-op at 1x).
    if (!options.lan_match && value && fast_forward_factor) submit_strategic_speed(sim::math::Fixed::from_raw(sim::math::Fixed::scale));
    if (value) game->submit(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat}, sim::galactic::PauseGalaxy{}, {}});
    else game->submit(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat}, sim::galactic::ResumeGalaxy{}, {}});
    ++submitted_orders;
}

void GalacticMode::State::submit_gui_click(const std::string& component) {
    if (!game || component.empty() || component.size() > sim::galactic::max_gui_component_name) return;
    game->submit(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat}, sim::galactic::GuiClick{component}, {}});
    ++submitted_orders;
}

void GalacticMode::State::raise_story_generic(const std::string_view token) {
    if (!game || !galaxy || loading || tactical || !map_input.gates.galactic || map_input.gates.tutorial_locked
        || story_hud.controls_locked() || !game->story_listens_for_click(token)) return;
    submit_gui_click(std::string(token));
}

// WST-108..110: the story's speech lines play in the speech queue, and each one that finishes or cannot start goes back to the
// session as an order, so every peer takes it off the queue at the same tick. Without audio every line ends at once, as a
// stream that cannot start does.
// WGUI-129, WGUI-189: the battle zoom fades the screen out over its last part (PlanetCamera::battle_fade). Retail fades the HUD
// with the world and leaves only the pointer, which here is the system cursor. The node is made on first use, ignores the
// mouse and is hidden at alpha 0; as a child of the HUD it hides with the galaxy when the battle takes the screen.
void GalacticMode::State::apply_conflict_zoom_fade(const float alpha) {
    if (!conflict_zoom_fade) {
        if (!hud || !(alpha > 0.0F)) return;
        auto* rect = memnew(godot::ColorRect);
        rect->set_name("conflict_zoom_fade");
        rect->set_color(godot::Color(0, 0, 0, 1));
        rect->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        rect->set_anchors_and_offsets_preset(godot::Control::PRESET_FULL_RECT);
        rect->set_z_as_relative(false);
        rect->set_z_index(galactic_view::hud_layer::screen_fade);
        hud->add_child(rect);
        conflict_zoom_fade = rect;
    }
    conflict_zoom_fade->set_modulate(godot::Color(1, 1, 1, std::clamp(alpha, 0.0F, 1.0F)));
    conflict_zoom_fade->set_visible(alpha > 0.0F);
}

void GalacticMode::State::service_conflict_zoom() {
    if (!game || !interactive) return;
    struct FadeApply { State& s; ~FadeApply() { s.apply_conflict_zoom_fade(s.seat_flight().battle_zoom_active() ? s.seat_flight().battle_fade() : 0.0F); } } fade_apply{*this};
    const sim::SeatId seat{galaxy->local.seat};
    const auto frame = game->frame(seat);
    const auto* pending = frame.pending_conflict.get();
    auto& flight = seat_flight();
    // The zoom starts after Begin and holds its end pose until the pending conflict is gone.
    if (!pending) { conflict_zoom_started = 0; if (flight.battle_zoom_active()) { flight.end_battle_zoom(); apply_camera(); } return; }
    if (!pending->zoom_wait) { conflict_zoom_started = 0; return; }
    const sim::EntityId id = pending->conflict.id;
    if (conflict_zoom_reported == id) return;
    const auto report = [&] {
        game->submit(platform::LiveGameOrder{seat, sim::galactic::ConflictZoomDone{id}, {}});
        ++submitted_orders;
        conflict_zoom_reported = id;
        if (!conflict_zoom_facts) return;
        auto& facts = *conflict_zoom_facts;
        facts.done = true;
        facts.selected = selected_planet;
        facts.state_after = flight.state();
        facts.after = flight.pose();
        facts.scroll_seconds = flight.battle_scroll_seconds().value_or(0.0F);
        facts.fade = flight.battle_fade();
    };
    if (conflict_zoom_started != id) {
        conflict_zoom_started = id;
        conflict_zoom_facts.reset();
        const auto target = std::find_if(galaxy->planets.begin(), galaxy->planets.end(),
            [&](const auto& p) { return p.id == pending->conflict.planet; });
        if (target == galaxy->planets.end()) { report(); return; } // nothing to fly to
        conflict_zoom_facts = ConflictZoomFacts{target->id, selected_planet, flight.state(), {}, flight.pose(), {}, 0.0F, 0.0F, false};
        // WGUI-125: the jump starts its scroll from the live camera, then selects the planet. A planet view refocuses on it
        // (WGUI-124) and keeps that pose while the scroll and fade run underneath.
        flight.begin_battle_zoom(*target, content && content->animate_during_pause);
        apply_selection(map_input.select(selection_planets(), target->id, flight.state()));
        apply_camera();
        return;
    }
    if (flight.battle_zoom_done() || !flight.battle_zoom_active()) report();
}

void GalacticMode::State::service_story_speech() {
    if (!game) return;
    const auto speech = game->story_speech();
    if (game->story_movie()) return; // WST-73: a line asked for after a full-screen movie plays after it
    const sim::SeatId seat{galaxy->local.seat};
    const auto report = [&](const std::uint64_t line) {
        game->submit(platform::LiveGameOrder{seat, sim::galactic::StorySpeechDone{line}, {}});
        ++submitted_orders;
    };
    if (!audio) {
        if (!speech || speech_paused()) return; // a story line does not finish while the speech is held (WST-109)
        for (const auto& line : speech->lines)
            if (line.line > story_speech_reported) { story_speech_reported = line.line; report(line.line); }
        return;
    }
    if (speech) audio->story_speech(*speech); // every frame: a line the full queue refused is offered again (WST-108)
    for (const auto line : audio->take_finished_story_lines()) report(line);
}

void GalacticMode::State::raise_story_click(const std::string& component) {
    // The same rule as the generic press path (CommandPresses): a FORCE_CLICK_GUI press runs the control's action too but
    // raises no story click.
    class Effects final : public galactic_view::CommandPresses::Effects {
    public:
        explicit Effects(State& state) : state_(state) {}
        [[nodiscard]] bool story_listens(const std::string& control) const override {
            return state_.game && state_.game->story_listens_for_click(control);
        }
        void raise_click(const std::string& control) override { state_.submit_gui_click(control); }
        void action(const std::string&) override {}
        void refresh() override {}
    private:
        State& state_;
    } effects(*this);
    if (!story_click_gate.allows(component)) return; // WST-136: the plots do not hear a click the story switched off
    command_presses.raise_from_action(authored_controls, component, effects);
}

bool GalacticMode::State::refresh_game(const bool hud_follows, const platform::LiveGameFrame* initial) {
    const auto measured = measure_frame(FramePhase::snapshot);
    if (!game) return true;
    if (const auto error = game->failure()) { failure = core::format_diagnostic(*error); return false; }
    // Read retained events first: the following frame is at least as recent, even if a render frame skipped a tick.
    // Installing the tick-zero view must leave the opening events for the first live frame,
    // when the audio, battle and story consumers are all installed.
    const auto landing_events = initial ? platform::LiveGalacticEvents{}
        : game->galactic_events_after(orbit_landing_event_cursor, sim::SeatId{galaxy->local.seat});
    orbit_landing_event_cursor = landing_events.through;
    const auto frame = initial ? *initial : game->frame(sim::SeatId{galaxy->local.seat});
    if (!frame.latest) return true;
    if (!initial && (options.all_ai_capture || ai_activity)) {
        const auto events = game->galactic_events_after(capture_metrics.cursor, sim::SeatId{galaxy->local.seat});
        capture_metrics.observe(frame, events);
        if (options.all_ai_capture && !capture_metrics.failure.empty()) { failure = capture_metrics.failure; return false; }
    }
    if (frame.summary_closed && frame.summary_closed_seat == sim::SeatId{galaxy->local.seat})
        (void)galactic_view::acknowledge_battle_summary(acknowledged_battle_summary, frame, frame.summary_closed);
    pending_battle_planet = galactic_view::pending_battle_radar_planet(frame, galaxy->local.player);
    // WST-123: a story land mission waiting at its banner marks its planet as a pending battle does.
    if (!initial && !pending_battle_planet) if (const auto land = game->pending_land_mission(); land && land->invader == galaxy->local.player)
        pending_battle_planet = land->planet;
    published_system_hold = bool(frame.pending_conflict) || frame.summary_hold != 0 || bool(frame.battle);
    published_story_pause = frame.story_pause_levels;
    if (stayout_hint && stayout_hint->is_visible() && godot::Time::get_singleton()->get_ticks_msec() >= stayout_hint_until_msec) stayout_hint->hide();
    // #9283: a seat with no battle side (it stayed out) keeps the galaxy's independent orders while the child runs.
    stayout_orders_open = false; stayout_conflict.reset();
    if (galactic_view::stayout_orders_open(frame, sim::SeatId{galaxy->local.seat}, galaxy->local.player)) {
        stayout_orders_open = true; stayout_conflict = frame.conflict;
    }
    service_stayout_proof(frame);
    published_hero_returns = frame.hero_returns;
    const auto& departing = orbit_landing_view.observe(frame, landing_events.events);
    if (departing != departing_transports) {
        departing_transports = departing;
        fleet_layout_dirty = true;
        fleet_popup_publication.reset();
    }
    // #10287: a console reveal change under the pause redraws the publication that is already drawn.
    const bool reveal_redraw = std::exchange(reveal_redraw_pending, false);
    if (!reveal_redraw && (frame.latest == published_snapshot || frame.latest == unchanged_snapshot)) return true;
    seen_session_tick = frame.latest->clock().session_tick;
    // #10260: a paused publication that shows nothing new keeps what is drawn. A story change under the pause (a spawn, a
    // lock) arrives as a changed column and refreshes as usual.
    if (reveal_redraw) { if (published_snapshot && frame.latest->clock().pause_depth != 0) ++paused_refreshes["reveal"]; }
    else if (published_snapshot && frame.latest->clock().pause_depth != 0) {
        // The newest unchanged one shows what is drawn too, and shares more storage with its successors.
        const auto change = galactic_view::paused_publication_change(pause_guard, *frame.latest,
            unchanged_snapshot ? *unchanged_snapshot : *published_snapshot, sim::SeatId{galaxy->local.seat}, frame.session_tick);
        if (change.empty()) {
            unchanged_snapshot = frame.latest;
            ++unchanged_publications;
            return true;
        }
        ++paused_refreshes[std::string(change)];
    }
    unchanged_snapshot.reset();
    // #3931: with the reveal on, every presentation reader gets the omniscient draw view of this publication.
    auto reveal_timer = measure_zoom(FramePhase::reveal_visibility);
    const auto shown = options.galactic_reveal ? galactic_view::reveal_snapshot(frame.latest) : frame.latest;
    if (!fixture_enabled(GalacticHudFixture::Feature::fleet_visibility))
        fleet_visibility = galactic_view::live_fleet_visibility(*shown);
    fleet_visibility_for = shown;
    refresh_transit_visibility(*shown);
    reveal_timer.finish();
    // #8428: one fleet projection per new publication, shared by the live view and the fleet HUD.
    const auto* shared_projection = project_publication_fleets(shown);
    auto live_view_timer = measure_zoom(FramePhase::live_view);
    const galactic_view::FleetMapVisibility map_visibility{fleet_visibility, transit_visibility,
        options.all_ai_capture || options.galactic_reveal, options.galactic_reveal,
        options.campaign == galactic_view::synthetic_campaign};
    auto built = galactic_view::build_live_view(*shown, metadata, galaxy->local.seat, neutral_owner,
        scene_objects, map_visibility, shared_projection);
    live_view_timer.finish();
    if (!built.view) { failure = built.failure; return false; }
    if (options.hud_verify && shared_projection) {
        // Developer verify mode: the map built from the shared projection equals the one projecting by itself.
        ++hud_verify_checks;
        const auto own = galactic_view::build_live_view(*shown, metadata, galaxy->local.seat, neutral_owner,
            scene_objects, map_visibility);
        if (!own.view || own.view->fleets != built.view->fleets) {
            ++hud_verify_mismatches;
            if (hud_verify_detail.empty()) hud_verify_detail = "live view fleets";
        }
    }
    // Rows shared by storage between two publications are equal without a member-wise compare.
    const auto rows_differ = [](const auto& now, const auto& before) {
        return (now.data() != before.data() || now.size() != before.size())
            && !std::equal(now.begin(), now.end(), before.begin(), before.end());
    };
    const bool changed = !displayed_snapshot
        || galaxy->fleets != built.view->fleets
        || rows_differ(shown->planets(), displayed_snapshot->planets())
        || rows_differ(shown->routes(), displayed_snapshot->routes())
        || rows_differ(shown->fleets(), displayed_snapshot->fleets())
        || rows_differ(shown->observations(), displayed_snapshot->observations())
        // A planet that became destroyed swaps its drawn model; the planet rows themselves do not change.
        || galaxy->planets.size() != built.view->planets.size()
        || !std::equal(galaxy->planets.begin(), galaxy->planets.end(), built.view->planets.begin(),
            [](const auto& before, const auto& now) { return before.model == now.model; });
    galaxy = std::move(built.view);
    // WGP-18: a foreign jump is heard once its fleet is drawn travelling (the travelling-fleet visibility predicate).
    if (audio) viewer::galactic::announce_visible_jumps(jump_sound, galaxy->fleets, [&](const std::string_view name) { audio->ui_sound(name); });
    displayed_snapshot = shown;
    published_snapshot = frame.latest;
    ++snapshots_presented;
    paused = shown->clock().pause_depth != 0;
    if (paused) note_paused_step(*frame.latest);
    snapshot_events.assign(shown->events().begin(), shown->events().end());
    // Pause commands nest. Admit one toggle until its accepted state is
    // published or the local seat receives a rejection; display stays factual.
    pause_guard.observe(paused, sim::SeatId{galaxy->local.seat}, snapshot_events, frame.session_tick);
    if (content && options.campaign != galactic_view::synthetic_campaign) {
        for (auto& planet : galaxy->planets) {
            galactic_view::update_affiliation(affiliations[planet.id], galactic_view::affiliation_for_owner(*content, planet.owner));
            planet.colour = affiliations[planet.id].primary;
            if (!planet.owner) planet.owner_faction = affiliations[planet.id].faction;
        }
    }
    // Tick-only publications never recreate GPU geometry or reload models.
    if (changed) {
        if (renderer && !refresh_model_instances()) return false;
        if (renderer && !build_overlay()) return false;
        // Reuse the route adapter's relation seam when live ownership changes.
        if (route_styles) {
            // One id lookup per published view instead of a planet scan per route end (#4313); emplace keeps the first
            // planet of a duplicated id, as the scans did.
            std::unordered_map<galactic_view::ObjectId, std::size_t> planet_slots;
            planet_slots.reserve(galaxy->planets.size());
            for (std::size_t slot = 0; slot < galaxy->planets.size(); ++slot) planet_slots.emplace(galaxy->planets[slot].id, slot);
            const auto observed = local_observation_index();
            for (const auto& route : galaxy->routes) {
                const auto line = route_lines.find(route.id);
                if (line == route_lines.end()) continue;
                const auto from = planet_slots.find(route.from);
                const auto to = planet_slots.find(route.to);
                if (from == planet_slots.end() || to == planet_slots.end()) continue;
                const auto owners = route_owners(galaxy->planets[from->second], galaxy->planets[to->second], &observed);
                if (line->second.set_type(galactic_view::route_type(owners, simplified_faction_colours(),
                    route_styles->good_faction, route_styles->evil_faction)) && line->second.zoom() == 1.0F) {
                    // A recreated relation invalidates its focused zoom material/spark state.
                    static_cast<void>(line->second.set_zoom(0.0F));
                    static_cast<void>(line->second.set_zoom(1.0F));
                }
            }
        }
        if (renderer) submit();
    }
    // #10790: an interactive frame ends in apply_camera(), which updates the HUD from this publication with this frame's
    // camera. Updating it here as well did the whole HUD twice (every planet label twice while the camera moved).
    if (!hud_follows) update_hud();
    return true;
}

galactic_view::OrbitCamera& GalacticMode::State::seat_camera() {
    return cameras.try_emplace(galaxy->local.seat, overview).first->second;
}

bool GalacticMode::State::planet_discovered(const galactic_view::ObjectId id) const {
    return planet_discovered_in(displayed_snapshot, id);
}

bool GalacticMode::State::planet_discovered_in(const std::shared_ptr<const sim::galactic::GalacticSnapshot>& source,
    const galactic_view::ObjectId id) const {
    const auto fact = hud_facts.find(id);
    const bool synthetic = options.campaign == galactic_view::synthetic_campaign;
    const auto observed = source ? galactic_view::observer_discovery(*source, galaxy->local.player, id) : std::nullopt;
    return observed.value_or(fact == hud_facts.end() ? synthetic : fact->second.discovered);
}

std::vector<galactic_view::InputPlanet> GalacticMode::State::input_planets() const {
    std::vector<galactic_view::InputPlanet> result;
    if (!galaxy) return result;
    for (const auto& planet : galaxy->planets) {
        // Ignore scene-only art; discovery comes from the local faction's observer.
        if (std::find(scene_objects.begin(), scene_objects.end(), planet.id) != scene_objects.end()) continue;
        // Named campaigns require published discovery. The explicit synthetic
        // harness retains its fixture discovery when no observer is installed.
        // Command gating: discovery comes from the truth publication, never the #3931 reveal view.
        auto allegiance = planet.owner.value_or(0);
        if (displayed_snapshot && displayed_snapshot->control()) {
            const auto& control = displayed_snapshot->control()->state;
            const auto current = std::find_if(control.begin(), control.end(),
                [&](const auto& row) { return row.planet == planet.id; });
            if (current != control.end()) allegiance = current->current_player; // WGUI-75: current allegiance.
        }
        result.push_back({planet.id, planet.position, allegiance, planet_discovered_in(published_snapshot, planet.id)});
    }
    return result;
}

std::vector<galactic_view::InputPlanet> GalacticMode::State::selection_planets() const {
    auto result = input_planets();
    if (!options.galactic_reveal) return result;
    for (auto& planet : result) {
        const auto fact = hud_facts.find(planet.id);
        if (fact != hud_facts.end() && fact->second.discovered) planet.discovered = true;
    }
    return result;
}

void GalacticMode::State::apply_selection(const galactic_view::SelectionEffects& effects) {
    if (effects.tutorial) ++tutorial_notifications; // Tutorial callback producer seam.
    const auto target = std::find_if(galaxy->planets.begin(), galaxy->planets.end(),
        [&](const auto& p) { return p.id == effects.target; });
    if (effects.position && target != galaxy->planets.end()) seat_flight().position(target->position);
    // WST-38: the original raises STORY_SELECT_PLANET on every selection of a planet, the same one again and an
    // undiscovered one included, before anything else about it.
    // #10794: in multiplayer a planet only the cheat reveal lets this player select sends nothing into the campaign.
    if (effects.tutorial && target != galaxy->planets.end() && game
        && (!options.galactic_reveal || !options.lan_match || planet_discovered_in(published_snapshot, target->id))
        && game->story_listens_for_click(sim::galactic::story::select_planet_click))
        submit_gui_click(std::string(sim::galactic::story::select_planet_click) + std::to_string(target->id));
    if (effects.changed) {
        selected_planet = map_input.selected;
        ++selection_invalidations; // WGUI-48: invalidate display/build choices before refresh.
        selected_hud = {};
        selected_hud.space_tab = production_tabs.space(); // the panel the player last chose, also after a cleared selection (#6937)
        if (effects.sound && audio) audio->ui_sound(galactic_view::planet_select_cue); // #5503
        update_hud(); // Name/cursor producers remain the HUD presentation seam.
    }
    if (target == galaxy->planets.end()) return;
    const auto model = planet_models.find(target->id);
    const bool renderable = model != planet_models.end() && model->second.has_value();
    if (effects.refocus) static_cast<void>(seat_flight().refocus(*target, renderable));
    if (effects.zoom) {
        if (effects.toggle_zoom) static_cast<void>(seat_flight().toggle(*target, renderable));
        else static_cast<void>(seat_flight().zoom_in(*target, renderable));
    }
    if (effects.refocus || effects.zoom) apply_camera(); // GHUDL-11: refresh even when selection is unchanged.
}

galactic_view::PlanetCamera& GalacticMode::State::seat_flight() {
    return flights.try_emplace(galaxy->local.seat, camera_constants).first->second;
}

std::pair<Vector3, Vector3> GalacticMode::State::pointer_ray(const float x, const float y) const {
    const Vector3 eye(camera.eye[0], camera.eye[1], camera.eye[2]);
    const Vector3 target(camera.target[0], camera.target[1], camera.target[2]);
    const Vector3 forward = (target - eye).normalized();
    const Vector3 right = forward.cross(Vector3(0, 1, 0)).normalized();
    const Vector3 up = right.cross(forward);
    const float tangent = std::tan(camera.vertical_fov_degrees * std::numbers::pi_v<float> / 360.0F);
    const Vector3 ray = (forward + right * ((x - static_cast<float>(camera.width) * 0.5F)
        * 2.0F * tangent / static_cast<float>(camera.height)) - up * ((y - static_cast<float>(camera.height) * 0.5F)
        * 2.0F * tangent / static_cast<float>(camera.height))).normalized();
    return {eye, ray};
}

const galactic_view::PlanetView* GalacticMode::State::picked_planet(const float x, const float y, const bool through_panel) const {
    if (!through_panel && hud && pointer_over_panel(*hud, Vector2(x, y))) return nullptr;
    // Project picking: project planet centres through the current camera; the
    // HUD's discovery/selection gates will replace this synthetic-world seam.
    const Vector3 eye(camera.eye[0], camera.eye[1], camera.eye[2]);
    const Vector3 target(camera.target[0], camera.target[1], camera.target[2]);
    const Vector3 forward = (target - eye).normalized();
    const Vector3 right = forward.cross(Vector3(0, 1, 0)).normalized();
    const Vector3 up = right.cross(forward);
    const float tangent = std::tan(camera.vertical_fov_degrees * std::numbers::pi_v<float> / 360.0F);
    const Vector3 ray = pointer_ray(x, y).second;
    const galactic_view::PlanetView* best = nullptr;
    float nearest = 24.0F * 24.0F;
    float nearest_ray = std::numeric_limits<float>::max();
    for (const auto& planet : galaxy->planets) {
        if (planet_layer(planet.id) != 0) continue;
        const auto point = galactic_view::render_point(planet.position);
        const Vector3 offset = Vector3(point[0], point[1], point[2]) - eye;
        const float depth = offset.dot(forward);
        if (depth <= camera.near_plane) continue;
        if (content && content->art.contains(planet.id)) {
            const float radius = content->art.at(planet.id).pick_radius;
            if (radius <= 0.0F) continue;
            const float along = offset.dot(ray);
            const float discriminant = radius * radius - (offset.length_squared() - along * along);
            if (discriminant < 0.0F) continue;
            const float hit = along - std::sqrt(discriminant);
            if (hit >= camera.near_plane && hit < nearest_ray) { nearest_ray = hit; best = &planet; }
            continue;
        }
        const float scale = static_cast<float>(camera.height) / (2.0F * depth * tangent);
        const float dx = static_cast<float>(camera.width) * 0.5F + offset.dot(right) * scale - x;
        const float dy = static_cast<float>(camera.height) * 0.5F - offset.dot(up) * scale - y;
        if (dx * dx + dy * dy < nearest) { nearest = dx * dx + dy * dy; best = &planet; }
    }
    return best;
}

bool GalacticMode::State::merge_home_fleets(const std::uint32_t planet) {
    if (!game || !galaxy || tactical || !displayed_snapshot || battle_load_holds_orders()) return false;
    auto orders = galactic_view::home_fleet_merges(*displayed_snapshot, galaxy->local.player, planet);
    for (auto& order : orders) game->submit(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat}, std::move(order), {}});
    return !orders.empty();
}

void GalacticMode::State::apply_camera() {
    const auto measured = measure_frame(FramePhase::camera);
    // #9053: during a window drag the camera and the layer SubViewports keep their size; they take the settled one.
    if (interactive && !root_resize_settling()) {
        const Vector2 size = host->get_viewport()->get_visible_rect().size;
        if (size.x >= 1.0F && size.y >= 1.0F) {
            camera.width = static_cast<std::uint32_t>(size.x);
            camera.height = static_cast<std::uint32_t>(size.y);
        }
    }
    // #4440: one authored zoom cue per accepted planet zoom flight, in either direction, whichever input started it
    // (wheel, command-bar zoom button, toggle, key): the flight counter keeps them from double-dispatching.
    if (const auto flights = seat_flight().zoom_flights(); flights != cued_zoom_flights) {
        cued_zoom_flights = flights;
        if (audio) audio->ui_sound(galactic_view::planet_zoom_cue);
        // WGM-217: zooming into a planet merges the local fleets of its first orbit slot, whichever input started the zoom.
        if (seat_flight().state() == galactic_view::CameraState::inward)
            static_cast<void>(merge_home_fleets(seat_flight().planet()));
    }
    seat_camera() = seat_flight().pose();
    if (tour && tour_allowed()) seat_camera() = tour_camera(); // #6291: the galactic tour owns the camera while it plays (the flight is untouched)
    camera = galactic_view::fixed_camera(seat_camera(), camera.width, camera.height,
        galactic_view::galactic_vertical_fov(camera.width, camera.height));
    if (galactic_view::change_camera(cached_camera, camera)) {
        scene_refresh.invalidate_all();
        apply_distance_fade(); // WGP-02b: the fade follows the eye.
    }
    const Vector2i viewport_size(static_cast<int32_t>(camera.width), static_cast<int32_t>(camera.height));
    // The stretched container owns its child's render resolution (#2153).
    galaxy_container->set_size(Vector2(viewport_size));
    // #9053: a layer takes a new size one at a time (LayerResizeStagger), at any aspect: a layer that waits draws with a
    // covering camera (stale_layer_vertical_fov), so it never leaves an uncovered edge.
    std::array<std::array<std::uint32_t, 2>, 4> own_sizes{};
    for (std::size_t index = 0; index < scenes.size(); ++index) {
        const Vector2i own = scenes[index].viewport->get_size();
        own_sizes[index] = {static_cast<std::uint32_t>(own.x), static_cast<std::uint32_t>(own.y)};
    }
    for (std::size_t index = 0; index < scenes.size(); ++index) {
        Layer& layer = scenes[index];
        if (layer.viewport->get_size() != viewport_size && layer_resize.take(frames)) {
            layer.viewport->set_size(viewport_size);
            scene_refresh.invalidate(index); // its cached picture and the ones drawn over it come from the new target
        }
    }
    // Until a layer has the size it renders with a covering camera of its own size and its picture is scaled up to where the
    // common camera puts the same points (stale_layer_scale, overflow cropped), so the layers, the HUD and picking agree on every frame. A layer's
    // picture is drawn inside the viewport of the next layer of the chain (1, 2, 3, then 0, which is on the window):
    // it is scaled by its own factor over that layer's, as the next layer's picture is scaled in turn.
    constexpr std::array<std::size_t, 4> next_layer{0, 2, 3, 0}; // chain 1 -> 2 -> 3 -> 0; [0] is on the window
    for (std::size_t index = 0; index < scenes.size(); ++index) {
        const Vector2i own = scenes[index].viewport->get_size();
        own_sizes[index] = {static_cast<std::uint32_t>(own.x), static_cast<std::uint32_t>(own.y)};
    }
    const auto picture_scales = galactic_view::layer_picture_scales(own_sizes, camera.width, camera.height);
    for (std::size_t index = 0; index < scenes.size(); ++index) {
        Layer& layer = scenes[index];
        const Vector2i own = layer.viewport->get_size();
        FixedCamera layer_camera = camera;
        if (own != viewport_size) {
            layer_camera = galactic_view::fixed_camera(seat_camera(), static_cast<std::uint32_t>(own.x),
                static_cast<std::uint32_t>(own.y), galactic_view::stale_layer_vertical_fov(
                    static_cast<std::uint32_t>(own.x), static_cast<std::uint32_t>(own.y), camera.width, camera.height));
        }
        // The picture is drawn into the viewport of the layer above it, or into the window (layer 0).
        const Vector2 canvas = index == 0 ? Vector2(static_cast<float>(camera.width), static_cast<float>(camera.height))
                                          : Vector2(scenes[next_layer[index]].viewport->get_size());
        const Vector2 scale(picture_scales[index][0], picture_scales[index][1]);
        layer.image->set_size(canvas * scale);
        layer.image->set_position(canvas * (Vector2(1.0F, 1.0F) - scale) * 0.5F);
        // The earlier pictures kept beside it are drawn only when every layer has one size (apply_layer_bypass).
        for (auto* picture : layer.bypass_images) if (picture) picture->set_size(Vector2(own));
        if (index != 0) {
            // WGP-01a: the nonworld layers use a different depth interval.
            layer_camera.near_plane = 10.0F;
            layer_camera.far_plane = 100000.0F;
        }
        // set_camera turns every billboard. Pose changes turn their own pieces
        // and submit still handles new instances, placement and light changes.
        if (galactic_view::change_camera(layer.applied_camera, layer_camera))
            (index == 0 ? *renderer : *layer.renderer).set_camera(layer_camera);
    }
    capture_renderer->set_camera(camera);
    update_hud();
    const auto light = seat_flight().lighting();
    if (applied_light == light) return;
    scene_refresh.invalidate_all();
    const FramePhaseMeasure lighting_timer(options.zoom_timing ? &frame_phase_costs[static_cast<std::size_t>(FramePhase::lighting)] : nullptr);
    auto environment = galactic_view::galaxy_lighting(light.angles);
    environment.lights[0].color.a = light.level;
    GodotRenderer::LightingState lighting_state;
    lighting_state.sph = lighting::source_to_render(lighting::sph_light_all(environment)).rgb;
    lighting_state.sph_fill = lighting::source_to_render(lighting::sph_light_fill(environment)).rgb;
    lighting_state.ambient = {environment.ambient.r * environment.ambient.a, environment.ambient.g * environment.ambient.a, environment.ambient.b * environment.ambient.a};
    lighting_state.sun_diffuse = lighting::sun_diffuse(environment);
    const auto sun = lighting::source_to_render(environment.lights[0].direction);
    lighting_state.toward_light = {-sun.x, -sun.y, -sun.z};
    lighting_state.specular = {0.0F, 0.0F, 0.0F};
    renderer->set_lighting(lighting_state);
    for (std::size_t index = 1; index < scenes.size(); ++index) scenes[index].renderer->set_lighting(lighting_state);
    const auto direction = galactic_view::render_point(galactic_view::source_light_direction(light.angles));
    for (const auto& model : models) {
        GodotRenderer& target = model.layer == 0 ? *renderer : *scenes[model.layer].renderer;
        for (const auto& surface : model.surfaces) {
            if (surface.status != "drawn" || !surface.effect_light) continue;
            const auto directed = target.set_material_vector3(surface.asset, "eawr_effect_light_direction", direction);
            const auto diffuse = target.set_material_vector3(surface.asset, "eawr_effect_diffuse",
                {light.level, light.level, light.level});
            if (!directed || !diffuse) failure = "the galactic planet light could not be updated";
        }
        // a mode-6 glow bone is shifted toward the same light 0 the planet is lit by (render space, toward the light).
        for (const auto& surface : model.surfaces)
            if (surface.status == "drawn" && surface.sunlight_glow) target.set_billboard_light(surface.asset, lighting_state.toward_light);
    }
    applied_light = light;
}

std::optional<std::array<float, 12>> GalacticMode::State::zoom_pose(const bool authored) {
    const auto model = planet_models.find(options.zoom_probe_planet);
    if (model == planet_models.end() || !model->second) return std::nullopt;
    const bool has_planet_surface = std::any_of(models[*model->second].surfaces.begin(),
        models[*model->second].surfaces.end(), [](const auto& surface) {
            return surface.status == "drawn" && surface.route == "planet";
        });
    for (const auto& surface : models[*model->second].surfaces) {
        // Prefer the physical planet, never its leading additive glow. Models
        // without Planet.fx (asteroids / black hole) use their own surface.
        if (surface.status != "drawn" || (has_planet_surface && surface.route != "planet")
            || (surface.alternate >= 0 && surface.alternate != active_planet_alternate)) continue;
        if (authored) {
            const auto& player = models[*model->second].authored_idle_probe;
            if (!player) return std::nullopt;
            auto pose = player->sample({static_cast<float>(animation_time), animation::PlaybackMode::loop, 0.0F});
            if (!pose || surface.bone < 0 || static_cast<std::size_t>(surface.bone) >= pose.value().bones.size())
                return std::nullopt;
            const auto matrix = animation::Player::multiply(
                animation::Player::asset_to_render_transform(pose.value().bones[surface.bone].skin_asset), surface.spin_reference);
            return std::array<float, 12>{matrix[0], matrix[1], matrix[2], matrix[4], matrix[5], matrix[6],
                matrix[8], matrix[9], matrix[10], matrix[12], matrix[13], matrix[14]};
        }
        for (const auto& instance : scenes[0].instances) {
            if (instance.asset_id != surface.asset || instance_planets.at(instance.entity_id) != options.zoom_probe_planet) continue;
            // #10790: the probed surface may be hidden; give it this frame's sample before reading it.
            if (hidden_pieces.contains(instance.entity_id)
                && !pose_from_sample(options.zoom_probe_planet, instance.entity_id, instance.asset_id)) return std::nullopt;
            const auto evidence = renderer->bone_evidence(instance.entity_id, surface.bone);
            if (!evidence) return std::nullopt;
            // Compare actual rendered spin relative to each authored first
            // pose, preserving compensated mesh-local bases (e.g. Ryloth).
            animation::Matrix skin = animation::Player::identity_matrix();
            for (std::size_t column = 0; column < 4; ++column)
                for (std::size_t row = 0; row < 3; ++row)
                    skin[column * 4 + row] = (*evidence)[column * 3 + row];
            const auto matrix = animation::Player::multiply(skin, surface.spin_reference);
            return std::array<float, 12>{matrix[0], matrix[1], matrix[2], matrix[4], matrix[5], matrix[6],
                matrix[8], matrix[9], matrix[10], matrix[12], matrix[13], matrix[14]};
        }
    }
    return std::nullopt;
}

void GalacticMode::State::submit() {
    const auto measured = measure_frame(FramePhase::submit);
    // WGUI-60/62: the camera switches its target between ALT0 and ALT1.
    // WGUI-05: an undiscovered planet shows its ALT2 surfaces (the authored grid
    // shell) whatever the camera does. Untagged surfaces always draw.
    active_planet_alternate = seat_flight().alternate_model() ? 1 : 0;
    for (std::size_t index = 0; index < scenes.size(); ++index) {
        GodotRenderer& target = index == 0 ? *renderer : *scenes[index].renderer;
        // WGP-04 / WGUI-60/62: alternates share the planet's animation clock.
        // Keep their live skeletons through zoom; visibility changes must not
        // introduce a newly created skeleton's rest pose (#2205).
        const auto before = target.submit_work();
        target.submit(std::make_shared<const sim::RenderSnapshot>(galaxy->tick, scenes[index].instances));
        const auto after = target.submit_work();
        if (before.orders_built != after.orders_built || before.transforms_sent != after.transforms_sent)
            scene_refresh.invalidate(index);
        // Only reuse the surface pass with immutable observer data. Without
        // it, discovery can fall back to mutable HUD facts. The renderer and
        // its pending pose/batch changes still run on every submission.
        auto& applied = scenes[index].applied_surfaces;
        const galactic_view::SurfaceSelection selection{snapshots_presented, after.orders_built,
            after.transforms_sent, seat_flight().planet(), active_planet_alternate};
        const bool observed = displayed_snapshot && displayed_snapshot->observer() && before.submits != after.submits;
        if (observed && applied == selection) {
            target.flush_instance_changes();
            continue;
        }
        applied.reset();
        scenes[index].submitted_instances = 0;
        std::unordered_set<sim::AssetId> visible_timed_assets;
        const FramePhaseMeasure visibility_timer(options.zoom_timing ? &frame_phase_costs[static_cast<std::size_t>(FramePhase::visibility)] : nullptr);
        for (const auto& instance : scenes[index].instances) {
            const auto object = instance_planets.at(instance.entity_id);
            const bool planet = galaxy_planet_ids.contains(object);
            galactic_view::PlanetShellInput art;
            art.galaxy_planet = planet;
            if (planet) {
                art.scene_art = std::find(scene_objects.begin(), scene_objects.end(), object) != scene_objects.end();
                art.discovered = art.scene_art || planet_discovered(object);
                art.has_shell = shell_planets.contains(object);
                art.world_layer = index == 0;
                art.camera_target = object == seat_flight().planet();
                art.camera_alternate = active_planet_alternate;
            }
            const int desired = galactic_view::planet_alternate(art);
            const int authored = asset_alternates.at(instance.asset_id);
            const bool visible = galactic_view::surface_drawn(authored, desired);
            if (visible && scenes[index].timed_assets.contains(instance.asset_id))
                visible_timed_assets.insert(instance.asset_id);
            if (index != 0) {
                auto [entry, inserted] = scenes[index].applied_visibility.try_emplace(instance.entity_id, visible);
                if (inserted || entry->second != visible) scene_refresh.invalidate(index);
                entry->second = visible;
            }
            target.set_instance_visible(instance.entity_id, visible);
            if (!visible) hidden_pieces.insert(instance.entity_id);
            else if (hidden_pieces.erase(instance.entity_id) != 0
                && !pose_from_sample(object, instance.entity_id, instance.asset_id)) return;
            if (visible) ++scenes[index].submitted_instances;
        }
        for (const auto asset : visible_timed_assets) {
            if (scenes[index].visible_timed_assets.contains(asset)) continue;
            auto clock = target.set_material_scalar(asset, "eawr_effect_time", static_cast<float>(animation_time));
            if (!clock) { failure = core::format_diagnostic(clock.error()); return; }
            scene_refresh.invalidate(index);
        }
        scenes[index].visible_timed_assets = std::move(visible_timed_assets);
        if (observed) applied = selection;
        target.flush_instance_changes();
    }
}

// The #3270/#3272 GPU case's hook: the window resizes once during the campaign loading screen, so a
// capture run neither pins its viewport nor expects the capture identity's size.
[[nodiscard]] static bool resize_hook_requested() {
    const PackedStringArray arguments = OS::get_singleton()->get_cmdline_user_args();
    for (int64_t index = 0; index < arguments.size(); ++index)
        if (arguments[index] == String("--eawr-resize-in-loading")) return true;
    return false;
}

bool GalacticMode::requested() {
    const PackedStringArray arguments = OS::get_singleton()->get_cmdline_user_args();
    for (int64_t index = 0; index < arguments.size(); ++index) {
        const auto argument = utf8(arguments[index]);
        if (argument == "--eawr-galactic" || argument == "--eawr-galactic-restore") return true;
    }
    return false;
}

GalacticMode::Options GalacticMode::from_command_line() {
    Options options;
    const PackedStringArray arguments = viewer_profile_arguments();
    for (int64_t index = 0; index + 1 < arguments.size(); ++index) {
        const std::string argument = utf8(arguments[index]);
        const std::string value = utf8(arguments[index + 1]);
        bool consumed = true;
        if (argument == "--eawr-galactic") options.campaign = value;
        else if (argument == "--eawr-galactic-auto-resolve") {
            options.auto_resolve_explicit = true;
            options.modern_auto_resolve = value == "modern";
            if (!options.modern_auto_resolve && value != "original") options.proof_options_invalid = true;
        }
        else if (argument == "--eawr-game-root") options.game_root = ViewerPath{value}.native();
        else if (argument == "--eawr-mod-root") options.mod_root = ViewerPath{value}.native();
        else if (argument == "--eawr-report") options.report_path = ViewerPath{value}.native();
        else if (argument == "--eawr-capture") options.capture_path = ViewerPath{value}.native();
        else if (argument == "--eawr-galactic-zoom-timing") options.zoom_timing = value == "yes";
        else if (argument == "--eawr-galactic-layer-bypass") options.layer_bypass = value != "no";
        else if (argument == "--eawr-galactic-advanced-map") options.advanced_map = value == "yes";
        else if (argument == "--eawr-galactic-dismiss-story") options.dismiss_story = value == "yes";
        else if (argument == "--eawr-galactic-focus" || argument == "--eawr-galactic-center" || argument == "--eawr-galactic-flight-ms"
            || argument == "--eawr-galactic-zoom-probe") {
            std::uint32_t parsed_value{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), parsed_value);
            if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) {
                if (argument == "--eawr-galactic-focus") options.focus_planet = parsed_value;
                else if (argument == "--eawr-galactic-center") options.center_planet = parsed_value;
                else if (argument == "--eawr-galactic-zoom-probe") options.zoom_probe_planet = parsed_value;
                else options.flight_milliseconds = parsed_value;
            } else options.camera_options_invalid = true;
        }
        else if (argument == "--eawr-galactic-seed") {
            std::uint64_t seed{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), seed);
            options.proof_options_invalid |= parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size();
            options.capture_seed = seed;
        }
        else if (argument == "--eawr-galactic-ai") {
            galactic_view::NativeAiFlag flag{options.native_ai, options.native_ai_invalid};
            galactic_view::apply_native_ai_flag(flag, value);
            options.native_ai = flag.enabled;
            options.native_ai_invalid = flag.invalid;
        }
        else if (argument == "--eawr-gc-model-cache-budget") {
            options.model_cache_budget_off = value == "off";
            options.model_cache_budget_invalid |= value != "on" && value != "off";
        }
        else if (argument == "--eawr-gc-prep-trim") {
            options.gc_prep_trim_off = value == "off";
            options.gc_prep_trim_invalid |= value != "on" && value != "off";
        }
        else if (argument == "--eawr-galactic-reveal") {
            options.galactic_reveal = value == "on";
            options.galactic_reveal_invalid |= value != "on" && value != "off";
        }
        else if (argument == "--eawr-galactic-all-ai") {
            options.all_ai_capture = value == "yes";
            options.proof_options_invalid |= value != "yes";
        }
        else if (argument == "--eawr-galactic-space-proof") options.space_cycle_proof = value;
        else if (argument == "--eawr-galactic-battle-ready-delay-ms") {
            std::uint32_t delay{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), delay);
            if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && delay <= 600000U) options.battle_ready_delay_ms = delay;
        }
        else if (argument == "--eawr-galactic-arrival-proof") options.arrival_proof = value;
        else if (argument == "--eawr-galactic-restore") options.restore_save = Options::RestoreSave{{}, value};
        else if (argument == "--eawr-galactic-save-dir" || argument == "--eawr-save-dir") options.save_directory = ViewerPath{value}.native();
        else if (argument == "--eawr-galactic-battle") {
            options.synthetic_battle = value == "synthetic";
            options.battle_invalid = options.battle_invalid || !options.synthetic_battle;
        } else if (argument == "--eawr-galactic-battle-frames") {
            std::uint64_t frames{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), frames);
            options.battle_invalid = options.battle_invalid || parsed.ec != std::errc{}
                || parsed.ptr != value.data() + value.size() || frames == 0 || frames > 3600;
            options.battle_frames = frames;
        } else if (argument == "--eawr-galactic-battle-cycles") {
            std::uint32_t cycles{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), cycles);
            options.battle_invalid = options.battle_invalid || parsed.ec != std::errc{}
                || parsed.ptr != value.data() + value.size() || cycles == 0 || cycles > 8;
            options.battle_cycles = cycles;
        }
        else if (argument == "--eawr-galactic-paused") options.paused = value == "yes";
        else if (argument == "--eawr-galactic-hud-verify") options.hud_verify = value == "yes";
        else if (argument == "--eawr-galactic-coop-preview") options.coop_preview = value == "yes";
        else if (argument == "--eawr-galactic-hud-fixture") options.hud_fixture = value;
        else if (argument == "--eawr-galactic-queue") options.queue_type = value;
        else if (argument == "--eawr-galactic-queue-planet") {
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), options.queue_planet);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || options.queue_planet == 0)
                options.camera_options_invalid = true;
        }
        else if (argument == "--eawr-galactic-red-green") options.red_green_routes = value == "yes";
        else if (argument == "--eawr-galactic-filters") {
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), options.map_filters);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || options.map_filters > 7) options.camera_options_invalid = true;
        }
        else if (argument == "--eawr-galactic-ticks") {
            const std::string& text = value;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), options.simulation_ticks);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()
                || options.simulation_ticks == 0) options.camera_options_invalid = true;
        }
        else if (argument == "--eawr-galactic-seat") {
            std::uint32_t seat{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), seat);
            options.seat_invalid = parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || seat == 0;
            options.seat = options.seat_invalid ? 0 : seat;
        } else consumed = false;
        if (consumed) ++index;
    }
    // --eawr-no-fog is a bare flag, so it is read outside the name/value pair loop above.
    options.no_fog = viewer::no_fog_requested(viewer_profile_options().arguments);
    if (options.no_fog) options.galactic_reveal = true;
    if (!options.all_ai_capture && options.simulation_ticks > 3600) options.camera_options_invalid = true;
    options.hud_provider = make_capture_hud_fixture(options);
    return options;
}

GalacticMode::GalacticMode(Options options) : state_(std::make_unique<State>(std::move(options))) {}
GalacticMode::~GalacticMode() = default;
GalacticMode::GalacticMode(GalacticMode&&) noexcept = default;
GalacticMode& GalacticMode::operator=(GalacticMode&&) noexcept = default;

bool GalacticMode::ready(Node3D& host) {
    State& state = *state_;
    state.host = &host;
    state.interactive = state.options.capture_path.empty();
    const auto fail = [&]() {
        state.status = "failed";
        state.completed = true;
        state.overlay.release();
        static_cast<void>(state.write_report());
        UtilityFunctions::printerr(viewer_log_text("EAWR galactic mode: " + state.failure));
        return false;
    };
    // Both ordinary galaxies and synthetic handoffs start a galaxy session.
    // Let start_game submit the requested pause before displaying its publication;
    // pre-setting paused would make the toggle guard suppress that command.
    state.paused = false;
    // Menu starts include demo teardown; direct single-player scenes start here and replace a failed direct load.
    core::gc_load::trace.begin(state.options.lan_start ? "mp_unanchored" : "sp",
        !state.options.lan_start && !core::gc_load::trace.kind_is("sp_start"));
    core::gc_load::trace.mark("scene_ready_begin");
    // Census runs log the process private bytes and the model cache at the end of every phase.
    const auto timed = [&state](const std::string_view name, auto&& step) {
        bool ok{};
        {
            const core::gc_load::Scope scope(name);
            ok = step();
        }
        if (MemoryAttribution::enabled()) {
            const std::string label = std::string(name) + ".end";
            const auto stats = state.filesystem ? scene::VfsAssetCache(*state.filesystem).model_stats()
                : scene::VfsAssetCache::ModelStats{};
            MemoryAttribution::load_mark(label.c_str(), stats.cache_retained_bytes, stats.capacity.total_bytes());
        }
        return ok;
    };
    if (!state.resolve_restore_save() || !timed("gc.mount", [&] { return state.mount(); })
        || !timed("gc.build_view", [&] { return state.build_view(); })
        || !timed("gc.camera_constants", [&] { return state.load_camera_constants(); })) return fail();
    if (state.restore_campaign) {
        // The save's seat must still command the faction it was saved by (mods may rename either).
        const auto& expected = state.restore_campaign->faction;
        const auto& local = state.galaxy->local.faction;
        if (!std::equal(local.begin(), local.end(), expected.begin(), expected.end(), [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); })) {
            state.failure = "EAWR-SAVE-0105: the saved seat commands " + local + " in the loaded data, not " + expected;
            return fail();
        }
    }

    const Vector2 viewport = host.get_viewport()->get_visible_rect().size;
    if (viewport.x >= 1.0F && viewport.y >= 1.0F) {
        state.camera.width = static_cast<std::uint32_t>(viewport.x);
        state.camera.height = static_cast<std::uint32_t>(viewport.y);
    }
    // A capture reads the viewport back at the requested size; an interactive
    // run follows its window.
    // --eawr-resize-in-loading (the #3270/#3272 GPU case) keeps the window free so the resize reaches the battle.
    const bool follows_window = resize_hook_requested();
    if (!state.interactive && !follows_window)
        pin_capture_viewport(*host.get_window(), state.camera.width, state.camera.height);
    // WGP-41/42: authored overview pitch/pullback, positioned at the local
    // faction's first Home_Location object, revealed by campaign observer startup.
    if (state.content && state.options.campaign != galactic_view::synthetic_campaign) {
        if (const auto* home = galactic_view::initial_home(*state.content, state.galaxy->local.player)) {
            const auto drawable = std::find_if(state.galaxy->planets.begin(), state.galaxy->planets.end(),
                [&](const auto& planet) { return planet.id == home->id; });
            if (drawable != state.galaxy->planets.end()) state.seat_flight().position(drawable->position);
            state.selected_planet = home->id;
        }
    }
    if (state.options.all_ai_capture || state.fixture_enabled(GalacticHudFixture::Feature::corruption_overview)) {
        // Capture the playable galaxy rather than only the authored starting home.
        auto camera_metadata = state.metadata;
        std::erase_if(camera_metadata.planets, [&](const auto& planet) {
            return std::find(state.scene_objects.begin(), state.scene_objects.end(), planet.id) != state.scene_objects.end();
        });
        camera_metadata.fleets.clear();
        const auto camera_view = galactic_view::build_view(camera_metadata, state.galaxy->local.seat);
        if (!camera_view.view) { state.failure = camera_view.failure; return fail(); }
        const auto fitted = galactic_view::overview_camera(*camera_view.view,
            static_cast<float>(state.camera.width) / static_cast<float>(state.camera.height),
            galactic_view::galactic_vertical_fov(state.camera.width, state.camera.height));
        state.camera_constants.initial_pullback = fitted.distance;
        state.camera_constants.initial_pitch = -fitted.pitch_degrees;
        state.seat_flight() = galactic_view::PlanetCamera(state.camera_constants);
        state.seat_flight().position(fitted.target);
    }
    if ((!state.options.capture_path.empty() || !state.options.report_path.empty()) && state.options.center_planet != 0) {
        const auto center = std::find_if(state.galaxy->planets.begin(), state.galaxy->planets.end(),
            [&](const auto& planet) { return planet.id == state.options.center_planet; });
        if (center == state.galaxy->planets.end()) {
            state.failure = "the requested overview center planet does not exist";
            return fail();
        }
        state.seat_flight().position(center->position);
    }
    state.overview = state.seat_flight().pose();
    // ADR-019: independent worlds let the galaxy retain all its scene resources
    // while tactical cameras, lights and environment own the main viewport.
    state.galaxy_container = memnew(SubViewportContainer);
    host.add_child(state.galaxy_container);
    state.galaxy_container->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    state.galaxy_container->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    state.galaxy_container->set_stretch(true);
    state.galaxy_viewport = memnew(SubViewport);
    state.galaxy_container->add_child(state.galaxy_viewport);
    state.galaxy_container->set_size(Vector2(static_cast<float>(state.camera.width), static_cast<float>(state.camera.height)));
    state.galaxy_viewport->set_world_3d(Ref<World3D>(memnew(World3D)));
    state.galaxy_viewport->set_update_mode(SubViewport::UPDATE_ALWAYS);
    show_picture(*state.galaxy_viewport, *state.galaxy_container, *state.galaxy_viewport);
    // The galaxy view only composites the 3D layers (build_scenes) and draws no 3D of its own, so it takes no render
    // profile: MSAA / SMAA / supersampling there would only allocate targets and share the layers' VRAM allowance.
    state.galaxy_host = memnew(Node3D);
    state.galaxy_viewport->add_child(state.galaxy_host);
    // Solo preparation just walked the entire catalog. Keep the mounted XML
    // and the finished tables, but release the duplicate merged objects before
    // uploading the galaxy and restoring a checkpoint. Later lookups refill on demand.
    if (state.campaign_root && state.marker_catalog) {
        const core::gc_load::Scope trim("gc.release_resolved_objects");
        state.marker_catalog->release_resolved_objects();
    }
    // Preparation has copied its simulation inputs: bound the model LRU now instead of after the
    // upload phase, which decodes through assets::load_model and never touches the cache. start_game
    // sets the same budget again and flips the gameplay phase (the zero-gameplay-decode gate).
    if (state.filesystem) {
        scene::VfsAssetCache cache(*state.filesystem);
        const auto before = cache.model_stats();
        MemoryAttribution::load_mark("gc.prep_trim.pre", before.cache_retained_bytes, before.capacity.total_bytes());
        if (!state.options.gc_prep_trim_off) cache.set_model_cache_budget(scene::default_model_cache_budget_bytes);
        const auto after = cache.model_stats();
        MemoryAttribution::load_mark("gc.prep_trim.post", after.cache_retained_bytes, after.capacity.total_bytes());
        state.prep_trim = {true, after.cache_budget_bytes == scene::default_model_cache_budget_bytes && !state.options.gc_prep_trim_off, false, before.cache_retained_bytes,
            after.cache_retained_bytes, after.unique_loads, 0};
    }
    if (!timed("gc.build_scenes", [&] { return state.build_scenes(); })) return fail();
    // The upload and HUD use the copied layout and tick-zero view. Keep the owner local:
    // HUD construction and advance_animation must not read events or install story controls
    // until the view is complete. A failed upload destroys and joins this session here.
    State::Opening opening;
    const bool solo_opening = state.interactive && state.campaign_root && !state.options.lan_start && !state.options.lan_match
        && !state.options.restore_save && !state.options.synthetic_battle && !state.options.paused
        && !state.options.hud_provider && state.options.queue_type.empty() && !state.options.all_ai_capture
        && state.options.space_cycle_proof.empty();
    if (solo_opening && !timed("gc.start_game", [&] { return state.start_game({}, &opening); })) return fail();
    if (!timed("gc.upload_models", [&] { return state.upload_models(); })
        || !timed("gc.build_overlay", [&] { return state.build_overlay(); }) || !timed("gc.build_routes", [&] { return state.build_routes(); })
        || !timed("gc.build_hud", [&] { return state.build_hud(); })) return fail();
    if (state.options.focus_planet != 0) {
        const auto selected = std::find_if(state.galaxy->planets.begin(), state.galaxy->planets.end(),
            [&](const auto& planet) { return planet.id == state.options.focus_planet; });
        if (selected == state.galaxy->planets.end() || !state.planet_models.at(selected->id)) {
            state.failure = "the requested focus planet has no drawn model";
            return fail();
        }
        state.selected_planet = selected->id;
        static_cast<void>(state.seat_flight().zoom_in(*selected, true));
        if (!state.interactive) {
            state.seat_flight().service(0);
            state.seat_flight().service(state.options.flight_milliseconds);
        }
        if (state.options.advanced_map) static_cast<void>(state.seat_flight().zoom_in(*selected, true));
        state.cued_zoom_flights = state.seat_flight().zoom_flights(); // the scripted start is not a player zoom (#4440)
    }
    state.apply_camera();
    if (!state.update_routes()) return fail();
    state.map_input.selected = state.selected_planet;
    if (state.content) {
        if (const auto* home = galactic_view::initial_home(*state.content, state.galaxy->local.player))
            state.map_input.home = home->id;
    }
    if (state.options.lan_start) state.start_home.waiting = state.selected_planet;
    state.submit();
    if (!state.advance_animation(0.0)) return fail();
    if (state.options.synthetic_battle) {
        if (!state.prepare_handoff()) return fail();
    } else if (opening.session) {
        state.finish_galaxy_upload();
        state.game = std::move(opening.session);
        state.opening_held = true;
        if (!state.attach_game(&opening.initial)) return fail();
    } else if (!timed("gc.start_game", [&] { return state.start_game({}); })) return fail();
    const vfs::Vfs* audio_filesystem = state.battle_content ? state.battle_content->filesystem.get()
        : (state.filesystem ? &*state.filesystem : nullptr);
    if (audio_filesystem && state.audio_catalog) {
            bool muted = !state.interactive;
            const auto args = OS::get_singleton()->get_cmdline_user_args();
            for (std::int64_t index = 0; index + 1 < args.size(); ++index)
                if (utf8(args[index]) == "--eawr-audio") muted = muted || utf8(args[index + 1]) == "off";
            state.audio = std::make_unique<GalacticAudio>(*state.galaxy_host, *audio_filesystem,
                *state.audio_catalog, state.galaxy->local.faction, muted);
            state.audio->ambient(); // WGP-23/24: local faction, strategic mode entered.
            if (!state.queued_underway.empty()) state.audio->build(audio::GalacticBuildCue::underway, state.queued_underway, true);
    }
    // Real and restored child scenes borrow this retained catalog.
    state.battle_choice_sink = [owner = &state](const std::uint64_t conflict, const galactic_view::BattleChoice choice) {
        if (!owner->game || !owner->galaxy) return false;
        if (choice == galactic_view::BattleChoice::continue_galaxy) {
            if (owner->battle_dialog && owner->battle_dialog->view().phase == galactic_view::BattleDialogPhase::summary
                && owner->battle_dialog->view().conflict == conflict) {
                const auto frame = owner->battle_dialog_frame();
                if (!galactic_view::acknowledge_battle_summary(owner->acknowledged_battle_summary, frame, conflict)) return false;
                if (frame.summary_hold == conflict) {
                    owner->game->submit(platform::LiveGameOrder{sim::SeatId{owner->galaxy->local.seat},
                        sim::galactic::BattleSummaryAcknowledge{conflict}, {}});
                    ++owner->submitted_orders;
                }
                return true;
            }
            return owner->acknowledged_battle_summary.contains(conflict);
        }
        if (choice == galactic_view::BattleChoice::invade) {
            const auto frame = owner->game->frame(sim::SeatId{owner->galaxy->local.seat});
            if (!frame.invasion_offer || frame.invasion_offer->conflict != conflict
                || frame.invasion_offer->observer != owner->galaxy->local.player
                || !frame.invasion_offer->visible_admitted || !frame.invasion_offer->accept_permitted) return false;
            // The offer gating above only hides the button; the simulation decides at execution. A refused
            // invasion keeps the summary and its hold open until Continue.
            owner->game->submit(platform::LiveGameOrder{sim::SeatId{owner->galaxy->local.seat},
                sim::galactic::InvasionAccept{conflict}, {}});
            ++owner->submitted_orders;
            return true;
        }
        if (choice == galactic_view::BattleChoice::retreat) {
            const auto frame = owner->game->frame(sim::SeatId{owner->galaxy->local.seat});
            const auto seat = sim::SeatId{owner->galaxy->local.seat};
            const auto order = owner->battle_dialog && owner->battle_dialog->view().phase == galactic_view::BattleDialogPhase::choice
                ? platform::pending_battle_retreat_order(frame, seat, conflict)
                : platform::auto_resolve_withdraw_order(frame, seat, conflict);
            if (order) { owner->game->submit(*order); ++owner->submitted_orders; }
            return order.has_value();
        }
        if (choice == galactic_view::BattleChoice::join_first || choice == galactic_view::BattleChoice::join_second
            || choice == galactic_view::BattleChoice::stay_out) {
            // D11: the local seat joins a side of a battle its faction is not in, or stays on the galaxy (no battle player); the
            // session command is the authority.
            const auto join_frame = owner->game->frame(sim::SeatId{owner->galaxy->local.seat});
            const bool first = choice == galactic_view::BattleChoice::join_first;
            const bool stay_out = choice == galactic_view::BattleChoice::stay_out;
            // #10375: "Stay out" keeps the seat on the galaxy (stay_out) and never loads the battle; watching is the
            // galaxy's "Watch battle" button (watch_running_battle).
            if (!join_frame.latest) return false;
            const auto order = platform::battle_join_order(join_frame, sim::SeatId{owner->galaxy->local.seat}, conflict,
                stay_out ? sim::galactic::BattleJoinSide::stay_out
                    : first ? sim::galactic::BattleJoinSide::first : sim::galactic::BattleJoinSide::second);
            if (order) { owner->game->submit(*order); ++owner->submitted_orders; }
            // #8802: the join click and the side it chose (the player team or the other side) are traced too.
            UtilityFunctions::print(String(galactic_view::VoteTrace::join_click(join_frame, sim::SeatId{owner->galaxy->local.seat},
                owner->galaxy->local.player, conflict, !join_frame.battle_join || stay_out ? 0
                    : first ? join_frame.battle_join->first_player : join_frame.battle_join->second_player,
                order.has_value(), galactic_view::vote_trace_utc()).c_str()));
            return order.has_value();
        }
        if (choice != galactic_view::BattleChoice::fight && choice != galactic_view::BattleChoice::auto_resolve) return false;
        // WST-123: Begin on a story land mission's banner.
        if (owner->battle_dialog && owner->battle_dialog->view().story_land_request
            && owner->battle_dialog->view().story_land_request == conflict) {
            if (choice != galactic_view::BattleChoice::fight) return false;
            owner->game->submit(platform::LiveGameOrder{sim::SeatId{owner->galaxy->local.seat},
                sim::galactic::StoryLandMissionBegin{conflict}, {}});
            ++owner->submitted_orders;
            return true;
        }
        const auto choice_frame = owner->game->frame(sim::SeatId{owner->galaxy->local.seat});
        const auto order = galactic_view::drawn_battle_order(choice_frame, sim::SeatId{owner->galaxy->local.seat},
            conflict, choice == galactic_view::BattleChoice::fight,
            owner->battle_dialog ? &owner->battle_dialog->view() : nullptr,
            owner->battle_dialog ? &owner->battle_dialog->drawn_forecast() : nullptr);
        if (order) { owner->game->submit(*order); ++owner->submitted_orders; }
        UtilityFunctions::print(String(galactic_view::VoteTrace::click(choice_frame, sim::SeatId{owner->galaxy->local.seat},
            owner->galaxy->local.player, conflict, choice == galactic_view::BattleChoice::fight, order.has_value(),
            galactic_view::vote_trace_utc()).c_str())); // #8353
        return order.has_value();
    };
    // #8802: a press the dialog did not dispatch (a disabled button, or the latch of a choice already sent) is logged too.
    state.battle_refused_sink = [owner = &state](const std::uint64_t conflict, const galactic_view::BattleChoice choice, const bool already_sent) {
        if (!owner->game || !owner->galaxy) return;
        const auto frame = owner->game->frame(sim::SeatId{owner->galaxy->local.seat});
        if (choice == galactic_view::BattleChoice::join_first || choice == galactic_view::BattleChoice::join_second
            || choice == galactic_view::BattleChoice::stay_out) {
            const bool first = choice == galactic_view::BattleChoice::join_first;
            const bool bystander = choice == galactic_view::BattleChoice::stay_out;
            UtilityFunctions::print(String(galactic_view::VoteTrace::join_click(frame, sim::SeatId{owner->galaxy->local.seat},
                owner->galaxy->local.player, conflict, !frame.battle_join || bystander ? 0
                    : first ? frame.battle_join->first_player : frame.battle_join->second_player,
                false, galactic_view::vote_trace_utc(), already_sent ? galactic_view::BattleClickRefusal::already_sent
                    // #9966: a fighting join pressed after the timeout is refused by the dialog, as the session would refuse it.
                    : !bystander && frame.battle_join && frame.session_tick >= frame.battle_join->deadline_tick
                        ? galactic_view::BattleClickRefusal::timeout_passed
                        : galactic_view::BattleClickRefusal::unavailable).c_str()));
            return;
        }
        UtilityFunctions::print(String(galactic_view::VoteTrace::click(frame, sim::SeatId{owner->galaxy->local.seat},
            owner->galaxy->local.player, conflict, choice == galactic_view::BattleChoice::fight, false,
            galactic_view::vote_trace_utc(), already_sent).c_str()));
    };
    state.save_controls = std::make_unique<GalacticSaveControls>(state);
    static_cast<void>(state.save_controls->prepare_options(true));
    if (state.options.restore_save && !state.save_controls->restore_at_start(state.options.restore_save->name)) return fail();
    if (const std::string perf_error = parse_perf_overlay_argument(OS::get_singleton()->get_cmdline_user_args(), state.perf_requested);
        !perf_error.empty()) {
        state.failure = perf_error;
        return fail();
    }
    if (state.perf_requested) state.set_perf_overlay(true);
    {
        const PackedStringArray arguments = OS::get_singleton()->get_cmdline_user_args();
        for (int64_t index = 0; index < arguments.size(); ++index)
            if (arguments[index] == String("--eawr-galactic-test-advisor")) state.test_advisor = true;
    }
    if (state.interactive) {
        UtilityFunctions::print("EAWR galactic mode: pan with WASD or the arrows and right-drag, select with left-click, "
                                "right-click a planet with a selected fleet to move or invade, double-click toggles focus, wheel controls focus and the advanced-map state, Home restores overview; close the window to exit "
                                "(project bindings)");
    }
    return true;
}

// Hot join PR A (qualification only): drop this peer's links at EAWR_GC_REJOIN_DROP_TICK, hold the automatic reconnection for
// EAWR_GC_REJOIN_PRESS_MS (default 3000), then press the Rejoin entry through the same call the button makes. Every step is a line of
// rejoin.jsonl with the wall clock, so the run can measure what the returner and the survivors saw. Without the variable nothing runs.
void GalacticMode::State::service_lan_rejoin_acceptance() {
    auto& run = rejoin_acceptance;
    if (options.lan_acceptance_directory.empty() || !options.lan_match) return;
    if (!run.loaded) {
        run.loaded = true;
        auto* os = godot::OS::get_singleton();
        const auto number = [&](const char* name) -> std::optional<std::uint64_t> {
            const auto text = os->get_environment(name).utf8();
            if (text.length() == 0) return std::nullopt;
            return static_cast<std::uint64_t>(std::strtoull(text.get_data(), nullptr, 10));
        };
        const auto list = os->get_environment("EAWR_GC_REJOIN_DROP_TICK").utf8();
        for (const char* at = list.get_data(); at && *at;) {
            char* end = nullptr;
            const auto tick = static_cast<std::uint64_t>(std::strtoull(at, &end, 10));
            if (end == at) break;
            if (tick && (run.drop_ticks.empty() || tick > run.drop_ticks.back())) run.drop_ticks.push_back(tick);
            at = *end == ',' ? end + 1 : end;
        }
        if (!run.drop_ticks.empty()) {
            run.armed = true; run.drop_tick = run.drop_ticks.front();
            if (const auto delay = number("EAWR_GC_REJOIN_PRESS_MS")) run.press_delay_ms = *delay;
            run.give_up_ms = run.press_delay_ms + number("EAWR_GC_REJOIN_GIVE_UP_MS").value_or(240'000);
            run.release_only = os->get_environment("EAWR_GC_REJOIN_RELEASE_ONLY").utf8().length() != 0;
            run.log = std::make_shared<std::ofstream>(options.lan_acceptance_directory / "rejoin.jsonl", std::ios::app);
        }
    }
    if (!run.armed || run.finished) return;
    for (auto& shot : run.shots) {
        if (shot.second && --shot.second == 0 && host) {
            const auto image = host->get_viewport()->get_texture()->get_image();
            if (image.is_valid()) image->save_png(godot::String((options.lan_acceptance_directory / (shot.first + ".png")).generic_string().c_str()));
        }
    }
    run.shots.erase(std::remove_if(run.shots.begin(), run.shots.end(), [](const auto& shot) { return shot.second == 0; }), run.shots.end());
    if (run.shots.empty() && (run.finish_after_shots || run.rearm_after_shots)) {
        if (run.finish_after_shots) { run.finished = true; return; }
        // The next incident of the same match: the per-incident state starts over, the viewer keeps playing until its drop tick.
        run.rearm_after_shots = false; run.dropped = run.offered_logged = run.pressed = run.unavailable_logged = false;
        run.removal_offer_shot = false;
        run.stage_logged = 0; ++run.incident; run.drop_tick = run.drop_ticks[run.incident];
        return;
    }
    const auto wall_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    const auto steady_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    const auto view = options.lan_match->view();
    const auto line = [&](const char* event, const std::string& detail = {}) {
        *run.log << "{\"event\":\"" << event << "\",\"incident\":" << (run.incident + 1) << ",\"epoch_ms\":" << wall_ms
                << ",\"steady_ms\":" << steady_ms << ",\"tick\":" << view.completed_tick << ",\"detail\":\"" << detail << "\"}" << std::endl;
    };
    // Pictures of a later incident carry its number, so the first incident's names stay as they were.
    const auto shot_name = [&](const std::string& name) { return run.incident ? "i" + std::to_string(run.incident + 1) + "-" + name : name; };
    if (!run.dropped) {
        if (view.phase == GalacticLanPhase::running && view.completed_tick >= run.drop_tick) {
            run.dropped = true; run.dropped_ms = steady_ms;
            line("drop", "base_tick=" + std::to_string(view.recovery_anchor ? view.recovery_anchor->completed_tick : 0));
            options.lan_match->acceptance_drop_links(true);
            std::ofstream(options.lan_acceptance_directory / ("drop-" + std::to_string(run.incident + 1) + ".request"), std::ios::binary)
                << wall_ms << '\n';
        }
        return;
    }
    static constexpr const char* stage_names[] = {"none", "waiting", "requesting", "receiving", "restoring", "catching-up", "syncing"};
    if (!run.offered_logged && view.rejoin.offered) { run.offered_logged = true; line("offered"); run.shots.emplace_back(shot_name("rejoin-1-offered"), 6); }
    if (!run.unavailable_logged && !view.rejoin.unavailable.empty()) {
        // The room (or the match) says no Rejoin is possible; that is a result of the run, not a hang.
        run.unavailable_logged = true;
        line("unavailable", view.rejoin.unavailable + " refusal=" + view.recovery_refusal);
        run.shots.emplace_back(shot_name("rejoin-3-unavailable"), 6); run.finish_after_shots = true;
    }
    if (static_cast<std::uint64_t>(view.rejoin.stage) != run.stage_logged) {
        run.stage_logged = static_cast<std::uint64_t>(view.rejoin.stage);
        if (run.stage_logged) run.shots.emplace_back(shot_name(std::string("rejoin-2-") + stage_names[run.stage_logged]), 4);
        line("stage", std::to_string(run.stage_logged) + " received=" + std::to_string(view.rejoin.received_bytes) + "/"
            + std::to_string(view.rejoin.total_bytes) + " fence=" + std::to_string(view.rejoin.fence_tick)
            + " base_tick=" + std::to_string(view.rejoin.base_tick) + " refusal=" + view.recovery_refusal);
    }
    // The entry is photographed first: the press waits until that capture is written (it is the only one queued before the press).
    // Release-only (online runs): an online match keeps the Rejoin entry away while its mesh repairs the link itself (the entry shows
    // only once that incident has ended the match), so the return moment is the release of the held repair, as the player's network
    // coming back would be; the press is still sent and is simply refused while no entry is offered.
    const bool entry_ready = view.rejoin.offered && run.offered_logged && run.shots.empty();
    if (!run.pressed && steady_ms - run.dropped_ms >= run.press_delay_ms && (entry_ready || run.release_only)) {
        run.pressed = true; run.pressed_ms = steady_ms;
        options.lan_match->acceptance_release_repair();
        line("pressed", entry_ready ? "" : "release-only");
        static_cast<void>(options.lan_match->request_rejoin());
    }
    // A player whose seat was removed while away ends on the Rejoin screen: the first press only repaired the links (or found no
    // entry), so the player presses again once that screen is up (photographed first).
    if (run.release_only && run.pressed && view.phase == GalacticLanPhase::ended && view.rejoin.offered
        && static_cast<std::uint64_t>(view.rejoin.stage) == 0 && steady_ms - run.pressed_ms >= 5000) {
        if (!run.removal_offer_shot) {
            run.removal_offer_shot = true;
            line("removed-offer"); run.shots.emplace_back(shot_name("rejoin-3-removed-offer"), 6);
        } else if (run.shots.empty()) {
            run.pressed_ms = steady_ms;
            line("pressed-again", "after-removal");
            static_cast<void>(options.lan_match->request_rejoin());
        }
    }
    if (view.rejoin.synced_count > run.synced_seen) {
        run.synced_seen = view.rejoin.synced_count;
        line("synced", "elapsed_ms=" + std::to_string(view.rejoin.synced_elapsed_ms) + " synced_tick=" + std::to_string(view.rejoin.synced_tick));
        run.shots.emplace_back(shot_name("rejoin-9-synced"), 8);
        if (run.incident + 1 < run.drop_ticks.size()) run.rearm_after_shots = true; else run.finish_after_shots = true;
    } else if (run.release_only && run.pressed && !run.finish_after_shots && !run.rearm_after_shots && view.phase == GalacticLanPhase::running
               && view.completed_tick >= run.drop_tick + 60) {
        // The match waited for this player and its links came back: no base transfer, the game goes on where it stopped (the same
        // receipts as a sync, so the verdict reads one shape; resumed=1 says which path it was).
        line("synced", "elapsed_ms=" + std::to_string(steady_ms - run.dropped_ms) + " synced_tick=" + std::to_string(view.completed_tick) + " resumed=1");
        run.shots.emplace_back(shot_name("rejoin-9-synced"), 8);
        if (run.incident + 1 < run.drop_ticks.size()) run.rearm_after_shots = true; else run.finish_after_shots = true;
    } else if (steady_ms - run.dropped_ms >= run.give_up_ms) { line("gave_up"); run.finished = true; }
}

void GalacticMode::State::service_lan_rejoin_watch() {
    auto& watch = rejoin_watch;
    if (options.lan_acceptance_directory.empty() || !options.lan_match) return;
    if (!watch.loaded) {
        watch.loaded = true;
        if (godot::OS::get_singleton()->get_environment("EAWR_GC_REJOIN_WATCH").utf8().length()) {
            watch.armed = true;
            watch.log = std::make_shared<std::ofstream>(options.lan_acceptance_directory / "survivor.jsonl", std::ios::app);
        }
    }
    if (!watch.armed) return;
    for (auto& shot : watch.shots) {
        if (shot.second && --shot.second == 0 && host) {
            const auto image = host->get_viewport()->get_texture()->get_image();
            if (image.is_valid()) image->save_png(godot::String((options.lan_acceptance_directory / (shot.first + ".png")).generic_string().c_str()));
        }
    }
    watch.shots.erase(std::remove_if(watch.shots.begin(), watch.shots.end(), [](const auto& shot) { return shot.second == 0; }),
        watch.shots.end());
    const auto view = options.lan_match->view();
    const auto& facts = view.disconnect;
    const auto line = [&](const char* event) {
        const auto wall_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
        *watch.log << "{\"event\":\"" << event << "\",\"epoch_ms\":" << wall_ms << ",\"tick\":" << view.completed_tick
                   << ",\"waited_ms\":" << facts.waited_ms << ",\"departed\":[";
        for (std::size_t index = 0; index < view.departed.size(); ++index) *watch.log << (index ? "," : "") << view.departed[index].value;
        *watch.log << "]}" << std::endl;
    };
    const bool lost = std::any_of(facts.peers.begin(), facts.peers.end(), [](const auto& peer) { return peer.lost || peer.waited; });
    // The dialog opens past 3 s of waiting (WGUI-154) and its buttons work 3 s later (WGUI-156).
    if (!watch.waiting && lost && facts.waited_ms > 3'000) {
        watch.waiting = true; line("waiting"); watch.shots.emplace_back("watch-1-waiting", 6);
    }
    if (!watch.keep_open && facts.can_keep_open && facts.waited_ms > 8'000) {
        watch.keep_open = true; line("keep-open"); watch.shots.emplace_back("watch-2-keep-open", 6);
    }
    if (view.departed != watch.departed) {
        const bool removed = view.departed.size() > watch.departed.size();
        watch.departed = view.departed;
        line(removed ? "departed" : "returned");
        watch.shots.emplace_back(removed ? "watch-3-seat-free" : "watch-4-returned", 45);
    }
    if (watch.waiting && facts.waited_ms == 0 && !lost) { watch.waiting = watch.keep_open = false; line("resumed"); }
}

void GalacticMode::State::service_lan_newcomer_acceptance() {
    auto& run = newcomer_acceptance;
    if (options.lan_acceptance_directory.empty() || !options.lan_match) return;
    if (!run.loaded) {
        run.loaded = true;
        const auto text = godot::OS::get_singleton()->get_environment("EAWR_GC_NEWCOMER_TICK").utf8();
        if (text.length()) run.tick = static_cast<std::uint64_t>(std::strtoull(text.get_data(), nullptr, 10));
        run.armed = run.tick != 0;
        run.computer = godot::OS::get_singleton()->get_environment("EAWR_GC_NEWCOMER_FACTION") == godot::String("computer");
        if (run.armed) run.log = std::make_shared<std::ofstream>(options.lan_acceptance_directory / "newcomer.jsonl", std::ios::app);
    }
    if (!run.armed) return;
    for (auto& shot : run.shots) {
        if (shot.second && --shot.second == 0 && host) {
            const auto image = host->get_viewport()->get_texture()->get_image();
            if (image.is_valid()) image->save_png(godot::String((options.lan_acceptance_directory / (shot.first + ".png")).generic_string().c_str()));
        }
    }
    std::erase_if(run.shots, [](const auto& shot) { return shot.second == 0; });
    const auto view = options.lan_match->view();
    const auto line = [&](const char* event, const std::string& detail = {}) {
        const auto wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        const auto steady_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        *run.log << "{\"event\":\"" << event << "\",\"epoch_ms\":" << wall_ms << ",\"steady_ms\":" << steady_ms << ",\"tick\":" << view.completed_tick
                 << ",\"detail\":\"" << detail << "\"}" << std::endl;
    };
    // The new person's own viewer.
    if (view.entering && !run.entering) { run.entering = true; line("entering"); run.shots.emplace_back("newcomer-1-entering", 6); }
    if (run.entering && !run.finished && (!view.entering || !view.entry_failed.empty())) {
        run.finished = true;
        line(view.entry_failed.empty() ? "in" : "entry_failed", view.entry_failed.empty()
            ? "synced_tick=" + std::to_string(view.rejoin.synced_tick) + " elapsed_ms=" + std::to_string(view.rejoin.synced_elapsed_ms) : view.entry_failed);
        run.shots.emplace_back("newcomer-9-in", 60);
    }
    // It buys the first thing its faction may build, as its player would, until something of it is in a queue.
    if (run.entering && run.finished && !run.builds && view.entry_failed.empty() && game && galaxy) {
        const auto frame = game->frame(sim::SeatId{galaxy->local.seat});
        if (frame.latest && !run.bought_tick) {
            const auto offers = frame.latest->production_offers();
            const auto offer = std::find_if(offers.begin(), offers.end(), [&](const auto& row) {
                return row.player == galaxy->local.player && row.admission == sim::galactic::ProductionAdmission::allowed; });
            if (offer != offers.end()) {
                run.bought_tick = frame.session_tick + 1; run.bought_type = offer->type; run.bought_planet = offer->planet;
                game->submit(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat}, sim::galactic::ProductionCommand{offer->planet, offer->type,
                    sim::galactic::ProductionAction::buy, offer->domain, 0}, {}});
                line("buys", "player=" + std::to_string(offer->player) + " planet=" + std::to_string(offer->planet) + " type=" + std::to_string(offer->type));
            }
        } else if (frame.latest && frame.latest->production()) {
            for (const auto& planet : frame.latest->production()->planets) if (planet.planet == run.bought_planet)
                for (const auto& queue : planet.queues) for (const auto& entry : queue)
                    if (!run.builds && entry.type == run.bought_type && entry.builder == galaxy->local.player) {
                        run.builds = true;
                        line("builds", "player=" + std::to_string(entry.builder) + " type=" + std::to_string(entry.type));
                    }
            if (!run.builds && frame.session_tick > run.bought_tick + 300) run.bought_tick = 0; // refused: the next offer it may buy
        }
    }
    if (displayed_snapshot) for (const auto& seat : displayed_snapshot->seats()) {
        if (seat.kind != sim::SeatKind::ai) continue;
        const auto [at, first] = run.computers.try_emplace(seat.seat_id, seat.active);
        if (first || at->second == seat.active) continue;
        at->second = seat.active;
        line(seat.active ? "computer_acts" : "computer_rests", "seat=" + std::to_string(seat.seat_id.value) + " player=" + std::to_string(seat.player));
    }
    // Everybody else hears who came.
    if (view.newcomers_joined > run.joined && !view.newcomers.empty()) {
        run.joined = view.newcomers_joined;
        const auto& person = view.newcomers.back();
        line("joined", "seat=" + std::to_string(person.seat.value) + " player=" + std::to_string(person.player) + " peer=" + std::to_string(person.peer));
        run.shots.emplace_back("newcomer-5-joined", 30);
    }
    if (!options.lan_door) return;
    // The host.
    const auto& offered = run.computer ? view.computer_factions : view.shared_factions;
    if (!run.called && view.phase == GalacticLanPhase::running && view.completed_tick >= run.tick && !offered.empty()) {
        run.called = true;
        line("open", "places=" + std::to_string(view.shared_places) + " factions=" + std::to_string(view.shared_factions.size())
            + " computer=" + std::to_string(view.computer_factions.size()));
        std::ofstream(options.lan_acceptance_directory / "newcomer.request", std::ios::binary) << view.completed_tick << '\n';
    }
    if (const auto stage = static_cast<std::uint64_t>(view.entry.stage); stage != run.stage) {
        run.stage = stage;
        line("stage", std::to_string(stage) + " refusal=" + view.entry.refusal);
    }
    const auto& request = options.lan_door->request();
    if (!request || request->answering) { run.shown_frames = 0; return; }
    if (request->number != run.request) {
        run.request = request->number; run.shown_frames = 0;
        line("asked"); run.shots.emplace_back("newcomer-2-asked", 20);
    }
    // The question is photographed first.
    if (++run.shown_frames >= 30 && run.shots.empty()) {
        line("accepted", "player=" + std::to_string(request->faction));
        options.lan_door->accept();
    }
}

void GalacticMode::State::service_lan_acceptance_battle() {
    if (options.lan_acceptance_directory.empty() || !game || !galaxy) return;
    const auto frame = game->frame(sim::SeatId{galaxy->local.seat});
    if (!frame.battle || !frame.conflict || frame.session_tick < acceptance_next_battle_order) return;
    // #8822 / #9635: while a legacy join is open or a fighter's battle view is still loading the child sits at tick zero, so an order
    // now could only be refused. Wait, and keep the cadence for the first order after the battle starts.
    if (frame.battle_join && (!frame.battle_join->resolved || !frame.battle_join->ready_resolved)) return;
    acceptance_next_battle_order = frame.session_tick + 180;
    const auto binding = std::find_if(frame.conflict->seats.begin(), frame.conflict->seats.end(),
        [&](const auto& seat) { return seat.seat == sim::SeatId{galaxy->local.seat}; });
    if (binding == frame.conflict->seats.end() || !binding->player) return;
    const auto feed = game->battle_feed(frame.conflict->id, binding->seat);
    if (!feed) return;
    const auto visible = frame.battle->visible_entities(binding->player);
    std::vector<sim::EntityId> own;
    const sim::tactical::TacticalInstance* target = nullptr;
    const sim::tactical::TacticalInstance* approach = nullptr;
    const auto commandable = [&](const auto& unit) {
        for (const auto& squadron : frame.battle->squadrons()) {
            if (squadron.container == unit.entity_id) return true;
            if (std::find(squadron.members.begin(), squadron.members.end(), unit.entity_id) != squadron.members.end()) return false;
        }
        return unit.durability && unit.durability->hull > sim::math::Fixed{};
    };
    for (const auto& unit : frame.battle->instances()) {
        if (!commandable(unit)) continue;
        // The real UI strips what the seat does not control (LiveSessionView::can_control); a co-op partner's units are not ours.
        if (unit.owner == binding->player) {
            if (presentation::ui::can_control(binding->seat, unit, frame.battle->controller_policy())) own.push_back(unit.entity_id);
        } else if (frame.battle->relations().hostile(binding->player, unit.owner)) {
            if (!approach) approach = &unit;
            if (!target && std::find(visible.begin(), visible.end(), unit.entity_id) != visible.end()) target = &unit;
        }
    }
    std::sort(own.begin(), own.end());
    if (own.empty()) return;
    if (target) feed->submit({binding->player, std::move(own), sim::tactical::AttackPayload{target->entity_id}, {}});
    else if (approach) {
        const auto& rows = approach->fixed_transform.rows;
        feed->submit({binding->player, std::move(own),
            sim::tactical::AttackMovePayload{{rows[0][3], rows[1][3], rows[2][3]}}, {}});
    }
}

galactic_view::GalaxyModals GalacticMode::State::galaxy_modals() const {
    const auto shown = [](const auto* blocker) { return blocker && blocker->is_visible_in_tree(); };
    galactic_view::GalaxyModals modals;
    modals.retreat_dialog = retreat_dialog_open;
    modals.save_menu = save_controls && save_controls->visible();
    modals.campaign_score = campaign_score && campaign_score->visible();
    modals.battle_prompt = battle_dialog && battle_dialog->visible();
    modals.battle_choice = modals.battle_prompt && battle_dialog->view().phase == galactic_view::BattleDialogPhase::choice;
    modals.story_summary = story_summary && story_summary->visible();
    modals.reference_pages = reference_pages && reference_pages->visible();
    modals.hero_menu = shown(hero_menu.blocker);
    modals.black_market = shown(market_menu.blocker);
    modals.weapon_menu = shown(weapon_menu.blocker);
    modals.corruption_menu = shown(corruption_menu.blocker);
    modals.action_menu = map_input.gates.action_menu;
    return modals;
}

static bool pointer_confine_allowed(const GalacticMode::State& state, const bool allow_movie = false) {
    if (!state.interactive || state.completed || state.full_movie || state.retreat_dialog_open
        || (state.save_controls && state.save_controls->visible())) return false;
    if (state.tactical) return !(state.loading && state.loading->shown())
        && state.tactical->pointer_confine_allowed(allow_movie);
    if (state.loading || state.battle_load_closes_input()) return false;
    if (!state.galaxy || !state.map_input.gates.world_allowed() || state.map_input.gates.tutorial_locked
        || state.camera_modal_open()) return false;
    return true;
}

std::optional<int> GalacticMode::process(const double delta) {
    State& state = *state_;
    // Keep tick eight stable through the first frame. A battle or movie may take
    // an early return before the normal refresh, and must release the pacer too.
    struct OpeningRelease {
        State& owner;
        ~OpeningRelease() {
            if (std::exchange(owner.opening_held, false) && owner.game) owner.game->presentation_ready();
        }
    } release{state};
    if (!state.ping_data_loaded && state.filesystem && state.marker_catalog && state.galaxy) {
        state.ping_gate.delay_seconds = presentation::ui::beacon_place_delay(*state.filesystem);
        state.ping_lifetime = galactic_view::galactic_ping_lifetime(*state.marker_catalog, state.galaxy->local.faction);
        state.ping_data_loaded = true;
    }
    // #8058 P4: the frame side of the diagnostics (one bool test while off), the same entry/exit timing the battle view takes.
    struct FrameDiagExit final {
        FrameDiag& diag;
        const State& state;
        ~FrameDiagExit() {
            static const core::tick_profile::Recording none;
            if (diag.enabled()) diag.end_frame(false, state.game != nullptr, none);
        }
    } frame_diag_exit{FrameDiag::instance(), state};
    frame_diag_exit.diag.begin_frame();
    // #12690: read from the publication every frame, so a load that failed or ended opens the map again by itself.
    const bool load_closed = state.battle_load_holds_orders();
    const bool load_closing = load_closed && !state.battle_load_closed;
    state.battle_load_closed = load_closed;
    if (load_closing) { // Whatever is held or focused lets go; nothing new gets in. A text box (the match chat) keeps its focus.
        cancel_input();
        if (auto* viewport = state.host ? state.host->get_viewport() : nullptr; viewport && !input_focus(*viewport).text_focus)
            viewport->gui_release_focus();
    }
    auto* display = DisplayServer::get_singleton();
    auto* input = Input::get_singleton();
    if (state.tactical) {
        // The tactical path can return before the galactic overlays are redrawn.
        if (auto* rendering = RenderingServer::get_singleton()) {
            if (state.ping_canvas.is_valid()) rendering->canvas_item_set_visible(state.ping_canvas, false);
            for (const auto& canvas : state.ping_radar_canvas)
                if (canvas.is_valid()) rendering->canvas_item_set_visible(canvas, false);
        }
        if (state.mouse_cursor) state.mouse_cursor->suspend();
    } else if (state.interactive && state.filesystem) {
        if (!state.mouse_cursor) {
            state.mouse_cursor = std::make_unique<BattleCursor>();
            state.mouse_cursor->prepare(*state.filesystem);
        }
        const bool ctrl = input && input->is_physical_key_pressed(KEY_CTRL);
        ui::CursorInput cursor;
        cursor.camera_pan = state.scrolling || (state.orbiting && !ctrl);
        cursor.camera_rotate = state.orbiting && ctrl;
        // CU-04: a box drawn over the planet's unit pads; a press on a filled pad drags the unit instead.
        cursor.dragging = state.map_input.box_start && state.map_input.box_end && !state.ground_hud.pressed_object;
        cursor.locked = state.story_hud.controls_locked(); // CU-14: LOCK_CONTROLS
        if (auto* viewport = state.host ? state.host->get_viewport() : nullptr) {
            // CU-13: a fleet, ground stack, pad unit or tray slot in the hand, else a grabbable control under the pointer.
            cursor.grabbing = viewport->gui_is_dragging() || state.dragged_fleet || !state.dragged_ground_units.empty()
                || state.tray_moving || (state.ground_hud.pressed_object && state.map_input.box_end);
            cursor.can_grab = !cursor.grabbing
                && state.pointer_can_grab(viewport->get_mouse_position(), viewport->gui_get_hovered_control());
            state.update_ground_pad_hover(viewport->get_mouse_position(), viewport->gui_get_hovered_control(),
                cursor.grabbing || cursor.dragging); // GHUDL-22
            state.mouse_cursor->fit(viewport->get_visible_rect().size); // CU-03, CU-15
        }
        state.mouse_cursor->update(state.ping_gate.armed ? "POINTER_PLACE_BEACON" : ui::battle_cursor(cursor), delta);
    }
    if (state.tactical) state.tactical->set_pointer_blocked(false);
    const auto mode = display ? display->window_get_mode() : DisplayServer::WINDOW_MODE_WINDOWED;
    const bool modal = state.host && input_focus(*state.host->get_viewport()).modal_open;
    const bool world_allowed = state.host && pointer_confine_allowed(state);
    const bool feed_allowed = galactic_pointer_feed_allowed(world_allowed, display && display->window_is_focused(),
        mode == DisplayServer::WINDOW_MODE_MINIMIZED, modal);
    const bool confine = pointer_confined(pointer_window_mode(mode), display && display->window_is_focused(),
        mode == DisplayServer::WINDOW_MODE_MINIMIZED, !world_allowed || modal);
    const bool capture_preview = preview_pointer_captured(state.tactical && state.tactical->battlecam_preview(),
        display && display->window_is_focused(), mode == DisplayServer::WINDOW_MODE_MINIMIZED,
        !state.host || !pointer_confine_allowed(state, true) || modal);
    if (state.tactical) state.tactical->set_pointer_blocked(!feed_allowed);
    const auto mouse_mode = capture_preview ? Input::MOUSE_MODE_CAPTURED
        : state.tactical && ui::hide_battlecam_cursor(state.tactical->battlecam_active(), world_allowed, modal)
        ? Input::MOUSE_MODE_HIDDEN : confine ? confined_mouse_mode : Input::MOUSE_MODE_VISIBLE;
    if (input && input->get_mouse_mode() != mouse_mode) input->set_mouse_mode(mouse_mode);
    if (input && display) keep_pointer_inside(*display, *input, confine && mouse_mode == confined_mouse_mode);
    // The first frame is drawn once the second process call runs; one log line per load.
    if (state.load_trace_frames < 2 && ++state.load_trace_frames == 2) {
        if (const auto line = core::gc_load::trace.finish(core::build_identity()))
            UtilityFunctions::print(String::utf8(line->c_str()));
    }
    if (state.completed) return std::nullopt;
    state.service_lan_rejoin_acceptance();
    state.service_lan_rejoin_watch();
    state.service_lan_newcomer_acceptance();
    // A peer the rejoin run dropped waits for its own return; its lost connection is not the end of the acceptance run.
    if (!state.options.lan_acceptance_directory.empty() && state.options.lan_match
        && state.options.lan_match->view().phase == GalacticLanPhase::ended && !state.lan_rejoin_acceptance_pending()) {
        const bool agreed = state.options.lan_match->view().reason == GalacticLanReason::completed;
        if (state.game) {
            state.game->stop();
            auto replay = sim::galactic::write_replay(state.game->record());
            if (replay) {
                std::ofstream output(state.options.lan_acceptance_directory / "match.eawr-replay", std::ios::binary);
                output.write(reinterpret_cast<const char*>(replay.value().data()), static_cast<std::streamsize>(replay.value().size()));
                if (!output) state.failure = "Cannot write GC acceptance replay";
            } else if (state.options.lan_match->view().rejoin.synced_count == 0) // a rejoined peer's record starts at its restored base
                state.failure = core::format_diagnostic(replay.error());
        }
        if (!agreed && state.failure.empty()) state.failure = state.options.lan_match->view().message;
        state.completed = true; state.status = agreed && state.failure.empty() ? "passed" : "failed";
        static_cast<void>(state.write_report());
        return agreed && state.failure.empty() ? 0 : 2;
    }
    state.service_lan_acceptance_battle();
    state.service_lan_hud();
    state.service_ability_notice();
    if (state.options.zoom_timing) {
        State::ZoomTimingFrame sample{};
        sample.frame = state.frames;
        sample.entry_usec = Time::get_singleton()->get_ticks_usec();
        sample.camera_state = static_cast<int>(state.seat_flight().state());
        for (std::size_t index = 0; index < sample.phase_ms.size(); ++index) {
            const double total = state.frame_phase_costs[index].milliseconds;
            sample.phase_ms[index] = total - state.zoom_previous_costs[index];
            state.zoom_previous_costs[index] = total;
        }
        state.zoom_timing_frames.push_back(sample);
    }
    const auto measured = state.measure_frame(State::FramePhase::main);
    ++state.frames;
    if (state.save_controls) state.save_controls->service();
    if (!state.options.space_cycle_proof.empty() && !state.service_space_cycle_proof()) {
        state.completed = true; state.status = "failed";
        static_cast<void>(state.write_report());
        return 2;
    }
    if (state.game && state.battle_dialog && state.galaxy && !state.fixture_enabled(GalacticHudFixture::Feature::battle_dialog)) {
        const auto frame = state.battle_dialog_frame();
        for (const auto& line : state.vote_trace.observe(frame, sim::SeatId{state.galaxy->local.seat},
                state.galaxy->local.player, frame.pending_conflict || frame.conflict || state.vote_trace_open ? galactic_view::vote_trace_utc() : std::string{}))
            UtilityFunctions::print(String(line.c_str())); // #8353
        state.vote_trace_open = frame.pending_conflict != nullptr;
        if (!state.battle_pending_publication.reuse(frame, sim::SeatId{state.galaxy->local.seat},
            state.galaxy->local.player, state.battle_metadata_generation)
            && !state.battle_summary_publication.reuse(frame, sim::SeatId{state.galaxy->local.seat},
            state.galaxy->local.player, state.acknowledged_battle_summary, state.battle_metadata_generation,
            state.presented_conflict.get())) {
            galactic_view::LiveBattleDialogNames names;
            names.bounty = galactic_view::live_campaign_bounty_namer(frame, state.battle_text);
            names.planet = [&state](const auto id) {
                const auto found = std::find_if(state.metadata.planets.begin(), state.metadata.planets.end(),
                    [&](const auto& row) { return row.id == id; });
                if (found == state.metadata.planets.end()) return std::string{};
                if (state.audio_catalog) {
                    auto planet = state.audio_catalog->resolve(found->name, data::Category::game_object);
                    if (planet) if (const auto* key = planet.value().value("Text_ID"))
                        return state.battle_text(key->value.raw_text);
                }
                return found->name;
            };
            names.side = [&state](const auto owner) {
                galactic_view::BattleDialogSide side;
                if (state.content) if (const auto* affiliation = galactic_view::affiliation_for_owner(*state.content, owner)) {
                    side.name = affiliation->faction; side.icon = affiliation->icon;
                    if (state.audio_catalog) {
                        auto faction = state.audio_catalog->resolve(affiliation->faction, data::Category::faction);
                        if (faction) if (const auto* key = faction.value().value("Text_ID")) {
                            // The faction identity stays when the text is missing or blank (#5452), never the raw key.
                            const std::string caption = state.battle_text(key->value.raw_text);
                            if (caption != key->value.raw_text && caption.find_first_not_of(" \t\r\n") != std::string::npos)
                                side.name = caption;
                        }
                    }
                    // Legacy #9305, WGUI-187: the list, faction icon and graph take the resolver colour (the option, the
                    // tutorial and the local player decide it; off it is the authored colour); the name keeps the authored one.
                    const std::array<float, 3> authored{affiliation->primary.r, affiliation->primary.g, affiliation->primary.b};
                    std::optional<std::array<float, 3>> resolved;
                    if (const auto colour = state.owner_display_colour(owner)) resolved = std::array<float, 3>{colour->r, colour->g, colour->b};
                    galactic_view::set_battle_side_colours(side, authored, resolved);
                }
                return side;
            };
            names.type = [&state](const std::string_view type) {
                const auto at = state.battle_result_types.find(std::string(type));
                return at == state.battle_result_types.end() ? galactic_view::CampaignResultType{std::string(type), false, false, 0}
                    : at->second;
            };
            names.force = [&state, info = names.type](const auto id) {
                const auto at = state.production_names.find(id);
                return at == state.production_names.end() ? std::string{} : info(at->second).name;
            };
            names.force_icon = [&state](const auto id) {
                const auto at = state.production_names.find(id);
                if (at == state.production_names.end()) return std::string{};
                const auto art = state.production_art.find(at->second);
                return art == state.production_art.end() ? std::string{} : art->second.icon;
            };
            names.force_health = [&state](const auto id) -> std::optional<float> {
                const auto at = state.production_names.find(id);
                if (at == state.production_names.end()) return std::nullopt;
                const auto art = state.production_art.find(at->second);
                return art == state.production_art.end() ? std::nullopt : art->second.max_health;
            };
            names.original_type = [&state](const auto id) {
                const auto at = state.production_names.find(id);
                return at == state.production_names.end() ? std::string{} : at->second;
            };
            names.tactical_type = [&state](const auto id) {
                const auto at = state.battle_tactical_types.find(id);
                return at == state.battle_tactical_types.end() ? std::string{} : at->second;
            };
            names.space_picture = [&state](const auto player, const bool won) {
                const auto at = state.battle_space_pictures.find(player);
                return at == state.battle_space_pictures.end() ? std::string{} : at->second[won ? 0 : 1];
            };
            names.tally = [&state](const std::uint64_t conflict) -> const galactic_view::BattleTally* {
                return state.battle_tally && state.battle_tally->conflict == conflict ? &*state.battle_tally : nullptr;
            };
            auto dialog = galactic_view::live_battle_dialog_view(frame,
                sim::SeatId{state.galaxy->local.seat}, state.galaxy->local.player, state.acknowledged_battle_summary,
                names, frame.tactical_available, state.presented_conflict.get());
            // WST-123: with no battle to show, a story land mission waiting for its Begin shows the land banner with its one
            // button; Begin plays the mission as won.
            if (dialog.phase == galactic_view::BattleDialogPhase::hidden && !frame.pending_conflict && !frame.conflict)
                if (const auto land = state.game->pending_land_mission(); land && land->invader == state.galaxy->local.player) {
                    dialog.conflict = land->request; dialog.story_land_request = land->request;
                    dialog.phase = galactic_view::BattleDialogPhase::choice;
                    dialog.pending_land = true; dialog.single_button = true;
                    dialog.involved = true; dialog.local_invader = true; dialog.choice_ready = true;
                    dialog.fight_allowed = true; dialog.tactical_available = true;
                    dialog.planet = names.planet(land->planet);
                    dialog.sides = {names.side(land->defender), names.side(land->invader)};
                }
            galactic_view::show_tactical_refusal(dialog, frame.tactical_refusal);
            if (dialog.phase == galactic_view::BattleDialogPhase::choice)
                state.battle_dialog->forecast_status(dialog.conflict, state.battle_pending_publication.forecast_status());
            state.forecast_opposition(dialog, frame);
            state.battle_dialog->present(std::move(dialog));
        }
    }
    state.service_full_movie(delta);
    state.service_battle_dialog(delta);
    state.service_campaign_score();
    state.service_campaign_switch();
    state.sync_net_perf(delta);
    state.sync_perf_overlay();
    if (state.leave_requested) {
        state.completed = true; state.status = "menu-exit";
        static_cast<void>(state.write_report());
        return std::nullopt;
    }
    if (state.score_destination && *state.score_destination != platform::CampaignScoreDestination::none) {
        // The exit/continuation request of #2837's score callback is only published: the
        // mode finishes (inert from the next frame, report written) and keeps running, and the
        // host decides what the destination means (`score_destination()`).
        state.completed = true; state.status = "score-exit";
        static_cast<void>(state.write_report());
        return std::nullopt;
    }
    if (state.audio) state.audio->service(delta, state.camera, state.paused, state.speech_paused());
    state.service_story_speech();
    state.service_conflict_zoom();
    if (state.game && (state.audio || state.approach_label)) {
        const auto events = state.game->galactic_events_after(state.audio_event_cursor, sim::SeatId{state.galaxy->local.seat});
        // WGP-187: notifications can be newer than the frame already drawn.
        // Read after the event batch so merged fleet membership is current.
        const auto audio_snapshot = state.game->frame(sim::SeatId{state.galaxy->local.seat}).latest;
        if (events.incomplete) ++state.audio_event_gaps;
        if (audio_snapshot && audio_snapshot->production())
            for (const auto& planet : audio_snapshot->production()->planets)
                for (const auto& queue : planet.queues)
                    for (const auto& entry : queue)
                        if (entry.builder == state.galaxy->local.player) state.local_builds.insert(entry.build_id);
        // WGEP-95: a queue front whose remaining seconds changed requests its type's countdown speech, for any builder and
        // whatever the payment mode (the original calls the helper on every serviced front; a front suspended for lack of
        // credits does not change and so asks nothing). The first sample compares with the full duration.
        if (state.audio && audio_snapshot && audio_snapshot->production()) {
            const auto seconds = [](const sim::math::Fixed value) {
                return static_cast<float>(static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale));
            };
            ++state.countdown_pass;
            for (const auto& planet : audio_snapshot->production()->planets)
                for (const auto& queue : planet.queues) {
                    if (queue.empty()) continue;
                    const auto& front = queue.front();
                    const float remaining = seconds(front.last_remaining);
                    const auto [last, first] = state.countdown_remaining.try_emplace(front.build_id,
                        GalacticMode::State::CountdownSample{seconds(front.full_seconds), 0});
                    last->second.seen = state.countdown_pass;
                    if (last->second.remaining == remaining) continue;
                    if (const auto name = state.production_names.find(front.type); name != state.production_names.end())
                        state.audio->build_countdown(name->second, last->second.remaining, remaining);
                    last->second.remaining = remaining;
                    static_cast<void>(first);
                }
            std::erase_if(state.countdown_remaining, [&](const auto& row) { return row.second.seen != state.countdown_pass; });
        }
        // WGM-76: the capture bonus paid to the local player in this batch, by planet (the stock text then adds the amount).
        std::set<sim::galactic::PlanetId> bonus_planets;
        for (const auto& published : events.events)
            if (published.feedback && published.feedback->player == state.galaxy->local.player
                && published.feedback->kind == sim::galactic::GalacticFeedbackNotice::Kind::capture_reward)
                bonus_planets.insert(published.feedback->planet);
        for (const auto& published : events.events) {
            if (published.feedback && published.feedback->player == state.galaxy->local.player
                && published.feedback->kind == sim::galactic::GalacticFeedbackNotice::Kind::enemy_approaching)
                state.enqueue_approach(published.feedback->planet);
            // WGUI-187-S8 (legacy #9823): a hero ability result or a planetary revolt queues its advisor line.
            if (published.feedback && published.feedback->kind == sim::galactic::GalacticFeedbackNotice::Kind::advisor_line)
                state.enqueue_ability_line(*published.feedback);
            // WGCH-09/128, WGM-81: the local owner's corruption voices the chosen slot's authored speech: success (direct begin
            // or mission success), failure (mission failure) and commencing (mission accepted).
            if (state.audio && state.content && published.feedback && published.feedback->player == state.galaxy->local.player)
                if (const auto art = state.content->art.find(published.feedback->planet); art != state.content->art.end()) {
                    const std::string_view voice = galactic_view::corruption_voice_event(art->second, published.feedback->kind, published.feedback->slot);
                    state.audio->corruption_success_speech(voice);
                    // SND-69: the outcome's hologram plays in the galactic movie slot, looping, while its speech is queued or playing.
                    if (const auto hologram = galactic_view::corruption_hologram(art->second, published.feedback->kind, published.feedback->slot);
                        !hologram.empty() && !voice.empty() && state.galactic_movie_bone && state.command_bar && state.filesystem)
                        state.galactic_movie.play(*state.filesystem, hologram, true, *state.galactic_movie_bone, *state.command_bar,
                            hud_bink_factory(state.options.game_root), hud_bink_note, voice);
                    // WGP-206: a slot without an authored commencing speech starts the faction's own commencing cue instead.
                    if (const auto cue = audio::galactic_corruption_commencing_sound(*published.feedback, state.galaxy->local.player, voice))
                        state.audio->sound(*cue);
                }
            // WGM-136: the local owner's due hero placement requests the scheduled type's own respawn cue.
            if (state.audio && published.feedback)
                if (const auto type = audio::galactic_hero_respawn_type(*published.feedback, state.galaxy->local.player))
                    if (const auto name = state.production_names.find(*type); name != state.production_names.end())
                        state.audio->hero_respawned(name->second);
            // WGCH-134: a neutralization's own type sounds, each for the one player its notice names. WGCH-128/207: a siphon's and a
            // direct corruption's activation, for every human player. A 3D event plays at the planet, those two only for a listener who sees the bearer there.
            if (state.audio && state.audio_catalog && published.feedback)
                if (const auto sound = audio::galactic_type_sound(*published.feedback, state.galaxy->local.player)) {
                    const auto name = state.production_names.find(sound->type);
                    const auto planet = std::find_if(state.galaxy->planets.begin(), state.galaxy->planets.end(),
                        [&](const auto& row) { return row.id == published.feedback->planet; });
                    const sim::galactic::GalacticAbilityProfile* profile = nullptr;
                    if (state.galaxy_setup.ability_host)
                        for (const auto& row : state.galaxy_setup.ability_host->profiles) if (row.type == sound->type) { profile = &row; break; }
                    const bool seen = !sound->bearer_owner || (audio_snapshot && galactic_view::unit_seen_at(*audio_snapshot,
                        state.galaxy->local.player, sound->bearer_owner, sound->type, published.feedback->planet));
                    if (name != state.production_names.end() && planet != state.galaxy->planets.end())
                        state.audio->ability_sound(galactic_view::load_type_sound(*state.audio_catalog, *sound, name->second, profile),
                            {planet->position.x, planet->position.y, planet->position.z}, seen);
                }
            if (state.audio) {
                const auto cue_player = audio::galactic_cue_player(published.feedback, state.galaxy->local.player);
                const auto* actor = cue_player != state.galaxy->local.player && state.content
                    ? galactic_view::affiliation_for_owner(*state.content, cue_player) : nullptr;
                state.audio->consume(published, state.galaxy->local.player, actor ? std::string_view(actor->faction) : std::string_view());
            }
            using Kind = sim::galactic::GalacticEventKind;
            const auto& event = published.event;
            if (!published.feedback && !published.construction_options_player && event.kind == Kind::planet_owner_changed) {
                // Every change of a planet's political control is announced, whoever holds it and whether or not the local
                // observer can see it (no visibility gate in the original). The old owner is the one captured at the event.
                std::optional<std::int64_t> bonus;
                if (bonus_planets.count(event.subject) && audio_snapshot && audio_snapshot->control())
                    for (const auto& row : audio_snapshot->control()->planets)
                        if (row.planet == event.subject) { bonus = row.capture_reward.trunc_to_integer(); break; }
                const std::optional<sim::galactic::PlayerId> new_owner = event.value ? std::optional(static_cast<sim::galactic::PlayerId>(event.value)) : std::nullopt;
                state.enqueue_owner_change(event.subject, published.previous_owner, new_owner, bonus);
            }
            if (state.audio && event.kind == Kind::corruption_removal_started && state.galaxy_setup.ability_host
                && std::find(state.galaxy->local.faction_seats.begin(), state.galaxy->local.faction_seats.end(),
                    event.producer.value) != state.galaxy->local.faction_seats.end()) {
                const auto& profiles = state.galaxy_setup.ability_host->profiles;
                const auto profile = std::find_if(profiles.begin(), profiles.end(), [&](const auto& row) { return row.type == event.value; });
                const auto planet = std::find_if(state.galaxy->planets.begin(), state.galaxy->planets.end(), [&](const auto& row) { return row.id == event.subject; });
                if (profile != profiles.end() && profile->removal && planet != state.galaxy->planets.end()) {
                    const auto& point = planet->position;
                    state.audio->ability_sound(profile->removal->activation_sfx, {point.x, point.y, point.z});
                }
            }
            if (event.kind == Kind::production_started && event.producer == sim::SeatId{state.galaxy->local.seat})
                state.local_builds.insert(event.sequence);
            // WGP-18 (legacy #9821): every accepted departure plays the GUI jump sound for the local owner, the tutorial player, or when the
            // fleet is visible to the local player (held until it is drawn travelling).
            if (state.audio && event.kind == Kind::movement_begin && audio_snapshot) {
                const auto fleets = audio_snapshot->fleets();
                const auto fleet = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == event.subject; });
                if (fleet != fleets.end()) {
                    const bool own = viewer::galactic::jump_heard_at_once(fleet->owner, state.galaxy->local.player, state.content && state.content->tutorial);
                    viewer::galactic::announce_jump_departure(state.jump_sound, fleet->id, own, [&](const std::string_view name) { state.audio->ui_sound(name); });
                }
            }
            // WGP-181 / WGM-07 policy: confirm accepted local moves, including paused departures.
            if (state.audio && event.kind == Kind::movement_begin && event.producer == sim::SeatId{state.galaxy->local.seat}
                && audio_snapshot) {
                const auto fleets = audio_snapshot->fleets();
                const auto fleet = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == event.subject; });
                if (fleet != fleets.end()) {
                    std::vector<std::string> types;
                    for (const auto& member : audio::galactic_fleet_move_members(fleet->members, audio_snapshot->movement()))
                        if (const auto name = state.production_names.find(member.type); name != state.production_names.end())
                            types.push_back(name->second);
                    state.audio->fleet_move(types);
                }
            }
            if (event.kind != Kind::production_completed && event.kind != Kind::production_cancelled) continue;
            // WGEP-96/WGP-63: completion uses the recorded builder; an explicit
            // cancellation also knows its supplying player.
            const bool tracked_builder = state.local_builds.erase(event.sequence) > 0;
            // WGEP-96: an explicit cancellation uses its supplying player.
            // An entry can disappear before the first observer queue sample.
            const bool local_cancel = event.kind == Kind::production_cancelled
                && std::find(state.galaxy->local.faction_seats.begin(), state.galaxy->local.faction_seats.end(),
                    event.producer.value) != state.galaxy->local.faction_seats.end();
            const bool local = tracked_builder || local_cancel;
            const auto name = state.production_names.find(static_cast<sim::galactic::TypeId>(event.value));
            // WGEP-172: the finished type's authored music, whoever built it (no local-player test in the original).
            if (state.audio && name != state.production_names.end() && event.kind == Kind::production_completed)
                state.audio->build_completed_music(name->second);
            if (state.audio && name != state.production_names.end())
                state.audio->build(event.kind == Kind::production_completed ? audio::GalacticBuildCue::completed
                    : audio::GalacticBuildCue::stopped, name->second, local);
        }
        state.audio_event_cursor = events.through;
    }
    state.service_battle_advisor();
    state.service_advisor_hints();
    state.service_approach(delta);
    if (state.game && state.options.synthetic_battle && state.process_handoff(delta)) return std::nullopt;
    if (state.game && !state.options.synthetic_battle && state.process_battle_transition(delta)) return std::nullopt;
    // The diagnostic clock traverses long stock idle clips deterministically.
    // Live and paused presentation keep their ordinary clock semantics.
    // Only the ordinary interactive frame reaches apply_camera(); a proof or a zoom probe returns or places the camera itself.
    const bool hud_follows = state.interactive && state.options.space_cycle_proof.empty() && state.options.zoom_probe_planet == 0;
    // The load's last picture stays up until the campaign's scripts have placed the start fleets, so the galaxy never shows
    // without them. A heavy mod needs seconds for that; elsewhere those ticks are over before this first frame. Past the
    // limit the galaxy shows as it is.
    if (state.load_trace_frames == 1 && state.game && state.interactive && !state.options.lan_match) {
        const core::gc_load::Scope opening("gc.wait_for_opening");
        static_cast<void>(state.game->wait_for_opening(std::chrono::seconds(10)));
    }
    const bool refreshed = state.failure.empty() && state.refresh_game(hud_follows);
    const bool station_changed = refreshed && state.service_station_rotation(delta);
    if (!refreshed || !state.failure.empty()
        || !state.advance_animation(state.options.zoom_probe_planet ? 0.5 : delta)) {
        state.completed = true;
        state.status = "failed";
        static_cast<void>(state.write_report());
        return 2;
    }
    // A cycle capture can wait at a pending battle while the live galaxy has
    // already published discovery. Present it before waiting, just as load does.
    if (!state.options.space_cycle_proof.empty()
        && (state.cycles.empty() || !state.proof_summary_acknowledged
            || (state.battle_dialog && state.battle_dialog->visible()))) {
        // #9377: an interactive Begin waits for the camera's conflict zoom (ConflictZoomDone). The camera is serviced only by the
        // interactive block below, which this early return skips, so a running battle zoom would never finish and the session
        // would wait for its report for good. Service the flight (and its pose/fade) while the zoom runs, and a planet flight
        // the player started before the prompt (#10158: Begin from a planet close-up).
        const auto camera_state = state.seat_flight().state();
        if (state.interactive && (state.seat_flight().battle_zoom_active()
                || camera_state == galactic_view::CameraState::inward || camera_state == galactic_view::CameraState::outward)) {
            state.seat_flight().service(Time::get_singleton()->get_ticks_msec());
            state.apply_camera();
            state.submit(); // WGUI-60/62: a planet view changes the target's authored mesh set
        }
        return std::nullopt;
    }
    if (state.options.zoom_probe_planet != 0) {
        const auto planet = std::find_if(state.galaxy->planets.begin(), state.galaxy->planets.end(),
            [&](const auto& value) { return value.id == state.options.zoom_probe_planet; });
        if (planet == state.galaxy->planets.end() || !state.planet_models.at(planet->id)) {
            state.failure = "zoom probe requires a drawn planet";
            close();
            return 2;
        }
        const auto before = state.zoom_pose();
        const auto authored_before = state.zoom_pose(true);
        const auto previous = state.active_planet_alternate;
        if (state.frames == 30 || state.frames == 150) static_cast<void>(state.seat_flight().zoom_in(*planet, true));
        if (state.frames == 90) static_cast<void>(state.seat_flight().zoom_out());
        state.seat_flight().service(state.frames * 20);
        state.apply_camera();
        state.submit();
        const auto after = state.zoom_pose();
        const auto authored_after = state.zoom_pose(true);
        if (previous != state.active_planet_alternate && before && after)
            state.zoom_samples.push_back({state.frames, state.animation_time, state.active_planet_alternate, *before, *after,
                authored_before.value_or(*before), authored_after.value_or(*after)});
        if (state.frames < 210) return std::nullopt;
    }
    if (state.interactive) {
        if (state.map_input.delay) {
            const auto planets = state.selection_planets();
            state.apply_selection(state.map_input.service_deferred(planets, state.seat_flight().state()));
        }
        state.seat_flight().service(Time::get_singleton()->get_ticks_msec());
        float right = 0.0F;
        float forward = 0.0F;
        const auto* saved = ActiveSettings::get();
        for (const auto& [key, pan] : state.held) {
            using presentation::ui::CameraPan;
            if (pan == CameraPan::left) right -= 1.0F;
            if (pan == CameraPan::right) right += 1.0F;
            if (pan == CameraPan::forward) forward += 1.0F;
            if (pan == CameraPan::back) forward -= 1.0F;
        }
        // #5990: warp the held scroll cursor back each frame; any reason the feed is off ends the drag.
        // A hold with no drag flag is stale (the save menu, a dialog or a panel cleared the flags): end it.
        if (::eawr::viewer::camera_input::drag_hold_step(state.scrolling || state.orbiting,
                state.scroll_hold.active(), false, false, false) == ::eawr::viewer::camera_input::DragHold::end) {
            state.scroll_hold.end();
        }
        const bool drag_held = (state.scrolling || state.orbiting) && state.scroll_hold.active();
        const auto hold_step = ::eawr::viewer::camera_input::hold_step(drag_held, feed_allowed);
        if (hold_step == ::eawr::viewer::camera_input::HoldStep::release) {
            state.scrolling = state.map_input.held_scroll = false;
            state.orbiting = state.map_input.held_rotate = false;
            state.scroll_hold.end();
        } else if (hold_step == ::eawr::viewer::camera_input::HoldStep::warp) {
            const auto& anchor = *state.scroll_hold.anchor();
            state.host->get_viewport()->warp_mouse(Vector2(anchor[0], anchor[1]));
            state.scroll_hold.note_warp();
        }
        // A stale hold (a drag flag cleared by a path that did not end it) must not switch edge scroll off.
        // WGUI-140/141: with the Strategic_* constants present the pointer feeds the shared strategic calculator below;
        // without them (a mod that drops one) the project's digital edge step and key pan stay.
        const bool strategic = state.strategic_scroll_constants.has_value();
        float pointer_x = 0.0F, pointer_y = 0.0F;
        bool pointer_scroll = false;
        if (feed_allowed && state.edge_scroll_constants && !drag_held) {
            const auto point = polled_pointer(*state.host);
            if (strategic) {
                pointer_x = static_cast<float>(point.x);
                pointer_y = static_cast<float>(point.y);
                pointer_scroll = true;
            } else {
                const auto edge = presentation::camera::edge_scroll(*state.edge_scroll_constants, point.x, point.y,
                    static_cast<float>(state.camera.width), static_cast<float>(state.camera.height));
                if (edge) {
                    if (right == 0.0F) right = static_cast<float>(edge.value().axis_x);
                    if (forward == 0.0F) forward = -static_cast<float>(edge.value().axis_y);
                }
            }
        }
        const bool pan_locked = state.story_hud.scroll_locked(); // SCROLL_LOCK (WST-75): the story locks the map pan
        if (pan_locked) right = forward = 0.0F;
        state.advance_tour(delta); // #6291: the tour's clock; a tour owns the camera, so the pan keys do nothing meanwhile
        if (state.tour) right = forward = 0.0F;
        if (strategic) {
            if (pan_locked || state.tour) {
                state.strategic_scroll_state = {};
            } else {
                presentation::camera::StrategicScrollInput input;
                input.cursor_x = pointer_x;
                input.cursor_y = pointer_y;
                input.width = static_cast<float>(state.camera.width);
                input.height = static_cast<float>(state.camera.height);
                input.pointer_scroll = pointer_scroll;
                input.fullscreen = saved && !saved->video.windowed;
                input.key_right = right > 0.0F ? 1 : (right < 0.0F ? -1 : 0);
                input.key_forward = forward > 0.0F ? 1 : (forward < 0.0F ? -1 : 0);
                input.profile_scale = saved ? saved->gameplay.scroll_speed() : 1.0;
                input.delta_seconds = delta;
                const auto step = presentation::camera::strategic_scroll_step(*state.strategic_scroll_constants, input,
                    state.strategic_scroll_state);
                if (step.right != 0.0 || step.forward != 0.0)
                    state.seat_flight().pan(*state.galaxy, static_cast<float>(step.right), -static_cast<float>(step.forward));
            }
        } else if (right != 0.0F || forward != 0.0F) {
            // GMC_InitialPullbackDistance supplies the scale for the project keyboard-pan binding.
            const float step = state.camera_constants.initial_pullback * keyboard_pan_fraction
                * static_cast<float>(std::clamp(delta, 0.0, keyboard_pan_max_delta));
            state.seat_flight().pan(*state.galaxy, right * step, -forward * step);
        }
        state.apply_camera();
        state.submit(); // WGUI-60/62: camera state changes the target's authored mesh set.
        if (!state.update_routes()) {
            state.status = "failed";
            state.completed = true;
            static_cast<void>(state.write_report());
            return 2;
        }
        state.draw_ping_markers();
        return std::nullopt;
    }
    if (station_changed && state.options.zoom_probe_planet == 0) state.submit();
    if (!state.update_routes()) {
        state.status = "failed";
        state.completed = true;
        static_cast<void>(state.write_report());
        return 2;
    }
    state.draw_ping_markers();
    // Presented frames before the capture, so shaders and textures are live.
    if (state.game && !state.options.synthetic_battle && !state.paused) {
        if (state.options.all_ai_capture) {
            // One completed publication at a time: event owners and per-minute state cannot be skipped.
            if (!state.displayed_snapshot || state.capture_metrics.observed_session_tick < state.proof_requested_tick)
                return std::nullopt;
            const auto target = std::min(state.proof_capture_frame, state.options.simulation_ticks);
            if (state.displayed_snapshot->clock().galactic_frame < target) {
                state.proof_requested_tick = state.capture_metrics.observed_session_tick + 1;
                state.game->advance_to(state.proof_requested_tick);
                return std::nullopt;
            }
        } else {
            state.game->advance_to(state.options.simulation_ticks);
            if (state.game->completed_tick() < state.options.simulation_ticks) return std::nullopt;
            // WGM-217: a capture focused on a planet shows it as opened, so its first orbit slot merges once, one tick later.
            if (state.options.focus_planet != 0 && !state.focus_merged && state.displayed_snapshot) {
                state.focus_merged = true;
                if (state.merge_home_fleets(state.options.focus_planet)) ++state.options.simulation_ticks;
                return std::nullopt;
            }
        }
    }
    // The capture focus is an explicit selection intent. A named campaign's
    // initial publication may precede discovery; retry through the ordinary
    // discovery gate once the requested simulation publication reaches the HUD.
    if (state.options.focus_planet != 0 && state.map_input.selected != state.options.focus_planet) {
        const auto planets = state.selection_planets();
        state.apply_selection(state.map_input.select(planets, state.options.focus_planet, state.seat_flight().state()));
    }
    if (state.warmup > 0) {
        --state.warmup;
        return std::nullopt;
    }
    // The advanced map's marker table loads off-thread; a capture of it waits for the table.
    if (state.options.advanced_map && state.marker_load.valid()) return std::nullopt;
    const bool proof_more = state.options.all_ai_capture
        && state.displayed_snapshot->clock().galactic_frame < state.options.simulation_ticks;
    state.completed = !proof_more;
    auto captured = state.capture_renderer->capture(state.camera);
    if (!captured) {
        state.failure = core::format_diagnostic(captured.error());
    } else if (const std::string problem = capture_size_problem(captured.value(), state.camera);
               !problem.empty() && !resize_hook_requested()) {
        state.failure = problem;
    } else {
        const std::vector<std::byte>& png = captured.value().png_bytes;
        state.capture_sha256 = hash_bytes(png);
        state.capture_width = captured.value().width;
        state.capture_height = captured.value().height;
        std::error_code error;
        if (!state.options.capture_path.parent_path().empty()) {
            std::filesystem::create_directories(state.options.capture_path.parent_path(), error);
        }
        auto path = state.options.capture_path;
        if (state.options.all_ai_capture) {
            const auto frame = state.displayed_snapshot->clock().galactic_frame;
            path = path.parent_path() / (path.stem().string() + "-frame-" + std::to_string(frame) + ".png");
            state.ai_capture_frames.push_back(frame);
        }
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        if (!output) state.failure = "the capture PNG could not be written";
    }
    if (proof_more && state.failure.empty()) {
        state.proof_capture_frame += 1800;
        state.warmup = 2;
        return std::nullopt;
    }
    if (state.ai_activity && !state.options.all_ai_capture && state.displayed_snapshot)
        state.capture_metrics.sample(*state.displayed_snapshot); // end checkpoint
    if (!proof_more) capture_galactic_memory(state, "steady", false);
    if (state.options.all_ai_capture) {
        state.capture_metrics.sample(*state.displayed_snapshot);
        state.game->stop();
        const auto hashes = state.game->tick_hashes();
        if (!hashes.empty()) state.capture_metrics.end_state_hash = hashes.back();
    }
    state.status = state.failure.empty() ? "captured" : "failed";
    const bool written = state.write_report();
    return state.failure.empty() && written ? 0 : 2;
}

void GalacticMode::observe_pointer(const Ref<InputEvent>& event) {
    if (!state_ || !state_->host) return;
    // A campaign battle takes the pointer as a standalone battle does from the host: what is under it decides the battle's
    // pointer (CU-07 and the rest) and its hover.
    if (state_->tactical) {
        state_->tactical->observe_pointer(event, input_focus(*state_->host->get_viewport()));
        return;
    }
    if (const auto* mouse = Object::cast_to<InputEventMouse>(event.ptr())) state_->world_pointer = mouse->get_position();
    // WST-140: a left or right press, wherever it lands, reaches the plots before any control takes it.
    if (const auto* press = Object::cast_to<InputEventMouseButton>(event.ptr()); press && press->is_pressed()
        && !press->is_double_click()
        && (press->get_button_index() == MOUSE_BUTTON_LEFT || press->get_button_index() == MOUSE_BUTTON_RIGHT))
        state_->raise_story_generic(sim::galactic::story::click_generic);
    if (!state_->planet_search || state_->loading || input_focus(*state_->host->get_viewport()).modal_open) return;
    state_->planet_search->observe_pointer(event);
}

void GalacticMode::input(const Ref<InputEvent>& event) {
    State& state = *state_;
    if (state.full_movie_cursor) { // WST-73: the movie takes every input
        if (const auto* key = Object::cast_to<InputEventKey>(event.ptr())) state.story_movie_key(*key);
        if (!state.tactical) cancel_input(); // a battle's camera would stay unfocused
        state.host->get_viewport()->set_input_as_handled();
        return;
    }
    // #10014: the debug ID viewer's copy chord (Ctrl+Shift+C). Only noted here; the HUD service copies when an id is hovered and shown.
    if (const auto* pressed = Object::cast_to<InputEventKey>(event.ptr()); pressed != nullptr && debug_id_copy_pressed(*pressed))
        state.debug_id_copy_requested = true;
    if (state.build_tray) state.build_tray->note_world_event(event); // #8029: counted for the report, no effect
    // #4031: the performance overlay's key (F3), in any galactic run; nothing else sees it.
    if (const auto* pressed = Object::cast_to<InputEventKey>(event.ptr());
        pressed != nullptr && pressed->is_pressed() && !pressed->is_echo() && !pressed->is_shift_pressed()
        && !pressed->is_ctrl_pressed() && !pressed->is_alt_pressed() && !pressed->is_meta_pressed()
        && (pressed->get_physical_keycode() != KEY_NONE ? pressed->get_physical_keycode() : pressed->get_keycode())
            == KEY_F3) {
        state.set_perf_overlay(state.perf == nullptr || !state.perf->shown());
        return;
    }
    // #8058 P6: Shift+F3 writes a perf capture (the last seconds of the telemetry rings) when a telemetry feed is on;
    // without one it does nothing. Never an options entry: a developer chord.
    if (const auto* pressed = Object::cast_to<InputEventKey>(event.ptr());
        pressed != nullptr && pressed->is_pressed() && !pressed->is_echo() && pressed->is_shift_pressed()
        && !pressed->is_ctrl_pressed() && !pressed->is_alt_pressed() && !pressed->is_meta_pressed()
        && (pressed->get_physical_keycode() != KEY_NONE ? pressed->get_physical_keycode() : pressed->get_keycode())
            == KEY_F3) {
        core::perf_diag::FeedWriter::request_capture_active();
        return;
    }
    if (state.campaign_score && state.campaign_score->visible()) {
        // WGP-37/111: the score is modal and topmost; Escape acts like its button. WGP-109: while the credits roll,
        // Escape or Space goes to the movie first, which consumes it (even when Cannot_Skip forbids the stop).
        const auto* key = Object::cast_to<InputEventKey>(event.ptr());
        if (key && key->is_pressed() && !key->is_echo()) {
            const bool escape = key->get_keycode() == KEY_ESCAPE;
            if ((escape || key->get_keycode() == KEY_SPACE) && state.campaign_score->movie_key()) {}
            else if (escape) state.campaign_score->activate_quit(true);
        }
        cancel_input();
        return;
    }
    // SK-ARR-06, RP-12: the arrival and the retreat cinematic ignore every input, so Escape, quick save and quick load wait for
    // it (the menu, if already open, keeps working). The event is dropped without cancel_input(): that would unfocus the
    // battle camera, and nothing refocuses it when the cinematic ends (held keys were already cleared when the cinematic took the camera).
    const bool arrival = state.tactical && state.tactical->arrival_cinematic_active();
    if (galactic_view::cinematic_drops_input(arrival, state.tactical && state.tactical->retreat_cinematic_active(),
            state.save_controls && state.save_controls->visible())) {
        if (arrival) ++state.arrival_dropped_events;
        return;
    }
    // WST-122: while a story cinematic runs in the battle, Escape goes to the battle's story, not to the game menu.
    if (state.tactical && state.tactical->story_cinematic_active() && !(state.save_controls && state.save_controls->visible()))
        if (const auto* key = Object::cast_to<InputEventKey>(event.ptr()); key && key->get_keycode() == KEY_ESCAPE) {
            state.tactical->input(event);
            return;
        }
    // #9382: Escape first drops an armed galaxy ping, as in battle; the game menu opens on the next press.
    if (state.ping_gate.armed && !state.tactical && !(state.save_controls && state.save_controls->visible()))
        if (const auto* key = Object::cast_to<InputEventKey>(event.ptr());
            key && key->is_pressed() && !key->is_echo() && key->get_keycode() == KEY_ESCAPE) {
            state.ping_gate.cancel();
            return;
        }
    if (state.save_controls && state.save_controls->input(event)) return;
    if (state.retreat_dialog_open) { cancel_input(); return; }
    if (state.tactical) { state.tactical->input(event); return; }
    if (state.loading) return;
    if (state.battle_dialog && state.battle_dialog->visible()) {
        const auto* mouse = Object::cast_to<InputEventMouse>(event.ptr());
        if (state.battle_dialog->view().phase != galactic_view::BattleDialogPhase::choice) { cancel_input(); return; }
        // WGUI-171: blocking the prompt's mouse surface must not release a held camera key.
        if (mouse && state.battle_dialog->blocks_world(mouse->get_position())) {
            static_cast<void>(pointer_left());
            return;
        }
    }
    if (state.hero_menu.blocker && state.hero_menu.blocker->is_visible_in_tree()) { cancel_input(); return; }
    if (state.weapon_menu.blocker && state.weapon_menu.blocker->is_visible_in_tree()) { cancel_input(); return; }
    if (state.corruption_menu.blocker && state.corruption_menu.blocker->is_visible_in_tree()) { cancel_input(); return; }
    if (!state.interactive || state.completed || event.is_null() || !state.galaxy) return;
    if (!state.map_input.gates.world_allowed()) return;
    if (state.map_input.gates.tutorial_locked) { cancel_input(); return; }
    // PS-05: the search owns text/navigation through the kit controls. The
    // window remains usable while paused, but never opens over a prompt/tour.
    if (state.planet_search && state.planet_search->pointer_inside()) return;
    if (const auto* key = Object::cast_to<InputEventKey>(event.ptr()); key && state.host && key->is_pressed() && !key->is_echo()) {
        const auto chord = presentation::ui::effective_key(player_keys(), "PLACE_BEACON");
        const auto focus = input_focus(*state.host->get_viewport());
        if (chord && *chord == key_map_chord(*key) && !focus.text_focus && !focus.modal_open
            && !state.tour && !state.camera_modal_open() && state.ping_lifetime) {
            if (state.ping_gate.armed) state.ping_gate.cancel_by_control();
            else {
                const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
                static_cast<void>(state.ping_gate.arm(now));
            }
            return;
        }
    }
    // The players list uses the shared, rebindable Player List action.
    if (const auto* key = Object::cast_to<InputEventKey>(event.ptr());
        key && key->is_pressed() && !key->is_echo() && !key->is_meta_pressed()
        && state.lan_roster.board.available() && !state.lan_roster.ended && !state.tour && !state.camera_modal_open()) {
        const auto* settings = ActiveSettings::get();
        static const presentation::ui::PlayerSettings defaults{};
        const auto chord = presentation::ui::effective_key(settings ? *settings : defaults, "TOGGLE_PLAYER_LIST");
        const auto focus = input_focus(*state.host->get_viewport());
        if (chord && *chord == key_map_chord(*key) && !focus.text_focus && !focus.modal_open) {
            cancel_input();
            state.toggle_lan_roster();
            return;
        }
    }
    if (const auto* key = Object::cast_to<InputEventKey>(event.ptr());
        key && key->is_pressed() && !key->is_echo() && key->is_ctrl_pressed()
        && !key->is_shift_pressed() && !key->is_alt_pressed() && !key->is_meta_pressed()
        && key->get_keycode() == KEY_F && !state.tour && !state.camera_modal_open()) {
        cancel_input();
        state.open_planet_search();
        return;
    }
    // GBT-07: the build tray key (default Tab, Options > Controls) opens and closes the tray like its handle: one key,
    // no modifiers. It does nothing while a modal (menu, save dialog, battle result) is open; a pending battle choice leaves it live (#8665), while any UI control holds
    // keyboard focus (the planet search, chat, a list), during the cinematic tour, or while no handle is shown; then
    // the key goes on as before. A used key is consumed so it does not also move UI focus.
    if (const auto* key = Object::cast_to<InputEventKey>(event.ptr()); key && state.build_tray && state.host
        && key->is_pressed() && !key->is_echo() && !key->is_ctrl_pressed() && !key->is_shift_pressed()
        && !key->is_alt_pressed() && !key->is_meta_pressed() && !state.tour && !state.galaxy_modals().blocks_build_tray()) {
        auto* viewport = state.host->get_viewport();
        if (!input_focus(*viewport).modal_open && viewport->gui_get_focus_owner() == nullptr
            && state.build_tray->toggle_from_key(
                key->get_physical_keycode() != KEY_NONE ? key->get_physical_keycode() : key->get_keycode())) {
            viewport->set_input_as_handled();
            return;
        }
    }
    // MISSION_HOLOCRON: the mission summary, as the holocron button opens it. The build tray's key comes first (KM-I6).
    if (const auto* key = Object::cast_to<InputEventKey>(event.ptr()); key && state.host && key->is_pressed()
        && !key->is_echo() && !key->is_meta_pressed() && !state.tour && !state.camera_modal_open()
        && state.story_summary && state.story_summary->has_goals()) {
        const auto bound = presentation::ui::effective_key(player_keys(), "MISSION_HOLOCRON");
        auto* viewport = state.host->get_viewport();
        if (bound && *bound == key_map_chord(*key) && !input_focus(*viewport).modal_open
            && viewport->gui_get_focus_owner() == nullptr) {
            cancel_input();
            state.press_command_control("b_story_arc_g");
            viewport->set_input_as_handled();
            return;
        }
    }
    if (state.tour_input(event)) return; // #6291 (GCT-08): the tour takes the mouse events that end it, or ignores small pointer moves
    const auto* wheel_button = Object::cast_to<InputEventMouseButton>(event.ptr());
    const bool wheel = wheel_button && (wheel_button->get_button_index() == MOUSE_BUTTON_WHEEL_UP
        || wheel_button->get_button_index() == MOUSE_BUTTON_WHEEL_DOWN);
    // GUI wheel consumers have already handled their events. An unused wheel
    // may zoom over the shell; clicks and held pointer motion still belong to it.
    if (const auto* mouse = Object::cast_to<InputEventMouse>(event.ptr());
        mouse && !wheel && state.hud && pointer_over_panel(*state.hud, mouse->get_position())) {
        state.scrolling = state.orbiting = false;
        state.right_click.cancel();
        state.scroll_hold.end();
        state.map_input.held_scroll = state.map_input.held_rotate = false;
        return;
    }
    auto& flight = state.seat_flight();
    if (const auto* key = Object::cast_to<InputEventKey>(event.ptr())) {
        const std::int64_t code = key->get_physical_keycode() != KEY_NONE
            ? key->get_physical_keycode() : key->get_keycode();
        const auto chord = key_map_chord(*key);
        if (key->is_pressed()) {
            // WGUI-138: the CAMERA_HOME key (default Home) goes to the home planet.
            const auto home = presentation::ui::effective_key(player_keys(), "CAMERA_HOME");
            const bool goes_home = home && *home == chord;
            // WGUI-146: NEXT_UNIT and PREV_UNIT (default F and D) step through the player's own planets or the others.
            const auto next_unit = presentation::ui::effective_key(player_keys(), "NEXT_UNIT");
            const auto previous_unit = presentation::ui::effective_key(player_keys(), "PREV_UNIT");
            const bool steps_back = previous_unit && *previous_unit == chord;
            const bool steps = (steps_back || (next_unit && *next_unit == chord)) && !key->is_meta_pressed();
            // #6291 (GCT-09): while a tour plays the camera keys (home, Home, Page Up/Down, the planet steps) change neither selection nor camera.
            if (state.tour && (goes_home || steps || code == KEY_HOME || code == KEY_PAGEUP || code == KEY_PAGEDOWN)) return;
            // KM-B6: the scroll rows come first, as the lower rows do; a letter with the system key held scrolls nothing.
            const auto pan = presentation::ui::camera_pan(player_keys(), chord);
            if (pan && (!key->is_meta_pressed() || chord.key.size() > 1)) state.held.insert_or_assign(code, *pan);
            else if (goes_home) {
                const auto planets = state.input_planets();
                galactic_view::ObjectId leader_planet{};
                if (!state.map_input.home && state.content && state.displayed_snapshot) {
                    const auto type = galactic_view::home_leader_type(*state.content, state.galaxy->local.player, state.production_names);
                    leader_planet = galactic_view::first_hero_planet(*state.displayed_snapshot, type);
                }
                state.apply_selection(state.map_input.go_home(planets, leader_planet, flight.state()));
            } else if (code == KEY_HOME && key->is_ctrl_pressed()) { // project: the view reset (the original has no galactic one)
                flight = galactic_view::PlanetCamera(state.camera_constants);
                state.apply_camera(); // GHUDL-11: reset also dismisses the organization shell.
            }
            else if (steps) {
                if (!key->is_echo()) navigate(state.map_input.filtered_step(state.selection_planets(), state.galaxy->local.player, steps_back));
            }
            else if (code == KEY_PAGEUP && !key->is_echo()) navigate(galactic_view::Navigation::previous);
            else if (code == KEY_PAGEDOWN && !key->is_echo()) navigate(galactic_view::Navigation::next);
            else if (code == KEY_SPACE && space_key().pauses && !key->is_echo()
                && galactic_view::pause_press_admitted(bool(state.command_bar), state.clock_controls_enabled, state.clock_gates()))
                state.toggle_pause();
        } else {
            state.held.erase(code);
            // #6291 (GCT-02): the BATTLE_CAM key (default Space) acts on its release, and a second press while a tour plays starts
            // a fresh one. While Space pauses the galaxy (DEV-13) it does not also start the tour.
            const auto tour = presentation::ui::effective_key(player_keys(), "BATTLE_CAM");
            if (tour && tour->key == chord.key && (tour->modifier_count() == 0 || *tour == chord)
                && (tour->key != "Space" || tour->modifier_count() != 0 || space_key().starts_tour)
                && !state.story_hud.controls_locked()) // HCB-69: LOCK_CONTROLS gates the battle-camera hotkey
                static_cast<void>(state.start_tour());
        }
        return;
    }
    if (const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr())) {
        const auto index = button->get_button_index();
        if (index == MOUSE_BUTTON_RIGHT && button->is_pressed() && state.ping_gate.armed) {
            state.ping_gate.cancel();
            state.right_click.cancel();
            return;
        }
        // #9286: the fleet order of a right CLICK is issued at release once the press proved to be no drag and no chord.
        const auto submit_right_order = [&](const Vector2& position) {
            if (!state.selected_fleet || !state.displayed_snapshot) return;
            if (const auto* picked = state.picked_planet(position.x, position.y)) {
                const auto planets = state.input_planets();
                // #3072: a selected whole card moves every fleet of its slot as one stack.
                std::vector<galactic_view::ObjectId> stack;
                if (!state.selected_fleet_member && !state.tactical && !state.loading && state.game)
                    for (const auto& fleet : state.published_snapshot->fleets())
                        if (fleet.id == state.selected_fleet) {
                            const std::array slots{fleet.orbit_slot};
                            stack = galactic_view::stack_fleets(*state.published_snapshot, state.galaxy->local.player, fleet.orbit, slots);
                        }
                if (const auto intent = galactic_view::fleet_destination_intent(*state.published_snapshot,
                        state.galaxy->local.player, state.selected_fleet, picked->id, planets, stack)) {
                    static_cast<void>(stack.size() > 1 ? state.submit_fleet_stack(*intent, stack) : widget_drop(*intent));
                }
            }
        };
        if (button->is_pressed()) {
            if (index == MOUSE_BUTTON_RIGHT) {
                const auto position = button->get_position();
                const auto mask = static_cast<std::int64_t>(button->get_button_mask());
                state.right_press_position = {position.x, position.y};
                // A right press while another button is held is a chord, no click (left, middle: whatever the switches say).
                state.right_click.press(state.selected_fleet && state.displayed_snapshot
                    && (mask & (MOUSE_BUTTON_MASK_LEFT | MOUSE_BUTTON_MASK_MIDDLE)) == 0);
            } else {
                state.right_click.cancel(); // a second button pressed after the right one: no click either
            }
        }
        if (index == MOUSE_BUTTON_RIGHT) {
            const auto* saved = ActiveSettings::get();
            state.scrolling = ::eawr::viewer::galactic::right_drag_scrolls(button->is_pressed(),
                flight.state() == galactic_view::CameraState::overview,
                saved && saved->gameplay.alternate_mouse, saved && saved->gameplay.right_button_scroll);
        }
        if (index == MOUSE_BUTTON_MIDDLE) {
            const bool was_orbiting = state.orbiting;
            state.orbiting = button->is_pressed();
            if (state.orbiting) state.orbit_travel = {};
            // #5601 (reusing the map camera's middle-click law): a release that barely moved, without Ctrl at
            // release, resets the tilt.
            else if (was_orbiting && !button->is_ctrl_pressed()
                && std::hypot(state.orbit_travel[0], state.orbit_travel[1]) <= ::eawr::viewer::camera_input::click_travel_screen_fraction) {
                flight.reset_tilt();
                state.apply_camera();
            }
        }
        // #5990: one hold for the right-button scroll and the middle-button drag (plain pans, Ctrl tilts and
        // yaws, as retail switches by Ctrl mid-drag). It starts at the first press and ends with the last release.
        if (index == MOUSE_BUTTON_RIGHT || index == MOUSE_BUTTON_MIDDLE) {
            const auto press = button->get_position();
            const auto hold = ::eawr::viewer::camera_input::drag_hold_step(state.scrolling || state.orbiting,
                state.scroll_hold.active(), button->is_pressed(), flight.state() == galactic_view::CameraState::overview,
                ::eawr::viewer::camera_input::drag_holds_pointer(absolute_scrolling(),
                    state.orbiting && !state.scrolling && button->is_ctrl_pressed())
                    && ::eawr::viewer::camera_input::pointer_hold_supported);
            if (hold == ::eawr::viewer::camera_input::DragHold::end) state.scroll_hold.end();
            else if (hold == ::eawr::viewer::camera_input::DragHold::begin) state.scroll_hold.begin(press.x, press.y);
        }
        state.map_input.held_scroll = state.scrolling;
        state.map_input.held_rotate = state.orbiting;
        if (!button->is_pressed()) {
            if (index == MOUSE_BUTTON_RIGHT && state.right_click.release())
                submit_right_order(Vector2(state.right_press_position[0], state.right_press_position[1]));
            if (index == MOUSE_BUTTON_LEFT) static_cast<void>(state.map_input.release_widget([](auto) {}));
            return;
        }
        if (index != MOUSE_BUTTON_LEFT && index != MOUSE_BUTTON_WHEEL_UP && index != MOUSE_BUTTON_WHEEL_DOWN) return;
        const auto planets = index == MOUSE_BUTTON_WHEEL_DOWN ? std::vector<galactic_view::InputPlanet>{} : state.selection_planets();
        const auto position = button->get_position();
        if (index == MOUSE_BUTTON_LEFT && !state.ping_gate.armed) {
            const auto hit = std::find_if(state.ping_hits.rbegin(), state.ping_hits.rend(),
                [&](const auto& entry) { return entry.rect.has_point(position); });
            if (hit != state.ping_hits.rend()) {
                flight.position(hit->point);
                state.apply_camera();
                return;
            }
        }
        const auto* picked = state.picked_planet(position.x, position.y, wheel);
        if (index == MOUSE_BUTTON_LEFT && state.ping_gate.armed) {
            state.place_ping(position, picked);
            return;
        }
        if (index == MOUSE_BUTTON_LEFT && picked) {
            state.apply_selection(state.map_input.world_select(planets, picked->id, flight.state(), button->is_double_click()));
        } else if (index == MOUSE_BUTTON_LEFT) {
            state.apply_selection(state.map_input.cancel_world(planets, flight.state()));
        }
        if (!state.map_input.wheel_zoom() || state.host->get_viewport()->gui_is_dragging()) return;
        // #5617: wheel back dollies the overview out; wheel forward first undoes that, then (at the old limit) falls
        // through to the usual zoom into the planetary view.
        if ((index == MOUSE_BUTTON_WHEEL_UP || index == MOUSE_BUTTON_WHEEL_DOWN)
            && flight.zoom_overview(index == MOUSE_BUTTON_WHEEL_UP ? 1.0F : -1.0F)) {
            state.apply_camera();
            return;
        }
        if (index == MOUSE_BUTTON_WHEEL_UP) {
            if (picked && flight.state() == galactic_view::CameraState::overview)
                state.apply_selection(state.map_input.world_select(planets, picked->id, flight.state()));
            const auto selected = std::find_if(state.galaxy->planets.begin(), state.galaxy->planets.end(),
                [&](const auto& planet) { return planet.id == state.selected_planet; });
            if (selected != state.galaxy->planets.end() && state.planet_models.at(selected->id)) {
                static_cast<void>(flight.zoom_in(*selected, true));
                state.apply_camera(); // GHUDL-11: advanced-map transitions need an immediate HUD refresh.
            }
        }
        if (index == MOUSE_BUTTON_WHEEL_DOWN && flight.state() == galactic_view::CameraState::focused) {
            static_cast<void>(flight.zoom_out()); // WGUI-65: explicit outward command requires focus.
            state.apply_camera();
        }
        return;
    }
    if (const auto* motion = Object::cast_to<InputEventMouseMotion>(event.ptr())) {
        if (!state.orbiting && !state.scrolling && !state.right_click.armed()) return;
        // #5990 (WGUI-78): the cursor stays at its press point. The drag is the position's distance from
        // where the cursor was last known, not Godot's relative, which carries our own warp-back and merges
        // with real motion on a busy frame. The warp itself happens once per frame in process().
        const Vector2 position = motion->get_position();
        Vector2 relative = motion->get_relative();
        if (state.scroll_hold.active()) {
            const auto moved = state.scroll_hold.delta(position.x, position.y);
            relative = Vector2(moved[0], moved[1]);
        }
        if (state.orbiting || state.scrolling) { // #6022: Ctrl pressed or let go during a drag
            const auto hold = ::eawr::viewer::camera_input::drag_hold_update(absolute_scrolling(),
                state.orbiting && !state.scrolling && motion->is_ctrl_pressed(), state.scroll_hold.active(),
                ::eawr::viewer::camera_input::pointer_hold_supported && flight.state() == galactic_view::CameraState::overview);
            if (hold == ::eawr::viewer::camera_input::DragHold::end) state.scroll_hold.end();
            else if (hold == ::eawr::viewer::camera_input::DragHold::begin) state.scroll_hold.begin(position.x, position.y);
        }
        const float fx = relative.x / static_cast<float>(std::max(1U, state.camera.width));
        const float fy = relative.y / static_cast<float>(std::max(1U, state.camera.height));
        state.right_click.moved(fx, fy); // #9286: a right press that travelled is a drag, not an order
        if (!state.orbiting && !state.scrolling) return;
        if (state.orbiting && !state.scrolling) {
            state.orbit_travel[0] += fx;
            state.orbit_travel[1] += fy;
            // #5601/#5617: Ctrl+middle-drag tilts (vertical) and yaws (horizontal).
            if (motion->is_ctrl_pressed()) {
                const bool tilted = flight.tilt(fy);
                const bool turned = flight.yaw(fx);
                if (tilted || turned) state.apply_camera();
            } else if (flight.state() == galactic_view::CameraState::overview && relative != Vector2()) {
                // Retail's default galaxy pan is the plain middle drag (debug build); Ctrl switches it to
                // tilt and yaw mid-drag. Right drag below retains its existing Y direction.
                static_cast<void>(flight.right_drag(*state.galaxy, fx, fy, true, false));
            }
            return;
        }
        if (relative == Vector2()) return;
        static_cast<void>(flight.right_drag(*state.galaxy, fx, -fy, true, motion->is_ctrl_pressed()));
    }
}

void GalacticMode::State::open_planet_search() {
    if (!planet_search) planet_search = std::make_unique<PlanetSearchWidget>();
    // PS-08: the live row pictures exist from the first open only; a never-opened search costs nothing.
    if (!planet_search_thumbnails) planet_search_thumbnails = std::make_unique<PlanetThumbnails>(*this);
    planet_search->open(*this);
}

// PS-05/11: where Ctrl+F reaches the finder.
bool GalacticMode::State::planet_search_admitted() const {
    return interactive && !completed && galaxy && !loading && !tactical && !retreat_dialog_open && !tour
        && map_input.gates.world_allowed() && !map_input.gates.tutorial_locked && !camera_modal_open();
}

// PS-11: the minimap button opens the finder as Ctrl+F does, and closes an open one.
void GalacticMode::State::toggle_planet_search() {
    if (planet_search && planet_search->visible()) { planet_search->close(); return; }
    if (!planet_search_admitted()) return;
    held.clear();
    open_planet_search();
}

void GalacticMode::cancel_input() {
    state_->ping_gate.cancel();
    if (state_->dragged_fleet && state_->host) state_->host->get_viewport()->gui_cancel_drag();
    state_->cancel_fleet_drag();
    if (state_->tactical) state_->tactical->focus(false);
    state_->held.clear();
    state_->orbiting = false;
    state_->scrolling = false;
    state_->right_click.cancel();
    state_->scroll_hold.end();
    state_->map_input.cancel_pointer();
    state_->ground_hud.pressed = 0; state_->ground_hud.double_release = false;
    if (state_->ground_hud.input) state_->ground_hud.input->queue_redraw();
}

void GalacticMode::focus(const bool focused) {
    if (!focused) cancel_input();
    else if (state_->tactical) state_->tactical->focus(true);
}

bool GalacticMode::State::battle_load_holds_orders() const {
    if (!game || !galaxy || tactical || !failure.empty()) return false;
    const auto frame = game->frame(sim::SeatId{galaxy->local.seat});
    return galactic_view::battle_load_closes_galaxy(frame, sim::SeatId{galaxy->local.seat},
        spectator_on_map && frame.conflict && watch_conflict == frame.conflict->id, failed_presentation_conflict);
}

bool GalacticMode::battle_load_takes(const Ref<InputEvent>& event) const {
    if (!state_->battle_load_closes_input()) return false;
    const auto* mouse = Object::cast_to<InputEventMouse>(event.ptr());
    const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr());
    const galactic_view::BattleLoadGate gate{true, state_->loading != nullptr,
        (state_->save_controls && state_->save_controls->visible()) || (mouse && state_->lan_dialog_at(mouse->get_position()))};
    return gate.takes(button && !button->is_pressed());
}

bool GalacticMode::story_lock_drops(const Ref<InputEvent>& event) const {
    const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr());
    if (!button || !state_->story_hud.controls_locked()) return false;
    const auto index = button->get_button_index();
    const bool wheel = index == MOUSE_BUTTON_WHEEL_UP || index == MOUSE_BUTTON_WHEEL_DOWN
        || index == MOUSE_BUTTON_WHEEL_LEFT || index == MOUSE_BUTTON_WHEEL_RIGHT;
    const galactic_view::StoryLockGate gate{true, state_->interactive && !state_->completed && state_->galaxy && !state_->tactical && !state_->loading,
        state_->galaxy_modal_open() || state_->lan_dialog_at(button->get_position())};
    return gate.drops_button(button->is_pressed(), wheel);
}

bool GalacticMode::pointer_left() {
    state_->world_pointer.reset();
    if (state_->planet_search) state_->planet_search->pointer_left();
    const bool selecting = state_->tactical && state_->tactical->pointer_left();
    state_->drop_pointer_holds();
    return selecting;
}

// The match waits while a network dialog is up, so the story that locked the controls cannot unlock them. The host's question about
// somebody who wants to join does not hold the match, but its time runs out while a story lock or a loading battle takes the presses.
// Only the dialog's own panel (or the Refuse buttons under the notices) is exempt: the map around it stays locked.
bool GalacticMode::State::lan_dialog_at(const Vector2 point) const {
    const auto hit = [&](const Control* panel) { return panel && panel->is_visible_in_tree() && panel->get_global_rect().has_point(point); };
    return hit(lan_disconnect.panel) || hit(lan_rejoin.panel) || hit(lan_door.panel)
        || std::any_of(lan_entry.refuse.begin(), lan_entry.refuse.end(), hit);
}

// Every mouse drag, box and button hold of the galaxy map; held camera keys stay.
void GalacticMode::State::drop_pointer_holds() {
    if (dragged_fleet && host) host->get_viewport()->gui_cancel_drag();
    cancel_fleet_drag();
    orbiting = false;
    scrolling = false;
    right_click.cancel();
    scroll_hold.end();
    map_input.cancel_pointer();
    ground_hud.pressed = 0; ground_hud.double_release = false;
    if (ground_hud.input) ground_hud.input->queue_redraw();
}

void GalacticMode::input_gates(galactic_view::InputGates gates) {
    gates.selection_locked = gates.selection_locked || state_->story_hud.planet_selection_locked(); // WST-147
    state_->map_input.gates = gates;
    if (gates.tutorial_locked || !gates.world_allowed()) cancel_input();
}

bool GalacticMode::select_planet(const std::uint64_t planet, const bool delayed) {
    if (!state_->galaxy || state_->tactical || state_->loading) return false;
    const auto planets = state_->selection_planets();
    const auto effect = state_->map_input.select(planets, planet, state_->seat_flight().state(), delayed);
    state_->apply_selection(effect);
    return effect.accepted;
}

void GalacticMode::navigate(const galactic_view::Navigation direction) {
    if (!state_->galaxy || state_->tactical || state_->loading) return;
    const auto planets = state_->selection_planets();
    state_->apply_selection(state_->map_input.navigate(planets, state_->galaxy->local.player, direction,
        state_->seat_flight().state()));
}

void GalacticMode::select_hero(const sim::galactic::TypeId type, const bool inactive, const bool twice) {
    state_->select_hero(type, inactive, twice);
}

void GalacticMode::State::select_hero(const sim::galactic::TypeId type, const bool inactive, const bool twice) {
    if (!galaxy || tactical || loading) return;
    const auto planets = input_planets();
    const auto containing_planet = displayed_snapshot
        ? galactic_view::first_hero_planet(*displayed_snapshot, type) : 0;
    apply_selection(map_input.hero(planets, type != 0, inactive, containing_planet,
        seat_flight().state(), twice));
}

bool GalacticMode::widget_drop(const galactic_view::DropIntent& intent) {
    if (!state_->galaxy || !state_->game || state_->tactical || state_->loading) return false;
    return state_->submit_fleet_stack(intent, {});
}

bool GalacticMode::choose_battle(const std::uint64_t conflict, const bool tactical) {
    if (!state_->galaxy || !state_->game || state_->tactical || state_->loading) return false;
    const auto order = galactic_view::drawn_battle_order(state_->game->frame(sim::SeatId{state_->galaxy->local.seat}),
        sim::SeatId{state_->galaxy->local.seat}, conflict, tactical, state_->battle_dialog ? &state_->battle_dialog->view() : nullptr,
        state_->battle_dialog ? &state_->battle_dialog->drawn_forecast() : nullptr);
    if (!order) return false;
    state_->game->submit(*order);
    ++state_->submitted_orders;
    return true;
}

bool GalacticMode::begin_widget_drag(const galactic_view::InputWidget& widget, const bool control,
    const bool focused_fleet, const std::function<void()>& merge_home) {
    if (!state_->galaxy || state_->tactical || state_->loading) return false;
    return state_->map_input.begin_widget(widget, control, focused_fleet, merge_home);
}

bool GalacticMode::release_widget_drag(
    const std::function<std::optional<galactic_view::DropIntent>(std::uint64_t)>& resolve) {
    if (!state_->galaxy || !resolve) return false;
    return state_->map_input.release_widget([&](const auto id) {
        if (const auto intent = resolve(id)) static_cast<void>(widget_drop(*intent));
    });
}

bool GalacticMode::begin_ground_box(const galactic_view::PointerPoint point, const bool allied, const bool valid_index) {
    if (!state_->galaxy || state_->tactical || state_->loading) return false;
    return state_->map_input.begin_box(point, allied, valid_index);
}

void GalacticMode::move_ground_box(const galactic_view::PointerPoint point) { state_->map_input.move_box(point); }

bool GalacticMode::release_ground_box(const std::span<const galactic_view::InputWidget> widgets) {
    return state_->map_input.release_box(widgets);
}

bool GalacticMode::radar_click(const galactic_view::PointerPoint point, const float width, const float height) {
    return state_->request_radar_position(point, width, height);
}

bool GalacticMode::leave_requested() const { return state_->leave_requested; }

namespace {

// DC-5 (#8378): the galaxy's console link. Names come from what the local player sees: the planets of the view, the fleets the
// galaxy map shows (GalaxyView::shown_fleets), the campaign's types.
struct GalaxyConsoleLink final : presentation::console::GalaxyLink {
    explicit GalaxyConsoleLink(GalacticMode::State& state) : state_(state) {}

    bool facts(presentation::console::GalaxyFacts& out) override {
        const auto& state = state_;
        if (!state.game || !state.galaxy || !state.published_snapshot || state.tactical != nullptr) return false;
        const auto& snapshot = *state.published_snapshot;
        out.me = state.galaxy->local.player;
        out.permitted = state.game->debug_permitted();
        out.maximum_tech = state.game->supported_tech_level();
        out.reveal = state.options.galactic_reveal;
        out.debug_ids = state.debug_ids_on;
        out.victory_pending = snapshot.victory() && snapshot.victory()->pending.has_value();
        std::map<sim::galactic::PlayerId, std::string> factions;
        if (state.content) for (const auto& player : state.content->snapshot.players) {
            std::string name = player.faction;
            if (state.audio_catalog && state.battle_text && !name.empty()) {
                auto faction = state.audio_catalog->resolve(name, data::Category::faction);
                if (faction) if (const auto* key = faction.value().value("Text_ID")) {
                    const auto caption = state.battle_text(key->value.raw_text);
                    if (caption != key->value.raw_text && caption.find_first_not_of(" \t\r\n") != std::string::npos) name = caption;
                }
            }
            factions.emplace(player.id, std::move(name));
        }
        if (state.battle_text) out.empty_faction_label = state.battle_text("TEXT_EAWR_CONSOLE_FACTION_EMPTY");
        std::map<sim::galactic::PlayerId, std::int64_t> tech, credits, maximums;
        if (const auto& economy = snapshot.player_economy()) for (const auto& row : economy->players) {
            tech[row.player] = row.current_tech;
            maximums[row.player] = row.maximum_tech;
            credits[row.player] = row.credits.raw() / sim::math::Fixed::scale;
        }
        // A player is an AI's when a seat of AI kind sits in it and no human seat does.
        std::set<sim::galactic::PlayerId> humans, bots;
        for (const auto& seat : snapshot.seats()) (seat.kind == sim::SeatKind::human ? humans : bots).insert(seat.player);
        for (const auto& player : snapshot.players()) {
            const auto name = factions.find(player.player_id);
            const auto level = tech.find(player.player_id);
            const auto balance = credits.find(player.player_id);
            const auto maximum = maximums.find(player.player_id);
            out.players.push_back({player.player_id, name == factions.end() ? std::string{} : name->second,
                level == tech.end() ? 0 : level->second, bots.contains(player.player_id) && !humans.contains(player.player_id),
                balance == credits.end() ? -1 : balance->second,
                maximum == maximums.end() ? std::nullopt : std::optional(maximum->second)});
        }
        if (state.battle_text) {
            out.words.human = state.battle_text("TEXT_EAWR_CONSOLE_ROLE_HUMAN");
            out.words.ai = state.battle_text("TEXT_EAWR_CONSOLE_ROLE_AI");
            out.words.credits = state.battle_text("TEXT_EAWR_CONSOLE_CREDITS_WORD");
            out.words.units = state.battle_text("TEXT_EAWR_CONSOLE_UNITS_WORD");
        }
        for (const auto& planet : state.galaxy->planets) out.planets.push_back({planet.id, planet.name});
        for (const auto& [type, name] : state.production_names) out.types.push_back({type, name});
        // The map's own admission (build_live_view: orbit presence, stealth, transit sight, the #3931 reveal), never a second fog rule.
        for (const auto& fleet : state.galaxy->shown_fleets) {
            const auto name = factions.find(fleet.owner);
            out.objects.push_back({fleet.fleet, name == factions.end() ? "p" + std::to_string(fleet.owner) : name->second,
                fleet.orbit, fleet.members});
        }
        if (state.selected_fleet != 0) out.selection.push_back(state.selected_fleet);
        if (state.selected_planet != 0) out.here = state.selected_planet;
        return true;
    }
    bool submit(std::vector<sim::galactic::CommandPayload> commands) override {
        if (!state_.game || !state_.galaxy || state_.battle_load_holds_orders()) return false;
        for (auto& payload : commands)
            state_.game->submit(platform::LiveGameOrder{sim::SeatId{state_.galaxy->local.seat}, std::move(payload), {}});
        return true;
    }
    bool set_speed(const sim::math::Fixed factor) override {
        if (!state_.game || !state_.galaxy || state_.battle_load_holds_orders()) return false;
        state_.submit_strategic_speed(factor);
        return true;
    }
    bool set_reveal(const bool shown) override {
        if (!state_.published_snapshot) return false;
        const auto seats = state_.published_snapshot->seats();
        const auto humans = static_cast<std::size_t>(std::count_if(seats.begin(), seats.end(),
            [](const auto& seat) { return seat.active && seat.kind == sim::SeatKind::human; }));
        // #3931, #10794: with other humans, only where the host allowed cheats. This screen only either way.
        if (!galactic_view::console_reveal_allowed(shown, humans > 1 || state_.options.lan_match,
                state_.game && state_.game->debug_permitted())) return false;
        if (state_.options.galactic_reveal != shown) state_.reveal_redraw_pending = true; // #10287
        state_.options.galactic_reveal = shown;
        return true;
    }
    bool cheats_used() const override { return state_.game && state_.game->debug_used(); }
    bool set_debug_ids(const bool shown) override {
        state_.debug_ids_on = shown;
        state_.fleet_popup_publication.reset(); // rebuild a fleet popup already on screen: its text holds the id lines
        return true;
    }

private:
    GalacticMode::State& state_;
};

} // namespace

presentation::console::GalaxyLink& GalacticMode::console_galaxy() {
    if (!state_->console_link) state_->console_link = std::make_unique<GalaxyConsoleLink>(*state_);
    return *state_->console_link;
}

presentation::console::BattleLink* GalacticMode::console_battle() {
    return state_->tactical ? &state_->tactical->console_battle() : nullptr;
}

GalacticMode::ConsoleFacts GalacticMode::console_facts() const {
    const State& state = *state_;
    return {static_cast<bool>(state.options.lan_match), state.tactical != nullptr};
}

std::optional<bool> GalacticMode::perf_overlay(const std::optional<bool> shown) {
    State& state = *state_;
    const bool now = state.perf != nullptr && state.perf->shown();
    const bool wanted = shown.value_or(!now);
    state.set_perf_overlay(wanted);
    if (wanted && state.perf == nullptr) return std::nullopt;
    return state.perf != nullptr && state.perf->shown();
}

std::optional<campaign::CampaignSwitchTarget> GalacticMode::campaign_switch() const { return state_->campaign_switch; }

void GalacticMode::decline_campaign_switch(const std::string_view reason) {
    auto& state = *state_;
    if (!state.campaign_switch) return;
    UtilityFunctions::printerr(String::utf8(campaign::campaign_switch_warning(reason).c_str()));
    state.campaign_switch.reset();
    if (state.game) state.game->settle_campaign_switch(); // lifts the save refusal; this session goes on
}

std::optional<platform::CampaignScoreDestination> GalacticMode::score_destination() const {
    return state_->score_destination;
}

std::string GalacticMode::failure() const { return state_->failure; }

const std::filesystem::path& GalacticMode::report_path() const { return state_->options.report_path; }

std::string GalacticMode::failure_notice() const {
    return platform::campaign_loading_notice_text(state_->failure, state_->content_folders);
}

// #3035: the stored identity prepares the campaign; prepare_load then validates the save itself.
bool GalacticMode::State::resolve_restore_save() {
    if (!options.restore_save) return true;
    const auto refuse = [&](std::string text) { failure = "EAWR-SAVE-0105: " + std::move(text); return false; };
    if (options.restore_save->name.empty()) return refuse("--eawr-galactic-restore needs a save name");
    if (options.synthetic_battle || !options.space_cycle_proof.empty() || bool(options.hud_provider)
        || !options.queue_type.empty() || options.paused) return refuse("a restored campaign takes no start fixtures");
    auto slot = platform::read_save_slot(ViewerPath::utf8(save_directory(options)), options.restore_save->name);
    if (!slot) { failure = core::format_diagnostic(slot.error()); return false; }
    if (slot.value().diagnostic) { failure = core::format_diagnostic(*slot.value().diagnostic); return false; }
    if (!slot.value().campaign) return refuse("save " + options.restore_save->name + " records no campaign");
    const auto& identity = *slot.value().campaign;
    // Retail's ordinary load list skips multiplayer saves (WGS-161); they resume through a lobby.
    if (identity.multiplayer) return refuse("save " + options.restore_save->name + " belongs to a multiplayer campaign");
    if (!options.campaign.empty() && options.campaign != identity.campaign)
        return refuse("save " + options.restore_save->name + " belongs to campaign " + identity.campaign);
    if (options.seat != 0 && options.seat != identity.seat) return refuse("save was made by another seat");
    options.campaign = identity.campaign; options.seat = identity.seat;
    difficulty = identity.difficulty;
    restore_campaign = identity;
    restore_seed = slot.value().seed;
    restore_auto_resolve = slot.value().auto_resolve_selection;
    restore_grouping = slot.value().space_fleet_grouping;
    return true;
}

void GalacticMode::close() { static_cast<void>(close_session(false)); }

std::shared_ptr<void> GalacticMode::close_for_switch() { return close_session(true); }

std::shared_ptr<void> GalacticMode::close_session(const bool hand_over) {
    State& state = *state_;
    std::shared_ptr<platform::LiveGameSession> retired;
    // #8889: a deliberate leave of a running network match tells the others first. SeatLeave is an ordinary seat input: the
    // lockstep sends it in the next sealed batch and every other seat runs the instant quit departure, so they show
    // "<name> left the game" at once instead of waiting out a timeout. The wait for the send is a hard bound; whatever the
    // room is waiting for (a lost host, a departure vote, a timeout) never holds the leave back.
    if (state.game && state.galaxy && state.options.lan_match) {
        using viewer::galactic::LeaveMatchPhase;
        const auto phase = state.options.lan_match->view().phase;
        const auto mapped = phase == GalacticLanPhase::connecting ? LeaveMatchPhase::connecting
            : phase == GalacticLanPhase::ended ? LeaveMatchPhase::ended : LeaveMatchPhase::active;
        viewer::galactic::signal_leave(true, mapped,
            [&] { state.game->submit(platform::LiveGameOrder{sim::SeatId{state.galaxy->local.seat}, sim::galactic::SeatLeave{}, {}}); },
            [&] { return state.game->leave_settled(); },
            [] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); },
            [](const std::int64_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); });
    }
    // A child feed retains the campaign owner; release it before the root.
    // Window shutdown keeps the loading/conflict facts for its final report.
    // Battle-return cleanup clears those facts and restores the galaxy UI;
    // the owned scene children instead leave with State after this report.
    state.full_movie.reset();
    if (state.tactical) state.tactical->close_requested();
    state.tactical.reset();
    if (state.game) {
        // A multiplayer session holds the match's network driver: it is destroyed here.
        if (hand_over && !state.options.lan_match && !state.options.lan_start) {
            state.game->stop_for_retirement();
            retired = std::move(state.game);
            state.owner_expired = true; // the mode has let go of its campaign
        } else {
            state.game->stop();
            state.game.reset();
            state.owner_expired = state.owner_lifetime.expired();
        }
    }
    if (state.completed) return retired;
    state.completed = true;
    state.status = state.failure.empty() ? "closed" : "failed";
    static_cast<void>(state.write_report());
    return retired;
}

} // namespace eawr::presentation::godot_backend
