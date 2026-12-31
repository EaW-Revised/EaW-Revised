#include "galactic_support.hpp"
#include "raid_fixture.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/fleets.hpp"
#include "eawr/campaign/tactical_return.hpp"
#include "eawr/campaign/auto_resolve_outcome.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/raid.hpp"
#include "../../apps/viewer/src/galactic/raid_input.hpp"
#include <iostream>
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <utility>
#include <stdexcept>

namespace {
namespace gc = eawr::sim::galactic;
namespace cp = eawr::checkpoint;
namespace ui = eawr::viewer::galactic;
using galactic_test::expect;
template<class T> T take(eawr::core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
void check(eawr::core::Result<void> result) {
    if (!result) throw std::runtime_error(result.error().message);
}
void authored_policy() {
    namespace campaign = eawr::campaign;
    using Fixed = eawr::sim::math::Fixed;
    const auto f = [](int n) { return Fixed::from_integer(n).value(); };
    eawr::data::galactic::GalacticData data;
    data.constants = {{"Raid_Force_Required_Faction", "ModSide", {}},
        {"Raid_Force_Free_Object_Category_Mask", "ModHero", {}},
        {"Raid_Force_Limited_Object_Category_Mask", "ModGround | ModAir", {}},
        {"Raid_Force_Max_Heros", "4", f(4)}, {"Raid_Force_Max_Limited_Objects", "7", f(7)}};
    eawr::units::GalacticType troop; troop.name = "ModTroop"; troop.category_mask = {"modground"};
    eawr::units::GalacticType hero; hero.name = "ModLeader"; hero.category_mask = {"ModHero"}; hero.named_hero = true;
    eawr::units::GalacticTypeTable types; types.types = {troop, hero};
    const std::vector<campaign::FleetTypeBinding> bindings{{81, "ModTroop"}, {82, "ModLeader"}};
    const std::vector<campaign::RaidFactionBinding> factions{{41, "Other"}, {44, "modside"}};
    {
        eawr::data::galactic::GalacticData absent;
        // The loader publishes empty mask constants even when all five tags are absent.
        absent.constants = {{"Raid_Force_Free_Object_Category_Mask", "", {}},
            {"Raid_Force_Limited_Object_Category_Mask", "", {}}};
        expect(!take(campaign::build_raid_inputs(types, absent, bindings, factions)),
            "all five raid tags absent produce an empty RaidSetup without failure");
    }
    {
        // CGS-25: a blank required faction (the loader publishes it empty) admits any owner, and the other four tags still
        // build the policy. Blank masks with caps present never admit a raid, but the setup must not refuse them.
        eawr::data::galactic::GalacticData blank;
        blank.constants = {{"Raid_Force_Required_Faction", "", {}}, {"Raid_Force_Free_Object_Category_Mask", "", {}},
            {"Raid_Force_Limited_Object_Category_Mask", "", {}}, {"Raid_Force_Max_Heros", "1", f(1)},
            {"Raid_Force_Max_Limited_Objects", "1", f(1)}};
        const auto fotr_like = campaign::build_raid_inputs(types, blank, bindings, factions);
        expect(bool(fotr_like) && fotr_like.value() && fotr_like.value()->rules.required_faction == 0
            && fotr_like.value()->rules.max_heroes == 1 && fotr_like.value()->rules.max_limited == 1
            && fotr_like.value()->types[0].categories == 0,
            "a blank required faction with blank masks and authored caps builds a policy that admits any faction");
        blank.constants[2].text = "ModGround";
        const auto any_owner = campaign::build_raid_inputs(types, blank, bindings, factions);
        expect(bool(any_owner) && any_owner.value() && any_owner.value()->rules.required_faction == 0
            && any_owner.value()->types[0].categories == any_owner.value()->rules.limited_categories,
            "a blank required faction beside a limited mask admits any owner");
        auto no_heroes = blank;
        no_heroes.constants.erase(no_heroes.constants.begin() + 3); // an omitted cap keeps the code default of 0
        const auto heroless = campaign::build_raid_inputs(types, no_heroes, bindings, factions);
        expect(bool(heroless) && heroless.value() && heroless.value()->rules.max_heroes == 0
            && heroless.value()->rules.max_limited == 1 && heroless.value()->rules.required_faction == 0
            && heroless.value()->types[0].categories == heroless.value()->rules.limited_categories,
            "an omitted hero cap is 0 and keeps the other authored values");
        blank.constants.pop_back();
        const auto limitless = campaign::build_raid_inputs(types, blank, bindings, factions);
        expect(bool(limitless) && limitless.value() && limitless.value()->rules.max_limited == 0
            && limitless.value()->rules.max_heroes == 1 && limitless.value()->rules.required_faction == 0
            && limitless.value()->types[0].categories == limitless.value()->rules.limited_categories,
            "an omitted limited-object cap is 0 and keeps the other authored values");
    }
    {
        // The loader publishes a blank (or omitted) required faction and blank masks as empty constants; with no caps authored
        // that is the all-absent state: an empty RaidSetup, not an incomplete policy.
        eawr::data::galactic::GalacticData blank_without_caps;
        blank_without_caps.constants = {{"Raid_Force_Required_Faction", "", {}}, {"Raid_Force_Free_Object_Category_Mask", "", {}},
            {"Raid_Force_Limited_Object_Category_Mask", "", {}}};
        const auto none = campaign::build_raid_inputs(types, blank_without_caps, bindings, factions);
        expect(bool(none) && !none.value(), "blank faction and blank masks without caps produce an empty RaidSetup, not 'incomplete'");
        // A named faction with nothing else authored is a policy of its own: the omitted caps are 0.
        blank_without_caps.constants[0].text = "ModSide";
        const auto named = campaign::build_raid_inputs(types, blank_without_caps, bindings, factions);
        expect(bool(named) && named.value() && named.value()->rules.required_faction == 44
            && named.value()->rules.max_heroes == 0 && named.value()->rules.max_limited == 0
            && named.value()->types[0].categories == 0 && named.value()->types[1].categories == 0,
            "a named faction without caps gives its faction, zero caps and no categories");
    }
    {
        // CGS-25: the tag holds one name, compared whole with the faction table. A list or an unknown name matches nothing and
        // leaves no required faction, so every owner may raid; the load says so. A real faction with no player permits nobody.
        const auto noted = [](eawr::core::LoadNoteBuffer& buffer) {
            eawr::core::LoadNoteCollector collector; collector.merge(buffer); return collector.snapshot();
        };
        auto named = data;
        for (const auto name : {"ModSide", "Other", "Absent"}) {
            eawr::data::galactic::Faction faction; faction.name = name; named.factions.push_back(std::move(faction));
        }
        for (const auto text : {"ModSide | Other", "ModSide, Other", "ModSide Other", "Nobody"}) {
            named.constants[0].text = text;
            eawr::core::LoadNoteBuffer notes;
            const auto open = take(campaign::build_raid_inputs(types, named, bindings, factions, &notes));
            expect(open && open->rules.required_faction == 0 && open->rules.max_heroes == 4 && open->rules.max_limited == 7,
                "CGS-25 a faction text that is no single faction name leaves no required faction");
            if (open) for (const gc::FactionId owner : {41U, 44U}) {
                const std::array<gc::RaidForce, 1> force{{{owner, open->rules.limited_categories, false, true, false}}};
                expect(gc::raid_capable(force, open->rules), "CGS-25 without a required faction any owner may raid");
            }
            const auto rows = noted(notes);
            expect(rows.size() == 1 && rows.front().code == "EAWR-LOAD-1039" && rows.front().authored_value == text,
                "the unknown raid faction text is reported once");
        }
        named.constants[0].text = "MODSIDE";
        eawr::core::LoadNoteBuffer notes;
        const auto matched = take(campaign::build_raid_inputs(types, named, bindings, factions, &notes));
        expect(matched && matched->rules.required_faction == 44, "CGS-25 the single name matches without regard to case");
        named.constants[0].text = "absent";
        const auto closed = take(campaign::build_raid_inputs(types, named, bindings, factions, &notes));
        expect(closed && closed->rules.required_faction == 45, "CGS-25 a real faction without a player permits nobody");
        expect(noted(notes).empty(), "a known raid faction needs no note");
    }
    for (const auto& [text, expected] : std::array<std::pair<std::string_view, std::int32_t>, 4>{{
            {"-1.9", -1}, {"2.9", 2}, {"text", 0}, {"9999999999999999999", INT32_MAX}}}) {
        auto numeric = data; numeric.constants[3].text = text; numeric.constants[4].text = text;
        const auto parsed = take(campaign::build_raid_inputs(types, numeric, bindings, factions));
        expect(parsed && parsed->rules.max_heroes == static_cast<std::uint32_t>(expected)
            && parsed->rules.max_limited == static_cast<std::uint32_t>(expected), "LSA-36 caps retain signed atoi bits");
    }
    const auto built = take(campaign::build_raid_inputs(types, data, bindings, factions));
    expect(built && built->rules.required_faction == 44 && built->rules.max_heroes == 4 && built->rules.max_limited == 7,
        "raid faction and caps follow modified effective constants");
    expect(built && built->types[0].categories == built->rules.limited_categories
        && built->types[1].categories == built->rules.free_categories && built->types[1].hero,
        "arbitrary authored categories feed the shared predicate");
    for (const auto value : {"", " \t ", " | , "}) {
        data.constants[1].text = value;
        const auto empty_free = take(campaign::build_raid_inputs(types, data, bindings, factions));
        expect(empty_free && empty_free->types[0].categories == empty_free->rules.limited_categories
            && empty_free->types[1].categories == 0 && empty_free->types[1].hero
            && empty_free->rules.required_faction == 44 && empty_free->rules.max_heroes == 4,
            "CGS-15 empty free mask exempts nothing and retains independent faction and hero gates");
        data.constants[2].text = value;
        const auto empty_both = take(campaign::build_raid_inputs(types, data, bindings, factions));
        expect(empty_both && empty_both->types[0].categories == 0 && empty_both->types[1].categories == 0,
            "CGS-15 empty limited mask selects no objects");
        data.constants[2].text = "ModGround | ModAir";
    }
    data.constants.back().number = f(-1);
    const auto from_text = take(campaign::build_raid_inputs(types, data, bindings, factions));
    expect(from_text && from_text->rules.max_limited == 7,
        "LSA-36 raid caps parse authored integer text rather than the cached numeric projection");
}

void qualification_and_input() {
    const auto setup = raid_test::setup();
    auto seeded = setup; seeded.fleets.front().raid_destination = 2;
    expect(!gc::GalacticSession::create(seeded), "fresh campaign cannot seed a raid without an accepted command");
    const auto game = take(gc::GalacticSession::create(setup));
    const auto snapshot = game.snapshot();
    const auto& fleet = snapshot->fleets().front();
    expect(gc::fleet_raid_capable(fleet, *snapshot->movement(), 1, {}), "fleet-only raid capability flattens current transport payloads");
    expect(!gc::fleet_raid_capable(fleet, *snapshot->movement(), 2, {}), "fleet-only capability applies the authored required faction");
    auto empty = fleet; empty.members.clear();
    expect(!gc::fleet_raid_capable(empty, *snapshot->movement(), 1, {}), "fleet-only capability refuses an empty fleet");
    const auto qualifies = [&](auto movement, auto control, std::span<const gc::CensusObject> actors = {}, const gc::PlanetAccessState* access = nullptr) {
        return gc::qualifies_raid(fleet, 2, movement, control, actors, access);
    };
    expect(qualifies(*snapshot->movement(), *snapshot->control()), "authored faction/category and current payload qualify a raid");
    auto multiple = *snapshot->movement(); multiple.raid->rules.max_limited = 1;
    multiple.contents.front().children.push_back({23, 2});
    expect(qualifies(multiple, *snapshot->control()), "one transport counts once even with multiple living soldiers");
    auto movement = *snapshot->movement(); movement.raid->rules.max_limited = 0;
    expect(!qualifies(movement, *snapshot->control()), "limited cap refusal");
    movement = *snapshot->movement(); movement.raid->rules.required_faction = 2;
    expect(!qualifies(movement, *snapshot->control()), "required faction refusal");
    movement = *snapshot->movement(); movement.raid->types[1].stays_in_transport = true;
    expect(!qualifies(movement, *snapshot->control()), "transport-stay policy refusal");
    movement = *snapshot->movement(); movement.contents.front().children.clear();
    expect(!qualifies(movement, *snapshot->control()), "empty current transport refuses");
    auto control = *snapshot->control(); control.planets[1].surface_accessible = false;
    expect(!qualifies(*snapshot->movement(), control), "surface access refusal");
    control = *snapshot->control(); control.relations[1].allied = true;
    expect(!qualifies(*snapshot->movement(), control), "allied target refusal");
    gc::PlanetAccessState access{1, {{1, false, {}}, {2, true, {}}}};
    expect(!qualifies(*snapshot->movement(), *snapshot->control(), {}, &access), "story restriction refusal");
    std::vector<gc::CensusObject> actors{{20, 1, 1, 1, 10, false, false, 1}, {21, 2, 1, 1, 20, false, false, 2}};
    expect(qualifies(*snapshot->movement(), *snapshot->control(), actors), "live current transport payload qualifies");
    actors.back().current_type = 3;
    expect(!qualifies(*snapshot->movement(), *snapshot->control(), actors), "current payload overrides stale movement contents");
    const std::vector<ui::InputPlanet> planets{{1, {}, 1, true}, {2, {}, 2, true}};
    auto intent = ui::raid_destination_intent(*snapshot, 1, 10, 2, planets);
    ui::MapInput input;
    expect(intent && intent->kind == ui::DropKind::ability, "raid uses the typed ability drop adapter");
    const auto command = intent ? input.command(*intent, planets) : std::nullopt;
    expect(command && std::get<gc::MoveFleet>(*command).raid, "adapter emits a raid MoveFleet");
    if (intent) {
        std::get<gc::MoveFleet>(*intent->ability).raid = false;
        expect(!input.command(*intent, planets), "ordinary movement cannot masquerade as an ability");
    }
    expect(!ui::raid_destination_intent(*snapshot, 2, 10, 2, planets), "foreign source refuses preview");
}
void retained_raid_return_excludes_unrelated_forces() {
    namespace campaign = eawr::campaign;
    auto setup = raid_test::setup();
    setup.fleets.push_back({13, 1, 2, {{23, 3}}});
    setup.control->planets[1].landed.push_back({30, 1, 1});
    setup.movement->contents.push_back({30, {{31, 2}}});
    auto world = take(gc::GalacticSession::create(setup));
    const eawr::sim::InlineExecutor executor;
    check(world.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}, true}}));
    for (unsigned tick = 0; tick < 24; ++tick) static_cast<void>(take(world.step(executor)));
    expect(world.snapshot()->fleets().front().raid_destination == 2, "return fixture has an arrived raid");
    campaign::ConflictRecord conflict; conflict.id = 90; conflict.layer = campaign::BattleLayer::land;
    conflict.planet = 2; conflict.invader = 1; conflict.defender = 2; conflict.raid = true;
    conflict.forces = {{20, 1, 1, 10}};
    campaign::BattleResult result; result.conflict = 90; result.winner = 2;
    result.forces = {{20, campaign::ForceDisposition::retreated}};
    const auto plan = take(campaign::plan_tactical_return(conflict, result, *world.snapshot()));
    expect(plan.retreat_fleets == std::vector<gc::FleetId>{10}, "raid return excludes an unrelated friendly orbit fleet");
    campaign::AutoResolveRoster roster; roster.planet.id = 2;
    for (const auto& fleet : world.snapshot()->fleets()) if (fleet.owner == 1) {
        roster.fleets.push_back({fleet, {}, true, false}); roster.orbit_fleets.push_back(fleet.id);
    }
    roster.raid_entries = {20}; roster.invader_entries = {20};
    campaign::AutoResolveObject transport; transport.id = 20; transport.owner = 1;
    transport.original_type = transport.current_type = "ModTransport"; transport.kind = campaign::AutoResolveObjectKind::transport;
    roster.objects.push_back(transport);
    campaign::AutoResolveRoundOutcome outcome; outcome.winner = 2;
    campaign::AutoResolveOutcomeInputs inputs; inputs.planet_type = "ModPlanet"; inputs.raid_destination_entries = {20};
    const auto automatic = take(campaign::plan_auto_resolve_outcome(conflict, roster, outcome, inputs));
    expect(automatic.retreat_fleets == std::vector<gc::FleetId>{10}, "autoresolve raid return excludes unrelated orbit fleets");
    campaign::TacticalReturnState state;
    check(campaign::apply_tactical_return(world, conflict, plan, state, executor));
    const auto snapshot = world.snapshot();
    expect(snapshot->fleets().front().motion.transit && !snapshot->fleets().front().raid_destination,
        "raid survivors return through ordinary movement and clear the raid target");
    const auto unrelated = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [](const auto& f) { return f.id == 13; });
    expect(unrelated != snapshot->fleets().end() && unrelated->orbit == 2 && !unrelated->motion.transit,
        "unrelated orbit fleet remains parked");
    expect(snapshot->control()->planets[1].landed == std::vector<gc::SurfaceForce>{{30, 1, 1}},
        "raid return does not gather unrelated friendly surface transports");
}

