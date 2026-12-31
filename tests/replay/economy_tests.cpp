// #530: skirmish purchasing (docs/behaviour/space-purchasing.md). Synthetic two-player sessions
// check income (PU-02 to PU-04), the build queues (PU-10 to PU-18), the reinforcement pool and
// hyperspace arrival (PU-21, PU-30 to PU-39) and the PC cases; one command script must give the
// same hashes at 1, 2, 4 and 8 workers, with scrambled storage and through a written-and-parsed
// replay. A session without economy rules rejects every economy command and hashes as before.

#include "../support/check.hpp"
#include "economy_support.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/economy.hpp"
#include "eawr/sim/tactical/fighters.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <algorithm>
#include <cmath>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <limits>

namespace economy_test_support {


eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAIL: ");
}

[[nodiscard]] Fixed units(const std::int64_t value) { return Fixed::from_raw(value * one); }
[[nodiscard]] math::Vec3 at(const std::int64_t x, const std::int64_t y, const std::int64_t z) {
    return {units(x), units(y), units(z)};
}
[[nodiscard]] double real(const Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(one); }


[[nodiscard]] tactical::TacticalSetup setup() {
    tactical::TacticalSetup result;
    result.seed = 530;
    result.players = {{human, 0, rebel, tactical::player_flag_commandable}, {ai, 1, empire, tactical::player_flag_commandable}};
    result.units = {{human_station, station_type, human, at(-3000, 0), math::identity_quat(), {}},
        {ai_station, station_type, ai, at(3000, 0), math::identity_quat(), {}}};
    return result;
}

[[nodiscard]] tactical::EconomyRules rules(const std::int64_t credits, const std::uint32_t human_cap) {
    tactical::EconomyRules result;
    result.players = {{human, units(credits), human_cap, false, Fixed{}}, {ai, units(credits), 20, true, units(180)}};
    const std::vector<tactical::BuildOption> options{
        {ship_type, tactical::BuildKind::unit, tactical::BuildQueue::units, units(500), 450, 450, 2, true},
        {squadron_type, tactical::BuildKind::unit, tactical::BuildQueue::units, units(550), 510, 510, 1, true},
        {upgrade_type, tactical::BuildKind::upgrade, tactical::BuildQueue::units, Fixed{}, 0, 0, 0, false}};
    for (const auto faction : {rebel, empire}) {
        tactical::StationMenu menu;
        menu.station = station_type;
        menu.faction = faction;
        menu.options = options;
        result.menus.push_back(std::move(menu));
    }
    // 30 per 10 s and a 20 bonus (PU-02, PU-04): 1/10 and 1/15 of a credit per frame.
    result.income = {{station_type, Fixed::from_raw((one + 5) / 10), {{Fixed::from_raw((one + 7) / 15), tactical::always_on}}}};
    result.prevention = {{station_type, units(2000)}};
    // PL-02, LZ-01: the corvette-like ship sinks 90 below the plane (Nebulon-B: -90); the station and
    // the craft have placement boxes that block the arrival search (a craft's is 40 wide).
    const auto box = [](const std::int64_t half) {
        return tactical::PlacementBox{units(-half), units(-half), units(half), units(half)};
    };
    result.footprints = {{ship_type, box(60), units(-90)}, {station_type, box(100), Fixed{}}, {craft_type, box(20), units(40)}};
    result.bounds = std::array<Fixed, 4>{units(-6500), units(-6500), units(6500), units(6500)};
    result.vulnerability = units(-3);
    result.vulnerability_frames = 150;
    result.collision_distance = units(200); // WR-25: synthetic counterpart of the authored constant
    return result;
}

[[nodiscard]] tactical::MotionTable motion() {
    tactical::MotionTable table;
    tactical::CraftProfile craft;
    craft.type_id = craft_type;
    craft.max_speed = Fixed::from_raw(one * 54 / 10);
    craft.min_speed = Fixed::from_raw(one * 18 / 10);
    craft.rate_of_turn = units(6);
    craft.lift = units(6);
    craft.thrust = Fixed::from_raw(one / 5);
    craft.roll_rate = units(6);
    craft.bank_angle = units(70);
    craft.strafe_distance = units(200);
    craft.layer_z = units(40);
    table.squadrons.craft = {craft};
    table.squadrons.squadrons = {{squadron_type, {craft_type, craft_type, craft_type}, {at(0, 0), at(-20, 20), at(-20, -20)},
        units(1000), units(200), units(300), units(20)}};
    return table;
}

[[nodiscard]] tactical::PlayerCommand buy(const std::uint64_t tick, const tactical::PlayerId player, const std::uint64_t sequence,
    const sim::EntityId station, const tactical::TypeId type) {
    return {{tick, player, sequence}, {station}, tactical::BuyPayload{type}};
}

[[nodiscard]] tactical::PlayerCommand cancel(const std::uint64_t tick, const tactical::PlayerId player,
    const std::uint64_t sequence, const std::uint32_t index) {
    return {{tick, player, sequence}, {}, tactical::CancelPayload{0, index}};
}

[[nodiscard]] tactical::PlayerCommand reinforce(const std::uint64_t tick, const tactical::PlayerId player,
    const std::uint64_t sequence, const tactical::TypeId type, const math::Vec3 point) {
    return {{tick, player, sequence}, {}, tactical::ReinforcePayload{type, point}};
}

// Each station sees the whole map, so a unit is visible to the enemy unless hidden (PU-37).
const std::vector<tactical::SensorProfile> sensors{{station_type, units(20000)}};

[[nodiscard]] std::optional<tactical::TacticalSession> session(
    const tactical::EconomyRules& economy, const tactical::MotionTable& table) {
    auto created = tactical::TacticalSession::create(setup(), sensors, {}, table, std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(created), "the economy session is created");
    if (!created) return std::nullopt;
    return std::move(created).value();
}

[[nodiscard]] const tactical::PlayerEconomy* ledger(const tactical::TacticalSession& world, const tactical::PlayerId player) {
    for (const auto& entry : world.ledgers()) {
        if (entry.player == player) return &entry;
    }
    return nullptr;
}

// Steps until `tick` has completed; returns the events of every step.
std::vector<tactical::Event> step_to(tactical::TacticalSession& world, const std::uint64_t tick) {
    const eawr::sim::InlineExecutor executor;
    std::vector<tactical::Event> events;
    while (world.completed_tick() < tick) {
        auto stepped = world.step(executor);
        expect(static_cast<bool>(stepped), "an economy step succeeds");
        if (!stepped) break;
        const auto produced = stepped.value().snapshot->events();
        events.insert(events.end(), produced.begin(), produced.end());
    }
    return events;
}

[[nodiscard]] const tactical::TacticalInstance* instance(const tactical::TacticalSnapshot& snapshot, const sim::EntityId id) {
    for (const auto& entry : snapshot.instances()) {
        if (entry.entity_id == id) return &entry;
    }
    return nullptr;
}
void test_determinism() {
    tactical::TacticalReplay replay;
    replay.setup = setup();
    replay.final_tick_count = 1200;
    replay.commands = {buy(0, human, 0, human_station, squadron_type), buy(0, ai, 0, ai_station, ship_type),
        buy(5, human, 1, human_station, ship_type), cancel(40, human, 2, 1), buy(41, ai, 1, ai_station, squadron_type),
        reinforce(520, human, 3, squadron_type, at(-2500, 1500)), reinforce(520, ai, 2, ship_type, at(2500, -1500)),
        reinforce(1000, ai, 3, squadron_type, at(2500, 1500)),
        {{1001, ai, 4}, {}, tactical::CreditGrantPayload{units(6000)}}};
    const auto run = [&](const tactical::TacticalReplay& input, const eawr::sim::PartitionExecutor& executor, const bool scramble) {
        std::vector<std::string> rows;
        auto content = rules();
        content.vulnerability_frames = 180; // WR-41: replay retains the modifier beyond movement release
        // Exercise deployment together with the partitioned combat world and shared fog rows.
        // Event-only weapons keep the roster alive while proving new ships enter target scans.
        tactical::WeaponProfile weapon;
        weapon.range = units(20000);
        weapon.min_recharge_hundredths = 100;
        weapon.max_recharge_hundredths = 100;
        weapon.cone_width = units(360);
        weapon.cone_height = units(360);
        weapon.opportunity_when_idle = true;
        weapon.opportunity_when_targeting = true;
        tactical::CombatProfile ship;
        ship.type_id = ship_type;
        ship.max_attack_distance = units(20000);
        ship.weapons = {weapon};
        tactical::CombatProfile station;
        station.type_id = station_type;
        station.weapons = {weapon};
        tactical::CombatProfile craft = ship;
        craft.type_id = craft_type;
        const tactical::CombatTable combat{{ship, station, craft}, {}};
        tactical::DurabilityTable health;
        health.profiles = {{ship_type, units(1000), std::nullopt, false, {}},
            {station_type, units(1000), std::nullopt, false, {}},
            {craft_type, units(1000), std::nullopt, false, {}}};
        const tactical::FogRules fog{units(-6500), units(6500), units(100), 130, 130, 16, 21};
        auto created = tactical::TacticalSession::from_replay(input, sensors, health, arrival_lane_motion(), fog,
            combat, {}, {}, content);
        expect(static_cast<bool>(created), "the replay session is created");
        if (!created) return rows;
        auto world = std::move(created).value();
        bool deployed_shooter = false;
        bool deployed_target = false;
        while (world.completed_tick() < input.final_tick_count) {
            if (scramble) world.scramble_storage_for_testing();
            auto stepped = world.step(executor);
            expect(static_cast<bool>(stepped), "a replay step succeeds");
            if (!stepped) break;
            for (const auto& event : stepped.value().snapshot->combat_events()) {
                if (event.kind != tactical::CombatEventKind::weapon_fired) continue;
                deployed_shooter = deployed_shooter || event.shooter > ai_station;
                deployed_target = deployed_target || event.target > ai_station;
                const auto* shooter = instance(*stepped.value().snapshot, event.shooter);
                expect(shooter != nullptr && !shooter->arrival, "PU-39: arriving units hold their fire");
                const auto* target = instance(*stepped.value().snapshot, event.target);
                expect(target != nullptr && (!target->arrival || *target->arrival >= tactical::arrival_visible_frame),
                    "PU-37: hidden arrivals stay out of enemy target scans");
            }
            rows.push_back(stepped.value().state_sha256 + ',' + stepped.value().snapshot->sha256());
        }
        expect(deployed_shooter && deployed_target, "deployed units enter combat as shooters and targets");
        return rows;
    };
    const eawr::sim::InlineExecutor inline_executor;
    const auto reference = run(replay, inline_executor, false);
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(run(replay, executor, false) == reference, std::to_string(workers) + " workers match");
    }
    const eawr::platform::ThreadWorkerAdapter four(4);
    expect(run(replay, four, true) == reference, "scrambled storage matches");
    bool round_trip = false;
    bool replays = false;
    if (const auto written = tactical::write_replay(replay)) {
        const auto parsed = tactical::parse_replay(written.value());
        round_trip = parsed && parsed.value() == replay;
        replays = parsed && run(parsed.value(), inline_executor, false) == reference;
    }
    expect(round_trip, "the buy, cancel and reinforce payloads round-trip");
    expect(replays, "a written-and-parsed replay matches");

    // Without economy rules every economy command is refused and nothing else changes.
    auto blind = tactical::TacticalSession::create(setup(), {}, {}, motion());
    expect(static_cast<bool>(blind), "a session without economy rules is created");
    if (!blind) return;
    auto world = std::move(blind).value();
    expect(world.ledgers().empty() && world.snapshot()->economy().empty(), "no economy, no ledgers");
    expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, ship_type))), "a buy without an economy");
    const auto events = step_to(world, 1);
    expect(!events.empty() && events.back().reason == tactical::RejectReason::no_economy, "refused: no economy");
}

