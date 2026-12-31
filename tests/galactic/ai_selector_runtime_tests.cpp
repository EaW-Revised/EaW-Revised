// Qualified synthetic provider proof. Installed content/stock Lua integration
// remains a separate acceptance test; these facts do not stand in for retail.
#include "ai_selector_test_support.hpp"
#include "galactic_ai_world.hpp"
#include "galactic_ai_actions.hpp"
#include "galactic_ai_execution.hpp"
#include "galactic_ai_goal_state.hpp"
#include "galactic_ai_movement_runtime.hpp"
#include "galactic_ai_selection_content.hpp"
#include "galactic_ai_selection_work.hpp"
#include "galactic_ai_outbox_state.hpp"
#include "galactic_ai_plans.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <array>
#include <atomic>
#include <cstdlib>
#include <new>
#include <optional>
#include <set>
#include <stdexcept>
#include <tuple>

// Test-only allocation probe, armed solely around immutable publication hits.
namespace build_alloc_probe {
std::atomic<bool> armed{false};
std::atomic<std::size_t> calls{0};
}
void* operator new(std::size_t size) {
    if (build_alloc_probe::armed.load(std::memory_order_relaxed))
        build_alloc_probe::calls.fetch_add(1, std::memory_order_relaxed);
    if (void* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace ai = eawr::script::foc::ai;
namespace foc = eawr::script::foc;
namespace ga = foc::galactic_ai;
namespace gc = eawr::sim::galactic;
namespace auth = eawr::script::authoritative;
using eawr::sim::math::Fixed;
std::string assembly_contract(const eawr::sim::PartitionExecutor&, unsigned, bool sparse = true);
std::string add_force_contract(const eawr::sim::PartitionExecutor&);
namespace {
// #7407: a type switch abandons a real plan whose invasion is still held by an older lane slice.
// The cleanup phase intentionally has no invasion row (the same shape as an overlay-refused admission).
// Its release must survive in the next batch until the older invasion and the cleanup apply in order.
std::string pending_invasion_switch_contract(const eawr::sim::PartitionExecutor& executor) {
    auto configured = setup();
    configured.players.push_back({2, 2, 0});
    configured.seats = {{{1}, 1, gc::SeatKind::ai, 0, true, 0}};
    auto account = configured.player_economy->players.front(); account.player = 2;
    configured.player_economy->players.push_back(account);
    auto fiscal = configured.fiscal->players.front(); fiscal.player = 2;
    configured.fiscal->players.push_back(fiscal);
    auto producer = configured.production->players.front(); producer.player = 2;
    configured.production->players.push_back(producer);
    // Planet 10 stays the AI's own world (the fixture goal applies to FRIENDLY targets only, as stock goals that name one
    // do); the pending invasion is against an enemy ground base on a second planet 12 that player 2 owns.
    configured.planets.push_back({12, {}, 2});
    configured.fiscal->planets.push_back({12, {}});
    auto enemy_production = configured.production->planets.front();
    enemy_production.planet = 12; enemy_production.target_owner = enemy_production.starbase_owner = enemy_production.ground_occupier = 2;
    configured.production->planets.push_back(enemy_production);
    configured.fleets = {{11, 1, 12, {{20, 100}}}};
    configured.fleet_control->types.front().transport = true;
    configured.control.emplace();
    configured.control->change_seconds = f(7);
    configured.control->max_ground_forces = 10;
    configured.control->players = {{1, false, true, 1}, {2, true, false, 2}};
    configured.control->relations = {{1, 1, true}, {1, 2, false}, {2, 1, false}, {2, 2, true}};
    configured.control->types = {{100, 0, false, true}};
    gc::ControlPlanet home; home.planet = 10; home.type = 1000;
    home.surface_accessible = true; home.ground_base = {1, 1};
    gc::ControlPlanet enemy; enemy.planet = 12; enemy.type = 1000;
    enemy.surface_accessible = true; enemy.ground_base = {2, 1};
    configured.control->planets = {home, enemy};
    const auto switch_data = [] {
        auto definitions = data();
        ai::PlayerType empty; empty.name = "NONE"; empty.difficulty["NORMAL"] = "NORMAL";
        definitions.players.emplace("NONE", std::move(empty));
        return definitions;
    };
    auto session = must(gc::GalacticSession::create(configured));
    session.enable_native_invasions(true);
    Owner owner(session, executor, false, switch_data());
    must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
    expect(ai::EngineContractAccess::selected_reservation(*owner.engine), "pending switch reserves a real plan roster");
    auto& player = ai::EngineContractAccess::player(*owner.engine); player.next_function = player.functions.size();
    must(owner.engine->service_galactic_system(1, ga::Service::goals, owner.scripts, owner.sequence));
    const auto plan = player.active.front().plan;
    expect(plan && player.running.contains(plan), "pending switch owns an attached running plan");
    ga::IntentOutbox pending(ga::standard_async_schedule);
    const auto start = pending.begin_batch(0, {session.next_entity_id(), session.next_native_invasion_id()});
    const auto end = pending.frontier();
    must(session.reserve_native_frontiers(session.next_entity_id(), end.id, session.next_native_invasion_id(), end.invasion));
    std::uint64_t request{};
    const std::array<gc::PlayerId, 1> players{1};
    {
        gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = start.id; options.first_invasion = start.invasion;
        options.id_end = end.id; options.invasion_end = end.invasion;
        options.intent_sink = pending.sink(); options.lane = true;
        auto phase = must(session.begin_native_barrier(players, gc::galactic_max_commands, std::move(options)));
        must(phase->begin_players()); must(phase->select_player(1)); pending.begin_virtual_tick(15);
        const auto admission = must(session.admit_native_invasion(1, 11, false));
        expect(admission.admitted, "pending switch admits an invasion from its active AI seat");
        expect(admission.queued && admission.request == start.invasion, "pending switch stages an actual pending enemy invasion");
        request = admission.request; must(phase->discard());
    }
    pending.end_batch();
    const auto block = ai::EngineContractAccess::add_invasion_block(*owner.engine, plan, request);
    owner.actions->bind_invasion_pending([&pending](auto id) { return pending.holds_invasion(id); });
    expect(!owner.actions->invasion_status(request) && pending.holds_invasion(request),
        "the real outbox holds the plan's invasion while the world has no row");
    const auto identity = eawr::core::sha256_hex(std::span<const std::uint8_t>{});
    ai::GoalStateContributor goals(owner.engine, identity);
    struct Saved {
        std::uint64_t tick{}, sequence{};
        std::vector<std::uint8_t> world, outbox;
        gc::GalacticReplay recording; // a direct restore adopts the journal of the recording its owner was built from
        ga::NativeState perception, goals, actions;
        ai::GalacticFunding::State funding;
        std::string scripts;
    };
    std::vector<Saved> saves;
    for (std::uint64_t tick = 1; tick <= 15; ++tick) {
        (void)must(session.step(executor));
        saves.push_back({tick, owner.sequence, must(session.save_checkpoint_state()), must(ga::encode_outbox_state(pending, tick)), session.record(),
            must(owner.world->capture()), must(goals.capture()), must(owner.actions->capture()), owner.funding->state(), must(owner.scripts.save())});
    }
    const auto continue_switch = [&](auto& world, Owner& ai_owner, ga::IntentOutbox& outbox, const auto& pool, std::uint64_t tick) {
        while (tick++ < 15) (void)must(world.step(pool));
        const auto first = outbox.begin_batch(15, {world.next_entity_id(), world.next_native_invasion_id()});
        const auto frontier = outbox.frontier();
        must(world.reserve_native_frontiers(world.next_entity_id(), frontier.id, world.next_native_invasion_id(), frontier.invasion));
        const auto before_cleanup = world.canonical_state_bytes();
        {
            gc::GalacticSession::NativeBarrierOptions options;
            options.first_id = first.id; options.first_invasion = first.invasion;
            options.id_end = frontier.id; options.invasion_end = frontier.invasion;
            options.intent_sink = outbox.sink(); options.lane = true;
            auto phase = must(world.begin_native_barrier(players, gc::galactic_max_commands, std::move(options)));
            must(phase->begin_players()); must(phase->select_player(1)); outbox.begin_virtual_tick(1);
            must(ai_owner.engine->replace_galactic_player_type(1, "NONE", "NORMAL", ai_owner.scripts));
            expect(!ai::EngineContractAccess::player(*ai_owner.engine).blocks.contains(block)
                && ai::EngineContractAccess::player(*ai_owner.engine).running.empty()
                && ai::EngineContractAccess::player(*ai_owner.engine).type->name == "NONE", "type switch releases its running plan and invasion block");
            must(phase->discard());
        }
        expect(world.canonical_state_bytes() == before_cleanup, "control-switch cleanup changes no world state before its slice applies");
        outbox.end_batch();
        std::size_t releases{};
        for (const auto& slice : outbox.pending_slices()) for (const auto& intent : slice.intents)
            if (const auto* invasion = std::get_if<gc::GalacticSession::NativeActionShadow::InvasionRequest>(&intent.record.request);
                invasion && invasion->retire && invasion->number == request) ++releases;
        expect(releases == 1 && outbox.holds_invasion(request), "type-switch cleanup retains one release beside the older pending invasion");
        std::string trace;
        ga::IntentCommitOptions options; options.refuse_stale_identities = true;
        for (std::uint64_t next = 15; next <= 50; ++next) {
            options.identity_floor = outbox.lane_floor(); options.invasion_floor = outbox.lane_invasion_floor();
            for (auto& slice : outbox.take_due(next)) (void)must(ga::commit_ordered_intents(world, std::move(slice.intents), pool, options));
            if (next == 44) expect(world.native_invasion(request) != nullptr,
                "the older pending invasion is actually readmitted before the later cleanup");
            (void)must(world.step(pool));
            trace += world.state_sha256() + eawr::core::sha256_hex(must(ga::encode_outbox_state(outbox, next)));
        }
        // A real enemy invasion is still running when its reader is released: its record stays until the invasion ends,
        // marked released (it is erased at once only for a completed or unqueued one).
        const auto* released = world.native_invasion(request);
        expect((!released || released->reader_released) && !outbox.holds_invasion(request), "ordered application releases the actual invasion reader");
        expect(!ai_owner.engine->galactic_provider_retired(1), "pending-invasion type switch never retires the provider");
        ai::GoalStateContributor retained(ai_owner.engine, identity);
        return trace + must(retained.state_hash()) + must(ai_owner.actions->state_hash())
            + eawr::core::sha256_hex(must(ga::encode_funding_state(ai_owner.funding->state())));
    };
    const auto baseline = continue_switch(session, owner, pending, executor, 15);
    for (const auto& saved : saves) for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter resumed_pool(workers);
        auto restored = must(gc::GalacticSession::from_replay(saved.recording));
        must(restored.load_checkpoint_state(saved.world)); restored.enable_native_invasions(true);
        Owner resumed(restored, resumed_pool, false, switch_data());
        auto decoded = must(ga::decode_outbox_state(saved.outbox));
        ga::IntentOutbox outbox(decoded.schedule); outbox.restore(decoded.frontier, decoded.floor, std::move(decoded.slices));
        resumed.actions->bind_invasion_pending([&outbox](auto id) { return outbox.holds_invasion(id); });
        must(resumed.world->restore(saved.perception)); must(resumed.funding->restore(saved.funding));
        must(resumed.actions->restore(saved.actions)); must(resumed.scripts.load(saved.scripts)); resumed.sequence = saved.sequence;
        ai::GoalStateContributor native(resumed.engine, identity); must(native.restore(saved.goals));
        expect(must(native.capture()).components == saved.goals.components
            && must(ga::encode_outbox_state(outbox, saved.tick)) == saved.outbox, "pending plan and real outbox round trip before the switch");
        expect(continue_switch(restored, resumed, outbox, resumed_pool, saved.tick) == baseline,
            "every pending-window save continues through type-switch cleanup equally on 1/2/4/8 workers");
    }
    return baseline;
}
void goal_reach_index_contracts() {
    const auto lookup = [](const ai::GalacticGoalReachIndex& index, const std::vector<ai::GalacticGoalReach>& rows, decltype(ai::GalacticGoalReach::player) player,
        gc::PlanetId source, std::string_view policy) -> std::optional<std::vector<gc::PlanetId>> {
        const auto id = ai::goal_reach_policy(ai::upper_case(ai::trimmed(policy)));
        if (!id) return std::nullopt;
        const auto* found = index.find(player, source, *id);
        return found ? std::optional{rows[found->row].production_sites.get()} : std::nullopt;
    };
    // Duplicate keys keep the first published row, row spellings are case-folded, unknown spellings never match.
    const std::vector<ai::GalacticGoalReach> rows = {{2, 7, "Any", {5}}, {1, 7, "Friendly_Only", {9, 3}}, {1, 7, "FRIENDLY_ONLY", {4}},
        {1, 7, "Mystery", {1}}, {1, 6, "Single_Hop_Disconnected", {}}, {1, 7, "ANY", {2}}};
    const auto index = ai::GalacticGoalReachIndex::build(rows);
    expect(index.entries.size() == 5, "unrecognised policy spellings stay out of the goal-reach index");
    expect(lookup(index, rows, 1, 7, " friendly_only ") == std::vector<gc::PlanetId>({9, 3}), "first row of a duplicated key wins, in published order");
    expect(lookup(index, rows, 1, 7, "any") == std::vector<gc::PlanetId>({2}) && lookup(index, rows, 2, 7, "ANY") == std::vector<gc::PlanetId>({5}),
        "goal-reach lookup separates players");
    expect(lookup(index, rows, 1, 6, "Single_Hop_Disconnected") == std::vector<gc::PlanetId>{}, "an empty site list is a known row");
    expect(!lookup(index, rows, 1, 6, "Any") && !lookup(index, rows, 1, 8, "Any") && !lookup(index, rows, 3, 7, "Any"), "missing rows report no relation");
    expect(!lookup(index, rows, 1, 7, "Mystery"), "unaccepted policy has no lookup id");
    expect(ai::GalacticGoalReachIndex{}.find(1, 7, ai::GoalReachPolicy::any) == nullptr, "empty index finds nothing");
}
void shared_planet_list_contracts() {
    const ai::SharedPlanetList none, listed{4, 7, 9};
    const auto copy = listed;
    expect(none.empty() && none.size() == 0 && none.begin() == none.end() && ai::SharedPlanetList(std::vector<gc::PlanetId>{}).empty(),
        "an empty list holds no storage");
    expect(copy.begin() == listed.begin() && copy == listed && copy.size() == 3 && copy.front() == 4,
        "a copy shares the ids of the list it was made from");
    expect(listed == ai::SharedPlanetList(std::vector<gc::PlanetId>{4, 7, 9}) && listed.begin() != ai::SharedPlanetList{4, 7, 9}.begin()
        && !(listed == ai::SharedPlanetList{4, 7}) && !(listed == none), "equality compares the ids, not the storage");
    ai::SharedPlanetList cleared = listed; cleared.clear();
    expect(cleared.empty() && listed.size() == 3, "clearing a row's list leaves the sharers untouched");
    const std::vector<gc::PlanetId>& ids = listed;
    expect(ids == std::vector<gc::PlanetId>({4, 7, 9}) && std::find(listed.begin(), listed.end(), 7) != listed.end(),
        "a shared list reads as the ordered vector it replaces");
}
void starbase_proposal_contracts() {
    ai::GalacticSelectionContent content;
    for (const auto& [id, name, level, next] : {
        std::tuple{100ULL, "MARKER", 1, ""}, std::tuple{200ULL, "MOD_L1", 1, "mod_l2"},
        std::tuple{300ULL, "MOD_L2", 2, ""}, std::tuple{400ULL, "OTHER_FACTION_L1", 1, ""}}) {
        ai::GalacticSelectionContentType type; type.name = name; type.starbase = true;
        auto original = std::make_shared<eawr::units::GalacticType>();
        original->name = name; original->base_level = level; original->next_level_base = next;
        type.original = original; content.types.emplace(id, std::move(type));
    }
    content.types.at(200).next_base = 300;
    content.initial_starbase_types = {{1, 200}, {2, 400}};
    gc::PlanetProduction target; target.target_owner = target.starbase_owner = 1;
    target.starbase_type = 200; target.space_level = 1; target.maximum_space_level = 5;
    expect(must(ai::galactic_starbase_proposal(content, &target, 100)) == 300,
        "WGA-481 station marker follows the current station's mod-authored next type");
    content.types.at(200).next_base = 0;
    expect(must(ai::galactic_starbase_proposal(content, &target, 100)) == 100,
        "WGA-483 unresolved nonempty next-level name keeps the authored marker");
    content.types.at(200).next_base = 300;
    target.space_level = 2;
    expect(must(ai::galactic_starbase_proposal(content, &target, 100)) == 300,
        "WGA-481 authored next type below the next-buildable level is still admitted");
    target.space_level = 1;
    target.maximum_space_level = 1;
    expect(must(ai::galactic_starbase_proposal(content, &target, 100)) == 100,
        "WGA-481 capped next-base lookup keeps the authored proposal");
    target.maximum_space_level = 5; gc::ProductionEntry queued; queued.type = 300; target.queues[1].push_back(queued);
    expect(must(ai::galactic_starbase_proposal(content, &target, 100)) == 100,
        "WGA-481 any queued station suppresses next-base substitution");
    target.queues[1].clear(); target.starbase_type = 300; target.space_level = 2;
    expect(must(ai::galactic_starbase_proposal(content, &target, 100)) == 100,
        "WGA-481 absent authored next link keeps the proposal");
    target.starbase_type = 0; target.space_level = 0; target.starbase_owner = 0; target.target_owner = 2;
    expect(must(ai::galactic_starbase_proposal(content, &target, 100)) == 400,
        "WGA-481 initial station resolution uses the target controller's faction root");
    target.target_owner = 3;
    expect(must(ai::galactic_starbase_proposal(content, &target, 100)) == 100,
        "WGA-481 absent initial-faction lookup preserves the original marker");
    expect(must(ai::galactic_starbase_proposal(content, nullptr, 100)) == 100,
        "starbase proposal without a target stays unchanged");
}
std::string garrison_fact_contracts() {
    ai::GalacticSelectionContent content;
    ai::GalacticSelectionContentType carrier; carrier.name = "CARRIER";
    auto original = std::make_shared<eawr::units::GalacticType>(); original->name = "CARRIER";
    original->starting_spawned_units[1] = {{"Alpha", 2}, {"BETA", 1}, {"ALPHA", 9}};
    carrier.original = original; carrier.space_escorts = {"BETA", "Alpha"}; content.types.emplace(100, carrier);
    for (const auto& [id, name, channel, power, movement] : {
        std::tuple{101ULL, "ALPHA", gc::ProductionDomain::ground, 100, "WALK"},
        std::tuple{102ULL, "BETA", gc::ProductionDomain::space, 20, "FLY"}}) {
        ai::GalacticSelectionContentType type; type.name = name; type.value.channel = channel; type.movement_class = movement;
        type.company = id == 102; // Deliberately differs from ordinary build-domain metadata.
        content.types.emplace(id, type);
        foc::AiType traits; traits.type_id = id; traits.name = name; traits.combat_power = ai::real(power); content.ai.types.push_back(traits);
    }
    content.planets.emplace(10, ai::GalacticSelectionContentPlanet{"MUD", 0, {}, {}});
    content.terrain["MUD"]["WALK"] = ai::real(1) / ai::real(2);
    const auto rows = must(ai::galactic_proposal_garrisons(content, 100, 3, 10));
    const std::array<gc::TypeId, 7> expected{101, 101, 102, 101, 101, 102, 101};
    expect(rows.size() == expected.size(), "proposal garrisons use first resolved-type count for duplicate entries, then authored escorts");
    std::string trace;
    for (std::size_t index = 0; index < rows.size(); ++index) {
        const auto& row = rows[index];
        expect(row.type == expected.at(index) && row.all_main_domains,
            "proposal garrison type order is retained and scoring admits either main domain");
        expect(row.channel == (row.type == 101 ? gc::ProductionDomain::space : gc::ProductionDomain::ground),
            "garrison unclassified fallback uses ground-company/base classification independently of ordinary build domain");
        expect(row.power == ai::real(row.type == 101 ? 100 : 20)
            && row.terrain_effectiveness == (row.type == 101 ? ai::real(1) / ai::real(2) : ai::real(1)),
            "garrison power and target terrain come from the spawned type rather than its carrier");
        trace += std::to_string(row.type) + ":" + std::to_string(row.power.repr) + ":" + std::to_string(row.terrain_effectiveness.repr) + ";";
    }
    expect(must(ai::galactic_proposal_garrisons(content, 100, 0, 10)).size() == 2, "empty lowest tech row retains only escorts");
    expect(!ai::galactic_proposal_garrisons(content, 100, 6, 10), "out-of-table tech refuses before indexing");
    expect(!ai::galactic_proposal_garrisons(content, 999, 3, 10), "missing original proposal type refuses");
    expect(!ai::galactic_proposal_garrisons(content, 100, 3, 999), "missing target terrain refuses");
    content.types.at(100).space_escorts.push_back("UNBOUND");
    const auto with_null_escort = ai::galactic_proposal_garrisons(content, 100, 3, 10);
    expect(with_null_escort && with_null_escort.value().size() == rows.size(),
        "RGC-24: an escort name that resolves to no type adds nothing to the expansion");
    content.types.at(100).space_escorts.pop_back();
    original->starting_spawned_units[1].insert(original->starting_spawned_units[1].begin(), {"Missing", 5});
    const auto with_null = ai::galactic_proposal_garrisons(content, 100, 3, 10);
    expect(with_null && with_null.value().size() == rows.size(),
        "RGC-24: a starting-spawn name that resolves to no type is a null entry and adds nothing to the expansion");
    return trace;
}
std::shared_ptr<ai::GalacticSelectionContent> indexed_selection_content() {
    auto content = std::make_shared<ai::GalacticSelectionContent>();
    content->population_check = false; content->technology_weight = ai::real(1);
    content->faction_speed[1] = ai::real(1);
    content->planets.emplace(10, ai::GalacticSelectionContentPlanet{"MUD", 2, {}, {}});
    content->terrain["MUD"]["WALK"] = ai::real(1) / ai::real(2);
    for (gc::TypeId id = 1000; id < 1256; ++id) {
        ai::GalacticSelectionContentType type; type.name = "DUMMY_" + std::to_string(id);
        content->types.emplace(id, std::move(type));
        foc::AiType traits; traits.type_id = id; traits.name = "DUMMY";
        content->ai.types.push_back(std::move(traits));
    }
    for (const auto& [id, name, power, movement] : {
        std::tuple{98ULL, "alpha", 999, "FLY"}, std::tuple{99ULL, "ALPHA", 55, "WALK"},
        std::tuple{100ULL, "CARRIER", 7, "FLY"}, std::tuple{101ULL, "ALPHA", 100, "FLY"},
        std::tuple{102ULL, "BETA", 20, "FLY"}}) {
        ai::GalacticSelectionContentType type; type.name = name; type.movement_class = movement;
        type.company = id == 102; content->types.emplace(id, std::move(type));
        foc::AiType traits; traits.type_id = id; traits.name = name;
        traits.combat_power = ai::real(power); traits.category_bits = 1;
        content->ai.types.push_back(std::move(traits));
    }
    // Duplicate names retain the lowest content ID; duplicate AI identities
    // retain the first authored row, independently of that map order.
    for (const auto id : {99ULL, 100ULL}) {
        foc::AiType duplicate; duplicate.type_id = id;
        duplicate.combat_power = ai::real(999); duplicate.category_bits = 2;
        content->ai.types.push_back(std::move(duplicate));
    }
    auto original = std::make_shared<eawr::units::GalacticType>(); original->name = "CARRIER";
    original->starting_spawned_units[1] = {{"Alpha", 2}, {"BETA", 1}, {"ALPHA", 9}};
    auto& carrier = content->types.at(100); carrier.original = std::move(original);
    carrier.space_escorts = {"BETA", "Alpha"}; carrier.named_hero = carrier.value.hero = true;
    carrier.lua_script = "CARRIER_AI"; carrier.type_script = true;
    carrier.value.tech = 2; carrier.value.cost = ai::real(100); carrier.value.build_seconds = ai::real(1);
    return content;
}
std::string indexed_selection_contract(const eawr::sim::PartitionExecutor& executor) {
    auto session = must(gc::GalacticSession::create(setup()));
    Owner owner(session, executor);
    ai::GalacticPerceptionSetup perception;
    perception.players = {{1, 1, "Empire", "Normal", false, true, false, 10}};
    perception.planets = {{10, "ALPHA", 1000, {}, {}, {}, {}, {}}};
    perception.planets.front().enemy_indigenous.emplace();
    perception.types = owner.host->setup.content.types;
    auto world = std::make_shared<ai::GalacticWorld>(perception);
    ai::GalacticConnectivity connectivity; connectivity.goal_reach.push_back({1, 10, "ANY", {10}});
    auto published = session.snapshot();
    must(world->bind(published, connectivity, executor, 0, session.next_entity_id()));
    auto plan = definition(); plan.ignore_target = false; plan.allow_free_store = true;
    plan.galactic_contrast_qualified = true;
    auto plans = std::make_shared<ai::galactic_goals::MaterializedPlanCatalog>();
    plans->constraints[plan.name].forces.resize(plan.taskforces.size());
    const auto goal = data().goals.at("GOAL");
    auto content = indexed_selection_content();
    const auto expected = must(ai::galactic_proposal_garrisons(*content, 100, 2, 10));
    const auto expected_low_tech = must(ai::galactic_proposal_garrisons(*content, 100, 0, 10));
    expect(expected.size() == 7 && expected.front().type == 99 && expected.front().power == ai::real(55),
        "indexed fixture distinguishes canonical case, duplicate names, first AI row and first spawned count");
    const auto content_rows = content->types.size(), trait_rows = content->ai.types.size();
    const auto before = ai::galactic_selection_work();
    std::uint64_t freestore_reads{}, hero_reads{}; bool refuse_freestore{}, refuse_hero{};
    const auto heroes = [&](auto, auto, auto, const auto&) -> eawr::core::Result<ai::GalacticHeroSelection> {
        ++hero_reads;
        if (refuse_hero) {
            eawr::core::Diagnostic error; error.code = "TEST-HERO-LIVE"; error.message = "live hero refusal";
            return eawr::core::Result<ai::GalacticHeroSelection>::failure(std::move(error));
        }
        ai::GalacticHeroSelection result; result.target_weight = ai::real(static_cast<std::int64_t>(hero_reads));
        result.containment_allowed = true;
        return eawr::core::Result<ai::GalacticHeroSelection>::success(result);
    };
    const auto freestore = [&](auto, auto, const auto&) -> eawr::core::Result<std::vector<ai::GalacticSelectionObject>> {
        ++freestore_reads;
        if (refuse_freestore) {
            eawr::core::Diagnostic error; error.code = "TEST-FREESTORE-LIVE"; error.message = "live freestore refusal";
            return eawr::core::Result<std::vector<ai::GalacticSelectionObject>>::failure(std::move(error));
        }
        ai::GalacticSelectionObject row; row.object = 900 + freestore_reads; row.type = 100;
        return eawr::core::Result<std::vector<ai::GalacticSelectionObject>>::success({row});
    };
    std::weak_ptr<const ai::GalacticSelectionContent> lifetime = content;
    auto discarded = ai::stock_selection_provider(content, plans, world, owner.engine, [&] { return published; }, heroes, freestore);
    discarded = {}; // The runtime constructs a fresh provider for each read.
    auto provider = ai::stock_selection_provider(content, plans, world, owner.engine, [&] { return published; }, heroes, freestore);
    auto copied = provider;
    auto rebound = ai::stock_selection_provider(content, plans, world, owner.engine, [&] { return published; }, heroes, freestore);
    content.reset(); // The active bindings retain content independently of the weak cache.
    const auto equal_garrisons = [](const auto& actual, const auto& oracle) {
        return actual.size() == oracle.size() && std::equal(actual.begin(), actual.end(), oracle.begin(), [](const auto& a, const auto& b) {
            return a.type == b.type && a.channel == b.channel && a.power == b.power && a.population == b.population
                && a.terrain_effectiveness == b.terrain_effectiveness && a.all_main_domains == b.all_main_domains;
        });
    };
    const auto first = must(provider(1, 10, goal, plan));
    const auto second = must(rebound(1, 10, goal, plan));
    expect(first->complete && first->reachable && !first->producers.empty() && first->types.at(100).terrain_allowed,
        "stock indexed preparation uses the first AI row for target terrain and actual producer admission");
    expect(equal_garrisons(first->types.at(100).garrisons, expected)
        && equal_garrisons(second->types.at(100).garrisons, expected),
        "indexed provider and copied closure preserve the original garrison reader's full ordered values");
    expect(first->freestore.front().object == 901 && second->freestore.front().object == 902
        && first->types.at(100).hero_weight == ai::real(1) && second->types.at(100).hero_weight == ai::real(2),
        "immutable content preparation never memoizes live freestore or hero callbacks");
    auto changed = setup(); changed.player_economy->players.front().current_tech = 0;
    changed.production->planets.front().enabled = false;
    auto next = must(gc::GalacticSession::create(changed));
    (void)must(next.step(executor)); published = next.snapshot();
    must(world->bind(published, connectivity, executor, published->completed_tick(), next.next_entity_id()));
    const auto third = must(copied(1, 10, goal, plan));
    expect(third->complete && !third->reachable && third->producers.empty() && third->player_tech == 0
        && equal_garrisons(third->types.at(100).garrisons, expected_low_tech)
        && third->freestore.front().object == 903 && third->types.at(100).hero_weight == ai::real(3),
        "new completed publications retain their own tech, allowed sites, producer rows and live callback values");
    const auto after = ai::galactic_selection_work();
    expect(after.content_indices_built - before.content_indices_built == 1
        && after.content_index_rows - before.content_index_rows == content_rows
        && after.trait_index_rows - before.trait_index_rows == trait_rows,
        "content is indexed once across discarded, reconstructed and copied providers and new world publications");
    expect(after.garrison_name_lookups - before.garrison_name_lookups == 16
        && after.garrison_trait_lookups - before.garrison_trait_lookups == 16
        && after.proposal_trait_lookups - before.proposal_trait_lookups == 3,
        "lookup work follows emitted garrisons and proposal types rather than catalog rows times requests");
    expect(after.allowed_site_unowned == before.allowed_site_unowned, "the fixture planet is owned by the selecting player");
    expect(after.allowed_site_reads - before.allowed_site_reads == 2 && after.allowed_site_reuses - before.allowed_site_reuses == 1,
        "allowed-producer flags are read once per completed input and reused by a second provider on it; a new publication reads again");
    plans->constraints.at(plan.name).forces.front().deny_heroes = true;
    refuse_hero = true;
    const auto reads_before_denial = hero_reads;
    const auto denied_hero = must(provider(1, 10, goal, plan));
    expect(denied_hero->complete && !denied_hero->types.at(100).hero
        && denied_hero->types.at(100).hero_weight == ai::Real{} && hero_reads == reads_before_denial,
        "HA-01/HA-04 denied extra attach keeps an explicit named team ordinary without calling its failing hero provider");
    {
        // #7056: the pure part of an input is kept while the completed inputs are the same objects, the free-store copy is
        // read afresh on every call, and an input equal to the uncached one comes back.
        auto cache = ai::make_selection_input_cache();
        auto cached = ai::stock_selection_provider(indexed_selection_content(), plans, world, owner.engine, [&] { return published; },
            heroes, freestore, cache);
        const auto reads_start = freestore_reads;
        const auto one = must(cached(1, 10, goal, plan));
        const auto work_one = ai::galactic_selection_work();
        const auto two = must(cached(1, 10, goal, plan));
        const auto work_two = ai::galactic_selection_work();
        const auto uncached = must(provider(1, 10, goal, plan));
        expect(one->complete && two->complete && one->producers.size() == two->producers.size()
            && one->types.at(100).cost == two->types.at(100).cost && one->production_sites == two->production_sites
            && one->player_tech == two->player_tech && one->types.at(100).cost == uncached->types.at(100).cost
            && one->producers.size() == uncached->producers.size(),
            "the cached input equals the uncached one");
        expect(work_two.proposal_trait_lookups == work_one.proposal_trait_lookups,
            "the second read of the same completed inputs rebuilds nothing");
        expect(one->freestore.size() == 1 && two->freestore.size() == 1 && one->freestore.front().object != two->freestore.front().object
            && freestore_reads - reads_start == 3, "the free-store copy is read afresh on every call, cached or not");
    }
    plans->constraints.at(plan.name).forces.front().deny_heroes = false;
    refuse_hero = false;
    refuse_freestore = true;
    const auto free_failure = provider(1, 10, goal, plan);
    expect(!free_failure && free_failure.error().code == "TEST-FREESTORE-LIVE", "new freestore refusal remains live");
    refuse_freestore = false; refuse_hero = true;
    const auto hero_failure = copied(1, 10, goal, plan);
    expect(!hero_failure && hero_failure.error().code == "TEST-HERO-LIVE", "new hero refusal remains live");
    {
        // WGA-489: allow attachment and keep the refusing provider live. Only a scripted unit can reach it.
        auto unscripted = indexed_selection_content();
        auto& candidate = unscripted->types.at(100);
        candidate.type_script = false; // Lua_Script alone, as General_Covell authors it
        const auto reads = hero_reads;
        auto ordinary = ai::stock_selection_provider(unscripted, plans, world, owner.engine, [&] { return published; }, heroes, freestore);
        const auto result = must(ordinary(1, 10, goal, plan));
        expect(candidate.named_hero && candidate.value.hero && !result->types.at(100).hero && hero_reads == reads,
            "WGA-489 a named hero whose type has no script of its own skips attach-only scoring even when attachment is allowed");
    }
    refuse_hero = false;
    provider = {}; copied = {}; rebound = {};
    expect(lifetime.expired(), "the weak cache releases content with the last provider binding");
    auto malformed = indexed_selection_content(); malformed->types.at(100).space_escorts.push_back("MISSING");
    auto missing = ai::galactic_proposal_garrisons(*malformed, 100, 0, 10);
    auto bad = ai::stock_selection_provider(malformed, plans, world, owner.engine, [&] { return published; }, heroes, freestore);
    auto refused = bad(1, 10, goal, plan);
    expect(missing && refused && equal_garrisons(missing.value(), expected_low_tech)
        && equal_garrisons(refused.value()->types.at(100).garrisons, expected_low_tech),
        "RGC-24: an escort name without a type adds nothing, in the indexed reader as in the plain one");
    bad = {}; // End this immutable binding before preparing a different content owner.
    malformed = indexed_selection_content();
    std::erase_if(malformed->ai.types, [](const auto& row) { return row.type_id == 99; });
    missing = ai::galactic_proposal_garrisons(*malformed, 100, 0, 10);
    bad = ai::stock_selection_provider(malformed, plans, world, owner.engine, [&] { return published; }, heroes, freestore);
    refused = bad(1, 10, goal, plan);
    expect(!missing && !refused && missing.error().code == refused.error().code && missing.error().message == refused.error().message,
        "indexed missing garrison traits retain the original refusal and ordering");
    bad = {}; malformed = indexed_selection_content(); plan.ignore_target = true;
    bad = ai::stock_selection_provider(malformed, plans, world, owner.engine, [&] { return published; }, heroes, freestore);
    const auto untargeted = must(bad(1, 10, goal, plan));
    expect(!expected_low_tech.empty() && untargeted->types.at(100).garrisons.size() == expected_low_tech.size(),
        "WGA-443: a plan that ignores its target still knows the units its ships bring");
    bad = {}; malformed = indexed_selection_content();
    std::erase_if(malformed->ai.types, [](const auto& row) { return row.type_id == 100; });
    bad = ai::stock_selection_provider(malformed, plans, world, owner.engine, [&] { return published; }, heroes, freestore);
    refused = bad(1, 10, goal, plan);
    expect(!refused && refused.error().message == "stock original AI type missing",
        "missing proposal traits still refuse when target contrast is not requested");
    std::string trace;
    for (const auto& rows : {first->types.at(100).garrisons, third->types.at(100).garrisons})
        for (const auto& row : rows) trace += std::to_string(row.type) + ":" + std::to_string(row.power.repr) + ";";
    return trace + session.state_sha256() + next.state_sha256();
}
// WGA-160: a paid unit retained for assembly at a staging planet leaves the free store whatever the reservation or
// assignment would answer: unreserved (0), reserved by another plan (1), or in transit (2).
void staged_paid_build_leaves_freestore() {
    eawr::platform::ThreadWorkerAdapter executor(1);
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        auto configured = setup();
        configured.production->planets.front().offers.front().domain = gc::ProductionDomain::space;
        configured.seats = {{{1}, 1, gc::SeatKind::ai, 0, true, 0}}; // an orbital result requires its controller
        auto session = must(gc::GalacticSession::create(configured)); Owner owner(session, executor);
        must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
        expect(ai::EngineContractAccess::selected_reservation(*owner.engine), "staged build fixture reserves a real paid roster");
        auto& p = ai::EngineContractAccess::player(*owner.engine); p.next_function = p.functions.size();
        must(owner.engine->service_galactic_system(1, ga::Service::goals, owner.scripts, owner.sequence));
        ai::EngineContractAccess::add_tasks(*owner.engine);
        p.tasks.front().staging = 10;
        owner.actions->bind_admission_gate([] { return false; });
        must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
        const auto build = p.tasks.front().completion;
        expect(build != 0, "staged build is admitted");
        for (unsigned frame = 0; frame < 35; ++frame) (void)must(session.step(executor));
        const auto object = must(owner.actions->build_actor(1, build));
        const auto location = owner.actions->assembly_location(1, object);
        expect(location && location->fleet && location->planet == 10, "staged build result is a real unit at the stage");
        auto& store = owner.actions->qualified_freestore();
        ga::FreestoreFacts facts; facts.object = {object, 100, 1, 10, ga::FreestoreKind::unit, false, false, false, {}};
        facts.current_type = 100; facts.parent = location->fleet; facts.ai_usable = facts.qualified = true;
        facts.enroute = scenario == 2;
        must(store.update(facts));
        const std::array<eawr::sim::EntityId, 1> offered{object}; must(store.initialize(1, offered));
        owner.actions->bind_freestore_validation([](const auto&) { return eawr::core::Result<void>::success(); });
        if (scenario == 1) expect(must(store.reserve(1, object, 999)), "another plan reserves the produced unit first");
        expect(store.contains(1, object), "produced unit starts in the free store");
        must(owner.world->bind(session.snapshot(), {}, executor, session.snapshot()->completed_tick(), session.next_entity_id()));
        const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
        must(owner.engine->begin_galactic_barrier(*owner.world,
            {session.snapshot()->completed_tick(), session.snapshot()->clock().galactic_frame},
            owner.scripts, owner.sequence, selected, &executor));
        must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
        expect(p.tasks.front().galactic_assembly != ai::BuildTask::GalacticAssembly::none && p.tasks.front().object == object,
            "the staged result is retained for assembly");
        expect(!store.contains(1, object), "WGA-160 a staged build leaves the free store even when it cannot be assigned");
    }
}
// WGA-226/254/259: the stage is the first entry of the target's published site list, not the lowest planet ID, and it
// needs no producer.
void stage_site_order_contracts() {
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto session = must(gc::GalacticSession::create(setup()));
    Owner owner(session, executor);
    ai::GalacticPerceptionSetup perception;
    perception.players = {{1, 1, "Empire", "Normal", false, true, false, 10}};
    perception.planets = {{10, "ALPHA", 1000, {}, {}, {}, {}, {}}, {20, "BETA", 1000, {}, {}, {}, {}, {}}};
    perception.types = owner.host->setup.content.types;
    auto world = std::make_shared<ai::GalacticWorld>(perception);
    ai::GalacticConnectivity connectivity; connectivity.goal_reach.push_back({1, 10, "ANY", {20, 10}});
    auto published = session.snapshot();
    must(world->bind(published, connectivity, executor, 0, session.next_entity_id()));
    expect(world->goal_sites(1, 10, "ANY") == std::optional{std::vector<gc::PlanetId>{20, 10}},
        "the stage list keeps the published order");
    auto plan = definition(); plan.ignore_target = false; plan.allow_free_store = true; plan.galactic_contrast_qualified = true;
    auto plans = std::make_shared<ai::galactic_goals::MaterializedPlanCatalog>();
    plans->constraints[plan.name].forces.resize(plan.taskforces.size());
    const auto heroes = [](auto, auto, auto, const auto&) {
        return eawr::core::Result<ai::GalacticHeroSelection>::success({});
    };
    const auto freestore = [](auto, auto, const auto&) {
        return eawr::core::Result<std::vector<ai::GalacticSelectionObject>>::success({});
    };
    auto provider = ai::stock_selection_provider(indexed_selection_content(), plans, world, owner.engine,
        [&] { return published; }, heroes, freestore);
    const auto selected = must(provider(1, 10, data().goals.at("GOAL"), plan));
    expect(selected->missing_facts.empty(), "the stage fixture supplies every selection fact");
    expect(selected->force_stages == std::vector<gc::PlanetId>{20}, "staging takes the first listed site");
}
// WGA-341/345: one ship stands in two TaskForces and both call Produce_Force. Type 101 brings two squadrons of type 100, one for the
// place of each TaskForce. `reloads` holds a bit for each point at which the game is saved and loaded: before the first service, after
// the looks, and after the orders. `escort_first` lets the escort TaskForce ask first.
// `queued` switches the planet queues on (WGA-521..524) and takes the producers away, so that only planet 10's own queue can take an
// order. The extra purchase then waits for the queue like the one the proposal paid for, with its price booked from the start.
std::string shared_ship_contract(eawr::platform::ThreadWorkerAdapter& executor, bool present, unsigned reloads, bool escort_first, bool queued = false) {
    using Access = ai::EngineContractAccess;
    auto configured = setup();
    if (present) configured.fleets = {{20, 1, 10, {{21, 101}}}};
    configured.fleet_control->types.push_back({101, false, true, false});
    auto offer = configured.production->planets.front().offers.front(); offer.type = 101;
    configured.production->planets.front().offers.push_back(offer);
    auto session = must(gc::GalacticSession::create(configured)); Owner owner(session, executor, true);
    const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
    auth::ModuleManifest modules;
    must(modules.add("fixture.lua", "function Base_Definitions() end\nfunction Main_Thread() end\nfunction Escort_Thread() end\n"));
    owner.scripts = must(auth::ScriptScheduler::create({}, std::move(modules)));
    must(owner.engine->begin_galactic_barrier(*owner.world, {}, owner.scripts, owner.sequence, selected, &executor));
    owner.actions->bind_admission_gate([] { return false; });
    Access::escort_fixture(*owner.engine, 0, 0);
    auto& definition = Access::plan(*owner.engine); definition.allow_free_store = true;
    definition.taskforces.at(0).teams = {{1, 1, 0, false, {100}}}; definition.taskforces.at(1).teams = {{0, 1, 0, false, {100}}};
    auto ship = owner.facts->types.at(100); ship.terrain_effectiveness = ai::real(1);
    ship.garrisons.assign(2, {100, gc::ProductionDomain::space}); owner.facts->types.insert_or_assign(101, ship);
    owner.facts->producers.front().type = 101; // the ship can be bought at planet 10
    owner.facts->proposal_carriers = {{100, {101}}};
    if (present) owner.facts->freestore = {{21, ai::real(0), false, 101, false}};
    owner.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(10), false}, {gc::ProductionDomain::ground, 0, ai::real(10), false}};
    const auto identity = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
    const auto* plan = Access::reserve_and_attach(*owner.engine, owner.scripts, owner.sequence);
    expect(plan && plan->taskforces.size() == 2, "WGA-341 the shared ship makes both TaskForces");
    const auto instance = plan->instance; auto forces = plan->taskforces;
    if (escort_first) std::reverse(forces.begin(), forces.end());
    const auto money = [&] { return owner.funding->ledger(1)->goals.at(identity->goal); };
    const auto price = present ? f(0) : f(100); // what the proposal paid for
    expect(money().cost == price && money().unallocated == f(0), "WGA-345 the proposal counts one ship");
    auth::ServiceReport report;
    for (std::size_t index = 0; index < forces.size(); ++index) {
        auth::ScriptCommand produce; produce.issuer = instance; produce.sequence = 17 + index; produce.verb = ai::verb_ai;
        produce.arguments = {auth::Value::text("produce"), auth::Value{auth::Handle{ai::handle_taskforce, forces[index]}}};
        report.commands.push_back(std::move(produce));
    }
    must(owner.engine->after_service(report));
    if (queued) {
        owner.facts->producers.clear();
        owner.engine->set_galactic_build_sites([](auto, auto, auto, bool, auto, auto planets) {
            ai::GalacticBuildSites out;
            for (const auto planet : planets) {
                ai::GalacticBuildSite site; site.planet = planet; site.build_seconds = site.level_factor = ai::real(1); site.price = f(100);
                out.sites.push_back(site);
            }
            return eawr::core::Result<ai::GalacticBuildSites>::success(std::move(out));
        });
    }
    std::string trace;
    std::uint64_t frame{};
    const auto step = [&](unsigned point) {
        const bool reload = (reloads & (1U << point)) != 0;
        if (reload) {
            ai::GoalStateContributor codec(owner.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
            const auto saved = must(codec.capture()); const auto native = must(owner.actions->capture());
            must(codec.restore(saved)); owner.engine->set_galactic_funding(owner.funding); must(owner.actions->restore(native));
            expect(must(codec.capture()).components == saved.components, "WGA-341 the open requests load as they were saved");
        }
        if (reload || queued)
            must(owner.engine->begin_galactic_barrier(*owner.world, ga::Clocks{frame, 0}, owner.scripts, owner.sequence, selected, &executor));
        must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
        for (const auto& task : Access::player(*owner.engine).tasks)
            trace += std::to_string(task.taskforce) + ":" + std::to_string(task.source) + ":" + std::to_string(task.object) + ":"
                + std::to_string(task.completion) + ":" + std::to_string(task.finished) + std::to_string(task.failed) + ";";
        trace += std::to_string(money().cost.raw()) + "," + std::to_string(money().unallocated.raw()) + ","
            + std::to_string(money().marked.raw()) + "|";
    };
    const auto tasks = [&]() -> const std::vector<ai::BuildTask>& { return Access::player(*owner.engine).tasks; };
    expect(tasks().size() == 2 && tasks()[0].taskforce == forces[0] && tasks()[1].taskforce == forces[1], "WGA-341 each TaskForce makes its own task");
    const auto open = [&](std::size_t index) {
        const auto* block = owner.engine->block(ai::block_id(instance, 17 + index));
        return block && !block->finished;
    };
    step(0);
    if (present) {
        expect(tasks()[0].object == 21 && tasks()[0].finished && !tasks()[0].failed && !open(0)
            && Access::player(*owner.engine).assigned == std::map<eawr::sim::EntityId, std::uint64_t>{{21, forces[0]}},
            "WGA-164 the TaskForce that asks first gets the ship that is there");
        expect(tasks()[1].source == 2 && !tasks()[1].object && !tasks()[1].finished && !tasks()[1].failed && open(1)
            && owner.actions->purchases().empty(), "WGA-341 the other one goes on to buy, and its script gets no failure");
    }
    const auto balances = [&] { return money().cost == f(present ? 100 : 200) && money().unallocated == f(-100); };
    expect(balances(), "WGA-345 the extra purchase takes its price from the goal, below zero");
    if (queued) {
        // The queue takes a turn every 31 frames: it names its planet in one and takes the order in the next. The game is saved and
        // loaded before the planet is named (1) and after it (2).
        std::uint64_t ordered{};
        for (frame = 3; frame <= 120; frame += 3) {
            step(frame == 3 ? 1U : frame == 45 ? 2U : 3U);
            if (!ordered && !owner.actions->purchases().empty()) ordered = frame;
            if (!ordered) expect(balances() && money().marked == f(0) && std::none_of(tasks().begin(), tasks().end(), [](const auto& task) { return task.failed; }),
                "WGA-521/345 the extra purchase waits for a planet with its price booked once");
            if (frame == 45) expect(!ordered && std::all_of(tasks().begin(), tasks().end(), [](const auto& task) {
                return task.source != 2 || task.request_planet == 10; }), "WGA-523 the planet's queue bids for the extra purchase as for any other");
        }
        expect(ordered > 45 && owner.actions->purchases().size() == 1 && balances() && money().marked == f(100) && open(1) && open(0) == !present
            && std::count_if(tasks().begin(), tasks().end(), [](const auto& task) { return task.completion && task.associated_producer == 10; }) == 1,
            "WGA-521 the planet's queue places the orders, one at a time");
        return trace + session.state_sha256() + must(owner.actions->state_hash());
    }
    step(1); step(2); step(2);
    std::set<std::uint64_t> orders;
    for (const auto& task : tasks()) if (task.completion) { orders.insert(task.completion); expect(!task.finished && task.associated_producer == 10,
        "WGA-342 the order waits at the producer that was looked for"); }
    expect(orders.size() == (present ? 1U : 2U) && owner.actions->purchases().size() == orders.size() && open(1) && open(0) == !present,
        "WGA-341 each open request is one order of its own");
    expect(balances() && money().marked == (present ? f(100) : f(200)), "WGA-345 later services and loads give out no price twice");
    return trace + session.state_sha256() + must(owner.actions->state_hash());
}
// WGA-341: a reserved ship of type 101 is lost before a TaskForce got it. Both TaskForces call Produce_Force, one after the other, and
// `loss` says when the ship goes: before the first call, between the two, or after both. A request that was registered with its ship
// there waits; one that finds it gone buys. `reloads` holds a bit for each point at which the game is saved and loaded.
// Shared: one ship for both TaskForces. Alone: main has the ship, escort buys a 100. Pair: a ship each. Drained: a pair whose other ship
// 22 is lost too, after both calls. Triple: two ships and three requests, two of main and one of escort.
// `queued` (shared only) switches the planet queues on (WGA-521..524): they bid for a request that buys and pass over one that waits.
enum class LostShip { shared, alone, pair, drained, triple };
std::string lost_ship_contract(eawr::platform::ThreadWorkerAdapter& executor, LostShip kind, unsigned loss, unsigned reloads, bool queued = false) {
    using Access = ai::EngineContractAccess;
    const bool shared = kind == LostShip::shared, drained = kind == LostShip::drained, triple = kind == LostShip::triple;
    const bool pair = kind == LostShip::pair || drained, second_ship = pair || triple, carrier = shared || triple;
    auto configured = setup(); configured.fleets = {{30, 1, 10, {{21, 101}}}};
    if (second_ship) configured.fleets.front().members.push_back({22, 101});
    configured.fleet_control->types.push_back({101, false, true, false});
    auto offer = configured.production->planets.front().offers.front(); offer.type = 101;
    configured.production->planets.front().offers.push_back(offer);
    if (shared) { // the target of another goal
        configured.planets.push_back({20, {f(3), f(4), {}}, 1}); configured.fiscal->planets.push_back({20, {}});
        auto place = configured.production->planets.front(); place.planet = 20; configured.production->planets.push_back(std::move(place));
    }
    auto session = must(gc::GalacticSession::create(configured)); Owner owner(session, executor, true);
    const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
    auth::ModuleManifest modules;
    must(modules.add("fixture.lua", "function Base_Definitions() end\nfunction Main_Thread() end\nfunction Escort_Thread() end\n"));
    owner.scripts = must(auth::ScriptScheduler::create({}, std::move(modules)));
    must(owner.engine->begin_galactic_barrier(*owner.world, {}, owner.scripts, owner.sequence, selected, &executor));
    owner.actions->bind_admission_gate([] { return false; });
    Access::escort_fixture(*owner.engine, 0, 0);
    auto& definition = Access::plan(*owner.engine); definition.allow_free_store = true;
    // A carrier brings two squadrons (100). One fills both places; two fill three places of main and one of escort, so both ships
    // stand in main and one of them in escort too.
    definition.taskforces.at(0).teams = {{triple ? 3 : 1, triple ? 3 : 1, 0, false, {carrier ? 100U : 101U}}};
    definition.taskforces.at(1).teams = {{shared ? 0 : 1, 1, 0, false, {pair ? 101U : 100U}}};
    auto ship = owner.facts->types.at(100); ship.terrain_effectiveness = ai::real(1);
    owner.facts->types.at(100).terrain_effectiveness = ai::real(1);
    if (carrier) {
        ship.garrisons.assign(2, {100, gc::ProductionDomain::space}); owner.facts->proposal_carriers = {{100, {101}}};
        owner.facts->producers.clear();
    }
    owner.facts->types.insert_or_assign(101, ship);
    ga::ProducerInput producer; producer.producer = producer.planet = 10; producer.player = 1; producer.type = 101;
    producer.admission = gc::ProductionAdmission::allowed; producer.reachable = true;
    producer.cost = f(100); producer.build_seconds = f(1); owner.facts->producers.push_back(producer); // a ship can always be bought
    owner.facts->freestore = {{21, ai::real(0), false, 101, false}};
    if (second_ship) owner.facts->freestore.push_back({22, ai::real(0), false, 101, false});
    owner.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(10), false}, {gc::ProductionDomain::ground, 0, ai::real(10), false}};
    const auto identity = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
    const auto* plan = Access::reserve_and_attach(*owner.engine, owner.scripts, owner.sequence);
    expect(plan && plan->taskforces.size() == 2, "the plan makes both TaskForces");
    const auto instance = plan->instance; const auto forces = plan->taskforces;
    std::set<eawr::sim::EntityId> lost;
    const auto hide_lost = [&] {
        auto view = std::make_shared<foc::detail::WorldView>(*owner.host->view);
        std::erase_if(view->units, [&](const auto& unit) { return lost.contains(unit.id); }); owner.host->view = view;
        std::erase_if(owner.facts->freestore, [&](const auto& row) { return lost.contains(row.object); });
    };
    const auto lose = [&](eawr::sim::EntityId object) { lost.insert(object); hide_lost(); };
    const auto save_and_load = [&] {
        ai::GoalStateContributor codec(owner.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
        const auto saved = must(codec.capture()); const auto native = must(owner.actions->capture());
        must(codec.restore(saved)); owner.engine->set_galactic_funding(owner.funding); must(owner.actions->restore(native));
        expect(must(codec.capture()).components == saved.components, "WGA-341 a request loads as it was saved");
    };
    const auto reload = [&](unsigned point) {
        if (!(reloads & (1U << point))) return;
        save_and_load();
        must(owner.engine->begin_galactic_barrier(*owner.world, {}, owner.scripts, owner.sequence, selected, &executor));
        hide_lost(); // the barrier shows the fixture's fleet again
    };
    for (unsigned index = 0; index < 2; ++index) {
        if (loss == index) lose(21);
        reload(index);
        auth::ServiceReport report; auth::ScriptCommand produce; produce.issuer = instance; produce.sequence = 17 + index; produce.verb = ai::verb_ai;
        produce.arguments = {auth::Value::text("produce"), auth::Value{auth::Handle{ai::handle_taskforce, forces[index]}}};
        report.commands.push_back(std::move(produce)); must(owner.engine->after_service(report));
    }
    reload(4); // registered, and no ship given out yet
    if (loss == 2) lose(21);
    if (drained) lose(22);
    reload(2);
    std::string trace;
    if (queued) {
        owner.facts->producers.clear(); // only planet 10's own queue can take an order
        owner.engine->set_galactic_build_sites([](auto, auto, auto, bool, auto, auto planets) {
            ai::GalacticBuildSites out;
            for (const auto planet : planets) if (planet == 10) {
                ai::GalacticBuildSite site; site.planet = planet; site.build_seconds = site.level_factor = ai::real(1); site.price = f(100);
                out.sites.push_back(site);
            }
            return eawr::core::Result<ai::GalacticBuildSites>::success(std::move(out));
        });
        const auto requests = [&]() -> const std::vector<ai::BuildTask>& { return Access::player(*owner.engine).tasks; };
        expect(requests().size() == 2, "each TaskForce has its own request");
        if (requests().size() != 2) return trace;
        // The first `loss` requests were registered with the ship there: they wait and no planet is named for them.
        const auto waits = [&](std::size_t index) {
            const auto& task = requests()[index]; const auto* block = owner.engine->block(task.block);
            return task.source == 0 && !task.object && !task.completion && !task.finished && !task.request_planet && !task.request_until
                && block && !block->finished;
        };
        for (std::uint64_t frame = 3; frame <= 120; frame += 3) {
            if (frame == 45 && (reloads & 8U)) save_and_load();
            must(owner.engine->begin_galactic_barrier(*owner.world, ga::Clocks{frame, 0}, owner.scripts, owner.sequence, selected, &executor));
            hide_lost();
            must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
            bool right = true;
            for (std::size_t index = 0; index < 2; ++index) {
                const auto& task = requests()[index];
                right = right && (index < loss ? waits(index) : task.source == 2 && !task.failed && (frame != 45 || task.request_planet == 10));
                trace += std::to_string(task.source) + ":" + std::to_string(task.request_planet) + ":" + std::to_string(task.completion) + ";";
            }
            expect(right, "WGA-341/523 the planet queues bid for a request that buys and pass over one that waits");
            if (frame == 45) expect(owner.actions->purchases().empty() && requests()[0].request_order && requests()[0].request_order < requests()[1].request_order,
                "WGA-521 each request has its place on the waiting list from the call that made it");
        }
        const int priced = 2 - static_cast<int>(loss), ordered = loss < 2 ? 1 : 0; // one order at a time
        const auto goal = owner.funding->ledger(1)->goals.at(identity->goal);
        expect(owner.actions->purchases().size() == static_cast<std::size_t>(ordered) && goal.cost == f(100 * priced)
            && goal.unallocated == f(-100 * priced) && goal.marked == f(100 * ordered)
            && (!ordered || (requests()[loss].completion && requests()[loss].associated_producer == 10)),
            "WGA-521/345 the first request that buys is ordered at the queue's planet; each one that buys takes its price once");
        return trace + session.state_sha256() + must(owner.actions->state_hash());
    }
    for (unsigned service = 0; service < 3; ++service) {
        must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
        if (service == 1) reload(3);
        for (const auto& task : Access::player(*owner.engine).tasks)
            trace += std::to_string(task.source) + ":" + std::to_string(task.object) + ":" + std::to_string(task.completion) + ":"
                + std::to_string(task.finished) + std::to_string(task.failed) + ";";
    }
    const auto& tasks = Access::player(*owner.engine).tasks;
    expect(tasks.size() == (triple ? 3U : 2U), "each ship of a TaskForce has its own request");
    if (tasks.size() != (triple ? 3U : 2U)) return trace;
    const auto open = [&](std::size_t index) { const auto* block = owner.engine->block(tasks[index].block); return block && !block->finished; };
    const auto waits = [&](std::size_t index) { const auto& task = tasks[index]; return task.source == 0 && !task.object && !task.completion && !task.finished && !task.failed && open(index); };
    const auto buys = [&](std::size_t index) { const auto& task = tasks[index]; return task.source == 2 && task.completion && task.associated_producer == 10 && !task.finished && !task.failed && open(index); };
    if (triple) expect(tasks[0].taskforce == forces[0] && tasks[1].taskforce == forces[0] && tasks[2].taskforce == forces[1]
        && tasks[0].object == 22 && tasks[0].finished && !tasks[0].failed && (loss == 0 ? buys(1) : waits(1)) && (loss == 2 ? waits(2) : buys(2)),
        "WGA-341 a request that counted two ships waits when one is lost and one is given out; one that counted only the latter buys");
    else if (drained) expect(waits(0) && waits(1), "WGA-341 two requests that counted the same ship both wait when nobody got it");
    else if (pair) expect(tasks[0].object == 22 && tasks[0].finished && !tasks[0].failed && (loss == 2 ? waits(1) : buys(1)),
        "WGA-341 the ship that is left goes to the first request; the second one waits, or buys when it was registered after the loss");
    else expect((loss == 0 ? buys(0) : waits(0)) && (shared && loss == 2 ? waits(1) : buys(1)),
        "WGA-341 a request waits when its ship was lost after its registration, and buys when it was lost before");
    // The orders beyond the one that the proposal paid for (the 100 of the escort) take their price from the goal.
    const int orders = shared || triple ? 2 - static_cast<int>(loss) : drained ? 0 : pair ? (loss == 2 ? 0 : 1) : loss == 0 ? 2 : 1, paid = kind == LostShip::alone ? 1 : 0;
    const auto goal = owner.funding->ledger(1)->goals.at(identity->goal);
    expect(owner.actions->purchases().size() == static_cast<std::size_t>(orders) && goal.cost == f(100 * orders)
        && goal.unallocated == f(-100 * (orders - paid)) && goal.marked == f(100 * orders),
        "WGA-345 each purchase for a lost ship takes one price from the goal, and a waiting request takes none");
    trace += session.state_sha256() + must(owner.actions->state_hash());
    if (!orders) {
        // WGA-495: the plan marks itself as not removable. It keeps its goal and waits on, without an end; the player's other goals go on.
        const auto running = Access::player(*owner.engine).active.front().plan;
        const auto still_waits = [&] {
            const auto& player = Access::player(*owner.engine);
            bool all = player.running.contains(running) && player.active.front().plan == running && !player.active.front().finished;
            for (std::size_t index = second_ship && !drained ? 1 : 0; index < (triple ? 3U : 2U); ++index) all = all && index < tasks.size() && waits(index);
            return all;
        };
        if (shared) {
            const auto outcome = Access::waiting_goal_maintenance(*owner.engine, false, ai::real(100));
            expect(outcome.waiting_kept && outcome.kept == 2 && still_waits(), "WGA-341/495 another goal is taken up beside a plan that waits");
            const auto* other = outcome.waiting_kept ? Access::attach_newest(*owner.engine, owner.scripts, owner.sequence) : nullptr;
            expect(other && !other->taskforces.empty(), "WGA-341 the other goal gets its plan");
            if (other && !other->taskforces.empty()) {
                auth::ServiceReport report; auth::ScriptCommand produce; produce.issuer = other->instance; produce.sequence = 30; produce.verb = ai::verb_ai;
                produce.arguments = {auth::Value::text("produce"), auth::Value{auth::Handle{ai::handle_taskforce, other->taskforces.front()}}};
                report.commands.push_back(std::move(produce)); must(owner.engine->after_service(report));
            }
        } else Access::zero_desire_maintenance(*owner.engine, false, 0);
        must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
        expect(still_waits() && owner.actions->purchases().size() == (shared ? 1U : 0U),
            "WGA-341/495 a plan that may not be removed waits on with its requests open, and only another goal buys");
        trace += session.state_sha256() + must(owner.actions->state_hash());
    }
    return trace;
}
// One plan of one TaskForce for ships of type 100 at planet 10, with the real free store. Ships from 21 on are in it.
struct StoreFixture {
    gc::GalacticSession session;
    Owner owner;
    eawr::platform::ThreadWorkerAdapter& executor;
    std::vector<ga::FreestoreFacts> ships;
    std::uint64_t frame{};
    static gc::GalacticSetup configured(unsigned ships, bool second_target) {
        auto out = setup(); out.fleets = {{30, 1, 10, {}}};
        for (unsigned index = 0; index < ships; ++index) out.fleets.front().members.push_back({21 + index, 100});
        out.players.push_back({2, 2, 0}); // a ship can change to this owner
        auto account = out.player_economy->players.front(); account.player = 2; out.player_economy->players.push_back(account);
        auto fiscal = out.fiscal->players.front(); fiscal.player = 2; out.fiscal->players.push_back(fiscal);
        auto producer = out.production->players.front(); producer.player = 2; out.production->players.push_back(producer);
        if (second_target) {
            out.planets.push_back({20, {f(3), f(4), {}}, 1}); out.fiscal->planets.push_back({20, {}});
            auto place = out.production->planets.front(); place.planet = 20; out.production->planets.push_back(std::move(place));
        }
        return out;
    }
    StoreFixture(eawr::platform::ThreadWorkerAdapter& workers, unsigned count, int wanted, bool free_store = true, bool second_target = false)
        : StoreFixture(workers, count, wanted, free_store, configured(count, second_target)) {}
    StoreFixture(eawr::platform::ThreadWorkerAdapter& workers, unsigned count, int wanted, bool free_store, gc::GalacticSetup galaxy,
        ai::AiData ai_data = selector_test::data())
        : session(must(gc::GalacticSession::create(galaxy))), owner(session, workers, false, std::move(ai_data)), executor(workers) {
        auto& plan = ai::EngineContractAccess::plan(*owner.engine); plan.allow_free_store = free_store;
        plan.taskforces.front().teams = {{wanted, wanted, 0, false, {100}}};
        owner.actions->bind_admission_gate([] { return false; });
        owner.actions->bind_freestore_validation([](const auto&) { return eawr::core::Result<void>::success(); });
        std::vector<eawr::sim::EntityId> offered;
        for (unsigned index = 0; index < count; ++index) {
            ga::FreestoreFacts ship; ship.object.id = 21 + index; ship.object.type = ship.current_type = 100;
            ship.object.owner = 1; ship.object.planet = 10; ship.object.kind = ga::FreestoreKind::unit;
            ship.parent = 30; ship.ai_usable = ship.qualified = true;
            must(store().update(ship)); offered.push_back(ship.object.id); ships.push_back(ship);
            owner.facts->freestore.push_back({ship.object.id, ai::real(index), false, 100, false});
        }
        must(store().initialize(1, offered));
    }
    ga::QualifiedFreestore& store() { return owner.actions->qualified_freestore(); }
    ai::PlayerAi& player() { return ai::EngineContractAccess::player(*owner.engine); }
    const std::vector<ai::BuildTask>& tasks() { return player().tasks; }
    void lose(eawr::sim::EntityId object) {
        store().lost(object); std::erase_if(owner.facts->freestore, [&](const auto& row) { return row.object == object; });
    }
    void under_way(bool moving) { ships.front().enroute = moving; must(store().update(ships.front())); }
    void produce(const ai::Plan& plan, std::uint64_t sequence) {
        auth::ServiceReport report; auth::ScriptCommand command; command.issuer = plan.instance; command.sequence = sequence; command.verb = ai::verb_ai;
        command.arguments = {auth::Value::text("produce"), auth::Value{auth::Handle{ai::handle_taskforce, plan.taskforces.front()}}};
        report.commands.push_back(std::move(command)); must(owner.engine->after_service(report));
    }
    void barrier() {
        const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
        must(owner.engine->begin_galactic_barrier(*owner.world, ga::Clocks{frame, 0}, owner.scripts, owner.sequence, selected, &executor));
    }
    void reload() {
        ai::GoalStateContributor codec(owner.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
        const auto saved = must(codec.capture()); const auto native = must(owner.actions->capture());
        must(codec.restore(saved)); owner.engine->set_galactic_funding(owner.funding); must(owner.actions->restore(native));
        expect(must(codec.capture()).components == saved.components, "WGA-341 a request loads as it was saved");
        barrier();
    }
    // Switches the planet queues on (WGA-521..524). No producer is known to the estimate from here on, so only a queue finds a planet.
    void planet_queues() {
        owner.facts->producers.clear();
        owner.engine->set_galactic_build_sites([](auto, auto, auto, bool, auto, auto planets) {
            ai::GalacticBuildSites out;
            for (const auto planet : planets) if (planet == 10) {
                ai::GalacticBuildSite site; site.planet = planet; site.build_seconds = site.level_factor = ai::real(1); site.price = f(100);
                out.sites.push_back(site);
            }
            return eawr::core::Result<ai::GalacticBuildSites>::success(std::move(out));
        });
    }
    void service_at(std::uint64_t now) { frame = now; barrier(); service(); }
    void service() { must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence)); }
    bool open(std::size_t index) {
        const auto& task = tasks().at(index); const auto* block = owner.engine->block(task.block);
        return block && !block->finished && !task.finished && !task.failed && !task.object;
    }
    bool waits(std::size_t index) { return open(index) && tasks()[index].source == 0 && !tasks()[index].completion; }
    bool buys(std::size_t index) { return open(index) && tasks()[index].source == 2 && tasks()[index].completion && tasks()[index].associated_producer == 10; }
    std::string trace() {
        std::string out;
        for (const auto& task : tasks()) out += std::to_string(task.source) + ":" + std::to_string(task.object) + ":" + std::to_string(task.completion) + ":"
            + std::to_string(task.finished) + std::to_string(task.failed) + ":" + std::to_string(task.pool_token) + ";";
        return out + session.state_sha256() + must(owner.actions->state_hash());
    }
};
enum class Room { stock, capped, waiting, placed, ground, orbital, elsewhere, rebid, spare, free_full, free_uncapped, free_spare, free_under_way };
std::string purchase_room_contract(eawr::platform::ThreadWorkerAdapter& executor, Room kind, bool reload) {
    using Access = ai::EngineContractAccess;
    const bool over = kind == Room::stock || kind == Room::capped;
    const bool existing = kind == Room::free_under_way || kind == Room::free_full || kind == Room::free_uncapped || kind == Room::free_spare;
    const bool single = existing || over || kind == Room::spare;
    const bool global = kind == Room::elsewhere || kind == Room::rebid;
    const bool structure = kind == Room::ground || kind == Room::orbital || global || kind == Room::spare;
    auto galaxy = StoreFixture::configured(1, true);
    auto& owner = galaxy.production->players.front();
    // WGEP-50 rounds a quarter down at admission. Two orders fit the queue, but only one finished unit fits.
    const auto cost = kind == Room::placed ? Fixed::from_raw(Fixed::scale / 4) : f(1);
    owner.population_capacity = cost;
    owner.population_used = over ? f(2) : existing && kind != Room::free_spare ? cost : Fixed{};
    owner.uses_population_cap = kind != Room::stock && kind != Room::free_uncapped;
    for (auto& site : galaxy.production->planets) {
        auto& offer = site.offers.mutable_rows().front();
        if (structure) {
            offer.kind = gc::ProductionKind::structure;
            if (kind == Room::orbital) offer.domain = gc::ProductionDomain::space;
            site.space_level = site.maximum_space_level = 1;
            site.space_slots = site.ground_slots = kind == Room::spare ? 2 : 1;
        } else offer.population = cost;
    }
    auto ai_data = selector_test::data();
    if (global) ai_data.goals.at("GOAL").application = {"GLOBAL"};
    StoreFixture fixture(executor, 1, single ? 1 : 2, existing, std::move(galaxy), std::move(ai_data));
    auto& harness = fixture.owner;
    harness.listen(); fixture.barrier();
    must(harness.engine->allocate_galactic_goal(1, 0, global ? 0 : harness.engine->target_of_object(10)->id));
    const auto* plan = Access::reserve_and_attach(*harness.engine, harness.scripts, harness.sequence);
    expect(plan, "WGA-161 the plan reserves its purchases"); if (!plan) return {};
    fixture.produce(*plan, 17);
    if (structure) {
        harness.engine->set_galactic_build_sites([&](auto, auto target, auto, bool, auto, auto asked) {
            ai::GalacticBuildSites sites;
            sites.forced = target != 0;
            sites.channel = kind == Room::orbital ? gc::ProductionDomain::space : gc::ProductionDomain::ground;
            const auto snapshot = fixture.session.snapshot();
            for (const auto& planet : snapshot->production()->planets) {
                if ((target && planet.planet != target) || !std::binary_search(asked.begin(), asked.end(), planet.planet)
                    || !planet.objects.empty() || !planet.queues[static_cast<std::size_t>(sites.channel)].empty()) continue;
                ai::GalacticBuildSite site; site.planet = planet.planet; site.price = f(100); site.level_factor = ai::real(1);
                // A zero estimate keeps the second bid at 10 while the first starts. The actual build still takes a second.
                site.build_seconds = ai::real(kind == Room::rebid && planet.planet == 10 ? 0 : 1);
                sites.sites.push_back(site);
            }
            return eawr::core::Result<ai::GalacticBuildSites>::success(std::move(sites));
        });
    } else if (kind != Room::placed) fixture.planet_queues();
    const auto told = [&] {
        std::string out;
        for (const auto& event : Access::events(*harness.engine)) {
            if (event.name == "Main_Production_Failed" && event.arguments.size() == 2)
                out += std::to_string(std::get<auth::Handle>(event.arguments.back().data).id) + ";";
            if (event.name == "Main_No_Units_Remaining") out += "empty;";
        }
        return out;
    };
    const auto check_result = [&] {
        const auto& block = Access::retained_block(*harness.engine, fixture.tasks().front().block);
        if (global) {
            expect(!block.finished && Access::force(*harness.engine).has_types(),
                "a refused structure still waits for the purchase at the other planet");
        } else {
            expect(block.finished && block.result && !Access::force(*harness.engine).has_types(),
                "a room failure exhausts the types but the completed production block returns true");
        }
    };
    if (kind == Room::free_under_way) fixture.under_way(true);
    if (existing && reload) fixture.reload();
    fixture.service_at(0);
    if (existing) {
        if (reload) fixture.reload();
        const auto& task = fixture.tasks().at(0);
        const auto& block = Access::retained_block(*harness.engine, task.block);
        const bool full = kind == Room::free_full || kind == Room::free_under_way;
        if (kind == Room::free_under_way)
            expect(!fixture.store().reservations(1)->contains(21) && !task.object,
                "a full cap releases the ship at the first service while it is still under way");
        expect(task.source == 0 && task.finished && task.failed == full && block.finished && block.result
            && fixture.store().contains(1, 21) == full && fixture.player().assigned.contains(21) != full
            && told() == (full ? "100;empty;" : ""), "only a capped plan without room gives the existing ship back");
        return fixture.trace() + told();
    }
    if (kind == Room::capped) {
        if (reload) fixture.reload();
        check_result();
        expect(fixture.tasks().at(0).failed && told() == "100;empty;", "a capped AI over capacity fails before the first queue turn");
        fixture.service();
        expect(told() == "100;empty;", "an over-capacity failure is told once");
        return fixture.trace() + told();
    }
    fixture.service_at(30);
    if (reload) fixture.reload();
    fixture.service_at(60);
    expect(fixture.buys(0) && told().empty(), "a stock AI over capacity or a purchase with room starts normally");
    if (reload) fixture.reload();
    fixture.service_at(63);
    if (global) expect(fixture.tasks().at(1).request_planet == (kind == Room::rebid ? 10U : 20U),
        "the second structure has a bid before the first fills its planet");
    expect(fixture.buys(0) && (single || (fixture.open(1) && fixture.buys(1) == (kind == Room::placed))) && told().empty(),
        "WGA-161 both purchases survive with room for one, even when both are placed");
    std::string trace = fixture.trace();
    for (unsigned frame = 0; frame < 35; ++frame) (void)must(fixture.session.step(executor));
    const auto& first = fixture.tasks().at(0);
    const auto& result = harness.actions->purchases().at(first.completion);
    expect(result.completed && result.object && !first.finished && told().empty(), "the world finishes before the plan hears");
    if (!structure) {
        auto actor = fixture.ships.front(); actor.object.id = result.object;
        must(fixture.store().update(actor)); // publish the newly built unit's facts before the next task update
    }
    fixture.service_at(66);
    const auto& objects = fixture.session.snapshot()->production()->planets.front().objects;
    expect(result.completed && !result.failed && objects.size() == 1 && objects.front().id == result.object,
        "the late check keeps the new unit or structure");
    if (single) {
        expect(first.finished && !first.failed && first.object == result.object && told().empty(),
            "a structure with a spare slot and a stock AI over capacity finish normally");
        return trace + fixture.trace();
    }
    expect(first.finished && first.failed && !first.joined && !first.object && !fixture.player().assigned.contains(result.object)
        && (structure || fixture.store().contains(1, result.object)), "a late failure leaves a unit free and outside the force");
    const auto& other = fixture.tasks().at(1);
    if (structure) {
        expect(fixture.open(1) && told() == "100;", "only the placed structure fails before the queue's turn");
        fixture.service_at(96);
        if (kind == Room::rebid) {
            expect(fixture.open(1) && other.request_planet == 10 && other.request_until && told() == "100;",
                "the full planet holds the named request until its next turn");
            fixture.service_at(126);
            expect(fixture.open(1) && other.request_planet == 20 && !other.request_until && told() == "100;",
                "the request returns to the list and the other planet bids");
            fixture.service_at(156);
        }
    }
    expect(told() == (global ? "100;" : "100;100;empty;"),
        "each failure tells its type once and only an empty force receives the final signal");
    expect(global ? fixture.open(1) && other.completion && other.associated_producer == 20
                  : other.failed && other.finished && !other.request_planet && !other.request_until,
        "population blocks a peer immediately, while only a required full planet fails a waiting structure on its turn");
    if (kind == Room::placed) expect(harness.actions->purchases().at(other.completion).failed
        && fixture.session.snapshot()->production()->planets.front().queues.front().empty(), "the producer cancels the placed peer");
    const auto events = told();
    if (reload) fixture.reload();
    check_result();
    fixture.service();
    expect(events == told(), "a second update never repeats the failure");
    return trace + fixture.trace() + events;
}
// WGA-164/341: a reserved ship leaves the player after the request was registered and comes back, without the reservation. By two
// changes of owner (0), or by Prevent_AI_Usage on and off (1). With `two`, the plan holds a second ship, which stays. `reloads`: a bit
// for each point of a save and load.
std::string returned_ship_contract(eawr::platform::ThreadWorkerAdapter& executor, unsigned way, bool two, unsigned reloads) {
    StoreFixture fixture(executor, two ? 2 : 1, two ? 2 : 1);
    must(fixture.owner.engine->allocate_galactic_goal(1, 0, fixture.owner.engine->target_of_object(10)->id));
    const auto* plan = ai::EngineContractAccess::reserve_and_attach(*fixture.owner.engine, fixture.owner.scripts, fixture.owner.sequence);
    expect(plan, "the plan reserves its ships"); if (!plan) return {};
    fixture.produce(*plan, 17);
    if (reloads & 1U) fixture.reload();
    auto& store = fixture.store();
    if (way == 0) { auto away = fixture.ships.front(); away.object.owner = 2; must(store.owner_changed(away, false)); }
    else must(store.prevent_ai_usage(1, 21, true));
    expect(!store.contains(1, 21), "the ship has left the free store");
    if (reloads & 2U) fixture.reload();
    if (!two) { fixture.service(); expect(fixture.tasks().size() == 1 && fixture.waits(0), "WGA-341 the request waits while its ship is lost"); }
    if (way == 0) must(store.owner_changed(fixture.ships.front(), true));
    else must(store.prevent_ai_usage(1, 21, false));
    expect(store.contains(1, 21) && !store.reservations(1)->contains(21), "the ship is back in the free store without its reservation");
    if (reloads & 4U) fixture.reload();
    std::string trace;
    for (unsigned index = 0; index < 3; ++index) { fixture.service(); trace += fixture.trace(); }
    if (two) expect(fixture.tasks().size() == 2 && fixture.tasks()[0].object == 22 && fixture.tasks()[0].finished && !fixture.tasks()[0].failed && fixture.waits(1),
        "WGA-164 the ship that came back does not hide the one that the plan still holds");
    else expect(fixture.waits(0), "WGA-164/341 the ship that came back refuses the request, which goes on waiting");
    expect(store.contains(1, 21) && fixture.owner.actions->purchases().empty(), "nobody gets the ship that came back, and nothing is bought");
    return trace;
}
// WGA-164/341: a reserved ship is lost before the request is registered, and the free store holds one more ship, which nobody reserved.
// The request counts only that one. It refuses, so the count is zero and the plan buys. `queued` switches the planet queues on;
// `reloads` holds a bit for each point of a save and load.
std::string refused_after_loss_contract(eawr::platform::ThreadWorkerAdapter& executor, bool queued, unsigned reloads) {
    StoreFixture fixture(executor, 2, 1);
    auto& owner = fixture.owner;
    const auto identity = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
    const auto* plan = ai::EngineContractAccess::reserve_and_attach(*owner.engine, owner.scripts, owner.sequence);
    expect(plan, "the plan reserves one of the two ships"); if (!plan) return {};
    const auto buyer = *plan; // a load replaces the engine's own
    const auto held = *fixture.store().reservations(1);
    expect(held.size() == 1, "the other ship is free"); if (held.size() != 1) return {};
    const auto reserved = held.begin()->first, other = reserved == 21 ? eawr::sim::EntityId{22} : eawr::sim::EntityId{21};
    fixture.lose(reserved);
    if (reloads & 1U) fixture.reload();
    fixture.produce(buyer, 17);
    expect(fixture.tasks().size() == 1 && fixture.waits(0), "WGA-341 the request counts the ship that is there"); if (fixture.tasks().size() != 1) return {};
    if (queued) fixture.planet_queues();
    if (reloads & 2U) fixture.reload();
    std::string trace;
    const std::uint64_t last = queued ? 120 : 6;
    for (std::uint64_t frame = 0; frame <= last; frame += 3) {
        fixture.service_at(frame); trace += fixture.trace();
        const auto money = owner.funding->ledger(1)->goals.at(identity->goal);
        expect(fixture.open(0) && fixture.tasks()[0].source == 2 && money.cost == f(100) && money.unallocated == f(-100),
            "WGA-164/341/345 the other ship refuses, so the request buys at its own price and does not wait for the lost one");
        if (frame == 0 && (reloads & 4U)) fixture.reload();
    }
    expect(fixture.buys(0) && owner.actions->purchases().size() == 1 && fixture.store().contains(1, other), "one ship is ordered, and the free one stays free");
    return trace;
}
// WGA-99/351: a plan with free creation calls Produce_Force twice in one script turn. What each requested type makes comes from a
// stand-in for the galaxy. Ship: a ship. Whole: a ship and a base, which is raised but hands back no object, so it fails like
// a type that makes nothing. Base: the base alone. Some: Whole between two types that make nothing. None: only those two. Hero: a team that asks for one hero three
// times and gets it once (WGA-63). Nowhere: the plan has no place, so the galaxy is not asked. `queued` switches the planet queues on;
// `reloads` holds a bit for each point of a save and load.
enum class Creation { ship, whole, base, some, none, hero, nowhere };
std::string free_creation_contract(eawr::platform::ThreadWorkerAdapter& executor, Creation kind, bool queued, unsigned reloads) {
    using Access = ai::EngineContractAccess;
    using Answer = eawr::core::Result<auth::ValueList>;
    struct Galaxy final : auth::ImmediateEffectState {
        Creation kind; explicit Galaxy(Creation value) : kind(value) {}
        std::unique_ptr<auth::ImmediateEffectState> clone() const override { return std::make_unique<Galaxy>(*this); }
        Answer apply(std::string_view action, const auth::ValueList&) override {
            if (action != "galactic.magic_force" || kind == Creation::nowhere) {
                eawr::core::Diagnostic error; error.code = "EAWR-TEST-0001"; error.message = "the galaxy is asked for nothing else";
                return Answer::failure(std::move(error));
            }
            const auto type = [](std::uint64_t id) { return auth::Value{auth::Handle{foc::handle_type, id}}; };
            const auth::Value ship{auth::Handle{foc::handle_game_object, 21}};
            const bool blanks = kind == Creation::some || kind == Creation::none, base = kind == Creation::whole || kind == Creation::base || kind == Creation::some;
            auth::ValueList actors, rows;
            if (blanks) rows.push_back(auth::Value{auth::ValueList{type(100)}});
            if (kind == Creation::ship || kind == Creation::whole || kind == Creation::some) {
                actors.push_back(ship);
                rows.push_back(auth::Value{auth::ValueList{type(101), ship}});
            }
            if (kind == Creation::hero) {
                actors.push_back(ship);
                rows = {auth::Value{auth::ValueList{type(101), ship}}, auth::Value{auth::ValueList{type(101)}}, auth::Value{auth::ValueList{type(101)}}};
            }
            if (base) rows.push_back(auth::Value{auth::ValueList{type(102)}});
            if (blanks) rows.push_back(auth::Value{auth::ValueList{type(103)}});
            return Answer::success({auth::Value{std::move(actors)}, auth::Value{std::move(rows)}});
        }
        Answer query(std::string_view, const auth::ValueList&) const override { return Answer::success({}); }
    };
    struct Host final : auth::ImmediateEffectHost {
        Creation kind; explicit Host(Creation value) : kind(value) {}
        eawr::core::Result<std::unique_ptr<auth::ImmediateEffectState>> capture() const override {
            return eawr::core::Result<std::unique_ptr<auth::ImmediateEffectState>>::success(std::make_unique<Galaxy>(kind));
        }
        eawr::core::Result<void> publish(std::unique_ptr<auth::ImmediateEffectState>) override { return eawr::core::Result<void>::success(); }
    };
    StoreFixture fixture(executor, 1, 1, false);
    auto& owner = fixture.owner; auto& engine = *owner.engine;
    auth::ModuleManifest modules;
    must(modules.add("fixture.lua", "function Base_Definitions() end\nfunction Main_Thread() end\n"
        "function Main_Production_Failed(tf, type) end\nfunction Default_No_Units_Remaining(tf) end\n"
        "function Create(tf) first = tf.Produce_Force() assert(first.IsFinished() and first.Result())\n"
        "second = tf.Produce_Force() assert(second.IsFinished() and second.Result()) end\n"));
    owner.scripts = must(auth::ScriptScheduler::create({}, std::move(modules)));
    std::vector<eawr::core::Diagnostic> errors;
    foc::detail::register_plan_bindings(owner.scripts, owner.host, errors);
    expect(errors.empty(), "the plan functions register");
    must(owner.scripts.set_immediate_effect_host(std::make_shared<Host>(kind), 1));
    fixture.barrier();
    must(engine.allocate_galactic_goal(1, 0, engine.target_of_object(10)->id));
    const auto* plan = Access::reserve_and_attach(engine, owner.scripts, owner.sequence);
    expect(plan, "the plan starts"); if (!plan) return {};
    const std::vector<std::uint64_t> types = kind == Creation::ship ? std::vector<std::uint64_t>{101} : kind == Creation::whole ? std::vector<std::uint64_t>{101, 102}
        : kind == Creation::base ? std::vector<std::uint64_t>{102}
        : kind == Creation::some ? std::vector<std::uint64_t>{100, 101, 102, 103}
        : kind == Creation::hero ? std::vector<std::uint64_t>{101, 101, 101}
        : kind == Creation::none ? std::vector<std::uint64_t>{100, 103} : std::vector<std::uint64_t>{100};
    // The creation provider returns one row per requested type. Keep the order
    // and its retained type list consistent with those rows.
    auto& request = Access::force(engine);
    request.types = types;
    request.sources.assign(types.size(), 2);
    request.producers.assign(types.size(), 0);
    request.pool_tokens.assign(types.size(), 0);
    Access::plan(engine).magic = true;
    if (kind == Creation::nowhere) Access::player(engine).running.at(plan->id).target_object = 0;
    const auto instance = plan->instance; const auto force = plan->taskforces.front();
    if (queued) fixture.planet_queues();
    auth::ScriptEvent event; event.key = {owner.scripts.completed_tick() + 1, auth::first_simulation_producer, instance, 0};
    event.target = instance; event.kind = auth::ScriptEvent::Kind::call; event.name = "Create";
    event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, force}}};
    must(owner.scripts.submit_event(std::move(event)));
    auto report = must(owner.scripts.service(executor));
    expect(report.diagnostics.empty(), "a creation that makes nothing is no script error");
    must(engine.after_service(report));
    if (reloads & 1U) fixture.reload();
    const auto told = [&] {
        std::string out;
        for (const auto& row : Access::events(engine)) if (row.target == instance && row.arguments.size() > 0) { // the plan's start has none
            out += row.name;
            if (row.arguments.size() > 1) out += "=" + std::to_string(std::get<auth::Handle>(row.arguments[1].data).id);
            out += ";";
        }
        return out;
    };
    const std::string expected = kind == Creation::ship ? ""
        : kind == Creation::whole ? "Main_Production_Failed=102;"
        : kind == Creation::base ? "Main_Production_Failed=102;Default_No_Units_Remaining;"
        : kind == Creation::some ? "Main_Production_Failed=100;Main_Production_Failed=102;Main_Production_Failed=103;"
        : kind == Creation::none ? "Main_Production_Failed=100;Main_Production_Failed=103;Default_No_Units_Remaining;"
        // Of three equal entries the first refusal removes the first and third, the next removes the second.
        : kind == Creation::hero ? "Main_Production_Failed=101;Main_Production_Failed=101;Default_No_Units_Remaining;"
        : "Main_Production_Failed=100;Default_No_Units_Remaining;";
    std::string trace;
    for (unsigned index = 0; index < 3; ++index) {
        fixture.service_at(3 * (index + 1)); trace += fixture.trace() + told();
        expect(told() == expected, "WGA-99/351 each type without an object tells the TaskForce once, and only the last of all ends it: " + told());
        const auto& tasks = fixture.tasks();
        expect(tasks.size() == 2 * types.size(), "each call has a task for each requested type");
        if (tasks.size() != 2 * types.size()) return {};
        for (std::size_t at = 0; at < tasks.size(); ++at) {
            const auto type = types[at % types.size()]; const auto& task = tasks[at];
            const bool made = type == 101 && (kind != Creation::hero || at % types.size() == 0);
            expect(task.type == type && task.finished && task.failed == !made && task.object == (made ? 21U : 0U) && task.joined == made,
                "WGA-99 a type without an object fails, a base too, and the ship keeps its own type");
        }
        for (const auto id : {tasks.front().block, tasks.back().block}) {
            const auto& block = Access::retained_block(engine, id);
            expect(block.finished && block.result, "WGA-351 the finished creation block returns true even without an object");
        }
        expect(tasks.front().block != tasks.back().block, "each call has its own block");
        expect(Access::force(engine).units.size() == (kind == Creation::ship || kind == Creation::whole || kind == Creation::some || kind == Creation::hero ? 1U : 0U), "the TaskForce has what was made");
        if (index == 0 && (reloads & 2U)) fixture.reload();
    }
    // The list was consumed. Ask again through both command paths, with no synthetic failed task.
    for (bool magic : {true, false}) {
        Access::plan(engine).magic = magic;
        auth::ServiceReport empty;
        auth::ScriptCommand command;
        command.issuer = instance; command.verb = ai::verb_ai;
        command.sequence = (fixture.tasks().back().block & 0xffffffffU) + (magic ? 1U : 2U);
        command.arguments = {auth::Value::text(magic ? "native_magic" : "produce"), auth::Value{auth::Handle{ai::handle_taskforce, force}}};
        if (magic) command.arguments.push_back(auth::Value{auth::ValueList{}});
        empty.commands.push_back(command);
        must(engine.after_service(empty));
        // The last (paid) probe changes the plan definition after the save configuration was cached.
        if (magic && reloads) fixture.reload();
        const auto& block = Access::retained_block(engine, ai::block_id(instance, command.sequence));
        expect(block.finished && block.result && fixture.tasks().size() == 2 * types.size() && told() == expected,
            "empty paid and free requests finish immediately without tasks or notices");
    }
    return trace;
}
// WGA-341/345: a planned purchase counts the ships of its type in the free store before it buys.
// Pair: the plan has ship 21 and buys a second one. No_store: a plan without the free store buys one. Rivals: one plan holds 21 and
// another plan of the player buys one. Poor: a pair whose goal has its money at the registration, but not when the count reaches
// zero. Rich: the other way round. `lost`: 21 goes after the registration, before a request got it. `queued` switches the planet
// queues on: they place the order in a later turn, and all else is the same.
enum class Purchase { pair, no_store, rivals, poor, rich };
std::string counted_purchase_contract(eawr::platform::ThreadWorkerAdapter& executor, Purchase kind, bool lost, unsigned reloads, bool queued = false) {
    using Access = ai::EngineContractAccess;
    const bool no_store = kind == Purchase::no_store, rivals = kind == Purchase::rivals;
    StoreFixture fixture(executor, 1, no_store || rivals ? 1 : 2, !no_store, rivals);
    auto& owner = fixture.owner;
    const auto identity = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
    const auto* plan = Access::reserve_and_attach(*owner.engine, owner.scripts, owner.sequence);
    expect(plan, "the plan takes its roster"); if (!plan) return {};
    const auto ledger = [&](std::uint64_t goal) { return owner.funding->ledger(1)->goals.at(goal); };
    const auto money = [&](std::int64_t amount) {
        auto state = owner.funding->state(); auto& category = state.at(1).categories.at(1);
        category.cash = f(amount); category.available_cash = {}; state.at(1).goals.at(identity->goal).capital = f(amount);
        must(owner.funding->restore(std::move(state)));
    };
    if (kind == Purchase::rich) money(0);
    const auto first = *plan;
    std::uint64_t buyer = identity->goal;
    expect(rivals || (ledger(buyer).cost == f(100) && ledger(buyer).unallocated == f(0)), "the proposal pays for the ship that the plan buys");
    if (rivals) {
        const auto outcome = Access::waiting_goal_maintenance(*owner.engine, false, ai::real(100));
        expect(outcome.waiting_kept, "a second goal is taken up"); if (!outcome.waiting_kept) return {};
        const auto* second = Access::attach_newest(*owner.engine, owner.scripts, owner.sequence);
        expect(second, "the second goal gets its plan"); if (!second) return {};
        buyer = second->goal;
        expect(ledger(buyer).cost == f(100), "the second plan buys, because the first one holds the ship");
        const auto other = *second;
        fixture.produce(first, 17); fixture.produce(other, 18);
    } else fixture.produce(first, 17);
    const std::size_t purchase = no_store ? 0 : 1;
    expect(fixture.tasks().size() == purchase + 1, "each ship has its own request");
    if (fixture.tasks().size() != purchase + 1) return {};
    if (no_store) expect(fixture.tasks()[0].source == 2 && ledger(buyer).cost == f(100), "WGA-342 a plan without the free store counts no ship");
    else expect(fixture.waits(0) && fixture.waits(1) && ledger(buyer).cost == f(0) && ledger(buyer).unallocated == f(100),
        "WGA-341/345 a planned purchase counts the ship that is there, and its price is not given out yet");
    if (queued) fixture.planet_queues();
    if (reloads & 1U) fixture.reload();
    if (kind == Purchase::poor) money(0);
    if (kind == Purchase::rich) money(100);
    if (lost) fixture.lose(21);
    if (reloads & 2U) fixture.reload();
    std::string trace;
    if (!queued) for (unsigned index = 0; index < 3; ++index) {
        fixture.service(); trace += fixture.trace();
        if (index == 0 && (reloads & 4U)) fixture.reload();
    } else {
        // The queue takes a turn every 31 frames: it names its planet in one and takes the order in the next.
        std::uint64_t ordered{};
        for (std::uint64_t frame = 0; frame <= 120; frame += 3) {
            fixture.service_at(frame); trace += fixture.trace();
            if (!ordered && !owner.actions->purchases().empty()) ordered = frame;
            const auto& task = fixture.tasks()[purchase];
            if (!ordered && (no_store || !lost)) expect(fixture.open(purchase) && task.source == 2 && ledger(buyer).cost == f(100)
                && ledger(buyer).unallocated == f(0) && ledger(buyer).marked == f(0),
                "WGA-341/521 the request buys from the first service on, and waits for a planet with its price given out once");
            if (frame == 45) expect(!ordered && task.request_planet == (lost && !no_store ? 0U : 10U),
                "WGA-521/523 the planet's queue bids for a request that buys and passes over one that still counts");
            if ((frame == 0 && (reloads & 4U)) || (frame == 45 && (reloads & 8U))) fixture.reload();
        }
        expect((ordered > 45) == (no_store || !lost), "WGA-521 the planet's queue places the order, and only for a request that buys");
    }
    const auto paid = ledger(buyer);
    if (lost && !no_store) expect(fixture.waits(0) && fixture.waits(1) && owner.actions->purchases().empty()
        && paid.cost == f(0) && paid.unallocated == f(100) && paid.marked == f(0),
        "WGA-341 both requests counted the ship that was lost: both wait, and no price is given out");
    else {
        expect(no_store || (fixture.tasks()[0].object == 21 && fixture.tasks()[0].finished && !fixture.tasks()[0].failed),
            "WGA-164 the plan that holds the ship gets it");
        expect(fixture.buys(purchase) && owner.actions->purchases().size() == 1 && paid.cost == f(100) && paid.unallocated == f(0) && paid.marked == f(100),
            "WGA-341/345 the other request buys at a count of zero, and takes one price");
    }
    trace += std::to_string(paid.cost.raw()) + "," + std::to_string(paid.unallocated.raw()) + ";";
    if ((kind == Purchase::poor || kind == Purchase::rich) && !lost && !owner.actions->purchases().empty()) {
        const auto build = owner.actions->purchases().begin()->first;
        const auto run = [&] { for (unsigned frame = 0; frame < 35; ++frame) (void)must(fixture.session.step(executor)); };
        run();
        expect(owner.actions->purchases().at(build).completed == (kind == Purchase::rich) && !owner.actions->purchases().at(build).failed,
            "WGA-157/345 the money that the goal has when the order is placed decides, not the money at the registration");
        if (kind == Purchase::poor) {
            money(100); run();
            expect(owner.actions->purchases().at(build).completed && owner.actions->purchases().size() == 1, "the order goes on once its goal has money, without a second one");
        }
        trace += fixture.trace();
    }
    return trace;
}
// WGA-341/521: two plans each buy one ship of type 100, and the only planet is busy. The first plan also holds ship 21, which is in
// transit: its purchase counts that ship and buys only after the other request of the plan got it. The purchase of the second plan is
// registered later, but it buys from the first service on. Both wait for the planet when it is free, and the turn follows the
// registration. `reloads`: a bit for each point of a save and load.
std::string registration_order_contract(eawr::platform::ThreadWorkerAdapter& executor, unsigned reloads) {
    using Access = ai::EngineContractAccess;
    StoreFixture fixture(executor, 1, 2, true, true);
    auto& owner = fixture.owner;
    const auto edit = [&](auto&& change) { auto state = owner.funding->state(); change(state.at(1)); must(owner.funding->restore(std::move(state))); };
    const auto identity = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
    const auto* plan = Access::reserve_and_attach(*owner.engine, owner.scripts, owner.sequence);
    expect(plan, "the first plan takes its roster"); if (!plan) return {};
    const auto first = *plan;
    edit([&](auto& ledger) {
        auto& category = ledger.categories.at(1); category.cash = f(400);
        category.available_cash = must(eawr::sim::math::subtract(f(400), ledger.goals.at(identity->goal).capital));
    });
    auto& teams = Access::plan(*owner.engine).taskforces.front().teams; const auto two_ships = teams;
    teams = {{1, 1, 0, false, {100}}};
    const auto outcome = Access::waiting_goal_maintenance(*owner.engine, false, ai::real(100));
    expect(outcome.waiting_kept, "a second goal is taken up"); if (!outcome.waiting_kept) return {};
    plan = Access::attach_newest(*owner.engine, owner.scripts, owner.sequence);
    expect(plan, "the second goal gets its plan"); if (!plan) return {};
    const auto second = *plan;
    teams = two_ships;
    fixture.produce(first, 17); fixture.produce(second, 18);
    expect(fixture.tasks().size() == 3 && fixture.waits(0) && fixture.waits(1) && fixture.waits(2), "WGA-341 both purchases count the ship of the first plan");
    if (fixture.tasks().size() != 3) return {};
    expect(fixture.tasks()[0].request_order && fixture.tasks()[0].request_order < fixture.tasks()[1].request_order
        && fixture.tasks()[1].request_order < fixture.tasks()[2].request_order, "WGA-521 a request has its place from its registration on");
    // Another build of the first plan keeps the planet busy. Its price stays booked on that goal, which has cost and money for it as
    // well, so both goals can still pay for their own purchases.
    ga::ActionRequest build; build.kind = ga::ActionKind::produce; build.player = 1; build.plan = first.id; build.type = 100; build.target = 10;
    const auto busy = must(owner.actions->admit(build));
    expect(busy.admitted && busy.request, "the planet takes another build");
    edit([&](auto& ledger) {
        auto& category = ledger.categories.at(1); category.cash = f(300); category.available_cash = {};
        auto& busy_goal = ledger.goals.at(first.goal); busy_goal.capital = f(200);
        busy_goal.cost = must(eawr::sim::math::add(busy_goal.cost, f(100)));
        ledger.goals.at(second.goal).capital = f(100);
    });
    fixture.planet_queues();
    fixture.under_way(true);
    if (reloads & 1U) fixture.reload();
    std::string trace;
    for (std::uint64_t frame = 0; frame <= 120; frame += 3) {
        if (frame == 30) fixture.under_way(false);
        if (frame == 60) must(owner.actions->finish_task(busy.request, false)); // the planet is free
        fixture.service_at(frame); trace += fixture.trace();
        const auto& tasks = fixture.tasks();
        if (frame < 30) expect(fixture.waits(0) && fixture.waits(1) && fixture.open(2) && tasks[2].source == 2 && !tasks[2].completion,
            "WGA-341 the later purchase buys first, while the earlier one still counts the ship");
        if (frame == 30) expect(tasks[0].object == 21 && fixture.open(1) && tasks[1].source == 2, "WGA-341 the earlier purchase buys once the ship is given out");
        if (frame < 60) expect(!tasks[1].completion && !tasks[2].completion && !tasks[1].request_planet && !tasks[2].request_planet,
            "WGA-523 a busy planet does not bid for a request that its goal can pay");
        if (frame == 90) expect(!tasks[1].completion && !tasks[2].completion && tasks[1].request_planet == 10 && tasks[2].request_planet == 10,
            "WGA-523 the free planet bids for both");
        if ((frame == 15 && (reloads & 2U)) || (frame == 45 && (reloads & 4U)) || (frame == 90 && (reloads & 8U))) fixture.reload();
    }
    expect(fixture.buys(1) && fixture.open(2) && !fixture.tasks()[2].completion && owner.actions->purchases().size() == 2,
        "WGA-341/521 the turn follows the registration, not the moment at which a count reached zero");
    return trace;
}
// WGA-164/307: a plan holds ship 21, and the filter that chooses ships for a new plan leaves it out by now: its route to the stage is
// blocked, its planet is one that the AI may not use, or the AI does not see it yet. The plan gets it all the same, in the last case
// once it is seen, and buys nothing for it. With `pair` the plan also buys one ship, and only that one. `queued` switches the planet
// queues on. `reloads`: a bit for each point of a save and load.
enum class Hidden { route, planet, view };
std::string hidden_ship_contract(eawr::platform::ThreadWorkerAdapter& executor, Hidden kind, bool pair, bool queued, unsigned reloads) {
    using Access = ai::EngineContractAccess;
    StoreFixture fixture(executor, 1, pair ? 2 : 1, true, true);
    auto& owner = fixture.owner; auto& engine = *owner.engine;
    ai::GalacticConnectivity paths; paths.revision = 1; paths.execution_available = true;
    paths.execution_routes = {{1, 10, 20, false, ai::real(7), ai::real(kind == Hidden::route ? 1 : 0), {}}};
    paths.goal_reach.push_back({1, 20, "ANY", {20}});
    must(owner.world->bind(fixture.session.snapshot(), paths, executor, 0, fixture.session.next_entity_id()));
    fixture.barrier();
    must(engine.allocate_galactic_goal(1, 0, engine.target_of_object(20)->id));
    const auto* plan = Access::reserve_and_attach(engine, owner.scripts, owner.sequence);
    expect(plan, "the plan reserves its ship"); if (!plan) return {};
    fixture.produce(*plan, 17);
    expect(fixture.tasks().size() == (pair ? 2U : 1U) && fixture.waits(0) && (!pair || fixture.waits(1)), "WGA-341 the requests count the reserved ship");
    if (fixture.tasks().size() != (pair ? 2U : 1U)) return {};
    // From here on the free store is read through the real filter of the selection.
    auto catalog = std::make_shared<ai::galactic_goals::MaterializedPlanCatalog>();
    catalog->constraints["FIXTURE"].forces = {{false, false, true, false, {}}};
    engine.set_galactic_stage_catalog(catalog);
    engine.set_galactic_stage_garrison([](auto, const auto&, auto) { return eawr::core::Result<bool>::success(false); });
    engine.set_galactic_stage_combat_skip([](auto, const auto&, auto) { return eawr::core::Result<bool>::success(false); });
    engine.set_galactic_stage_usability([kind](auto, const auto&, auto) { return eawr::core::Result<bool>::success(kind != Hidden::planet); });
    const auto filtered = [&] {
        std::vector<ai::GalacticSelectionObject> out;
        const auto facts = engine.galactic_freestore_selection_batch(1, 20, engine.plans().front());
        for (const auto& ship : fixture.ships) if (fixture.store().contains(1, ship.object.id)) {
            const auto row = must(facts(ship.object.id));
            if (row.first != ai::galactic_goals::rejected_estimate()) out.push_back({ship.object.id, row.first, row.second, ship.object.type, false});
        }
        return out;
    };
    engine.set_galactic_freestore([&](auto, auto, const auto&) { return eawr::core::Result<std::vector<ai::GalacticSelectionObject>>::success(filtered()); });
    if (queued) fixture.planet_queues();
    if (reloads & 1U) fixture.reload();
    std::string trace;
    const std::uint64_t last = queued ? 120 : 12;
    for (std::uint64_t frame = 0; frame <= last; frame += 3) {
        fixture.frame = frame; fixture.barrier();
        const bool unseen = kind == Hidden::view && frame < 6;
        if (unseen) {
            auto view = std::make_shared<foc::detail::WorldView>(*owner.host->view);
            std::erase_if(view->units, [](const auto& unit) { return unit.id == 21; }); owner.host->view = view;
        }
        if (fixture.store().contains(1, 21)) expect(filtered().empty() == (kind != Hidden::view || unseen), "BTP-S02 the filter of the selection leaves the ship out");
        fixture.service(); trace += fixture.trace();
        const auto& tasks = fixture.tasks();
        if (unseen) expect(fixture.waits(0) && (!pair || fixture.waits(1)) && fixture.store().contains(1, 21) && owner.actions->purchases().empty(),
            "WGA-164/307 the request waits for a reserved ship that the AI does not see yet, and buys nothing");
        else expect(tasks[0].object == 21 && tasks[0].finished && !tasks[0].failed && tasks[0].source == 0 && !fixture.store().contains(1, 21)
            && owner.actions->purchases().size() <= (pair ? 1U : 0U),
            "WGA-164 the plan gets its reserved ship whatever the filter of the selection says, and buys no second one for it");
        if ((frame == 0 && (reloads & 2U)) || (frame == (queued ? 45U : 6U) && (reloads & 4U))) fixture.reload();
    }
    expect(owner.actions->purchases().size() == (pair ? 1U : 0U) && (!pair || fixture.buys(1)), "WGA-341 only the planned purchase buys");
    return trace;
}
// PL-25: a magic plan that names no unit (a cash drop) has a complete selection input for a goal without a target. WGA-63: one that
// names units and takes them from the player's own (MagicPlanStealing) still refuses, because that replacement does not exist.
void magic_plan_input_contracts() {
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto session = must(gc::GalacticSession::create(setup()));
    Owner owner(session, executor);
    ai::GalacticPerceptionSetup perception;
    perception.players = {{1, 1, "Empire", "Normal", false, true, false, 10}};
    perception.planets = {{10, "ALPHA", 1000, {}, {}, {}, {}, {}}};
    perception.types = owner.host->setup.content.types;
    auto world = std::make_shared<ai::GalacticWorld>(perception);
    ai::GalacticConnectivity connectivity; connectivity.goal_reach.push_back({1, 10, "ANY", {10}});
    auto published = session.snapshot();
    must(world->bind(published, connectivity, executor, 0, session.next_entity_id()));
    auto plan = definition(); plan.ignore_target = true; plan.magic = true; plan.allow_free_store = false;
    auto plans = std::make_shared<ai::galactic_goals::MaterializedPlanCatalog>();
    plans->constraints[plan.name].forces.resize(plan.taskforces.size());
    auto provider = ai::stock_selection_provider(indexed_selection_content(), plans, world, owner.engine, [&] { return published; });
    const auto units = must(provider(1, 0, data().goals.at("GOAL"), plan));
    expect(units->complete && units->missing_facts.empty(), "a magic plan that requests units has all its facts");
    plans->constraints[plan.name].magic_stealing = true;
    const auto stealing = must(provider(1, 0, data().goals.at("GOAL"), plan));
    expect(!stealing->complete && stealing->missing_facts.size() == 1, "WGA-63 a stealing plan that requests units names its missing replacement");
    for (auto& force : plan.taskforces) { force.teams.clear(); force.required = true; }
    const auto cash = must(provider(1, 0, data().goals.at("GOAL"), plan));
    expect(cash->complete && cash->reachable && cash->missing_facts.empty(), "PL-25 a magic plan without units has a complete selection input");
}
// WGA-60/253: what the type itself allows free creation to make. One plain type, and one change for each reason to leave it out.
void magic_type_contracts() {
    using Type = ai::GalacticSelectionContentType;
    const auto plain = [] {
        Type type; type.value.cost = ai::real(1); type.value.tech = 5; type.hyperspace_capable = true;
        type.original = std::make_shared<const eawr::units::GalacticType>();
        return type;
    };
    const auto changed = [&](auto&& change) { auto type = plain(); change(type); return ai::galactic_magic_type(type); };
    const auto original = [&](auto&& change) {
        auto type = plain(); auto source = std::make_shared<eawr::units::GalacticType>(); change(*source); type.original = source;
        return ai::galactic_magic_type(type);
    };
    expect(ai::galactic_magic_type(plain()), "WGA-60 free creation makes an ordinary type at tech 5 that costs 1");
    expect(!original([](auto& type) { type.squadron_member = true; }) && !original([](auto& type) { type.ground_company_member = true; })
        && !changed([](Type& type) { type.craft = true; }), "WGA-60 never a member of a squadron or a company");
    expect(!original([](auto& type) { type.category_mask = {"Capital", "Super"}; }), "WGA-60 Super alone excludes an unmarked type");
    expect(changed([](Type& type) { type.special_weapon = true; }), "WGA-60 the space weapon mark alone permits free creation");
    expect(!changed([](Type& type) { type.transport = true; })
        && !changed([](Type& type) { type.starbase = true; }) && !changed([](Type& type) { type.ground_base = true; }),
        "WGA-60 never a transport or a base");
    expect(!changed([](Type& type) { type.cinematic_only = true; }), "WGEP-18 never a type that is there for cutscenes only");
    expect(!changed([](Type& type) { type.value.tech = 6; }) && !changed([](Type& type) { type.value.cost = ai::Real{}; }), "WGA-60 never above tech 5 or without a price");
    expect(!changed([](Type& type) { type.required_planets = {"ALPHA"}; }) && !changed([](Type& type) { type.required_orbiting = {7}; }),
        "WGA-60 never a type that needs a planet or a unit in orbit");
    expect(!changed([](Type& type) { type.hyperspace_capable = false; })
        && changed([](Type& type) { type.hyperspace_capable = false; type.company = true; })
        && changed([](Type& type) { type.hyperspace_capable = false; type.value.structure = true; }),
        "WGA-60 only a ground company and a special structure may be without a hyperdrive");
    expect(changed([](Type& type) { type.named_hero = true; type.value.cost = ai::Real{}; })
        && !changed([](Type& type) { type.named_hero = type.space_model = true; }) && changed([](Type& type) { type.space_model = true; }),
        "WGA-60 a named hero needs no price, and one with a space model is left out");
}
// WGA-60/253: a magic plan asks for one unit of type 100. Its selection reads the player's build lists and the type registry of the
// published galaxy, as the purchase admission does. Each case starts allowed or refused; the lists and the living hero then change
// twice while the campaign runs. Space_model and foreign are facts of the data and stay. Type 101 is an ordinary offer that keeps a
// production site at the planet; it also carries type 100, and free creation never makes it. `reloads` holds a bit for each point at
// which the whole game is saved and loaded into fresh owners.
enum class MagicFact { locked, unlocked, disabled, space_model, living_hero, foreign };
std::string magic_admission_contract(eawr::platform::ThreadWorkerAdapter& executor, MagicFact fact, bool allowed, unsigned reloads) {
    using Access = ai::EngineContractAccess;
    using Session = gc::GalacticSession;
    auto configured = setup();
    configured.fleet_control->types.push_back({101, false, true, false});
    auto offer = configured.production->planets.front().offers.front(); offer.type = 101;
    configured.production->planets.front().offers.push_back(offer);
    const bool foreign = fact == MagicFact::foreign && !allowed;
    configured.production->technology_types = {
        {100, 2, fact == MagicFact::unlocked, false, foreign ? std::vector<gc::PlayerId>{} : std::vector<gc::PlayerId>{1}}, {101, 2, false, false, {1}}};
    auto content = indexed_selection_content();
    for (const gc::TypeId id : {100U, 101U}) {
        auto& type = content->types.at(id);
        type.original = std::make_shared<const eawr::units::GalacticType>();
        type.space_escorts.clear(); type.hyperspace_capable = true;
    }
    content->types.at(100).space_model = fact == MagicFact::space_model && !allowed;
    content->types.at(100).named_hero = fact == MagicFact::space_model || fact == MagicFact::living_hero;
    content->types.at(101).required_planets = {"ELSEWHERE"};
    content->carriers[100][0] = {101};
    auto plans = std::make_shared<ai::galactic_goals::MaterializedPlanCatalog>();
    plans->constraints["FIXTURE"].forces.resize(1); plans->constraints["FIXTURE"].forces.front().deny_heroes = true;
    const auto identity = eawr::core::sha256_hex(std::span<const std::uint8_t>{});
    struct Game {
        Session session;
        std::unique_ptr<Owner> owner;
        std::shared_ptr<const gc::GalacticSnapshot> published;
    };
    bool living_hero{};
    // The galaxy as the plan sees it now. The living hero is a copied actor row beside the published state.
    const auto publish = [&](Game& game) {
        const auto snapshot = game.session.snapshot();
        game.published = snapshot;
        if (living_hero) {
            gc::NativeSnapshotChanges changes; changes.touched_planets.emplace();
            gc::CensusObject hero; hero.id = 900; hero.original_type = hero.current_type = 100; hero.owner = 1; hero.planet = 10;
            changes.actors = std::make_shared<const std::vector<gc::CensusObject>>(std::vector{hero});
            game.published = gc::GalacticSnapshot::native_view(snapshot, std::move(changes));
        }
        ai::GalacticConnectivity connectivity; connectivity.goal_reach.push_back({1, 10, "ANY", {10}});
        auto& owner = *game.owner;
        must(owner.world->bind(snapshot, connectivity, executor, snapshot->completed_tick(), game.session.next_entity_id()));
        const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
        must(owner.engine->begin_galactic_barrier(*owner.world, ga::Clocks{snapshot->completed_tick(), 0}, owner.scripts, owner.sequence,
            selected, &executor));
    };
    const auto open = [&](Session session) {
        auto game = std::make_unique<Game>(Game{std::move(session), {}, {}});
        game->owner = std::make_unique<Owner>(game->session, executor, true);
        auto& owner = *game->owner;
        Access::plan(*owner.engine).magic = true;
        owner.engine->set_galactic_selection(ai::stock_selection_provider(content, plans, owner.world, owner.engine,
            [at = game.get()] { return at->published; }, {}, {}, ai::make_selection_input_cache()));
        publish(*game);
        return game;
    };
    auto fresh = must(Session::create(configured));
    (void)must(fresh.step(executor));
    auto game = open(std::move(fresh));
    const auto change = [&](bool allow) {
        if (fact == MagicFact::locked || fact == MagicFact::unlocked)
            (void)must(game->session.apply_production_lock(Session::script_tech_write(1, 100, allow)));
        if (fact == MagicFact::disabled) (void)must(game->session.set_production_disabled(1, 100, !allow));
        if (fact == MagicFact::living_hero) living_hero = !allow;
        publish(*game);
    };
    const auto reload = [&] {
        auto& old = *game->owner;
        ai::GoalStateContributor goals(old.engine, identity);
        const auto world = must(game->session.save_checkpoint_state()); const auto recording = game->session.record();
        const auto perception = must(old.world->capture()); const auto saved = must(goals.capture());
        const auto actions = must(old.actions->capture()); const auto funding = old.funding->state();
        const auto scripts = must(old.scripts.save()); const auto sequence = old.sequence;
        auto restored = must(Session::from_replay(recording));
        must(restored.load_checkpoint_state(world));
        expect(restored.state_sha256() == game->session.state_sha256(), "the build lists load as they were saved");
        game = open(std::move(restored));
        auto& next = *game->owner;
        must(next.world->restore(perception)); must(next.funding->restore(funding)); must(next.actions->restore(actions));
        must(next.scripts.load(scripts)); next.sequence = sequence;
        ai::GoalStateContributor native(next.engine, identity); must(native.restore(saved));
        next.engine->set_galactic_funding(next.funding);
        publish(*game);
    };
    std::string trace;
    const bool authored = fact == MagicFact::space_model || fact == MagicFact::foreign;
    // An allowed start of `unlocked` is a type that has been unlocked, a refused one a type that nobody has touched.
    if (!authored && (fact != MagicFact::unlocked || allowed)) change(allowed);
    bool expected = allowed;
    for (unsigned turn = 0; turn < 3; ++turn) {
        if (turn && !authored) { expected = !expected; change(expected); }
        if (reloads & (1U << turn)) reload();
        auto& engine = *game->owner->engine;
        const auto credits = game->session.snapshot()->player_economy()->players.front().credits;
        const auto goal = must(engine.allocate_galactic_goal(1, 0, engine.target_of_object(10)->id));
        expect(goal.has_value(), "the goal finds its magic plan"); if (!goal) return {};
        const auto potential = Access::selection(engine);
        expect(potential.valid == expected, "WGA-60/253 the plan can start exactly while the fact allows its unit: case "
            + std::to_string(static_cast<int>(fact)) + (expected ? ", allowed" : ", refused") + " in turn " + std::to_string(turn));
        if (expected) expect(potential.units == std::vector<gc::TypeId>{100} && potential.sources == std::vector<std::uint8_t>{2}
            && potential.cost == ai::Real{}, "WGA-60 the magic plan asks for its one unit and costs its goal nothing");
        else expect(potential.units.empty(), "a refused unit is not replaced by its carrier");
        const auto input = must(ai::stock_selection_provider(content, plans, game->owner->world, game->owner->engine,
            [&] { return game->published; })(1, 10, data().goals.at("GOAL"), Access::plan(engine)));
        expect(input->complete && input->reachable && input->missing_facts.empty(), "every fact of the plan is supplied, also for a refused unit");
        expect(input->types.contains(100) == !foreign && input->types.contains(101) == !foreign && input->foreign_types.contains(100) == foreign,
            "WGA-510 a type of another faction is not proposed, and neither is the ship that carries it");
        expect(game->session.snapshot()->player_economy()->players.front().credits == credits, "selecting the plan takes no money");
        trace += std::to_string(goal->goal) + ":" + std::to_string(potential.valid) + ":" + std::to_string(Access::stream_state(engine)) + ":"
            + game->session.state_sha256() + ";";
        must(engine.release_galactic_goal(1, goal->goal));
    }
    return trace;
}
void staging_contracts() {
    ai::PlanDef plan; plan.taskforces.resize(3);
    std::vector<ai::galactic_goals::GalacticForceConstraints> constraints(3);
    constraints[1].unique_stage = constraints[2].unique_stage = true;
    const std::array<gc::PlanetId, 2> sites{10, 20};
    expect(must(ai::galactic_force_stages(plan, constraints, 30, "ANY", sites)) == std::vector<gc::PlanetId>{10, 20, 30},
        "unique staging excludes prior locations then falls back to the goal");
    constraints[1].unique_stage = false; constraints[1].matching_stage = true;
    expect(must(ai::galactic_force_stages(plan, constraints, 30, "ANY", sites)) == std::vector<gc::PlanetId>{10, 10, 20},
        "matching staging includes a prior location in authored order");
    expect(must(ai::galactic_force_stages(plan, constraints, 30, "SINGLE_HOP_DISCONNECTED", sites)) == std::vector<gc::PlanetId>(3, 30),
        "single-hop-disconnected stages directly at the goal");
    expect(must(ai::galactic_force_stages(plan, constraints, 0, "ANY", sites)) == std::vector<gc::PlanetId>(3), "global target does not invent staging");
    plan.magic = true;
    expect(must(ai::galactic_force_stages(plan, constraints, 30, "ANY", sites)) == std::vector<gc::PlanetId>(3), "magic plan leaves staging absent");
    plan.magic = false; plan.allow_free_store = false;
    expect(must(ai::galactic_force_stages(plan, constraints, 30, "ANY", sites)) == std::vector<gc::PlanetId>(3), "freestore-disabled plan leaves staging absent");
    expect(!ai::galactic_force_stages(plan, {}, 30, "ANY", sites), "missing authored stage constraints refuse");
}
void producer_admission_contracts() {
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        for (unsigned scenario = 0; scenario < 4; ++scenario) {
            auto configured = setup(); configured.player_economy->players.front().credits = {};
            if (scenario == 1) configured.production->players.front().locked = {100};
            if (scenario == 2) configured.production->planets.front().enabled = false;
            if (scenario == 3) {
                configured.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}};
                configured.fiscal->players.front() = {1, false, f(1)};
                configured.production->players.front().human = true;
                configured.production->players.front().pay_as_you_go = false;
            }
            auto session = must(gc::GalacticSession::create(configured));
            ai::GalacticPerceptionSetup perception;
            perception.players = {{1, 1, "Empire", "Normal", false, true, false, 10}};
            perception.planets = {{10, "ALPHA", 1000, {}, {}, {}, {}, {}}};
            foc::AiType type; type.type_id = 100; type.name = "UNIT"; type.tech_level = 2;
            perception.types = {type};
            ai::GalacticWorld world(perception);
            must(world.bind(session.snapshot(), {}, executor, 0, session.next_entity_id()));
            const auto input = world.copy_input();
            expect(input->producers.size() == 1, "producer admission cases retain the actual offer");
            const auto expected = scenario == 0 ? gc::ProductionAdmission::allowed
                : scenario == 1 ? gc::ProductionAdmission::locked
                : scenario == 2 ? gc::ProductionAdmission::unavailable : gc::ProductionAdmission::credits;
            expect(input->producers.front().admission == expected,
                "zero-credit AI retains eligible producer while locks, disabled sites and human credits still gate");
        }
    }
}
std::string sparse_force_work_contract(const eawr::sim::PartitionExecutor& executor) {
    const auto configured = gc::synthetic_galaxy({1, 32, 2, 8, 3, true, false});
    const auto session = must(gc::GalacticSession::create(configured));
    gc::NativeSnapshotChanges qualified; qualified.touched_planets.emplace();
    qualified.observer_generation = 0; // Disable the generation-only clock fast path so native revision work is exercised.
    auto actors = std::make_shared<std::vector<gc::CensusObject>>();
    for (const auto& fleet : configured.fleets) for (const auto& member : fleet.members) {
        gc::CensusObject actor; actor.id = member.id; actor.current_type = actor.original_type = member.type;
        actor.owner = fleet.owner; actor.planet = fleet.orbit; actor.container = fleet.id;
        actor.combat_role = gc::ActorCombatRole::ordinary; actors->push_back(actor);
    }
    std::sort(actors->begin(), actors->end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    qualified.actors = std::move(actors);
    const auto base = gc::GalacticSnapshot::native_view(session.snapshot(), std::move(qualified));
    ai::GalacticPerceptionSetup perception;
    perception.players = {{1, 1, "Empire", "Normal", false, true, false, 1},
        {2, 2, "Rebel", "Normal", false, true, false, 2}};
    perception.enemy_relations = std::vector<gc::NestedCreationRelation>{{1, 1, false}, {1, 2, true},
        {2, 1, true}, {2, 2, false}};
    perception.maximum_fleet_distance = ai::real(2000);
    perception.cache_intervals["ENEMYFORCE.SPACETOTALUNNORMALIZED"] = ai::real(-1);
    auto queries = data();
    queries.equations = must(ai::EquationSet::parse({{"force.xml", "<Equations>"
        "<Force>Variable_Target.EnemyForce.SpaceTotalUnnormalized</Force>"
        "<Nearby>Variable_Target.EnemyForce.NearbySpaceTotal</Nearby></Equations>"}}, {}));
    auto host = std::make_shared<foc::detail::Host>();
    ai::Engine engine(host, std::move(queries), {});
    for (const auto& planet : base->planets()) {
        ai::GalacticPlanetFacts facts; facts.planet = planet.id;
        facts.enemy_indigenous.emplace(); perception.planets.push_back(std::move(facts));
    }
    for (gc::TypeId id = 1000; id < 1003; ++id) {
        ai::GalacticForceType type; type.type = id; type.categories = 1; type.power = ai::real(7);
        perception.force_types.push_back(std::move(type));
    }
    ai::GalacticWorld sparse(perception), full(perception);
    full.enable_sparse_native_frontiers(false);
    must(sparse.bind(base, {}, executor, 0, session.next_entity_id()));
    must(full.bind(base, {}, executor, 0, session.next_entity_id()));
    gc::NativeSnapshotChanges moved;
    moved.fleets.emplace(base->fleets().begin(), base->fleets().end());
    auto& fleet = moved.fleets->front();
    const auto from = fleet.orbit;
    const auto to = from == 31 ? 29ULL : 31ULL;
    fleet.orbit = to;
    moved.touched_planets = std::vector<gc::PlanetId>{from, to};
    const auto first = gc::GalacticSnapshot::native_view(base, std::move(moved));
    gc::NativeSnapshotChanges empty; empty.touched_planets.emplace();
    const auto second = gc::GalacticSnapshot::native_view(first, std::move(empty));
    std::string trace;
    const auto compare = [&](const auto& snapshot, std::uint64_t expected_planets) {
        const auto before = sparse.native_frontier_work();
        must(sparse.bind_native_frontier(1, snapshot, executor, session.next_entity_id()));
        must(full.bind_native_frontier(1, snapshot, executor, session.next_entity_id()));
        const auto work = sparse.native_frontier_work();
        expect(work.prepared_force_planets - before.prepared_force_planets == expected_planets,
            "sparse force preparation visits exactly the changed planets, including a removed revision");
        expect(full.work().prepared_force_planets == 32, "full frontier oracle prepares all 32 force planets");
        for (const auto& planet : snapshot->planets()) {
            ai::Target target; target.object = planet.id;
            const ai::Context context{2, 1, {}, &target};
            const auto expected = full.evaluate(engine, "Force", context);
            const auto actual = sparse.evaluate(engine, "Force", context);
            expect(actual && actual == expected, "sparse force values equal the full oracle at every planet");
            expect(sparse.evaluate(engine, "Nearby", context) == full.evaluate(engine, "Nearby", context),
                "untouched planet neighbourhoods read changed neighbouring force rows");
            trace += std::to_string(actual->repr) + ":";
        }
        record_digest_contract(sparse, "sparse force query records retain correct warm/cold marks");
        expect(must(sparse.capture()).components == must(full.capture()).components,
            "full and sparse force reads retain identical perception archives");
    };
    compare(first, 2); compare(second, 0);
    gc::NativeSnapshotChanges reverted; reverted.touched_planets.emplace();
    compare(gc::GalacticSnapshot::native_view(base, std::move(reverted)), 2);
    gc::NativeSnapshotChanges unknown;
    compare(gc::GalacticSnapshot::native_view(base, std::move(unknown)), 32);
    class RefuseForcePhase final : public eawr::sim::PartitionExecutor {
    public:
        explicit RefuseForcePhase(const eawr::sim::PartitionExecutor& inner) : inner_(inner) {}
        std::size_t worker_count() const noexcept override { return inner_.worker_count(); }
        eawr::core::Result<void> execute(std::size_t count, const std::function<void(std::size_t)>& work) const override {
            return inner_.execute(count, work);
        }
        eawr::core::Result<void> execute_phase(std::string_view phase, std::size_t count,
            const std::function<void(std::size_t)>& work) const override {
            if (phase == "galactic-ai-forces") {
                eawr::core::Diagnostic error; error.code = "TEST-FORCE-PHASE"; error.message = "force staging refused";
                return eawr::core::Result<void>::failure(std::move(error));
            }
            return inner_.execute_phase(phase, count, work);
        }
    private:
        const eawr::sim::PartitionExecutor& inner_;
    } refused(executor);
    // Requalify the completed frontier before refusing sparse staging.
    gc::NativeSnapshotChanges unchanged; unchanged.touched_planets.emplace();
    const auto stable = gc::GalacticSnapshot::native_view(base, std::move(unchanged));
    must(sparse.bind(stable, {}, executor, 0, session.next_entity_id()));
    const auto old_view = sparse.view(); const auto old_input = sparse.copy_input();
    const auto old_state = must(sparse.capture());
    const auto refused_bind = sparse.bind_native_frontier(1, first, refused, session.next_entity_id());
    expect(!refused_bind && refused_bind.error().code == "TEST-FORCE-PHASE", "force phase refusal reaches sparse staging");
    expect(sparse.view() == old_view && sparse.copy_input() == old_input
        && must(sparse.capture()).components == old_state.components,
        "a refused sparse bind retains its prior publication and canonical records");
    ai::Target target; target.object = from;
    expect(sparse.evaluate(engine, "Force", ai::Context{2, 1, {}, &target})
        == full.evaluate(engine, "Force", ai::Context{2, 1, {}, &target}),
        "planet force rows remain readable after sparse staging refuses");
    must(sparse.bind_native_frontier(1, first, executor, session.next_entity_id()));
    ai::GalacticWorld retained(perception);
    gc::NativeSnapshotChanges physical_changes; physical_changes.touched_planets.emplace();
    physical_changes.production.emplace();
    for (const auto& location : configured.planets) {
        gc::PlanetProduction row; row.planet = location.id; row.target_owner = location.owner;
        physical_changes.production->planets.push_back(row);
    }
    physical_changes.observer_generation = 1;
    physical_changes.economy_generation = std::make_shared<const gc::EconomyInputGeneration>();
    auto physical = gc::GalacticSnapshot::native_view(base, std::move(physical_changes));
    must(retained.bind(physical, {}, executor, 0, session.next_entity_id()));
    const std::weak_ptr<const gc::GalacticSnapshot> physical_owner = physical;
    gc::NativeSnapshotChanges clocks; clocks.touched_planets.emplace();
    clocks.production = *physical->production();
    clocks.observer_generation = physical->observer_input_generation();
    clocks.economy_generation = physical->economy_input_generation();
    const auto clock_only = gc::GalacticSnapshot::native_view(physical, std::move(clocks));
    must(retained.bind(clock_only, {}, executor, 0, session.next_entity_id()));
    expect(retained.work().prepared_planets == 0, "ownership witness takes the ordinary clock-only fast path");
    physical.reset();
    expect(!physical_owner.expired(), "clock-only publication retains its older borrowed producer owner");
    const auto refused_retained = retained.bind_native_frontier(1, first, refused, session.next_entity_id());
    expect(!refused_retained && refused_retained.error().code == "TEST-FORCE-PHASE" && !physical_owner.expired(),
        "a refused sparse bind preserves the older physical owner behind a newer clock-only publication");
    return trace;
}
std::string frontier_rebind_contract(const eawr::sim::PartitionExecutor& executor, bool restored) {
    auto configured = setup();
    configured.players.push_back({2, 2, 0}); configured.planets.push_back({20, {}, 2});
    auto account = configured.player_economy->players.front(); account.player = 2;
    configured.player_economy->players.push_back(account);
    auto fiscal = configured.fiscal->players.front(); fiscal.player = 2;
    configured.fiscal->players.push_back(fiscal); configured.fiscal->planets.push_back({20, {}});
    auto producer = configured.production->players.front(); producer.player = 2;
    configured.production->players.push_back(producer);
    auto planet = configured.production->planets.front(); planet.planet = 20;
    planet.target_owner = planet.starbase_owner = planet.ground_occupier = 2;
    configured.production->planets.push_back(planet);
    auto session = must(gc::GalacticSession::create(configured));
    (void)must(session.step(executor));
    ai::GalacticPerceptionSetup perception; perception.seed = 42;
    perception.players = {{1, 1, "Empire", "Normal", false, true, false, 10},
        {2, 2, "Rebel", "Normal", false, true, false, 20}};
    perception.planets = {{10, "ALPHA", 1000, {}, {}, {}, {}, {}}, {20, "BETA", 1000, {}, {}, {}, {}, {}}};
    foc::AiType type; type.type_id = 100; type.name = "UNIT"; perception.types = {type};
    auto world = std::make_unique<ai::GalacticWorld>(perception);
    const auto ordinary_bind = [&](const auto& snapshot) {
        must(world->bind(snapshot, {}, executor, snapshot->completed_tick(), session.next_entity_id()));
    };
    ordinary_bind(session.snapshot());
    must(world->bind_native_frontier(1, session.snapshot(), executor, session.next_entity_id()));
    const auto saved_session = must(session.save_checkpoint_state());
    const auto saved_session_hash = session.state_sha256();
    const auto saved_world = must(world->capture());
    if (restored) {
        session = must(gc::GalacticSession::create(configured));
        must(session.load_checkpoint_state(saved_session));
        expect(session.state_sha256() == saved_session_hash, "fresh native owner restores the exact completed session");
        world = std::make_unique<ai::GalacticWorld>(perception);
        ordinary_bind(session.snapshot()); must(world->restore(saved_world));
        expect(must(world->capture()).components == saved_world.components,
            "two-player frontier restore preserves canonical perception before continuation");
    }
    std::string trace;
    const auto read_frontier = [&](gc::PlayerId player, const auto& snapshot, bool changed = true) {
        const auto before = world->native_frontier_work().binds;
        must(world->bind_native_frontier(player, snapshot, executor, session.next_entity_id()));
        const auto count = world->native_frontier_work().binds;
        expect(count == before + (changed ? 1U : 0U),
            "only a repeated player/publication pair skips its frontier bind");
        must(world->bind_native_frontier(player, snapshot, executor, session.next_entity_id()));
        expect(world->native_frontier_work().binds == count,
            "repeated read of the same immutable player publication does no duplicate work");
        expect(world->observer_input_generation() == snapshot->observer_input_generation(),
            "alternating player movement reads bind the actual segment generation");
        for (const auto& expected : snapshot->player_economy()->players) {
            const auto* actual = world->account(expected.player);
            expect(actual && actual->credits == expected.credits,
                "frontier reads include preceding economic-only staged credits");
            std::uint64_t queued{};
            for (const auto& site : snapshot->production()->planets) for (const auto& queue : site.queues)
                for (const auto& entry : queue) if (entry.builder == expected.player && entry.type == 100) ++queued;
            expect(world->production_counts(expected.player, 100).queued_player == queued,
                "frontier reads include preceding production queues after an ordinary rebind");
            trace += std::to_string(queued) + ":";
        }
        trace += must(world->state_hash()) + ":" + std::to_string(changed) + ";";
    };
    std::vector<gc::GalacticSession::NativeProductionNotice> notices;
    session.set_native_production_handler([&](const auto& notice) {
        expect(notice.kind == gc::GalacticSession::NativeProductionNotice::Kind::marked
            && notice.player == 1 && notice.planet_owner == 1 && notice.build
            && notice.amount == f(100) && notice.price == f(100),
            "frontier queue witness retains its actual producer's mark and ownership");
        notices.push_back(notice);
        return eawr::core::Result<gc::GalacticSession::NativeProductionPayment>::success({true, notice.player, notice.amount});
    });
    const auto base = session.snapshot(); ordinary_bind(base);
    const std::array<gc::PlayerId, 2> players{1, 2};
    auto barrier = must(session.begin_native_barrier(players, gc::galactic_max_commands));
    must(barrier->select_player(1));
    (void)must(session.add_credits(1, f(7), f(1)));
    const auto first_credit = session.snapshot();
    expect(first_credit != base && base->observer_input_generation()
        && first_credit->observer_input_generation() == base->observer_input_generation()
        && first_credit->economy_input_generation() != base->economy_input_generation(),
        "credit-only native write changes the publication without changing observer generation");
    read_frontier(1, first_credit);
    (void)must(session.add_credits(1, f(3), f(1)));
    const auto credits = session.snapshot();
    expect(credits != first_credit && credits->observer_input_generation() == first_credit->observer_input_generation(),
        "second credit-only write cannot reuse the preceding publication's player key");
    read_frontier(1, credits);
    ordinary_bind(base); read_frontier(1, credits);
    ordinary_bind(credits); read_frontier(1, credits);
    const auto admitted = must(session.admit_native_production({1, 10, 100, f(100)}, executor));
    expect(admitted.admission == gc::ProductionAdmission::allowed && admitted.build,
        "two-player frontier witness queues actual paid native production");
    expect(notices.size() == 1 && notices.front().build == admitted.build,
        "queued native identity matches its retained production mark");
    const auto first_player = session.snapshot();
    expect(first_player->observer_input_generation() == credits->observer_input_generation(),
        "queued production retains observer generation while changing economic facts");
    ordinary_bind(base); read_frontier(1, first_player);
    must(barrier->select_player(2));
    (void)must(session.add_credits(2, f(11), f(1)));
    const auto second_player = session.snapshot();
    expect(second_player != first_player, "second player's native layer has its own inherited publication");
    read_frontier(2, second_player);
    read_frontier(1, first_player);
    read_frontier(2, second_player);
    read_frontier(2, second_player, false);
    must(barrier->begin_tail()); must(barrier->commit());
    ordinary_bind(session.snapshot());
    return trace + session.state_sha256() + must(world->state_hash());
}
}
// WGA-527: a goal's production time counts its purchases that still wait for a planet queue: one no planet names at its type's own
// build time (25 s here), one that names planet 10 at that queue's time ahead of it and its build time there (7 s, 3 s for type
// 101). A held request counts in that time when it has no more time to spare. Maintenance then ends a kept replaceable goal whose
// time, counted from its proposal, outlasts its expected duration.
void production_time_contracts() {
    using Access = ai::EngineContractAccess;
    eawr::platform::ThreadWorkerAdapter executor(1);
    enum class Waiting { unnamed, named, held, both_held, faster_held, started };
    const auto run = [&](Waiting waiting, std::optional<unsigned> maintenance) {
        auto session = must(gc::GalacticSession::create(setup())); Owner owner(session, executor);
        Access::two_unit_roster(*owner.engine);
        const auto identity = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
        expect(identity && Access::selected_reservation(*owner.engine), "WGA-527 the fixture reserves a two-unit paid roster");
        auto& p = Access::player(*owner.engine); p.next_function = p.functions.size();
        must(owner.engine->service_galactic_system(1, ga::Service::goals, owner.scripts, owner.sequence));
        const auto plan = p.active.front().plan;
        Access::add_production_tasks(*owner.engine, 2);
        owner.engine->set_galactic_build_sites([](auto, auto, auto, bool, auto type, auto planets) {
            ai::GalacticBuildSites out; out.build_seconds = ai::real(25);
            for (const auto planet : planets) {
                ai::GalacticBuildSite site; site.planet = planet; site.build_seconds = ai::real(type == 101 ? 3 : 7);
                site.level_factor = ai::real(1); site.price = f(100);
                out.sites.push_back(site);
            }
            return eawr::core::Result<ai::GalacticBuildSites>::success(std::move(out));
        });
        auto& tasks = p.tasks;
        const auto hold = [&](ai::BuildTask& task, std::uint64_t order) {
            task.request_planet = 10; task.request_until = static_cast<std::uint64_t>(owner.engine->frame()) + 450; task.request_order = order;
        };
        if (waiting == Waiting::named) tasks[0].request_planet = 10;
        if (waiting == Waiting::held || waiting == Waiting::both_held || waiting == Waiting::faster_held) hold(tasks[0], 1);
        if (waiting == Waiting::both_held || waiting == Waiting::faster_held) hold(tasks[1], 2);
        if (waiting == Waiting::faster_held) tasks[1].type = 101;
        if (waiting == Waiting::started) { tasks[0].completion = 91; tasks[1].completion = 92; }
        const auto wait = eawr::script::numeric::from_fixed(must(owner.funding->purchase_wait(1, identity->goal, f(100))));
        const auto slow = std::max(ai::real(7), wait), fast = std::max(ai::real(3), wait);
        const auto sum = [](auto a, auto b) { return ai::to_single(a + b); };
        const auto time = Access::goal_production_seconds(*owner.engine);
        const ai::Real expected = waiting == Waiting::unnamed ? ai::real(25)
            : waiting == Waiting::named ? ai::real(32)
            : waiting == Waiting::held ? sum(ai::real(25), sum(slow, ai::real(7)))
            : waiting == Waiting::both_held ? sum(sum(slow, slow), ai::real(7))
            : waiting == Waiting::faster_held ? std::max(sum(slow, ai::real(7)), sum(sum(slow, fast), ai::real(3)))
            : ai::Real{};
        if (!maintenance) return time == expected;
        const auto kept = Access::production_time_maintenance(*owner.engine, *maintenance);
        const bool culled = waiting != Waiting::started && (*maintenance == 0 || *maintenance == 4);
        return time == expected && (culled ? kept.empty() && !p.running.contains(plan) && !owner.engine->galactic_goal(1, identity->goal)
                                           : kept.size() == 1 && p.running.contains(plan));
    };
    expect(run(Waiting::unnamed, std::nullopt), "WGA-527 a purchase no planet names counts its type's own build time; of two, the longest");
    expect(run(Waiting::named, std::nullopt), "WGA-527 one a planet names counts that queue's time ahead of it and its build time there, added to the longest unnamed one");
    expect(run(Waiting::held, std::nullopt), "WGA-527 one the queue holds counts itself in the time ahead, at the longer of its build time and its funding wait");
    expect(run(Waiting::both_held, std::nullopt), "WGA-527 a held request with as little time to spare counts in the time ahead");
    expect(run(Waiting::faster_held, std::nullopt), "WGA-527 a held request with more time to spare does not count in the time ahead");
    expect(run(Waiting::started, std::nullopt), "WGA-527 a started purchase counts nothing");
    for (const unsigned maintenance : {0U, 2U, 3U, 4U})
        expect(run(Waiting::unnamed, maintenance), "WGA-527 a kept replaceable goal whose waiting production, counted from its proposal, outlasts its expected duration ends");
    expect(run(Waiting::started, 1U), "WGA-527 a goal with nothing waiting is kept");
}
// WGA-526: two goals of one category, each buying one unit, in one maintenance pass. The first one started puts its unit's build
// time on its producer's queue, so the second one's estimate there doubles and exceeds its limit (1.5 times the linear build
// time): it fails in pass 1 and again when pass 2 draws it, and only the first starts. With a second, idle producer the second
// goal builds there and starts too.
void held_production_contracts() {
    eawr::platform::ThreadWorkerAdapter executor(1);
    for (const bool second_producer : {false, true}) {
        auto configured = setup();
        configured.planets.push_back({20, {f(3), f(4), {}}, 1});
        configured.fiscal->planets.push_back({20, {}});
        auto planet = configured.production->planets.front(); planet.planet = 20;
        configured.production->planets.push_back(std::move(planet));
        auto timed = data(); timed.goals.at("GOAL").build_time_delay_tolerance = ai::real(3) / ai::real(2);
        timed.goals.at("GOAL").activation_tracking_duration = ai::real(1000);
        auto session = must(gc::GalacticSession::create(configured)); Owner owner(session, executor, false, std::move(timed));
        if (second_producer) {
            auto row = owner.facts->producers.front(); row.producer = row.planet = 20;
            owner.facts->producers.push_back(row);
        }
        const auto first = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
        const auto second = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(20)->id));
        expect(first && second && ai::EngineContractAccess::select_proposals(*owner.engine),
            "WGA-526 fixture proposes one goal for each planet, each selecting one unit to buy within its time");
        if (!first || !second) continue;
        auto& p = ai::EngineContractAccess::player(*owner.engine); p.next_function = p.functions.size();
        must(owner.engine->service_galactic_system(1, ga::Service::goals, owner.scripts, owner.sequence));
        const auto outcome = ai::EngineContractAccess::held_production_outcome(*owner.engine);
        if (!second_producer) {
            expect(outcome.active == std::vector<std::uint64_t>{first->goal} && outcome.producers == std::vector<eawr::sim::EntityId>{10},
                "WGA-526 a goal that would wait behind the unit the pass just reserved at its only producer does not start");
            expect(outcome.failures == 2, "WGA-526 it fails once in pass 1 and once more when pass 2 draws it");
            const auto later = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(20)->id));
            expect(later && ai::EngineContractAccess::newest_proposal_estimate(*owner.engine) == ai::real(1),
                "WGA-526 outside a pass a proposal's estimate counts only the real queue");
        } else {
            expect(outcome.active.size() == 2 && outcome.producers.size() == 2 && outcome.producers[0] != 0 && outcome.producers[1] != 0
                && outcome.producers[0] != outcome.producers[1] && outcome.failures == 0,
                "WGA-526 the second goal builds at the idle producer and both start");
        }
    }
}

