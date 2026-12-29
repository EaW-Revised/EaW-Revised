// #561: the Y-wing squadron's ION_CANNON_SHOT (docs/behaviour/space-abilities.md AB-60 to AB-69):
// a targeted team ability whose craft each fire one ion bolt at the target, holding every other
// shot meanwhile, then recharge; autofire for a player the engine plays; the targeted command's
// replay round trip; identical hashes at 1, 2, 4 and 8 workers.

#include "../support/check.hpp"
#include "campaign_shape.hpp"
#include "eawr/sim/tactical/fighters.hpp"
#include "tactical_ai_internal.hpp"
#include "tactical_ai_world.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace tactical = eawr::sim::tactical;
namespace math = eawr::sim::math;
using math::Fixed;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAIL: ");
}

constexpr std::int64_t one = std::int64_t{1} << 24;
constexpr tactical::PlayerId rebel = 1;
constexpr tactical::PlayerId empire = 2;
constexpr tactical::TypeId squadron_type = 100; // the Y-wing squadron (its team container)
constexpr tactical::TypeId craft_type = 101;    // a Y-wing
constexpr tactical::TypeId frigate_type = 102;  // an ion-stunnable, shielded target
constexpr eawr::sim::EntityId container = 10;
constexpr eawr::sim::EntityId craft_a = 11;
constexpr eawr::sim::EntityId craft_b = 12;
constexpr eawr::sim::EntityId frigate = 30;
constexpr eawr::sim::EntityId escort = 31; // a Rebel frigate: not a valid target for the Rebels

[[nodiscard]] Fixed units(const std::int64_t value) { return Fixed::from_raw(value * one); }
[[nodiscard]] math::Vec3 at(const std::int64_t x, const std::int64_t y, const std::int64_t z = 0) {
    return {units(x), units(y), units(z)};
}

[[nodiscard]] tactical::MotionTable motion() {
    tactical::MotionTable table;
    tactical::CraftProfile craft;
    craft.type_id = craft_type;
    craft.max_speed = Fixed::from_raw(one * 3);
    craft.min_speed = Fixed::from_raw(one * 2);
    craft.rate_of_turn = units(6);
    craft.lift = units(6);
    craft.thrust = Fixed::from_raw(one);
    craft.roll_rate = units(3);
    craft.bank_angle = units(70);
    craft.strafe_distance = units(500);
    table.squadrons.craft = {craft};
    table.squadrons.squadrons = {
        {squadron_type, {craft_type, craft_type}, {at(0, 0), at(-10, 10)}, units(1000), units(200), units(300), units(25)}};
    return table;
}

[[nodiscard]] tactical::DurabilityTable durability() {
    tactical::DurabilityTable table;
    table.rules = {Fixed::from_raw(one / 5), Fixed::from_raw(one * 2 / 5), Fixed::from_raw(one / 3)};
    tactical::DamageRules rules;
    rules.shield_recharge_frames = 90;
    rules.depleted_disable_seconds = units(5);
    rules.depleted_regen_cap = Fixed::from_raw(one / 4);
    rules.diminishing = {{units(0), units(1)}, {units(2), units(1)}};
    rules.damage_types = 1;
    rules.armor_types = 1;
    rules.armor_mods = {units(1)};
    rules.energy_recharge_frames = 150;
    rules.energy_to_shield = units(5);
    table.damage = rules;
    tactical::DurabilityProfile craft{craft_type, units(60), units(3), false, {}};
    tactical::DurabilityProfile ship{frigate_type, units(3000), units(1), false, {}};
    ship.max_shields = units(700);
    ship.shield_refresh = units(10);
    ship.ion_stun_effect = true;
    table.profiles = {craft, ship};
    return table;
}

// The craft's laser hardpoint (range 500, one shot a second); under the ion shot it fires a 50-point
// bolt that damages shields only and stuns for 30 frames.
[[nodiscard]] tactical::CombatTable combat() {
    tactical::CombatTable table;
    tactical::CombatProfile craft;
    craft.type_id = craft_type;
    craft.category_bits = 1;
    craft.max_attack_distance = units(500);
    tactical::WeaponProfile laser;
    laser.hardpoint = 0;
    laser.range = units(500);
    laser.cone_width = units(360); // a full cone: the craft fire whichever way they face (W-09)
    laser.cone_height = units(180);
    laser.min_recharge_hundredths = 100;
    laser.max_recharge_hundredths = 100;
    laser.pulse_count = 2;
    laser.pulse_delay_frames = 6;
    laser.opportunity_when_idle = true;
    laser.opportunity_when_targeting = true;
    laser.shot = tactical::ShotProfile{units(5), 0, units(25), units(500), true, true, {}};
    laser.ability_shot = tactical::ShotProfile{units(50), 0, units(25), units(500), true, false, {}};
    laser.ability_shot->ion_stun = tactical::IonStunShot{30, Fixed::from_raw(one / 2), Fixed::from_raw(one / 2), true};
    craft.weapons = {laser};
    craft.collision = tactical::CollisionBox{at(-5, -5, -5), at(5, 5, 5)};
    tactical::CombatProfile ship;
    ship.type_id = frigate_type;
    ship.category_bits = 2;
    ship.collision = tactical::CollisionBox{at(-60, -30, -30), at(60, 30, 30)};
    table.profiles = {craft, ship};
    return table;
}