void test_rotated_reinforcement() {
    auto content = rules();
    for (auto& menu : content.menus) for (auto& option : menu.options)
        option.build_frames = option.ai_build_frames = 1;
    const auto table = arrival_lane_motion();
    auto command = reinforce(3, human, 1, ship_type, at(-2850, 0));
    std::get<tactical::ReinforcePayload>(command.payload).facing_yaw = units(180);
    const tactical::TacticalReplay replay{setup(), 160, {buy(0, human, 0, human_station, ship_type), command}};
    const auto written = tactical::write_replay(replay);
    expect(static_cast<bool>(written), "WR-X01: explicit-facing replay writes");
    if (!written) return;
    const auto parsed = tactical::parse_replay(written.value());
    expect(parsed && parsed.value() == replay, "WR-X01: explicit yaw and position round-trip through opcode 26");
    if (!parsed) return;
    for (const auto yaw : {units(0), units(90), Fixed::from_raw(359 * one + one / 2)}) {
        auto varied = replay;
        auto& payload = std::get<tactical::ReinforcePayload>(varied.commands.back().payload);
        payload.facing_yaw = yaw;
        payload.pool_token = 7;
        const auto bytes = tactical::write_replay(varied);
        expect(static_cast<bool>(bytes), "WR-X01: rotated reserved command writes");
        if (bytes) {
            const auto restored = tactical::parse_replay(bytes.value());
            expect(restored && restored.value() == varied, "WR-X01: zero/fractional yaw and reserved pool token survive serialization");
        }
    }
    for (const auto yaw : {units(-1), units(360)}) {
        auto invalid = replay;
        std::get<tactical::ReinforcePayload>(invalid.commands.back().payload).facing_yaw = yaw;
        expect(!tactical::write_replay(invalid), "WR-X01: noncanonical facing is rejected at the command boundary");
    }
    std::vector<std::string> expected;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::from_replay(parsed.value(), sensors, {}, table, std::nullopt,
            {}, {}, {}, content);
        expect(static_cast<bool>(created), "WR-X01: recorded facing creates a session");
        if (!created) return;
        auto world = std::move(created).value();
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> trace;
        while (world.completed_tick() < replay.final_tick_count) {
            if (workers != 1) world.scramble_storage_for_testing();
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "WR-X01: rotated reinforcement replay steps");
            if (!step) return;
            trace.push_back(step.value().state_sha256 + ',' + step.value().snapshot->sha256());
            if (world.completed_tick() == 4) {
                expect(ledger(world, human)->pool.empty() && world.arrivals().size() == 1,
                    "WR-X01: authoritative lane query accepts reversed facing past the same blocker");
                if (!world.arrivals().empty()) {
                    const auto& arrival = world.arrivals().begin()->second;
                    expect(arrival.direction.x.raw() < -one + 10 && std::abs(arrival.direction.y.raw()) < 10,
                        "WR-X01: arrival lane flies along the command's facing");
                }
            }
        }
        if (expected.empty()) expected = trace;
        expect(trace == expected, "WR-X01: recorded facing hashes agree for 1/2/4/8 workers and scrambled storage");
    }
}

void test_reserved_reinforcement() {
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto content = rules();
        for (auto& menu : content.menus) for (auto& option : menu.options)
            option.build_frames = option.ai_build_frames = 1;
        auto world = session(content);
        if (!world) return;
        expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, ship_type))), "SAE-11: first purchase submitted");
        expect(static_cast<bool>(world->submit(buy(0, human, 1, human_station, ship_type))), "SAE-11: second same-type purchase submitted");
        step_to(*world, 3);
        const auto tokens = ledger(*world, human)->pool_tokens;
        expect(tokens.size() == 2 && tokens[0] != tokens[1], "SAE-11: identical types get distinct pool identities");
        if (tokens.size() != 2) return;
        const math::Vec3 point = at(-2000, 1000);
        tactical::PlayerCommand reserved{{3, human, 2}, {}, tactical::ReinforcePayload{ship_type, point, tokens[1]}};
        tactical::PlayerCommand duplicate = reserved;
        duplicate.key.sequence = 3;
        tactical::TacticalReplay replay;
        replay.setup = setup();
        replay.final_tick_count = 4;
        replay.commands = {reserved, duplicate};
        const auto written = tactical::write_replay(replay);
        expect(static_cast<bool>(written), "SAE-11: purchase-token replay writes");
        if (written) {
            const auto parsed = tactical::parse_replay(written.value());
            expect(parsed && parsed.value() == replay, "SAE-11: purchase-token command round-trips through opcode 19");
        }
        expect(static_cast<bool>(world->submit(reserved)) && static_cast<bool>(world->submit(duplicate)),
            "SAE-11: duplicate reserved requests enter ordinary admission");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto stepped = world->step(executor);
        expect(static_cast<bool>(stepped), "SAE-11: authoritative reserved admission succeeds");
        if (!stepped) return;
        const auto events = stepped.value().snapshot->events();
        expect(events.size() == 2 && events[0].kind == tactical::EventKind::order_accepted
            && events[1].reason == tactical::RejectReason::not_in_pool,
            "SAE-11: only one duplicate is admitted; missing identity never falls back to type");
        expect(ledger(*world, human)->pool_tokens == std::vector<std::uint64_t>{tokens[0]},
            "SAE-11: non-front reservation consumed and the other identical purchase survives");
        const auto admitted = events.empty() ? eawr::sim::invalid_entity_id : events[0].unit;
        const auto purchase_token = [&]() {
            for (const auto& unit : world->units()) if (unit.entity_id == admitted) return unit.purchase_token;
            return std::uint64_t{};
        };
        expect(purchase_token() == tokens[1], "SAE-11: primary arrival carries its admitted reservation through ECS commit");
        std::vector<std::string> trace{stepped.value().state_sha256, stepped.value().snapshot->sha256()};
        while (world->completed_tick() < 160) {
            const auto flight = world->step(executor);
            expect(static_cast<bool>(flight), "SAE-11: admitted unit advances through its flyout");
            if (!flight) break;
        }
        expect(purchase_token() == tokens[1], "SAE-11: purchase identity survives after flyout removal and later ECS updates");
        trace.push_back(world->state_sha256());
        if (workers == 1) baseline = trace;
        else expect(trace == baseline, "SAE-11: admission and canonical state match at 1/2/4/8 workers");
    }
}

// Failed births must not publish a partial company, its craft/minds, an arrival,
// a consumed pool token or the advanced allocator. Retrying the same tick exercises
// destruction of the craft/mind journals after some members have been staged.
void test_company_birth_transaction() {
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto start = setup();
        start.first_free_entity_id = std::numeric_limits<sim::EntityId>::max() - 1;
        auto content = rules();
        for (auto& menu : content.menus) for (auto& option : menu.options)
            option.build_frames = option.ai_build_frames = 1;
        auto made = tactical::TacticalSession::create(start, sensors, {}, motion(), std::nullopt, {}, {}, {}, content);
        expect(static_cast<bool>(made), "company transaction fixture creates");
        if (!made) return;
        auto world = std::move(made).value();
        expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, squadron_type))),
            "company transaction purchase submits");
        step_to(world, 3);
        expect(ledger(world, human)->pool == std::vector<tactical::TypeId>{squadron_type},
            "company transaction starts with one pooled company");
        expect(static_cast<bool>(world.submit(reinforce(3, human, 1, squadron_type, at(-2000, 1000)))),
            "company transaction deployment submits");
        const auto before = world.canonical_state_bytes();
        const auto checkpoint = world.save_checkpoint_state();
        const auto published = world.snapshot();
        eawr::platform::ThreadWorkerAdapter executor(workers);
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            const auto failed = world.step(executor);
            expect(!failed && failed.error().code == tactical::diagnostic_codes::resource_limit,
                "company transaction exhausts IDs after staging craft");
            const auto after = world.save_checkpoint_state();
            expect(world.completed_tick() == 3 && world.snapshot() == published
                && world.canonical_state_bytes() == before && checkpoint && after && checkpoint.value() == after.value(),
                "failed company creation preserves committed state, checkpoint and snapshot on retry");
            expect(world.arrivals().empty() && ledger(world, human)->pool == std::vector<tactical::TypeId>{squadron_type}
                && world.next_entity_id() == *start.first_free_entity_id,
                "failed company creation preserves pool, arrivals and allocator");
        }
    }
}

void test_campaign_reserve_publication() {
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto start = setup();
        start.first_free_entity_id = 601; // shared allocator follows every initial reserve
        start.campaign.emplace();
        start.campaign->reserves = {{500, ship_type, human, true, squadron_type, {}},
            {501, ship_type, human, false, ship_type, {}}, {600, ship_type, ai, false, 0, {}}};
        auto content = rules(); content.campaign = true;
        for (auto& player : content.players) player.credit_cap = units(6000);
        start.campaign->players = content.players;
        content.campaign_population = {{ship_type, 2}, {squadron_type, 1}};
        auto created = tactical::TacticalSession::create(start, sensors, {}, motion(), std::nullopt, {}, {}, {}, content);
        expect(static_cast<bool>(created), "WGM-48: campaign publication fixture is valid");
        if (!created) return;
        auto world = std::move(created).value();
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> trace;
        for (unsigned step = 0; step < 3; ++step) {
            const auto snapshot = world.snapshot();
            const auto rows = snapshot->economy();
            const auto local = std::find_if(rows.begin(), rows.end(), [](const auto& row) { return row.player == human; });
            const auto enemy = std::find_if(rows.begin(), rows.end(), [](const auto& row) { return row.player == ai; });
            expect(local != rows.end() && local->reserves == std::vector<tactical::ReserveView>{
                {500, ship_type, 1, true}, {501, ship_type, 2, false}},
                "WGT-19/28/WR-09: equal current types retain independent original populations and restrictions");
            expect(enemy != rows.end() && enemy->reserves == std::vector<tactical::ReserveView>{{600, ship_type, 2, false}},
                "reserve rows stay partitioned by published economy owner");
            auto advanced = world.step(executor);
            expect(static_cast<bool>(advanced), "reserve publication advances through ordinary tactical step");
            if (!advanced) return;
            trace.push_back(advanced.value().state_hash.get());
        }
        if (baseline.empty()) baseline = trace;
        expect(trace == baseline, "reserve publication retains 1/2/4/8 tactical hash equality");
    }
}

