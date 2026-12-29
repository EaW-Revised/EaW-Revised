#include "battle_source_internal.hpp"
#include "battle_source_draw.hpp"
#include "live_session_internal.hpp"
#include "settings_store.hpp"
#include "skirmish_prepare.hpp"
#include "skirmish_early_prepare.hpp"
#include "eawr/vfs/vfs.hpp"
#include "viewer_path.hpp"
#include "menu_timeline.hpp"
#include "eawr/scene/model_prefetch.hpp"
#include "eawr/units/simulation_model.hpp"
#include "eawr/units/placement_index.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/platform/saved_games.hpp"
#include "eawr/platform/live_ai.hpp"
#include "eawr/presentation/ui/production.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include <set>
#include <system_error>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <sstream>
#include <utility>

namespace eawr::presentation::godot_backend {
namespace tactical = sim::tactical;
using namespace live_session_detail;

BattleSourceState::BattleSourceState(const live_session::Options& options)
    : options_(options), draw_bindings_(std::make_unique<BattleDrawBindings>()) {}
BattleSourceState::~BattleSourceState() = default;

namespace {
// MAT-08: the table types a demo map's placed forces name that the tables do not hold yet.
[[nodiscard]] std::set<std::string> missing_placed_types(const skirmish::StartInputs& inputs,
                                                         const units::UnitTables& tables) {
    std::set<std::string> missing;
    for (const auto& type : skirmish::placed_force_types(inputs.placements)) {
        if (!tables.find(type)) missing.insert(type);
    }
    return missing;
}

// A map can name a type the default production, squadron or script closure already reaches. Adding
// every placement as a root would reorder that closure and change the match identity. Determine the
// very same missing roots, using the default obstacle winners for hazard classification as before.
struct AttractPlan final {
    skirmish::StartInputs inputs;
    std::set<std::string> missing;
};

[[nodiscard]] std::optional<AttractPlan> plan_attract(const skirmish::Fixture& fixture, const vfs::Vfs& filesystem,
    const data::Catalog& catalog, std::span<const std::string> names, const std::atomic<bool>* cancel) {
    // Diagnostic tag tracing needs the original loader visits. Keep the original stages on any
    // failed probe too, so the authoritative loader owns failure ordering and diagnostics.
    // If the ordinary roots should suffice, skip the probe and keep the original post-load
    // check. Even an unexpected miss still gets its extended pass in stage 2.
    if (data::tag_trace::enabled() || units::default_map_roots_cover(catalog, names)) return std::nullopt;
    units::LoadInput request;
    request.catalog = &catalog;
    request.filesystem = &filesystem;
    request.space_map = fixture.map;
    request.cancel = cancel;
    auto index = units::load_space_placement_index(std::move(request));
    if (!index) return std::nullopt;
    auto inputs = skirmish::read_start_inputs(fixture, filesystem, catalog, index.value());
    if (!inputs) return std::nullopt;
    auto missing = missing_placed_types(inputs.value(), index.value());
    inputs.value().tables = nullptr; // rebound to the complete tables in the next stage
    return AttractPlan{std::move(inputs).value(), std::move(missing)};
}

// What the attract preparation's stages 1-3 read from the options, copied on the main thread when the stages are built:
// the stages may run on the load worker, which must not read the view's options.
struct AttractInputs final {
    std::string map;
    std::uint64_t seed{};
    std::vector<std::pair<std::uint32_t, std::string>> ai;
    std::vector<std::string> placement_names;
    std::vector<std::filesystem::path> model_volumes;
};

// A diagnostics line of the menu timeline. The timeline prints through the engine, so on the load worker (channel.defer)
// the line is kept for the main thread, which prints it after the join; otherwise it is printed at once.
void timeline_note(LoadSideChannel& channel, const char* kind, std::string text) {
    if (channel.defer) channel.add(kind, std::move(text));
    else MenuTimeline::note(kind, text);
}

// The attract load's unit tables with their models decoded ahead (scene::ModelPrefetch, readers decode into the model store
// the loader asks, in the loader's own order).
[[nodiscard]] std::optional<units::UnitTables> load_attract_tables(const AttractInputs& options, LoadSideChannel& channel,
    const vfs::Vfs& filesystem, const data::Catalog& catalog, std::string& failure, const std::string& map,
    const std::set<std::string>& additional_types, const char* stage) {
    const std::atomic<bool>* const cancel = channel.cancel.get();
    std::vector<units::DiskKind> kinds;
    for (const auto& root : options.model_volumes) {
        std::error_code error;
        const auto absolute = std::filesystem::absolute(root, error);
        kinds.push_back(error ? units::DiskKind::unknown : units::volume_disk_kind(absolute.root_name().wstring()));
    }
    scene::ModelPrefetchOptions prefetch_options;
    const auto disk = units::slowest_disk(kinds);
    prefetch_options.solid_state = disk == units::DiskKind::solid_state;
    scene::ModelPrefetch prefetch(filesystem, prefetch_options);
    auto tables = load_start_tables(filesystem, catalog, failure, map, true, additional_types, &prefetch, cancel); // attract: single player
    prefetch.finish();
    const auto stats = prefetch.stats();
    std::ostringstream out;
    out << "stage=" << stage << " disk=" << (disk == units::DiskKind::solid_state ? "solid_state"
        : disk == units::DiskKind::spinning ? "spinning" : "unknown")
        << " readers=" << stats.readers << " readers_peak=" << stats.readers_peak << " planned=" << stats.planned
        << " decoded=" << stats.decoded << " served_ready=" << stats.served_ready << " served_inflight=" << stats.served_inflight
        << " served_unstarted=" << stats.served_unstarted << " unplanned=" << stats.unplanned
        << " unrequested=" << stats.unrequested << " window_bytes=" << stats.window_bytes
        << " held_bytes_peak=" << stats.held_bytes_peak;
    timeline_note(channel, "menu_prefetch", out.str());
    return tables;
}
} // namespace

namespace {
// Whether every volume the models come from reported no seek penalty (several readers help only there).
[[nodiscard]] bool solid_state_volumes(const std::vector<std::filesystem::path>& volumes) {
    std::vector<units::DiskKind> kinds;
    for (const auto& root : volumes) {
        std::error_code error;
        const auto absolute = std::filesystem::absolute(root, error);
        kinds.push_back(error ? units::DiskKind::unknown : units::volume_disk_kind(absolute.root_name().wstring()));
    }
    return units::slowest_disk(kinds) == units::DiskKind::solid_state;
}

// Beside the preparation's scripts and the screen the player still looks at: fewer than the unit tables' readers.
constexpr unsigned effect_model_readers = 4;

// What the local preparation's stages hand to one another.
struct LocalPrep final {
    skirmish::Fixture fixture = skirmish::m2_fixture();
    std::optional<PreparedSkirmish> prepared;
    // Published inputs stay at the same address through preparation, source and view.
    // The effects thread holds its own references, including on failure or cancellation.
    std::shared_ptr<const units::UnitTables> tables;
    bool set_tables(std::optional<units::UnitTables> loaded) {
        if (!loaded) return false;
        tables = std::make_shared<const units::UnitTables>(std::move(*loaded));
        return true;
    }
    std::optional<skirmish::StartInputs> inputs;
    std::optional<battle::BattleStart> start;
    std::vector<core::Diagnostic> skipped;
    std::shared_ptr<const skirmish::SessionContent> content;
    std::optional<AttractInputs> attract; // attract only; stages 1-3 read these instead of the view's options
    bool head_done{}; // stages 1-3 ran ahead of Start (skirmish_early_prepare.hpp); stages 2 and 3 have nothing left to do
    // Stage 4, here from the preparation ahead of Start or from the stages themselves. The source takes them.
    std::shared_ptr<BattleScoring> scoring;
    std::optional<platform::LiveAi> ai;
    // Last so dropping a preparation stops and joins its effects first.
    std::shared_ptr<BattleEffectsAhead> effects;
};

// What stages 1-3 read, copied on the main thread when the stages are built: they run on the load worker, or ahead of
// Start on the setup screen's preparation worker, and never read the view's options.
struct HeadParams final {
    LocalStartKind kind{LocalStartKind::selected};
    bool timeline{};
    bool destroyed_planet{}; // the battle starts as at a destroyed planet (WGT-57)
    bool tsw_conflict{};     // staging: the super weapon's gate is open (TSW-04)
    // The one decision point: a multiplayer battle (host, client, rejoin: `options_.lan` is set) neither reads nor writes
    // the model facts store.
    bool use_model_facts{true};
    std::vector<std::filesystem::path> model_volumes;
    skirmish::FixtureOptions selected_options;
    std::optional<std::int64_t> selected_credits;
    std::filesystem::path load_path;
    std::shared_ptr<SavedBattlePreparation> saved_preparation;
    bool manual_abilities{}; // AB-45: a new solo battle of a player whose autofire default is off
    scene::VfsAssetCache::StoreHandle store; // the decoded-model store; null: the mount's
    [[nodiscard]] bool attract() const noexcept { return kind == LocalStartKind::attract; }
};

// 1: the fixture and the unit tables.
// Stages 1-3 read owned inputs and the immutable mounted content, and write only the preparation context.
bool head_tables(LocalPrep& prep, LoadSideChannel& channel, const vfs::Vfs& filesystem, const data::Catalog& catalog,
                 const HeadParams& params, std::string& failure) {
    auto& fixture = prep.fixture;
    // A saved battle the host's queue step already prepared for this very content and save (exact key): take its
    // recorded fixture, tables, inputs and start instead of building them all again.
    const auto& handed = params.saved_preparation;
    if (params.kind == LocalStartKind::selected && handed && !handed->consumed && !params.load_path.empty()
        && handed->filesystem.get() == &filesystem && handed->catalog.get() == &catalog
        && handed->save_path == ViewerPath::utf8(params.load_path)) {
        handed->consumed = true;
        fixture = std::move(handed->fixture);
        prep.prepared.emplace(std::move(handed->prepared));
    } else if (params.kind == LocalStartKind::selected) {
        auto selected = skirmish::fixture_from_options(params.selected_options, filesystem, catalog);
        if (!selected) {
            failure = "live skirmish options: " + core::format_diagnostic(selected.error());
            return false;
        }
        fixture = std::move(selected).value();
        if (params.selected_credits) {
            // --eawr-skirmish-credits: the lobby's credits choice; every other match option keeps the stock default and
            // the explicit fixture controls (the same carry-over as a fixture without match options).
            auto defaults = skirmish::read_match_defaults(filesystem);
            const auto credits = sim::math::Fixed::from_integer(*params.selected_credits);
            if (!defaults || !credits) { failure = "live skirmish credits: the match defaults or the credits are unusable"; return false; }
            auto match = std::move(defaults).value();
            match.credits = credits.value();
            match.pre_built_base = fixture.pre_built_base;
            match.free_starting_units = fixture.free_starting_units;
            fixture.match = std::move(match);
        }
        if (!params.load_path.empty()) {
            std::ifstream input(params.load_path, std::ios::binary);
            if (!input) { failure = "The battle save could not be read."; return false; }
            const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
            auto saved_setup = platform::skirmish_save_setup(bytes);
            if (!saved_setup) { failure = core::format_diagnostic(saved_setup.error()); return false; }
            std::string reason;
            auto tables = load_start_tables(filesystem, catalog, reason, fixture.map, params.use_model_facts);
            if (!tables) { failure = reason; return false; }
            auto inputs = skirmish::read_start_inputs(fixture, filesystem, catalog, *tables);
            if (!inputs) { failure = core::format_diagnostic(inputs.error()); return false; }
            auto recorded = skirmish::replay_fixture(fixture, inputs.value(), saved_setup.value(), false);
            if (!recorded) { failure = core::format_diagnostic(recorded.error()); return false; }
            fixture = std::move(recorded).value();
        }
    } else if (params.attract()) {
        // MAT-08, MAT-09: the demo map's own forces; no lobby, no victory condition.
        skirmish::PlacedForces forces;
        forces.ai = prep.attract->ai;
        auto selected = skirmish::placed_fixture(prep.attract->map, std::move(forces),
                                                 prep.attract->seed, filesystem, catalog);
        if (!selected) {
            failure = "live attract options: " + core::format_diagnostic(selected.error());
            return false;
        }
        fixture = std::move(selected).value();
        if (auto plan = plan_attract(fixture, filesystem, catalog, prep.attract->placement_names, channel.cancel.get())) {
            // All dependencies have been planned. The temporary index has already been released.
            prep.inputs = std::move(plan->inputs);
            return prep.set_tables(load_attract_tables(*prep.attract, channel, filesystem, catalog, failure,
                fixture.map, plan->missing, "tables"));
        }
    }
    if (params.manual_abilities) for (auto& slot : fixture.slots) if (slot.human) slot.abilities_autofire = false;
    if (params.kind == LocalStartKind::selected && !prep.prepared) {
        auto result = [&]() {
            if (!channel.defer) return prepare_skirmish(fixture, filesystem, catalog, params.use_model_facts);
            scene::ModelPrefetchOptions options;
            options.solid_state = solid_state_volumes(params.model_volumes);
            options.store = params.store;
            scene::ModelPrefetch prefetch(filesystem, options);
            return prepare_skirmish(fixture, filesystem, catalog, params.use_model_facts, &prefetch, channel.cancel.get(),
                params.store);
        }();
        if (!result) { failure = result.error().message; return false; }
        prep.prepared.emplace(std::move(result).value());
    }
    return prep.set_tables(prep.prepared ? std::optional<units::UnitTables>(std::move(prep.prepared->tables))
        : params.attract() ? load_attract_tables(*prep.attract, channel, filesystem, catalog, failure, fixture.map, {}, "tables")
                  : load_start_tables(filesystem, catalog, failure, fixture.map, params.use_model_facts));
}

// 2: the start inputs (and, for a demo map, the tables of the types its placed forces name).
bool head_inputs(LocalPrep& prep, LoadSideChannel& channel, const vfs::Vfs& filesystem, const data::Catalog& catalog,
                 const HeadParams& params, std::string& failure) {
    auto& tables = prep.tables;
    const bool planned = params.attract() && prep.inputs.has_value();
    if (prep.prepared) {
        prep.inputs = std::move(prep.prepared->inputs);
    } else if (!planned) {
        auto inputs = skirmish::read_start_inputs(prep.fixture, filesystem, catalog, *tables);
        if (!inputs) { failure = "live session start inputs: " + core::format_diagnostic(inputs.error()); return false; }
        prep.inputs = std::move(inputs).value();
    }
    prep.inputs->tables = tables.get();
    if (params.destroyed_planet) prep.inputs->destroyed_planet_backdrop = true;
    if (params.attract() && !planned) {
        const auto missing = missing_placed_types(*prep.inputs, *tables);
        if (!missing.empty()) {
            auto extended = load_attract_tables(*prep.attract, channel, filesystem, catalog, failure, prep.fixture.map, missing, "placed");
            if (!prep.set_tables(std::move(extended))) return false;
            prep.inputs->tables = tables.get();
        }
    }
    return true;
}

// 3: the start, the session content and what binds to them.
bool head_session(LocalPrep& prep, LoadSideChannel& channel, const HeadParams& params, std::string& failure) {
    auto& inputs = *prep.inputs;
    // The staging flag changes the start inputs, so the start prepared from the unflagged inputs is rebuilt.
    if (prep.prepared && !params.destroyed_planet) {
        prep.start = std::move(prep.prepared->start);
    } else {
        auto built = skirmish::build_start(prep.fixture, inputs);
        if (!built) { failure = "live session start: " + core::format_diagnostic(built.error()); return false; }
        prep.start = std::move(built).value();
    }
    auto& start = *prep.start;
    if (params.tsw_conflict && start.setup.tsw) start.setup.tsw->conflict = tactical::TswConflictSetup{0, true, false};
    // #76: the ability table's human players are the start's human lobby players, as the victory rules'.
    std::vector<tactical::PlayerId> humans;
    for (const battle::StartPlayer& player : start.players) {
        if (player.lobby && player.human) humans.push_back(player.player.player_id);
    }
    // #4589: FoC loads a game with a bad object in it; a bad unit type is skipped and reported here.
    auto& skipped = prep.skipped;
    auto content = skirmish::session_content(*prep.tables, humans, {}, units::ContentErrors::skip_object, &skipped);
    for (const auto& warning : skipped) {
        std::cerr << "EAWR live session content: " << core::format_diagnostic(warning) << std::endl;
    }
    if (!content) {
        failure = "live session content: " + core::format_diagnostic(content.error());
        return false;
    }
    if (!skipped.empty()) std::cerr << "EAWR live session content: " << skirmish::content_load_summary(skipped) << std::endl;
    {
        eawr::core::LoadNoteCollector collector;
        for (const auto& note : content.value().load_notes) collector.append(note);
        for (const auto& note : start.load_notes) collector.append(note);
        content.value().load_notes = collector.snapshot();
    }
    skirmish::drop_skipped_starts(start, skipped, &content.value().load_notes);
    skirmish::bind_skipped_types(start, skirmish::skipped_type_ids(skipped));
    if (auto bound = skirmish::bind_difficulty(content.value(), start, inputs); !bound) {
        failure = "live session difficulty: " + core::format_diagnostic(bound.error());
        return false;
    }
    // #495: the map's fog grid. #507's live `--eawr-live-reveal` is a draw-time bypass only
    // (interpolate_units, LiveFogView, the minimap) and must never change what the session itself
    // binds: every session keeps its real sensor table on reveal, so skipping fog here
    // would silently swap visible_to's fog-cell test (V-11 to V-17)
    // for the exact-range one, changing hashes reveal on vs off.
    {
        auto fog = skirmish::fog_rules(inputs);
        if (!fog) {
            failure = "live session fog rules: " + core::format_diagnostic(fog.error());
            return false;
        }
        content.value().fog = fog.value();
        content.value().map_box = skirmish::map_box(inputs);
    }
    if (params.timeline) {
        // The A/B identity of a load-only change: the tables' content identity and the start's digest.
        const auto hex = [](const std::array<std::uint8_t, 32>& digest) {
            static constexpr char digits[] = "0123456789abcdef";
            std::string text;
            for (const auto byte : digest) { text += digits[byte >> 4U]; text += digits[byte & 15U]; }
            return text;
        };
        timeline_note(channel, "menu_identity", "tables=" + hex(units::content_identity(*prep.tables)) + " units="
            + std::to_string(prep.tables->units.size()) + " start=" + hex(start.identity.sha256) + " skipped="
            + std::to_string(skipped.size()));
    }
    prep.content = std::make_shared<const skirmish::SessionContent>(std::move(content).value());
    return true;
}

// 4: the authoritative scoring, then the AI scripts (#79: the retail freestore of each AI player, from the mounted FoC
// scripts). Nothing left to do for a part the preparation ahead of Start has built.
bool head_scoring(LocalPrep& prep, const vfs::Vfs& filesystem, const data::Catalog& catalog, std::string& failure) {
    if (prep.scoring) return true;
    core::load_profile::Scope lua_scope(core::load_profile::Phase::lua);
    std::map<tactical::PlayerId, std::string> factions;
    std::set<tactical::PlayerId> humans;
    for (const auto& player : prep.start->players) {
        factions.emplace(player.player.player_id, player.faction);
        if (player.human) humans.insert(player.player.player_id);
    }
    auto scoring = BattleScoring::create(filesystem, catalog, *prep.tables, std::move(factions), prep.fixture.map, std::nullopt, std::move(humans),
        prep.start->setup.seed);
    if (!scoring) {
        failure = "authoritative scoring: " + core::format_diagnostic(scoring.error());
        return false;
    }
    prep.scoring = std::move(scoring).value();
    return true;
}

bool head_ai_scripts(LocalPrep& prep, const vfs::Vfs& filesystem, std::string& failure) {
    if (prep.ai) return true;
    core::load_profile::Scope lua_scope(core::load_profile::Phase::lua);
    auto ai = platform::live_ai(*prep.start, *prep.inputs, *prep.tables, filesystem, prep.scoring);
    if (!ai) {
        failure = "live session AI scripts: " + core::format_diagnostic(ai.error());
        return false;
    }
    prep.ai = std::move(ai).value();
    return true;
}
} // namespace

// Stages 1-3 of a skirmish, and stage 4 of a single-player one, run ahead of Start (engine-free, any thread).
struct SkirmishHead final {
    std::shared_ptr<const BattleContent> content; // keeps the Vfs and catalog the preparation names alive
    std::shared_ptr<LocalPrep> prep;
};

std::optional<SkirmishEarly> prepare_skirmish_head(const SkirmishEarlyRequest& request, const std::atomic<bool>& cancelled) {
    // Tag tracing records the loader's visits of the Start path itself; such a run never prepares ahead.
    if (!request.content || !request.content->filesystem || !request.content->catalog || data::tag_trace::enabled())
        return std::nullopt;
    const auto& filesystem = *request.content->filesystem;
    const auto& catalog = *request.content->catalog;
    HeadParams params;
    params.selected_options = request.options;
    params.use_model_facts = !request.multiplayer;
    params.manual_abilities = request.manual_abilities && !request.multiplayer;
    params.model_volumes = {request.content->game_root};
    for (const auto& layer : vfs::mod_chain_folders(request.content->mod_root)) params.model_volumes.push_back(layer);
    // Its own model store: the scene on screen (the menu's battle) keeps its cache and budget exactly as they are.
    params.store = scene::VfsAssetCache::make_private_store();
    // Bounded from the first decode, as Start bounds the mount's store: the preparation keeps no more decoded models.
    scene::VfsAssetCache(filesystem, params.store).begin_model_load(request.model_load_budget);
    auto prep = std::make_shared<LocalPrep>();
    LoadSideChannel channel;
    channel.defer = true; // nothing here prints through the engine (and a selected start notes nothing)
    // The loaders' own stop flag is the preparation's (read only; it outlives the job): a dropped job ends within one
    // unit type, and between the stages below.
    channel.cancel = std::shared_ptr<std::atomic<bool>>(std::shared_ptr<void>{}, const_cast<std::atomic<bool>*>(&cancelled));
    std::string failure;
    if (!head_tables(*prep, channel, filesystem, catalog, params, failure) || cancelled.load()) return std::nullopt;
    SkirmishEarly early;
    // As the lobby has always built it: from the start stage 1 prepared, with none of stage 3's edits.
    if (request.multiplayer && prep->prepared) early.lobby_setup = lan_recording_setup(prep->fixture, prep->prepared->start);
    if (!head_inputs(*prep, channel, filesystem, catalog, params, failure) || cancelled.load()
        || !head_session(*prep, channel, params, failure) || cancelled.load()) {
        if (!early.lobby_setup) return std::nullopt;
        return early;
    }
    prep->head_done = true;
    // Single player: the scripts too. A battle without AI leaves them unused; a part that fails here is built again by its own
    // stage after Start, which reports it. A LAN/online battle builds them after Start, as before.
    if (!request.multiplayer) {
        // Beside the scripts, on a thread of its own: the battle effects' data, which the battle would otherwise wait for. It
        // decodes into the preparation's model store, never the mount's, and keeps the content alive itself.
        prep->effects = std::make_shared<BattleEffectsAhead>([content = request.content, store = params.store,
                                                              tables = prep->tables, session = prep->content,
                                                              readers = request.effect_models_ahead && solid_state_volumes(params.model_volumes)
                                                                  ? effect_model_readers : 0U](
                                                                 viewer::AheadControl& control) {
            auto data = std::make_unique<BattleEffectsData>(*content->filesystem, *content->catalog);
            data->prepare_data(*tables, session->combat, store, &control, readers);
            return data;
        });
        std::string scripts_failure;
        const bool scored = head_scoring(*prep, filesystem, catalog, scripts_failure);
        if (cancelled.load()) return std::nullopt;
        if (scored) static_cast<void>(head_ai_scripts(*prep, filesystem, scripts_failure));
        if (cancelled.load()) return std::nullopt;
        // A Start that comes first takes the effects while they are still made; a changed choice stops them.
        if (!viewer::finish_or_hand_over(*prep->effects, cancelled, request.started.get())) return std::nullopt;
    }
    early.head = std::make_shared<SkirmishHead>(SkirmishHead{request.content, std::move(prep)});
    return early;
}

// The preparation as ordered stages: run back to back they are the former single function; the attract load queues
// them as separate load steps. Each stage reports its own failure text.
std::vector<BattleSource::Stage> BattleSourceState::local_stages(const vfs::Vfs& filesystem, const data::Catalog& catalog,
                                                                const LocalStartKind kind) {
    // One slot for the preparation context: the first stage may swap in the one prepared ahead of Start, and the later
    // stages read whichever it holds (never a moved copy: its start inputs point into its own tables).
    const auto holder = std::make_shared<std::shared_ptr<LocalPrep>>(std::make_shared<LocalPrep>());
    const bool attract = kind == LocalStartKind::attract;
    const auto channel = load_channel_;
    // Read here, on the calling (main) thread: the stages may run on the load worker.
    HeadParams params;
    params.kind = kind;
    params.timeline = attract && MenuTimeline::enabled();
    params.destroyed_planet = options_.skirmish_destroyed_planet;
    params.tsw_conflict = options_.skirmish_tsw_conflict;
    params.use_model_facts = !options_.lan;
    params.model_volumes = options_.model_volumes;
    params.selected_options = options_.skirmish;
    params.selected_credits = options_.skirmish_credits;
    params.load_path = options_.load_path;
    params.saved_preparation = options_.saved_preparation;
    // AB-45: a new solo battle follows the local profile. A multiplayer battle's rows already hold each player's agreed
    // preference, and a save keeps the one it was recorded with.
    params.manual_abilities = kind == LocalStartKind::selected && !options_.lan && options_.load_path.empty()
        && local_manual_abilities();
    // The stages 1-3 the setup screen or the lobby ran ahead for exactly this battle (skirmish_early_prepare.hpp), if any.
    // Taken only for a selected start with none of the inputs the early preparation leaves at their defaults.
    const bool multiplayer = static_cast<bool>(options_.lan);
    auto early = kind == LocalStartKind::selected && options_.load_path.empty() && !options_.saved_preparation
        && !params.destroyed_planet && !params.tsw_conflict && !params.selected_credits ? options_.early_skirmish : nullptr;
    if (attract) {
        AttractInputs inputs;
        inputs.map = options_.skirmish.map.value_or(std::string{});
        inputs.seed = options_.skirmish.seed.value_or(0U);
        inputs.ai = options_.attract_ai;
        inputs.placement_names = options_.attract_placement_names;
        inputs.model_volumes = options_.model_volumes;
        (*holder)->attract = std::move(inputs);
    }
    std::vector<BattleSource::Stage> stages;
    stages.push_back([&filesystem, &catalog, holder, channel, params, early, multiplayer](std::string& failure) -> bool {
        if (early && !early->consumed && early->request.multiplayer == multiplayer
            && early->request.options == params.selected_options && early->request.content
            && (multiplayer || early->request.manual_abilities == params.manual_abilities)
            && early->request.content->filesystem.get() == &filesystem && early->request.content->catalog.get() == &catalog) {
            early->consumed = true;
            // On the load worker: the main thread keeps polling while the early job finishes. A job that was cancelled or
            // refused hands nothing, and the stages below prepare the battle as usual. A cancelled load stops the job too.
            auto result = viewer::galactic::join_forwarding_cancel(early->result, *early->cancelled, channel->cancel.get());
            if (channel->cancel->load()) { failure = "load cancelled"; return false; }
            if (result && result->head && result->head->prep && result->head->prep->head_done) {
                *holder = result->head->prep;
                if (multiplayer) std::cerr << "EAWR live session: the battle takes the lobby's preparation" << std::endl;
                return true;
            }
        }
        return head_tables(**holder, *channel, filesystem, catalog, params, failure);
    });
    stages.push_back([&filesystem, &catalog, holder, channel, params](std::string& failure) -> bool {
        if ((*holder)->head_done) return true;
        return head_inputs(**holder, *channel, filesystem, catalog, params, failure);
    });
    stages.push_back([holder, channel, params](std::string& failure) -> bool {
        if ((*holder)->head_done) return true;
        return head_session(**holder, *channel, params, failure);
    });
    // 4: the AI scripts and the authoritative scoring. On the load worker too: a Lua state belongs to no thread, only to one at a time.
    const bool with_ai = options_.ai.value_or(true); // read here, on the main thread
    stages.push_back([this, &filesystem, &catalog, holder, with_ai](std::string& failure) -> bool {
        if (!with_ai) return true;
        if (!head_scoring(**holder, filesystem, catalog, failure)) return false;
        scoring_ = (*holder)->scoring;
        return true;
    });
    stages.push_back([this, &filesystem, holder, channel, with_ai](std::string& failure) -> bool {
        // Only handles move. The battle can bind its slots, icons, input and fog while effects
        // read the same immutable data. The join still precedes projectile slots and population.
        if (channel->cancel->load()) {
            if ((*holder)->effects) (*holder)->effects->stop();
            failure = "load cancelled";
            return false;
        }
        if (!with_ai) return true;
        if (!head_ai_scripts(**holder, filesystem, failure)) return false;
        auto& ai = *(*holder)->ai;
        for (const auto& note : ai.load_notes) std::cerr << core::format_diagnostic(note) << std::endl;
        ai_scripts_ = std::move(ai.scripts);
        ai_players_ = std::move(ai.players);
        return true;
    });
    // 5: the setup, the rules and the placed ships.
    const bool grouping = !options_.lan && !attract && options_.load_path.empty() && local_fleet_grouping();
    stages.push_back([this, attract, holder, grouping](std::string& failure) -> bool {
        const auto local = *holder;
        auto& fixture = local->fixture;
        auto& tables = local->tables;
        auto& inputs = *local->inputs;
        start_ = std::move(*local->start);
        if (attract) {
            // MAT-08, MAT-17: a demo battle is not a recorded skirmish. Its players hold no lobby slots
            // and it has no victory condition, which the skirmish recording metadata (SKSU) refuses, so
            // the setup carries the match identity alone and the session is never recorded as a match.
            setup_ = start_->setup;
            setup_->match_identity = start_->identity;
        } else {
            setup_ = skirmish::recording_setup(fixture, *start_);
        }
        if (grouping) setup_->space_fleet_grouping = true;
        if (options_.lan && !attract) *setup_ = lan_recording_setup(fixture, *start_);
        if (options_.lan && !attract && options_.skirmish.cheats_permitted) setup_->debug_permitted = true; // DC-7 #8374 staging: --eawr-skirmish-cheats on
        // DC-4 #8372: a single-player skirmish permits debug commands from the start (using one is what marks the game);
        // a LAN match keeps them off until its lobby allows them, and a demo battle has no player to type them.
        if (!options_.lan && !attract) setup_->debug_permitted = true;
        setup_->queue_identities = true; // PU-17/63.
        content_ = std::move(local->content);
        victory_ = skirmish::victory_rules(*start_, *tables);
        // #530: the skirmish economy (credits, the station build queues and hyperspace arrival).
        auto economy = skirmish::economy_rules(*start_, inputs, *tables);
        if (!economy) {
            failure = "live session economy: " + core::format_diagnostic(economy.error());
            return false;
        }
        economy_ = std::move(economy).value();
        {
            std::vector<std::string> dropped;
            skirmish::drop_skipped_menu_options(economy_, skirmish::skipped_type_ids(local->skipped), &dropped);
            for (const auto& line : dropped) std::cerr << "EAWR live session content: " << line << std::endl;
        }
        tables_ = std::move(tables);
        effects_ahead_ = std::move(local->effects);
        return true;
    });
    stages.push_back([this, &catalog, attract](std::string& failure) -> bool {
        auto& placed_ships_ = draw_bindings_->placed_ships;
        const auto human = std::find_if(start_->players.begin(), start_->players.end(),
            [](const battle::StartPlayer& player) { return player.human; });
        // MAT-10: a demo map has no local player; the view is only a spectator of its first player.
        const auto first = start_->players.empty() ? 1U : start_->players.front().player.player_id;
        player_ = options_.player.value_or(human != start_->players.end() ? human->player.player_id
                                                                          : (attract ? first : 1U));
        if (std::none_of(start_->players.begin(), start_->players.end(),
                [&](const battle::StartPlayer& player) { return player.player.player_id == player_; })) {
            failure = "--eawr-live-player " + std::to_string(player_) + " is not a player of the start";
            return false;
        }
        for (const battle::StartPlayer& player : start_->players) {
            team_of_player_[player.player.player_id] = player.player.team_id;
        }
        for (const battle::StartUnit& unit : start_->units) {
            SpacePopulation::Options::PlacedShip ship;
            ship.object_id = unit.type;
            ship.position = {to_float(unit.state.position.x), to_float(unit.state.position.y), to_float(unit.state.position.z)};
            ship.yaw_degrees = to_float(unit.yaw_degrees);
            ship.live_entity = unit.state.entity_id;
            const auto owner = std::find_if(start_->players.begin(), start_->players.end(),
                [&](const battle::StartPlayer& player) { return player.player.player_id == unit.state.owner; });
            if (owner != start_->players.end() && owner->colour) ship.team_colour = owner->colour->rgb;
            if (unit.role == battle::UnitRole::placed) {
                // MAT-08: a demo map's force is the map's own record, owned by the session now.
                session_records_.push_back(unit.record);
                // MAT-11 (#8554): the attract runs without colorization, so its ships take no colour from the map's owner.
                if (!attract) ship.colour_record = unit.record;
            } else if (unit.role == battle::UnitRole::map_object) {
                // The map draws this record's object; the session owns it now. Its team colour
                // stays the one the map's owner gives it.
                session_records_.push_back(unit.record);
                ship.colour_record = unit.record;
                // FW-24: map placements of any XML type without either fog behavior
                // draw independently of sensor contact, including placed derelict hulls.
                auto object = catalog.resolve(unit.type, data::Category::game_object);
                if (!object) { failure = core::format_diagnostic(object.error()); return false; }
                if (!live::map_prop_fog_bound(tag_text(object.value(), "Behavior"),
                                               tag_text(object.value(), "SpaceBehavior"))) {
                    unfogged_map_props_.push_back(unit.state.entity_id);
                }
            }
            ship_of_entity_.emplace(unit.state.entity_id, placed_ships_.size());
            core::load_profile::slot_composed("initial", ship.object_id);
            core::load_profile::unit_spawned(ship.object_id);
            owner_of_entity_.emplace(unit.state.entity_id, unit.state.owner);
            placed_ships_.push_back(std::move(ship));
        }
        std::sort(unfogged_map_props_.begin(), unfogged_map_props_.end());
        select_arrivals();
        return true;
    });
    return stages;
}

bool BattleSourceState::prepare_local(const vfs::Vfs& filesystem, const data::Catalog& catalog, std::string& failure, const LocalStartKind kind) {
    for (const auto& stage : local_stages(filesystem, catalog, kind)) {
        if (!stage(failure)) return false;
    }
    return true;
}

LocalSkirmishSource::LocalSkirmishSource(const LocalStartKind kind) : kind_(kind) {}

bool LocalSkirmishSource::prepare(BattlePreparation& prepared, const vfs::Vfs& files,
    const data::Catalog& catalog, std::string_view, std::string& failure) const {
    auto& state = prepared.state();
    return state.prepare_local(files, catalog, failure, kind_);
}

std::vector<BattleSource::Stage> LocalSkirmishSource::prepare_stages(BattlePreparation& prepared, const vfs::Vfs& files,
    const data::Catalog& catalog, std::string_view) const {
    return prepared.state().local_stages(files, catalog, kind_);
}

bool AttractSource::prepare(BattlePreparation& prepared, const vfs::Vfs& files,
    const data::Catalog& catalog, std::string_view, std::string& failure) const {
    return prepared.state().prepare_local(files, catalog, failure, LocalStartKind::attract);
}

std::vector<BattleSource::Stage> AttractSource::prepare_stages(BattlePreparation& prepared, const vfs::Vfs& files,
    const data::Catalog& catalog, std::string_view) const {
    return prepared.state().local_stages(files, catalog, LocalStartKind::attract);
}

BattleAiCapability LocalSkirmishSource::ai_capability() const noexcept { return BattleAiCapability::configurable; }
BattleAiCapability AttractSource::ai_capability() const noexcept { return BattleAiCapability::configurable; }

} // namespace eawr::presentation::godot_backend