[[nodiscard]] tactical::AbilityTable abilities(const std::vector<tactical::PlayerId>& humans) {
    tactical::AbilityTable table;
    tactical::AbilityProfile team;
    team.kind = tactical::AbilityKind::ion_cannon_shot;
    team.recharge_frames = 600;
    team.supports_autofire = true;
    team.team = true;
    team.gui_activated_ability_name = "Ion_Handler";
    tactical::AbilityProfile own;
    own.kind = tactical::AbilityKind::ion_cannon_shot;
    tactical::AbilityProfile defend; // the frigate's, for the stun that ends it (IS-04, AB-51); no test's default use
    defend.kind = tactical::AbilityKind::defend;
    defend.expiration_frames = 900;
    defend.recharge_frames = 1800;
    table.profiles = {{squadron_type, {team}, false}, {craft_type, {own}, false}, {frigate_type, {defend}, false}};
    tactical::SpecialAbilityProfile handler;
    handler.name = "Ion_Handler";
    handler.kind = tactical::special_ability_kind("Ion_Cannon_Shot_Attack_Ability");
    handler.style = tactical::SpecialActivationStyle::user_input;
    handler.filter.applicable_categories = ~std::uint64_t{};
    table.profiles.front().special = {handler};
    table.humans = humans;
    return table;
}

[[nodiscard]] std::vector<tactical::SensorProfile> sensors() {
    return {{squadron_type, units(8000)}, {craft_type, units(8000)}, {frigate_type, units(8000)}};
}

[[nodiscard]] tactical::UnitState unit(const eawr::sim::EntityId id, const tactical::TypeId type,
    const tactical::PlayerId owner, const math::Vec3& position) {
    return tactical::UnitState{id, type, owner, position, math::identity_quat(), {}};
}

[[nodiscard]] tactical::TacticalSetup setup() {
    tactical::TacticalSetup value;
    value.seed = 5611;
    value.players = {{rebel, 1, 1, tactical::player_flag_commandable}, {empire, 2, 2, tactical::player_flag_commandable}};
    value.units = {unit(container, squadron_type, rebel, at(-600, 0)), unit(craft_a, craft_type, rebel, at(-600, 0)),
        unit(craft_b, craft_type, rebel, at(-610, 10)), unit(frigate, frigate_type, empire, at(300, 0)),
        unit(escort, frigate_type, rebel, at(-800, 300))};
    value.squadrons = {{container, {craft_a, craft_b}}};
    return value;
}

[[nodiscard]] tactical::PlayerCommand shot(const std::uint64_t tick, const std::uint64_t sequence, const eawr::sim::EntityId unit,
    const eawr::sim::EntityId target, const tactical::AbilityAction action = tactical::AbilityAction::activate) {
    tactical::AbilityPayload payload{tactical::AbilityKind::ion_cannon_shot, action};
    payload.target = target;
    return {{tick, rebel, sequence}, {unit}, payload};
}

std::optional<tactical::CommandPayload> translated_lua_payload(const eawr::sim::EntityId recipient,
    const std::string& method, tactical::TacticalSession& session) {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    auto host = std::make_shared<foc::detail::Host>();
    host->world = &session;
    host->snapshot = session.snapshot();
    host->view = foc::detail::build_view(session, *host->snapshot);
    auth::ModuleManifest manifest;
    expect(manifest.add("ORDER.LUA", "function Check(unit, target) unit." + method + "(target) end\n").has_value(),
        "Lua probe module registers");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    expect(scripts.has_value(), "Lua probe scheduler starts");
    if (!scripts) return std::nullopt;
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    expect(errors.empty(), "Lua probe production bindings register");
    expect(scripts.value().create_instance(1, "ORDER.LUA").has_value(), "Lua probe instance starts");
    auth::ScriptEvent event;
    event.key = {1, auth::first_simulation_producer, 1, 0};
    event.target = 1;
    event.kind = auth::ScriptEvent::Kind::call;
    event.name = "Check";
    auth::Value target = method == "Move_To"
        ? foc::detail::position_value(at(-1600, 1200))
        : auth::Value{auth::Handle{foc::handle_game_object, frigate}};
    event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, recipient}}, target};
    expect(scripts.value().submit_event(std::move(event)).has_value(), "Lua probe event submits");
    const eawr::sim::InlineExecutor executor;
    const auto serviced = scripts.value().service(executor);
    // EX-31: Move_To also stages new_orders for the receiver, an AI engine operation that is no tactical order.
    std::vector<auth::ScriptCommand> orders;
    std::vector<eawr::sim::EntityId> new_orders;
    if (serviced) for (const auto& command : serviced.value().commands) {
        const auto* operation = command.verb == foc::ai::verb_ai && command.arguments.size() == 2
            ? std::get_if<std::string>(&command.arguments[0].data) : nullptr;
        const auto* unit = operation != nullptr && *operation == "new_orders"
            ? std::get_if<auth::Handle>(&command.arguments[1].data) : nullptr;
        if (unit != nullptr && unit->kind == foc::handle_game_object) new_orders.push_back(unit->id);
        else orders.push_back(command);
    }
    expect(new_orders == (method == "Move_To" ? std::vector<eawr::sim::EntityId>{recipient} : std::vector<eawr::sim::EntityId>{}),
        "EX-31: Lua Move_To gives its receiver new orders, Attack_Target does not");
    expect(serviced && orders.size() == 1, "Lua probe produces an order");
    if (!serviced || orders.size() != 1) return std::nullopt;
    const auto order = foc::tactical_ai_detail::translate_order(orders.front());
    expect(order && order.value().units == std::vector<eawr::sim::EntityId>{recipient},
        "Lua probe preserves recipient ID");
    if (!order) return std::nullopt;
    return order.value().payload;
}
struct LuaOrder {
    eawr::sim::EntityId recipient;
    std::string method;
    std::uint64_t tick;
};

struct Run {
    std::vector<std::string> rows;
    std::vector<tactical::CombatEvent> fired;  // the craft's weapon_fired events
    std::vector<tactical::Event> events;       // order events
    std::vector<tactical::Event> signals;      // WAB-34: the ready and finished signals
    std::vector<std::uint64_t> active_ticks;   // ticks the container's ion shot showed on
    std::optional<std::uint64_t> recharging_from;
    std::uint32_t recharge_total{};
    std::uint64_t ready_tick{};
    std::size_t stunned{};                      // ticks the frigate showed stunned
    tactical::AbilityEnd shot_end;              // AB-51: why the container's ion shot last ended
    tactical::AbilityEnd defend_end;            // and the frigate's DEFEND
    std::optional<tactical::DurabilityState> target;
    std::optional<tactical::SquadronState> squadron;
    std::optional<math::Vec3> position;
};