// Class C admission is shared by direct sessions and replay creation; diagnostics stay outside bytes.
void test_economy_load_degradation() {
    auto authored = rules();
    authored.load_notes.type_names[station_type] = "Synthetic_Station";
    authored.players[0].credits = units(-3);
    authored.players[1].ai_build_time_multiplier = {};
    authored.menus[0].options[0].price = units(-1);
    authored.menus[1].options[0].ai_build_frames = 0;
    authored.income[0].per_frame = units(-5);
    authored.prevention[0].radius = units(-4);
    authored.footprints[0].layer_z = Fixed::from_raw(std::numeric_limits<std::int64_t>::min());
    authored.footprints[0].box->min_x = units(200);
    authored.collision_distance = units(-2);
    authored.vulnerability = units(-9);
    authored.bounty_values = {{ship_type, units(-10)}};
    tactical::UpgradeProfile upgrade;
    upgrade.type = upgrade_type;
    upgrade.stealth_duration.push_back({0, units(-1), false});
    tactical::UpgradeBonus bonus;
    bonus.percentages[0] = units(9);
    upgrade.bonuses.push_back(bonus);
    tactical::IncomeModifier modifier;
    modifier.target_source = 123456;
    upgrade.income_modifiers.push_back(modifier);
    authored.upgrades.push_back(upgrade);
    tactical::CommandBonusProfile command;
    command.type = station_type;
    command.bonus.percentages[0] = units(12);
    authored.command_bonuses.push_back(command);
    authored.pads.neutral = ai;
    tactical::CaptureProfile capture;
    capture.type = station_type;
    capture.radius = units(-1);
    capture.transition_seconds = units(90000);
    authored.pads.capture.push_back(capture);
    authored.pads.respawn.push_back({ship_type, std::numeric_limits<std::uint32_t>::max()});
    authored.pads.construction.push_back({ship_type, station_type, units(-5), 3, 3});
    eawr::core::LoadNoteBuffer notes;
    auto prepared = tactical::prepare_economy(authored, setup().players, notes);
    expect(static_cast<bool>(prepared), "class C economy values normalize before final validation");
    if (!prepared) return;
    const auto& effective = prepared.value();
    expect(authored.players[0].credits == units(-3), "normalization leaves authored input owned by its caller");
    expect(effective.players[0].credits == Fixed{} && effective.players[1].ai_build_time_multiplier.raw() == 1,
        "balances floor at zero and build multipliers retain a positive quantum");
    expect(!effective.menus[0].options[0].available && !effective.menus[1].options[0].available,
        "bad price and missing AI build time only disable their offers");
    expect(effective.pads.construction.empty() && effective.pads.capture[0].radius == Fixed{}
        && effective.pads.capture[0].transition_seconds == units(86400)
        && effective.pads.respawn[0].frames == 86400U * 30U, "capture and respawn limits degrade independently of bad construction");
    expect(effective.footprints[0].box->min_x <= effective.footprints[0].box->max_x
        && effective.prevention[0].radius == Fixed{} && effective.vulnerability == units(-4),
        "coordinates reorder without dropping placements and reinforcement constants clamp");
    expect(effective.upgrades[0].income_modifiers.empty() && effective.disabled_types.contains(upgrade_type)
        && effective.upgrades[0].stealth_duration[0].percentage.raw() == -one + 1,
        "invalid modifiers are omitted and unsupported upgrades become unavailable");
    eawr::core::LoadNoteCollector collected;
    collected.merge(notes);
    const auto emitted = collected.snapshot();
    for (const auto code : {"0355", "0356", "0357", "0358", "0359", "0360", "0361", "0362", "0363", "0364", "0365"})
        expect(std::any_of(emitted.begin(), emitted.end(), [&](const auto& note) {
            return note.code == std::string("EAWR-LOAD-") + code && !note.tag.empty()
                && !note.authored_value.empty() && !note.effective_value.empty()
                && note.classification == eawr::core::LoadCategory::unknown_degrade;
        }), std::string("class C note present for ") + code);
    const std::map<std::string, std::size_t> expected_counts{{"0355", 1}, {"0356", 1}, {"0357", 4},
        {"0358", 2}, {"0359", 2}, {"0360", 1}, {"0361", 2}, {"0362", 1}, {"0363", 1}, {"0364", 1}, {"0365", 2}};
    for (const auto& [code, count] : expected_counts)
        expect(static_cast<std::size_t>(std::count_if(emitted.begin(), emitted.end(), [&](const auto& note) {
            return note.code == "EAWR-LOAD-" + code;
        })) == count, "exact class C note count for " + code);
    const std::map<std::pair<std::string, std::string>, std::size_t> expected_objects{
        {{"0355", "type#10"}, 1}, {{"0356", "Synthetic_Station"}, 1},
        {{"0357", "type#10"}, 2}, {{"0357", "Synthetic_Station"}, 2},
        {{"0358", "player#1"}, 1}, {{"0358", "player#2"}, 1},
        {{"0359", "Synthetic_Station"}, 1}, {{"0359", "type#90"}, 1},
        {{"0360", "Synthetic_Station"}, 1}, {{"0361", "type#10"}, 2}, {{"0362", "type#10"}, 1},
        {{"0363", "type#90"}, 1}, {{"0364", "type#90"}, 1}, {{"0365", "economy rules"}, 2}};
    for (const auto& [key, count] : expected_objects)
        expect(static_cast<std::size_t>(std::count_if(emitted.begin(), emitted.end(), [&](const auto& note) {
            return note.code == "EAWR-LOAD-" + key.first && note.object == key.second;
        })) == count, "exact note count per code and object");
    expect(std::any_of(emitted.begin(), emitted.end(), [](const auto& note) {
        return note.object == "Synthetic_Station" && note.authored_value == "-4" && note.effective_value == "0";
    }), "notes preserve type names and decimal amounts");
    eawr::core::LoadNoteBuffer repeated;
    auto twice = tactical::prepare_economy(effective, setup().players, repeated);
    eawr::core::LoadNoteCollector repeated_notes;
    repeated_notes.merge(repeated);
    expect(twice && twice.value() == effective && repeated_notes.snapshot().empty(), "normalization is idempotent without repeated notes");
    auto metadata_only = effective;
    metadata_only.load_notes.pending = emitted;
    expect(metadata_only == effective, "diagnostic sidecar does not affect economy equality");
    auto campaign_start = setup();
    auto campaign_rules = authored;
    campaign_rules.campaign = true;
    for (auto& player : campaign_rules.players) player.credit_cap = units(6000);
    campaign_start.campaign.emplace();
    campaign_start.campaign->players = campaign_rules.players;
    campaign_start.first_free_entity_id = 3;
    auto campaign = tactical::TacticalSession::create(campaign_start, sensors, {}, motion(), std::nullopt,
        {}, {}, {}, campaign_rules);
    expect(static_cast<bool>(campaign), "campaign setup pre-validation accepts the same degraded accounts");
    eawr::sim::InlineExecutor inline_executor;
    if (campaign) expect(static_cast<bool>(campaign.value().step(inline_executor)), "degraded campaign account session steps");
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::core::LoadNoteBuffer session_notes;
        auto made = tactical::TacticalSession::create(setup(), sensors, {}, motion(), std::nullopt,
            {}, {}, {}, authored, {}, &session_notes);
        expect(static_cast<bool>(made), "class C authored economy creates a session");
        if (!made) continue;
        eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(static_cast<bool>(made.value().step(executor)), "class C economy session steps");
        if (reference.empty()) reference = made.value().state_sha256();
        expect(reference == made.value().state_sha256(), "class C degradation is equal on 1/2/4/8 workers");
        auto replayed = tactical::TacticalSession::from_replay(made.value().record(), sensors, {}, motion(),
            std::nullopt, {}, {}, {}, authored);
        expect(replayed && replayed.value().step(executor), "replay creation uses the same normalizer");
        if (replayed) expect(replayed.value().state_sha256() == reference, "replayed degradation preserves state identity");
        auto direct = session(metadata_only);
        expect(direct && direct->step(executor), "diagnostic-only content creates and steps");
        if (direct) expect(direct->state_sha256() == reference, "diagnostic sidecar does not enter canonical state");
    }
}

void test_economy_load_boundaries() {
    const auto check = [](const auto& mutate, const char* code, const auto& inspect) {
        auto authored = rules();
        mutate(authored);
        eawr::core::LoadNoteBuffer buffer;
        auto prepared = tactical::prepare_economy(authored, setup().players, buffer);
        expect(prepared && inspect(prepared.value()), "economy row has its exact effective value");
        eawr::core::LoadNoteCollector collector;
        collector.merge(buffer);
        const auto notes = collector.snapshot();
        expect(notes.size() == 1 && notes[0].code == code && !notes[0].object.empty(),
            std::string("exactly one note for isolated row ") + code);
    };
    check([](auto& r) { r.players[0].credit_cap = units(-1); }, "EAWR-LOAD-0358",
        [](const auto& r) { return r.players[0].credit_cap == Fixed{}; });
    check([](auto& r) { r.players[1].strategic_credits = units(-1); }, "EAWR-LOAD-0358",
        [](const auto& r) { return r.players[1].strategic_credits == Fixed{}; });
    check([](auto& r) { r.players[1].credit_multiplier = units(-1); }, "EAWR-LOAD-0358",
        [](const auto& r) { return r.players[1].credit_multiplier == Fixed{}; });
    for (const bool campaign : {false, true}) {
        auto authored = rules(); authored.campaign = campaign;
        tactical::CommandBonusProfile profile; profile.type = station_type; profile.battlefield = true;
        profile.reveal_delta = units(9); authored.command_bonuses.push_back(profile);
        eawr::core::LoadNoteBuffer buffer;
        const auto prepared = tactical::prepare_economy(authored, setup().players, buffer);
        expect(prepared && prepared.value().command_bonuses.front().reveal_delta == units(9),
            "WBR-01: skirmish and campaign reveal authoring is not capped at eight");
        eawr::core::LoadNoteCollector collector; collector.merge(buffer);
        expect(collector.snapshot().empty(), "WBR-01: supported reveal values require no clamp diagnostic");
    }
    check([](auto& r) {
        tactical::UpgradeProfile profile; profile.type = upgrade_type;
        tactical::UpgradeProfile::Bounty bounty; bounty.percentage = units(-1);
        profile.bounties.push_back(bounty); r.upgrades.push_back(profile);
    }, "EAWR-LOAD-0362", [](const auto& r) { return r.upgrades[0].bounties[0].percentage == Fixed{}; });
    check([](auto& r) { r.pads.respawn.push_back({ship_type, 86401U * 30U}); }, "EAWR-LOAD-0357",
        [](const auto& r) { return r.pads.respawn[0].frames == 86400U * 30U; });
    check([](auto& r) {
        tactical::UpgradeProfile profile; profile.type = upgrade_type;
        profile.stealth_duration.push_back({0, units(-1), false}); r.upgrades.push_back(profile);
    }, "EAWR-LOAD-0363", [](const auto& r) { return r.upgrades[0].stealth_duration[0].percentage.raw() == -one + 1; });
    for (const auto vulnerability : {-4, 0}) {
        auto boundary = rules();
        boundary.vulnerability = units(vulnerability);
        boundary.collision_distance = units(tactical::max_motion_coordinate);
        boundary.menus[0].options[0].price = units(std::int64_t{1} << 32);
        boundary.pads.respawn.push_back({ship_type, 86400U * 30U});
        tactical::UpgradeProfile upgrade; upgrade.type = upgrade_type;
        tactical::UpgradeBonus bonus; bonus.percentages[0] = units(8); upgrade.bonuses.push_back(bonus);
        upgrade.stealth_duration.push_back({0, Fixed::from_raw(-one + 1), false});
        boundary.upgrades.push_back(upgrade);
        eawr::core::LoadNoteBuffer buffer;
        auto prepared = tactical::prepare_economy(boundary, setup().players, buffer);
        eawr::core::LoadNoteCollector collector; collector.merge(buffer);
        expect(prepared && prepared.value() == boundary && collector.snapshot().empty(),
            "86400 seconds, +8 bonus, -1 plus quantum, -4/0 vulnerability, maximum collision and price stay unchanged");
        expect(prepared && !prepared.value().disabled_types.contains(upgrade_type), "exactly +8 does not disable upgrade");
    }
}

// validate_economy and the command shapes.
void test_validation() {
    const auto players = setup().players;
    expect(static_cast<bool>(tactical::validate_economy(rules(), players)), "the synthetic rules are valid");
    auto stranger = rules();
    stranger.players[1].player = 7;
    expect(!tactical::validate_economy(stranger, players), "an economy player must be declared");
    auto free = rules();
    free.menus[0].options[0].price = Fixed{};
    expect(!tactical::validate_economy(free, players), "an available option needs a price");
    auto world = session();
    if (!world) return;
    expect(!world->submit({{0, human, 0}, {}, tactical::BuyPayload{ship_type}}), "a buy lists its station");
    expect(!world->submit({{0, human, 1}, {human_station}, tactical::CancelPayload{0, 0}}), "a cancel lists no unit");
    expect(!world->submit({{0, human, 2}, {}, tactical::CancelPayload{2, 0}}), "a cancel names a queue");
    auto reserved_start = setup();
    reserved_start.units.front().purchase_token = 1;
    expect(!tactical::validate_setup(reserved_start), "SAE-11: initial setup cannot inject a runtime purchase identity");
}

