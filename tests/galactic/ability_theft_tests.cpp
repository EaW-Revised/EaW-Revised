#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <stdexcept>
#include <vector>
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "ability_fixture.hpp"
#include "../../src/campaign/galactic_ai_runtime.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/planet_economy.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/ability_host.hpp"
#include "eawr/sim/galactic/income.hpp"
#include "eawr/sim/galactic/observer.hpp"

#include <exception>
#include <utility>
using eawr::testing::take;

namespace {
namespace gc = eawr::sim::galactic;
namespace cp = eawr::checkpoint;
using galactic_test::expect;
using eawr::sim::math::Fixed;

Fixed f(std::int64_t n) { return take(Fixed::from_integer(n)); }
using ability_fixture::base_setup;
eawr::sim::EntityId buyer(const gc::GalacticSetup& s) { return s.fleets[1].members[0].id; }
void order(eawr::campaign::GameSession& game, std::uint64_t sequence, gc::CommandPayload payload) {
    take(game.submit({{game.completed_tick(), {2}, sequence}, std::move(payload)}));
}

constexpr gc::TypeId first_type = (std::uint64_t{1} << 40) + 7;
gc::GalacticSetup setup(bool succeeds = true, bool multiple = false) {
    auto s = base_setup(false); s.seed = 1;
    auto& profile = s.ability_host->profiles[0]; profile.has_market = false; profile.theft.emplace();
    auto& ability = *profile.theft; ability.initially_enabled = true;
    ability.availability = {{f(0), f(1)}, {f(5), f(1)}};
    ability.ground = ability.space = {{f(0), f(0)}, {f(5), f(0)}};
    ability.difficulty = {{f(0), f(succeeds ? 0 : -1)}, {f(5), f(succeeds ? 0 : -1)}};
    ability.absence_min = ability.absence_max = {f(2), f(2), f(2), f(2), f(2)};
    s.ability_host->technologies = {{first_type, f(100), false}};
    s.production->technology_types = {{first_type, 2, true, true, {2}}};
    if (multiple) {
        s.ability_host->technologies.insert(s.ability_host->technologies.begin(), {first_type + 1, f(200), true});
        s.production->technology_types.push_back({first_type + 1, 2, true, true, {2}});
    }
    auto& control = ability_fixture::add_control(s);
    control.types = {{1000, 0, false, false}};
    for (const auto& planet : s.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 1000;
        row.surface_accessible = true; row.ground_base = {planet.owner, 1}; row.starbase = {planet.owner, 1};
        control.planets.push_back(row);
        s.ability_host->theft_planets.push_back({planet.id, f(3), f(1), {}, false});
    }
    return s;
}
gc::PreparedAbility prepare(eawr::campaign::GameSession& game, const gc::GalacticSetup& config,
    const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::technology_theft});
    hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().ability_state()->preparations.size() == 1, "ordinary theft preparation retains exact authored facts");
    return gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0);
}
void cases(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool multiple : {false, true}) {
        const auto config = setup(true, multiple); auto game = take(eawr::campaign::GameSession::create(config));
        const auto prepared = prepare(game, config, pool, hashes);
        expect(prepared.kind == gc::AbilityKind::technology_theft && prepared.theft.technology == first_type + (multiple ? 1 : 0)
            && prepared.theft.advance == !multiple && prepared.absence == f(2), "registration order, full64 identity and whole-list advancement");
        const auto payload = gc::encode_payload(gc::ExecutePreparedAbility{prepared});
        expect(gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::special_execute, payload)
            == gc::CommandPayload{gc::ExecutePreparedAbility{prepared}}, "full64 theft command round trip");
        auto forged = prepared; forged.theft.chance = {};
        order(game, 2, gc::ExecutePreparedAbility{forged}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000) && game.return_state().heroes.empty(), "forged chance cannot buy or consume");
        const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
        auto fresh = take(cp::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(fresh.session, identities)) == saved, "prepared theft fresh restore retains draws and prices");
        game = std::move(fresh.session); order(game, 3, gc::ExecutePreparedAbility{prepared});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto* snapshot = game.galaxy().snapshot().get();
        expect(snapshot->player_economy()->players[1].credits == f(multiple ? 800 : 900)
            && snapshot->player_economy()->players[1].current_tech == (multiple ? 2 : 3)
            && snapshot->production()->players[1].unlocked == std::vector<gc::TypeId>{prepared.theft.technology}, "real debit, unlock and one-option tech advancement");
        expect(game.return_state().heroes.size() == 1 && game.return_state().heroes[0].deadline == 62,
            "successful theft schedules shared return before canonical actor loss");
        const auto settled = take(cp::save_game_checkpoint(game, identities)); auto restored = take(cp::load_game_checkpoint(settled, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(restored.session, identities)) == settled, "settled theft does not repeat payment, unlock or scheduling on load");
        hashes.push_back(restored.session.state_sha256());
    }
    // LSA-28: the longest absence the loader keeps schedules a return on every outcome, also the one that doubles it.
    for (const auto seed : {3U, 2U}) {
        auto config = setup(false); config.seed = seed;
        auto& ability = *config.ability_host->profiles[0].theft;
        ability.absence_min = ability.absence_max = std::vector<Fixed>(5, eawr::campaign::slicer_longest_absence);
        auto game = take(eawr::campaign::GameSession::create(config)); const auto prepared = prepare(game, config, pool, hashes);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto frames = static_cast<std::uint64_t>(eawr::campaign::slicer_longest_absence.trunc_to_integer()) * 30U * (seed == 3 ? 2U : 1U);
        expect(game.return_state().heroes.size() == 1 && game.return_state().heroes[0].deadline == frames + 1, "a very long absence is scheduled as it is");
    }
    for (const auto& [seed, branch] : {std::pair{3U, 1U}, std::pair{2U, 2U}, std::pair{1U, 3U}}) {
        auto config = setup(false); config.seed = seed;
        auto game = take(eawr::campaign::GameSession::create(config)); const auto prepared = prepare(game, config, pool, hashes);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(branch == 3 ? 900 : 1000)
            && game.galaxy().snapshot()->production()->players[1].unlocked.empty(), "three failure outcomes preserve sourced payment and no-unlock distinctions");
        expect(game.return_state().heroes.size() == 1 && game.return_state().heroes[0].deadline == (branch == 1 ? 121U : 61U),
            "false theft consumes with doubled or ordinary absence");
        expect(game.galaxy().ability_state()->results.at(0).outcome == gc::AbilityOutcome::refused,
            "consumed failure publishes a coarse result");
    }
    {
        auto config = setup(); config.player_economy->players[1].maximum_tech = 2;
        auto game = take(eawr::campaign::GameSession::create(config)); const auto prepared = prepare(game, config, pool, hashes);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().snapshot()->player_economy()->players[1].current_tech == 2
            && game.galaxy().snapshot()->player_economy()->players[1].credits == f(900)
            && game.return_state().heroes.size() == 1, "maximum tech skips increment while retaining successful purchase and consumption");
    }
    {
        auto config = setup(); config.production->players[1].unlocked = {first_type};
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::technology_theft});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.empty() && game.galaxy().snapshot()->player_economy()->players[1].current_tech == 2
            && game.return_state().heroes.empty(), "initially empty list refuses before free technology or consumption");
    }
}
// #13514: a technology whose price is too large for our numbers, or whose chance curve gives no value, stays listed and cannot be
// bought; the one beside it can.
void unworkable_prices(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool chance : {false, true}) for (const bool human : {true, false}) {
        auto config = setup(true, true);
        auto& ability = *config.ability_host->profiles[0].theft;
        if (chance) { // the first technology is built in space, the second on the ground
            ability.space = {{f(0), f(-400'000'000'000)}, {f(5), f(400'000'000'000)}};
        } else {
            ability.availability = {{f(0), f(2)}, {f(5), f(2)}};
            config.ability_host->technologies[0].price = f(400'000'000'000);
        }
        if (!human) for (auto& row : config.economy_corruption->players) if (row.player == 2) row.human = false;
        auto game = take(eawr::campaign::GameSession::create(config));
        const auto left = f(chance ? 900 : 800);
        if (!human) {
            order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::technology_theft});
            hashes.push_back(take(game.step(pool)).state_hash.get());
        } else {
            static_cast<void>(prepare(game, config, pool, hashes));
            const auto menu = game.galaxy().ability_state()->preparations.at(0);
            expect(menu.theft_choices.size() == 2 && menu.theft_choices[0].price.raw() == std::numeric_limits<std::int64_t>::max()
                && menu.theft_choices[1].price == f(chance ? 100 : 200) && !menu.theft_choices[1].advance,
                "the technology without a price stays listed, so the other gives no advancement");
            order(game, 2, gc::ExecutePreparedAbility{gc::prepared_ability(menu, 0)}); hashes.push_back(take(game.step(pool)).state_hash.get());
            expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000) && game.return_state().heroes.empty()
                && game.galaxy().snapshot()->production()->players[1].unlocked.empty(), "it cannot be bought");
            order(game, 3, gc::ExecutePreparedAbility{gc::prepared_ability(menu, 1)}); hashes.push_back(take(game.step(pool)).state_hash.get());
        }
        const auto snapshot = game.galaxy().snapshot();
        expect(snapshot->player_economy()->players[1].credits == left && snapshot->player_economy()->players[1].current_tech == 2
            && snapshot->production()->players[1].unlocked == std::vector<gc::TypeId>{first_type}, "the ordinary technology beside it is bought");
    }
}
// #13565 (WGCH-33): the clamped chance follows the exact sum, also where the sum or a part of it leaves our numbers.
void extreme_chances(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    constexpr std::int64_t edge = 549'755'813'887; // the largest whole number that fits
    const auto half = take(Fixed::from_ratio(1, 2)), one = f(1);
    // The space curve's values at base level 0 and 5 (the planet has 1), the ground curve, the difficulty and the affinity adjustment.
    struct Case { const char* what; Fixed space_low, space_high, ground, difficulty, affinity, chance; };
    const std::vector<Case> cases{
        {"a sum above the range is certain success", f(500'000'000'000), f(500'000'000'000), f(-100'000'000'000), f(100'000'000'000), {}, one},
        {"a sum below the range is certain failure", f(-500'000'000'000), f(-500'000'000'000), f(100'000'000'000), f(-100'000'000'000), {}, {}},
        {"a part sum above the range, the whole inside 0..1", f(edge), f(edge), {}, {}, take(eawr::sim::math::subtract(f(-edge), half)), half},
        {"a part sum above the range, the whole 0", f(edge), f(edge), {}, {}, f(-edge - 1), {}},
        {"a part sum below the range, the whole a failure inside it", f(-300'000'000'000), f(-300'000'000'000), f(300'000'000'000),
            f(-300'000'000'000), f(540'000'000'000), {}},
        {"a curve without a value, success in any case", f(-400'000'000'000), f(400'000'000'000), f(-500'000'000'000), f(500'000'000'000), {}, one},
        {"a curve without a value, failure in any case", f(-400'000'000'000), f(400'000'000'000), f(500'000'000'000), f(-500'000'000'000), {}, {}}};
    for (const auto& row : cases) for (const std::uint32_t pick : {0U, 1U}) {
        auto config = setup(true, true);
        auto& ability = *config.ability_host->profiles[0].theft;
        ability.space = {{f(0), row.space_low}, {f(5), row.space_high}};
        ability.ground = {{f(0), row.ground}, {f(5), row.ground}};
        ability.difficulty = {{f(0), row.difficulty}, {f(5), row.difficulty}};
        ability.affinity_chance = row.affinity;
        for (auto& planet : config.ability_host->theft_planets) planet.affinity_types = {first_type + 1};
        auto game = take(eawr::campaign::GameSession::create(config));
        static_cast<void>(prepare(game, config, pool, hashes));
        const auto menu = game.galaxy().ability_state()->preparations.at(0);
        const bool listed = menu.theft_choices.size() == 2;
        expect(listed && menu.theft_choices[0].price == f(200) && menu.theft_choices[0].chance == row.chance
            && menu.theft_choices[1].price == f(100) && menu.theft_choices[1].chance == one, row.what);
        if (!listed) return;
        order(game, 2, gc::ExecutePreparedAbility{gc::prepared_ability(menu, pick)}); hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto chance = menu.theft_choices[pick].chance;
        if (chance == half) continue; // either outcome is right
        const auto snapshot = game.galaxy().snapshot();
        const auto& unlocked = snapshot->production()->players[1].unlocked;
        const auto& results = game.galaxy().ability_state()->results;
        if (chance == one) expect(unlocked == std::vector<gc::TypeId>{first_type + (pick ? 0U : 1U)}
            && snapshot->player_economy()->players[1].credits == f(pick ? 900 : 800), "a certain theft succeeds");
        else expect(unlocked.empty() && results.size() == 1 && results[0].outcome == gc::AbilityOutcome::refused, "a hopeless theft can be tried and fails");
    }
}
bool present(const eawr::campaign::GameSession& game, eawr::sim::EntityId id) {
    const auto snapshot = game.galaxy().snapshot(); const auto actors = snapshot->actor_records();
    return std::any_of(actors.begin(), actors.end(), [&](const auto& row) { return row.id == id && !row.dead; });
}
// #13528: the planet captures a slicer by the generic mark alone. Without the authored flag every slicer goes on.
void capture_marks(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const auto flag : {std::optional<bool>{}, std::optional<bool>{false}, std::optional<bool>{true}})
        for (const bool named : {false, true}) for (const bool generic : {false, true}) {
            const std::string who = std::string(named ? generic ? " (both marks" : " (named only" : generic ? " (generic only" : " (neither mark")
                + (flag ? *flag ? ", flag set)" : ", flag unset)" : ", flag absent)");
            auto config = setup();
            config.ability_host->profiles[0].named = named;
            if (generic) config.ability_host->generic_hero_types = {1000};
            for (auto& row : config.ability_host->theft_planets) row.auto_capture_minor = flag;
            auto game = take(eawr::campaign::GameSession::create(config));
            const auto prepared = prepare(game, config, pool, hashes);
            order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
            const bool captured = generic && flag.value_or(false), bought = !captured; // an absent flag is off (WGCH-25)
            const auto& results = game.galaxy().ability_state()->results;
            expect(results.size() == 1
                && results[0].outcome == (captured ? gc::AbilityOutcome::refused : gc::AbilityOutcome::purchased), "the slicer is captured or acts" + who);
            expect(!present(game, buyer(config)), "no slicer stays" + who);
            const auto snapshot = game.galaxy().snapshot();
            expect(snapshot->player_economy()->players[1].credits == f(bought ? 900 : 1000)
                && snapshot->production()->players[1].unlocked.empty() == !bought, "only a theft that goes on pays and unlocks" + who);
        }
}
// #13528: the current type decides, not the type the hero was built as.
void capture_current_type(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool becomes_generic : {false, true}) {
        auto config = setup(); config.ability_host->profiles[0].named = false;
        auto changed = config.ability_host->profiles[0]; changed.type = 1002; config.ability_host->profiles.push_back(changed);
        config.ability_host->generic_hero_types = {becomes_generic ? gc::TypeId{1002} : gc::TypeId{1000}};
        for (auto& row : config.ability_host->theft_planets) row.auto_capture_minor = true;
        config.census->types.push_back({1002, f(1), 0});
        config.fleet_control->types.push_back({1002, false, true, false}); config.control->types.push_back({1002, 0, false, false});
        ability_fixture::add_movement(config); ability_fixture::add_nested_creation(config, {1000, 1002});
        auto game = take(eawr::campaign::GameSession::create(config)); const auto prepared = prepare(game, config, pool, hashes);
        take(game.change_actor_current_type(buyer(config), 1002));
        take(game.set_ability_lifecycle(buyer(config), true, false, gc::AbilityKind::technology_theft));
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto& results = game.galaxy().ability_state()->results;
        expect(results.size() == 1 && results[0].outcome == (becomes_generic ? gc::AbilityOutcome::refused : gc::AbilityOutcome::purchased),
            becomes_generic ? "a hero that became generic is captured" : "a hero that is generic no more is not captured");
    }
}
// WGP-204: the slicer's roll voices the owner faction's Slice_Success / Slice_Failure cue to a local human owner only.
void voiced(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>&) {
    std::vector<std::string> scratch; // the observer-seat variants are not part of the worker-count hash comparison
    for (const bool wins : {true, false}) for (const gc::PlayerId local : {2U, 1U}) {
        auto config = setup(wins); ability_fixture::add_observer(config, local, {1000});
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        const auto prepared = prepare(game, config, pool, scratch);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); static_cast<void>(take(game.step(pool)));
        const auto count = [&](const gc::GalacticFeedbackNotice::Kind kind) {
            return std::count_if(notices.begin(), notices.end(), [&](const auto& n) { return n.kind == kind; }); };
        using Kind = gc::GalacticFeedbackNotice::Kind;
        expect(count(Kind::slice_success) == (wins && local == 2 ? 1 : 0), "a successful slice voices Slice_Success to the local owner only");
        expect(count(Kind::slice_failure) == (!wins && local == 2 ? 1 : 0), "a failed slice voices Slice_Failure to the local owner only");
    }
}
// WGUI-187-S8 (legacy #9823): the slice's advisor line goes to the acting owner, in that owner's faction colour; a generic hero the
// planet captures tells the acting owner it failed and the planet's target-allegiance player that it was prevented.
void advisor_lines(const eawr::sim::PartitionExecutor& pool) {
    using Advisor = gc::GalacticFeedbackNotice::Advisor;
    std::vector<std::string> scratch;
    const auto lines = [](const std::vector<gc::GalacticFeedbackNotice>& notices) {
        std::vector<gc::GalacticFeedbackNotice> result;
        for (const auto& notice : notices) if (notice.kind == gc::GalacticFeedbackNotice::Kind::advisor_line) result.push_back(notice);
        return result;
    };
    for (const bool wins : {true, false}) {
        auto config = setup(wins); ability_fixture::add_observer(config, 2, {1000}); config.observer->human_observers = {1, 2}; config.observer->solo_reference_human = 0;
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        const auto prepared = prepare(game, config, pool, scratch);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); static_cast<void>(take(game.step(pool)));
        const auto got = lines(notices);
        expect(got.size() == 1 && got[0].player == 2 && got[0].colour_player == 2 && got[0].planet == config.planets[0].id
            && got[0].ability == gc::AbilityKind::technology_theft, "one slice advisor line, to the acting owner, in that owner's colour");
        if (got.size() != 1) continue;
        if (wins) expect(got[0].advisor == Advisor::slice_success && got[0].target_type == first_type, "a successful slice names the technology");
        else expect(got[0].advisor == Advisor::slice_captured || got[0].advisor == Advisor::slice_lost_effort
            || got[0].advisor == Advisor::slice_cheated, "a failed slice is one of the three failure lines");
    }
    // The three failure lines each occur for some seed: find a seed per line.
    std::set<Advisor> seen;
    for (std::uint64_t seed = 1; seed <= 40 && seen.size() < 3; ++seed) {
        auto config = setup(false); config.seed = seed; ability_fixture::add_observer(config, 2, {1000});
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        const auto prepared = prepare(game, config, pool, scratch);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); static_cast<void>(take(game.step(pool)));
        for (const auto& line : lines(notices)) seen.insert(line.advisor);
    }
    expect(seen == std::set<Advisor>{Advisor::slice_captured, Advisor::slice_lost_effort, Advisor::slice_cheated},
        "the roll's three failure branches each queue their own line");
    {   // An auto-captured generic hero: no roll, vigilance lines.
        auto config = setup(true); config.ability_host->profiles[0].named = false;
        config.ability_host->generic_hero_types = {1000};
        for (auto& row : config.ability_host->theft_planets) row.auto_capture_minor = true;
        ability_fixture::add_observer(config, 2, {1000}); config.observer->human_observers = {1, 2}; config.observer->solo_reference_human = 0;
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        const auto prepared = prepare(game, config, pool, scratch);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); static_cast<void>(take(game.step(pool)));
        const auto got = lines(notices);
        const auto target = game.galaxy().snapshot()->control()->state[0].target_player;
        expect(got.size() == 2 && got[0].advisor == Advisor::vigilance_failure && got[0].player == 2 && got[0].colour_player == 2
            && got[1].advisor == Advisor::vigilance_prevented && got[1].player == target && got[1].colour_player == target
            && got[0].ability == gc::AbilityKind::technology_theft, "a captured slicer: failed to its owner, prevented to the planet's allegiance player");
    }
}
void lifecycle(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup(); auto changed = config.ability_host->profiles[0]; changed.type = 1002;
    changed.theft->availability = {{f(0), f(2)}, {f(5), f(2)}};
    changed.theft->difficulty = {{f(0), f(-1)}, {f(5), f(-1)}};
    config.ability_host->profiles.push_back(changed); config.census->types.push_back({1002, f(1), 0});
    config.fleet_control->types.push_back({1002, false, true, false}); config.control->types.push_back({1002, 0, false, false});
    // A representation change needs the constructor's dispatch facts for the new type (no former-role carry-over).
    ability_fixture::add_movement(config); ability_fixture::add_nested_creation(config, {1000, 1002});
    auto game = take(eawr::campaign::GameSession::create(config)); const auto prepared = prepare(game, config, pool, hashes);
    take(game.change_actor_current_type(buyer(config), 1002));
    take(game.set_ability_lifecycle(buyer(config), false, true, gc::AbilityKind::technology_theft));
    const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
    auto fresh = take(cp::load_game_checkpoint(saved, identities, {}, pool));
    expect(take(cp::save_game_checkpoint(fresh.session, identities)) == saved, "changed theft profile and service flags reconstruct at native barriers");
    game = std::move(fresh.session); order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000) && game.return_state().heroes.empty(), "disabled/cancelled theft service refuses without consumption");
    take(game.set_ability_lifecycle(buyer(config), true, false, gc::AbilityKind::technology_theft));
    order(game, 3, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(900)
        && game.galaxy().snapshot()->production()->players[1].unlocked == std::vector<gc::TypeId>{first_type},
        "restored execution uses old price and chance, not changed profile values");
}
void observe(gc::GalacticSetup& config, gc::PlayerId local) { ability_fixture::add_observer(config, local, {1000}); }
void observer_and_idle() {
    eawr::sim::InlineExecutor pool; auto config = setup(); observe(config, 2);
    auto game = take(eawr::campaign::GameSession::create(config)); std::vector<std::string> unused;
    const auto prepared = prepare(game, config, pool, unused);
    const auto* menu = game.galaxy().snapshot()->hero_action_menus();
    expect(menu && menu->preparation == prepared.preparation && menu->theft->at(0).live_prepared == prepared,
        "live discovered owner menu carries the exact64 typed command, not a fixture");
    order(game, 2, gc::PauseGalaxy{}); (void)take(game.step(pool));
    const auto before = game.galaxy().ability_work(); menu = game.galaxy().snapshot()->hero_action_menus();
    for (unsigned i = 0; i < 10000; ++i) {
        (void)take(game.step(pool));
        expect(game.galaxy().snapshot()->hero_action_menus() == menu, "idle publication reuses the immutable menu allocation");
    }
    expect(game.galaxy().ability_work() == before, "10000 idle paused ticks perform no ability preparation, registry sweep, execution or publication rebuild");
    auto foreign_config = setup(); observe(foreign_config, 1);
    auto foreign = take(eawr::campaign::GameSession::create(foreign_config));
    const auto choice = prepare(foreign, foreign_config, pool, unused);
    expect(!foreign.galaxy().snapshot()->hero_action_menus(), "foreign observer receives no owned theft menu");
    order(foreign, 2, gc::ExecutePreparedAbility{choice}); (void)take(foreign.step(pool));
    expect(foreign.galaxy().snapshot()->ability_results().empty(), "foreign observer receives no theft entitlement or receipt");
}
// WGM-80: with `team` the hero belongs to a company (the original type of its live container), and that company returns.
void parent_loss(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes, const bool team) {
    auto config = setup(); const auto parent = buyer(config); const auto target = config.planets[0].id;
    constexpr eawr::sim::EntityId hero = 50000, companion = 50001;
    constexpr gc::TypeId company = 4000;
    config.fleets[1].members[0].type = 2000;
    config.census->objects[1].original_type = config.census->objects[1].current_type = 2000;
    config.census->objects.push_back(ability_fixture::census_actor(hero, 1000, 2, target, parent));
    config.census->objects.push_back(ability_fixture::census_actor(companion, 3000, 2, target, parent));
    config.census->types.push_back({2000, {}, 0}); config.census->types.push_back({3000, f(1), 0});
    config.fleet_control->types.push_back({2000, true, true, false}); config.fleet_control->types.push_back({3000, false, true, false});
    config.control->types.push_back({2000, 0, false, false}); config.control->types.push_back({3000, 0, false, false});
    auto& movement = ability_fixture::add_movement(config);
    movement.types[1].transport = true; // the transport type that carries the hero and companion
    movement.contents = {{parent, {{hero, 1000}, {companion, 3000}}}};
    if (team) {
        config.census->objects[1].original_type = company;
        config.census->types.push_back({company, f(1), 0, {1000, 2000, 3000}, true, 2000});
        config.fleet_control->types.push_back({company, false, true, false}); config.control->types.push_back({company, 0, false, false});
    }
    config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::technology_theft};
    auto game = take(eawr::campaign::GameSession::create(config));
    order(game, 1, gc::DeployGroundAbility{parent, target}); hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto prepared = gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0);
    order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto records = game.galaxy().snapshot()->actor_records();
    expect(std::none_of(records.begin(), records.end(), [&](const auto& row) { return row.id == hero || row.id == parent || row.id == companion; }),
        "shared theft removal destroys the immediate transport and real carried identities");
    expect(game.return_state().heroes.size() == 1 && game.return_state().heroes[0].defeated == hero,
        "parent-check bypass schedules the selected hero without granting companion respawns");
    expect(game.return_state().heroes.size() == 1 && game.return_state().heroes[0].type == (team ? company : gc::TypeId{1000}),
        team ? "a hero stolen from a company returns as the authored company" : "a hero without a company returns as its own type");
    const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
    auto fresh = take(cp::load_game_checkpoint(saved, identities, {}, pool));
    expect(take(cp::save_game_checkpoint(fresh.session, identities)) == saved, "parent-loss cleanup reconstructs in canonical saved owners");
}
void landing_theft_seam(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup();
    const auto parent = buyer(config), target = config.planets[0].id;
    constexpr eawr::sim::EntityId hero = 50000;
    config.fleets[1].members[0].type = 2000;
    config.census->objects[1].original_type = config.census->objects[1].current_type = 2000;
    config.census->objects.push_back(ability_fixture::census_actor(hero, 1000, 2, target, parent));
    config.census->types.push_back({2000, {}, 0});
    config.fleet_control->types.push_back({2000, true, true, false});
    config.control->types.push_back({2000, 0, false, false});
    auto& movement = ability_fixture::add_movement(config);
    movement.types[1].transport = true;
    movement.contents = {{parent, {{hero, 1000}}}};
    config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::technology_theft};
    auto world = take(gc::GalacticSession::create(config));
    const auto landed = take(world.land_native_transports(2, config.fleets[1].id));
    expect(landed.admitted && world.ability_state()->preparations.size() == 1
        && world.ability_state()->preparations[0].actor == hero
        && world.snapshot()->control()->planets[0].landed.empty(),
        "hostile native fleet landing dispatches the contained theft bearer without ordinary landing");
    hashes.push_back(world.state_sha256());
    auto staged = take(gc::GalacticSession::create(config));
    const std::array<gc::PlayerId, 1> players{2};
    auto barrier = take(staged.begin_native_barrier(players, 32));
    take(barrier->select_player(2));
    expect(take(staged.land_native_transports(2, config.fleets[1].id)).admitted
        && staged.ability_state()->preparations.empty(),
        "partition landing retains ability state unchanged before ordered commit");
    take(barrier->begin_tail()); take(barrier->commit());
    expect(staged.ability_state()->preparations.size() == 1
        && staged.ability_state()->preparations[0].actor == hero,
        "ordered commit dispatches the contained ability exactly once");
    const auto recording = staged.record();
    expect(std::count_if(recording.native_effects.begin(), recording.native_effects.end(),
        [](const auto& effect) { return effect.kind == gc::NativeEffectKind::land; }) == 1,
        "hostile barrier landing is recorded exactly once");
    auto replayed = take(gc::GalacticSession::from_replay(recording));
    take(replayed.replay_native_barrier(pool));
    take(replayed.finish_native_replay());
    expect(replayed.ability_state()->preparations.size() == 1,
        "hostile barrier preparation survives replay reconstruction");
    expect(replayed.state_sha256() == staged.state_sha256(),
        "hostile barrier replay preserves preparation and synchronized RNG");
    hashes.push_back(staged.state_sha256());
    auto inaccessible = config;
    inaccessible.control->planets[0].surface_accessible = false;
    auto closed = take(gc::GalacticSession::create(inaccessible));
    expect(take(closed.land_native_transports(2, inaccessible.fleets[1].id)).admitted
        && closed.ability_state()->preparations.empty(),
        "inaccessible surfaces retain the empty landing block without ability dispatch");
    auto game = take(eawr::campaign::GameSession::create(config));
    order(game, 1, gc::DeployGroundAbility{parent, target});
    hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto* state = game.galaxy().ability_state();
    expect(state->preparations.size() == 1 && state->preparations[0].actor == hero
        && state->results.empty(), "explicit ground deployment prepares the contained theft bearer but does not execute a choice");
    hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().ability_state()->results.empty()
        && game.galaxy().snapshot()->player_economy()->players[1].current_tech == 2,
        "idle session does not execute the prepared choice without a command");
}
gc::GalacticSetup landing_config(bool ai, bool multiple, bool succeeds) {
    auto config = setup(succeeds, multiple);
    const auto parent = buyer(config), target = config.planets[0].id;
    constexpr eawr::sim::EntityId hero = 50000;
    config.fleets[1].members[0].type = 2000;
    config.census->objects[1].original_type = config.census->objects[1].current_type = 2000;
    config.census->objects.push_back(ability_fixture::census_actor(hero, 1000, 2, target, parent));
    config.census->types.push_back({2000, {}, 0});
    config.fleet_control->types.push_back({2000, true, true, false});
    config.control->types.push_back({2000, 0, false, false});
    auto& movement = ability_fixture::add_movement(config);
    movement.types[1].transport = true;
    movement.contents = {{parent, {{hero, 1000}}}};
    config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::technology_theft};
    if (ai) for (auto& player : config.economy_corruption->players) if (player.player == 2) player.human = false;
    return config;
}
// Live-only loss from a native landing must reach the same retained AI owner
// as a loss observed outside a prepared native barrier (GFS-25/GFD-A05).
void ai_landing_loss_notification(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    namespace ga = eawr::script::foc::galactic_ai;
    namespace ai = eawr::script::foc::ai;
    auto config = landing_config(true, false, true);
    const auto transport = buyer(config);
    constexpr eawr::sim::EntityId hero = 50000;
    auto world = take(gc::GalacticSession::create(config));
    world.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
        auto removed = defeat.removed_objects; removed.push_back(defeat.id);
        std::sort(removed.begin(), removed.end());
        removed.erase(std::unique(removed.begin(), removed.end()), removed.end());
        return world.apply_battle_losses(removed);
    });
    ga::NativeActions actions(world, std::make_shared<ai::GalacticFunding>(), {}, {});
    auto& store = actions.qualified_freestore();
    for (const auto id : {transport, hero}) {
        ga::FreestoreFacts facts; facts.object.id = id; facts.object.type = id == transport ? 2000 : 1000;
        facts.current_type = facts.object.type; facts.object.owner = 2; facts.object.planet = config.planets[0].id;
        facts.parent = id == transport ? config.fleets[1].id : transport; facts.qualified = true;
        take(store.update(ga::ordinary_freestore_birth(facts)));
    }
    const std::array offers{transport, hero}; take(store.initialize(2, offers));
    actions.bind_admission_gate([] { return false; });
    actions.bind_freestore_movement([&](auto, const auto&, const auto&) {
        ga::NativeActions::FreestoreMoveInput input; input.actor_valid = true;
        input.source_ai_usable = true; input.grandparent = config.planets[0].id;
        return eawr::core::Result<ga::NativeActions::FreestoreMoveInput>::success(input);
    });
    actions.bind_freestore_path([](auto, const auto&, auto, auto) -> eawr::core::Result<ga::NativeActions::FreestorePathInput> {
        throw std::runtime_error("deferred movement must not query a path");
    }, [] { return true; });
    const bool moving = take(actions.admit_freestore_move(2, transport, config.planets[1].id));
    expect(moving && actions.movements().size() == 1, "fixture registers a retained movement for the consumed transport");
    using Change = gc::GalacticSession::NativeActorChange;
    std::vector<eawr::sim::EntityId> losses;
    world.set_native_actor_changes_handler([&](const auto&, auto changes) {
        for (const auto& change : changes) if (change.kind == Change::Kind::lost) {
            losses.push_back(change.actor);
            if (auto retired = actions.retire_freestore_movement(change.actor, true); !retired) return retired;
        }
        return eawr::campaign::apply_galactic_ai_actor_changes(store, changes,
            [](auto) -> eawr::core::Result<ga::FreestoreFacts> { throw std::runtime_error("unexpected non-loss actor change"); }, pool);
    });
    const std::array<gc::PlayerId, 1> players{2};
    auto barrier = take(world.begin_native_barrier(players, 32));
    take(barrier->select_player(2));
    expect(take(world.land_native_transports(2, config.fleets[1].id)).admitted,
        "AI hostile landing is staged before live theft");
    expect(losses.empty() && store.facts(hero), "shadow landing retains the live actor before commit");
    take(barrier->begin_tail()); take(barrier->commit());
    expect(std::count(losses.begin(), losses.end(), hero) == 1
        && std::count(losses.begin(), losses.end(), transport) == 1,
        "live consumption publishes each removed actor exactly once");
    expect(!store.facts(hero) && !store.facts(transport), "live consumption retires AI actor facts");
    expect(actions.movements().size() == 1 && !actions.movements().begin()->second.registered
        && !actions.movements().begin()->second.actor, "live consumption retires the removed transport movement");
    hashes.push_back(world.state_sha256());
}
// WGCH-32: a landing for an AI seat chooses among affordable items and executes at once.
void ai_landing_theft(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    const auto run = [&](gc::GalacticSetup config) {
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::DeployGroundAbility{buyer(config), config.planets[0].id});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        return game;
    };
    {   // one item left: success unlocks it, advances the level, consumes the droid
        auto game = run(landing_config(true, false, true));
        const auto* state = game.galaxy().ability_state();
        expect(state->results.size() == 1 && state->results[0].outcome == gc::AbilityOutcome::purchased
            && state->results[0].technology == first_type, "AI landing executes the sole affordable theft");
        expect(game.galaxy().snapshot()->player_economy()->players[1].current_tech == 3,
            "AI theft leaving exactly one item advances the technology level");
    }
    {   // two items: unlock without a level raise
        auto game = run(landing_config(true, true, true));
        expect(game.galaxy().ability_state()->results.size() == 1
            && game.galaxy().snapshot()->player_economy()->players[1].current_tech == 2,
            "AI theft with several items left keeps the level");
    }
    {   // nothing affordable: no result, no menu, droid stays
        auto config = landing_config(true, false, true);
        config.player_economy->players[1].credits = f(1);
        auto game = run(config);
        expect(game.galaxy().ability_state()->results.empty() && game.galaxy().ability_state()->preparations.empty(),
            "AI with no affordable choice deploys nothing");
        const auto records = game.galaxy().snapshot()->actor_records();
        expect(std::any_of(records.begin(), records.end(), [](const auto& row) { return row.id == 50000; })
            && game.return_state().heroes.empty() && game.galaxy().snapshot()->player_economy()->players[1].credits == f(1),
            "AI with no affordable choice leaves the bearer in place, unpaid and with no return scheduled");
    }
    for (const bool ai : {true, false}) { // WGCH-54/101: a technology of another faction is no offer for this slicer
        auto config = landing_config(ai, false, true);
        config.production->technology_types[0].affiliated_players = {1};
        auto game = run(config);
        const auto* snapshot = game.galaxy().snapshot().get();
        const auto records = snapshot->actor_records();
        expect(game.galaxy().ability_state()->results.empty() && game.galaxy().ability_state()->preparations.empty(),
            "a slicer whose faction owns no stealable technology gets no menu and no result");
        expect(snapshot->player_economy()->players[1].current_tech == 2 && snapshot->player_economy()->players[1].credits == f(1000)
            && snapshot->production()->players[1].unlocked.empty(), "the refused slicer pays, unlocks and advances nothing");
        expect(std::any_of(records.begin(), records.end(), [](const auto& row) { return row.id == 50000; })
            && game.return_state().heroes.empty(), "the refused slicer stays with no return scheduled");
    }
    {   // the same gate behind a direct request, which does not pass the landing's own check
        auto config = setup(); config.production->technology_types[0].affiliated_players = {1};
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::technology_theft});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.empty(), "a direct request for another faction's technology opens no menu");
    }
    {   // an unlisted slicer is a hand-built profile only (WGCH-187: the live setup always lists theft)
        auto config = landing_config(true, false, true);
        config.ability_host->profiles[0].ground_activated.clear();
        auto game = run(config);
        expect(game.galaxy().ability_state()->results.size() == 1,
            "AI landing deploys a slicer that is not listed as ground-activated");
        auto human = landing_config(false, false, true);
        human.ability_host->profiles[0].ground_activated.clear();
        auto manual = run(human);
        expect(manual.galaxy().ability_state()->results.empty() && manual.galaxy().ability_state()->preparations.empty(),
            "a human drop does not deploy a slicer that is not listed as ground-activated");
        const auto events = manual.galaxy().snapshot()->events();
        expect(std::any_of(events.begin(), events.end(), [&](const auto& event) {
            return event.kind == gc::GalacticEventKind::command_rejected && event.subject == buyer(human);
        }), "the refused drop names the supplied object, so the seat can say which drop failed");
    }
}
gc::GalacticSetup spy_setup(bool consumes = true) {
    auto s = setup();
    auto& p = s.ability_host->profiles[0]; p.theft.reset(); p.named = false;
    p.spy = gc::SpyAbilityProfile{"SYNTHETIC_SPY", "synthetic probe", 7, f(1), gc::bit(gc::Intelligence::fleet_contents), true, consumes, true};
    p.ground_activated = {gc::AbilityKind::system_spy};
    s.ability_host->activated_spy_abilities = {"SYNTHETIC_SPY"};
    s.seats.push_back({{3}, 3, gc::SeatKind::script, 2, true, 0});
    gc::ObserverSetup o; o.human_observers = {1, 2};
    for (const auto& player : s.players) o.players.push_back({player.player_id, false, false, 0, 0, {}});
    for (const auto& planet : s.planets) {
        o.planets.push_back({planet.id, planet.owner, planet.owner, 0, 0, 0, 0, false, false, false, false, {}});
        o.planets.back().current_owner = o.planets.back().current_controller = planet.owner;
    }
    o.types = {{1000, false, false, false}};
    for (const auto& player : s.players) for (const auto& planet : s.planets)
        o.records.push_back({player.player_id, planet.id, true, 0, 0, 0, {}});
    s.observer = std::move(o); return s;
}
void first_appropriate_bearer(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = spy_setup(false); const auto parent = buyer(config), target = config.planets[0].id;
    constexpr eawr::sim::EntityId slicer = 51000, spy = 51001;
    auto& host = *config.ability_host;
    gc::GalacticAbilityProfile theft; theft.type = 2000; theft.has_market = false; theft.theft.emplace();
    theft.ground_activated = {gc::AbilityKind::technology_theft}; host.profiles.push_back(theft);
    host.technologies.clear(); // first contained actor has no appropriate slice target
    config.fleets[1].members[0].type = 3000;
    auto& root = config.census->objects[1]; root.current_type = root.original_type = 3000;
    root.combat_role = gc::ActorCombatRole::transport;
    config.census->objects.push_back(ability_fixture::census_actor(slicer, 2000, 2, target, parent));
    config.census->objects.push_back(ability_fixture::census_actor(spy, 1000, 2, target, parent));
    for (const auto type : {2000U, 3000U}) {
        config.census->types.push_back({type, {}, 0}); config.fleet_control->types.push_back({type, type == 3000, true, false});
        config.control->types.push_back({type, 0, false, false}); config.observer->types.push_back({type, false, false, false});
    }
    auto& movement = ability_fixture::add_movement(config); movement.types[2].transport = true;
    movement.contents = {{parent, {{slicer, 2000}, {spy, 1000}}}};
    auto game = take(eawr::campaign::GameSession::create(config));
    order(game, 1, gc::DeployGroundAbility{parent, target}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().ability_state()->results.size() == 1 && game.galaxy().ability_state()->results[0].actor == spy
        && game.galaxy().ability_state()->results[0].kind == gc::AbilityKind::system_spy,
        "live container scan skips inappropriate empty theft and invokes the first appropriate bearer");
}
void consumed_contained_spy(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool escort : {false, true}) {
    auto config = spy_setup(); const auto parent = buyer(config), target = config.planets[0].id;
    constexpr eawr::sim::EntityId spy = 52000;
    config.fleets[1].members[0].type = 2000;
    auto& root = config.census->objects[1]; root.current_type = root.original_type = 2000;
    root.combat_role = gc::ActorCombatRole::transport;
    config.census->objects.push_back(ability_fixture::census_actor(spy, 1000, 2, target, parent));
    config.census->types.push_back({2000, {}, 0}); config.fleet_control->types.push_back({2000, true, true, false});
    config.control->types.push_back({2000, 0, false, false}); config.observer->types.push_back({2000, false, false, false});
    auto& movement = ability_fixture::add_movement(config); movement.types[1].transport = true;
    movement.contents = {{parent, {{spy, 1000}}}};
    constexpr eawr::sim::EntityId companion = 52001;
    if (escort) {
        config.census->objects.push_back(ability_fixture::census_actor(companion, 1000, 2, target, parent));
        movement.contents[0].children.push_back({companion, 1000});
    }
    auto game = take(eawr::campaign::GameSession::create(config));
    order(game, 1, gc::DeployGroundAbility{parent, target}); hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto records = game.galaxy().snapshot()->actor_records();
    expect(std::none_of(records.begin(), records.end(), [&](const auto& r) { return r.id == spy; })
        && std::any_of(records.begin(), records.end(), [&](const auto& r) { return r.id == parent; }) == escort,
        "consumed spy removes an empty transport and retains a non-empty carrier");
    expect(std::any_of(records.begin(), records.end(), [&](const auto& r) { return r.id == companion; }) == escort,
        "consumed spy leaves the carrier's other passenger unchanged");
    expect(std::any_of(game.galaxy().snapshot()->fleets().begin(), game.galaxy().snapshot()->fleets().end(),
        [&](const auto& fleet) { return fleet.id == config.fleets[1].id; }) == escort,
        "ordinary loss cleanup removes the empty fleet shell and preserves an occupied fleet");
    const auto observer = game.galaxy().snapshot()->observer();
    expect(std::any_of(observer->records.begin(), observer->records.end(), [&](const auto& r) {
        return r.player == 2 && r.planet == target && r.sources.size() == 1 && r.sources[0].source == spy;
    }), "contained consumed probe retains its finite intelligence source");
    const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
    auto loaded = take(cp::load_game_checkpoint(saved, ids, {}, pool));
    expect(take(cp::save_game_checkpoint(loaded.session, ids)) == saved, "carrier cleanup and finite effect restore together");
    }
}
void spy_cases(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool consumes : {false, true}) {
        auto config = spy_setup(consumes); auto game = take(eawr::campaign::GameSession::create(config));
        const auto actor = buyer(config), planet = config.planets[0].id;
        const gc::CommandPayload request = gc::DeployGroundAbility{actor, planet};
        expect(gc::opcode_of(request) == gc::galactic_opcodes::ground_deploy
            && gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::ground_deploy, gc::encode_payload(request)) == request,
            "generic deployment wire retains only supplied actor and planet");
        auto malformed = gc::encode_payload(request); malformed.push_back(0);
        expect(!gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::ground_deploy, malformed), "deployment rejects trailing forged fields");
        // Wrong owner refuses before applying intelligence.
        take(game.submit({{game.completed_tick(), {1}, 1}, request}));
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->results.empty(), "foreign seat cannot deploy a spy");
        take(game.set_ability_lifecycle(actor, true, true, gc::AbilityKind::system_spy));
        order(game, 2, request); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->results.empty(), "cancelled spy service refuses deployment");
        take(game.set_ability_lifecycle(actor, true, false, gc::AbilityKind::system_spy));
        const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
        auto loaded = take(cp::load_game_checkpoint(saved, ids, {}, pool)); game = std::move(loaded.session);
        unsigned land_notices{}, deploy_notices{};
        game.set_story_notice_handler([&](const eawr::campaign::GameStoryNotice& notice) {
            if (const auto* travel = std::get_if<gc::story::TravelNotice>(&notice.payload)) {
                const bool land = travel->kind == gc::story::Travel::land;
                expect(!notice.player && notice.observer_planet == planet && travel->fleet.absent && travel->fleet.types.empty()
                    && travel->hero == (land ? std::optional<std::string>{} : std::optional<std::string>{"synthetic probe"}),
                    "a spy's landing names no player and no fleet, and its deployment names the authored source");
                ++(land ? land_notices : deploy_notices);
            }
            return eawr::core::Result<void>::success();
        });
        order(game, 3, request); hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto* state = game.galaxy().ability_state();
        expect(state->results.size() == 1 && state->results[0].kind == gc::AbilityKind::system_spy
            && state->results[0].outcome == gc::AbilityOutcome::purchased && land_notices == 1 && deploy_notices == 1, "spy invocation settles after successful insertion and story notice");
        const auto observer = game.galaxy().snapshot()->observer();
        const auto row = std::find_if(observer->records.begin(), observer->records.end(), [&](const auto& r) { return r.player == 2 && r.planet == planet; });
        expect(row != observer->records.end() && row->sources.size() == 1 && row->sources[0].source == actor
            && row->sources[0].ability == 7 && row->sources[0].mask == gc::bit(gc::Intelligence::fleet_contents), "authored source-keyed intelligence applied once");
        expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000) && game.return_state().heroes.empty(),
            "spy has no debit or random theft/unnamed-hero respawn");
        const auto records = game.galaxy().snapshot()->actor_records();
        expect(std::any_of(records.begin(), records.end(), [&](const auto& r) { return r.id == actor; }) == !consumes,
            "Causes_Despawn controls success-only actor consumption");
        const auto settled = take(cp::save_game_checkpoint(game, ids)); auto restored = take(cp::load_game_checkpoint(settled, ids, {}, pool));
        expect(take(cp::save_game_checkpoint(restored.session, ids)) == settled, "spy service/registered targets/timed effect restore without reapplication");
        hashes.push_back(restored.session.state_sha256());
        if (consumes) {
            const auto deadline = row->sources[0].final_frame;
            for (const auto frame : {deadline, deadline + 1}) {
                gc::ObserverCommand refresh; refresh.action = gc::ObserverAction::refresh; refresh.gameplay_frame = frame;
                take(restored.session.submit({{restored.session.completed_tick(), {3}, frame}, refresh}));
                hashes.push_back(take(restored.session.step(pool)).state_hash.get());
                const auto intel = restored.session.galaxy().snapshot()->observer();
                const auto effect = std::find_if(intel->records.begin(), intel->records.end(), [&](const auto& r) { return r.player == 2 && r.planet == planet; });
                expect(effect != intel->records.end() && effect->sources.empty() == (frame > deadline),
                    "consumed finite probe survives through its deadline and expires strictly afterward");
            }
        }
        if (!consumes) {
            auto standalone = take(gc::GalacticSession::create(config));
            take(standalone.submit({{0, {2}, 1}, request})); const auto invoked = take(standalone.step(pool));
            const auto events = invoked.snapshot->events();
            expect(std::count_if(events.begin(), events.end(), [&](const auto& event) {
                return event.kind == gc::GalacticEventKind::intelligence_refreshed && event.subject == planet;
            }) == static_cast<std::ptrdiff_t>(config.players.size()), "spy insertion refreshes every extant player's target visibility");
            const std::array gone{actor}; take(standalone.apply_battle_losses(gone));
            const auto remaining = standalone.snapshot()->observer();
            expect(std::all_of(remaining->records.begin(), remaining->records.end(), [](const auto& r) { return r.sources.empty(); }),
                "ordinary spy source loss cleans registered intelligence");
        }
    }
    for (const bool allied : {false, true}) {
        auto config = spy_setup(); if (allied) config.fleets[1].orbit = config.planets[1].id;
        if (allied) config.census->objects[1].planet = config.planets[1].id;
        auto game = take(eawr::campaign::GameSession::create(config));
        const auto target = config.planets[allied ? 1 : 2].id;
        order(game, 1, gc::DeployGroundAbility{buyer(config), target}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->results.empty(), "allied target or remote invocation refuses without consumption");
    }
}
// WGUI-19/101: a unit with an automatic spy informs its current owner at its planet without any activation.
// WGCH-108 / WGCH-134: a spy's landing reaches every player's plots, also for a bearer that is no hero type.
void spy_landing_story(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool hero : {true, false}) {
        auto config = spy_setup(); config.ability_host->profiles[0].spy->hero = hero;
        auto game = take(eawr::campaign::GameSession::create(config));
        take(ability_fixture::install_landing_story(game, config, config.planets[0].id, "Synthetic Probe"));
        order(game, 1, gc::DeployGroundAbility{buyer(config), config.planets[0].id});
        const auto stepped = take(game.step(pool)); hashes.push_back(stepped.state_hash.get());
        std::vector<std::string> fired;
        for (const auto& row : stepped.story_triggers) fired.push_back(row.event);
        expect(ability_fixture::heard_landing(fired), "every player's plots hear a spy land, then deploy");
    }
}
void auto_spy_cases(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = spy_setup(false); const auto actor = buyer(config);
    const auto planet = std::find_if(config.census->objects.begin(), config.census->objects.end(), [&](const auto& o) { return o.id == actor; })->planet;
    auto& profile = config.ability_host->profiles[0];
    profile.spy.reset(); profile.ground_activated.clear(); config.ability_host->activated_spy_abilities.clear();
    profile.auto_spies = {{"automatic probe", 9, Fixed::from_raw(-Fixed::scale), {},
        gc::bit(gc::Intelligence::fleet_contents)}};
    auto game = take(eawr::campaign::GameSession::create(config));
    hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto holders = [&](const gc::ObserverSetup& observer) {
        std::vector<std::pair<gc::PlayerId, gc::PlanetId>> rows;
        for (const auto& r : observer.records) if (std::any_of(r.sources.begin(), r.sources.end(), [&](const auto& s) { return s.source == actor && s.ability == 9; }))
            rows.emplace_back(r.player, r.planet);
        return rows;
    };
    const auto before = holders(*game.galaxy().snapshot()->observer());
    if (!(before.size() == 1 && before[0] == std::pair{gc::PlayerId{2}, planet})) {
        const auto observer = game.galaxy().snapshot()->observer();
        const auto row = std::find_if(config.census->objects.begin(), config.census->objects.end(), [&](const auto& o) { return o.id == actor; });
        std::cerr << "auto spy diag: rows=" << before.size() << " actor=" << static_cast<unsigned long long>(actor) << " owner=" << static_cast<unsigned long long>(row->owner) << " planet=" << static_cast<unsigned long long>(row->planet)
                  << " type=" << static_cast<unsigned long long>(row->current_type) << " profile_type=" << static_cast<unsigned long long>(profile.type) << " auto_spies=" << profile.auto_spies.size()
                  << " players=" << observer->players.size() << " planets=" << observer->planets.size() << " records=" << observer->records.size()
                  << " fps=" << observer->logical_fps;
        for (const auto& r : before) std::cerr << " row(" << static_cast<unsigned long long>(r.first) << "," << static_cast<unsigned long long>(r.second) << ")";
        std::cerr << std::endl;
    }
    expect(before.size() == 1 && before[0] == std::pair{gc::PlayerId{2}, planet}, "automatic spy informs only its owner at its own planet");
    const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
    auto loaded = take(cp::load_game_checkpoint(saved, ids, {}, pool));
    expect(take(cp::save_game_checkpoint(loaded.session, ids)) == saved
        && holders(*loaded.session.galaxy().snapshot()->observer()) == before, "automatic spy restores without a second application");
    hashes.push_back(loaded.session.state_sha256());
    auto standalone = take(gc::GalacticSession::create(config));
    const std::array gone{actor}; take(standalone.apply_battle_losses(gone));
    expect(holders(*standalone.snapshot()->observer()).empty(), "automatic spy source loss removes its intelligence");
}
// WGUI-180/181: the range edge. A planet exactly at the range is refused for an ordinary source, for a lone transport and
// for cargo that carries the group maximum (the stock hero in a carrier whose own range is 0); the recipient stays the
// source's current owner on every path. The inclusive landed-transport edge below the group maximum is auto_spy_landed_group.
void auto_spy_boundary(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const unsigned variant : {0U, 1U, 2U}) { // 0 ordinary source, 1 transport source, 2 cargo of a transport
        auto config = spy_setup(false); const auto parent = buyer(config);
        const auto home = std::find_if(config.census->objects.begin(), config.census->objects.end(), [&](const auto& o) { return o.id == parent; })->planet;
        constexpr eawr::sim::EntityId hero = 50000;
        auto source = parent;
        if (variant == 2) {
            config.census->objects.push_back(ability_fixture::census_actor(hero, 1000, 2, home, parent));
            config.census->objects[1].original_type = config.census->objects[1].current_type = 2000;
            config.fleets[1].members[0].type = 2000;
            config.census->types.push_back({2000, {}, 0});
            config.fleet_control->types.push_back({2000, true, true, false});
            config.control->types.push_back({2000, 0, false, false});
            config.observer->types.push_back({2000, false, false, false}); // the observer needs fleet traits for every type
            source = hero;
        }
        if (variant != 0) {
            auto& movement = ability_fixture::add_movement(config);
            for (auto& type : movement.types) type.transport = variant == 1 ? type.type == 1000 : type.type == 2000;
            // Every object of a transport type needs a contents row, not only the one under test (rows ascend by container).
            std::vector<gc::MovementContents> rows;
            for (const auto& object : config.census->objects) if (object.current_type == (variant == 1 ? 1000U : 2000U))
                rows.push_back({object.id, object.id == parent && variant == 2 ? std::vector<gc::FleetMember>{{hero, 1000}} : std::vector<gc::FleetMember>{}});
            std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
            movement.contents = std::move(rows);
        }
        auto& profile = config.ability_host->profiles[0];
        profile.spy.reset(); profile.ground_activated.clear(); config.ability_host->activated_spy_abilities.clear();
        profile.auto_spies = {{"automatic probe", 9, Fixed::from_raw(-Fixed::scale), f(3), gc::bit(gc::Intelligence::fleet_contents)}};
        std::vector<gc::PlanetId> others;
        for (auto& planet : config.planets) {
            if (planet.id == home) { planet.position = {f(0), f(0), f(0)}; continue; }
            planet.position = {others.empty() ? f(3) : f(100 + static_cast<std::int64_t>(others.size())), f(0), f(0)};
            others.push_back(planet.id);
        }
        auto game = take(eawr::campaign::GameSession::create(config));
        hashes.push_back(take(game.step(pool)).state_hash.get());
        std::set<gc::PlanetId> held;
        for (const auto& r : game.galaxy().snapshot()->observer()->records)
            if (std::any_of(r.sources.begin(), r.sources.end(), [&](const auto& s) { return s.source == source && s.ability == 9; })) {
                expect(r.player == 2, "the intelligence goes to the source's current owner on every path");
                held.insert(r.planet);
            }
        expect(held == std::set<gc::PlanetId>{home}, variant == 0 ? "an ordinary source excludes a planet exactly at its range"
            : variant == 1 ? "a lone transport carries the group maximum, so a planet exactly at its range is excluded"
            : "cargo carrying the group maximum in a range-0 carrier excludes a planet exactly at its range");
    }
}
// WGUI-181: a transport linked to a planet's surface and its cargo form a group whose generic nearby query runs at the largest range
// (strict); each source is then compared INCLUSIVELY against its own range. The cargo's range is 2 and the transport's 3: a planet exactly
// 2 away is admitted for the cargo only while the transport is landed (a transport in an orbiting fleet is strict on every path), a
// planet exactly 3 away is refused for both (the transport carries the group maximum, and the group query is strict).
void auto_spy_landed_group(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    struct Case { bool landed; std::int64_t distance; bool cargo_reaches, transport_reaches; const char* what; };
    const Case cases[] = {
        {false, 2, false, true, "an orbiting transport's cargo is strict at its own range 2 and the transport reaches 2 of its range 3"},
        {true, 2, true, true, "a landed transport's cargo below the group maximum reaches a planet exactly at its range"},
        {true, 3, false, false, "a planet exactly at the group maximum is refused for the landed transport and its cargo"},
    };
    for (const auto& item : cases) {
        auto config = spy_setup(false); const auto parent = buyer(config);
        const auto home = std::find_if(config.census->objects.begin(), config.census->objects.end(), [&](const auto& o) { return o.id == parent; })->planet;
        constexpr eawr::sim::EntityId hero = 50000;
        config.census->objects.push_back(ability_fixture::census_actor(hero, 1000, 2, home, parent));
        config.census->objects[1].original_type = config.census->objects[1].current_type = 2000;
        config.fleets[1].members[0].type = 2000;
        config.census->types.push_back({2000, {}, 0});
        config.fleet_control->types.push_back({2000, true, true, false});
        config.control->types.push_back({2000, 0, false, false});
        config.observer->types.push_back({2000, false, false, false});
        auto& movement = ability_fixture::add_movement(config);
        for (auto& type : movement.types) type.transport = type.type == 2000;
        std::vector<gc::MovementContents> rows;
        for (const auto& object : config.census->objects) if (object.current_type == 2000U)
            rows.push_back({object.id, object.id == parent ? std::vector<gc::FleetMember>{{hero, 1000}} : std::vector<gc::FleetMember>{}});
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
        movement.contents = std::move(rows);
        auto& profile = config.ability_host->profiles[0];
        profile.spy.reset(); profile.ground_activated.clear(); config.ability_host->activated_spy_abilities.clear();
        profile.auto_spies = {{"cargo probe", 9, Fixed::from_raw(-Fixed::scale), f(2), gc::bit(gc::Intelligence::fleet_contents)}};
        gc::GalacticAbilityProfile carrier = profile;
        carrier.type = 2000; carrier.has_market = false;
        carrier.auto_spies = {{"transport probe", 10, Fixed::from_raw(-Fixed::scale), f(3), gc::bit(gc::Intelligence::fleet_contents)}};
        config.ability_host->profiles.push_back(std::move(carrier));
        if (item.landed) for (auto& planet : config.observer->planets) if (planet.planet == home) planet.landed_transports = {{parent, 2, false, false}};
        std::vector<gc::PlanetId> others;
        for (auto& planet : config.planets) {
            if (planet.id == home) { planet.position = {f(0), f(0), f(0)}; continue; }
            planet.position = {others.empty() ? f(item.distance) : f(100 + static_cast<std::int64_t>(others.size())), f(0), f(0)};
            others.push_back(planet.id);
        }
        auto game = take(eawr::campaign::GameSession::create(config));
        hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto held = [&](eawr::sim::EntityId source, std::uint64_t ability) {
            std::set<gc::PlanetId> planets;
            for (const auto& r : game.galaxy().snapshot()->observer()->records)
                if (std::any_of(r.sources.begin(), r.sources.end(), [&](const auto& s) { return s.source == source && s.ability == ability; })) planets.insert(r.planet);
            return planets;
        };
        std::set<gc::PlanetId> cargo{home}, carrier_planets{home};
        if (item.cargo_reaches) cargo.insert(others.front());
        if (item.transport_reaches) carrier_planets.insert(others.front());
        expect(held(hero, 9) == cargo, item.what);
        expect(held(parent, 10) == carrier_planets, item.what);
    }
}
// WGUI-180/181: a landing at runtime resyncs the whole transport group and hands every source the group maximum computed
// once. A source below that maximum reaches a planet exactly at its range only if the handed value is right, whether the
// transport or its cargo carries the maximum, and the records equal those of a session built already landed, which
// computes the maximum per source.
void auto_spy_runtime_landing() {
    struct Case { std::int64_t cargo_range, transport_range, distance; bool cargo_reaches, transport_reaches; };
    const Case cases[] = {{2, 3, 2, true, true}, {3, 2, 2, true, true}, {2, 3, 3, false, false}, {3, 2, 3, false, false}};
    for (const auto& item : cases) {
        auto config = spy_setup(false); const auto parent = buyer(config);
        const auto home = std::find_if(config.census->objects.begin(), config.census->objects.end(), [&](const auto& o) { return o.id == parent; })->planet;
        constexpr eawr::sim::EntityId hero = 50000;
        config.census->objects.push_back(ability_fixture::census_actor(hero, 1000, 2, home, parent));
        config.census->objects[1].original_type = config.census->objects[1].current_type = 2000;
        config.fleets[1].members[0].type = 2000;
        config.census->types.push_back({2000, {}, 0});
        config.fleet_control->types.push_back({2000, true, true, false});
        config.control->types.push_back({2000, 0, false, false});
        config.observer->types.push_back({2000, false, false, false});
        auto& movement = ability_fixture::add_movement(config);
        for (auto& type : movement.types) type.transport = type.type == 2000;
        std::vector<gc::MovementContents> rows;
        for (const auto& object : config.census->objects) if (object.current_type == 2000U)
            rows.push_back({object.id, object.id == parent ? std::vector<gc::FleetMember>{{hero, 1000}} : std::vector<gc::FleetMember>{}});
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
        movement.contents = std::move(rows);
        auto& profile = config.ability_host->profiles[0];
        profile.spy.reset(); profile.ground_activated.clear(); config.ability_host->activated_spy_abilities.clear();
        profile.auto_spies = {{"cargo probe", 9, Fixed::from_raw(-Fixed::scale), f(item.cargo_range), gc::bit(gc::Intelligence::fleet_contents)}};
        gc::GalacticAbilityProfile carrier = profile;
        carrier.type = 2000; carrier.has_market = false;
        carrier.auto_spies = {{"transport probe", 10, Fixed::from_raw(-Fixed::scale), f(item.transport_range), gc::bit(gc::Intelligence::fleet_contents)}};
        config.ability_host->profiles.push_back(std::move(carrier));
        std::vector<gc::PlanetId> others;
        for (auto& planet : config.planets) {
            if (planet.id == home) { planet.position = {f(0), f(0), f(0)}; continue; }
            planet.position = {others.empty() ? f(item.distance) : f(100 + static_cast<std::int64_t>(others.size())), f(0), f(0)};
            others.push_back(planet.id);
        }
        const auto held = [](const gc::GalacticSession& world, eawr::sim::EntityId source, std::uint64_t ability) {
            std::set<gc::PlanetId> planets;
            for (const auto& r : world.snapshot()->observer()->records)
                if (std::any_of(r.sources.begin(), r.sources.end(), [&](const auto& s) { return s.source == source && s.ability == ability; })) planets.insert(r.planet);
            return planets;
        };
        const auto expected = [&](bool reaches) {
            std::set<gc::PlanetId> planets{home};
            if (reaches) planets.insert(others.front());
            return planets;
        };
        for (auto& relation : config.control->relations) relation.allied = true; // a native landing links only on an allied surface
        auto world = take(gc::GalacticSession::create(config));
        expect(held(world, hero, 9) == expected(item.distance < item.cargo_range)
            && held(world, parent, 10) == expected(item.distance < item.transport_range), "an orbiting group is strict at each source's own range");
        expect(take(world.land_native_transports(2, config.fleets[1].id)).admitted
            && std::any_of(world.snapshot()->control()->planets.begin(), world.snapshot()->control()->planets.end(),
                [&](const auto& row) { return row.planet == home && row.landed.size() == 1; }), "the transport lands at runtime");
        expect(held(world, hero, 9) == expected(item.cargo_reaches), "the resync gives the cargo the group maximum");
        expect(held(world, parent, 10) == expected(item.transport_reaches), "the resync gives the transport the group maximum");
        auto built = config;
        for (auto& planet : built.observer->planets) if (planet.planet == home) planet.landed_transports = {{parent, 2, false, false}};
        const auto recomputed = take(gc::GalacticSession::create(built));
        expect(held(world, hero, 9) == held(recomputed, hero, 9) && held(world, parent, 10) == held(recomputed, parent, 10),
            "the reused group maximum equals the recomputed one");
    }
}
} // namespace
int case_galactic_ability_theft_tests() {
    ability_fixture::arm_watchdog();
    try {
        std::vector<std::string> baseline; eawr::platform::ThreadWorkerAdapter one(1); cases(one, baseline); unworkable_prices(one, baseline); extreme_chances(one, baseline); capture_marks(one, baseline); capture_current_type(one, baseline); lifecycle(one, baseline); parent_loss(one, baseline, false); parent_loss(one, baseline, true); landing_theft_seam(one, baseline); ai_landing_theft(one, baseline); ai_landing_loss_notification(one, baseline); spy_cases(one, baseline); spy_landing_story(one, baseline); first_appropriate_bearer(one, baseline); consumed_contained_spy(one, baseline); auto_spy_cases(one, baseline); auto_spy_boundary(one, baseline); auto_spy_landed_group(one, baseline); auto_spy_runtime_landing();
        for (std::size_t workers : {2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter pool(workers); std::vector<std::string> hashes; cases(pool, hashes); unworkable_prices(pool, hashes); extreme_chances(pool, hashes); capture_marks(pool, hashes); capture_current_type(pool, hashes); voiced(pool, hashes); advisor_lines(pool); lifecycle(pool, hashes); parent_loss(pool, hashes, false); parent_loss(pool, hashes, true); landing_theft_seam(pool, hashes); ai_landing_theft(pool, hashes); ai_landing_loss_notification(pool, hashes); spy_cases(pool, hashes); spy_landing_story(pool, hashes); first_appropriate_bearer(pool, hashes); consumed_contained_spy(pool, hashes); auto_spy_cases(pool, hashes); auto_spy_boundary(pool, hashes); auto_spy_landed_group(pool, hashes);
            expect(hashes == baseline, "theft effects and restore hashes equal on1/2/4/8");
        }
        observer_and_idle();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
