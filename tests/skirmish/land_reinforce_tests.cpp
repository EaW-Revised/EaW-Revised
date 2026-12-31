// LC-42..53 (#5894): land reinforcement points, capture, the population cap and the landing of a bought company.
// Synthetic content on a plain field; the stock-map witness is in land_start_tests (installed).
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/core/object_type_crc.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/presentation/live/land_transport.hpp"
#include "eawr/presentation/space/snapshot_index.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/sim/tactical/fog_cells.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/skirmish/land_fog.hpp"
#include "land_test_support.hpp"
#include "../support/reverse_partition_executor.hpp"
#include "../../src/sim/tactical/checkpoint_access_internal.hpp"
#include "../../src/sim/tactical/session_cmd.hpp"
#include "../../src/sim/tactical/session_land_sites.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
using Bytes = std::vector<std::uint8_t>;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
template <class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
void must(core::Result<void> result) { if (!result) throw std::runtime_error(result.error().message); }

constexpr TypeId company_type = 11, member_type = 12, start_company_type = 13, station_type = 21, point_type = 60, shield_type = 61;
constexpr PlayerId neutral_player = 3;

struct Mode {
    bool multiplayer{true}, use_points{true};
    PlayerId defender{};
    std::int64_t cap{3};               // the faction curve at the lobby's player count
    std::uint32_t population{2};       // Population_Value of the company
    std::uint32_t members{1};
    std::uint32_t start_population{0}; // Population_Value of the company the start squads come from (LR-STARTPOP)
    bool fight{false};                  // armed members, a victory condition, and a station and a squad for the second player
    bool free_garrison{false};          // the start squads are the players' free garrison (free starting units on)
    bool second_start_last{false};      // one more start squad, of player 2, placed after every other id (it is the LAST start company)
};
struct Scene { TacticalSetup setup; TacticalContent content; };

// Two squads of player 1 and one of player 2, a station, two neutral points and an enemy prevention source:
//   1 squad of player 1 on the first point; 2 squad of player 2 and 3 squad of player 1 both on the second point (a contest);
//   4 player 1's station; 5 first point (300,300); 6 second point (700,300); 7 player 2's prevention source (300,600).
Scene make_scene(const std::shared_ptr<const LandTerrain>& terrain, const Mode& mode) {
    Scene result;
    auto& content = result.content;
    content.domain = BattleDomain::land; content.land_terrain = terrain;
    content.land.clear_bit = clear;
    content.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    const auto bind = [&](const TypeId type, const std::uint32_t population, const std::uint32_t member_count) {
        LandCompanyBinding binding;
        binding.type = type; binding.company.id = "synthetic-company-" + std::to_string(type);
        binding.company.team_max_speed = whole(60); binding.company.max_squad_size = member_count;
        binding.company.team_collision_class = units::LandCollisionGroup::infantry;
        binding.company.population_value = population;
        // LR5-09: a 30-frame landing clip at 30 frames a second; no takeoff clip (the record ends with the finalize step).
        binding.company.landing.present = true; binding.company.landing.type = "synthetic-transport";
        binding.company.landing.landing_clip_frames = 30; binding.company.landing.landing_clip_fps = whole(30);
        binding.effective_team_max_speed = whole(60);
        binding.formation_spacing = Fixed::from_ratio(1, 5).value();
        for (std::uint32_t i = 0; i < member_count; ++i) {
            units::LandCompanyMember member;
            member.type = "synthetic-member"; member.kind = units::LandObjectKind::infantry;
            member.create_team = true; member.movement_class = "walker"; member.max_speed = whole(80);
            member.locomotor = "synthetic-walking";
            binding.company.members.push_back(member);
            binding.members.push_back({member_type, {whole(80), whole(120), whole(150), whole(2), whole(1), false,
                units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
        }
        content.land.companies.push_back(std::move(binding));
    };
    bind(company_type, mode.population, mode.members);
    bind(start_company_type, mode.start_population, 1);
    content.land.point_objects = {station_type, point_type, shield_type};
    auto& rules = content.land.reinforcement;
    rules.enabled = true; rules.multiplayer = mode.multiplayer; rules.use_points = mode.use_points;
    rules.defender = mode.defender; rules.max_ground_forces = 5;
    rules.delay_frames = 90; rules.unload_frames = 20;
    rules.points = {{point_type, whole(250)}};
    rules.capacities = {{point_type, 4}};
    rules.preventions = {{shield_type, whole(100), false}};
    rules.caps = {{1, mode.cap}, {2, mode.cap}};
    auto& economy = content.economy;
    economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    StationMenu menu; menu.station = station_type; menu.faction = 1;
    BuildOption option; option.type = company_type; option.kind = BuildKind::unit; option.queue = BuildQueue::units;
    option.price = whole(100); option.build_frames = option.ai_build_frames = 10; option.available = true;
    menu.options = {option};
    economy.menus = {menu};
    if (mode.fight) { auto second = menu; second.faction = 2; economy.menus.push_back(second); }
    economy.pads.neutral = neutral_player;
    economy.pads.capture = {{point_type, whole(100), whole(2), {1, 2, 3}, false, false, false}};
    auto& setup = result.setup;
    setup.domain = BattleDomain::land; setup.seed = 49; setup.content_identity[0] = 7;
    setup.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}, {neutral_player, 3, 3, 0}};
    const auto place = [&](sim::EntityId id, TypeId type, PlayerId owner, std::int64_t x, std::int64_t y) {
        UnitState unit; unit.entity_id = id; unit.type_id = type; unit.owner = owner;
        unit.position = {whole(x), whole(y), {}};
        setup.units.push_back(unit);
    };
    place(1, start_company_type, 1, 300, 330);
    place(2, start_company_type, 2, 700, 270);
    place(3, start_company_type, 1, mode.fight ? 100 : 700, mode.fight ? 700 : 340);
    place(4, station_type, 1, 100, 100);
    place(5, point_type, neutral_player, 300, 300);
    place(6, point_type, neutral_player, 700, 300);
    place(7, shield_type, 2, 300, 600);
    if (mode.second_start_last) place(9, start_company_type, 2, 900, 700);
    if (mode.free_garrison) {
        // LC-104: the start companies are the player's free garrison, registered by company id until the start creates members.
        setup.free_garrisons = {{1, 600, {start_company_type, start_company_type}, {1, 3}},
            {2, 600, {start_company_type}, mode.second_start_last ? std::vector<sim::EntityId>{2, 9} : std::vector<sim::EntityId>{2}}};
    }
    if (mode.fight) {
        place(8, station_type, 2, 900, 100);
        // One shot kills a member (hull 4, damage 4); the range keeps every squad out of reach at the start.
        content.victory.condition = VictoryCondition::all_enemy_units_destroyed;
        content.victory.relevant_types = {company_type, start_company_type};
        content.victory.contenders = {1, 2}; content.victory.controlled_players = {1, 2}; content.victory.installed_players = {1, 2};
        DamageRules damage;
        damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1;
        damage.armor_mods = {whole(1)}; content.durability.damage = damage;
        DurabilityProfile health;
        health.type_id = member_type; health.max_hull = whole(4); health.allow_diminishing_firepower = false;
        content.durability.profiles.push_back(health);
        CombatProfile gun;
        gun.type_id = member_type; gun.max_attack_distance = whole(300); gun.living_projectile_collision = true;
        gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
        WeaponProfile weapon;
        weapon.range = whole(300); weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
        weapon.pulse_count = 1;
        ShotProfile shot; shot.damage = whole(4); shot.speed = whole(20); shot.max_travel = whole(600);
        weapon.shot = shot; gun.weapons.push_back(weapon); content.combat.profiles.push_back(gun);
        content.combat.footprints.push_back({member_type, whole(2), whole(2), whole(2)});
    }
    return result;
}

Bytes checkpoint_bytes(const TacticalSession& session) {
    return take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
        checkpoint::default_seats(session.record().setup), checkpoint::tactical_identities(session.record().setup.content_identity)));
}
checkpoint::TacticalSessionFactory factory(const TacticalContent& tables) {
    return [&tables](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, tables); };
}

struct Reinforce {
    std::uint64_t tick{};
    std::uint64_t sequence{};
    std::int64_t x{}, y{};
    RejectReason expected{RejectReason::none};
    PlayerId player{1};
};
struct Run {
    Bytes state, checkpoint;
    std::map<std::uint64_t, RejectReason> outcome;      // by command sequence
    std::uint64_t unloaded_frame{};
    sim::EntityId landed{};
    std::size_t objects_before_landing{}, objects_after_landing{};
    PlayerId point_owner_before{}, point_owner_after{}, contested_owner{};
    std::size_t pool_after_buys{};
    std::vector<TacticalSession::LandLandingView> landings_at_accept;
    bool controllable{}, moved{}, restored_mid_landing{};
};

// The scripted run: two purchases, then the reinforcement commands of the script; checkpoints inside the landing.
Run run(const Scene& scene, const std::vector<Reinforce>& script, const std::uint64_t frames,
    const sim::PartitionExecutor& executor, const bool restore) {
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    must(session.submit({{0, 1, 2}, {4}, BuyPayload{company_type}}));
    for (const auto& command : script)
        must(session.submit({{command.tick, command.player, command.sequence}, {},
            ReinforcePayload{company_type, {whole(command.x), whole(command.y), {}}}}));
    const auto identities = checkpoint::tactical_identities(scene.setup.content_identity);
    Run result;
    for (std::uint64_t tick = 0; tick < frames; ++tick) {
        const auto stepped = take(session.step(executor));
        for (const auto& event : stepped.snapshot->events()) {
            if ((event.kind == EventKind::order_accepted || event.kind == EventKind::order_rejected) && event.sequence >= 100)
                result.outcome[event.sequence] = event.reason;
            if (event.kind == EventKind::reinforcement_unloaded && result.landed == 0) {
                result.unloaded_frame = event.tick; result.landed = event.unit;
                result.objects_after_landing = session.units().size();
                // LC-31: a landed body counts as moved, so it may turn to a target it finds.
                bool walked = false;
                for (const auto& member : session.land_movement()->members())
                    if (session.land_movement()->squads()[member.squad].object == event.unit) walked = member.progress > 0;
                expect(walked, "a body that came off a transport has moved");
            }
        }
        const auto completed = tick + 1;
        if (completed == 59) result.point_owner_before = session.unit_state(5)->owner;
        if (completed == 60) result.point_owner_after = session.unit_state(5)->owner;
        if (completed == 120) result.contested_owner = session.unit_state(6)->owner;
        if (completed == 40) {
            result.pool_after_buys = session.ledgers()[0].pool.size();
            result.objects_before_landing = session.units().size();
        }
        if (restore && (completed == 80 || completed == 150 || completed == 233 || completed == 234 || completed == 250)) {
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), executor));
            result.restored_mid_landing = result.restored_mid_landing
                || (completed == 150 && !session.land_landings().empty());
            expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved,
                "a land checkpoint before, inside and after a landing restores byte for byte");
            expect(resumed.session.land_movement()->checkpoint() == session.land_movement()->checkpoint(),
                "start and landed companies sharing a member type retain their own grids");
            session = std::move(resumed.session);
        }
    }
    result.state = session.canonical_state_bytes();
    result.checkpoint = checkpoint_bytes(session);
    return result;
}

// The stock script of the multiplayer cap: capture finishes on frame 60; frames 70..73 probe the geometry and the cap.
std::vector<Reinforce> geometry_script(const RejectReason second) {
    return {
        {40, 100, 550, 300, RejectReason::no_population_room},   // no captured point yet: the cap is zero
        {70, 101, 551, 300, RejectReason::invalid_position},     // 251 from the point: outside the enabling radius
        {71, 102, 300, 501, RejectReason::invalid_position},     // 99 from the enemy source: strictly inside the prevention radius
        {72, 103, 550, 300, RejectReason::none},                 // exactly 250 from the point: enabled (inclusive)
        {73, 104, 300, 500, second},                              // exactly 100 from the source: allowed; the cap decides
        {240, 105, 550, 330, RejectReason::no_population_room},  // after the landing: its company still counts
    };
}

void check_outcomes(const Run& result, const std::vector<Reinforce>& script, const char* label) {
    for (const auto& command : script) {
        const auto found = result.outcome.find(command.sequence);
        const bool ok = found != result.outcome.end() && found->second == command.expected;
        if (!ok) std::cerr << label << ": command " << command.sequence << " expected " << static_cast<int>(command.expected)
            << " got " << (found == result.outcome.end() ? -1 : static_cast<int>(found->second)) << '\n';
        expect(ok, label);
    }
}

// A four-member company of squad size two (two groups), with an optional takeoff clip of 30 frames at 30 a second.
Scene make_two_group_scene(const std::shared_ptr<const LandTerrain>& terrain, const bool takeoff, const bool fight = false) {
    Mode four; four.members = 4; four.cap = 4; four.fight = fight;
    auto scene = make_scene(terrain, four);
    for (auto& binding : scene.content.land.companies) if (binding.type == company_type) {
        binding.company.max_squad_size = 2;
        if (takeoff) { binding.company.landing.takeoff_clip_frames = 30; binding.company.landing.takeoff_clip_fps = whole(30); }
    }
    return scene;
}

// LR5-05..18: read the same bounded history as the viewer, after the world
// has already finished takeoff. Preview and rejected requests supply no rows.
void live_landing_contracts(const std::shared_ptr<const LandTerrain>& terrain) {
    using Phase = platform::LiveLandLanding::Phase;
    auto scene = make_two_group_scene(terrain, true);
    auto& transport = scene.content.land.companies.front().company.landing;
    transport.model = "synthetic-lander.alo";
    transport.hover_offset = whole(7);
    transport.landing_clip_frames = 60; // different from the one-second phase's logical length
    transport.landing_clip_fps = whole(60);
    scene.content.economy.players.front().reinforcement_yaw = whole(90);
    // Keep squad 1 inside the first capture circle and all drop slots inside its sight (LC-43).
    scene.setup.units.front().position.x = whole(370);
    // One fog cell per terrain sample tiles both axes exactly on the rectangular field.
    scene.content.fog = take(skirmish::land_fog_rules(terrain->width(), terrain->height(), terrain->spacing(),
        terrain->spacing(), whole(6)));
    SensorProfile sensor;
    sensor.type_id = member_type;
    sensor.reveal_range = whole(160);
    scene.content.sensors.push_back(sensor);
    const auto run_live = [&](const std::optional<PlayerId> player) {
        platform::LiveSession::Options options;
        options.pacing = platform::LiveSession::Pacing::driven;
        options.land_landing_player = player;
        options.fog_player = player.value_or(1); // the unbound observer watches the owner's perspective
        options.history = 330;
        auto live = take(platform::LiveSession::start(scene.setup, scene.content, options));
        must(live->submit({1, {4}, BuyPayload{company_type}, 0}));
        const ReinforcePayload drop{company_type, {whole(480), whole(300), {}}};
        must(live->submit({1, {}, drop, 40})); // before capture
        must(live->submit({1, {}, drop, 72}));
        // Player 2 starts outside sight of the drop. Approach only after the first group exists.
        must(live->submit({2, {2}, MovePayload{{whole(540), whole(300), {}}}, 215}));
        live->advance_to(330);
        testing::require(live->wait_for(330, std::chrono::seconds(30)), "live landing completes");
        live->stop();
        return live;
    };
    const auto live = run_live(1);
    const auto owner = live->land_motion_after(0);
    testing::require(owner.size() == 330 && !live->tick_hashes().empty(), "owner history and hashes are retained");
    // The pane reads the ledger's completed tick, even if the presented pose
    // is still on the previous side of admission or handoff.
    for (const auto tick : {41U, 72U, 73U, 163U, 213U, 233U, 252U, 253U, 283U}) {
        const auto snapshot = live->snapshot_at(tick);
        testing::require(snapshot && !snapshot->economy().empty(), "landing tick has an economy snapshot");
        const auto& account = snapshot->economy().front();
        const auto reserved = live->land_reserved_population_at(tick, 1, scene.content.land);
        expect(account.player == 1 && account.population == (tick >= 253 ? 2U : 0U)
            && reserved == (tick > 72 && tick < 253 ? 2U : 0U),
            "refusal leaves no charge, every hold reserves once and departure uses only survivor shares");
    }
    expect(live->land_reserved_population_at(73, 2, scene.content.land) == 0
        && live->land_reserved_population_at(331, 1, scene.content.land) == 0,
        "no reservation from a different owner or a missing tick");
    // Frame N is published at completed tick N + 1. Check both edges of every phase and hold.
    for (const auto& frame : owner) {
        const auto tick = frame.tick;
        if (tick <= 72 || tick > 282) {
            expect(frame.landings.empty(), "no early or stale owner status");
            continue;
        }
        testing::require(frame.landings.size() == 1, "one admitted landing throughout its lifetime");
        const auto& row = frame.landings.front();
        const auto phase = tick <= 162 ? Phase::waiting : tick <= 192 ? Phase::landing
            : tick <= 252 ? Phase::unloading : Phase::departing;
        expect(row.owner == 1 && row.phase == phase && row.groups_done == (tick <= 212 ? 0U : tick <= 232 ? 1U : 2U),
            "owner status follows the exact simulation phase and group commits");
    }
    for (const auto& player : {std::optional<PlayerId>{2}, std::optional<PlayerId>{}}) {
        const auto other = run_live(player);
        expect(other->land_reserved_population_at(73, 1, scene.content.land) == 0,
            "another seat and an unbound observer cannot read the owner's reservation");
        const auto history = other->land_motion_after(0);
        expect(history.size() == 330 && std::all_of(history.begin(), history.end(),
            [](const auto& frame) { return frame.landings.empty(); }),
            "another player and an unbound feed receive no private landing history");
        expect(other->tick_hashes() == live->tick_hashes(), "the landing reader never changes the run");
        presentation::space::SnapshotIndex observer;
        const auto seat = player.value_or(1);
        sim::EntityId hidden{};
        bool revealed = false;
        for (const auto& frame : history) {
            const auto snapshot = other->snapshot_at(frame.tick);
            const auto fog = other->fog_at(frame.tick);
            testing::require(snapshot && snapshot->completed_tick() == frame.tick && fog && fog->tick == frame.tick
                && fog->player == seat && !fog->revealed_all, "observer has the same tick's seat fog and snapshot");
            observer.refresh(snapshot, seat);
            if (frame.tick == 73) {
                expect(fog_point_revealed(fog->rules, fog->values, {whole(480), whole(300), {}}) == (seat == 1),
                    "the admitted point is private to the owner's perspective");
            }
            std::size_t passengers = 0;
            for (const auto& member : frame.members) {
                if (member.squad_object <= 3) continue; // the three starting squads
                ++passengers;
                const auto* unit = observer.instance(member.entity);
                testing::require(unit && unit->owner == 1, "new passenger has a matching snapshot instance");
                const auto& pose = unit->fixed_transform.rows;
                const sim::math::Vec3 position{pose[0][3], pose[1][3], pose[2][3]};
                const bool seen = std::binary_search(observer.visible().begin(), observer.visible().end(), member.entity);
                expect(seen == observer.point_visible(unit->owner, position, fog.get()),
                    "only same-tick sight or ownership exposes a passenger");
                if (seat == 2 && frame.tick == 213) {
                    expect(!seen, "the first group is outside hostile sight at deployment");
                    hidden = member.entity;
                }
                if (hidden == member.entity && seen) revealed = true;
            }
            expect(passengers == (frame.tick <= 212 ? 0U : frame.tick <= 232 ? 2U : 4U),
                "the roster changes only on actual group deployment");
        }
        if (seat == 2) expect(hidden != 0 && revealed, "the scout sees a previously hidden first-group member on approach");
    }

    std::vector<platform::LiveLandMotion> frames;
    std::vector<platform::LiveLandTransport> sample;
    const auto through = [&](const std::uint64_t tick) {
        const auto count = live->land_motion_through(tick - 1, tick, frames);
        testing::require(count == 1 && frames.front().tick == tick, "the requested motion tick is retained");
        frames.front().bind_landings(tick, 1, scene.content.land, sample);
    };
    using presentation::live::land_transport_pose;
    constexpr auto parts = presentation::animation::land_clip_subdivisions;
    const auto pose_at = [&](const std::uint64_t tick, const double fraction = 0.0) {
        through(tick);
        testing::require(sample.size() == 1, "one transport status at the sampled tick");
        const auto fog = live->fog_at(tick);
        return land_transport_pose(sample.front(), 1, tick, static_cast<double>(tick) + fraction, fog.get(), false);
    };
    through(60);
    expect(sample.empty(), "a refused command has no transport");
    expect(!pose_at(100), "waiting has no pose");
    testing::require(sample.size() == 1, "an admitted drop has a private waiting record");
    const auto& waiting = sample.front().state;
    expect(sample.front().transport == &transport && waiting.owner == 1 && waiting.company == company_type
        && waiting.created_frame == 72 && waiting.phase == Phase::waiting && waiting.phase_length == 0
        && waiting.point == at(480, 300) && waiting.yaw == whole(90) && waiting.transport_z == whole(7),
        "the exact content binding and simulation point, yaw and Z survive the live handoff");
    frames.front().bind_landings(100, 2, scene.content.land, sample);
    expect(sample.empty(), "a mismatched viewer cannot bind a private record");
    const auto descent = pose_at(163);
    expect(descent && !descent->takeoff && descent->sample.position == 0
        && descent->position == sim::math::Vec3{whole(480), whole(300), whole(7)} && descent->yaw == whole(90),
        "first completed landing step draws LAND zero at the published root");
    const auto midway = pose_at(180, 0.25);
    expect(midway && !midway->takeoff && midway->sample.subdivisions == parts
        && midway->sample.position == 34 * parts + parts / 2,
        "a skipped interval samples 60 fps LAND directly at the fractional presentation time");
    const auto fog = live->fog_at(180);
    testing::require(fog != nullptr, "landing has local fog");
    auto hidden = *fog;
    hidden.values.clear();
    const auto& bound = sample.front();
    auto uneven = transport;
    uneven.landing_clip_frames = 59;
    uneven.landing_clip_fps = whole(25);
    auto timing = bound.state;
    timing.phase_length = 71; // ceil(59 * 30 / 25), not the playback rate
    const auto fractional = land_transport_pose({timing, &uneven}, 1, 180, 180.25, fog.get(), false);
    expect(fractional && fractional->sample.position == 14 * parts + 3 * parts / 8,
        "rounded simulation phase length cannot stretch the authored frame interval");
    expect(!land_transport_pose(bound, 1, 180, 180.25, &hidden, false)
        && !land_transport_pose(bound, 1, 180, 180.25, nullptr, false)
        && !land_transport_pose(bound, 1, 180, 180.25, live->fog_at(181).get(), false)
        && !land_transport_pose(bound, 1, 180, 181, fog.get(), false),
        "dark, missing, mismatched and stale samples suppress drawing");
    expect(land_transport_pose(bound, 1, 180, 180.25, nullptr, true)
        && !land_transport_pose(bound, 2, 180, 180.25, nullptr, true),
        "developer reveal bypasses fog only for the owner");
    hidden.revealed_all = true;
    expect(land_transport_pose(bound, 1, 180, 180.25, &hidden, false).has_value(), "whole-map sight reveals the point");
    hidden.player = 2;
    expect(!land_transport_pose(bound, 1, 180, 180.25, &hidden, false), "another seat's grid grants no sight");
    expect(sample.size() == 1 && sample.front().transport == &transport && sample.front().state.phase == Phase::landing
        && sample.front().state.phase_frame == 162 && sample.front().state.phase_length == 30,
        "the landing phase carries the simulation clip clock");
    frames.front().bind_landings(181, 1, scene.content.land, sample);
    expect(sample.empty(), "a missing tick never extends a previous arrival");
    for (const auto tick : {193U, 213U, 233U, 252U}) {
        const auto held = pose_at(tick, 0.75);
        expect(held && !held->takeoff && held->sample.position == 60 * parts,
            "LAND holds the last stored pose before, between and after group creation");
    }
    through(222);
    expect(sample.size() == 1 && sample.front().state.phase == Phase::unloading
        && sample.front().state.groups_done == 1 && sample.front().state.hold_until == 232,
        "the first group leaves the next authoritative hold in the sample");
    const auto departure = pose_at(253);
    expect(departure && departure->takeoff && departure->sample.position == 0, "TAKEOFF starts at its own frame zero");
    const auto lifting = pose_at(262, 0.5);
    expect(lifting && lifting->takeoff && lifting->sample.position == 9 * parts + parts / 2,
        "TAKEOFF uses its own 30 fps clock");
    expect(sample.size() == 1 && sample.front().state.phase == Phase::departing
        && sample.front().state.groups_done == 2 && sample.front().state.phase_frame == 252,
        "takeoff remains after the passenger handoff");
    const auto last = pose_at(282, 0.99999);
    expect(last && last->takeoff && last->sample.position == 30 * parts, "the terminal takeoff sample cannot loop");
    auto missing = transport;
    missing.takeoff_clip_frames = 0;
    expect(!land_transport_pose({sample.front().state, &missing}, 1, 282, 282, nullptr, true),
        "no substitute pose for an absent takeoff clip");
    // AnimationSFXMaps.txt rows of the two clips: each once, on the tick its clip passes it, and only in sight.
    {
        namespace audio = presentation::audio;
        const auto rows = audio::parse_animation_sfx_maps(
            "SOUND\tship_land_00\t74\tLanding\nSOUND\tship_land_00\t6000\tTouch\nSOUND\tship_takeoff_00\t32\tTakeoff\n");
        struct Heard { std::uint64_t tick; std::string name; bool operator==(const Heard&) const = default; };
        const auto listen = [&](const std::uint64_t from, const std::uint64_t to, const auto& sees) {
            std::vector<Heard> heard;
            presentation::live::LandTransportClips clips;
            for (auto tick = from; tick <= to; ++tick) {
                through(tick);
                const auto sight = live->fog_at(tick);
                testing::require(sight != nullptr, "the arrival has local fog");
                auto dark = *sight;
                dark.values.clear();
                clips.advance(sample, 1, tick, sees(tick) ? sight.get() : &dark, false, [&](const auto& clip) {
                    expect(clip.transport == &transport && clip.position == sim::math::Vec3{whole(480), whole(300), whole(7)},
                        "the sound comes from the ship");
                    audio::animation_sfx_crossed(rows.at(clip.takeoff ? "ship_takeoff_00" : "ship_land_00"), clip.span, parts,
                        [&](const auto& row) { heard.push_back({tick, row.name}); });
                });
            }
            return heard;
        };
        const auto always = [](std::uint64_t) { return true; };
        expect(listen(160, 283, always) == (std::vector<Heard>{{164, "Landing"}, {193, "Touch"}, {254, "Takeoff"}}),
            "waiting is silent, each clip sounds once, and the unload hold repeats nothing");
        expect(listen(160, 283, [](const std::uint64_t tick) { return tick >= 170; })
            == (std::vector<Heard>{{193, "Touch"}, {254, "Takeoff"}}), "a row passed in the fog is not replayed in sight");
        expect(listen(200, 283, always) == (std::vector<Heard>{{254, "Takeoff"}}),
            "a battle joined during the unload does not replay the landing");
    }
    through(330);
    expect(sample.empty(), "the first reused output slot cannot retain a removed transport");
    // A one-tick refresh after catch-up leaves a real departure in the unused tail.
    const auto caught_up = live->land_motion_through(280, 282, frames);
    testing::require(caught_up == 2 && frames[1].tick == 282, "catch-up reaches the last departure tick");
    through(283);
    expect(sample.empty(), "the valid prefix clears the transport immediately after departure");
    testing::require(frames.size() >= 2 && frames[1].tick == 282, "the previous departure remains outside the prefix");
    frames[1].bind_landings(282, 1, scene.content.land, sample);
    testing::require(sample.size() == 1, "the stale row still binds at its own tick");
    frames[1].bind_landings(283, 1, scene.content.land, sample);
    expect(sample.empty(), "a stale tail cannot restore a departed transport at the presented tick");
    transport.model.clear();
    through(180);
    expect(sample.empty(), "no model path means no bound transport");
}