Run run(const std::vector<tactical::PlayerCommand>& commands, const std::vector<tactical::PlayerId>& humans,
    const eawr::sim::PartitionExecutor& executor, const std::uint64_t ticks = 600,
    const tactical::TacticalSetup& initial = setup(), const std::optional<LuaOrder>& lua = std::nullopt) {
    Run result;
    auto created = tactical::TacticalSession::create(initial, sensors(), durability(), motion(), std::nullopt, combat(),
        tactical::VictoryRules{}, abilities(humans));
    expect(static_cast<bool>(created), "the ion shot session builds: " + (created ? std::string{} : created.error().message));
    if (!created) return result;
    auto session = std::move(created).value();
    for (const auto& command : commands) {
        const auto submitted = session.submit(command);
        expect(static_cast<bool>(submitted), "a command submits");
    }
    for (std::uint64_t index = 0; index < ticks; ++index) {
        if (lua && index == lua->tick) {
            const auto payload = translated_lua_payload(lua->recipient, lua->method, session);
            if (payload) expect(session.submit({{lua->tick, rebel, 2}, {lua->recipient}, *payload}).has_value(),
                "production Lua order submits while the team shot is active");
        }
        const auto stepped = session.step(executor);
        if (!stepped) {
            expect(false, "step failed: " + stepped.error().message);
            break;
        }
        const auto& snapshot = *stepped.value().snapshot;
        result.rows.push_back(stepped.value().state_sha256 + ',' + snapshot.sha256());
        for (const auto& event : snapshot.combat_events()) {
            if (event.kind == tactical::CombatEventKind::weapon_fired && (event.shooter == craft_a || event.shooter == craft_b)) {
                result.fired.push_back(event);
            }
        }
        for (const auto& event : snapshot.events()) {
            if (event.kind == tactical::EventKind::order_accepted || event.kind == tactical::EventKind::order_rejected) {
                result.events.push_back(event);
            }
            if (event.kind == tactical::EventKind::ability_ready || event.kind == tactical::EventKind::ability_finished) {
                result.signals.push_back(event);
            }
        }
        for (const auto& instance : snapshot.instances()) {
            if (instance.entity_id == frigate && instance.ion_stun_frames != 0) ++result.stunned;
            if (instance.entity_id == frigate && !instance.abilities.empty()) result.defend_end = instance.abilities.front().ended;
            if (instance.entity_id != container) continue;
            for (const auto& status : instance.abilities) {
                if (status.kind != tactical::AbilityKind::ion_cannon_shot) continue;
                result.shot_end = status.ended;
                if (status.active) result.active_ticks.push_back(stepped.value().completed_tick);
                if (!status.active && status.remaining_frames > 0 && !result.recharging_from) {
                    result.recharging_from = stepped.value().completed_tick;
                    result.recharge_total = status.total_frames;
                }
            }
        }
    }
    result.target = session.durability_state(frigate);
    if (const auto state = session.ability_state(container)) result.ready_tick = state->slots.front().ready_tick;
    result.squadron = session.squadron_state(container);
    for (const auto& state : session.units()) {
        if (state.entity_id == container) result.position = state.position;
    }
    return result;
}

[[nodiscard]] std::size_t bolts(const Run& value) {
    return static_cast<std::size_t>(std::count_if(value.fired.begin(), value.fired.end(),
        [](const tactical::CombatEvent& event) { return (event.outcome & tactical::fired_ability_shot) != 0U; }));
}

// AB-61 to AB-67: the player aims the ion shot at the frigate.
void test_player_shot() {
    const eawr::sim::InlineExecutor inline_executor;
    const auto value = run({shot(1, 1, container, frigate)}, {rebel}, inline_executor);
    expect(!value.events.empty() && value.events.front().kind == tactical::EventKind::order_accepted,
        "AB-62: the ion shot at an enemy frigate is accepted");
    expect(bolts(value) == 2, "AB-66, AB-67: each of the two Y-wings fires one ion bolt (" + std::to_string(bolts(value)) + ")");
    // AB-66: while the shot is on, the craft fire nothing else.
    const auto first_bolt = std::find_if(value.fired.begin(), value.fired.end(),
        [](const tactical::CombatEvent& event) { return (event.outcome & tactical::fired_ability_shot) != 0U; });
    bool held = true;
    if (first_bolt != value.fired.end() && !value.active_ticks.empty()) {
        for (const auto& event : value.fired) {
            const bool during = event.tick >= 1 && event.tick < value.active_ticks.back();
            held = held && (!during || (event.outcome & tactical::fired_ability_shot) != 0U);
        }
    }
    expect(held, "AB-66: no laser shot while the ion shot is on");
    for (const auto& event : value.fired) {
        if ((event.outcome & tactical::fired_ability_shot) != 0U) {
            expect(event.target == frigate, "AB-66: an ion bolt flies at the target");
        }
    }
    expect(value.stunned > 0, "IS-01: the bolts stun the frigate (" + std::to_string(value.stunned) + " ticks)");
    expect(value.target && value.target->shields < units(700) && value.target->hull.raw() == 3000 * one,
        "the bolts take shield and leave the hull");
    expect(value.recharging_from && value.recharge_total == 600,
        "AB-65: after both bolts the container recharges for 600 frames");
    expect(value.shot_end.cause == tactical::AbilityEndCause::spent, "AB-51: a shot every craft fired ended because it is spent");
    expect(value.defend_end.cause == tactical::AbilityEndCause::none, "AB-51: an ability that was never on has no end");
    expect(value.signals.size() == 1 && value.signals.front().kind == tactical::EventKind::ability_finished
        && value.signals.front().unit == container && !value.active_ticks.empty()
        && value.signals.front().tick == value.active_ticks.back(),
        "WAB-34: the end of the shot signals finished once, for the team container");
    const auto recharged = run({shot(1, 1, container, frigate)}, {rebel}, inline_executor, value.ready_tick + 1);
    expect(recharged.signals.size() >= 2 && recharged.signals[1].kind == tactical::EventKind::ability_ready
        && recharged.signals[1].unit == container && recharged.signals[1].tick == value.ready_tick,
        "WAB-34: the container signals ready when the shot's recharge ends");
}

