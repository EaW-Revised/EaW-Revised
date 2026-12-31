#include "station_upgrade_fixtures.hpp"
#include "eawr/presentation/ui/world_ui.hpp"
#include "eawr/sim/tactical/session.hpp"
#include <optional>
#include <vector>
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/combat_modifiers.hpp"
#include "station_allocations.hpp"
#include <algorithm>
#include <array>
#include <iostream>
#include <string>

namespace station_upgrade_test_support {
class ProductionExecutor final : public eawr::sim::PartitionExecutor {
public:
    mutable std::size_t command_phases{};
    std::size_t worker_count() const noexcept override { return 1; }
    eawr::core::Result<void> execute(std::size_t count, const std::function<void(std::size_t)>& partition) const override {
        for (std::size_t slot = 0; slot < count; ++slot) partition(slot);
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<void> execute_phase(std::string_view phase, std::size_t count,
        const std::function<void(std::size_t)>& partition) const override {
        if (phase.starts_with("command-")) ++command_phases;
        allocation_probe::enabled = phase == "production-counts" || phase == "upgrade-profiles";
        const auto result = execute(count, partition);
        allocation_probe::enabled = false;
        return result;
    }
};
// WPR-57: the holder at `index` becomes the only station type that lists `upgrade`, so losing it loses the upgrade.
t::TacticalSetup setup_without_rehoming(t::EconomyRules& rules, const std::size_t index, const t::TypeId upgrade) {
    auto start = setup();
    start.units[index].type_id = 41;
    for (auto& menu : rules.menus) if (menu.station != 41)
        std::erase_if(menu.options, [&](const auto& item) { return item.type == upgrade; });
    return start;
}
void test_staged_source_removal() {
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool scramble : {false, true}) {
        auto world = create(); if (!world) return;
        expect(static_cast<bool>(world->stage_remove(2)), "remove alternative holder before research");
        expect(static_cast<bool>(world->submit(buy(0, 1, 0, 1, 90))), "staged source buy submits");
        through(*world, 3);
        if (scramble) world->scramble_storage_for_testing();
        expect(static_cast<bool>(world->stage_remove(1)), "staged source removes");
        const auto born = world->stage_spawn({0, 10, 1, {}, m::identity_quat(), {}});
        expect(static_cast<bool>(born), "birth after staged source removal succeeds");
        if (!born) return;
        const auto before = world->durability_state(born.value());
        expect(before && before->hull == whole(100) && before->shields == whole(100),
            "WPR-55: staged source removal updates bonuses before the next birth");
        expect(static_cast<bool>(world->submit({{3, 1, 1}, {born.value()}, t::DamagePayload{whole(20)}})),
            "damage after staged source removal submits");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto tick = world->step(executor);
        expect(static_cast<bool>(tick), "staged removal damage tick succeeds");
        expect(world->durability_state(born.value())->shields == whole(80),
            "WPR-55: removed source cannot absorb the next birth's damage");
        expect(world->durability_state(3)->hull == whole(100), "WPR-51: existing units lose removed bonuses");
    }
    auto rules = economy();
    for (auto& menu : rules.menus) for (auto& item : menu.options) item.requirements.current_allies.reset();
    const auto start = setup_without_rehoming(rules, 1, 92);
    auto made = t::TacticalSession::create(start, {}, durability(), {}, std::nullopt, {}, {}, {}, rules);
    expect(static_cast<bool>(made), "staged removal session creates"); if (!made) return;
    auto world = std::optional<t::TacticalSession>{std::move(made).value()};
    expect(static_cast<bool>(world->submit(buy(0, 1, 0, 1, 90))), "weak retained source submits");
    expect(static_cast<bool>(world->submit(buy(0, 2, 0, 2, 92))), "strong removable source submits");
    through(*world, 3);
    expect(static_cast<bool>(world->stage_remove(2)), "strong source removes");
    for (unsigned birth = 0; birth < 8; ++birth) {
        const auto born = world->stage_spawn({0, 10, 1, {}, m::identity_quat(), {}});
        expect(born && world->durability_state(born.value())->hull == whole(125),
            "WPR-51: staged removal falls back to the surviving category winner");
    }
    ProductionExecutor executor;
    through(*world, 4);
    expect(static_cast<bool>(world->stage_remove(4)), "non-source removes");
    const auto born = world->stage_spawn({0, 10, 1, {}, m::identity_quat(), {}});
    expect(born && world->durability_state(born.value())->hull == whole(125), "non-source removal retains bonuses");
    allocation_probe::count = 0;
    const auto tick = world->step(executor);
    expect(tick && tick.value().bonus_profile_evaluations == 0 && allocation_probe::count == 0,
        "WPR-55: unchanged sources keep cached births and allocation-free census");
    expect(static_cast<bool>(world->stage_remove(1)), "last source removes");
    const auto final_birth = world->stage_spawn({0, 10, 1, {}, m::identity_quat(), {}});
    expect(final_birth && world->durability_state(final_birth.value())->hull == whole(100), "last source leaves no phantom bonus");
}
void test_upgrade_holder_loss() {
    for (const bool staged : {false, true}) {
        auto world = create(); if (!world) return;
        expect(static_cast<bool>(world->stage_remove(2)), "no alternative combat holder");
        expect(static_cast<bool>(world->submit(buy(0, 1, 0, 1, 90))), "last holder upgrade submits");
        through(*world, 3);
        if (staged) {
            expect(static_cast<bool>(world->stage_remove(1)), "last holder staged removal");
        } else {
            expect(static_cast<bool>(world->submit({{3, 1, 1}, {1}, t::DamagePayload{whole(100000)}})), "last holder combat loss");
            through(*world, 4);
        }
        expect(account(*world, 1).completed.empty() && account(*world, 1).lifetime.at(90) == 1,
            "WPR-57: no home destroys held source but preserves historical build count");
        expect(world->durability_state(3)->hull == whole(100) && world->durability_state(3)->shields == whole(100),
            "WPR-51/57: no home clamps existing durability maxima");
    }
}
// WPR-57 (#1016): in a skirmish whose side has several stations, a held upgrade moves to a live allied holder that lists it for
// the upgrade owner's faction, whatever that ally's own faction. Its bonus continues; without such a holder it is lost.
void test_skirmish_upgrade_rehoming() {
    enum class Case { ally, player_order, unlisted, enemy_only, unplayable };
    for (const auto scenario : {Case::ally, Case::player_order, Case::unlisted, Case::enemy_only, Case::unplayable}) for (const bool staged : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto start = setup();
            auto rules = economy();
            // 2: an ally of another faction; 6: a second station of that ally; 7: a second station of the owner.
            if (scenario == Case::unlisted) {
                start.units[1].type_id = 41;
                for (auto& menu : rules.menus) if (menu.station == 41 && menu.faction == 100)
                    std::erase_if(menu.options, [](const auto& item) { return item.type == 90; });
            }
            if (scenario == Case::enemy_only) start.units[1].owner = 4;
            // The ally stays allied but has no economy row, like a side nobody plays.
            if (scenario == Case::unplayable) std::erase_if(rules.players, [](const auto& row) { return row.player == 2; });
            if (scenario == Case::player_order) {
                start.units[1].type_id = 10;
                start.units.push_back({6, 40, 2, {}, m::identity_quat(), {}});
                start.units.push_back({7, 40, 1, {}, m::identity_quat(), {}});
            }
            auto made = t::TacticalSession::create(start, {}, durability(), {}, std::nullopt, {}, {}, {}, rules);
            expect(static_cast<bool>(made), "WPR-57: several-station skirmish creates");
            if (!made) { std::cerr << made.error().message << '\n'; return; }
            auto world = std::move(made).value();
            expect(static_cast<bool>(world.submit(buy(0, 1, 0, 1, 90))), "WPR-57: rehoming upgrade submits");
            expect(static_cast<bool>(world.submit(buy(0, 1, 1, 1, 91))), "WPR-57: level-up submits");
            eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            const auto advance = [&](const std::uint64_t tick) {
                while (world.completed_tick() < tick) {
                    const auto stepped = world.step(executor);
                    expect(static_cast<bool>(stepped), "WPR-57: rehoming battle steps");
                    if (!stepped) return false;
                    hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
                }
                return true;
            };
            if (!advance(3)) return;
            expect(account(world, 1).completed.size() == 1 && account(world, 1).completed.front().station == 1
                && world.durability_state(3)->hull == whole(125), "WPR-57: the first station holds the upgrade");
            const auto object = account(world, 1).completed.empty() ? 0 : account(world, 1).completed.front().object;
            if (staged) expect(static_cast<bool>(world.stage_remove(1)), "WPR-57: holder stages removal");
            else expect(static_cast<bool>(world.submit({{3, 1, 2}, {1}, t::DamagePayload{whole(100000)}})), "WPR-57: holder dies");
            if (!staged && !advance(4)) return;
            const auto& held = account(world, 1).completed;
            if (scenario != Case::ally && scenario != Case::player_order) {
                expect(held.empty() && world.durability_state(3)->hull == whole(100),
                    "WPR-57: without a listing ally the upgrade and its bonus are lost");
            } else {
                const eawr::sim::EntityId home = scenario == Case::ally ? 2 : 7;
                expect(held.size() == 1 && held.front().type == 90 && held.front().station == home && held.front().object == object,
                    "WPR-57: the same upgrade object moves to the first listing station of the first allied player in the list");
                expect(world.durability_state(3)->hull == whole(125), "WPR-57: its bonus continues without a gap");
            }
            expect(account(world, 1).lifetime.at(90) == 1, "WPR-57: moving is not another purchase");
            if (!advance(8)) return;
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "WPR-57: rehoming agrees on 1/2/4/8 workers");
        }
    }
}
// WPR-87: a destroyed tech card costs its owner one level. A card that moves costs nothing, and allies keep theirs.
void test_tech_card_loss() {
    enum class Case { lost, moved, plain };
    for (const auto scenario : {Case::lost, Case::moved, Case::plain}) for (const bool staged : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto rules = economy();
            rules.upgrades.back().loss_lowers_tech = scenario != Case::plain;
            const auto start = scenario == Case::moved ? setup() : setup_without_rehoming(rules, 0, 94);
            auto made = t::TacticalSession::create(start, {}, durability(), {}, std::nullopt, {}, {}, {}, rules);
            expect(static_cast<bool>(made), "WPR-87: tech card battle creates");
            if (!made) { std::cerr << made.error().message << '\n'; return; }
            auto world = std::move(made).value();
            expect(static_cast<bool>(world.submit(buy(0, 1, 0, 1, 94))), "WPR-87: tech card submits");
            eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            const auto advance = [&](const std::uint64_t tick) {
                while (world.completed_tick() < tick) {
                    const auto stepped = world.step(executor);
                    expect(static_cast<bool>(stepped), "WPR-87: tech card battle steps");
                    if (!stepped) return false;
                    hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
                }
                return true;
            };
            if (!advance(3)) return;
            expect(account(world, 1).completed.size() == 1 && account(world, 1).tech_level == 2
                && account(world, 3).tech_level == 2 && account(world, 2).tech_level == 1,
                "WPR-22: the card raises its buyer and the ally of the same faction");
            if (staged) expect(static_cast<bool>(world.stage_remove(1)), "WPR-87: holder stages removal");
            else expect(static_cast<bool>(world.submit({{3, 1, 1}, {1}, t::DamagePayload{whole(100000)}})), "WPR-87: holder dies");
            if (!advance(8)) return;
            expect(account(world, 1).completed.size() == (scenario == Case::moved ? 1U : 0U)
                && account(world, 1).tech_level == (scenario == Case::lost ? 1U : 2U),
                "WPR-87: only a destroyed card that authors the loss lowers its owner's level, once");
            expect(account(world, 3).tech_level == 2 && account(world, 2).tech_level == 1 && account(world, 4).tech_level == 1,
                "WPR-87: nobody else loses a level");
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "WPR-87: tech loss agrees on 1/2/4/8 workers");
        }
    }
    // WPR-22 step 5: allies at different levels all take the buyer's level plus one.
    for (const std::uint32_t ally : {0U, 2U, 3U}) {
        auto rules = economy();
        rules.players[2].start_tech = ally;
        auto world = create(rules); if (!world) return;
        expect(static_cast<bool>(world->submit(buy(0, 1, 0, 1, 94))), "WPR-22: unequal tech card submits");
        through(*world, 3);
        expect(account(*world, 1).tech_level == 2 && account(*world, 3).tech_level == 2,
            "WPR-22: completion sets the ally to the buyer's new level");
    }
    // A next level destroys the card before it, which costs a level, and then raises from there.
    auto rules = economy();
    rules.upgrades.front().increments_tech = true;
    rules.upgrades.front().loss_lowers_tech = true;
    auto world = create(rules); if (!world) return;
    expect(static_cast<bool>(world->submit(buy(0, 1, 0, 1, 90))), "WPR-87: first level submits");
    through(*world, 3);
    expect(account(*world, 1).tech_level == 2, "WPR-22: the first level raises tech");
    expect(static_cast<bool>(world->submit(buy(3, 1, 1, 1, 93))), "WPR-87: next level submits");
    through(*world, 6);
    expect(account(*world, 1).completed.size() == 1 && account(*world, 1).tech_level == 2 && account(*world, 3).tech_level == 2,
        "WPR-22/87: the replaced card's loss comes before the new card's increment");
}
void test_respawn_inherits_upgrade() {
    auto rules = economy();
    rules.pads.respawn = {{10, 2}};
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto world = create(rules); if (!world) return;
        expect(static_cast<bool>(world->submit(buy(0, 1, 0, 1, 90))), "respawn bonus purchase submits");
        expect(static_cast<bool>(world->submit({{3, 1, 1}, {3},
            t::DamagePayload{whole(1000), t::attack_hull}})), "respawn bonus death submits");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        for (std::uint64_t tick = 0; tick < 6; ++tick) {
            const auto stepped = world->step(executor);
            expect(static_cast<bool>(stepped), "respawn with retained upgrade steps");
            if (!stepped) return;
            const auto hash = world->state_sha256();
            if (workers == 1) reference.push_back(hash);
            else expect(hash == reference[tick], "respawn upgrade hashes match at 1/2/4/8 workers");
            if (tick == 5) {
                const auto units = world->units();
                const auto born = std::find_if(units.begin(), units.end(), [](const auto& unit) {
                    return unit.entity_id > 5 && unit.type_id == 10 && unit.owner == 1;
                });
                expect(born != units.end(), "WHZ-52 ordinary replacement retains owner at its due frame");
                if (born == units.end()) return;
                const auto health = world->durability_state(born->entity_id);
                expect(health && health->hull == whole(125) && health->shields == whole(125)
                    && health->hardpoints[0] == whole(125), "WPR-51 respawn receives held bonuses on its birth frame");
                expect(stepped.value().bonus_profile_evaluations == 0,
                    "WPR-55 respawn reads cached bonuses without rebuilding source profiles");
            }
        }
    }
}
// The per-tick production recount (count_owned) against a plain oracle through live ownership changes.
void test_census_recount() {
    auto rules = economy();
    for (auto& menu : rules.menus) {
        menu.options.front().requirements.current_player = 100;
        menu.options.front().requirements.current_allies = 100;
    }
    rules.pads.neutral = 4;
    rules.pads.capture = {{41, whole(100), whole(1), {100, 200}, false, true, false}};
    rules.pads.influence = {{41, false}};
    auto initial = setup();
    const m::Vec3 remote{whole(1000), {}, {}};
    initial.units.push_back({6, 41, 4, remote, m::identity_quat(), {}});
    initial.units.push_back({7, 10, 3, remote, m::identity_quat(), {}});
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto made = t::TacticalSession::create(initial, {}, durability(), {}, std::nullopt, {}, {}, {}, rules);
        expect(static_cast<bool>(made), "recount fixture creates");
        if (!made) return;
        auto world = std::move(made).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (unsigned sequence = 0; sequence < 6; ++sequence) expect(static_cast<bool>(world.submit(buy(0, 1, sequence, 1, 10))), "recount buy submits");
        expect(static_cast<bool>(world.submit(buy(0, 2, 0, 2, 10))), "allied key buy submits");
        expect(static_cast<bool>(world.submit({{15, 2, 1}, {4}, t::DamagePayload{whole(10000)}})), "recount lethal damage submits");
        expect(world.ownership_census_matches_recount_for_testing(executor), "recount matches oracle before the first tick");
        for (unsigned tick = 0; tick < 100; ++tick) {
            if (tick == 10) expect(static_cast<bool>(world.stage_remove(5)), "recount: unit removed between ticks");
            if (tick == 20) for (const auto owner : {1U, 2U, 3U}) expect(static_cast<bool>(world.stage_spawn({0, 10, owner, {}, m::identity_quat(), {}})), "recount: allied units spawned between ticks");
            if (tick == 40) expect(static_cast<bool>(world.stage_remove(7)), "recount: capture influence removed");
            if (tick == 50) {
                const auto saved = world.save_checkpoint_state();
                expect(static_cast<bool>(saved), "recount checkpoint saves");
                if (!saved) return;
                auto restored = t::TacticalSession::from_replay(world.record(), {}, durability(), {}, std::nullopt, {}, {}, {}, rules);
                expect(static_cast<bool>(restored), "recount restore fixture creates");
                if (!restored) return;
                const auto loaded = restored.value().load_checkpoint_state(saved.value());
                expect(static_cast<bool>(loaded), "recount checkpoint restores");
                if (!loaded) return;
                expect(restored.value().state_sha256() == world.state_sha256(), "restore retains canonical state");
                world = std::move(restored).value();
            }
            expect(world.ownership_census_matches_recount_for_testing(executor), "recount matches before stepping staged changes or restored state");
            const auto stepped = world.step(executor); expect(static_cast<bool>(stepped), "recount tick steps"); if (!stepped) return;
            expect(world.ownership_census_matches_recount_for_testing(executor), "recount matches after every tick through births, deaths, transfers and restore");
            if (tick == 15) expect(!world.unit_state(4), "recount fixture exercises combat death");
            if (tick == 35) expect(world.unit_state(6) && world.unit_state(6)->owner == 3, "recount fixture captures neutral key for an allied owner");
            if (tick == 99) expect(world.unit_state(6) && world.unit_state(6)->owner == 4, "recount fixture returns captured key to neutral");
            const auto hash = world.state_sha256();
            if (workers == 1) reference.push_back(hash);
            else expect(hash == reference[tick], "recount transitions and restore agree at 1/2/4/8 workers");
        }
    }
}
void test_production_work() {
    auto rules = economy();
    for (auto& menu : rules.menus) menu.options.front().requirements.current_player = 100;
    auto world = create(rules); if (!world) return;
    for (unsigned sequence = 0; sequence < 12; ++sequence) expect(static_cast<bool>(world->submit(buy(0, 1, sequence, 1, 10))), "batch buy submits");
    ProductionExecutor executor; allocation_probe::count = 0;
    auto first = world->step(executor); expect(static_cast<bool>(first), "batch buys step"); if (!first) return;
    expect(first.value().production_census_visits == 2 * setup().units.size(), "WPR-55: twelve buys share one command census and one queue census");
    for (unsigned tick = 1; tick < 15; ++tick) {
        const auto next = world->step(executor); expect(static_cast<bool>(next), "active queue steps"); if (!next) return;
        expect(next.value().production_census_visits == setup().units.size(), "WPR-55: active queues visit each survivor once");
    }
    expect(allocation_probe::count == 0, "WPR-55: production partitions allocate no census nodes");
    auto unlimited = create(); if (!unlimited) return;
    expect(static_cast<bool>(unlimited->submit(buy(0, 1, 0, 1, 10))), "unlimited buy submits");
    const auto uncounted = unlimited->step(executor);
    expect(uncounted && uncounted.value().production_census_visits == 0, "WPR-55: unconstrained buys and queues need no census");
    auto upgraded = create(); if (!upgraded) return;
    expect(static_cast<bool>(upgraded->submit(buy(0, 1, 0, 1, 90))), "bonus budget buy submits");
    allocation_probe::count = 0;
    bool evaluated = false;
    for (unsigned tick = 0; tick < 4; ++tick) {
        const auto next = upgraded->step(executor); expect(static_cast<bool>(next), "bonus budget steps"); if (!next) return;
        evaluated = evaluated || next.value().bonus_profile_evaluations != 0;
    }
    expect(evaluated && allocation_probe::count == 0, "WPR-55: source profiles evaluate without per-unit category allocation");
    for (unsigned birth = 0; birth < 8; ++birth) {
        const auto spawned = upgraded->stage_spawn({0, 10, 1, {}, m::identity_quat(), {}});
        expect(spawned && upgraded->durability_state(spawned.value())->hull == whole(125), "WPR-55: repeated births receive cached bonuses");
        const auto next = upgraded->step(executor);
        expect(next && next.value().bonus_profile_evaluations == 0, "WPR-55: repeated births never rebuild source profiles");
    }
}
// #13333: exercise the same live snapshot and unmodified type profile as cards and bars.
static void test_hero_display_health() {
    namespace ui = eawr::presentation::ui;
    auto initial = setup();
    initial.units.erase(initial.units.begin() + 1); // One source at battle start.
    auto health = durability();
    auto& ship = health.profiles.front();
    ship.destroyed_with_hardpoints = true;
    auto content = economy();
    content.command_bonuses = {{40, 0, {0, {10}, {decimal("-0.1"), {}, {}, {}, {}, {}}}, 0, false, false, {}, {}}};
    auto created = t::TacticalSession::create(initial, {}, health, {}, std::nullopt, {}, {}, {}, content);
    expect(static_cast<bool>(created), "hero display session creates");
    if (!created) return;
    auto& world = created.value();
    const auto check = [&](Fixed current, Fixed maximum, int level) {
        const auto snapshot = world.snapshot();
        const auto instances = snapshot->instances();
        const auto found = std::find_if(instances.begin(), instances.end(), [](const auto& unit) { return unit.entity_id == 3; });
        if (found == instances.end() || !found->durability || found->durability->hardpoints.size() != 1) {
            expect(false, "hero recipient publishes hull and hardpoint");
            return;
        }
        const auto& body = *found->durability;
        const auto& point = body.hardpoints.front();
        expect(body.hull == current && body.max_hull == maximum
            && point.health == current && point.max_health == maximum, "hero-adjusted snapshot and tooltip inputs");
        const float fraction = ui::display_health(body, &ship);
        expect(ui::bar_level(fraction) == level && (level != 10 || fraction == 1.0F),
            "hero-adjusted card and bar use the live maximum");
    };
    const auto reduced = m::multiply(whole(100), decimal("0.9")).value();
    check(reduced, reduced, 10);
    expect(static_cast<bool>(world.stage_remove(1)), "hero leaves battle");
    check(reduced, whole(100), 9); // WHE-19: removing a malus does not heal.
}