// #7295: a raid fleet that still aims at the planet from elsewhere (in transit, or parked at an intermediate planet after its
// raid was refused there) does not hold the ordinary orbit fleets of a lost raid back (WAR-57).
void remote_raid_target_does_not_hold_the_orbit_fleets() {
    namespace campaign = eawr::campaign;
    const auto one = eawr::sim::math::Fixed::from_integer(1).value();
    const eawr::sim::InlineExecutor executor;
    for (const bool parked : {false, true}) {
        const std::string name = parked ? "parked raid fleet: " : "raid fleet in transit: ";
        auto setup = raid_test::setup();
        setup.fleets.push_back({13, 1, 2, {{23, 3}}});
        if (parked) {
            // The raid goes 1 -> 4 -> 2, and planet 4 is the player's own.
            const auto six = eawr::sim::math::Fixed::from_integer(6).value();
            setup.planets.push_back({4, {six, six, {}}, 1});
            setup.routes = {{3, 1, 4, one}, {5, 4, 2, one}};
            setup.control->routes = {{3, one}, {5, one}};
            for (const auto& player : setup.players) setup.movement->access.push_back({player.player_id, 4, true, false});
            std::sort(setup.movement->access.begin(), setup.movement->access.end(),
                [](const auto& left, const auto& right) { return std::pair(left.player, left.planet) < std::pair(right.player, right.planet); });
            setup.movement->planets.push_back({4, one, false});
            auto planet = setup.control->planets.front(); planet.planet = 4; planet.type = 104;
            setup.control->planets.push_back(planet);
        }
        auto game = take(campaign::GameSession::create(setup));
        gc::GalacticSession* owner{};
        check(game.configure_native_replay_owners([&](auto& galaxy) {
            owner = &galaxy;
            return eawr::core::Result<void>::success();
        }));
        auto& world = *owner;
        if (parked) expect(take(world.admit_native_fleet(1, gc::MoveFleet{10, {1, 4, 2}, {}, true})).admitted, name + "first hop is accepted");
        else check(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}, true}}));
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < (parked ? 48U : 1U); ++tick)
            hashes.push_back(take(game.step(executor)).state_hash.get());
        const auto snapshot = world.snapshot();
        const auto find = [](const gc::GalacticSnapshot& from, gc::FleetId id) {
            const auto at = std::find_if(from.fleets().begin(), from.fleets().end(), [&](const auto& fleet) { return fleet.id == id; });
            if (at == from.fleets().end()) throw std::runtime_error("missing raid fixture fleet");
            return *at;
        };
        const auto remote = find(*snapshot, 10);
        expect(remote.raid_destination == 2 && (parked ? remote.orbit == 4 && !remote.motion.transit : remote.motion.transit.has_value()),
            name + "the fixture's other raid keeps its target away from the planet");
        // The losing raid's own fleet is already gone, so no fleet in this orbit retains a raid target.
        campaign::ConflictRecord conflict; conflict.id = 90; conflict.layer = campaign::BattleLayer::land;
        conflict.planet = 2; conflict.invader = 1; conflict.defender = 2; conflict.raid = true;
        campaign::BattleResult result; result.conflict = 90; result.winner = 2;
        const auto plan = take(campaign::plan_tactical_return(conflict, result, *snapshot));
        expect(plan.retreat_fleets == std::vector<gc::FleetId>{13}, name + "the ordinary orbit fleet retreats");
        // The parked first hop is a native effect, so replay the full journal as well as seat commands.
        const auto replay = take(gc::parse_replay(take(gc::write_replay(game.record()))));
        const auto ids = cp::game_identities(setup);
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        const auto check_return = [&](const campaign::GameSession& session, const std::string& context) {
            const auto snap = session.galaxy().snapshot();
            expect(find(*snap, 10) == remote, context + "preserves the remote raid and its target");
            const auto again = take(campaign::plan_tactical_return(conflict, result, *snap));
            expect(again.retreat_fleets == std::vector<gc::FleetId>{13}, context + "only the ordinary orbit fleet retreats");
        };
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter pool(workers);
            const auto context = name + std::to_string(workers) + " workers: ";
            const auto restored = take(cp::load_game_checkpoint(saved, ids, {}, pool));
            expect(restored.session.state_sha256() == hashes.back(), context + "checkpoint preserves the game hash");
            check_return(restored.session, context + "checkpoint: ");
            auto replayed = take(campaign::GameSession::from_replay(replay));
            for (const auto& hash : hashes)
                expect(take(replayed.step(pool)).state_hash.get() == hash, context + "replay matches each tick");
            check_return(replayed, context + "replay: ");
        }
        campaign::TacticalReturnState state;
        check(campaign::apply_tactical_return(world, conflict, plan, state, executor));
        const auto after = world.snapshot();
        expect(find(*after, 13).motion.transit.has_value(), name + "the ordinary orbit fleet leaves");
        expect(find(*after, 10) == remote, name + "the other raid fleet keeps its place and target");
    }
}

