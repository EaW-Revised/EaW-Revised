// P2-09 (#72): hull and hardpoint health, hardpoint loss, unit death and repair
// (docs/behaviour/space-hardpoints.md). The rule cases use FoC values; the session fixture
// comes from the independent oracle generate_tactical_fixture.py (`tactical-durability`), and
// every worker count, storage order and a written-and-parsed replay must reproduce its goldens.

#include "../support/check.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "../../src/sim/tactical/tactical_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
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

[[nodiscard]] Fixed units(const std::int64_t value) { return Fixed::from_raw(value * one); }
[[nodiscard]] Fixed decimal(const std::string_view text) { return Fixed::from_decimal(text).value(); }
[[nodiscard]] double real(const Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(one); }

[[nodiscard]] tactical::HardpointProfile hardpoint(
    const tactical::HardpointRole role, const std::int64_t health, const std::string_view repair = {},
    const std::string_view cost = {}) {
    tactical::HardpointProfile profile;
    profile.role = role;
    profile.destroyable = health > 0;
    profile.max_health = units(health);
    profile.repair_amount_per_frame = repair.empty() ? Fixed{} : decimal(repair);
    profile.repair_cost_per_frame = cost.empty() ? Fixed{} : decimal(cost);
    return profile;
}

// FoC values x Object_Max_Health_Multiplier_Space 1.5 (units::durability_table on the FoC
// data gives the same numbers; tests/units pins them).
[[nodiscard]] tactical::DurabilityTable foc_table() {
    using Role = tactical::HardpointRole;
    tactical::DurabilityTable table;
    table.rules = {decimal("0.2"), decimal("0.4"), decimal("0.33")};
    tactical::DurabilityProfile nebulon{10, units(5400), decimal("2.2"), false, {}};
    for (int index = 0; index < 4; ++index) nebulon.hardpoints.push_back(hardpoint(Role::weapon, 390));
    nebulon.hardpoints.push_back(hardpoint(Role::engine, 390));
    tactical::DurabilityProfile acclamator{20, units(3000), decimal("2.2"), false,
        {hardpoint(Role::weapon, 210), hardpoint(Role::weapon, 210), hardpoint(Role::weapon, 240),
            hardpoint(Role::weapon, 210), hardpoint(Role::weapon, 210), hardpoint(Role::weapon, 240),
            hardpoint(Role::engine, 255), hardpoint(Role::fighter_bay, 150)}};
    tactical::DurabilityProfile corellian{30, units(1125), decimal("3.1"), false, {}};
    for (int index = 0; index < 8; ++index) corellian.hardpoints.push_back(hardpoint(Role::weapon, 0));
    tactical::DurabilityProfile station{40, units(2400), std::nullopt, false,
        {hardpoint(Role::special_ability, 675, ".50", "1.3"), hardpoint(Role::special_ability, 675, ".50", "1.3"),
            hardpoint(Role::weapon, 975, ".50", "1.3"), hardpoint(Role::weapon, 675, ".50", "1.3"),
            hardpoint(Role::weapon, 675, ".50", "1.3"), hardpoint(Role::shield_generator, 975, ".50", "1.5"),
            hardpoint(Role::fighter_bay, 1500, ".50", "1.5")}};
    table.profiles = {nebulon, acclamator, corellian, station};
    return table;
}

// Retail keeps hardpoints in a growable list indexed by a 32-bit int: the old 255 cap is gone.
void test_many_hardpoints() {
    using Role = tactical::HardpointRole;
    for (const std::size_t count : {std::size_t{256}, std::size_t{1000}, tactical::max_hardpoints_per_type}) {
        auto table = foc_table();
        table.profiles[0].hardpoints.assign(count, hardpoint(Role::weapon, 390));
        expect(static_cast<bool>(tactical::validate_durability(table)),
            std::to_string(count) + " hardpoints validate");
    }
    auto beyond = foc_table();
    beyond.profiles[0].hardpoints.assign(tactical::max_hardpoints_per_type + 1, hardpoint(Role::weapon, 390));
    expect(!tactical::validate_durability(beyond), "hardpoints beyond the bound are refused");
    // The service sums stay exact for a 1000-hardpoint type (no wrap, no failure).
    tactical::DurabilityTable table;
    table.rules = {decimal("0.2"), decimal("0.4"), decimal("0.33")};
    tactical::DurabilityProfile big{10, units(5400), decimal("2.2"), false, {}};
    big.hardpoints.assign(1000, hardpoint(Role::weapon, 390));
    table.profiles = {big};
    auto state = tactical::full_durability(table.profiles[0]);
    const auto served = tactical::service_durability(table.profiles[0], table.rules, state);
    expect(static_cast<bool>(served) && served.value().destroyed_hardpoints.empty(), "a full 1000-hardpoint type services cleanly");
    // Saturated sums keep absurd mod totals from wrapping int64.
    tactical::DurabilityProfile absurd{20, units(5400), decimal("2.2"), false, {}};
    absurd.hardpoints.assign(1000, hardpoint(Role::weapon, tactical::max_durability_health));
    auto absurd_state = tactical::full_durability(absurd);
    expect(static_cast<bool>(tactical::service_durability(absurd, table.rules, absurd_state)),
        "saturated hardpoint sums service without wrapping");
}