void test_hero_command_ledger() {
    test_hero_display_health();
    auto content = economy();
    content.command_bonuses = {
        {40, 0, {3, {10, 40}, {decimal("0.25"), {}, decimal("0.25"), decimal("0.25"), {}, {}}}, 0, false, false, {}, {}},
        {41, 0, {3, {10}, {decimal("0.5"), {}, {}, {}, {}, {}}}, 0, false, false, {}, {}},
        {41, 1, {4, {10}, {decimal("0.25"), {}, {}, {}, {}, {}}}, 0, false, false, {}, {}},
    };
    auto initial = setup();
    initial.units.erase(initial.units.begin(), initial.units.begin() + 2);
    auto health = durability();
    health.profiles[0].max_shields = {};
    auto created = t::TacticalSession::create(initial, {}, health, {}, std::nullopt, {}, {}, {}, content);
    expect(static_cast<bool>(created), "WHE-53: recipient-first world creates");
    if (!created) return;
    auto world = std::move(created).value();
    expect(static_cast<bool>(world.submit({{0, 1, 0}, {3}, t::DamagePayload{whole(20)}})), "damage hull before command source");
    expect(static_cast<bool>(world.submit({{0, 1, 1}, {3}, t::DamagePayload{whole(20), 0}})), "damage hardpoint before command source");
    through(world, 1);
    const auto before = *world.durability_state(3);
    const auto source = world.stage_spawn({0, 40, 1, {whole(50000), {}, {}}, m::identity_quat(), {}});
    expect(static_cast<bool>(source), "WHE-15/53: distant source stages after recipients");
    if (!source) return;
    const auto raised = *world.durability_state(3);
    expect(raised.hull == Fixed::from_raw(before.hull.raw() + whole(25).raw())
        && raised.hardpoints[0] == m::multiply(before.hardpoints[0], decimal("1.25")).value(),
        "WHE-18: hull gains maximum delta and damaged hardpoints scale");
    expect(raised.energy == whole(125) && raised.shields == whole(0),
        "WHE-18: powered energy gains; unshielded ship gains no shield");
    expect(world.durability_state(4)->hull == whole(125) && world.durability_state(5)->hull == whole(100),
        "WHE-13: all allies qualify and enemy does not");
    expect(world.durability_state(source.value())->hull == whole(1000),
        "WHE-53: source creation self gate defaults off despite matching type");
    const auto next = world.stage_spawn({0, 10, 2, {}, m::identity_quat(), {}});
    expect(next && world.durability_state(next.value())->hull == whole(125),
        "WHE-11: source-first newly created recipient qualifies");
    const auto stronger = world.stage_spawn({0, 41, 1, {}, m::identity_quat(), {}});
    expect(stronger && world.durability_state(4)->hull == whole(175),
        "WHE-17: largest same category and sum distinct categories");
    if (!stronger) return;
    expect(static_cast<bool>(world.stage_remove(stronger.value())), "WHE-12: stronger source is removed");
    expect(world.durability_state(4)->hull == whole(125),
        "WHE-19: removing stronger source reveals the retained weaker contribution");
    expect(static_cast<bool>(world.stage_remove(source.value())), "WHE-12: final source is removed");
    expect(world.durability_state(4)->hull == whole(100) && world.durability_state(4)->energy == whole(100),
        "WHE-19: final source removal clamps current hull and energy");

    content.command_bonuses = {{40, 0, {0, {10}, {decimal("0.25"), {}, {}, {}, {}, {}}}, 200, false, false, {}, {}}};
    auto faction = t::TacticalSession::create(setup(), {}, durability(), {}, std::nullopt, {}, {}, {}, content);
    expect(faction && faction.value().durability_state(3)->hull == whole(100)
        && faction.value().durability_state(4)->hull == whole(125) && faction.value().durability_state(5)->hull == whole(125),
        "WHE-13: exact faction replaces allied eligibility");

    content.command_bonuses = {{40, 0, {0, {10}, {decimal("-0.25"), {}, {}, {}, {}, {}}}, 0, false, false, {}, {}}};
    auto negative = t::TacticalSession::create(initial, {}, health, {}, std::nullopt, {}, {}, {}, content);
    expect(static_cast<bool>(negative), "WHE-55: negative command content creates");
    if (!negative) return;
    const auto loss = negative.value().stage_spawn({0, 40, 1, {}, m::identity_quat(), {}});
    expect(loss && negative.value().durability_state(3)->hull == whole(75), "WHE-55: negative category survives aggregation");
    if (loss) {
        expect(static_cast<bool>(negative.value().stage_remove(loss.value())), "negative source removed");
        expect(negative.value().durability_state(3)->hull == whole(75),
            "WHE-19: removing a negative bonus raises maximum without healing current hull");
    }
    ProductionExecutor budget;
    for (unsigned tick = 0; tick < 8; ++tick)
        expect(static_cast<bool>(negative.value().step(budget)), "idle command budget fixture steps");
    expect(budget.command_phases == 0, "WHE-53: stationary ticks perform no command discovery or application phases");

    content.command_bonuses = {{40, 0, {0, {10}, {decimal("0.25"), {}, decimal("0.25"), {}, {}, {}}}, 0, false, false, {}, {}}};
    auto carried_setup = setup();
    carried_setup.units[0].type_id = 41;
    carried_setup.units[1].type_id = 41;
    content.heroes = {{10, 41, {{40, true, false}}}};
    health.profiles[0].powered = false;
    auto carried = t::TacticalSession::create(carried_setup, {}, health, {}, std::nullopt, {}, {}, {}, content);
    expect(static_cast<bool>(carried), "contained source fixture creates");
    if (!carried) return;
    expect(static_cast<bool>(carried.value().submit(buy(0, 1, 0, 1, 10))), "buy contained source company");
    expect(static_cast<bool>(carried.value().submit({{22, 1, 1}, {}, t::ReinforcePayload{10, {whole(2000), {}, {}}}})),
        "reinforce contained source company");
    through(carried.value(), 24);
    expect(carried.value().durability_state(3)->hull == whole(125)
        && carried.value().durability_state(3)->energy == whole(100),
        "WHE-41: contained source applies; unpowered recipient ignores energy bonus");
    if (carried) {
        const auto live = carried.value().units();
        const auto host = std::find_if(live.begin(), live.end(), [](const auto& unit) { return unit.purchase_type == 10; });
        expect(host != live.end(), "reinforced company has contained source host");
        if (host == live.end()) return;
        expect(static_cast<bool>(carried.value().stage_remove(host->entity_id)), "contained source host removed");
        expect(carried.value().durability_state(3)->hull == whole(100), "host loss retires contained command source");
    }
}