// AB-51: a bolt's stun is the reason the target's DEFEND ends.
void test_stun_end_cause() {
    const eawr::sim::InlineExecutor inline_executor;
    const tactical::PlayerCommand defend{{1, empire, 1}, {frigate},
        tactical::AbilityPayload{tactical::AbilityKind::defend, tactical::AbilityAction::activate}};
    const auto value = run({shot(1, 1, container, frigate), defend}, {rebel, empire}, inline_executor);
    expect(value.stunned > 0 && value.target && value.target->shields.raw() > 0, "the bolts stun the frigate and its shield holds");
    expect(value.defend_end.cause == tactical::AbilityEndCause::stunned && value.defend_end.tick < 901,
        "AB-51: DEFEND ended by the stun: " + std::string(tactical::to_string(value.defend_end.cause)));
}

// AB-62: rejections.
void test_rejections() {
    const eawr::sim::InlineExecutor inline_executor;
    const auto reason_of = [&](const tactical::PlayerCommand& command) {
        const auto value = run({command}, {rebel}, inline_executor, 3);
        return value.events.empty() ? tactical::RejectReason::none : value.events.front().reason;
    };
    expect(reason_of(shot(1, 1, container, escort)) == tactical::RejectReason::target_not_hostile,
        "AB-62: an own-team target is refused");
    expect(reason_of(shot(1, 1, container, 999)) == tactical::RejectReason::target_not_live, "AB-62: a dead target is refused");
    expect(reason_of(shot(1, 1, craft_a, frigate)) == tactical::RejectReason::ability_unavailable,
        "AB-60: a craft cannot switch the team ability on itself");
    // TL-22: a frigate flying a script departure is no ion shot target.
    const auto departing = run({{{0, empire, 0}, {frigate}, tactical::ScriptDespawnPayload{true, true}}, shot(1, 1, container, frigate)},
        {rebel}, inline_executor, 3);
    expect(std::any_of(departing.events.begin(), departing.events.end(), [](const tactical::Event& event) {
        return event.unit == container && event.kind == tactical::EventKind::order_rejected
            && event.reason == tactical::RejectReason::target_not_hostile;
    }), "TL-22: an ion shot at a departing frigate is refused");
    // A second shot while the first is on, and one while it recharges.
    const auto twice = run({shot(1, 1, container, frigate), shot(2, 2, container, frigate)}, {rebel}, inline_executor, 4);
    expect(twice.events.size() >= 2 && twice.events[1].reason == tactical::RejectReason::ability_unavailable,
        "AB-62: an ion shot that is on refuses another");
    const auto cancelled = run({shot(1, 1, container, frigate),
                                   shot(2, 2, container, eawr::sim::invalid_entity_id, tactical::AbilityAction::deactivate),
                                   shot(3, 3, container, frigate)},
        {rebel}, inline_executor, 5);
    expect(cancelled.events.size() >= 3 && cancelled.events[2].reason == tactical::RejectReason::none,
        "AB-65: cancelled before any craft fired, the shot costs no recharge");
}

// WAB-40: accepted orders, including those submitted by Lua, end the team shot.
void test_new_orders() {
    const eawr::sim::InlineExecutor inline_executor;
    auto initial = setup();
    initial.units[3].position = at(1400, 0); // 2000 units from the squadron
    constexpr eawr::sim::EntityId other_target = 40;
    initial.units.push_back(unit(other_target, frigate_type, empire, at(1400, 500)));
    const math::Vec3 destination = at(-1600, 1200);
    const std::vector<tactical::CommandPayload> orders{
        tactical::MovePayload{destination}, tactical::AttackPayload{frigate}, tactical::AttackPayload{other_target},
        tactical::GuardPayload{{}, escort}, tactical::GuardPayload{destination}};
    for (const auto& payload : orders) {
        const std::vector<tactical::PlayerCommand> commands{
            shot(1, 1, container, frigate), {{100, rebel, 2}, {container}, payload}};
        const auto value = run(commands, {rebel}, inline_executor, 101, initial);
        // Command tick 100 publishes completed snapshot 101; snapshot 100 is the last on.
        expect(value.active_ticks.size() == 99 && value.active_ticks.back() == 100,
            "WAB-40: a new order ends the shot at tick 100");
        expect(value.shot_end.cause == tactical::AbilityEndCause::new_order && value.shot_end.tick == 100,
            "AB-51: the new order is the recorded reason");
        expect(!value.recharging_from && bolts(value) == 0,
            "AB-65: cancellation before a craft fires costs no recharge");
        expect(value.signals.size() == 1 && value.signals.front().kind == tactical::EventKind::ability_finished
            && value.signals.front().unit == container && value.signals.front().tick == 100,
            "WAB-34: an ion shot that a new order ends signals finished");
        if (const auto* attack = std::get_if<tactical::AttackPayload>(&payload)) {
            expect(value.squadron && value.squadron->target == attack->target,
                "WAB-40: the requested attack target survives, including the original target");
        }
        if (const auto* guard = std::get_if<tactical::GuardPayload>(&payload)) {
            expect(value.squadron && value.squadron->escorted == guard->target,
                "WAB-40: the squadron follows the requested escort order");
        }
        if (std::holds_alternative<tactical::MovePayload>(payload)) {
            expect(value.squadron && value.squadron->mode == tactical::SquadronMode::move
                && value.squadron->anchor == destination,
                "WAB-40: move destination survives the ion lock");
            const auto flown = run(commands, {rebel}, inline_executor, 170, initial);
            expect(flown.position && value.position && flown.position->y > value.position->y,
                "WAB-40: the squadron flies towards the player's move");
        }
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            expect(run(commands, {rebel}, executor, 101, initial).rows == value.rows,
                "new order cancellation hashes match with " + std::to_string(workers) + " worker(s)");
        }
    }
    // Keep one craft out of range: cancel after the first bolt, while the other is due.
    initial = setup();
    initial.units[2].position = at(-5000, 10);
    const auto probing = run({shot(1, 1, container, frigate)}, {rebel}, inline_executor, 300, initial);
    const auto first = std::find_if(probing.fired.begin(), probing.fired.end(),
        [](const auto& event) { return (event.outcome & tactical::fired_ability_shot) != 0U; });
    expect(first != probing.fired.end(), "AB-65: one craft fires before cancellation");
    if (first != probing.fired.end()) {
        const auto cancel_tick = first->tick + 1;
        const std::vector<tactical::PlayerCommand> commands{shot(1, 1, container, frigate),
            {{cancel_tick, rebel, 2}, {container}, tactical::MovePayload{destination}}};
        const auto cancelled = run(commands, {rebel}, inline_executor, cancel_tick + 1, initial);
        expect(bolts(cancelled) == 1 && cancelled.recharging_from == cancel_tick + 1
            && cancelled.recharge_total == 600 && cancelled.ready_tick == cancel_tick + 600,
            "AB-65: a new order after one craft fires starts the 600-frame recharge");
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            expect(run(commands, {rebel}, executor, cancel_tick + 1, initial).rows == cancelled.rows,
                "partial-fire cancellation hashes match with " + std::to_string(workers) + " worker(s)");
        }
    }
    const auto rejected = run({shot(1, 1, container, frigate),
        {{100, empire, 1}, {container}, tactical::MovePayload{destination}}}, {rebel}, inline_executor, 101, initial);
    expect(!rejected.active_ticks.empty() && rejected.active_ticks.back() == 101,
        "an order rejected for ownership does not end another player's shot");
}