// append_event's hardpoint byte: one byte below 255 (stock bytes unchanged), 0xFF + u32 from 255 up.
std::uint32_t read_le32(const std::vector<std::uint8_t>& bytes, const std::size_t at) {
    return static_cast<std::uint32_t>(bytes[at]) | (static_cast<std::uint32_t>(bytes[at + 1]) << 8)
        | (static_cast<std::uint32_t>(bytes[at + 2]) << 16) | (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

// Decodes the hardpoint field of one hardpoint_destroyed event; returns the byte count consumed by it.
std::size_t decode_event_hardpoint(const std::vector<std::uint8_t>& bytes, std::uint32_t& hardpoint) {
    constexpr std::size_t at = 8 + 4 + 3; // tick, player, kind/order/reason
    if (bytes[at] != 0xFF) {
        hardpoint = bytes[at];
        return 1;
    }
    hardpoint = read_le32(bytes, at + 1);
    return 5;
}

void test_event_hardpoint_encoding() {
    for (const std::uint32_t value : {0U, 1U, 254U, 255U, 256U, 65535U, 0xFFFFFFFFU}) {
        tactical::Event event;
        event.kind = tactical::EventKind::hardpoint_destroyed;
        event.tick = 7;
        event.sequence = 9;
        event.unit = eawr::sim::EntityId{11};
        event.hardpoint = value;
        std::vector<std::uint8_t> bytes;
        tactical::detail::append_event(bytes, event);
        std::uint32_t decoded = 0;
        const auto width = decode_event_hardpoint(bytes, decoded);
        const std::size_t expected_width = value < 255 ? 1 : 5;
        const auto label = std::to_string(value);
        expect(width == expected_width, "event hardpoint " + label + " has the expected width");
        expect(decoded == value, "event hardpoint " + label + " round trips");
        expect(bytes.size() == 15 + expected_width + 16, "event hardpoint " + label + " total size");
        if (value < 255) expect(bytes[15] == value, "event hardpoint " + label + " keeps its one byte");
        else expect(bytes[15] == 0xFF, "event hardpoint " + label + " uses the escape byte");
    }
    // 0xFF alone used to mean "255"; it is now the escape, so 255 is written 0xFF 0xFF 0 0 0.
    tactical::Event event;
    event.hardpoint = 255;
    std::vector<std::uint8_t> bytes;
    tactical::detail::append_event(bytes, event);
    expect(bytes[15] == 0xFF && read_le32(bytes, 16) == 255, "index 255 is the escape followed by u32 255");
}

void test_validation() {
    expect(static_cast<bool>(tactical::validate_durability(foc_table())), "the FoC-shaped table is valid");
    expect(static_cast<bool>(tactical::validate_durability({})), "an empty table binds nothing");
    auto unordered = foc_table();
    std::swap(unordered.profiles[0], unordered.profiles[1]);
    expect(!tactical::validate_durability(unordered), "type IDs must increase");
    auto no_hull = foc_table();
    no_hull.profiles[0].max_hull = Fixed{};
    expect(!tactical::validate_durability(no_hull), "a hull must be positive");
    auto huge = foc_table();
    huge.profiles[0].max_hull = Fixed::from_raw(tactical::max_hull_health * one + 1);
    expect(!tactical::validate_durability(huge), "a hull above the bound fails");
    // SKI-64 (#4992): FoC has no health cap; mod hulls after the space health multiplier
    // (AaW Arc_Hammer 960000 x 1.5, Stargate's 9,999,999 x 1.5, Alliance Rebellion's 3,000,000,000, #9971) and the
    // bound itself validate.
    for (const std::int64_t whole_hull : {std::int64_t{1'440'000}, std::int64_t{14'999'999}, std::int64_t{3'000'000'000},
             tactical::max_hull_health}) {
        auto modded = foc_table();
        modded.profiles[0].max_hull = units(whole_hull);
        expect(static_cast<bool>(tactical::validate_durability(modded)),
            "a mod hull of " + std::to_string(whole_hull) + " is within the bound");
    }
    auto healthless = foc_table();
    healthless.profiles[0].hardpoints[0].max_health = Fixed{};
    healthless.difficulty = {{1, units(2), units(1), units(1)}};
    expect(static_cast<bool>(tactical::validate_durability(healthless)),
        "HD-06: zero hardpoint Health validates before and after difficulty scaling");
    healthless.profiles[0].hardpoints[0].max_health = units(-1);
    expect(!tactical::validate_durability(healthless), "negative hardpoint Health still fails");
    healthless.profiles[0].hardpoints[0].max_health = units(tactical::max_durability_health + 1);
    expect(!tactical::validate_durability(healthless), "hardpoint Health above the bound still fails");
    auto fast = foc_table();
    fast.rules.engines_disabled_speed = units(2);
    expect(!tactical::validate_durability(fast), "the engines-off modifier may not exceed 1");
    auto setup = tactical::TacticalSetup{};
    eawr::core::LoadNoteBuffer notes;
    auto prepared = tactical::prepare_durability(unordered, notes);
    eawr::core::LoadNoteCollector collector;
    collector.merge(notes);
    const auto captured = collector.snapshot();
    expect(prepared && tactical::TacticalSession::create(setup, {}, unordered),
        "a session accepts an unordered table after normalization");
    expect(std::any_of(captured.begin(), captured.end(), [](const auto& note) {
        return note.code == "EAWR-LOAD-0104";
    }), "unordered profile normalization records a note");
}

void test_rules() {
    const auto table = foc_table();
    const auto& rules = table.rules;
    const auto& nebulon = table.profiles[0];
    auto state = tactical::full_durability(nebulon);
    expect(state.hull == units(5400) && state.hardpoints.size() == 5 && state.hardpoints[4] == units(390),
           "HD-01: a unit starts at full hull and hardpoint health");
    expect(tactical::engines_online(nebulon, state) && tactical::max_speed_factor(nebulon, rules, state) == units(1),
           "engines online at full speed");

    // HD-02, HD-03: hardpoint damage stays on the hardpoint; the excess is lost.
    auto outcome = tactical::apply_damage(nebulon, state, 4, units(400));
    expect(outcome.destroyed_hardpoint == 4U && !outcome.unit_destroyed && state.hull == units(5400)
               && state.hardpoints[4] == Fixed{},
           "a 400 hit destroys the 390 engine and never reaches the hull");
    expect(!tactical::engines_online(nebulon, state) && tactical::max_speed_factor(nebulon, rules, state) == decimal("0.4"),
           "HD-11: without engines the maximum speed is scaled by 0.4");
    outcome = tactical::apply_damage(nebulon, state, 4, units(10));
    expect(!outcome.destroyed_hardpoint && state.hardpoints[4] == Fixed{}, "a destroyed hardpoint takes no more damage");

    // HD-04: damaged strictly below 0.33 of the maximum.
    const auto threshold = Fixed::from_raw((units(390).raw() * decimal("0.33").raw() + one - 1) / one);
    state.hardpoints[0] = threshold;
    expect(tactical::hardpoint_state(nebulon, rules, state, 0) == tactical::HardpointState::intact,
           "at 0.33 of its maximum a hardpoint is intact");
    state.hardpoints[0] = Fixed::from_raw(threshold.raw() - 1);
    expect(tactical::hardpoint_state(nebulon, rules, state, 0) == tactical::HardpointState::damaged,
           "one raw unit below 0.33 it is damaged");
    expect(tactical::weapon_enabled(nebulon, state, 0), "a damaged weapon still fires");
    expect(tactical::hardpoint_state(nebulon, rules, state, 4) == tactical::HardpointState::destroyed
               && !tactical::weapon_enabled(nebulon, state, 4),
           "a destroyed hardpoint is destroyed and disabled");
    const auto& corellian = table.profiles[2];
    const auto corvette = tactical::full_durability(corellian);
    expect(!tactical::damage_target_valid(corellian, 0) && tactical::damage_target_valid(corellian, tactical::hull_target)
               && tactical::hardpoint_state(corellian, rules, corvette, 0) == tactical::HardpointState::intact
               && tactical::weapon_enabled(corellian, corvette, 0),
           "corvette hardpoints are neither targetable for damage nor destroyable");

    // HD-12, HD-13: the station loses its shield with its only generator, launches with its bay.
    const auto& station = table.profiles[3];
    auto base = tactical::full_durability(station);
    expect(tactical::shields_online(station, base) && tactical::launch_ready(station, base), "a full station");
    static_cast<void>(tactical::apply_damage(station, base, 5, units(975)));
    static_cast<void>(tactical::apply_damage(station, base, 6, units(1500)));
    expect(!tactical::shields_online(station, base) && !tactical::launch_ready(station, base),
           "no shield generator and no fighter bay left");
    expect(tactical::shields_online(nebulon, state), "a type without shield generators keeps its shield");
    expect(!tactical::launch_ready(nebulon, state), "a type without a fighter bay cannot launch");

    // HD-20: the hull dies at zero; HD-21: a type that dies with its hardpoints.
    auto hull = tactical::full_durability(nebulon);
    expect(!tactical::apply_damage(nebulon, hull, tactical::hull_target, units(5399)).unit_destroyed
               && tactical::apply_damage(nebulon, hull, tactical::hull_target, units(1)).unit_destroyed
               && hull.hull == Fixed{},
           "the unit dies when its hull reaches zero");
    auto fragile = nebulon;
    fragile.destroyed_with_hardpoints = true;
    auto shell = tactical::full_durability(fragile);
    for (std::uint32_t index = 0; index < 4; ++index) {
        expect(!tactical::apply_damage(fragile, shell, index, units(390)).unit_destroyed, "hardpoints fall one by one");
    }
    const auto last = tactical::apply_damage(fragile, shell, 4, units(390));
    expect(last.destroyed_hardpoint == 4U && last.unit_destroyed && shell.hull == Fixed{},
           "HD-21: the last hardpoint takes the unit with it");
}

void test_zero_health_recovery() {
    auto zero = hardpoint(tactical::HardpointRole::weapon, 0);
    zero.destroyable = true;
    const tactical::DurabilityProfile next{10, units(100), std::nullopt, true,
        {zero, hardpoint(tactical::HardpointRole::weapon, 100)}};
    for (const std::int64_t previous_maximum : {0, 100}) {
        auto previous_profile = next;
        previous_profile.hardpoints[0].max_health = units(previous_maximum);
        auto previous = tactical::full_durability(previous_profile);
        previous.hardpoints[0] = {};
        auto after = tactical::full_durability(next);
        tactical::carry_station_hardpoints(previous_profile, previous, next, after);
        expect(after.hardpoints[0].raw() == 0 && !tactical::weapon_enabled(next, after, 0),
            "HD-06: destroyed carry never seeds positive health into a zero-max replacement");
        previous.hardpoints[0] = decimal("0.1");
        previous.repairing_players = {{1}, {}};
        tactical::carry_station_hardpoints(previous_profile, previous, next, after);
        expect(after.hardpoints[0].raw() == 0 && after.repairing_players[0].empty(),
            "HD-06: repairing carry cannot copy positive health or payers into a zero-max slot");
    }
    // Defend the recovery APIs even if a caller supplies the former upgrade's invalid state.
    auto state = tactical::full_durability(next);
    state.hardpoints = {decimal("0.1"), units(50)};
    expect(tactical::healing_fraction(next, state) == decimal("0.5"),
        "HD-06: healing fraction excludes zero-max hardpoints");
    const auto healed = tactical::heal_health(next, state, {}, units(10));
    expect(healed && healed.value() == 1U && state.hardpoints[0].raw() == 0
        && state.hardpoints[1] == units(60), "HD-06: healing skips zero denominators and still heals a live point");
    state.hardpoints[0] = decimal("0.1"); state.disabled = {true, false};
    const auto repaired = tactical::repair_frame(next, state, 0, units(100));
    expect(repaired && repaired.value().stopped && !repaired.value().paid
        && state.hardpoints[0].raw() == 0 && !tactical::weapon_enabled(next, state, 0),
        "HD-06: repair normalizes a zero-max slot without charging or enabling its weapon");
}

void test_service() {
    const auto table = foc_table();
    const auto& rules = table.rules;
    const auto& acclamator = table.profiles[1];

    auto full = tactical::full_durability(acclamator);
    const auto untouched = full;
    auto served = tactical::service_durability(acclamator, rules, full);
    expect(served && served.value().destroyed_hardpoints.empty() && full == untouched,
           "HS-03: a full hull leaves full hardpoints alone");

    // Hull at one third: hardpoints are pulled towards 1/3 + 0.2 of their total.
    auto state = tactical::full_durability(acclamator);
    static_cast<void>(tactical::apply_damage(acclamator, state, 7, units(150)));
    static_cast<void>(tactical::apply_damage(acclamator, state, tactical::hull_target, units(2000)));
    const auto before = state;
    served = tactical::service_durability(acclamator, rules, state);
    expect(served && served.value().destroyed_hardpoints.empty() && state.hull == units(1000), "the hull is unchanged");
    double total = 0;
    double current = 0;
    for (std::size_t index = 0; index < acclamator.hardpoints.size(); ++index) {
        total += real(acclamator.hardpoints[index].max_health);
        current += real(before.hardpoints[index]);
    }
    const double limit = 1000.0 / 3000.0 + real(rules.hull_vs_hardpoints);
    const double excess = current - total * limit;
    for (std::size_t index = 0; index < 7; ++index) {
        const double expected = real(before.hardpoints[index]) - excess * real(before.hardpoints[index]) / total;
        expect(std::abs(real(state.hardpoints[index]) - expected) < 1.0e-6,
               "HS-04: hardpoint " + std::to_string(index) + " loses excess x current / total");
    }
    expect(state.hardpoints[7] == Fixed{}, "a destroyed hardpoint is skipped");

    // HS-02 (types that die with their hardpoints): the hull is capped by the hardpoints.
    auto fragile = table.profiles[0];
    fragile.destroyed_with_hardpoints = true;
    auto shell = tactical::full_durability(fragile);
    for (std::uint32_t index = 0; index < 3; ++index) static_cast<void>(tactical::apply_damage(fragile, shell, index, units(390)));
    served = tactical::service_durability(fragile, rules, shell);
    expect(served && std::abs(real(shell.hull) - 5400.0 * (0.4 + real(rules.hull_vs_hardpoints))) < 1.0e-5,
           "HS-02: two of five hardpoints left caps the hull at 0.4 + 0.2");
}

// WCC-52 (HD-21, HD-22): the hit that takes the last destroyable hardpoint kills a type that dies with its
// hardpoints; a type that authors no keeps its hull and stays in the battle, and only hull damage kills it.
void test_last_hardpoint() {
    for (const bool dies : {true, false}) {
        tactical::DurabilityTable table;
        table.rules = foc_table().rules;
        table.profiles = {{10, units(1000), std::nullopt, dies,
            {hardpoint(tactical::HardpointRole::weapon, 100), hardpoint(tactical::HardpointRole::weapon, 100),
                hardpoint(tactical::HardpointRole::weapon, 0)}}};
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            tactical::TacticalSetup setup;
            setup.seed = 746;
            setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
            setup.units = {{1, 10, 1, {}, math::identity_quat(), {}}};
            auto created = tactical::TacticalSession::create(setup, {}, table);
            expect(static_cast<bool>(created), "WCC-52: the hardpoint session is created");
            if (!created) return;
            auto session = std::move(created).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            const auto damage = [&](const std::uint64_t tick, const std::int64_t amount, const std::uint32_t target) {
                expect(static_cast<bool>(session.submit({{tick, 1, tick}, {1}, tactical::DamagePayload{units(amount), target}})),
                    "WCC-52: the damage submits");
                const auto stepped = session.step(executor);
                expect(static_cast<bool>(stepped), "WCC-52: the damage step succeeds");
                if (stepped) hashes.push_back(stepped.value().state_sha256);
            };
            damage(0, 100, 0);
            auto state = session.durability_state(1);
            expect(state && state->hull.raw() > 0, "WCC-52: a unit with a hardpoint left lives");
            damage(1, 100, 1);
            state = session.durability_state(1);
            if (dies) {
                expect(!state || state->hull.raw() == 0, "WCC-52: the last destroyable hardpoint takes the unit with it");
            } else {
                expect(state && state->hardpoints[0] == Fixed{} && state->hardpoints[1] == Fixed{} && state->hull == units(1000),
                    "WCC-52: a type that authors no keeps its whole hull");
                for (std::uint64_t tick = 2; tick < 40; ++tick) damage(tick, 0, tactical::hull_target);
                state = session.durability_state(1);
                expect(state && state->hull == units(1000), "WCC-52: and stays in the battle");
                damage(40, 1000, tactical::hull_target);
                state = session.durability_state(1);
                expect(!state || state->hull.raw() == 0, "WCC-52: hull damage still kills it");
            }
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "WCC-52: the last hardpoint hashes alike on 1/2/4/8 workers");
        }
    }
}

void test_repair() {
    const auto table = foc_table();
    const auto& station = table.profiles[3];
    auto state = tactical::full_durability(station);
    static_cast<void>(tactical::apply_damage(station, state, 5, units(100)));
    // M2 (SK-30): every player has 0 credits, so a repair stops on its first frame unpaid.
    auto frame = tactical::repair_frame(station, state, 5, Fixed{});
    expect(frame && !frame.value().paid && frame.value().stopped && state.hardpoints[5] == units(875),
           "HR-03: no credits, no repair");
    frame = tactical::repair_frame(station, state, 5, units(10));
    expect(frame && frame.value().paid && !frame.value().stopped && frame.value().cost == decimal("1.5")
               && state.hardpoints[5] == Fixed::from_raw(units(875).raw() + decimal(".50").raw()),
           "HR-01: a paid frame restores Repair_Amount_Per_Frame for Repair_Cost_Per_Frame");
    int frames = 1;
    while (frame && frame.value().paid && !frame.value().stopped && frames < 1000) {
        frame = tactical::repair_frame(station, state, 5, units(10));
        ++frames;
    }
    expect(frames == 200 && state.hardpoints[5] == units(975), "HR-05: 200 half-point frames restore 100 health, then stop");
    state.disabled.resize(station.hardpoints.size());
    state.disabled[5] = true;
    state.hardpoints[5] = units(974);
    const auto healed = tactical::heal_health(station, state, {}, units(1));
    expect(healed && healed.value() == 5 && state.hardpoints[5] == units(975) && state.disabled[5],
        "WSH-04: an automatic increment fills a disabled point without enabling it");
    frame = tactical::repair_frame(station, state, 5, Fixed{});
    expect(frame && !frame.value().paid && frame.value().stopped && !state.disabled[5],
        "HR-05: paid service finalizes already-full health without another debit");
    static_cast<void>(tactical::apply_damage(station, state, 6, units(1500)));
    frame = tactical::repair_frame(station, state, 6, units(10));
    expect(frame && !frame.value().paid && frame.value().stopped && state.hardpoints[6] == Fixed{},
           "HR-02: a destroyed hardpoint cannot be repaired");
    const auto& nebulon = table.profiles[0];
    auto ship = tactical::full_durability(nebulon);
    static_cast<void>(tactical::apply_damage(nebulon, ship, 0, units(100)));
    frame = tactical::repair_frame(nebulon, ship, 0, units(10));
    expect(frame && frame.value().paid && !frame.value().stopped && frame.value().cost == Fixed{},
        "WSL-42: the pure service accepts zero authored amount; live command admits only stations");

    // HR-04: a hull below the hardpoints' fraction rises with the repair.
    auto hulled = tactical::full_durability(station);
    static_cast<void>(tactical::apply_damage(station, hulled, 5, units(100)));
    static_cast<void>(tactical::apply_damage(station, hulled, tactical::hull_target, units(1200)));
    frame = tactical::repair_frame(station, hulled, 5, units(10));
    double total = 0;
    double current = 0;
    for (std::size_t index = 0; index < station.hardpoints.size(); ++index) {
        total += real(station.hardpoints[index].max_health);
        current += real(hulled.hardpoints[index]);
    }
    const double expected = 1200.0 * (1.0 + current / total - 0.5);
    expect(frame && std::abs(real(hulled.hull) - expected) < 1.0e-5, "HR-04: the hull rises by the fraction gap");
}

// SKI-64 (#9971): the service and repair products at the largest hull with saturated hardpoint totals (2^61 raw). The
// expected raw values are exact rationals rounded half to even, worked out with big integers outside this code.
void test_largest_health() {
    const tactical::DurabilityRules rules{decimal("0.2"), decimal("0.4"), decimal("0.33")};
    tactical::DurabilityProfile profile{10, units(tactical::max_hull_health), decimal("2.2"), false, {}};
    profile.hardpoints.assign(1000, hardpoint(tactical::HardpointRole::weapon, tactical::max_durability_health, ".50", "1.3"));

    // HS-04: the largest numerator (excess x current) has 193 bits, one more than the exact integers hold.
    auto state = tactical::full_durability(profile);
    state.hull = Fixed::from_raw(12'345);
    state.hardpoints[1] = Fixed::from_raw(state.hardpoints[1].raw() - 987'654'321);
    const auto served = tactical::service_durability(profile, rules, state);
    expect(served && served.value().destroyed_hardpoints.empty(), "HS-04: the largest hull services");
    expect(state.hardpoints[0].raw() == 900'719'871'787'780 && state.hardpoints[1].raw() == 900'719'674'256'927
            && state.hardpoints[999] == state.hardpoints[0],
        "HS-04: each hardpoint loses its exact share at the largest hull");

    // HR-04 at the same totals: the hull rises by the exact fraction gap.
    auto repaired = tactical::full_durability(profile);
    repaired.hull = Fixed::from_raw((std::int64_t{1} << 55) + 777);
    repaired.hardpoints[0] = units(tactical::max_durability_health / 2);
    const auto frame = tactical::repair_frame(profile, repaired, 0, units(10));
    expect(frame && frame.value().paid && repaired.hardpoints[0].raw() == 2'251'799'822'073'856
            && repaired.hull.raw() == 54'043'195'528'446'729,
        "HR-04: a repair raises the largest hull by the exact gap");

    // HS-02: a constraint far above 1 is no cap, whatever the hull.
    auto linked = profile;
    linked.destroyed_with_hardpoints = true;
    auto shell = tactical::full_durability(linked);
    const tactical::DurabilityRules loose{units(tactical::max_durability_health), decimal("0.4"), decimal("0.33")};
    expect(tactical::service_durability(linked, loose, shell) && shell.hull == linked.max_hull,
        "HS-02: a hull share above 1 leaves the largest hull full");

    // WSH-04: a share of the maximum beyond int64 heals to the maximum.
    auto raised = tactical::DurabilityProfile{10, Fixed::from_raw(tactical::max_raised_health_raw), decimal("2.2"), false, {}};
    auto hurt = tactical::full_durability(raised);
    hurt.hull = units(1);
    expect(tactical::heal_health(raised, hurt, units(64), units(1)) && hurt.hull == raised.max_hull,
        "WSH-04: the largest heal share fills the largest hull");
}

// --- Oracle fixture -------------------------------------------------------------------------

[[nodiscard]] std::vector<std::string> lines(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    std::vector<std::string> result;
    std::string line;
    while (std::getline(stream, line)) {
        // Text goldens may be checked out with CRLF under core.autocrlf.
        if (!line.empty() && line.back() == '\r') line.pop_back();
        result.push_back(line);
    }
    return result;
}

[[nodiscard]] std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> fields;
    std::stringstream stream(line);
    std::string field;
    while (std::getline(stream, field, ',')) fields.push_back(field);
    return fields;
}

// tactical-durability.table.csv: one row per hardpoint; the rules and each hull are rows too.
[[nodiscard]] std::optional<tactical::DurabilityTable> read_table(const std::filesystem::path& path) {
    const auto rows = lines(path);
    if (rows.empty() || rows[0] != "kind,type_id,role,destroyable,max_raw,repair_amount_raw,repair_cost_raw") {
        return std::nullopt;
    }
    tactical::DurabilityTable table;
    std::map<std::uint64_t, tactical::DurabilityProfile> profiles;
    for (std::size_t index = 1; index < rows.size(); ++index) {
        const auto field = split(rows[index]);
        if (field.size() != 7) return std::nullopt;
        const auto number = [&](const std::size_t column) { return std::stoll(field[column]); };
        if (field[0] == "rules") {
            table.rules = {Fixed::from_raw(number(4)), Fixed::from_raw(number(5)), Fixed::from_raw(number(6))};
        } else if (field[0] == "hull") {
            auto& profile = profiles[std::stoull(field[1])];
            profile.type_id = std::stoull(field[1]);
            profile.max_hull = Fixed::from_raw(number(4));
            if (field[5] != "none") profile.max_speed = Fixed::from_raw(number(5));
            profile.destroyed_with_hardpoints = field[6] == "1";
        } else if (field[0] == "hardpoint") {
            profiles[std::stoull(field[1])].hardpoints.push_back(tactical::HardpointProfile{
                static_cast<tactical::HardpointRole>(number(2)), field[3] == "1", Fixed::from_raw(number(4)),
                Fixed::from_raw(number(5)), Fixed::from_raw(number(6))});
        } else {
            return std::nullopt;
        }
    }
    for (auto& [id, profile] : profiles) {
        static_cast<void>(id);
        table.profiles.push_back(std::move(profile));
    }
    return table;
}


struct Run {
    std::vector<std::string> hashes;    // tick,sha256 rows 1..N
    std::vector<std::string> snapshots; // tick,sha256 rows 0..N
    std::vector<std::string> events;
    std::vector<std::shared_ptr<const tactical::TacticalSnapshot>> published;
};

[[nodiscard]] std::optional<Run> run(tactical::TacticalSession session, const std::uint64_t ticks, const std::size_t workers,
                                     const bool scramble) {
    if (scramble) session.scramble_storage_for_testing();
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    Run result;
    result.snapshots.push_back("0," + session.snapshot()->sha256());
    result.published.push_back(session.snapshot());
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        auto stepped = session.step(executor);
        if (!stepped) {
            std::cerr << stepped.error().message << '\n';
            return std::nullopt;
        }
        const auto& value = stepped.value();
        result.hashes.push_back(std::to_string(value.completed_tick) + "," + value.state_sha256);
        result.snapshots.push_back(std::to_string(value.completed_tick) + "," + value.snapshot->sha256());
        result.published.push_back(value.snapshot);
        for (const auto& event : value.snapshot->events()) {
            result.events.push_back(std::to_string(event.tick) + "," + std::to_string(event.player) + ","
                + std::to_string(event.sequence) + "," + std::to_string(event.unit) + "," + std::string(tactical::to_string(event.kind))
                + "," + std::string(tactical::to_string(event.order)) + "," + std::string(tactical::to_string(event.reason))
                + "," + std::to_string(event.hardpoint));
        }
        if (scramble) session.scramble_storage_for_testing();
    }
    return result;
}