void invalidated_arrival_uses_ordinary_conflict() {
    const eawr::sim::InlineExecutor executor;
    auto setup = raid_test::setup();
    setup.seat_control.emplace();
    setup.seat_control->teams = {{1, {1}, false}, {2, {2}, false}};
    setup.seat_control->controllers = {{1, gc::FactionControl::human, gc::FactionControl::ai, {}, {}},
        {2, gc::FactionControl::human, gc::FactionControl::ai, {}, {}},
        {3, gc::FactionControl::ai, gc::FactionControl::ai, {}, {}}};
    auto world = take(gc::GalacticSession::create(setup));
    check(world.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}, true}}));
    static_cast<void>(take(world.step(executor)));
    expect(world.snapshot()->fleets().front().raid_destination == 2,
        "arrival refusal fixture accepted the raid before transit");
    // A departed owner's seat can leave before the landing admission. The
    // moving fleet remains live, but that admission now refuses inactive_seat.
    check(world.submit({{1, {1}, 2}, gc::SeatLeave{}}));
    bool conflict{};
    for (unsigned tick = 1; tick < 24; ++tick) {
        static_cast<void>(take(world.step(executor)));
        for (const auto& event : world.snapshot()->events())
            if (event.kind == gc::GalacticEventKind::movement_conflict && event.subject == 10) conflict = true;
    }
    const auto& fleet = world.snapshot()->fleets().front();
    expect(!world.seats().front().active, "arrival refusal fixture committed the seat departure");
    expect(fleet.orbit == 2 && !fleet.motion.transit && !fleet.raid_destination,
        "refused arrival clears the retained raid and completes ordinary arrival");
    expect(conflict && !world.pending_native_invasion(),
        "refused raid arrival admits the ordinary hostile orbital conflict");
}