// WAB-40: production Lua retains the receiver craft ID; cancellation reaches the parent.
void test_member_orders() {
    const eawr::sim::InlineExecutor executor;
    const math::Vec3 destination = at(-1600, 1200);
    auto initial = setup();
    initial.units[3].position = at(1400, 0);
    const std::vector<tactical::CommandPayload> orders{
        tactical::MovePayload{destination}, tactical::AttackPayload{frigate},
        tactical::GuardPayload{{}, escort}, tactical::GuardPayload{destination}};
    for (const auto recipient : {craft_a, craft_b}) {
        for (const auto& payload : orders) {
            for (const auto& humans : {std::vector<tactical::PlayerId>{rebel}, std::vector<tactical::PlayerId>{}}) {
                const std::vector<tactical::PlayerCommand> commands{
                    shot(1, 1, container, frigate), {{100, rebel, 2}, {recipient}, payload}};
                const auto value = run(commands, humans, executor, 101, initial);
                expect(value.active_ticks.size() == 99 && value.active_ticks.back() == 100
                    && !value.recharging_from && bolts(value) == 0,
                    "WAB-40: accepted player/AI member move, attack and guard cancel the unfired parent shot");
                expect(value.events.size() == 2 && value.events.back().kind == tactical::EventKind::order_accepted
                    && value.events.back().unit == recipient, "member order keeps its accepted recipient");
                for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
                    const eawr::platform::ThreadWorkerAdapter threaded(workers);
                    expect(run(commands, humans, threaded, 101, initial).rows == value.rows,
                        "member player/AI cancellation hashes match at " + std::to_string(workers) + " workers");
                }
            }
        }
        const auto rejected = run({shot(1, 1, container, frigate),
            {{100, empire, 1}, {recipient}, tactical::MovePayload{destination}}}, {rebel}, executor, 101, initial);
        expect(!rejected.active_ticks.empty() && rejected.active_ticks.back() == 101
            && rejected.events.back().reason == tactical::RejectReason::unit_not_owned,
            "rejected member order preserves the parent shot");
    }
    auto partial = setup();
    partial.units[2].position = at(-5000, 10);
    const auto probing = run({shot(1, 1, container, frigate)}, {rebel}, executor, 300, partial);
    const auto first = std::find_if(probing.fired.begin(), probing.fired.end(),
        [](const auto& event) { return (event.outcome & tactical::fired_ability_shot) != 0U; });
    expect(first != probing.fired.end(), "Lua recharge fixture fires one craft");
    if (first == probing.fired.end()) return;
    for (const std::string method : {"Move_To", "Attack_Target"}) {
        for (const auto recipient : {container, craft_a, craft_b}) {
            for (const bool fired : {false, true}) {
                const auto cancel_tick = fired ? first->tick + 1 : 100;
                const auto& fixture = fired ? partial : initial;
                const LuaOrder order{recipient, method, cancel_tick};
                const std::vector<tactical::PlayerCommand> commands{shot(1, 1, container, frigate)};
                const auto value = run(commands, {rebel}, executor, cancel_tick + 1, fixture, order);
                expect(!value.active_ticks.empty() && value.active_ticks.back() == cancel_tick,
                    "WAB-40: production Lua " + method + " ends the parent shot for receiver " + std::to_string(recipient));
                expect(value.events.size() == 2 && value.events.back().kind == tactical::EventKind::order_accepted
                    && value.events.back().unit == recipient, "production Lua receiver is accepted");
                if (fired) {
                    expect(bolts(value) == 1 && value.recharging_from == cancel_tick + 1
                        && value.recharge_total == 600 && value.ready_tick == cancel_tick + 600,
                        "AB-65: Lua container/member cancellation after one bolt pays exactly 600 frames");
                } else {
                    expect(bolts(value) == 0 && !value.recharging_from && value.ready_tick == 0,
                        "AB-65: Lua container/member cancellation before firing pays no recharge");
                }
                for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
                    const eawr::platform::ThreadWorkerAdapter threaded(workers);
                    expect(run(commands, {rebel}, threaded, cancel_tick + 1, fixture, order).rows == value.rows,
                        "Lua cancellation/recharge hashes match at " + std::to_string(workers) + " workers");
                }
            }
        }
    }
}