[[nodiscard]] const tactical::InstanceDurability* durability_of(
    const tactical::TacticalSnapshot& snapshot, const eawr::sim::EntityId id) {
    for (const auto& instance : snapshot.instances()) {
        if (instance.entity_id == id) return instance.durability ? &*instance.durability : nullptr;
    }
    return nullptr;
}

void test_zero_health_weapon() {
    // HD-06: retain a lone destroyed weapon without disabling or deleting its ship.
    // The otherwise identical positive-health control must actually fire.
    for (const std::int64_t health : {0, 100}) {
        auto point = hardpoint(tactical::HardpointRole::weapon, health);
        point.destroyable = true;
        tactical::DurabilityTable durability;
        durability.rules = foc_table().rules;
        durability.profiles = {{10, units(5000), std::nullopt, true, {point}},
            {30, units(2000), std::nullopt, false, {}}};
        durability.difficulty = {{1, units(2), units(1), units(1)}};
        tactical::WeaponProfile weapon;
        weapon.hardpoint = 0;
        weapon.range = units(1000);
        weapon.min_recharge_hundredths = 100;
        weapon.max_recharge_hundredths = 100;
        weapon.cone_width = units(360);
        weapon.cone_height = units(180);
        weapon.opportunity_when_idle = weapon.opportunity_when_targeting = true;
        tactical::CombatProfile shooter;
        shooter.type_id = 10;
        shooter.category_bits = 1;
        shooter.priority_set = 0;
        shooter.max_attack_distance = units(1000);
        shooter.weapons = {weapon};
        shooter.hardpoints = {{0, {}, true}};
        tactical::CombatProfile target;
        target.type_id = 30;
        target.category_bits = 1;
        tactical::CombatTable combat;
        combat.profiles = {shooter, target};
        combat.priority_sets.emplace_back();
        combat.priority_sets[0].unlisted = units(1);
        tactical::TacticalSetup setup;
        setup.seed = 606;
        setup.players = {{1, 1, 1, tactical::player_flag_commandable},
            {2, 2, 2, tactical::player_flag_commandable}};
        setup.units = {{1, 10, 1, {}, math::identity_quat(), {}},
            {2, 30, 2, {units(100), {}, {}}, math::identity_quat(), {}}};
        const std::vector<tactical::SensorProfile> sensors{{10, units(2000)}, {30, units(2000)}};
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            for (const bool scramble : {false, true}) {
                auto made = tactical::TacticalSession::create(setup, sensors,
                    durability, {}, std::nullopt, combat);
                expect(static_cast<bool>(made), "HD-06: single destroyable hardpoint session creates");
                if (!made) continue;
                auto session = std::move(made).value();
                const auto* start = durability_of(*session.snapshot(), 1);
                expect(start && start->hull == units(10000) && start->hardpoints.size() == 1
                    && start->hardpoints[0].health == units(health * 2)
                    && start->hardpoints[0].enabled == (health > 0)
                    && start->hardpoints[0].state == (health == 0
                        ? tactical::HardpointState::destroyed : tactical::HardpointState::intact),
                    "HD-06: tick zero retains the scaled hull and zero-health destroyed weapon");
                expect(static_cast<bool>(session.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})),
                    "HD-06: the retained ship still accepts an attack order");
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                std::vector<std::string> hashes{session.snapshot()->sha256()};
                std::size_t shots = 0;
                for (unsigned tick = 0; tick < 120; ++tick) {
                    if (scramble) session.scramble_storage_for_testing();
                    const auto step = session.step(executor);
                    expect(static_cast<bool>(step), "HD-06: zero-total-hardpoint-health ship advances normally");
                    if (!step) break;
                    hashes.push_back(step.value().state_sha256 + step.value().snapshot->sha256());
                    for (const auto& event : step.value().snapshot->combat_events())
                        if (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1) ++shots;
                    const auto* ship = durability_of(*step.value().snapshot, 1);
                    expect(ship && ship->hull == units(10000) && ship->hardpoints[0].health == units(health * 2),
                        "HD-06: the ship and its authored hardpoint remain in the session");
                }
                expect(health == 0 ? shots == 0 : shots > 0,
                    "HD-06: destroyed weapon never fires while the healthy control fires");
                if (reference.empty()) reference = hashes;
                expect(hashes == reference, "HD-06: 1/2/4/8 workers and storage orders give identical hashes");
            }
        }
    }
}