void console_company_contracts() {
    const sim::InlineExecutor serial;
    const auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto scene = make_two_group_scene(field.terrain, false);
    scene.setup.debug_permitted = true;
    scene.content.land.reinforcement.base_capacity = 4;
    scene.content.land.reinforcement.use_points = false;
    const auto identities = checkpoint::tactical_identities(scene.setup.content_identity);
    const auto spawn = [](std::uint64_t tick, std::uint64_t sequence, std::int64_t x, PlayerId owner = 2) {
        PlayerCommand command{{tick, 1, sequence}, {}, ScriptCreateObjectPayload{
            company_type, owner, {whole(x), whole(400), {}}, console_spawn_reference(sequence)}};
        command.debug = true;
        return command;
    };
    // Two free slots and two distinct clear sites. Only the decision can refuse the second spawn.
    for (const PlayerId winner : {1U, 2U}) {
        auto mixed = take(TacticalSession::create(scene.setup, scene.content));
        const auto cursor = mixed.next_entity_id();
        const auto count = mixed.units().size();
        must(mixed.submit(spawn(0, 1, 450)));
        must(mixed.submit({{0, 1, 2}, {}, BattleCheatPayload{BattleCheatKind::end_battle, winner, 0},
            {}, CommandOrigin::ordinary, true}));
        must(mixed.submit(spawn(0, 3, 550)));
        const auto step = take(mixed.step(serial));
        const auto events = step.snapshot->events();
        const auto records = mixed.debug_use_records(0);
        expect(records.size() == 3 && records[0].verb == "spawn" && records[0].accepted
            && records[1].verb == "endbattle" && records[1].accepted && records[2].verb == "spawn"
            && !records[2].accepted && mixed.debug_use().count == 3
            && std::find(events.begin(), events.end(), Event{0, EventKind::order_rejected, 1, 3,
                sim::invalid_entity_id, OrderKind::script_create_object, RejectReason::battle_decided}) != events.end()
            && std::count_if(events.begin(), events.end(), [](const auto& event) { return event.kind == EventKind::victory; }) == 1
            && step.diagnostics.size() == 1 && step.diagnostics.front().message.starts_with(land_console_refusal_prefix(1)),
            "one result per command in key order and one victory, with an explicit late spawn refusal");
        expect(mixed.outcome() && mixed.outcome()->winner == winner && mixed.units().size() == count + 6
            && mixed.next_entity_id() == cursor + 6 && mixed.land_reinforcement_room(2) == 2
            && mixed.ledgers()[0].credits == whole(1000) && mixed.ledgers()[1].credits == whole(1000),
            "the early company survives either result with its exact charge and no ledger change");
        const auto saved = checkpoint_bytes(mixed);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), serial));
        auto replayed = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(mixed.record())))), scene.content));
        take(replayed.step(serial));
        expect(checkpoint_bytes(loaded.session) == saved && replayed.canonical_state_bytes() == mixed.canonical_state_bytes(),
            "a mixed terminal tick restores and replays without a second company");
    }

    // #10887: the console needs no reinforcement zone (the original's spawnunit has none). With points required and
    // none of the owner's near, it still places a company on open ground.
    {
        auto zoned = scene;
        zoned.content.land.reinforcement.use_points = true;
        zoned.content.land.reinforcement.points.clear();
        auto game = take(TacticalSession::create(zoned.setup, zoned.content));
        const auto id = game.next_entity_id();
        must(game.submit(spawn(0, 1, 450)));
        take(game.step(serial));
        expect(game.unit_state(id).has_value(), "a console company is placed outside every reinforcement zone");
    }
    const auto first = spawn(0, 10, 450);
    auto world = take(TacticalSession::create(scene.setup, scene.content));
    auto denied = scene.setup;
    denied.debug_permitted = false;
    auto locked = take(TacticalSession::create(denied, scene.content));
    expect(!locked.submit(first), "land creation requires permission");
    auto forged = first;
    forged.debug = false;
    expect(!world.submit(forged), "plain script creation stays unavailable on land");
    forged = first;
    std::get<ScriptCreateObjectPayload>(forged.payload).reinforcement = script_creation_population;
    expect(!world.submit(forged), "land console creation refuses script flags");
    forged = first;
    ++std::get<ScriptCreateObjectPayload>(forged.payload).identity;
    expect(!world.submit(forged) && !world.submit(spawn(0, 10, 450, neutral_player))
        && !world.submit(spawn(0, 10, 450, 99)), "land creation needs a reserved block and a commandable owner");
    forged = first;
    forged.units = {1};
    expect(!world.submit(forged), "a creation cannot also give an order to a live unit");
    forged = spawn(0, console_spawn_sequence_limit, 450);
    expect(!world.submit(forged) && !encode_command_body(forged, scene.setup)
        && world.pending_commands().empty() && world.debug_use().count == 0,
        "an overflowing block cannot wrap onto another reference or record a cheat");
    auto campaign = scene.setup;
    campaign.campaign.emplace();
    expect(!encode_command_body(first, campaign), "campaign land creation cannot encode");
    auto lobby = scene.setup;
    lobby.skirmish.emplace();
    lobby.skirmish->slots.resize(2);
    lobby.skirmish->slots[0].player = 1;
    lobby.skirmish->slots[0].human = true;
    lobby.skirmish->slots[1].player = 2;
    const auto body = take(encode_command_body(first, lobby));
    lobby.skirmish->slots[1].human = true;
    expect(!decode_command_body(body, lobby), "a second human closes land spawn admission");
    lobby.skirmish->slots[0].human = false;
    expect(!decode_command_body(body, lobby), "an AI cannot issue a human's spawn");
    lobby.skirmish->slots[0].human = true;
    lobby.skirmish->slots[1].human = false;
    lobby.skirmish->campaign_origin = true;
    expect(!decode_command_body(body, lobby), "a campaign origin closes spawn even without campaign rules");

    const auto root = world.next_entity_id();
    const auto before = world.units().size();
    must(world.submit(first));
    must(world.submit(spawn(0, 11, 450))); // same slots: RCC-031a moves it to free ground
    must(world.submit(spawn(0, 12, 550)));
    must(world.submit(spawn(0, 13, 650))); // both companies already count
    const auto queued = checkpoint_bytes(world);
    auto pending = take(checkpoint::load_tactical_checkpoint(queued, identities, factory(scene.content), serial));
    const auto result = take(world.step(serial));
    take(pending.session.step(serial));
    expect(pending.session.canonical_state_bytes() == world.canonical_state_bytes(), "pending spawns survive checkpoint");
    std::vector<RejectReason> reasons;
    for (const auto& event : result.snapshot->events()) if (event.order == OrderKind::script_create_object) {
        expect(event.sequence == 10 + reasons.size() && event.player == 1, "spawn result retains issuer and order");
        reasons.push_back(event.reason);
    }
    expect(reasons == std::vector<RejectReason>{RejectReason::none, RejectReason::none, RejectReason::no_population_room,
        RejectReason::no_population_room}, "same-tick placement and population see earlier creations");
    const auto log = world.debug_use_records(0);
    expect(log.size() == 4 && log[0].verb == "spawn" && log[0].accepted && log[1].accepted
        && !log[2].accepted && !log[3].accepted, "spawn debug results follow individual order events");
    const auto& state = checkpoint_detail::Access::state_for_testing(world);
    expect(world.units().size() == before + 12 && world.next_entity_id() == root + 12 && state.land->landed.size() == 12
        && state.shares.size() == 8 && world.land_reinforcement_room(1) == 4 && world.land_reinforcement_room(2) == 0
        && world.land_landings().empty(), "two four-member two-wrapper companies charge their owner immediately");
    for (const auto& instance : result.snapshot->instances()) {
        const auto id = instance.entity_id;
        if (id < root) continue;
        const auto offset = (id - root) % 6;
        const bool wrapper = offset == 0 || offset == 5;
        const auto reference = console_spawn_reference(id < root + 6 ? 10 : 11);
        expect(instance.owner == 2 && instance.type_id == (wrapper ? company_type : member_type)
            && instance.script_identity == reference + (offset == 0 ? 4 : offset == 5 ? 5 : offset - 1)
            && state.land->bindings.contains(id) && state.land->requests.contains(id) == wrapper
            && state.land->combat_state.targets.contains(id) == wrapper && state.shares.contains(id) != wrapper,
            "members and wrappers have distinct script references, path rows and shares");
    }
    // The second company found free ground near the point: no body of it stands inside a body of the first.
    const auto radius = scene.content.land.companies.front().members.front().locomotion.radius;
    const auto apart = take(sim::math::add(radius, radius));
    for (const auto first_member : {root + 1, root + 2, root + 3, root + 4})
        for (const auto second_member : {root + 7, root + 8, root + 9, root + 10}) {
            const auto a = world.unit_state(first_member), b = world.unit_state(second_member);
            testing::require(a && b, "both companies have their members");
            const auto distance = take(sim::math::length(sim::math::Vec2{take(sim::math::subtract(a->position.x, b->position.x)),
                take(sim::math::subtract(a->position.y, b->position.y))}));
            expect(distance >= apart, "an occupied point gives the nearest free spot, not an overlap");
        }
    const auto saved = checkpoint_bytes(world);
    auto restored = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), serial));
    expect(checkpoint_bytes(restored.session) == saved, "live spawn checkpoint round trips byte for byte");
    for (auto* session : {&world, &restored.session}) {
        must(session->submit(spawn(1, 10, 650, 1))); // change owner, reuse a prior block
        must(session->submit({{1, 2, 1}, {root}, MovePayload{{whole(500), whole(450), {}}}}));
        take(session->step(serial));
        const auto repeated = session->debug_use_records(4);
        expect(session->next_entity_id() == root + 12 && repeated.size() == 1 && !repeated.front().accepted,
            "a later command cannot reuse a retained block");
    }
    expect(world.canonical_state_bytes() == restored.session.canonical_state_bytes(), "restored squads take the same order");
    const auto replay = take(parse_replay(take(write_replay(world.record()))));
    const auto playback = [&](const sim::PartitionExecutor& executor) {
        auto other = take(TacticalSession::from_replay(replay, scene.content));
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(other.step(executor));
        expect(other.canonical_state_bytes() == world.canonical_state_bytes(), "accepted and refused spawns replay identically");
    };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        playback(threads);
        playback(reverse);
    }

    // Compare the entire land section to a control tick. The last member's malformed hard extent
    // passes linear placement but fails movement validation after both provisional squads exist.
    const auto refuses = [&](const Scene& input) {
        auto control = take(TacticalSession::create(input.setup, input.content));
        auto attempted = take(TacticalSession::create(input.setup, input.content));
        must(attempted.submit(first));
        take(attempted.step(serial));
        take(control.step(serial));
        const auto records = attempted.debug_use_records(0);
        expect(records.size() == 1 && !records.front().accepted && attempted.next_entity_id() == control.next_entity_id()
            && attempted.units() == control.units() && checkpoint_detail::Access::state_for_testing(attempted).shares.empty()
            && take(attempted.save_land_checkpoint_state()) == take(control.save_land_checkpoint_state()),
            "rejection leaves no path, target, movement, occupation, population, roster or allocator residue");
    };
    auto bad = scene;
    bad.content.land.companies.front().members.back().hard_x = whole(-1);
    refuses(bad);
    bad = scene;
    bad.content.land.companies.front().members.back().type = 0;
    refuses(bad);
    bad = scene;
    bad.content.land.companies.front().company.direct_object = true;
    refuses(bad);
    bad = scene;
    bad.content.economy.menus.front().options.front().available = false;
    refuses(bad);
    bad = scene;
    bad.setup.first_free_entity_id = script_creation_namespace - 7;
    refuses(bad);
    bad = scene;
    bad.content.land.companies.front().company.members.back().kind = units::LandObjectKind::structure;
    refuses(bad);

    // Owner 12-22: neither the typist nor the new owner has to see the point (the original's spawn has no fog test).
    for (const PlayerId owner : {1U, 2U}) {
        auto fogged = scene;
        fogged.content.fog = take(skirmish::land_fog_rules(field.terrain->width(), field.terrain->height(),
            field.terrain->spacing(), field.terrain->spacing(), whole(6)));
        SensorProfile sensor;
        sensor.type_id = member_type; sensor.reveal_range = whole(50);
        fogged.content.sensors.push_back(sensor);
        auto game = take(TacticalSession::create(fogged.setup, fogged.content));
        const auto id = game.next_entity_id();
        must(game.submit(spawn(0, 1, 450, owner)));
        take(game.step(serial));
        const auto created = game.unit_state(id);
        expect(created && created->owner == owner, "a console company spawns under fog for either player");
    }

    // Owner 12-22, Naboo: nothing near the point is free (there an AT-AT, here a blocked patch 480 wide). The original's
    // creation search reaches 2500 (PL-03, SSU-13), far past the 135 of a move destination's search (LP-21).
    {
        auto picture = std::vector<std::string>(80, std::string(48, '.'));
        for (std::size_t row = 49; row < 73; ++row) picture[row].replace(10, 24, std::string(24, '#'));
        const auto walled = make_field(picture);
        auto wide = make_two_group_scene(walled.terrain, false);
        wide.setup.debug_permitted = true;
        wide.content.land.reinforcement.base_capacity = 4;
        wide.content.land.reinforcement.use_points = false;
        auto game = take(TacticalSession::create(wide.setup, wide.content));
        const auto id = game.next_entity_id();
        auto order = spawn(0, 1, 440);
        std::get<ScriptCreateObjectPayload>(order.payload).position.y = whole(1220);
        must(game.submit(order));
        take(game.step(serial));
        const auto created = game.unit_state(id + 1);
        expect(created && created->owner == 2, "a console company finds free ground beyond a wide blocked patch");
        if (created) {
            const auto column = land_cell_of(created->position.x, whole(20), walled.columns);
            const auto row = land_cell_of(created->position.y, whole(20), walled.rows);
            expect(column && row && walled.occupancy.admits(*column, *row, walker), "it stands on open ground");
        }
    }

    // The original's free-spot test (RCC-031a), with one wide body whose authored hard extents differ from its scaled model.
    {
        const auto lone = [](const std::vector<std::string>& picture, const std::string& movement) {
            auto input = make_two_group_scene(make_field(picture).terrain, false);
            input.setup.debug_permitted = true;
            input.content.land.reinforcement.base_capacity = 4;
            input.content.land.reinforcement.use_points = false;
            auto& binding = input.content.land.companies.front();
            binding.company.members.resize(1); binding.members.resize(1);
            binding.company.max_squad_size = 1;
            binding.company.members.front().movement_class = movement;
            auto& body = binding.members.front();
            body.type = 15; // no starting unit shares it
            body.hard_x = body.hard_y = whole(28);
            body.locomotion.radius = whole(35);
            body.model_half = {whole(20), whole(30)};
            body.world_half = {whole(35), Fixed::from_ratio(105, 2).value()}; // Scale_Factor 1.75
            return input;
        };
        const auto place = [&](const Scene& input, const std::int64_t x, const std::int64_t y, const std::size_t count) {
            auto game = take(TacticalSession::create(input.setup, input.content));
            const auto id = game.next_entity_id();
            for (std::size_t i = 0; i < count; ++i) {
                auto order = spawn(0, i + 1, x);
                std::get<ScriptCreateObjectPayload>(order.payload).position.y = whole(y);
                must(game.submit(order));
            }
            take(game.step(serial));
            std::vector<sim::math::Vec3> positions;
            for (std::size_t i = 0; i < count; ++i)
                if (const auto state = game.unit_state(id + i * 2 + 1)) positions.push_back(state->position);
            return positions;
        };
        const auto open = std::vector<std::string>(80, std::string(48, '.'));
        // Facing 0. The first body blocks +/-(52.5, 35): its box after the model's quarter turn. The second is tried with
        // +/-(20, 30), so it needs 72.5 along x or 65 along y. Rings are 1.2 * 60 = 72 apart: of the first ring's bearings
        // from -45 degrees on, 67.5 is the first that reaches 65.
        const auto pair = place(lone(open, "walker"), 450, 1210, 2);
        testing::require(pair.size() == 2, "both wide bodies are placed");
        expect(pair[0].x == whole(450) && pair[0].y == whole(1210), "the first body stands on the point");
        const auto turn = sim::math::sin_cos_turn(Fixed::from_ratio(3, 16).value());
        const auto step = land_creation_rings(whole(20), whole(30), {}).step;
        const auto close = [](const Fixed a, const Fixed b) { const auto d = a.raw() - b.raw(); return d > -Fixed::scale / 100 && d < Fixed::scale / 100; };
        expect(close(step, whole(72)), "the ring step is 1.2 times the larger side of the unscaled model box");
        expect(close(pair[1].x, take(sim::math::add(whole(450), take(sim::math::multiply(step, turn.cosine)))))
            && close(pair[1].y, take(sim::math::add(whole(1210), take(sim::math::multiply(step, turn.sine))))),
            "the second stands on the first ring, at the first bearing whose box is free");

        // A model box that is not centred on its body (PL-02): an AT-AT's, 40 long ahead of its position and 21 behind,
        // 16 wide, at Scale_Factor 1.75. The original (stock Naboo, 2026-12-23) set three on one open point: the first on
        // it, the second at the first bearing, the third at the seventh, with the facing toward the map origin.
        for (const auto& row : {std::pair{std::int64_t{-135}, std::int64_t{6}}, std::pair{std::int64_t{0}, std::int64_t{5}}}) {
            const auto yaw = row.first;
            auto input = lone(open, "walker");
            input.content.economy.players.back().reinforcement_yaw = whole(yaw); // the owner of the spawned bodies
            input.content.land.companies.front().company.population_value = 1; // three fit under the cap of 4
            auto& body = input.content.land.companies.front().members.front();
            body.model_half = {whole(8), Fixed::from_ratio(61, 2).value()}; body.model_centre = {{}, Fixed::from_ratio(-19, 2).value()};
            body.world_half = {whole(14), Fixed::from_ratio(427, 8).value()}; body.world_centre = {{}, Fixed::from_ratio(-133, 8).value()};
            const auto three = place(input, 450, 1210, 3);
            testing::require(three.size() == 3, "three AT-AT boxes are placed");
            const auto at = [&](const std::int64_t sixteenth) {
                const auto turned = sim::math::sin_cos_turn(take(sim::math::add(Fixed::from_ratio(yaw, 360).value(), Fixed::from_ratio(sixteenth - 2, 16).value())));
                const auto reach = land_creation_rings(body.model_half.x, body.model_half.y, {}).step;
                return sim::math::Vec2{take(sim::math::add(whole(450), take(sim::math::multiply(reach, turned.cosine)))),
                    take(sim::math::add(whole(1210), take(sim::math::multiply(reach, turned.sine))))};
            };
            const auto first = at(0), last = at(row.second);
            expect(three[0].x == whole(450) && three[0].y == whole(1210), "the first AT-AT stands on the point");
            expect(close(three[1].x, first.x) && close(three[1].y, first.y), "the second AT-AT takes the first bearing");
            expect(close(three[2].x, last.x) && close(three[2].y, last.y),
                yaw ? "the third AT-AT takes the bearing the original gives it" : "facing along x, the third AT-AT clears the long front of the first");
        }

        // Ground: only the cell under the centre counts. One open cell inside a wall takes a body far wider than it.
        auto hole = open;
        for (std::size_t row = 49; row < 73; ++row) hole[row].replace(10, 24, std::string(24, '#'));
        hole[60][22] = '.'; // its centre is (440, 1200)
        const auto tight = place(lone(hole, "walker"), 440, 1200, 1);
        expect(tight.size() == 1 && tight[0].x == whole(440) && tight[0].y == whole(1200), "one Clear cell under the centre is enough");
        // It must be Clear: a cell only the body's own movement class may enter is not.
        auto rough = open;
        for (std::size_t row = 58; row < 63; ++row) rough[row].replace(20, 5, "iiiii");
        const auto moved = place(lone(rough, "infantry"), 440, 1200, 1);
        testing::require(moved.size() == 1, "a body on rough ground is placed beside it");
        expect(moved[0].x != whole(440) || moved[0].y != whole(1200), "ground that is not Clear is not free for a new object");
    }

    // #10887: one formerly refused hero company with two squads. Its real
    // purchase is the only one that counts, even when both orders share a tick.
    for (const bool named : {false, true}) {
        auto heroes = scene;
        auto& binding = heroes.content.land.companies.front();
        auto& company = binding.company;
        for (auto& member : company.members) {
            member.kind = units::LandObjectKind::hero;
            member.named_hero = named;
            member.generic_hero = !named;
        }
        company.production.lifetime_player = company.production.current_player = 1;
        company.production.lifetime_allies = company.production.current_allies = 1;
        auto& economy = heroes.content.economy;
        auto& options = economy.menus.front().options;
        options.front().requirements = {1, 1, 1, 1, {}};
        auto research = options.front();
        research.type = 41;
        research.kind = BuildKind::upgrade;
        research.queue = BuildQueue::upgrades;
        research.requirements = {{}, {}, {}, {}, {company_type}};
        options.push_back(research);
        UpgradeProfile upgrade;
        upgrade.type = research.type;
        economy.upgrades.push_back(upgrade);
        expect(land_console_company(heroes.content.land, binding, economy), "limited hero is offered");
        auto hero = take(TacticalSession::create(heroes.setup, heroes.content));
        auto purchase = take(TacticalSession::create(heroes.setup, heroes.content));
        const auto first_hero = hero.next_entity_id();
        must(hero.submit(spawn(0, 1, 450, 1)));
        must(hero.submit({{0, 1, 2}, {4}, BuyPayload{research.type}}));
        for (auto* game : {&hero, &purchase}) {
            must(game->submit({{0, 1, 3}, {4}, BuyPayload{company_type}}));
            take(game->step(serial));
        }
        const auto queued_counts = hero.production_counts(1, company_type);
        expect(hero.unit_state(first_hero) && hero.next_entity_id() == first_hero + 6
            && hero.ledgers().front() == purchase.ledgers().front() && queued_counts.queued_player == 1
            && queued_counts.current_allies == 1 && !queued_counts.owned_player && !queued_counts.lifetime_player
            && !hero.build_allowed(1, 4, research.type) && !hero.build_allowed(1, 4, company_type),
            "a debug hero neither supplies a prerequisite nor occupies the paid slot before Buy");
        const auto interrupted = checkpoint_bytes(hero);
        auto resumed = take(checkpoint::load_tactical_checkpoint(interrupted, identities, factory(heroes.content), serial));
        expect(checkpoint_bytes(resumed.session) == interrupted && !resumed.session.build_allowed(1, 4, research.type)
            && resumed.session.production_counts(1, company_type).current_player == 1,
            "pending paid queue and exclusion of every live hero wrapper survive direct recovery");
        for (auto* game : {&hero, &resumed.session}) {
            must(game->submit(spawn(1, 4, 550, 1)));
            must(game->submit({{1, 1, 5}, {4}, BuyPayload{company_type}}));
        }
        for (auto* game : {&hero, &resumed.session, &purchase})
            while (game->completed_tick() < 40) take(game->step(serial));
        const auto counts = hero.production_counts(1, company_type);
        expect(hero.next_entity_id() == first_hero + 12 && hero.ledgers().front() == purchase.ledgers().front()
            && hero.ledgers().front().pool.size() == 1 && hero.ledgers().front().pool_tokens.size() == 1
            && hero.ledgers().front().credits == whole(900) && counts.current_player == 1 && counts.lifetime_allies == 1
            && !counts.owned_allies && !hero.build_allowed(1, 4, company_type) && hero.build_allowed(1, 4, research.type)
            && checkpoint_bytes(resumed.session) == checkpoint_bytes(hero),
            "a second hero cannot invalidate, refund or duplicate the pending paid company");
        auto journal = take(parse_replay(take(write_replay(hero.record()))));
        auto replayed = take(TacticalSession::from_replay(journal, heroes.content));
        test_support::ReverseOrderExecutor reverse(4);
        while (replayed.completed_tick() < journal.final_tick_count) take(replayed.step(reverse));
        expect(replayed.canonical_state_bytes() == hero.canonical_state_bytes(), "limited heroes replay with the paid control");

        company.production.prerequisites.push_back("Research");
        options.front().requirements.prerequisites = {research.type};
        options.back().requirements.prerequisites.clear();
        auto locked_hero = take(TacticalSession::create(heroes.setup, heroes.content));
        must(locked_hero.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        auto contested = spawn(0, 2, 300);
        std::get<ScriptCreateObjectPayload>(contested.payload).position.y = whole(365);
        must(locked_hero.submit(contested));
        while (locked_hero.completed_tick() < 60) take(locked_hero.step(serial));
        expect(locked_hero.unit_state(first_hero) && !locked_hero.build_allowed(1, 4, company_type)
            && locked_hero.ledgers().front().credits == whole(1000) && locked_hero.ledgers().front().pool.empty()
            && locked_hero.unit_state(5)->owner == 1,
            "research still gates Buy and an enemy debug hero cannot contest the ordinary squad's capture");
    }

    // As with paid landings a zero-population company has no share to archive.
    {
        auto uncharged = scene;
        uncharged.content.land.companies.front().company.population_value = 0;
        auto game = take(TacticalSession::create(uncharged.setup, uncharged.content));
        const auto created = game.next_entity_id();
        must(game.submit(first));
        take(game.step(serial));
        const auto bytes = checkpoint_bytes(game);
        auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, identities, factory(uncharged.content), serial));
        expect(loaded.session.unit_state(created) && loaded.session.land_reinforcement_room(2) == 4
            && checkpoint_detail::Access::state_for_testing(loaded.session).shares.empty()
            && checkpoint_bytes(loaded.session) == bytes, "zero population creates no invalid share on recovery");
    }

    // A mobile member can itself have a menu. Only the ordinary instance may sell.
    {
        auto mobile = scene;
        auto& menus = mobile.content.economy.menus;
        auto seller = menus.front();
        seller.station = member_type;
        menus.insert(menus.begin(), seller);
        auto game = take(TacticalSession::create(mobile.setup, mobile.content));
        const auto created = game.next_entity_id();
        const auto ordinary = game.land_movement()->members().front().object;
        const auto owned = game.production_counts(1, member_type).owned_player;
        must(game.submit(spawn(0, 1, 450, 1)));
        take(game.step(serial));
        expect(owned != 0 && game.production_counts(1, member_type).owned_player == owned
            && game.build_allowed(1, ordinary, company_type) && !game.build_allowed(1, created + 1, company_type),
            "new mobile bodies cannot supply ownership or become producers");
        must(game.submit({{1, 1, 2}, {created + 1}, BuyPayload{company_type}}));
        must(game.submit({{1, 1, 3}, {ordinary}, BuyPayload{company_type}}));
        take(game.step(serial));
        const auto& buyer = game.ledgers().front();
        expect(buyer.credits == whole(900) && buyer.queues[0].size() == 1 && buyer.queues[0].front().station == ordinary,
            "only the ordinary mobile producer accepts and charges a purchase");
    }

    auto paid = take(TacticalSession::create(scene.setup, scene.content));
    must(paid.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    for (int tick = 0; tick < 40; ++tick) take(paid.step(serial));
    const auto ledger = paid.ledgers().front();
    must(paid.submit(spawn(40, 2, 450, 1)));
    take(paid.step(serial));
    expect(ledger.pool.size() == 1 && paid.ledgers().front() == ledger && paid.land_reinforcement_room(1) == 2,
        "a successful spawn leaves a real purchase, its token and the lifetime ledger untouched");
    must(paid.submit({{41, 1, 3}, {}, ReinforcePayload{company_type, {whole(550), whole(400), {}}}}));
    must(paid.submit(spawn(41, 4, 550)));
    take(paid.step(serial));
    expect(paid.land_landings().size() == 1 && paid.ledgers().front().pool.empty()
        && paid.land_reinforcement_room(2) == 4, "a pending purchased landing keeps its placement and population");
    while (paid.completed_tick() < 182) take(paid.step(serial));
    const auto between = paid.land_landings();
    if (between.size() != 1 || between.front().groups_done != 1) throw std::runtime_error("expected one deployed group");
    must(paid.submit(spawn(182, 5, 550)));
    take(paid.step(serial));
    const auto after = paid.land_landings();
    expect(after.size() == 1 && after.front().deployed == between.front().deployed
        && paid.land_reinforcement_room(2) == 4, "a debug order cannot displace the second group of a paid landing");

    // Measure the exact decision tick on a control. No landing, cap or location failure may mask the outcome check.
    Mode duel;
    duel.fight = true;
    duel.use_points = false;
    auto natural = make_scene(field.terrain, duel);
    natural.setup.debug_permitted = true;
    natural.content.land.reinforcement.base_capacity = 4;
    auto control = take(TacticalSession::create(natural.setup, natural.content));
    auto attempt = take(TacticalSession::create(natural.setup, natural.content));
    for (auto* game : {&control, &attempt})
        must(game->submit({{0, 1, 1}, {1}, MovePayload{{whole(560), whole(290), {}}}}));
    while (!control.outcome() && control.completed_tick() < 330) take(control.step(serial));
    if (!control.outcome()) throw std::runtime_error("expected a natural decision before spawning");
    const auto loss_tick = control.outcome()->decided_tick;
    const auto loser = control.outcome()->winner == 1 ? 2U : 1U;
    while (attempt.completed_tick() < loss_tick) take(attempt.step(serial));
    must(attempt.submit(spawn(loss_tick, 2, 450, loser)));
    const auto loss = take(attempt.step(serial));
    const auto loss_events = loss.snapshot->events();
    expect(attempt.outcome() == control.outcome() && attempt.units() == control.units()
        && attempt.next_entity_id() == control.next_entity_id()
        && std::find(loss_events.begin(), loss_events.end(), Event{loss_tick, EventKind::order_rejected, 1, 2,
            sim::invalid_entity_id, OrderKind::script_create_object, RejectReason::battle_decided}) != loss_events.end(),
        "a spawn in the last casualty tick cannot revive the losing side");

    // The new squad can scan on tick one, before the start squad has recharged.
    // Stop does not suppress opportunity fire. Give the casualty an unarmed profile.
    Mode fight;
    fight.fight = true;
    fight.use_points = false;
    auto combat = make_scene(field.terrain, fight);
    constexpr TypeId unarmed = 14;
    combat.content.land.companies.front().members.front().type = unarmed;
    auto victim = combat.content.combat.profiles.front();
    victim.type_id = unarmed;
    victim.weapons.clear();
    combat.content.combat.profiles.push_back(std::move(victim));
    combat.content.combat.footprints.push_back({unarmed, whole(2), whole(2), whole(2)});
    auto health = combat.content.durability.profiles.front();
    health.type_id = unarmed;
    combat.content.durability.profiles.push_back(health);
    combat.setup.debug_permitted = true;
    combat.content.land.reinforcement.base_capacity = 4;
    auto battle = take(TacticalSession::create(combat.setup, combat.content));
    const auto target = battle.next_entity_id();
    must(battle.submit(spawn(0, 20, 300)));
    take(battle.step(serial));
    expect(battle.unit_state(target).has_value() && battle.durability_state(target + 1).has_value(),
        "the deployed member has the mounted durability profile");
    const auto& charged = checkpoint_detail::Access::state_for_testing(battle).shares;
    const auto charge = charged.find(target + 1);
    expect(charged.size() == 1 && charge != charged.end() && charge->second.owner == 2
        && charge->second.share == population_share(fight.population, fight.members),
        "the spawned member carries the entire company charge for player two");
    must(battle.submit({{1, 1, 21}, {1}, AttackPayload{target}}));
    while (battle.completed_tick() < 120 && battle.unit_state(target)) take(battle.step(serial));
    const auto casualty = battle.snapshot();
    const auto destroyed = [&](sim::EntityId id) {
        return std::any_of(casualty->events().begin(), casualty->events().end(), [&](const Event& event) {
            return event.kind == EventKind::unit_destroyed && event.unit == id;
        });
    };
    expect(std::any_of(casualty->combat_events().begin(), casualty->combat_events().end(), [&](const CombatEvent& event) {
        return event.kind == CombatEventKind::projectile_hit && event.target == target + 1;
    }), "the last casualty tick records a hit on the spawned member");
    expect(destroyed(target + 1), "the spawned member reports its destruction");
    expect(destroyed(target), "the wrapper reports its destruction on the same tick");
    const auto& lost = checkpoint_detail::Access::state_for_testing(battle);
    expect(!battle.unit_state(target), "the last casualty removes its wrapper");
    expect(!battle.unit_state(target + 1), "the last casualty removes the member");
    expect(lost.shares.empty(), "the last casualty releases the only population share");
    expect(!lost.land->requests.contains(target), "the last casualty removes the wrapper path request");
    expect(!lost.land->combat_state.targets.contains(target), "the last casualty removes the wrapper target row");
    expect(!lost.land->bindings.contains(target), "the last casualty removes the wrapper binding");
    expect(!lost.land->bindings.contains(target + 1), "the last casualty removes the member binding");
    const auto dead = checkpoint_bytes(battle);
    auto resumed = take(checkpoint::load_tactical_checkpoint(dead, identities, factory(combat.content), serial));
    const auto next = resumed.session.next_entity_id();
    expect(next == battle.next_entity_id() && resumed.session.script_references().empty(),
        "restore preserves the allocator without a live reference to the dead company");
    const auto retry_tick = resumed.session.completed_tick();
    must(resumed.session.submit(spawn(retry_tick, 20, 500)));
    const auto retry = take(resumed.session.step(serial));
    const auto retry_events = retry.snapshot->events();
    expect(std::find(retry_events.begin(), retry_events.end(), Event{retry_tick, EventKind::order_rejected, 1, 20,
        sim::invalid_entity_id, OrderKind::script_create_object, RejectReason::cannot_produce}) != retry_events.end(),
        "the restored journal rejects the dead company's reference");
    expect(resumed.session.next_entity_id() == next, "death and restore cannot recycle a journalled creation reference");
    must(resumed.session.submit(spawn(resumed.session.completed_tick(), 22, 500)));
    take(resumed.session.step(serial));
    expect(resumed.session.next_entity_id() == next + 2 && resumed.session.unit_state(next) && resumed.session.unit_state(next + 1),
        "a fresh reference at the same site creates a wrapper and member after restore");
}

// Controller policies require campaign metadata, which the public land host refuses. Exercise the output policy
// separately on a disposable continuation of the real landing. Keep the public save/replay runs policy-free.
void bind_output_policy(TacticalSession& session) {
    auto& state = checkpoint_detail::Access::state_for_testing(session);
    auto setup = state.setup;
    setup.first_free_entity_id = state.next_id;
    setup.campaign.emplace();
    setup.campaign->players = state.economy.players;
    for (auto& account : setup.campaign->players) account.credit_cap = account.credits;
    // Keep seat 1 on the purchaser. In the AI case the two human seats
    // required by the policy belong to the opposing faction.
    if (state.economy.players.front().ai) {
        setup.controllers = BattleControllerPolicy{
            {{{1}, 1, sim::SeatKind::ai, true}, {{2}, 2, sim::SeatKind::human, true}, {{3}, 2, sim::SeatKind::human, true}},
            {{1, FactionController::ai}, {2, FactionController::humans}}};
    } else {
        setup.controllers = BattleControllerPolicy{
            {{{1}, 1, sim::SeatKind::human, true}, {{2}, 1, sim::SeatKind::human, true}, {{3}, 2, sim::SeatKind::ai, true}},
            {{1, FactionController::humans}, {2, FactionController::ai}}};
    }
    must(split_initial_controllers(setup, state.economy));
    must(validate_setup(setup));
    state.setup = std::move(setup);
    state.land->landings.front().seat = {1};
}

// Check pending control directly in the committed roster and the published frame.
bool pending_locked(const TacticalSession& session, const std::vector<sim::EntityId>& deployed) {
    const auto units = session.units();
    return std::all_of(deployed.begin(), deployed.end(), [&](const auto id) {
        const auto unit = std::find_if(units.begin(), units.end(), [&](const auto& row) { return row.entity_id == id; });
        return unit != units.end() && unit->control == UnitControl::none && unit->controller_seat.value == 0;
    });
}

void check_decision_control(TacticalSession& session, const std::vector<sim::EntityId>& deployed, bool finalized) {
    const auto& setup = checkpoint_detail::Access::state_for_testing(session).setup;
    const auto units = session.units();
    const auto instances = session.snapshot()->instances();
    const auto members = session.land_movement()->members();
    const auto squads = session.land_movement()->squads();
    const auto survivor = std::find_if(members.begin(), members.end(), [&](const auto& row) { return row.object == deployed[1]; });
    expect(survivor != members.end() && survivor->squad < squads.size() && squads[survivor->squad].object == deployed[0]
            && std::none_of(members.begin(), members.end(), [&](const auto& row) { return row.object == deployed[2]; }),
        "LR5-17: movement retains the surviving member on the original wrapper and removes the casualty");
    for (const auto id : deployed) {
        const auto matches = [&](const auto& row) { return row.entity_id == id; };
        const auto unit = std::find_if(units.begin(), units.end(), matches);
        const auto instance = std::find_if(instances.begin(), instances.end(), matches);
        if (id == deployed[2]) {
            expect(unit == units.end() && instance == instances.end(), "LR5-17: the casualty stays absent from both views");
            continue;
        }
        if (unit == units.end() || instance == instances.end()) throw std::runtime_error("LR5-17: missing wrapper or survivor");
        expect(unit->type_id == (id == deployed[0] ? company_type : member_type) && unit->owner == 1
                && instance->type_id == unit->type_id && instance->owner == unit->owner
                && instance->control == unit->control && instance->controller_seat == unit->controller_seat,
            "LR5-17: the published wrapper and member agree with committed ownership and control");
        if (finalized)
            expect(unit->control == UnitControl::mobile && unit->controller_seat.value == 1,
                "LR5-17: every surviving wrapper and member unlocks for the issuing seat");
        else
            expect(unit->control == UnitControl::none && unit->controller_seat.value == 0,
                "LR5-14: binding the policy alone does not unlock the survivors");
        // Check source authority only. The public land host does not admit campaign orders.
        PlayerCommand order{{session.completed_tick(), 1, 1}, {id}, StopPayload{}, {1}, CommandOrigin::seat};
        expect(session_detail::controller_admission(setup, order, *unit)
                == (finalized ? RejectReason::none : RejectReason::unit_not_controlled),
            "LR5-17: the issuing seat gains authority only at completion");
        order.issuing_seat = {2};
        order.key.player_id = setup.controllers->seats[1].player;
        expect(session_detail::controller_admission(setup, order, *unit) == RejectReason::unit_not_controlled,
            "LR5-17: the other active seat cannot control either survivor");
    }
}

void check_handoff(TacticalSession& session, const std::vector<sim::EntityId>& deployed) {
    const auto& shares = checkpoint_detail::Access::state_for_testing(session).shares;
    std::size_t members = 0;
    for (const auto id : deployed) {
        const auto unit = session.unit_state(id);
        const auto share = shares.find(id);
        if (unit && unit->type_id == member_type) {
            ++members;
            expect(share != shares.end() && share->second.owner == 1 && share->second.share == population_share(2, 4),
                "LC-50: a survivor carries its share of the original four-member company");
        } else expect(share == shares.end(), "LC-50: dead members and wrappers carry no share");
    }
    expect(members > 0 && shares.size() == members, "LC-50: only the surviving members acquired shares");
}

// LR5-11: A requests a team, B does not. Both have the same placement and movement profile.
constexpr TypeId solo_type = 14;
Scene mixed_scene(const std::shared_ptr<const LandTerrain>& terrain, const std::string& order,
                  std::optional<std::uint32_t> capacity) {
    Mode mode;
    mode.members = static_cast<std::uint32_t>(order.size());
    auto scene = make_scene(terrain, mode);
    auto& binding = scene.content.land.companies.front();
    binding.company.max_squad_size = capacity;
    binding.company.landing.takeoff_clip_frames = 30;
    binding.company.landing.takeoff_clip_fps = whole(30);
    for (std::size_t i = 0; i < order.size(); ++i) if (order[i] == 'B') {
        binding.company.members[i].type = "synthetic-solo";
        binding.company.members[i].create_team = false;
        binding.members[i].type = solo_type;
    }
    return scene;
}

TacticalSession begin_mixed_drop(const Scene& scene) {
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
    return session;
}