// AB-68: a player the engine plays uses the ion shot on its squadron's attack target by itself; a
// human player's squadron without autofire never does.
void test_autofire() {
    const eawr::sim::InlineExecutor inline_executor;
    const tactical::PlayerCommand attack{{1, rebel, 1}, {container}, tactical::AttackPayload{frigate}};
    const auto engine = run({attack}, {}, inline_executor);
    const auto human = run({attack}, {rebel}, inline_executor);
    expect(bolts(engine) == 2, "AB-68: the engine's squadron fires its ion bolts at its attack target");
    expect(bolts(human) == 0 && !human.fired.empty(), "AB-68: a human's squadron without autofire only fires its lasers");
    tactical::PlayerCommand autofire{{1, rebel, 2}, {container},
        tactical::AbilityPayload{tactical::AbilityKind::ion_cannon_shot, tactical::AbilityAction::autofire_on}};
    const auto switched = run({attack, autofire}, {rebel}, inline_executor);
    expect(bolts(switched) == 2, "AB-68: a human's squadron on autofire fires its ion bolts too");
}

// The targeted command survives a written and parsed replay; malformed ones are rejected.
void test_replay() {
    tactical::TacticalReplay replay;
    replay.setup = setup();
    replay.final_tick_count = 10;
    replay.commands = {shot(1, 1, container, frigate)};
    std::get<tactical::AbilityPayload>(replay.commands[0].payload).target_hardpoint = 0;
    const auto bytes = tactical::write_replay(replay);
    expect(static_cast<bool>(bytes), "a replay with a targeted ability writes");
    if (bytes) {
        const auto parsed = tactical::parse_replay(bytes.value());
        expect(parsed && parsed.value() == replay, "a targeted ability command round-trips");
    }
    auto untargeted = replay;
    std::get<tactical::AbilityPayload>(untargeted.commands[0].payload).target = eawr::sim::invalid_entity_id;
    std::get<tactical::AbilityPayload>(untargeted.commands[0].payload).target_hardpoint = 0xffffffffU;
    expect(!tactical::validate_replay(untargeted), "AB-61: an ion shot without a target is rejected");
}