int main() {
    try {
        {
            eawr::platform::ThreadWorkerAdapter executor(1);
            auto session = must(gc::GalacticSession::create(setup()));
            Owner owner(session, executor);
            auto missing = data();
            missing.function_sets["FUNCTIONS"] = {{"GOAL", "Positive"}, {"GOAL", "MissingEquation"}};
            ai::Engine engine(owner.host, std::move(missing), std::vector{definition()});
            const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
            const auto result = engine.begin_galactic_barrier(*owner.world, {}, owner.scripts,
                owner.sequence, selected, &executor);
            // #4937: a function set with an entry whose equation never loaded is not registered, as in retail (named by galactic_ai::unresolved_goal_equations), not a startup failure.
            expect(static_cast<bool>(result), "a missing selected goal equation skips its function set instead of refusing startup");
        }
        staging_contracts();
        stage_site_order_contracts();
        magic_plan_input_contracts();
        magic_type_contracts();
        staged_paid_build_leaves_freestore();
        goal_reach_index_contracts();
        shared_planet_list_contracts();
        starbase_proposal_contracts();
        const auto garrison_trace = garrison_fact_contracts();
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            std::array<std::string, 4> traces;
            must(executor.execute_phase("proposal-garrison-facts", traces.size(), [&](std::size_t index) { traces[index] = garrison_fact_contracts(); }));
            for (const auto& trace : traces) expect(trace == garrison_trace, "proposal garrison facts equal at 1/2/4/8 workers");
        }
        producer_admission_contracts();
        std::string add_force_baseline;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const auto trace = add_force_contract(eawr::platform::ThreadWorkerAdapter(workers));
            if (add_force_baseline.empty()) add_force_baseline = trace;
            expect(trace == add_force_baseline, "#11911 Add_Force gives the same plans and world at 1/2/4/8 workers");
        }
        production_time_contracts();
        held_production_contracts();
        std::string baseline;
        std::string stopped_selection_baseline;
        std::array<std::string, 5> running_baselines;
        std::array<std::string, 10> zero_desire_baselines;
        std::array<std::string, 5> refused_invasion_baselines;
        std::array<std::string, 3> native_identity_baselines;
        std::array<std::string, 30> assembly_baselines;
        std::string frontier_baseline;
        std::string pending_switch_baseline;
        std::array<std::string, 8> shared_ship_baselines;
        std::array<std::string, 15> lost_ship_baselines;
        std::array<std::string, 4> returned_ship_baselines;
        std::array<std::string, 10> counted_purchase_baselines;
        std::array<std::string, 10> queued_purchase_baselines;
        std::string registration_order_baseline;
        std::array<std::string, 12> hidden_ship_baselines;
        std::array<std::string, 2> refused_after_loss_baselines;
        std::array<std::string, 14> free_creation_baselines;
        std::array<std::string, 12> magic_admission_baselines;
        std::array<std::string, 3> queued_loss_baselines;
        std::string sparse_force_baseline;
        std::map<Room, std::string> room_baselines;
        std::string indexed_selection_baseline, named_team_baseline, escort_selection_baseline;
        for (const auto count : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(count);
            for (const auto kind : {Room::stock, Room::capped, Room::waiting, Room::placed, Room::ground, Room::orbital,
                    Room::elsewhere, Room::rebid, Room::spare, Room::free_full, Room::free_uncapped, Room::free_spare, Room::free_under_way}) {
                const auto trace = purchase_room_contract(executor, kind, false);
                expect(purchase_room_contract(executor, kind, true) == trace, "WGA-161 waiting and placed purchases survive reload identically");
                auto& baseline = room_baselines[kind];
                if (baseline.empty()) baseline = trace; else expect(trace == baseline, "WGA-161 agrees on 1/2/4/8 workers");
            }
            for (const auto kind : {Purchase::pair, Purchase::no_store, Purchase::rivals, Purchase::poor, Purchase::rich}) for (const bool lost : {false, true}) {
                const auto straight = counted_purchase_contract(executor, kind, lost, 0);
                for (const unsigned reloads : {1U, 2U, 4U, 7U})
                    expect(counted_purchase_contract(executor, kind, lost, reloads) == straight,
                        "WGA-341 a planned purchase counts and buys the same after a save and load at any point");
                auto& baseline_of = counted_purchase_baselines[2 * static_cast<std::size_t>(kind) + (lost ? 1U : 0U)];
                if (baseline_of.empty()) baseline_of = straight;
                else expect(straight == baseline_of, "WGA-341 a planned purchase counts and buys the same on 1/2/4/8 workers");
                const auto queued = counted_purchase_contract(executor, kind, lost, 0, true);
                for (const unsigned reloads : {1U, 2U, 4U, 8U, 15U})
                    expect(counted_purchase_contract(executor, kind, lost, reloads, true) == queued,
                        "WGA-341/521 a planned purchase meets the planet queues the same after a save and load at any point");
                auto& queued_baseline = queued_purchase_baselines[2 * static_cast<std::size_t>(kind) + (lost ? 1U : 0U)];
                if (queued_baseline.empty()) queued_baseline = queued;
                else expect(queued == queued_baseline, "WGA-341/521 a planned purchase and the planet queues agree on 1/2/4/8 workers");
            }
            {
                const auto straight = registration_order_contract(executor, 0);
                for (const unsigned reloads : {1U, 2U, 4U, 8U, 15U})
                    expect(registration_order_contract(executor, reloads) == straight,
                        "WGA-341/521 the turn follows the registration also after a save and load at any point");
                if (registration_order_baseline.empty()) registration_order_baseline = straight;
                else expect(straight == registration_order_baseline, "WGA-341/521 the turn follows the registration on 1/2/4/8 workers");
            }
            for (const bool queued : {false, true}) {
                const auto straight = refused_after_loss_contract(executor, queued, 0);
                for (const unsigned reloads : {1U, 2U, 4U, 7U})
                    expect(refused_after_loss_contract(executor, queued, reloads) == straight,
                        "WGA-341 a request that the other ship refuses buys the same after a save and load at any point");
                auto& baseline_of = refused_after_loss_baselines[queued ? 1U : 0U];
                if (baseline_of.empty()) baseline_of = straight;
                else expect(straight == baseline_of, "WGA-341 a request that the other ship refuses buys the same on 1/2/4/8 workers");
            }
            for (const auto kind : {Creation::ship, Creation::whole, Creation::base, Creation::some, Creation::none, Creation::hero, Creation::nowhere}) for (const bool queued : {false, true}) {
                const auto straight = free_creation_contract(executor, kind, queued, 0);
                for (const unsigned reloads : {1U, 2U, 3U})
                    expect(free_creation_contract(executor, kind, queued, reloads) == straight,
                        "WGA-99/351 a free creation ends the same after a save and load at any point");
                auto& baseline_of = free_creation_baselines[2 * static_cast<std::size_t>(kind) + (queued ? 1U : 0U)];
                if (baseline_of.empty()) baseline_of = straight;
                else expect(straight == baseline_of, "WGA-99/351 a free creation ends the same on 1/2/4/8 workers");
            }
            for (const auto fact : {MagicFact::locked, MagicFact::unlocked, MagicFact::disabled, MagicFact::space_model, MagicFact::living_hero,
                    MagicFact::foreign}) for (const bool allowed : {false, true}) {
                const auto straight = magic_admission_contract(executor, fact, allowed, 0);
                for (const unsigned reloads : {1U, 2U, 4U, 7U})
                    expect(magic_admission_contract(executor, fact, allowed, reloads) == straight,
                        "WGA-60/253 a magic plan is allowed or refused the same after a save and load at any point");
                auto& baseline_of = magic_admission_baselines[2 * static_cast<std::size_t>(fact) + (allowed ? 1U : 0U)];
                if (baseline_of.empty()) baseline_of = straight;
                else expect(straight == baseline_of, "WGA-60/253 a magic plan is allowed or refused the same on 1/2/4/8 workers");
            }
            for (const auto kind : {Hidden::route, Hidden::planet, Hidden::view}) for (const bool pair : {false, true}) for (const bool queued : {false, true}) {
                const auto straight = hidden_ship_contract(executor, kind, pair, queued, 0);
                for (const unsigned reloads : {1U, 2U, 4U, 7U})
                    expect(hidden_ship_contract(executor, kind, pair, queued, reloads) == straight,
                        "WGA-164 a plan gets its hidden ship the same after a save and load at any point");
                auto& baseline_of = hidden_ship_baselines[4 * static_cast<std::size_t>(kind) + (pair ? 2U : 0U) + (queued ? 1U : 0U)];
                if (baseline_of.empty()) baseline_of = straight;
                else expect(straight == baseline_of, "WGA-164 a plan gets its hidden ship the same on 1/2/4/8 workers");
            }
            for (const unsigned way : {0U, 1U}) for (const bool two : {false, true}) {
                const auto straight = returned_ship_contract(executor, way, two, 0);
                for (unsigned reloads = 1; reloads < 8; ++reloads)
                    expect(returned_ship_contract(executor, way, two, reloads) == straight,
                        "WGA-341 a request whose ship came back waits the same after a save and load at any point");
                auto& baseline_of = returned_ship_baselines[2 * way + (two ? 1U : 0U)];
                if (baseline_of.empty()) baseline_of = straight;
                else expect(straight == baseline_of, "WGA-341 a request whose ship came back waits the same on 1/2/4/8 workers");
            }
            for (const auto kind : {LostShip::shared, LostShip::alone, LostShip::pair, LostShip::drained, LostShip::triple}) for (unsigned loss = 0; loss < 3; ++loss) {
                if (kind == LostShip::drained && loss != 0) continue; // its first ship is lost before the calls
                const auto straight = lost_ship_contract(executor, kind, loss, 0);
                for (const unsigned reloads : {1U, 2U, 4U, 8U, 16U, 31U})
                    expect(lost_ship_contract(executor, kind, loss, reloads) == straight,
                        "WGA-341 a request for a lost ship waits or buys the same after a save and load at any point");
                auto& baseline_of = lost_ship_baselines[3 * static_cast<std::size_t>(kind) + loss];
                if (baseline_of.empty()) baseline_of = straight;
                else expect(straight == baseline_of, "WGA-341 a request for a lost ship waits or buys the same on 1/2/4/8 workers");
            }
            for (unsigned loss = 0; loss < 3; ++loss) {
                const auto straight = lost_ship_contract(executor, LostShip::shared, loss, 0, true);
                for (const unsigned reloads : {1U, 2U, 4U, 8U, 16U, 31U})
                    expect(lost_ship_contract(executor, LostShip::shared, loss, reloads, true) == straight,
                        "WGA-341/521 a request for a lost ship meets the planet queues the same after a save and load at any point");
                if (queued_loss_baselines[loss].empty()) queued_loss_baselines[loss] = straight;
                else expect(straight == queued_loss_baselines[loss], "WGA-341/521 a lost ship and the planet queues agree on 1/2/4/8 workers");
            }
            for (const bool queued : {false, true}) for (const bool present : {true, false}) for (const bool escort_first : {false, true}) {
                const auto straight = shared_ship_contract(executor, present, 0, escort_first, queued);
                for (unsigned reloads = 1; reloads < 8; ++reloads)
                    expect(shared_ship_contract(executor, present, reloads, escort_first, queued) == straight,
                        "WGA-341 a shared ship is given out and bought the same after a save and load at any point");
                auto& baseline_of = shared_ship_baselines[(queued ? 4U : 0U) + (present ? 2U : 0U) + (escort_first ? 1U : 0U)];
                if (baseline_of.empty()) baseline_of = straight;
                else expect(straight == baseline_of, "WGA-341 a shared ship is given out and bought the same on 1/2/4/8 workers");
            }
            const auto pending_switch = pending_invasion_switch_contract(executor);
            if (pending_switch_baseline.empty()) pending_switch_baseline = pending_switch;
            else expect(pending_switch == pending_switch_baseline, "pending-invasion switch equals on 1/2/4/8 workers");
            const auto prepared_content_trace = indexed_selection_contract(executor);
            if (indexed_selection_baseline.empty()) indexed_selection_baseline = prepared_content_trace;
            else expect(prepared_content_trace == indexed_selection_baseline, "indexed selection preparation equals at 1/2/4/8 workers");
            const auto force_trace = sparse_force_work_contract(executor);
            if (sparse_force_baseline.empty()) sparse_force_baseline = force_trace;
            else expect(force_trace == sparse_force_baseline, "sparse/full force equality at 1/2/4/8 workers");
            const auto frontier = frontier_rebind_contract(executor, false);
            expect(frontier == frontier_rebind_contract(executor, true),
                "two-player economic frontier continuation equals straight and restored execution");
            if (frontier_baseline.empty()) frontier_baseline = frontier;
            else expect(frontier == frontier_baseline, "two-player frontier equality at 1/2/4/8 workers");
            for (unsigned scenario = 0; scenario < assembly_baselines.size(); ++scenario) {
                const auto trace = [&] {
                    try {
                        const auto trace = assembly_contract(executor, scenario);
                        if (scenario == 12 || scenario == 13) expect(trace == assembly_contract(executor, scenario, false),
                            "full and sparse native launch/split answers and restored continuation are identical");
                        return trace;
                    }
                    catch (const std::exception& error) {
                        throw std::runtime_error("assembly scenario=" + std::to_string(scenario)
                            + " workers=" + std::to_string(count) + ": " + error.what());
                    }
                }();
                if (assembly_baselines[scenario].empty()) assembly_baselines[scenario] = trace;
                else expect(assembly_baselines[scenario] == trace, "source0 assembly continuation equals on 1/2/4/8 workers");
            }
            for (unsigned launch_case = 0; launch_case < 3; ++launch_case) {
                const bool cross_planet = launch_case != 0;
                const bool partial = launch_case == 2;
                auto configured = setup();
                configured.players.push_back({2, 2, 0});
                configured.seats = {{{1}, 1, gc::SeatKind::ai, 0, true, 0}};
                auto neutral_account = configured.player_economy->players.front(); neutral_account.player = 2;
                configured.player_economy->players.push_back(neutral_account);
                configured.fiscal->players.push_back({2, false, f(1)});
                auto neutral_production = configured.production->players.front(); neutral_production.player = 2;
                configured.production->players.push_back(neutral_production);
                configured.fleet_control->types.front().transport = true;
                configured.control.emplace();
                configured.control->change_seconds = f(7);
                configured.control->players = {{1, false, true, 1}, {2, true, false, 2}};
                configured.control->relations = {{1, 1, true}, {1, 2, false}, {2, 1, false}, {2, 2, true}};
                configured.control->types = {{100, 0, false, true}};
                configured.control->max_ground_forces = 10;
                configured.fleets = {{30, 1, 10, {{31, 100}}}};
                gc::ControlPlanet surface; surface.planet = 10; surface.type = 1000;
                surface.surface_accessible = true; surface.ground_base = {1, 1};
                surface.landed = {{40, 100, 1}};
                if (!cross_planet) surface.landed.push_back({41, 100, 1});
                configured.control->planets.push_back(surface);
                if (cross_planet) {
                    configured.planets.push_back({20, {}, 1});
                    configured.fiscal->planets.push_back({20, {}});
                    auto producer = configured.production->planets.front(); producer.planet = 20;
                    configured.production->planets.push_back(std::move(producer));
                    surface.planet = 20; surface.landed = {{41, 100, 1}};
                    configured.control->planets.push_back(surface);
                    if (partial) {
                        configured.fleets.push_back({50, 2, 20, {{51, 100}}});
                        configured.control->planets.front().landed.push_back({42, 100, 1});
                    }
                }
                auto session = must(gc::GalacticSession::create(configured)); Owner launched(session, executor);
                if (cross_planet) {
                    const auto& control = *session.snapshot()->control();
                    const auto source = std::find_if(control.state.begin(), control.state.end(), [](const auto& row) { return row.planet == 20; });
                    expect(source != control.state.end() && source->blockaded == partial,
                        "later launch source has the actual expected native blockade state");
                    if (partial) {
                        const auto refused = must(session.launch_native_transport(1, 41, 0));
                        expect(!refused.admitted && refused.reason == gc::GalacticRejectReason::movement_blocked,
                            "later refusal is a genuine blockade with an unspecified local target");
                    }
                }
                must(launched.engine->allocate_galactic_goal(1, 0, launched.engine->target_of_object(10)->id));
                expect(ai::EngineContractAccess::selected_reservation(*launched.engine), "native launch fixture selects a real plan");
                auto& player = ai::EngineContractAccess::player(*launched.engine); player.next_function = player.functions.size();
                must(launched.engine->service_galactic_system(1, ga::Service::goals, launched.scripts, launched.sequence));
                ai::GoalStateContributor state(launched.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
                must(state.capture());
                auto& force = ai::EngineContractAccess::force(*launched.engine);
                {
                    const auto write = launched.engine->native_record_scope();
                    launched.engine->native_record_changed(player.player, 21, force.id);
                    launched.engine->mark_native_state_changed();
                    force.units = {40, 41}; force.types = {100, 100};
                    force.galactic_fleet = 30;
                    force.sources = {0, 0}; force.producers = {0, 0}; force.pool_tokens = {0, 0};
                    if (partial) {
                        force.units.push_back(42); force.types.push_back(100);
                        force.sources.push_back(0); force.producers.push_back(0); force.pool_tokens.push_back(0);
                    }
                }
                record_digest_contract(state, "launch fixture publishes its retained roster before admission");
                launched.actions->bind_admission_gate([] { return false; });
                auth::ServiceReport report; auth::ScriptCommand command;
                command.issuer = launched.engine->plan(force.plan)->instance; command.sequence = 91; command.verb = ai::verb_ai;
                command.arguments = {auth::Value::text("galactic_launch"), auth::Value{auth::Handle{ai::handle_taskforce, force.id}}};
                const auto block_id = ai::block_id(command.issuer, command.sequence);
                report.commands.push_back(std::move(command)); must(launched.engine->after_service(report));
                const auto fleet = launched.actions->containing_fleet(1, 40);
                const auto second = launched.actions->containing_fleet(1, 41);
                const auto retained = partial ? fleet : second;
                auto& block = ai::EngineContractAccess::retained_block(*launched.engine, block_id);
                expect(fleet && *fleet >= launched.world->next_entity_id() && *fleet < session.next_entity_id()
                    && retained && *retained < session.next_entity_id() && force.galactic_fleet == *retained,
                    "native launch retains a real fleet allocated beyond the bound perception frontier"
                        " (partial=" + std::to_string(partial) + ", fleet=" + std::to_string(fleet.value_or(0))
                        + ", copied=" + std::to_string(launched.world->next_entity_id()) + ", live=" + std::to_string(session.next_entity_id()) + ")");
                expect(block.finished && block.galactic_actor == (partial ? 0 : *retained)
                    && (partial ? !second : second && second != fleet),
                    "WGA-486 unspecified local launches retain actual distinct fleets; WGA-227 preserves partial effects");
                const auto snapshot = session.snapshot();
                const auto first_row = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& row) { return row.id == *fleet; });
                expect(first_row != snapshot->fleets().end() && first_row->orbit == 10 && first_row->members.size() == 1,
                    "first transport launches at its own source planet");
                expect(launched.actions->containing_fleet(1, 31) == 30 && *fleet != 30,
                    "preexisting retained fleet is not imposed as a launch target");
                if (!partial) {
                    const auto second_row = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& row) { return row.id == *second; });
                    expect(second_row != snapshot->fleets().end() && second_row->orbit == (cross_planet ? 20U : 10U)
                        && second_row->members.size() == 1, "second transport uses its own parent without cross-planet gathering");
                } else {
                    expect(!launched.actions->containing_fleet(1, 42), "later refusal stops before an otherwise launchable third member");
                }
                must(state.capture()); // Before the next perception bind, including partial admission.
                ai::EngineContractAccess::force_fleet(*launched.engine, force, session.next_entity_id());
                record_digest_contract(state, "invalid fleet identity remains represented by native records");
                expect(!state.capture(), "TaskForce identity at the live unissued frontier still refuses");
                ai::EngineContractAccess::force_fleet(*launched.engine, force, *retained);
                ai::EngineContractAccess::block_actor(*launched.engine, block, session.next_entity_id());
                record_digest_contract(state, "invalid block actor remains represented by native records");
                expect(!state.capture(), "block identity at the live unissued frontier still refuses");
                ai::EngineContractAccess::block_actor(*launched.engine, block, partial ? 0 : *retained);
                const auto saved = must(state.capture()); must(state.restore(saved));
                const auto native_saved = must(launched.actions->capture()); must(launched.actions->restore(native_saved));
                expect(must(state.capture()).components == saved.components,
                    "same-frame native identities retain exact goal-state continuation before the next bind");
                expect(must(launched.actions->capture()).components == native_saved.components,
                    "per-parent launch native state round trips exactly");
                ga::ActionRequest continued; continued.kind = ga::ActionKind::launch; continued.player = 1;
                continued.object = *retained; continued.members = partial ? std::vector<eawr::sim::EntityId>{40, 41, 42}
                    : std::vector<eawr::sim::EntityId>{40, 41};
                const auto before_continuation = session.state_sha256();
                const auto repeated = must(launched.actions->admit(continued));
                expect(repeated.admitted == !partial && repeated.request == (partial ? 0 : *retained)
                    && session.state_sha256() == before_continuation,
                    "restored launch continuation preserves actual fleets and a later blockade without duplicate effects");
                const auto trace = session.state_sha256() + must(state.state_hash()) + must(launched.actions->state_hash());
                auto& identity_baseline = native_identity_baselines.at(launch_case);
                if (identity_baseline.empty()) identity_baseline = trace;
                else expect(trace == identity_baseline, "native launch identity continuation matches on 1/2/4/8 workers");
            }
            for (const auto quote : {75, 250}) {
                auto ground_session = must(gc::GalacticSession::create(setup())); Owner ground(ground_session, executor);
                auto& facts = ground.facts->types.at(100);
                facts.base = true; facts.channel = gc::ProductionDomain::ground;
                facts.build_seconds = ai::real(120);
                facts.instance_allowed = false; facts.instance_remaining = 0;
                facts.target_cost = ai::real(quote); facts.target_build_seconds = ai::real(1);
                ground.facts->producers.clear();
                must(ground.engine->allocate_galactic_goal(1, 0, ground.engine->target_of_object(10)->id));
                const auto selected = ai::EngineContractAccess::selected_reservation(*ground.engine);
                expect(selected == (quote == 75),
                    "WGA-482 ground base admission uses target quote despite raw cost, instance denial and zero structure slots");
                if (selected) {
                    const auto& potential = *ai::EngineContractAccess::player(*ground.engine).proposed.front().potential;
                    expect(potential.units == std::vector<gc::TypeId>{100} && potential.producers == std::vector<eawr::sim::EntityId>{10}
                        && potential.cost == ai::real(100),
                        "WGA-482 ground base uses the target producer and retains the separate raw roster cost");
                }
            }
            {
                auto preference_session = must(gc::GalacticSession::create(setup())); Owner preference(preference_session, executor);
                ai::EngineContractAccess::base_preference_fixture(*preference.engine);
                auto& base = preference.facts->types.at(100); base.base = true;
                base.build_seconds = ai::real(120); base.target_cost = ai::real(100); base.target_build_seconds = ai::real(1);
                auto mobile = base; mobile.base = false; mobile.build_seconds = ai::real(1);
                preference.facts->types.emplace(200, mobile);
                auto& producer = preference.facts->producers.front(); producer.type = 200; producer.build_seconds = f(2);
                must(preference.engine->allocate_galactic_goal(1, 0, preference.engine->target_of_object(10)->id));
                expect(ai::EngineContractAccess::selected_reservation(*preference.engine)
                    && ai::EngineContractAccess::player(*preference.engine).proposed.front().potential->units == std::vector<gc::TypeId>{100},
                    "WGA-482 negative raw base time wins over a mobile candidate with positive excess despite appearing second");
            }
            {
                // HA-01/HA-04: an explicit named team stays ordinary when extra hero attach
                // is denied. Poisoned attach-only facts cannot veto it or change its RNG/state.
                for (const auto stage : {false, true}) {
                    auto hero_session = must(gc::GalacticSession::create(setup())); Owner hero(hero_session, executor);
                    auto& facts = hero.facts->types.at(100);
                    facts.hero = stage; facts.hero_containment_allowed = false;
                    facts.hero_weight = ai::real(-1000); facts.escort_weight = ai::real(-1000);
                    facts.hero_minimum_cost = ai::real(5000); facts.hero_maximum_cost = ai::real(1);
                    hero.facts->attachment_allowed = {{false, false}};
                    must(hero.engine->allocate_galactic_goal(1, 0, hero.engine->target_of_object(10)->id));
                    expect(ai::EngineContractAccess::selected_reservation(*hero.engine),
                        "HA-01/HA-04 explicit named hero teams ignore extra-attach denial and use neutral hero weight");
                    const auto& potential = *ai::EngineContractAccess::player(*hero.engine).proposed.front().potential;
                    expect(potential.units == std::vector<gc::TypeId>{100}, "explicit named team fills its required slot");
                    ai::GoalStateContributor saved(hero.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
                    const auto trace = must(saved.state_hash()) + must(hero.actions->state_hash());
                    if (named_team_baseline.empty()) named_team_baseline = trace;
                    else expect(trace == named_team_baseline,
                        "denied attach is identical to ordinary selection, including RNG and complete native state on 1/2/4/8 workers");
                }
                {
                    auto allowed_session = must(gc::GalacticSession::create(setup())); Owner allowed(allowed_session, executor);
                    auto& facts = allowed.facts->types.at(100); facts.hero = true;
                    facts.hero_containment_allowed = false;
                    allowed.facts->attachment_allowed = {{true, false}};
                    must(allowed.engine->allocate_galactic_goal(1, 0, allowed.engine->target_of_object(10)->id));
                    expect(!ai::EngineContractAccess::selected_reservation(*allowed.engine),
                        "HA-03 allowed hero attachment still enforces the qualified hero admission gates");
                }
                for (const bool running : {false, true}) {
                    // WGA-489: the hero's type has no script. Its live object is refused only while its own script runs.
                    auto configured = setup(); configured.fleets = {{30, 1, 10, {{31, 100}}}};
                    auto live_session = must(gc::GalacticSession::create(configured)); Owner live(live_session, executor, true);
                    ai::EngineContractAccess::staging_fixture(*live.engine);
                    live.facts->freestore.push_back({31, {}, false, 100, false, running});
                    live.facts->attachment_allowed = {{true, false}};
                    must(live.engine->allocate_galactic_goal(1, 0, live.engine->target_of_object(10)->id));
                    expect(ai::EngineContractAccess::selected_reservation(*live.engine) != running,
                        "WGA-489 a live hero is refused only while its own object script runs");
                }
                {
                    // WGA-489: a company's first child is its hero; a plain unit is its own.
                    ai::GalacticSelectionContent heroes;
                    const auto add = [&](gc::TypeId id, bool hero, bool company, std::string script) {
                        ai::GalacticSelectionContentType type; type.value.hero = hero; type.company = company;
                        type.lua_script = std::move(script); heroes.types.emplace(id, std::move(type));
                    };
                    add(1, true, true, ""); add(2, true, false, "HERO_AI"); add(3, false, false, "GUARD_AI"); add(4, true, true, "");
                    const auto census = [](eawr::sim::EntityId id, gc::TypeId type, eawr::sim::EntityId container) {
                        gc::CensusObject row; row.id = id; row.original_type = row.current_type = type; row.container = container; return row;
                    };
                    const std::vector<gc::CensusObject> actors{census(10, 1, 0), census(11, 2, 10), census(12, 3, 10), census(20, 4, 0),
                        census(21, 3, 20), census(22, 2, 20), census(30, 2, 0), census(40, 1, 0), census(41, 2, 40)};
                    const std::vector<gc::MovementContents> held{{10, {{11, 2}, {12, 3}}}, {20, {{21, 3}, {22, 2}}}, {40, {{41, 2}}}};
                    const auto holders = ai::hero_script_holders(heroes, actors, held, [](eawr::sim::EntityId id) { return id != 41; });
                    expect(holders == std::vector<eawr::sim::EntityId>{10, 11, 22, 30},
                        "WGA-489 only a first child that is a scripted hero answers for its container, and an ended script does not");
                }
                {
                    auto configured = setup(); configured.fleets = {{30, 1, 10, {{31, 101}}}};
                    configured.fleet_control->types.push_back({101, false, true, false});
                    auto extra_session = must(gc::GalacticSession::create(configured)); Owner extra(extra_session, executor, true);
                    ai::EngineContractAccess::staging_fixture(*extra.engine);
                    auto extra_type = extra.facts->types.at(100); extra_type.hero = true;
                    extra_type.hero_containment_allowed = true; extra_type.hero_weight = ai::real(1000);
                    extra.facts->types.emplace(101, extra_type);
                    extra.facts->freestore.push_back({31, {}, false, 101, false});
                    extra.facts->attachment_allowed = {{false, false}};
                    expect(extra.host->view->find(31) && extra.host->view->find(31)->owner == 1,
                        "extra-attach regression supplies a live owned hero candidate");
                    must(extra.engine->allocate_galactic_goal(1, 0, extra.engine->target_of_object(10)->id));
                    expect(ai::EngineContractAccess::selected_reservation(*extra.engine)
                        && ai::EngineContractAccess::player(*extra.engine).proposed.front().potential->units == std::vector<gc::TypeId>{100},
                        "HA-01 denied extra hero does not join a team that never names it");
                }
                ai::GalacticSelectionContentType candidate;
                candidate.lua_script = "UNIT_AI";
                expect(!ai::galactic_hero_stage_applies(candidate), "an ordinary unit script does not identify a hero");
                candidate.value.hero = candidate.named_hero = true;
                expect(!ai::galactic_hero_stage_applies(candidate), "WGA-489 an object script name alone gives a hero's type no script");
                candidate.type_script = true;
                expect(ai::galactic_hero_stage_applies(candidate), "WGA-489 a hero type with its own script uses the hero stage");
                candidate.type_script = false;
                candidate.special_weapon = true;
                expect(ai::galactic_hero_stage_applies(candidate), "special weapons retain their separate admission rule");
            }
            for (const auto two_teams : {false, true}) {
                auto base_session = must(gc::GalacticSession::create(setup())); Owner base(base_session, executor);
                ai::EngineContractAccess::base_fixture(*base.engine, two_teams);
                auto facts = base.facts->types.at(100); facts.base = true; facts.channel = gc::ProductionDomain::space;
                facts.target_cost = ai::real(100); facts.target_build_seconds = ai::real(1);
                base.facts->types.clear(); base.facts->types.emplace(200, facts);
                base.facts->proposal_substitutions = {{100, 200}, {101, 200}};
                base.facts->producers.clear(); // Base work must use the target quote, without a mobile producer.
                must(base.engine->allocate_galactic_goal(1, 0, base.engine->target_of_object(10)->id));
                expect(ai::EngineContractAccess::selected_reservation(*base.engine),
                    "WGA-481 substituted base is selected using target admission even with zero special-structure slots");
                const auto& selected_base = *ai::EngineContractAccess::player(*base.engine).proposed.front().potential;
                expect(selected_base.units == std::vector<gc::TypeId>(two_teams ? 2U : 1U, 200)
                    && std::all_of(selected_base.producers.begin(), selected_base.producers.end(), [](auto id) { return id == 10; }),
                    "WGA-481 retained roster and production use the resolved base identity and goal planet");
                if (two_teams) expect(std::set(selected_base.team_of_unit.begin(), selected_base.team_of_unit.end()).size() == 2,
                    "WGA-481 proposal dedup preserves both authored team bindings for colliding aliases");
            }
            for (const bool carried : {false, true}) {
                // WGA-510: a type that only a carrier of the authored type can supply is selected through the carrier, bound to the
                // team of the type that pulled it in; without the carrier list nothing in the plan can be built.
                auto session = must(gc::GalacticSession::create(setup())); Owner carrier(session, executor);
                ai::EngineContractAccess::carrier_fixture(*carrier.engine);
                carrier.facts->types.emplace(102, carrier.facts->types.at(100));
                carrier.facts->types.at(102).garrisons = {{100, gc::ProductionDomain::space}};
                auto producer = carrier.facts->producers.front(); producer.type = 102;
                carrier.facts->producers = {producer};
                if (carried) carrier.facts->proposal_carriers = {{100, {102}}};
                must(carrier.engine->allocate_galactic_goal(1, 0, carrier.engine->target_of_object(10)->id));
                const auto reserved = ai::EngineContractAccess::selected_reservation(*carrier.engine);
                expect(static_cast<bool>(reserved) == carried, "WGA-510 a carrier of an authored type is proposed only when the carrier list names it");
                if (carried) {
                    const auto& selected = *ai::EngineContractAccess::player(*carrier.engine).proposed.front().potential;
                    expect(selected.units == std::vector<gc::TypeId>{102} && selected.team_of_unit == std::vector<std::size_t>{0},
                        "WGA-510 the carrier joins the team of the authored type that pulled it in");
                }
            }
            {
                // WGA-443: the plan wants two to four small ships and may take one capital ship, and only the capital ship can be
                // built. The squadrons it brings fill the small team, so the plan stands on that one ship.
                struct Fleet { std::vector<gc::TypeId> brought; std::int32_t minimum_size; bool valid; const char* rule; };
                for (const auto& row : {
                        Fleet{{100, 100, 100}, 0, true, "three squadrons meet a minimum of two and the required category"},
                        Fleet{{100}, 0, false, "one squadron does not meet a minimum of two"},
                        Fleet{{}, 0, false, "a capital ship without squadrons does not fill the small team"},
                        Fleet{{101, 101, 101}, 0, false, "squadrons of a type the team does not name join no team"},
                        Fleet{{100, 100, 100}, 4, true, "the ship and its squadrons all count for the force's minimum size"},
                        Fleet{{100, 100}, 4, false, "the ship and two squadrons are three, below a minimum size of four"},
                        Fleet{{100, 100, 100, 100, 100}, 6, false, "a squadron beyond the team's maximum counts nowhere"}}) {
                    auto session = must(gc::GalacticSession::create(setup())); Owner fleet(session, executor);
                    ai::EngineContractAccess::fleet_fixture(*fleet.engine, row.minimum_size);
                    auto ship = fleet.facts->types.at(100); ship.cost = ai::real(150);
                    for (const auto type : row.brought) ship.garrisons.push_back({type, gc::ProductionDomain::space});
                    fleet.facts->types.emplace(102, ship);
                    auto producer = fleet.facts->producers.front(); producer.type = 102; producer.cost = f(150);
                    fleet.facts->producers = {producer}; fleet.facts->proposal_carriers = {{100, {102}}};
                    must(fleet.engine->allocate_galactic_goal(1, 0, fleet.engine->target_of_object(10)->id));
                    const bool selected = ai::EngineContractAccess::selected_reservation(*fleet.engine);
                    const auto& plan = *ai::EngineContractAccess::player(*fleet.engine).proposed.front().potential;
                    expect(selected == row.valid && plan.units == std::vector<gc::TypeId>{102}, std::string("WGA-443: ") + row.rule);
                }
            }
            {
                // WGA-443: the only ship that can be built is proposed for a squadron it does not bring at this tech level, so it
                // fills no team. Only money ends the buying. Each ship takes a second and brings in two credits more, but income
                // counts no further than the goal's time limit of 30 seconds: 10 + 2 x 30 pays for 70 ships.
                auto limited = data(); limited.goals.at("GOAL").time_limit = ai::real(30);
                struct Idle { std::int32_t cost, income; bool percentage; std::size_t bought; const char* rule; };
                for (const auto& row : {
                        Idle{3, 0, false, 3, "a ship that fills no team is bought again while the money lasts"},
                        Idle{1, 2, false, 70, "projected income counts up to the goal's time limit"},
                        Idle{1, 2, true, 70, "the same for a percentage team whose members cost nothing"}}) {
                    auto session = must(gc::GalacticSession::create(setup())); Owner idle(session, executor, false, limited);
                    if (row.percentage) ai::EngineContractAccess::percentage_fixture(*idle.engine);
                    else ai::EngineContractAccess::carrier_fixture(*idle.engine);
                    auto ship = idle.facts->types.at(100); ship.cost = ai::real(row.cost);
                    ship.garrisons = {{row.percentage ? gc::TypeId{100} : gc::TypeId{101}, gc::ProductionDomain::space}};
                    idle.facts->types.emplace(102, ship);
                    auto producer = idle.facts->producers.front(); producer.type = 102; producer.cost = f(row.cost);
                    idle.facts->producers = {producer}; idle.facts->proposal_carriers = {{100, {102}}};
                    must(idle.engine->allocate_galactic_goal(1, 0, idle.engine->target_of_object(10)->id));
                    auto money = idle.funding->state();
                    money.at(1).categories.at(1).available_cash = f(10); money.at(1).categories.at(1).available_income = f(row.income);
                    must(idle.funding->restore(std::move(money)));
                    const auto plan = ai::EngineContractAccess::selection(*idle.engine);
                    expect(plan.units == std::vector<gc::TypeId>(row.bought, 102) && !plan.valid,
                        std::string("WGA-443: ") + row.rule);
                }
            }
            {
                // The hang guard (WGA-443), not a rule of the original: the same ship without a time limit. Each one brings in more
                // than it costs, so the original would choose for ever. Ours stops, keeps no plan and names it once. The limit is
                // lowered here, since the real one would only take longer.
                auto session = must(gc::GalacticSession::create(setup())); Owner endless(session, executor);
                ai::EngineContractAccess::carrier_fixture(*endless.engine);
                ai::EngineContractAccess::hang_guard_limit(*endless.engine, 256);
                auto ship = endless.facts->types.at(100); ship.cost = ai::real(1);
                ship.garrisons = {{101, gc::ProductionDomain::space}};
                endless.facts->types.emplace(102, ship);
                auto producer = endless.facts->producers.front(); producer.type = 102; producer.cost = f(1);
                endless.facts->producers = {producer}; endless.facts->proposal_carriers = {{100, {102}}};
                must(endless.engine->allocate_galactic_goal(1, 0, endless.engine->target_of_object(10)->id));
                auto money = endless.funding->state();
                money.at(1).categories.at(1).available_cash = f(10); money.at(1).categories.at(1).available_income = f(2);
                must(endless.funding->restore(std::move(money)));
                for (const bool first : {true, false}) {
                    const auto plan = ai::EngineContractAccess::selection(*endless.engine);
                    expect(plan.units.empty() && !plan.valid, "the hang guard ends a selection without an end and keeps no plan");
                    expect(endless.engine->take_endless_selections() == (first ? std::set<std::string>{"FIXTURE"} : std::set<std::string>{}),
                        "the hang guard names a plan once");
                    expect(!ai::EngineContractAccess::stopped_selection(*endless.engine),
                        "#13232 a stopped selection that drew random scores is not remembered");
                }
            }
            {
                // #13232, our own rule: a plan that weighs its target draws nothing while it chooses. Once stopped, it does not run
                // again until something it reads has changed. A run that is stopped leaves a new record, so the same record after a
                // selection means that nothing ran.
                using Access = ai::EngineContractAccess;
                const auto prepare = [](Owner& owner, bool free_store) {
                    Access::carrier_fixture(*owner.engine); Access::weigh_target(*owner.engine, free_store);
                    Access::hang_guard_limit(*owner.engine, 256);
                    auto ship = owner.facts->types.at(100); ship.cost = ai::real(1); // carries nothing at this tech level
                    owner.facts->types.emplace(102, ship);
                    auto producer = owner.facts->producers.front(); producer.type = 102; producer.cost = f(1);
                    owner.facts->producers = {producer}; owner.facts->proposal_carriers = {{100, {102}}};
                    must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
                };
                const auto money = [](Owner& owner, int cash, int income) {
                    auto state = owner.funding->state();
                    state.at(1).categories.at(1).available_cash = f(cash); state.at(1).categories.at(1).available_income = f(income);
                    must(owner.funding->restore(std::move(state)));
                };
                {
                    auto session = must(gc::GalacticSession::create(setup())); Owner owner(session, executor);
                    prepare(owner, false); money(owner, 10, 2);
                    const auto refused = [&] {
                        const auto plan = Access::selection(*owner.engine);
                        return plan.units.empty() && !plan.valid;
                    };
                    const auto stream = Access::stream_state(*owner.engine);
                    expect(refused(), "#13232 the hang guard stops the plan");
                    const auto first = Access::stopped_selection(*owner.engine);
                    expect(first && refused() && Access::stopped_selection(*owner.engine) == first,
                        "#13232 the next cycle refuses the stopped plan without a second run");
                    expect(Access::stream_state(*owner.engine) == stream, "#13232 neither the run nor the refusal moves the random stream");
                    // A load forgets the record. The selection then runs again and leaves the same state as the game that remembers.
                    ai::GoalStateContributor codec(owner.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
                    const auto saved = must(codec.capture());
                    const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
                    const auto resume = [&] {
                        must(owner.engine->begin_galactic_barrier(*owner.world, {}, owner.scripts, owner.sequence, selected, &executor));
                        expect(refused(), "#13232 the stopped plan stays refused");
                        return must(codec.state_hash());
                    };
                    const auto remembering = resume();
                    expect(Access::stopped_selection(*owner.engine) == first, "#13232 a new barrier alone changes nothing the selection reads");
                    must(codec.restore(saved)); owner.engine->set_galactic_funding(owner.funding);
                    expect(!Access::stopped_selection(*owner.engine), "#13232 the record is not saved");
                    expect(resume() == remembering, "#13232 a loaded game decides as the game that remembers");
                    expect(Access::stopped_selection(*owner.engine) && Access::stopped_selection(*owner.engine) != first,
                        "#13232 the loaded game ran the selection again");
                    if (stopped_selection_baseline.empty()) stopped_selection_baseline = remembering;
                    else expect(remembering == stopped_selection_baseline, "#13232 a remembered refusal is the same on 1/2/4/8 workers");
                    // Now the ship brings the squadron the plan asks for: the plan runs again and stands.
                    owner.facts->types.at(102).garrisons = {{100, gc::ProductionDomain::space}};
                    const auto plan = Access::selection(*owner.engine);
                    expect(plan.valid && plan.units == std::vector<gc::TypeId>{102} && !Access::stopped_selection(*owner.engine),
                        "#13232 a changed input runs the plan again, and a plan that stands is not held back");
                }
                {
                    // Eight stopped selections are remembered. A ninth drops the first one, which then runs again and is refused as
                    // before. Two teams name type 100, so each selection draws a team start; every one begins at the same seed.
                    auto session = must(gc::GalacticSession::create(setup())); Owner owner(session, executor);
                    prepare(owner, false); money(owner, 10, 2);
                    Access::two_equal_teams(*owner.engine); Access::plan_copies(*owner.engine, 9);
                    const auto choose = [&](std::size_t plan) {
                        const auto chosen = Access::selection_of(*owner.engine, plan, 7);
                        expect(chosen.units.empty() && !chosen.valid, "#13232 a stopped plan is refused, remembered or not");
                        return Access::stream_state(*owner.engine);
                    };
                    const auto held = [&] {
                        std::vector<std::size_t> plans;
                        for (const auto& row : Access::player(*owner.engine).stopped_selections) plans.push_back(std::get<0>(row.first));
                        return plans;
                    };
                    const auto stream = choose(0);
                    expect(stream != 7, "#13232 the selection draws a team start");
                    for (std::size_t plan = 1; plan < 8; ++plan) expect(choose(plan) == stream, "#13232 equal plans move the stream equally");
                    expect(held() == std::vector<std::size_t>{0, 1, 2, 3, 4, 5, 6, 7}, "#13232 eight stopped selections are remembered");
                    static_cast<void>(choose(8));
                    expect(held() == std::vector<std::size_t>{1, 2, 3, 4, 5, 6, 7, 8}, "#13232 the ninth drops the first");
                    const auto rows = Access::player(*owner.engine).stopped_selections;
                    for (std::size_t plan = 1; plan < 9; ++plan) expect(choose(plan) == stream, "#13232 a remembered refusal draws the same start");
                    expect(Access::player(*owner.engine).stopped_selections == rows, "#13232 the other eight are held without a second run");
                    expect(choose(0) == stream && held() == std::vector<std::size_t>{2, 3, 4, 5, 6, 7, 8, 0},
                        "#13232 the dropped one runs again, is refused from the same stream and enters as the newest");
                }
                {
                    auto session = must(gc::GalacticSession::create(setup())); Owner owner(session, executor);
                    prepare(owner, true); money(owner, 10, 2);
                    const auto see = [&](ai::Real health) {
                        auto view = std::make_shared<foc::detail::WorldView>(*owner.host->view);
                        std::erase_if(view->units, [](const auto& unit) { return unit.id == 21; });
                        foc::detail::ViewUnit unit; unit.id = 21; unit.owner = 1; unit.type = 102; unit.health = health;
                        view->units.push_back(unit); owner.host->view = view;
                    };
                    see(ai::real(1));
                    owner.facts->freestore = {{21, ai::real(0), false, 102, false}};
                    auto& ship = owner.facts->types.at(102);
                    const std::vector<std::pair<const char*, std::function<void()>>> changes{
                        {"cash", [&] { money(owner, 11, 2); }}, {"income", [&] { money(owner, 11, 3); }},
                        {"a production queue", [&] { owner.facts->producers.front().queue_seconds = f(1); }},
                        {"a build time", [&] { ship.build_seconds = ai::real(2); }},
                        {"the tech level", [&] { owner.facts->player_tech = 3; }},
                        {"learned survival", [&] { ship.survival_type = "SHIP"; Access::player(*owner.engine).unit_survival["SHIP"] = {1, 2}; }},
                        {"the target's strength", [&] { owner.facts->contrast = {{gc::ProductionDomain::space, 0, ai::real(1), false}}; }},
                        {"a free unit's health", [&] { see(ai::real(1) / ai::real(2)); }},
                        {"another goal's claim on a free unit", [&] { Access::player(*owner.engine).reserved[21] = 999; }},
                        {"a free unit", [&] { owner.facts->freestore.clear(); }}};
                    static_cast<void>(Access::selection(*owner.engine));
                    for (const auto& [name, change] : changes) {
                        const auto before = Access::stopped_selection(*owner.engine);
                        expect(before != nullptr, std::string("#13232 the plan is stopped before a change of ") + name);
                        static_cast<void>(Access::selection(*owner.engine));
                        expect(Access::stopped_selection(*owner.engine) == before, std::string("#13232 no second run before a change of ") + name);
                        change();
                        static_cast<void>(Access::selection(*owner.engine));
                        expect(Access::stopped_selection(*owner.engine) != before, std::string("#13232 the plan runs again after a change of ") + name);
                    }
                }
            }
            {
                // WGA-60: ship 102 is taken first and brings three of four fighters. Ship 103 may join the fighters' team or the
                // ships' team. It scores as a fighter (1/4, plus its own 1/2) wherever its start was drawn, so scout 104 (1) goes
                // second. The drawn start only decides which team 103 gets.
                auto session = must(gc::GalacticSession::create(setup())); Owner order(session, executor);
                ai::EngineContractAccess::team_order_fixture(*order.engine);
                auto ship = order.facts->types.at(100); ship.cost = ai::real(60);
                order.facts->types.emplace(104, ship);
                ship.survival = ai::real(1) / ai::real(2); order.facts->types.emplace(103, ship);
                ship.survival = ai::real(3); ship.garrisons.assign(3, {100, gc::ProductionDomain::space});
                order.facts->types.emplace(102, ship);
                auto producer = order.facts->producers.front(); producer.cost = f(60); order.facts->producers.clear();
                for (const gc::TypeId type : {102, 103, 104}) { producer.type = type; order.facts->producers.push_back(producer); }
                order.facts->proposal_carriers = {{100, {102, 103}}};
                must(order.engine->allocate_galactic_goal(1, 0, order.engine->target_of_object(10)->id));
                std::set<std::size_t> joined;
                for (int draw = 0; draw < 32; ++draw) {
                    const auto plan = ai::EngineContractAccess::selection(*order.engine);
                    expect(plan.units == std::vector<gc::TypeId>{102, 104, 103}, "WGA-60 a type scores by its first open team in plan order");
                    joined.insert(plan.team_of_unit.back());
                }
                expect(joined == std::set<std::size_t>{0, 1}, "WGA-60 the drawn start still decides the team a unit joins");
            }
            {
                // WGA-510: two teams name types with one carrier, and each needs one unit. The carrier counts for both teams, so one ship
                // with a squadron for each fills both. It is one ship: what it does not bring stays missing.
                struct Shared { std::vector<gc::TypeId> brought; std::int32_t minimum_size; bool valid; const char* rule; };
                for (const auto& row : {
                        Shared{{100, 101}, 2, true, "one carrier fills two teams with the squadrons they ask for"},
                        Shared{{100, 101}, 3, false, "the carrier takes no place of its own beside its two squadrons"},
                        Shared{{100}, 0, false, "a carrier does not fill the team whose squadron it does not bring"},
                        Shared{{101}, 0, false, "nor does it fill the first team with the second one's squadron"}}) {
                    auto session = must(gc::GalacticSession::create(setup())); Owner carrier(session, executor);
                    ai::EngineContractAccess::carrier_fixture(*carrier.engine);
                    ai::EngineContractAccess::second_carried_team(*carrier.engine, 1);
                    ai::EngineContractAccess::plan(*carrier.engine).taskforces.front().minimum_size = row.minimum_size;
                    auto ship = carrier.facts->types.at(100); ship.cost = ai::real(150); // the money buys one ship
                    for (const auto type : row.brought) ship.garrisons.push_back({type, gc::ProductionDomain::space});
                    carrier.facts->types.emplace(102, ship);
                    auto producer = carrier.facts->producers.front(); producer.type = 102; producer.cost = f(150);
                    carrier.facts->producers = {producer};
                    carrier.facts->proposal_carriers = {{100, {102}}, {101, {102}}};
                    must(carrier.engine->allocate_galactic_goal(1, 0, carrier.engine->target_of_object(10)->id));
                    const auto plan = ai::EngineContractAccess::selection(*carrier.engine);
                    expect(plan.units == std::vector<gc::TypeId>{102} && plan.valid == row.valid, std::string("WGA-510: ") + row.rule);
                }
            }
            {
                // WGA-510: each type of a team that proposes a ship adds an entry to the ship's list. Team A names 100 and 101, which
                // ship 102 both carries, so the list is A, A; when team B names the ship it is A, A, B. The one start is drawn from
                // that list, and nothing else is drawn. The money buys one ship, and a repeated entry counts nothing twice.
                struct Entries { bool named; std::size_t squadrons; std::int32_t minimum_size; bool valid; const char* rule; };
                for (const auto& row : {
                        Entries{false, 1, 1, true, "two types of one team draw from A, A"},
                        Entries{false, 1, 2, false, "a repeated entry does not count a squadron twice"},
                        Entries{false, 2, 2, true, "two squadrons of one type add no entry"},
                        Entries{true, 1, 2, true, "a second team that names the ship draws from A, A, B"},
                        Entries{true, 1, 3, false, "the ship and its squadron are two units"}}) {
                    auto session = must(gc::GalacticSession::create(setup())); Owner ship(session, executor);
                    ai::EngineContractAccess::carrier_fixture(*ship.engine);
                    auto& definition = ai::EngineContractAccess::plan(*ship.engine); definition.ignore_target = false;
                    auto& force = definition.taskforces.front(); force.minimum_size = row.minimum_size;
                    force.teams = {{1, 2, 0, false, {100, 101}}};
                    if (row.named) force.teams.push_back({0, 1, 0, false, {102}});
                    auto facts = ship.facts->types.at(100); facts.cost = ai::real(150);
                    facts.garrisons.assign(row.squadrons, {100, gc::ProductionDomain::space});
                    ship.facts->types.emplace(102, facts);
                    auto producer = ship.facts->producers.front(); producer.type = 102; producer.cost = f(150);
                    ship.facts->producers = {producer}; ship.facts->proposal_carriers = {{100, {102}}, {101, {102}}};
                    must(ship.engine->allocate_galactic_goal(1, 0, ship.engine->target_of_object(10)->id));
                    const std::vector<std::size_t> entries = row.named ? std::vector<std::size_t>{0, 0, 1} : std::vector<std::size_t>{0, 0};
                    std::set<std::int32_t> starts;
                    for (int draw = 0; draw < 32; ++draw) {
                        ai::AiRandom stream; stream.set_seed(ai::EngineContractAccess::stream_state(*ship.engine));
                        const auto start = stream.range(0, static_cast<std::int32_t>(entries.size()) - 1); starts.insert(start);
                        const auto plan = ai::EngineContractAccess::selection(*ship.engine);
                        expect(ai::EngineContractAccess::stream_state(*ship.engine) == stream.seed()
                            && plan.units == std::vector<gc::TypeId>{102} && plan.valid == row.valid
                            && plan.team_of_unit.front() == entries[static_cast<std::size_t>(start)], std::string("WGA-510: ") + row.rule);
                    }
                    expect(starts.size() == entries.size(), "WGA-510 every entry was drawn as the start");
                }
            }
            {
                // WGA-60/510: a plan file is read, its list resolved to types, and the plan chosen. A type that a team names again
                // stands in its list again, so its start is drawn from that many entries. A category is written out with each of
                // its types once. The team takes two units: a repeat fills no place, and buys and counts nothing.
                using Types = std::vector<gc::TypeId>;
                struct Written {
                    const char* row; Types types; std::vector<std::int32_t> draws; Types units; const char* rule;
                };
                for (const auto& row : {
                        Written{"Unit | Unit = 2", {100, 100}, {2}, {100, 100}, "a type written twice is two entries"},
                        Written{"Unit | Other | Unit = 2", {100, 101, 100}, {2}, {100, 101}, "also with another type between them"},
                        Written{"Unit | Other = 2", {100, 101}, {}, {100, 101}, "types written once draw nothing"},
                        Written{"Ships = 2", {100, 101}, {}, {100, 101}, "a category names each of its types once"},
                        Written{"Ships | Ships = 2", {100, 101}, {}, {100, 101}, "also when the category is written twice"},
                        Written{"Ships | Unit = 2", {100}, {}, {100, 100}, "beside a type a category is an unknown type name and adds nothing"}})
                for (const std::int32_t minimum_size : {2, 3}) {
                    auto session = must(gc::GalacticSession::create(setup())); Owner written(session, executor);
                    ai::EngineContractAccess::add_type(*written.engine, 101, "OTHER");
                    auto& content = written.host->setup.content; content.categories.emplace("SHIPS", 1);
                    for (auto& type : content.types) type.category_bits = 1;
                    for (const auto& type : content.types) written.host->types_by_name.emplace(type.name, &type);
                    const std::string script = "function Base_Definitions() Category = \"Goal\"; TaskForce = {{\"Main\", \"TaskForceRequired\", "
                        "\"MinimumTotalSize = " + std::to_string(minimum_size) + "\", \"" + row.row + "\"}} end\n"
                        "function DifficultyBasedMinPause(difficulty) return 1 end\n";
                    const auto catalog = must(ai::galactic_goals::load_plan_catalog({}, {{"data/scripts/ai/written.lua", script}}));
                    const auto read = must(ai::galactic_goals::materialize_plan_catalog(*written.host, catalog));
                    const auto& forces = read.plans.at(0).taskforces;
                    expect(forces.at(0).teams.size() == 1 && forces.at(0).teams.front().types == row.types, std::string("WGA-510: ") + row.rule);
                    auto& definition = ai::EngineContractAccess::plan(*written.engine);
                    definition.ignore_target = false; definition.taskforces = forces;
                    written.facts->types.at(100).cost = ai::real(10); written.facts->types.emplace(101, written.facts->types.at(100));
                    auto producer = written.facts->producers.front(); producer.cost = f(10); written.facts->producers = {producer};
                    producer.type = 101; written.facts->producers.push_back(producer);
                    must(written.engine->allocate_galactic_goal(1, 0, written.engine->target_of_object(10)->id));
                    for (int draw = 0; draw < 8; ++draw) {
                        ai::AiRandom stream; stream.set_seed(ai::EngineContractAccess::stream_state(*written.engine));
                        for (const auto entries : row.draws) static_cast<void>(stream.range(0, entries - 1));
                        const auto plan = ai::EngineContractAccess::selection(*written.engine);
                        std::vector<std::size_t> placed;
                        for (const auto& place : plan.places.value()) placed.push_back(place.unit);
                        expect(ai::EngineContractAccess::stream_state(*written.engine) == stream.seed(),
                            std::string("WGA-60 the start is drawn from the written entries: ") + row.rule);
                        expect(plan.units == row.units && placed == std::vector<std::size_t>{0, 1} && plan.cost == ai::real(20)
                            && plan.valid == (minimum_size == 2), std::string("WGA-510 a repeat counts, buys and places nothing: ") + row.rule);
                    }
                }
            }
            {
                // WGA-510: a fleet plan answers the same whether it lists its capital ships or its small ships first. The capital
                // ship is there already and is the only unit: it takes its own team's place, its squadrons take theirs, and it is
                // counted and sent once.
                for (const bool capital_first : {true, false}) for (const std::int32_t minimum_size : {4, 5}) {
                    auto session = must(gc::GalacticSession::create(setup())); Owner fleet(session, executor);
                    ai::EngineContractAccess::fleet_fixture(*fleet.engine, minimum_size);
                    auto& definition = ai::EngineContractAccess::plan(*fleet.engine); definition.allow_free_store = true;
                    if (capital_first) std::swap(definition.taskforces.front().teams.at(0), definition.taskforces.front().teams.at(1));
                    auto view = std::make_shared<foc::detail::WorldView>(*fleet.host->view);
                    foc::detail::ViewUnit unit; unit.id = 21; unit.owner = 1; unit.type = 102;
                    view->units.push_back(unit); fleet.host->view = view;
                    auto ship = fleet.facts->types.at(100); ship.garrisons.assign(3, {100, gc::ProductionDomain::space});
                    fleet.facts->types.emplace(102, ship);
                    fleet.facts->freestore = {{21, ai::real(0), false, 102, false}}; fleet.facts->producers.clear();
                    fleet.facts->proposal_carriers = {{100, {102}}};
                    must(fleet.engine->allocate_galactic_goal(1, 0, fleet.engine->target_of_object(10)->id));
                    const auto plan = ai::EngineContractAccess::selection(*fleet.engine);
                    expect(plan.units == std::vector<gc::TypeId>{102} && plan.freestore == std::vector<eawr::sim::EntityId>{21}
                        && plan.valid == (minimum_size == 4),
                        "WGA-510 one ship with three squadrons is four units, in either order of the teams");
                }
            }
            {
                // WGA-443: a plan with an escort group. Each unit has power 10 and each team takes two at most. The galactic target has
                // main rows only. The filled places are read; the recorded TaskForce only tells where the start was drawn.
                struct Sides {
                    std::int32_t main, main_total, main_minimum, escort_minimum;
                    std::vector<std::size_t> from_main, from_escort; // the TaskForces filled, for a start at main and at escort
                    const char* rule;
                };
                for (const auto& row : {
                        Sides{20, 20, 2, 0, {0, 0}, {0, 0}, "main is short until the second unit, so both units fill it"},
                        Sides{10, 10, 1, 1, {0, 0, 1}, {0, 1}, "main is filled first; once it has its strength the start decides"},
                        Sides{10, 20, 1, 1, {0, 0, 1}, {0, 1}, "total force alone gives no preference, and the second unit covers it"}}) {
                    auto session = must(gc::GalacticSession::create(setup())); Owner sides(session, executor);
                    ai::EngineContractAccess::escort_fixture(*sides.engine, row.main_minimum, row.escort_minimum);
                    if (row.main_total != row.main) sides.host->contrast[0].push_back({0, 100, ai::real(1)});
                    sides.facts->unscaled_domain_totals = true;
                    sides.facts->types.at(100).terrain_effectiveness = ai::real(1); sides.facts->types.at(100).cost = ai::real(10);
                    sides.facts->producers.front().cost = f(10);
                    sides.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(row.main), false},
                        {gc::ProductionDomain::ground, 0, ai::real(row.main_total), false}};
                    must(sides.engine->allocate_galactic_goal(1, 0, sides.engine->target_of_object(10)->id));
                    std::set<std::size_t> starts;
                    for (int draw = 0; draw < 32; ++draw) {
                        const auto plan = ai::EngineContractAccess::selection(*sides.engine);
                        const auto start = plan.taskforce_of_unit.at(0); starts.insert(start);
                        std::vector<std::size_t> filled;
                        for (const auto& place : plan.places.value()) filled.push_back(place.taskforce);
                        expect(plan.valid && filled == (start == 0 ? row.from_main : row.from_escort), std::string("WGA-443: ") + row.rule);
                        expect(plan.current_contrast.at(1).force == ai::real(row.main_total - 10 * static_cast<std::int32_t>(plan.units.size())),
                            "WGA-66 every unit is taken off main's total, also one in the escort");
                    }
                    expect(starts.size() == 2, "WGA-443 both starts were drawn");
                }
            }
            {
                // WGA-66: without an escort group every unit counts against the main target, also past its classified requirement.
                auto session = must(gc::GalacticSession::create(setup())); Owner plain(session, executor);
                ai::EngineContractAccess::strength_fixture(*plain.engine);
                plain.host->contrast[0].push_back({0, 100, ai::real(1)});
                ai::EngineContractAccess::plan(*plain.engine).taskforces.front().teams = {{0, 4, 0, false, {100}}};
                plain.facts->types.at(100).terrain_effectiveness = ai::real(1); plain.facts->types.at(100).cost = ai::real(10);
                plain.facts->producers.front().cost = f(10);
                plain.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(10), false},
                    {gc::ProductionDomain::ground, 0, ai::real(20), false}};
                must(plain.engine->allocate_galactic_goal(1, 0, plain.engine->target_of_object(10)->id));
                const auto plan = ai::EngineContractAccess::selection(*plain.engine);
                expect(plan.valid && plan.units == std::vector<gc::TypeId>{100, 100} && plan.current_contrast.at(1).force == ai::Real{},
                    "WGA-66 a plan without an escort group takes every unit off the main target");
            }
            {
                // WGA-66: main has two places for X (100, power 10), the optional escort asks for a type that is not available. The first
                // X meets main's classified force of 10 and leaves 10 of its total. The second is taken off main as well.
                auto session = must(gc::GalacticSession::create(setup())); Owner totals(session, executor);
                ai::EngineContractAccess::escort_fixture(*totals.engine, 0, 0); ai::EngineContractAccess::add_type(*totals.engine, 104, "ESCORT");
                ai::EngineContractAccess::plan(*totals.engine).taskforces.at(1).teams = {{0, 1, 0, false, {104}}};
                totals.facts->unscaled_domain_totals = true;
                totals.facts->types.at(100).terrain_effectiveness = ai::real(1); totals.facts->types.at(100).cost = ai::real(10);
                totals.facts->producers.front().cost = f(10);
                totals.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(10), false},
                    {gc::ProductionDomain::ground, 0, ai::real(20), false}};
                must(totals.engine->allocate_galactic_goal(1, 0, totals.engine->target_of_object(10)->id));
                const auto plan = ai::EngineContractAccess::selection(*totals.engine);
                expect(plan.valid && plan.threshold == ai::Real{} && plan.units == std::vector<gc::TypeId>{100, 100}
                    && plan.current_contrast.at(0).force == ai::Real{} && plan.current_contrast.at(1).force == ai::Real{},
                    "WGA-66 a unit past main's classified force still counts against main's total, and the plan stands");
            }
            for (const bool category : {true, false}) {
                // WGA-443: the preference plays no part in the choice. Main needs one X (102) and one Y (100), escort can take one X.
                // X is a free unit that counters nothing; Y covers the target. The escort side has its strength, so X is let in: for
                // the required category that only X has, or without one for the place that main, still short, needs. X then fills
                // main's place, and the plan stands, wherever the start of X was drawn.
                auto session = must(gc::GalacticSession::create(setup())); Owner sides(session, executor);
                ai::EngineContractAccess::escort_fixture(*sides.engine, 0, 0);
                ai::EngineContractAccess::add_type(*sides.engine, 102, "X"); // no contrast entry
                auto& definition = ai::EngineContractAccess::plan(*sides.engine); definition.allow_free_store = true;
                definition.taskforces.at(0).teams = {{1, 1, 0, false, {102}}, {1, 1, 0, false, {100}}};
                definition.taskforces.at(1).teams = {{0, 1, 0, false, {102}}};
                if (category) definition.required_categories = {4};
                for (auto& row : sides.host->setup.content.types) row.category_bits = row.type_id == 102 ? 4 : 2;
                auto view = std::make_shared<foc::detail::WorldView>(*sides.host->view);
                foc::detail::ViewUnit unit; unit.id = 21; unit.owner = 1; unit.type = 102;
                view->units.push_back(unit); sides.host->view = view;
                sides.facts->freestore = {{21, ai::real(0), false, 102, false}};
                sides.facts->types.at(100).terrain_effectiveness = ai::real(1); sides.facts->types.at(100).cost = ai::real(10);
                sides.facts->types.emplace(102, sides.facts->types.at(100));
                sides.facts->producers.front().cost = f(10);
                sides.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(10), false},
                    {gc::ProductionDomain::ground, 0, ai::real(10), false}};
                must(sides.engine->allocate_galactic_goal(1, 0, sides.engine->target_of_object(10)->id));
                std::set<std::size_t> recorded;
                for (int draw = 0; draw < 32; ++draw) {
                    const auto plan = ai::EngineContractAccess::selection(*sides.engine);
                    expect(plan.valid && plan.units == std::vector<gc::TypeId>{102, 100}
                        && plan.freestore == std::vector<eawr::sim::EntityId>{21, 0},
                        "WGA-443 a side that has its strength lets in a unit that then fills the side that is short");
                    recorded.insert(plan.taskforce_of_unit.front());
                }
                expect(recorded == std::set<std::size_t>{0, 1}, "WGA-60 the recorded team follows the drawn start, not the short side");
            }
            {
                // WGA-443 / PL-40: the filled places decide which TaskForce gets a unit, not the recorded team. Every row runs with the
                // start of 102 at main and at escort. 102 is a ship that is there already; what it brings are units of type 100.
                using Forces = std::vector<std::pair<std::string, std::vector<gc::TypeId>>>;
                struct Attach {
                    std::vector<ai::TeamDef> main, escort; std::size_t brought; bool built; // built: one 100 can be bought
                    Forces from_main, from_escort; const char* rule;
                };
                const ai::TeamDef one_x{1, 1, 0, false, {102}}, one_y{1, 1, 0, false, {100}}, two_y{2, 2, 0, false, {100}};
                const ai::TeamDef maybe_x{0, 1, 0, false, {102}}, maybe_y{0, 2, 0, false, {100}}, small_y{0, 1, 0, false, {100}};
                for (const auto& row : {
                        Attach{{one_x, one_y}, {maybe_x}, 0, true, {{"Main", {102, 100}}}, {{"Main", {102, 100}}},
                            "X fills main and goes with main; the optional escort without a unit is not made"},
                        Attach{{two_y}, {maybe_y}, 2, false, {{"Main", {102}}}, {{"Main", {102}}},
                            "a carrier goes where its squadrons filled places"},
                        Attach{{one_y}, {small_y}, 2, false, {{"Main", {102}}, {"Escort", {102}}}, {{"Main", {102}}, {"Escort", {102}}},
                            "a ship whose squadrons fill both TaskForces stands in each, also in the optional one"},
                        Attach{{maybe_y}, {maybe_y}, 0, false, {{"Main", {}}}, {{"Main", {}}},
                            "a carrier without any place goes to no TaskForce; the required one is made empty"}}) {
                    std::set<std::size_t> recorded;
                    for (std::uint32_t seed = 0; seed < 8; ++seed) {
                        auto session = must(gc::GalacticSession::create(setup())); Owner fleet(session, executor);
                        auth::ModuleManifest modules;
                        must(modules.add("fixture.lua", "function Base_Definitions() end\nfunction Main_Thread() end\nfunction Escort_Thread() end\n"));
                        fleet.scripts = must(auth::ScriptScheduler::create({}, std::move(modules)));
                        ai::EngineContractAccess::carrier_fixture(*fleet.engine);
                        ai::EngineContractAccess::escort_fixture(*fleet.engine, 0, 0);
                        auto& definition = ai::EngineContractAccess::plan(*fleet.engine); definition.allow_free_store = true;
                        definition.taskforces.at(0).teams = row.main; definition.taskforces.at(1).teams = row.escort;
                        definition.required_categories = {4};
                        for (auto& type : fleet.host->setup.content.types) type.category_bits = type.type_id == 102 ? 4 : 2;
                        if (row.built) fleet.host->contrast.at(1) = {{0, 100, ai::real(1)}}; // X counters nothing
                        auto view = std::make_shared<foc::detail::WorldView>(*fleet.host->view);
                        foc::detail::ViewUnit unit; unit.id = 21; unit.owner = 1; unit.type = 102;
                        view->units.push_back(unit); fleet.host->view = view;
                        fleet.facts->freestore = {{21, ai::real(0), false, 102, false}};
                        auto& y = fleet.facts->types.at(100); y.terrain_effectiveness = ai::real(1); y.cost = ai::real(10);
                        auto ship = y; ship.garrisons.assign(row.brought, {100, gc::ProductionDomain::space});
                        fleet.facts->types.emplace(102, ship);
                        fleet.facts->producers.front().cost = f(10); if (!row.built) fleet.facts->producers.clear();
                        if (!row.built) fleet.facts->proposal_carriers = {{100, {102}}};
                        fleet.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(10), false},
                            {gc::ProductionDomain::ground, 0, ai::real(10), false}};
                        must(fleet.engine->allocate_galactic_goal(1, 0, fleet.engine->target_of_object(10)->id));
                        ai::EngineContractAccess::player(*fleet.engine).sync.set_seed(seed);
                        const auto made = ai::EngineContractAccess::attached_selection(*fleet.engine, fleet.scripts, fleet.sequence);
                        const auto start = made.selected.taskforce_of_unit.at(0); recorded.insert(start);
                        const auto& expected = start == 0 ? row.from_main : row.from_escort;
                        expect(made.selected.valid && made.forces == expected, std::string("WGA-443: ") + row.rule);
                        const bool placed = !expected.front().second.empty();
                        expect(std::count(made.selected.units.begin(), made.selected.units.end(), gc::TypeId{102}) == 1
                            && std::count(made.selected.freestore.begin(), made.selected.freestore.end(), eawr::sim::EntityId{21}) == 1
                            && made.selected.current_contrast.at(1).force == ai::Real{}, "WGA-443 the plan reserves and counts one ship");
                        expect(made.stored.at(0) == (placed ? 0U : start),
                            "WGA-443 the plan stores the first TaskForce with the ship, and the recorded one for a ship without a place");
                    }
                    expect(recorded == std::set<std::size_t>{0, 1}, "WGA-443 both starts were drawn");
                }
            }
            {
                // WGA-443: the units a ship brings follow the same order. The carrier alone covers the target; its two squadrons go
                // to the main team, which needs two. The same choice comes out after a save and load, and on every worker count.
                auto session = must(gc::GalacticSession::create(setup())); Owner sides(session, executor);
                ai::EngineContractAccess::carrier_fixture(*sides.engine);
                ai::EngineContractAccess::escort_fixture(*sides.engine, 2, 0);
                auto ship = sides.facts->types.at(100); ship.terrain_effectiveness = ai::real(1); ship.cost = ai::real(10);
                ship.garrisons.assign(2, {100, gc::ProductionDomain::space});
                sides.facts->types.at(100).terrain_effectiveness = ai::real(1); sides.facts->types.emplace(102, ship);
                auto producer = sides.facts->producers.front(); producer.type = 102; producer.cost = f(10);
                sides.facts->producers = {producer}; sides.facts->proposal_carriers = {{100, {102}}};
                sides.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(10), false},
                    {gc::ProductionDomain::ground, 0, ai::real(10), false}};
                must(sides.engine->allocate_galactic_goal(1, 0, sides.engine->target_of_object(10)->id));
                const auto choose = [&] {
                    std::string trace;
                    for (int draw = 0; draw < 16; ++draw) {
                        const auto plan = ai::EngineContractAccess::selection(*sides.engine);
                        expect(plan.valid && plan.units == std::vector<gc::TypeId>{102}, // main needs both squadrons
                            "WGA-443 the squadrons of a carrier fill the side that lacks strength");
                        trace += std::to_string(plan.taskforce_of_unit.front()) + ":"
                            + std::to_string(ai::EngineContractAccess::stream_state(*sides.engine)) + ";";
                    }
                    return trace;
                };
                ai::GoalStateContributor codec(sides.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
                const auto saved = must(codec.capture());
                const auto straight = choose();
                must(codec.restore(saved)); sides.engine->set_galactic_funding(sides.funding);
                const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
                must(sides.engine->begin_galactic_barrier(*sides.world, {}, sides.scripts, sides.sequence, selected, &executor));
                expect(choose() == straight, "a plan with a carrier and an escort group chooses the same after a save and load");
                if (escort_selection_baseline.empty()) escort_selection_baseline = straight;
                else expect(straight == escort_selection_baseline, "a plan with a carrier and an escort group chooses the same on 1/2/4/8 workers");
            }
            {
                // A plan without carriers, damaged units or an escort group chooses as before. The expected answer is worked out here:
                // one start is drawn for the type, and each unit joins the first team from it that has room. Nothing else is drawn.
                auto session = must(gc::GalacticSession::create(setup())); Owner plain(session, executor);
                ai::EngineContractAccess::strength_fixture(*plain.engine);
                auto& forces = ai::EngineContractAccess::plan(*plain.engine).taskforces;
                forces.front().teams = {{0, 2, 0, false, {100}}, {0, 1, 0, false, {100}}};
                auto second = forces.front(); second.name = "Second"; second.teams = {{0, 3, 0, false, {100}}}; forces.push_back(second);
                plain.facts->types.at(100).terrain_effectiveness = ai::real(1); plain.facts->types.at(100).cost = ai::real(10);
                plain.facts->producers.front().cost = f(10);
                plain.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(60), false},
                    {gc::ProductionDomain::ground, 0, ai::real(60), false}};
                must(plain.engine->allocate_galactic_goal(1, 0, plain.engine->target_of_object(10)->id));
                const std::vector<std::pair<std::size_t, std::size_t>> teams{{0, 0}, {0, 1}, {1, 0}};
                const std::array<int, 3> room{2, 1, 3};
                std::set<std::int32_t> starts;
                for (int draw = 0; draw < 32; ++draw) {
                    ai::AiRandom stream; stream.set_seed(ai::EngineContractAccess::stream_state(*plain.engine));
                    const auto start = stream.range(0, 2); starts.insert(start);
                    std::vector<std::pair<std::size_t, std::size_t>> expected;
                    for (std::size_t step = 0; step < teams.size(); ++step) {
                        const auto team = (static_cast<std::size_t>(start) + step) % teams.size();
                        expected.insert(expected.end(), static_cast<std::size_t>(room[team]), teams[team]);
                    }
                    const auto plan = ai::EngineContractAccess::selection(*plain.engine);
                    std::vector<std::pair<std::size_t, std::size_t>> joined;
                    for (std::size_t unit = 0; unit < plan.units.size(); ++unit)
                        joined.emplace_back(plan.taskforce_of_unit[unit], plan.team_of_unit[unit]);
                    expect(plan.valid && plan.units == std::vector<gc::TypeId>(6, 100) && joined == expected
                        && ai::EngineContractAccess::stream_state(*plain.engine) == stream.seed(),
                        "a plan without carriers, damaged units or an escort group chooses as before");
                }
                expect(starts.size() == 3, "every start of the plain plan was drawn");
            }
            {
                // WGA-510: the highest non-empty tech level at or below the player's answers alone; bases, structures and
                // cinematic-only types never carry.
                foc::ai::GalacticSelectionContent content;
                for (const gc::TypeId id : {1, 2, 3, 4, 5, 6}) content.types.emplace(id, foc::ai::GalacticSelectionContentType{});
                content.types.at(4).value.structure = true; content.types.at(5).cinematic_only = true; content.types.at(6).starbase = true;
                content.carriers[7][0] = {1, 2};
                content.carriers[7][3] = {3, 4, 5, 6};
                const auto ids = [&](std::uint32_t tech) { return foc::ai::galactic_carrier_types(content, 7, tech); };
                expect(ids(0) == std::vector<gc::TypeId>{1, 2} && ids(2) == std::vector<gc::TypeId>{1, 2},
                    "WGA-510 below the first populated level the lower list answers");
                expect(ids(3) == std::vector<gc::TypeId>{3} && ids(5) == std::vector<gc::TypeId>{3} && ids(99) == std::vector<gc::TypeId>{3},
                    "WGA-510 the highest non-empty level at or below min(tech, 5) answers alone, without bases or cinematic types");
                expect(foc::ai::galactic_carrier_types(content, 8, 5).empty(), "WGA-510 a type no list names has no carrier");
                // A level whose carriers are all left out is still the level that answers: the lower lists stay shadowed.
                content.carriers[7][4] = {4, 5, 6};
                expect(ids(3) == std::vector<gc::TypeId>{3} && ids(4).empty() && ids(5).empty(),
                    "WGA-510 a level with only bases, structures and cinematic types answers with no carrier, not with a lower level");
            }
            {
                // WGA-510: the lists come from every registered type that is no squadron craft, in registered order, each once; a
                // spawn of an unknown name is left out.
                foc::ai::GalacticSelectionContent content; content.registered_types = {12, 11, 13};
                for (const auto id : content.registered_types) {
                    eawr::units::GalacticType original;
                    original.starting_spawned_units[1] = {{"Fighter_Squadron", 1}, {"fighter_squadron", 2}, {"Missing_Type", 1}};
                    if (id == 11) original.starting_spawned_units[3] = {{"Bomber_Squadron", 1}};
                    content.types[id].original = std::make_shared<const eawr::units::GalacticType>(std::move(original));
                }
                content.types.at(13).craft = true;
                const std::map<std::string, gc::TypeId, std::less<>> identities{{"BOMBER_SQUADRON", 22}, {"FIGHTER_SQUADRON", 21}};
                const auto lists = foc::ai::galactic_carrier_lists(content, identities);
                expect(lists.size() == 2 && lists.contains(21) && lists.contains(22), "WGA-510 only bound spawned types get a carrier list");
                expect(lists.at(21)[1] == std::vector<gc::TypeId>{12, 11},
                    "WGA-510 a carrier list keeps registered order, names a repeated carrier once and leaves squadron craft out");
                expect(lists.at(22)[3] == std::vector<gc::TypeId>{11} && lists.at(22)[1].empty() && lists.at(21)[3].empty(),
                    "WGA-510 each tech level keeps its own list");
            }
            for (const auto cost : {75, 125}) {
                auto session = must(gc::GalacticSession::create(setup())); Owner budget(session, executor);
                budget.facts->types.at(100).cost = ai::real(cost); budget.facts->producers.front().cost = f(cost);
                const auto identity = must(budget.engine->allocate_galactic_goal(1, 0, budget.engine->target_of_object(10)->id));
                expect(identity && ai::EngineContractAccess::selected_reservation(*budget.engine), "roster budget fixture selects and reserves production");
                const auto request = ai::EngineContractAccess::funding_request(*budget.engine);
                expect(request.cost == f(cost) && request.proposal_budget == f(cost)
                    && budget.funding->ledger(1)->goals.at(identity->goal).unallocated == Fixed{},
                    "WGA-21/345 fresh proposal budget is selected roster cost rather than category available cash");
                auto& player = ai::EngineContractAccess::player(*budget.engine); player.next_function = player.functions.size();
                must(budget.engine->service_galactic_system(1, ga::Service::goals, budget.scripts, budget.sequence));
                auto retained = budget.funding->state(); retained.at(1).goals.at(identity->goal).unallocated = f(25);
                must(budget.funding->restore(std::move(retained)));
                const auto running = ai::EngineContractAccess::funding_request(*budget.engine, true);
                expect(running.cost == f(cost) && running.unallocated_resources == f(25),
                    "WGA-21 preserves genuine positive retained unallocated resources in running feasibility");
            }
            for (const bool wrong_original : {false, true}) {
                auto configured = setup(); configured.fleets = {{30, 1, 10, {{20, 100}}}};
                auto session = must(gc::GalacticSession::create(configured)); Owner converted(session, executor);
                ai::EngineContractAccess::staging_fixture(*converted.engine);
                foc::AiType representation; representation.type_id = 101; representation.name = "REPRESENTATION";
                converted.host->setup.content.types.push_back(representation);
                converted.host->types.clear();
                for (const auto& type : converted.host->setup.content.types) converted.host->types.emplace(type.type_id, &type);
                auto view = std::make_shared<foc::detail::WorldView>(*converted.host->view);
                for (auto& unit : view->units) if (unit.id == 20) unit.type = 101;
                converted.host->view = view;
                auto& store = converted.actions->qualified_freestore();
                ga::FreestoreFacts actor; actor.object.id = 20; actor.object.type = 100; actor.current_type = 101;
                actor.object.owner = 1; actor.object.planet = 10; actor.object.kind = ga::FreestoreKind::unit;
                actor.parent = 30; actor.ai_usable = actor.qualified = true;
                must(store.update(actor)); const std::array<eawr::sim::EntityId, 1> offered{20}; must(store.initialize(1, offered));
                converted.actions->bind_freestore_validation([](const auto& decoded) {
                    const auto* retained = decoded.facts(20);
                    expect(retained && retained->object.owner == 1 && retained->object.type == 100
                        && retained->current_type == 101 && retained->parent == 30,
                        "converted fixture validates native original identity and current representation before assignment");
                    return eawr::core::Result<void>::success();
                });
                converted.facts->freestore = {{20, ai::real(1), false, 100, false}};
                const auto identity = must(converted.engine->allocate_galactic_goal(1, 0, converted.engine->target_of_object(10)->id));
                expect(identity && ai::EngineContractAccess::selected_reservation(*converted.engine), "converted actor admits a real selected roster");
                auto& player = ai::EngineContractAccess::player(*converted.engine);
                expect(player.proposed.front().potential->units == std::vector<gc::TypeId>{100}
                    && player.proposed.front().potential->sources == std::vector<std::uint8_t>{0}
                    && player.proposed.front().potential->freestore == std::vector<eawr::sim::EntityId>{20}
                    && player.reserved.at(20) == identity->goal,
                    "WGA-312 selects and reserves original pool type despite a different live representation");
                player.next_function = player.functions.size();
                must(converted.engine->service_galactic_system(1, ga::Service::goals, converted.scripts, converted.sequence));
                ai::EngineContractAccess::add_tasks(*converted.engine);
                player.tasks.front().source = 0; player.tasks.front().producer = 0;
                if (wrong_original) player.tasks.front().type = 101;
                must(converted.engine->service_galactic_system(1, ga::Service::execution, converted.scripts, converted.sequence));
                if (wrong_original) expect(player.tasks.front().source == 2 && !player.tasks.front().finished && !player.tasks.front().object
                    && store.contains(1, 20) && ai::EngineContractAccess::force(*converted.engine).units.empty(),
                    "WGA-312 current representation cannot satisfy a genuinely different original task type");
                else expect(player.tasks.front().finished && !player.tasks.front().failed && player.tasks.front().object == 20
                    && !store.contains(1, 20) && ai::EngineContractAccess::force(*converted.engine).units == std::vector<eawr::sim::EntityId>{20},
                    "WGA-312 source-zero execution assigns the reserved original type through the actual native owner");
            }
            // 0 and 4: the reserved ship is under way; it arrives in 0 and is lost in 4. 1 and 2: its reservation is gone. 3: its view is late.
            for (unsigned scenario = 0; scenario < 5; ++scenario) {
                auto configured = setup(); configured.fleets = {{30, 1, 10, {{20, 100}, {21, 100}}}};
                auto session = must(gc::GalacticSession::create(configured)); Owner pending(session, executor);
                ai::EngineContractAccess::staging_fixture(*pending.engine);
                auto view = std::make_shared<foc::detail::WorldView>(*pending.host->view);
                for (auto& unit : view->units) if (unit.id == 20 || unit.id == 21) unit.type = 101;
                pending.host->view = view;
                auto& store = pending.actions->qualified_freestore();
                ga::FreestoreFacts actor; actor.object.id = 20; actor.object.type = 100; actor.current_type = 101;
                actor.object.owner = 1; actor.object.planet = 10; actor.object.kind = ga::FreestoreKind::unit;
                actor.parent = 30; actor.ai_usable = actor.qualified = true;
                must(store.update(actor)); auto fallback = actor; fallback.object.id = 21; must(store.update(fallback));
                const std::array<eawr::sim::EntityId, 2> offered{20, 21}; must(store.initialize(1, offered));
                pending.actions->bind_freestore_validation([](const auto& decoded) {
                    for (const auto& [id, facts] : decoded.inventory())
                        expect((id == 20 || id == 21) && facts.object.owner == 1 && facts.object.type == 100 && facts.parent == 30,
                            "transit fixture validates the actual native actor domain before enabling assignment");
                    return eawr::core::Result<void>::success();
                });
                pending.facts->freestore = {{20, ai::real(1), false, 100, false}, {21, ai::real(2), false, 100, false}};
                const auto identity = must(pending.engine->allocate_galactic_goal(1, 0, pending.engine->target_of_object(10)->id));
                expect(identity && ai::EngineContractAccess::selected_reservation(*pending.engine), "transit arbitration selects and reserves its actual native actor");
                auto& player = ai::EngineContractAccess::player(*pending.engine); player.next_function = player.functions.size();
                must(pending.engine->service_galactic_system(1, ga::Service::goals, pending.scripts, pending.sequence));
                ai::EngineContractAccess::add_tasks(*pending.engine);
                player.tasks.front().source = 0; player.tasks.front().producer = 0;
                const auto live_view = pending.host->view;
                actor.enroute = scenario != 3; must(store.update(actor)); pending.facts->freestore.front().in_transit = actor.enroute;
                if (scenario == 3) {
                    auto delayed = std::make_shared<foc::detail::WorldView>(*live_view);
                    std::erase_if(delayed->units, [](const auto& unit) { return unit.id == 20; }); pending.host->view = delayed;
                }
                if (scenario == 1 || scenario == 2) { store.release(1, identity->potential_plan); player.reserved.erase(20); }
                if (scenario == 2) {
                    fallback.enroute = true; must(store.update(fallback)); pending.facts->freestore.back().in_transit = true;
                }
                must(pending.engine->service_galactic_system(1, ga::Service::execution, pending.scripts, pending.sequence));
                if (scenario == 0 || scenario >= 3) {
                    expect(!player.tasks.front().finished && !player.tasks.front().failed && !player.tasks.front().object
                        && store.contains(1, 20) && store.contains(1, 21),
                        "WGA-164/307 own reserved transit or pending view waits despite a ready unreserved fallback");
                    if (scenario == 4) {
                        store.remove_membership(1, 20); pending.facts->freestore.erase(pending.facts->freestore.begin());
                        auto lost = std::make_shared<foc::detail::WorldView>(*live_view);
                        std::erase_if(lost->units, [](const auto& unit) { return unit.id == 20; }); pending.host->view = lost;
                        for (int service = 0; service < 2; ++service)
                            must(pending.engine->service_galactic_system(1, ga::Service::execution, pending.scripts, pending.sequence));
                        const auto& task = player.tasks.front();
                        expect(task.source == 0 && !task.object && !task.finished && !task.failed && store.contains(1, 21)
                            && pending.actions->purchases().empty(),
                            "WGA-164 a ship lost while the look waited for it: the task stays open, it neither buys nor fails");
                        continue;
                    }
                    actor.enroute = false; must(store.update(actor)); pending.facts->freestore.front().in_transit = false;
                    pending.host->view = live_view;
                    must(pending.engine->service_galactic_system(1, ga::Service::execution, pending.scripts, pending.sequence));
                    expect(player.tasks.front().finished && !player.tasks.front().failed && player.tasks.front().object == 20
                        && !store.contains(1, 20) && store.contains(1, 21)
                        && ai::EngineContractAccess::force(*pending.engine).units == std::vector<eawr::sim::EntityId>{20},
                        "arrival assigns the exact reserved actor and leaves the fallback free");
                } else {
                    expect(player.tasks.front().source == 2 && !player.tasks.front().finished && !player.tasks.front().object
                        && player.tasks.front().pool_token == ai::SharedShip::lost && player.tasks.front().allocated
                        && store.contains(1, 20) && store.contains(1, 21),
                        "WGA-164/341 unreserved ready or transit rows refuse the look, which goes on to buy instead of waiting forever");
                }
            }
            {
                auto refused_session = must(gc::GalacticSession::create(setup())); Owner refused(refused_session, executor);
                must(refused.engine->allocate_galactic_goal(1, 0, refused.engine->target_of_object(10)->id));
                expect(ai::EngineContractAccess::selected_reservation(*refused.engine), "fresh estimate refusal fixture first selects a real roster");
                const auto before = refused.funding->state(); refused.facts->reachable = false;
                expect(ai::EngineContractAccess::fresh_estimate_refused(*refused.engine) && refused.funding->state() == before,
                    "fresh rejected estimate refuses with a contextual diagnostic before Q24 conversion or any funding write");
            }
            for (const bool competing : {false, true}) for (unsigned scenario = 0; scenario < 5; ++scenario) {
                auto training_session = must(gc::GalacticSession::create(setup())); Owner training(training_session, executor);
                const auto identity = must(training.engine->allocate_galactic_goal(1, 0, training.engine->target_of_object(10)->id));
                expect(identity && ai::EngineContractAccess::selected_reservation(*training.engine),
                    "zero-desire fixture reserves a real paid roster");
                auto& p = ai::EngineContractAccess::player(*training.engine); p.next_function = p.functions.size();
                must(training.engine->service_galactic_system(1, ga::Service::goals, training.scripts, training.sequence));
                const auto plan = p.active.front().plan;
                ai::EngineContractAccess::add_tasks(*training.engine);
                must(training.engine->service_galactic_system(1, ga::Service::execution, training.scripts, training.sequence));
                const auto build = p.tasks.front().completion;
                expect(build && !training.actions->purchases().at(build).completed,
                    "maintenance starts with unfinished admitted training");
                if (scenario == 3) must(training.funding->remove_goal(1, identity->goal));
                ai::EngineContractAccess::zero_desire_maintenance(*training.engine, competing, scenario);
                if (scenario == 0) {
                    expect(p.active.size() == 1 && p.active.front().plan == plan && !p.active.front().finished
                        && p.active.front().desire == ai::Real{} && p.running.contains(plan),
                        "WGA-495 protected running plan survives refreshed zero desire with and without proposals");
                    expect(training.funding->ledger(1)->goals.at(identity->goal).reassessed
                        && training.funding->ledger(1)->goals.at(identity->goal).capital == f(100),
                        "protected zero-desire training retains ordinary running-budget reassessment");
                } else {
                    expect(!p.running.contains(plan) && !training.engine->galactic_goal(1, identity->goal),
                        "removable or exited zero-desire plans are culled; protected plans still stop on funding or contrast failure");
                }
                for (unsigned frame = 0; frame < 35; ++frame) (void)must(training_session.step(executor));
                const auto& purchase = training.actions->purchases().at(build);
                expect(scenario == 0 ? purchase.completed && !purchase.failed : purchase.failed && !purchase.completed,
                    "only retained protected training completes; culled training follows real cancellation cleanup");
                ai::GoalStateContributor retained(training.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
                const auto trace = training_session.state_sha256() + must(training.actions->state_hash())
                    + must(retained.state_hash()) + eawr::core::sha256_hex(must(ga::encode_funding_state(training.funding->state())));
                const auto index = scenario + (competing ? 5 : 0);
                if (zero_desire_baselines[index].empty()) zero_desire_baselines[index] = trace;
                else expect(trace == zero_desire_baselines[index], "zero-desire plan, training, ledger and goal state equal on 1/2/4/8 workers");
            }
            for (const bool usable : {true, false}) {
                auto held_session = must(gc::GalacticSession::create(setup())); Owner held(held_session, executor);
                const auto identity = must(held.engine->allocate_galactic_goal(1, 0, held.engine->target_of_object(10)->id));
                expect(identity && ai::EngineContractAccess::selected_reservation(*held.engine), "refresh fixture reserves a real roster");
                auto& p = ai::EngineContractAccess::player(*held.engine); p.next_function = p.functions.size();
                must(held.engine->service_galactic_system(1, ga::Service::goals, held.scripts, held.sequence));
                const auto before = p.active.front().desire;
                held.engine->set_galactic_stage_usability([&](auto, const auto&, auto) { return eawr::core::Result<bool>::success(usable); });
                ai::EngineContractAccess::zero_desire_maintenance(*held.engine, false, 0);
                expect(ai::Real{} < before && p.active.size() == 1 && p.active.front().desire == (usable ? ai::Real{} : before),
                    "WGA-516 an active goal whose planet no longer applies keeps its last desire");
                const auto again = held.engine->allocate_galactic_goal(1, 0, held.engine->target_of_object(10)->id);
                expect(static_cast<bool>(again) == usable, "WGA-515 no goal is allocated on a planet the AI may not use");
            }
            // An invasion the world refused when the lane's slice applied is never created there: its block names a request that
            // is neither in the world nor held by the lane. The block service, the release, the plan's end and a save must read that
            // as a failed (or still waiting) invasion, never as a fault that retires the AI player (the 11-16 tick-5820 retirement).
            // 0: refused, block service. 1: still held by the lane: the block keeps waiting. 2: refused, the plan ends before the
            // block service saw it. 3: held by the lane but absent from this window's overlay, the plan ends inside a native action
            // phase: the release is recorded without a row. 4: refused, a checkpoint capture before the AI's next service.
            for (unsigned scenario = 0; scenario < 5; ++scenario) {
                // Each step names itself, so a throw outside the action under test still says where it came from.
                const char* stage = "start";
                try {
                    stage = "setup";
                    auto invasion_session = must(gc::GalacticSession::create(setup())); Owner invading(invasion_session, executor);
                    stage = "allocate";
                    must(invading.engine->allocate_galactic_goal(1, 0, invading.engine->target_of_object(10)->id));
                    stage = "reserve";
                    expect(ai::EngineContractAccess::selected_reservation(*invading.engine), "refused-invasion fixture reserves a real roster");
                    auto& p = ai::EngineContractAccess::player(*invading.engine); p.next_function = p.functions.size();
                    stage = "goals service";
                    must(invading.engine->service_galactic_system(1, ga::Service::goals, invading.scripts, invading.sequence));
                    const auto plan = p.active.empty() ? 0 : p.active.front().plan;
                    stage = "add_tasks";
                    ai::EngineContractAccess::add_tasks(*invading.engine);
                    stage = "execution service";
                    must(invading.engine->service_galactic_system(1, ga::Service::execution, invading.scripts, invading.sequence));
                    constexpr std::uint64_t refused_request = 424242;
                    expect(plan && p.running.contains(plan), "refused-invasion fixture runs a real plan");
                    if (!plan || !p.running.contains(plan)) continue;
                    expect(!invading.actions->invasion_status(refused_request), "refused-invasion fixture: the world holds no such invasion");
                    if (scenario == 1 || scenario == 3)
                        invading.actions->bind_invasion_pending([](std::uint64_t request) { return request == refused_request; });
                    stage = "add_invasion_block";
                    const auto id = ai::EngineContractAccess::add_invasion_block(*invading.engine, plan, refused_request);
                    stage = "act";
                    std::string fault;
                    std::unique_ptr<gc::GalacticSession::NativeActionBarrier> phase;
                    try {
                        if (scenario == 3) {
                            const std::array<gc::PlayerId, 1> players{1};
                            phase = must(invasion_session.begin_native_barrier(players, gc::galactic_max_commands));
                            must(phase->select_player(1));
                            expect(!invading.actions->invasion_status(refused_request), "the phase's overlay holds no row for the invasion");
                        }
                        if (scenario == 2 || scenario == 3) ai::EngineContractAccess::finish_running_plan(*invading.engine, plan, invading.scripts);
                        else if (scenario == 4) {
                            ai::GoalStateContributor saved(invading.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
                            if (auto captured = saved.capture(); !captured) fault = captured.error().message;
                        } else ai::EngineContractAccess::service_blocks(*invading.engine);
                    } catch (const std::exception& error) { fault = error.what(); }
                    stage = "phase end";
                    phase.reset();
                    expect(fault.empty(), "a refused invasion is never a fault of the AI player or of a save (was: " + fault + ")");
                    stage = "outcome checks";
                    std::string trace = std::to_string(scenario);
                    if (scenario == 2 || scenario == 3) {
                        expect(!p.blocks.contains(id), "the ended plan's invasion block is released");
                    } else {
                        const auto& block = ai::EngineContractAccess::retained_block(*invading.engine, id);
                        if (scenario == 0) expect(block.finished && !block.result && !block.galactic_request,
                            "a refused invasion finishes its block as a failed invasion");
                        else expect(!block.finished && block.galactic_request == refused_request,
                            "a waiting invasion block (still held by the lane, or saved before the AI saw the refusal) is kept as it is");
                        trace += ':' + std::to_string(block.finished) + std::to_string(block.result) + ':' + std::to_string(block.galactic_request);
                    }
                    expect(!invading.engine->galactic_provider_retired(1), "no AI player is retired by a refused invasion");
                    if (refused_invasion_baselines[scenario].empty()) refused_invasion_baselines[scenario] = trace;
                    else expect(trace == refused_invasion_baselines[scenario], "refused-invasion outcome equal on 1/2/4/8 workers");
                } catch (const std::exception& error) {
                    expect(false, std::string("refused-invasion scenario ") + std::to_string(scenario) + " threw at " + stage + ": " + error.what());
                }
            }
            // GS-31 / WGA-21: pass 2 draws only what the money left covers at the proposed cost; the protected running goal holds
            // 100 of `cash` in every row and stays.
            struct WaitingGoal { std::int64_t cash; bool blocked; std::int64_t quote; std::size_t kept; std::int64_t failures; const char* rule; };
            for (const auto& row : {
                    WaitingGoal{200, true, 100, 2, 0, "pass 2 draws and activates a goal the money covers"},
                    WaitingGoal{200, true, 10000, 1, 0, "a goal proposed above the money is not drawn, though a new selection would fit"},
                    WaitingGoal{150, false, 100, 1, 1, "a goal pass 1 refuses and the money cannot cover fails once"},
                    WaitingGoal{150, false, 0, 1, 2, "a goal proposed for nothing is drawn after its failed selection and fails again"},
                    WaitingGoal{100, false, 100, 1, 0, "pass 1 ends without a failure when the category's capital is spent"}}) {
                auto configured = setup();
                configured.planets.push_back({20, {f(3), f(4), {}}, 1});
                configured.fiscal->planets.push_back({20, {}});
                auto producer = configured.production->planets.front(); producer.planet = 20;
                configured.production->planets.push_back(std::move(producer));
                auto tracked = data(); tracked.goals.at("GOAL").activation_tracking_duration = ai::real(1000);
                auto waiting_session = must(gc::GalacticSession::create(configured)); Owner waiting(waiting_session, executor, false, std::move(tracked));
                const auto identity = must(waiting.engine->allocate_galactic_goal(1, 0, waiting.engine->target_of_object(10)->id));
                expect(identity && ai::EngineContractAccess::selected_reservation(*waiting.engine), "waiting goal fixture selects a paid roster");
                auto& p = ai::EngineContractAccess::player(*waiting.engine); p.next_function = p.functions.size();
                must(waiting.engine->service_galactic_system(1, ga::Service::goals, waiting.scripts, waiting.sequence));
                const auto plan = p.active.front().plan;
                expect(plan && p.active.front().id == identity->goal && p.running.contains(plan), "waiting goal fixture starts beside its running goal");
                ai::EngineContractAccess::add_tasks(*waiting.engine);
                must(waiting.engine->service_galactic_system(1, ga::Service::execution, waiting.scripts, waiting.sequence));
                auto state = waiting.funding->state(); state.at(1).categories.at(1).cash = f(row.cash);
                state.at(1).goals.at(identity->goal).unallocated = {};
                must(waiting.funding->restore(std::move(state)));
                const auto outcome = ai::EngineContractAccess::waiting_goal_maintenance(*waiting.engine, row.blocked, ai::real(row.quote));
                const auto running = std::find_if(p.active.begin(), p.active.end(), [&](const auto& goal) { return goal.id == identity->goal; });
                expect(running != p.active.end() && running->plan == plan && !running->finished && p.running.contains(plan),
                    std::string("GS-31/WGA-21: the running goal and its plan stay: ") + row.rule);
                const auto ledger = waiting.funding->ledger(1);
                expect(ledger->goals.contains(identity->goal) && ledger->goals.at(identity->goal).reassessed
                    && ledger->goals.at(identity->goal).capital == f(100),
                    std::string("GS-31/WGA-21: the running goal holds 100 again before any waiting goal: ") + row.rule);
                expect(outcome.kept == row.kept && outcome.failures == row.failures && outcome.waiting_kept == (row.kept == 2),
                    std::string("GS-31/WGA-21: ") + row.rule + " (kept " + std::to_string(outcome.kept) + ", failures "
                    + std::to_string(outcome.failures) + ", waiting goal " + (outcome.waiting_kept ? "in" : "out") + ")");
            }
            for (unsigned scenario = 0; scenario < 5; ++scenario) {
                auto configured = setup();
                if (scenario == 3) {
                    configured.planets.push_back({20, {f(3), f(4), {}}, 1});
                    configured.fiscal->planets.push_back({20, {}});
                    auto producer = configured.production->planets.front(); producer.planet = 20;
                    configured.production->planets.push_back(std::move(producer));
                }
                auto running_session = must(gc::GalacticSession::create(configured)); Owner running(running_session, executor);
                const auto identity = must(running.engine->allocate_galactic_goal(1, 0, running.engine->target_of_object(10)->id));
                expect(identity && ai::EngineContractAccess::selected_reservation(*running.engine), "running budget fixture selects a paid roster");
                auto& p = ai::EngineContractAccess::player(*running.engine); p.next_function = p.functions.size();
                must(running.engine->service_galactic_system(1, ga::Service::goals, running.scripts, running.sequence));
                const auto plan = p.active.front().plan;
                expect(running.engine->active_goal_count(1, 1) == 1 && running.engine->active_goal_count(1, 999) == 0,
                    "active goal reader counts exact category and returns zero for absent bucket");
                const auto proposed_size = p.proposed.size(); p.proposed.push_back(p.active.front());
                const auto old_finished = p.active.front().finished; p.active.front().finished = true;
                expect(running.engine->active_goal_count(1, 1) == 1 && !running.engine->active_goal_count(999, 1),
                    "active membership includes retained finished rows, excludes proposals and refuses absent manager");
                p.active.front().finished = old_finished; p.proposed.resize(proposed_size);
                ai::EngineContractAccess::add_tasks(*running.engine);
                must(running.engine->service_galactic_system(1, ga::Service::execution, running.scripts, running.sequence));
                const auto build = p.tasks.front().completion;
                if (scenario == 3) {
                    auto state = running.funding->state(); state.at(1).categories.at(1).cash = f(150);
                    state.at(1).goals.at(identity->goal).unallocated = {};
                    must(running.funding->restore(std::move(state)));
                }
                if (scenario == 4) running.facts->reachable = false;
                ai::EngineContractAccess::running_maintenance(*running.engine, scenario);
                const auto ledger = running.funding->ledger(1);
                expect(p.active.size() == 1 && p.active.front().id == identity->goal && p.active.front().plan == plan,
                    "all category paths retain the same running plan without attaching or selecting again");
                expect(ledger->goals.at(identity->goal).reassessed && ledger->goals.at(identity->goal).capital == f(100)
                    && ledger->categories.at(1).available_cash == f(scenario == 3 ? 50 : 100),
                    "maintenance restores running paid capital once, with or without competing proposals");
                expect(p.exclusion_counts.at("EXCLUDED") == 1 && running.actions->purchases().size() == 1,
                    "running reassessment adds no exclusions or duplicate purchase");
                for (unsigned frame = 0; frame < 35; ++frame) (void)must(running_session.step(executor));
                const auto& completed = running.actions->purchases().at(build);
                expect(completed.completed && !completed.failed && completed.object && completed.billed > Fixed{},
                    "accepted running build pays and completes after a later goal maintenance");
                // WGEP-43/71: completion does not add a final installment.
                // Reconcile actual bills, including the retained residual mark.
                const auto outstanding = must(eawr::sim::math::subtract(completed.price, completed.billed));
                const auto settled = running.funding->ledger(1);
                expect(settled->goals.at(identity->goal).cost == outstanding && settled->goals.at(identity->goal).marked == outstanding
                    && settled->goals.at(identity->goal).capital == outstanding
                    && settled->categories.at(1).cash == must(eawr::sim::math::subtract(f(scenario == 3 ? 150 : 200), completed.billed))
                    && running_session.snapshot()->player_economy()->players.front().credits == must(eawr::sim::math::subtract(f(200), completed.billed)),
                    "actual producer bills reconcile retained goal/category cash and the world account without a final debt flush");
                ai::GoalStateContributor retained(running.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
                const auto trace = running_session.state_sha256() + must(running.actions->state_hash()) + must(retained.state_hash())
                    + eawr::core::sha256_hex(must(ga::encode_funding_state(running.funding->state())));
                if (running_baselines[scenario].empty()) running_baselines[scenario] = trace;
                else expect(trace == running_baselines[scenario], "running maintenance, billing and completion hashes match on 1/2/4/8 workers");
                if (scenario == 0) {
                    // Fixture: remove a completed-work budget while its plan is retained.
                    const auto object = completed.object;
                    const auto credits = running_session.snapshot()->player_economy()->players.front().credits;
                    must(running.funding->remove_goal(1, identity->goal));
                    ai::EngineContractAccess::running_maintenance(*running.engine, 0);
                    expect(p.active.empty() && p.tasks.empty() && !running.engine->galactic_goal(1, identity->goal)
                        && p.exclusion_counts.at("EXCLUDED") == 0,
                        "running plan with no retained budget finishes through ordinary teardown");
                    expect(running.actions->purchases().size() == 1 && running.actions->purchases().at(build).object == object
                        && running_session.snapshot()->player_economy()->players.front().credits == credits,
                        "missing-budget teardown preserves completed production and grants no credits");
                }
            }
            for (const auto capital : {100, 30}) {
                auto paid_session = must(gc::GalacticSession::create(setup())); Owner paid(paid_session, executor);
                const auto identity = must(paid.engine->allocate_galactic_goal(1, 0, paid.engine->target_of_object(10)->id));
                expect(identity && ai::EngineContractAccess::selected_reservation(*paid.engine), "salvage fixture selects and funds actual paid roster");
                auto& p = ai::EngineContractAccess::player(*paid.engine); p.next_function = p.functions.size();
                must(paid.engine->service_galactic_system(1, ga::Service::goals, paid.scripts, paid.sequence));
                ai::EngineContractAccess::add_tasks(*paid.engine);
                must(paid.engine->service_galactic_system(1, ga::Service::execution, paid.scripts, paid.sequence));
                const auto build = p.tasks.front().completion;
                (void)must(paid_session.step(executor));
                const auto sampled = must(paid.actions->build_head(1, build));
                expect(sampled.progress == ai::Real{} && sampled.remaining_seconds < ai::real(1)
                    && must(paid.actions->build_remaining_cost(1, build)) == f(100)
                    && paid.funding->state().at(1).goals.at(identity->goal).remaining == f(1),
                    "clock-only advancement changes head countdown but not sampled paid progress, remaining price or fiscal budget time");
                auto state = paid.funding->state(); auto& ledger = state.at(1); auto& budget = ledger.goals.at(identity->goal);
                budget.capital = f(capital); ledger.categories.at(1).available_cash = f(200 - capital);
                must(paid.funding->restore(std::move(state)));
                ai::EngineContractAccess::pending_reservation(*paid.engine, identity->goal);
                p.active.front().finished = true;
                expect(!paid.engine->galactic_goal(1, identity->goal) && paid.engine->galactic_potential_for_goal(1, identity->goal) == identity->potential_plan
                    && paid.engine->galactic_reservation_valid(1, 999999, identity->potential_plan), "finished goal retains Potential and exact actor reservation lifetime");
                ai::EngineContractAccess::finish(*paid.engine, paid.scripts);
                const auto& purchase = paid.actions->purchases().at(build);
                const bool salvage = capital == 100;
                expect(purchase.task_finished && purchase.orphan && purchase.salvage == salvage
                    && paid_session.snapshot()->production()->planets.front().queues[0].empty() != salvage,
                    "actual plan teardown keeps selected salvage entry or cancels nonfitting entry after budget selection");
                expect(paid.funding->state().at(1).goals.empty() && paid.funding->state().at(1).dead_goals.empty()
                    && paid.funding->state().at(1).dead_budget == f(salvage ? 100 : 0)
                    && paid_session.snapshot()->player_economy()->players.front().credits == f(200), "salvage changes category/dead budget without granting player credits");
                const auto saved = must(paid.actions->capture()); must(paid.actions->restore(saved));
                expect(must(paid.actions->capture()).components == saved.components, "finished/salvage flags and independently retained actual entry round trip");
                for (unsigned frame = 0; frame < 35; ++frame) (void)must(paid_session.step(executor));
                const auto& settled = paid.actions->purchases().at(build);
                // WGA-159/160: subtract actual orphan installments, independently
                // of completion. Completion does not invent a final debt flush.
                const auto residual = must(eawr::sim::math::subtract(f(salvage ? 100 : 0), settled.billed));
                expect(paid.funding->state().at(1).dead_budget == residual
                    && paid_session.snapshot()->player_economy()->players.front().credits == must(eawr::sim::math::subtract(f(200), settled.billed))
                    && (salvage ? settled.completed && settled.object && settled.billed > Fixed{} : settled.failed && settled.billed == Fixed{}),
                    "actual orphan installments debit aggregate dead budget and credits; completion adds no unsourced residual settlement");
            }
            {
                auto orbital = setup(); orbital.production->planets.front().offers.front().domain = gc::ProductionDomain::space;
                orbital.seats = {{{1}, 1, gc::SeatKind::ai, 0, true, 0}}; // actual orbital completion requires its controller
                auto parent = must(gc::GalacticSession::create(orbital)); Owner built(parent, executor);
                built.facts->types.at(100).channel = gc::ProductionDomain::space;
                built.facts->producers.front().domain = gc::ProductionDomain::space;
                must(built.engine->allocate_galactic_goal(1, 0, built.engine->target_of_object(10)->id));
                expect(ai::EngineContractAccess::selected_reservation(*built.engine), "orbital fixture selects actual paid space production");
                auto& player = ai::EngineContractAccess::player(*built.engine); player.next_function = player.functions.size();
                must(built.engine->service_galactic_system(1, ga::Service::goals, built.scripts, built.sequence));
                ai::EngineContractAccess::add_tasks(*built.engine);
                must(built.engine->service_galactic_system(1, ga::Service::execution, built.scripts, built.sequence));
                const auto build = player.tasks.front().completion;
                for (unsigned frame = 0; frame < 35; ++frame) (void)must(parent.step(executor));
                must(built.world->bind(parent.snapshot(), {}, executor, parent.snapshot()->completed_tick(), parent.next_entity_id()));
                const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
                must(built.engine->begin_galactic_barrier(*built.world,
                    {parent.snapshot()->completed_tick(), parent.snapshot()->clock().galactic_frame}, built.scripts, built.sequence, selected, &executor));
                must(built.engine->service_galactic_system(1, ga::Service::execution, built.scripts, built.sequence));
                const auto& fleet = parent.snapshot()->fleets().front(); const auto& task = player.tasks.front();
                expect(task.finished && task.joined && task.object == fleet.members.front().id && task.object != fleet.id
                    && ai::EngineContractAccess::force(*built.engine).galactic_fleet == fleet.id
                    && must(built.actions->build_actor(1, build)) == task.object,
                    "actual orbital completion keeps outer fleet identity separate from assigned first direct member");
            }
            {
                auto configured = setup(); configured.planets.push_back({20, {f(3), f(4), {}}, 1});
                configured.fiscal->planets.push_back({20, {}}); // fiscal source tables cover every actual planet
                gc::PlanetProduction stage; stage.planet = 20;
                configured.production->planets.push_back(stage);
                configured.fleets = {{30, 1, 10, {{31, 100}}}};
                auto stage_session = must(gc::GalacticSession::create(configured)); Owner staged(stage_session, executor);
                ai::EngineContractAccess::stage_reader_fixture(*staged.engine);
                auto catalog = std::make_shared<ai::galactic_goals::MaterializedPlanCatalog>();
                catalog->plans = staged.engine->plans(); catalog->constraints["FIXTURE"].forces = {{}, {false, false, true, false, {}}};
                staged.engine->set_galactic_stage_catalog(catalog);
                ai::GalacticConnectivity paths; paths.execution_available = true;
                paths.execution_routes = {{1, 10, 20, false, ai::real(7), {}, {}}};
                paths.goal_reach = {{1, 10, "ANY", {10}}, {1, 20, "ANY", {10}}};
                must(staged.world->bind(stage_session.snapshot(), paths, executor, 0, stage_session.next_entity_id()));
                const auto input = staged.world->copy_input();
                expect(std::any_of(input->producers.begin(), input->producers.end(), [](const auto& producer) {
                    return producer.player == 1 && producer.planet == 10 && producer.type == 100
                        && producer.admission == gc::ProductionAdmission::allowed;
                }), "AI stage producer uses content eligibility independently of player payment admission");
                const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
                must(staged.engine->begin_galactic_barrier(*staged.world, {}, staged.scripts, staged.sequence, selected, &executor));
                must(staged.engine->allocate_galactic_goal(1, 0, staged.engine->target_of_object(20)->id));
                ga::FreestoreFacts actor; actor.object = {31, 100, 1, 10, ga::FreestoreKind::unit, false, false, false, {}}; actor.current_type = 100; actor.parent = 30;
                actor.ai_usable = actor.qualified = true;
                must(staged.actions->qualified_freestore().update(actor));
                expect(!staged.engine->galactic_freestore_selection_facts(1, 20, 31, staged.engine->plans().front()), "native reader refuses missing per-object flag instead of inferring garrison from type/parent");
                bool usable = true, garrison = true, combat_skip = false;
                staged.engine->set_galactic_stage_garrison([&](auto, const auto&, auto) { return eawr::core::Result<bool>::success(garrison); });
                staged.engine->set_galactic_stage_combat_skip([&](auto, const auto&, auto) { return eawr::core::Result<bool>::success(combat_skip); });
                staged.engine->set_galactic_stage_usability([&](auto, const auto&, auto) { return eawr::core::Result<bool>::success(usable); });
                must(staged.actions->qualified_freestore().update(actor));
                const auto pair = must(staged.engine->galactic_freestore_selection_facts(1, 20, 31, staged.engine->plans().front()));
                expect(pair.first == ai::real(37) && pair.second, "native stage reader averages helper squared plus actor-stage XY squared over all authored forces");
                {
                    // One (player, target, plan) batch resolves goal type and stages once; each read still answers live.
                    const auto read = staged.engine->galactic_freestore_selection_batch(1, 20, staged.engine->plans().front());
                    expect(must(read(31)) == pair && must(read(31)) == pair, "batch reader repeats the independent per-actor answer");
                    usable = false;
                    expect(must(read(31)).first == ai::galactic_goals::rejected_estimate(), "batch reader reads live source usability per actor");
                    usable = true; combat_skip = true;
                    expect(must(read(31)).first == ai::Real{}, "batch reader reads live combat skip per actor");
                    combat_skip = false;
                    expect(must(read(31)) == pair, "batch reader recovers with the live predicates");
                    expect(!read(32), "batch reader refuses an actor without retained facts like an independent read");
                    expect(!staged.engine->galactic_freestore_selection_batch(1, 20, staged.engine->plans().front())(32)
                        && !staged.engine->galactic_freestore_selection_facts(1, 20, 32, staged.engine->plans().front()),
                        "single-actor wrapper and batch refuse identically");
                }
                {
                    // The kept flags equal the direct producer read for every planet and player, owned or not.
                    for (const unsigned who : {1U, 2U}) {
                        const auto player_id = static_cast<gc::PlayerId>(who);
                        const ai::AllowedProductionSites sites(input, player_id);
                        for (std::size_t index = 0; index < input->targets.size(); ++index) {
                            const auto kept = sites.at(index);
                            expect(kept && kept.value() == ai::allowed_production_site(*input, player_id, input->targets[index].planet),
                                "kept allowed-producer flag equals the direct producer read");
                        }
                    }
                }
                {
                    // A goal proposed inside the pass is seen by the next read: no goal targets planet 10 yet, so the
                    // stage type is unresolved. Stage lists come from the site list, not from producer flags.
                    const auto kept = ai::galactic_selection_work();
                    expect(!staged.engine->galactic_freestore_selection_facts(1, 10, 31, staged.engine->plans().front()),
                        "stage type is unresolved before a goal of the plan targets the planet");
                    must(staged.engine->allocate_galactic_goal(1, 0, staged.engine->target_of_object(10)->id));
                    expect(static_cast<bool>(staged.engine->galactic_freestore_selection_facts(1, 10, 31, staged.engine->plans().front())),
                        "a goal proposed inside the pass resolves the stage type at the next read");
                    const auto reused = ai::galactic_selection_work();
                    expect(reused.allowed_site_reads == kept.allowed_site_reads && reused.allowed_site_reuses == kept.allowed_site_reuses,
                        "WGA-226 resolving a stage list reads no producer admission");
                }
                paths.execution_routes.front().threat = ai::real(5);
                must(staged.world->bind(stage_session.snapshot(), paths, executor, 0, stage_session.next_entity_id()));
                expect(must(staged.engine->galactic_freestore_selection_facts(1, 20, 31, staged.engine->plans().front())).first == ai::parse_real("12.5").value(), "failed helper still contributes XY when another stage helper succeeds");
                usable = false; must(staged.actions->qualified_freestore().update(actor));
                expect(must(staged.engine->galactic_freestore_selection_facts(1, 20, 31, staged.engine->plans().front())).first == ai::galactic_goals::rejected_estimate(), "unusable source rejects actor without a reachable helper");
                combat_skip = true; must(staged.actions->qualified_freestore().update(actor));
                expect(must(staged.engine->galactic_freestore_selection_facts(1, 20, 31, staged.engine->plans().front())).first == ai::Real{}, "native stealth and global proposals have zero stage cost");
                expect(must(staged.engine->galactic_freestore_selection_facts(1, 0, 31, staged.engine->plans().front())).first == ai::Real{}, "global proposal does not invent stage locations");
            }
            {
                auto layout = setup();
                gc::Fleet fleet; fleet.id = 30; fleet.owner = 1; fleet.orbit = 10; fleet.members = {{20, 100}, {21, 100}};
                layout.fleets.push_back(fleet);
                auto session = must(gc::GalacticSession::create(std::move(layout))); Owner owner(session, executor);
                const auto allocated = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
                expect(allocated.has_value(), "real galactic Engine allocates reservation identity for the native pool witness");
                auto& store = owner.actions->qualified_freestore();
                for (const auto id : {20ULL, 21ULL}) {
                    ga::FreestoreFacts facts; facts.object.id = id; facts.object.type = facts.current_type = 100;
                    facts.object.owner = 1; facts.object.planet = 10; facts.parent = 30;
                    facts.object.kind = ga::FreestoreKind::unit;
                    must(store.update(ga::ordinary_freestore_birth(facts)));
                }
                const std::array<eawr::sim::EntityId, 2> offers{20, 21}; must(store.initialize(1, offers));
                owner.actions->bind_freestore_validation([&](const auto& decoded) {
                    for (const auto& [id, facts] : decoded.inventory())
                        expect((id == 20 || id == 21) && facts.object.owner == 1 && facts.parent == 30,
                            "synthetic native pool uses the actual commissioned Engine actor domain");
                    return eawr::core::Result<void>::success();
                });
                must(owner.engine->reserve_galactic_object(1, allocated->goal, 20));
                must(owner.engine->reserve_galactic_object(1, allocated->goal, 21));
                expect(store.reservations(1) && store.reservations(1)->at(20) == allocated->potential_plan
                    && store.reservations(1)->at(21) == allocated->potential_plan
                    && must(owner.engine->galactic_execution_reservations(1)) == *store.reservations(1),
                    "actual Engine writes publish the same potential identity to retained pool reservations");
                const auto engine_before = owner.engine->galactic_execution_reservations(1).value();
                expect(!owner.engine->reserve_galactic_object(1, allocated->goal, 999999)
                    && must(owner.engine->galactic_execution_reservations(1)) == engine_before
                    && *store.reservations(1) == engine_before, "unknown actor refusal leaves both reservation owners unchanged");
                must(owner.engine->release_galactic_goal(1, allocated->goal));
                expect(store.reservations(1)->empty() && store.object_count(1) == 2
                    && must(owner.engine->galactic_execution_reservations(1)).empty(),
                    "actual Engine goal release clears its own holds without removing native pool actors");
            }
            {
                for (unsigned escape = 0; escape != 4; ++escape) {
                    for (const bool breakdown_met : {false, true}) {
                        auto session = must(gc::GalacticSession::create(setup())); Owner witness(session, executor);
                        ai::EngineContractAccess::contrast_fixture(*witness.engine, false);
                        ai::EngineContractAccess::attempted_zero_power_fixture(*witness.engine);
                        ai::EngineContractAccess::isolated_zero_escape(*witness.engine, escape);
                        witness.facts->minimum_cost = escape == 0 ? ai::real(1) : ai::Real{};
                        witness.facts->contrast = {{gc::ProductionDomain::space, 1, breakdown_met ? ai::Real{} : ai::real(10), false},
                            {gc::ProductionDomain::space, 0, ai::Real{}, false}};
                        must(witness.engine->allocate_galactic_goal(1, 0, witness.engine->target_of_object(10)->id));
                        (void)ai::EngineContractAccess::selected_reservation(*witness.engine);
                        const auto& units = ai::EngineContractAccess::player(*witness.engine).proposed.front().potential->units;
                        expect(breakdown_met ? units.size() == 1 : units.empty(),
                            "each isolated zero-contrast escape admits only after the classified breakdown is met");
                    }
                }
            }
            {
                auto contrast_session = must(gc::GalacticSession::create(setup())); Owner contrast(contrast_session, executor);
                ai::EngineContractAccess::contrast_fixture(*contrast.engine, false);
                contrast.facts->contrast = {{gc::ProductionDomain::space, 1, ai::real(10), false}, {gc::ProductionDomain::space, 0, ai::real(10), false}};
                must(contrast.engine->allocate_galactic_goal(1, 0, contrast.engine->target_of_object(10)->id));
                ai::EngineContractAccess::attempted_zero_power_fixture(*contrast.engine);
                expect(!ai::EngineContractAccess::selected_reservation(*contrast.engine), "zero-power parent cannot satisfy classified contrast alone");
                expect(ai::EngineContractAccess::player(*contrast.engine).proposed.front().potential->units.empty(),
                    "zero-contrast escapes (team minimum, minimum cost, required category) need the classified breakdown met; an unmet breakdown rejects the candidate");
                contrast.facts->types.at(100).garrisons = {{200, gc::ProductionDomain::space, ai::real(10), ai::real(1)}};
                expect(ai::EngineContractAccess::selected_reservation(*contrast.engine), "qualified garrison preference and chosen deficit reduction satisfy contrast");
                const auto& selected = *ai::EngineContractAccess::player(*contrast.engine).proposed.front().potential;
                expect(selected.current_contrast[0].force == ai::Real{} && selected.current_contrast[1].force == ai::Real{}, "garrison decreases best category and same-domain total exactly once");
            }
            {
                auto total_session = must(gc::GalacticSession::create(setup())); Owner total(total_session, executor);
                ai::EngineContractAccess::total_force_fixture(*total.engine, true);
                total.facts->types.at(100).terrain_effectiveness = ai::real(1);
                total.facts->contrast = {{gc::ProductionDomain::ground, 0, ai::real(100), false},
                    {gc::ProductionDomain::ground, 1, ai::real(1), false}}; // the one unit covers it
                must(total.engine->allocate_galactic_goal(1, 0, total.engine->target_of_object(10)->id));
                expect(!ai::EngineContractAccess::selected_reservation(*total.engine),
                    "attempted total deficit refuses a plan even when classified force is met");
            }
            {
                auto untouched_session = must(gc::GalacticSession::create(setup())); Owner untouched(untouched_session, executor);
                ai::EngineContractAccess::total_force_fixture(*untouched.engine, false);
                untouched.facts->types.at(100).terrain_effectiveness = ai::real(1);
                untouched.facts->contrast = {{gc::ProductionDomain::ground, 0, ai::real(100), false},
                    {gc::ProductionDomain::ground, 1, ai::Real{}, false}};
                must(untouched.engine->allocate_galactic_goal(1, 0, untouched.engine->target_of_object(10)->id));
                expect(ai::EngineContractAccess::selected_reservation(*untouched.engine),
                    "WGA-508 a unit that only counts against the total force attempts no domain, so its deficit does not refuse the plan");
            }
            for (const bool main_joins : {false, true}) {
                // WGA-508: 102 counts against category 1. While it can only join the escort TaskForce it does not make the domain
                // attempted for main's row, so main's open total force does not refuse the plan; once it can join main, it does.
                // 100 itself counts against nothing. The squadron it brings covers main's category 1, but is no proposal.
                auto session = must(gc::GalacticSession::create(setup())); Owner sides(session, executor);
                ai::EngineContractAccess::escort_fixture(*sides.engine, 1, 0);
                ai::EngineContractAccess::add_type(*sides.engine, 102, "ESCORT_ONLY");
                ai::EngineContractAccess::add_type(*sides.engine, 103, "SQUADRON");
                sides.host->contrast.at(1) = {{0, 102, ai::real(1)}, {0, 103, ai::real(1)}};
                auto& forces = ai::EngineContractAccess::plan(*sides.engine).taskforces;
                forces.at(0).teams = {{1, 1, 0, false, {100}}}; forces.at(1).teams = {{0, 1, 0, false, {102}}};
                if (main_joins) forces.at(0).teams.push_back({0, 1, 0, false, {102}});
                auto& ship = sides.facts->types.at(100); ship.terrain_effectiveness = ai::real(1); ship.cost = ai::real(10);
                sides.facts->types.emplace(102, ship);
                ship.garrisons = {{103, gc::ProductionDomain::ground, ai::real(1), ai::real(1)}};
                auto producer = sides.facts->producers.front(); producer.cost = f(10); sides.facts->producers = {producer};
                producer.type = 102; sides.facts->producers.push_back(producer);
                sides.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(1), false},
                    {gc::ProductionDomain::ground, 0, ai::real(100), false}};
                must(sides.engine->allocate_galactic_goal(1, 0, sides.engine->target_of_object(10)->id));
                const auto plan = ai::EngineContractAccess::selection(*sides.engine);
                expect(!plan.units.empty() && plan.units.front() == 100 && plan.current_contrast.at(0).force == ai::Real{}
                    && plan.current_contrast.at(1).force == ai::real(99) && plan.valid == !main_joins,
                    "WGA-508 a proposal attempts a domain only through a side it can join");
            }
            {
                // WGA-508: nothing in the plan counts against the target's classified force, so no domain is attempted and neither
                // test refuses the plan. It still has to meet everything else.
                using Units = std::vector<gc::TypeId>;
                struct Unattempted {
                    std::int32_t team_minimum, minimum_size, minimum_force, minimum_cost, maximum_cost; std::uint64_t category;
                    bool required, attempted, valid; Units units; const char* rule;
                };
                for (const auto& row : {
                        Unattempted{1, 1, 0, 0, 0, 0, false, false, true, {100}, "the plan stands on its minimums"},
                        Unattempted{1, 1, 0, 0, 0, 0, false, true, false, {}, "the same plan is refused once a type attempts the domain"},
                        Unattempted{2, 0, 0, 0, 0, 0, false, false, false, {100}, "a team below its minimum refuses it"},
                        Unattempted{1, 2, 0, 0, 0, 0, false, false, false, {100}, "a TaskForce below its minimum size refuses it"},
                        Unattempted{1, 0, 1, 0, 0, 0, false, false, false, {100}, "a TaskForce below its minimum force refuses it"},
                        Unattempted{1, 1, 0, 500, 0, 0, false, false, false, {100}, "a plan below its minimum cost is refused"},
                        Unattempted{1, 1, 0, 0, 50, 0, false, false, false, {100}, "a plan above its maximum cost is refused"},
                        Unattempted{1, 1, 0, 0, 0, 4, false, false, false, {100}, "a missing required category refuses it"},
                        Unattempted{0, 0, 0, 0, 0, 0, false, false, false, {}, "a plan without a need takes no unit, and an empty one does not stand"},
                        Unattempted{0, 0, 0, 0, 0, 0, true, false, true, {}, "only a required TaskForce lets an empty plan stand, as in every plan"}}) {
                    auto session = must(gc::GalacticSession::create(setup())); Owner idle(session, executor);
                    ai::EngineContractAccess::contrast_fixture(*idle.engine, false);
                    if (row.attempted) ai::EngineContractAccess::attempted_zero_power_fixture(*idle.engine);
                    auto& definition = ai::EngineContractAccess::plan(*idle.engine); auto& force = definition.taskforces.front();
                    force.teams = {{row.team_minimum, 2, 0, false, {100}}}; force.required = row.required;
                    force.minimum_size = row.minimum_size; force.minimum_force = ai::real(row.minimum_force);
                    if (row.category) definition.required_categories = {row.category};
                    idle.facts->minimum_cost = ai::real(row.minimum_cost); idle.facts->maximum_cost = ai::real(row.maximum_cost);
                    idle.facts->population_check = true; idle.facts->remaining_population = ai::real(1); // room for one unit
                    idle.facts->types.at(100).population = ai::real(1);
                    idle.facts->contrast = {{gc::ProductionDomain::space, 1, ai::real(10), false},
                        {gc::ProductionDomain::space, 0, ai::real(10), false}};
                    must(idle.engine->allocate_galactic_goal(1, 0, idle.engine->target_of_object(10)->id));
                    const auto plan = ai::EngineContractAccess::selection(*idle.engine);
                    expect(plan.units == row.units && plan.valid == row.valid && plan.current_contrast.at(0).force == ai::real(10),
                        std::string("WGA-508 nothing attempted: ") + row.rule);
                }
            }
            for (const bool attempted : {false, true}) {
                // WGA-508: type 100 covers the ground force. The target's space force has another category. The plan stands while
                // nothing in it counts against that category, and is refused when 100 does, which cannot reach space.
                auto session = must(gc::GalacticSession::create(setup())); Owner domains(session, executor);
                ai::EngineContractAccess::strength_fixture(*domains.engine);
                if (attempted) domains.host->contrast[2].push_back({0, 100, ai::real(1)});
                domains.facts->types.at(100).terrain_effectiveness = ai::real(1); domains.facts->types.at(100).cost = ai::real(10);
                domains.facts->producers.front().cost = f(10);
                domains.facts->contrast = {{gc::ProductionDomain::ground, 0, ai::real(10), false},
                    {gc::ProductionDomain::space, 0, ai::real(10), false}, {gc::ProductionDomain::ground, 1, ai::real(10), false},
                    {gc::ProductionDomain::space, 2, ai::real(10), false}};
                must(domains.engine->allocate_galactic_goal(1, 0, domains.engine->target_of_object(10)->id));
                const auto plan = ai::EngineContractAccess::selection(*domains.engine);
                expect(plan.units == std::vector<gc::TypeId>{100} && plan.current_contrast.at(2).force == ai::Real{}
                    && plan.current_contrast.at(3).force == ai::real(10) && plan.valid == !attempted,
                    "WGA-508 a domain that nothing attempted does not refuse a plan that covers the other one");
            }
            {
                auto qualified_session = must(gc::GalacticSession::create(setup())); Owner qualified(qualified_session, executor);
                ai::EngineContractAccess::contrast_fixture(*qualified.engine, false);
                ai::EngineContractAccess::plan_contrast_fixture(*qualified.engine);
                // The parent has no power, but it counts against the category, so space is attempted (WGA-508).
                ai::EngineContractAccess::plan(*qualified.engine).galactic_contrast[1].push_back({0, 100, ai::real(1)});
                qualified.facts->unscaled_domain_totals = true;
                qualified.facts->contrast = {{gc::ProductionDomain::ground, 0, ai::Real{}, false},
                    {gc::ProductionDomain::space, 0, ai::real(10), false},
                    {gc::ProductionDomain::ground, 1, ai::Real{}, false},
                    {gc::ProductionDomain::space, 1, ai::real(10), false}};
                qualified.facts->types.at(100).garrisons = {{200, gc::ProductionDomain::ground, ai::real(40), ai::real(1) / ai::real(2), true, ai::real(4)}};
                must(qualified.engine->allocate_galactic_goal(1, 0, qualified.engine->target_of_object(10)->id));
                qualified.facts->population_check = true; qualified.facts->remaining_population = ai::real(3);
                expect(!ai::EngineContractAccess::selected_reservation(*qualified.engine),
                    "qualified garrison uses its own population cost to reject an insufficient classified build capacity");
                qualified.facts->remaining_population = ai::real(4);
                expect(ai::EngineContractAccess::selected_reservation(*qualified.engine),
                    "plan-specific matrix and terrain-adjusted ground garrison satisfy the space main contrast");
                const auto& selected = *ai::EngineContractAccess::player(*qualified.engine).proposed.front().potential;
                expect(selected.target_contrast[1].force == ai::real(10) && selected.target_contrast[3].force == ai::real(20),
                    "production target totals stay unscaled while classified force receives the plan multiplier");
                expect(selected.current_contrast[3].force == ai::real(-20) && selected.current_contrast[1].force == ai::real(-30)
                    && selected.current_contrast[0].force == ai::Real{},
                    "garrison space reduction omits terrain and subtracts raw power from the matched domain total");
            }
            {
                auto fallback_session = must(gc::GalacticSession::create(setup())); Owner fallback(fallback_session, executor);
                ai::EngineContractAccess::contrast_fixture(*fallback.engine, false);
                ai::EngineContractAccess::plan_contrast_fixture(*fallback.engine);
                fallback.facts->unscaled_domain_totals = true;
                fallback.facts->contrast = {{gc::ProductionDomain::ground, 0, ai::Real{}, false},
                    {gc::ProductionDomain::space, 0, ai::real(16777219), false},
                    {gc::ProductionDomain::ground, 1, ai::Real{}, false},
                    {gc::ProductionDomain::space, 1, ai::Real{}, false}};
                fallback.facts->types.at(100).garrisons = {{200, gc::ProductionDomain::space, ai::real(2), ai::real(1) / ai::real(2), true}};
                must(fallback.engine->allocate_galactic_goal(1, 0, fallback.engine->target_of_object(10)->id));
                expect(ai::EngineContractAccess::selected_reservation(*fallback.engine), "unclassified qualified garrison preserves ordinary minimum-roster selection");
                const auto& selected = *ai::EngineContractAccess::player(*fallback.engine).proposed.front().potential;
                expect(selected.current_contrast[1].force == ai::real(16777217),
                    "garrison without a classified match reduces its inferred-domain total without binary32 residual rounding");
            }
            {
                auto zero_session = must(gc::GalacticSession::create(setup())); Owner zero(zero_session, executor);
                ai::EngineContractAccess::contrast_fixture(*zero.engine, true);
                zero.facts->contrast = {{gc::ProductionDomain::ground, 0, ai::real(10), false}};
                must(zero.engine->allocate_galactic_goal(1, 0, zero.engine->target_of_object(10)->id));
                expect(ai::EngineContractAccess::selected_reservation(*zero.engine), "eligible unclassified deficit admits zero contrast without an unmet team minimum");
                expect(ai::EngineContractAccess::player(*zero.engine).proposed.front().potential->units == std::vector<gc::TypeId>{100}, "unclassified fallback selects candidate with no minimum-roster requirement");
            }
            {
                auto limit_session = must(gc::GalacticSession::create(setup())); Owner limit(limit_session, executor);
                ai::EngineContractAccess::structure_fixture(*limit.engine);
                limit.facts->types.at(100).structure = true; limit.facts->types.at(100).instance_remaining = 1;
                limit.facts->remaining_structure_slots_by_channel[0] = 2;
                must(limit.engine->allocate_galactic_goal(1, 0, limit.engine->target_of_object(10)->id));
                expect(!ai::EngineContractAccess::selected_reservation(*limit.engine), "unqualified target quote refuses a targeted structure");
                limit.facts->types.at(100).target_cost = ai::real(250); limit.facts->types.at(100).target_build_seconds = ai::real(1);
                expect(!ai::EngineContractAccess::selected_reservation(*limit.engine), "target quote controls admission independently of raw roster cost");
                limit.facts->types.at(100).target_cost = ai::real(100);
                expect(ai::EngineContractAccess::selected_reservation(*limit.engine), "one allowed structure remains a valid selected roster");
                expect(ai::EngineContractAccess::player(*limit.engine).proposed.front().potential->units.size() == 1,
                    "per-type allowance one prevents a second structure despite two free channel slots");
            }
            {
                auto income_session = must(gc::GalacticSession::create(setup())); Owner income(income_session, executor);
                auto state = income.funding->state(); auto& category = state.at(1).categories.at(1);
                category.cash = category.available_cash = {}; category.income = category.available_income = f(200);
                must(income.funding->restore(std::move(state)));
                ai::EngineContractAccess::player(*income.engine).maintenance_due = false;
                must(income.engine->allocate_galactic_goal(1, 0, income.engine->target_of_object(10)->id));
                expect(ai::EngineContractAccess::selected_reservation(*income.engine),
                    "zero estimate supplements half-time income independently of maintenance eligibility");
                expect(income.funding->ledger(1)->goals.begin()->second.capital == Fixed{},
                    "half-time admission uses income without invented capital");
            }
            {
                auto session = must(gc::GalacticSession::create(setup())); Owner indexed(session, executor);
                auto view = std::make_shared<foc::detail::WorldView>(*indexed.host->view);
                for (eawr::sim::EntityId id = 20; id <= 26; ++id) {
                    foc::detail::ViewUnit unit; unit.id = id; unit.owner = id == 25 ? 2 : 1;
                    unit.type = id == 26 ? 101 : 100; view->units.push_back(unit);
                }
                indexed.host->view = view;
                for (const auto& [id, cost] : {std::pair{20ULL, 5}, {21ULL, 1}, {22ULL, 1},
                        {23ULL, 0}, {24ULL, 0}, {25ULL, 0}, {26ULL, 0}, {999ULL, 0}})
                    indexed.facts->freestore.push_back({id, ai::real(cost), false, id == 26 ? 101ULL : 100ULL, false});
                must(indexed.engine->allocate_galactic_goal(1, 0, indexed.engine->target_of_object(10)->id));
                const auto result = ai::EngineContractAccess::indexed_selection(*indexed.engine);
                expect(result.freestore == std::vector<eawr::sim::EntityId>{21, 22, 20, 0},
                    "typed cursors keep path/identity ties and skip reserved, assigned, foreign and absent actors");
                expect(result.sources == std::vector<std::uint8_t>{0, 0, 0, 2} && result.producers.back() == 10
                    && result.cost == ai::real(100), "incremental queue estimate includes only the chosen production subset");
                // PL-21: the first selection of a potential plan still offers what another goal holds.
                const auto first = ai::EngineContractAccess::indexed_selection(*indexed.engine, true);
                expect(first.freestore == std::vector<eawr::sim::EntityId>{23, 21, 22, 20},
                    "a first selection offers the unit another goal holds, never assigned, foreign or absent actors");
            }
            {
                // WGA-60: being held does not change a unit's distance weight.
                auto session = must(gc::GalacticSession::create(setup())); Owner held(session, executor, true);
                auto view = std::make_shared<foc::detail::WorldView>(*held.host->view);
                for (const auto& [id, type] : {std::pair{23ULL, 100ULL}, {26ULL, 101ULL}}) {
                    foc::detail::ViewUnit unit; unit.id = id; unit.owner = 1; unit.type = type; view->units.push_back(unit);
                }
                held.host->view = view;
                held.facts->types.emplace(101, held.facts->types.at(100));
                held.facts->freestore = {{23, ai::real(0), false, 100, false}, {26, ai::real(1), false, 101, false}};
                must(held.engine->allocate_galactic_goal(1, 0, held.engine->target_of_object(10)->id));
                const auto choice = ai::EngineContractAccess::held_type_choice(*held.engine);
                expect(choice.freestore == std::vector<eawr::sim::EntityId>{23},
                    "the nearer held unit beats a farther free one of another type");
            }
            {
                // WGA-443: a unit counts with its full power of 10 for the TaskForce's minimum strength, whatever its damage.
                // Against the target it counts with the share its health leaves (WGA-66).
                struct Damaged { bool half; std::int32_t minimum, target; bool valid; std::int32_t left; const char* rule; };
                for (const auto& row : {
                        Damaged{true, 10, 5, true, 0, "a damaged unit meets a minimum of its full power"},
                        Damaged{true, 11, 5, false, 0, "a damaged unit does not meet a minimum above its full power"},
                        Damaged{true, 0, 10, false, 5, "a damaged unit still covers only its health's share of the target"},
                        Damaged{false, 10, 10, true, 0, "an undamaged unit counts fully for both"}}) {
                    auto session = must(gc::GalacticSession::create(setup())); Owner fleet(session, executor);
                    ai::EngineContractAccess::strength_fixture(*fleet.engine);
                    auto& definition = ai::EngineContractAccess::plan(*fleet.engine);
                    definition.allow_free_store = true; definition.taskforces.front().minimum_force = ai::real(row.minimum);
                    auto view = std::make_shared<foc::detail::WorldView>(*fleet.host->view);
                    foc::detail::ViewUnit unit; unit.id = 21; unit.owner = 1; unit.type = 100;
                    if (row.half) unit.health = ai::real(1) / ai::real(2);
                    view->units.push_back(unit); fleet.host->view = view;
                    fleet.facts->types.at(100).terrain_effectiveness = ai::real(1);
                    fleet.facts->freestore = {{21, ai::real(0), false, 100, false}}; fleet.facts->producers.clear();
                    fleet.facts->contrast = {{gc::ProductionDomain::ground, 1, ai::real(row.target), false},
                        {gc::ProductionDomain::ground, 0, ai::real(row.target), false}};
                    must(fleet.engine->allocate_galactic_goal(1, 0, fleet.engine->target_of_object(10)->id));
                    const auto plan = ai::EngineContractAccess::selection(*fleet.engine);
                    expect(plan.freestore == std::vector<eawr::sim::EntityId>{21} && plan.valid == row.valid
                        && plan.current_contrast.at(0).force == ai::real(row.left) && plan.current_contrast.at(1).force == ai::real(row.left),
                        std::string("WGA-443: ") + row.rule);
                }
            }
            auto combined = setup(); combined.planets.push_back({20, {f(12), {}, {}}, 1});
            combined.fiscal->planets.push_back({20, {}});
            combined.seats = {{{1}, 1, gc::SeatKind::ai, 0, true, 0}}; // actual native fleet commands require an active issuer
            auto second = combined.production->planets.front(); second.planet = 20; combined.production->planets.push_back(second);
            combined.rules.maximum_fleet_movement_distance = f(12);
            combined.fleets = {{30, 1, 10, {{31, 101}, {32, 101}}}};
            combined.fleet_control->types.push_back({101, false, true, false});
            combined.movement.emplace(); auto& movement = *combined.movement;
            movement.mode_modifier = f(1); movement.types = {{100, f(1), f(100), 0, true}, {101, f(1), f(10), 0, true}};
            movement.players = {{1, f(1), f(1), false}}; movement.planets = {{10, f(1), false}, {20, f(1), false}};
            movement.access = {{1, 10, true, false}, {1, 20, true, false}};
            // The real move creates another fleet record, so the actor table must
            // already qualify the existing fleet and both literal members.
            combined.census.emplace(); combined.census->types = {{100, {}}, {101, {}}};
            combined.census->players = {{1, 0, false, {}}};
            combined.census->objects = {
                {10, 100, 1, 10, 0, false, false, 100, 0, gc::ActorCombatRole::ordinary},
                {20, 100, 1, 20, 0, false, false, 100, 0, gc::ActorCombatRole::ordinary},
                {30, 100, 1, 10, 10, false, false, 100, 0, gc::ActorCombatRole::fleet},
                {31, 101, 1, 10, 30, false, false, 101, 0, gc::ActorCombatRole::ordinary},
                {32, 101, 1, 10, 30, false, false, 101, 0, gc::ActorCombatRole::ordinary}};
            auto session = must(gc::GalacticSession::create(combined)); Owner owner(session, executor);
            ai::EngineContractAccess::staging_fixture(*owner.engine); owner.facts->force_stages = {10};
            const auto identity = must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(10)->id));
            expect(identity.has_value(), "authored positive fixture allocates a retained goal");
            owner.facts->complete = false;
            expect(!ai::EngineContractAccess::selected_reservation(*owner.engine), "incomplete provider refuses selection and reservation");
            owner.facts->complete = true;
            expect(ai::EngineContractAccess::selected_reservation(*owner.engine), "live selection uses D estimator and C feasibility/reservation");
            auto& player = ai::EngineContractAccess::player(*owner.engine);
            expect(player.reserved_credits.empty() && session.snapshot()->player_economy()->players.front().credits == f(200), "reservation never prepays a tactical wallet");
            expect(owner.funding->ledger(1)->goals.at(identity->goal).capital == f(100), "C owns the actual reservation");
            ai::EngineContractAccess::pending_reservation(*owner.engine, identity->goal);
            const auto reservations = must(owner.engine->galactic_execution_reservations(1));
            expect(reservations == std::map<eawr::sim::EntityId, std::uint64_t>{{999999, identity->potential_plan}},
                "execution copy preserves pending-absent actor to exact potential plan identity");
            const auto digest = eawr::core::sha256_hex(std::span<const std::uint8_t>{});
            ai::GoalStateContributor codec(owner.engine, digest); const auto saved = must(codec.capture());
            must(codec.restore(saved)); owner.engine->set_galactic_funding(owner.funding);
            expect(must(codec.capture()).components == saved.components, "mid-reservation native restore is byte identical");
            expect(must(owner.engine->galactic_execution_reservations(1)) == reservations,
                "execution reservation copy survives native restore without actor remapping");
            const std::array restored_selection{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
            must(owner.engine->begin_galactic_barrier(*owner.world, {}, owner.scripts, owner.sequence, restored_selection, &executor));
            auto& restored = ai::EngineContractAccess::player(*owner.engine); restored.next_function = restored.functions.size();
            expect(restored.exclusion_counts.at("EXCLUDED") == 1, "global exclusion registered once");
            must(owner.engine->service_galactic_system(1, ga::Service::goals, owner.scripts, owner.sequence));
            expect(restored.active.size() == 1 && restored.active.front().plan != 0, "live completed pass attaches after successful reserve");
            expect(ai::EngineContractAccess::force(*owner.engine).galactic_stage == 10, "attachment retains the qualified force staging planet");
            const auto staged = must(codec.capture()); must(codec.restore(staged));
            expect(ai::EngineContractAccess::force(*owner.engine).galactic_stage == 10, "force staging planet round trips in the native codec");
            ai::EngineContractAccess::force_stage(*owner.engine, 999998);
            record_digest_contract(codec, "missing stage remains represented by native records");
            expect(!codec.capture(), "missing staging planet refuses canonical native capture");
            ai::EngineContractAccess::force_stage(*owner.engine, 10);
            must(owner.engine->begin_galactic_barrier(*owner.world, {}, owner.scripts, owner.sequence, restored_selection, &executor));
            ai::EngineContractAccess::add_tasks(*owner.engine);
            must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
            auto& resumed = ai::EngineContractAccess::player(*owner.engine);
            const auto build = resumed.tasks.front().completion;
            expect(build != 0 && !resumed.tasks.front().finished && session.snapshot()->production()->planets.front().queues[0].front().build_id == build,
                "execution waits on real paid admission build ID");
            const auto head = must(owner.actions->build_head(1, build));
            expect(head.entry && head.entry->build_id == build && head.progress == ai::Real{} && head.remaining_seconds == ai::real(1), "actual head retains build, sampled progress and independent countdown");
            const auto rows = must(owner.engine->galactic_build_budgets(*owner.actions, *owner.funding));
            expect(rows->size() == 1 && rows->front().builder == 1 && rows->front().planet == 10 && rows->front().build == build
                && rows->front().type == 100 && rows->front().cost_to_completion == ai::real(100) && rows->front().spendable == ai::real(100), "live publication carries exact task/head builder and retained goal values");
            expect(must(owner.engine->galactic_build_remaining_cost(1, resumed.tasks.front())) == f(100), "task remaining price differs from goal-budget quote");
            const auto production_revision = owner.actions->build_state_revision();
            const auto cached_builds = ai::EngineContractAccess::build_cache(*owner.engine);
            ga::FreestoreFacts moving; moving.object = {31, 101, 1, 10, ga::FreestoreKind::unit, false, false, false, {}}; moving.current_type = 101;
            moving.parent = 30; moving.ai_usable = moving.qualified = true;
            must(owner.actions->qualified_freestore().update(moving));
            const std::array<eawr::sim::EntityId, 1> offers{31}; must(owner.actions->qualified_freestore().initialize(1, offers));
            owner.actions->bind_admission_gate([] { return false; });
            owner.actions->bind_movement([](auto, const gc::GalacticSnapshot& snapshot) {
                ga::NativeActions::MovementInput input; input.ai_player = true;
                for (const auto& planet : snapshot.planets()) { gc::PathPlanet access; access.id = planet.id;
                    access.relation = gc::PathRelation::allied; input.access.push_back(access); input.orbital_occupants[planet.id] = 0; }
                return eawr::core::Result<ga::NativeActions::MovementInput>::success(std::move(input));
            }, [] { return false; }, [&session](auto player, auto fleet) { return session.recheck_native_orbit(player, fleet); });
            owner.actions->bind_freestore_movement([](auto, const auto& facts, const auto&) {
                ga::NativeActions::FreestoreMoveInput input; input.actor_valid = input.source_ai_usable = true;
                input.grandparent = facts.object.planet;
                return eawr::core::Result<ga::NativeActions::FreestoreMoveInput>::success(input);
            });
            // Publish the real packed execution route before direct freestore
            // admission, as in the movement fixture (WGA-385..389).
            ga::ExecutionRouteInput route; route.player = 1; route.maximum_distance = ga::Number(12);
            for (const auto& planet : session.snapshot()->planets())
                route.planets.push_back({planet.id, planet.position, {}, {}, {}, true});
            auto route_build = must(ga::build_execution_routes(route, executor));
            auto route_cache = std::make_shared<ga::ExecutionRoutes>(); route_cache->available = true;
            route_cache->rows = std::move(route_build.rows); route_cache->paths = std::move(route_build.paths);
            owner.actions->bind_freestore_path([route_cache](gc::PlayerId player_id, const gc::GalacticSnapshot& snapshot,
                gc::PlanetId source, gc::PlanetId destination) {
                using Result = eawr::core::Result<ga::NativeActions::FreestorePathInput>;
                auto found = ga::cached_execution_path(*route_cache, player_id, source, destination);
                if (!found) return Result::failure(found.error());
                ga::NativeActions::FreestorePathInput input;
                input.planets = std::move(found.value().planets); input.threat = found.value().threat;
                input.next_occupant = gc::PlayerId{0};
                if (input.planets.size() > 1) for (const auto& fleet : snapshot.fleets())
                    if (fleet.orbit == input.planets[1] && !fleet.motion.transit) { input.next_occupant = fleet.owner; break; }
                return Result::success(std::move(input));
            }, [] { return false; });
            owner.actions->bind_freestore_validation([](const auto&) { return eawr::core::Result<void>::success(); });
            expect(must(owner.actions->admit_freestore_move(1, 31, 20)), "actual paid head and freestore move coexist before union codec restore");
            build_alloc_probe::calls.store(0, std::memory_order_relaxed);
            build_alloc_probe::armed.store(true, std::memory_order_relaxed);
            const auto unchanged = owner.engine->galactic_build_budgets(*owner.actions, *owner.funding);
            build_alloc_probe::armed.store(false, std::memory_order_relaxed);
            expect(unchanged && unchanged.value().get() == rows.get()
                && unchanged.value()->front().build == build
                && owner.actions->build_state_revision() == production_revision
                && ai::EngineContractAccess::build_cache(*owner.engine) == cached_builds
                && build_alloc_probe::calls.load(std::memory_order_relaxed) == 0,
                "freestore-only writes reuse immutable task storage with no rescan or allocation");
            const auto movement_request = owner.actions->movements().begin()->first;
            const auto associated = must(codec.capture()); const auto producer_saved = must(owner.actions->capture());
            must(codec.restore(associated)); owner.engine->set_galactic_funding(owner.funding); must(owner.actions->restore(producer_saved));
            expect(must(codec.capture()).components == associated.components && must(owner.actions->capture()).components == producer_saved.components,
                "actual associated task, head and producer references round trip before continuation");
            must(owner.engine->begin_galactic_barrier(*owner.world, {}, owner.scripts, owner.sequence, restored_selection, &executor));
            auto& continued = ai::EngineContractAccess::player(*owner.engine);
            expect(must(owner.engine->galactic_build_budgets(*owner.actions, *owner.funding))->front().build == build
                && owner.actions->movements().at(movement_request).freestore_actor == 31
                && owner.actions->qualified_freestore().facts(31)->tracked_movement,
                "union restore republishes actual paid head and retained freestore movement association together");
            for (unsigned frame = 0; frame < 35; ++frame) (void)must(session.step(executor));
            must(owner.world->bind(session.snapshot(), {}, executor, session.snapshot()->completed_tick(), session.next_entity_id()));
            must(owner.engine->begin_galactic_barrier(*owner.world, {session.snapshot()->completed_tick(), session.snapshot()->clock().galactic_frame},
                owner.scripts, owner.sequence, restored_selection, &executor));
            must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
            const auto& task = continued.tasks.front();
            expect(task.finished && !task.failed && task.object != 0 && task.object != build, "exact completion actor differs from admitted build identity");
            expect(session.snapshot()->production()->planets.front().objects.front().id == task.object, "build observer resolves actual producer-created actor");
            ai::EngineContractAccess::force_stage(*owner.engine, task.object);
            record_digest_contract(codec, "nonplanet stage remains represented by native records");
            expect(!codec.capture(), "live nonplanet actor cannot stand in for a staging planet");
            ai::EngineContractAccess::force_stage(*owner.engine, 10);
            ai::EngineContractAccess::release_twice(*owner.engine);
            expect(continued.exclusion_counts.at("EXCLUDED") == 0, "repeated release unregisters exclusions once and retains zero row");
            expect(must(owner.engine->galactic_execution_reservations(1)).empty(), "release clears pending-absent execution reservation copy");
            const auto trace = session.state_sha256() + must(owner.actions->state_hash()) + must(codec.state_hash());
            if (baseline.empty()) baseline = trace; else expect(trace == baseline, "live selection/reservation/paid execution equality at 1/2/4/8");
        }
    } catch (const std::exception& error) { galactic_test::expect(false, error.what()); }
    return galactic_test::failures == 0 ? 0 : 1;
}
