#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include <array>
#include <optional>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <tuple>
#include <vector>
#include <string_view>
#include <string>
#include "../support/env.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../support/result.hpp"
// WGA-485: bounded stock observation, sharing the campaign gate's real providers.
#include "galactic_support.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "ai_campaign_gate.hpp"
#include "eawr/script/foc/galactic_ai_state.hpp"
#include "galactic_ai_intent_commit.hpp"
#include "galactic_ai_outbox_state.hpp"
#include "../../src/campaign/galactic_ai_usability.hpp"
#include "../../src/campaign/galactic_ai_lane_inbox.hpp"
#include "eawr/campaign/live_conflict.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <variant>
using eawr::testing::must;

namespace {
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
using namespace galactic_test;

// W1 S2/S3 P4: what the AI's inbox holds (read from the saved async lane block): an actor loss or change, a bill the world decided
// against the billing view.
// stage_loss (#6337): the saved lane holds a non-empty stage-loss set; finished (async step 3b): a window finished and not adopted
struct InboxHolds { bool actor_change{}, bill{}, stage_loss{}, finished{}; };
InboxHolds inbox_holds(cp::GameSession& game) {
    InboxHolds holds;
    const auto saved = must(game.save_galactic_ai());
    if (!saved.state) return holds;
    const auto lane = saved.state->components.find("galactic-async");
    if (lane == saved.state->components.end()) return holds;
    const auto decoded = must(eawr::script::foc::galactic_ai::decode_outbox_state(lane->second, true));
    if (decoded.tail.empty()) return holds;
    constexpr std::string_view stage_losses_tag = "eawr-gcai-stage-losses";
    holds.stage_loss = std::search(decoded.tail.begin(), decoded.tail.end(), stage_losses_tag.begin(), stage_losses_tag.end()) != decoded.tail.end();
    constexpr std::string_view finished_tag = "eawr-gcai-finished-window";
    holds.finished = std::search(decoded.tail.begin(), decoded.tail.end(), finished_tag.begin(), finished_tag.end()) != decoded.tail.end();
    cp::GalacticAiLaneInbox inbox; must(inbox.restore_prefix(decoded.tail)); // the billing view block follows (W1 S3)
    using Change = gc::GalacticSession::NativeActorChange;
    for (const auto& entry : inbox.entries()) {
        if (std::holds_alternative<cp::GalacticAiRecordedBill>(entry)) holds.bill = true;
        const auto* delivery = std::get_if<eawr::script::foc::galactic_ai::NativeActions::Delivery>(&entry);
        const auto* batch = delivery ? std::get_if<eawr::script::foc::galactic_ai::NativeActions::ActorChangesDelivery>(delivery) : nullptr;
        if (batch && std::any_of(batch->changes.begin(), batch->changes.end(),
                [](const auto& change) { return change.kind == Change::Kind::lost || change.kind == Change::Kind::changed; }))
            holds.actor_change = true;
    }
    return holds;
}
std::filesystem::path game_root() {
    auto root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    if (!root) throw std::runtime_error("installed campaign gate requires EAWR_EAW_GAME_ROOT");
    return std::filesystem::path(std::move(*root));
}
// #7317: fork a stock window boundary, so a scripted child does not change the production-exactness arm. The fixture child
// has no forces and no automatic victory; the ordinary typed quit command returns it after every tick of a window was saved.
void battle_save_window(cp::GameSession& stock, const eawr::checkpoint::Identities& identities,
    eawr::checkpoint::GameLoadOptions restore, gc::PlayerId ai_player,
    gc::PlayerId human, gc::SeatId seat, eawr::script::foc::galactic_ai::AsyncSchedule schedule) {
    namespace ck = eawr::checkpoint;
    namespace tt = eawr::sim::tactical;
    const eawr::platform::ThreadWorkerAdapter executor(4);
    // Diagnostic (see the probes below): the child is staged in this fixture's own parent, never in a session that was
    // itself restored from a save, so the saves below are first-generation saves.
    struct { cp::GameSession& session; } branch{stock};
    cp::ConflictRecord conflict;
    const auto snapshot = branch.session.galaxy().snapshot();
    const auto defended = std::find_if(snapshot->planets().begin(), snapshot->planets().end(),
        [human](const auto& planet) { return planet.owner == human; });
    galactic_campaign_gate::check(defended != snapshot->planets().end(), "the scripted child has a human-owned destination");
    conflict.planet = defended->id;
    conflict.invader = ai_player; conflict.defender = human;
    conflict.tactical.content_identity = branch.session.galaxy().setup().content_identity;
    for (const auto player : {std::min(ai_player, human), std::max(ai_player, human)})
        conflict.tactical.players.push_back({player, player, player, 1});
    conflict.seats = {{seat, human}};
    const auto feed = [&](auto& game, std::uint64_t offset) {
        if (offset == 1) {
            // The preceding step may reserve another lane block; take the child identity at its actual staging tick.
            conflict.id = game.galaxy().next_entity_id(); conflict.tactical.first_free_entity_id = conflict.id + 1;
            must(game.stage_battle(conflict, {}, cp::ScriptRequirement::none));
        }
        if (offset == 17) {
            galactic_campaign_gate::check(game.battle(), "the scripted child stays live through the whole save window");
            tt::TacticalReplay envelope; envelope.setup.players = conflict.tactical.players;
            envelope.final_tick_count = game.battle()->completed_tick() + 1;
            envelope.commands.push_back({{game.battle()->completed_tick(), human, 1}, {}, tt::QuitPayload{}});
            const auto bytes = must(tt::write_replay(envelope));
            const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
            const auto start = header + envelope.setup.players.size() * 24 + 4;
            gc::TacticalLayerCommand quit{conflict.id, bytes[start + 20], {bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end()}};
            const auto recording = must(game.checkpoint_recording()); std::uint64_t sequence{};
            for (const auto& accepted : recording.commands.commands)
                if (accepted.key.seat == seat) sequence = std::max(sequence, accepted.key.sequence);
            must(game.submit({{game.completed_tick(), seat, sequence + 1}, std::move(quit)}));
        }
        static_cast<void>(galactic_campaign_gate::unattended_human_input(game));
    };
    std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>> saves;
    std::map<std::uint64_t, std::string> hashes;
    std::size_t finished_saves{};
    for (std::uint64_t offset = 0; offset <= 32; ++offset) {
        feed(branch.session, offset);
        const auto state = must(branch.session.step(executor)); hashes.emplace(offset, state.state_hash.get());
        if (offset == 1) galactic_campaign_gate::check(branch.session.battle(), "the scripted battle enters inside the lane window");
        if (offset >= 1 && offset <= 15) {
            if (offset == 1) std::cout << "GCAI-BATTLE-SAVE live offset=1" << branch.session.hash_components() << std::endl;
            if (inbox_holds(branch.session).finished) ++finished_saves;
            saves.emplace_back(offset, must(ck::save_game_checkpoint(branch.session, identities)));
        }
    }
    galactic_campaign_gate::check(!branch.session.battle(), "the scripted child returns before continuation comparison ends");
    if (schedule.adopt_delay == schedule.batch_ticks)
        galactic_campaign_gate::check(finished_saves == saves.size(), "every full-delay battle-entry save holds finished output");
    std::size_t compared{};
    for (const auto& [saved_offset, bytes] : saves) for (const std::size_t workers : {1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter workers_executor(workers);
        if (workers == 1) {
            // Diagnostic (removed once the row passes): which restore variant loads a save that holds the live child.
            auto without_scripts = restore; without_scripts.script_requirement = cp::ScriptRequirement::none;
            for (const auto& [label, variant_in] : {std::pair{"child-save/as-is", restore}, std::pair{"child-save/scripts-none", without_scripts}}) {
                const auto& variant = variant_in;
                const auto result = ck::load_game_checkpoint(bytes, identities, variant, workers_executor);
                std::cout << "GCAI-BATTLE-SAVE probe " << label << " offset=" << saved_offset << (result ? " ok" : " FAIL " + result.error().message) << std::endl;
            }
        }
        auto loaded = must(ck::load_game_checkpoint(bytes, identities, restore, workers_executor));
        galactic_campaign_gate::check(must(ck::save_game_checkpoint(loaded.session, identities)) == bytes,
            "a stock save inside a real child round trips exactly");
        for (auto next = saved_offset + 1; next <= 32; ++next) {
            feed(loaded.session, next);
            galactic_campaign_gate::check(must(loaded.session.step(workers_executor)).state_hash.get() == hashes.at(next),
                "every saved battle-entry window resumes equally through the child return on 1/2/4/8 workers");
            ++compared;
        }
    }
    std::cout << "GCAI-ASYNC-P4 trigger=battle_entry saves=" << saves.size() << " finished_saves=" << finished_saves << " compared_ticks=" << compared
        << " returned=true equal=true" << std::endl;
}
// One stock day on `workers` simulation workers. The P4 sweep runs inside the 4-worker day.
struct DayResult {
    std::string final_hash;
    std::string galaxy_hash;
    // overlay_refused, stale, at_once, queued, drained, late, out_of_order, bills_viewed, billing_direct, billing_view_mismatch,
    // marks_outside_window
    std::array<std::uint64_t, 11> tally{};
    bool opponents{true}, conquest_goals{true};
    bool refusal_floor{true}, strategic_floor{true};
    // Async step 3 exit: the session hash after every tick (index = tick - 1), the digest of every sweep save by "trigger/tick", the tick
    // each of the four sweeps started at, and (EAWR_GCAI_TRACE_COMPONENTS) the hash components of every tick.
    std::vector<std::string> tick_hashes;
    std::map<std::string, std::string> save_digests;
    std::array<std::uint64_t, 4> sweep_first{};
    std::vector<std::string> components;
};
// The first tick whose hash differs between two runs, with both hashes (and their components when traced): the late-inline gate says
// where the body's timing leaked into the world's state.
void expect_same_ticks(const DayResult& a, const DayResult& b, const std::string& what) {
    galactic_campaign_gate::check(a.tick_hashes.size() == b.tick_hashes.size(), what + ": the same number of ticks");
    for (std::size_t index = 0; index < std::min(a.tick_hashes.size(), b.tick_hashes.size()); ++index) {
        if (a.tick_hashes[index] == b.tick_hashes[index]) continue;
        std::cout << "GCAI-LATE-TICK-DIFF " << what << " tick=" << index + 1 << "\n  a=" << a.tick_hashes[index] << "\n  b=" << b.tick_hashes[index] << std::endl;
        if (index < a.components.size() && index < b.components.size())
            std::cout << "  a.components:" << a.components[index] << "\n  b.components:" << b.components[index] << std::endl;
        galactic_campaign_gate::check(false, what + ": the per-tick session hash is equal on every tick (first difference above)");
        return;
    }
}
DayResult run_day(std::size_t workers, eawr::script::foc::galactic_ai::AsyncSchedule schedule, bool full_window,
    const std::array<std::uint64_t, 4>* fixed_first = nullptr, bool trace_components = false, bool long_sweep = false) {
    DayResult result;
    std::cout << "GCAI-REFUSAL-RUN workers=" << workers << " begin" << std::endl;
    const auto root = game_root();
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(must(eawr::vfs::resolve_manifest_mount(id, root / folder / "Data")).mount);
    auto files = must(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = must(eawr::data::load_catalog(files, eawr::data::Profile::foc));
    const auto data = must(eawr::data::galactic::load_galactic_data(files, loaded.catalog));
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    // Stock single-player authoring supplies Human to eager perception and Lua
    // equations (WGA-417/418/422). Keep both observed AI players and use the
    // actual Equal Footing Underworld campaign's authored human seat.
    constexpr std::string_view campaign = "Sandbox_Equal_Footing_Underworld";
    const auto* source = data.campaign(campaign);
    galactic_campaign_gate::check(source && source->starting_active_player == "Underworld", "stock day campaign has its authored human seat");
    cp::CampaignSetupOptions options; options.forced_seed = 1;
    std::map<gc::PlayerId, std::string> names;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        const bool human = faction.name == source->starting_active_player;
        options.players.push_back({{id, id, 0}, faction.name, true}); names[id] = faction.name;
        options.seats.push_back({gc::SeatId{id}, id, human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, human ? id : 0});
        if (human) options.solo_reference_human = id;
    }
    std::vector<std::string> originals; for (const auto& type : types.types) originals.push_back(type.name);
    std::sort(originals.begin(), originals.end());
    for (const auto& name : originals) options.types.push_back({options.types.size() + 1, name});
    const auto plan = must(cp::plan_live_campaign_setup(files, data, types, campaign, options, "Normal_Default"));
    const auto* fog = data.constant("AIUsesFogOfWarGalactic");
    galactic_campaign_gate::check(fog, "stock AI fog policy exists");
    const auto setup = must(cp::prepare_stock_galactic_ai_runtime(files, loaded.catalog, data, types, plan, {},
        std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers),
        eawr::data::retail::boolean(fog->text).value(), gc::galactic_max_objects, gc::galactic_max_objects, "Normal_Default",
        eawr::script::foc::galactic_ai::retail_service_periods, schedule));
    auto observed = std::make_shared<galactic_campaign_gate::Observations>();
    for (const auto& player : setup->lifecycle.players) observed->players.emplace(player.player, galactic_campaign_gate::PlayerProgress{});
    const auto services = must(cp::prepare_live_campaign_services(files, loaded.catalog, data, types, plan, "Normal_Default"));
    auto root_owner = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(files, loaded.catalog, data, types, plan));
    const auto usability = must(cp::prepare_stock_galactic_ai_usability(data, plan, setup->perception));
    cp::GalacticAiStockQueryFactory queries = [usability] {
        auto provider = std::make_shared<cp::GalacticAiUsabilityProvider>(usability);
        cp::GalacticAiStockQueries out;
        out.usability = [provider](auto player, const auto& snapshot, auto planet) { return provider->usability(player, snapshot, planet); };
        out.connectivity_publication = [provider](const auto& parent, auto& world, auto& engine, const auto& workers) { return provider->connectivity_publication(parent, world, engine, workers); };
        out.movement = [provider](auto player, const auto& snapshot, const auto& world, const auto& engine, const auto& workers) { return provider->movement(player, snapshot, world, engine, workers); };
        out.external.emplace("GALACTIC_USABILITY", std::move(provider));
        return eawr::core::Result<cp::GalacticAiStockQueries>::success(std::move(out));
    };
    const auto make_provider_factory = [&] {
        return must(cp::stock_galactic_ai_providers(setup, services.stock_starting_forces, space, queries,
            [observed](auto view) { observed->runtimes.push_back(std::move(view)); },
            [observed](const auto& notice) { observed->battle(notice); }));
    };
    auto factory = make_provider_factory();
    eawr::platform::CampaignServiceConfiguration configuration;
    configuration.configure = [&](auto& game) { return cp::configure_live_campaign_conflicts(game, files, loaded.catalog, data, types, plan, space); };
    configuration.restore.configure_session = configuration.configure;
    configuration.restore.content = [space](const auto& conflict) { return space->content(conflict); };
    must(cp::configure_galactic_ai_runtime(configuration, setup, std::move(factory)));
    must(configuration.configure(*root_owner.game()));
    must(configuration.configure_native_ai(*root_owner.game()));