void test_hero_worker_determinism() {
    auto content = economy();
    content.command_bonuses = {{40, 0, {0, {10}, {decimal("0.25"), decimal("0.1"), {}, {}, decimal("0.1"), decimal("0.1")}}, 0, false, false, {}, {}}};
    std::string expected;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto created = t::TacticalSession::create(setup(), {}, durability(), {}, std::nullopt, {}, {}, {}, content);
        expect(static_cast<bool>(created), "hero deterministic fixture creates");
        if (!created) return;
        auto world = std::move(created).value();
        eawr::platform::ThreadWorkerAdapter executor(workers);
        for (unsigned tick = 0; tick < 5; ++tick) {
            if (tick == 2) expect(static_cast<bool>(world.submit({{2, 1, 0}, {1}, t::DamagePayload{whole(5000)}})), "kill first command source");
            const auto stepped = world.step(executor);
            expect(static_cast<bool>(stepped), "hero source ledger steps on each worker count");
            if (!stepped) return;
            if (tick != 2) expect(stepped.value().bonus_profile_evaluations == 0,
                "WHE-15: idle command sources perform no profile scans");
        }
        const auto hash = world.state_sha256();
        if (expected.empty()) expected = hash;
        else expect(hash == expected, "hero command source loss hashes equal on 1/2/4/8 workers");
    }
}
void test_signed_command_reduction() {
    // WPR-51/WHE-55: a purchased signed trade-off reaches both damage consumers.
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto rules = economy();
        rules.upgrades.front().bonuses = {{3, {10}, {Fixed{}, decimal("0.5"), {}, {}, decimal("-0.5"), {}}}};
        auto health = durability();
        health.profiles.front().max_shields = {};
        health.profiles.front().hardpoints.clear();
        t::CombatProfile ship; ship.type_id = 10; // Explicit orders only; no autonomous scan before research.
        ship.collision = t::CollisionBox{{whole(-1), whole(-1), whole(-1)}, {whole(1), whole(1), whole(1)}};
        t::WeaponProfile gun; gun.range = whole(1000);
        gun.cone_width = gun.cone_height = whole(360);
        gun.shot = t::ShotProfile{whole(10), t::no_type_index, whole(100), whole(1000), true, true, {}};
        ship.weapons = {gun};
        t::CombatTable combat; combat.profiles = {ship};
        auto start = setup();
        start.units.erase(start.units.begin() + 3); // keep only one allied recipient and its enemy
        start.units.back().position.x = whole(10);
        auto created = t::TacticalSession::create(start, std::vector<t::SensorProfile>{{10, whole(1000)}}, health, {}, std::nullopt, combat, {}, {}, rules);
        expect(static_cast<bool>(created), "signed upgrade session creates without aborting");
        if (!created) { std::cerr << created.error().message << '\n'; return; }
        auto world = std::move(created).value();
        expect(static_cast<bool>(world.submit(buy(0, 1, 0, 1, 90))), "signed trade-off purchase submits");
        expect(static_cast<bool>(world.submit({{4, 1, 1}, {3}, t::AttackPayload{5}})), "upgraded shooter attacks");
        expect(static_cast<bool>(world.submit({{4, 4, 0}, {5}, t::AttackPayload{3}})), "enemy attacks negative defense");
        expect(static_cast<bool>(world.submit({{5, 1, 2}, {3}, t::StopPayload{}})), "upgraded shooter stops after one ready shot");
        expect(static_cast<bool>(world.submit({{5, 4, 1}, {5}, t::StopPayload{}})), "enemy stops after one ready shot");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 12; ++tick) {
            const auto stepped = world.step(executor);
            expect(static_cast<bool>(stepped), "signed trade-off steps");
            if (!stepped) return;
            hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
        }
        expect(world.durability_state(5)->hull == whole(85), "positive upgrade damage multiplies by 1+total");
        expect(world.durability_state(3)->hull == whole(85), "negative-only defense multiplies incoming damage by 1-total");
        if (workers == 1) reference = hashes;
        else expect(hashes == reference, "signed upgrades agree on 1/2/4/8 workers");
    }
    // Negative-only maxima and speed remain bounded after distinct categories add.
    auto rules = economy();
    const t::CombatBonuses penalty{whole(-2), whole(-2), whole(-2), whole(-2), {}, whole(-2)};
    rules.upgrades.front().bonuses = {{3, {10}, penalty}, {4, {10}, penalty}};
    t::MotionTable movement;
    movement.rules.arc_degrees = whole(45); movement.rules.expansion_distance = whole(1);
    movement.profiles = {{10, whole(10), whole(1), whole(1), whole(10), whole(1)}};
    auto created = t::TacticalSession::create(setup(), {}, durability(), movement, std::nullopt, {}, {}, {}, rules);
    expect(static_cast<bool>(created), "negative maxima and speed session creates");
    if (!created) return;
    auto world = std::optional<t::TacticalSession>{std::move(created).value()};
    expect(static_cast<bool>(world->submit(buy(0, 1, 0, 1, 90))), "negative-only upgrade buys");
    through(*world, 4);
    const auto state = world->durability_state(3);
    const auto floor_factor = m::add(whole(1), decimal("-0.99")).value();
    expect(state && state->hull == m::multiply(whole(100), floor_factor).value()
        && state->shields == whole(0) && state->energy == whole(0), "negative maxima use consumer floors after reduction");
    expect(static_cast<bool>(world->submit({{4, 1, 1}, {3}, t::MovePayload{{whole(100), {}, {}}}})), "negative speed move submits");
    through(*world, 5);
    const auto motion = world->motion_state(3);
    expect(motion && !motion->nodes.empty(), "negative speed produces a bounded forward path");
    if (motion) for (const auto& node : motion->nodes)
        expect(node.speed >= whole(0) && node.speed <= m::multiply(whole(10), floor_factor).value(),
            "negative speed uses the post-reduction floor");

    for (const bool shared : {false, true}) for (const bool staged : {false, true}) {
        std::vector<std::string> lifecycle_reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto content = economy();
            content.upgrades.front().bonuses = {{3, {10}, {decimal("-0.25"), {}, {}, {}, {}, {}}}};
            if (shared) content.command_bonuses = {{40, 0, {4, {10}, {decimal("0.25"), {}, {}, {}, {}, {}}}, 0, false, false, {}, {}}};
            auto health = durability(); health.profiles.front().max_shields = {};
            const auto start = setup_without_rehoming(content, 0, 90);
            auto made = t::TacticalSession::create(start, {}, health, {}, std::nullopt, {}, {}, {}, content);
            expect(static_cast<bool>(made), "signed health lifecycle session creates");
            if (!made) return;
            auto session = std::move(made).value();
            expect(static_cast<bool>(session.submit({{0, 1, 0}, {3}, t::DamagePayload{whole(20)}})), "damage hull before signed health gain");
            expect(static_cast<bool>(session.submit(buy(0, 1, 1, 1, 90))), "signed health upgrade buys");
            eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned tick = 0; tick < 5; ++tick) {
                if (tick == 3) {
                    expect(session.durability_state(3)->hull == whole(shared ? 80 : 55), "negative health gain subtracts its signed delta from damaged hull");
                    if (staged) expect(static_cast<bool>(session.stage_remove(1)), "negative health source stages removal");
                    else expect(static_cast<bool>(session.submit({{3, 1, 2}, {1}, t::DamagePayload{whole(5000)}})), "negative health source dies in tick");
                }
                const auto stepped = session.step(executor);
                expect(static_cast<bool>(stepped), "signed health lifecycle steps");
                if (!stepped) return;
                hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
            }
            expect(session.durability_state(3)->hull == whole(shared ? 80 : 55), "removing negative health raises maximum without healing");
            const auto view = session.snapshot();
            const auto ship = std::find_if(view->instances().begin(), view->instances().end(),
                [](const auto& instance) { return instance.entity_id == 3; });
            expect(ship != view->instances().end() && ship->durability && ship->durability->max_hull == whole(shared ? 125 : 100),
                "negative health removal restores the authored maximum");
            if (workers == 1) lifecycle_reference = hashes;
            else expect(hashes == lifecycle_reference, "signed health gain/loss agrees on 1/2/4/8 workers");
        }
    }

    for (const bool negative : {false, true}) for (const bool shared : {false, true}) {
        std::vector<std::string> mixed_reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto content = economy();
            content.upgrades.front().bonuses = {{3, {10}, {decimal(negative ? "-0.25" : "0.25"), {}, {}, {}, {}, {}}}};
            content.upgrades[2].bonuses = {{5, {10}, {Fixed{}, decimal("0.1"), {}, {}, {}, {}}}};
            if (shared) content.command_bonuses = {{40, 0, {4, {10}, {decimal("0.25"), {}, {}, {}, {}, {}}}, 0, false, false, {}, {}}};
            auto health = durability(); health.profiles.front().max_shields = {};
            const auto start = setup_without_rehoming(content, 0, 90);
            auto made = t::TacticalSession::create(start, {}, health, {}, std::nullopt, {}, {}, {}, content);
            expect(static_cast<bool>(made), "mixed gain/loss health session creates");
            if (!made) return;
            auto session = std::move(made).value();
            expect(static_cast<bool>(session.submit(buy(0, 1, 0, 1, 90))), "mixed tick original health upgrade buys");
            expect(static_cast<bool>(session.submit({{3, 1, 1}, {3}, t::DamagePayload{whole(15)}})), "mixed tick recipient damaged");
            expect(static_cast<bool>(session.submit(buy(3, 1, 2, 2, 92))), "mixed tick replacement damage upgrade buys at surviving ally");
            expect(static_cast<bool>(session.submit({{5, 1, 3}, {1}, t::DamagePayload{whole(5000)}})), "mixed tick original holder dies as other upgrade completes");
            eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned tick = 0; tick < 7; ++tick) {
                if (tick == 5) {
                    const auto& before = account(session, 1);
                    expect(session.unit_state(1).has_value()
                        && std::any_of(before.completed.begin(), before.completed.end(), [](const auto& held) { return held.type == 90; })
                        && std::none_of(before.completed.begin(), before.completed.end(), [](const auto& held) { return held.type == 92; })
                        && !before.queues[1].empty() && before.queues[1].front().type == 92
                        && before.queues[1].front().complete_frame == 5,
                        "mixed tick starts with a live old holder and the new source due this frame");
                }
                const auto stepped = session.step(executor);
                expect(static_cast<bool>(stepped), "mixed gain/loss tick steps");
                if (!stepped) return;
                if (tick == 5) {
                    const auto& after = account(session, 1);
                    expect(!session.unit_state(1).has_value()
                        && std::none_of(after.completed.begin(), after.completed.end(), [](const auto& held) { return held.type == 90; })
                        && std::any_of(after.completed.begin(), after.completed.end(), [](const auto& held) { return held.type == 92; }),
                        "one step both loses the health holder and gains the damage source");
                    expect(session.durability_state(3)->hull == whole((negative ? 60 : 100) + (shared ? 25 : 0)),
                        "mixed tick immediately preserves clamp-only health loss");
                }
                hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
            }
            expect(session.durability_state(3)->hull == whole((negative ? 60 : 100) + (shared ? 25 : 0)),
                "mixed tick health loss only clamps despite simultaneous damage-source gain");
            expect(std::any_of(account(session, 1).completed.begin(), account(session, 1).completed.end(),
                [](const auto& held) { return held.type == 92; }), "mixed tick includes a completed new source");
            if (workers == 1) mixed_reference = hashes;
            else expect(hashes == mixed_reference, "mixed health-source loss/gain agrees on 1/2/4/8 workers");
        }
    }

    for (const bool staged : {false, true}) {
      std::vector<std::string> rehome_reference;
      for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto content = economy(); content.campaign = true;
        for (auto& player : content.players) player.credit_cap = whole(6000);
        content.campaign_playable_factions = {100, 200};
        content.upgrades.front().bonuses = {{3, {10, 40}, {decimal("-0.25"), {}, {}, {}, {}, {}}}};
        t::StationMenu replacement;
        replacement.station = 10; replacement.faction = 100;
        replacement.options = {option(90, t::BuildKind::upgrade, t::BuildQueue::upgrades, 2)};
        content.menus.insert(content.menus.begin(), replacement);
        auto start = setup(); start.first_free_entity_id = 6;
        start.campaign.emplace(); start.campaign->players = content.players;
        auto health = durability();
        for (auto& profile : health.profiles) profile.max_shields = {};
        auto made = t::TacticalSession::create(start, {}, health, {}, std::nullopt, {}, {}, {}, content);
        expect(static_cast<bool>(made), "campaign signed source rehome creates");
        if (!made) { std::cerr << made.error().message << '\n'; return; }
        auto session = std::move(made).value();
        expect(static_cast<bool>(session.submit(buy(0, 1, 0, 1, 90))), "campaign negative health upgrade buys");
        expect(static_cast<bool>(session.submit({{3, 1, 1}, {3}, t::DamagePayload{whole(15)}})), "campaign recipient damaged before rehome");
        expect(static_cast<bool>(session.submit({{3, 2, 0}, {2}, t::DamagePayload{whole(15)}})), "campaign excluded recipient damaged before rehome");
        if (!staged) expect(static_cast<bool>(session.submit({{4, 1, 2}, {1}, t::DamagePayload{whole(5000)}})), "campaign original holder dies");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 6; ++tick) {
            if (tick == 4) expect(session.unit_state(1).has_value()
                && account(session, 1).completed.size() == 1 && account(session, 1).completed.front().station == 1,
                "rehome tick starts with the live original holder and its applied source");
            if (staged && tick == 4) expect(static_cast<bool>(session.stage_remove(1)), "campaign original holder stages removal");
            if (staged && tick == 4) expect(!session.unit_state(1).has_value()
                && account(session, 1).completed.size() == 1 && account(session, 1).completed.front().station == 3
                && session.durability_state(3)->hull == whole(60) && session.durability_state(2)->hull == whole(735),
                "staged holder removal immediately rehomes and publishes both eligibility changes");
            const auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "campaign signed source rehome steps");
            if (!stepped) return;
            if (tick == 4) expect(!session.unit_state(1).has_value()
                && account(session, 1).completed.size() == 1 && account(session, 1).completed.front().station == 3
                && session.durability_state(3)->hull == whole(60) && session.durability_state(2)->hull == whole(735),
                "holder loss and both rehome eligibility changes publish in the same tick");
            hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
        }
        expect(account(session, 1).completed.size() == 1 && account(session, 1).completed.front().station == 3,
            "campaign source rehomes to a holder with the recipient type");
        expect(session.durability_state(3)->hull == whole(60), "new container exclusion removes negative health without healing");
        expect(session.durability_state(2)->hull == whole(735), "former container exclusion gains the signed health delta after rehome");
        if (workers == 1) rehome_reference = hashes;
        else expect(hashes == rehome_reference, "campaign signed source rehome agrees on 1/2/4/8 workers");
      }
    }

    t::CombatBonuses category{};
    t::accumulate_combat_bonus(category, {decimal("-0.5"), {}, {}, {}, {}, {}});
    t::accumulate_combat_bonus(category, {decimal("-0.25"), {}, {}, {}, {}, {}});
    expect(category[0] == decimal("-0.25"), "WHE-55: numeric largest negative wins over a more negative source");
    std::array<t::CombatBonuses, 2> categories{{
        {whole(-1), whole(-1), whole(-1), whole(-1), decimal("0.5"), whole(-1)},
        {whole(-1), whole(-1), whole(-1), whole(-1), decimal("0.5"), whole(-1)}}};
    const auto capped = t::sum_combat_bonus_categories(categories);
    expect(capped == t::CombatBonuses{decimal("-0.99"), whole(-1), whole(-1), whole(-1), decimal("0.75"), decimal("-0.99")},
        "WHE-55: caps apply after addition with the same fixed rounding as XML percentages");
}
void test_bound_production_relationships() {
    // #4985 / WPR-22/33: a producer authored only for its owner's faction group still lists for the ally.
    {
        auto rules = economy();
        auto basic = option(10, t::BuildKind::unit, t::BuildQueue::units, 2);
        rules.menus.erase(std::remove_if(rules.menus.begin(), rules.menus.end(),
            [](const t::StationMenu& menu) { return menu.faction != 100; }), rules.menus.end());
        for (auto& menu : rules.menus) { menu.options = {basic}; menu.next_level = 0; }
        expect(rules.menu(40, 200) == nullptr && rules.menu(40, 100) != nullptr
            && rules.producer_menu(40, 100, 200) == rules.menu(40, 100) && !rules.producer_menu(40, 100, 200)->options.empty(),
            "WPR-33: an ally of another faction reads the owner's menu, not an empty local lookup");
        auto world = create(rules); if (!world) return;
        expect(world->build_allowed(2, 1, 10), "WPR-33: the ally's enqueue at the owner-faction-only producer is accepted");
    }
    // WPR-22/33: effect-free research is owned production, not an unavailable ability.
    std::vector<std::string> token_reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto rules = economy();
        auto basic = option(10, t::BuildKind::unit, t::BuildQueue::units, 2);
        auto token = option(90, t::BuildKind::upgrade, t::BuildQueue::upgrades, 2);
        token.requirements.current_allies = 1;
        auto dependent = option(11, t::BuildKind::unit, t::BuildQueue::units, 2);
        dependent.requirements.prerequisites = {90};
        for (auto& menu : rules.menus) {
            menu.options = menu.faction == 100 ? std::vector{basic, token, dependent} : std::vector{basic};
            menu.next_level = 0;
        }
        t::UpgradeProfile retained;
        retained.type = 90;
        rules.upgrades = {retained};
        auto world = create(rules); if (!world) return;
        expect(world->build_allowed(1, 1, 10) && world->build_allowed(2, 1, 90)
            && !world->build_allowed(1, 2, 90) && !world->build_allowed(4, 1, 90)
            && !world->build_allowed(1, 1, 99) && !world->build_allowed(1, 1, 11),
            "WPR-33: authored owner-faction list, alliance and missing token still gate purchases");
        expect(static_cast<bool>(world->submit(buy(0, 1, 0, 1, 11))), "submit dependent before research");
        expect(static_cast<bool>(world->submit(buy(0, 1, 1, 1, 10))), "submit ordinary producer unit");
        expect(static_cast<bool>(world->submit(buy(0, 1, 2, 1, 90))), "submit effect-free research token");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 6; ++tick) {
            if (tick == 3) {
                expect(world->build_allowed(1, 1, 11) && world->build_allowed(2, 1, 11)
                    && !world->build_allowed(1, 1, 90),
                    "WPR-22/33: held token unlocks allied prerequisites and occupies its current limit");
                expect(static_cast<bool>(world->submit(buy(3, 1, 3, 1, 11))), "submit newly unlocked ship");
            }
            const auto step = world->step(executor);
            expect(static_cast<bool>(step), "pure research production steps");
            if (!step) return;
            hashes.push_back(step.value().state_sha256 + step.value().snapshot->sha256());
            if (tick < 2) {
                expect(account(*world, 1).queues[0].size() == 1 && account(*world, 1).queues[1].size() == 1,
                    "WPR-20/30: unit and effect-free research survive queue validation");
            }
            if (tick == 0) {
                expect(std::count_if(step.value().snapshot->events().begin(), step.value().snapshot->events().end(),
                    [](const auto& event) { return event.kind == t::EventKind::order_rejected
                        && event.reason == t::RejectReason::cannot_produce; }) == 1,
                    "WPR-33: only the premature dependent purchase is refused");
            }
        }
        const auto& ledger = account(*world, 1);
        expect(ledger.completed.size() == 1 && ledger.completed.front().type == 90
            && ledger.completed.front().station == 1 && ledger.completed.front().object != 0
            && ledger.lifetime.at(90) == 1 && ledger.pool == std::vector<t::TypeId>{10, 11}
            && ledger.credits == whole(5970),
            "WPR-22: effect-free token remains owned and both ships complete at authored prices");
        expect(world->durability_state(1)->hull == whole(1000) && ledger.tech_level == 1,
            "WPR-22: owning a token invents no combat bonus, station replacement or tech increment");
        if (workers == 1) token_reference = hashes;
        else expect(hashes == token_reference, "WPR-22/33: token/dependent production agrees on 1/2/4/8 workers");
    }
    const std::vector<t::SnapshotPlayer> relationships{{1, 0, false}, {2, 0, false}, {3, 0, true}};
    expect(t::players_allied(relationships, 1, 2) && t::players_allied(relationships, 1, 1)
        && !t::players_allied(relationships, 1, 3) && !t::players_allied(relationships, 1, 99),
        "WPR-33: bound neutral or absent players never become allies through numeric teams");
    for (const bool prerequisite : {false, true}) {
        auto start = setup();
        start.players[3].team_id = 0;
        start.players[3].faction_id = 300;
        start.units = {{1, 40, 1, {}, m::identity_quat(), {}},
            {5, prerequisite ? 10ULL : 90ULL, 4, {}, m::identity_quat(), {}}};
        auto rules = economy();
        if (prerequisite) for (auto& menu : rules.menus) menu.options[1].requirements.prerequisites = {10};
        t::CombatTable combat;
        combat.pad_neutral_factions = {300};
        auto created = t::TacticalSession::create(start, {}, durability(), {}, std::nullopt, combat, {}, {}, rules);
        expect(static_cast<bool>(created), "WPR-33 neutral relationship session starts");
        if (!created) continue;
        expect(created.value().build_allowed(1, 1, 90) == !prerequisite,
            "WPR-33: neutral objects neither consume allied limits nor satisfy allied prerequisites");
        expect(static_cast<bool>(created.value().submit(buy(0, 1, 0, 1, 91))), "WPR-02 level-up records");
        through(created.value(), 6);
        expect(account(created.value(), 1).tech_level == 2 && account(created.value(), 4).tech_level == 1,
            "WPR-02: station level-up excludes a neutral with a matching team");
    }
}