// #14112: a called off raid ends like one whose landing is refused: its fleet stays in orbit, whole and without its target.
void called_off_raid_stays_in_orbit() {
    namespace campaign = eawr::campaign;
    auto setup = raid_test::setup();
    setup.auto_resolve_selection.solver = gc::AutoResolveSolverId::modern;
    const eawr::sim::InlineExecutor executor;
    auto game = take(campaign::GameSession::create(setup));
    campaign::GameSession::ConflictLayerServices land; land.tactical_refusal = "land tactical provider is unavailable";
    land.native_admission = [&setup](const gc::GalacticSnapshot&, const gc::GalacticSession::NativeInvasion& invasion, eawr::sim::EntityId id) {
        campaign::RecordedAdmission out; auto& record = out.conflict;
        record.id = id; record.layer = campaign::BattleLayer::land; record.planet = invasion.planet; record.raid = true;
        record.invader = invasion.invader; record.defender = invasion.defender;
        record.tactical.first_free_entity_id = id + 1; record.tactical.content_identity = setup.content_identity;
        for (const auto& member : invasion.transports) record.forces.push_back({member.id, member.type, invasion.invader, invasion.fleet});
        out.arbitration.land_prompt = true;
        return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success(std::move(out));
    };
    check(game.install_conflict_layer(campaign::BattleLayer::land, std::move(land)));
    const auto members = game.galaxy().snapshot()->fleets().front().members;
    const auto owner = game.galaxy().snapshot()->planets()[1].owner;
    check(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}, true}}));
    std::optional<campaign::PendingConflictView> view;
    for (int tick = 0; tick < 40 && !(view && view->choice_ready); ++tick) {
        take(game.step(executor)); view = game.pending_conflict_view(gc::SeatId{1});
    }
    expect(view && view->choice_ready && view->land.call_off && game.galaxy().pending_native_invasion(), "a raid waits for its choice");
    if (!view) return;
    check(game.submit({{game.completed_tick(), {1}, 2}, gc::PendingBattleRetreat{view->conflict.id}}));
    take(game.step(executor));
    const auto& fleet = game.galaxy().snapshot()->fleets().front();
    expect(!game.pending_conflict() && !game.galaxy().pending_native_invasion() && fleet.id == 10 && fleet.orbit == 2
            && !fleet.raid_destination && !fleet.motion.transit && fleet.members == members
            && game.galaxy().snapshot()->planets()[1].owner == owner,
        "the called off raid keeps its fleet in orbit with every company, and the planet its owner");
}