// FD-04 (#740): a squadron using its ION_CANNON_SHOT does not turn on a squadron that attacks it in
// its own combat cell. The Y-wings dogfight an Empire squadron (container 5, serviced before them)
// until their shot locks onto the frigate; from then on, while the shot is on, the Y-wings keep the
// frigate as their target, their craft never take the attackers, and the lock-on is not renewed.
void test_retaliation_skips_ion_shot() {
    constexpr eawr::sim::EntityId enemy = 5;
    constexpr eawr::sim::EntityId enemy_a = 6;
    constexpr eawr::sim::EntityId enemy_b = 7;
    constexpr std::uint64_t activation = 20;
    auto initial = setup();
    initial.units.insert(initial.units.begin(), {unit(enemy, squadron_type, empire, at(-600, 300)),
        unit(enemy_a, craft_type, empire, at(-600, 300)), unit(enemy_b, craft_type, empire, at(-610, 310))});
    initial.squadrons.insert(initial.squadrons.begin(), tactical::Squadron{enemy, {enemy_a, enemy_b}});
    auto tough = durability();
    tough.profiles[0].max_hull = units(60000);
    const std::vector<tactical::PlayerCommand> commands{{{1, rebel, 1}, {container}, tactical::AttackPayload{enemy}},
        {{1, empire, 1}, {enemy}, tactical::AttackPayload{container}}, shot(activation, 2, container, frigate)};
    const auto observe = [&](const eawr::sim::PartitionExecutor& executor) {
        std::vector<std::string> rows;
        auto created = tactical::TacticalSession::create(initial, sensors(), tough, motion(), std::nullopt, combat(),
            tactical::VictoryRules{}, abilities({rebel, empire}));
        expect(static_cast<bool>(created), "the FD-04 session builds: " + (created ? std::string{} : created.error().message));
        if (!created) return rows;
        auto session = std::move(created).value();
        for (const auto& command : commands) expect(session.submit(command).has_value(), "an FD-04 command submits");
        bool fought = false;
        std::size_t shot_ticks = 0;
        for (std::uint64_t tick = 0; tick < 240; ++tick) {
            const auto stepped = session.step(executor);
            if (!stepped) {
                expect(false, "step failed: " + stepped.error().message);
                break;
            }
            rows.push_back(stepped.value().state_sha256);
            const auto squadron = session.squadron_state(container);
            const auto slots = session.ability_state(container);
            const bool active = slots && slots->slots.front().active;
            std::optional<tactical::Order> order;
            for (const auto& state : session.units()) {
                if (state.entity_id == container) order = state.order;
            }
            if (stepped.value().completed_tick < activation) {
                fought = fought || (squadron && squadron->cell && squadron->target == enemy);
                continue;
            }
            if (!active) continue;
            ++shot_ticks;
            expect(squadron && squadron->target == frigate,
                "FD-04: the squadron on its ion shot keeps the frigate at tick " + std::to_string(stepped.value().completed_tick));
            expect(order && order->issued_tick == activation,
                "FD-04: no retaliation renews the lock-on at tick " + std::to_string(stepped.value().completed_tick));
            // The craft take the locked target from the frame after the switch-on.
            if (stepped.value().completed_tick <= activation + 1) continue;
            for (const auto craft : {craft_a, craft_b}) {
                const auto state = session.combat_state(craft);
                expect(state && state->attack_target != enemy && state->attack_target != enemy_a && state->attack_target != enemy_b,
                    "FD-04: no Y-wing takes the attackers at tick " + std::to_string(stepped.value().completed_tick));
            }
        }
        expect(fought, "FD-04: the squadrons dogfight in one cell before the shot");
        expect(shot_ticks > 10, "FD-04: the ion shot stays on while the attackers fight in its cell");
        return rows;
    };
    const eawr::sim::InlineExecutor inline_executor;
    const auto reference = observe(inline_executor);
    for (const std::size_t workers : {2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(observe(executor) == reference, "FD-04 hashes match with " + std::to_string(workers) + " workers");
    }
}

// The player's shot hashes the same at every worker count.

// AB-70: perturb the same named handler the XML loader supplies, before commands and autofire.
void test_named_handler_admission() {
    const auto observe = [&](const std::size_t workers) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned scenario = 0; scenario < 19; ++scenario) {
            auto table = abilities({rebel});
            auto& ordinary = table.profiles.front().abilities.front();
            auto& handler = table.profiles.front().special.front();
            const bool automatic = scenario == 11 || scenario == 12 || scenario == 13 || scenario == 17 || scenario == 18;
            bool admitted = true;
            switch (scenario) {
            case 0: handler.filter.applicable_categories = 1; admitted = false; break;
            case 1: handler.filter.applicable_categories = 0; admitted = false; break;
            case 2: handler.filter.applicable_categories = 0; handler.filter.applicable_types = {frigate_type}; break;
            case 3: handler.filter.excluded_categories = 2; admitted = false; break;
            case 4: handler.filter.excluded_categories = 2; handler.filter.applicable_types = {frigate_type}; break;
            case 5: handler.filter.excluded_types = {frigate_type}; admitted = false; break;
            case 6: ordinary.gui_activated_ability_name = "Missing"; admitted = false; break;
            case 7: ordinary.gui_activated_ability_name = "iON_hANDLER"; break;
            case 8: handler.style = tactical::SpecialActivationStyle::unspecified; admitted = false; break;
            case 9: handler.style = tactical::SpecialActivationStyle::ground_automatic; admitted = false; break;
            case 10: handler.style = tactical::SpecialActivationStyle::space_automatic; break;
            case 11: handler.style = tactical::SpecialActivationStyle::space_automatic; admitted = false; break;
            case 12: break;
            case 13: handler.filter.applicable_categories = 1; admitted = false; break;
            case 14: handler.initially_enabled = false; admitted = false; break;
            case 16: handler.style = tactical::special_activation_style("Special_Attack"); break;
            case 17: handler.style = tactical::special_activation_style("Special_Attack"); break;
            case 18: admitted = false; break;
            case 15: {
                auto decoy = handler;
                decoy.name = "First_Unnamed_By_GUI";
                decoy.filter.applicable_categories = 0;
                table.profiles.front().special.insert(table.profiles.front().special.begin(), decoy);
                break;
            }
            }
            const auto created = tactical::validate_abilities(table);
            expect(static_cast<bool>(created), "AB-70: authored handler table validates");
            if (!created) continue;
            auto made = tactical::TacticalSession::create(setup(), sensors(), durability(), motion(), std::nullopt,
                combat(), {}, table);
            expect(static_cast<bool>(made), "AB-70: perturbed handler session builds");
            if (!made) continue;
            auto world = std::move(made).value();
            if (automatic) {
                expect(world.submit({{0, rebel, 0}, {container}, tactical::AttackPayload{frigate}}).has_value(),
                    "AB-70: attack for autofire submits");
                if (scenario != 17 && scenario != 18)
                    expect(world.submit(shot(0, 1, container, eawr::sim::invalid_entity_id, tactical::AbilityAction::autofire_on)).has_value(),
                        "AB-70: explicit autofire submits");
            } else expect(world.submit(shot(0, 0, container, frigate)).has_value(), "AB-70: manual ion submits");
            std::optional<tactical::TacticalSession> restored;
            bool active = false;
            for (unsigned tick = 0; tick < 8; ++tick) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "AB-70: admission fixture steps");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                active = active || world.ability_state(container)->slots.front().active;
                if (restored) {
                    const auto continued = restored->step(executor);
                    expect(continued && continued.value().state_sha256 == step.value().state_sha256,
                        "AB-70: checkpoint continuation preserves named admission and target");
                } else {
                    const auto saved = world.save_checkpoint_state();
                    auto fresh = tactical::TacticalSession::from_replay(world.record(), sensors(), durability(), motion(),
                        std::nullopt, combat(), {}, table);
                    expect(saved && fresh, "AB-70: checkpoint and fresh world create");
                    if (saved && fresh) {
                        restored.emplace(std::move(fresh).value());
                        expect(restored->load_checkpoint_state(saved.value()).has_value(), "AB-70: checkpoint restores");
                    }
                }
            }
            expect(active == admitted, "AB-70: named handler admission scenario " + std::to_string(scenario));
        }
        return hashes;
    };
    const auto baseline = observe(1);
    for (const std::size_t workers : {2U, 4U, 8U})
        expect(observe(workers) == baseline, "AB-70: perturbed handler hashes agree at every worker count");
}