void check_consequences(const Run& result, const tactical::DurabilityTable& table) {
    using State = tactical::HardpointState;
    const auto& published = result.published;
    expect(published.size() == 7, "six ticks were published");
    if (published.size() != 7) return;
    const auto* start = durability_of(*published[0], 1);
    expect(start != nullptr && start->engines_online && start->max_speed == decimal("2.2") && start->hardpoints.size() == 5,
           "tick 0: the Nebulon-B starts intact at Max_Speed 2.2");
    const auto* squadron = durability_of(*published[0], 5);
    expect(squadron == nullptr, "a squadron has no durability block");

    // Tick 0 destroyed the engine and scratched weapon 0: speed x 0.4, weapons still fire.
    const auto* nebulon = durability_of(*published[1], 1);
    expect(nebulon != nullptr, "the Nebulon-B is durable");
    if (nebulon == nullptr) return;
    const auto slowed = math::multiply(decimal("2.2"), table.rules.engines_disabled_speed).value();
    expect(!nebulon->engines_online && nebulon->max_speed_factor == decimal("0.4") && nebulon->max_speed == slowed,
           "engine destroyed: max speed 2.2 x 0.4");
    expect(nebulon->hull == units(5400), "hardpoint damage never reaches the hull");
    expect(nebulon->hardpoints[4].state == State::destroyed && !nebulon->hardpoints[4].enabled, "the engine is destroyed");
    expect(nebulon->hardpoints[0].state == State::intact && nebulon->hardpoints[0].enabled
               && nebulon->hardpoints[0].health == units(190),
           "weapon 0 at 190 of 390 is intact and enabled");

    nebulon = durability_of(*published[2], 1);
    expect(nebulon != nullptr && nebulon->hardpoints[0].state == State::damaged && nebulon->hardpoints[0].enabled,
           "weapon 0 at 90 of 390 is damaged and still fires");
    const auto* acclamator = durability_of(*published[2], 2);
    expect(acclamator != nullptr && !acclamator->launch_ready && acclamator->hardpoints[7].state == State::destroyed
               && acclamator->engines_online,
           "fighter bay destroyed: the Acclamator can no longer launch");
    const auto* station = durability_of(*published[2], 4);
    expect(station != nullptr && !station->shields_online && station->launch_ready, "shield generator destroyed: shield off");

    // Tick 2 destroyed weapon 0: it may not fire; the other three still may.
    nebulon = durability_of(*published[3], 1);
    expect(nebulon != nullptr && nebulon->hardpoints[0].state == State::destroyed && !nebulon->hardpoints[0].enabled
               && nebulon->hardpoints[1].enabled && nebulon->hardpoints[2].enabled && nebulon->hardpoints[3].enabled,
           "weapon 0 destroyed: firing disabled on it alone");
    const auto* corellian = durability_of(*published[3], 3);
    expect(corellian != nullptr && corellian->hull == units(1125) && corellian->hardpoints[0].enabled,
           "the rejected corvette hit changed nothing");

    // WFO-23: tick 3 hull damage follows that frame's pre-fire service; drag is due next frame.
    acclamator = durability_of(*published[4], 2);
    expect(acclamator != nullptr && acclamator->hull == units(1000) && acclamator->hardpoints[0].health == units(210),
           "the later hull command leaves hardpoint drag for the next pre-fire service");

    // Tick 4 killed it; tick 5's orders for it and on it are rejected.
    expect(durability_of(*published[5], 2) == nullptr && published[5]->instances().size() == 4,
           "the dead Acclamator left the snapshot");
}