void retained_state_and_reconstruction() {
    const auto setup = raid_test::setup();
    const auto ids = cp::game_identities(setup);
    const eawr::sim::InlineExecutor executor;
    auto game = take(eawr::campaign::GameSession::create(setup));
    check(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}, true}}));
    std::vector<std::string> hashes;
    for (int tick = 0; tick < 24; ++tick) {
        hashes.push_back(take(game.step(executor)).state_hash.get());
        const auto snap = game.galaxy().snapshot();
        expect(snap->fleets().front().raid_destination == 2, "raid target retained during transit and after arrival");
        expect(std::none_of(snap->events().begin(), snap->events().end(), [](const auto& e) {
            return e.kind == gc::GalacticEventKind::movement_conflict;
        }), "raid never admits the hostile orbital fleet");
        if (tick == 0 || tick == 8 || tick == 23) {
            const auto saved = take(cp::save_game_checkpoint(game, ids));
            auto restored = take(cp::load_game_checkpoint(saved, ids, {}, executor));
            expect(restored.session.galaxy().snapshot()->fleets().front().raid_destination == 2, "checkpoint retains optional raid destination");
            expect(restored.session.state_sha256() == game.state_sha256(), "raid save/load preserves whole-game digest");
            expect(take(cp::save_game_checkpoint(restored.session, ids)) == saved, "raid save/load bytes are canonical");
        }
    }
    const auto* invasion = game.galaxy().pending_native_invasion();
    expect(invasion && invasion->fleet == 10 && invasion->planet == 2 && invasion->transports == std::vector<gc::FleetMember>{{20, 1}},
        "raid arrival retains the explicit current transport identity");
    const auto replay = game.galaxy().record();
    const auto bytes = take(gc::write_replay(replay));
    auto replayed = take(eawr::campaign::GameSession::create(take(gc::parse_replay(bytes)).setup));
    for (const auto& order : replay.commands) check(replayed.submit(order));
    for (std::size_t tick = 0; tick < hashes.size(); ++tick)
        expect(take(replayed.step(executor)).state_hash.get() == hashes[tick], "recorded raid reproduces per-tick state");
    check(game.submit({{game.completed_tick(), {1}, 2}, gc::MoveFleet{10, {2, 1}, {}}}));
    static_cast<void>(take(game.step(executor)));
    expect(!game.galaxy().snapshot()->fleets().front().raid_destination, "accepted ordinary move clears retained raid target");
    auto refused_setup = setup; refused_setup.movement->raid->rules.max_limited = 0;
    auto refused = take(gc::GalacticSession::create(refused_setup));
    check(refused.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}, true}}));
    static_cast<void>(take(refused.step(executor)));
    expect(!refused.snapshot()->fleets().front().raid_destination && !refused.snapshot()->fleets().front().motion.transit,
        "refused raid leaves location and raid state unchanged");
    const auto told = [&](gc::GalacticEventKind kind) {
        const auto events = refused.snapshot()->events();
        return std::count_if(events.begin(), events.end(), [&](const auto& e) {
            return e.kind == kind && e.subject == 10 && e.producer == eawr::sim::SeatId{1} && e.sequence == 1
                && e.reason == gc::GalacticRejectReason::movement_blocked;
        });
    };
    expect(told(gc::GalacticEventKind::command_rejected) == 1 && told(gc::GalacticEventKind::movement_canceled) == 1,
        "a refused raid tells its seat once that the order was rejected and once that the move was cancelled");
    const auto events = refused.snapshot()->events();
    expect(std::none_of(events.begin(), events.end(), [](const auto& e) {
        return e.kind == gc::GalacticEventKind::command_executed || e.kind == gc::GalacticEventKind::movement_begin;
    }), "a refused raid is never reported as carried out");
}
}
int main() {
    try { authored_policy(); qualification_and_input(); retained_state_and_reconstruction(); retained_raid_return_excludes_unrelated_forces();
        remote_raid_target_does_not_hold_the_orbit_fleets(); invalidated_arrival_uses_ordinary_conflict(); called_off_raid_stays_in_orbit(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::checker.finish();
}