void test_live_station_repair() {
    // A different repair source can fill an upgrade-disabled slot before its paid service.
    for (const unsigned repair_path : {0U, 1U, 2U}) {
      const bool automatic = repair_path != 0;
      std::vector<std::string> reference;
      for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto table = durability();
        table.rules.hull_vs_hardpoints = whole(1); // Isolate repair completion from hull-cap convergence.
        for (auto& profile : table.profiles) {
            profile.max_shields = {};
            for (auto& point : profile.hardpoints) {
                point.repair_amount_per_frame = whole(100);
                point.repair_cost_per_frame = whole(1);
            }
            if (profile.type_id == 41) profile.destroyed_with_hardpoints = true;
        }
        auto healer_health = table.profiles.front(); healer_health.type_id = 12;
        table.profiles.insert(table.profiles.begin() + 1, healer_health);
        t::CombatTable combat;
        for (const auto type : {10ULL, 12ULL, 40ULL, 41ULL}) {
            t::CombatProfile profile; profile.type_id = type; profile.category_bits = 1;
            if (type == 41) {
                t::WeaponProfile gun; gun.hardpoint = 0; gun.range = whole(1000);
                gun.cone_width = whole(360); gun.cone_height = whole(360);
                gun.shot = t::ShotProfile{whole(1), t::no_type_index, whole(1), whole(1000), true, true, {}};
                profile.weapons = {gun};
            }
            combat.profiles.push_back(profile);
        }
        t::AbilityTable abilities;
        t::UnitAbilityProfile healer; healer.type_id = repair_path == 2 ? 41 : 12;
        t::SpecialAbilityProfile pulse; pulse.name = "Repair";
        pulse.kind = t::SpecialAbilityKind::force_healing;
        pulse.style = t::SpecialActivationStyle::space_automatic; pulse.initially_enabled = true;
        pulse.heal_range = repair_path == 2 ? m::Fixed{} : whole(1000);
        pulse.heal_amount = whole(100); pulse.heal_interval_frames = 1;
        pulse.filter.applicable_types = {41};
        healer.special = {pulse}; abilities.profiles = {healer};
        auto initial = setup();
        initial.seed = 548; // The new source's keyed first poll is due in the repair-command frame.
        initial.units.back().position.x = whole(100);
        const std::vector<t::SensorProfile> sensors{{10, whole(1000)}, {12, whole(1000)},
            {40, whole(1000)}, {41, whole(1000)}};
        auto made = t::TacticalSession::create(initial, sensors, table, {}, std::nullopt, combat, {}, abilities, economy());
        expect(static_cast<bool>(made), "HR-05 competing repair fixture creates"); if (!made) return;
        auto world = std::move(made).value();
        expect(static_cast<bool>(world.submit({{0, 1, 0}, {1}, t::DamagePayload{whole(100), 0}})), "destroy station gun");
        expect(static_cast<bool>(world.submit(buy(0, 1, 1, 1, 91))), "upgrade destroyed station gun");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        eawr::sim::EntityId replacement{};
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 7; ++tick) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "repair fixture upgrade advances"); if (!step) return;
            hashes.push_back(step.value().state_sha256);
            for (const auto& event : step.value().snapshot->events())
                if (event.kind == t::EventKind::station_replaced) replacement = event.sequence;
        }
        expect(replacement != 0, "repair fixture replaced station"); if (!replacement) return;
        expect(t::hardpoint_disabled(*world.durability_state(replacement), 0), "upgrade gun begins disabled");
        if (repair_path == 1) {
            const auto source = world.stage_spawn({0, 12, 1, {}, m::identity_quat(), {}});
            expect(static_cast<bool>(source), "add automatic repair source");
            if (!source) return;
            expect(world.ability_state(source.value())->special.slots[0].next_service_frame == 7,
                "competing heal is due before paid repair in the same frame");
        }
        const std::uint64_t repair_tick = repair_path == 2 ? 9 : 7;
        for (std::uint64_t tick = 7; tick < repair_tick; ++tick) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "automatic-only repair advances"); if (!step) return;
            hashes.push_back(step.value().state_sha256);
        }
        if (repair_path == 2) {
            const auto filled = world.durability_state(replacement);
            expect(filled && filled->hardpoints[0] == whole(100) && t::hardpoint_disabled(*filled, 0),
                "WSH-04 automatic healing alone fills health without enabling the gun");
        }
        expect(static_cast<bool>(world.submit({{repair_tick, 1, 2}, {replacement}, t::RepairHardpointPayload{0}})), "register station repair");
        expect(static_cast<bool>(world.submit({{repair_tick, 1, 3}, {replacement}, t::AttackPayload{5}})), "order repaired gun to fire");
        const auto credits_before = account(world, 1).credits;
        bool fired = false;
        for (std::uint64_t tick = repair_tick; tick < repair_tick + 5; ++tick) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "repair fixture advances"); if (!step) return;
            hashes.push_back(step.value().state_sha256);
            expect(std::none_of(step.value().snapshot->events().begin(), step.value().snapshot->events().end(),
                [](const auto& event) { return event.kind == t::EventKind::order_rejected; }),
                "HR-05 paid completion admits a full disabled slot");
            for (const auto& event : step.value().snapshot->combat_events())
                if (event.kind == t::CombatEventKind::weapon_fired && event.shooter == replacement) fired = true;
            const auto instances = step.value().snapshot->instances();
            const auto unit = std::find_if(instances.begin(), instances.end(), [=](const auto& candidate) { return candidate.entity_id == replacement; });
            expect(unit != instances.end() && unit->durability && unit->durability->hardpoints[0].enabled
                && unit->durability->hardpoints[0].health == whole(100), "HR-05 full repair snapshot restores active marker input");
            expect(!t::hardpoint_disabled(*world.durability_state(replacement), 0), "HR-05 full repair clears sim disabled state");
        }
        expect(fired, "HD-10 full repaired gun fires at its target");
        expect(account(world, 1).credits == (automatic ? credits_before : m::Fixed::from_raw(credits_before.raw() - whole(1).raw())),
            "HR-05 completion charges only for actual paid health increments");
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "HR-05 competing repairs are deterministic at 1/2/4/8 workers");
      }
    }
    auto health = durability();
    for (auto& profile : health.profiles) profile.max_shields = {}; // isolate hardpoint repair from shield absorption
    for (auto& profile : health.profiles) for (auto& hp : profile.hardpoints) {
        hp.repair_amount_per_frame = decimal("0.5"); hp.repair_cost_per_frame = decimal("1.5");
    }
    const auto station = [&](t::TacticalSession& world, eawr::sim::EntityId id) -> const t::TacticalInstance& {
        const auto instances = world.snapshot()->instances();
        return *std::find_if(instances.begin(), instances.end(), [&](const auto& unit) { return unit.entity_id == id; });
    };
    const auto make = [&](m::Fixed credits, m::Fixed amount = decimal("0.5")) {
        auto rules = economy();
        for (auto& player : rules.players) player.credits = credits;
        auto table = health;
        for (auto& profile : table.profiles) for (auto& hp : profile.hardpoints) hp.repair_amount_per_frame = amount;
        auto result = t::TacticalSession::create(setup(), {}, table, {}, std::nullopt, {}, {}, {}, rules);
        expect(static_cast<bool>(result), "WSL repair fixture creates");
        return std::move(result).value();
    };
    const auto command = [&](t::TacticalSession& world, std::uint64_t tick, t::PlayerId payer, std::uint64_t sequence,
                             eawr::sim::EntityId id, const t::CommandPayload& payload) {
        expect(static_cast<bool>(world.submit({{tick, payer, sequence}, {id}, payload})), "WSL repair command submits");
    };
    for (const auto credits : {decimal("1.4"), decimal("1.5"), whole(100)}) {
        auto world = make(credits);
        expect(account(world, 1).credits == credits, "WSL-38 setup performs no service or debit");
        command(world, 0, 1, 0, 1, t::DamagePayload{whole(2), 0});
        command(world, 0, 1, 1, 1, t::RepairHardpointPayload{0});
        command(world, 0, 1, 2, 1, t::RepairHardpointPayload{0}); // duplicate payer is idempotent
        through(world, 1);
        const bool affordable = credits >= decimal("1.5");
        const auto& hp = station(world, 1).durability->hardpoints[0];
        expect(hp.health == (affordable ? decimal("98.5") : whole(98)), "WSL-41 damaged own station pays once per frame");
        expect(account(world, 1).credits == (affordable ? m::Fixed::from_raw(credits.raw() - decimal("1.5").raw()) : credits),
            "WSL-41 exactly sufficient credits debit; insufficient credits do not");
        expect(hp.repairing_players.size() == (affordable ? 1U : 0U), "WSL-41 unpaid payer drops out");
        through(world, 5);
        if (credits == whole(100)) {
            expect(station(world, 1).durability->hardpoints[0].health == whole(100), "WSL-42 completes at maximum");
            expect(station(world, 1).durability->hardpoints[0].repairing_players.empty(), "WSL-42 full clears all payers");
            expect(account(world, 1).credits == whole(94), "WSL-42 no charge after full completion");
        } else expect(station(world, 1).durability->hardpoints[0].repairing_players.empty(), "WSL-41 insolvency stops next frame");
    }
    {
        auto world = make(whole(100));
        command(world, 0, 1, 0, 1, t::DamagePayload{whole(2), 0});
        command(world, 0, 1, 1, 1, t::RepairHardpointPayload{0});
        command(world, 0, 2, 0, 1, t::RepairHardpointPayload{0});
        through(world, 1);
        expect(station(world, 1).durability->hardpoints[0].health == whole(99), "WSL-41 two payers contribute in one service");
        expect(account(world, 1).credits == decimal("98.5") && account(world, 2).credits == decimal("98.5"),
            "WSL-40 event/service permit a second payer without an ownership gate");
        through(world, 3);
        expect(account(world, 1).credits == whole(97) && account(world, 2).credits == whole(97), "WSL-42 two payers stop after completion");
    }
    {
        auto world = make(whole(100));
        command(world, 0, 1, 0, 1, t::DamagePayload{decimal("0.5"), 0});
        command(world, 0, 1, 1, 1, t::RepairHardpointPayload{0});
        command(world, 0, 2, 0, 1, t::RepairHardpointPayload{0});
        through(world, 2);
        expect(account(world, 1).credits == decimal("98.5") && account(world, 2).credits == whole(100),
            "WSL-41 completing payer prevents a later payer debit");
    }
    {
        auto world = make(decimal("1.5"));
        command(world, 0, 1, 0, 1, t::DamagePayload{whole(2), 0});
        command(world, 0, 1, 1, 1, t::DamagePayload{whole(2), 1});
        command(world, 0, 1, 2, 2, t::DamagePayload{whole(2), 0});
        command(world, 0, 1, 3, 1, t::RepairHardpointPayload{0});
        command(world, 0, 1, 4, 1, t::RepairHardpointPayload{1});
        command(world, 0, 1, 5, 2, t::RepairHardpointPayload{0});
        through(world, 1);
        expect(station(world, 1).durability->hardpoints[0].health == decimal("98.5")
            && station(world, 1).durability->hardpoints[1].health == whole(98)
            && station(world, 2).durability->hardpoints[0].health == whole(98),
            "WSL-41 shared account arbitration orders station, slot, payer without overspending");
    }
    {
        auto world = make(whole(100));
        command(world, 0, 1, 0, 1, t::DamagePayload{whole(100), 0});
        command(world, 0, 1, 1, 1, t::RepairHardpointPayload{0});
        const auto events = through(world, 1);
        expect(events.back().kind == t::EventKind::order_rejected && events.back().reason == t::RejectReason::hardpoint_invalid,
            "WSL-40 destroyed hardpoint rejects repair");
        expect(account(world, 1).credits == whole(100), "WSL-41 destroyed rejection has no debit");
    }
    {
        auto world = make(whole(100));
        command(world, 0, 1, 0, 1, t::DamagePayload{whole(2), 0});
        command(world, 0, 1, 1, 1, t::RepairHardpointPayload{0});
        command(world, 0, 1, 2, 1, t::DamagePayload{whole(1000), t::hull_target});
        through(world, 1);
        expect(account(world, 1).credits == whole(100), "WSL-38 deletion pending parent never charges repair");
    }
    {
        auto world = make(whole(100), whole(0));
        command(world, 0, 1, 0, 1, t::DamagePayload{whole(2), 0});
        command(world, 0, 1, 1, 1, t::RepairHardpointPayload{0});
        through(world, 2);
        expect(station(world, 1).durability->hardpoints[0].health == whole(98) && account(world, 1).credits == whole(97),
            "WSL-42 zero authored repair amount pays without progressing");
    }
    {
        auto before = t::full_durability(health.profiles[1]);
        before.hardpoints[0] = whole(98); before.repairing_players = {{99, 1, 2}, {}};
        std::array<t::RepairBudget, 2> budgets{{{1, decimal("1.4")}, {2, decimal("1.5")}}};
        const auto paid = t::reserve_hardpoint_repairs(health.profiles[1], before, budgets);
        expect(paid[0] == std::vector<t::PlayerId>{2} && budgets[0].credits == decimal("1.4") && budgets[1].credits == whole(0),
            "WSL-41 missing and insolvent payer removal does not skip the shifted next payer");
    }
    for (const bool active : {false, true}) {
        auto world = make(whole(1000));
        command(world, 0, 1, 0, 1, t::DamagePayload{active ? whole(10) : whole(100), 0});
        if (active) command(world, 0, 1, 1, 1, t::RepairHardpointPayload{0});
        expect(static_cast<bool>(world.submit(buy(0, 1, active ? 2 : 1, 1, 91))), "WSL-33 upgrade submits during repair");
        const auto events = through(world, 7);
        const auto replaced = std::find_if(events.begin(), events.end(), [](const auto& event) { return event.kind == t::EventKind::station_replaced; });
        expect(replaced != events.end(), "WSL-33 replacement event exists");
        if (replaced == events.end()) continue;
        const auto replacement_id = replaced->sequence;
        const auto& replacement = station(world, replacement_id);
        const auto hp = replacement.durability->hardpoints[0];
        expect(replacement.type_id == 41 && !hp.enabled, "WSL-33 upgrade transfers disabled repair state by index");
        if (active) expect(hp.health == decimal("93.5") && hp.repairing_players == std::vector<t::PlayerId>{1},
            "WSL-33 current health and payers survive replacement and subsequent paid service");
        else {
            expect(hp.health == decimal("0.1"), "WSL-33 destroyed slot becomes disabled at 0.1");
            command(world, 7, 1, 2, replacement_id, t::RepairHardpointPayload{0});
        }
        through(world, 210);
        expect(station(world, replacement_id).durability->hardpoints[0].enabled
            && station(world, replacement_id).durability->hardpoints[0].health == whole(100), "WSL-42 upgrade repair re-enables slot at full");
    }
    {
        auto rules = economy();
        for (auto& player : rules.players) { player.credits = whole(1000); player.max_tech = 5; }
        rules.menus.clear();
        auto table = health;
        for (const auto type : {42ULL, 43ULL, 44ULL}) {
            auto profile = health.profiles.back(); profile.type_id = type; table.profiles.push_back(profile);
        }
        for (const auto type : {40ULL, 41ULL, 42ULL, 43ULL, 44ULL}) for (const auto faction : {100ULL, 200ULL}) {
            auto level = option(91, t::BuildKind::upgrade, t::BuildQueue::units, 4);
            level.requirements.current_allies = 1; level.requirements.prerequisites = {type};
            t::StationMenu menu;
            menu.station = type; menu.faction = faction; menu.options.push_back(std::move(level));
            menu.next_level = type < 44 ? type + 1 : 0;
            rules.menus.push_back(std::move(menu));
        }
        auto result = t::TacticalSession::create(setup(), {}, table, {}, std::nullopt, {}, {}, {}, rules);
        expect(static_cast<bool>(result), "WSL-33 levels one through five fixture creates");
        if (!result) return;
        auto world = std::move(result).value();
        command(world, 0, 1, 0, 1, t::DamagePayload{whole(50), 0});
        command(world, 0, 1, 1, 1, t::RepairHardpointPayload{0});
        command(world, 0, 2, 0, 1, t::RepairHardpointPayload{0});
        eawr::sim::EntityId current = 1;
        for (std::uint64_t level = 1; level < 5; ++level) {
            const auto tick = world.completed_tick();
            expect(static_cast<bool>(world.submit(buy(tick, 1, level + 1, current, 91))), "WSL-33 next level submits with active repair");
            const auto events = through(world, tick + 7);
            const auto replaced = std::find_if(events.begin(), events.end(), [](const auto& event) { return event.kind == t::EventKind::station_replaced; });
            expect(replaced != events.end(), "WSL-33 each level replaces the station");
            if (replaced == events.end()) break;
            current = replaced->sequence;
            const auto& slot = station(world, current).durability->hardpoints[0];
            expect(station(world, current).type_id == 40 + level && !slot.enabled
                && slot.repairing_players == std::vector<t::PlayerId>{1, 2}, "WSL-33 both payers and disabled repair state carry through levels two to five");
        }
        through(world, 100);
        expect(station(world, current).type_id == 44 && station(world, current).durability->hardpoints[0].enabled
            && station(world, current).durability->hardpoints[0].repairing_players.empty(), "WSL-42 level five completes repair and clears both payers");
    }
    t::TacticalReplay replay{setup(), 24, {
        {{0, 1, 0}, {1}, t::DamagePayload{whole(10), 0}},
        {{0, 1, 1}, {1}, t::RepairHardpointPayload{0}},
        {{0, 2, 0}, {1}, t::RepairHardpointPayload{0}},
        buy(1, 1, 2, 1, 91)}};
    const auto encoded = t::write_replay(replay);
    expect(static_cast<bool>(encoded), "WSL-40 repair opcode writes");
    if (!encoded) return;
    const auto parsed = t::parse_replay(encoded.value());
    expect(parsed && parsed.value() == replay, "WSL-40 repair replay round trip");
    const auto run = [&](const eawr::sim::PartitionExecutor& executor, bool scrambled) {
        auto result = t::TacticalSession::from_replay(replay, {}, health, {}, std::nullopt, {}, {}, {}, economy());
        expect(static_cast<bool>(result), "WSL repair replay loads");
        auto world = std::move(result).value();
        if (scrambled) world.scramble_storage_for_testing();
        std::vector<std::string> hashes;
        while (world.completed_tick() < replay.final_tick_count) {
            auto tick = world.step(executor); expect(static_cast<bool>(tick), "WSL repair replay steps");
            if (!tick) break;
            hashes.push_back(tick.value().state_sha256 + tick.value().snapshot->sha256());
        }
        return hashes;
    };
    eawr::sim::InlineExecutor inline_executor;
    const auto reference = run(inline_executor, false);
    for (const auto count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter workers(count);
        expect(run(workers, false) == reference && run(workers, true) == reference,
            "WSL-41 repair and upgrade hashes/snapshots equal at 1/2/4/8 workers and scrambled storage");
    }
}