void test_controller_respawn_attribution() {
    for (const auto humans : {2U, 3U, 4U}) for (const bool passive_departure : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto start = setup(); auto content = rules();
            content.campaign = true;
            for (auto& player : content.players) player.credit_cap = units(6000);
            start.campaign.emplace(); start.campaign->players = content.players;
            start.first_free_entity_id = 4;
            content.pads.respawn = {{ship_type, 5}};
            content.pads.neutral = ai;
            tactical::CaptureProfile point;
            point.type = station_type; point.radius = units(100); point.transition_seconds = units(1);
            point.affiliation = {rebel, empire}; point.ownership_sticks = true; point.build_pad = true;
            content.pads.capture = {point};
            content.pads.construction = {{30, 31, units(100), 1, 1, true}};
            content.menus.front().options.push_back({30, tactical::BuildKind::structure, tactical::BuildQueue::units,
                units(100), 1, 1, 0, true});
            start.controllers.emplace();
            start.controllers->factions = {{human, tactical::FactionController::humans}, {ai, tactical::FactionController::ai}};
            for (std::uint32_t seat = 1; seat <= humans; ++seat)
                start.controllers->seats.push_back({{seat}, human, sim::SeatKind::human, true});
            start.controllers->seats.push_back({{humans + 1}, ai, sim::SeatKind::ai, true});
            for (auto& unit : start.units) unit.control = tactical::UnitControl::shared_structure;
            start.units.push_back({3, ship_type, human, at(-2000, 1000)});
            start.units.back().control = tactical::UnitControl::mobile; start.units.back().controller_seat = {humans};
            tactical::DurabilityTable health;
            tactical::DurabilityProfile hull; hull.type_id = ship_type; hull.max_hull = units(100);
            health.profiles.push_back(hull);
            for (const auto type : {30U, 31U}) {
                hull.type_id = type; health.profiles.push_back(hull);
            }
            auto made = tactical::TacticalSession::create(start, sensors, health, motion(), std::nullopt, {}, {}, {}, content);
            expect(static_cast<bool>(made), "P3: respawn attribution fixture creates");
            if (!made) continue;
            auto world = std::move(made).value();
            const auto structure = world.stage_spawn({0, station_type, human, at(-4000, 0)});
            expect(static_cast<bool>(structure), "P3: runtime structure enters through the trusted creation seam");
            if (structure) {
                const auto* published = instance(*world.snapshot(), structure.value());
                expect(published && published->control == tactical::UnitControl::shared_structure
                    && published->controller_seat.value == 0, "P3: newly created structures always enter shared");
            }
            tactical::PlayerCommand damage{{0, human, 0}, {3}, tactical::DamagePayload{units(1000)}};
            damage.origin = tactical::CommandOrigin::engine;
            expect(static_cast<bool>(world.submit(damage)), "P3: automatic replacement trigger submits");
            tactical::PlayerCommand build{{0, human, 1}, {human_station}, tactical::PadBuildPayload{30}};
            build.origin = tactical::CommandOrigin::seat; build.issuing_seat = {humans};
            expect(static_cast<bool>(world.submit(build)), "P3: authenticated shared-pad construction submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::optional<tactical::TacticalSession> restored;
            std::vector<std::string> hashes;
            for (unsigned frame = 0; frame < 40; ++frame) {
                if (passive_departure && frame == 1) {
                    auto roster = *world.controller_policy();
                    for (std::uint32_t seat = 1; seat <= humans; ++seat) {
                        tactical::BattleControlPayload change; change.departed = {seat};
                        for (auto& row : roster.seats) if (row.player == human) {
                            if (row.seat.value == seat) row.active = false;
                            change.policy.seats.push_back(row);
                        }
                        change.policy.factions.push_back({human, seat == humans
                            ? tactical::FactionController::passive : tactical::FactionController::humans});
                        tactical::PlayerCommand departure{{frame, human, seat}, {}, change};
                        departure.origin = tactical::CommandOrigin::engine;
                        expect(static_cast<bool>(world.submit(departure)), "P5: departure submits while respawn is scheduled");
                        if (restored) expect(static_cast<bool>(restored->submit(departure)), "P5: restored pending respawn receives departure");
                    }
                }
                if (workers != 1) world.scramble_storage_for_testing();
                const auto advanced = world.step(executor);
                expect(static_cast<bool>(advanced), "P3: automatic replacement advances");
                if (!advanced) break;
                hashes.push_back(advanced.value().state_sha256 + advanced.value().snapshot->sha256());
                if (restored) {
                    const auto resumed = restored->step(executor);
                    expect(resumed && resumed.value().state_sha256 == advanced.value().state_sha256
                        && resumed.value().snapshot->canonical_bytes() == advanced.value().snapshot->canonical_bytes(),
                        "P3: pending last-controller respawn checkpoint continues exactly");
                }
                if (frame == 0 || (passive_departure && frame == 1)) {
                    const auto saved = world.save_checkpoint_state();
                    auto fresh = tactical::TacticalSession::from_replay(world.record(), sensors, health, motion(), std::nullopt, {}, {}, {}, content);
                    expect(saved && fresh, "P3: respawn checkpoint factory creates");
                    if (saved && fresh) {
                        const auto loaded = fresh.value().load_checkpoint_state(saved.value());
                        expect(static_cast<bool>(loaded), "P3: pending respawn retains last controller through load");
                        if (!loaded) { std::cerr << loaded.error().message << '\n'; break; }
                        restored.emplace(std::move(fresh).value());
                    }
                }
            }
            bool appeared{}, constructed{};
            for (const auto& unit : world.units()) {
                if (unit.type_id == ship_type) {
                    appeared = true;
                    expect(unit.entity_id != 3 && unit.control == tactical::UnitControl::mobile
                        && unit.controller_seat.value == humans, "P3: automatic replacement keeps its last eligible controller");
                }
                if (unit.type_id == 31) {
                    constructed = true;
                    expect(unit.control == tactical::UnitControl::shared_structure && unit.controller_seat.value == 0,
                        "P3: completed construction stays shared despite its human initiator");
                }
            }
            expect(appeared, "P3/P5: replacement actually appears after the authored delay, including passive departure");
            if (passive_departure) expect(world.controller_policy()->factions.front().mode == tactical::FactionController::passive,
                "P5: scheduled replacement retains inactive caller identity without reviving human or AI control");
            expect(constructed, "P3: requested construction actually completes");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "P3: respawn attribution equals on 1/2/4/8 workers");
        }
    }
}

void test_controller_output_attribution() {
    for (const auto humans : {2U, 3U, 4U}) for (const bool reserves : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto start = setup();
            auto content = rules(); content.campaign = true;
            constexpr tactical::TypeId mobile_producer_type = 41;
            auto movement = motion();
            movement.rules = {units(15), units(300)};
            movement.profiles = {{mobile_producer_type, units(3), units(1), units(1), units(1), units(1), units(1), units(5)}};
            content.heroes = {{ship_type, ship_type, {{101, true, false}}}};
            for (auto& player : content.players) player.credit_cap = units(6000);
            for (auto& menu : content.menus) for (auto& option : menu.options)
                option.build_frames = option.ai_build_frames = 5;
            auto mobile_menu = content.menus.front(); mobile_menu.station = mobile_producer_type;
            content.menus.push_back(mobile_menu);
            start.campaign.emplace(); start.campaign->players = content.players;
            if (reserves) {
                start.campaign->reserves = {{500, squadron_type, human, false, 0, {}},
                    {501, ship_type, human, false, 0, {{.entity_id = 499, .type_id = 101, .parent = 501, .named_hero = true, .generic_hero = false, .members = {}}}}};
                start.campaign->reserves.back().contained.front().members.push_back({.entity_id = 498, .type_id = 102, .parent = 499, .named_hero = false, .generic_hero = true, .members = {}});
                content.campaign_population = {{ship_type, 2}, {squadron_type, 1}};
            }
            start.first_free_entity_id = 502;
            start.controllers.emplace();
            start.controllers->factions = {{human, tactical::FactionController::humans}, {ai, tactical::FactionController::ai}};
            for (std::uint32_t seat = 1; seat <= humans; ++seat)
                start.controllers->seats.push_back({{seat}, human, sim::SeatKind::human, true});
            start.controllers->seats.push_back({{humans + 1}, ai, sim::SeatKind::ai, true});
            for (auto& unit : start.units) unit.control = tactical::UnitControl::shared_structure;
            start.units.push_back({3, mobile_producer_type, human, at(-4000, 0)});
            start.units.back().control = tactical::UnitControl::mobile;
            start.units.back().controller_seat = {humans - 1};
            auto made = tactical::TacticalSession::create(start, sensors, {}, movement, std::nullopt, {}, {}, {}, content);
            expect(static_cast<bool>(made), "P3: reserve and queue attribution fixture creates for 2/3/4 humans");
            if (!made) continue;
            auto world = std::move(made).value();
            const auto issue = [&](tactical::PlayerCommand command, const std::uint32_t seat) {
                command.origin = seat == 0 ? tactical::CommandOrigin::engine : tactical::CommandOrigin::seat;
                command.issuing_seat = {seat};
                expect(static_cast<bool>(world.submit(command)), "P3: attributed output request submits");
            };
            if (reserves) {
                issue({{2, human, 2}, {}, tactical::ReinforcePayload{squadron_type, at(-2000, 1000), 500}}, humans);
                issue({{2, human, 3}, {}, tactical::ReinforcePayload{squadron_type, at(-2000, 1000), 500}}, 1);
                issue({{3, human, 4}, {}, tactical::ReinforcePayload{ship_type, at(-2000, -1000), 501}}, 1);
            } else {
                issue(buy(0, human, 0, human_station, ship_type), humans);
                issue(buy(0, human, 1, human_station, squadron_type), 1);
                issue(buy(0, human, 2, 3, ship_type), 0);
                // GC deploys only its sealed initial reserves. Queue output retains its
                // initiator in the shared pool without adding a purchase-to-deploy route.
            }
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::optional<tactical::TacticalSession> restored;
            std::vector<std::string> hashes;
            for (unsigned frame = 0; frame < 170; ++frame) {
                if (reserves && frame == 3) {
                    // Gift one already-arriving call, then the hero created earlier in this
                    // same command batch. Neither request changes persistent faction ownership.
                    for (auto command : std::vector<tactical::PlayerCommand>{
                        {{3, human, 5}, {500}, tactical::GiftPayload{{1}}, {humans}, tactical::CommandOrigin::seat},
                        {{3, human, 6}, {501}, tactical::GiftPayload{{humans}}, {1}, tactical::CommandOrigin::seat}}) {
                        expect(static_cast<bool>(world.submit(command)), "P4: arriving squadron and same-batch hero gifts submit");
                        if (restored) expect(static_cast<bool>(restored->submit(command)), "P4: checkpoint receives identical arriving gifts");
                    }
                }
                if (workers != 1) world.scramble_storage_for_testing();
                const auto advanced = world.step(executor);
                expect(static_cast<bool>(advanced), "P3: queued and arriving output advances");
                if (!advanced) { std::cerr << advanced.error().message << '\n'; break; }
                hashes.push_back(advanced.value().state_sha256 + advanced.value().snapshot->sha256());
                if (restored) {
                    const auto resumed = restored->step(executor);
                    expect(resumed && resumed.value().state_sha256 == advanced.value().state_sha256
                        && resumed.value().snapshot->canonical_bytes() == advanced.value().snapshot->canonical_bytes(),
                        "P3: checkpoint continuation equals live through queued, pooled and arriving output");
                    if (!resumed) break;
                }
                if (frame == 0 && !reserves) {
                    const auto* account = ledger(world, human);
                    expect(account && account->queues[0].size() == 3
                        && account->queues[0][0].controller_seat.value == humans
                        && account->queues[0][1].controller_seat.value == 1
                        && account->queues[0][2].controller_seat.value == humans - 1,
                        "P3: shared queue retains human callers and an automatic mobile producer's current controller");
                }
                if (frame == 2 && reserves) {
                    const auto events = advanced.value().snapshot->events();
                    expect(std::count_if(events.begin(), events.end(), [](const auto& event) {
                        return event.kind == tactical::EventKind::order_accepted;
                    }) == 1 && std::count_if(events.begin(), events.end(), [](const auto& event) {
                        return event.reason == tactical::RejectReason::not_in_pool;
                    }) == 1, "P3: canonical first caller consumes one shared persistent reserve");
                }
                if (frame == 0 || frame == 10 || frame == 14) {
                    const auto saved = world.save_checkpoint_state();
                    auto log = world.record();
                    const auto pending = world.pending_commands();
                    log.commands.insert(log.commands.end(), pending.begin(), pending.end());
                    log.final_tick_count = 170;
                    auto fresh = tactical::TacticalSession::from_replay(log, sensors, {}, movement, std::nullopt, {}, {}, {}, content);
                    expect(saved && fresh, "P3: pending-output checkpoint and sealed factory create");
                    if (saved && fresh) {
                        const auto loaded = fresh.value().load_checkpoint_state(saved.value());
                        expect(static_cast<bool>(loaded), "P3: pending-output checkpoint loads");
                        if (!loaded) { std::cerr << loaded.error().message << '\n'; break; }
                        const auto recaptured = fresh.value().save_checkpoint_state();
                        expect(recaptured && recaptured.value() == saved.value()
                            && fresh.value().state_sha256() == world.state_sha256(),
                            "P3: queue callers, pool bindings and accepted arrivals round-trip exactly");
                        restored.emplace(std::move(fresh).value());
                    }
                }
            }
            const auto live = world.units();
            const auto root = [&](const sim::EntityId id) -> const tactical::UnitState* {
                const auto found = std::find_if(live.begin(), live.end(), [&](const auto& unit) { return unit.entity_id == id; });
                return found == live.end() ? nullptr : &*found;
            };
            if (reserves) {
                expect(root(500) && root(500)->controller_seat.value == 1 && root(500)->owner == human,
                    "P4: gifted arriving reserve keeps its persistent faction and receiving controller");
                // EX-63: the arrival holds its passengers where the carrier came in; otherwise they are the reserve's.
                auto arrived = root(501) ? root(501)->contained : std::vector<tactical::CarriedObject>{};
                const auto unhold = [](auto&& self, std::vector<tactical::CarriedObject>& objects) -> bool {
                    bool held = true;
                    for (auto& object : objects) { held = held && object.held_at.has_value(); object.held_at.reset(); held = self(self, object.members) && held; }
                    return held;
                };
                const bool all_held = unhold(unhold, arrived);
                expect(root(501) && root(501)->controller_seat.value == humans && root(501)->owner == human
                    && all_held && arrived == start.campaign->reserves.back().contained,
                    "P4: same-batch called hero is giftable with stable identity and nested passengers");
                const auto held = world.save_checkpoint_state();
                expect(held && held.value().size() >= 4
                        && ((static_cast<std::uint32_t>(held.value()[0]) | static_cast<std::uint32_t>(held.value()[1]) << 8U
                            | static_cast<std::uint32_t>(held.value()[2]) << 16U | static_cast<std::uint32_t>(held.value()[3]) << 24U) - 38U) >= 8192U,
                    "EX-63: a battle holding arrived passengers selects the +8192 child-state domain");
            }
            for (const auto& group : world.squadrons()) {
                const auto* container = root(group.container);
                expect(container && container->control == tactical::UnitControl::mobile,
                    "P3: reinforced squadron has an independently controlled root");
                if (!container) continue;
                for (const auto id : group.members) expect(root(id) && root(id)->controller_seat == container->controller_seat,
                    "P3: every reinforced squadron member inherits its root's caller");
            }
            const auto* account = ledger(world, human);
            if (reserves) expect(account->pool.empty() && account->pool_controllers.empty(),
                "P3: consumed reserve identities retire their pending controller bindings");
            else expect(account->queues[0].empty() && account->pool.size() == 3
                && account->pool_controllers == std::map<std::uint64_t, sim::SeatId>{{1, {humans}}, {2, {1}}, {3, {humans - 1}}},
                "P3: pooled output retains both human initiators and its automatic mobile producer controller");
            auto replayed = tactical::TacticalSession::from_replay(world.record(), sensors, {}, movement, std::nullopt, {}, {}, {}, content);
            expect(static_cast<bool>(replayed), "P3: output child replay creates");
            if (replayed) {
                while (replayed.value().completed_tick() < world.completed_tick()) {
                    if (!replayed.value().step(executor)) { expect(false, "P3: output replay advances"); break; }
                }
                expect(replayed.value().state_sha256() == world.state_sha256()
                    && replayed.value().snapshot()->canonical_bytes() == world.snapshot()->canonical_bytes(),
                    "P3: recorded child output equals live state and snapshot");
            }
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "P3: output attribution equals on 1/2/4/8 workers with scrambled storage");
        }
    }
}