    struct Counts {
        std::uint64_t started{}, released{}, expired{}, hostile{}, first{};
        std::set<gc::FleetId> trips; // the fleets with a hostile step
    };
    std::map<gc::PlayerId, Counts> counts;
    std::map<gc::PlayerId, std::string> steps; // the 4-worker day: every fleet step up to tick 6000 as "tick:planet[*](members)", * = counted as hostile
    std::set<std::tuple<std::uint64_t, gc::PlayerId, std::string, std::string>> logged;
    std::set<std::tuple<std::uint64_t, std::uint64_t, std::uint64_t>> moves;
    std::map<gc::FleetId, gc::PlayerId> fleet_owners;
    std::map<eawr::sim::EntityId, std::uint64_t> missing_actors; // actor the AI holds that the world has not -> tick of the check
    std::set<eawr::sim::EntityId> missing_before; // the same at the look one apply_lag before the check
    std::map<eawr::sim::EntityId, std::uint64_t> unmapped_builds; // paid queue entry of an AI builder with no purchase row in the AI state -> first tick seen
    // build -> the tick its AI purchase row was first seen completed or failed. The AI closes a row when its (staged) decision is made; the
    // world applies that decision from the apply delay on, so for up to that long a closed row and its still-queued entry are the design.
    std::map<eawr::sim::EntityId, std::uint64_t> closed_rows;
    for (const auto& fleet : root_owner.game()->galaxy().snapshot()->fleets()) fleet_owners[fleet.id] = fleet.owner;
    // W1 S2 P4 (async only): from the first tick whose inbox holds an actor loss or change, save the game at each of the next
    // 15 ticks (one whole window, so the sweep crosses the drain), then load each save and continue it past the next drain:
    // every tick must equal the uninterrupted run. Every save is loaded on 1, 2, 4 and 8 workers.
    // W1 S3: a second sweep starts at the first tick whose inbox holds a bill the world decided against the billing view and the AI
    // has not applied yet (such a save restores against a queue that is already billed). The two sweeps run independently.
    namespace ck = galactic_campaign_gate::ck;
    const auto identities = ck::game_identities(root_owner.game()->galaxy().setup());
    const bool async = setup->lifecycle.schedule.apply_delay != 0;
    // A decision the AI makes in the window starting at tick s reaches the world from s + the apply delay: until then the AI's row may be
    // closed while the world still queues the entry.
    const std::uint64_t apply_lag = setup->lifecycle.schedule.apply_delay + setup->lifecycle.schedule.batch_ticks;
    constexpr std::uint64_t p4_span = 15, p4_follow = 16;
    struct Sweep {
        const char* trigger{};
        std::uint64_t first{}, bill_saves{}, loss_saves{}, finished_saves{};
        std::uint64_t span{p4_span};
        bool done{};
        std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>> saves;
        std::map<std::uint64_t, std::string> hashes;
    };
    std::array<Sweep, 4> sweeps{};
    std::set<std::uint64_t> pause_ticks; // ticks whose events say the galaxy paused
    std::uint64_t instance_copy_mismatches{}; // step 2c-3 owner check: ticks where the sim-side AI instance id copy differs from the live list
    // Step 2c-2 (R2): the human seat pauses and resumes the galaxy twice, once across a window boundary and once for two ticks, so the
    // lane serves windows while the world's tick is held. The fourth sweep saves every tick of the first pause's window and loads it.
    struct Episode { std::uint64_t tick, sequence; bool pause; };
    constexpr std::array<Episode, 4> episodes{{{1507, 1, true}, {1530, 2, false}, {3001, 3, true}, {3002, 4, false}}};
    const auto human_seat = gc::SeatId{options.solo_reference_human.value()};
    const auto feed = [&](auto& session, std::uint64_t step_tick) {
        for (const auto& episode : episodes) {
            if (episode.tick != step_tick) continue;
            if (episode.pause) must(session.submit({{session.completed_tick(), human_seat, episode.sequence}, gc::PauseGalaxy{}}));
            else must(session.submit({{session.completed_tick(), human_seat, episode.sequence}, gc::ResumeGalaxy{}}));
        }
    };
    std::uint64_t oracle_due_ticks{}; // step 2c-3 (R5): ticks the native oracle trace would capture the full AI state on
    std::uint64_t published_differs{}, observed_ticks{}; // W1 S4: ticks whose per-tick native digest is not the live composition
    sweeps[0].trigger = "actor_change"; sweeps[1].trigger = "bill"; sweeps[2].trigger = "stage_loss"; sweeps[3].trigger = "pause";
    // Late inline: the first sweep saves two consecutive windows, so every tick of a window (its cut, the ticks before its body, its
    // body tick, the finished-not-adopted ticks) is saved, loaded and continued on 1/2/4/8 workers whatever the sweep's phase is.
    if (long_sweep) sweeps[0].span = 2 * static_cast<std::uint64_t>(schedule.batch_ticks);
    for (std::uint64_t tick = 1; tick <= 6000; ++tick) {
        feed(*root_owner.game(), tick);
        const auto state = must(root_owner.game()->step(*setup->executor));
        result.final_hash = state.state_hash.get();
        result.tick_hashes.push_back(result.final_hash);
        if (trace_components) result.components.push_back(root_owner.game()->hash_components());
        if (async && workers == 4 && tick == 2 * schedule.batch_ticks) {
            const auto observations_before = *observed;
            // The fixture child has no forces and no AI scene, so it must not run through the stock space entry (its AI
            // scene preparation refuses a record without a skirmish setup: that refusal is correct for a real conflict and
            // is untouched). Build the same restore chain as the stock one (conflict adapters, story, then the AI runtime's
            // wrapper that installs the economic and native replay owners) over a content-only conflict layer.
            const auto fixture_content = [](const auto&) { return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({}); };
            eawr::platform::CampaignServiceConfiguration battle_configuration;
            battle_configuration.configure = [&, fixture_content](auto& game) {
                return cp::install_live_conflict_adapters(game, files, loaded.catalog, data, types, plan, fixture_content);
            };
            battle_configuration.restore.configure_session = battle_configuration.configure;
            battle_configuration.restore.content = fixture_content;
            must(cp::configure_galactic_ai_runtime(battle_configuration, setup, make_provider_factory()));
            // A session restores only through the services it was saved under (the stock parent restored through this
            // content-only chain differs in its saved session and multiplayer-resume sections, as it must). So the fixture
            // runs its own parent, configured with these services from tick 0, up to the same tick, and forks that one.
            auto battle_root = must(cp::CampaignRoot::create(plan, services));
            must(battle_configuration.configure(*battle_root.game()));
            must(battle_configuration.configure_native_ai(*battle_root.game()));
            for (std::uint64_t battle_tick = 1; battle_tick <= tick; ++battle_tick) {
                feed(*battle_root.game(), battle_tick);
                (void)must(battle_root.game()->step(*setup->executor));
            }
            const auto battle_identities = ck::game_identities(battle_root.game()->galaxy().setup());
            // Diagnostic (removed once the row passes): which parent restores through which service chain.
            {
                const eawr::platform::ThreadWorkerAdapter probe_pool(4);
                const auto probe = [&](const char* label, cp::GameSession& parent, const ck::GameLoadOptions& chain) {
                    const auto parent_identities = ck::game_identities(parent.galaxy().setup());
                    const auto bytes = must(ck::save_game_checkpoint(parent, parent_identities));
                    const auto loaded_probe = ck::load_game_checkpoint(bytes, parent_identities, chain, probe_pool);
                    std::cout << "GCAI-BATTLE-SAVE probe " << label << (loaded_probe ? " ok" : " FAIL " + loaded_probe.error().message) << std::endl;
                };
                probe("stock-parent/stock-chain", *root_owner.game(), configuration.restore);
                probe("stock-parent/fixture-chain", *root_owner.game(), battle_configuration.restore);
                probe("fixture-parent/fixture-chain", *battle_root.game(), battle_configuration.restore);
                probe("fixture-parent/stock-chain", *battle_root.game(), configuration.restore);
                auto without_scripts = battle_configuration.restore; without_scripts.script_requirement = cp::ScriptRequirement::none;
                probe("fixture-parent/fixture-chain+scripts-none", *battle_root.game(), without_scripts);
            }
            auto battle_restore = battle_configuration.restore;
            battle_save_window(*battle_root.game(), battle_identities, std::move(battle_restore),
                setup->lifecycle.players.front().player, options.solo_reference_human.value(), human_seat, schedule);
            *observed = observations_before;
        }
        const bool sweeping = async && workers == 4 && tick >= 300;
        const bool saving = std::any_of(sweeps.begin(), sweeps.end(), [&](const auto& sweep) {
            return sweep.first && tick < sweep.first + sweep.span;
        });
        // Late inline: reading the saved lane block finishes a body that is cut but not run, so the late arms do not look for the sweeps'
        // triggers tick by tick; they start the sweeps at the ticks the early reference found (the saves of the sweeps finish the body).
        const bool trigger_tick = fixed_first && std::any_of(fixed_first->begin(), fixed_first->end(), [&](auto first) { return first == tick; });
        const auto holds = sweeping && (fixed_first ? (saving || trigger_tick)
                : (!sweeps[0].first || !sweeps[1].first || !sweeps[2].first || saving || tick == episodes[0].tick))
            ? inbox_holds(*root_owner.game()) : InboxHolds{};
        if (fixed_first) {
            for (std::size_t index = 0; index < sweeps.size(); ++index)
                if (sweeping && !sweeps[index].first && (*fixed_first)[index] == tick) sweeps[index].first = tick;
        } else {
            if (sweeping && !sweeps[0].first && holds.actor_change) sweeps[0].first = tick;
            if (sweeping && !sweeps[1].first && holds.bill) sweeps[1].first = tick;
            if (sweeping && !sweeps[2].first && holds.stage_loss) sweeps[2].first = tick;
            if (sweeping && !sweeps[3].first && tick == episodes[0].tick) sweeps[3].first = tick;
        }
        for (auto& sweep : sweeps) {
            if (!sweep.first || sweep.done) continue;
            if (tick < sweep.first + sweep.span) {
                if (holds.bill) ++sweep.bill_saves;
                if (holds.stage_loss) ++sweep.loss_saves;
                if (holds.finished) ++sweep.finished_saves;
                sweep.saves.emplace_back(tick, must(ck::save_game_checkpoint(*root_owner.game(), identities)));
                const auto& saved_bytes = sweep.saves.back().second;
                result.save_digests.emplace(std::string(sweep.trigger) + "/" + std::to_string(tick),
                    eawr::core::sha256_hex(std::span<const std::uint8_t>(saved_bytes.data(), saved_bytes.size())));
            }
            if (tick > sweep.first && tick <= sweep.first + sweep.span + p4_follow) sweep.hashes.emplace(tick, state.state_hash.get());
            if (tick != sweep.first + sweep.span + p4_follow) continue;
            if (full_window)
                galactic_campaign_gate::check(sweep.finished_saves == sweep.saves.size(),
                    "P4: with a whole-window adoption delay every saved tick holds a finished window");
            // Restored sessions report their own battles to the shared observer: keep the day's counts to the control run.
            const auto players_before = observed->players;
            std::size_t compared{};
            for (const auto& [saved_tick, bytes] : sweep.saves) {
                for (const std::size_t count : {1, 2, 4, 8}) {
                    const eawr::platform::ThreadWorkerAdapter executor(count);
                    auto restored = must(ck::load_game_checkpoint(bytes, identities, configuration.restore, executor));
                    galactic_campaign_gate::check(must(ck::save_game_checkpoint(restored.session, identities)) == bytes,
                        "P4: a save taken while the inbox is non-empty loads and saves the same bytes");
                    for (auto next = saved_tick + 1; next <= sweep.first + sweep.span + p4_follow; ++next) {
                        feed(restored.session, next);
                        const auto resumed = must(restored.session.step(executor));
                        galactic_campaign_gate::check(resumed.completed_tick == next && resumed.state_hash.get() == sweep.hashes.at(next),
                            "P4: a session saved and loaded inside an async window continues exactly as the uninterrupted run");
                        ++compared;
                    }
                }
            }
            observed->players = players_before;
            std::cout << "GCAI-ASYNC-P4 trigger=" << sweep.trigger << " first_tick=" << sweep.first << " saves=" << sweep.saves.size()
                << " bill_saves=" << sweep.bill_saves << " stage_loss_saves=" << sweep.loss_saves << " finished_saves=" << sweep.finished_saves
                << " compared_ticks=" << compared << " equal=true" << std::endl;
            sweep.saves.clear(); sweep.done = true;
        }
        const auto engine = observed->runtimes.front().engine.lock();
        if (!engine) throw std::runtime_error("day-run native engine owner expired");
        for (const auto& row : engine->records()) {
            if (row.event != "assembly_sync_started" && row.event != "assembly_sync_released" && row.event != "assembly_sync_expired") continue;
            if (!logged.emplace(row.tick, row.player, row.event, row.detail).second) continue;
            auto& count = counts[row.player];
            if (row.event == "assembly_sync_started") ++count.started;
            if (row.event == "assembly_sync_released") ++count.released;
            if (row.event == "assembly_sync_expired") ++count.expired;
        }
        for (const auto& fleet : state.galaxy->fleets()) fleet_owners[fleet.id] = fleet.owner;
        for (const auto& event : state.galaxy->events()) if (event.kind == gc::GalacticEventKind::galaxy_paused) pause_ticks.insert(event.tick);
        if (const auto* bridge = root_owner.game()->galactic_scripts(); bridge && !bridge->ai_instance_copy_matches()) ++instance_copy_mismatches;
        if (const auto bought = observed->runtimes.front().actions.lock())
            for (const auto& [build, row] : bought->purchases()) if ((row.failed || row.completed) && !closed_rows.contains(build)) closed_rows.emplace(build, tick);
        for (const auto& event : state.galaxy->events()) {
            if (event.kind != gc::GalacticEventKind::movement_begin || !moves.emplace(event.tick, event.subject, event.value).second) continue;
            const auto planet = std::find_if(state.galaxy->planets().begin(), state.galaxy->planets().end(),
                [&](const auto& row) { return row.id == event.value; });
            const auto player = fleet_owners.find(event.subject);
            if (player == fleet_owners.end() || planet == state.galaxy->planets().end()) throw std::runtime_error("day-run movement attribution missing");
            if (workers == 4) {
                std::string place = std::to_string(event.value), members;
                for (const auto& row : plan.locations()) if (row.planet && row.planet->id == event.value) place = row.original_type;
                for (const auto& fleet : state.galaxy->fleets()) if (fleet.id == event.subject) for (const auto& member : fleet.members)
                    members += (members.empty() ? "" : ",") + (member.type && member.type <= originals.size() ? originals[member.type - 1] : std::to_string(member.type));
                steps[player->second] += " " + std::to_string(event.tick) + ":" + place + (planet->owner != player->second ? "*" : "") + "(" + members + ")";
            }
            if (planet->owner != player->second) {
                auto& count = counts[player->second]; ++count.hostile; count.trips.insert(event.subject);
                if (!count.first) count.first = event.tick;
            }
        }
        // Actors the AI freestore holds that are not in the galaxy; the lane's own pending identities (at or above the lane floor) are not
        // applied yet.
        const auto missing_now = [&] {
            const auto actions = observed->runtimes.front().actions.lock();
            const auto store = actions ? actions->freestore_owner().lock() : nullptr;
            if (!store) throw std::runtime_error("day-run freestore owner expired");
            const auto lane_begin = actions->lane_floor();
            const auto rows = state.galaxy->actor_records();
            std::set<eawr::sim::EntityId> out;
            for (const auto& [id, facts] : store->inventory()) {
                if ((lane_begin && id >= lane_begin) || facts.dead || facts.deleting) continue;
                const auto at = std::lower_bound(rows.begin(), rows.end(), id, [](const auto& row, auto key) { return row.id < key; });
                if (at == rows.end() || at->id != id) out.insert(id);
            }
            return out;
        };
        if ((tick + apply_lag) % 300 == 0) missing_before = missing_now();
        if (tick % 300 == 0) {
            // Every actor the AI freestore holds must be in the galaxy. The AI hears of a loss at its next window (a unit lost at tick
            // 3898 left the freestore at 3910), so only an actor that is also missing one apply_lag earlier counts. A leak here later
            // fails a garrison read and retires the AI player for good.
            const auto actions = observed->runtimes.front().actions.lock();
            if (!actions) throw std::runtime_error("day-run action owner expired");
            if (state.galaxy->production()) for (const auto& planet : state.galaxy->production()->planets)
                for (const auto& queue : planet.queues) for (const auto& entry : queue) {
                    const auto& owners = state.galaxy->production()->players;
                    const auto builder = std::find_if(owners.begin(), owners.end(), [&](const auto& row) { return row.player == entry.builder; });
                    if (builder == owners.end() || builder->human) continue;
                    const auto bought = actions->purchases().find(entry.build_id);
                    const auto closed = bought != actions->purchases().end() && (bought->second.completed || bought->second.failed);
                    const auto closed_at = closed_rows.find(entry.build_id);
                    const bool closed_too_long = closed && (closed_at == closed_rows.end() || tick - closed_at->second > apply_lag);
                    if (bought == actions->purchases().end() || closed_too_long) {
                        if (unmapped_builds.emplace(entry.build_id, tick).second) {
                            std::cout << "UNMAPPED_BUILD id=" << entry.build_id << " builder=" << entry.builder << " planet=" << planet.planet << " type=" << entry.type << " tick=" << tick << (bought == actions->purchases().end() ? " no_row" : " row_closed") << std::endl;
                            if (bought != actions->purchases().end())
                                std::cout << "UNMAPPED_ROW id=" << entry.build_id << " completed=" << bought->second.completed << " failed=" << bought->second.failed
                                    << " orphan=" << bought->second.orphan << " task_finished=" << bought->second.task_finished << " closed_at="
                                    << (closed_at == closed_rows.end() ? 0 : closed_at->second) << " apply_lag=" << apply_lag << std::endl;
                        }
                    }
                }
            for (const auto id : missing_now()) if (missing_before.contains(id)) missing_actors.emplace(id, tick);
        }
        // W1 S4 visibility: on the async schedule the per-tick native digest composes the window's published AI digests (visible
        // from its apply tick), so it differs from the live composition while the AI has changed since; on the reference it never does.
        if (workers == 4) {
            const auto composed = observed->runtimes.front().state.lock();
            if (!composed) throw std::runtime_error("day-run composed native state expired");
            const auto per_tick = must(composed->sync_hash());
            const auto live = eawr::script::foc::galactic_ai::compose_native_sync_digests(must(composed->sync_digests()));
            if (per_tick != live) ++published_differs;
            ++observed_ticks;
            if (composed->oracle_capture_due(state.completed_tick)) ++oracle_due_ticks;
        }
        if (tick % 600 == 0) std::cout << "synchronized-day progress tick=" << state.completed_tick << std::endl;
    }
    galactic_campaign_gate::check(root_owner.game()->completed_tick() == 6000, "bounded stock observation reaches its exact tick limit");
    for (std::size_t index = 0; index < sweeps.size(); ++index) result.sweep_first[index] = sweeps[index].first;
    result.galaxy_hash = root_owner.game()->galaxy().state_sha256();
    if (workers == 4) {
        std::cout << "GCAI-ASYNC-PUBLISHED workers=4 ticks_reading_publication=" << published_differs << std::endl;
        // Review #6425: the AI-owned state changes on every serviced tick of the stock day, so on the async day every observed tick
        // (6000) reads the publication.
        std::cout << "GCAI-ASYNC-ORACLE workers=4 capture_ticks=" << oracle_due_ticks << " of " << observed_ticks << std::endl;
        // Step 2c-3 (R5): the per-tick oracle capture reads the full AI state; on the async schedule only on the ticks the AI ran (at most
        // one per window, at least one), on the synchronous reference every tick.
        galactic_campaign_gate::check(async ? (oracle_due_ticks >= 1 && oracle_due_ticks <= 6000 / setup->lifecycle.schedule.batch_ticks)
            : oracle_due_ticks == observed_ticks, "the native oracle captures the full AI state only on the ticks the async AI ran");
        // A late first window has not run its body before its own tick K - 1: the AI state still equals the bootstrap publication until then.
        const std::uint64_t unchanged_allowed = schedule.late_inline ? schedule.batch_ticks : 0;
        galactic_campaign_gate::check(observed_ticks == 6000 && (async ? published_differs <= observed_ticks && published_differs + unchanged_allowed >= observed_ticks : published_differs == 0),
            "W1 S4: the async per-tick native digest reads the window's publication; the reference reads the live state");
    }
    galactic_campaign_gate::check(!async || workers != 4 || sweeps[0].done, "P4: the async day reaches a window whose inbox holds an actor loss or change");
    // #6337: the day must reach a save that holds a pending stage loss (otherwise the round trip below proves nothing about the set).
    galactic_campaign_gate::check(!async || workers != 4 || (sweeps[2].done && sweeps[2].loss_saves != 0), "P4: the async day reaches a save holding a non-empty stage-loss set");
    std::cout << "GCAI-ASYNC-PAUSE workers=" << workers << " pauses=" << pause_ticks.size() << std::endl;
    galactic_campaign_gate::check(pause_ticks.size() == 2, "the day paused the galaxy twice (the lane served windows while the world's tick was held)");
    galactic_campaign_gate::check(!async || workers != 4 || sweeps[3].done, "P4: the pause window is saved at every tick, loaded and continued (pause/resume fed again after each load)");
    // Async step 3b: with an adoption delay the sweeps must save a window that finished and is not adopted yet (and load it on 1/2/4/8).
    galactic_campaign_gate::check(setup->lifecycle.schedule.adopt_delay == 0 || workers != 4
            || sweeps[0].finished_saves + sweeps[1].finished_saves + sweeps[2].finished_saves != 0,
        "P4: the adopt-delay day saves a finished window before its adoption");
    galactic_campaign_gate::check(setup->lifecycle.schedule.adopt_delay != 0 || sweeps[0].finished_saves + sweeps[1].finished_saves
            + sweeps[2].finished_saves == 0, "without an adoption delay no finished window is ever saved");
    // Runtime wiring of the identity blocks (W1 S0): on an async schedule every window reserved its entity and invasion blocks in
    // the world when it began, so the world's counters stand at or above the lane frontier (the end of the newest block).
    {
        const auto saved = must(root_owner.game()->save_galactic_ai());
        const auto lane = saved.state ? saved.state->components.find("galactic-async") : decltype(saved.state->components.end()){};
        galactic_campaign_gate::check(saved.state && lane != saved.state->components.end(), "the async lane state is saved");
        const auto decoded = must(eawr::script::foc::galactic_ai::decode_outbox_state(lane->second, true));
        if (decoded.schedule.apply_delay != 0) {
            const auto& galaxy = root_owner.game()->galaxy();
            std::cout << "GCAI-ASYNC-BLOCKS world_next_id=" << galaxy.next_entity_id() << " lane_frontier_id=" << decoded.frontier.id
                << " world_next_invasion=" << galaxy.next_native_invasion_id() << " lane_frontier_invasion=" << decoded.frontier.invasion << std::endl;
            galactic_campaign_gate::check(galaxy.next_entity_id() >= decoded.frontier.id
                && galaxy.next_native_invasion_id() >= decoded.frontier.invasion,
                "every async window reserved its identity blocks in the world when it began");
        }
    }
    // Apply-time refusals of what the async lane decided (the W1 parity hard condition: all zero). Printed before the checks below.
    if (const auto& tally = observed->runtimes.front().apply_tally) {
        std::cout << "GCAI-ASYNC-TALLY overlay_refused=" << tally->overlay_refused << " stale=" << tally->stale;
        for (std::size_t kind = 0; kind < tally->refused.size(); ++kind)
            std::cout << " refused_" << eawr::script::foc::galactic_ai::intent_kind_name(static_cast<eawr::script::foc::galactic_ai::IntentKind>(kind))
                << '=' << tally->refused[kind];
        std::cout << std::endl;
        result.tally = {tally->overlay_refused, tally->stale, tally->delivered_at_once, tally->queued, tally->drained, tally->late,
            tally->out_of_order, tally->bills_viewed, tally->billing_direct, tally->billing_view_mismatch, tally->marks_outside_window};
        // Async step 2 exit counter: writes to the AI's own state made while the window body is not open (the world side applying
        // loss notices and refusal hooks). Printed always; step 2 gates it at zero once the writers are routed through the inbox.
        if (const auto& probe = observed->runtimes.front().write_probe) {
            using Writer = eawr::script::foc::GalacticAiWriteProbe::Writer;
            std::cout << "GCAI-ASYNC-WRITES workers=" << workers << " armed=" << probe->armed()
                << " outside_engine=" << probe->outside(Writer::engine) << " outside_actions=" << probe->outside(Writer::actions)
                << " outside_tracked=" << probe->outside(Writer::tracked) << " refusals_queued=" << (observed->runtimes.front().apply_tally ? observed->runtimes.front().apply_tally->refusals_queued : 0)
                << std::endl;
        }
        std::cout << "GCAI-ASYNC-READS workers=" << workers << " live_hash_fallbacks=" << tally->live_hash_fallbacks
            << " after_bootstrap=" << tally->live_hash_fallbacks_after_bootstrap << " admission_reads=" << tally->admission_reads
            << " admission_non_default=" << tally->admission_non_default << std::endl;
        // Async step 3 (a): the window body reads the world through its window input only (no live-session read bypasses it), and with
        // the observation oracle on every input read equals the live session's read at that moment (the body still runs inline). The
        // session calls the lane barrier still makes on the world (overlay, identity reservation, barrier, output phase) are printed.
        std::cout << "GCAI-ASYNC-INPUT workers=" << workers << " window_input_reads=" << tally->window_input_reads
            << " mismatches=" << tally->window_input_mismatches << " body_live_reads=" << tally->body_live_reads
            << " body_live_writes=" << tally->body_live_writes
            << " lane_session_calls=" << tally->lane_session_calls << std::endl;
        galactic_campaign_gate::check(tally->window_input_reads > 0, "the AI window body reads the world through its window input");
        galactic_campaign_gate::check(tally->native_window_reads > 0, "the runtime binds NativeActions to its own window input");
        galactic_campaign_gate::check(!tally->body_live_reads, "no AI window body read of the live session bypasses the window input");
        galactic_campaign_gate::check(!tally->body_live_writes, "the cut reservation is the only lane-originated world mutation before adoption");
        // A late body reads its cut while the live session has moved on: the observation oracle then sees the drift, which is the point.
        if (schedule.late_inline) galactic_campaign_gate::check(tally->window_input_mismatches != 0, "a late body reads a cut that differs from the live session (the deferral is real)");
        else galactic_campaign_gate::check(!tally->window_input_mismatches, "window cut inputs equal the live session; speculative reads use the lane barrier");
        // No AI player is retired by a script or native fault over the day (a retired AI stops for the rest of the campaign).
        const auto retirements = cp::galactic_ai_provider_retirements(observed->runtimes.front());
        std::cout << "GCAI-RETIREMENTS workers=" << workers << " provider_retirements=" << retirements << std::endl;
        galactic_campaign_gate::check(retirements == 0, "no AI player is retired over the stock day");
        // Step 2c-2 (R2): the lifecycle's admission is read by the sim every tick but nothing ever writes a non-default one, pause included.
        galactic_campaign_gate::check(!tally->admission_non_default, "the lifecycle admission the sim reads stays the default through pauses, battles and held ticks");
        // Step 2c-3 (R3): the per-tick disjointness checks read the sim-side copy of the AI instance ids; the scheduler's id list is read
        // again only when its instance revision moved (setup, a retirement or creation inside a window), never once per tick.
        const auto* bridge = root_owner.game()->galactic_scripts();
        const auto list_reads = bridge ? bridge->ai_instance_list_reads() : 0;
        std::cout << "GCAI-ASYNC-INSTANCES workers=" << workers << " ai_instance_list_reads=" << list_reads
            << " copy_mismatches=" << instance_copy_mismatches << std::endl;
        galactic_campaign_gate::check(!instance_copy_mismatches, "the sim-side AI instance id copy equals the live list on every tick (the revision tracks every change)");
        galactic_campaign_gate::check(list_reads <= std::max<std::uint64_t>(1, 6000 / (async ? setup->lifecycle.schedule.batch_ticks : 1)),
            "the AI instance id list is re-read at most once per window, not per tick");
        // Step 2c: once a window publication is visible the sim never hashes the live AI scheduler on the async schedule.
        if (async) galactic_campaign_gate::check(!tally->live_hash_fallbacks_after_bootstrap,
            "async per-tick hashes read the published AI digest, never the live AI scheduler, once a window is visible");
        const auto windows = std::max<std::uint64_t>(1, 6000 / (async ? setup->lifecycle.schedule.batch_ticks : 1));
        std::cout << "GCAI-ASYNC-BILLING workers=" << workers << " bills_viewed=" << tally->bills_viewed << " direct=" << tally->billing_direct
            << " view_mismatch=" << tally->billing_view_mismatch << " marks_outside_window=" << tally->marks_outside_window
            << " world_side_ns_per_window=" << tally->billing_nanoseconds / windows << std::endl;
        std::cout << "GCAI-ASYNC-DELIVERY workers=" << workers << " at_once=" << tally->delivered_at_once << " queued=" << tally->queued << " drained=" << tally->drained
            << " late=" << tally->late << " out_of_order=" << tally->out_of_order << std::endl;
        // W1 S2: on the async schedule a world delivery outside the AI window waits for the next window start and leaves the inbox
        // in arrival order; on the synchronous reference every delivery applies at once.
        if (async) galactic_campaign_gate::check(tally->queued && tally->drained && !tally->late && !tally->out_of_order,
            "async deliveries are queued, applied at the next window start and in arrival order");
        else galactic_campaign_gate::check(!tally->queued && !tally->drained && tally->delivered_at_once,
            "reference deliveries apply at once");
        // W1 S3: async bills are decided against the billing view (never by the AI outside its window), and right after every drain
        // the AI holds the newest publication with the logged credits and bills replayed. The reference bills the AI at once.
        if (async) galactic_campaign_gate::check(!tally->billing_direct && !tally->billing_view_mismatch,
            "async bills use the billing view, which matches the AI after every drain");
        // No funding notice outside the window writes the AI: marks come only from the AI's own admission inside it.
        galactic_campaign_gate::check(!tally->marks_outside_window, "no production mark is noticed outside the AI window");
        // W1 floors A: no apply-time refusal kind beyond the stored base (main after #6336, see floor_base below).
        // Reviewed ground-production activity: overlay has paused fleet/control, gone fleets, and two already-refused invasion
        // records replayed twice (7 attempts). Apply has two gone fleets, two retained invasion refusals and five in-transit orbit
        // rechecks. Identical on 1/2/4/8 workers, with zero stale identities/outside writes and unchanged strategic floors.
        // Gone fleets 1 -> 2 (#9711): #6589 (RGC-23, player-wide force totals read the owner's exact tech tier, as the debug build does)
        // changes what the Rebel AI sees, so it issues 11 hostile moves from tick 466 instead of 8 from tick 541 (retail: 10 from 428,
        // so closer to it). One more window then moves a fleet that no longer exists by its apply tick. Both refusals are the same kind
        // as the stored one: Rebel fleet hop, reason unknown_subject (fleet gone), none stale. Bisected on identical game data:
        // 3c070eb9b (one refusal, 8 moves) passes, d5d20f5a5 (#6589, two refusals, 11 moves) fails; 4202989d7 and 240ce0b87 pass.
        if (async) {
            bool refusals_within = tally->overlay_refused <= 7 && tally->stale == 0;
            for (std::size_t kind = 0; kind < tally->refused.size(); ++kind) {
                const std::string name(eawr::script::foc::galactic_ai::intent_kind_name(static_cast<eawr::script::foc::galactic_ai::IntentKind>(kind)));
                const std::uint64_t allowed = name == "invasion" ? 2 : name == "fleet" ? 2 : name == "orbit-recheck" ? 5 : 0;
                refusals_within = refusals_within && tally->refused[kind] <= allowed;
            }
            result.refusal_floor = refusals_within;
        }
        else galactic_campaign_gate::check(!tally->bills_viewed, "reference bills are decided by the AI at once");
        if (async && workers == 4) galactic_campaign_gate::check(!tally->bills_viewed || (sweeps[1].done && sweeps[1].bill_saves),
            "P4 covers saves holding a bill the AI has not applied yet");
    }
    for (const auto& [id, tick] : missing_actors) std::cout << "MISSING_ACTOR id=" << id << " first_seen_tick=" << tick << std::endl;
    galactic_campaign_gate::check(unmapped_builds.empty(), "every paid queue entry of an AI builder has its purchase row (checked every 300 ticks)");
    galactic_campaign_gate::check(missing_actors.empty(), "every actor in an AI freestore exists in the galaxy (checked every 300 ticks)");
    std::map<std::string, std::array<std::uint64_t, 4>> observed_floors; // hostile moves, first hostile tick, conflicts, hostile trips
    for (const auto& [player, progress] : observed->players) {
        const auto& count = counts[player];
        galactic_campaign_gate::check(count.expired <= count.released && (count.started || (!count.released && !count.expired)),
            "a countdown expiry always has a release and every release has a started group");
        std::cout << "SYNC_DAY player=" << names[player] << " seed=1 workers=" << workers << " ticks=6000 started=" << count.started
            << " released=" << count.released << " expired=" << count.expired << " hostile_moves=" << count.hostile
            << " first_hostile_tick=" << count.first << " conflicts=" << progress.attacks << " hostile_trips=" << count.trips.size() << std::endl;
        if (const auto found = steps.find(player); found != steps.end())
            std::cout << "SYNC_DAY_STEPS player=" << names[player] << found->second << std::endl; // which moves the count holds
        if (async) observed_floors.emplace(names[player], std::array<std::uint64_t, 4>{count.hostile, count.first, progress.attacks, count.trips.size()});
    }
    // Floors from the ORIGINAL game (stock Equal Footing, Underworld human seat idle, Rebel and Empire AI at Medium, debug build with its
    // AI log on, normal speed), game clock 0..6000 ticks (200 s). Two full runs on two different retail hosts (gc-8549 runs A2 and A3b,
    // 2026-11-26) agree to the frame, so the tolerances are the test's own windows: conflicts (what the moves lead to) within 2, the first
    // hostile tick (how soon it starts) within 300 ticks. A hostile move is one issued fleet move step (the original's AI moves one
    // adjacent hop at a time, as ours does) to a planet owned by someone else.
    // The original has Rebel moving first: 10 hostile steps by tick 6000 in 4 trips (starts at 266, 2737, 3495, 4260), the first at tick
    // 428, no conflict yet. That is one recorded seed. The steps are those of the technology plan's transport, whose target the plan draws
    // among all enemy planets, which all score the same. Our plans draw from their own streams, not from the original's shared one
    // (GR-01, a decided deviation), so another planet comes up and the trip has another length: the count cannot match one recorded day.
    // The check is a band, 7 to 16 hostile steps in at least 2 trips (a trip is a fleet with a hostile step). Our own days gave 8 to 13
    // steps; a goal that starts a few ticks earlier is enough for another target.
    // Empire and Pirates do not issue one before tick 6000 (the Empire's first is at tick 11072, after the Conquer goal at 10554); up to
    // 2 are allowed. Per-run values and the earlier floors (Rebel 12 at 571, measured on one of our own builds):
    // out/gc/ai-floors-original-1125/table.md.
    // Both opponents must still move and fight in the continued day below.
    if (async) {
        struct FloorBase { const char* name; std::uint64_t least, most, trips, first, conflicts; };
        constexpr std::array<FloorBase, 3> floor_base{{{"Rebel", 7, 16, 2, 428, 0}, {"Empire", 0, 2, 0, 0, 0}, {"Pirates", 0, 2, 0, 0, 0}}};
        const auto within = [](std::uint64_t value, std::uint64_t base, std::uint64_t floor_value) {
            return (value > base ? value - base : base - value) <= floor_value;
        };
        const auto holds = [&](const std::array<std::uint64_t, 4>& sample, const FloorBase& base) {
            return sample[0] >= base.least && sample[0] <= base.most && sample[3] >= base.trips && within(sample[2], base.conflicts, 2)
                && (base.first ? within(sample[1], base.first, 300) : sample[1] == 0);
        };
        // Negative control: suppress all hostile movement in an otherwise matching Rebel observation. It must go red under
        // the very same predicate used for the live day, even with the original first-move timestamp and conflict count retained.
        const auto& rebel_base = floor_base.front();
        const bool no_moves_held = holds({0, rebel_base.first, rebel_base.conflicts, 0}, rebel_base);
        std::cout << "GCAI-ASYNC-FLOORS workers=" << workers << " negative_control=zero_hostile_moves pass="
            << (no_moves_held ? "true" : "false") << std::endl;
        galactic_campaign_gate::check(!no_moves_held, "W1 strategic floor rejects a deliberately broken zero-hostile-movement observation");
        // The original's own day passes; one trip alone, or a step beyond either end of the band, does not.
        galactic_campaign_gate::check(holds({10, 428, 0, 4}, rebel_base) && !holds({10, 428, 0, 1}, rebel_base)
            && !holds({6, 428, 0, 4}, rebel_base) && !holds({17, 428, 0, 4}, rebel_base),
            "W1 strategic floor holds the original's day and rejects a single trip and a count outside the band");
        bool floors = true;
        for (const auto& base : floor_base) {
            const auto at = observed_floors.find(base.name);
            const bool held = at != observed_floors.end() && holds(at->second, base);
            std::cout << "GCAI-ASYNC-FLOORS workers=" << workers << " player=" << base.name << " pass=" << (held ? "true" : "false") << std::endl;
            floors = floors && held;
        }
        result.strategic_floor = floors;
    }
    std::cout << "GCAI-REFUSAL-RUN workers=" << workers << " end refusal_floor=" << result.refusal_floor
        << " strategic_floor=" << result.strategic_floor << std::endl;
    // Hostile movement and conflicts of both stock opponents. Original (two full runs on two retail hosts, stock Equal Footing, both AIs
    // at Medium, gc-8549 runs A2 and A3b, 2026-11-26; per-run values in out/gc/ai-floors-original-1125/table.md): the first conquest
    // goals fire at game tick 10299 (Empire) and 10420 (Rebel), the first hostile fleet step of the Empire follows at 11072, and the
    // first conflicts with each AI as invader (both against the idle human seat) start at tick 11517 / 11544, i.e. 384-385 game s;
    // the first AI-vs-AI conflict is at tick 12184. The starting forces stay put (WGA-496), so neither AI has an exposed target
    // earlier. What the original fixes in time is the start of that goal, so each AI's first conquest goal must start within 300 ticks
    // of the original's. When the first battle follows is a seeded draw between stock plans: the crush plan ends at once on Normal, and
    // an attack plan that still has to build a unit only produces it (WGA-39). Measured 2026-12-23 (#11356) on the normal schedule, six
    // seeds, Empire / Rebel, with the budget cycle of WGA-14/15 and with the one before it:
    //   seed | goal start    first fight   battles by 18000 | before: goal start   first fight   battles
    //   1    | 10312 / 10387  11016 / 12251  6 / 4          | 10328 / 10356        11034 / 11031  2 / 5
    //   2    | 10331 / 10439  11558 / 11118  7 / 7          | 10328 / 10364        11543 / 11043  7 / 4
    //   3    | 10525 / 10403  11723 / 11318  2 / 2          | 10328 / 10346        11543 / 11025  3 / 2
    //   4    | 10521 / 10363  11736 / 17508  4 / 2          | 10320 / 10370        11016 / 13855  1 / 2
    //   5    | 10312 / 10343  11528 / 11019  5 / 5          | 10328 / 10379        11031 / 16895  1 / 2
    //   6    | 10524 / 10357  11226 / 13886  5 / 2          | 10328 / 10385        12066 / 16788  4 / 2
    // Both had fought by 12000 on three of six seeds either way, and by 17508 on all, so the fight gets until 18000 (600 game s). The day
    // ends as soon as both have fought, on the 4-worker day only (the worker counts already compared equal at 6000); every other check
    // above keeps its 6000-tick bound.
    if (workers == 4) {
        constexpr std::uint64_t opponents_horizon = 18000, goal_window = 300;
        const std::map<std::string, std::uint64_t> original_goal{{"Empire", 10299}, {"Rebel", 10420}};
        std::map<gc::PlayerId, std::uint64_t> goal_ticks, fight_ticks;
        std::uint64_t last{};
        for (std::uint64_t tick = 6001; tick <= opponents_horizon; ++tick) {
            // A battle against the idle human seat gets the ordinary unattended answer, as in the campaign gate.
            static_cast<void>(galactic_campaign_gate::unattended_human_input(*root_owner.game()));
            const auto state = must(root_owner.game()->step(*setup->executor));
            for (const auto& fleet : state.galaxy->fleets()) fleet_owners[fleet.id] = fleet.owner;
            for (const auto& event : state.galaxy->events()) {
                if (event.kind != gc::GalacticEventKind::movement_begin || !moves.emplace(event.tick, event.subject, event.value).second) continue;
                const auto planet = std::find_if(state.galaxy->planets().begin(), state.galaxy->planets().end(),
                    [&](const auto& row) { return row.id == event.value; });
                const auto player = fleet_owners.find(event.subject);
                if (player == fleet_owners.end() || planet == state.galaxy->planets().end()) throw std::runtime_error("day-run movement attribution missing");
                if (planet->owner != player->second) {
                    auto& count = counts[player->second]; ++count.hostile;
                    if (!count.first) count.first = event.tick;
                }
            }
            const auto engine = observed->runtimes.front().engine.lock();
            if (!engine) throw std::runtime_error("day-run native engine owner expired");
            for (const auto& row : engine->records())
                if (row.event == "started" && row.goal == "CONQUER_OPPONENT") goal_ticks.try_emplace(row.player, row.tick);
            for (const auto& [player, progress] : observed->players) if (progress.attacks) fight_ticks.try_emplace(player, tick);
            if (tick % 600 == 0) std::cout << "synchronized-day opponents progress tick=" << state.completed_tick << std::endl;
            last = tick;
            if (std::all_of(observed->players.begin(), observed->players.end(), [&](const auto& row) {
                    return !original_goal.contains(names[row.first]) || (counts[row.first].hostile && fight_ticks.contains(row.first)); })) break;
        }
        galactic_campaign_gate::check(root_owner.game()->completed_tick() == last, "the opponents day stops on the tick it ended");
        for (const auto& [player, progress] : observed->players) {
            const auto& count = counts[player];
            std::cout << "SYNC_DAY_OPPONENTS player=" << names[player] << " ticks=" << last << " hostile_moves=" << count.hostile
                << " first_hostile_tick=" << count.first << " conflicts=" << progress.attacks << " first_conquest_goal="
                << (goal_ticks.contains(player) ? goal_ticks.at(player) : 0) << " first_conflict="
                << (fight_ticks.contains(player) ? fight_ticks.at(player) : 0) << std::endl;
            const auto original = original_goal.find(names[player]);
            if (original == original_goal.end()) continue;
            const auto goal = goal_ticks.find(player);
            result.conquest_goals = result.conquest_goals && goal != goal_ticks.end() && goal->second + goal_window >= original->second
                && goal->second <= original->second + goal_window;
            result.opponents = result.opponents && count.hostile && count.first && progress.attacks;
        }
    }
    return result;
}
// Exercise the real lane with stock providers (the observation provider disables the lane).
struct LaneTeardownGate { std::mutex mutex; std::condition_variable cv; bool entered{}, destroying{}, released{}; };
std::shared_ptr<LaneTeardownGate> teardown_gate;
class LaneContractExecutor final : public eawr::sim::PartitionExecutor {
public:
    LaneContractExecutor(std::shared_ptr<std::atomic<unsigned>> calls, std::shared_ptr<std::atomic<bool>> active, int fault,
        std::shared_ptr<const eawr::sim::PartitionExecutor> inner)
        : calls_(std::move(calls)), active_(std::move(active)), fault_(fault), inner_(std::move(inner)) {}
    std::size_t worker_count() const noexcept override { return inner_->worker_count(); }
    eawr::core::Result<void> execute(std::size_t count, const std::function<void(std::size_t)>& fn) const override {
        ++*calls_;
        if (fault_ == 1) { eawr::core::Diagnostic d; d.code = "EAWR-TEST-LANE"; d.message = "injected lane result"; return eawr::core::Result<void>::failure(std::move(d)); }
        if (fault_ == 2) throw std::runtime_error("injected lane exception");
        if (fault_ == 4) {
            active_->store(true);
            std::unique_lock lock(teardown_gate->mutex); teardown_gate->entered = true; teardown_gate->cv.notify_all();
            teardown_gate->cv.wait(lock, [] { return teardown_gate->released; });
        }
        auto result = inner_->execute(count, fn);
        active_->store(false);
        return result;
    }
private:
    std::shared_ptr<std::atomic<unsigned>> calls_;
    std::shared_ptr<std::atomic<bool>> active_;
    int fault_{};
    std::shared_ptr<const eawr::sim::PartitionExecutor> inner_;
};
struct LaneContractResult { std::vector<std::string> hashes; std::vector<std::uint8_t> save; unsigned calls{}; bool failed{}, resumed_equal{true}, teardown_in_flight{}; };
LaneContractResult production_lane_contract(std::size_t workers, bool enabled, int fault = 0) {
#ifdef _WIN32
    _putenv_s("EAWR_GCAI_LANE", enabled ? "on" : "off");
#else
    setenv("EAWR_GCAI_LANE", enabled ? "on" : "off", 1);
#endif
    auto calls = std::make_shared<std::atomic<unsigned>>(0);
    auto active = std::make_shared<std::atomic<bool>>(false);
    cp::set_galactic_ai_lane_start_test_hook(fault == 3 ? std::function<bool()>([] { return false; }) : std::function<bool()>{});
    eawr::platform::configure_galactic_ai_lane_executor();
    const auto production_factory = cp::galactic_ai_lane_executor_factory();
    galactic_campaign_gate::check(static_cast<bool>(production_factory), "platform registered the lane executor factory");
    cp::set_galactic_ai_lane_executor_factory([calls, active, fault, production_factory] {
        return std::make_shared<LaneContractExecutor>(calls, active, fault, production_factory());
    });
    const auto root = game_root();
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(must(eawr::vfs::resolve_manifest_mount(id, root / folder / "Data")).mount);
    auto files = must(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = must(eawr::data::load_catalog(files, eawr::data::Profile::foc));
    const auto data = must(eawr::data::galactic::load_galactic_data(files, loaded.catalog));
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    // Stock single-player authoring supplies Human to eager perception and Lua
    // equations (WGA-417/418/422). Keep both observed AI players and use the
    // actual Equal Footing Underworld campaign's authored human seat.
    constexpr std::string_view campaign = "Sandbox_Equal_Footing_Underworld";
    const auto* source = data.campaign(campaign);
    galactic_campaign_gate::check(source && source->starting_active_player == "Underworld", "stock day campaign has its authored human seat");
    cp::CampaignSetupOptions options; options.forced_seed = 1;
    std::map<gc::PlayerId, std::string> names;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        const bool human = faction.name == source->starting_active_player;
        options.players.push_back({{id, id, 0}, faction.name, true}); names[id] = faction.name;
        options.seats.push_back({gc::SeatId{id}, id, human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, human ? id : 0});
        if (human) options.solo_reference_human = id;
    }
    std::vector<std::string> originals; for (const auto& type : types.types) originals.push_back(type.name);
    std::sort(originals.begin(), originals.end());
    for (const auto& name : originals) options.types.push_back({options.types.size() + 1, name});
    const auto plan = must(cp::plan_live_campaign_setup(files, data, types, campaign, options, "Normal_Default"));
    const auto* fog = data.constant("AIUsesFogOfWarGalactic");
    galactic_campaign_gate::check(fog, "stock AI fog policy exists");
    const auto setup = must(cp::prepare_stock_galactic_ai_runtime(files, loaded.catalog, data, types, plan, {},
        std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers),
        eawr::data::retail::boolean(fog->text).value(), gc::galactic_max_objects, gc::galactic_max_objects, "Normal_Default",
        eawr::script::foc::galactic_ai::retail_service_periods, eawr::script::foc::galactic_ai::lane_async_schedule));
    auto observed = std::make_shared<galactic_campaign_gate::Observations>();
    for (const auto& player : setup->lifecycle.players) observed->players.emplace(player.player, galactic_campaign_gate::PlayerProgress{});
    const auto services = must(cp::prepare_live_campaign_services(files, loaded.catalog, data, types, plan, "Normal_Default"));
    auto root_owner = std::make_unique<cp::CampaignRoot>(must(cp::CampaignRoot::create(plan, services)));
    const auto space = must(cp::prepare_stock_space_entry(files, loaded.catalog, data, types, plan));
    const auto usability = must(cp::prepare_stock_galactic_ai_usability(data, plan, setup->perception));
    cp::GalacticAiStockQueryFactory queries = [usability] {
        auto provider = std::make_shared<cp::GalacticAiUsabilityProvider>(usability);
        cp::GalacticAiStockQueries out;
        out.usability = [provider](auto player, const auto& snapshot, auto planet) { return provider->usability(player, snapshot, planet); };
        out.connectivity_publication = [provider](const auto& parent, auto& world, auto& engine, const auto& workers) { return provider->connectivity_publication(parent, world, engine, workers); };
        out.movement = [provider](auto player, const auto& snapshot, const auto& world, const auto& engine, const auto& workers) { return provider->movement(player, snapshot, world, engine, workers); };
        out.external.emplace("GALACTIC_USABILITY", std::move(provider));
        return eawr::core::Result<cp::GalacticAiStockQueries>::success(std::move(out));
    };
    const auto make_provider_factory = [&] {
        return must(cp::stock_galactic_ai_providers(setup, services.stock_starting_forces, space, queries,
            {}, [observed](const auto& notice) { observed->battle(notice); }));
    };
    auto factory = make_provider_factory();
    eawr::platform::CampaignServiceConfiguration configuration;
    configuration.configure = [&](auto& game) { return cp::configure_live_campaign_conflicts(game, files, loaded.catalog, data, types, plan, space); };
    configuration.restore.configure_session = configuration.configure;
    configuration.restore.content = [space](const auto& conflict) { return space->content(conflict); };
    must(cp::configure_galactic_ai_runtime(configuration, setup, std::move(factory)));
    must(configuration.configure(*root_owner->game()));
    must(configuration.configure_native_ai(*root_owner->game()));

    LaneContractResult result;
    const auto identities = galactic_campaign_gate::ck::game_identities(root_owner->game()->galaxy().setup());
    for (std::uint64_t tick = 1; tick <= 120; ++tick) {
        auto step = root_owner->game()->step(*setup->executor);
        if (!step) { result.failed = true; break; }
        result.hashes.push_back(step.value().state_hash.get());
        if (tick == 60 && (fault == 0 || fault == 3)) result.save = must(galactic_campaign_gate::ck::save_game_checkpoint(*root_owner->game(), identities));
        if (fault == 4) {
            std::unique_lock lock(teardown_gate->mutex);
            teardown_gate->cv.wait_for(lock, std::chrono::milliseconds(100), [] { return teardown_gate->entered; });
            if (teardown_gate->entered) { result.teardown_in_flight = true; break; }
        }
    }
    if (!result.save.empty()) {
        auto loaded = must(galactic_campaign_gate::ck::load_game_checkpoint(result.save, identities, configuration.restore, *setup->executor));
        for (std::size_t tick = 60; tick < result.hashes.size(); ++tick) {
            auto step = loaded.session.step(*setup->executor);
            if (!step || step.value().state_hash.get() != result.hashes[tick]) { result.resumed_equal = false; break; }
        }
    }
    result.calls = calls->load();
    // Enter the owner destructor while the executor is held at the test latch.
    if (fault == 4) {
        { std::lock_guard lock(teardown_gate->mutex); teardown_gate->destroying = true; teardown_gate->cv.notify_all(); }
        root_owner.reset();
    }
    return result;
}
void production_lane_integration() {
    std::optional<LaneContractResult> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const auto off = production_lane_contract(workers, false);
        const auto on = production_lane_contract(workers, true);
        galactic_campaign_gate::check(!off.failed && !on.failed && off.resumed_equal && on.resumed_equal && off.hashes.size() == 120 && on.calls > 0,
            "production lane starts and both modes complete");
        galactic_campaign_gate::check(off.calls == 0 && off.hashes == on.hashes && off.save == on.save,
            "lane on and off have equal per-tick hashes and save bytes");
        if (baseline) galactic_campaign_gate::check(baseline->hashes == on.hashes && baseline->save == on.save,
            "production lane is equal across 1/2/4/8 workers");
        else baseline = on;
    }
    const auto no_thread = production_lane_contract(1, true, 3);
    galactic_campaign_gate::check(!no_thread.failed && no_thread.calls == 0 && baseline && no_thread.hashes == baseline->hashes
        && no_thread.save == baseline->save, "thread-start failure falls back to deterministic inline execution");
    for (const auto fault : {1, 2}) {
        const auto broken = production_lane_contract(1, true, fault);
        galactic_campaign_gate::check(broken.calls > 0 && broken.failed, "lane body failure or exception propagates");
    }
    teardown_gate = std::make_shared<LaneTeardownGate>();
    auto teardown = std::async(std::launch::async, [] { return production_lane_contract(1, true, 4); });
    bool destroying = false;
    {
        std::unique_lock lock(teardown_gate->mutex);
        destroying = teardown_gate->cv.wait_for(lock, std::chrono::minutes(5), [] { return teardown_gate->destroying; });
    }
    const bool waited = teardown.wait_for(std::chrono::milliseconds(500)) == std::future_status::timeout;
    { std::lock_guard lock(teardown_gate->mutex); teardown_gate->released = true; }
    teardown_gate->cv.notify_all();
    const auto finished = teardown.get();
    std::cout << "GCAI-TEARDOWN destroying=" << destroying << " waited=" << waited << " held=" << finished.teardown_in_flight
        << " failed=" << finished.failed << std::endl;
    galactic_campaign_gate::check(destroying && waited && finished.teardown_in_flight && !finished.failed,
        "destruction waits for the held body and completes after release");
    teardown_gate.reset();
    cp::set_galactic_ai_lane_start_test_hook({});
    cp::set_galactic_ai_lane_executor_factory({});