void test_human_pad_radar_creation() {
    for (const bool enabled : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            t::TacticalSetup start;
            start.seed = 540;
            start.players = {{1, 0, 100, 1}, {2, 1, 200, 1}};
            start.units = {{1, 20, 1, {}, m::identity_quat(), {}}};
            t::EconomyRules rules;
            rules.players = {{1, whole(1000), 0}};
            t::StationMenu menu;
            menu.station = 20; menu.faction = 100; menu.station_producer = false;
            menu.options = {option(30, t::BuildKind::structure, t::BuildQueue::units, 30)};
            rules.menus = {menu};
            rules.pads.neutral = 2;
            rules.pads.capture = {{20, whole(100), whole(1), {100, 200}, false, true, true}};
            rules.pads.construction = {{30, 40, whole(100), 1, 1}};
            rules.pads.influence = {{20, false}, {30, false}, {40, false}};
            t::SpecialAbilityProfile radar;
            radar.name = "Construction_Radar"; radar.kind = t::SpecialAbilityKind::enable_radar;
            radar.style = t::SpecialActivationStyle::skirmish_automatic; radar.initially_enabled = enabled;
            t::UnitAbilityProfile source; source.type_id = 30; source.special = {radar};
            t::AbilityTable abilities; abilities.profiles = {source};
            t::DurabilityTable health;
            for (const t::TypeId type : {20U, 30U, 40U}) {
                t::DurabilityProfile row; row.type_id = type; row.max_hull = whole(300);
                if (type == 30) {
                    t::HardpointProfile point;
                    point.destroyable = true; point.max_health = whole(100); point.special_ability_name = radar.name;
                    row.hardpoints.push_back(point);
                }
                health.profiles.push_back(row);
            }
            auto made = t::TacticalSession::create(start, {}, health, {}, {}, {}, {}, abilities, rules);
            expect(static_cast<bool>(made), "FC-75: human pad radar fixture creates");
            if (!made) { std::cerr << made.error().message << '\n'; continue; }
            auto world = std::move(made).value();
            expect(!world.snapshot()->players().front().radar_enabled, "FC-75: no pad radar source before birth");
            expect(static_cast<bool>(world.submit({{0, 1, 0}, {1}, t::PadBuildPayload{30}})),
                "FC-75: human radar pad build submits");
            eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned tick = 0; tick < 3; ++tick) {
                auto result = world.step(executor);
                expect(static_cast<bool>(result), "FC-75: human pad radar construction steps");
                if (!result) { std::cerr << result.error().message << '\n'; break; }
                expect(world.construction().size() == 1 && world.pads().at(1).under_construction != 0,
                    "FC-75: human request creates a construction placeholder");
                expect(world.snapshot()->players().front().radar_enabled == enabled,
                    "FC-75: construction radar publishes immediately without unlocking named gates");
                hashes.push_back(result.value().state_sha256 + result.value().snapshot->sha256());
            }
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "FC-75: human pad radar hashes and snapshots equal on 1/2/4/8 workers");
        }
    }
}

} // namespace station_upgrade_test_support