// Each expected end is the consumed source prefix at one hold.
void check_unload(const Scene& scene, const std::string& order, const std::vector<std::size_t>& ends) {
    const auto& binding = scene.content.land.companies.front();
    const sim::InlineExecutor serial;
    auto session = begin_mixed_drop(scene);
    const auto identities = checkpoint::tactical_identities(scene.setup.content_identity);
    std::optional<TacticalSession> resumed;
    std::vector<sim::EntityId> deployed;
    const auto hold = scene.content.land.reinforcement.unload_frames;
    for (std::size_t call = 0; call <= ends.size(); ++call) {
        const auto due = 72 + 90 + 30 + (call + 1) * hold;
        const bool finalize = call == ends.size();
        const auto advance = [&](TacticalSession& game) {
            std::size_t completions = 0;
            while (game.completed_tick() <= due) {
                const auto step = take(game.step(serial));
                for (const auto& event : step.snapshot->events()) if (event.kind == EventKind::reinforcement_unloaded) {
                    ++completions;
                    expect(finalize && event.tick == due && event.unit == deployed.front(),
                        "LR5-15: only the exhaustion call reports the first wrapper");
                }
            }
            expect(completions == (finalize ? 1U : 0U), "LR5-15: exactly one completion after the last hold");
        };
        advance(session);
        const auto saved = checkpoint_bytes(session);
        if (resumed) {
            advance(*resumed);
            expect(checkpoint_bytes(*resumed) == saved, "LR5-19: restored and uninterrupted mixed drops agree through handoff");
        }
        const auto rows = session.land_landings();
        testing::require(rows.size() == 1, "LR5-11: mixed transport remains through takeoff");
        const auto& row = rows.front();
        const auto& state = checkpoint_detail::Access::state_for_testing(session);
        if (finalize) {
            const auto expected_share = population_share(*binding.company.population_value, static_cast<std::uint32_t>(order.size()));
            expect(row.phase == 3 && row.groups_done == ends.size() && row.deployed.empty()
                    && state.land->landed == deployed && state.shares.size() == order.size(),
                "LR5-16: departure clears pending IDs and charges exactly the delivered bodies");
            for (const auto id : deployed) {
                const auto unit = session.unit_state(id);
                const auto share = state.shares.find(id);
                expect(unit && (unit->type_id == company_type ? share == state.shares.end()
                    : share != state.shares.end() && share->second.owner == 1 && share->second.share == expected_share),
                    "LC-50: mixed deployment keeps the authored population denominator");
            }
            if (order == "BAA") {
                // No active timer on departure. Three singletons would have been legal under the old bound.
                auto probe = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), serial));
                ++checkpoint_detail::Access::state_for_testing(probe.session).land->landings.front().next_group;
                const auto bad = resumed->load_land_checkpoint_state(take(probe.session.save_land_checkpoint_state()));
                expect(!bad && bad.error().message == "land landing cursor disagrees with deployment",
                    "LR5-19: a departing cursor cannot exceed the number of authored calls");
            }
            break;
        }

        const auto begin = call == 0 ? 0U : ends[call - 1];
        testing::require(row.deployed.size() == ends[call] + call + 1, "LR5-11: one wrapper per intact group and the expected bodies");
        expect(row.phase == 2 && row.groups_done == call + 1 && row.hold_until == due + hold
                && std::equal(deployed.begin(), deployed.end(), row.deployed.begin())
                && pending_locked(session, row.deployed) && state.shares.empty(),
            "LR5-14: earlier group IDs stay locked alongside each new group");
        const auto spots = take(land_company_placement_slots(binding, {row.position.x, row.position.y}, row.yaw,
            LandSlotUse::unload));
        testing::require(spots.size() == order.size(), "LR5-12: one unload position per purchased member");
        const auto root = row.deployed[deployed.size()];
        const auto members = session.land_movement()->members();
        const auto squads = session.land_movement()->squads();
        // LR5-12: a group faces as the transport does, but a later squad its bearing from the drop point (zero on the point).
        const bool later_squad = call > 0 && order[begin] == 'A';
        const sim::math::Vec2 drop{row.position.x, row.position.y};
        const auto heading = later_squad && spots[begin].centre == drop ? Fixed{}
            : sim::math::wrap_turn(Fixed::from_raw(take(sim::math::divide(row.yaw, whole(360))).raw()
                + (later_squad ? spots[begin].bearing.raw() : 0)));
        const auto faces = [&](Fixed facing) {
            const auto error = sim::math::wrap_turn(Fixed::from_raw(facing.raw() - heading.raw())).raw();
            return error <= Fixed::scale / 100000 && error >= -Fixed::scale / 100000;
        };
        for (auto i = begin; i < ends[call]; ++i) {
            const auto id = row.deployed[i + call + 1];
            const auto member = std::find_if(members.begin(), members.end(), [id](const auto& m) { return m.object == id; });
            const auto unit = session.unit_state(id);
            expect(unit && unit->position.x == drop.x && unit->position.y == drop.y,
                "LR5-13: every member is created where the transport stands");
            expect(member != members.end() && faces(member->facing) && member->squad < squads.size()
                    && faces(squads[member->squad].facing),
                "LR5-12: every member of a group and its squad are created with the group's heading");
            const auto& state = checkpoint_detail::Access::state_for_testing(session);
            const auto spot = order[begin] == 'A' ? drop : spots[i].position; // these squads' spots lie within 40 units
            expect(state.land->requests.at(root).start == drop && state.land->requests.at(root).end == spot
                    && state.land->searches.contains(root) == (spot != drop),
                "LR5-12/14: a lone unit is sent to its whole-company unload position, a squad with a near spot stays");
            expect(unit && unit->type_id == binding.members[i].type && member != members.end()
                    && member->source == binding.company.members[i] && member->squad < squads.size()
                    && squads[member->squad].object == root && squads[member->squad].has_formation == (order[begin] == 'A'),
                "LR5-11: the next entry selects the group and every member links to its wrapper in source order");
        }
        deployed = row.deployed;
        if (call == 1) {
            auto loaded = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), serial));
            expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == saved,
                "LR5-19: the second hold restores the exact mixed prefix without resimulation");
            resumed.emplace(std::move(loaded.session));
            if (order == "AABAA") {
                auto old = take(checkpoint::parse_checkpoint(saved));
                for (auto& section : old.sections)
                    if (section.id == static_cast<std::uint16_t>(checkpoint::SectionId::land_state)) section.version = 23;
                const auto outer = take(checkpoint::write_checkpoint(old));
                expect(!checkpoint::load_tactical_checkpoint(outer, identities, factory(scene.content), serial),
                    "LR5-19: the outer land section refuses the previous cursor semantics");
                auto bytes = take(session.save_land_checkpoint_state());
                bytes.at(2) = 23;
                expect(!resumed->load_land_checkpoint_state(bytes) && checkpoint_bytes(*resumed) == saved,
                    "LR5-19: the embedded version independently refuses the previous cursor without mutation");
            }
        } else if (call == 2 && order == "AABA") {
            // A valid third hold, then a timer-consistent second hold claiming all four members.
            auto probe = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), serial));
            auto& landing = checkpoint_detail::Access::state_for_testing(probe.session).land->landings.front();
            --landing.next_group;
            landing.phase_frame += hold;
            const auto bad = resumed->load_land_checkpoint_state(take(probe.session.save_land_checkpoint_state()));
            expect(!bad && bad.error().message == "land pending member disagrees with deployed company"
                    && checkpoint_bytes(*resumed) == saved,
                "LR5-19: the second hold cannot already contain the fourth body");
        }
    }
}

// LR5-14/16: every group already on the ground refuses each order until the hold after the last group hands the company
// over. A refused order is dropped, not kept, and the other squad of the same selection obeys it.
void unloading_takes_no_order(const Scene& scene, const std::size_t groups) {
    const sim::InlineExecutor serial;
    auto session = begin_mixed_drop(scene);
    const auto hold = scene.content.land.reinforcement.unload_frames;
    const auto roots_of = [&](const std::vector<sim::EntityId>& ids) {
        std::vector<sim::EntityId> roots;
        for (const auto& squad : session.land_movement()->squads())
            if (std::binary_search(ids.begin(), ids.end(), squad.object)) roots.push_back(squad.object);
        std::sort(roots.begin(), roots.end());
        return roots;
    };
    const auto unselectable = [](const TacticalSession& game) {
        presentation::space::SnapshotIndex index;
        index.refresh(game.snapshot(), 1);
        return index.script_unselectable();
    };
    const auto kind_of = [&](const sim::EntityId id) { return session.unit_state(id)->order.kind; };
    std::uint64_t sequence = 200;
    std::vector<sim::EntityId> deployed, roots;
    for (std::size_t group = 1; group <= groups; ++group) {
        const auto due = 72 + 90 + 30 + group * hold;
        while (session.completed_tick() <= due) take(session.step(serial));
        testing::require(session.land_landings().size() == 1 && session.land_landings().front().groups_done == group,
            "LR5-14: the company is still unloading");
        deployed = session.land_landings().front().deployed;
        roots = roots_of(deployed);
        expect(roots.size() == group && unselectable(session) == deployed,
            "LR5-14: every squad and body of the unloading company is unselectable, and nothing else is");
        if (group == 1) {
            auto loaded = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
                checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), serial));
            take(loaded.session.step(serial));
            expect(unselectable(loaded.session) == deployed, "LR5-19: a restored unloading company stays unselectable");
        }
        auto selection = roots;
        selection.insert(selection.begin(), 1); // the starting squad
        const auto y = whole(group % 2 == 0 ? 200 : 240);
        for (const CommandPayload& payload : {CommandPayload{MovePayload{{whole(200), y, {}}}}, CommandPayload{AttackPayload{2}},
                CommandPayload{StopPayload{}}}) {
            must(session.submit({{session.completed_tick(), 1, sequence++}, selection, payload}));
            const auto step = take(session.step(serial));
            expect(std::any_of(step.diagnostics.begin(), step.diagnostics.end(), [](const auto& row) {
                return row.message.find("still unloading") != std::string::npos;
            }), "LR5-14: the refusal is reported");
            expect(std::all_of(roots.begin(), roots.end(), [&](auto id) { return kind_of(id) == OrderKind::none; }),
                "LR5-14: an unloading squad takes no move, attack or stop");
            // This scene has no weapons, so the attack finds no valid target for the other squad either.
            if (!std::holds_alternative<AttackPayload>(payload))
                expect(kind_of(1) == order_kind(payload), "LR5-14: the other squad of the selection obeys");
            expect(!session.executed_commands().empty() && session.executed_commands().back().units == selection,
                "LR5-14: the replay keeps the selection as issued");
        }
    }
    const auto due = 72 + 90 + 30 + (groups + 1) * hold;
    while (session.completed_tick() <= due) take(session.step(serial));
    expect(unselectable(session).empty(), "LR5-16: one finalize step makes the whole company selectable");
    for (int i = 0; i < 5; ++i) take(session.step(serial));
    expect(std::all_of(roots.begin(), roots.end(), [&](auto id) { return kind_of(id) == OrderKind::none; }),
        "LR5-16: an order given during the unloading does not run afterwards");
    must(session.submit({{session.completed_tick(), 1, sequence}, roots, MovePayload{{whole(480), whole(450), {}}}}));
    take(session.step(serial));
    expect(std::all_of(roots.begin(), roots.end(), [&](auto id) { return kind_of(id) == OrderKind::move; }),
        "LR5-16: every squad of the unloaded company takes the next order");
}

void mixed_unload(const std::shared_ptr<const LandTerrain>& terrain, const std::string& order,
                  const std::vector<std::size_t>& ends, std::optional<std::uint32_t> capacity = 2U) {
    check_unload(mixed_scene(terrain, order, capacity), order, ends);
}

// LR5-10: a held deployment card shortens each unload wait while its seller is allied.
void deploy_card_unload(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    constexpr TypeId card = 9100;
    auto scene = make_two_group_scene(terrain, false);
    CommandBonusProfile effect;
    effect.type = card; effect.battlefield = true; effect.all_allies = true;
    effect.deploy_delta = take(Fixed::from_ratio(-1, 4));
    scene.content.economy.command_bonuses = {effect};
    UpgradeProfile upgrade; upgrade.type = card;
    scene.content.economy.upgrades = {upgrade};
    expect(scene.content.economy.deploy_upgrade(card) && !scene.content.economy.capture_upgrade(card),
        "a held unload modifier is not a capture card");
    BuildOption option;
    option.type = card; option.kind = BuildKind::upgrade; option.queue = BuildQueue::upgrades;
    option.price = whole(200); option.build_frames = option.ai_build_frames = 10; option.available = true;
    option.requirements.current_allies = 1;
    scene.content.economy.menus.front().options.push_back(option);
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    expect(session.build_allowed(1, 4, card), "a regular owned producer sells deployment without a capture point");
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{card}}));
    take(session.step(serial));
    const auto& buyer = session.ledgers().front();
    expect(buyer.credits == whole(800) && buyer.queues[1].size() == 1 && buyer.queues[1].front().type == card
        && buyer.completed.empty(), "the purchase charges once and enters the upgrade queue");
    while (session.completed_tick() < 12) take(session.step(serial));
    const auto& paid = session.ledgers().front();
    expect(paid.queues[1].empty() && paid.completed.size() == 1 && paid.completed.front().type == card
        && paid.completed.front().station == 4 && !session.build_allowed(1, 4, card),
        "completed deployment stays with its producer and uses the allied limit");
    must(session.submit({{12, 1, 2}, {4}, BuyPayload{company_type}}));
    must(session.submit({{72, 1, 3}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
    const auto hold = scene.content.land.reinforcement.unload_frames;
    const auto shortened = hold * 3 / 4;
    std::uint32_t seen = 0;
    while (session.completed_tick() < 400 && seen < 2) {
        take(session.step(serial));
        const auto rows = session.land_landings();
        if (rows.empty() || rows.front().phase != 2 || rows.front().groups_done != seen) continue;
        const auto armed = session.completed_tick() - 1;
        expect(rows.front().hold_until == armed + shortened,
            "LR5-10: 2 s x (1 - 0.25) arms the first wait and every rearm");
        const auto saved = checkpoint_bytes(session);
        const auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), serial));
        expect(checkpoint_bytes(resumed.session) == saved, "a shortened unload wait restores byte for byte");
        ++seen;
    }
    expect(seen == 2, "the drop reaches two shortened waits");
}

// LR5-22..24: an unloaded unit takes an ordinary hit harder until its last vulnerable frame, also across a save. The card
// spares squads, not lone units, and nothing that was there from the start is affected.
void landing_vulnerability(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    constexpr TypeId card = 9100;
    constexpr std::uint32_t frames = 10;
    for (const bool lone : {false, true}) for (const bool held : {false, true}) {
        auto scene = mixed_scene(terrain, lone ? "BB" : "AA", lone ? 1U : 2U);
        DamageRules damage;
        damage.shield_recharge_frames = 30; damage.damage_types = damage.armor_types = 1;
        damage.armor_mods = {whole(1)};
        scene.content.durability.damage = damage;
        for (const auto type : {member_type, solo_type}) {
            DurabilityProfile health;
            health.type_id = type; health.max_hull = whole(100); health.allow_diminishing_firepower = false;
            scene.content.durability.profiles.push_back(health);
        }
        auto& economy = scene.content.economy;
        economy.vulnerability = whole(-2); economy.vulnerability_frames = frames;
        CommandBonusProfile effect;
        effect.type = card; effect.battlefield = true; effect.all_allies = true; effect.spares_landed_squads = true;
        economy.command_bonuses = {effect};
        UpgradeProfile upgrade; upgrade.type = card;
        economy.upgrades = {upgrade};
        expect(economy.deploy_upgrade(card) && !economy.capture_upgrade(card), "LR5-23: the switch alone is a deployment card");
        BuildOption option;
        option.type = card; option.kind = BuildKind::upgrade; option.queue = BuildQueue::upgrades;
        option.price = whole(200); option.build_frames = option.ai_build_frames = 10; option.available = true;
        option.requirements.current_allies = 1;
        economy.menus.front().options.push_back(option);

        auto session = take(TacticalSession::create(scene.setup, scene.content));
        if (held) must(session.submit({{0, 1, 1}, {4}, BuyPayload{card}}));
        must(session.submit({{0, 1, 2}, {4}, BuyPayload{company_type}}));
        must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
        const auto starting = session.land_movement()->members().front().object;
        while (session.completed_tick() < 400
            && (session.land_landings().empty() || session.land_landings().front().groups_done == 0)) take(session.step(serial));
        const auto rows = session.land_landings();
        testing::require(!rows.empty() && rows.front().groups_done == 1, "LR5-22: the first group is unloaded");
        expect((session.ledgers().front().completed.size() == 1) == held, "LR5-23: the card is held before the drop");
        const auto created = session.completed_tick() - 1;
        sim::EntityId landed{};
        for (const auto id : rows.front().deployed) if (session.durability_state(id)) { landed = id; break; }
        testing::require(landed != sim::EntityId{}, "LR5-22: the group has a physical member");

        // One ordinary hit of 4 on each body in the given frame; the hull it costs them.
        const auto hit = [&](TacticalSession& battle, const std::uint64_t frame) {
            while (battle.completed_tick() < frame) take(battle.step(serial));
            auto& state = checkpoint_detail::Access::state_for_testing(battle);
            const auto before = std::pair{battle.durability_state(landed)->hull, battle.durability_state(starting)->hull};
            battle.set_commit_observer([&](const std::string_view, const bool begin) {
                if (!begin) return;
                Hit shot; shot.amount = whole(4); shot.damage_type = 0; shot.projectile = true;
                for (const auto id : {landed, starting}) state.land->attack_hits.push_back({id, 2, shot.amount, shot});
            });
            take(battle.step(serial));
            battle.set_commit_observer({});
            const auto lost = [](const Fixed was, const Fixed is) { return Fixed::from_raw(was.raw() - is.raw()); };
            return std::pair{lost(before.first, battle.durability_state(landed)->hull),
                lost(before.second, battle.durability_state(starting)->hull)};
        };
        const auto saved = checkpoint_bytes(session);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), serial));
        expect(checkpoint_bytes(loaded.session) == saved, "LR5-22: the running time restores byte for byte");
        const auto during = whole(held && !lone ? 4 : 12);
        for (auto* battle : {&session, &loaded.session}) {
            expect(hit(*battle, created + 1) == std::pair{during, whole(4)},
                "LR5-22/23: three times the damage after landing, unless the card spares a squad; none for a starting unit");
            expect(hit(*battle, created + frames) == std::pair{during, whole(4)}, "LR5-22: the last frame still counts");
            expect(hit(*battle, created + frames + 1) == std::pair{whole(4), whole(4)}, "LR5-22: the frame after it does not");
        }
    }
}

constexpr TypeId bombard_card = 9200;

// LC-64..68: a held orbital bombardment card, its recharge, a two-salvo bombardment with scatter, and its save state.
struct BombardRun {
    std::map<std::uint64_t, LandStrikeView> support;
    std::map<std::uint64_t, RejectReason> outcome; // by command sequence
    std::vector<std::pair<std::uint64_t, Projectile>> shots; // completed tick, the new strike projectile
    bool card_after{};
    Bytes end;
};

Scene bombard_scene(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_scene(terrain, Mode{.fight = true});
    auto& bombard = scene.content.land.bombardment;
    LandBombardmentRules::Player row;
    row.player = 1; row.salvos = 2; row.shots_per_salvo = 3;
    row.initial_frames = 4; row.shot_frames = 2; row.salvo_frames = 5; row.blob_size = whole(200);
    for (const auto damage : {7, 9}) {
        LandBombardmentRules::Shot shot;
        shot.profile.damage = whole(damage); shot.profile.speed = whole(20); shot.profile.max_travel = whole(2000);
        shot.blast_range = whole(20);
        row.shots.push_back(shot);
    }
    bombard.players = {row};
    bombard.recharge_frames = 50;
    bombard.offset = {{}, {}, whole(600)};
    bombard.distribution = {0, 3, 1, 2};
    UpgradeProfile card; card.type = bombard_card; card.bombard_term = true; card.consume_after_bombard = true;
    scene.content.economy.upgrades = {card};
    BuildOption option;
    option.type = bombard_card; option.kind = BuildKind::upgrade; option.queue = BuildQueue::upgrades;
    option.price = whole(200); option.build_frames = option.ai_build_frames = 10; option.available = true;
    scene.content.economy.menus.front().options.push_back(option);
    return scene;
}

PlayerCommand strike(std::uint64_t tick, std::uint64_t sequence, LandStrikeKind kind = LandStrikeKind::bombardment) {
    return {{tick, 1, sequence}, {}, LandStrikePayload{kind, {whole(500), whole(500), {}}}};
}

BombardRun bombard_run(const Scene& scene, const std::vector<PlayerCommand>& script, std::uint64_t frames,
    const sim::PartitionExecutor& executor, std::optional<std::uint64_t> restore_at = std::nullopt) {
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{bombard_card}}));
    for (const auto& command : script) must(session.submit(command));
    BombardRun result;
    std::uint64_t seen = 0;
    for (std::uint64_t tick = 0; tick < frames; ++tick) {
        const auto stepped = take(session.step(executor));
        for (const auto& row : stepped.snapshot->land_strikes())
            if (row.player == 1 && row.kind == LandStrikeKind::bombardment) result.support.emplace(tick, row);
        for (const auto& event : stepped.snapshot->events())
            if (event.order == OrderKind::land_strike) result.outcome[event.sequence] = event.reason;
        for (const auto& projectile : session.projectiles()) {
            if (projectile.id <= seen) continue;
            seen = projectile.id;
            if (projectile.shooter == sim::invalid_entity_id) result.shots.emplace_back(tick, projectile);
        }
        if (restore_at && *restore_at == tick) {
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
                checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), executor));
            expect(checkpoint_bytes(resumed.session) == saved, "LC-66: a bombardment under way restores byte for byte");
            session = std::move(resumed.session);
        }
    }
    const auto& ledger = session.ledgers().front();
    result.card_after = std::any_of(ledger.completed.begin(), ledger.completed.end(),
        [](const CompletedBuild& held) { return held.type == bombard_card; });
    result.end = checkpoint_bytes(session);
    return result;
}

double horizontal(const sim::math::Vec3& a, const sim::math::Vec3& b) {
    const auto dx = static_cast<double>(a.x.raw() - b.x.raw()) / static_cast<double>(Fixed::scale);
    const auto dy = static_cast<double>(a.y.raw() - b.y.raw()) / static_cast<double>(Fixed::scale);
    return std::hypot(dx, dy);
}

void orbital_bombardment(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto scene = bombard_scene(terrain);
    // The card completes at tick 11; the recharge from the start ends at tick 50, read by that tick's service.
    const std::vector<PlayerCommand> script{strike(5, 100), strike(30, 101), strike(50, 102),
        strike(51, 103, LandStrikeKind::bombing_run), strike(51, 104), strike(52, 105), strike(80, 106)};
    const auto run = bombard_run(scene, script, 140, serial);
    expect(!run.support.at(5).charged && !run.support.at(5).ready
        && run.support.at(30).charged && !run.support.at(30).ready
        && run.support.at(50).ready && run.support.at(51).charged && !run.support.at(51).ready
        && !run.support.at(80).charged && !run.support.at(80).ready,
        "HCB-46a: meter follows the term but firing also requires recharge and no active salvo");
    expect(run.outcome.at(100) == RejectReason::ability_unavailable && run.outcome.at(101) == RejectReason::ability_unavailable
        && run.outcome.at(102) == RejectReason::ability_unavailable,
        "LC-68: no bombardment before the card is held and the recharge from the start has passed");
    expect(run.outcome.at(103) == RejectReason::ability_unavailable, "LC-58: a player with no bomber has no bombing run");
    expect(run.outcome.at(104) == RejectReason::none, "LC-64: an available bombardment accepts a revealed point");
    expect(run.outcome.at(105) == RejectReason::ability_unavailable, "LC-64: a bombardment under way refuses another call");
    expect(run.outcome.at(106) == RejectReason::ability_unavailable, "LC-68: the used card no longer allows a bombardment");
    const std::vector<std::uint64_t> due{58, 60, 62, 67, 69, 71};
    std::vector<std::uint64_t> fired;
    for (const auto& [tick, shot] : run.shots) fired.push_back(tick);
    expect(fired == due, "LC-66: initial plus shot delay, then shot and salvo delays, each strictly after its due frame");
    const sim::math::Vec3 target{whole(500), whole(500), {}};
    bool placed = run.shots.size() == due.size();
    for (std::size_t i = 0; placed && i < run.shots.size(); ++i) {
        const auto& shot = run.shots[i].second;
        placed = shot.owner == 1 && shot.position.z == whole(600)
            && shot.damage == whole(i < 3 ? 7 : 9);
        const auto spread = horizontal(shot.position, target);
        placed = placed && (i == 0 ? spread == 0.0 : spread >= 19.99 && spread <= 200.01);
    }
    expect(placed, "LC-66/67: the first shot is on the point, later ones scattered from blast range to blob size, "
        "600 above, the last projectile repeating");
    expect(!run.card_after, "LC-68: the bombardment card is used up at the last shot");

    const auto resumed = bombard_run(scene, script, 140, serial, 60);
    expect(resumed.end == run.end && resumed.shots.size() == run.shots.size(), "LC-66: a restore mid-bombardment stays in step");
    test_support::ReverseOrderExecutor reverse(4);
    expect(bombard_run(scene, script, 140, reverse).end == run.end, "LC-67: the scatter does not depend on partition order");
    {
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        must(session.submit(strike(5, 100)));
        for (int tick = 0; tick < 6; ++tick) take(session.step(serial));
        const auto parsed = take(parse_replay(take(write_replay(session.record()))));
        expect(parsed.commands.size() == 1 && parsed.commands.front() == strike(5, 100),
            "replay opcode 74 carries the strike kind and point");
        auto bad = session.record();
        expect(!bad.commands.empty(), "the record holds the executed strike");
        if (!bad.commands.empty()) {
            bad.commands.front().units = {1};
            expect(!write_replay(bad), "a land strike names no units");
        }
    }

    // A network game needs no recharge (LC-68); a match without superweapons refuses (LC-64).
    auto network = scene;
    network.setup.departure_policy = MultiplayerDeparturePolicy{{1, 2}};
    const auto quick = bombard_run(network, {strike(13, 100)}, 30, serial);
    expect(quick.outcome.at(100) == RejectReason::none, "LC-68: a network game bombards as soon as the card is held");
    auto barred = scene;
    barred.setup.match_policy = SkirmishMatchPolicy{.allow_superweapons = false};
    const auto refused = bombard_run(barred, {strike(51, 100)}, 60, serial);
    expect(refused.support.empty(), "HCB-46a: forbidden support has no HUD row");
    expect(refused.outcome.at(100) == RejectReason::ability_unavailable,
        "LC-64: a match without superweapons offers no bombardment");

    // LC-65: a fogged point is refused before availability is read.
    auto fogged = scene;
    fogged.content.fog = take(skirmish::land_fog_rules(terrain->width(), terrain->height(), terrain->spacing(),
        terrain->spacing(), whole(6)));
    SensorProfile sensor; sensor.type_id = member_type; sensor.reveal_range = whole(100);
    fogged.content.sensors.push_back(sensor);
    const auto hidden = bombard_run(fogged, {strike(5, 100), strike(51, 101)}, 60, serial);
    expect(hidden.outcome.at(100) == RejectReason::invalid_position && hidden.outcome.at(101) == RejectReason::invalid_position,
        "LC-65: a fogged point is refused as a position, before availability is read");

    // LC-65, LBS-06: player 2's raised base shield, about 224 from the point, refuses it only inside its radius.
    for (const int radius : {300, 200}) {
        auto shielded = scene;
        shielded.content.land.base_shields = {{shield_type, whole(radius), false}};
        const auto covered = bombard_run(shielded, {strike(5, 100), strike(51, 101)}, 60, serial);
        expect(covered.outcome.at(100) == (radius == 300 ? RejectReason::invalid_position : RejectReason::ability_unavailable)
            && covered.outcome.at(101) == (radius == 300 ? RejectReason::invalid_position : RejectReason::none),
            "LC-65: a point inside a raised base shield is refused as a position; one outside its radius is not");
    }

    // The saved records must match the battle's bombardment rows.
    auto plain = scene;
    plain.content.land.bombardment = {};
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    take(session.step(serial));
    expect(!checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
        checkpoint::tactical_identities(scene.setup.content_identity), factory(plain.content), serial),
        "a save with bombardment records does not load into a battle without them");
}

constexpr TypeId bombing_card = 9201, bomber_type = 9300;

// LC-58..63: a held bombing run card, the recharge from the start, a three-bomber run across the camera box and its bombs.
Scene bombing_scene(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_scene(terrain, Mode{.fight = true});
    auto& bombing = scene.content.land.bombing;
    LandBombingRules::Player row;
    row.player = 1;
    auto& bomber = row.bomber;
    bomber.type = bomber_type; bomber.speed = whole(10); bomber.lift = whole(5); bomber.turn = whole(3);
    bomber.hover = whole(100); bomber.attack_range = whole(150);
    bomber.pulses = 2; bomber.pulse_frames = 3; bomber.recharge_frames = 6;
    ShotProfile shot; shot.damage = whole(11); shot.speed = whole(4); shot.max_travel = whole(2000);
    bomber.shot = shot;
    bombing.players = {row};
    bombing.recharge_frames = 40;
    bombing.box_min = {whole(100), whole(100), {}};
    bombing.box_max = {whole(900), whole(700), {}};
    bombing.preventions = {{shield_type, whole(100)}};
    UpgradeProfile card; card.type = bombing_card; card.bombing_term = true; card.consume_after_bombing = true;
    scene.content.economy.upgrades = {card};
    BuildOption option;
    option.type = bombing_card; option.kind = BuildKind::upgrade; option.queue = BuildQueue::upgrades;
    option.price = whole(200); option.build_frames = option.ai_build_frames = 10; option.available = true;
    scene.content.economy.menus.front().options.push_back(option);
    return scene;
}

PlayerCommand bomb(std::uint64_t tick, std::uint64_t sequence, sim::math::Vec3 point = {whole(500), whole(500), {}}) {
    return {{tick, 1, sequence}, {}, LandStrikePayload{LandStrikeKind::bombing_run, point}};
}

// HCB-46a/b: both services for the same player, with different purchases and recharge frames.
void strike_hud(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = bombard_scene(terrain);
    const auto runs = bombing_scene(terrain);
    scene.content.land.bombing = runs.content.land.bombing;
    scene.content.economy.upgrades.push_back(runs.content.economy.upgrades.front());
    scene.content.economy.menus.front().options.push_back(runs.content.economy.menus.front().options.back());
    const sim::InlineExecutor serial;
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{bombing_card}}));
    const auto bombing = LandStrikeKind::bombing_run;
    const auto orbital = LandStrikeKind::bombardment;
    const sim::math::Vec3 clear_point{whole(500), whole(500), {}};
    const sim::math::Vec3 edge{whole(300), whole(500), {}};
    const auto& rules = scene.content.land.bombing;
    const auto check = [&](std::uint64_t tick, LandStrikeKind kind, sim::math::Vec3 point, bool expected_ready) {
        must(session.submit({{tick, 1, tick}, {}, LandStrikePayload{kind, point}}));
        while (session.completed_tick() < tick) take(session.step(serial));
        const auto before = session.snapshot();
        const auto rows = before->land_strikes();
        const auto row = std::find_if(rows.begin(), rows.end(), [&](const LandStrikeView& view) {
            return view.player == 1 && view.kind == kind;
        });
        expect(rows.size() == 2 && row != rows.end() && row->ready == expected_ready,
            "HCB-46a: both services publish their own recharge and active state");
        expect(!rules.prevents_strike(*before, 1, {kind, point}), "HCB-46b: the ordered point is clear for this kind");
        const auto after = take(session.step(serial)).snapshot;
        const auto events = after->events();
        const auto order = std::find_if(events.begin(), events.end(), [&](const Event& event) {
            return event.order == OrderKind::land_strike && event.sequence == tick;
        });
        expect(row != rows.end() && order != events.end() && row->ready == (order->kind == EventKind::order_accepted),
            "HCB-46a: HUD readiness equals admission of a clear point on the next tick");
    };
    check(19, bombing, clear_point, false);
    for (const auto& view : session.snapshot()->land_strikes())
        expect(view.charged == (view.kind == bombing), "HCB-46a: only the bombing card is held");
    must(session.submit({{20, 1, 20}, {4}, BuyPayload{bombard_card}}));
    check(40, bombing, clear_point, false);
    const auto ready = session.snapshot();
    expect(rules.prevents_strike(*ready, 1, {bombing, edge})
        && !rules.prevents_strike(*ready, 2, {bombing, edge})
        && !rules.prevents_strike(*ready, 1, {bombing, {edge.x, edge.y, whole(1)}}),
        "HCB-46b: bombing prevention includes the 3D edge and excludes the source's owner");
    check(41, bombing, clear_point, true);
    check(42, bombing, clear_point, false);
    check(50, orbital, edge, false);
    check(51, orbital, edge, true);
    check(52, orbital, edge, false);
}

struct BombingTrace {
    std::map<std::uint64_t, RejectReason> outcome;
    std::vector<std::pair<std::uint64_t, Projectile>> bombs;
    std::vector<std::vector<TacticalSession::LandBombingView>> views; // after each tick
    std::vector<std::vector<UnitState>> live_bombers; // the live objects of the bomber type after each tick
    std::set<sim::EntityId> destroyed;
    bool card_after{};
    Bytes end;
};

BombingTrace bombing_trace(const Scene& scene, const std::vector<PlayerCommand>& script, std::uint64_t frames,
    const sim::PartitionExecutor& executor, std::optional<std::uint64_t> restore_at = std::nullopt) {
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{bombing_card}}));
    for (const auto& command : script) must(session.submit(command));
    BombingTrace result;
    std::uint64_t seen = 0;
    for (std::uint64_t tick = 0; tick < frames; ++tick) {
        const auto stepped = take(session.step(executor));
        for (const auto& event : stepped.snapshot->events())
            if (event.order == OrderKind::land_strike) result.outcome[event.sequence] = event.reason;
        for (const auto& projectile : session.projectiles()) {
            if (projectile.id <= seen) continue;
            seen = projectile.id;
            if (projectile.shooter == sim::invalid_entity_id) result.bombs.emplace_back(tick, projectile);
        }
        result.views.push_back(session.land_bombing_runs());
        for (const auto& event : stepped.snapshot->events())
            if (event.kind == EventKind::unit_destroyed) result.destroyed.insert(event.unit);
        auto& bombers = result.live_bombers.emplace_back();
        for (const auto& unit : session.units()) if (unit.type_id == bomber_type) bombers.push_back(unit);
        if (restore_at && *restore_at == tick) {
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
                checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), executor));
            expect(checkpoint_bytes(resumed.session) == saved, "LC-61: a bombing run under way restores byte for byte");
            session = std::move(resumed.session);
        }
    }
    const auto& ledger = session.ledgers().front();
    result.card_after = std::any_of(ledger.completed.begin(), ledger.completed.end(),
        [](const CompletedBuild& held) { return held.type == bombing_card; });
    result.end = checkpoint_bytes(session);
    return result;
}

double real(const Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); }
bool near_point(const sim::math::Vec3& a, const double x, const double y, const double z, const double tolerance = 0.01) {
    return std::abs(real(a.x) - x) <= tolerance && std::abs(real(a.y) - y) <= tolerance && std::abs(real(a.z) - z) <= tolerance;
}