#ifdef _WIN32
    _putenv_s("EAWR_GCAI_LANE", "");
#else
    unsetenv("EAWR_GCAI_LANE");
#endif
    std::cout << "GCAI-PRODUCTION-LANE on_off_workers=1,2,4,8 ticks=120 save_equal=true fault_propagation=true" << std::endl;
}
int run() {
    std::cout << "CTEST_FULL_OUTPUT\n";
    if (eawr::testing::environment("EAWR_GCAI_PRODUCTION_LANE_TEST")) { production_lane_integration(); return galactic_test::failures == 0 ? 0 : 1; }
    // The bounded contract explicitly opts into the otherwise disabled, process-local observer.
#ifdef _WIN32
    const auto trace_environment = _putenv_s("EAWR_GCAI_TRACE_REFUSALS", "1");
#else
    const auto trace_environment = setenv("EAWR_GCAI_TRACE_REFUSALS", "1", 1);
#endif
    galactic_campaign_gate::check(trace_environment == 0, "stock-day refusal observer can be enabled");
    // The day on 4 workers (with the P4 sweep), then on 1, 2 and 8: the world and the delivery tally must not depend on it.
    std::optional<DayResult> first;
    const auto schedule = galactic_campaign_gate::test_schedule();
    const bool full_window = schedule.adopt_delay == schedule.batch_ticks;
    bool opponents = true, conquest_goals = true, refusal_floor = true, strategic_floor = true;
#ifdef _WIN32
    char* trace_value{}; std::size_t trace_size{};
    const bool trace = !_dupenv_s(&trace_value, &trace_size, "EAWR_GCAI_TRACE_COMPONENTS") && trace_value;
    std::free(trace_value);
#else
    const bool trace = std::getenv("EAWR_GCAI_TRACE_COMPONENTS") != nullptr;
#endif
    // Async step 3 exit (the M2 gate): the late inline schedule runs the same day as the early inline schedule (the body at the window's
    // first tick, output adopted at the same tick) and must equal it on every tick: the session hash, every sweep save, the tally.
    std::optional<DayResult> early;
    if (schedule.late_inline) {
        auto early_schedule = schedule; early_schedule.late_inline = false;
        early = run_day(4, early_schedule, full_window, nullptr, trace, true);
    }
    for (const std::size_t workers : {4, 1, 2, 8}) {
        const auto day = run_day(workers, schedule, full_window, early ? &early->sweep_first : nullptr, trace, schedule.late_inline);
        if (!first) first = day;
        else {
            expect_same_ticks(*first, day, "workers 4 and " + std::to_string(workers));
            galactic_campaign_gate::check(day.final_hash == first->final_hash && day.tally == first->tally,
                "the stock day and its delivery tally are equal on 1/2/4/8 workers (workers " + std::to_string(workers) + ")");
        }
        opponents = opponents && day.opponents;
        conquest_goals = conquest_goals && day.conquest_goals;
        refusal_floor = refusal_floor && day.refusal_floor;
        strategic_floor = strategic_floor && day.strategic_floor;
    }
    std::cout << "GCAI-ASYNC-WORKERS 4,1,2,8 final_hash_equal=true tally_equal=true every_tick_equal=true" << std::endl;
    if (early) {
        expect_same_ticks(*early, *first, "late inline vs early inline");
        galactic_campaign_gate::check(early->save_digests == first->save_digests && !first->save_digests.empty(),
            "late inline: every sweep save (every tick of two consecutive windows included) equals the early inline save byte for byte");
        galactic_campaign_gate::check(early->tally == first->tally && early->final_hash == first->final_hash && early->galaxy_hash == first->galaxy_hash,
            "late inline: the final hash, the galaxy hash and the delivery tally equal the early inline day");
        std::cout << "GCAI-ASYNC-LATE ticks=" << first->tick_hashes.size() << " saves=" << first->save_digests.size()
            << " every_tick_equal=true saves_equal=true tally_equal=true" << std::endl;
    }
    if (schedule.adopt_delay) {
        const auto stock = run_day(1, eawr::script::foc::galactic_ai::standard_async_schedule, false);
        // K legitimately hashes a waiting finished window; compare its galaxy with stock while peers still compare the full hash above.
        const bool hash_equal = full_window ? first->galaxy_hash == stock.galaxy_hash : first->final_hash == stock.final_hash;
        galactic_campaign_gate::check(hash_equal && first->tally == stock.tally,
            full_window ? "the full-window-adoption day has the stock galaxy hash and delivery tallies"
                        : "the delayed-adoption day has the stock day's final hash and delivery tallies");
        std::cout << "GCAI-ASYNC-ADOPTION adopt_delay=" << schedule.adopt_delay
            << (full_window ? " stock_galaxy_hash_equal=" : " stock_hash_equal=") << hash_equal
            << " stock_tally_equal=" << (first->tally == stock.tally) << std::endl;
    }
    galactic_campaign_gate::check(conquest_goals, "each stock opponent starts its first conquest goal within 300 ticks of the original");
    galactic_campaign_gate::check(opponents, "both stock opponents produce attributed hostile movement and conflicts by tick 18000 (600 game s)");
    // Keep the stored allowances strict, but print every worker's strategic evidence before a floor failure.
    galactic_campaign_gate::check(refusal_floor, "W1 floors A: no apply-time refusals beyond the stored base");
    galactic_campaign_gate::check(strategic_floor, "W1 floors A: the async stock day stays within the floors of the stored base");
    return galactic_test::failures == 0 ? 0 : 1;
}
}
int case_galactic_ai_synchronized_day_tests() { try { return run(); } catch (const std::exception& error) { std::cerr << error.what() << std::endl; return 1; } }