void test_controller_shared_economy() {
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto start = setup();
        start.first_free_entity_id = 5;
        start.campaign.emplace();
        auto content = rules(4000, 20); content.campaign = true;
        for (auto& player : content.players) player.credit_cap = units(6000);
        start.campaign->players = content.players;
        start.controllers = tactical::BattleControllerPolicy{
            {{{1}, human, sim::SeatKind::human, true}, {{2}, human, sim::SeatKind::human, true},
                {{3}, ai, sim::SeatKind::ai, true}},
            {{human, tactical::FactionController::humans}, {ai, tactical::FactionController::ai}}};
        for (auto& station : start.units) station.control = tactical::UnitControl::shared_structure;
        // A mod can put a production menu on a mobile hull: this remains private.
        start.units.push_back({3, station_type, human, at(-2000, 0)});
        start.units.back().control = tactical::UnitControl::mobile; start.units.back().controller_seat = {1};
        tactical::DurabilityTable health;
        tactical::DurabilityProfile station; station.type_id = station_type; station.max_hull = units(100);
        tactical::HardpointProfile hardpoint; hardpoint.destroyable = true; hardpoint.max_health = units(100);
        station.hardpoints.push_back(hardpoint); health.profiles.push_back(station);
        auto made = tactical::TacticalSession::create(start, sensors, health, motion(), std::nullopt, {}, {}, {}, content);
        expect(static_cast<bool>(made), "co-op economy fixture creates");
        if (!made) continue;
        auto world = std::move(made).value();
        world.scramble_storage_for_testing();
        std::uint64_t sequence{};
        const auto issue = [&](tactical::PlayerCommand command, const std::uint32_t seat) {
            command.key.sequence = ++sequence; command.origin = tactical::CommandOrigin::seat; command.issuing_seat = {seat};
            expect(static_cast<bool>(world.submit(command)), "co-op economy command reaches authoritative execution");
        };
        issue(buy(0, human, 0, human_station, ship_type), 1);
        issue(buy(0, human, 0, human_station, ship_type), 2);
        issue(buy(0, human, 0, 3, ship_type), 2);
        issue(buy(0, human, 0, 3, ship_type), 1);
        issue(cancel(0, human, 0, 0), 2);
        eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto tick = world.step(executor);
        expect(static_cast<bool>(tick), "co-op shared queue advances");
        if (!tick) continue;
        const auto events = tick.value().snapshot->events();
        expect(std::count_if(events.begin(), events.end(), [](const auto& event) {
            return event.kind == tactical::EventKind::order_accepted;
        }) == 4, "both seats buy and cancel in the shared queue while the mobile producer accepts its controller");
        expect(std::count_if(events.begin(), events.end(), [](const auto& event) {
            return event.reason == tactical::RejectReason::unit_not_controlled;
        }) == 1, "forged same-faction mobile producer order is rejected before spending credits");
        expect(ledger(world, human)->queues[0].size() == 2, "one faction queue remains shared between seats");
        tactical::PlayerCommand damage{{1, human, ++sequence}, {ai_station}, tactical::DamagePayload{units(50), 0}};
        damage.origin = tactical::CommandOrigin::engine;
        expect(static_cast<bool>(world.submit(damage)), "trusted damage prepares a damaged opposing station");
        for (const auto seat : {1U, 2U}) issue({{1, human, 0}, {ai_station}, tactical::RepairHardpointPayload{0}}, seat);
        const auto repaired = world.step(executor);
        expect(repaired && std::count_if(repaired.value().snapshot->events().begin(), repaired.value().snapshot->events().end(), [](const auto& event) {
            return event.kind == tactical::EventKind::order_accepted && event.order == tactical::OrderKind::repair_hardpoint;
        }) == 2, "repair keeps its payer exception for both seats even on another faction's shared station");
        const std::vector<std::string> hashes{world.state_sha256(), world.snapshot()->sha256()};
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "shared economy controllers keep 1/2/4/8 worker digests equal");
    }
}

void test_battlefield_reveal_sources() {
    // WBR-01: source identity, owner/allies and category policy do not depend on unit names.
    for (const auto scenario : {0U, 1U, 2U, 3U, 4U, 5U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            tactical::TacticalSetup initial;
            initial.players = {{1, 0, 1, 1}, {2, 1, 2, 1}, {3, 0, 1, 1}};
            initial.units = {{1, 10, 1, at(5000, 0)}, {2, 11, 1, at(6000, 0)},
                {10, 20, 1, at(0, 0)}, {11, 20, 3, at(1000, 0)}, {12, 20, 2, at(2000, 0)}};
            tactical::TacticalContent content;
            content.sensors = {{20, units(100)}};
            if (scenario == 0) {
                tactical::FogRules fog;
                fog.map_left = units(-100); fog.map_top = units(100); fog.cell_size = units(10);
                fog.cells_wide = 256; fog.cells_tall = 32; fog.service_period = 1; fog.ramp_down_step = 238;
                content.fog = fog;
            }
            content.economy.players = {{1, units(100), 20}, {2, units(100), 20}, {3, units(100), 20}};
            const auto profile = [&](tactical::TypeId type, std::uint32_t category, Fixed delta) {
                tactical::CommandBonusProfile row;
                row.type = type; row.bonus.stacking_category = category;
                row.bonus.applicable = {type}; row.battlefield = true; row.apply_to_self = true;
                row.all_allies = scenario != 3; row.enabled_players = {1, 2, 3}; row.reveal_delta = delta;
                return row;
            };
            content.economy.command_bonuses = {
                profile(10, 0, Fixed::from_raw(scenario == 5 ? 3 * one / 4 : -3 * one / 4)),
                profile(11, scenario == 1 ? 1U : 0U, Fixed::from_raw(scenario == 1 || scenario == 5 ? -3 * one / 4 : scenario == 4 ? 3 * one / 4 : one / 4)),
                profile(12, 0, Fixed::from_raw(one / 2))};
            if (scenario == 2) content.economy.command_bonuses[0].enabled_players = {2};
            auto made = tactical::TacticalSession::create(initial, content);
            expect(static_cast<bool>(made), "WBR-01: signed source-ledger session creates");
            if (!made) continue;
            auto world = std::move(made).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto range = [&](sim::EntityId id) {
                const auto view = world.snapshot(); const auto* row = instance(*view, id);
                return row ? row->reveal_range : std::optional<Fixed>{};
            };
            const auto expected = units(std::array{25, 10, 125, 25, 25, 175}[scenario]);
            expect(range(10) == expected && range(11) == (scenario == 3 ? units(100) : expected)
                && range(12) == units(100), "WBR-01: magnitude winner, additive categories, floor, enabled owner and alliance scope");
            std::vector<std::string> hashes{world.state_sha256(), world.snapshot()->sha256()};
            expect(static_cast<bool>(world.stage_remove(1)), "WBR-01: source retirement stages");
            expect(static_cast<bool>(world.step(executor)), "WBR-01: source retirement commits");
            const auto surviving = units(std::array{125, 25, 125, 125, 175, 25}[scenario]);
            expect(range(10) == surviving && range(11) == (scenario == 3 ? units(100) : surviving),
                "WBR-01: removing a source recomputes surviving contributions");
            hashes.push_back(world.state_sha256()); hashes.push_back(world.snapshot()->sha256());
            if (scenario == 0) {
                expect(world.fog_cells()->values(0)[10 * 256 + 20] == 255,
                    "REVIEW F1: removing the suppressor refreshes a stationary revealer's fog circle");
                expect(world.fog_cells()->values(0)[10 * 256 + 120] == 255,
                    "WBR-01: the source event refreshes stationary allied observers too");
                const auto saved = world.save_checkpoint_state();
                auto fresh = tactical::TacticalSession::create(initial, content);
                expect(saved && fresh, "REVIEW F2: standalone checkpoint and factory create");
                if (saved && fresh) {
                    const auto loaded = fresh.value().load_checkpoint_state(saved.value());
                    expect(static_cast<bool>(loaded), "REVIEW F2: standalone checkpoint loads");
                    if (loaded) {
                        expect(static_cast<bool>(world.step(executor)) && static_cast<bool>(fresh.value().step(executor)),
                            "REVIEW F2: both sessions advance without source events");
                        const auto restored_view = fresh.value().snapshot();
                        const auto* restored = instance(*restored_view, 10);
                        expect(restored && restored->reveal_range == units(125),
                            "REVIEW F2: restored standalone reveal ledger retains the surviving +0.25 source");
                        expect(fresh.value().state_sha256() == world.state_sha256()
                            && fresh.value().snapshot()->sha256() == world.snapshot()->sha256(),
                            "WBR-01: fresh checkpoint continuation preserves the complete quiet-tick state and fog");
                    }
                }
            }
            const auto born = world.stage_spawn({0, 12, 1, at(7000, 0)});
            expect(static_cast<bool>(born) && static_cast<bool>(world.step(executor)), "WBR-01: new source birth commits");
            const auto after_birth = units(std::array{150, 75, 150, 150, 175, 25}[scenario]);
            expect(range(10) == after_birth, "WBR-01: new source participates in the existing notification ledger");
            hashes.push_back(world.state_sha256()); hashes.push_back(world.snapshot()->sha256());
            if (scenario == 0 && born) {
                expect(world.fog_cells()->values(0)[10 * 256 + 24] == 255,
                    "WBR-01: staged boosting-source birth expands a stationary fog circle");
                expect(static_cast<bool>(world.stage_remove(born.value())), "WBR-01: boosting-source removal stages");
                // Save before the pending range change reaches the fog service.
                const auto saved = world.save_checkpoint_state();
                auto fresh = tactical::TacticalSession::create(initial, content);
                const bool loaded = saved && fresh
                    && static_cast<bool>(fresh.value().load_checkpoint_state(saved.value()));
                expect(static_cast<bool>(loaded), "WBR-01: pending source-change checkpoint loads");
                expect(static_cast<bool>(world.step(executor)), "WBR-01: boosting-source retirement refreshes fog");
                // V-15: the ramp-down service runs before the tick's releases, so the cell
                // is still held in this tick; the release shows at the next service.
                if (loaded) {
                    expect(static_cast<bool>(fresh.value().step(executor)), "WBR-01: pending restored fog invalidation runs");
                    expect(fresh.value().state_sha256() == world.state_sha256()
                        && fresh.value().snapshot()->sha256() == world.snapshot()->sha256(),
                        "WBR-01: checkpoint preserves the old fog cache until the pending source event commits");
                }
                expect(static_cast<bool>(world.step(executor)), "WBR-01: the service after the release commits");
                expect(world.fog_cells()->values(0)[10 * 256 + 24] != 255,
                    "WBR-01: losing a boosting source releases its stationary outer circle");
            }
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "WBR-01: reveal source lifecycle is equal on 1/2/4/8 workers");
        }
    }
}