void bombing_runs(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto scene = bombing_scene(terrain);
    // The card completes at tick 11; the recharge from the start ends at tick 40, read by that tick's service. The enemy's
    // prevention structure (unit 7) stands at (300, 600) with a radius of 100.
    const std::vector<PlayerCommand> script{bomb(5, 200), bomb(40, 201, {whole(300), whole(500), {}}), bomb(40, 202),
        bomb(41, 203), bomb(42, 204)};
    const auto run = bombing_trace(scene, script, 170, serial);
    expect(run.outcome.at(200) == RejectReason::ability_unavailable && run.outcome.at(202) == RejectReason::ability_unavailable,
        "LC-59/61: no bombing run before the card is held and the full interval from the start has passed");
    expect(run.outcome.at(201) == RejectReason::invalid_position,
        "LC-63: a point exactly the prevention radius from an enemy structure is refused, before availability is read");
    expect(run.outcome.at(203) == RejectReason::none, "LC-60: an available bombing run accepts a revealed point");
    expect(run.outcome.at(204) == RejectReason::ability_unavailable, "LC-61: a run under way refuses another call");
    expect(run.views.size() == 170 && run.views[39].size() == 1 && !run.views[39].front().available
        && run.views[40].front().available, "LC-59: the recharge from the start ends on its frame");

    // LC-60: the target (500, 500) lies straight above the box centre (500, 400), so the run enters at the bottom edge and
    // leaves at the top, heading a quarter turn; the wing bombers fly 70 behind and 70 to either side.
    const auto& started = run.views[41].front();
    expect(started.active && !started.available && started.last_run_frame == 41 && started.bombers.size() == 3
        && started.heading == Fixed::from_raw(Fixed::scale / 4), "LC-60: three bombers start on the run's heading");
    if (started.bombers.size() == 3) {
        expect(near_point(started.bombers[0].end, 500, 700, 0) && near_point(started.bombers[1].end, 430, 630, 0)
            && near_point(started.bombers[2].end, 570, 630, 0), "LC-60: each bomber's path ends on the exit edge, offset");
        expect(near_point(started.bombers[0].marker, 500, 500, 0) && near_point(started.bombers[1].marker, 430, 430, 0)
            && near_point(started.bombers[2].marker, 570, 430, 0), "LC-60: each bomber's marker is the target offset the same way");
    }
    // Flight: every frame each bomber advances at most its speed along the heading, never turns, and pitches by at most its
    // lift; it climbs towards Hover_Offset above the ground.
    std::uint64_t ended = 0;
    bool flown = true, climbed = false;
    for (std::uint64_t tick = 42; tick < run.views.size() && !ended; ++tick) {
        const auto& before = run.views[tick - 1].front();
        const auto& after = run.views[tick].front();
        if (!after.active) { ended = tick; break; }
        if (after.bombers.size() != before.bombers.size()) continue; // a bomber left at its path's end
        for (std::size_t i = 0; i < after.bombers.size(); ++i) {
            const auto& a = before.bombers[i];
            const auto& b = after.bombers[i];
            const auto advance = real(b.position.y) - real(a.position.y);
            flown = flown && std::abs(real(b.position.x) - real(a.position.x)) < 1e-3 && advance > 0 && advance <= 10.0001
                && std::abs(real(b.pitch) - real(a.pitch)) <= 5.0001 && real(b.position.y) <= real(b.end.y);
            climbed = climbed || real(b.position.z) >= 95;
        }
    }
    expect(flown && climbed, "LC-60: a bomber flies straight at most its speed a frame, pitching within its lift, and climbs");
    expect(ended > 41 + 60, "LC-61: the run lasts until the last bomber crosses its path's end");
    // LC-60, LC-61: from the run's first frame its bombers are live objects of the caller, posed by their records; one that
    // crosses its path's end leaves the battle without dying.
    bool posed = run.live_bombers[40].empty();
    for (std::uint64_t tick = 41; tick < run.views.size(); ++tick) {
        const auto& view = run.views[tick].front();
        const auto& live = run.live_bombers[tick];
        posed = posed && live.size() == view.bombers.size();
        for (std::size_t i = 0; posed && i < live.size(); ++i)
            posed = live[i].entity_id == view.bombers[i].object && live[i].owner == 1
                && live[i].position == view.bombers[i].position;
    }
    expect(posed, "LC-60: the run's bombers are live objects of the caller, posed by their records every frame");
    std::set<sim::EntityId> flying;
    for (const auto& bomber : started.bombers) flying.insert(bomber.object);
    expect(flying.size() == 3 && !flying.contains(sim::invalid_entity_id)
            && std::none_of(flying.begin(), flying.end(), [&](sim::EntityId id) { return run.destroyed.contains(id); }),
        "LC-61: a bomber that crosses its path's end leaves the battle without dying");
    if (ended) {
        const auto& over = run.views[ended].front();
        expect(over.bombers.empty() && over.available_frame == ended + 40 && !over.available,
            "LC-61: the last bomber gone ends the run and starts the recharge");
        expect(!run.card_after, "LC-61: the bombing run card is used up when the run ends");
    }
    // LC-69: bombs fall only while a bomber's marker is within its attack range, every bomber in step (their paths are
    // translates), at the pulse delay within a burst and the recharge after it.
    std::map<std::uint64_t, std::size_t> per_tick;
    bool dropped = !run.bombs.empty();
    for (const auto& [tick, shot] : run.bombs) {
        ++per_tick[tick];
        const auto& view = run.views[tick].front();
        bool in_range = false;
        for (const auto& bomber : view.bombers)
            in_range = in_range || (horizontal(bomber.marker, shot.position) <= 150.0001
                && horizontal(bomber.position, shot.position) < 1e-3);
        dropped = dropped && in_range && shot.owner == 1 && shot.damage == whole(11) && real(shot.step.y) > 0
            && std::abs(real(shot.step.x)) < 1e-3;
    }
    std::vector<std::uint64_t> gaps;
    for (auto it = per_tick.begin(); it != per_tick.end(); ++it) {
        dropped = dropped && it->second == 3;
        if (it != per_tick.begin()) gaps.push_back(it->first - std::prev(it)->first);
    }
    for (std::size_t i = 0; i < gaps.size(); ++i) dropped = dropped && gaps[i] == (i % 2 == 0 ? 3U : 6U);
    if (!per_tick.empty()) {
        const auto first = per_tick.begin()->first;
        const auto& prior = run.views[first - 1].front();
        dropped = dropped && !prior.bombers.empty()
            && horizontal(prior.bombers[0].position, prior.bombers[0].marker) > 150;
    }
    expect(dropped && per_tick.size() >= 4, "LC-69: three bombs a drop, 3 then 6 frames apart, from the frame the marker comes "
        "into range, each released along its bomber's facing");

    // LC-61: a bomber killed in combat drops out with its marker and the others fly on; the last one killed ends the run.
    auto armed = scene;
    DurabilityProfile hull;
    hull.type_id = bomber_type; hull.max_hull = whole(4); hull.allow_diminishing_firepower = false;
    armed.content.durability.profiles.push_back(hull);
    std::sort(armed.content.durability.profiles.begin(), armed.content.durability.profiles.end(),
        [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    if (started.bombers.size() == 3) {
        auto shooting = script;
        shooting.push_back({{50, 1, 900}, {started.bombers[1].object}, DamagePayload{whole(100)}});
        shooting.push_back({{52, 1, 901}, {started.bombers[0].object, started.bombers[2].object}, DamagePayload{whole(100)}});
        const auto shot = bombing_trace(armed, shooting, 60, serial);
        const auto& hit = shot.views[50].front();
        expect(shot.views[49].front().bombers.size() == 3 && hit.active && hit.bombers.size() == 2
                && hit.bombers[0].object == started.bombers[0].object && hit.bombers[1].object == started.bombers[2].object
                && shot.destroyed.contains(started.bombers[1].object) && shot.live_bombers[50].size() == 2
                && shot.views[51].front().active,
            "LC-61: a bomber killed in combat drops out with its marker, and the others fly on");
        const auto& last = shot.views[52].front();
        expect(!last.active && last.bombers.empty() && last.available_frame == 52 + 40 && shot.live_bombers[52].empty()
                && !shot.card_after,
            "LC-61: the last bomber killed ends the run, starts the recharge and uses up the card");
        const auto restored = bombing_trace(armed, shooting, 60, serial, 51);
        expect(restored.end == shot.end, "LC-61: a restore after a bomber's death stays in step");
    }
    const auto resumed = bombing_trace(scene, script, 170, serial, 70);
    expect(resumed.end == run.end && resumed.bombs.size() == run.bombs.size(), "LC-61: a restore mid-run stays in step");
    test_support::ReverseOrderExecutor reverse(4);
    expect(bombing_trace(scene, script, 170, reverse).end == run.end, "LC-60: the run does not depend on partition order");

    // LC-63: just outside the radius, or within the caller's own structure's radius, the point is accepted.
    const sim::math::Vec3 outside{whole(300), Fixed::from_raw(whole(500).raw() - 1), {}};
    expect(bombing_trace(scene, {bomb(41, 300, outside)}, 45, serial).outcome.at(300) == RejectReason::none,
        "LC-63: a point just beyond the prevention radius is accepted");
    auto own = scene;
    for (auto& unit : own.setup.units) if (unit.entity_id == 7) unit.owner = 1;
    expect(bombing_trace(own, {bomb(41, 301, {whole(300), whole(500), {}})}, 45, serial).outcome.at(301) == RejectReason::none,
        "LC-63: the caller's own structure does not prevent its run");
    // A network game needs no recharge; a match without superweapons offers no run (LC-61).
    auto network = scene;
    network.setup.departure_policy = MultiplayerDeparturePolicy{{1, 2}};
    expect(bombing_trace(network, {bomb(13, 400)}, 20, serial).outcome.at(400) == RejectReason::none,
        "LC-61: a network game offers the run as soon as the card is held");
    auto barred = scene;
    barred.setup.match_policy = SkirmishMatchPolicy{.allow_superweapons = false};
    expect(bombing_trace(barred, {bomb(41, 401)}, 45, serial).outcome.at(401) == RejectReason::ability_unavailable,
        "LC-61: a match without superweapons offers no bombing run");
    // The saved records must match the battle's bombing run rows.
    auto plain = scene;
    plain.content.land.bombing = {};
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    take(session.step(serial));
    expect(!checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
        checkpoint::tactical_identities(scene.setup.content_identity), factory(plain.content), serial),
        "a save with bombing run records does not load into a battle without them");
}

bool near(const sim::math::Vec3& position, const std::int64_t x, const std::int64_t y) {
    constexpr std::int64_t tolerance = Fixed::scale / 50;
    const auto close = [&](const Fixed value, const std::int64_t expected) {
        const auto difference = value.raw() - expected * Fixed::scale;
        return (difference < 0 ? -difference : difference) <= tolerance;
    };
    return close(position.x, x) && close(position.y, y);
}

bool near(const sim::math::Vec3& position, const sim::math::Vec2 expected, const Fixed tolerance) {
    const auto close = [&](const Fixed a, const Fixed b) {
        const auto difference = a.raw() - b.raw();
        return (difference < 0 ? -difference : difference) <= tolerance.raw();
    };
    const bool result = close(position.x, expected.x) && close(position.y, expected.y);
    if (!result) std::cerr << "at " << position.x.raw() << ',' << position.y.raw() << " instead of "
        << expected.x.raw() << ',' << expected.y.raw() << '\n';
    return result;
}

// LR5-12..14 (#12885): the walk from the transport to the unload spots.
void walk_out(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const sim::math::Vec2 drop{whole(480), whole(300)};
    const auto passengers = [](const TacticalSession& session, const std::size_t starting) {
        std::vector<LandMovingMember> rows(session.land_movement()->members().begin(), session.land_movement()->members().end());
        rows.erase(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(starting));
        return rows;
    };
    const auto faces = [](const Fixed facing, const Fixed heading) {
        const auto error = sim::math::wrap_turn(Fixed::from_raw(facing.raw() - heading.raw())).raw();
        return error <= Fixed::scale / 1000 && error >= -Fixed::scale / 1000;
    };
    const auto restored = [&](const TacticalSession& session, const Scene& scene, const char* message) {
        const auto saved = checkpoint_bytes(session);
        const auto loaded = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), serial));
        expect(checkpoint_bytes(loaded.session) == saved, message);
    };
    auto scene = mixed_scene(terrain, "BBB", 1U);
    scene.content.land.reinforcement.unload_frames = 90;
    scene.content.economy.players.front().reinforcement_yaw = whole(90);
    auto& binding = scene.content.land.companies.front();
    for (auto& source : binding.company.members) source.kind = units::LandObjectKind::vehicle;
    for (auto& body : binding.members) {
        body.hard_x = whole(12); body.hard_y = whole(10); body.formation_spacing = whole(1);
    }
    const auto quarter = Fixed::from_ratio(1, 4).value();
    const auto spots = take(land_company_placement_slots(binding, drop, whole(90), LandSlotUse::unload));
    {
        // Each unit leaves the transport as it is created and turns back to the transport's heading at its spot.
        auto session = begin_mixed_drop(scene);
        const auto starting = session.land_movement()->members().size();
        for (std::size_t i = 0; i < spots.size(); ++i) {
            const auto created = 72 + 90 + 30 + (i + 1) * 90;
            while (session.completed_tick() <= created) take(session.step(serial));
            auto rows = passengers(session, starting);
            testing::require(rows.size() == i + 1, "LR5-11: one unit per hold");
            expect(rows.back().position == drop && faces(rows.back().facing, quarter), "LR5-13: a unit is created at the transport");
            while (session.completed_tick() <= created + 10) take(session.step(serial));
            rows = passengers(session, starting);
            expect(rows.back().position != drop, "LR5-14: it walks at once");
            if (i == 1) restored(session, scene, "LR5-14: a walk off the transport restores byte for byte");
            while (session.completed_tick() < created + 90) take(session.step(serial));
            rows = passengers(session, starting);
            expect(near({rows[i].position.x, rows[i].position.y, {}}, spots[i].position, whole(3)), "LR5-14: it stops at its spot");
            expect(faces(rows[i].facing, quarter), "LR5-14: it ends with the transport's heading");
        }
    }
    {
        // Should_Reinforcements_Move off, and a flying locomotor: on the spot at once, also across blocked ground.
        std::vector<std::string> ground(40, std::string(48, '.'));
        for (std::size_t y = 12; y <= 18; ++y) for (std::size_t x = 23; x <= 25; ++x) ground[y][x] = '#';
        for (const bool flying : {false, true}) {
            auto fixed = scene;
            fixed.content.land_terrain = make_field(ground).terrain;
            auto& row = fixed.content.land.companies.front().company;
            row.locomotion.resize(row.members.size());
            for (std::size_t i = 0; i < row.members.size(); ++i) {
                if (flying) row.members[i].locomotor = "FLYING_LOCOMOTOR";
                else row.locomotion[i].reinforcements_move = false;
            }
            auto session = begin_mixed_drop(fixed);
            const auto starting = session.land_movement()->members().size();
            while (session.completed_tick() <= 72 + 90 + 30 + 3 * 90) take(session.step(serial));
            const auto rows = passengers(session, starting);
            testing::require(rows.size() == spots.size(), "LR5-14: three units stand on the ground");
            for (std::size_t i = 0; i < rows.size(); ++i)
                expect(rows[i].position != drop && faces(rows[i].facing, quarter)
                        && !checkpoint_detail::Access::state_for_testing(session).land->searches.contains(
                            session.land_movement()->squads()[rows[i].squad].object),
                    "LR5-14: a unit that does not move off never stands at the transport");
        }
    }
    // Three squads of five, 81 units apart: the outer ones walk, the middle one's spot is the transport.
    const std::string order(15, 'A');
    auto troops = mixed_scene(terrain, order, 5U);
    troops.content.land.reinforcement.use_points = false; // the front rank reaches past the captured point's circle
    auto& squads = troops.content.land.companies.front();
    squads.company.team_type_authored = true;
    squads.company.team_locomotor = "LAND_TEAM_CONTAINER_LOCOMOTOR";
    squads.formation_spacing = Fixed::from_ratio(1, 2).value();
    for (auto& body : squads.members) {
        body.hard_x = body.hard_y = whole(11);
        body.locomotion.radius = Fixed::from_ratio(9, 2).value();
    }
    const auto rows = take(land_company_placement_slots(squads, drop, {}, LandSlotUse::unload));
    testing::require(rows.size() == 15 && rows[0].centre && rows[5].centre == drop && rows[10].centre,
        "LR5-12: the middle squad's spot is the drop point");
    auto session = begin_mixed_drop(troops);
    const auto starting = session.land_movement()->members().size();
    while (session.completed_tick() <= 212) take(session.step(serial));
    auto landed = passengers(session, starting);
    expect(landed.size() == 5 && std::all_of(landed.begin(), landed.end(), [&](const auto& row) { return row.position == drop; }),
        "LR5-13: a squad is created at the transport");
    while (session.completed_tick() <= 225) take(session.step(serial));
    restored(session, troops, "LR5-14: a squad on its way restores byte for byte");
    while (session.completed_tick() < 600) take(session.step(serial));
    landed = passengers(session, starting);
    testing::require(landed.size() == 15 && session.land_landings().empty(), "LR5-15: every soldier is delivered");
    for (const std::size_t first : {0U, 5U, 10U}) {
        const auto& squad = session.land_movement()->squads()[landed[first].squad];
        expect(near({squad.position.x, squad.position.y, {}}, *rows[first].centre, whole(3)), "LR5-12: each squad stands at its centre");
        for (std::size_t i = first; i < first + 5; ++i)
            for (std::size_t j = first; j < i; ++j)
                expect(landed[i].position != landed[j].position, "WLPA-84: its soldiers have spread out in rows");
    }
}

void whole_company_fit(const std::shared_ptr<const LandTerrain>& terrain) {
    // LR5-12: two launchers and two smaller spotters use the first launcher's footprint.
    // The front launchers' soft circles overlap even with clear hard boxes.
    auto scene = mixed_scene(terrain, "BBBB", 1U);
    auto& binding = scene.content.land.companies.front();
    binding.formation_spacing = Fixed::from_ratio(7, 4).value();
    for (std::size_t i = 0; i < binding.members.size(); ++i) {
        const bool launcher = i < 2;
        auto& source = binding.company.members[i];
        source.type = launcher ? "synthetic-launcher" : "synthetic-spotter";
        source.kind = units::LandObjectKind::vehicle;
        auto& body = binding.members[i];
        body.type = launcher ? 15 : 16;
        body.hard_x = launcher ? whole(33) : Fixed::from_ratio(21, 4).value();
        body.hard_y = launcher ? Fixed::from_ratio(33, 2).value() : Fixed::from_ratio(21, 4).value();
        body.formation_spacing = launcher ? binding.formation_spacing : Fixed::from_ratio(1, 2).value();
        body.locomotion.radius = Fixed::from_ratio(launcher ? 37957 : 7895, 1000).value();
        body.locomotion.collision_class = units::LandCollisionGroup::vehicle;
    }
    const sim::InlineExecutor serial;
    auto paid = take(TacticalSession::create(scene.setup, scene.content));
    must(paid.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    while (paid.completed_tick() < 70) take(paid.step(serial));
    const sim::math::Vec3 clear_site{whole(480), whole(300), {}};
    // Only the rear spotter would occupy the existing soldier's position.
    const sim::math::Vec3 occupied{Fixed::from_ratio(701, 2).value(), whole(330), {}};
    const sim::math::Vec3 outside{whole(520), whole(300), {}}; // the front rank exceeds point coverage
    for (const auto& site : {occupied, outside, clear_site}) {
        const bool legal = site == clear_site;
        const bool admitted = take(paid.reinforcement_point(1, company_type, site));
        if (admitted != legal) {
            const auto slots = take(land_company_placement_slots(binding, {site.x, site.y}, {}));
            std::cerr << "LC-43/44: expected " << legal << " at " << site.x.raw() << ',' << site.y.raw() << " with slots";
            for (const auto& slot : slots) std::cerr << " (" << slot.position.x.raw() << ',' << slot.position.y.raw() << ')';
            std::cerr << '\n';
        }
        expect(admitted == legal, "LC-43/44: preview requires every rank to be clear and covered");
        const auto tick = paid.completed_tick();
        must(paid.submit({{tick, 1, 100 + tick}, {}, ReinforcePayload{company_type, site}}));
        const auto step = take(paid.step(serial));
        const auto events = step.snapshot->events();
        expect(std::any_of(events.begin(), events.end(), [&](const auto& event) {
            return event.sequence == 100 + tick && event.kind == (legal ? EventKind::order_accepted : EventKind::order_rejected)
                && event.reason == (legal ? RejectReason::none : RejectReason::invalid_position);
        }) && paid.ledgers().front().pool.size() == (legal ? 0U : 1U),
            "LC-42: only the clear drop consumes the purchased company");
    }
    expect(!take(paid.reinforcement_point(1, company_type, clear_site)), "LC-48: the in-flight reservation still counts");
    check_unload(scene, "BBBB", {1, 2, 3, 4});

    // A permitted direct creation uses every tested position without a transport or a ring search.
    scene.setup.debug_permitted = true;
    scene.content.land.reinforcement.base_capacity = 4;
    scene.content.land.reinforcement.use_points = false;
    const std::vector<Fixed> offsets{Fixed{}, whole(68), Fixed::from_ratio(449, 4).value(), Fixed::from_ratio(531, 4).value()};
    const auto ranks = take(land_company_placement_slots(binding, {}, {}));
    testing::require(ranks.size() == offsets.size(), "LC-80: one preview slot per source member");
    const auto front = Fixed::from_ratio(101, 2).value();
    const auto side = ranks[2].local.y;
    expect(side > whole(72) && side < whole(73)
        && ranks[0].local == sim::math::Vec2{front, Fixed::from_raw(-side.raw())}
        && ranks[1].local == sim::math::Vec2{front, {}} && ranks[2].local.x == front
        && ranks[3].local == sim::math::Vec2{Fixed::from_raw(-front.raw()), {}},
        "LR5-12: three front slots and a centred rear slot at the first footprint's depth");
    // At occupied the soldier blocks the paid rear rank but leaves the direct row clear.
    for (const auto& site : {clear_site, occupied}) {
        auto direct = take(TacticalSession::create(scene.setup, scene.content));
        const auto first = direct.next_entity_id();
        PlayerCommand create{{0, 1, 10}, {}, ScriptCreateObjectPayload{company_type, 1, site, console_spawn_reference(10)}};
        create.debug = true;
        must(direct.submit(create));
        take(direct.step(serial));
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            const auto unit = direct.unit_state(first + 1 + static_cast<sim::EntityId>(i));
            expect(unit && unit->type_id == binding.members[i].type && unit->position.x == site.x
                && unit->position.y.raw() == site.y.raw() + offsets[i].raw(), "the console creates each exact member");
        }
        const auto saved = checkpoint_bytes(direct);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(scene.setup.content_identity),
            factory(scene.content), serial));
        expect(checkpoint_bytes(loaded.session) == saved, "the exact company restores with its positions and identities");
    }

    const auto preview = [&] {
        auto game = take(TacticalSession::create(scene.setup, scene.content));
        return take(game.reinforcement_point(1, company_type, clear_site));
    };
    // The rear spotter's slot is on impassable ground: the drop is accepted (LC-43) and that member stays at the
    // transport (LR5-14). No member is lost.
    std::vector<std::string> ground(40, std::string(48, '.'));
    ground[15][21] = '#';
    auto cliff = scene;
    cliff.content.land_terrain = make_field(ground).terrain;
    {
        auto game = begin_mixed_drop(cliff);
        while (game.completed_tick() < 72) take(game.step(serial));
        expect(take(game.reinforcement_point(1, company_type, clear_site)), "LC-43: impassable ground under a slot refuses nothing");
        while (game.completed_tick() < 500) take(game.step(serial));
        const auto slots = take(land_company_placement_slots(binding, {clear_site.x, clear_site.y}, {}));
        std::vector<LandMovingMember> landed;
        for (const auto& member : game.land_movement()->members())
            if (member.source.type == "synthetic-launcher" || member.source.type == "synthetic-spotter") landed.push_back(member);
        testing::require(landed.size() == 4, "LR5-14: every member lands although one slot is impassable");
        for (std::size_t i = 0; i < 3; ++i)
            // The front launchers' slots are 72 apart and their circles need 76, so they end a few units outside them.
            expect(near({landed[i].position.x, landed[i].position.y, {}}, slots[i].position, whole(8)),
                "LR5-14: the members on open ground walk to their slots");
        expect(landed[3].position == sim::math::Vec2{clear_site.x, clear_site.y},
            "LR5-14: the member without a reachable slot stays at the transport");
    }
    // Blocked ground around the drop point, wider than the search for room near a slot (132 units): 18 by 19 cells of 20.
    auto wide = std::vector<std::string>(40, std::string(48, '.'));
    for (std::size_t y = 6; y <= 24; ++y) for (std::size_t x = 16; x <= 33; ++x) wide[y][x] = '#';
    const auto drop_on = [&](const Scene& source, const std::vector<std::string>& field, const bool search) {
        auto blocked = source;
        blocked.content.land_terrain = make_field(field).terrain;
        // The search tries its ring only where points are required. Without them it offers the requested place itself.
        if (search) blocked.content.land.reinforcement.use_points = true;
        auto game = take(TacticalSession::create(blocked.setup, blocked.content));
        const auto first_id = game.next_entity_id();
        must(game.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        const PlayerCommand drop{{72, 1, 103}, {}, ReinforcePayload{company_type, clear_site}};
        if (search) must(game.submit_reinforcement_search(drop, {7, 0}));
        else must(game.submit(drop));
        std::size_t refused = 0;
        while (game.completed_tick() < 340) {
            const auto step = take(game.step(serial));
            for (const auto& event : step.snapshot->events())
                refused += event.kind == EventKind::order_rejected && event.player == 1;
        }
        expect(refused == 0 && game.ledgers().front().pool.empty() && game.land_landings().empty(),
            "LR5-14: a drop on blocked ground finishes and refunds nothing");
        if (search) {
            // The first ring position, (425,300), lies on the blocked ground. The original's check accepts it too.
            const auto result = game.reinforcement_search_result(1, 7);
            expect(result && result->valid && result->candidates == 1 && near(result->position, 425, 300),
                "WLAI-23: the first ring position is offered although its ground is blocked");
        }
        const auto saved = checkpoint_bytes(game);
        const auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(blocked.setup.content_identity), factory(blocked.content), serial));
        expect(checkpoint_bytes(resumed.session) == saved, "members on blocked ground restore byte for byte");
        std::vector<LandMovingMember> landed;
        for (const auto& member : game.land_movement()->members()) if (member.object >= first_id) landed.push_back(member);
        return landed;
    };
    const auto all_at = [](const std::vector<LandMovingMember>& landed, const std::size_t count, const std::int64_t x) {
        return landed.size() == count && std::all_of(landed.begin(), landed.end(), [&](const auto& member) {
            return near({member.position.x, member.position.y, {}}, x, 300) && member.position == landed.front().position; });
    };
    expect(all_at(drop_on(scene, wide, false), 4, 480), "LR5-14: a drop on blocked ground leaves all four members at the transport");
    expect(all_at(drop_on(scene, wide, true), 4, 425), "WLAI-23: an AI company offered blocked ground lands once, at the transport");
    // An open pocket of 5 by 5 cells, 80 below the drop point, has room for a launcher. The original does not look for it.
    auto pocket = wide;
    for (std::size_t y = 17; y <= 21; ++y) for (std::size_t x = 22; x <= 26; ++x) pocket[y][x] = '.';
    expect(all_at(drop_on(scene, pocket, false), 4, 480), "LR5-14: nobody moves from the transport to open ground close by");
    {
        // One open row of cells leads to the second launcher's and the rear spotter's slots, narrower than the launcher.
        auto lane = wide;
        for (std::size_t x = 16; x <= 33; ++x) lane[15][x] = '.';
        const auto landed = drop_on(scene, lane, false);
        testing::require(landed.size() == 4, "LR5-14: a narrow way to a slot loses nobody");
        const sim::math::Vec2 transport{clear_site.x, clear_site.y};
        expect(landed[0].position == transport && landed[2].position == transport,
            "LR5-14: the members beside the lane stay at the transport");
        // The ground is tested one cell at a time (LP-03, LP-21), whatever the width of the body. So a member whose straight line
        // is open is created at the transport like the others and sent to its slot.
        auto narrow = scene;
        narrow.content.land_terrain = make_field(lane).terrain;
        for (auto& body : narrow.content.land.companies.front().members) body.locomotion.occupation_width = 1; // 1x1, as the loader gives
        auto game = begin_mixed_drop(narrow);
        const auto slots = take(land_company_placement_slots(binding, transport, {}, LandSlotUse::unload));
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const auto created = 72 + 90 + 30 + (i + 1) * narrow.content.land.reinforcement.unload_frames;
            while (game.completed_tick() <= created) take(game.step(serial));
            const auto landings = game.land_landings();
            testing::require(landings.size() == 1 && landings.front().deployed.size() == 2 * (i + 1), "LR5-11: one unit per hold");
            const auto root = landings.front().deployed[2 * i];
            const auto unit = game.unit_state(landings.front().deployed[2 * i + 1]);
            expect(unit && sim::math::Vec2{unit->position.x, unit->position.y} == transport,
                "LR5-13: a member with a narrow way is created at the transport");
            const bool open = i == 1 || i == 3;
            const auto& land = *checkpoint_detail::Access::state_for_testing(game).land;
            const auto& order = land.requests.at(root);
            expect(order.start == transport && order.end == (open ? slots[i].position : transport) && land.searches.contains(root) == open,
                "LR5-14: a member whose straight line is open is sent to its slot, however narrow the way");
        }
    }
    // An object on the same cell does refuse, by the member's hard box.
    constexpr TypeId object_type = 62;
    const auto with_object = [&](const std::uint32_t cell) {
        auto changed = scene;
        UnitState object; object.entity_id = 10; object.type_id = object_type; object.owner = neutral_player;
        object.position = {whole(cell % 48 * 20), whole(cell / 48 * 20), {}};
        changed.setup.units.push_back(object);
        changed.content.land.static_objects = {object_type};
        LandOccupation occupation;
        occupation.object = object.entity_id; occupation.primary_passability = wall; occupation.primary_cells = {cell};
        changed.content.land.occupations = {occupation};
        auto game = take(TacticalSession::create(changed.setup, changed.content));
        return take(game.reinforcement_point(1, company_type, clear_site));
    };
    expect(!with_object(15 * 48 + 21), "LC-43: an object under the rear spotter's box refuses the company");
    // (580,300) lies 49.5 ahead of the middle launcher: outside its box (33 + 10), inside the padded radius it no longer needs.
    expect(with_object(15 * 48 + 29), "LC-43: an object beside a launcher's box refuses nothing");
    // The first launcher's slot is (530.5, 227.6) and its box points away from the drop point. A soldier 30 away along that
    // line is inside the box (33 long); one 30 away across it is clear of it (16.5 wide), although inside the soft radius.
    const auto with_soldier = [&](const std::int64_t x, const std::int64_t y) {
        auto changed = scene;
        UnitState soldier; soldier.entity_id = 10; soldier.type_id = start_company_type; soldier.owner = 1;
        soldier.position = {whole(x), whole(y), {}};
        changed.setup.units.push_back(soldier);
        auto game = take(TacticalSession::create(changed.setup, changed.content));
        return take(game.reinforcement_point(1, company_type, clear_site));
    };
    expect(!with_soldier(548, 203), "LC-43: a unit inside a launcher's hard box refuses the company");
    expect(with_soldier(555, 245), "LC-43: a unit beside a launcher's hard box refuses nothing");
    scene.content.economy.players.front().reinforcement_yaw = whole(45);
    for (auto& body : binding.members) body.formation_spacing = Fixed{};
    expect(preview(), "zero-gap hard edges may touch at an oblique heading");
    // The second launcher is wider than the cell the first one sets. The original compares no member with its own company.
    binding.members[1].hard_y = whole(45);
    expect(preview(), "LC-43: an overlap inside the company refuses nothing");

    // WLPA-84: ordinary infantry keep their rows and unload in three groups of five.
    const std::string troop_order(15, 'A');
    auto troops = mixed_scene(terrain, troop_order, 5U);
    auto& squad = troops.content.land.companies.front();
    squad.company.team_type_authored = true;
    squad.company.team_locomotor = "LAND_TEAM_CONTAINER_LOCOMOTOR";
    squad.formation_spacing = Fixed::from_ratio(1, 2).value();
    for (auto& body : squad.members) {
        body.hard_x = body.hard_y = whole(3);
        body.locomotion.radius = Fixed::from_ratio(9, 2).value();
    }
    check_unload(troops, troop_order, {5, 10, 15});
    expect(all_at(drop_on(troops, wide, false), 15, 480), "LR5-14: three squads on blocked ground keep every soldier at the transport");

    // A one-unit shift takes the two forward corners outside the ring.
    // Remove the independent hostile prevention disc centred just beyond that edge.
    troops.content.land.reinforcement.preventions.clear();
    auto edge = begin_mixed_drop(troops);
    while (edge.completed_tick() < 60) take(edge.step(serial)); // capture (300,300)
    const auto rows = take(land_company_placement_slots(squad, {}, {}));
    const auto turned = take(land_company_placement_slots(squad, at(300, 450), whole(90)));
    const auto unload = take(land_company_placement_slots(squad, {}, {}, LandSlotUse::unload));
    testing::require(rows.size() == 15 && turned.size() == 15 && unload.size() == 15, "LC-80: three five-member squads");
    // LC-80: squad centres 2.5 squad half boxes apart (27.5); the rear squad turns by its bearing (half a turn).
    const auto point = [](std::int64_t twice_x, std::int64_t y) {
        return sim::math::Vec2{Fixed::from_ratio(twice_x, 2).value(), whole(y)};
    };
    const std::vector<sim::math::Vec2> expected{
        point(71, -16), point(71, 0), point(71, 16), point(39, -8), point(39, 8),
        at(8, -16), at(8, 0), at(8, 16), at(-8, -8), at(-8, 8),
        point(-71, 16), point(-71, 0), point(-71, -16), point(-39, 8), point(-39, -8)};
    const auto half_turn = Fixed::from_ratio(-1, 2).value();
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto [x, y] = expected[i];
        expect(rows[i].local == expected[i] && turned[i].local == expected[i]
            && turned[i].position.x.raw() == whole(300).raw() - y.raw()
            && turned[i].position.y.raw() == whole(450).raw() + x.raw(), "LC-80: rotate each squad around the hit once");
        expect(rows[i].bearing == (i >= 10 ? half_turn : Fixed{}) && rows[i].unturned.has_value() == (i >= 10),
            "LC-80: only the rear squad turns, by half a turn");
    }
    // LR5-12: the transport's unload spots keep 3 squad half boxes (33); squads turn by the same bearings.
    const std::vector<sim::math::Vec2> spots{
        at(41, -16), at(41, 0), at(41, 16), at(25, -8), at(25, 8),
        at(8, -16), at(8, 0), at(8, 16), at(-8, -8), at(-8, 8),
        at(-41, 16), at(-41, 0), at(-41, -16), at(-25, 8), at(-25, -8)};
    for (std::size_t i = 0; i < spots.size(); ++i)
        expect(unload[i].local == spots[i] && unload[i].bearing == rows[i].bearing,
            "LR5-12: unload spots three squad half boxes apart, turned like the preview");
    expect(take(edge.reinforcement_point(1, company_type, {whole(513), whole(300), {}}))
        && !take(edge.reinforcement_point(1, company_type, {whole(514), whole(300), {}})),
        "LC-44: the forward corners cross the ring while the cursor is still inside");

    squad.company.max_squad_size = 6;
    const auto regrouped = take(land_company_placement_slots(squad, {}, {}));
    expect(regrouped.size() == 15 && regrouped[5].local == sim::math::Vec2{Fixed::from_ratio(39, 2).value(), whole(16)}
        && regrouped[6].local == at(8, -16)
        && regrouped.back().local == sim::math::Vec2{Fixed::from_ratio(-71, 2).value(), whole(-16)},
        "LC-80: two six-member squads and a partial final squad");
    squad.members.back().formation_spacing = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    expect(!land_company_placement_slots(squad, {}, {}), "LC-80: overflow in the last squad yields no preview layout");
}