void test_fixture(const std::filesystem::path& fixtures) {
    const auto table = read_table(fixtures / "tactical-durability.table.csv");
    expect(table.has_value(), "the durability table reads");
    if (!table) return;
    expect(*table == foc_table(), "the oracle table is the FoC-shaped table");
    std::ifstream file(fixtures / "tactical-durability.eawr-replay", std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto replay = tactical::parse_replay(bytes, "tactical-durability.eawr-replay");
    expect(static_cast<bool>(replay), "the durability replay parses");
    if (!replay) {
        std::cerr << replay.error().message << '\n';
        return;
    }
    const auto written = tactical::write_replay(replay.value());
    expect(written && written.value() == bytes, "the replay writes back byte for byte");

    const auto golden = [&](const std::string& suffix) {
        auto rows = lines(fixtures / ("tactical-durability." + suffix));
        if (!rows.empty()) rows.erase(rows.begin());
        return rows;
    };
    const auto hashes = golden("hashes.csv");
    const auto snapshots = golden("snapshots.csv");
    const auto events = golden("events.csv");
    std::optional<Run> first;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        for (const bool scramble : {false, true}) {
            auto session = tactical::TacticalSession::from_replay(replay.value(), {}, *table);
            expect(static_cast<bool>(session), "the durability session replays");
            if (!session) return;
            const auto result = run(std::move(session).value(), replay.value().final_tick_count, workers, scramble);
            expect(result.has_value(), "every step succeeds");
            if (!result) return;
            const auto label = " (" + std::to_string(workers) + " workers" + (scramble ? ", scrambled)" : ")");
            expect(result->hashes == hashes, "state hashes match the oracle" + label);
            expect(result->snapshots == snapshots, "snapshot digests match the oracle" + label);
            expect(result->events == events, "events match the oracle" + label);
            if (!first) first = result;
        }
    }
    if (first) check_consequences(*first, *table);

    // A live session fed the same commands records a replay that reproduces it.
    auto live = tactical::TacticalSession::create(replay.value().setup, {}, *table);
    expect(static_cast<bool>(live), "a live durability session starts");
    if (!live) return;
    for (const auto& command : replay.value().commands) {
        expect(static_cast<bool>(live.value().submit(command)), "live submit");
    }
    const eawr::platform::ThreadWorkerAdapter two(2);
    for (std::uint64_t tick = 0; tick < replay.value().final_tick_count; ++tick) {
        expect(static_cast<bool>(live.value().step(two)), "live step");
    }
    const auto recorded = tactical::write_replay(live.value().record());
    expect(recorded && recorded.value() == bytes, "the live recording is the fixture replay");
    expect(!hashes.empty() && hashes.back() == std::to_string(live.value().completed_tick()) + "," + live.value().state_sha256(),
           "the live session ends on the golden hash");
    expect(!live.value().durability_state(2) && live.value().durability_state(1)
               && live.value().durability_state(1)->hardpoints[4] == Fixed{} && !live.value().durability_state(5),
           "durability_state reports live durable units only");

    // Without the table the same replay runs: damage is rejected and every unit lives.
    auto blind = tactical::TacticalSession::from_replay(replay.value());
    expect(static_cast<bool>(blind), "the replay runs without a durability table");
    if (!blind) return;
    const auto blind_run = run(std::move(blind).value(), replay.value().final_tick_count, 1, false);
    expect(blind_run && blind_run->published.back()->instances().size() == 5, "no unit dies without a table");
}

} // namespace

int main(const int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: tactical_durability_tests <fixture directory>\n";
        return 2;
    }
    test_validation();
    test_many_hardpoints();
    test_event_hardpoint_encoding();
    test_rules();
    test_zero_health_recovery();
    test_service();
    test_last_hardpoint();
    test_repair();
    test_largest_health();
    test_zero_health_weapon();
    test_fixture(argv[1]);
    if (failures != 0) {
        std::cerr << failures << " durability contract(s) failed\n";
        return 1;
    }
    std::cout << "durability contracts passed\n";
    return 0;
}