void test_held_reveal_upgrades() {
    // WBR-01, WST-03, WBR-05 (#10845): a purchased sensor card changes its buyer's reveal range (its allies' too when
    // authored) from the tick it completes, until a successor replaces it or its station dies.
    constexpr tactical::TypeId viewer = 20, first_card = 90, second_card = 91, allied_card = 92;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto initial = setup();
        initial.players.push_back({3, 0, rebel, tactical::player_flag_commandable});
        initial.units.push_back({10, viewer, human, at(0, 0)});
        initial.units.push_back({11, viewer, 3, at(1000, 0)});
        initial.units.push_back({12, viewer, ai, at(2000, 0)});
        tactical::TacticalContent content;
        content.sensors = {{viewer, units(100)}, {station_type, units(200)}};
        tactical::DurabilityProfile station; station.type_id = station_type; station.max_hull = units(100);
        content.durability.profiles = {station};
        tactical::FogRules fog;
        fog.map_left = units(-100); fog.map_top = units(100); fog.cell_size = units(10);
        fog.cells_wide = 256; fog.cells_tall = 32; fog.service_period = 1; fog.ramp_down_step = 238;
        content.fog = fog;
        content.economy = rules();
        content.economy.income.clear();
        content.economy.players.push_back({3, units(6000), 20, false, Fixed{}});
        for (auto& menu : content.economy.menus) {
            menu.options.clear();
            for (const auto type : {first_card, second_card, allied_card})
                menu.options.push_back({type, tactical::BuildKind::upgrade, tactical::BuildQueue::upgrades, units(100), 5, 5, 0, true});
        }
        for (const auto type : {first_card, second_card, allied_card}) {
            tactical::CommandBonusProfile row;
            row.type = type; row.battlefield = true; row.all_allies = type == allied_card;
            row.bonus.stacking_category = type == allied_card ? 1U : 0U;
            row.reveal_delta = Fixed::from_raw(type == first_card ? one / 2 : type == second_card ? one : -one / 4);
            content.economy.command_bonuses.push_back(row);
            tactical::UpgradeProfile card; card.type = type;
            if (type == second_card) card.removes_previous = first_card;
            content.economy.upgrades.push_back(card);
        }
        auto made = tactical::TacticalSession::create(initial, content);
        expect(static_cast<bool>(made), "WBR-01 held: session creates");
        if (!made) continue;
        auto world = std::move(made).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        std::vector<tactical::PlayerCommand> sealed; // the command log a restored battle is given first
        const auto submit = [&](const tactical::PlayerCommand& command) {
            sealed.push_back(command);
            return static_cast<bool>(world.submit(command));
        };
        // Every tick also runs from a checkpoint of the tick before it.
        const auto advance = [&](const unsigned ticks) {
            for (unsigned tick = 0; tick < ticks; ++tick) {
                const auto saved = world.save_checkpoint_state();
                auto fresh = tactical::TacticalSession::create(initial, content);
                bool loaded = saved && fresh;
                if (loaded) for (const auto& command : sealed) loaded = loaded && static_cast<bool>(fresh.value().submit(command));
                loaded = loaded && static_cast<bool>(fresh.value().load_checkpoint_state(saved.value()));
                expect(loaded, "WBR-01 held: every tick saves and loads");
                const bool stepped = static_cast<bool>(world.step(executor));
                expect(stepped, "WBR-01 held: tick commits");
                if (!loaded || !stepped) return false;
                expect(static_cast<bool>(fresh.value().step(executor)) && fresh.value().state_sha256() == world.state_sha256()
                    && fresh.value().snapshot()->sha256() == world.snapshot()->sha256(),
                    "WBR-01 held: a restored battle continues like the uninterrupted one");
                hashes.push_back(world.state_sha256()); hashes.push_back(world.snapshot()->sha256());
            }
            return true;
        };
        const auto ranges = [&](const std::int64_t buyer, const std::int64_t ally) {
            const auto view = world.snapshot();
            const auto range = [&](const sim::EntityId id) { return instance(*view, id)->reveal_range; };
            return range(10) == units(buyer) && range(11) == units(ally) && range(12) == units(100);
        };
        const auto seen = [&](const std::int64_t x) {
            return world.fog_cells()->values(0)[10 * 256 + static_cast<std::size_t>((x + 100) / 10)] == 255;
        };
        const auto purchase = [&](const std::uint64_t sequence, const tactical::TypeId type) {
            expect(submit(buy(world.completed_tick(), human, sequence, human_station, type)),
                "WBR-01 held: card purchase submits");
        };
        purchase(0, first_card);
        if (!advance(3)) continue;
        expect(ranges(100, 100) && !seen(140), "WBR-01 held: a queued card has no effect");
        if (!advance(7)) continue;
        expect(ranges(150, 100), "WBR-01 held: the completed card serves its buyer alone");
        expect(seen(140) && !seen(180), "WBR-01 held: the stationary viewer's fog circle grows with the card");
        purchase(1, allied_card);
        if (!advance(10)) continue;
        expect(ranges(125, 75), "WBR-01 held: categories add and Apply_To_All_Allies reaches the ally, not the enemy");
        purchase(2, second_card);
        if (!advance(10)) continue;
        expect(ledger(world, human)->completed.size() == 2, "WPR-22: the second level replaces the first");
        expect(ranges(175, 75), "WBR-01 held: the successor's contribution replaces its predecessor's");
        expect(seen(160), "WBR-01 held: the successor widens the fog circle");
        expect(submit({{world.completed_tick(), ai, 0}, {human_station},
            tactical::DamagePayload{units(200), tactical::no_hardpoint}}), "WBR-05 held: lethal station damage submits");
        if (!advance(10)) continue;
        expect(instance(*world.snapshot(), human_station) == nullptr && ledger(world, human)->completed.empty(),
            "WBR-05 held: the station and its cards are gone");
        expect(ranges(100, 100), "WBR-05 held: losing the holder removes every contribution");
        expect(!seen(140) && !seen(160), "WBR-05 held: the wider circle is released");
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "WBR-01 held: the card lifecycle is equal on 1/2/4/8 workers");
    }
}