// Synthetic failed creations in [A B] [B] [A]. The first B survives alone, then the failed singleton ends unloading.
void partial_mixed_unload(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = mixed_scene(terrain, "ABBA", 2U);
    auto& binding = scene.content.land.companies.front();
    binding.members[0].type = binding.members[2].type = 0;
    const sim::InlineExecutor serial;
    auto session = begin_mixed_drop(scene);
    while (session.completed_tick() <= 212) take(session.step(serial));
    const auto first = session.land_landings();
    testing::require(first.size() == 1 && first.front().deployed.size() == 2, "LC-01: one survivor in the first chunk");
    const auto& ids = first.front().deployed;
    const auto squads = session.land_movement()->squads();
    const auto body = session.unit_state(ids.back());
    expect(body && body->type_id == solo_type && std::any_of(squads.begin(), squads.end(),
        [&](const auto& squad) { return squad.object == ids.front() && !squad.has_formation; }),
        "LC-02: the first successful placement decides formation within the selected chunk");
    while (session.completed_tick() <= 232) take(session.step(serial));
    const auto second = session.land_landings();
    const auto& state = checkpoint_detail::Access::state_for_testing(session);
    expect(second.size() == 1 && second.front().phase == 3 && second.front().groups_done == 1
            && second.front().deployed.empty() && state.land->landed == ids && session.ledgers().front().pool.empty(),
        "LR5-17: the failed singleton finalizes the prefix without borrowing the next entry or refunding");
    const auto saved = checkpoint_bytes(session);
    auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(scene.setup.content_identity),
        factory(scene.content), serial));
    expect(checkpoint_bytes(loaded.session) == saved, "LR5-19: partial mixed departure restores without requiring exhaustion");
}

// LR-OUTCOME: group one is the only friendly squad in firing range of the last enemy. It cannot shoot until the
// combat phase AFTER its creation. Save on that boundary, then continue past both remaining holds.
void decision_between_groups(const std::shared_ptr<const LandTerrain>& terrain, bool refill, bool ai = false) {
    auto scene = make_two_group_scene(terrain, true, true);
    scene.content.economy.players.front().ai = ai;
    scene.content.land.reinforcement.unload_frames = 60;
    // The defender's first shot reaches the group before its return fire, and the defender needs a full
    // recharge for a second shot. This leaves one member alive when the enemy squad is destroyed.
    constexpr TypeId starting_member = 14;
    scene.content.land.companies.back().members.front().type = starting_member;
    auto defender = scene.content.combat.profiles.front();
    defender.type_id = starting_member;
    defender.weapons.front().shot->speed = whole(100);
    scene.content.combat.profiles.push_back(std::move(defender));
    auto& weapon = scene.content.combat.profiles.front().weapons.front();
    weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 10;
    auto starting_health = scene.content.durability.profiles.front();
    starting_health.type_id = starting_member;
    scene.content.durability.profiles.push_back(starting_health);
    scene.content.combat.footprints.push_back({starting_member, whole(2), whole(2), whole(2)});
    if (refill) {
        // A vulnerable starting garrison in range of player two dies and supplies the pool entry via LC-106.
        constexpr TypeId exposed_company = 16, exposed_member = 15;
        auto exposed = scene.content.land.companies.back();
        exposed.type = exposed_company;
        exposed.company.id = "exposed-garrison";
        exposed.members.front().type = exposed_member;
        scene.content.land.companies.push_back(std::move(exposed));
        auto target = scene.content.combat.profiles.front();
        target.type_id = exposed_member;
        target.weapons.clear();
        scene.content.combat.profiles.push_back(std::move(target));
        scene.content.combat.footprints.push_back({exposed_member, whole(2), whole(2), whole(2)});
        auto health = scene.content.durability.profiles.front();
        health.type_id = exposed_member;
        scene.content.durability.profiles.push_back(health);
        scene.setup.units[2].type_id = exposed_company;
        scene.setup.units[2].position = {whole(630), whole(270), {}};
        scene.setup.free_garrisons = {{1, 10, {company_type}, {3}}};
    }
    constexpr std::uint64_t first = 72 + 90 + 30 + 60;
    const sim::InlineExecutor serial;
    auto initial = take(TacticalSession::create(scene.setup, scene.content));
    if (!refill) must(initial.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    must(initial.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(480), whole(270), {}}}}));
    for (std::uint64_t tick = 0; tick <= first; ++tick) {
        const auto stepped = take(initial.step(serial));
        for (const auto& event : stepped.snapshot->events())
            expect(event.kind != EventKind::reinforcement_unloaded && event.kind != EventKind::order_rejected,
                "LR-OUTCOME: the first group neither completes nor refunds the purchase");
    }
    const auto landings = initial.land_landings();
    if (landings.size() != 1 || landings.front().deployed.size() != 3)
        throw std::runtime_error("LR-OUTCOME: expected one pending squad and its two members");
    const auto& pending = landings.front();
    // Both soldiers still stand at the transport when the shot arrives, and it strikes the later one.
    const auto casualty = pending.deployed[2], squadmate = pending.deployed[1];
    must(initial.submit({{first + 1, 2, 1}, {2}, AttackPayload{casualty}}));
    const auto& before = checkpoint_detail::Access::state_for_testing(initial);
    const auto token = before.land->landings.front().pool_token;
    const auto next_id = before.next_id;
    const auto additions = initial.ledgers().front().pool_additions;
    expect(!initial.outcome() && pending.phase == 2 && pending.groups_done == 1 && pending.hold_until == first + 60
            && before.shares.empty() && initial.ledgers().front().pool.empty() && before.land->landings.front().garrison == refill,
        "LR-OUTCOME: the transport holds the charge with one group deployed and combat still undecided");
    const auto saved = checkpoint_bytes(initial);
    const auto identities = checkpoint::tactical_identities(scene.setup.content_identity);
    const auto restore = [&](const Bytes& bytes, const sim::PartitionExecutor& executor) {
        auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, identities, factory(scene.content), executor));
        expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == bytes,
            "LR-OUTCOME: the partial landing restores byte for byte without resimulation");
        return std::move(loaded.session);
    };
    if (refill) {
        // Repeat the opening with permission and end while only the first free group is on the ground.
        auto opening = initial.record();
        opening.setup.debug_permitted = true;
        auto ended = take(TacticalSession::from_replay(opening, scene.content));
        while (ended.completed_tick() < opening.final_tick_count) take(ended.step(serial));
        must(ended.submit({{first + 1, 1, 104}, {}, BattleCheatPayload{BattleCheatKind::end_battle, 2, 0},
            {}, CommandOrigin::ordinary, true}));
        take(ended.step(serial));
        auto loaded = restore(checkpoint_bytes(ended), serial);
        const auto& garrisons = checkpoint_detail::Access::state_for_testing(loaded).free_garrisons;
        std::vector<sim::EntityId> registered;
        for (const auto id : pending.deployed)
            if (const auto unit = loaded.unit_state(id); unit && unit->type_id == member_type) registered.push_back(id);
        expect(loaded.outcome() && loaded.outcome()->winner == 2 && loaded.land_landings().empty()
                && !registered.empty() && garrisons.size() == 1 && garrisons.front().registered == registered
                && garrisons.front().pending.empty() && !garrisons.front().due_frame && loaded.ledgers().front().pool.empty(),
            "endbattle restores exactly the deployed free members with no extra refill, landing or refund");
        check_handoff(loaded, pending.deployed);
    }
    if (!refill) {
        auto corrupt = restore(saved, serial);
        must(corrupt.load_land_checkpoint_state(take(initial.save_land_checkpoint_state())));
        auto& land = *checkpoint_detail::Access::state_for_testing(corrupt).land;
        auto& landing = land.landings.front();
        landing.owner = 2;
        expect(!initial.load_land_checkpoint_state(take(corrupt.save_land_checkpoint_state())),
            "LR5-19: a declared opponent cannot take the pending survivors on restore");
        landing.owner = 1;
        landing.garrison = true;
        expect(!initial.load_land_checkpoint_state(take(corrupt.save_land_checkpoint_state())),
            "LC-105: a bought squad cannot register in a free garrison with no matching template");
        landing.garrison = false;
        landing.company = start_company_type;
        expect(!initial.load_land_checkpoint_state(take(corrupt.save_land_checkpoint_state())),
            "LR5-19: a different company cannot claim the pending squad");
        landing.company = company_type;
        landing.deployed.pop_back();
        expect(!initial.load_land_checkpoint_state(take(corrupt.save_land_checkpoint_state())),
            "LR5-19: a pending squad cannot leave a living member out of the handoff");
        landing.deployed = pending.deployed;
        landing.next_group = 3;
        expect(!initial.load_land_checkpoint_state(take(corrupt.save_land_checkpoint_state())),
            "LR5-19: a two-group company cannot restore a third deployment");
        landing.next_group = 1;
        landing.deployed.front() = 1;
        expect(!initial.load_land_checkpoint_state(take(corrupt.save_land_checkpoint_state())),
            "LR5-19: a pending group cannot claim a starting squad");
        landing.deployed = pending.deployed;
        auto moving = land.movement.checkpoint();
        const auto member = std::find_if(moving.members.begin(), moving.members.end(),
            [&](const auto& row) { return row.object == pending.deployed[1]; });
        if (member == moving.members.end()) throw std::runtime_error("LR5-19: missing pending member");
        member->source.type = "other-member";
        land.movement = LandMovement::from_checkpoint(std::move(moving), land.movement.pads()).value();
        expect(!initial.load_land_checkpoint_state(take(corrupt.save_land_checkpoint_state())),
            "LR5-19: a pending member must come from the deployed company");
        expect(checkpoint_bytes(initial) == saved, "LR5-19: refused survivor claims leave the session unchanged");
    }
    enum class Continuation { uninterrupted, resumed, with_policy };
    const auto finish = [&](TacticalSession session, const sim::PartitionExecutor& executor, Continuation mode) {
        const bool controlled = mode == Continuation::with_policy;
        expect(pending_locked(session, pending.deployed), "LR5-14: the first group waits without a controller");
        expect(token && session.land_purchase_pending(1, token), "WLAI-24: the landing retains the consumed token");
        for (const auto id : pending.deployed) {
            const auto unit = session.unit_state(id);
            expect(unit && !unit->purchase_token,
                "WLAI-24: group creation transfers no ownership");
        }
        std::size_t completions = 0, victories = 0;
        bool detached = false;
        while (session.completed_tick() <= first + 120) {
            const auto stepped = take(session.step(executor));
            if (!detached && !session.unit_state(casualty) && !session.outcome()) {
                const auto records = session.land_landings();
                detached = records.size() == 1 && records.front().groups_done == 1
                    && records.front().deployed == std::vector<sim::EntityId>{pending.deployed[0], squadmate};
                if (detached && (mode == Continuation::resumed || (controlled && ai))) {
                    session = restore(checkpoint_bytes(session), executor);
                    const auto survivors = session.land_landings();
                    expect(survivors.size() == 1 && survivors.front().owner == 1
                            && survivors.front().deployed == records.front().deployed
                            && pending_locked(session, survivors.front().deployed) && session.land_purchase_pending(1, token)
                            && !session.unit_state(casualty),
                        "LR5-19: restored survivors retain the pending purchaser and exclude the casualty");
                }
                if (detached && controlled) {
                    bind_output_policy(session);
                    check_decision_control(session, pending.deployed, false);
                }
            }
            for (const auto& event : stepped.snapshot->events()) {
                expect(event.kind != EventKind::order_rejected, "LR-OUTCOME: no partial refund rejection");
                if (event.kind == EventKind::victory) {
                    expect(completions == 1, "LR-OUTCOME: survivor handoff precedes the victory event");
                    ++victories;
                }
                if (event.kind != EventKind::reinforcement_unloaded) continue;
                ++completions;
                expect(session.outcome() && session.outcome()->decided_tick == event.tick && event.tick > first
                        && event.tick < pending.hold_until && event.player == 1 && event.sequence == pending.sequence
                        && event.unit == pending.deployed.front() && session.land_landings().empty(),
                    "LR-OUTCOME: the decision itself completes the pending squad and clears the landing");
                check_handoff(session, pending.deployed);
                expect(!session.land_purchase_pending(1, token) && !session.unit_state(casualty),
                    "WLAI-24: decision retires the landing without restoring a casualty");
                for (const auto id : {pending.deployed.front(), squadmate}) {
                    const auto unit = session.unit_state(id);
                    expect(unit && unit->purchase_token == (ai ? token : 0),
                        "WLAI-24: only AI survivors carry the purchase on the unload frame");
                }
                if (controlled) check_decision_control(session, pending.deployed, true);
            }
        }
        if (controlled) check_decision_control(session, pending.deployed, true);
        const auto& state = checkpoint_detail::Access::state_for_testing(session);
        if (refill) {
            std::vector<sim::EntityId> registered;
            for (const auto id : pending.deployed)
                if (const auto unit = session.unit_state(id); unit && unit->type_id == member_type) registered.push_back(id);
            expect(state.free_garrisons.size() == 1 && state.free_garrisons.front().registered == registered
                    && state.free_garrisons.front().pending.empty() && !state.free_garrisons.front().due_frame,
                "LC-105: the surviving members register exactly once without starting another refill");
        }
        expect(detached && session.unit_state(squadmate), "LR5-17: the casualty detaches before victory and its squadmate survives");
        expect(session.outcome() && session.outcome()->winner == 1 && victories == 1 && completions == 1
                && state.next_id == next_id && state.land->landed == pending.deployed && session.land_landings().empty()
                && session.ledgers().front().pool.empty() && session.ledgers().front().pool_tokens.empty()
                && session.ledgers().front().pool_additions == additions,
            "LR-OUTCOME: one victory and completion, no later group, allocation or refund");
        return std::pair{session.canonical_state_bytes(), controlled ? Bytes{} : checkpoint_bytes(session)};
    };
    const auto straight = finish(std::move(initial), serial, Continuation::uninterrupted);
    const auto resumed = [&](const sim::PartitionExecutor& executor) {
        return finish(restore(saved, executor), executor, Continuation::resumed);
    };
    expect(resumed(serial) == straight, "LR-OUTCOME: restored combat matches the straight run");
    if (refill) return;
    finish(restore(saved, serial), serial, Continuation::with_policy);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(resumed(threads) == straight, "LR-OUTCOME: restored combat agrees at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(resumed(reverse) == straight, "LR-OUTCOME: reversed partitions agree after restore");
    }
}

void landing_pool_tokens(const std::shared_ptr<const LandTerrain>& terrain) {
    Mode mode; mode.fight = true; mode.population = 1;
    const auto scene = make_scene(terrain, mode);
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    const sim::InlineExecutor serial;
    for (std::uint64_t sequence = 1; sequence <= 2; ++sequence) {
        must(session.submit({{0, 1, sequence}, {4}, BuyPayload{company_type}}));
        must(session.submit({{0, 2, sequence}, {8}, BuyPayload{company_type}}));
    }
    must(session.submit({{40, 1, 3}, {4}, BuyPayload{company_type}}));
    must(session.submit({{72, 1, 100}, {}, ReinforcePayload{company_type, {whole(480), whole(270), {}}}}));
    must(session.submit({{73, 1, 101}, {}, ReinforcePayload{company_type, {whole(420), whole(300), {}}}}));
    must(session.submit({{74, 2, 100}, {}, ReinforcePayload{company_type, {whole(640), whole(300), {}}}}));
    for (int tick = 0; tick <= 74; ++tick) take(session.step(serial));

    const auto saved = checkpoint_bytes(session);
    auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(scene.setup.content_identity),
        factory(scene.content), serial));
    auto& state = checkpoint_detail::Access::state_for_testing(loaded.session);
    auto& rows = state.land->landings;
    const auto& account = state.ledgers.at(0);
    if (rows.size() != 3 || rows[0].owner != 1 || rows[1].owner != 1 || rows[2].owner != 2
        || !rows[0].pool_token || !rows[1].pool_token || rows[0].pool_token == rows[1].pool_token
        || rows[0].pool_token != rows[2].pool_token || account.pool_tokens.size() != 1
        || state.ledgers.at(1).pool_tokens.at(0) != rows[1].pool_token)
        throw std::runtime_error("WLAI-24: expected overlapping player token numbers in flight and in reserve");
    expect(checkpoint_bytes(loaded.session) == saved, "WLAI-24: consumed tokens are local to each player on restore");

    const auto reject = [&](std::uint64_t token, const char* message) {
        rows[0].pool_token = token;
        expect(!session.load_land_checkpoint_state(take(loaded.session.save_land_checkpoint_state())), message);
        expect(checkpoint_bytes(session) == saved, "WLAI-24: rejected token leaves the target unchanged");
    };
    reject(account.next_pool_token, "WLAI-24: the next token has not been issued");
    reject(account.next_pool_token + 1, "WLAI-24: a future token cannot be in flight");
    reject(account.pool_tokens.front(), "WLAI-24: a landing cannot consume a token still in its owner's pool");
    reject(rows[1].pool_token, "WLAI-24: two landings cannot claim the same purchase");
    rows[0].pool_token = rows[1].pool_token = 0;
    const auto untracked = take(loaded.session.save_land_checkpoint_state());
    must(session.load_land_checkpoint_state(untracked));
    expect(take(session.save_land_checkpoint_state()) == untracked, "WLAI-24: zero carries no purchase identity");
}

// WLEN-57: a captured point releases the same company type as a paid transport.
enum class RewardCase { delivered, no_room, no_member_id, decision, no_survivors };

// WLEN-57, LR5-19: fork the first hold before submitting the reward. The policy is
// local to this continuation, so round-trip the land section against its live roster.
void controlled_reward_restore(TacticalSession session) {
    const sim::InlineExecutor serial;
    bind_output_policy(session);
    auto& state = checkpoint_detail::Access::state_for_testing(session);
    const auto due = state.land->landings.front().hold_until;
    const auto token = state.land->landings.front().pool_token;
    must(session.submit({{due, 1, 3}, {5}, ScriptGarrisonSpawnPayload{false}, {}, CommandOrigin::engine}));
    must(session.submit({{due, 1, 4}, {5}, ScriptGarrisonSpawnPayload{true}, {}, CommandOrigin::engine}));
    while (session.completed_tick() < due) take(session.step(serial));
    const auto step = take(session.step(serial));
    const auto rows = session.land_landings();
    if (rows.size() != 1 || rows.front().groups_done != 2 || rows.front().deployed.size() != 6)
        throw std::runtime_error("WLEN-57: expected two intact paid squads in the last hold");
    const auto& landing = rows.front();
    const auto& paid = landing.deployed;
    const auto events = step.snapshot->events();
    const auto reward = std::find_if(events.begin(), events.end(), [&](const auto& event) {
        return event.kind == EventKind::reinforcement_unloaded && event.sequence != landing.sequence && event.player == 1;
    });
    if (reward == events.end()) throw std::runtime_error("WLEN-57: missing simultaneous engine reward");
    std::vector<sim::EntityId> squad{reward->unit};
    const auto squads = session.land_movement()->squads();
    for (const auto& member : session.land_movement()->members())
        if (squads[member.squad].object == reward->unit) squad.push_back(member.object);
    if (squad.size() != 3) throw std::runtime_error("WLEN-57: expected a complete reward squad");

    const auto arrivals = state.land->landed;
    expect(arrivals.size() == 12, "WLEN-57: both companies arrive with two squads each");
    const auto check_control = [&](bool finalized) {
        const auto units = session.units();
        for (const auto id : arrivals) {
            const auto unit = std::find_if(units.begin(), units.end(), [&](const auto& row) { return row.entity_id == id; });
            const bool bought = std::binary_search(paid.begin(), paid.end(), id);
            const bool controlled = !bought || finalized;
            expect(unit != units.end() && unit->owner == 1
                    && (unit->type_id == company_type || unit->type_id == member_type)
                    && unit->control == (controlled ? UnitControl::mobile : UnitControl::none)
                    && unit->controller_seat.value == (controlled ? 1U : 0U)
                    && !unit->purchase_token,
                "WLEN-57: rewards have immediate control and paid survivors unlock only on handoff");
        }
    };
    expect(token && landing.owner == 1 && landing.company == company_type && pending_locked(session, paid),
        "LR5-14: both paid squads await control");
    check_control(false);
    const auto saved = take(session.save_land_checkpoint_state());
    const auto child = take(session.save_checkpoint_state());
    must(session.load_land_checkpoint_state(saved));
    expect(take(session.save_land_checkpoint_state()) == saved && take(session.save_checkpoint_state()) == child,
        "WLEN-57: valid simultaneous deliveries restore byte for byte");
    check_control(false);

    // Replace the entire second squad, keeping the ids sorted and the first squad intact.
    auto swapped = paid;
    std::copy(squad.begin(), squad.end(), swapped.end() - 3);
    auto& deployed = state.land->landings.front().deployed;
    deployed.swap(swapped);
    const auto exchanged = take(session.save_land_checkpoint_state());
    deployed.swap(swapped);
    const auto refused = session.load_land_checkpoint_state(exchanged);
    expect(!refused && refused.error().message == "land pending object disagrees with landing authority",
        "LR5-19: a pending paid squad cannot claim the controlled reward of the same owner and type");
    expect(take(session.save_land_checkpoint_state()) == saved && take(session.save_checkpoint_state()) == child,
        "LR5-19: refusal preserves both checkpoint sections");
    while (session.completed_tick() < landing.hold_until) take(session.step(serial));
    const auto handoff = take(session.step(serial));
    const auto completed = handoff.snapshot->events();
    expect(std::count_if(completed.begin(), completed.end(), [&](const auto& event) {
        return event.kind == EventKind::reinforcement_unloaded && event.sequence == landing.sequence
            && event.unit == paid.front() && event.player == 1;
    }) == 1 && state.land->landings.size() == 1 && state.land->landings.front().deployed.empty(),
        "LR5-17: the original paid company completes on schedule");
    check_control(true);
    check_handoff(session, paid);
}

void reward_during_unload(const std::shared_ptr<const LandTerrain>& terrain, RewardCase scenario) {
    auto scene = make_two_group_scene(terrain, true, true);
    scene.content.combat.profiles.front().weapons.clear(); // only scripted deaths
    scene.content.land.starting_garrisons = {{point_type, company_type, 1}};
    // After three starting bodies and two paid groups of three, leave room for
    // five of the six reward objects. The second wrapper fails after one squad was staged.
    if (scenario == RewardCase::no_room)
        scene.setup.first_free_entity_id = std::numeric_limits<sim::EntityId>::max() - 14;
    // One fewer identity fails on the last member, before any reward squad is staged.
    if (scenario == RewardCase::no_member_id)
        scene.setup.first_free_entity_id = std::numeric_limits<sim::EntityId>::max() - 13;
    const sim::InlineExecutor serial;
    auto initial = take(TacticalSession::create(scene.setup, scene.content));
    must(initial.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    must(initial.submit({{72, 1, 2}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
    constexpr auto first = 72U + 90U + 30U + 20U;
    for (unsigned tick = 0; tick <= first; ++tick) take(initial.step(serial));
    const auto records = initial.land_landings();
    if (records.size() != 1 || records.front().deployed.size() != 3 || !initial.unit_state(5) || initial.unit_state(5)->owner != 1)
        throw std::runtime_error("WLEN-57: expected one partial company and a captured point");
    const auto& pending = records.front();
    const auto due = pending.hold_until;
    const auto victim = pending.deployed[1];
    const auto& before = checkpoint_detail::Access::state_for_testing(initial);
    const auto token = before.land->landings.front().pool_token;
    const auto reward_sequence = before.land->next_landing;
    const auto next = before.next_id;
    const auto ledger = initial.ledgers().front();
    if (scenario == RewardCase::delivered) {
        auto fork = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(initial),
            checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), serial));
        controlled_reward_restore(std::move(fork.session));
    }
    must(initial.submit({{due, 1, 3}, {5}, ScriptGarrisonSpawnPayload{false}}));
    must(initial.submit({{due, 1, 4}, {5}, ScriptGarrisonSpawnPayload{true}}));
    must(initial.submit({{due, 1, 5}, {5}, ScriptGarrisonSpawnPayload{true}}));
    must(initial.submit({{due, 1, 6}, {victim}, DamagePayload{whole(100)}}));
    const bool lost = scenario == RewardCase::no_survivors;
    const bool terminal = scenario == RewardCase::decision || lost;
    const bool granted = scenario == RewardCase::delivered;
    const bool exhausted = scenario == RewardCase::no_room || scenario == RewardCase::no_member_id;
    if (terminal) {
        const auto units = initial.units();
        const auto enemy = std::find_if(units.begin(), units.end(),
            [](const auto& unit) { return unit.owner == 2 && unit.type_id == member_type; });
        if (enemy == units.end()) throw std::runtime_error("WLEN-57: missing opposing member");
        if (lost) must(initial.submit({{due, 1, 7}, {pending.deployed.back()}, DamagePayload{whole(100)}}));
        must(initial.submit({{due, 1, 8}, {enemy->entity_id}, DamagePayload{whole(100)}}));
    }
    const auto saved = checkpoint_bytes(initial);
    const auto restore = [&](const Bytes& bytes, const sim::PartitionExecutor& executor) {
        auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(scene.setup.content_identity),
            factory(scene.content), executor));
        expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == bytes,
            "WLEN-57: pending commands, rewards and partial deployments restore byte for byte");
        return std::move(loaded.session);
    };
    const auto finish = [&](TacticalSession session, const sim::PartitionExecutor& executor, bool resume) {
        unsigned paid = 0, rewards = 0, rejected = 0, victories = 0, deaths = 0;
        std::vector<sim::EntityId> purchase{pending.deployed.front(), pending.deployed.back()};
        for (auto tick = session.completed_tick(); tick <= due + 52; ++tick) {
            const auto step = take(session.step(executor));
            for (const auto& event : step.snapshot->events()) {
                if (event.kind == EventKind::unit_destroyed && event.unit == victim) ++deaths;
                if (event.kind == EventKind::order_rejected) {
                    ++rejected;
                    expect(exhausted && tick == due && event.tick == due && event.player == 1
                            && event.sequence == reward_sequence && event.sequence != pending.sequence
                            && event.order == OrderKind::none && event.unit == sim::invalid_entity_id
                            && event.reason == RejectReason::cannot_produce,
                        "WLEN-57: only the exhausted reward can fail");
                }
                if (event.kind == EventKind::victory) {
                    ++victories;
                    expect(paid == unsigned(!lost) && tick == due, "LR-OUTCOME: only survivors hand off before victory");
                }
                if (event.kind != EventKind::reinforcement_unloaded) continue;
                if (event.sequence == pending.sequence) {
                    ++paid;
                    expect(event.unit == purchase.front() && tick == (terminal ? due : due + 20),
                        "LR5-17: only the paid roster completes at the handoff");
                } else {
                    ++rewards;
                    expect(tick == due && event.tick == due && event.sequence == reward_sequence
                            && event.unit == next + 3 && event.player == 1,
                        "WLEN-57: the reward follows the paid group immediately");
                }
            }
            if (tick != due) continue;
            const auto rows = session.land_landings();
            expect(!session.unit_state(victim) && session.outcome().has_value() == terminal,
                "WLEN-57: deaths decide the battle before any new placement");
            if (!terminal) {
                if (rows.size() != 1 || rows.front().groups_done != 2 || rows.front().deployed.size() != 5)
                    throw std::runtime_error("WLEN-57: expected only five pending purchase objects");
                purchase = rows.front().deployed;
                expect(pending_locked(session, purchase) && rows.front().sequence == pending.sequence
                    && checkpoint_detail::Access::state_for_testing(session).land->landings.front().pool_token == token
                    && session.land_reinforcement_room(1) == 2
                    && checkpoint_detail::Access::state_for_testing(session).shares.empty()
                    && take(session.reinforcement_point(1, company_type, {whole(450), whole(350), {}})),
                    "WLEN-57: only the pending company charges the cap, leaving room for one more");
            }
            if (resume) session = restore(checkpoint_bytes(session), executor);
        }
        const auto& state = checkpoint_detail::Access::state_for_testing(session);
        const auto& account = session.ledgers().front();
        expect(paid == unsigned(!lost) && deaths == 1 && rewards == unsigned(granted) && rejected == unsigned(exhausted)
                && victories == unsigned(terminal) && session.land_landings().empty()
                && !session.unit_state(victim),
            "WLEN-57: each delivery, refusal, death and decision occurs exactly once across restore");
        expect(account.pool == ledger.pool && account.pool_tokens == ledger.pool_tokens && account.pool_version == ledger.pool_version
                && account.pool_additions == ledger.pool_additions && account.next_pool_token == ledger.next_pool_token
                && account.credits == ledger.credits,
            "WLEN-57: neither a successful nor a refused grant refunds the company or changes a pool token");
        expect(state.next_id == next + (terminal ? 0U : granted ? 9U : 3U) && state.land->landed.size() == (terminal ? 3U : granted ? 12U : 6U),
            "WLEN-57: a decision drops the queued reward and a refused reward leaves no provisional objects");
        if (lost) {
            expect(state.shares.empty() && !session.unit_state(purchase.front()) && !session.unit_state(purchase.back()),
                "LR5-17: last-member death removes the pending squad without a refund, share or handoff");
        } else check_handoff(session, purchase);
        for (const auto id : state.land->landed) {
            if (lost || id == victim) continue;
            const auto unit = session.unit_state(id);
            const bool bought = std::binary_search(purchase.begin(), purchase.end(), id);
            expect(unit && unit->owner == 1 && !unit->purchase_token
                    && (bought || !state.shares.contains(id)),
                "WLEN-57: only paid survivors receive population shares");
        }
        return std::pair{session.canonical_state_bytes(), checkpoint_bytes(session)};
    };
    const auto straight = finish(std::move(initial), serial, false);
    test_support::ReverseOrderExecutor reverse(4);
    expect(finish(restore(saved, reverse), reverse, true) == straight,
        "WLEN-57: reversed partitions and restores on both sides of the grant match the uninterrupted battle");
}

// RCC-101 / WPR-51: compare a spawn during completion, one with an idle ledger
// and a paid landing. Defeat coincides with tier two and the second drop.
TacticalSession console_research_orders(const Scene& scene, TypeId first, TypeId second, bool spawn_first) {
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    const auto spawn = [&](std::uint64_t tick, std::uint64_t sequence, TypeId type, std::int64_t x) {
        must(session.submit({{tick, 1, sequence}, {}, ScriptCreateObjectPayload{
            type, 1, {whole(x), whole(400), {}}, console_spawn_reference(sequence)}, {}, CommandOrigin::ordinary, true}));
    };
    const BattleCheatPayload complete{BattleCheatKind::complete, 1, 0};
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{first}}));
    must(session.submit({{0, 1, 2}, {4}, BuyPayload{company_type}}));
    spawn(0, 3, second, 450);
    if (spawn_first) spawn(1, 4, company_type, 450);
    must(session.submit({{1, 1, spawn_first ? 5U : 4U}, {}, complete, {}, CommandOrigin::ordinary, true}));
    if (!spawn_first) spawn(1, 5, company_type, 450);
    spawn(2, 6, company_type, 550); // no capture pass, pending queue or other command
    must(session.submit({{72, 1, 7}, {}, ReinforcePayload{company_type, {whole(550), whole(300), {}}}}));
    must(session.submit({{231, 1, 8}, {4}, BuyPayload{second}}));
    must(session.submit({{232, 1, 9}, {}, complete, {}, CommandOrigin::ordinary, true}));
    must(session.submit({{232, 1, 10}, {}, BattleCheatPayload{BattleCheatKind::end_battle, 2, 0},
        {}, CommandOrigin::ordinary, true}));
    spawn(232, 11, company_type, 650);
    return session;
}

void check_research_arrivals(TacticalSession& session, sim::EntityId first_new, int tick, bool lost = false) {
    const auto room = tick == 0 ? 3 : tick == 1 ? 2 : tick < 72 ? 1 : 0;
    expect(session.land_reinforcement_room(1) == room, "each spawn and the paid reservation consume one slot");
    const auto landings = session.land_landings();
    const bool pending = tick >= 72 && tick < 232;
    expect(landings.size() == (pending ? 1U : 0U), "only the paid company reserves a transport");
    if (tick == 212) expect(landings.size() == 1 && landings.front().groups_done == 1
        && landings.front().hold_until == 232, "the second group is due on the decision tick");

    // Fractional use rounds up. Check each half-share, including the partial handoff.
    const auto& shares = checkpoint_detail::Access::state_for_testing(session).shares;
    const auto charged = tick == 0 ? 0U : tick == 1 ? 2U : tick < 232 ? 4U : 5U;
    expect(shares.size() == charged, "no wrapper or locked body adds a population charge");
    const auto snapshot = session.snapshot();
    const auto hull = whole(lost ? 40 : tick < 232 ? 50 : 70);
    const auto speed = whole(lost ? 80 : tick < 232 ? 100 : 120);
    unsigned bodies = 0;
    for (const auto& member : session.land_movement()->members()) {
        if (member.object < first_new) continue;
        ++bodies;
        const auto share = shares.find(member.object);
        const bool locked = pending && !landings.empty()
            && std::binary_search(landings.front().deployed.begin(), landings.front().deployed.end(), member.object);
        expect(locked ? share == shares.end() : share != shares.end() && share->second.owner == 1
            && share->second.share == population_share(1, 2), "only released members carry their owner's exact share");
        const auto health = session.durability_state(member.object);
        const auto* view = presentation::space::find_instance(*snapshot, member.object);
        expect(health && health->hull == hull && member.speed_limit() == speed
            && view && view->durability && view->durability->max_hull == hull,
            "spawned and landed members inherit the final paid hull and speed once per tier");
    }
    expect(bodies == (tick < 212 ? charged : 5U), "defeat prevents the second group from landing");
}

