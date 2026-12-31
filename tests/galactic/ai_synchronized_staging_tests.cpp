#include "ai_selector_test_support.hpp"
#include "galactic_ai_battle_listener.hpp"

// WGA-351/485: one member fails or is lost and the others go on: no way to the stage (2: the member at the stage forms alone), a
// blockade before the departure (7), a retreat from the stage (10), a loss during the countdown (23), a loss of the last member waited
// for (26), and a loss after a synchronized departure (28). The first fleet to join releases everyone on retreat.
static bool partial(unsigned scenario) {
    return scenario == 2 || scenario == 7 || scenario == 10 || scenario == 23 || scenario == 26 || scenario == 28;
}
enum class StagingLoss { normal, sole, both, listed, replacement, release, release_all };
// `queued` switches the planet queues on, which no ship that the plan already has may notice.
static std::string assembly_case(const eawr::sim::PartitionExecutor& executor, unsigned scenario, bool sparse,
    unsigned removal = 0, bool queued = false, StagingLoss loss = StagingLoss::normal, bool sync_retreat = false, bool other_retreat = false) {
    const bool release = loss == StagingLoss::release || loss == StagingLoss::release_all;
    const bool sole_loss = loss == StagingLoss::sole || loss == StagingLoss::listed || release;
    const auto retreat_actor = sync_retreat != other_retreat ? 103ULL : 100ULL;
    // 26 and 27 are ordinary, on the longer way of the synchronized ones. In 27 a member is lost after the group was formed. In 29 a
    // member comes from planet 40 by way of 30, finds the stage closed there and stops: it has not failed, and the others form.
    const bool synchronized = sync_retreat || scenario == 4 || (scenario >= 14 && scenario != 26 && scenario != 27);
    auto configured = setup();
    configured.players.push_back({2, 2, 0});
    configured.seats = {{{1}, 1, gc::SeatKind::ai, 0, true, 0}};
    auto neutral = configured.player_economy->players.front(); neutral.player = 2;
    configured.player_economy->players.push_back(neutral);
    configured.fiscal->players.push_back({2, false, f(1)});
    auto production_player = configured.production->players.front(); production_player.player = 2;
    configured.production->players.push_back(production_player);
    configured.planets.push_back({20, {f(6), {}, {}}, 1});
    configured.planets.push_back({30, {f(sync_retreat || scenario >= 14 ? 18 : 12), {}, {}}, 1});
    if (scenario == 29) configured.planets.push_back({40, {f(30), {}, {}}, 1});
    configured.rules.maximum_fleet_movement_distance = scenario == 2 ? f(1) : sync_retreat || scenario >= 14 ? f(12) : f(6);
    configured.fleets = {{scenario == 29 ? 39ULL : 40ULL, 1, scenario == 0 ? 20ULL : 10ULL, {{100, 100}, {101, 100}}},
        {41, 1, 20, {{102, 100}}}, {42, 1, scenario == 0 ? 20ULL : scenario == 29 ? 40ULL : 30ULL, {{103, 100}}}};
    const bool ground = (scenario >= 5 && scenario <= 7) || scenario == 11 || scenario == 13 || scenario == 19 || scenario == 20 || scenario == 22;
    const bool native_frontier = scenario == 12 || scenario == 13;
    if (scenario == 12) configured.fleets.front().members.push_back({104, 100});
    if (ground) {
        configured.fleets = (scenario == 11 || scenario == 13 || scenario == 20 || scenario == 22) ? std::vector<gc::Fleet>{} : std::vector<gc::Fleet>{{40, 1, 10, {{101, 100}}}};
        configured.fleet_control->types.front().transport = true;
        if (scenario == 7) {
            configured.fleet_control->types.push_back({101, false, true, false});
            configured.fleets.push_back({50, 2, 30, {{110, 101}}});
        }
    }
    configured.movement.emplace(); auto& movement = *configured.movement;
    movement.mode_modifier = f(1); movement.types = {{100, f(1), f(100), 0, true, false, false, false}};
    if (ground) {
        movement.types.front().transport = true;
        movement.contents = {{100, {}}, {101, {}}, {102, {}}, {103, {}}};
        if (scenario == 7) movement.types.push_back({101, f(1), f(100), 0, true, false, false, false});
    }
    movement.players = {{1, f(1), f(1), false}, {2, f(1), f(1), false}};
    configured.control.emplace(); auto& control = *configured.control;
    control.change_seconds = f(7); control.max_ground_forces = scenario == 6 ? 1U : 10U;
    control.players = {{1, false, true, 1}, {2, true, false, 2}};
    control.relations = {{1, 1, true}, {1, 2, false}, {2, 1, false}, {2, 2, true}};
    control.types = {{100, 0, false, ground}};
    if (scenario == 7) control.types.push_back({101, 0, false, false});
    for (const auto& planet : configured.planets) {
        if (planet.id != 10) {
            configured.fiscal->planets.push_back({planet.id, {}});
            auto producer = configured.production->planets.front(); producer.planet = planet.id;
            configured.production->planets.push_back(producer);
        }
        movement.planets.push_back({planet.id, f(1), false});
        for (const auto& player : configured.players) movement.access.push_back({player.player_id, planet.id, true, false});
        gc::ControlPlanet surface; surface.planet = planet.id; surface.type = 1000;
        surface.surface_accessible = true; surface.ground_base = {1, 1};
        if (ground) surface.landed = {{planet.id == 10 ? 100ULL : planet.id == 20 ? 102ULL : 103ULL, 100, 1}};
        if ((scenario == 11 || scenario == 13 || scenario == 20 || scenario == 22) && planet.id == 10) surface.landed.push_back({101, 100, 1});
        control.planets.push_back(surface);
    }
    {
        // Native movement publication and direct landing both consume actual
        // actor traits, including the qualified per-fleet stealth predicate.
        configured.census = gc::PopulationCensus{{{100, {}, 0}, {1000, {}, 0}, {2000, {}, 0}},
            {{1, 100, false, {}}, {2, 100, false, {}}}, {}};
        if (scenario == 7) configured.census->types.insert(configured.census->types.begin() + 1, {101, {}, 0});
        const auto record = [&](auto id, auto type, auto owner, auto planet, auto parent, auto role) {
            gc::CensusObject row; row.id = id; row.original_type = row.current_type = type;
            row.owner = owner; row.planet = planet; row.container = parent; row.combat_role = role;
            if ((scenario == 8 || scenario == 21) && (id == 100 || id == 102 || id == 103)) {
                row.abilities.present = row.abilities.combat_skip = true;
            }
            configured.census->objects.push_back(row);
        };
        for (const auto& planet : configured.planets)
            record(planet.id, 1000, planet.owner, planet.id, 0, gc::ActorCombatRole::ordinary);
        for (const auto& fleet : configured.fleets) {
            record(fleet.id, 2000, fleet.owner, fleet.orbit, fleet.orbit, gc::ActorCombatRole::fleet);
            for (const auto& member : fleet.members)
                record(member.id, member.type, fleet.owner, fleet.orbit, fleet.id,
                    ground && member.type == 100 ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary);
        }
        for (const auto& surface : control.planets) for (const auto& member : surface.landed)
            record(member.id, member.type, member.owner, surface.planet, surface.planet, gc::ActorCombatRole::transport);
        std::sort(configured.census->objects.begin(), configured.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    }
    std::sort(movement.access.begin(), movement.access.end(), [](const auto& a, const auto& b) { return std::pair{a.player, a.planet} < std::pair{b.player, b.planet}; });
    auto session = must(gc::GalacticSession::create(configured)); Owner owner(session, executor, scenario == 7); owner.listen();
    if (queued) owner.engine->set_galactic_build_sites([](auto, auto, auto, bool, auto, auto) {
        return eawr::core::Result<ai::GalacticBuildSites>::success(ai::GalacticBuildSites{});
    });
    owner.world->enable_sparse_native_frontiers(sparse);
    const auto edge = [&](gc::PlanetId from, gc::PlanetId to) {
        const auto* node = session.graph() ? session.graph()->node(from) : nullptr;
        return node && std::any_of(node->edges.begin(), node->edges.end(), [&](const auto& row) { return row.to == to; });
    };
    expect(edge(10, 20) == (scenario != 2) && edge(30, 20) == (scenario != 2),
        "assembly fixture has actual connected gather routes or the explicit disconnected-path witness");
    for (const auto actor : {100ULL, 102ULL, 103ULL}) {
        const auto location = owner.actions->assembly_location(1, actor);
        const auto planet = scenario == 0 ? 20ULL : actor == 100 ? 10ULL : actor == 102 ? 20ULL : scenario == 29 ? 40ULL : 30ULL;
        expect(location && location->planet == planet && !location->transit && location->landed == ground
            && (location->fleet != 0) == !ground, "assembly fixture actors have their claimed real starting parents");
        if (ground || scenario == 8 || scenario == 21) {
            const auto rows = session.snapshot()->actor_records();
            const auto record = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.id == actor; });
            expect(record != rows.end() && record->current_type == 100 && record->owner == 1
                && record->combat_role == (ground ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary),
                "transport/stealth fixture has the native actor census required by its actual readers");
        }
        if (scenario == 8 || scenario == 21) expect(must(session.snapshot()->actor_combat_skip(actor)),
            "stealth fixture has an actual current per-object combat-skip ability");
    }
    const auto previous = owner.actions->assembly_location(1, 101);
    expect(previous && previous->planet == (scenario == 0 ? 20ULL : 10ULL) && previous->landed == (scenario == 11 || scenario == 13 || scenario == 20 || scenario == 22),
        "former or earlier-block fixture member has its real claimed landed/orbital parent");
    if (!ground) {
        const auto selected = owner.actions->assembly_location(1, 100);
        expect(selected && selected->fleet && selected->fleet == previous->fleet,
            "space fixture starts with selected and unselected actors in the same real fleet");
    }
    if (scenario == 6) expect(must(session.native_transport_landing_available(1, 20))
        == gc::GalacticSession::NativeTransportLandingGate::capacity,
        "limited-room fixture starts with the real surface at its authored capacity");
    if (scenario == 7) {
        const auto& states = session.snapshot()->control()->state;
        const auto source = std::find_if(states.begin(), states.end(), [](const auto& row) { return row.planet == 30; });
        expect(source != states.end() && source->blockaded, "blockade fixture has actual ordinary enemy presence before assignment");
    }
    ai::GalacticConnectivity staging_connectivity;
    if (synchronized) {
        std::vector<ai::GalacticExecutionRoute> routes;
        for (const auto& from : configured.planets) for (const auto& to : configured.planets) {
            auto distance = eawr::script::numeric::from_fixed(must(eawr::sim::math::subtract(from.position.x, to.position.x)));
            if (distance < ai::Real{}) distance = -distance;
            if (scenario == 16) distance = ai::to_single(distance / ai::real(2)); // stale estimate, real travel stays late
            routes.push_back({1, from.id, to.id, false, distance, {}, {}});
        }
        staging_connectivity.execution_available = true; staging_connectivity.revision = 1;
        staging_connectivity.execution_routes = routes;
        must(owner.world->publish_execution_routes(true, 1, std::move(routes)));
        if (scenario >= 24) {
            // Scenarios 24/25 read the stock staging-speed reader over an authored content row for type 100. In 24 that row is a
            // squadron type (craft) whose speed is what the data load gives it, the slowest member craft (WGA-507, here 0.5,
            // so 15 per second): every member of the force is a squadron. In 25, the control, it is an ordinary ship
            // (hyperspace speed 1, 30 per second, as the stub below).
            auto content = std::make_shared<ai::GalacticSelectionContent>();
            content->faction_speed.emplace(1, ai::real(1));
            ai::GalacticSelectionContentType row;
            // Give the sole-loss witness a full service between the first move and the second join.
            row.hyperspace_speed = (scenario == 24 || sole_loss) ? ai::real(1) / ai::real(2) : ai::real(1);
            row.craft = scenario == 24;
            content->types.emplace(100, row);
            owner.engine->set_galactic_stage_speed(ai::galactic_stage_speed_reader(std::move(content)));
        } else owner.engine->set_galactic_stage_speed([scenario](auto, const auto&, auto) {
            return eawr::core::Result<ai::Real>::success(ai::real(scenario == 18 ? 0 : 30));
        });
    }
    ai::EngineContractAccess::assembly_fixture(*owner.engine);
    owner.facts->force_stages = {20}; owner.facts->freestore = {{100, ai::real(1), false, 100, false},
        {102, ai::real(1), false, 100, false}, {103, ai::real(1), false, 100, false}};
    owner.engine->set_galactic_stage_combat_skip([](auto, const auto& snapshot, auto actor) {
        return snapshot.actor_records().empty() ? eawr::core::Result<bool>::success(false) : snapshot.actor_combat_skip(actor);
    });
    owner.actions->bind_admission_gate([] { return false; });
    std::uint64_t movement_reads{}, frontier_binds{};
    bool stage_closed{};
    bool sparse_work_seen{};
    std::uint64_t frontier_barrier = ~std::uint64_t{};
    std::vector<std::shared_ptr<const gc::GalacticSnapshot>> frontier_publications;
    owner.actions->bind_movement_frontier([&](auto player, auto snapshot) {
        if (frontier_barrier != snapshot->completed_tick()) {
            frontier_barrier = snapshot->completed_tick(); frontier_publications.clear();
        }
        if (std::find(frontier_publications.begin(), frontier_publications.end(), snapshot) == frontier_publications.end())
            frontier_publications.push_back(snapshot);
        const auto before = owner.world->native_frontier_work();
        must(owner.world->bind_native_frontier(player, snapshot, executor, session.next_entity_id()));
        const auto bound = owner.world->native_frontier_work();
        if (before.barrier == bound.barrier && bound.sparse_binds > before.sparse_binds) {
            const auto planets = bound.prepared_force_planets - before.prepared_force_planets;
            expect(planets <= snapshot->planets().size(), "sparse native force work never exceeds the completed planet census");
            sparse_work_seen = sparse_work_seen || planets < snapshot->planets().size();
        }
        frontier_binds += bound.binds - (before.barrier == bound.barrier ? before.binds : 0);
        must(owner.world->bind_native_frontier(player, snapshot, executor, session.next_entity_id()));
        expect(owner.world->native_frontier_work().binds == bound.binds
            && bound.binds <= frontier_publications.size(),
            "native movement binds at most once per distinct immutable publication in a barrier, not per repeated read");
        return eawr::core::Result<void>::success();
    });
    owner.actions->bind_movement([&](auto, const auto& snapshot) {
        ++movement_reads;
        expect(owner.world->observer_input_generation() == snapshot.observer_input_generation(),
            "ordinary assembly movement reads perception bound to its actual native player frontier");
        if (native_frontier) record_digest_contract(*owner.world,
            "same-barrier movement frontier keeps perception records equal to cold reconstruction");
        ga::NativeActions::MovementInput input; input.ai_player = true;
        for (const auto& planet : snapshot.planets()) {
            gc::PathPlanet access; access.id = planet.id; access.ai_classification_succeeded = synchronized;
            access.ai_enemy_space_force = false; access.ai_usable = !stage_closed || planet.id != 20; input.access.push_back(access); input.orbital_occupants[planet.id] = 0;
        }
        return eawr::core::Result<ga::NativeActions::MovementInput>::success(std::move(input));
    }, [] { return false; }, [&](auto player, auto fleet) { return session.recheck_native_orbit(player, fleet); });
    ga::bind_movement_references(*owner.actions, owner.engine);
    auto& store = owner.actions->qualified_freestore();
    for (const auto actor : {100ULL, 101ULL, 102ULL, 103ULL}) {
        if (actor == 101 && scenario != 11) continue;
        const auto location = owner.actions->assembly_location(1, actor); expect(location.has_value(), "assembly actor has real containment");
        ga::FreestoreFacts facts; facts.object = {actor, 100, 1, location->planet, ga::FreestoreKind::unit, ground, false, location->landed, {}};
        facts.current_type = 100; facts.parent = location->landed ? location->planet : location->fleet;
        facts.parent_is_planet = location->landed; facts.ai_usable = facts.qualified = true;
        must(store.update(facts));
    }
    const std::array<eawr::sim::EntityId, 3> offered{100, 102, 103}; must(store.initialize(1, offered));
    owner.actions->bind_freestore_validation([](const auto&) { return eawr::core::Result<void>::success(); });
    must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(20)->id));
    expect(ai::EngineContractAccess::selected_reservation(*owner.engine), "staging fixture selects actual existing actors");
    auto& selected = ai::EngineContractAccess::player(*owner.engine); selected.next_function = selected.functions.size();
    must(owner.engine->service_galactic_system(1, ga::Service::goals, owner.scripts, owner.sequence));
    const auto force_id = ai::EngineContractAccess::force(*owner.engine).id;
    const auto instance = owner.engine->plan(ai::EngineContractAccess::force(*owner.engine).plan)->instance;
    if (scenario == 11 || scenario == 20 || scenario == 22) {
        ai::EngineContractAccess::previous_assembly_member(*owner.engine);
        expect(ai::EngineContractAccess::force(*owner.engine).units == std::vector<eawr::sim::EntityId>{101}
            && ai::EngineContractAccess::retained_block(*owner.engine, ai::block_id(instance, 16)).finished,
            "earlier-block fixture retains a real completed block and its separately landed member");
        if (scenario == 22) ai::EngineContractAccess::pending_previous_assembly(*owner.engine);
    }
    const auto block_id = ai::block_id(instance, 17);
    auth::ServiceReport report; auth::ScriptCommand produce;
    produce.issuer = instance; produce.sequence = 17; produce.verb = ai::verb_ai;
    produce.arguments = {auth::Value::text("produce"), auth::Value{auth::Handle{ai::handle_taskforce, force_id}},
        auth::Value{auth::Handle{foc::handle_game_object, 20}}, auth::Value{synchronized}};
    report.commands.push_back(std::move(produce)); must(owner.engine->after_service(report));
    unsigned requested{};
    for (const auto& task : ai::EngineContractAccess::player(*owner.engine).tasks) if (task.block == block_id) {
        ++requested;
        expect(task.source == 0 && task.staging == 20 && task.synchronized_staging == synchronized,
            "authored production fixture created actual source0 staged tasks with the claimed synchronization flag");
    }
    expect(requested == 3, "assembly fixture has three actual production tasks");
    if (scenario == 7) {
        const auto& force = ai::EngineContractAccess::force(*owner.engine);
        expect(force.sources.empty() && force.types == std::vector<std::uint64_t>{100, 100, 100},
            "the order consumes the sources and keeps the three requested types");
    }
    const auto last_member_under_way = [&](bool moving) {
        auto late = *owner.actions->qualified_freestore().facts(103); late.enroute = moving;
        must(owner.actions->qualified_freestore().update(late));
    };
    if (scenario == 15) last_member_under_way(true);
    const auto before_assignment = session.state_sha256();
    must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
    if (synchronized) {
        const auto& block = ai::EngineContractAccess::retained_block(*owner.engine, block_id);
        if (scenario >= 24) expect(!block.finished || block.result,
            "a synchronized force of squadron-type members (speed from their member craft, WGA-507) is not refused at staging");
        expect((scenario == 18 ? block.finished && block.result : !block.finished)
            && ai::EngineContractAccess::force(*owner.engine).units.size() == (scenario == 20 || scenario == 22 ? 1U : 0U)
            && owner.engine->galactic_movement_requests().empty() && session.state_sha256() == before_assignment,
            "synchronized readiness and estimate do not launch, split, join or move before departure release");
        if (scenario == 18) expect(ai::EngineContractAccess::heard(*owner.engine)
            == "Main_Production_Failed=100;Main_Production_Failed=100;Main_No_Units_Remaining;Main_Production_Failed=100;Main_No_Units_Remaining;",
            "WGA-351 three equal failures signal an empty list after both the second and third failures");
        if (scenario == 18) return session.state_sha256() + must(owner.actions->state_hash());
    }
    if (scenario == 7) {
        const auto& block = ai::EngineContractAccess::retained_block(*owner.engine, block_id);
        const auto first = owner.actions->assembly_location(1, 100), last = owner.actions->assembly_location(1, 103);
        expect(ai::EngineContractAccess::force(*owner.engine).types == std::vector<std::uint64_t>{0, 100, 0},
            "returning the blockaded ship applies the alternating removal exactly once");
        expect(!block.finished && store.contains(1, 103) && first && first->fleet && last && last->landed
            && ai::EngineContractAccess::force(*owner.engine).galactic_fleet == first->fleet
            && ai::EngineContractAccess::heard(*owner.engine) == "Main_Production_Failed=100;",
            "WGA-351/485 a blockaded member fails for itself, and the others, already launched, go on");
    }
    expect(!ai::EngineContractAccess::retained_block(*owner.engine, block_id).finished
        && ai::EngineContractAccess::force(*owner.engine).units.size() == (scenario == 20 || scenario == 22 ? 1U : synchronized ? 0U : scenario == 11 ? 4U : scenario == 7 ? 2U : 3U)
        && (synchronized || ai::EngineContractAccess::force(*owner.engine).galactic_fleet),
        "ordinary departure retains the first fleet before formation");
    ai::GoalStateContributor codec(owner.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
    const auto assembly_records = [&] {
        record_digest_contract(codec, "assembly goal records equal independent cold reconstruction");
        record_digest_contract(*owner.actions, "assembly action records equal independent cold reconstruction");
        record_digest_contract(*owner.world, "assembly perception records equal independent cold reconstruction");
    };
    if (native_frontier) {
        assembly_records();
        ai::EngineContractAccess::assembly_record_inventory(*owner.engine, codec);
    }
    bool restored_movement{}, restored_staged{}, restored_orbital{}, retreated{}, frontier_mutated{}, restored_countdown{}, late_wait{}, prior_relanded{}, member_killed{}, stopped{};
    eawr::sim::EntityId forming_fleet{};
    std::map<eawr::sim::EntityId, std::uint64_t> departures;
    const auto round_trip = [&] {
        const auto saved = must(codec.capture()); const auto native = must(owner.actions->capture());
        must(codec.restore(saved)); owner.engine->set_galactic_funding(owner.funding); must(owner.actions->restore(native));
        expect(must(codec.capture()).components == saved.components && must(owner.actions->capture()).components == native.components,
            "assembly phase and native references restore byte-identically");
        // A live load rebinds transient service owners at its next barrier.
        // Preserve the byte comparison above before continuing through that route.
        const std::array restored_selection{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
        // Execution can split a ship into a new fleet after the tick's first bind. Reload must see that fleet.
        must(owner.world->bind(session.snapshot(), staging_connectivity, executor, session.snapshot()->completed_tick(), session.next_entity_id()));
        must(owner.engine->begin_galactic_barrier(*owner.world,
            {session.snapshot()->completed_tick(), session.snapshot()->clock().galactic_frame},
            owner.scripts, owner.sequence, restored_selection, &executor));
    };
    for (unsigned tick = 0; tick < 900 && !ai::EngineContractAccess::retained_block(*owner.engine, block_id).finished; ++tick) {
        (void)must(session.step(executor));
        must(owner.world->bind(session.snapshot(), staging_connectivity, executor, session.snapshot()->completed_tick(), session.next_entity_id()));
        const std::array selection{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
        must(owner.engine->begin_galactic_barrier(*owner.world, {session.snapshot()->completed_tick(), session.snapshot()->clock().galactic_frame},
            owner.scripts, owner.sequence, selection, &executor));
        if (loss == StagingLoss::replacement && member_killed) {
            round_trip();
            const auto next = owner.actions->containing_fleet(1, 100);
            expect(next && ai::EngineContractAccess::force(*owner.engine).galactic_fleet == *next
                && ai::EngineContractAccess::heard(*owner.engine) == "Main_Unit_Destroyed;Main_Fleet_Destroyed;",
                "after load the next joined ship owns the fleet and the first fleet was reported once");
            owner.engine->galactic_assembly_retreat(1, [&](auto fleet) { return next && fleet == *next; }, owner.scripts);
            round_trip();
            const auto& roster = ai::EngineContractAccess::force(*owner.engine);
            expect(roster.units.empty() && !roster.has_types() && owner.engine->galactic_movement_requests().empty()
                && owner.actions->qualified_freestore().contains(1, 100) && owner.actions->qualified_freestore().contains(1, 102)
                && ai::EngineContractAccess::heard(*owner.engine) == "Main_Unit_Destroyed;Main_Fleet_Destroyed;Main_No_Units_Remaining;",
                "retreat of the replacement fleet returns the joined and waiting ships");
            return must(codec.state_hash()) + must(owner.actions->state_hash());
        }
        std::unique_ptr<gc::GalacticSession::NativeActionBarrier> native_barrier;
        if (native_frontier) {
            const std::array<gc::PlayerId, 1> players{1};
            native_barrier = must(session.begin_native_barrier(players, gc::galactic_max_commands));
            must(native_barrier->select_player(1));
            if (!frontier_mutated) {
                const auto before = session.snapshot()->observer_input_generation();
                expect(must(owner.actions->prepare_assembly_actor(1, 101)).admitted,
                    "same-barrier frontier witness performs a real launch or multi-member split");
                expect(session.snapshot()->observer_input_generation() != before
                    && owner.world->observer_input_generation() == before,
                    "real native mutation precedes ordinary movement while perception still has the earlier generation");
                frontier_mutated = true;
            }
        }
        if (scenario == 10 && !retreated) for (const auto request : owner.engine->galactic_movement_requests()) {
            const auto& moving = owner.actions->movements().at(request);
            const auto at = owner.actions->assembly_location(1, retreat_actor);
            if (at && at->fleet == moving.actor && at->planet == 20 && !at->transit) {
                expect(moving.registered && !moving.finished && moving.destination == 20,
                    "retreat fixture reaches the actual stage with a registered live movement before conflict return");
                namespace cp = eawr::campaign;
                const auto& roster = ai::EngineContractAccess::force(*owner.engine);
                expect(roster.units.front() == (synchronized ? 103U : 100U) && (roster.galactic_fleet == moving.actor) != other_retreat,
                    "retreat identity follows join order, including the longer synchronized route");
                const auto listener = ga::retained_movement_battle_listener(
                    std::static_pointer_cast<ga::NativeActions>(owner.host->galactic_execution), owner.engine, [&] { return &owner.scripts; });
                cp::GalacticAiBattleFacts facts;
                facts.kind = cp::GalacticAiBattleKind::entered;
                facts.conflict.id = request; facts.conflict.planet = 20; facts.conflict.layer = cp::BattleLayer::space;
                cp::ConflictForce participant; participant.id = retreat_actor; participant.owner = 1; participant.parent = moving.actor;
                facts.conflict.forces = {participant}; facts.fleets = {moving.actor};
                must(listener(facts));
                must(session.apply_retreat_return(1, 20, 30, false, facts.fleets));
                facts.kind = cp::GalacticAiBattleKind::returned;
                auto& result = facts.result.emplace(); result.conflict = request; result.retreat_player = 1;
                result.forces = {{participant.id, cp::ForceDisposition::retreated}};
                must(listener(facts));
                expect(owner.actions->movements().at(request).finished && !owner.actions->movements().at(request).actor,
                    "retreat conflict end clears the old movement actor instead of restarting it on return arrival");
                retreated = true;
                stopped = synchronized && other_retreat;
                round_trip();
                break;
            }
        }
        if (scenario == 17 && tick > 0 && tick < 60) continue; // no catch-up after an execution gap
        if (scenario == 15 && tick < 6) {
            expect(owner.engine->galactic_movement_requests().empty()
                && ai::EngineContractAccess::force(*owner.engine).units.empty(),
                "all earlier ready members wait for the late reserved member before any departure");
        }
        if (scenario == 15 && tick == 6) last_member_under_way(false);
        const auto delayed_member = [&]() -> const ai::BuildTask& {
            const auto& tasks = ai::EngineContractAccess::player(*owner.engine).tasks;
            return *std::find_if(tasks.begin(), tasks.end(), [](const auto& task) { return task.object == 102; });
        };
        if (scenario == 17 && tick == 60) expect(delayed_member().galactic_assembly == ai::BuildTask::GalacticAssembly::countdown,
            "service-gap witness is still actually counting down before the resumed execution");
        const auto before_delay = delayed_member().galactic_stage_remaining;
        const auto member_task = [&](eawr::sim::EntityId object) {
            const auto& tasks = ai::EngineContractAccess::player(*owner.engine).tasks;
            return *std::find_if(tasks.begin(), tasks.end(), [&](const auto& task) { return task.object == object; });
        };
        if (scenario == 29 && !stopped && member_task(103).galactic_assembly == ai::BuildTask::GalacticAssembly::moving) {
            const auto between = owner.actions->assembly_location(1, 103);
            stage_closed = between && !between->transit && between->planet == 30;
            if (stage_closed) expect(member_task(100).galactic_assembly != ai::BuildTask::GalacticAssembly::assigned,
                "no other member looks for its way in the turn in which the stage is closed");
            // If the last mover stops elsewhere, this service takes the waiting pair straight into orbit.
            if (stage_closed && member_task(100).galactic_assembly == ai::BuildTask::GalacticAssembly::staged
                && member_task(102).galactic_assembly == ai::BuildTask::GalacticAssembly::staged) {
                round_trip(); restored_staged = true;
            }
        }
        must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
        if (stage_closed) {
            const auto at_rest = member_task(103);
            expect(at_rest.joined && at_rest.finished && !at_rest.failed && at_rest.galactic_assembly == ai::BuildTask::GalacticAssembly::complete,
                "WGA-485 a synchronized member whose move ends away from the stage is done and has not failed");
            stage_closed = false; stopped = true; round_trip();
        }
        if (scenario == 17 && tick == 60) {
            const auto after_delay = delayed_member().galactic_stage_remaining;
            expect(delayed_member().galactic_assembly == ai::BuildTask::GalacticAssembly::countdown,
                "one resumed service does not release the short-trip member early");
            expect(after_delay == ai::to_single(before_delay - ai::to_single(ai::real(3) / ai::real(30))),
                "execution gap subtracts one three-tick service delay, not elapsed time");
        }
        if (synchronized && !restored_countdown) {
            const auto& tasks = ai::EngineContractAccess::player(*owner.engine).tasks;
            const auto pending = std::find_if(tasks.begin(), tasks.end(), [](const auto& task) {
                return task.galactic_assembly == ai::BuildTask::GalacticAssembly::countdown;
            });
            if (pending != tasks.end()) {
                if (scenario == 20) expect(tasks.front().finished && !tasks.front().synchronized_staging
                    && tasks.front().galactic_stage_remaining == ai::Real{},
                    "a new synchronized countdown leaves the earlier completed ordinary task untouched");
                round_trip(); restored_countdown = true;
                const auto once = must(codec.capture());
                must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
                expect(must(codec.capture()).components == once.components,
                    "repeated execution in one tick does not consume another countdown step");
            }
        }
        for (const auto& task : ai::EngineContractAccess::player(*owner.engine).tasks)
            if (task.block == block_id && task.joined) departures.try_emplace(task.object, session.snapshot()->completed_tick());
        if (scenario == 22 && !prior_relanded) {
            const auto& old = ai::EngineContractAccess::player(*owner.engine).tasks.front();
            if (old.finished) {
                expect(!old.synchronized_staging && old.galactic_stage_remaining == ai::Real{},
                    "live ordinary assembly completes without acquiring the overlapping synchronized countdown");
                must(owner.actions->land_assembly_arrival(1, 101)); prior_relanded = true;
            }
        }
        if (scenario == 23 && restored_countdown && !member_killed) {
            expect(delayed_member().galactic_assembly == ai::BuildTask::GalacticAssembly::countdown,
                "death witness starts with a real live pending countdown member");
            const std::array<eawr::sim::EntityId, 1> destroyed{102}; must(session.apply_battle_losses(destroyed));
            expect(!owner.actions->assembly_location(1, 102), "native battle loss removes the actual countdown member");
            member_killed = true;
        }
        if ((scenario == 26 || scenario == 28) && !member_killed) {
            using Phase = ai::BuildTask::GalacticAssembly;
            const auto phase = [&](eawr::sim::EntityId object) {
                const auto& tasks = ai::EngineContractAccess::player(*owner.engine).tasks;
                return std::find_if(tasks.begin(), tasks.end(), [&](const auto& task) { return task.object == object; })->galactic_assembly;
            };
            // The earlier loss leaves both other ships counting down.
            if (phase(103) == Phase::moving && (scenario == 26 ? phase(100) == Phase::staged && phase(102) == Phase::staged
                    : phase(100) == (sole_loss ? Phase::countdown : Phase::moving) && phase(102) == Phase::countdown)) {
                expect(owner.actions->assembly_location(1, 103)->transit, "the member to be lost is really under way");
                if (release) {
                    round_trip();
                    auth::ServiceReport released; auth::ScriptCommand command;
                    command.issuer = instance; command.sequence = 18; command.verb = ai::verb_ai;
                    command.arguments = {auth::Value::text(loss == StagingLoss::release ? "release" : "release_all"),
                        auth::Value{auth::Handle{ai::handle_taskforce, force_id}}};
                    if (loss == StagingLoss::release) command.arguments.push_back(auth::Value{auth::Handle{foc::handle_game_object, 103}});
                    released.commands.push_back(std::move(command)); must(owner.engine->after_service(released));
                    round_trip();
                    const auto& player = ai::EngineContractAccess::player(*owner.engine);
                    const auto& force = ai::EngineContractAccess::force(*owner.engine);
                    expect(force.units.empty() && !force.has_types() && !force.galactic_fleet
                        && owner.engine->galactic_movement_requests().empty()
                        && std::all_of(player.tasks.begin(), player.tasks.end(), [](const auto& task) { return task.finished; })
                        && ai::EngineContractAccess::heard(*owner.engine) == (loss == StagingLoss::release ? "" : "Main_No_Units_Remaining;"),
                        "emptying the roster by release stops both waiting departures and keeps the release notice policy");
                    for (auto actor : offered) expect(!player.assigned.contains(actor) && owner.actions->qualified_freestore().contains(1, actor),
                        "release returns the joined ship and both waiting ships");
                    return must(codec.state_hash()) + must(owner.actions->state_hash());
                }
                if (loss == StagingLoss::listed) {
                    auth::ServiceReport listing; auth::ScriptCommand add;
                    add.issuer = instance; add.sequence = 18; add.verb = ai::verb_ai;
                    add.arguments = {auth::Value::text("add_force"), auth::Value{auth::Handle{ai::handle_taskforce, force_id}},
                        auth::Value{auth::Handle{foc::handle_game_object, 101}},
                        auth::Value{auth::Handle{foc::handle_game_object, previous->fleet}}, auth::Value{false}};
                    listing.commands.push_back(std::move(add)); must(owner.engine->after_service(listing));
                }
                const std::array<eawr::sim::EntityId, 2> destroyed{100, 103};
                must(session.apply_battle_losses(std::span{destroyed}.last(loss == StagingLoss::both ? 2 : 1)));
                member_killed = true;
            }
        }
        const auto requests = owner.engine->galactic_movement_requests();
        if (removal && !requests.empty()) {
            auto& tasks = ai::EngineContractAccess::player(*owner.engine).tasks;
            const auto task = std::find_if(tasks.begin(), tasks.end(), [](const auto& row) {
                return row.object == 100 && row.joined && !row.finished && row.galactic_assembly_request;
            });
            if (task == tasks.end()) continue;
            const auto request = task->galactic_assembly_request;
            const auto moving_actor = owner.actions->assembly_location(1, 100);
            expect(moving_actor && moving_actor->transit,
                "member-removal witness has a real joined transport in native travel");
            const auto before = must(codec.capture());
            ai::EngineContractAccess::unsettled_member_removal(*owner.engine, 100);
            expect(!codec.capture(), "strict validator rejects the pre-existing unsettled member-removal window");
            must(codec.restore(before)); owner.engine->set_galactic_funding(owner.funding);
            expect(must(codec.capture()).components == before.components,
                "member-removal control restores the archive before rebinding transient owners");
            expect(ai::EngineContractAccess::service_owners_match(*owner.engine, nullptr, nullptr),
                "goal restore clears transient service owners");
            must(owner.engine->begin_galactic_barrier(*owner.world,
                {session.snapshot()->completed_tick(), session.snapshot()->clock().galactic_frame},
                owner.scripts, owner.sequence, selection, &executor));
            expect(ai::EngineContractAccess::service_owners_match(*owner.engine, &owner.scripts, &executor),
                "member removal resumes through the production barrier's service owners");
            if (removal == 1) {
                const std::array<eawr::sim::EntityId, 1> destroyed{100}; must(session.apply_battle_losses(destroyed));
                must(owner.world->bind(session.snapshot(), staging_connectivity, executor,
                    session.snapshot()->completed_tick(), session.next_entity_id()));
                must(owner.engine->begin_galactic_barrier(*owner.world,
                    {session.snapshot()->completed_tick(), session.snapshot()->clock().galactic_frame},
                    owner.scripts, owner.sequence, selection, &executor));
            } else {
                auth::ServiceReport released; auth::ScriptCommand command;
                command.issuer = instance; command.sequence = 18; command.verb = ai::verb_ai;
                command.arguments = {auth::Value::text(removal == 2 ? "release" : "release_all"),
                    auth::Value{auth::Handle{ai::handle_taskforce, force_id}}};
                if (removal == 2) command.arguments.push_back(auth::Value{auth::Handle{foc::handle_game_object, 100}});
                released.commands.push_back(std::move(command)); must(owner.engine->after_service(released));
            }
            const auto& retained = ai::EngineContractAccess::player(*owner.engine);
            for (const auto& row : retained.tasks) if (removal == 3 || row.object == 100) {
                expect(row.joined && row.finished && row.failed
                    && row.galactic_assembly == ai::BuildTask::GalacticAssembly::failed && !row.galactic_assembly_request,
                    "real loss or release settles each joined assembly task before another execution service");
                expect(!retained.assigned.contains(row.object), "removed assembly member no longer has an assignment");
            }
            expect(!owner.actions->movements().at(request).registered,
                "member removal retires its actual retained native movement listener");
            assembly_records();
            const auto saved = must(codec.capture()); const auto native = must(owner.actions->capture());
            const auto saved_scripts = must(owner.scripts.save(executor)); const auto saved_sequence = owner.sequence;
            Owner fresh(session, executor); fresh.listen(); ai::EngineContractAccess::assembly_fixture(*fresh.engine);
            must(fresh.scripts.load(saved_scripts)); fresh.sequence = saved_sequence;
            must(fresh.world->bind(session.snapshot(), staging_connectivity, executor,
                session.snapshot()->completed_tick(), session.next_entity_id()));
            ga::bind_movement_references(*fresh.actions, fresh.engine);
            ai::GoalStateContributor fresh_codec(fresh.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
            must(fresh_codec.restore(saved)); fresh.engine->set_galactic_funding(fresh.funding);
            fresh.actions->bind_freestore_validation([&](const auto& restored) {
                if (restored.encode() != owner.actions->qualified_freestore().encode()) {
                    eawr::core::Diagnostic error; error.code = "EAWR-TEST-0001";
                    error.message = "fresh member-removal freestore differs from the fixture owner's canonical bytes";
                    return eawr::core::Result<void>::failure(std::move(error));
                }
                return eawr::core::Result<void>::success();
            });
            must(fresh.actions->restore(native));
            expect(must(fresh_codec.capture()).components == saved.components
                && must(fresh.actions->capture()).components == native.components
                && must(fresh.scripts.save(executor)) == saved_scripts && fresh.sequence == saved_sequence,
                "joined-member loss/release restores goal, native, Lua and sequence state exactly");
            expect(ai::EngineContractAccess::service_owners_match(*fresh.engine, nullptr, nullptr),
                "fresh goal restore clears transient service owners before continuation");
            must(owner.engine->begin_galactic_barrier(*owner.world,
                {session.snapshot()->completed_tick(), session.snapshot()->clock().galactic_frame},
                owner.scripts, owner.sequence, selection, &executor));
            must(fresh.engine->begin_galactic_barrier(*fresh.world,
                {session.snapshot()->completed_tick(), session.snapshot()->clock().galactic_frame},
                fresh.scripts, fresh.sequence, selection, &executor));
            expect(ai::EngineContractAccess::service_owners_match(*owner.engine, &owner.scripts, &executor)
                && ai::EngineContractAccess::service_owners_match(*fresh.engine, &fresh.scripts, &executor),
                "both continuations bind their own reconstructed service owners at the barrier");
            must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
            must(fresh.engine->service_galactic_system(1, ga::Service::execution, fresh.scripts, fresh.sequence));
            const auto& reduced = ai::EngineContractAccess::retained_block(*owner.engine, block_id);
            const auto& remaining = ai::EngineContractAccess::player(*owner.engine).tasks;
            expect(removal == 3 ? reduced.finished && reduced.result : !reduced.finished
                && std::none_of(remaining.begin(), remaining.end(), [](const auto& task) { return task.object != 100 && task.finished; }),
                "WGA-485 one lost or released member leaves the others on their way, and releasing all of them ends the production");
            expect(must(codec.capture()).components == must(fresh_codec.capture()).components
                && must(owner.actions->capture()).components == must(fresh.actions->capture()).components
                && must(owner.scripts.save(executor)) == must(fresh.scripts.save(executor))
                && owner.sequence == fresh.sequence,
                "fresh restored and straight member-removal continuations remain byte-identical");
            assembly_records(); record_digest_contract(fresh_codec, "fresh member-removal records match cold reconstruction");
            const auto outcome = must(codec.state_hash()) + must(owner.actions->state_hash()) + ":removal=" + std::to_string(removal);
            if (removal >= 2) { // Release_Unit, Release_Forces
                expect(owner.engine->plan(ai::EngineContractAccess::force(*owner.engine).plan) != nullptr,
                    "EX-14: the releasing plan is still running");
                const auto second = ai::EngineContractAccess::second_goal(*owner.engine);
                const auto reserved = owner.engine->reserve_galactic_object(1, second, 100);
                expect(bool(reserved), reserved ? "EX-14: a second goal reserves the released member"
                    : reserved.error().message.c_str());
            }
            return outcome;
        }
        if (scenario == 16 && !requests.empty()) for (const auto& task : ai::EngineContractAccess::player(*owner.engine).tasks)
            if (task.galactic_assembly == ai::BuildTask::GalacticAssembly::moving) {
                late_wait = true;
                expect(!ai::EngineContractAccess::retained_block(*owner.engine, block_id).finished,
                    "expired departure countdown does not finish or discard a member still travelling");
            }
        if (!requests.empty() && !restored_movement) {
            if (scenario == 22) {
                const auto prior = owner.actions->assembly_location(1, 101);
                expect(prior_relanded && prior && prior->landed
                    && ai::EngineContractAccess::heard(*owner.engine) == "Main_Fleet_Destroyed;",
                    "the earlier block's landing already cost one fleet before the synchronized arrivals");
            }
            expect(owner.actions->movements().at(requests.front()).reach == (scenario == 8 || scenario == 21 ? ga::MovementReach::any
                    : synchronized ? ga::MovementReach::enemy_undefended : ga::MovementReach::friendly_only),
                "assembly movement uses ordinary friendly-only, synchronized enemy-undefended, or the higher-priority stealth exception");
            // The reload barrier can retire the last movement after a loss. Check the live request first.
            auto& tasks = ai::EngineContractAccess::player(*owner.engine).tasks;
            const auto moving = std::find_if(tasks.begin(), tasks.end(), [](const auto& row) { return row.galactic_assembly_request != 0; });
            expect(moving != tasks.end(), "the pending movement belongs to an assembly task");
            auto& task = *moving;
            const auto actor = task.object;
            const auto request = task.galactic_assembly_request;
            ai::EngineContractAccess::assembly_request(*owner.engine, task, 0);
            record_digest_contract(codec, "invalid assembly request remains represented by native records");
            expect(!codec.capture(), "moving assembly without its request refuses capture");
            ai::EngineContractAccess::assembly_request(*owner.engine, task, request);
            round_trip();
            restored_movement = true;
            if (scenario == 3) {
                const auto location = owner.actions->assembly_location(1, actor);
                expect(location && location->transit && !owner.actions->movements().at(request).finished,
                    "cancellation fixture reaches real in-flight native travel before removal");
                ai::EngineContractAccess::finish(*owner.engine, owner.scripts);
                expect(owner.engine->galactic_movement_requests().empty()
                    && std::none_of(owner.actions->movements().begin(), owner.actions->movements().end(), [](const auto& row) { return row.second.registered; }),
                    "plan removal retires every in-flight assembly request");
                return session.state_sha256() + must(owner.actions->state_hash());
            }
            if (scenario == 9) {
                const auto location = owner.actions->assembly_location(1, actor);
                expect(location && location->transit && !owner.actions->movements().at(request).finished
                    && !ai::EngineContractAccess::player(*owner.engine).active.front().finished,
                    "goal-drop fixture starts with a live goal and real in-flight native movement");
                ai::EngineContractAccess::drop_goal(*owner.engine);
                record_digest_contract(codec, "goal-drop fixture publishes its finished active-goal record");
                must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
                expect(owner.engine->galactic_movement_requests().empty()
                    && ai::EngineContractAccess::retained_block(*owner.engine, block_id).finished
                    && ai::EngineContractAccess::retained_block(*owner.engine, block_id).result,
                    "a dropped goal terminates assembly and retires its in-flight requests");
                round_trip();
                return session.state_sha256() + must(codec.state_hash()) + must(owner.actions->state_hash());
            }
        }
        using Phase = ai::BuildTask::GalacticAssembly;
        const auto all_phase = [&](Phase phase) {
            const auto& tasks = ai::EngineContractAccess::player(*owner.engine).tasks;
            return std::all_of(tasks.begin(), tasks.end(), [&](const auto& task) { return task.block != block_id || task.failed
                || (stopped && task.object == (sync_retreat ? retreat_actor : 103)) || task.galactic_assembly == phase; })
                && std::any_of(tasks.begin(), tasks.end(), [&](const auto& task) { return task.block == block_id && task.galactic_assembly == phase; });
        };
        if (!restored_staged && all_phase(Phase::staged)) {
            if (scenario == 5) for (const auto actor : {100ULL, 103ULL}) {
                const auto location = owner.actions->assembly_location(1, actor);
                expect(location && location->planet == 20 && location->landed && !location->fleet,
                    "arriving transports link to the real staged surface before coordinated relaunch");
            }
            if (scenario == 6) {
                unsigned landed{};
                for (const auto actor : {100ULL, 103ULL}) {
                    const auto location = owner.actions->assembly_location(1, actor);
                    expect(location && location->planet == 20, "limited-room arrivals really reach staging");
                    landed += location->landed ? 1U : 0U;
                }
                expect(landed == 1 && must(session.native_transport_landing_available(1, 20))
                    == gc::GalacticSession::NativeTransportLandingGate::capacity,
                    "one real landing fills the limited surface while the other arrival stays orbital");
            }
            // In 7 the blockade left exactly two joined transports. Only the first one lands.
            const auto check_handoff = [&] {
                if (scenario != 7) return;
                const auto first = owner.actions->assembly_location(1, 100);
                const auto second = owner.actions->containing_fleet(1, 102);
                const auto& roster = ai::EngineContractAccess::force(*owner.engine);
                expect(first && first->landed && second && roster.galactic_fleet == *second
                    && roster.units == std::vector<eawr::sim::EntityId>{100, 102}
                    && ai::EngineContractAccess::waiting_calls(*owner.engine, instance, "Main_Fleet_Destroyed") == 1,
                    "the staging landing reports the first fleet once and hands off to the second before reload");
            };
            check_handoff();
            round_trip(); restored_staged = true;
            check_handoff();
        }
        if (!restored_orbital && all_phase(Phase::orbital)) {
            round_trip(); restored_orbital = true;
            const auto fleet = ai::EngineContractAccess::force(*owner.engine).galactic_fleet;
            const auto at = fleet ? owner.actions->assembly_location(1, fleet) : std::nullopt;
            if (at && !at->transit && at->planet == 20) forming_fleet = fleet;
        }
        if (native_barrier) must(native_barrier->commit());
        if (native_frontier) assembly_records();
    }
    const auto& block = ai::EngineContractAccess::retained_block(*owner.engine, block_id);
    expect(!removal, "joined-member removal witness executes before assembly completion");
    if (scenario == 10 && !other_retreat) {
        expect(retreated && block.finished && block.result && owner.engine->galactic_movement_requests().empty()
            && ai::EngineContractAccess::force(*owner.engine).units.empty()
            && !ai::EngineContractAccess::force(*owner.engine).has_types()
            && ai::EngineContractAccess::heard(*owner.engine) == "Main_No_Units_Remaining;",
            "retreat of the first fleet ends every task with one notice after load");
        for (auto actor : offered) expect(owner.actions->qualified_freestore().contains(1, actor), "retreat returns every ship");
        return must(codec.state_hash()) + must(owner.actions->state_hash());
    }
    if (loss == StagingLoss::sole || loss == StagingLoss::both) {
        expect(member_killed && block.finished && block.result && owner.engine->galactic_movement_requests().empty(),
            "losing the last listed ship ends all assembly work");
        round_trip();
        const auto& player = ai::EngineContractAccess::player(*owner.engine);
        const auto notices = loss == StagingLoss::both ? "Main_Unit_Destroyed;Main_Unit_Destroyed;" : "Main_Unit_Destroyed;";
        expect(!ai::EngineContractAccess::force(*owner.engine).has_types()
            && ai::EngineContractAccess::heard(*owner.engine) == notices && ai::EngineContractAccess::force(*owner.engine).units.empty()
            && std::all_of(player.tasks.begin(), player.tasks.end(), [](const auto& task) { return task.finished; }),
            "each joined loss is reported while the waiting type still counts, then all tasks end without production failure");
        for (const auto actor : {100ULL, 102ULL}) {
            if (loss == StagingLoss::both && actor == 100) continue;
            expect(!player.assigned.contains(actor) && owner.actions->qualified_freestore().contains(1, actor),
                "ships still counting down return to the free store");
        }
        return must(codec.state_hash()) + must(owner.actions->state_hash());
    }
    std::string completion_detail = "assembly completion scenario=" + std::to_string(scenario)
        + " tick=" + std::to_string(session.snapshot()->completed_tick())
        + " finished=" + std::to_string(block.finished) + " result=" + std::to_string(block.result);
    for (const auto& task : ai::EngineContractAccess::player(*owner.engine).tasks) if (task.block == block_id) {
        completion_detail += " actor=" + std::to_string(task.object)
            + " phase=" + std::to_string(static_cast<unsigned>(task.galactic_assembly))
            + " request=" + std::to_string(task.galactic_assembly_request);
        if (const auto location = owner.actions->assembly_location(1, task.object))
            completion_detail += " planet=" + std::to_string(location->planet)
                + " fleet=" + std::to_string(location->fleet) + " transit=" + std::to_string(location->transit);
    }
    expect(block.finished && block.result, completion_detail);
    expect(scenario == 0 || restored_movement, "off-stage assembly retains a real pending movement");
    const auto& force = ai::EngineContractAccess::force(*owner.engine);
    if (scenario == 10) expect(retreated, "retreat fixture applies a real conflict return away from staging");
    const std::string heard = scenario == 2 ? "Main_Production_Failed=100;Main_Production_Failed=100;Main_No_Units_Remaining;"
        : scenario == 7 ? "Main_Production_Failed=100;Main_Fleet_Destroyed;"
        : scenario == 5 || scenario == 6 || scenario == 11 || scenario == 13 || scenario == 19 || scenario == 20
            ? "Main_Fleet_Destroyed;"
        // One notice for each retained fleet that disappears: 104 when the earlier block lands at tick 2, 105 at staging in tick 15.
        : scenario == 22 ? "Main_Fleet_Destroyed;Main_Fleet_Destroyed;"
        : (scenario == 10 && !synchronized) || scenario == 23 ? "Main_Production_Failed=100;"
        : scenario == 28 ? "Main_Unit_Destroyed;Main_Fleet_Destroyed;" : scenario == 26 ? "Main_Unit_Destroyed;" : "";
    expect(ai::EngineContractAccess::heard(*owner.engine) == heard,
        "WGA-351 each failed member tells the plan once, a joined one that is lost is told as destroyed, and nothing else is told: "
            + ai::EngineContractAccess::heard(*owner.engine));
    expect(!forming_fleet || (force.galactic_fleet == forming_fleet && owner.actions->movement_actor_exists(forming_fleet)),
        "WGA-227 the forming keeps the plan's own fleet at the stage: scenario=" + std::to_string(scenario)
            + " before=" + std::to_string(forming_fleet) + " after=" + std::to_string(force.galactic_fleet));
    expect((restored_staged || partial(scenario)) && restored_orbital, "assembly restores both all-task wait and orbital phases");
    // A member that failed after it had joined stays in the roster until the plan ends; one that was lost or never joined does not.
    if (loss == StagingLoss::listed) expect(force.last_target.contains(101) && force.units.size() == 3 && force.galactic_fleet,
        "the listed object keeps assembly open for both waiting ships to form");
    else expect(force.galactic_fleet && force.units.size() == (scenario == 11 || scenario == 20 || scenario == 22 ? 4U
        : scenario == 7 || scenario == 23 || scenario == 26 || scenario == 28 ? 2U : 3U), "assembled force retains its real fleet and selected roster");
    for (const auto actor : offered) {
        const bool apart = scenario == 2 ? actor != 102 : scenario == 10 ? actor == retreat_actor : scenario == 23 ? actor == 102
            : (partial(scenario) || scenario == 29) && actor == 103;
        const auto location = owner.actions->assembly_location(1, actor);
        if (apart) expect(!location || location->fleet != force.galactic_fleet, "a member that failed or stopped elsewhere is not part of the formed fleet");
        else expect(location && location->planet == 20 && location->fleet == force.galactic_fleet,
            "every other member really gathers into the retained fleet at stage");
    }
    if (scenario == 27) {
        const std::array<eawr::sim::EntityId, 1> destroyed{102}; must(session.apply_battle_losses(destroyed));
        for (unsigned service = 0; service < 2; ++service) {
            (void)must(session.step(executor));
            must(owner.world->bind(session.snapshot(), staging_connectivity, executor, session.snapshot()->completed_tick(), session.next_entity_id()));
            const std::array selection{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
            must(owner.engine->begin_galactic_barrier(*owner.world, {session.snapshot()->completed_tick(), session.snapshot()->clock().galactic_frame},
                owner.scripts, owner.sequence, selection, &executor));
            round_trip();
            must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
        }
        // Read anew: the loads replaced the records.
        const auto& tasks = ai::EngineContractAccess::player(*owner.engine).tasks;
        const auto& kept = ai::EngineContractAccess::retained_block(*owner.engine, block_id);
        const auto& roster = ai::EngineContractAccess::force(*owner.engine);
        expect(kept.finished && kept.result && roster.units.size() == 2 && roster.galactic_fleet
            && std::none_of(tasks.begin(), tasks.end(), [](const auto& task) { return task.failed; })
            && ai::EngineContractAccess::heard(*owner.engine) == "Main_Unit_Destroyed;",
            "WGA-160 a unit lost after the group was formed is no failed production");
    }
    if (scenario == 2 || scenario == 7) {
        round_trip();
        const auto saved = must(codec.capture());
        const auto second = ai::EngineContractAccess::second_goal(*owner.engine);
        const auto reserved = owner.engine->reserve_galactic_object(1, second, 103);
        expect(bool(reserved) == (scenario == 7),
            "another plan can reserve the blockaded ship, but not a joined ship whose route failed");
        if (scenario == 2) { must(codec.restore(saved)); owner.engine->set_galactic_funding(owner.funding); }
    }
    if (scenario == 7) {
        expect(restored_staged, "the two joined transports passed through the staged handoff and reload");
        ai::EngineContractAccess::finish(*owner.engine, owner.scripts);
        for (const auto actor : offered) expect(owner.actions->qualified_freestore().contains(1, actor), "a partly formed assembly returns every assigned actor on plan removal");
        return session.state_sha256() + must(owner.actions->state_hash());
    }
    const auto unselected = owner.actions->assembly_location(1, 101);
    expect(unselected && unselected->planet == (scenario == 0 ? 20ULL : 10ULL), "unselected former fleet member never travels with assembly");
    expect(owner.engine->galactic_movement_requests().empty(), "terminal assembly retires its native movement requests");
    if (synchronized) expect(restored_countdown, "synchronized countdown restores before real continuation");
    if (scenario == 16) expect(late_wait, "late-arrival witness waited on actual movement after departure expiry");
    if (scenario == 14) expect(departures.at(103) < departures.at(100) && departures.at(100) < departures.at(102),
        "long, short and zero-trip members leave in strictly staggered tick order");
    if (scenario == 22) expect(prior_relanded, "overlapping ordinary block finished its real launch and formation before synchronized departure");
    if (scenario == 23) expect(member_killed && block.result, "death mid-countdown leaves a completed block when the others form");
    if (scenario == 29) {
        const auto elsewhere = owner.actions->assembly_location(1, 103);
        expect(stopped && elsewhere && elsewhere->planet == 30 && !elsewhere->transit
            && std::find(force.units.begin(), force.units.end(), 103) != force.units.end(),
            "WGA-485 the member that found its way closed stays where it stopped and with its plan");
    }
    if (scenario == 26 || scenario == 28) expect(member_killed, "loss witness really lost its last member");
    if (native_frontier) expect(frontier_mutated && movement_reads && frontier_binds && restored_movement,
        "native player frontier launch/split and movement contract continues after restore");
    if (native_frontier && sparse) expect(sparse_work_seen,
        "actual same-barrier native launch/split prepares fewer force planets than a full bind");
    return session.state_sha256() + must(codec.state_hash()) + must(owner.actions->state_hash())
        + ":frontier=" + std::to_string(frontier_binds) + ":reads=" + std::to_string(movement_reads);
}

namespace {
using Entities = std::vector<eawr::sim::EntityId>;
auth::Value game_object(eawr::sim::EntityId id) { return auth::Value{auth::Handle{foc::handle_game_object, id}}; }
// #11911: TaskForce.Add_Force(object). Player 1 has two running plans, each with one TaskForce and one ship reserved for it: `first`
// ship 100 of fleet 40, `second` ship 102 of fleet 41. Over planet 10 stand fleets 40 (100, 101), 41 (102) and 43 (104); fleet 42 (103)
// is at planet 20; transport 110 stands on planet 10. The plan scripts run with the real bindings.
struct ForcePlans {
    static gc::GalacticSetup world_setup() {
        auto configured = setup();
        configured.players.push_back({2, 2, 0});
        configured.seats = {{{1}, 1, gc::SeatKind::ai, 0, true, 0}};
        auto neutral = configured.player_economy->players.front(); neutral.player = 2;
        configured.player_economy->players.push_back(neutral);
        configured.fiscal->players.push_back({2, false, f(1)});
        auto production_player = configured.production->players.front(); production_player.player = 2;
        configured.production->players.push_back(production_player);
        configured.planets.push_back({20, {f(6), {}, {}}, 1});
        configured.rules.maximum_fleet_movement_distance = f(6);
        configured.fleets = {{40, 1, 10, {{100, 100}, {101, 100}}}, {41, 1, 10, {{102, 100}}}, {42, 1, 20, {{103, 100}}}, {43, 1, 10, {{104, 100}}}};
        configured.fleet_control->types.push_back({101, true, true, false});
        configured.movement.emplace(); auto& movement = *configured.movement;
        movement.mode_modifier = f(1);
        movement.types = {{100, f(1), f(100), 0, true, false, false, false}, {101, f(1), f(100), 0, true, false, false, false, true}};
        movement.contents = {{110, {}}};
        movement.players = {{1, f(1), f(1), false}, {2, f(1), f(1), false}};
        configured.control.emplace(); auto& control = *configured.control;
        control.change_seconds = f(7); control.max_ground_forces = 10;
        control.players = {{1, false, true, 1}, {2, true, false, 2}};
        control.relations = {{1, 1, true}, {1, 2, false}, {2, 1, false}, {2, 2, true}};
        control.types = {{100, 0, false, false}, {101, 0, false, true}};
        for (const auto& planet : configured.planets) {
            if (planet.id != 10) {
                configured.fiscal->planets.push_back({planet.id, {}});
                auto producer = configured.production->planets.front(); producer.planet = planet.id;
                configured.production->planets.push_back(producer);
            }
            movement.planets.push_back({planet.id, f(1), false});
            gc::ControlPlanet surface; surface.planet = planet.id; surface.type = 1000;
            surface.surface_accessible = true; surface.ground_base = {1, 1};
            if (planet.id == 10) surface.landed = {{110, 101, 1}};
            control.planets.push_back(surface);
        }
        for (const auto& player : configured.players) for (const auto& planet : configured.planets)
            movement.access.push_back({player.player_id, planet.id, true, false});
        configured.census = gc::PopulationCensus{{{100, {}, 0}, {101, {}, 0}, {1000, {}, 0}, {2000, {}, 0}},
            {{1, 100, false, {}}, {2, 100, false, {}}}, {}};
        const auto record = [&](auto id, auto type, auto planet, auto parent, auto role) {
            gc::CensusObject row; row.id = id; row.original_type = row.current_type = type;
            row.owner = 1; row.planet = planet; row.container = parent; row.combat_role = role;
            configured.census->objects.push_back(row);
        };
        for (const auto& planet : configured.planets) record(planet.id, 1000, planet.id, 0, gc::ActorCombatRole::ordinary);
        for (const auto& fleet : configured.fleets) {
            record(fleet.id, 2000, fleet.orbit, fleet.orbit, gc::ActorCombatRole::fleet);
            for (const auto& member : fleet.members) record(member.id, member.type, fleet.orbit, fleet.id, gc::ActorCombatRole::ordinary);
        }
        record(110, 101, 10, 10, gc::ActorCombatRole::transport);
        std::sort(configured.census->objects.begin(), configured.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        auto& nested = configured.production->nested_creation.emplace(); nested.fleet_type = 2000;
        for (const auto& [id, role] : {std::pair{100U, gc::ActorCombatRole::ordinary}, std::pair{101U, gc::ActorCombatRole::transport},
                 std::pair{2000U, gc::ActorCombatRole::fleet}}) {
            gc::NestedCreationType type; type.type = id; type.combat_role = role; nested.types.push_back(type);
        }
        for (const auto& relation : control.relations) nested.relations.push_back({relation.player, relation.other, !relation.allied});
        return configured;
    }
    struct Running { std::uint64_t plan{}, instance{}, force{}; };
    const eawr::sim::PartitionExecutor& executor;
    gc::GalacticSession session;
    Owner owner;
    Running first, second;
    std::uint64_t calls{};

    explicit ForcePlans(const eawr::sim::PartitionExecutor& workers)
        : executor(workers), session(must(gc::GalacticSession::create(world_setup()))), owner(session, workers, true) {
        owner.actions->bind_admission_gate([] { return false; });
        owner.actions->bind_movement([](auto, const auto& snapshot) {
            ga::NativeActions::MovementInput input; input.ai_player = true;
            for (const auto& planet : snapshot.planets()) {
                gc::PathPlanet access; access.id = planet.id; access.ai_enemy_space_force = false;
                input.access.push_back(access); input.orbital_occupants[planet.id] = 0;
            }
            return eawr::core::Result<ga::NativeActions::MovementInput>::success(std::move(input));
        }, [] { return false; }, [this](auto player, auto fleet) { return session.recheck_native_orbit(player, fleet); });
        ga::bind_movement_references(*owner.actions, owner.engine);
        auto& store = pool();
        const auto keep = [&](eawr::sim::EntityId id, ga::FreestoreKind kind, eawr::sim::EntityId planet, eawr::sim::EntityId parent) {
            ga::FreestoreFacts facts; facts.object = {id, kind == ga::FreestoreKind::fleet ? 2000U : 100U, 1, planet, kind, false, false, parent == planet, {}};
            facts.current_type = facts.object.type; facts.parent = parent; facts.parent_is_planet = parent == planet;
            facts.ai_usable = facts.qualified = true;
            must(store.update(facts));
        };
        for (const auto& fleet : session.snapshot()->fleets()) {
            keep(fleet.id, ga::FreestoreKind::fleet, fleet.orbit, fleet.orbit);
            for (const auto& member : fleet.members) keep(member.id, ga::FreestoreKind::unit, fleet.orbit, fleet.id);
        }
        const std::array<eawr::sim::EntityId, 5> offered{100, 101, 102, 103, 104}; must(store.initialize(1, offered));
        owner.actions->bind_freestore_validation([](const auto&) { return eawr::core::Result<void>::success(); });
        // A unit that a script makes is a new free unit.
        owner.actions->bind_freestore_births([](ga::QualifiedFreestore& retained, const auto&, const auto&, auto births, const auto&) {
            for (const auto& birth : births) {
                ga::FreestoreFacts facts; facts.object = {birth.actor, 101, 1, 10, ga::FreestoreKind::unit, true, false, true, {}};
                facts.current_type = 101; facts.parent = 10; facts.parent_is_planet = facts.ai_usable = facts.qualified = facts.unit_ai = true;
                if (auto kept = retained.update(facts); !kept) return kept;
                if (auto free = retained.offer(1, birth.actor); !free) return eawr::core::Result<void>::failure(free.error());
            }
            return eawr::core::Result<void>::success();
        });

        auth::ModuleManifest modules;
        must(modules.add("fixture.lua", R"(
function Base_Definitions() end
function Main_Thread() end
function Main_No_Units_Remaining(force) end
function Main_Unit_Destroyed(force) end
function Main_Fleet_Destroyed(force) end
function Collect(force) force.Collect_All_Free_Units() end
function Add(force, object)
    Silent = force.Add_Force(object) == nil
    Count = force.Get_Force_Count()
    local units = force.Get_Unit_Table()
    Listed = table.getn(units)
    Last = units[Listed]
    Free = force.Are_All_Units_On_Free_Store()
end
function Look(force)
    Listed = table.getn(force.Get_Unit_Table())
    Free = force.Are_All_Units_On_Free_Store()
end
function Release(force, object) force.Release_Unit(object) end
function Bad(force, object) force.Add_Force(object); force.Set_Plan_Result(true) end
function Bad_Missing(force) force.Add_Force(); force.Set_Plan_Result(true) end
function Fleet_Only_Move(force, fleet, planet)
    force.Add_Force(fleet); force.Move_To(planet); force.Set_Plan_Result(true)
end
function Fleet_Only_Form(force, fleet)
    force.Add_Force(fleet); force.Form_Units(); force.Set_Plan_Result(true)
end
function Move_With(force, unit, planet) force.Add_Force(unit); Block = force.Move_To(planet) end
function Form_With(force, unit) force.Add_Force(unit); Block = force.Form_Units() end
-- The three shapes of the mods' calls.
function Save_Fleet(force, one, two)
    for _, fleet in pairs({one, two}) do force.Add_Force(fleet) end
    Listed = table.getn(force.Get_Unit_Table())
    Free = force.Are_All_Units_On_Free_Store()
    force.Release_Forces(1.0)
    force.Set_Plan_Result(true)
end
function Conquer(space, ground, unit)
    space.Add_Force(unit)
    ground.Release_Unit(unit)
end
function Raid_Start(force, unit) force.Add_Force(unit); Block = force.Launch_Units() end
function Land(force) Block = force.Land_Units() end
-- The same with a unit that the script makes in the same step; the order for its fleet follows when the launch is done.
function Raid_New(force, type, planet, player)
    New = Spawn_Unit(type, planet, player)[1]
    force.Add_Force(New)
    Listed = table.getn(force.Get_Unit_Table())
    Block = force.Launch_Units()
end
function Go(force, planet) Block = force.Move_To(planet) end
function Wait() Arrived = Block.IsFinished() end
)"));
        auth::SessionConfig config; config.galactic_clock = true;
        owner.scripts = must(auth::ScriptScheduler::create(config, std::move(modules)));
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(owner.scripts, owner.host, errors);
        expect(errors.empty(), "the plan bindings register");
        must(ga::register_spawn_unit_binding(owner.scripts));
        // Spawn_Unit makes a transport that stands on the planet.
        must(owner.scripts.set_immediate_effect_host(owner.actions->immediate_host([](const auto& request, const auto& view, auto next) {
            gc::GalacticSession::NativeForcePlacement made; made.next_id = next + 1; made.primary = next; made.special_control = view.presence.special_control;
            gc::CensusObject row; row.id = next; row.original_type = row.current_type = request.type; row.owner = request.player;
            row.planet = row.container = request.target; row.combat_role = gc::ActorCombatRole::transport;
            made.originals = {row}; made.contents = {{next, {}}}; made.landed = {{next, request.type, request.player}};
            return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(made));
        }, 16), 4));
        barrier();
        ai::EngineContractAccess::staging_fixture(*owner.engine);
        first = attach(10, 100); second = attach(20, 102);
    }
    ga::QualifiedFreestore& pool() { return owner.actions->qualified_freestore(); }
    void barrier() {
        const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
        must(owner.engine->begin_galactic_barrier(*owner.world, {session.snapshot()->completed_tick(), session.snapshot()->clock().galactic_frame},
            owner.scripts, owner.sequence, selected, &executor));
    }
    // The next service of the AI sees the world as it is now; the pool hears of the objects that are gone.
    void refresh(const Entities& gone = {}, bool reload_before_service = false) {
        for (const auto id : gone) pool().lost(id);
        (void)must(session.step(executor));
        must(owner.world->bind(session.snapshot(), {}, executor, session.snapshot()->completed_tick(), session.next_entity_id()));
        if (reload_before_service) save_and_load();
        else barrier();
    }
    Running attach(eawr::sim::EntityId target, eawr::sim::EntityId ship) {
        owner.facts->freestore = {{ship, ai::real(1), false, 100, false}};
        expect(must(owner.engine->allocate_galactic_goal(1, 0, owner.engine->target_of_object(target)->id)).has_value(), "the plan's goal is proposed");
        const auto* plan = ai::EngineContractAccess::reserve_and_attach(*owner.engine, owner.scripts, owner.sequence);
        if (!plan || plan->taskforces.empty()) throw std::runtime_error("the fixture's plan did not start");
        return {plan->id, plan->instance, plan->taskforces.front()};
    }
    // Produce_Force and one execution service: the ship reserved for the plan joins its TaskForce.
    void produce(const Running& plan, eawr::sim::EntityId staging = 0) {
        auth::ServiceReport report; auth::ScriptCommand command;
        command.issuer = plan.instance; command.sequence = 9000; command.verb = ai::verb_ai;
        command.arguments = {auth::Value::text("produce"), force_value(plan)};
        if (staging) { command.arguments.push_back(game_object(staging)); command.arguments.push_back(auth::Value{false}); }
        report.commands.push_back(std::move(command)); must(owner.engine->after_service(report));
        must(owner.engine->service_galactic_system(1, ga::Service::execution, owner.scripts, owner.sequence));
    }
    static auth::Value force_value(const Running& plan) { return auth::Value{auth::Handle{ai::handle_taskforce, plan.force}}; }
    const ai::TaskForce& force(const Running& plan) const {
        const auto* found = owner.engine->taskforce(plan.force);
        if (!found) throw std::runtime_error("the fixture's TaskForce is gone");
        return *found;
    }
    // One script service that calls `name`; `commit` hands its orders to the engine.
    auth::ServiceReport call(const Running& plan, std::string name, auth::ValueList arguments, bool commit = true) {
        auth::ScriptEvent event; event.key = {owner.scripts.completed_tick() + 1, auth::first_simulation_producer, 1, calls++};
        event.target = plan.instance; event.kind = auth::ScriptEvent::Kind::call; event.name = std::move(name); event.arguments = std::move(arguments);
        must(owner.scripts.submit_event(std::move(event)));
        auto report = must(owner.scripts.service(executor));
        if (commit) {
            expect(report.diagnostics.empty(), report.diagnostics.empty() ? "the call raises nothing" : report.diagnostics.front().message);
            must(owner.engine->after_service(report));
        }
        return report;
    }
    auth::Value global(const Running& plan, const char* name) { return must(owner.scripts.read_global(plan.instance, name)).value_or(auth::Value{}); }
    void add(const Running& plan, eawr::sim::EntityId object) { call(plan, "Add", {force_value(plan), game_object(object)}); }
    std::ptrdiff_t told(const Running& plan, std::string_view event) const {
        return ai::EngineContractAccess::waiting_calls(*owner.engine, plan.instance, std::string("Main_").append(event));
    }
    const std::map<eawr::sim::EntityId, std::uint64_t>& assigned() { return ai::EngineContractAccess::player(*owner.engine).assigned; }
    void save_and_load() {
        ai::GoalStateContributor codec(owner.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
        record_digest_contract(codec, "the plan records equal an independent cold reconstruction");
        const auto saved = must(codec.capture()); const auto native = must(owner.actions->capture());
        must(codec.restore(saved)); owner.engine->set_galactic_funding(owner.funding); must(owner.actions->restore(native));
        expect(must(codec.capture()).components == saved.components, "the lists load as they were saved");
        barrier();
    }
    std::string trace() {
        ai::GoalStateContributor codec(owner.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
        return session.state_sha256() + must(codec.state_hash()) + must(owner.actions->state_hash()) + "|";
    }
};
bool names_operation(const auth::ServiceReport& report, std::string_view operation) {
    return std::any_of(report.commands.begin(), report.commands.end(), [&](const auto& command) {
        const auto* text = command.arguments.empty() ? nullptr : std::get_if<std::string>(&command.arguments[0].data);
        return text && *text == operation; });
}
std::string successive_fleet_losses(const eawr::sim::PartitionExecutor& executor) {
    namespace cp = eawr::campaign;
    ForcePlans game(executor);
    game.add(game.first, 102);
    game.add(game.first, 104);
    game.add(game.first, 100);
    game.save_and_load();
    const std::array<eawr::sim::EntityId, 2> destroyed{102, 104};
    must(game.session.apply_battle_losses(destroyed));
    cp::GalacticAiBattleFacts facts;
    facts.kind = cp::GalacticAiBattleKind::returned;
    facts.conflict.id = 1; facts.conflict.planet = 10; facts.conflict.layer = cp::BattleLayer::space;
    facts.conflict.forces = {{102, 100, 1, 41}, {104, 100, 1, 43}, {100, 100, 1, 40}};
    facts.fleets = {40};
    auto& result = facts.result.emplace(); result.conflict = facts.conflict.id;
    result.forces = {{102, cp::ForceDisposition::destroyed}, {104, cp::ForceDisposition::destroyed},
        {100, cp::ForceDisposition::survived}};
    const auto listener = ga::retained_movement_battle_listener(
        std::static_pointer_cast<ga::NativeActions>(game.owner.host->galactic_execution), game.owner.engine,
        [&] { return &game.owner.scripts; });
    must(listener(facts));
    expect(!game.told(game.first, "Fleet_Destroyed"), "battle return waits for the ordinary ship losses");
    game.refresh({102, 104, 41, 43}, true);
    expect(game.force(game.first).galactic_fleet == 40 && game.force(game.first).units == Entities{100}
        && game.told(game.first, "Unit_Destroyed") == 2 && game.told(game.first, "Fleet_Destroyed") == 1,
        "two lost fleets give one notice and the first living member supplies the replacement fleet");
    return game.trace();
}

std::string merged_fleet_case(const eawr::sim::PartitionExecutor& executor) {
    ForcePlans game(executor);
    game.add(game.first, 102);
    expect(game.force(game.first).galactic_fleet == 41, "the added ship supplies its fleet");
    expect(must(game.session.admit_native_fleet(1, gc::MergeFleets{41, 40}, false)).admitted, "merge the retained fleet");
    game.refresh({41}, true);
    expect(game.force(game.first).units == Entities{102} && game.force(game.first).galactic_fleet == 40
        && !game.told(game.first, "Unit_Destroyed") && game.told(game.first, "Fleet_Destroyed") == 1,
        "the first barrier after load reports a missing fleet even when every member survives");
    game.save_and_load();
    expect(game.told(game.first, "Fleet_Destroyed") == 1, "the replacement survives reload without another notice");
    return game.trace();
}

std::string landed_fleet_cases(const eawr::sim::PartitionExecutor& executor) {
    std::string trace;
    enum class End { battle, merger, landing };
    for (const auto end : {End::battle, End::merger, End::landing}) {
        ForcePlans game(executor);
        const auto plan = game.first;
        game.call(plan, "Raid_Start", {ForcePlans::force_value(plan), game_object(110)});
        const auto fleet = game.force(plan).galactic_fleet;
        expect(fleet && game.owner.actions->containing_fleet(1, 110) == fleet, "the transport supplies the retained fleet");
        if (end == End::landing) {
            game.add(plan, 104);
        } else {
            expect(must(game.session.admit_native_fleet(1, gc::MergeFleets{43, fleet}, false)).admitted,
                "an unlisted ship joins the transport's fleet");
        }
        game.refresh(end == End::landing ? Entities{} : Entities{43}, true);
        if (end == End::landing)
            expect(game.force(plan).galactic_fleet == fleet && game.owner.actions->containing_fleet(1, 104) == 43,
                "the second member stays in its own fleet until landing");
        game.call(plan, "Land", {ForcePlans::force_value(plan)});
        const auto at = game.owner.actions->assembly_location(1, 110);
        expect(at && at->landed && at->planet == 10, "Land_Units puts the transport on the ground");
        if (end != End::landing) {
            game.refresh({}, true);
            expect(game.force(plan).units == Entities{110} && game.force(plan).galactic_fleet == fleet
                && game.owner.actions->containing_fleet(1, 104) == fleet && !game.told(plan, "Fleet_Destroyed"),
                "the unlisted ship keeps the landed member's fleet alive through reload");
            if (end == End::battle) {
                const std::array<eawr::sim::EntityId, 1> lost{104};
                must(game.session.apply_battle_losses(lost));
            } else {
                game.add(game.second, 102);
                game.call(game.second, "Form_With", {ForcePlans::force_value(game.second), game_object(104)});
                expect(game.owner.actions->containing_fleet(1, 104) == 41, "the other plan merges the ship into its own fleet");
            }
        }
        expect(!game.owner.actions->movement_actor_exists(fleet), "the retained fleet really disappeared");
        game.refresh(end == End::battle ? Entities{104, fleet} : Entities{fleet}, true);
        const auto check = [&] {
            const auto& force = game.force(plan);
            expect(force.units == (end == End::landing ? Entities{110, 104} : Entities{110})
                && force.galactic_fleet == (end == End::landing ? 43U : 0U)
                && game.told(plan, "Fleet_Destroyed") == 1 && !game.told(plan, "Unit_Destroyed")
                && !game.told(plan, "No_Units_Remaining"),
                "only the fleet was lost and the first orbiting member supplies its replacement, if any");
        };
        check();
        game.save_and_load();
        check();
        trace += game.trace();
    }
    return trace;
}

// A decision window starts with a view of the plain world, while its lane barrier already holds the launch that the world has not
// applied yet. The new fleet lives there, so nobody hears of a loss; a real end inside such a window is told once.
std::string pending_launch_case(const eawr::sim::PartitionExecutor& executor) {
    std::string trace;
    for (const bool two_members : {false, true}) for (const bool ends_by_landing : {false, true}) {
        ForcePlans game(executor);
        const auto plan = game.first;
        const auto roster = two_members ? Entities{102, 110} : Entities{110};
        const std::array<gc::PlayerId, 1> players{1};
        const auto window = [&] {
            auto lane = must(game.session.begin_native_barrier(players, gc::galactic_max_commands));
            must(lane->begin_players()); must(lane->select_player(1));
            return lane;
        };
        const auto window_starts = [&](const auto& plain) {
            must(game.owner.world->bind(plain, {}, executor, plain->completed_tick(), game.session.next_entity_id()));
            game.barrier();
        };
        if (two_members) game.add(plan, 102);
        auto plain = game.session.snapshot();
        auto lane = window();
        game.call(plan, "Raid_Start", {ForcePlans::force_value(plan), game_object(110)});
        const auto fleet = game.force(plan).galactic_fleet;
        const auto in = [&](const auto& snapshot) {
            return std::any_of(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& row) { return row.id == fleet; }); };
        expect(fleet && game.owner.actions->containing_fleet(1, 110) == fleet && !in(plain) && in(game.owner.actions->snapshot()),
            "the launched transport's new fleet is only in the AI's own world");
        for (unsigned start = 0; start < 2; ++start) {
            window_starts(plain);
            expect(!game.owner.host->view->find(fleet), "the window starts with a view from before the launch");
            expect(game.force(plan).units == roster && game.force(plan).galactic_fleet == fleet && !game.told(plan, "Fleet_Destroyed")
                && !game.told(plan, "Unit_Destroyed"), "a launch that the world has not applied yet is no lost fleet: members="
                    + std::to_string(roster.size()) + " start=" + std::to_string(start) + " fleet=" + std::to_string(fleet)
                    + " now=" + std::to_string(game.force(plan).galactic_fleet) + " notices=" + std::to_string(game.told(plan, "Fleet_Destroyed")));
        }
        must(lane->begin_tail()); must(lane->commit()); lane.reset();
        game.refresh();
        expect(game.owner.host->view->find(fleet) && game.force(plan).galactic_fleet == fleet && !game.told(plan, "Fleet_Destroyed"),
            "the applied launch keeps the fleet without a notice");
        // The fleet really ends. A landing decided in a window ends it in the AI's own world first.
        const auto check = [&] {
            expect(!game.owner.actions->movement_actor_exists(fleet) && game.force(plan).units == roster
                && game.force(plan).galactic_fleet == (two_members ? 41U : ends_by_landing ? 0U : 43U)
                && game.told(plan, "Fleet_Destroyed") == 1 && !game.told(plan, "Unit_Destroyed"), "a fleet that is really gone is told once");
        };
        if (ends_by_landing) {
            plain = game.session.snapshot(); lane = window();
            must(game.owner.actions->land_assembly_arrival(1, 110));
            for (unsigned start = 0; start < 2; ++start) {
                window_starts(plain);
                expect(game.owner.host->view->find(fleet) != nullptr, "the view still shows the fleet that the landing ends");
                check();
            }
            must(lane->begin_tail()); must(lane->commit()); lane.reset();
        } else {
            expect(must(game.session.admit_native_fleet(1, gc::MergeFleets{fleet, two_members ? 41U : 43U}, false)).admitted, "merge the launched fleet");
        }
        game.refresh({fleet}, true); check();
        game.refresh(); check();
        trace += game.trace();
    }
    return trace;
}

// WGA-227: staging forms the group in the plan's own fleet, also when another member comes first. The plan's fleet is 41 at planet 10.
// At the stage it takes the others. When the stage is another planet, or when the only member in the plan's fleet has failed (WGA-485
// leaves such a member out), the fleet of the first member there takes over as before.
std::string formed_fleet_case(const eawr::sim::PartitionExecutor& executor) {
    std::string trace;
    enum class Own { at_stage, elsewhere, left_out };
    for (const auto own : {Own::at_stage, Own::elsewhere, Own::left_out}) {
        const eawr::sim::EntityId stage = own == Own::elsewhere ? 20 : 10;
        ForcePlans game(executor);
        const auto plan = game.first;
        game.add(plan, 110); game.add(plan, 102);
        game.call(game.second, "Raid_Start", {ForcePlans::force_value(game.second), game_object(110)});
        const auto launched = game.owner.actions->containing_fleet(1, 110);
        expect(game.force(plan).units == Entities{110, 102} && game.force(plan).galactic_fleet == 41 && launched && *launched != 41,
            "the plan's first member is in another fleet than the plan's own");
        game.produce(plan, stage);
        if (own == Own::left_out) { // as after an earlier staging that failed for ship 102
            auto& rows = ai::EngineContractAccess::player(*game.owner.engine).tasks;
            auto failed = rows.front(); failed.object = 102; failed.joined = failed.finished = failed.failed = true;
            failed.galactic_assembly = ai::BuildTask::GalacticAssembly::failed; failed.galactic_assembly_request = 0;
            rows.insert(rows.begin(), failed);
            ai::EngineContractAccess::assembly_request(*game.owner.engine, rows.front(), 0);
        }
        const auto done = [&] {
            const auto& tasks = ai::EngineContractAccess::player(*game.owner.engine).tasks;
            return !tasks.empty() && std::all_of(tasks.begin(), tasks.end(), [](const auto& task) { return task.finished; });
        };
        for (unsigned tick = 0; tick < 900 && !done(); ++tick) {
            game.refresh();
            must(game.owner.engine->service_galactic_system(1, ga::Service::execution, game.owner.scripts, game.owner.sequence));
        }
        const auto& tasks = ai::EngineContractAccess::player(*game.owner.engine).tasks;
        expect(done() && std::none_of(tasks.begin(), tasks.end(), [](const auto& task) { return task.failed && task.object != 102; }), "the staging forms its group");
        const auto check = [&] {
            const auto& force = game.force(plan);
            const auto ship = game.owner.actions->containing_fleet(1, 100);
            expect(force.units == Entities{110, 102, 100} && game.owner.actions->movement_actor_exists(41)
                && game.owner.actions->containing_fleet(1, 102) == 41U, "the plan's own fleet survives the forming at planet "
                    + std::to_string(stage) + ": fleet now " + std::to_string(force.galactic_fleet));
            if (own == Own::at_stage) expect(force.galactic_fleet == 41 && ship == 41U && game.owner.actions->containing_fleet(1, 110) == 41U,
                "every member at the stage joins the plan's own fleet");
            else expect(ship && force.galactic_fleet == *ship && *ship != 41 && game.owner.actions->containing_fleet(1, 110) == launched
                && (*ship == *launched) == (own == Own::left_out) && game.owner.actions->assembly_location(1, 100)->planet == stage,
                "a fleet elsewhere or of a failed member takes no part, and the group at the stage has its own");
            for (const auto event : {"Fleet_Destroyed", "Unit_Destroyed", "Production_Failed", "No_Units_Remaining"})
                expect(!game.told(plan, event), "the forming reports nothing: " + std::string(event));
        };
        check();
        game.refresh({}, true); check();
        trace += game.trace();
    }
    return trace;
}

std::string added_objects_case(const eawr::sim::PartitionExecutor& executor) {
    ForcePlans game(executor);
    const auto a = game.first, b = game.second;
    game.produce(a); game.produce(b);
    expect(game.force(a).units == Entities{100} && game.force(b).units == Entities{102}, "each plan starts with its own ship");
    game.call(b, "Look", {ForcePlans::force_value(b)});
    const bool free_before = std::get<bool>(game.global(b, "Free").data);
    const auto world = game.session.state_sha256(); const auto pool = game.pool().encode(); const auto owners = game.assigned();
    const auto one = [&](eawr::sim::EntityId object, std::size_t count, eawr::sim::EntityId fleet) {
        game.add(b, object);
        const auto last = game.global(b, "Last"); const auto* handle = std::get_if<auth::Handle>(&last.data);
        expect(std::get<bool>(game.global(b, "Silent").data) && std::get<ai::Real>(game.global(b, "Count").data) == ai::real(static_cast<std::int64_t>(count))
            && std::get<ai::Real>(game.global(b, "Listed").data) == ai::real(static_cast<std::int64_t>(count)) && handle && handle->id == object,
            "Add_Force answers nothing, and the next line of the script finds the object at the end of the list");
        expect(std::get<bool>(game.global(b, "Free").data) == free_before, "SAE-04 an added object never changes Are_All_Units_On_Free_Store");
        expect(game.force(b).units.size() == count && game.force(b).units.back() == object && game.force(b).galactic_fleet == fleet,
            "the TaskForce holds the object, and only a unit inside a fleet gives it a fleet");
    };
    one(41, 2, 0);   // a fleet is one entry and gives no fleet
    one(110, 3, 0);  // a transport on the ground
    one(10, 4, 0);   // a planet
    one(100, 5, 40); // the ship of the other plan, inside fleet 40
    one(104, 6, 40); // a free ship; the TaskForce keeps the fleet that it has
    one(100, 7, 40); // the same object again
    expect(game.force(b).units == Entities{102, 41, 110, 10, 100, 104, 100} && game.force(a).units == Entities{100}, "both lists hold the shared ship");
    expect(game.session.state_sha256() == world && game.pool().encode() == pool && game.assigned() == owners,
        "Add_Force changes neither the galaxy, nor the free store, nor whose the units are");
    auto trace = game.trace();
    game.save_and_load();
    expect(game.force(b).units == Entities{102, 41, 110, 10, 100, 104, 100} && ai::added_fleet(game.force(b), 41) && !ai::added_fleet(game.force(b), 100),
        "a fleet entry, a shared unit and a doubled one survive a save and load");
    {   // The plan without a mark, as in an old save, loaded above. A mark that names another object, as an attack target does, is refused.
        ai::GoalStateContributor codec(game.owner.engine, eawr::core::sha256_hex(std::span<const std::uint8_t>{}));
        auto wrong = must(codec.capture()); const auto hash = must(codec.state_hash());
        auto& bytes = wrong.components.at(std::string(ai::GoalStateContributor::component));
        std::vector<std::uint8_t> marks; // object and mark, in the order of the objects
        const auto saved_marks = game.force(b).last_target;
        for (const std::uint64_t object : {10, 41, 100})
            for (const auto value : {object, saved_marks.at(object)})
                for (unsigned shift = 0; shift < 64; shift += 8) marks.push_back(static_cast<std::uint8_t>(value >> shift));
        const auto at = std::search(bytes.begin(), bytes.end(), marks.begin(), marks.end());
        expect(at != bytes.end() && std::search(at + 1, bytes.end(), marks.begin(), marks.end()) == bytes.end(), "the save holds the marks once");
        if (at == bytes.end()) throw std::runtime_error("missing saved owner marks");
        *(at + 3 * 8 + 4) = 1; // reserved bit in a new mark
        expect(!codec.restore(wrong) && must(codec.state_hash()) == hash, "owner marks reject reserved bits");
        for (const auto slot : {1, 3, 5}) std::fill_n(at + slot * 8, 8, 0);
        *(at + 3 * 8) = 40; // the old fleet entry 41 now names fleet 40
        const auto refused = codec.restore(wrong);
        expect(!refused && refused.error().message.find("invalid identity/reference") != std::string::npos && must(codec.state_hash()) == hash,
            "a load refuses an old mark that names another object and changes nothing");
        *(at + 3 * 8) = 41;
        must(codec.restore(wrong)); game.owner.engine->set_galactic_funding(game.owner.funding);
        expect(ai::added_fleet(game.force(b), 41) && !ai::added_fleet(game.force(b), 100), "old marks preserve fleet identity");
        game.barrier();
        expect(game.force(b).last_target == saved_marks && !game.told(b, "Unit_Destroyed"),
            "first observation fills in the old owners without reporting a transfer");
        record_digest_contract(codec, "upgraded marks refresh the saved TaskForce record");
    }
    // Releases. The shared ship had left the free store, so it goes back, although the other TaskForce still lists it.
    const auto release = [&](eawr::sim::EntityId object) { game.call(b, "Release", {ForcePlans::force_value(b), game_object(object)}); };
    release(100);
    expect(game.force(b).units == Entities{102, 41, 110, 10, 104} && game.force(a).units == Entities{100}, "a release takes the object out of this list alone");
    expect(game.pool().contains(1, 100) && !game.pool().reservations(1)->contains(100) && !game.assigned().contains(100),
        "a released ship that was not in the free store is free again");
    release(41);
    expect(!game.pool().contains(1, 41) && !game.told(b, "No_Units_Remaining"), "a fleet at a planet never enters the free store, and the plan still has its own ship");
    game.save_and_load();
    // The plan's own ship goes: from here on nothing is left of what it asked for, and every loss or release says so.
    release(102); expect(game.told(b, "No_Units_Remaining") == 1, "the last ship that the plan asked for signals No_Units_Remaining, whatever else is listed");
    release(10); expect(game.told(b, "No_Units_Remaining") == 2 && game.force(b).units == Entities{110, 104}, "so does the first added object after it");
    game.add(b, 43); game.add(b, 41);
    expect(must(game.session.admit_native_fleet(1, gc::MergeFleets{41, 40}, false)).admitted, "fleet 41 is merged into fleet 40");
    game.refresh({41});
    expect(game.force(b).units == Entities{110, 104, 43} && game.told(b, "No_Units_Remaining") == 2 && !game.told(b, "Unit_Destroyed"),
        "a listed fleet that was merged away leaves without an event");
    const std::array<eawr::sim::EntityId, 1> destroyed{104}; must(game.session.apply_battle_losses(destroyed));
    game.refresh({104, 43});
    expect(game.force(b).units == Entities{110} && game.told(b, "No_Units_Remaining") == 3 && game.told(b, "Unit_Destroyed") == 1,
        "a lost ship tells the plan once, its fleet's entry says nothing");
    trace += game.trace();
    return trace;
}
std::string shared_ship_ends_case(const eawr::sim::PartitionExecutor& executor) {
    std::string trace;
    std::string live_transfer;
    for (bool reload : {false, true}) {
        ForcePlans game(executor);
        auto& type = game.owner.host->setup.content.types.front();
        type.locomotor = true; type.category_bits = 1;
        game.call(game.first, "Collect", {ForcePlans::force_value(game.first)});
        game.save_and_load();
        expect(game.force(game.first).units.empty() && !game.assigned().contains(104) && game.pool().contains(1, 104),
            "galactic collection leaves even a matching free ship alone");
        game.produce(game.first);
        game.add(game.first, 104);
        game.save_and_load();
        expect(must(game.session.set_script_object_owner(104, 2)), "the listed ship changes owner");
        game.refresh({104}, reload);
        expect(game.force(game.first).units == Entities{100} && game.told(game.first, "Unit_Destroyed") == 1
            && !game.told(game.first, "No_Units_Remaining"), "a transfer loses the listed ship once and keeps the joined type");
        if (!reload) live_transfer = game.trace();
        else expect(game.trace() == live_transfer, "loading after the transfer and before AI service preserves all three state hashes");
        game.add(game.first, 104);
        game.save_and_load();
        expect(game.force(game.first).units == Entities{100, 104}, "listing a foreign ship is not itself a transfer");
        trace += game.trace();
    }
    {
        ForcePlans game(executor);
        game.owner.host->setup.content.types.front().generic_hero = true;
        game.produce(game.first);
        game.add(game.first, 104);
        game.save_and_load();
        const std::array<eawr::sim::EntityId, 1> lost{104};
        must(game.session.apply_battle_losses(lost));
        game.refresh({104});
        expect(game.force(game.first).units == Entities{100} && game.told(game.first, "Unit_Destroyed") == 1
            && game.told(game.first, "No_Units_Remaining") == 1, "a hero alone after a loss signals even across save and load");
        trace += game.trace();
    }
    // Only the requested ship joined this assembly. A listed object contributes no type.
    for (bool joined_lost : {false, true}) {
        ForcePlans game(executor);
        game.owner.host->setup.content.types.front().generic_hero = true;
        game.produce(game.first, 20);
        game.add(game.first, 104);
        game.save_and_load();
        const eawr::sim::EntityId lost = joined_lost ? 100 : 104;
        must(game.session.apply_battle_losses(std::array{lost}));
        game.refresh({lost});
        const auto& force = game.force(game.first);
        if (joined_lost) {
            expect(force.units == Entities{104} && !force.has_types() && game.told(game.first, "Unit_Destroyed") == 1
                && game.told(game.first, "No_Units_Remaining") == 1 && !game.told(game.first, "Production_Failed"),
                "the listed object stays but contributes no type after the joined hero is lost");
        } else {
            expect(force.units == Entities{100} && force.has_types() && game.told(game.first, "Unit_Destroyed") == 1
                && game.told(game.first, "No_Units_Remaining") == 1, "loss of the listed object uses the ordinary hero check during assembly");
        }
        game.save_and_load();
        trace += game.trace();
    }
    {   // The ship that two TaskForces list is lost: each plan hears of it once, a doubled entry too.
        ForcePlans game(executor); game.produce(game.first); game.produce(game.second);
        game.call(game.second, "Release", {ForcePlans::force_value(game.second), game_object(102)}); // only added entries from here on
        game.add(game.second, 100); game.add(game.second, 100);
        const std::array<eawr::sim::EntityId, 1> destroyed{100}; must(game.session.apply_battle_losses(destroyed));
        game.refresh({100});
        for (const auto& plan : {game.first, game.second})
            expect(game.force(plan).units.empty() && game.told(plan, "Unit_Destroyed") == 1, "both plans lose the shared ship");
        expect(game.told(game.first, "No_Units_Remaining") == 1 && game.told(game.second, "No_Units_Remaining") == 2,
            "each plan hears once that nothing is left; the second one had heard it for its own ship before");
        expect(!game.assigned().contains(100), "nobody holds the lost ship");
        game.save_and_load(); trace += game.trace();
    }
    {   // The plan that only listed the ship ends; the owner's list keeps it, and the ship is free for a new plan.
        ForcePlans game(executor); game.produce(game.first); game.add(game.second, 100);
        ai::EngineContractAccess::end_plan(*game.owner.engine, game.second.plan, game.owner.scripts);
        expect(!game.owner.engine->taskforce(game.second.force) && game.force(game.first).units == Entities{100} && game.pool().contains(1, 100),
            "the end of the other plan leaves the owner's list alone and frees the ship");
        trace += game.trace();
    }
    {   // The owner ends first; the other list keeps the ship.
        ForcePlans game(executor); game.produce(game.first); game.add(game.second, 100);
        ai::EngineContractAccess::end_plan(*game.owner.engine, game.first.plan, game.owner.scripts);
        expect(game.force(game.second).units == Entities{100} && game.pool().contains(1, 100), "the end of the owner leaves the other list alone");
        trace += game.trace();
    }
    {   // The other plan lets the ship go while the owner still gathers it at a stage: the game can be saved.
        ForcePlans game(executor); game.produce(game.first, 20);
        expect(game.force(game.first).units == Entities{100}, "the ship joined and is on its way to the stage");
        game.add(game.second, 100); game.call(game.second, "Release", {ForcePlans::force_value(game.second), game_object(100)});
        expect(!game.assigned().contains(100) && game.pool().contains(1, 100), "the gathered ship is free again as well");
        game.save_and_load(); trace += game.trace();
    }
    {   // A reservation of the other plan stands: the ship is only reserved, not taken yet.
        ForcePlans game(executor); const auto held = *game.pool().reservations(1);
        game.add(game.second, 100); game.add(game.second, 101);
        expect(*game.pool().reservations(1) == held && game.pool().contains(1, 100) && game.pool().contains(1, 101), "reserved stays reserved, free stays free");
        for (const auto object : {100, 101})
            game.call(game.second, "Release", {ForcePlans::force_value(game.second), game_object(static_cast<eawr::sim::EntityId>(object))});
        expect(*game.pool().reservations(1) == held && game.pool().contains(1, 100) && game.pool().contains(1, 101),
            "a release clears this plan's own reservation only");
        expect(!game.told(game.second, "No_Units_Remaining"), "the plan still has a ship to ask for");
        // The reserved ship can still join the plan that holds it.
        game.produce(game.first); expect(game.force(game.first).units == Entities{100}, "the owner takes its ship");
        trace += game.trace();
    }
    {   // A TaskForce adds the ship that it is about to get: it stands there twice, and one loss or release is enough to empty it.
        ForcePlans game(executor); game.add(game.first, 100); game.produce(game.first);
        expect(game.force(game.first).units == Entities{100, 100} && game.force(game.first).last_target.empty(), "the plan's own ship is listed beside the added entry");
        trace += game.trace();
    }
    return trace;
}
std::string added_force_orders_case(const eawr::sim::PartitionExecutor& executor) {
    std::string trace;
    const auto refused = [&](std::string name, const auto& arguments, std::string_view kept_out) {
        ForcePlans game(executor);
        auto report = game.call(game.second, name, arguments(game), false);
        expect(report.diagnostics.size() == 1 && report.exited_instances == std::vector<std::uint64_t>{game.second.instance},
            "a script error ends the whole plan script: " + name);
        expect(names_operation(report, "result") && !names_operation(report, kept_out), "the lines up to the next yield still run: " + name);
        must(game.owner.engine->after_service(report));
        expect(game.owner.engine->plan(game.second.plan)->exited && !game.owner.engine->plan(game.first.plan)->exited, "only this plan ends");
    };
    const auto bad = [&](const auth::Value& value) {
        refused("Bad", [&](ForcePlans& game) { return auth::ValueList{ForcePlans::force_value(game.second), value}; }, "add_force");
    };
    bad(auth::Value{}); bad(auth::Value{auth::Handle{foc::handle_type, 100}}); bad(auth::Value::number(ga::Number(100)));
    bad(auth::Value{auth::Handle{ai::handle_taskforce, ai::galactic_id_base(0) | 1}}); bad(auth::Value{auth::Handle{ai::handle_ai_target, 1}});
    bad(game_object(999)); // a dead object
    refused("Bad_Missing", [](ForcePlans& game) { return auth::ValueList{ForcePlans::force_value(game.second)}; }, "add_force");
    refused("Fleet_Only_Move", [](ForcePlans& game) { return auth::ValueList{ForcePlans::force_value(game.second), game_object(43), game_object(20)}; }, "galactic_move");
    refused("Fleet_Only_Form", [](ForcePlans& game) { return auth::ValueList{ForcePlans::force_value(game.second), game_object(43)}; }, "galactic_form");
    const auto fleets = [](const ForcePlans& game) {
        Entities out; for (const auto& fleet : game.session.snapshot()->fleets()) out.push_back(fleet.id);
        return out;
    };
    const auto block_of = [](ForcePlans& game, const ForcePlans::Running& plan) -> const ai::Block* {
        const auto value = game.global(plan, "Block"); const auto* handle = std::get_if<auth::Handle>(&value.data);
        return handle ? game.owner.engine->block(handle->id) : nullptr;
    };
    {   // The fleet of an added unit is the TaskForce's in the same script step. Two plans order one fleet: the first order stands.
        ForcePlans game(executor);
        game.call(game.first, "Move_With", {ForcePlans::force_value(game.first), game_object(101), game_object(20)});
        const auto* block = block_of(game, game.first);
        expect(game.force(game.first).galactic_fleet == 40 && block && block->galactic_request && !block->finished && block->galactic_actor == 40,
            "Move_To moves the fleet of the added unit");
        game.call(game.second, "Move_With", {ForcePlans::force_value(game.second), game_object(100), game_object(20)});
        block = block_of(game, game.second);
        expect(game.force(game.second).galactic_fleet == 40 && block && block->finished && !block->galactic_request,
            "the second plan's order finds the shared fleet under way and ends at once");
        expect(fleets(game) == Entities{40, 41, 42, 43}, "adding and moving merge nothing"); trace += game.trace();
    }
    {   // Form_Units is the call that merges.
        ForcePlans game(executor); game.produce(game.second); game.add(game.second, 104);
        expect(fleets(game) == Entities{40, 41, 42, 43}, "Add_Force merges nothing");
        game.call(game.second, "Form_With", {ForcePlans::force_value(game.second), game_object(43)});
        expect(fleets(game) == Entities{40, 42, 43} && game.force(game.second).galactic_fleet == 43, "Form_Units merges the listed units' fleets into the TaskForce's");
        trace += game.trace();
    }
    {   // Offense_Save_Fleet: fleets on the list, one question, a full release, the result.
        ForcePlans game(executor);
        game.call(game.second, "Save_Fleet", {ForcePlans::force_value(game.second), game_object(40), game_object(43)});
        expect(std::get<ai::Real>(game.global(game.second, "Listed").data) == ai::real(2), "the table holds the two fleets");
        expect(game.force(game.second).units.empty() && game.force(game.second).last_target.empty() && game.told(game.second, "No_Units_Remaining") == 1
            && game.owner.engine->plan(game.second.plan)->result, "the result of the script stands when the release's event is still to come");
        expect(!game.pool().contains(1, 40) && !game.pool().contains(1, 43) && game.pool().contains(1, 104), "released fleets do not enter the free store");
        trace += game.trace();
    }
    {   // Offense_Conquer_Rampage: SpaceForce.Add_Force(unit), then GroundForce.Release_Unit(unit).
        ForcePlans game(executor); game.produce(game.first);
        game.call(game.first, "Conquer", {ForcePlans::force_value(game.second), ForcePlans::force_value(game.first), game_object(100)});
        expect(game.force(game.first).units.empty() && game.pool().contains(1, 100) && !game.pool().reservations(1)->contains(100),
            "the ground force lets the unit go, and it is free");
        expect(game.force(game.second).units == Entities{100}, "the space force lists it");
        trace += game.trace();
    }
    {   // The shared raid function: a unit on the ground is added, launched, and its fleet is the TaskForce's.
        ForcePlans game(executor);
        game.call(game.second, "Raid_Start", {ForcePlans::force_value(game.second), game_object(110)});
        const auto fleet = game.owner.actions->containing_fleet(1, 110);
        expect(fleet && game.force(game.second).galactic_fleet == *fleet && block_of(game, game.second)->finished, "the launched unit brings its fleet, as Invade needs");
        trace += game.trace();
    }
    return trace;
}
// The plan that needs Add_Force makes its unit, adds it and launches it in one script step, and sends its fleet afterwards. `barrier`: the
// step runs as in the game, where the AI decides over its own view of the galaxy and the world takes the decisions at the end.
std::string spawned_unit_case(const eawr::sim::PartitionExecutor& executor, bool barrier) {
    ForcePlans game(executor); const auto plan = game.second;
    const auto type = auth::Value{auth::Handle{foc::handle_type, 101}}, player = auth::Value{auth::Handle{foc::handle_player, 1}};
    const std::array<gc::PlayerId, 1> players{1};
    std::unique_ptr<gc::GalacticSession::NativeActionBarrier> phase;
    if (barrier) {
        phase = must(game.session.begin_native_barrier(players, gc::galactic_max_commands));
        must(phase->begin_players()); must(phase->select_player(1));
    }
    auto report = game.call(plan, "Raid_New", {ForcePlans::force_value(plan), type, game_object(10), player}, false);
    expect(report.diagnostics.empty(), report.diagnostics.empty() ? "the step raises nothing" : report.diagnostics.front().message);
    const auto made = game.global(plan, "New"); const auto* handle = std::get_if<auth::Handle>(&made.data);
    if (!handle || !handle->id) throw std::runtime_error("Spawn_Unit handed back no unit");
    const auto unit = handle->id;
    expect(std::get<ai::Real>(game.global(plan, "Listed").data) == ai::real(1), "the script finds the unit that it made on the list");
    if (phase) must(phase->begin_tail());
    must(game.owner.engine->after_service(report));
    if (phase) { must(phase->commit()); phase.reset(); }

    const auto fleet = game.owner.actions->containing_fleet(1, unit);
    expect(ai::read_added_mark(unit, game.force(plan).last_target.at(unit)).owner == 1,
        "a ship spawned and listed in the same service already has its owner saved");
    expect(fleet && game.force(plan).units == Entities{unit} && game.force(plan).galactic_fleet == *fleet,
        "the launch of the same step takes the new unit into orbit, and its fleet is the TaskForce's");
    const auto done = game.global(plan, "Block"); const auto* launched = std::get_if<auth::Handle>(&done.data);
    expect(launched && game.owner.engine->block(launched->id) && game.owner.engine->block(launched->id)->finished
        && game.owner.engine->block(launched->id)->galactic_actor == *fleet, "the launch is done and names the fleet");
    expect(game.pool().contains(1, unit) && !game.assigned().contains(unit), "the new unit is free, and Add_Force does not change that");
    const auto held = [&] { return game.force(plan).units == Entities{unit} && game.force(plan).galactic_fleet == *fleet; };
    game.refresh(); expect(held() && !game.told(plan, "Unit_Destroyed"), "the next loss service knows the new unit");
    auto trace = game.trace();
    const auto world = must(game.session.save_checkpoint_state()); const auto hash = game.session.state_sha256();
    auto loaded = must(gc::GalacticSession::from_replay(game.session.record())); must(loaded.load_checkpoint_state(world));
    expect(loaded.state_sha256() == hash && loaded.snapshot()->current_type(unit), "the galaxy loads as it was saved");
    game.save_and_load(); expect(held(), "a save and load after the step keeps the unit and its fleet");

    game.call(plan, "Go", {ForcePlans::force_value(plan), game_object(20)});
    const auto going = game.global(plan, "Block"); const auto* order = std::get_if<auth::Handle>(&going.data);
    const auto* block = order ? game.owner.engine->block(order->id) : nullptr;
    expect(block && !block->finished && block->galactic_actor == *fleet, "the TaskForce sends the fleet of the new unit");
    trace += game.trace();
    for (unsigned tick = 0; tick < 900 && !game.owner.engine->block(order->id)->finished; ++tick) { game.refresh(); game.call(plan, "Wait", {}); }
    const auto at = game.owner.actions->assembly_location(1, unit);
    expect(game.owner.engine->block(order->id)->finished && at && at->planet == 20 && at->fleet == *fleet && !at->transit, "and the unit arrives with it");
    return trace + game.trace();
}
} // namespace

std::string add_force_contract(const eawr::sim::PartitionExecutor& executor) {
    return successive_fleet_losses(executor) + merged_fleet_case(executor) + added_objects_case(executor) + shared_ship_ends_case(executor) + added_force_orders_case(executor)
        + spawned_unit_case(executor, false) + spawned_unit_case(executor, true) + landed_fleet_cases(executor)
        + pending_launch_case(executor) + formed_fleet_case(executor);
}

std::string assembly_contract(const eawr::sim::PartitionExecutor& executor, unsigned scenario, bool sparse) {
    auto trace = assembly_case(executor, scenario, sparse);
    if (scenario == 5) for (unsigned removal = 1; removal <= 3; ++removal)
        trace += assembly_case(executor, scenario, sparse, removal);
    if (partial(scenario) || scenario == 18 || scenario == 27 || scenario == 29)
        expect(assembly_case(executor, scenario, sparse, 0, true) == trace, "WGA-485 the staging of ships does not depend on the planet queues");
    if (scenario == 10) for (bool sync : {false, true}) for (bool other : {false, true})
        if (sync || other) trace += assembly_case(executor, scenario, sparse, 0, false, StagingLoss::normal, sync, other);
    if (scenario == 28) for (bool queued : {false, true})
        for (auto loss : {StagingLoss::sole, StagingLoss::both, StagingLoss::listed, StagingLoss::replacement,
                StagingLoss::release, StagingLoss::release_all})
            trace += assembly_case(executor, scenario, sparse, 0, queued, loss);
    return trace;
}