void test_held_bounty_upgrades() {
    // WGCH-65/164, WGP-189 (#10850): in a space skirmish a purchased bounty card pays its buyer, who may use an ally's
    // station, for each hostile final blow of its team against an authored faction, until the holder dies.
    constexpr tactical::TypeId victim = 20, card_type = 90;
    constexpr tactical::PlayerId ally = 3;
    std::vector<std::string> reference;
    for (const bool all_allies : {false, true}) {
        reference.clear();
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.players.push_back({ally, 0, rebel, tactical::player_flag_commandable});
            for (const auto id : {10U, 11U, 12U}) initial.units.push_back({id, victim, ai, at(1000, 100 * id)});
            initial.units.push_back({13, victim, human, at(0, 1000)});
            tactical::TacticalContent content;
            content.sensors = {{station_type, units(20000)}};
            for (const auto type : {victim, station_type}) {
                tactical::DurabilityProfile body; body.type_id = type; body.max_hull = units(100);
                content.durability.profiles.push_back(body);
            }
            content.economy = rules();
            content.economy.income.clear();
            content.economy.players.push_back({ally, units(6000), 20, false, Fixed{}});
            for (auto& menu : content.economy.menus)
                menu.options = {{card_type, tactical::BuildKind::upgrade, tactical::BuildQueue::upgrades, units(100), 5, 5, 0, true}};
            tactical::UpgradeProfile card; card.type = card_type;
            card.purchase_only_bounties = true;
            card.bounties.push_back({Fixed::from_raw(one / 4), 1, {empire}, all_allies});
            content.economy.upgrades = {card};
            content.economy.bounty_values = {{victim, units(50)}}; // a quarter is 12.5, paid as 13
            auto made = tactical::TacticalSession::create(initial, content);
            expect(static_cast<bool>(made), "WGCH-164 space: session creates");
            if (!made) continue;
            auto world = std::move(made).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            std::vector<tactical::PlayerCommand> sealed; // the command log a restored battle is given first
            const auto submit = [&](const tactical::PlayerCommand& command) {
                sealed.push_back(command);
                return static_cast<bool>(world.submit(command));
            };
            const auto advance = [&](const unsigned ticks) {
                for (unsigned tick = 0; tick < ticks; ++tick) {
                    const auto saved = world.save_checkpoint_state();
                    auto fresh = tactical::TacticalSession::create(initial, content);
                    bool loaded = saved && fresh;
                    if (loaded) for (const auto& command : sealed) loaded = loaded && static_cast<bool>(fresh.value().submit(command));
                    loaded = loaded && static_cast<bool>(fresh.value().load_checkpoint_state(saved.value()));
                    const bool stepped = static_cast<bool>(world.step(executor));
                    expect(loaded && stepped, "WGCH-164 space: every tick saves, loads and commits");
                    if (!loaded || !stepped) return false;
                    expect(static_cast<bool>(fresh.value().step(executor)) && fresh.value().state_sha256() == world.state_sha256()
                        && ledger(fresh.value(), ally)->collected_bounty == ledger(world, ally)->collected_bounty,
                        "WGCH-164 space: a restored battle pays like the uninterrupted one");
                    hashes.push_back(world.state_sha256()); hashes.push_back(world.snapshot()->sha256());
                }
                return true;
            };
            std::uint64_t sequence = 0;
            const auto kill = [&](const tactical::PlayerId killer, const sim::EntityId id) {
                expect(submit({{world.completed_tick(), killer, sequence++}, {id},
                    tactical::DamagePayload{units(200), tactical::no_hardpoint}}), "WGCH-65 space: lethal damage submits");
                return advance(3);
            };
            const auto balances = [&](const std::int64_t mine, const std::int64_t allied, const std::int64_t hostile) {
                return ledger(world, human)->credits == units(mine) && ledger(world, ally)->credits == units(allied)
                    && ledger(world, ai)->credits == units(hostile);
            };
            // SSU-03: before space bounty sales, the same script-created upgrade had no bounty rows.
            auto legacy = content;
            legacy.economy.upgrades.front().bounties.clear();
            legacy.economy.upgrades.front().purchase_only_bounties = false;
            legacy.economy.bounty_values.clear();
            for (auto& menu : legacy.economy.menus) menu.options.front().available = false;
            auto old = tactical::TacticalSession::create(initial, legacy);
            constexpr auto identity = tactical::script_creation_namespace | (7ULL << tactical::script_reference_member_bits);
            tactical::PlayerCommand create;
            create.key = {0, human, sequence++};
            create.payload = tactical::ScriptCreateObjectPayload{card_type, human, at(7, 8, 9), identity};
            const bool created = old && old.value().submit(create) && old.value().step(executor);
            expect(created, "SSU-03: direct creation with pre-sale rules");
            if (!created) continue;
            const auto save = old.value().save_checkpoint_state();
            auto resumed = tactical::TacticalSession::create(initial, content);
            const bool restored = save && resumed && resumed.value().submit(create)
                && resumed.value().load_checkpoint_state(save.value());
            expect(restored, "SSU-03: load the direct holding after the station starts selling its type");
            expect(submit(create), "SSU-03: direct creation submits alongside the sale");
            if (!advance(1)) continue;
            expect(restored && resumed.value().state_sha256() == world.state_sha256()
                && ledger(world, human)->completed.size() == 1
                && ledger(world, human)->completed.front().script_identity == identity,
                "SSU-03: both paths keep the same direct holding");
            if (!kill(human, 10)) continue;
            expect(balances(6000, 6000, 6000), "WGCH-164 space: direct creation pays no bounty");
            expect(submit(buy(world.completed_tick(), ally, sequence++, human_station, card_type)),
                "WPR-33: the ally buys at the shared station");
            if (!advance(10)) continue;
            expect(balances(6000, 5900, 6000) && ledger(world, ally)->completed.size() == 1, "WPR-22: the ally holds the card");
            if (!kill(human, 11)) continue;
            const std::int64_t shared = all_allies ? 13 : 0;
            expect(balances(6000 + shared, 5913, 6000) && ledger(world, ally)->collected_bounty == units(13),
                "WGCH-164 space: the buyer is paid, and its allies only with Apply_To_All_Allies");
            if (!kill(ai, 13)) continue;
            expect(balances(6000 + shared, 5913, 6000), "WGCH-65 space: the enemy's kill pays nobody");
            if (!kill(ai, human_station)) continue;
            expect(ledger(world, ally)->completed.empty(), "PU-19: the card goes with its station");
            if (!kill(human, 12)) continue;
            expect(balances(6000 + shared, 5913, 6000), "WGCH-164 space: a lost card pays nothing");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "WGCH-164 space: bounty payments are equal on 1/2/4/8 workers");
        }
    }
}

void test_neutral_reveal_content_resumes_like_uninterrupted() {
    // WBR-01 review: content with a command ledger but no nonzero player reveal row keeps no reveal cache, so a
    // battle resumed from a checkpoint and an uninterrupted one stay equal through later source events.
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        tactical::TacticalSetup initial;
        initial.players = {{1, 0, 1, 1}, {2, 1, 2, 1}, {3, 0, 1, 1}};
        initial.units = {{1, 10, 1, at(5000, 0)}, {10, 20, 1, at(0, 0)}, {11, 20, 3, at(1000, 0)}, {12, 20, 2, at(2000, 0)}};
        tactical::TacticalContent content;
        content.sensors = {{20, units(100)}};
        tactical::FogRules fog;
        fog.map_left = units(-100); fog.map_top = units(100); fog.cell_size = units(10);
        fog.cells_wide = 256; fog.cells_tall = 32; fog.service_period = 1; fog.ramp_down_step = 238;
        content.fog = fog;
        content.economy.players = {{1, units(100), 20}, {2, units(100), 20}, {3, units(100), 20}};
        tactical::CommandBonusProfile row;
        row.type = 10; row.bonus.stacking_category = 0; row.bonus.applicable = {10};
        row.battlefield = true; row.apply_to_self = true; row.all_allies = true; row.enabled_players = {1, 2, 3};
        content.economy.command_bonuses = {row}; // neutral: no reveal contribution
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto first = tactical::TacticalSession::create(initial, content);
        auto second = tactical::TacticalSession::create(initial, content);
        expect(static_cast<bool>(first) && static_cast<bool>(second), "WBR-01 resume: neutral-row sessions create");
        if (!first || !second) continue;
        auto uninterrupted = std::move(first).value();
        auto resumed = std::move(second).value();
        expect(static_cast<bool>(uninterrupted.step(executor)) && static_cast<bool>(resumed.step(executor)),
            "WBR-01 resume: first tick commits");
        const auto saved = resumed.save_checkpoint_state();
        auto fresh = tactical::TacticalSession::create(initial, content);
        expect(saved && fresh, "WBR-01 resume: checkpoint saves and the factory creates");
        if (!saved || !fresh) continue;
        auto restored = std::move(fresh).value();
        expect(static_cast<bool>(restored.load_checkpoint_state(saved.value())), "WBR-01 resume: checkpoint loads");
        expect(restored.state_sha256() == uninterrupted.state_sha256()
            && restored.snapshot()->sha256() == uninterrupted.snapshot()->sha256(),
            "WBR-01 resume: the restored battle equals the uninterrupted one");
        const auto same_fog = [&] {
            const auto left = restored.fog_cells()->values(0);
            const auto right = uninterrupted.fog_cells()->values(0);
            return std::equal(left.begin(), left.end(), right.begin(), right.end());
        };
        const auto both = [&](auto&& action) { return action(uninterrupted) && action(restored); };
        expect(both([&](auto& world) { return static_cast<bool>(world.stage_spawn({0, 10, 1, at(3000, 0)})); }),
            "WBR-01 resume: a source-type spawn stages on both");
        expect(both([&](auto& world) { return static_cast<bool>(world.step(executor)); }), "WBR-01 resume: spawn tick commits");
        expect(restored.state_sha256() == uninterrupted.state_sha256()
            && restored.snapshot()->sha256() == uninterrupted.snapshot()->sha256(),
            "WBR-01 resume: spawn leaves the restored and uninterrupted state equal");
        expect(same_fog(),
            "WBR-01 resume: the spawn leaves the same fog on both");
        expect(both([&](auto& world) { return static_cast<bool>(world.stage_remove(1)); }), "WBR-01 resume: removal stages on both");
        expect(both([&](auto& world) { return static_cast<bool>(world.step(executor)); }), "WBR-01 resume: removal tick commits");
        expect(restored.state_sha256() == uninterrupted.state_sha256()
            && restored.snapshot()->sha256() == uninterrupted.snapshot()->sha256(),
            "WBR-01 resume: removal leaves the restored and uninterrupted state equal");
        expect(same_fog(),
            "WBR-01 resume: the removal leaves the same fog on both");
        const std::vector<std::string> hashes{uninterrupted.state_sha256(), uninterrupted.snapshot()->sha256()};
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "WBR-01 resume: the resumed lifecycle is equal on 1/2/4/8 workers");
    }
}

void test_battlefield_special_weapon_sources() {
    // WBR-03: a live source that enables special weapons reaches its owner, and its allies with Apply_To_All_Allies;
    // removing the source removes the permission.
    for (const auto scenario : {0U, 1U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            tactical::TacticalSetup initial;
            initial.players = {{1, 0, 1, 1}, {2, 1, 2, 1}, {3, 0, 1, 1}};
            initial.units = {{1, 10, 1, at(5000, 0)}, {10, 20, 1, at(0, 0)}, {11, 20, 3, at(1000, 0)}, {12, 20, 2, at(2000, 0)}};
            tactical::TacticalContent content;
            content.sensors = {{20, units(100)}};
            content.economy.players = {{1, units(100), 20}, {2, units(100), 20}, {3, units(100), 20}};
            tactical::CommandBonusProfile row;
            row.type = 10; row.bonus.applicable = {10}; row.battlefield = true; row.apply_to_self = true;
            row.all_allies = scenario == 1; row.enabled_players = {1, 2, 3}; row.special_weapons = true;
            content.economy.command_bonuses = {row};
            auto made = tactical::TacticalSession::create(initial, content);
            expect(static_cast<bool>(made), "WBR-03: special-weapon source session creates");
            if (!made) continue;
            auto world = std::move(made).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto permission = [&](const std::size_t index) { return world.snapshot()->economy()[index].special_weapons_enabled; };
            expect(permission(0) && !permission(1) && permission(2) == (scenario == 1),
                "WBR-03: owner, and allies only with Apply_To_All_Allies; never an enemy");
            std::vector<std::string> hashes{world.state_sha256(), world.snapshot()->sha256()};
            {
                const auto saved = world.save_checkpoint_state();
                auto fresh = tactical::TacticalSession::create(initial, content);
                expect(saved && fresh, "WBR-03: checkpoint saves and the factory creates");
                if (saved && fresh) {
                    auto restored = std::move(fresh).value();
                    expect(static_cast<bool>(restored.load_checkpoint_state(saved.value())), "WBR-03: checkpoint loads");
                    expect(restored.state_sha256() == world.state_sha256() && restored.snapshot()->sha256() == world.snapshot()->sha256(),
                        "WBR-03: the restored ledger equals the live one");
                    expect(static_cast<bool>(world.stage_remove(1)) && static_cast<bool>(restored.stage_remove(1))
                        && static_cast<bool>(world.step(executor)) && static_cast<bool>(restored.step(executor)),
                        "WBR-03: source retirement commits on both");
                    expect(restored.state_sha256() == world.state_sha256(), "WBR-03: retirement leaves resumed and live state equal");
                }
                expect(!permission(0) && !permission(1) && !permission(2), "WBR-03: removing the source removes the permission");
                hashes.push_back(world.state_sha256());
            }
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "WBR-03: the source lifecycle is equal on 1/2/4/8 workers");
        }
    }
}