void restore_research_arrivals(TacticalSession& session, const Bytes& saved, const Scene& scene,
    const sim::PartitionExecutor& executor) {
    auto restored = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(scene.setup.content_identity),
        factory(scene.content), executor));
    expect(restored.work.resimulated_ticks == 0 && checkpoint_bytes(restored.session) == saved
        && restored.session.land_movement()->state() == session.land_movement()->state(),
        "the checkpoint preserves applied profiles and reconstructs movement limits");
    session = std::move(restored.session);
}

auto run_console_research(TacticalSession& session, const Scene& scene, const sim::PartitionExecutor& executor,
    bool spawn_first, bool resume) {
    const auto first_new = session.next_entity_id();
    std::vector<std::pair<Bytes, Bytes>> states;
    for (int tick = 0; tick <= 233; ++tick) {
        const auto frame = take(session.step(executor));
        const auto events = frame.snapshot->events();
        if (tick == 0 || tick == 232) {
            const auto reason = tick == 0 ? RejectReason::cannot_produce : RejectReason::battle_decided;
            expect(std::count_if(events.begin(), events.end(), [&](const Event& e) {
                return e.kind == EventKind::order_rejected && e.order == OrderKind::script_create_object && e.reason == reason;
            }) == 1, "neither an upgrade object nor a late company can be granted");
        }
        const auto& buyer = session.ledgers().front();
        expect(buyer.completed.size() == (tick == 0 ? 0U : tick < 232 ? 1U : 2U)
            && buyer.credits == whole(tick < 231 ? 800 : 700), "only paid completions create held sources");
        if (tick >= 232) {
            const auto count = [&](EventKind kind) {
                return std::count_if(events.begin(), events.end(), [kind](const Event& e) { return e.kind == kind; });
            };
            const auto expected = tick == 232 ? 1 : 0;
            expect(session.outcome() && session.outcome()->winner == 2 && session.land_landings().empty()
                && buyer.pool.empty() && count(EventKind::victory) == expected
                && count(EventKind::reinforcement_unloaded) == expected,
                "one defeat and one partial handoff, with no refund or repeat after restore");
        }
        if (tick == 1) {
            // Acceptance is transient. Read it before restoring, skipping the refused upgrade spawn.
            const auto orders = session.debug_use_records(1);
            expect(orders.size() == 2 && orders[0].accepted && orders[1].accepted
                && orders[0].verb == (spawn_first ? "spawn" : "complete")
                && orders[1].verb == (spawn_first ? "complete" : "spawn"),
                "the journal preserves the chosen order of the two accepted commands");
        }
        if (tick == 0 || tick == 72) check_research_arrivals(session, first_new, tick);
        if (tick != 1 && tick != 2 && tick != 212 && tick != 232 && tick != 233) continue;
        check_research_arrivals(session, first_new, tick);
        states.emplace_back(session.canonical_state_bytes(), checkpoint_bytes(session));
        if (resume && tick != 233) {
            restore_research_arrivals(session, states.back().second, scene, executor);
            check_research_arrivals(session, first_new, tick);
        }
    }
    return states;
}

void console_research_arrivals(Scene scene, TypeId first, TypeId second) {
    scene.setup.debug_permitted = true;
    auto& land = scene.content.land;
    land.reinforcement.base_capacity = 3;
    land.reinforcement.use_points = false;
    auto& binding = land.companies.front();
    binding.company.population_value = 1;
    binding.company.members.resize(2, binding.company.members.front()); // two one-member squads
    binding.members.resize(2, binding.members.front());
    for (auto& profile : scene.content.economy.upgrades) {
        auto& bonus = profile.bonuses.front();
        bonus.percentages[5] = bonus.percentages[0];
    }
    auto restricted = binding;
    restricted.members.front().type = first;
    expect(land_console_company(land, binding, scene.content.economy)
        && !land_console_company(land, restricted, scene.content.economy),
        "a bonus recipient stays eligible, a member bound to the upgrade itself does not");
    const sim::InlineExecutor serial;
    for (const bool spawn_first : {false, true}) {
        auto session = console_research_orders(scene, first, second, spawn_first);
        const auto baseline = run_console_research(session, scene, serial, spawn_first, true);
        const auto replay = take(parse_replay(take(write_replay(session.record()))));
        const auto playback = [&](const sim::PartitionExecutor& executor, bool resume) {
            auto other = take(TacticalSession::from_replay(replay, scene.content));
            return run_console_research(other, scene, executor, spawn_first, resume);
        };
        expect(replay.final_tick_count == session.completed_tick()
            && playback(serial, false) == baseline,
            "both command orders replay through both spawns, partial landing and defeat");
        // Different command sequences give different creation identities. Compare like journals only.
        if (spawn_first) continue;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            test_support::ReverseOrderExecutor reverse(workers);
            expect(playback(threads, true) == baseline,
                "threaded restore preserves console research state and checkpoint bytes");
            expect(playback(reverse, false) == baseline,
                "reversing partitions preserves console research state and checkpoint bytes");
        }
    }

    // Isolate tick 2 outside replay. Make the sole producer ineligible for one step in the loss case.
    for (const bool replace : {true, false}) {
        auto session = console_research_orders(scene, first, second, false);
        const auto first_new = session.next_entity_id();
        take(session.step(serial));
        take(session.step(serial));
        check_research_arrivals(session, first_new, 1);
        auto& state = checkpoint_detail::Access::state_for_testing(session);
        auto& sources = state.ledgers.front().completed;
        if (sources.size() != 1) throw std::runtime_error("expected a paid source before holder loss");
        const auto object = sources.front().object;
        sources.front().station = 7;
        state.economy.menus.front().station_producer = replace;
        take(session.step(serial));
        state.economy.menus.front().station_producer = true;
        const auto held = session.ledgers().front().completed;
        expect(replace ? held.size() == 1 && held.front().object == object && held.front().station == 4 : held.empty(),
            "spawn-only service rebinds the same object or withdraws it when no producer remains");
        check_research_arrivals(session, first_new, 2, !replace);
        restore_research_arrivals(session, checkpoint_bytes(session), scene, serial);
        check_research_arrivals(session, first_new, 2, !replace);
    }
}

// LR4-05 / WPR-22,33,51: synthetic research on the same station that sells the
// company. The ally has a different faction. A second friendly company has a
// different physical member type. The station is listed but is its own container.
void research_and_arrivals(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_scene(terrain, Mode{});
    constexpr TypeId other_member = 14, first = 41, second = 42;
    auto other = scene.content.land.companies.back();
    other.type = 15; other.members.front().type = other_member;
    scene.setup.units[2].type_id = other.type;
    scene.content.land.companies.push_back(other);
    auto ally = scene.setup.units.front();
    ally.entity_id = 8; ally.owner = 4; ally.position = {whole(850), whole(620), {}};
    scene.setup.players.push_back({4, 1, 4, player_flag_commandable});
    scene.setup.units.push_back(ally);
    scene.content.land.reinforcement.caps.push_back({4, 3});
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = damage.armor_types = 1;
    damage.armor_mods = {whole(1)};
    scene.content.durability.damage = damage;
    for (const auto type : {member_type, other_member, station_type}) {
        DurabilityProfile health;
        health.type_id = type; health.max_hull = whole(40); health.max_shields = whole(20);
        health.powered = true; health.max_energy = whole(8);
        scene.content.durability.profiles.push_back(health);
    }
    auto& economy = scene.content.economy;
    economy.players.push_back({4, whole(1000), 0});
    for (const auto type : {first, second}) {
        BuildOption option;
        option.type = type; option.kind = BuildKind::upgrade; option.queue = BuildQueue::upgrades;
        option.price = whole(100); option.build_frames = option.ai_build_frames = 10; option.available = true;
        option.requirements.current_allies = 1;
        if (type == second) option.requirements.prerequisites = {first};
        economy.menus.front().options.push_back(option);
        UpgradeProfile upgrade;
        upgrade.type = type;
        UpgradeBonus bonus;
        bonus.applicable = {member_type, station_type}; bonus.stacking_category = 3;
        bonus.percentages[0] = bonus.percentages[2] = bonus.percentages[3] = Fixed::from_ratio(1, type == first ? 4 : 2).value();
        upgrade.bonuses.push_back(bonus);
        if (type == second) {
            // Same-category winners replace the first tier. A different category adds only to hull.
            bonus.stacking_category = 4; bonus.percentages = {};
            bonus.percentages[0] = Fixed::from_ratio(1, 4).value();
            upgrade.bonuses.push_back(bonus);
        }
        economy.upgrades.push_back(upgrade);
    }
    {
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{first}}));
        sim::InlineExecutor executor;
        for (int tick = 0; tick < 12; ++tick) take(session.step(executor));
        auto& ledger = checkpoint_detail::Access::state_for_testing(session).ledgers.front();
        expect(ledger.completed.size() == 1, "research is held before the ownership change");
        const auto object = ledger.completed.front().object;
        // Model the stale reference left by a hostile transfer between capture frames.
        // Entity 7 is alive and hostile. Tick 12 has no queue, capture or command work.
        ledger.completed.front().station = 7;
        take(session.step(executor));
        const auto held = session.ledgers().front().completed;
        expect(held.size() == 1 && held.front().object == object && held.front().station == 4,
            "a live hostile holder wakes an idle frame and moves the original research to its producer");
    }
    {
        // WPR-22 replacement frees the lower tier's count. Submit raw orders
        // without any successor metadata from the command bar.
        auto replacement = scene.content;
        replacement.economy.upgrades.back().removes_previous = first;
        auto session = take(TacticalSession::create(scene.setup, replacement));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{first}}));
        must(session.submit({{11, 1, 2}, {4}, BuyPayload{second}}));
        must(session.submit({{22, 1, 3}, {4}, BuyPayload{first}}));
        must(session.submit({{23, 4, 1}, {4}, BuyPayload{first}}));
        const sim::InlineExecutor executor;
        for (int tick = 0; tick < 22; ++tick) take(session.step(executor));
        const auto held = session.ledgers().front().completed;
        expect(held.size() == 1 && held.front().type == second, "only the replacing tier remains held");
        for (int tick = 22; tick <= 23; ++tick) {
            const auto frame = take(session.step(executor));
            const auto& buyer = session.ledgers().front();
            const auto& teammate = session.ledgers().back();
            expect(frame.diagnostics.size() == 1 && buyer.credits == whole(800) && teammate.credits == whole(1000)
                && buyer.queues[1].empty() && teammate.queues[1].empty()
                && buyer.completed == held && teammate.completed.empty(),
                "neither owner nor ally can pay for or queue the replaced tier");
            unsigned recipients = 0;
            for (const auto& unit : frame.snapshot->instances()) {
                if (unit.type_id != member_type || (unit.owner != 1 && unit.owner != 4)) continue;
                ++recipients;
                expect(unit.durability && unit.durability->max_hull == whole(70)
                    && unit.durability->max_shields == whole(30) && unit.durability->max_energy == whole(12),
                    "the surviving tier's bonuses remain on allied members");
            }
            expect(recipients == 2, "both friendly members retain the replacement");
        }
    }
    const auto run_research = [&](const sim::PartitionExecutor& executor, bool resume, bool replay) {
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{first}}));
        must(session.submit({{1, 1, 2}, {4}, BuyPayload{second}})); // queued prerequisite
        must(session.submit({{2, 1, 3}, {4}, BuyPayload{first}}));  // queued duplicate
        must(session.submit({{3, 1, 4}, {}, CancelPayload{1, 0}}));
        must(session.submit({{4, 1, 5}, {4}, BuyPayload{first}}));
        must(session.submit({{5, 4, 1}, {4}, BuyPayload{first}}));  // queued by an ally
        must(session.submit({{14, 4, 2}, {4}, BuyPayload{second}})); // completion follows the buy phase
        must(session.submit({{15, 1, 6}, {4}, BuyPayload{first}})); // held duplicate
        must(session.submit({{16, 1, 7}, {4}, BuyPayload{second}}));
        must(session.submit({{30, 1, 8}, {4}, BuyPayload{company_type}}));
        must(session.submit({{72, 1, 9}, {}, ReinforcePayload{company_type, {whole(550), whole(300), {}}}}));
        const auto identities = checkpoint::tactical_identities(scene.setup.content_identity);
        for (int tick = 0; tick <= 234; ++tick) {
            const auto frame = take(session.step(executor));
            const bool rejected = tick == 1 || tick == 2 || tick == 5 || tick == 14 || tick == 15;
            expect(frame.diagnostics.size() == (rejected ? 1U : 0U), "only queued prerequisites and duplicates are refused");
            const auto& buyer = session.ledgers().front();
            expect(session.ledgers().back().credits == whole(1000), "an ally cannot pay for duplicate or premature research");
            const auto spent = tick == 3 ? 0 : tick < 16 ? 100 : tick < 30 ? 200 : 300;
            expect(buyer.credits == whole(1000 - spent), "one charge per accepted buy and full cancellation refund");
            expect(buyer.completed.size() == (tick < 14 ? 0U : tick < 26 ? 1U : 2U),
                "only completed research is held, with both tiers retained");
            std::size_t recipients = 0, excluded = 0;
            for (const auto& unit : frame.snapshot->instances()) {
                if (!unit.durability) continue;
                const bool eligible = unit.type_id == member_type && (unit.owner == 1 || unit.owner == 4);
                if (eligible) ++recipients; else ++excluded;
                const auto tier = !eligible || tick < 14 ? 0 : tick < 26 ? 1 : 2;
                const auto hull = whole(tier == 0 ? 40 : tier == 1 ? 50 : 70);
                const auto shields = whole(20 + 5 * tier), energy = whole(8 + 2 * tier);
                const auto& health = *unit.durability;
                expect(health.max_hull == hull && health.hull == hull && health.max_shields == shields
                    && health.shields == shields && health.max_energy == energy && health.energy == energy,
                    "research raises current and maximum once, on exactly the eligible allied members");
            }
            expect(recipients == (tick < 212 ? 2U : 3U) && excluded == 3,
                "a later landing inherits research at birth, excluding enemy, other member type and host");
            if (resume && (tick == 13 || tick == 26 || tick == 211 || tick == 212)) {
                const auto saved = checkpoint_bytes(session);
                auto loaded = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), executor));
                expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == saved,
                    "pending, held and newly landed research restore byte for byte without resimulation");
                session = std::move(loaded.session);
            }
        }
        if (replay) {
            auto playback = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(session.record())))), scene.content));
            while (playback.completed_tick() < session.completed_tick()) take(playback.step(executor));
            expect(playback.canonical_state_bytes() == session.canonical_state_bytes() && checkpoint_bytes(playback) == checkpoint_bytes(session),
                "the command recording reconstructs research and the later landing");
        }
        return std::pair{session.canonical_state_bytes(), checkpoint_bytes(session)};
    };
    console_research_arrivals(scene, first, second);
    const auto baseline = run_research(sim::InlineExecutor{}, false, true);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(run_research(threads, true, false) == baseline && run_research(reverse, false, false) == baseline,
            "research stays identical across worker counts, reversed partitions and direct restore");
    }
}

PlayerCommand mounted_spawn(std::uint64_t tick, std::uint64_t sequence, PlayerId owner, int x, int y) {
    PlayerCommand command{{tick, 1, sequence}, {}, ScriptCreateObjectPayload{
        company_type, owner, {whole(x), whole(y), {}}, console_spawn_reference(sequence)}};
    command.debug = true;
    return command;
}

void console_hostile_prevention() {
    const sim::InlineExecutor serial;
    const auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    for (const bool prevention : {true, false}) {
        auto scene = make_scene(field.terrain, Mode{});
        scene.setup.debug_permitted = true;
        auto& rules = scene.content.land.reinforcement;
        rules.base_capacity = 4;
        rules.points.clear();
        if (!prevention) rules.preventions.clear();
        auto game = take(TacticalSession::create(scene.setup, scene.content));
        const auto id = game.next_entity_id();
        // RCC-031a: the paid order at this point fails LC-45, 99 units from the enemy source.
        must(game.submit(mounted_spawn(0, 1, 1, 300, 501)));
        take(game.step(serial));
        expect(game.unit_state(id).has_value() && game.next_entity_id() == id + 2,
            prevention ? "console placement ignores a hostile reinforcement disc"
                       : "console placement still succeeds without the disc or allied points");
    }
}

void unique_ground_console(Scene scene) {
    const sim::InlineExecutor serial;
    auto& land = scene.content.land;
    const auto& binding = land.companies.front();
    const auto& source = binding.company.members.front();
    const TypeId rider = core::object_type_crc(source.type);
    auto& economy = scene.content.economy;
    auto wrong = binding;
    wrong.members.front().type = rider;
    expect(land_console_company(land, binding, economy) && !land_console_company(land, wrong, economy),
        "only a bound hero and distinct vehicle can be offered");
    for (const auto type : {rider, binding.members.front().type}) {
        auto restricted = economy;
        restricted.disabled_types = std::vector<TypeId>{type};
        expect(!land_console_company(land, binding, restricted), "either disabled identity blocks the mounted company");
    }
    scene.setup.debug_permitted = true;
    land.reinforcement.base_capacity = 4;
    land.reinforcement.use_points = false;
    auto edge = scene.setup;
    // Three starting bodies leave space for the new wrapper and walker only.
    edge.first_free_entity_id = script_creation_namespace - 6;
    auto exhausted = take(TacticalSession::create(edge, scene.content));
    const auto cursor = exhausted.next_entity_id();
    must(exhausted.submit(mounted_spawn(0, 1, 2, 300, 365)));
    take(exhausted.step(serial));
    expect(cursor == script_creation_namespace - 3 && exhausted.next_entity_id() == cursor
        && exhausted.script_references().empty() && exhausted.land_reinforcement_room(2) == 3,
        "the private cursor must cover the passenger before publishing either spatial row");
    auto game = take(TacticalSession::create(scene.setup, scene.content));
    const auto root = game.next_entity_id();
    const auto ref = console_spawn_reference(1);
    must(game.submit(mounted_spawn(0, 1, 2, 300, 365)));
    take(game.step(serial));
    const auto body = game.unit_state(root + 1);
    const auto& state = checkpoint_detail::Access::state_for_testing(game);
    CarriedObject passenger;
    passenger.entity_id = root + 2;
    passenger.parent = root + 1;
    passenger.type_id = rider;
    passenger.named_hero = source.named_hero;
    expect(game.next_entity_id() == root + 3 && game.unit_state(root) && game.unit_state(root)->owner == 2
        && body && body->owner == 2 && body->type_id == binding.members.front().type
        && body->contained.size() == 1 && body->contained.front() == passenger && !game.unit_state(root + 2)
        && !state.land->bindings.contains(root + 2) && state.shares.size() == 1
        && state.shares.contains(root + 1) && state.shares.at(root + 1).owner == 2
        && game.script_references() == std::vector<std::pair<std::uint64_t, sim::EntityId>>{{ref, root + 1}, {ref + 1, root}},
        "the owner receives two references, one population share and a separate reserved passenger");
    const auto bytes = checkpoint_bytes(game);
    auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(scene.setup.content_identity),
        factory(scene.content), serial));
    auto& copy = loaded.session;
    expect(!loaded.work.resimulated_ticks && checkpoint_bytes(copy) == bytes, "the mounted order restores directly");
    auto& past = checkpoint_detail::Access::state_for_testing(game).executed;
    std::get<ScriptCreateObjectPayload>(past.front().payload).owner = 1;
    expect(!game.load_land_checkpoint_state(take(copy.save_land_checkpoint_state())),
        "a mounted reference cannot be reassigned to a different owner on restore");
    must(copy.submit(mounted_spawn(1, 1, 1, 450, 400)));
    while (copy.completed_tick() < 60) take(copy.step(serial));
    expect(copy.next_entity_id() == root + 3 && copy.unit_state(5)->owner == 1,
        "the enemy debug walker cannot contest capture or give its reference to another owner");
}

// LC-43a: the walker is the only target. Its last hit must retire the passenger and the limited company too.
void unique_ground_repurchase(const std::shared_ptr<const LandTerrain>& terrain, const LandCompanyBinding& mounted,
    bool with_console) {
    Mode fight;
    fight.fight = true;
    if (with_console) fight.cap = 4;
    auto scene = make_scene(terrain, fight);
    scene.setup.debug_permitted = with_console;
    scene.content.land.companies.front() = mounted;
    scene.content.economy.menus.front().options.front().requirements.current_player = 1;
    const auto body = mounted.members.front().type;
    const auto hero = core::object_type_crc(mounted.company.members.front().type);
    auto health = scene.content.durability.profiles.front();
    health.type_id = body;
    scene.content.durability.profiles.push_back(health);
    auto target = scene.content.combat.profiles.front();
    target.type_id = body;
    target.weapons.clear();
    scene.content.combat.profiles.push_back(std::move(target));
    scene.content.combat.footprints.push_back({body, whole(2), whole(2), whole(2)});
    // The enemy at (700,270) can acquire the walker on unload. Even its first shot takes
    // longer to cross the 220 units than the remaining transport hold.
    scene.content.combat.profiles.front().weapons.front().shot->speed = whole(4);
    const sim::InlineExecutor serial;
    auto world = take(TacticalSession::create(scene.setup, scene.content));
    must(world.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    must(world.submit({{72, 1, 2}, {}, ReinforcePayload{company_type, {whole(480), whole(270), {}}}}));
    while (world.completed_tick() < 233) take(world.step(serial));
    const auto members = world.land_movement()->members();
    const auto found = std::find_if(members.begin(), members.end(), [&](const auto& member) {
        return member.source == mounted.company.members.front();
    });
    testing::require(found != members.end() && world.land_landings().empty(), "the walker survives through handoff");
    const auto root = world.land_movement()->squads()[found->squad].object;
    const auto walker_id = found->object;
    const auto unit = world.unit_state(walker_id);
    testing::require(unit && unit->contained.size() == 1 && unit->contained.front().type_id == hero,
        "the live walker carries the officer");
    const auto rider = unit->contained.front().entity_id;
    expect(!world.build_allowed(1, 4, company_type), "the deployed company blocks a second purchase");
    const auto extra = world.next_entity_id();
    if (with_console) must(world.submit(mounted_spawn(world.completed_tick(), 3, 1, 300, 390)));
    must(world.submit({{world.completed_tick(), 2, 1}, {2}, AttackPayload{walker_id}}));
    const auto attack = take(world.step(serial));
    if (with_console) {
        const auto copy = world.unit_state(extra + 1);
        expect(copy && copy->contained.size() == 1 && copy->contained.front().entity_id == extra + 2
            && copy->contained.front().type_id == hero && world.land_reinforcement_room(1) == 0
            && world.production_counts(1, company_type).current_player == 1,
            "a paid walker and a debug walker occupy two shares and one purchase limit");
        const auto both = checkpoint_bytes(world);
        auto loaded = take(checkpoint::load_tactical_checkpoint(both, checkpoint::tactical_identities(scene.setup.content_identity),
            factory(scene.content), serial));
        expect(checkpoint_bytes(loaded.session) == both && loaded.session.production_counts(1, company_type).current_player == 1,
            "restore counts only the paid copy");
        world = std::move(loaded.session);
    }
    const auto enemy = world.unit_state(2);
    expect(attack.diagnostics.empty() && enemy && enemy->order.kind == OrderKind::attack && enemy->order.target == walker_id,
        "the enemy squad can target the physical walker");
    while (world.completed_tick() < 360 && world.unit_state(walker_id)) take(world.step(serial));
    const auto death = world.snapshot();
    expect(std::any_of(death->combat_events().begin(), death->combat_events().end(), [&](const CombatEvent& event) {
        return event.kind == CombatEventKind::projectile_hit && event.target == walker_id;
    }), "a projectile hits the walker on the casualty tick");
    for (const auto id : {walker_id, rider, root}) {
        expect(!world.unit_state(id) && std::count_if(death->events().begin(), death->events().end(), [&](const Event& event) {
            return event.kind == EventKind::unit_destroyed && event.player == 1 && event.unit == id;
        }) == 1, "the hit destroys the walker, passenger and company once on the same tick");
    }
    const auto losses = death->losses();
    for (const auto type : {body, static_cast<TypeId>(hero)})
        expect(std::count(losses.begin(), losses.end(), BattleLoss{1, type, 2, 1, world.completed_tick() - 1}) == 1,
            "the shooter gets credit for both the walker and the officer");
    expect(world.production_counts(1, company_type).current_player == 0 && world.build_allowed(1, 4, company_type),
        "losing the only member frees the company limit immediately");
    const auto saved = checkpoint_bytes(world);
    auto restored = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(scene.setup.content_identity),
        factory(scene.content), serial));
    auto& resumed = restored.session;
    expect(checkpoint_bytes(resumed) == saved && std::ranges::equal(resumed.snapshot()->losses(), losses)
        && resumed.build_allowed(1, 4, company_type), "restore preserves the casualties and the released limit");
    must(resumed.submit({{resumed.completed_tick(), 1, with_console ? 4U : 3U}, {4}, BuyPayload{company_type}}));
    for (int tick = 0; tick < 11; ++tick) take(resumed.step(serial));
    expect(resumed.ledgers().front().credits == whole(800) && resumed.ledgers().front().pool == std::vector<TypeId>{company_type}
        && !resumed.build_allowed(1, 4, company_type), "a second paid company enters the pool and occupies the limit again");
    if (with_console) {
        const auto survivor = resumed.unit_state(extra + 1);
        expect(survivor && survivor->contained.size() == 1 && survivor->contained.front().entity_id == extra + 2
            && resumed.land_reinforcement_room(1) == 2
            && resumed.script_references().size() == 2, "paid loss and rebuy leave the debug passenger aboard");
        const auto reserve = resumed.ledgers().front().pool_tokens;
        const auto victim = resumed.next_entity_id();
        must(resumed.submit(mounted_spawn(resumed.completed_tick(), 5, 1, 480, 270)));
        take(resumed.step(serial));
        testing::require(resumed.unit_state(victim + 1).has_value(), "a second debug walker is in range");
        must(resumed.submit({{resumed.completed_tick(), 2, 2}, {2}, AttackPayload{victim + 1}}));
        for (int tick = 0; tick < 120 && resumed.unit_state(victim + 1); ++tick) take(resumed.step(serial));
        const auto events = resumed.snapshot()->events();
        for (const auto id : {victim, victim + 1, victim + 2})
            expect(std::count_if(events.begin(), events.end(), [&](const Event& event) {
                return event.kind == EventKind::unit_destroyed && event.unit == id;
            }) == 1, "the debug vehicle, passenger and wrapper each report one loss");
        expect(resumed.land_reinforcement_room(1) == 2 && resumed.script_references().size() == 2
            && resumed.ledgers().front().pool_tokens == reserve && !resumed.build_allowed(1, 4, company_type),
            "a debug casualty releases its own share and leaves the paid reserve intact");
        const auto replay = take(parse_replay(take(write_replay(resumed.record()))));
        auto playback = take(TacticalSession::from_replay(replay, scene.content));
        test_support::ReverseOrderExecutor reverse(4);
        while (playback.completed_tick() < replay.final_tick_count) take(playback.step(reverse));
        expect(playback.canonical_state_bytes() == resumed.canonical_state_bytes(),
            "the two mounted copies, loss and paid rebuy replay in reverse partition order");
    }
}