// #8858 / #7856: a Skirmish_Automatic ion handler admits a shot only in a standalone skirmish (SKAUTO-03); the
// Space_Automatic control admits it in every mode. Shapes: skirmish, single-player campaign, multiplayer campaign live
// (campaign binding plus a native scene with the multiplayer flag) and multiplayer campaign replay (scene only).
void test_skirmish_automatic_by_mode() {
    const eawr::platform::ThreadWorkerAdapter executor(1);
    for (const auto mode : campaign_shape::all_modes) {
        for (const bool skirmish_style : {true, false}) {
            auto table = abilities({rebel});
            table.profiles.front().special.front().style = skirmish_style
                ? tactical::SpecialActivationStyle::skirmish_automatic : tactical::SpecialActivationStyle::space_automatic;
            auto start = setup();
            tactical::EconomyRules money;
            campaign_shape::bind(start, money, mode);
            auto made = tactical::TacticalSession::create(start, sensors(), durability(), motion(), std::nullopt,
                combat(), {}, table, money);
            expect(static_cast<bool>(made), "SKAUTO-03: the ion mode fixture creates");
            if (!made) continue;
            auto world = std::move(made).value();
            expect(world.submit(shot(0, 0, container, frigate)).has_value(), "SKAUTO-03: the manual ion shot submits");
            bool active = false;
            for (unsigned tick = 0; tick < 8; ++tick) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "SKAUTO-03: the ion mode fixture steps");
                if (!step) break;
                active = active || world.ability_state(container)->slots.front().active;
            }
            const bool serves = skirmish_style ? campaign_shape::admits_skirmish_automatic(mode) : true;
            expect(active == serves, serves ? "SKAUTO-03: the ion handler admits the shot in this mode"
                : "SKAUTO-03: a Skirmish_Automatic ion handler never admits a shot in a galactic-launched battle");
        }
    }
}

// The AI's per-tick world view reads the committed components in place. Every reference holds what the copying calls
// return, on every tick of a fight with a squadron, a moving ship, damage and an ability, and so do the view's rows.
void test_view_reads_components_in_place() {
    namespace foc = eawr::script::foc;
    const auto same = [](const auto* reference, const auto& copy) {
        return copy.has_value() ? reference != nullptr && *reference == *copy : reference == nullptr;
    };
    auto movement = motion();
    movement.rules = {units(15), units(300)};
    movement.profiles = {{frigate_type, units(3), Fixed::from_raw(one / 10), Fixed::from_raw(one / 10), units(2), units(1)}};
    auto health = durability();
    health.profiles.back().damage_tracking = true;
    for (const std::size_t workers : {1U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto made = tactical::TacticalSession::create(setup(), sensors(), health, movement, std::nullopt, combat(), {}, abilities({rebel}));
        expect(static_cast<bool>(made), "component view: the session builds: " + (made ? std::string{} : made.error().message));
        if (!made) return;
        auto session = std::move(made).value();
        expect(session.submit(shot(1, 1, container, frigate)).has_value(), "component view: the ion shot submits");
        // The escort moves; the target stays, so the squadron comes into range and its hits give the target a damage rate.
        expect(session.submit({{1, rebel, 2}, {escort}, tactical::MovePayload{at(-600, 360)}}).has_value(), "component view: the move submits");
        std::size_t targets = 0, moving = 0, damaged = 0, squads = 0;
        for (std::uint64_t tick = 0; tick < 360; ++tick) {
            const auto stepped = session.step(executor);
            if (!stepped) { expect(false, "component view: step failed: " + stepped.error().message); return; }
            const auto view = foc::detail::build_view(session, *stepped.value().snapshot, &executor);
            for (const auto& unit : session.units()) {
                const auto id = unit.entity_id;
                const auto components = session.unit_components(id);
                const auto hull = session.durability_state(id);
                const auto fight = session.combat_state(id);
                const auto path = session.motion_state(id);
                const auto able = session.ability_state(id);
                const auto squad = session.squadron_state(id);
                expect(same(components.durability, hull) && same(components.combat, fight) && same(components.motion, path)
                    && same(components.abilities, able) && same(session.find_squadron_state(id), squad),
                    "component view: the references hold what the copying calls return");
                const auto* row = view->find(id);
                expect(row != nullptr, "component view: every live unit has a row");
                if (row == nullptr) continue;
                const auto* profile = health.find(unit.type_id);
                const bool tracked = profile != nullptr && profile->damage_tracking && hull;
                expect(row->attack_target == (fight ? fight->attack_target : eawr::sim::invalid_entity_id)
                    && row->moving == (path && path->kind != tactical::MotionKind::none)
                    && row->damage_rate == (tracked ? hull->damage_rate : Fixed{})
                    && row->time_till_dead == (tracked ? tactical::time_to_death(*profile, *hull) : std::nullopt),
                    "component view: the row has the unit's target, movement and damage rate");
                targets += fight && fight->attack_target != eawr::sim::invalid_entity_id ? 1U : 0U;
                moving += row->moving ? 1U : 0U;
                damaged += row->damage_rate.raw() > 0 ? 1U : 0U;
                squads += squad ? 1U : 0U;
            }
            const auto absent = session.unit_components(9999);
            expect(absent.durability == nullptr && absent.combat == nullptr && absent.motion == nullptr && absent.abilities == nullptr
                && session.find_squadron_state(9999) == nullptr, "component view: an unknown unit has none");
        }
        expect(targets > 0 && moving > 0 && damaged > 0 && squads > 0, "component view: the fight has targets, movement, damage and a squadron ("
            + std::to_string(targets) + ", " + std::to_string(moving) + ", " + std::to_string(damaged) + ", " + std::to_string(squads) + ")");
    }
}

void test_workers() {
    const eawr::sim::InlineExecutor inline_executor;
    const auto reference = run({shot(1, 1, container, frigate)}, {rebel}, inline_executor, 300);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(run({shot(1, 1, container, frigate)}, {rebel}, executor, 300).rows == reference.rows,
            "ion shot hashes match with " + std::to_string(workers) + " worker(s)");
    }
}

} // namespace

int main() {
    test_named_handler_admission();
    test_skirmish_automatic_by_mode();
    test_player_shot();
    test_stun_end_cause();
    test_rejections();
    test_new_orders();
    test_member_orders();
    test_autofire();
    test_replay();
    test_retaliation_skips_ion_shot();
    test_view_reads_components_in_place();
    test_workers();
    if (failures != 0) {
        std::cerr << failures << " ion shot contract test(s) failed\n";
        return 1;
    }
    std::cout << "ion shot contracts passed\n";
    return 0;
}