void test_reversed_battlefield_modifier() {
    // WBR-04: a reversed modifier adds nothing while its source stands and leaves its entries, for its owner or the
    // owner's allies, once the source is gone. The entries stay, also across a save.
    for (const bool all_allies : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            tactical::TacticalSetup initial;
            initial.players = {{1, 0, 1, 1}, {2, 1, 2, 1}, {3, 0, 1, 1}};
            initial.units = {{1, 10, 1, at(5000, 0)}, {2, 10, 1, at(6000, 0)}, {10, 20, 1, at(0, 0)}, {11, 20, 3, at(1000, 0)},
                {12, 20, 2, at(2000, 0)}};
            tactical::TacticalContent content;
            content.sensors = {{20, units(100)}};
            content.economy.players = {{1, units(100), 20}, {2, units(100), 20}, {3, units(100), 20}};
            tactical::CommandBonusProfile row;
            row.type = 10; row.bonus.applicable = {10}; row.battlefield = true; row.apply_to_self = true;
            row.all_allies = all_allies; row.enabled_players = {1, 2, 3}; row.special_weapons = true;
            row.reveal_delta = Fixed::from_raw(one / 2); row.ability_name = "farewell"; row.reverse = true;
            content.economy.command_bonuses = {row};
            auto made = tactical::TacticalSession::create(initial, content);
            expect(static_cast<bool>(made), "WBR-04: reversed-source session creates");
            if (!made) continue;
            auto world = std::move(made).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto effect = [&](const tactical::TacticalSession& battle, const bool applied) {
                const auto view = battle.snapshot();
                const auto range = [&](const sim::EntityId id) { return instance(*view, id)->reveal_range; };
                const auto boosted = units(150), plain = units(100);
                return view->economy()[0].special_weapons_enabled == applied && !view->economy()[1].special_weapons_enabled
                    && view->economy()[2].special_weapons_enabled == (applied && all_allies)
                    && range(10) == (applied ? boosted : plain) && range(11) == (applied && all_allies ? boosted : plain)
                    && range(12) == plain;
            };
            std::vector<std::string> hashes;
            const auto advance = [&] {
                expect(static_cast<bool>(world.step(executor)), "WBR-04: reversed-source tick commits");
                hashes.push_back(world.state_sha256()); hashes.push_back(world.snapshot()->sha256());
            };
            advance();
            expect(effect(world, false), "WBR-04: a standing reversed source adds nothing");
            expect(static_cast<bool>(world.stage_remove(1)), "WBR-04: source removal stages");
            advance();
            expect(effect(world, true), "WBR-04: the entries appear when the source is removed");
            const auto saved = world.save_checkpoint_state();
            auto fresh = tactical::TacticalSession::create(initial, content);
            expect(saved && fresh, "WBR-04: checkpoint saves and the factory creates");
            if (!saved || !fresh) continue;
            auto restored = std::move(fresh).value();
            expect(static_cast<bool>(restored.load_checkpoint_state(saved.value())), "WBR-04: checkpoint loads");
            expect(effect(restored, true) && restored.state_sha256() == world.state_sha256()
                && restored.snapshot()->sha256() == world.snapshot()->sha256(), "WBR-04: the entries survive a save");
            // The second source's entry has the same category and size, so the effect does not grow.
            expect(static_cast<bool>(world.stage_remove(2)) && static_cast<bool>(restored.stage_remove(2)),
                "WBR-04: the last source's removal stages on both");
            for (unsigned tick = 0; tick < 3; ++tick) {
                advance();
                expect(static_cast<bool>(restored.step(executor)) && restored.state_sha256() == world.state_sha256(),
                    "WBR-04: the resumed battle equals the uninterrupted one");
            }
            expect(effect(world, true) && effect(restored, true), "WBR-04: the entries never expire, and one category keeps one winner");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "WBR-04: the reversed lifecycle is equal on 1/2/4/8 workers");
        }
    }
}

void test_switched_battlefield_modifier() {
    // WBR-05 with WHD-05: the hardpoint a modifier is named by switches it for the type and owner when it is destroyed. A
    // reversed one has its effect while it is switched off. A modifier no hardpoint names keeps running.
    for (const auto scenario : {0U, 1U, 2U}) {
        const bool named = scenario != 2, reversed = scenario == 1;
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            tactical::TacticalSetup initial;
            initial.players = {{1, 0, 1, 1}, {2, 1, 2, 1}};
            initial.units = {{1, 10, 1, at(5000, 0)}, {10, 20, 1, at(0, 0)}};
            tactical::TacticalContent content;
            content.sensors = {{20, units(100)}};
            content.economy.players = {{1, units(100), 20}, {2, units(100), 20}};
            tactical::CommandBonusProfile row;
            row.type = 10; row.bonus.applicable = {10}; row.battlefield = true; row.apply_to_self = true;
            row.enabled_players = {1, 2}; row.special_weapons = true; row.reveal_delta = Fixed::from_raw(one / 2);
            row.ability_name = "scanner"; row.reverse = reversed;
            content.economy.command_bonuses = {row};
            tactical::DurabilityProfile health; health.type_id = 10; health.max_hull = units(1000);
            tactical::HardpointProfile point;
            point.destroyable = true; point.max_health = units(50); point.special_ability_name = "Scanner";
            health.hardpoints = {point};
            content.durability.profiles = {health};
            if (named) {
                tactical::UnitAbilityProfile handlers; handlers.type_id = 10; handlers.modifier_names = {"Scanner"};
                content.abilities.profiles = {handlers};
            }
            auto made = tactical::TacticalSession::create(initial, content);
            expect(static_cast<bool>(made), "WBR-05: switched-source session creates");
            if (!made) { std::cerr << made.error().message << '\n'; continue; }
            auto world = std::move(made).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto active = [&](const tactical::TacticalSession& battle, const bool on) {
                const auto view = battle.snapshot();
                return view->economy()[0].special_weapons_enabled == on && !view->economy()[1].special_weapons_enabled
                    && instance(*view, 10)->reveal_range == (on ? units(150) : units(100));
            };
            std::vector<std::string> hashes;
            const auto advance = [&] {
                expect(static_cast<bool>(world.step(executor)), "WBR-05: switched-source tick commits");
                hashes.push_back(world.state_sha256()); hashes.push_back(world.snapshot()->sha256());
            };
            advance();
            expect(active(world, !reversed), "WBR-05: the modifier runs while its hardpoint stands");
            expect(static_cast<bool>(world.submit({{world.completed_tick(), 1, 0}, {1}, tactical::DamagePayload{units(50), 0}})),
                "WBR-05: hardpoint damage submits");
            advance();
            expect(active(world, scenario != 0), "WBR-05: destroying the named hardpoint switches the modifier in the same tick");
            const auto saved = world.save_checkpoint_state();
            auto fresh = tactical::TacticalSession::create(initial, content);
            expect(saved && fresh && static_cast<bool>(fresh.value().load_checkpoint_state(saved.value())),
                "WBR-05: switched checkpoint loads");
            if (!saved || !fresh) continue;
            expect(active(fresh.value(), scenario != 0) && fresh.value().state_sha256() == world.state_sha256(),
                "WBR-05: the switched state survives a save");
            // WHD-05: the birth of a type with the named hardpoint unlocks it for the owner; both sources run again.
            expect(static_cast<bool>(world.stage_spawn({0, 10, 1, at(6000, 0)}))
                && static_cast<bool>(fresh.value().stage_spawn({0, 10, 1, at(6000, 0)})), "WBR-05: a new source stages");
            advance();
            expect(static_cast<bool>(fresh.value().step(executor)) && fresh.value().state_sha256() == world.state_sha256(),
                "WBR-05: the resumed battle equals the uninterrupted one");
            expect(active(world, !reversed), "WBR-05: running again puts the modifier back, and takes a reversed one's entries out");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "WBR-05: the switched lifecycle is equal on 1/2/4/8 workers");
        }
    }
}

void test_upgrade_enables_battlefield_modifier() {
    // WBR-05 with WRB-05: a modifier that starts off does nothing until a completed upgrade enables it for its type.
    for (const bool applicable : {true, false}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto economy = rules(5000, 20);
            tactical::CommandBonusProfile row;
            row.type = station_type; row.bonus.applicable = {station_type}; row.battlefield = true; row.apply_to_self = true;
            row.enabled_players = {human, ai}; row.special_weapons = true; row.ability_name = "scanner"; row.initially_enabled = false;
            economy.command_bonuses = {row};
            tactical::UpgradeProfile upgrade; upgrade.type = upgrade_type;
            upgrade.ability_enables = {{"scanner", {applicable ? station_type : ship_type}, false}};
            economy.upgrades = {upgrade};
            for (auto& menu : economy.menus)
                menu.options.back() = {upgrade_type, tactical::BuildKind::upgrade, tactical::BuildQueue::upgrades, units(100), 5, 5, 0, true};
            auto made = session(economy, motion());
            if (!made) continue;
            auto world = std::move(*made);
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto permission = [&](const std::size_t index) { return world.snapshot()->economy()[index].special_weapons_enabled; };
            expect(!permission(0) && !permission(1), "WBR-05: a modifier that starts off adds nothing");
            expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, upgrade_type))), "WBR-05: the enabling upgrade is bought");
            std::vector<std::string> hashes;
            for (unsigned tick = 0; tick < 10; ++tick) {
                expect(static_cast<bool>(world.step(executor)), "WBR-05: upgrade tick commits");
                hashes.push_back(world.state_sha256()); hashes.push_back(world.snapshot()->sha256());
                const auto& held = world.ledgers().front().completed;
                expect(permission(0) == (applicable && !held.empty()) && !permission(1),
                    "WBR-05: the upgrade switches the modifier on in the tick it completes, for its holder and type alone");
            }
            expect(!world.ledgers().front().completed.empty(), "WBR-05: the enabling upgrade completed");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "WBR-05: the upgrade path is equal on 1/2/4/8 workers");
        }
    }
}

} // namespace

using namespace economy_test_support;

int main(const int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--vertical-arrival-blocker") {
        test_vertical_arrival_blocker();
        return failures == 0 ? 0 : 1;
    }
    expect(tactical::reinforcement_prevention_blocks(at(0, 0), units(5), at(2, 3, 1000)),
        "WR-22: prevention is planar and rejects the circle interior");
    expect(!tactical::reinforcement_prevention_blocks(at(0, 0), units(5), at(3, 4)),
        "WR-22: equality at a prevention radius is allowed");
    expect(!tactical::reinforcement_prevention_blocks(at(0, 0), Fixed{}, at(0, 0)),
        "WR-22: a nonpositive radius never blocks");
    const std::optional<std::array<Fixed, 4>> bounds{{units(-10), units(-20), units(10), units(20)}};
    expect(tactical::reinforcement_inside_bounds(bounds, at(-10, 20)), "WR-23: playable bounds include equality");
    expect(!tactical::reinforcement_inside_bounds(bounds, at(11, 0)), "WR-23: outside playable bounds is refused");
    test_battlefield_reveal_sources();
    test_held_reveal_upgrades();
    test_held_bounty_upgrades();
    test_battlefield_special_weapon_sources();
    test_reversed_battlefield_modifier();
    test_switched_battlefield_modifier();
    test_upgrade_enables_battlefield_modifier();
    test_neutral_reveal_content_resumes_like_uninterrupted();
    test_controller_respawn_attribution();
    test_controller_output_attribution();
    test_controller_shared_economy();
    test_roster_gate();
    test_arrival_table();
    test_opening_arrival();
    test_income();
    test_upgrade_income();
    test_upgrade_income_sharing();
    test_upgrade_income_locks();
    test_upgrade_replacement();
    test_credit_adjustments();
    test_team_production();
    test_losing_team_bonus();
    test_buy();
    test_free_forces_population();
    test_credit_grant();
    test_refusals();
    test_cancel();
    test_cancel_entry();
    test_station_lost();
    test_pay_as_you_go();
    test_reinforce_ship();
    test_script_change_owner_population();
    test_reinforced_carrier();
    test_arrival_hits();
    test_arrival_services();
    test_paused_frame_reinforcement();
    test_paused_frame_checkpoint();
    test_live_paused_frame_reinforcement();
    test_paused_frame_widens_drop_area();
    test_paused_frame_reveal_follows_story_ally();
    test_story_reinforcement_block();
    test_arrival_widens_drop_area();
    test_script_reveal_switch();
    test_pending_victory_reinforcement();
    test_arrival_lane_sweep();
    test_arrival_tracking_frames();
    test_fixed_spot_verdict_is_stable();
    test_reinforce_population_allowance();
    test_reinforce_refusals();
    test_obey_rules_creation();
    test_obey_rules_cap_wait();
    test_obey_rules_without_account();
    test_script_creation_population();
    test_obey_rules_faction_cap();
    test_reinforce_unit_polls();
    test_reinforce_unit_poll_rounds();
    test_reinforce_unit_arrival();
    test_departure_flight();
    test_reinforce_unit_poll_refusals();
    test_arrival_placement();
    test_vertical_arrival_blocker();
    test_determinism();
    test_economy_load_boundaries();
    test_economy_load_degradation();
    test_validation();
    test_reserved_reinforcement();
    test_campaign_reserve_publication();
    test_company_birth_transaction();
    test_rotated_reinforcement();
    test_battle_complete();
    if (failures != 0) {
        std::cerr << failures << " economy check(s) failed\n";
        return 1;
    }
    std::cout << "economy contracts passed\n";
    return 0;
}