void unique_ground_landing(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_scene(terrain, Mode{});
    auto& binding = scene.content.land.companies.front();
    auto& hero = binding.company.members.front();
    hero.type = "Test_Officer";
    hero.kind = units::LandObjectKind::hero;
    hero.named_hero = true;
    hero.create_team = false;
    hero.unique_ground_unit = "Test_Officer_Walker";
    scene.content.economy.menus.front().options.front().requirements.current_player = 1;
    expect(!TacticalSession::create(scene.setup, scene.content), "LC-43: wrong unique body ID fails session admission");
    const auto body = core::object_type_crc(hero.unique_ground_unit);
    binding.members.front().type = body;
    hero.stay_in_transport = true;
    expect(!TacticalSession::create(scene.setup, scene.content), "LC-84: a container never admits a transport-only hero");
    hero.stay_in_transport = false;
    const sim::InlineExecutor serial;
    const auto identities = checkpoint::tactical_identities(scene.setup.content_identity);
    {
        auto setup = scene.setup;
        setup.units.front().type_id = company_type;
        auto initial = take(TacticalSession::create(setup, scene.content));
        const auto saved = checkpoint_bytes(initial);
        const auto loaded = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), serial));
        const auto view = loaded.session.snapshot()->instances();
        expect(checkpoint_bytes(loaded.session) == saved && std::any_of(view.begin(), view.end(), [&](const auto& row) {
            return row.type_id == body && row.contained.size() == 1
                && row.contained.front().parent == row.entity_id && row.contained.front().type_id == core::object_type_crc(hero.type);
        }), "the setup roster also restores its mounted hero at tick zero");
    }
    auto world = take(TacticalSession::create(scene.setup, scene.content));
    const auto advance = [&](std::uint64_t end) {
        while (world.completed_tick() < end) take(world.step(serial));
    };
    const auto restore = [&] {
        const auto saved = checkpoint_bytes(world);
        auto result = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), serial));
        expect(!result.work.resimulated_ticks && checkpoint_bytes(result.session) == saved,
            "LC-43: the unique ground purchase restores byte for byte");
        world = std::move(result.session);
    };
    must(world.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    advance(10);
    expect(world.ledgers().front().credits == whole(900) && world.ledgers().front().pool.empty()
        && !world.build_allowed(1, 4, company_type), "queued hero uses the company price, duration and limit");
    advance(11);
    expect(world.ledgers().front().pool == std::vector<TypeId>{company_type}
        && !world.build_allowed(1, 4, company_type), "the pool keeps the restricted company identity");
    restore();
    must(world.submit({{72, 1, 2}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
    advance(150);
    expect(world.ledgers().front().pool.empty() && world.land_landings().size() == 1
        && world.land_landings().front().company == company_type && !world.build_allowed(1, 4, company_type),
        "the in-flight company still occupies its limit");
    restore();
    advance(213);
    expect(world.land_landings().size() == 1 && world.land_landings().front().deployed.size() == 2,
        "LR5-13: the passenger has no independent deployment entry");
    restore();
    advance(233);
    expect(world.land_landings().empty() && world.production_counts(1, company_type).current_player == 1
        && !world.build_allowed(1, 4, company_type), "one hero company counts through handoff");
    restore();
    const auto members = world.land_movement()->members();
    const auto found = std::find_if(members.begin(), members.end(), [&](const auto& member) { return member.source == hero; });
    testing::require(found != members.end(), "the deployed member retains its hero and container identities");
    const auto root = world.land_movement()->squads()[found->squad].object;
    const auto view = world.snapshot()->instances();
    CarriedObject rider;
    rider.entity_id = found->object + 1;
    rider.parent = found->object;
    rider.type_id = core::object_type_crc(hero.type);
    rider.named_hero = true;
    expect(std::count_if(view.begin(), view.end(), [&](const auto& row) { return row.type_id == body; }) == 1
        && std::any_of(view.begin(), view.end(), [&](const auto& row) {
            return row.entity_id == found->object && row.type_id == body && row.owner == 1
                && row.contained.size() == 1 && row.contained.front() == rider;
        }) && std::any_of(view.begin(), view.end(), [&](const auto& row) {
            return row.entity_id == root && row.type_id == company_type && row.owner == 1;
        }) && std::none_of(view.begin(), view.end(), [&](const auto& row) { return row.type_id == core::object_type_crc(hero.type); }),
        "the snapshot publishes the command root, a physical vehicle and its noncombat passenger");
    const auto saved = checkpoint_bytes(world);
    auto changed = scene.content;
    changed.land.companies.front().company.members.front().type = "Different_Officer";
    expect(!checkpoint::load_tactical_checkpoint(saved, identities, factory(changed), serial),
        "a shared walker cannot hide a changed hero on restore");
    advance(250);
    const auto replay = take(parse_replay(take(write_replay(world.record()))));
    auto playback = take(TacticalSession::from_replay(replay, scene.content));
    test_support::ReverseOrderExecutor reverse(4);
    while (playback.completed_tick() < replay.final_tick_count) take(playback.step(reverse));
    expect(playback.canonical_state_bytes() == world.canonical_state_bytes(),
        "the restored deployment and reversed replay have identical state");
    unique_ground_console(scene);
    unique_ground_repurchase(terrain, binding, false);
    unique_ground_repurchase(terrain, binding, true);
}

// WPR-33/61, LR5-11: a pool entry satisfies a prerequisite and occupies a slot throughout the first hold.
void pool_transfer_contracts(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    Mode mode;
    mode.free_garrison = true;
    auto scene = make_scene(terrain, mode);
    scene.setup.debug_permitted = true;
    scene.setup.players.push_back({4, 1, 4, player_flag_commandable});
    scene.content.land.reinforcement.caps.push_back({4, 3});
    auto& economy = scene.content.economy;
    economy.players.push_back({4, whole(1000), 0});
    auto& options = economy.menus.front().options;
    options.front().requirements.current_player = 1;
    options.front().requirements.current_allies = 1;
    BuildOption research;
    research.type = 41; research.kind = BuildKind::upgrade; research.queue = BuildQueue::upgrades;
    research.available = true; research.price = whole(100);
    research.build_frames = research.ai_build_frames = 300;
    research.requirements.prerequisites = {company_type};
    options.push_back(research);
    UpgradeProfile upgrade;
    upgrade.type = research.type;
    economy.upgrades.push_back(upgrade);

    const auto restore = [&](const TacticalSession& source) {
        const auto bytes = checkpoint_bytes(source);
        auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(scene.setup.content_identity),
            factory(scene.content), serial));
        expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == bytes,
            "transfer counts rebuild without changing the saved bytes");
        return std::move(loaded.session);
    };
    const auto retained = [&](const TacticalSession& game, bool deployed) {
        const auto owner = game.production_counts(1, company_type);
        const auto ally = game.production_counts(4, company_type);
        const auto& buyer = game.ledgers().front();
        return owner.current_player == 1 && owner.lifetime_player == 1 && !owner.queued_player
            && owner.owned_player == (deployed ? 1U : 0U)
            && !ally.current_player && ally.current_allies == 1 && !ally.queued_allies && ally.lifetime_allies == 1
            && ally.owned_allies == owner.owned_player && !game.production_counts(2, company_type).current_allies
            && !game.build_allowed(1, 4, company_type) && !game.build_allowed(4, 4, company_type)
            && game.build_allowed(4, 4, research.type) && buyer.credits == whole(800) && buyer.queues[0].empty()
            && buyer.queues[1].size() == 1 && buyer.queues[1].front().type == research.type;
    };
    const auto refused = [](const TacticalTick& frame, PlayerId buyer, std::uint64_t sequence) {
        const auto events = frame.snapshot->events();
        return std::find(events.begin(), events.end(), Event{frame.completed_tick - 1, EventKind::order_rejected,
            buyer, sequence, 4, OrderKind::buy, RejectReason::cannot_produce}) != events.end();
    };
    const PlayerCommand drop{{72, 1, 100}, {}, ReinforcePayload{company_type, {whole(550), whole(300), {}}}};
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    expect(session.build_allowed(4, 4, company_type), "an ally can buy at this factory before the first purchase");
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    take(session.step(serial));
    expect(session.production_counts(1, company_type).queued_player == 1 && !session.build_allowed(4, 4, research.type),
        "only a completed company can supply the prerequisite");
    must(session.submit({{12, 1, 2}, {4}, BuyPayload{research.type}}));
    while (session.completed_tick() < 72) take(session.step(serial));
    expect(retained(session, false) && session.ledgers().front().pool.size() == 1, "pooled company supports research");

    // Interrupt either side of ledger publication. Only the second public ledger has spent its pool entry.
    struct Interrupt final : sim::PartitionExecutor {
        std::string_view stop;
        std::size_t worker_count() const noexcept override { return 1; }
        core::Result<void> execute(std::size_t count, const std::function<void(std::size_t)>& partition) const override {
            return sim::InlineExecutor{}.execute(count, partition);
        }
        core::Result<void> execute_phase(std::string_view phase, std::size_t count,
            const std::function<void(std::size_t)>& partition) const override {
            if (phase != stop) return execute(count, partition);
            core::Diagnostic error;
            error.code = "synthetic-transfer-failure";
            return core::Result<void>::failure(std::move(error));
        }
    };
    for (const bool published : {false, true}) {
        auto copy = restore(session);
        must(copy.submit(drop));
        Interrupt interrupt;
        interrupt.stop = published ? "land-free-garrisons" : "production-counts";
        expect(!copy.step(interrupt) && copy.land_landings().size() == 1
            && copy.ledgers().front().pool.empty() == published && retained(copy, false),
            "an interrupted admission has exactly one contribution alongside the public ledger");
    }

    must(session.submit({{72, 1, 99}, {4}, BuyPayload{company_type}}));
    must(session.submit(drop));
    must(session.submit({{72, 1, 101}, {4}, BuyPayload{company_type}}));
    must(session.submit({{72, 4, 1}, {4}, BuyPayload{company_type}}));
    const auto called = take(session.step(serial));
    expect(refused(called, 1, 99) && refused(called, 1, 101) && refused(called, 4, 1)
        && session.ledgers().front().pool.empty() && session.land_landings().size() == 1 && retained(session, false),
        "both same-frame orderings and the allied buy respect the cap while dependent research survives");
    auto resumed = restore(session);
    expect(retained(resumed, false), "the waiting flight counts immediately after restore");
    auto decided = restore(session);
    must(decided.submit({{73, 1, 102}, {}, BattleCheatPayload{BattleCheatKind::end_battle, 1, 0},
        {}, CommandOrigin::ordinary, true}));
    take(decided.step(serial));
    expect(decided.outcome() && decided.land_landings().empty() && decided.ledgers().front().pool.empty()
        && !decided.production_counts(1, company_type).current_player && decided.production_counts(1, company_type).lifetime_player == 1,
        "outcome discard releases the slot without returning the company");

    for (auto* game : {&session, &resumed}) {
        must(game->submit({{73, 1, 102}, {4}, BuyPayload{company_type}}));
        expect(refused(take(game->step(serial)), 1, 102), "an intervening purchase cannot complete a second copy");
        while (game->completed_tick() < 212) take(game->step(serial));
        expect(retained(*game, false), "the first unload hold still supplies the prerequisite");
    }
    resumed = restore(resumed);
    expect(retained(resumed, false), "the restored first hold counts before another tick");
    for (auto* game : {&session, &resumed}) {
        must(game->submit({{212, 1, 103}, {4}, BuyPayload{company_type}}));
        const auto placed = take(game->step(serial));
        const auto flights = game->land_landings();
        expect(refused(placed, 1, 103) && flights.size() == 1 && flights.front().groups_done == 1 && retained(*game, true),
            "the first group alone takes the slot before control handoff");
    }
    expect(checkpoint_bytes(session) == checkpoint_bytes(resumed) && retained(restore(session), true),
        "restored placement agrees and a deployed group has no extra pool contribution");

    Mode wide;
    wide.cap = 4;
    auto failure = make_scene(terrain, wide);
    failure.setup.first_free_entity_id = std::numeric_limits<sim::EntityId>::max() - 4;
    auto returned = take(TacticalSession::create(failure.setup, failure.content));
    must(returned.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    must(returned.submit(drop));
    must(returned.submit({{73, 1, 101}, {4}, BuyPayload{company_type}}));
    must(returned.submit({{90, 1, 102}, {}, ReinforcePayload{company_type, {whole(300), whole(500), {}}}}));
    while (returned.completed_tick() < 74) take(returned.step(serial));
    const auto queued = returned.production_counts(1, company_type);
    expect(queued.current_player == 2 && queued.queued_player == 1 && queued.lifetime_player == 1 && !queued.owned_player,
        "an unrestricted purchase queues alongside the transferred company");
    while (returned.completed_tick() < 212) take(returned.step(serial));
    expect(returned.ledgers().front().pool.empty() && returned.land_landings().size() == 2
        && returned.production_counts(1, company_type).current_player == 2, "same-type transfers count separately");
    take(returned.step(serial));
    expect(returned.land_landings().size() == 1 && returned.ledgers().front().pool.size() == 1
        && returned.production_counts(1, company_type).current_player == 2, "one refund leaves the other flight counted");
    while (returned.completed_tick() < 231) take(returned.step(serial));
    const auto refunded = returned.production_counts(1, company_type);
    expect(returned.land_landings().empty() && returned.ledgers().front().pool.size() == 2 && refunded.current_player == 2
        && !refunded.owned_player && !refunded.queued_player && refunded.lifetime_player == 2,
        "each first-group failure returns exactly one contribution to the pool");
}

// G-05 / LR5-16: a delivered squad inside a host is still alive at handoff.
void garrison_handoff(Scene scene) {
    units::LandGarrisonData entrant, host;
    entrant.entrant = true; entrant.categories = {"Infantry"}; entrant.value = 1;
    host.host = true; host.categories = entrant.categories; host.slots = 1;
    host.radius = whole(100); host.exit_distance = whole(30);
    scene.content.land.garrisons = {{company_type, entrant}, {station_type, host}};
    scene.setup.units[3].position = {whole(500), whole(300), {}};
    const sim::InlineExecutor serial;
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(550), whole(300), {}}}}));
    constexpr std::uint64_t first = 72 + 90 + 30 + 20;
    for (std::uint64_t tick = 0; tick <= first; ++tick) take(session.step(serial));
    const auto pending = session.land_landings();
    if (pending.size() != 1 || pending.front().deployed.size() != 2)
        throw std::runtime_error("expected a pending wrapper and one member");
    const auto root = pending.front().deployed.front();
    const auto body = pending.front().deployed.back();
    // LR5-14/16: an order cannot take the squad inside before the handoff. A save can still hold such a squad, so open the
    // lock for the walk and close it again.
    must(session.submit({{first + 1, 1, 104}, {root}, LandGarrisonPayload{4, 0}}));
    for (int i = 0; i < 2; ++i) take(session.step(serial));
    expect(session.unit_state(root) && session.unit_state(root)->order.kind == OrderKind::none && session.unit_state(4)->contained.empty(),
        "LR5-14: a garrison order during the unload hold is refused");
    auto& landing = checkpoint_detail::Access::state_for_testing(session).land->landings.front();
    const auto locked = std::exchange(landing.deployed, {});
    must(session.submit({{session.completed_tick(), 1, 105}, {root}, LandGarrisonPayload{4, 0}}));
    for (int i = 0; i < 10; ++i) take(session.step(serial));
    checkpoint_detail::Access::state_for_testing(session).land->landings.front().deployed = locked;
    const auto station = session.unit_state(4);
    expect(station && station->contained.size() == 1 && station->contained.front().entity_id == body
        && !session.unit_state(root) && !session.land_landings().empty(), "the squad enters during the final hold");
    const auto saved = checkpoint_bytes(session);
    const auto identities = checkpoint::tactical_identities(scene.setup.content_identity);
    auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), serial));
    expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved,
        "the pending occupants restore directly");
    for (auto* game : {&session, &resumed.session}) {
        int unloaded = 0;
        for (int i = 0; i < 10; ++i) {
            const auto stepped = take(game->step(serial));
            for (const auto& event : stepped.snapshot->events())
                if (event.kind == EventKind::reinforcement_unloaded && event.unit == root) ++unloaded;
        }
        expect(unloaded == 1 && game->land_landings().empty(), "the hidden squad completes delivery once");
        const auto& shares = checkpoint_detail::Access::state_for_testing(*game).shares;
        expect(shares.contains(body) && !shares.contains(root) && game->land_reinforcement_room(1) == 1,
            "the hidden member takes over the transport's population charge");
    }
    const auto finalized = checkpoint_bytes(session);
    expect(finalized == checkpoint_bytes(resumed.session), "hidden handoff survives restore");
    auto delivered = take(checkpoint::load_tactical_checkpoint(finalized, identities, factory(scene.content), serial));
    expect(delivered.work.resimulated_ticks == 0 && checkpoint_bytes(delivered.session) == finalized,
        "the finalized hidden member and its charge restore directly");
    // Seed a stale share in the earlier copy. Its removal proves the sweep actually ran.
    const auto absent = resumed.session.next_entity_id();
    auto& stale = checkpoint_detail::Access::state_for_testing(resumed.session).shares;
    stale.emplace(absent, stale.at(body));
    for (int i = 0; i < 4; ++i) take(resumed.session.step(serial));
    expect(!checkpoint_detail::Access::state_for_testing(resumed.session).shares.contains(absent),
        "the sweep still prunes a share absent from both rosters");
    for (auto* game : {&session, &delivered.session}) {
        const auto charged = [&] {
            const auto& shares = checkpoint_detail::Access::state_for_testing(*game).shares;
            return shares.contains(body) && !shares.contains(root) && game->land_reinforcement_room(1) == 1;
        };
        // LC-52: four more frames include the next capture-point economy service.
        for (int i = 0; i < 4; ++i) take(game->step(serial));
        expect(!game->unit_state(body) && charged(), "the sweep keeps the contained member's share");
        must(game->submit({{game->completed_tick(), 1, 106}, {4}, LandUnloadPayload{0, true}}));
        for (int i = 0; i < 4; ++i) take(game->step(serial));
        expect(game->unit_state(root) && game->unit_state(body) && charged(), "the member exits with its charge");
        must(game->submit({{game->completed_tick(), 1, 107}, {root}, LandGarrisonPayload{4, 0}}));
        for (int i = 0; i < 10; ++i) take(game->step(serial));
        const auto carrier = game->unit_state(4);
        expect(carrier && carrier->contained.size() == 1 && carrier->contained.front().entity_id == body
            && !game->unit_state(body) && charged(), "entering after delivery also keeps the charge across a sweep");
    }
    expect(checkpoint_bytes(session) == checkpoint_bytes(delivered.session), "restored exit and re-entry agree");
}

// WLAB-16: a fresh factory knows the starting company's types but never saw a delivered member that died.
void jump_casualties(const std::shared_ptr<const LandTerrain>& terrain) {
    Mode mode; mode.members = 3; mode.fight = true;
    auto scene = make_scene(terrain, mode);
    scene.content.combat.profiles.front().weapons.clear(); // only scripted deaths
    AbilityProfile jet;
    jet.kind = AbilityKind::jet_pack; jet.recharge_frames = 45;
    jet.team = ability_kind_flags(jet.kind).team; jet.effective_radius = Fixed::from_raw(-Fixed::scale);
    scene.content.abilities.profiles = {{member_type, {jet}}};
    scene.content.land.ability_effects = make_land_ability_effects();
    scene.content.land.multi_locomotor_types = {member_type};
    scene.content.land.jumps = {{member_type, Fixed::from_ratio(5, 2).value(), Fixed::from_ratio(3, 5).value(), whole(16), 6}};

    const sim::InlineExecutor serial;
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    must(session.submit({{72, 1, 2}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
    sim::EntityId root{};
    for (int tick = 0; tick < 250 && !root; ++tick) {
        const auto step = take(session.step(serial));
        for (const auto& event : step.snapshot->events())
            if (event.kind == EventKind::reinforcement_unloaded) root = event.unit;
    }
    std::vector<sim::EntityId> paid;
    sim::EntityId starter{};
    const auto squads = session.land_movement()->squads();
    for (const auto& member : session.land_movement()->members()) {
        if (squads[member.squad].object == root) paid.push_back(member.object);
        if (squads[member.squad].object == 1) starter = member.object;
    }
    const auto& state = checkpoint_detail::Access::state_for_testing(session);
    testing::require(root && paid.size() == 3 && starter && session.land_landings().empty()
        && std::all_of(paid.begin(), paid.end(), [&](auto id) { return state.shares.contains(id); }),
        "WLAB-16: the bought squad has finished handoff alongside the starting squad");

    const sim::math::Vec3 point{whole(600), whole(150), {}};
    std::uint64_t sequence = 3;
    const auto jump = [&](sim::EntityId squad) {
        must(session.submit({{session.completed_tick(), 1, sequence++}, {squad},
            AbilityPayload{jet.kind, AbilityAction::activate, sim::invalid_entity_id, 0xffffffffU, point}}));
        take(session.step(serial));
    };
    const auto casualty = [&](sim::EntityId victim, unsigned phase) {
        testing::require(session.land_ability_motion(victim).value().jump_phase == phase,
            "WLAB-16: the member is in the requested phase before the lethal hit");
        must(session.submit({{session.completed_tick(), 1, sequence++}, {victim}, DamagePayload{whole(100)}}));
        take(session.step(serial));
        const auto& records = state.land->ability_motion;
        const auto dead = records.at(victim);
        expect(!session.unit_state(victim) && !session.land_ability_motion(victim) && dead.jump_phase == phase,
            "WLAB-16: the death frame retains the record but removes the member");
        const auto saved = checkpoint_bytes(session);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(scene.setup.content_identity),
            factory(scene.content), serial));
        expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == saved,
            "WLAB-16: a fresh session restores the death frame byte for byte");
        const auto straight = take(session.step(serial));
        const auto resumed = take(loaded.session.step(serial));
        expect(!session.unit_state(victim) && !session.land_ability_motion(victim)
            && !loaded.session.unit_state(victim) && !loaded.session.land_ability_motion(victim),
            "WLAB-16: the casualty stays absent on both paths");
        expect(take(session.save_land_checkpoint_state()) == take(loaded.session.save_land_checkpoint_state()),
            "WLAB-16: the next step saves identical land bytes");
        expect(!straight.state_sha256.empty() && straight.state_sha256 == resumed.state_sha256,
            "WLAB-16: the next step hashes the same battle state");
        if (phase == 1)
            expect(dead.jump_frames > 0 && records.at(victim) == dead, "WLAB-16: a casualty keeps its wait unchanged");
        else expect(!records.contains(victim), "WLAB-16: the next flight service retires the airborne casualty");
    };

    jump(root);
    casualty(paid[0], 1);
    expect(state.land->ability_motion.at(paid[2]).jump_frames == 3, "WLAB-16: the survivor keeps counting through the death");
    for (int i = 0; i < 3; ++i) take(session.step(serial));
    expect(session.land_ability_motion(paid[2]).value().jump_phase == 2, "WLAB-16: survivors lift off after six frames");
    casualty(paid[1], 2);
    jump(1);
    casualty(starter, 1);
}

// #10887: a free-standing console structure needs passable ground under its whole footprint and no other footprint.
void console_site_checks() {
    std::vector<std::string> picture(12, std::string(12, '.'));
    picture[6][8] = '#';
    picture[2][2] = '~';
    const auto field = make_field(picture);
    const auto dry = walker | infantry; // every class of the fixture without water
    LandSessionContent::PadBodyBinding large;
    large.type = 1; large.half_x = whole(50); large.half_y = whole(30);
    auto small = large;
    small.type = 2; small.half_x = small.half_y = whole(5);
    const auto at_point = [](std::int64_t x, std::int64_t y) {
        UnitState unit{1, 1, 1, {whole(x), whole(y), {}}, {}, {}};
        unit.rotation.w = whole(1);
        return unit;
    };
    const auto passable = [&](std::int64_t x, std::int64_t y) {
        return session_detail::land_site_passable(at_point(x, y), large, field.occupancy, dry);
    };
    expect(passable(110, 70), "open ground admits a structure");
    expect(!passable(120, 120), "a wall under the footprint refuses it, away from the centre");
    expect(!passable(80, 60), "water under the footprint refuses it");
    expect(!passable(10, 120), "a footprint leaving the map is refused");
    const auto overlap = [&](std::int64_t x, const LandSessionContent::PadBodyBinding& body) {
        return session_detail::land_sites_overlap(at_point(x, 100), body, at_point(100, 100), large).value_or(true);
    };
    expect(overlap(130, small), "a small structure inside a large one overlaps");
    expect(overlap(190, large), "two large footprints overlap before their centres do");
    expect(!overlap(200, large) && !overlap(160, small), "footprints that only touch or are apart do not overlap");
}

// #10887: the order path admits only clear ground, whatever wider passabilities the movement classes of the map admit.
void console_ground_contracts() {
    constexpr std::uint32_t steep = 16, impassable = 32, obstacle = 64;
    constexpr TypeId structure_type = 900;
    LandTerrainInput input;
    input.width = 48; input.height = 40; input.spacing = whole(20);
    input.movement_masks = {{"walker", walker}, {"infantry", infantry}, {"Flying", walker | steep | obstacle},
        {"BombingRun", walker | steep | obstacle | impassable}};
    input.heights.resize(input.width * input.height);
    input.surfaces.resize(input.width * input.height);
    input.passability.assign(input.width * input.height, clear);
    // One cell a corner of the footprint reaches, not the one under its centre.
    const auto block = [&](std::int64_t x, std::uint32_t bits) {
        input.passability[static_cast<std::size_t>(480 / 20) * input.width + static_cast<std::size_t>((x + 20) / 20)] = bits;
    };
    block(400, steep);
    block(500, impassable);
    block(600, obstacle);
    const auto terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(input))));
    auto scene = make_scene(terrain, Mode{});
    scene.setup.debug_permitted = true;
    scene.content.land.console_structures = {{structure_type, whole(30), whole(30), units::LandCollisionGroup::high_obstacle}};
    DurabilityProfile health;
    health.type_id = structure_type; health.max_hull = whole(100);
    scene.content.durability.profiles.push_back(health);
    const sim::InlineExecutor serial;
    const auto placed = [&](std::int64_t x) {
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        const auto id = session.next_entity_id();
        PlayerCommand command{{0, 1, 1}, {}, ScriptCreateObjectPayload{
            structure_type, 1, {whole(x), whole(460), {}}, console_spawn_reference(1)}};
        command.debug = true;
        must(session.submit(command));
        take(session.step(serial));
        return session.unit_state(id).has_value();
    };
    expect(placed(800), "open clear ground admits a console structure");
    expect(!placed(400), "a cliff cell under the footprint refuses it");
    expect(!placed(500), "an Impassable cell under the footprint refuses it");
    expect(!placed(600), "an obstacle cell under the footprint refuses it");
}

// #10887: the original's console places a building with services too, and it serves its owner like a bought one.
void console_building_services(const std::shared_ptr<const LandTerrain>& terrain) {
    constexpr TypeId building = 900;
    constexpr std::int64_t rate = 2;
    constexpr std::uint64_t frames = 30; // before the first capture changes any room
    auto scene = make_scene(terrain, Mode{});
    scene.setup.debug_permitted = true;
    auto& content = scene.content;
    content.land.console_structures = {{building, whole(30), whole(30), units::LandCollisionGroup::high_obstacle}};
    DurabilityProfile health;
    health.type_id = building; health.max_hull = whole(100);
    content.durability.profiles.push_back(health);
    IncomeProfile stream;
    stream.source = building; stream.per_frame = whole(rate); stream.split_with_allies = false;
    content.economy.income = {stream};
    content.land.reinforcement.capacities.push_back({building, 2});
    SpecialAbilityProfile aura;
    aura.name = "Synthetic_Aura"; aura.kind = SpecialAbilityKind::force_healing;
    aura.style = SpecialActivationStyle::ground_automatic; aura.initially_enabled = true;
    aura.heal_amount = whole(5); aura.heal_range = whole(200); aura.heal_interval_frames = 10;
    UnitAbilityProfile carrier;
    carrier.type_id = building; carrier.special = {aura};
    content.abilities.profiles = {carrier};
    expect(land_console_freestanding(content.land, content.economy, content.durability, content.abilities, building) != nullptr,
        "income, population room and a healing range keep a building in the console's list");

    const sim::InlineExecutor serial;
    auto idle = take(TacticalSession::create(scene.setup, content));
    auto session = take(TacticalSession::create(scene.setup, content));
    const auto id = session.next_entity_id();
    PlayerCommand command{{0, 1, 1}, {}, ScriptCreateObjectPayload{
        building, 1, {whole(800), whole(460), {}}, console_spawn_reference(1)}};
    command.debug = true;
    must(session.submit(command));
    for (std::uint64_t tick = 0; tick < frames; ++tick) { take(idle.step(serial)); take(session.step(serial)); }
    testing::require(session.unit_state(id).has_value(), "the building with services is placed");
    const auto earned = session.ledgers()[0].credits.raw() - idle.ledgers()[0].credits.raw();
    expect(earned >= whole(rate * static_cast<std::int64_t>(frames - 1)).raw()
        && earned <= whole(rate * static_cast<std::int64_t>(frames)).raw(), "the placed building pays its owner every frame");
    expect(session.ledgers()[1].credits == idle.ledgers()[1].credits, "the enemy gets nothing from it");
    expect(session.land_reinforcement_room(1) == 2 && idle.land_reinforcement_room(1) == 0,
        "the placed building adds its population room");

    const auto saved = checkpoint_bytes(session);
    auto loaded = take(checkpoint::load_tactical_checkpoint(saved,
        checkpoint::tactical_identities(scene.setup.content_identity), factory(content), serial));
    expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == saved, "it restores directly");
    for (int tick = 0; tick < 10; ++tick) { take(session.step(serial)); take(loaded.session.step(serial)); }
    expect(loaded.session.ledgers()[0] == session.ledgers()[0] && checkpoint_bytes(loaded.session) == checkpoint_bytes(session),
        "it keeps paying after a restore");
    const auto journal = take(parse_replay(take(write_replay(session.record()))));
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        auto playback = take(TacticalSession::from_replay(journal, content));
        while (playback.completed_tick() < journal.final_tick_count) take(playback.step(threads));
        expect(playback.canonical_state_bytes() == session.canonical_state_bytes(),
            "the replay gives the same state on every worker count");
    }
}

// #10887: a card without a price or a build time cannot be bought, but the console still places its company.
void console_unbuyable_company(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_scene(terrain, Mode{});
    scene.setup.debug_permitted = true;
    scene.content.land.reinforcement.base_capacity = 4;
    auto& option = scene.content.economy.menus.front().options.front();
    option.available = false;
    const auto& binding = scene.content.land.companies.front();
    testing::require(binding.type == company_type && option.type == company_type, "the card sells the first company");
    expect(land_console_company(scene.content.land, binding, scene.content.economy), "a company nobody can buy stays offered");
    auto research = scene.content.economy;
    research.menus.front().options.front().kind = BuildKind::upgrade;
    expect(!land_console_company(scene.content.land, binding, research), "a research card is no company");

    const sim::InlineExecutor serial;
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    const auto id = session.next_entity_id();
    PlayerCommand command{{0, 1, 1}, {}, ScriptCreateObjectPayload{
        company_type, 1, {whole(800), whole(460), {}}, console_spawn_reference(1)}};
    command.debug = true;
    must(session.submit(command));
    take(session.step(serial));
    expect(session.unit_state(id).has_value() && !session.build_allowed(1, 4, company_type),
        "the console places it while its card stays closed");
}

void contracts() {
    console_site_checks();
    console_ground_contracts();
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    console_building_services(field.terrain);
    console_unbuyable_company(field.terrain);
    landing_pool_tokens(field.terrain);
    live_landing_contracts(field.terrain);
    const sim::InlineExecutor serial;
    research_and_arrivals(field.terrain);
    jump_casualties(field.terrain);
    {
        auto scene = make_scene(field.terrain, Mode{});
        // At the second point the enemy's member opts out while the friendly member participates.
        constexpr TypeId non_influencing_member = 14;
        auto other = scene.content.land.companies.back();
        other.type = 15; other.members.front().type = non_influencing_member;
        scene.content.land.companies.push_back(other);
        scene.setup.units[1].type_id = other.type;
        scene.content.economy.pads.influence = {{member_type, true, true, true}, {non_influencing_member, false, true, true}};
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        for (int tick = 0; tick < 60; ++tick) take(session.step(serial));
        expect(session.unit_state(6)->owner == 1,
            "LC-53: a non-influencing enemy member and its command wrapper do not contest capture");
    }
    // LC-46: multiplayer, curve 3, captured capacity 4 -> room for one company of population 2.
    auto mp = make_scene(field.terrain, Mode{});
    // Both companies bind the same numeric member and source name. Only the reinforcement has a grid.
    mp.content.land.companies.front().company.container_occupation_width = 1;
    mp.content.land.companies.front().members.front().locomotion.occupation_width = 2;
    garrison_handoff(mp);
    pool_transfer_contracts(field.terrain);
    unique_ground_landing(field.terrain);
    const auto mp_script = geometry_script(RejectReason::no_population_room);
    const auto first = run(mp, mp_script, 300, serial, false);
    expect(first.pool_after_buys == 2, "two bought companies are in the pool");
    expect(first.point_owner_before == neutral_player && first.point_owner_after == 1,
        "LC-52: a point held alone by one player is captured on the 15th four-frame service (frame 60 at a 2 second transition)");
    expect(first.contested_owner == neutral_player, "LC-53: a point contested by both teams stays neutral");
    check_outcomes(first, mp_script, "LC-42..46: the reinforcement refusals and the accepted company follow the geometry and the multiplayer cap");
    // LC-51: created at frame 72, 90 frames wait, 30 landing, 20 per unload step, one squad step and the finalize step.
    expect(first.landed != 0 && first.unloaded_frame == 72 + 90 + 30 + 20 * 2,
        "LC-51: the company is created at the delay + landing + unload frame, not earlier");
    expect(first.objects_after_landing == first.objects_before_landing + 2,
        "LC-51: a one-member company adds its squad and its member when it lands");
    // The landing is a record from the command until the finalize frame.
    {
        auto session = take(TacticalSession::create(mp.setup, mp.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        must(session.submit({{40, 1, 100}, {}, ReinforcePayload{company_type, {whole(550), whole(300), {}}}}));
        for (int i = 0; i < 100; ++i) take(session.step(serial));
        expect(session.land_landings().empty(), "no landing is recorded for a company refused for the cap (nothing captured at frame 40)");
    }
    // Controllable: the landed squad accepts an order and walks.
    {
        auto session = take(TacticalSession::create(mp.setup, mp.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(550), whole(300), {}}}}));
        sim::EntityId squad = 0;
        sim::math::Vec3 start{};
        std::size_t seen_landings = 0;
        bool order_ok = true, moved = false;
        for (std::uint64_t tick = 0; tick < 330; ++tick) {
            const auto stepped = take(session.step(serial));
            if (session.land_landings().size() > seen_landings) {
                seen_landings = session.land_landings().size();
                const auto record = session.land_landings().front();
                expect(record.created_frame == 72 && record.phase == 0 && record.phase_frame == 72 && record.owner == 1 && record.company == company_type
                        && record.position.x == whole(550) && record.position.y == whole(300),
                    "LC-51: the landing record names the company, owner, point and both frames");
            }
            for (const auto& event : stepped.snapshot->events())
                if (event.kind == EventKind::reinforcement_unloaded && squad == 0) {
                    squad = event.unit;
                    start = session.unit_state(squad)->position;
                    must(session.submit({{session.completed_tick(), 1, 200}, {squad}, MovePayload{{whole(450), whole(300), {}}}}));
                }
            if (squad != 0) {
                order_ok = order_ok && stepped.diagnostics.empty();
                const auto now = session.unit_state(squad);
                moved = moved || (now && (now->position.x != start.x || now->position.y != start.y));
            }
        }
        expect(squad != 0 && order_ok && moved, "LC-51: the landed company is controllable at once: its squad accepts a move and walks");
        expect(session.land_landings().empty(), "the landing record ends with the landing");
    }
    // LR5-05..18 (#6219): the landing handler's timeline with authored data. The delay passes at equality, the 30-frame clip ends
    // strictly above 98 percent (frame 30), each unload hold creates the next group locked, one more hold finalizes, the unloaded
    // event unlocks the objects and no takeoff clip ends the record at once.
    {
        auto session = take(TacticalSession::create(mp.setup, mp.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(550), whole(300), {}}}}));
        // Frames are the records' own (phase_frame, hold_until) and the event's tick, so the checks do not depend on the step offset.
        std::uint64_t created = 0, landing = 0, unloading = 0, first_group = 0, unloaded = 0;
        bool locked_while_pending = true, saw_waiting_hidden = false, gone_with_event = false;
        for (std::uint64_t tick = 0; tick < 330 && unloaded == 0; ++tick) {
            const auto stepped = take(session.step(serial));
            const auto landings = session.land_landings();
            if (!landings.empty()) {
                const auto& record = landings.front();
                if (created == 0) created = record.created_frame;
                if (record.phase == 0) saw_waiting_hidden = saw_waiting_hidden || record.deployed.empty();
                if (record.phase == 1 && landing == 0) landing = record.phase_frame;
                if (record.phase == 2 && unloading == 0) unloading = record.phase_frame;
                if (!record.deployed.empty() && first_group == 0) first_group = record.hold_until - 20;
                if (!record.deployed.empty()) locked_while_pending = locked_while_pending && pending_locked(session, record.deployed);
            }
            for (const auto& event : stepped.snapshot->events())
                if (event.kind == EventKind::reinforcement_unloaded && unloaded == 0) { unloaded = event.tick; gone_with_event = landings.empty(); }
        }
        expect(created != 0 && landing == created + 90 && saw_waiting_hidden,
            "LR5-06: the transport waits exactly Skirmish_Reinforcement_Delay_Frames (equality passes) with no object created");
        expect(unloading == landing + 30, "LR5-09: landing ends once the clip progress is strictly above 98 percent (30 of 30 frames)");
        expect(first_group == unloading + 20, "LR5-10/11: the first group is created after one unload hold");
        expect(unloaded == first_group + 20 && gone_with_event, "LR5-15/16: one more hold finalizes; with no takeoff clip the record ends then");
        expect(locked_while_pending, "LR5-14: created objects are locked until the finalize step");
    }
    walk_out(field.terrain);
    whole_company_fit(field.terrain);
    deploy_card_unload(field.terrain);
    landing_vulnerability(field.terrain);
    orbital_bombardment(field.terrain);
    bombing_runs(field.terrain);
    strike_hud(field.terrain);
    auto vehicles = mixed_scene(field.terrain, "BBB", 1U);
    for (auto& source : vehicles.content.land.companies.front().company.members) source.kind = units::LandObjectKind::vehicle;
    auto& vehicle = vehicles.content.land.companies.front();
    for (auto& body : vehicle.members) {
        body.hard_x = whole(12); body.hard_y = whole(10); body.formation_spacing = whole(1);
    }
    check_unload(vehicles, "BBB", {1, 2, 3});
    unloading_takes_no_order(vehicles, 3);
    unloading_takes_no_order(mixed_scene(field.terrain, "AAAA", 2U), 2);
    unloading_takes_no_order(mixed_scene(field.terrain, "AAB", 2U), 2);
    mixed_unload(field.terrain, "AABAA", {2, 3, 5});
    mixed_unload(field.terrain, "AABA", {2, 3, 4});
    mixed_unload(field.terrain, "BAA", {1, 3});
    mixed_unload(field.terrain, "BABA", {1, 4}, std::nullopt); // an uncapped team takes the remaining entries, including B
    partial_mixed_unload(field.terrain);
    // LR5-11: a team company unloads one chunk of Max_Squad_Size per hold; four members and a squad size of two are two groups,
    // each created at its own hold, and the finalize step follows one hold after the last.
    {
        Mode four; four.members = 4; four.cap = 4;
        auto scene = make_scene(field.terrain, four);
        for (auto& binding : scene.content.land.companies) if (binding.type == company_type) binding.company.max_squad_size = 2;
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
        std::vector<std::uint64_t> group_frames;
        std::size_t seen = 0;
        std::uint64_t unloaded = 0;
        for (std::uint64_t tick = 0; tick < 330 && unloaded == 0; ++tick) {
            const auto stepped = take(session.step(serial));
            const auto landings = session.land_landings();
            if (!landings.empty() && landings.front().groups_done > seen) {
                seen = landings.front().groups_done;
                group_frames.push_back(landings.front().hold_until - 20);
            }
            for (const auto& event : stepped.snapshot->events())
                if (event.kind == EventKind::reinforcement_unloaded) unloaded = event.tick;
        }
        expect(group_frames.size() == 2 && group_frames[1] == group_frames[0] + 20 && unloaded == group_frames[1] + 20,
            "LR5-11/15: two team chunks of Max_Squad_Size, one per hold, then one more hold before the finalize step");
    }
    // LC-46: a cap of 4 admits both companies (the second also proves the prevention equality), the third is not in the pool.
    {
        Mode wide; wide.cap = 4;
        const auto scene = make_scene(field.terrain, wide);
        const auto script = geometry_script(RejectReason::none);
        auto adjusted = script;
        adjusted.back().expected = RejectReason::not_in_pool;
        const auto result = run(scene, adjusted, 300, serial, false);
        check_outcomes(result, adjusted, "LC-45/46: a prevention radius is strict (equality lands) and the cap admits two companies");
    }
    // LC-47: a single land battle. The defender is limited by Max_Ground_Forces_On_Planet only; another player also by capacity.
    {
        Mode single; single.multiplayer = false; single.use_points = false; single.defender = 1;
        const auto scene = make_scene(field.terrain, single);
        std::vector<Reinforce> script = {
            {40, 100, 550, 300, RejectReason::none},                 // the defender needs no captured capacity: 2 of 5
            {41, 101, 600, 300, RejectReason::none},                 // 4 of 5
            {42, 102, 650, 300, RejectReason::not_in_pool},          // the pool holds two
        };
        check_outcomes(run(scene, script, 120, serial, false), script, "LC-47: the defender's cap is Max_Ground_Forces_On_Planet");
        single.defender = 2;
        const auto invader = make_scene(field.terrain, single);
        std::vector<Reinforce> attack = {
            {40, 100, 550, 300, RejectReason::no_population_room},   // capacity 0 before the capture
            {70, 101, 550, 300, RejectReason::none},                 // capacity 4 after: 2 of 4 (the points are not required here)
            {71, 102, 600, 300, RejectReason::none},                 // 4 of 4
        };
        check_outcomes(run(invader, attack, 120, serial, false), attack, "LC-47: a player other than the defender is also limited by captured capacity");
    }
    // LC-44: without Use_Reinforcement_Points every position is enabled, but the prevention radius still applies.
    {
        Mode open; open.use_points = false;
        const auto scene = make_scene(field.terrain, open);
        std::vector<Reinforce> script = {
            {70, 100, 900, 700, RejectReason::none},                 // far from any point
        };
        check_outcomes(run(scene, script, 120, serial, false), script, "LC-44: with the flag off a position needs no point");
    }
    // LC-48: a fractional share rounds up (Allow_Reinforcement_Percentage_Normalized 0): three members share a population of 2.
    {
        Mode shared; shared.members = 3; shared.population = 2; shared.cap = 4;
        auto scene = make_scene(field.terrain, shared);
        const std::vector<Reinforce> script = {
            {72, 100, 480, 300, RejectReason::none},                 // every member of the chain stays inside the 250 enabling radius
            {240, 101, 480, 330, RejectReason::none},                // three shares of 2/3 sum to 2: 2 + 2 <= 4
            {241, 102, 480, 360, RejectReason::not_in_pool},
        };
        check_outcomes(run(scene, script, 330, serial, false), script, "LC-48: the landed company's member shares sum to its population");
    }
    // LC-48 rounding: seventeen members cannot divide a population of 2 exactly, so their shares sum to just under 2 and the
    // count rounds up (Allow_Reinforcement_Percentage_Normalized 0). A floor count would call it 1 and admit the second company.
    {
        Mode odd; odd.members = 17; odd.population = 2; odd.cap = 3;
        const auto scene = make_scene(field.terrain, odd);
        const std::vector<Reinforce> script = {
            {72, 100, 480, 300, RejectReason::none},
            {240, 101, 480, 300, RejectReason::no_population_room},
        };
        check_outcomes(run(scene, script, 330, serial, false), script, "LC-48: a fractional population count rounds up");
    }
    // LC-02/48/50 (LR-STARTPOP): start companies outside a free garrison count against the cap. Two start squads of population 1 leave
    // room for 1 of the cap of 3, so the company of population 2 that fits beside free start forces is refused.
    {
        const std::vector<Reinforce> script = {{72, 100, 550, 300, RejectReason::none}};
        check_outcomes(run(make_scene(field.terrain, Mode{}), script, 120, serial, false), script, "control: free start forces leave room");
        Mode loaded; loaded.start_population = 1;
        const std::vector<Reinforce> refused = {{72, 100, 550, 300, RejectReason::no_population_room}};
        check_outcomes(run(make_scene(field.terrain, loaded), refused, 120, serial, false), refused,
            "LC-50: start squads outside a free garrison count against the company cap");
    }
    // LC-50 (LR-STARTPOP, retail 0/9 at the start): the free starting forces never count. The same start squads of population 1
    // as above, registered as the players' free garrison, leave the whole cap: the company of population 2 is admitted. A company
    // bought and called down counts (assumed, landing unobserved in retail): a second one then no longer fits the cap of 3.
    {
        Mode free_loaded; free_loaded.start_population = 1; free_loaded.free_garrison = true; free_loaded.second_start_last = true;
        const std::vector<Reinforce> admitted = {{72, 100, 550, 300, RejectReason::none}};
        check_outcomes(run(make_scene(field.terrain, free_loaded), admitted, 120, serial, false), admitted,
            "LC-50: free garrison start squads leave the whole cap to a landing");
        const std::vector<Reinforce> then_full = {
            {72, 100, 550, 300, RejectReason::none},
            {240, 101, 550, 330, RejectReason::no_population_room},
        };
        check_outcomes(run(make_scene(field.terrain, free_loaded), then_full, 330, serial, false), then_full,
            "LC-50: a landed company counts while the free start forces do not");
    }
    // LC-50: the start shares belong to the company that created each member, not to the last start company. Player 1 has two
    // start squads of population 1 (ids 1 and 3), player 2 two (ids 2 and 9, the last start company): player 1's count is 2, so
    // a company of population 2 does not fit its cap of 3. Crediting every member to the last company would leave player 1 at 0.
    {
        Mode two_owners; two_owners.start_population = 1; two_owners.second_start_last = true;
        const std::vector<Reinforce> refused = {{72, 100, 550, 300, RejectReason::no_population_room}};
        check_outcomes(run(make_scene(field.terrain, two_owners), refused, 120, serial, false), refused,
            "LC-50: each start squad's population counts for its own owner when the last start company belongs to another");
        Mode free_start; free_start.second_start_last = true;
        const std::vector<Reinforce> admitted = {{72, 100, 550, 300, RejectReason::none}};
        check_outcomes(run(make_scene(field.terrain, free_start), admitted, 120, serial, false), admitted,
            "control: the extra start squad of player 2 without population leaves player 1's room");
    }
    // LR-REFUND: a landing that cannot finish is returned to its owner's pool with a reason; the match goes on. The identity
    // space is closed down to its last ids, so the squad of the landed company cannot be created.
    {
        auto scene = make_scene(field.terrain, Mode{});
        scene.setup.first_free_entity_id = std::numeric_limits<sim::EntityId>::max() - 4;
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        must(session.submit({{72, 1, 100}, {}, ReinforcePayload{company_type, {whole(550), whole(300), {}}}}));
        bool rejected = false, warned = false, unloaded = false;
        std::uint64_t rejected_tick = 0;
        std::size_t pool_while_flying = 99;
        for (std::uint64_t tick = 0; tick < 260; ++tick) {
            const auto stepped = take(session.step(serial));
            if (tick == 150) pool_while_flying = session.ledgers()[0].pool.size();
            for (const auto& diagnostic : stepped.diagnostics) warned = warned || diagnostic.severity == core::Severity::warning;
            for (const auto& event : stepped.snapshot->events()) {
                unloaded = unloaded || event.kind == EventKind::reinforcement_unloaded;
                if (event.kind == EventKind::order_rejected && event.tick >= 200 && event.player == 1
                    && event.reason == RejectReason::invalid_position) { rejected = true; rejected_tick = event.tick; }
            }
        }
        expect(pool_while_flying == 0 && session.ledgers()[0].pool.size() == 1 && rejected && warned && !unloaded
                && session.land_landings().empty(),
            "LR-REFUND: a landing that cannot create its company returns the company to the pool, says why and lands nothing");
        expect(rejected_tick == 72 + 90 + 30 + 20,
            "LR-REFUND: a company whose first group fails is refunded at that hold, not after another one");
    }
    // LR-OUTCOME: a battle decided while a company is on its way down ends the landing; nothing lands into a decided battle.
    {
        Mode fight; fight.fight = true;
        const auto scene = make_scene(field.terrain, fight);
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        must(session.submit({{0, 2, 1}, {8}, BuyPayload{company_type}}));
        must(session.submit({{72, 2, 100}, {}, ReinforcePayload{company_type, {whole(640), whole(300), {}}}}));
        must(session.submit({{100, 1, 101}, {1}, MovePayload{{whole(560), whole(290), {}}}}));
        std::uint64_t decided = 0;
        bool landed = false, flying = false;
        for (std::uint64_t tick = 0; tick < 330; ++tick) {
            const auto stepped = take(session.step(serial));
            if (!session.land_landings().empty()) flying = true;
            if (session.outcome() && decided == 0) decided = session.completed_tick();
            for (const auto& event : stepped.snapshot->events()) landed = landed || event.kind == EventKind::reinforcement_unloaded;
        }
        expect(flying && decided != 0 && decided < 232 && !landed && session.land_landings().empty(),
            "LR-OUTCOME: a company still in flight when the battle is decided never lands and its record ends");
    }
    // LR-OUTCOME: endbattle between two drops hands off the first squad even when its owner loses.
    {
        auto scene = make_two_group_scene(field.terrain, true);
        scene.setup.debug_permitted = true;
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        must(session.submit({{0, 1, 2}, {4}, BuyPayload{company_type}}));
        must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
        while (session.completed_tick() < 72) take(session.step(serial));
        // The opposite ordering commits the earlier call. No group has deployed, so the transport simply ends.
        auto early = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
            checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), serial));
        must(early.session.submit({{72, 1, 104}, {}, BattleCheatPayload{BattleCheatKind::end_battle, 1, 0},
            {}, CommandOrigin::ordinary, true}));
        const auto called = take(early.session.step(serial));
        const auto orders = called.snapshot->events();
        expect(std::find(orders.begin(), orders.end(), Event{72, EventKind::order_accepted, 1, 103,
                sim::invalid_entity_id, OrderKind::reinforce}) != orders.end()
                && early.session.outcome() && early.session.outcome()->winner == 1 && early.session.land_landings().empty()
                && early.session.units().size() == session.units().size() && early.session.ledgers()[0].pool.size() == 1,
            "a call before endbattle consumes one company without a refund or deployment");
        while (session.completed_tick() < 222) take(session.step(serial));
        const auto pending = session.land_landings();
        if (pending.size() != 1 || pending.front().deployed.size() != 3 || session.ledgers()[0].pool.size() != 1)
            throw std::runtime_error("endbattle fixture needs one deployed squad and another company in the pool");
        const auto& deployed = pending.front().deployed;
        expect(pending_locked(session, deployed), "the first group still awaits handoff");
        const auto before = session.units().size();
        PlayerCommand decide{{222, 1, 104}, {}, BattleCheatPayload{BattleCheatKind::end_battle, neutral_player, 0},
            {}, CommandOrigin::ordinary, true};
        expect(!session.submit(decide), "a non-commandable neutral cannot win through endbattle");
        decide.payload = BattleCheatPayload{BattleCheatKind::end_battle, 2, 0};
        must(session.submit(decide));
        must(session.submit({{222, 1, 105}, {}, ReinforcePayload{company_type, {whole(400), whole(300), {}}}}));
        const auto waiting = checkpoint_bytes(session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(waiting, checkpoint::tactical_identities(scene.setup.content_identity),
            factory(scene.content), serial));
        const auto step = take(session.step(serial));
        const auto events = step.snapshot->events();
        expect(std::count_if(events.begin(), events.end(), [&](const Event& e) {
            return e.kind == EventKind::reinforcement_unloaded && e.player == 1 && e.sequence == pending.front().sequence;
        }) == 1 && session.land_landings().empty() && session.units().size() == before,
            "endbattle hands off exactly the deployed squad and clears the pending landing");
        expect(std::find(events.begin(), events.end(), Event{222, EventKind::order_rejected, 1, 105,
                sim::invalid_entity_id, OrderKind::reinforce, RejectReason::battle_decided}) != events.end()
                && session.ledgers()[0].pool.size() == 1,
            "a later same-tick reinforcement leaves its company in the pool");
        check_handoff(session, deployed);
        const auto saved = checkpoint_bytes(session);
        take(resumed.session.step(serial));
        expect(checkpoint_bytes(resumed.session) == saved, "restoring a queued decision mid-unload gives the same handoff");
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(scene.setup.content_identity),
            factory(scene.content), serial));
        expect(loaded.session.outcome() && loaded.session.outcome()->winner == 2 && checkpoint_bytes(loaded.session) == saved,
            "the losing side's partial deployment and the winner restore together");
        check_handoff(loaded.session, deployed);
        must(loaded.session.submit({{223, 1, 106}, {}, ReinforcePayload{company_type, {whole(400), whole(300), {}}}}));
        const auto retry = take(loaded.session.step(serial));
        const auto later = retry.snapshot->events();
        expect(std::find(later.begin(), later.end(), Event{223, EventKind::order_rejected, 1, 106,
                sim::invalid_entity_id, OrderKind::reinforce, RejectReason::battle_decided}) != later.end()
                && loaded.session.ledgers()[0].pool_tokens == session.ledgers()[0].pool_tokens
                && loaded.session.land_landings().empty() && loaded.session.outcome() == session.outcome(),
            "a call after terminal restore cannot consume a pool token or start another landing");
    }
    // #6219 review 2: a group that cannot be deployed never advances the cursor. With nothing deployed the company is refunded at
    // that hold (above); with a first group out the unload ends there: the survivors are finalized (LR5-17), nothing is refunded,
    // and the second group is not created. The identity space runs out between the two groups for some first-free ids; the scan
    // finds them without naming how many ids one group needs.
    {
        std::size_t partial_runs = 0, refunded_runs = 0, complete_runs = 0;
        for (std::uint64_t spare = 4; spare <= 24; ++spare) {
            const bool takeoff = spare % 2 == 0;
            auto scene = make_two_group_scene(field.terrain, takeoff);
            scene.setup.first_free_entity_id = std::numeric_limits<sim::EntityId>::max() - spare;
            auto session = take(TacticalSession::create(scene.setup, scene.content));
            must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
            must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
            std::uint64_t unloaded_tick = 0, rejected_tick = 0;
            sim::EntityId landed = 0;
            std::size_t members_before = 0, completions = 0, rejections = 0;
            std::vector<sim::EntityId> first_group;
            for (const auto& state : session.units()) if (state.owner == 1 && state.type_id == member_type) ++members_before;
            for (std::uint64_t tick = 0; tick < 300; ++tick) {
                const auto stepped = take(session.step(serial));
                if (tick == 212) {
                    const auto records = session.land_landings();
                    if (!records.empty()) first_group = records.front().deployed;
                }
                for (const auto& event : stepped.snapshot->events()) {
                    if (event.kind == EventKind::reinforcement_unloaded) {
                        ++completions;
                        unloaded_tick = event.tick;
                        landed = event.unit;
                        if (tick == 232) {
                            const auto records = session.land_landings();
                            expect(takeoff ? records.size() == 1 && records.front().phase == 3 && records.front().groups_done == 1
                                    && records.front().deployed.empty() : records.empty(),
                                "LR5-17: failed group two never advances the cursor or delays a clipless departure");
                            check_handoff(session, first_group);
                        }
                    }
                    if (event.kind == EventKind::order_rejected && event.player == 1 && event.tick >= 200) {
                        ++rejections;
                        rejected_tick = event.tick;
                    }
                }
                if (tick == 242 && unloaded_tick == 232 && takeoff) {
                    const auto saved = checkpoint_bytes(session);
                    auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(scene.setup.content_identity),
                        factory(scene.content), serial));
                    expect(checkpoint_bytes(loaded.session) == saved, "LR5-17: failed group departure restores byte for byte");
                    session = std::move(loaded.session);
                }
            }
            expect(session.land_landings().empty() && completions + rejections == 1,
                "every landing ends with exactly one completion or refund");
            if (rejected_tick != 0) {
                ++refunded_runs;
                expect(rejected_tick == 212 && session.ledgers()[0].pool.size() == 1, "LR-REFUND: nothing deployed refunds at the failing hold");
            }
            if (unloaded_tick == 252) ++complete_runs; // enough identities: both groups landed (control)
            else if (unloaded_tick != 0) {
                ++partial_runs;
                const auto unit = session.unit_state(landed);
                std::size_t members = 0;
                for (const auto& state : session.units()) if (state.owner == 1 && state.type_id == member_type) ++members;
                expect(unloaded_tick == 232 && session.ledgers()[0].pool.empty() && unit && members == members_before + 2,
                    "LR5-17: a failed second group finalizes the first group at that hold, refunds nothing and creates no second group");
            }
        }
        expect(partial_runs > 0 && refunded_runs > 0 && complete_runs > 0,
            "the identity scan reaches the partial, the refund and the complete branch of a company");
    }
    // LR5-19: the saved deployment timer must agree with the phase and cursor. Exercise expiry exactly
    // (the next tick will deploy) and a zero hold (one group on each tick starting at phase entry).
    for (const auto hold : {0U, 20U}) {
        auto scene = make_two_group_scene(field.terrain, false);
        scene.content.land.reinforcement.unload_frames = hold;
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
        const auto identities = checkpoint::tactical_identities(scene.setup.content_identity);
        const std::uint64_t first_drop = 72 + 90 + 30 + hold;
        const auto second_drop = first_drop + (hold == 0 ? 1U : hold);
        for (std::uint64_t tick = 0; tick <= second_drop; ++tick) {
            take(session.step(serial));
            if (tick != 80 && tick != first_drop && tick + 1 != second_drop && tick != second_drop) continue;
            const auto saved = checkpoint_bytes(session);
            auto loaded = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), serial));
            expect(checkpoint_bytes(loaded.session) == saved, "LR5-19: a valid landing timer round trips at the hold boundary");
            auto& records = checkpoint_detail::Access::state_for_testing(loaded.session).land->landings;
            if (records.size() != 1) throw std::runtime_error("LR5-19: expected one timed landing");
            auto& row = records.front();
            if (tick == 80) {
                ++row.phase_frame;
                expect(!session.load_land_checkpoint_state(take(loaded.session.save_land_checkpoint_state())),
                    "LR5-19: waiting cannot shift the retained creation frame");
                --row.phase_frame;
            } else {
                expect(row.next_group == (tick == second_drop ? 2U : 1U), "LR5-19: the timer restores at the deployed group");
                if (tick == first_drop) {
                    row.next_group = 2;
                    expect(!session.load_land_checkpoint_state(take(loaded.session.save_land_checkpoint_state())),
                        "LR5-19: a cursor inside the plan cannot skip a hold");
                    row.next_group = 1;
                }
            }
            ++row.hold_until;
            expect(!session.load_land_checkpoint_state(take(loaded.session.save_land_checkpoint_state())),
                "LR5-19: neither waiting nor unloading can restore a shifted deadline");
            expect(checkpoint_bytes(session) == saved, "LR5-19: refusing a timer change preserves the current session");
        }
    }
    decision_between_groups(field.terrain, false);
    decision_between_groups(field.terrain, true);
    decision_between_groups(field.terrain, false, true);
    for (const auto scenario : {RewardCase::delivered, RewardCase::no_room, RewardCase::no_member_id,
             RewardCase::decision, RewardCase::no_survivors})
        reward_during_unload(field.terrain, scenario);
    // Same owner, company and squad shape. Only the earlier delivery has already received its population share.
    {
        Mode wide; wide.cap = 4;
        const auto scene = make_scene(field.terrain, wide);
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        must(session.submit({{0, 1, 2}, {4}, BuyPayload{company_type}}));
        must(session.submit({{72, 1, 100}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
        must(session.submit({{100, 1, 101}, {}, ReinforcePayload{company_type, {whole(480), whole(350), {}}}}));
        for (int tick = 0; tick <= 240; ++tick) take(session.step(serial));
        const auto saved = checkpoint_bytes(session);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(scene.setup.content_identity),
            factory(scene.content), serial));
        auto& state = checkpoint_detail::Access::state_for_testing(loaded.session);
        auto& land = *state.land;
        if (land.landed.size() != 4 || land.landings.size() != 1 || land.landings.front().deployed.size() != 2
            || !state.shares.contains(land.landed[1]) || state.shares.contains(land.landed[3]))
            throw std::runtime_error("LR5-19: expected one finished and one pending squad");
        land.landings.front().deployed = {land.landed[0], land.landed[1]};
        expect(!session.load_land_checkpoint_state(take(loaded.session.save_land_checkpoint_state())),
            "LR5-19: a second landing cannot reclaim a finished squad of the same company");
        expect(checkpoint_bytes(session) == saved, "LR5-19: refusing a finished squad preserves both deliveries");
    }
    // Review 2: a save between two groups and one in the middle of the takeoff clip restore to the straight run. The two groups
    // are created at 212 and 232, the finalize step is at 252 and the 30 frame takeoff clip ends the record after it.
    {
        const auto scene = make_two_group_scene(field.terrain, true);
        struct Trace {
            Bytes state, checkpoint;
            std::vector<std::uint64_t> unloaded;
            bool departing_seen{}, between_seen{};
        };
        const auto trace = [&](const std::vector<std::uint64_t>& saves) {
            auto session = take(TacticalSession::create(scene.setup, scene.content));
            must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
            must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(480), whole(300), {}}}}));
            const auto identities = checkpoint::tactical_identities(scene.setup.content_identity);
            Trace out;
            for (std::uint64_t tick = 0; tick < 330; ++tick) {
                const auto stepped = take(session.step(serial));
                for (const auto& event : stepped.snapshot->events())
                    if (event.kind == EventKind::reinforcement_unloaded) out.unloaded.push_back(event.tick);
                const auto completed = tick + 1;
                if (std::find(saves.begin(), saves.end(), completed) != saves.end()) {
                    const auto saved = checkpoint_bytes(session);
                    auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), serial));
                    expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved,
                        "a land checkpoint between two groups and inside the takeoff restores byte for byte");
                    const auto now = session.land_landings(), later = resumed.session.land_landings();
                    expect(now.size() == later.size() && (now.empty() || (now.front().deployed == later.front().deployed
                            && now.front().groups_done == later.front().groups_done && now.front().hold_until == later.front().hold_until
                            && now.front().phase == later.front().phase && now.front().phase_frame == later.front().phase_frame)),
                        "the restored landing keeps its pending ids, group cursor, timing and phase");
                    if (!now.empty()) {
                        out.between_seen = out.between_seen || (completed == 222 && now.front().groups_done == 1
                            && now.front().deployed.size() == 3 && now.front().hold_until == 232);
                        out.departing_seen = out.departing_seen || (completed == 262 && now.front().phase == 3
                            && now.front().phase_frame == 252 && now.front().phase_length == 30
                            && now.front().groups_done == 2 && now.front().deployed.empty());
                        expect(pending_locked(resumed.session, now.front().deployed),
                            "restored deployed objects stay locked until the finalize step");
                    }
                    session = std::move(resumed.session);
                }
            }
            const auto& state = checkpoint_detail::Access::state_for_testing(session);
            expect(state.land->landed.size() == 6 && session.land_landings().empty(), "both squads and four members finish takeoff");
            check_handoff(session, state.land->landed);
            out.state = session.canonical_state_bytes();
            out.checkpoint = checkpoint_bytes(session);
            return out;
        };
        const auto straight = trace({});
        const auto restored = trace({222, 262});
        expect(restored.between_seen && restored.departing_seen,
            "the saves land between the groups (one deployed, cursor 1) and in the middle of the departing clip");
        expect(straight.unloaded == std::vector<std::uint64_t>{252} && straight.unloaded == restored.unloaded && straight.state == restored.state
                && straight.checkpoint == restored.checkpoint,
            "a save between two groups and one mid-departure continue to the straight run's events, population and final state");
    }
    // Replay, 1/2/4/8 workers and reverse partitions all end in one state, with saves before, inside and after the landing.
    const auto baseline = run(mp, mp_script, 300, serial, false);
    const auto saved_run = run(mp, mp_script, 300, serial, true);
    expect(saved_run.state == baseline.state && saved_run.checkpoint == baseline.checkpoint && saved_run.restored_mid_landing,
        "save/restore before, in the middle of and after a landing ends in the state of the straight run");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        const auto parallel = run(mp, mp_script, 300, threads, workers == 4U);
        expect(parallel.state == baseline.state && parallel.checkpoint == baseline.checkpoint,
            "a land reinforcement battle ends in one state at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(run(mp, mp_script, 300, reverse, false).state == baseline.state,
            "a land reinforcement battle ends in one state with reversed partitions");
    }
    {
        auto session = take(TacticalSession::create(mp.setup, mp.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        must(session.submit({{72, 1, 103}, {}, ReinforcePayload{company_type, {whole(550), whole(300), {}}}}));
        for (int i = 0; i < 300; ++i) take(session.step(serial));
        auto replay = take(parse_replay(take(write_replay(session.record()))));
        auto playback = take(TacticalSession::from_replay(replay, mp.content));
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(playback.step(serial));
        expect(playback.canonical_state_bytes() == session.canonical_state_bytes(), "a land reinforcement replays to the same state");
    }
    // A battle without points or rules behaves as before: nothing is recorded, nothing refused beyond the pool.
    {
        auto plain = make_scene(field.terrain, Mode{});
        plain.content.land.reinforcement = {};
        auto session = take(TacticalSession::create(plain.setup, plain.content));
        must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
        must(session.submit({{40, 1, 100}, {}, ReinforcePayload{company_type, {whole(550), whole(300), {}}}}));
        bool refused = false;
        for (int i = 0; i < 60; ++i) {
            const auto stepped = take(session.step(serial));
            for (const auto& event : stepped.snapshot->events())
                refused = refused || (event.kind == EventKind::order_rejected && event.sequence == 100
                    && event.reason == RejectReason::cannot_produce);
        }
        expect(refused && session.land_landings().empty(), "a land battle without reinforcement rules refuses the command by reason and lands nothing");
    }
}

// WLAI-21..23 (#3209): the landing position an AI reinforcement search offers in a land battle. The search is the ordinary
// reinforcement search request; its result carries the chosen position, and the ordered command lands the company there.
struct Offer {
    bool found{}, valid{}, landed{};
    sim::math::Vec3 position{};
    std::uint32_t candidates{};
    Bytes state, checkpoint;
};

Offer offer(const Scene& scene, const std::uint64_t tick, const sim::math::Vec3& target, const sim::PartitionExecutor& executor,
    const bool restore = false) {
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    must(session.submit_reinforcement_search({{tick, 1, 300}, {}, ReinforcePayload{company_type, target}}, {7, 0}));
    Offer out;
    const auto identities = checkpoint::tactical_identities(scene.setup.content_identity);
    for (std::uint64_t step = 0; step < tick + 4; ++step) {
        take(session.step(executor));
        if (restore && step + 1 == tick) { // the request is saved queued, before the tick that resolves it
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(scene.content), executor));
            expect(checkpoint_bytes(resumed.session) == saved, "WLAI-23: a checkpoint taken mid-search (request queued, no result yet) restores byte for byte");
            session = std::move(resumed.session);
        }
    }
    if (const auto result = session.reinforcement_search_result(1, 7)) {
        out.found = true; out.valid = result->valid; out.position = result->position; out.candidates = result->candidates;
    }
    out.landed = !session.land_landings().empty();
    if (out.landed) out.valid = out.valid && session.land_landings().front().position.x == out.position.x
        && session.land_landings().front().position.y == out.position.y;
    out.state = session.canonical_state_bytes();
    out.checkpoint = checkpoint_bytes(session);
    return out;
}

// The recorded run of a search replays to the live state: a search with a position is an ordinary recorded reinforcement at the
// chosen position; a search without one is no command, so the replay holds neither it nor a landing.
bool replays_alike(const Scene& scene, const std::uint64_t tick, const sim::math::Vec3& target, const bool expect_landing) {
    const sim::InlineExecutor serial;
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
    must(session.submit_reinforcement_search({{tick, 1, 300}, {}, ReinforcePayload{company_type, target}}, {7, 0}));
    for (std::uint64_t step = 0; step < tick + 4; ++step) take(session.step(serial));
    auto replay = take(parse_replay(take(write_replay(session.record()))));
    auto playback = take(TacticalSession::from_replay(replay, scene.content));
    for (std::uint64_t step = 0; step < replay.final_tick_count; ++step) take(playback.step(serial));
    return playback.canonical_state_bytes() == session.canonical_state_bytes()
        && session.land_landings().empty() != expect_landing && playback.land_landings().empty() != expect_landing;
}

void landing_search() {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    const sim::InlineExecutor serial;
    const sim::math::Vec3 far_corner{whole(900), whole(700), {}};
    // WLAI-21: with no allied point there is no candidate, so no landing and no position (never a landing at the target).
    {
        const auto result = offer(make_scene(field.terrain, Mode{}), 40, far_corner, serial);
        expect(result.found && !result.valid && !result.landed, "WLAI-21: with no allied reinforcement point nothing lands");
    }
    // WLAI-22/23: the captured point (300, 300) has enabling radius 250; the ring is at half of it, first position on +X.
    const auto single = make_scene(field.terrain, Mode{});
    {
        const auto result = offer(single, 72, far_corner, serial);
        expect(result.found && result.valid && result.landed && near(result.position, 425, 300) && result.candidates == 1,
            "WLAI-23: the first ring position is half the enabling radius from the point on the positive X direction");
    }
    // WLAI-22: two allied points rank by distance to the requested location (XY), the nearer one is tried first.
    auto both = make_scene(field.terrain, Mode{});
    both.setup.units.erase(both.setup.units.begin() + 1); // player 2's squad no longer contests the second point
    {
        const auto toward_second = offer(both, 72, far_corner, serial);
        expect(toward_second.valid && near(toward_second.position, 825, 300),
            "WLAI-22: the allied point nearer the target is tried first");
        const auto toward_first = offer(both, 72, {whole(100), whole(300), {}}, serial);
        expect(toward_first.valid && near(toward_first.position, 425, 300),
            "WLAI-22: the ranking follows the requested location");
    }
    // WLAI-23: the first ring position (+X) and the 45 degree one lie inside an enemy prevention radius and are refused; the third
    // (90 degrees) is the first admitted one and is offered: three admissions in all.
    {
        auto blocked = make_scene(field.terrain, Mode{});
        UnitState source; source.entity_id = 10; source.type_id = shield_type; source.owner = 2;
        source.position = {whole(425), whole(300), {}};
        blocked.setup.units.push_back(source);
        const auto result = offer(blocked, 72, far_corner, serial);
        expect(result.valid && result.landed && near(result.position, 300, 425) && result.candidates == 3,
            "WLAI-23: two refused ring positions are skipped and the third is offered (three admissions)");
    }
    // WLAI-22: equal distances keep every candidate; they are tried by ascending entity id (project choice), not by position.
    {
        const sim::math::Vec3 midway{whole(500), whole(700), {}}; // 200 east and 200 west of the two points, 400 south of both
        const auto ordered = offer(both, 72, midway, serial);
        expect(ordered.valid && near(ordered.position, 425, 300),
            "WLAI-22: two points at equal distance: the lower entity id (the western point) is tried first");
        auto swapped = both;
        for (auto& unit : swapped.setup.units) {
            if (unit.entity_id == 5) unit.position.x = whole(700);
            if (unit.entity_id == 6) unit.position.x = whole(300);
        }
        const auto reversed = offer(swapped, 72, midway, serial);
        expect(reversed.valid && near(reversed.position, 825, 300),
            "WLAI-22: with the ids swapped between the two points the lower id (now the eastern point) is tried first");
    }
    // WLAI-21/LC-43: searches are resolved against the state the landing is admitted in, in command order: a second search
    // of the same tick sees the first company already counted against the cap, and (cap permitting) the same ring position, as an
    // in-flight company occupies no ground until it unloads. Neither case ends in a refused landing.
    {
        const auto count_pair = [&](const Mode& mode) {
            auto scene = make_scene(field.terrain, mode);
            auto session = take(TacticalSession::create(scene.setup, scene.content));
            must(session.submit({{0, 1, 1}, {4}, BuyPayload{company_type}}));
            must(session.submit({{1, 1, 2}, {4}, BuyPayload{company_type}}));
            const sim::math::Vec3 target{whole(900), whole(700), {}};
            must(session.submit_reinforcement_search({{72, 1, 300}, {}, ReinforcePayload{company_type, target}}, {7, 0}));
            must(session.submit_reinforcement_search({{72, 1, 301}, {}, ReinforcePayload{company_type, target}}, {8, 0}));
            bool rejected = false;
            for (std::uint64_t step = 0; step < 76; ++step) {
                const auto stepped = take(session.step(serial));
                for (const auto& event : stepped.snapshot->events())
                    if (event.kind == EventKind::order_rejected && event.player == 1 && event.sequence >= 300) rejected = true;
            }
            struct Pair { bool first{}, second{}, same{}, rejected{}; std::size_t landings{}; };
            Pair out; out.rejected = rejected; out.landings = session.land_landings().size();
            const auto one = session.reinforcement_search_result(1, 7), two = session.reinforcement_search_result(1, 8);
            if (one && two) {
                out.first = one->valid; out.second = two->valid;
                out.same = one->position.x == two->position.x && one->position.y == two->position.y;
            }
            return out;
        };
        Mode roomy; roomy.cap = 4;
        const auto both_fit = count_pair(roomy);
        expect(both_fit.first && both_fit.second && both_fit.same && both_fit.landings == 2 && !both_fit.rejected,
            "WLAI-21: two same-tick searches within the cap are both offered the same ring position and both land");
        const auto cap_full = count_pair(Mode{});
        expect(cap_full.first && !cap_full.second && cap_full.landings == 1 && !cap_full.rejected,
            "WLAI-21: the second same-tick search sees the first company in the cap and is offered nothing, so no landing is refused");
    }
    // LC-44: without Use_Reinforcement_Points no point is needed, the target itself is the candidate (project choice).
    {
        Mode open; open.use_points = false;
        const auto result = offer(make_scene(field.terrain, open), 72, far_corner, serial);
        expect(result.valid && near(result.position, 900, 700), "the open-ground rule offers the target itself");
    }
    // Replay: the recorded command is the resolved one (landing at the offered position) or, with no position, absent.
    expect(replays_alike(single, 72, far_corner, true), "WLAI-23: a search with a position replays to the live state and its landing");
    expect(replays_alike(make_scene(field.terrain, Mode{}), 40, far_corner, false),
        "WLAI-21: a search without a position leaves no command in the replay, which replays to the live state with no landing");
    // Determinism: 1/2/4/8 workers, reversed partitions and a checkpoint after the search end in one state.
    const auto baseline = offer(both, 72, far_corner, serial);
    expect(offer(both, 72, far_corner, serial, true).state == baseline.state, "WLAI-23: a search restored mid-way ends in the straight run's state (result, position and landing alike)");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        const auto parallel = offer(both, 72, far_corner, threads);
        expect(parallel.state == baseline.state && parallel.checkpoint == baseline.checkpoint
            && parallel.position.x == baseline.position.x && parallel.position.y == baseline.position.y,
            "WLAI-23: the landing search gives one result at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(offer(both, 72, far_corner, reverse).state == baseline.state, "WLAI-23: the landing search gives one result with reversed partitions");
    }
}
}

int main() {
    try {
        contracts();
        console_company_contracts();
        console_hostile_prevention();
        landing_search();
        return checks.finish();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
