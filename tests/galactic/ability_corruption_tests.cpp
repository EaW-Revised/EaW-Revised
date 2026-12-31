#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <vector>
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "ability_fixture.hpp"
#include "workshop_mod_folder.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/ability_host.hpp"
#include "eawr/sim/galactic/economy_corruption.hpp"
#include "eawr/sim/galactic/corruption_actions.hpp"
#include "eawr/sim/galactic/income.hpp"
#include "eawr/sim/galactic/replay.hpp"
#include "eawr/sim/galactic/scoring.hpp"
#include "eawr/sim/tactical/admission.hpp"
#include "eawr/script/authoritative/galactic_bridge.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../apps/viewer/src/galactic/ability_drop.hpp"

#include <exception>
#include <filesystem>
#include <map>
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
constexpr gc::TypeId unlock = (std::uint64_t{1} << 40) + 17;
gc::GalacticSetup setup(bool mission = false, std::uint32_t mission_mode = 2) {
    auto s = base_setup(); auto& host = *s.ability_host;
    host.profiles[0].has_market = false; host.profiles[0].corruption = gc::CorruptionAbilityProfile{"ACT", true};
    host.activated_corruption_abilities = {"ACT"};
    s.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::none;
    s.economy_corruption->players[0].benefits = true; // current beneficiary differs from acting owner
    auto& control = ability_fixture::add_control(s); control.types = {{1000, 0, false, false}};
    s.census->types.push_back({3000, {}, 0});
    for (const auto& planet : s.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 3000; row.retains_residual = true;
        row.surface_accessible = true; row.ground_base = {planet.owner, 1}; row.starbase = {planet.owner, 1}; control.planets.push_back(row);
        gc::CorruptionPlanet p; p.planet = planet.id; p.type = 3000; p.retains_influence = true;
        p.slots[0].type = gc::corruption_fixture::Type::piracy; p.slots[0].price = f(100); p.slots[0].credit_reward = f(25);
        p.slots[0].build_unlock = unlock; p.slots[0].unlock_build_cost = f(50); p.slots[0].tactical_upgrade = unlock + 1;
        if (mission) { p.slots[0].mode = mission_mode; p.slots[0].map = "AUTHORED"; p.slots[0].script = "PLOT"; }
        p.slots[2].type = gc::corruption_fixture::Type::racketeering; p.slots[2].price = f(2000);
        host.corruption_planets.push_back(p);
    }
    for (const gc::PlayerId id : ability_fixture::all_players) {
        gc::CorruptionPlayer player; player.player = id; // the neutral player authors no automatic upgrade
        if (id != ability_fixture::neutral_player) player.automatic_upgrades[2] = unlock + 10 + id;
        host.corruption_players.push_back(player);
    }
    return s;
}
gc::PreparedAbility prepare(eawr::campaign::GameSession& game, const gc::GalacticSetup& config,
    const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption});
    hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().ability_state()->preparations.at(0).corruption_choices.size() == 2, "authored slot gaps and unaffordable corruption choices remain visible");
    return gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0);
}
// The production way to restrict a planet: a story reward applied inside a step (a recorded corruption_lifecycle effect).
// A fresh or restored game installs the same plot and provider; the click is submitted by seat 1, the plot's owner.
eawr::core::Result<void> install_restriction_story(eawr::campaign::GameSession& game, gc::PlanetId planet) {
    namespace story = gc::story;
    story::EventDef event; event.name = "RESTRICT"; event.type = "STORY_CLICK_GUI"; event.params[0] = {"restrict"};
    event.reward_type = "RESTRICT_CORRUPTION"; event.reward_params[0] = {"PLANET"};
    story::SubPlotDef plot; plot.name = "RESTRICT.xml"; plot.owner = 1; plot.active = true; plot.events = {event};
    if (auto installed = game.install_story({}, {{1, "RESTRICT.xml"}}, {plot}); !installed) return installed;
    game.set_story_rewards([planet](gc::GalacticSession& world, const story::Triggered&, const eawr::sim::PartitionExecutor&)
        -> eawr::core::Result<eawr::campaign::GameSession::StoryRewardOutcome> {
        using Outcome = eawr::campaign::GameSession::StoryRewardOutcome;
        auto changed = world.set_corruption_flag(planet, gc::CorruptionPlanetFlag::restricted, true);
        if (!changed) return eawr::core::Result<Outcome>::failure(changed.error());
        return eawr::core::Result<Outcome>::success(Outcome{changed.value(), {}});
    });
    return eawr::core::Result<void>::success();
}
void information(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup();
    ability_fixture::add_observer(config, 1, {1000, 3000});
    config.ability_host->corruption_planets[1].slots = {}; // No authored choices
    auto& choice = config.ability_host->corruption_planets[0].slots[0];
    choice.required_mission_type = gc::corruption_fixture::Type::bribery; choice.mission_count = 1;
    choice.unit_types = {1000, 3000, 1000}; choice.unit_count = 1;
    config.ability_host->corruption_prerequisites = {{1000, false, true}, {3000, false, false}};
    choice.planet_types = {3000, 999999};
    auto& other = config.ability_host->corruption_planets[0].slots[2];
    other.unit_types = {3000, 1000}; other.unit_count = 2;
    auto game = take(eawr::campaign::GameSession::create(config));
    const auto before = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
    const auto draws = game.galaxy().economy_corruption()->random_draws;
    const auto snapshot = game.galaxy().view_snapshot({1});
    const auto* info = snapshot->corruption_information(config.planets[0].id);
    expect(info && info->information_only && !info->actor && !info->preparation, "information has no actor or execution preparation");
    if (info) {
        expect(info->choices.size() == 2 && info->choices[1].slot == 3, "information preserves authored gaps and prices");
        expect(!info->choices[0].live_prepared && info->choices[0].live_choice.has_value(), "information choices are display facts only");
        expect(!info->choices[0].missions_satisfied, "information tests the local player's own mission uses");
        expect(info->choices[0].units_satisfied && !info->choices[1].units_satisfied && info->choices[0].planets_satisfied,
            "shared requirement facts deduplicate alternatives and retain the global owned-planet ANY rule");
        expect(info->choices[0].available_units == 1 && info->choices[1].available_units == 1 && info->choices[1].required_unit_type == 1000
            && info->choices[0].completed_missions == 0,
            "hover facts retain the partial owner-scoped pooled unit count, representative art and the actual mission count");
    }
    const auto* empty = snapshot->corruption_information(config.planets[1].id);
    expect(empty && empty->information_only && empty->choices.empty(), "an empty information menu is a valid publication");
    expect(!snapshot->corruption_information(999999), "unknown planet has no inspection facts");
    expect(take(cp::save_game_checkpoint(game, cp::game_identities(config))) == before
        && game.galaxy().economy_corruption()->random_draws == draws
        && game.galaxy().ability_state()->preparations.empty() && game.galaxy().ability_state()->missions.empty(),
        "inspection never writes state, draws, debits, prepares or queues a mission");
    const gc::CommandPayload opened = gc::CorruptionDialogOpened{config.planets[0].id};
    expect(gc::decode_payload(gc::layer_of(opened), gc::opcode_of(opened), gc::encode_payload(opened)) == opened,
        "dialog-open story notice round trips the full planet identity");
    game.set_story_identities({{config.planets[0].id, "PLANET_A"}}, {}, {}, {});
    namespace story = gc::story;
    story::EventDef event; event.name = "OPEN"; event.type = "STORY_OPEN_CORRUPTION"; event.params[0] = {"PLANET_A"};
    story::SubPlotDef plot; plot.name = "OPEN.xml"; plot.owner = 1; plot.active = true; plot.events = {event};
    take(game.install_story({}, {{1, "OPEN.xml"}}, {plot}));
    take(game.submit({{game.completed_tick(), {1}, 1}, opened}));
    hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.story_engine()->triggered("OPEN.xml", "OPEN"), "information opening reaches the seat's live story engine");
}
// WST-140/141: the ability's own corruption menu raises STORY_GENERIC corruption_dialog (the information-only menu does not), the
// corruption it begins increase_corruption and a removal decrease_corruption, each to every plot; the removal a change of the
// planet's owner starts tells the story nothing.
void story_begins(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    namespace story = gc::story;
    const auto plot_events = [] {
        const auto event = [](const char* name, const char* type, const char* text, const char* reward = "CREDITS") {
            story::EventDef e; e.name = name; e.type = type; e.params[0] = {text}; e.reward_type = reward; e.reward_params[0] = {"PLANET_A"};
            return e;
        };
        // The acting human's plot: a plain click reaches only the clicking player's plots, every generic notice every plot.
        story::SubPlotDef plot; plot.name = "BEGIN.xml"; plot.owner = 2; plot.active = true;
        plot.events = {event("DIALOG", "STORY_GENERIC", "corruption_dialog"), event("UP", "STORY_GENERIC", "Increase_Corruption"),
            event("DOWN", "STORY_GENERIC", "DECREASE_CORRUPTION"), event("REMOVE", "STORY_CLICK_GUI", "remove", "REMOVE_CORRUPTION")};
        return plot;
    };
    {
        const auto config = setup(); const auto target = config.planets[0].id;
        auto game = take(eawr::campaign::GameSession::create(config));
        game.set_story_identities({{target, "PLANET_A"}}, {}, {}, {});
        take(game.install_story({}, {{2, "BEGIN.xml"}}, {plot_events()}));
        game.set_story_rewards([target](gc::GalacticSession& world, const story::Triggered& record, const eawr::sim::PartitionExecutor&)
            -> eawr::core::Result<eawr::campaign::GameSession::StoryRewardOutcome> {
            using Outcome = eawr::campaign::GameSession::StoryRewardOutcome;
            if (record.reward_type != "REMOVE_CORRUPTION") return eawr::core::Result<Outcome>::success(Outcome{true, {}});
            auto changed = world.begin_corruption(target, gc::corruption_fixture::Type::none, f(1));
            if (!changed) return eawr::core::Result<Outcome>::failure(changed.error());
            return eawr::core::Result<Outcome>::success(Outcome{changed.value(), {}});
        });
        const auto* plots = game.story_engine();
        const auto fired = [&](const char* name) { return plots->triggered("BEGIN.xml", name); };
        const auto prepared = prepare(game, config, pool, hashes);
        expect(game.galaxy().corruption_dialog_prepared(2, target) && !game.galaxy().corruption_dialog_prepared(1, target),
            "only the acting owner's open preparation makes the ability's own dialog");
        expect(!fired("DIALOG"), "preparing the ability raises no dialog notice before the menu opens");
        order(game, 2, gc::CorruptionDialogOpened{target}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(fired("DIALOG") && !fired("UP"), "the ability's own menu opening is STORY_GENERIC corruption_dialog, for every plot");
        order(game, 3, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto state = game.galaxy().ability_state()->transitions[0].transition;
        expect(state.increasing && fired("UP") && !fired("DOWN"), "the begun corruption is STORY_GENERIC increase_corruption");
        for (unsigned guard = 0; game.galaxy().clock().galactic_frame <= state.end && guard < 600; ++guard)
            hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(!fired("DOWN"), "a corruption that completes tells no removal");
        order(game, 4, gc::GuiClick{"remove"});
        for (int i = 0; i < 2; ++i) hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->transitions[0].transition.decreasing && fired("DOWN"),
            "a removal a story reward begins is STORY_GENERIC decrease_corruption");
    }
    {
        auto config = setup(); const auto target = config.planets[0].id;
        ability_fixture::add_observer(config, 1, {1000, 3000});
        auto game = take(eawr::campaign::GameSession::create(config));
        game.set_story_identities({{target, "PLANET_A"}}, {}, {}, {});
        take(game.install_story({}, {{2, "BEGIN.xml"}}, {plot_events()}));
        expect(game.galaxy().corruption_dialog_admitted(1, target) && !game.galaxy().corruption_dialog_prepared(1, target),
            "the beneficiary's dialog at the planet is the information-only one");
        take(game.submit({{game.completed_tick(), {1}, 1}, gc::CorruptionDialogOpened{target}}));
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(!game.story_engine()->triggered("BEGIN.xml", "DIALOG"), "the information-only menu raises no corruption_dialog");
    }
    {
        // The beneficiary loses the planet, so the change of owner begins the corruption's removal by itself.
        auto config = setup(); const auto target = config.planets[0].id;
        config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::piracy;
        auto world = take(gc::GalacticSession::create(config));
        std::vector<gc::GalacticSession::AbilityStoryNotice::Kind> told;
        world.set_ability_story_handler([&](const gc::GalacticSession::AbilityStoryNotice& notice) {
            told.push_back(notice.kind); return eawr::core::Result<void>::success();
        });
        expect(take(world.set_planet_faction(target, 2)), "the planet changes owner");
        hashes.push_back(take(world.step(pool)).state_hash.get());
        expect(world.ability_state()->transitions[0].transition.decreasing && told.empty(),
            "the removal a change of owner begins tells the story nothing");
    }
}
void information_admission(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    namespace story = gc::story;
    for (unsigned variant = 0; variant < 9; ++variant) {
        auto config = setup();
        if (variant != 0 && variant != 6) {
            auto& observer = ability_fixture::add_observer(config, 1, {1000, 3000});
            if (variant == 2) for (auto& row : observer.records)
                if (row.player == 2 && row.planet == config.planets[0].id) row.discovered = false;
            if (variant == 2 || variant == 3) { observer.human_observers = {2}; observer.solo_reference_human = 2; }
        }
        if (variant == 1) config.economy_corruption->players[0].benefits = false;
        if (variant == 2) config.economy_corruption->players[1].benefits = true;
        if (variant == 4) {
            // A corruption-capable actor requires complete planet authoring. Use a valid lifecycle-only
            // host to exercise a discovered planet with no corruption data, without violating setup validation.
            auto& host = *config.ability_host;
            host.profiles[0].corruption.reset(); host.profiles[0].lifecycle_only = true;
            host.activated_corruption_abilities.clear();
            host.corruption_planets.erase(host.corruption_planets.begin());
        }
        const auto target = variant == 5 ? gc::PlanetId{999999} : config.planets[0].id;
        const gc::PlayerId issuer = variant == 2 || variant == 6 ? 2 : 1;
        auto install = [&](auto& game) {
            game.set_story_identities({{config.planets[0].id, "PLANET_A"}}, {}, {}, {});
            story::EventDef event; event.name = "OPEN"; event.type = "STORY_OPEN_CORRUPTION"; event.params[0] = {"PLANET_A"};
            story::SubPlotDef one; one.name = "ONE.xml"; one.owner = 1; one.active = true; one.events = {event};
            auto two = one; two.name = "TWO.xml"; two.owner = 2;
            take(game.install_story({}, {{1, "ONE.xml"}, {2, "TWO.xml"}}, {one, two}));
        };
        auto game = take(eawr::campaign::GameSession::create(config)); install(game);
        const auto first_hash = hashes.size();
        if (variant == 6) static_cast<void>(prepare(game, config, pool, hashes));
        const bool admitted = variant == 3 || variant == 6 || variant == 7 || variant == 8;
        expect(game.galaxy().corruption_dialog_admitted(issuer, target) == admitted,
            "dialog authorization uses canonical beneficiary/discovery/data or an owned open preparation");
        if (variant == 0 || variant == 3)
            expect(!game.galaxy().view_snapshot({1}), "the no-observer and missing-human-view cases have no projection");
        const unsigned count = variant == 7 || variant == 8 ? 9U : 1U;
        for (unsigned i = 0; i < count; ++i) {
            gc::CommandPayload payload = variant == 8 && i < 8 ? gc::CommandPayload{gc::GuiClick{"unused"}}
                : gc::CommandPayload{gc::CorruptionDialogOpened{target}};
            take(game.submit({{game.completed_tick(), {issuer}, i + (variant == 6 ? 2U : 1U)}, std::move(payload)}));
        }
        const auto step = take(game.step(pool)); hashes.push_back(step.state_hash.get());
        const auto notices = std::count_if(step.story_notices.begin(), step.story_notices.end(), [](const auto& notice) {
            const auto* text = std::get_if<story::TextNotice>(&notice.payload);
            return text && text->kind == story::Text::open_corruption;
        });
        const std::ptrdiff_t expected = variant == 7 ? 8U : admitted && variant != 8 ? 1U : 0U;
        expect(notices == expected, "opcode 18 is canonical, safe without a view, and shares the eight-click bound");
        expect(game.story_engine()->triggered(issuer == 1 ? "ONE.xml" : "TWO.xml", "OPEN") == (expected != 0),
            "only an admitted dialog opening fires its player's plot");
        expect(!game.story_engine()->triggered(issuer == 1 ? "TWO.xml" : "ONE.xml", "OPEN"),
            "opcode 18 never fires another player's plot");
        if (variant >= 7) expect(step.diagnostics.size() == 1, "the ninth story click is diagnosed and dropped");
        // A recorded session really contains opcode 18, including refusals and MP owner routing; replay it on this worker count.
        const auto recording = take(gc::parse_replay(take(gc::write_replay(game.record()))));
        expect(std::any_of(recording.commands.begin(), recording.commands.end(), [](const auto& command) {
            return std::holds_alternative<gc::CorruptionDialogOpened>(command.payload);
        }), "the synthetic replay contains opcode 18");
        auto replayed = take(eawr::campaign::GameSession::from_replay(recording)); install(replayed);
        for (auto at = first_hash; at < hashes.size(); ++at)
            expect(take(replayed.step(pool)).state_hash.get() == hashes[at], "opcode 18 replay matches live canonical story state");
    }
}
void direct(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    const auto config = setup(); auto game = take(eawr::campaign::GameSession::create(config));
    const auto prepared = prepare(game, config, pool, hashes);
    expect(gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::special_execute,
        gc::encode_payload(gc::ExecutePreparedAbility{prepared})) == gc::CommandPayload{gc::ExecutePreparedAbility{prepared}}, "corruption prepared payload round trips");
    auto forged = prepared; forged.corruption.slot = 2;
    order(game, 2, gc::ExecutePreparedAbility{forged}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000), "forged corruption choice refuses before debit");
    order(game, 3, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(900) && game.return_state().heroes.size() == 1,
        "direct corruption debits real actor owner and schedules shared default return");
    const auto state = game.galaxy().ability_state()->transitions[0].transition;
    expect(state.increasing && state.end - state.start == 150, "direct corruption uses five logical seconds");
    const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
    auto fresh = take(cp::load_game_checkpoint(saved, identities, {}, pool));
    expect(take(cp::save_game_checkpoint(fresh.session, identities)) == saved, "fresh reconstruction retains exact transition and shared return state");
    for (unsigned guard = 0; game.galaxy().clock().galactic_frame <= state.end; ++guard) {
        expect(guard < 600, "corruption transition completes within a bounded number of ticks");
        if (guard >= 600) break;
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(take(fresh.session.step(pool)).state_hash.get() == hashes.back(), "saved corruption continuation equals uninterrupted state");
    }
    const auto* done = game.galaxy().ability_state();
    expect(!done->transitions[0].transition.active() && done->transitions[0].transition.current == gc::corruption_fixture::Type::piracy,
        "completion clears transition before reward consumers");
    expect(game.galaxy().snapshot()->player_economy()->players[0].credits == f(1025), "current first benefiting faction receives one-time reward rather than acting owner");
    expect(done->planet_entitlements[0].build_unlocks == std::vector<gc::TypeId>{unlock}, "full64 build unlock is planet local");
    {
        // #9101: shadow admission on the async AI lane shell reads the planet build unlocks (corruption_local_unlocks), which a
        // corruption completes after the start: a refreshed shell must hold the live entitlements, not the tick-0 (empty) ones.
        auto shell = take(gc::GalacticSession::create_lane_shell(game.galaxy()));
        expect(shell.ability_state() && shell.ability_state()->planet_entitlements != done->planet_entitlements,
            "a new lane shell does not hold the unlock yet (it is built from the setup)");
        take(shell.refresh_lane(game.galaxy()));
        const auto* after = shell.ability_state();
        expect(after && after->planet_entitlements == done->planet_entitlements,
            "a refreshed lane shell holds the build unlocks a corruption completed after the start");
    }
    expect(game.return_state().upgrades.size() == 3, "both players automatic and beneficiary tactical upgrade reach shared planet-held return ledger");
    const auto cash = game.galaxy().snapshot()->player_economy()->players[0].credits;
    for (int i = 0; i < 5; ++i) (void)take(game.step(pool));
    expect(game.galaxy().snapshot()->player_economy()->players[0].credits == cash, "settled completion never rewards again");
}
// WGCH-09/128: a direct corruption that began notifies the local acting owner with the chosen slot, once, and nobody else.
void direct_voice(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const std::uint32_t local : {2u, 1u}) {
        auto config = setup(); ability_fixture::add_observer(config, local, {1000, 3000});
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        const auto prepared = prepare(game, config, pool, hashes);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto voiced = std::count_if(notices.begin(), notices.end(), [](const auto& n) {
            return n.kind == gc::GalacticFeedbackNotice::Kind::corruption_success_voiced; });
        if (local == 2) {
            expect(voiced == 1, "a local acting owner hears the authored success speech once");
            const auto at = std::find_if(notices.begin(), notices.end(), [](const auto& n) {
                return n.kind == gc::GalacticFeedbackNotice::Kind::corruption_success_voiced; });
            expect(at != notices.end() && at->player == 2 && at->planet == config.planets[0].id && at->slot == prepared.corruption.slot,
                "the notice names the acting owner, the planet and the chosen slot");
        } else expect(voiced == 0, "a non-local acting owner voices nothing");
    }
}
// WGCH-128 (#13229): a direct corruption asks every human player once for the bearer's activation, whoever acts. A refusal, a
// mission (accepted, won or lost) and a mission's timed stand-in ask nobody. The bearer is player 2's.
void direct_activation(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    enum class Case { direct, forged, stale_unit, timed_mission, won_mission, lost_mission };
    for (const auto which : {Case::direct, Case::forged, Case::stale_unit, Case::timed_mission, Case::won_mission, Case::lost_mission})
        for (const std::vector<gc::PlayerId>& humans : {std::vector<gc::PlayerId>{1, 2}, std::vector<gc::PlayerId>{1}}) {
            const bool mission = which == Case::won_mission || which == Case::lost_mission;
            auto config = setup(mission || which == Case::timed_mission, which == Case::timed_mission ? 1 : 2);
            if (which == Case::stale_unit) {
                auto& choice = config.ability_host->corruption_planets[0].slots[0]; choice.unit_types = {1000}; choice.unit_count = 2;
                config.ability_host->corruption_prerequisites = {{1000, true, true}};
            }
            auto& observer = ability_fixture::add_observer(config, 1, {1000, 3000});
            observer.human_observers = humans; observer.solo_reference_human = 0;
            for (auto& player : observer.players) player.ai = std::find(humans.begin(), humans.end(), player.player) == humans.end();
            const auto type = config.ability_host->profiles[0].type;
            auto world = take(gc::GalacticSession::create(config));
            std::vector<gc::PlayerId> asked;
            world.set_feedback_notice_handler([&](const auto& notice) {
                if (notice.kind != gc::GalacticFeedbackNotice::Kind::ability_effect) return;
                expect(notice.ability == gc::AbilityKind::corruption && notice.planet == config.planets[0].id && notice.actor_type == type
                    && notice.acting_player == 2, "the activation names the consumed bearer's type and owner and the planet");
                asked.push_back(notice.player);
            });
            world.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
                return world.apply_battle_losses(std::span<const eawr::sim::EntityId>(&defeat.id, 1));
            });
            if (mission) world.set_corruption_mission_handler([](const auto&, const auto&) { return eawr::core::Result<bool>::success(true); });
            take(world.submit({{0, {2}, 1}, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption}}));
            hashes.push_back(take(world.step(pool)).state_hash.get());
            expect(asked.empty(), "opening the choice asks nobody");
            auto prepared = gc::prepared_ability(world.ability_state()->preparations[0], 0);
            if (which == Case::forged) prepared.price = f(1);
            take(world.submit({{1, {2}, 2}, gc::ExecutePreparedAbility{prepared}})); hashes.push_back(take(world.step(pool)).state_hash.get());
            const bool begins = which == Case::direct || which == Case::timed_mission;
            expect(world.ability_state()->transitions[0].transition.active() == begins && world.ability_state()->missions.size() == (mission ? 1U : 0U),
                "the fixture reaches the intended outcome");
            if (mission) {
                take(world.finish_corruption_mission(world.ability_state()->missions[0].request,
                    which == Case::won_mission ? gc::CorruptionMissionState::succeeded : gc::CorruptionMissionState::failed));
                hashes.push_back(take(world.step(pool)).state_hash.get());
            }
            expect(asked == (which == Case::direct ? humans : std::vector<gc::PlayerId>{}), which == Case::direct
                ? "every human player is asked for the activation exactly once" : "a refusal, a mission and its timed stand-in ask nobody");
        }
}
void staged_ai_invocation(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    // Variants: 0 admitted, 1 stale location, 2 the target planet is restricted by a story reward (the ground dispatch skips it).
    for (unsigned variant = 0; variant < 3; ++variant) {
        const bool stale = variant == 1, restricted = variant == 2;
        auto config = setup(true);
        config.seats[1].kind = gc::SeatKind::ai; config.seats[1].human_side_id = 0;
        auto& payer = config.production->players[1];
        payer.human = false; payer.uses_population_cap = false; payer.pay_as_you_go = true;
        config.economy_corruption->players[1].human = false;
        config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::corruption};
        auto game = take(eawr::campaign::GameSession::create(config));
        if (restricted) {
            const auto target = config.planets[0].id;
            take(game.configure_native_replay_owners([&](gc::GalacticSession& world) {
                auto changed = world.set_corruption_flag(target, gc::CorruptionPlanetFlag::restricted, true);
                return changed ? eawr::core::Result<void>::success() : eawr::core::Result<void>::failure(changed.error());
            }));
        }
        auth::SessionConfig clock; clock.tick_duration = {1, 30}; clock.galactic_clock = true;
        auth::ModuleManifest manifest;
        take(manifest.add("Ground.lua", "function Start() Activate() end"));
        auto scripts = take(auth::ScriptScheduler::create(clock, std::move(manifest)));
        take(scripts.register_binding("Activate", [actor = buyer(config), planet = config.planets[stale ? 1 : 0].id]
            (auth::BindingContext& context, const auth::ValueList&) {
            context.issue_command("galactic.ground_ability", {auth::Value{auth::Handle{foc::handle_player, 2}},
                auth::Value{auth::Handle{foc::handle_game_object, actor}}, auth::Value{auth::Handle{foc::handle_game_object, planet}}});
            return eawr::core::Result<auth::ValueList>::success({});
        }));
        take(scripts.create_instance(1, "Ground.lua"));
        auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0}; event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call; event.name = "Start";
        take(scripts.submit_event(std::move(event)));
        auto story = take(auth::ScriptScheduler::create(clock, {}));
        take(game.install_galactic_scripts(std::move(scripts), std::move(story)));
        take(game.galactic_scripts()->bind_ground_abilities());
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(!game.galaxy().ability_state()->transitions[0].transition.active(), "staged AI activation does not mutate during Lua service");
        hashes.push_back(take(game.step(pool)).state_hash.get());
        const bool admitted = variant == 0;
        expect(game.galaxy().ability_state()->transitions[0].transition.active() == admitted,
            "ground activation rechecks the actor's actual planet and the planet restriction at the ordinary command barrier");
        expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(admitted ? 900 : 1000),
            "staged AI corruption charges once only for an admitted current location");
        expect(game.return_state().heroes.size() == (admitted ? 1U : 0U), "staged AI corruption uses the ordinary hero return owner");
        if (restricted) expect(game.galaxy().ability_state()->preparations.empty(),
            "a restricted planet opens no preparation for an AI landing");
    }
}
void ai_invocation(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    // Each individual prerequisite can exclude the otherwise affordable piracy slot.
    // Gate 5 is not a prerequisite: the planet is restricted by a story reward, which refuses an AI seat like a human one.
    for (unsigned gate = 0; gate < 6; ++gate) {
        auto config = setup(true); config.economy_corruption->players[1].human = false;
        auto& choice = config.ability_host->corruption_planets[0].slots[0];
        if (gate == 1) choice.price = f(1001);
        if (gate == 2) { choice.required_mission_type = gc::corruption_fixture::Type::bribery; choice.mission_count = 1; }
        if (gate == 3) {
            choice.unit_types = {1000}; choice.unit_count = 2;
            config.ability_host->corruption_prerequisites = {{1000, false, true}};
        }
        if (gate == 4) {
            expect(config.planets[0].owner != 2, "required planet refusal fixture belongs to the actor's enemy");
            config.census->types.push_back({3001, {}, 0});
            config.control->planets[0].type = 3001;
            config.ability_host->corruption_planets[0].type = 3001;
            choice.planet_types = {3001}; // the only active instance belongs to the enemy
        }
        auto game = take(eawr::campaign::GameSession::create(config));
        if (gate == 5) {
            take(install_restriction_story(game, config.planets[0].id));
            take(game.submit({{game.completed_tick(), {1}, 1}, gc::GuiClick{"restrict"}}));
            hashes.push_back(take(game.step(pool)).state_hash.get());
            expect(game.galaxy().ability_state()->transitions[0].restricted, "the story reward restricted the AI's target planet");
        }
        const auto before = game.galaxy().economy_corruption()->random_draws;
        order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto* state = game.galaxy().ability_state();
        if (gate == 0) {
            expect(state->transitions[0].transition.active() && state->missions.empty()
                && state->corruption_usage[1].uses[2] == 1 && game.return_state().heroes.size() == 1,
                "AI preparation executes direct corruption despite authored tactical map, with usage and default return");
            expect(game.galaxy().economy_corruption()->random_draws == before + 1,
                "one eligible AI choice consumes one synchronized selection draw");
            expect(state->preparations.size() == 1 && !state->preparations[0].open,
                "AI settles its retained capability without leaving a human dialog open");
        } else {
            expect(state->preparations.empty() && state->missions.empty() && !state->transitions[0].transition.active()
                && game.return_state().heroes.empty() && game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000),
                "AI no-choice refusal applies credit, mission, unit and planet prerequisites before any debit or consumption");
            expect(game.galaxy().economy_corruption()->random_draws == before, "AI no-choice refusal consumes no selection draw");
        }
        const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
        cp::GameLoadOptions load;
        if (gate == 5) load.configure_session = [planet = config.planets[0].id](eawr::campaign::GameSession& fresh) { return install_restriction_story(fresh, planet); };
        auto fresh = take(cp::load_game_checkpoint(saved, ids, load, pool));
        expect(take(cp::save_game_checkpoint(fresh.session, ids)) == saved, "AI settled/refused state reconstructs exactly");
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(take(fresh.session.step(pool)).state_hash.get() == hashes.back(), "AI invocation restore continuation matches");
    }
    bool selected_racketeering = false;
    for (std::uint64_t seed : {1ULL, 23ULL, 28ULL, 43ULL}) {
        auto config = setup(); config.seed = seed; config.economy_corruption->players[1].human = false;
        auto& slots = config.ability_host->corruption_planets[0].slots;
        slots[0].price = slots[2].price = f(100);
        slots[0].planet_types = {9999}; // absent active-galaxy types are omitted
        auto game = take(eawr::campaign::GameSession::create(config));
        auto stream = *game.galaxy().economy_corruption();
        const auto draw = take(gc::economy_draw(stream, config.seed));
        const auto piracy = gc::corruption_actions::ai_score(gc::corruption_fixture::Type::piracy, 0);
        const auto racketeering = gc::corruption_actions::ai_score(gc::corruption_fixture::Type::racketeering, 0);
        const auto threshold = take(eawr::sim::math::multiply(take(eawr::sim::math::add(piracy, racketeering)), draw));
        const auto expected = threshold < piracy ? gc::corruption_fixture::Type::piracy : gc::corruption_fixture::Type::racketeering;
        if (seed != 1) {
            const auto uniform = draw < take(Fixed::from_ratio(1, 2)) ? gc::corruption_fixture::Type::piracy : gc::corruption_fixture::Type::racketeering;
            expect(expected != uniform, "weighted selection fixture distinguishes WGCH-50 scores from a uniform pick");
        }
        selected_racketeering |= expected == gc::corruption_fixture::Type::racketeering;
        order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->transitions[0].transition.target == expected,
            "AI weighted selection uses authored slot order and synchronized seed");
    }
    expect(selected_racketeering, "weighted selection also exercises the later racketeering slot");
}
void story_policy(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup(); ability_fixture::add_observer(config, 2, {1000, 3000});
    auto world = take(gc::GalacticSession::create(config));
    world.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
        return world.apply_battle_losses(std::span<const eawr::sim::EntityId>(&defeat.id, 1));
    });
    const auto planet = config.planets[0].id;
    expect(take(world.set_corruption_flag(planet, gc::CorruptionPlanetFlag::restricted, true)), "story restricts a known planet");
    expect(take(world.set_corruption_flag(planet, gc::CorruptionPlanetFlag::hologram, true)), "story enables its hologram flag");
    expect(!take(world.set_corruption_flag(999999, gc::CorruptionPlanetFlag::restricted, true)), "unknown planet flag refuses without mutation");
    take(world.submit({{world.completed_tick(), {2}, 1}, gc::PrepareGalacticAbility{buyer(config), planet, gc::AbilityKind::corruption}}));
    hashes.push_back(take(world.step(pool)).state_hash.get());
    expect(world.ability_state()->preparations.empty() && world.snapshot()->player_economy()->players[1].credits == f(1000),
        "restricted corruption refuses before preparation, debit, consumption and draw");
    const auto view = world.snapshot();
    const auto target = std::find_if(view->actor_records().begin(), view->actor_records().end(), [&](const auto& row) { return row.id == buyer(config); });
    expect(target != view->actor_records().end() && !eawr::viewer::galactic::ability_preview::target_admitted(
        *view, *target, planet, *config.ability_host, gc::AbilityKind::corruption), "corruption preview reads the same planet restriction");
    expect(!world.ability_state()->transitions[1].restricted && !world.ability_state()->transitions[1].hologram_enabled,
        "restriction and hologram flags are local to their planet");
    const auto saved = take(world.save_checkpoint_state());
    // A direct restore adopts the journal of the recording its owner was built from, so the restoring owner is built from this one's recording.
    auto restored = take(gc::GalacticSession::from_replay(world.record())); take(restored.load_checkpoint_state(saved));
    expect(restored.ability_state()->transitions == world.ability_state()->transitions, "checkpoint retains both planet flags");
    restored.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
        return restored.apply_battle_losses(std::span<const eawr::sim::EntityId>(&defeat.id, 1));
    });
    // Every later command goes to the original and to the restored session, which must agree after each tick (save/load in between).
    const auto lockstep = [&](const char* what, const auto& act) {
        act(world); act(restored);
        const auto hash = take(world.step(pool)).state_hash.get();
        hashes.push_back(hash);
        expect(take(restored.step(pool)).state_hash.get() == hash, what);
    };
    lockstep("the restored session refuses the restricted corruption exactly like the original", [&](gc::GalacticSession& s) {
        take(s.submit({{s.completed_tick(), {2}, 91}, gc::PrepareGalacticAbility{buyer(config), planet, gc::AbilityKind::corruption}}));
    });
    expect(restored.ability_state()->preparations.empty() && restored.snapshot()->player_economy()->players[1].credits == f(1000),
        "the restored session keeps the restriction: no preparation, no debit");
    lockstep("lifting the restriction after a restore keeps both sessions in step", [&](gc::GalacticSession& s) {
        expect(take(s.set_corruption_flag(planet, gc::CorruptionPlanetFlag::restricted, false)), "zero lifts the restriction");
        take(s.submit({{s.completed_tick(), {2}, 2}, gc::PrepareGalacticAbility{buyer(config), planet, gc::AbilityKind::corruption}}));
    });
    expect(!world.ability_state()->preparations.empty() && !restored.ability_state()->preparations.empty(),
        "lifting restriction restores ordinary corruption admission, also after a restore");
    const auto prepared = gc::prepared_ability(world.ability_state()->preparations.front(), 0);
    lockstep("a stale prepared choice is refused identically by the restored session", [&](gc::GalacticSession& s) {
        take(s.set_corruption_flag(planet, gc::CorruptionPlanetFlag::restricted, true));
        take(s.submit({{s.completed_tick(), {2}, 3}, gc::ExecutePreparedAbility{prepared}}));
    });
    expect(world.snapshot()->player_economy()->players[1].credits == f(1000)
        && restored.snapshot()->player_economy()->players[1].credits == f(1000),
        "a stale prepared choice rechecks the planet restriction before debit");
    // Story removal bypasses actor admission and never charges an actor, even on a restricted planet.
    auto corrupted = config; corrupted.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::piracy;
    auto removal_world = take(gc::GalacticSession::create(corrupted));
    take(removal_world.set_corruption_flag(planet, gc::CorruptionPlanetFlag::restricted, true));
    expect(take(removal_world.begin_corruption(planet, gc::corruption_fixture::Type::none, f(10))), "actor-free story removal starts on a corrupted planet");
    const auto transition = removal_world.ability_state()->transitions[0].transition;
    expect(transition.decreasing && transition.end - transition.start == 300
        && removal_world.snapshot()->player_economy()->players[1].credits == f(1000), "ten-second story removal has no actor debit");
    auto destroyed = corrupted; destroyed.economy_corruption->planets[0].destroyed = true;
    auto destroyed_world = take(gc::GalacticSession::create(destroyed));
    expect(!take(destroyed_world.begin_corruption(planet, gc::corruption_fixture::Type::none, f(10)))
        && destroyed_world.record().native_effects.empty(), "destroyed-planet story removal refuses without journaling");
    const auto journal = world.record(); auto replayed = take(gc::GalacticSession::from_replay(journal));
    while (replayed.completed_tick() < journal.final_tick_count) (void)take(replayed.step(pool));
    expect(replayed.ability_state()->transitions == world.ability_state()->transitions, "native journal reconstructs per-planet policy changes");
}
// A story restriction belongs to the planet, not to its owner: after the acting owner takes the planet by the ordinary
// political change, both flags are kept and that owner's own removal hero is still refused (unrestricted control: admitted).
void story_policy_capture(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool restricted : {false, true}) {
        auto config = setup(); const auto target = config.planets[0].id, actor = buyer(config);
        expect(config.planets[0].owner == 1, "the capture fixture planet starts with the enemy");
        config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::piracy;
        // Neither player benefits, so the capture itself starts no removal and the actor's own removal is the only transition.
        config.economy_corruption->players[0].benefits = false;
        auto& profile = config.ability_host->profiles[0]; profile.corruption.reset();
        profile.removal.emplace(); profile.removal->name = "MOD_REMOVE"; profile.removal->text_identity = "ModHero";
        profile.removal->hero = true; profile.removal->cost_multiplier = Fixed::from_ratio(1, 2).value();
        profile.removal->seconds = f(1);
        profile.ground_activated = {gc::AbilityKind::remove_corruption};
        config.ability_host->activated_removal_abilities = {"MOD_REMOVE"};
        config.ability_host->corruption_planets[0].removal_base_cost = f(100);
        ability_fixture::add_observer(config, 2, {1000, 3000});
        auto world = take(gc::GalacticSession::create(config));
        world.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
            return world.apply_battle_losses(std::span<const eawr::sim::EntityId>(&defeat.id, 1));
        });
        if (restricted) {
            expect(take(world.set_corruption_flag(target, gc::CorruptionPlanetFlag::restricted, true)), "the planet is restricted");
            expect(take(world.set_corruption_flag(target, gc::CorruptionPlanetFlag::hologram, true)), "the planet's hologram flag is on");
        }
        // The planet-faction story reward gives the planet to the acting owner through the ordinary ownership change.
        expect(take(world.set_planet_faction(target, 2)), "the acting owner takes the planet");
        hashes.push_back(take(world.step(pool)).state_hash.get());
        expect(world.snapshot()->planets()[0].owner == 2, "the capture reached the planet's owner");
        const auto& kept = world.ability_state()->transitions[0];
        expect(kept.restricted == restricted && kept.hologram_enabled == restricted
            && world.snapshot()->economy_corruption()->planets[0].corruption == gc::corruption_fixture::Type::piracy,
            "a capture keeps the planet's restriction and hologram flags and its corruption");
        take(world.submit({{world.completed_tick(), {2}, 1}, gc::DeployGroundAbility{actor, target}}));
        hashes.push_back(take(world.step(pool)).state_hash.get());
        expect(world.ability_state()->transitions[0].transition.active() == !restricted
            && world.snapshot()->player_economy()->players[1].credits == (restricted ? f(1000) : f(950)),
            "after the capture the new owner's removal hero is refused on a restricted planet and admitted otherwise");
    }
}
void human_refusal(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (unsigned gate = 1; gate < 3; ++gate) {
        auto config = setup();
        if (gate == 1) config.ability_host->activated_corruption_abilities.clear();
        if (gate == 2) config.economy_corruption->planets[0].destroyed = true;
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.empty() && game.return_state().heroes.empty()
            && game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000),
            "illegal human corruption preparation refuses before debit or hero removal");
    }
}
void missions(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    const auto base = setup(true); auto config = base; ability_fixture::add_observer(config, 2, {1000, 3000});
    auto direct = take(eawr::campaign::GameSession::create(config)); const auto prepared = prepare(direct, config, pool, hashes);
    // WGCH-199: with no live mission service the space mission can't be played, so the choice takes the original's direct
    // route (as AI and multiplayer do) instead of being disabled: offered, charged once, no mission, the timed transition.
    const auto* menu = direct.galaxy().snapshot()->corruption_menu();
    expect(menu && menu->choices[0].mission_available && menu->choices[1].mission_available,
        "a mission choice with no live mission service is still offered (it takes the direct route)");
    order(direct, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(direct.step(pool)).state_hash.get());
    const auto state = direct.galaxy().ability_state()->transitions[0].transition;
    expect(direct.galaxy().snapshot()->player_economy()->players[1].credits == f(900) && direct.return_state().heroes.size() == 1
        && direct.galaxy().ability_state()->missions.empty() && state.increasing && state.end - state.start == 150
        && direct.galaxy().ability_state()->corruption_usage[1].uses[2] == 1,
        "a space mission with no service debits once, queues no mission, counts one use and starts the five second transition");
    auto world = take(gc::GalacticSession::create(base)); std::vector<gc::HeroReturnRecord> returns;
    world.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
        auto scheduled = gc::schedule_hero_return(returns, defeat, world.clock().galactic_frame, world.snapshot()->planets());
        if (!scheduled) return eawr::core::Result<void>::failure(scheduled.error());
        return world.apply_battle_losses(std::span<const eawr::sim::EntityId>(&defeat.id, 1));
    });
    world.set_corruption_mission_handler([](const auto&, const auto&) { return eawr::core::Result<bool>::success(true); });
    take(world.submit({{0, {2}, 1}, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption}}));
    hashes.push_back(take(world.step(pool)).state_hash.get());
    auto chosen = gc::prepared_ability(world.ability_state()->preparations[0], 0);
    take(world.submit({{1, {2}, 2}, gc::ExecutePreparedAbility{chosen}})); hashes.push_back(take(world.step(pool)).state_hash.get());
    expect(returns.size() == 1 && !world.ability_state()->transitions[0].transition.active(), "accepted typed mission consumes actor but waits for actual result");
    const auto request = world.ability_state()->missions[0].request;
    take(world.finish_corruption_mission(request, gc::CorruptionMissionState::succeeded));
    hashes.push_back(take(world.step(pool)).state_hash.get());
    expect(world.ability_state()->transitions[0].transition.active() && world.ability_state()->corruption_usage[1].uses[2] == 1,
        "saved successful mission result begins transition and increments retained recipient usage");
    expect(!world.finish_corruption_mission(request, gc::CorruptionMissionState::succeeded), "duplicate live mission result refuses without journaling a second mutation");
}
// WGCH-198: a solo human land mission choice runs on the timed route (no mission service involved, unlike the space mode).
void land_timed(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup(true, 1); ability_fixture::add_observer(config, 2, {1000, 3000});
    auto game = take(eawr::campaign::GameSession::create(config));
    std::size_t voiced = 0;
    game.set_feedback_notice_handler([&](const auto& notice) {
        if (notice.kind == gc::GalacticFeedbackNotice::Kind::corruption_success_voiced) ++voiced; });
    const auto prepared = prepare(game, config, pool, hashes);
    const auto* menu = game.galaxy().snapshot()->corruption_menu();
    expect(menu && menu->choices[0].mission_available, "a land mission choice is offered available without a mission service");
    order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto state = game.galaxy().ability_state()->transitions[0].transition;
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(900) && game.return_state().heroes.size() == 1
        && game.galaxy().ability_state()->missions.empty() && state.increasing && state.end - state.start == 150
        && game.galaxy().ability_state()->corruption_usage[1].uses[2] == 1,
        "land corruption choice debits, queues no mission, counts one use and starts the five second transition");
    expect(voiced == 1, "a timed land choice takes the direct path and voices its success exactly once");
    for (unsigned guard = 0; game.galaxy().clock().galactic_frame <= state.end; ++guard) {
        expect(guard < 600, "land corruption transition completes within a bounded number of ticks");
        if (guard >= 600) break;
        hashes.push_back(take(game.step(pool)).state_hash.get());
    }
    expect(game.galaxy().ability_state()->transitions[0].transition.current == gc::corruption_fixture::Type::piracy
        && game.galaxy().snapshot()->player_economy()->players[0].credits == f(1025), "land corruption choice reaches its timed outcome");
}
void stale_units(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup(); auto& choice = config.ability_host->corruption_planets[0].slots[0];
    choice.unit_types = {1000}; choice.unit_count = 2; config.ability_host->corruption_prerequisites = {{1000, true, true}};
    auto game = take(eawr::campaign::GameSession::create(config)); const auto prepared = prepare(game, config, pool, hashes);
    order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(900) && game.return_state().heroes.empty(),
        "stale missing unit refusal is after debit and before actor consumption");
}
void representative(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup();
    // Alternative A exists only for the enemy. Eligibility passes via owned B;
    // the representative getter still chooses A and must not consume B.
    config.fleets[1].members[0].type = 1001;
    for (auto& row : config.census->objects) if (row.id == buyer(config)) row.original_type = row.current_type = 1001;
    config.census->types.insert(config.census->types.begin() + 1, {1001, f(1), 0});
    config.fleet_control->types.push_back({1001, false, true, false});
    config.control->types.push_back({1001, 0, false, false});
    auto profile = config.ability_host->profiles[0]; profile.type = 1001; config.ability_host->profiles.push_back(profile);
    auto& choice = config.ability_host->corruption_planets[0].slots[0]; choice.unit_types = {1000, 1001}; choice.unit_count = 1;
    config.ability_host->corruption_prerequisites = {{1000, true, false}, {1001, true, false}};
    auto game = take(eawr::campaign::GameSession::create(config)); const auto prepared = prepare(game, config, pool, hashes);
    order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().ability_state()->transitions[0].transition.active() && game.return_state().heroes.size() == 1,
        "pooled eligibility and global representative selection remain separate; enemy alternative does not redirect consumption to owned B");
}
// WGM-81, SND-69: an accepted corruption mission voices its commencing speech and its result voices the success or failure
// speech, to the local acting owner only, with the chosen slot; a cancelled request voices nothing.
void mission_voice(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    using Kind = gc::GalacticFeedbackNotice::Kind;
    for (const std::uint32_t local : {2u, 1u})
        for (const auto result : {gc::CorruptionMissionState::succeeded, gc::CorruptionMissionState::failed, gc::CorruptionMissionState::cancelled}) {
            auto config = setup(true); ability_fixture::add_observer(config, local, {1000, 3000});
            auto world = take(gc::GalacticSession::create(config));
            std::vector<gc::GalacticFeedbackNotice> notices;
            world.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
            world.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
                return world.apply_battle_losses(std::span<const eawr::sim::EntityId>(&defeat.id, 1));
            });
            world.set_corruption_mission_handler([](const auto&, const auto&) { return eawr::core::Result<bool>::success(true); });
            take(world.submit({{0, {2}, 1}, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption}}));
            hashes.push_back(take(world.step(pool)).state_hash.get());
            const auto prepared = gc::prepared_ability(world.ability_state()->preparations[0], 0);
            take(world.submit({{1, {2}, 2}, gc::ExecutePreparedAbility{prepared}})); hashes.push_back(take(world.step(pool)).state_hash.get());
            const auto count = [&](const Kind kind) {
                return std::count_if(notices.begin(), notices.end(), [&](const auto& n) { return n.kind == kind; }); };
            const auto voiced = [&](const Kind kind) {
                return std::find_if(notices.begin(), notices.end(), [&](const auto& n) { return n.kind == kind; }); };
            const bool acting = local == 2;
            expect(count(Kind::corruption_commencing_voiced) == (acting ? 1 : 0), "an accepted mission voices its commencing speech to the local acting owner only");
            if (acting) {
                const auto at = voiced(Kind::corruption_commencing_voiced);
                expect(at != notices.end() && at->player == 2 && at->planet == config.planets[0].id && at->slot == prepared.corruption.slot,
                    "the commencing notice names the acting owner, the planet and the chosen slot");
            }
            expect(count(Kind::corruption_success_voiced) == 0 && count(Kind::corruption_failure_voiced) == 0, "nothing is voiced before the mission result");
            take(world.finish_corruption_mission(world.ability_state()->missions[0].request, result));
            hashes.push_back(take(world.step(pool)).state_hash.get());
            const bool success = result == gc::CorruptionMissionState::succeeded, failure = result == gc::CorruptionMissionState::failed;
            expect(count(Kind::corruption_success_voiced) == (acting && success ? 1 : 0), "a mission success voices the success speech to the local acting owner once");
            expect(count(Kind::corruption_failure_voiced) == (acting && failure ? 1 : 0), "a mission failure voices the failure speech to the local acting owner once");
            if (acting && (success || failure)) {
                const auto at = voiced(success ? Kind::corruption_success_voiced : Kind::corruption_failure_voiced);
                expect(at != notices.end() && at->player == 2 && at->planet == config.planets[0].id && at->slot == prepared.corruption.slot,
                    "the result notice names the acting owner, the planet and the chosen slot");
            }
        }
}
void unsuccessful_missions(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const auto result : {gc::CorruptionMissionState::failed, gc::CorruptionMissionState::cancelled}) {
        const auto config = setup(true); auto world = take(gc::GalacticSession::create(config));
        world.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
            return world.apply_battle_losses(std::span<const eawr::sim::EntityId>(&defeat.id, 1));
        });
        world.set_corruption_mission_handler([](const auto&, const auto&) { return eawr::core::Result<bool>::success(true); });
        take(world.submit({{0, {2}, 1}, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption}}));
        hashes.push_back(take(world.step(pool)).state_hash.get());
        const auto prepared = gc::prepared_ability(world.ability_state()->preparations[0], 0);
        take(world.submit({{1, {2}, 2}, gc::ExecutePreparedAbility{prepared}})); hashes.push_back(take(world.step(pool)).state_hash.get());
        take(world.finish_corruption_mission(world.ability_state()->missions[0].request, result));
        hashes.push_back(take(world.step(pool)).state_hash.get());
        expect(world.ability_state()->missions[0].state == result && !world.ability_state()->transitions[0].transition.active()
            && world.ability_state()->corruption_usage[1].uses[2] == 0, "failure and cancellation settle without corruption or mission use credit");
    }
}
void startup(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup(); auto& slot = config.ability_host->corruption_planets[0].slots[2]; slot.credit_reward = f(13);
    config.ability_host->corruption_players[0].automatic_upgrades[4] = unlock + 20;
    config.ability_host->corruption_players[1].automatic_upgrades[4] = unlock + 21;
    config.ability_host->initial_corruption = {{config.planets[0].id, gc::corruption_fixture::Type::racketeering, 2}};
    auto game = take(eawr::campaign::GameSession::create(config));
    expect(game.galaxy().economy_corruption()->planets[0].corruption == gc::corruption_fixture::Type::racketeering
        && game.galaxy().snapshot()->player_economy()->players[1].credits == f(1013), "startup uses supplied owner recipient rather than ordinary first beneficiary");
    expect(!game.galaxy().ability_state()->transitions[0].transition.active() && game.return_state().upgrades.size() == 2,
        "startup installs immediate corruption and all-player planet upgrades without a timer");
    const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
    auto restored = take(cp::load_game_checkpoint(saved, ids, {}, pool));
    expect(take(cp::save_game_checkpoint(restored.session, ids)) == saved, "zero-tick initialization reconstructs exactly once");
    hashes.push_back(take(game.step(pool)).state_hash.get());
}
void observer_idle() {
    eawr::sim::InlineExecutor pool; auto config = setup();
    ability_fixture::add_observer(config, 2, {1000, 3000});
    auto game = take(eawr::campaign::GameSession::create(config)); std::vector<std::string> unused;
    const auto prepared = prepare(game, config, pool, unused); const auto* menu = game.galaxy().snapshot()->corruption_menu();
    expect(menu && menu->choices[0].live_prepared == prepared && menu->choices[0].live_choice->build_unlock == unlock,
        "observer-local corruption publication retains full64 exact capability and authored reward IDs");
    order(game, 2, gc::PauseGalaxy{}); (void)take(game.step(pool)); menu = game.galaxy().snapshot()->corruption_menu();
    const auto work = game.galaxy().ability_work(); const auto frame = game.galaxy().clock().galactic_frame;
    for (unsigned i = 0; i < 10000; ++i) {
        (void)take(game.step(pool)); expect(game.galaxy().snapshot()->corruption_menu() == menu, "idle corruption menu shares one immutable allocation");
    }
    expect(game.galaxy().ability_work() == work && game.galaxy().clock().galactic_frame == frame,
        "paused idle ticks do not scan ability inputs, rebuild menus or service transition time");
    config.observer->human_observers = {1}; config.observer->solo_reference_human = 1;
    auto foreign = take(eawr::campaign::GameSession::create(config)); (void)prepare(foreign, config, pool, unused);
    expect(!foreign.galaxy().snapshot()->corruption_menu(), "foreign observer never receives an actor's corruption capability");
    {
        auto multiplayer = config;
        multiplayer.observer->human_observers = {1, 2}; multiplayer.observer->solo_reference_human = 0;
        auto shared = take(eawr::campaign::GameSession::create(multiplayer));
        (void)prepare(shared, multiplayer, pool, unused);
        const auto host = shared.galaxy().view_snapshot({1});
        const auto guest = shared.galaxy().view_snapshot({2});
        expect(!host->corruption_menu() && guest->corruption_menu() && guest->corruption_menu()->player == 2,
            "seat-local corruption capability belongs only to the acting guest");
        expect(shared.galaxy().view_snapshot({2})->corruption_menu() == guest->corruption_menu()
            && !shared.galaxy().view_snapshot({1})->corruption_menu(), "corruption menu caches remain isolated across seat switches");
    }
    config.observer->human_observers = {2}; config.observer->solo_reference_human = 2;
    auto visible = take(eawr::campaign::GameSession::create(config));
    const auto choice = prepare(visible, config, pool, unused);
    order(visible, 2, gc::ExecutePreparedAbility{choice}); (void)take(visible.step(pool));
    const auto publication = visible.galaxy().snapshot();
    const auto transitions = publication->corruption_transitions();
    const auto at = std::find_if(transitions.begin(), transitions.end(), [&](const auto& row) { return row.planet == config.planets[0].id; });
    expect(at != transitions.end() && at->transition == visible.galaxy().ability_state()->transitions[0].transition,
        "WGP-47 publication retains exact committed current/target/flags and logical deadlines");
    const auto bytes = publication->canonical_bytes();
    const auto native = gc::GalacticSnapshot::native_view(publication, {});
    expect(native->corruption_transitions().data() == transitions.data() && publication->canonical_bytes() == bytes,
        "read-only native view borrows transition storage without changing canonical bytes");
    gc::NativeSnapshotChanges other_view; other_view.observer = *publication->observer();
    other_view.observer->human_observers = {1}; other_view.observer->solo_reference_human = 1;
    const auto foreign_view = gc::GalacticSnapshot::native_view(publication, std::move(other_view));
    expect(foreign_view->corruption_transitions().empty(),
        "observer replacement never borrows another player's admitted transition facts");
    const auto stacked_foreign = gc::GalacticSnapshot::native_view(foreign_view, {});
    expect(stacked_foreign->observer() && stacked_foreign->observer()->solo_reference_human == 1
        && stacked_foreign->corruption_transitions().empty(),
        "flattened native views retain inherited observer admission for corruption transitions");
    const auto stacked_local = gc::GalacticSnapshot::native_view(native, {});
    expect(stacked_local->corruption_transitions().data() == transitions.data(),
        "stacked unchanged native views share the admitted transition allocation");
    order(visible, 3, gc::PauseGalaxy{}); (void)take(visible.step(pool));
    const auto* storage = visible.galaxy().snapshot()->corruption_transitions().data();
    for (unsigned i = 0; i < 10; ++i) {
        (void)take(visible.step(pool));
        expect(visible.galaxy().snapshot()->corruption_transitions().data() == storage,
            "idle transitions share one publication allocation");
    }
    const auto ids = cp::game_identities(config);
    const auto save = take(cp::save_game_checkpoint(visible, ids));
    auto loaded = take(cp::load_game_checkpoint(save, ids, {}, pool));
    const auto restored = loaded.session.galaxy().snapshot()->corruption_transitions();
    expect(std::equal(restored.begin(), restored.end(), visible.galaxy().snapshot()->corruption_transitions().begin(),
        visible.galaxy().snapshot()->corruption_transitions().end()), "restored committed transition republishes unchanged");
}
namespace tactical = eawr::sim::tactical;
namespace campaign = eawr::campaign;
// One unit per side on a bare authored space map; the invader wins by destroying the defender's unit.
tactical::TacticalContent mission_content() {
    tactical::TacticalContent c;
    c.motion.rules.arc_degrees = f(30); c.motion.rules.expansion_distance = f(10);
    c.motion.profiles.push_back({1000, f(1), f(1), f(1), f(1), f(1)});
    tactical::DurabilityProfile durability; durability.type_id = 1000; durability.max_hull = f(100);
    c.durability.profiles.push_back(durability);
    c.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    c.victory.relevant_types = {1000}; c.victory.contenders = {1, 2}; c.victory.controlled_players = {1, 2};
    return c;
}
campaign::ConflictRecord mission_conflict(const gc::LiveCorruptionMission& mission, const gc::CorruptionChoice& choice, eawr::sim::EntityId id) {
    campaign::ConflictRecord c; c.id = id; c.planet = mission.planet; c.invader = mission.player; c.defender = 1;
    c.layer = campaign::BattleLayer::space; c.corruption_mission = true; c.map_identity = choice.map;
    c.seats = {{{1}, 1}, {{2}, 2}};
    c.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    for (const std::uint32_t player : {2U, 1U}) {
        tactical::UnitState unit; unit.entity_id = id + (player == 2 ? 1 : 2); unit.type_id = 1000; unit.owner = player;
        c.tactical.units.push_back(unit);
    }
    c.tactical.first_free_entity_id = id + 3;
    return c;
}
gc::TacticalLayerCommand damage_order(const campaign::ConflictRecord& c, eawr::sim::EntityId target) {
    tactical::TacticalReplay replay; replay.setup.players = c.tactical.players;
    replay.final_tick_count = 1;
    replay.commands.push_back({{0, 2, 1}, {target}, tactical::DamagePayload{f(1000)}});
    const auto bytes = take(tactical::write_replay(replay));
    const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
    const auto start = header + replay.setup.players.size() * 24 + 4;
    return {c.id, bytes[start + 20], {bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end()}};
}
// Composed GameSession path: accepted space mission -> child battle -> checkpoint while the child runs ->
// fresh reconstruction -> result -> corruption transition, usage and shared return state.
void accepted_space_mission(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    const auto config = setup(true);
    const auto install = [&](campaign::GameSession& game) {
        game.set_conflict_service([](const auto&, const auto&, auto) {
            return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success({});
        }, [](const campaign::ConflictRecord&) { return eawr::core::Result<tactical::TacticalContent>::success(mission_content()); }, {}, eawr::campaign::ScriptRequirement::none);
        game.set_corruption_mission_service([](const auto&, const auto& mission, const auto& choice, auto next) {
            campaign::Arbitration arbitration; arbitration.route = campaign::ConflictRoute::tactical; arbitration.forced_tactical = true;
            return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success(
                campaign::RecordedAdmission{0, mission_conflict(mission, choice, next), arbitration});
        });
    };
    auto game = take(campaign::GameSession::create(config)); install(game);
    const auto prepared = prepare(game, config, pool, hashes);
    order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
    // The queued admission reaches the conflict tail on a following tick; the forced route then starts the child.
    for (unsigned wait = 0; !game.battle() && wait < 10; ++wait) hashes.push_back(take(game.step(pool)).state_hash.get());
    if (!game.battle()) {
        std::cerr << "mission child absent: missions=" << game.galaxy().ability_state()->missions.size()
            << " pending=" << (game.pending_conflict() != nullptr) << " heroes=" << game.return_state().heroes.size() << std::endl;
    }
    expect(game.battle() && game.galaxy().ability_state()->missions.size() == 1
        && game.galaxy().ability_state()->missions[0].state == gc::CorruptionMissionState::queued,
        "accepted space mission starts the authored child and keeps the request open");
    expect(game.return_state().heroes.size() == 1 && !game.galaxy().ability_state()->transitions[0].transition.active(),
        "mission consumes the actor into the shared return state without starting the transition");
    const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
    cp::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none; load.configure_session = [&](campaign::GameSession& session) { install(session); return eawr::core::Result<void>::success(); };
    load.content = [](const campaign::ConflictRecord&) { return eawr::core::Result<tactical::TacticalContent>::success(mission_content()); };
    auto fresh = take(cp::load_game_checkpoint(saved, ids, load, pool));
    expect(fresh.session.battle() && take(cp::save_game_checkpoint(fresh.session, ids)) == saved,
        "fresh reconstruction retains the running mission child and request bit for bit");
    if (!game.battle() || !game.conflict()) return;
    const auto conflict = *game.conflict();
    const auto target = conflict.tactical.units[1].entity_id;
    const std::uint64_t first = game.completed_tick();
    for (auto* session : {&game, &fresh.session})
        take(session->submit({{session->completed_tick(), {2}, 3}, damage_order(conflict, target)}));
    for (unsigned guard = 0; game.battle() && guard < 2000; ++guard) {
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(take(fresh.session.step(pool)).state_hash.get() == hashes.back(), "saved mission child continuation equals uninterrupted state");
    }
    expect(!game.battle() && !fresh.session.battle() && game.completed_tick() > first, "mission child ended and returned to the galaxy");
    for (auto* session : {&game, &fresh.session}) {
        const auto* done = session->galaxy().ability_state();
        expect(done->missions[0].state == gc::CorruptionMissionState::succeeded && done->transitions[0].transition.active()
            && done->corruption_usage[1].uses[2] == 1,
            "child victory finishes the saved request, begins the transition and credits the retained recipient once");
        expect(session->return_state().heroes.size() == 1, "mission return leaves the consumed actor on its default return");
    }
}
// #7466 review F1: a stale preparation whose target planet now belongs to the actor's owner. The mission battle would have
// the same invader and defender, which the conflict queue refuses, and that refusal is not one of the original's
// (WGCH-127). So the probe sends the choice down the direct route before the debit (WGCH-199): charged once, no
// refusal, the timed transition. Before #7466's fix it was charged and then refused.
void stale_owned_target(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup(true); ability_fixture::add_observer(config, 2, {1000, 3000});
    auto game = take(campaign::GameSession::create(config));
    game.set_conflict_service([](const auto&, const auto&, auto) {
        return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success({});
    }, [](const campaign::ConflictRecord&) { return eawr::core::Result<tactical::TacticalContent>::success(mission_content()); }, {}, eawr::campaign::ScriptRequirement::none);
    // As the stock service: the defender is the target planet's current owner.
    game.set_corruption_mission_service([](const gc::GalacticSnapshot& snapshot, const auto& mission, const auto& choice, auto next) {
        auto record = mission_conflict(mission, choice, next);
        for (const auto& planet : snapshot.planets()) if (planet.id == mission.planet) record.defender = planet.owner;
        campaign::Arbitration arbitration; arbitration.route = campaign::ConflictRoute::tactical; arbitration.forced_tactical = true;
        return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success(
            campaign::RecordedAdmission{0, std::move(record), arbitration});
    });
    const auto prepared = prepare(game, config, pool, hashes);
    gc::PlayerId owner{};
    for (const auto& actor : game.galaxy().snapshot()->actor_records()) if (actor.id == prepared.actor) owner = actor.owner;
    expect(owner != 0, "the stale-preparation fixture finds the actor's owner");
    // The player takes the planet (here by the debug owner command) while the corruption menu is still open.
    order(game, 2, gc::DebugSetPlanetOwner{config.planets[0].id, owner}); hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto before = game.galaxy().snapshot()->player_economy()->players[1].credits;
    order(game, 3, gc::ExecutePreparedAbility{prepared});
    const auto step = take(game.step(pool)); hashes.push_back(step.state_hash.get());
    for (unsigned wait = 0; wait < 3; ++wait) hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto state = game.galaxy().ability_state()->transitions[0].transition;
    expect(before == f(1000) && game.galaxy().snapshot()->player_economy()->players[1].credits == f(900)
        && game.galaxy().ability_state()->missions.empty() && !game.battle() && !game.pending_conflict()
        && state.increasing && game.galaxy().ability_state()->corruption_usage[1].uses[2] == 1,
        "a stale preparation against the actor's own planet takes the direct route: charged once, no mission, the transition runs");
}
// #7499: the target planet changes hands in the execution's own tick, before the execution. The live owner is then a side that
// can defend, but the mission service still reads the published owner, here the acting player, so no battle can be built.
// The choice takes the direct route before the debit (WGCH-199); it used to be charged and then refused.
void same_tick_owner_change(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup(true);
    // A capture by a side that benefits from corruption starts a transition of its own (WGM-195), which would refuse the choice.
    config.economy_corruption->players[0].benefits = false;
    const auto planet = config.planets[0].id;
    auto game = take(campaign::GameSession::create(config));
    game.set_conflict_service([](const auto&, const auto&, auto) {
        return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success({});
    }, [](const campaign::ConflictRecord&) { return eawr::core::Result<tactical::TacticalContent>::success(mission_content()); }, {}, eawr::campaign::ScriptRequirement::none);
    // As the stock entry: the defender is the published owner, and a battle needs two different sides.
    game.set_corruption_mission_service([](const gc::GalacticSnapshot& snapshot, const auto& mission, const auto& choice, auto next) {
        using R = eawr::core::Result<std::optional<campaign::RecordedAdmission>>;
        auto record = mission_conflict(mission, choice, next);
        for (const auto& row : snapshot.planets()) if (row.id == mission.planet) record.defender = row.owner;
        if (record.defender == record.invader) return R::success({});
        campaign::Arbitration arbitration; arbitration.route = campaign::ConflictRoute::tactical; arbitration.forced_tactical = true;
        return R::success(campaign::RecordedAdmission{0, std::move(record), arbitration});
    });
    const auto prepared = prepare(game, config, pool, hashes);
    const auto owner = [&] {
        const auto snapshot = game.galaxy().snapshot();
        return std::find_if(snapshot->planets().begin(), snapshot->planets().end(), [&](const auto& row) { return row.id == planet; })->owner;
    };
    gc::PlayerId actor_owner{};
    for (const auto& actor : game.galaxy().snapshot()->actor_records()) if (actor.id == prepared.actor) actor_owner = actor.owner;
    order(game, 2, gc::DebugSetPlanetOwner{planet, actor_owner}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(owner() == actor_owner, "the acting player is the published owner");
    const auto before = game.galaxy().snapshot()->player_economy()->players[1].credits;
    order(game, 3, gc::DebugSetPlanetOwner{planet, 1});
    order(game, 4, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(owner() == 1, "the planet changed hands in the execution's tick");
    const auto state = game.galaxy().ability_state()->transitions[0].transition;
    expect(before == f(1000), "nothing is charged before the execution");
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(900),
        "an owner change in the execution's own tick charges the choice once");
    expect(game.galaxy().ability_state()->missions.empty() && !game.pending_conflict(), "no mission is queued");
    expect(state.increasing, "the charged choice starts its transition instead of being refused");
    expect(game.galaxy().ability_state()->corruption_usage[1].uses[2] == 1, "the direct route counts the choice's use");
}
// Player 2's hero stands at its own corrupted planet 0 and may remove the corruption for half of 100 credits in one second.
gc::GalacticSetup removal_setup() {
    auto config = setup();
    config.planets[0].owner = 2;
    config.control->planets[0].ground_base.owner = config.control->planets[0].starbase.owner = 2;
    config.production->planets[0].target_owner = 2;
    config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::black_market;
    auto& profile = config.ability_host->profiles[0]; profile.corruption.reset();
    profile.removal.emplace(); profile.removal->name = "MOD_REMOVE"; profile.removal->text_identity = "ModHero";
    profile.removal->hero = true; profile.removal->cost_multiplier = Fixed::from_ratio(1, 2).value();
    profile.removal->seconds = f(1); profile.removal->causes_despawn = false;
    profile.ground_activated = {gc::AbilityKind::remove_corruption};
    config.ability_host->activated_removal_abilities = {"MOD_REMOVE"};
    config.ability_host->corruption_planets[0].removal_base_cost = f(100);
    return config;
}
// WGCH-190 / WGCH-134: the landing of a hero that removes corruption reaches every player's plots.
void removal_landing_story(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    const auto config = removal_setup(); const auto target = config.planets[0].id;
    auto game = take(eawr::campaign::GameSession::create(config));
    take(ability_fixture::install_landing_story(game, config, target, "MODHERO"));
    order(game, 1, gc::DeployGroundAbility{buyer(config), target});
    const auto stepped = take(game.step(pool)); hashes.push_back(stepped.state_hash.get());
    std::vector<std::string> fired;
    for (const auto& row : stepped.story_triggers) fired.push_back(row.event);
    expect(ability_fixture::heard_landing(fired), "every player's plots hear a corruption-removing hero land, then deploy");
}
std::vector<std::string> fired_events(const eawr::campaign::GameTick& stepped) {
    std::vector<std::string> fired;
    for (const auto& row : stepped.story_triggers) fired.push_back(row.event);
    return fired;
}
// WGCH-128 / WGCH-134: planting corruption on the direct route tells every player's plots that the hero landed, whoever plants
// it. A lone human's choice that has a battle map is a mission in the original, which reports no landing. Ours reports none
// either: not for the land mission a story game queues (WST-123), nor when a space map takes the timed route (WGCH-199).
void planting_landing_story(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    enum class Case { human, computer, human_space_map, human_land_map, computer_space_map, shared_campaign_map };
    for (const auto scene : {Case::human, Case::computer, Case::human_space_map, Case::human_land_map, Case::computer_space_map,
            Case::shared_campaign_map}) {
        const bool map = scene != Case::human && scene != Case::computer;
        const bool computer = scene == Case::computer || scene == Case::computer_space_map;
        auto config = setup(map, scene == Case::human_land_map ? 1U : 2U);
        config.economy_corruption->players[1].human = !computer;
        config.ability_host->multiplayer = scene == Case::shared_campaign_map;
        auto game = take(eawr::campaign::GameSession::create(config));
        take(ability_fixture::install_landing_story(game, config, config.planets[0].id, "BEARER"));
        order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption});
        auto stepped = take(game.step(pool)); hashes.push_back(stepped.state_hash.get());
        if (!computer) { // a computer player chooses and plants in the same step
            expect(fired_events(stepped).empty(), "opening the corruption menu reports no landing");
            const auto prepared = gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0);
            order(game, 2, gc::ExecutePreparedAbility{prepared});
            stepped = take(game.step(pool)); hashes.push_back(stepped.state_hash.get());
        }
        const auto name = "scene " + std::to_string(static_cast<int>(scene));
        const bool mission = scene == Case::human_land_map;
        expect(game.galaxy().ability_state()->transitions[0].transition.active() != mission
            && game.galaxy().ability_state()->missions.size() == (mission ? 1U : 0U),
            name + (mission ? ": the land mission waits for its Begin" : ": the corruption began on the timed route"));
        const auto fired = fired_events(stepped);
        if (scene == Case::human_space_map || scene == Case::human_land_map)
            expect(fired.empty(), name + ": a choice that is a mission in the original reports no landing");
        else expect(ability_fixture::heard_landing(fired), name + ": every player's plots hear the planting hero land, then deploy");
    }
}
// A queued corruption mission reports no landing, neither when it is accepted nor when it is won. The won mission begins the corruption
// on the planet, and that alone is told, once (WST-141).
void mission_landing_story(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    const auto config = setup(true); auto world = take(gc::GalacticSession::create(config));
    using Notice = gc::GalacticSession::AbilityStoryNotice;
    std::vector<Notice> told;
    world.set_ability_story_handler([&](const Notice& notice) { told.push_back(notice); return eawr::core::Result<void>::success(); });
    world.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
        return world.apply_battle_losses(std::span<const eawr::sim::EntityId>(&defeat.id, 1));
    });
    world.set_corruption_mission_handler([](const auto&, const auto&) { return eawr::core::Result<bool>::success(true); });
    take(world.submit({{0, {2}, 1}, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption}}));
    hashes.push_back(take(world.step(pool)).state_hash.get());
    const auto prepared = gc::prepared_ability(world.ability_state()->preparations.at(0), 0);
    take(world.submit({{1, {2}, 2}, gc::ExecutePreparedAbility{prepared}})); hashes.push_back(take(world.step(pool)).state_hash.get());
    expect(told.empty() && !world.ability_state()->transitions[0].transition.active(), "an accepted corruption mission tells the story nothing yet");
    take(world.finish_corruption_mission(world.ability_state()->missions.at(0).request, gc::CorruptionMissionState::succeeded));
    hashes.push_back(take(world.step(pool)).state_hash.get());
    expect(world.ability_state()->transitions[0].transition.active()
        && std::none_of(told.begin(), told.end(), [](const auto& row) { return row.kind == Notice::Kind::hero_landed; }),
        "a corruption mission reports no landing");
    expect(told.size() == 1 && told[0].kind == Notice::Kind::corruption_begun && told[0].planet == config.planets[0].id
        && told[0].subject == static_cast<std::uint64_t>(world.ability_state()->transitions[0].transition.target),
        "a won corruption mission tells once that its corruption begins");
}
// A tutorial's STORY_DEPLOY steps, one planet each: a human's hero of the named type plants corruption on that step's planet, and
// that step fires and no other. The steps are read without their prerequisites and rewards, so each can be tried on its own.
void planting_steps(std::vector<gc::story::EventDef> steps, const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (auto& step : steps) {
        step.prereqs.clear(); step.branch.clear(); step.reward_list.clear(); step.reward_params = {};
        step.reward_type = "TRIGGER_AI"; step.reward_params[0] = {"Heard"};
    }
    for (const auto& step : steps) {
        const auto config = setup(); auto game = take(eawr::campaign::GameSession::create(config));
        std::map<gc::PlanetId, std::string> planets;
        for (const auto& planet : config.planets) planets.emplace(planet.id, "Elsewhere_" + std::to_string(planet.id));
        planets[config.planets[0].id] = step.params[1].at(0);
        game.set_story_identities(std::move(planets), {{1, "Alpha"}, {2, "Beta"}}, {{1000, step.params[0].at(0)}}, {});
        gc::story::SubPlotDef plot; plot.name = "Steps.xml"; plot.owner = 2; plot.events = steps;
        gc::story::Config names; names.factions = {{"ALPHA", 1}, {"BETA", 2}};
        take(game.install_story(names, {{2, "steps.xml"}}, {plot}));
        order(game, 2, gc::ExecutePreparedAbility{prepare(game, config, pool, hashes)});
        const auto stepped = take(game.step(pool)); hashes.push_back(stepped.state_hash.get());
        expect(fired_events(stepped) == std::vector<std::string>{step.name}, "planting corruption fires the step " + step.name);
    }
}
void tutorial_steps(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    std::vector<gc::story::EventDef> steps;
    for (const char* planet : {"First_World", "Second_World", "Third_World"}) {
        gc::story::EventDef step; step.name = gc::story::upper(std::string("STEP_") + planet); step.type = "STORY_DEPLOY";
        step.params[0] = {"Synthetic_Saboteur"}; step.params[1] = {planet};
        steps.push_back(std::move(step));
    }
    planting_steps(std::move(steps), pool, hashes);
}
// The same with the STORY_DEPLOY steps an installed mod's own plot file authors for `hero`.
int installed_steps(const std::string& id, const std::string& plot_file, const std::string& hero) {
    namespace fs = std::filesystem;
    const auto root = eawr::testing::game_root();
    if (!root) return eawr::testing::skip_installed("SKIPPED: set EAWR_EAW_GAME_ROOT\n", 77, std::cout);
    const fs::path game(*root);
    const auto folder = galactic_test::workshop_mod_folder(id, game);
    auto layers = folder.empty() ? std::vector<eawr::vfs::LayerRoot>{} : eawr::vfs::mod_chain_roots(folder);
    if (layers.empty()) return eawr::testing::skip_installed("SKIPPED: workshop mod " + id + " is not installed on this host\n", 77, std::cout);
    layers.emplace_back("expansion", game / "corruption" / "Data");
    layers.emplace_back("base", game / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& layer : take(eawr::vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(layer.mount));
    const auto files = take(eawr::vfs::Vfs::mount(mounts));
    eawr::campaign::StoryPlots plots;
    take(eawr::campaign::load_story_plot(files, 2, plot_file, plots));
    std::map<std::string, gc::story::EventDef> steps; // a plot list may name one file twice
    for (const auto& plot : plots.subplots) for (const auto& event : plot.events)
        if (event.type == "STORY_DEPLOY" && !event.params[0].empty() && gc::story::upper(event.params[0].front()) == gc::story::upper(hero)
            && !event.params[1].empty()) steps.emplace(event.name, event);
    expect(!steps.empty(), "the installed plot waits for " + hero + " to deploy");
    std::vector<gc::story::EventDef> rows;
    for (const auto& [name, step] : steps) { rows.push_back(step); std::cout << "step " << name << " at " << step.params[1].front() << '\n'; }
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers); std::vector<std::string> hashes;
        planting_steps(rows, pool, hashes);
        if (workers == 1) baseline = hashes; else expect(hashes == baseline, "installed steps are equal on 1/2/4/8 workers");
    }
    return galactic_test::failures ? 1 : 0;
}

// #12524: movement links the fleet before the militia revolt evacuates the orbit in the same tick.
void arrival_during_revolt(gc::GalacticSetup config, const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    using Game = eawr::campaign::GameSession;
    const auto target = config.planets[0].id, source = config.planets[1].id, fleet = config.fleets[0].id;
    config.fleets[0].orbit = source;
    for (auto& object : config.census->objects) if (object.container == fleet) object.planet = source;
    // One turn to face the target, then 30 advances at unit speed between the two planet bounds.
    config.planets[1].position.x = f(33);
    config.movement->access.front().potential_conflict = true;
    const auto run = [&](Game& game) {
        game.set_conflict_service([](const auto&, const auto&, auto) {
            expect(false, "the evacuated fleet never reaches battle admission");
            return eawr::core::Result<std::optional<eawr::campaign::RecordedAdmission>>::success({});
        }, [](const auto&) { return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({}); },
            {}, eawr::campaign::ScriptRequirement::none);
        bool arrived{};
        std::vector<std::string> ticks;
        for (unsigned tick = 0; tick < 32; ++tick) {
            ticks.push_back(take(game.step(pool)).state_hash.get());
            const auto snapshot = game.galaxy().snapshot();
            for (const auto& event : snapshot->events()) {
                if (event.kind != gc::GalacticEventKind::movement_finished || event.subject != fleet || event.value != target) continue;
                arrived = true;
                expect(std::any_of(snapshot->events().begin(), snapshot->events().end(), [&](const auto& row) {
                    return row.kind == gc::GalacticEventKind::planet_owner_changed && row.subject == target
                        && row.value == ability_fixture::neutral_player;
                }), "arrival coincides with the revolt");
                expect(std::any_of(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& row) {
                    return row.id == fleet && row.motion.transit && row.orbit == 0;
                }), "the arriving fleet departs with the other fleets");
            }
        }
        expect(arrived, "the enemy fleet completes its jump");
        return ticks;
    };
    auto game = take(Game::create(config));
    take(game.submit({{0, {1}, 1}, gc::MoveFleet{fleet, {source, target}, {}}}));
    order(game, 1, gc::DeployGroundAbility{buyer(config), target});
    const auto live = run(game);
    auto replay = take(Game::from_replay(take(gc::parse_replay(take(gc::write_replay(game.record()))))));
    expect(run(replay) == live, "arrival and revolt replay matches each live tick");
    hashes.insert(hashes.end(), live.begin(), live.end());
}
void removal(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (unsigned variant = 0; variant < 16; ++variant) {
        auto config = removal_setup(); const auto target = config.planets[0].id, actor = buyer(config);
        auto& profile = config.ability_host->profiles[0];
        if (variant == 1) profile.removal->cost_multiplier = f(2);
        if (variant == 2) profile.removal->seconds = f(2);
        profile.removal->causes_despawn = variant == 3;
        if (variant == 4) profile.removal->initially_enabled = false;
        if (variant == 5) profile.ground_activated.clear();
        if (variant == 6) config.ability_host->corruption_planets[0].removal_base_cost = f(3000);
        if (variant == 7) config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::none;
        if (variant == 8) config.ability_host->corruption_planets[0].removal_base_cost = f(-100);
        if (variant == 10) {
            config.planets[0].owner = 1;
            config.control->planets[0].ground_base.owner = config.control->planets[0].starbase.owner = 1;
            config.production->planets[0].target_owner = 1;
        }
        if (variant == 11) profile.removal->cost_multiplier = {};
        if (variant == 12) config.ability_host->activated_removal_abilities.clear();
        if (variant == 13) {
            config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::militia;
            profile.removal->causes_despawn = true;
        }
        if (variant == 14) {
            // WGCH-17: a militia planet with a starbase, a special political source, a political modifier, an enemy
            // fleet in orbit and an enemy force landed; the removal's completion runs the revolt.
            config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::militia;
            ability_fixture::add_movement(config);
            config.fleets[0].orbit = target;
            for (auto& object : config.census->objects) if (object.container == config.fleets[0].id) object.planet = target;
            auto& presence = config.control->planets[0];
            presence.starbase = {2, 3}; presence.special_control = {f(1)};
            presence.transition_modifiers.push_back({7, 99, Fixed::from_ratio(1, 2).value(), 0});
            arrival_during_revolt(config, pool, hashes);
        }
        // The viewer reads observer-local service rows, not the raw host state.
        ability_fixture::add_observer(config, 2, {1000, 3000});
        auto game = take(eawr::campaign::GameSession::create(config));
        // WGUI-187-S8 (legacy #9823): the removal's begun line and the militia revolt line.
        std::vector<gc::GalacticFeedbackNotice> advisor_lines;
        game.set_feedback_notice_handler([&](const auto& notice) {
            if (notice.kind == gc::GalacticFeedbackNotice::Kind::advisor_line) advisor_lines.push_back(notice);
        });
        unsigned land_notices{}, deploy_notices{};
        game.set_story_notice_handler([&](const eawr::campaign::GameStoryNotice& notice) {
            if (const auto* travel = std::get_if<gc::story::TravelNotice>(&notice.payload);
                travel && (travel->kind == gc::story::Travel::land || travel->kind == gc::story::Travel::deploy_hero)) {
                const bool land = travel->kind == gc::story::Travel::land;
                expect(!notice.player && notice.observer_planet == target && travel->fleet.absent && travel->fleet.types.empty()
                    && travel->hero == (land ? std::optional<std::string>{} : std::optional<std::string>{"ModHero"}),
                    "a removal's landing names no player and no fleet, and its deployment names the hero");
                ++(land ? land_notices : deploy_notices);
            }
            return eawr::core::Result<void>::success();
        });
        if (variant == 9) {
            take(game.set_ability_lifecycle(actor, true, true, gc::AbilityKind::remove_corruption));
            hashes.push_back(take(game.step(pool)).state_hash.get()); // publish the lifecycle change before preview
        }
        if (variant == 15) {
            take(install_restriction_story(game, target));
            take(game.submit({{game.completed_tick(), {1}, 1}, gc::GuiClick{"restrict"}}));
            hashes.push_back(take(game.step(pool)).state_hash.get());
            hashes.push_back(take(game.step(pool)).state_hash.get()); // publish the restriction to the viewer snapshot
            expect(game.galaxy().ability_state()->transitions[0].restricted, "the story reward restricted the removal target");
        }
        const auto preview = eawr::viewer::galactic::ability_drop_candidate(*game.galaxy().snapshot(), 2,
            config.fleets[1].id, *config.ability_host);
        expect(bool(preview) == (variant < 4 || variant == 6 || variant == 8 || variant == 11 || variant == 13 || variant == 14),
            "shared viewer slot admits authored enabled removal on a corrupted owned target independently of price");
        order(game, 1, gc::DeployGroundAbility{actor, target});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        const bool success = variant < 4 || variant == 8 || variant == 11 || variant == 12 || variant == 13 || variant == 14;
        const auto price = variant == 1 ? f(200) : variant == 8 || variant == 11 ? Fixed{} : f(50);
        expect(game.galaxy().snapshot()->player_economy()->players[1].credits == take(eawr::sim::math::subtract(f(1000), success ? price : Fixed{})),
            "removal uses authored base times multiplier, clamps negative cost and never charges a refusal");
        expect(land_notices == (success ? 1U : 0U) && deploy_notices == (success ? 1U : 0U)
            && game.return_state().heroes.size() == (variant == 3 || variant == 13 ? 1U : 0U),
            "removal notifies and consumes only on successful activation with the authored flag");
        const auto state = game.galaxy().ability_state()->transitions[0].transition;
        expect(state.active() == success && (!success || (!state.increasing && state.decreasing
            && state.end - state.start == (variant == 2 ? 60U : 30U))), "authored removal seconds control the transition deadline");
        expect(std::count_if(game.galaxy().snapshot()->events().begin(), game.galaxy().snapshot()->events().end(),
            [&](const auto& event) { return event.kind == gc::GalacticEventKind::corruption_removal_started
                && event.subject == target && event.value == profile.type; }) == (success ? 1 : 0),
            "successful removal publishes one typed source/target event even when the actor is consumed");
        if (variant == 13 || variant == 14) {
            // #6257: the corrupt-militia removal is no longer refused; it starts like any other removal.
            expect(game.galaxy().snapshot()->economy_corruption()->planets[0].corruption == gc::corruption_fixture::Type::militia
                && game.galaxy().ability_state()->transitions[0].transition.decreasing
                && game.galaxy().snapshot()->player_economy()->players[1].credits == take(eawr::sim::math::subtract(f(1000), f(50))),
                "militia removal starts its transition and charges the authored price");
        }
        const auto ids = cp::game_identities(config);
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        cp::GameLoadOptions load; // variant 15 restores a game that carries a story plot: the restored game reinstalls it
        if (variant == 15) load.configure_session = [target](eawr::campaign::GameSession& fresh) { return install_restriction_story(fresh, target); };
        auto fresh = take(cp::load_game_checkpoint(saved, ids, load, pool));
        expect(take(cp::save_game_checkpoint(fresh.session, ids)) == saved, "removal profile and lifecycle state restore byte for byte");
        if (variant == 15) expect(fresh.session.galaxy().ability_state()->transitions[0].restricted,
            "a restriction set by a recorded story reward restores with the game");
        unsigned owner_changes{};
        for (unsigned tick = 0; tick < 70; ++tick) {
            hashes.push_back(take(game.step(pool)).state_hash.get());
            for (const auto& event : game.galaxy().snapshot()->events())
                if (event.kind == gc::GalacticEventKind::planet_owner_changed && event.subject == target
                    && event.value == ability_fixture::neutral_player) ++owner_changes;
            expect(take(fresh.session.step(pool)).state_hash.get() == hashes.back(), "saved removal continuation equals uninterrupted state");
        }
        expect(!success || game.galaxy().snapshot()->economy_corruption()->planets[0].corruption == gc::corruption_fixture::Type::none,
            "successful removal finishes through the existing corruption completion owner");
        {
            using Advisor = gc::GalacticFeedbackNotice::Advisor;
            const auto count = [&](const Advisor which) { return std::count_if(advisor_lines.begin(), advisor_lines.end(),
                [&](const auto& line) { return line.advisor == which && line.planet == target; }); };
            expect(count(Advisor::removal_begin) == (success ? 1 : 0), "a begun removal queues exactly one advisor line, a refusal none");
            expect(count(Advisor::planetary_revolt) == (success && (variant == 13 || variant == 14) ? 1 : 0),
                "only the completed removal of corrupt militia queues the planetary-revolt line");
            for (const auto& line : advisor_lines) expect(line.player == 2 && line.colour_player == 2,
                "the removal and revolt lines go to the human observer in the planet owner's colour");
        }
        if (variant == 13 || variant == 14) {
            // WGCH-17: the completed militia removal cleared the starbase, special and political sources, the enemy
            // fleet left orbit, and allegiance went neutral at 1.
            const auto* control = game.galaxy().snapshot()->control();
            const auto& presence = control->planets[0];
            expect(presence.starbase.level == 0 && presence.special_control.empty() && presence.transition_modifiers.empty(),
                "militia revolt clears the starbase, special structures and political modifiers");
            const auto& allegiance = control->state[0];
            expect(allegiance.target_player == ability_fixture::neutral_player && allegiance.current_player == ability_fixture::neutral_player
                && allegiance.current > Fixed::from_ratio(9, 10).value(), "militia revolt processes neutral allegiance at 1");
            // WGA-513 (#10115): the revolt is a committed change of owner, which the AI's conversion stamp is fed from.
            expect(owner_changes == 1 && game.galaxy().snapshot()->planets()[0].owner == ability_fixture::neutral_player,
                "militia revolt records the planet's change of owner to neutral once");
            if (variant == 14) {
                const auto fleet = std::find_if(game.galaxy().snapshot()->fleets().begin(), game.galaxy().snapshot()->fleets().end(),
                    [&](const auto& row) { return row.id == config.fleets[0].id; });
                expect(fleet != game.galaxy().snapshot()->fleets().end() && fleet->orbit != target,
                    "militia revolt sends each orbiting owner's fleet away from the planet");
            }
        }
    }
}
// #12279 / WGCH-70 / #8552: a hero who removes corruption, and a named hero spent as a corruption's requirement, take the company
// transport they leave empty with them. The company is then one scoring death, told as the company (the ledger and the script's call are
// written together, WGP-104). A transport with somebody else aboard stays and nothing is told of it. A hero who is his own requirement
// passes both consumptions and is still one death.
void consumed_company_transport(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    enum class Use { removal, requirement, own_requirement };
    struct Case { Use use; bool escort; const char* what; };
    constexpr gc::TypeId hero_type = 1000, required_type = 1001, transport_type = 2000, company_type = 2500;
    constexpr eawr::sim::EntityId team = 54000, transport = 54001, hero = 54002, companion = 54003;
    for (const auto& [use, escort, what] : {Case{Use::removal, false, "removal, alone: "}, Case{Use::removal, true, "removal, escorted: "},
            Case{Use::requirement, false, "requirement, alone: "}, Case{Use::requirement, true, "requirement, escorted: "},
            Case{Use::own_requirement, false, "own requirement: "}}) {
        const std::string name = what;
        auto config = setup(); const auto target = config.planets[0].id, outside = buyer(config);
        auto& host = *config.ability_host;
        const bool spent = use == Use::requirement; // the hero aboard is the requirement of the hero outside
        const auto type = spent ? required_type : hero_type;
        auto required = host.profiles[0]; required.type = required_type; host.profiles.push_back(required);
        gc::CensusType company; company.type = company_type; company.company = true; company.transport = transport_type;
        company.members = {hero_type, required_type, transport_type};
        auto& types = config.census->types; // 1000 and 3000 until now
        types.insert(types.begin() + 1, {gc::CensusType{required_type, f(1), 0}, gc::CensusType{transport_type, {}, 0}, company});
        config.fleet_control->types.push_back({required_type, false, true, false});
        config.fleet_control->types.push_back({transport_type, true, true, false});
        config.control->types.push_back({required_type, 0, false, false});
        config.control->types.push_back({transport_type, 0, false, false});
        // The requirement waits at another planet; the acting hero stands at the target.
        const auto place = spent ? config.planets[1].id : target;
        config.fleets.push_back({team, 2, place, {{transport, transport_type}}});
        auto vessel = ability_fixture::census_actor(transport, transport_type, 2, place, team);
        vessel.original_type = company_type; vessel.combat_role = gc::ActorCombatRole::transport;
        config.census->objects.push_back(vessel);
        config.census->objects.push_back(ability_fixture::census_actor(hero, type, 2, place, transport));
        auto& movement = ability_fixture::add_movement(config); movement.types.back().transport = true;
        movement.contents = {{transport, {{hero, type}}}};
        if (escort) {
            config.census->objects.push_back(ability_fixture::census_actor(companion, hero_type, 2, place, transport));
            movement.contents[0].children.push_back({companion, hero_type});
        }
        if (use == Use::removal) {
            config.planets[0].owner = 2;
            config.control->planets[0].ground_base.owner = config.control->planets[0].starbase.owner = 2;
            config.production->planets[0].target_owner = 2;
            config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::black_market;
            auto& profile = host.profiles[0]; profile.corruption.reset();
            profile.removal.emplace(); profile.removal->name = "MOD_REMOVE"; profile.removal->text_identity = "ModHero";
            profile.removal->hero = true; profile.removal->cost_multiplier = f(1); profile.removal->seconds = f(1);
            profile.removal->causes_despawn = true;
            profile.ground_activated = {gc::AbilityKind::remove_corruption};
            host.activated_removal_abilities = {"MOD_REMOVE"};
            host.corruption_planets[0].removal_base_cost = f(100);
        } else {
            auto& choice = host.corruption_planets[0].slots[0];
            choice.unit_types = {type}; choice.unit_count = 1; host.corruption_prerequisites = {{type, true, true}};
            if (use == Use::own_requirement) { // the named requirement must be the only one of its type
                config.fleets[1].members[0].type = required_type;
                for (auto& row : config.census->objects) if (row.id == outside) row.original_type = row.current_type = required_type;
            }
        }
        auto game = take(eawr::campaign::GameSession::create(config));
        if (use == Use::removal) order(game, 1, gc::DeployGroundAbility{transport, target});
        else {
            order(game, 1, gc::PrepareGalacticAbility{spent ? outside : hero, target, gc::AbilityKind::corruption});
            hashes.push_back(take(game.step(pool)).state_hash.get());
            const auto& open = game.galaxy().ability_state()->preparations;
            expect(open.size() == 1, name + "the corruption menu opens");
            if (open.size() != 1) continue;
            order(game, 2, gc::ExecutePreparedAbility{gc::prepared_ability(open[0], 0)});
        }
        expect(game.galaxy().score_ledger().deaths.empty(), name + "nobody is lost before the use");
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->transitions[0].transition.active(), name + "the use succeeds");
        const auto world = game.galaxy().snapshot();
        const auto records = world->actor_records();
        const auto has = [&](const eawr::sim::EntityId id) {
            return std::any_of(records.begin(), records.end(), [&](const auto& row) { return row.id == id; });
        };
        expect(!has(hero) && has(outside) != spent, name + "the used heroes are gone and nobody else");
        expect(has(transport) == escort && has(companion) == escort, name + "an emptied transport goes with its last passenger, an occupied one stays");
        const auto fleets = world->fleets();
        expect(std::any_of(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == team; }) == escort,
            name + "no empty fleet stays on the map");
        decltype(gc::CampaignScoreLedger::deaths) expected;
        if (!escort) expected[{2, 0, company_type}] = 1;
        if (spent) expected[{2, 0, hero_type}] = 1;
        expect(game.galaxy().score_ledger().deaths == expected, name + "the lost company is one death, an occupied one is none");
        const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
        auto fresh = take(cp::load_game_checkpoint(saved, ids, {}, pool));
        expect(take(cp::save_game_checkpoint(fresh.session, ids)) == saved, name + "the loss restores byte for byte");
        for (int i = 0; i < 3; ++i) {
            hashes.push_back(take(game.step(pool)).state_hash.get());
            expect(take(fresh.session.step(pool)).state_hash.get() == hashes.back(), name + "the restored game runs on equally");
        }
        expect(game.galaxy().score_ledger().deaths == expected, name + "the company is not told again");
    }
}
// #8157: a market hero's drop on a planet that holds no market is refused with the reason the player can be told. The
// setup authors the Black Market choice (slot 2) on every planet or on none, and the planet carries no corruption or a
// different one: "cannot host" when nothing authors the choice, "other corruption" when it is authored but the planet
// already carries another type, "not established" when it is authored and the planet is clean.
void market_refusals(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    using Type = gc::corruption_fixture::Type;
    struct Row { const char* label; Type corruption; bool authored; gc::GalacticRejectReason reason; };
    const Row rows[] = {
        {"a clean planet that authors the choice is not established yet", Type::none, true, gc::GalacticRejectReason::market_not_established},
        {"a planet with another corruption refuses as such", Type::racketeering, true, gc::GalacticRejectReason::market_other_corruption},
        {"a clean planet that authors no choice cannot host", Type::none, false, gc::GalacticRejectReason::market_cannot_host},
        {"another corruption without an authored choice still cannot host", Type::racketeering, false, gc::GalacticRejectReason::market_cannot_host},
    };
    for (const auto& row : rows) {
        auto config = setup(); auto& host = *config.ability_host;
        host.profiles[0].has_market = true;
        config.economy_corruption->planets[0].corruption = row.corruption;
        if (row.authored) for (auto& planet : host.corruption_planets) {
            planet.slots[1].type = Type::black_market; planet.slots[1].price = f(1500);
        }
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::black_market});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto snapshot = game.galaxy().snapshot();
        const auto events = snapshot->events();
        const auto refusal = std::find_if(events.begin(), events.end(), [](const auto& event) {
            return event.kind == gc::GalacticEventKind::command_rejected; });
        expect(refusal != events.end() && refusal->reason == row.reason, row.label);
        expect(game.galaxy().ability_state()->preparations.empty()
            && game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000), "a refused market preparation opens nothing and costs nothing");
    }
}
// WGEP-139: RESTRICT_BLACK_MARKET refuses the drop and the preparation of that planet before anything opens, leaves a menu that is
// already open alone, survives a save and the replay of the recording, and lifts again.
void market_restriction(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup();
    config.ability_host->profiles[0].has_market = true;
    config.ability_host->profiles[0].market.causes_despawn = false; // no hero-consumption owner in this bare session
    config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::black_market;
    const auto planet = config.planets[0].id;
    const auto actor = buyer(config);
    constexpr auto flag = gc::CorruptionPlanetFlag::black_market_restricted;
    const auto reason = [](const gc::GalacticSession& world) -> std::optional<gc::GalacticRejectReason> {
        for (const auto& event : world.snapshot()->events())
            if (event.kind == gc::GalacticEventKind::command_rejected) return event.reason;
        return std::nullopt;
    };
    auto world = take(gc::GalacticSession::create(config));
    const auto send = [&](gc::GalacticSession& session, std::uint64_t sequence, gc::CommandPayload payload) {
        take(session.submit({{session.completed_tick(), {2}, sequence}, std::move(payload)}));
        const auto hash = take(session.step(pool)).state_hash.get();
        hashes.push_back(hash);
        return hash;
    };
    expect(take(world.set_corruption_flag(planet, flag, true)), "the story closes a known planet's market");
    expect(!take(world.set_corruption_flag(999999, flag, true)), "an unknown planet refuses without a change");
    const auto closed = world.ability_state()->transitions[0];
    expect(closed.black_market_restricted && !closed.restricted && !closed.hologram_enabled
        && !world.ability_state()->transitions[1].black_market_restricted, "the restriction is its own flag on its own planet");
    send(world, 1, gc::PrepareGalacticAbility{actor, planet, gc::AbilityKind::black_market});
    expect(reason(world) == gc::GalacticRejectReason::ability_not_usable_here && world.ability_state()->preparations.empty(),
        "a closed market refuses the preparation");
    send(world, 2, gc::DeployGroundAbility{actor, planet});
    expect(reason(world) == gc::GalacticRejectReason::ability_not_usable_here && world.ability_state()->preparations.empty(),
        "a closed market refuses the hero's drop");
    auto restored = take(gc::GalacticSession::from_replay(world.record()));
    take(restored.load_checkpoint_state(take(world.save_checkpoint_state())));
    expect(restored.ability_state()->transitions == world.ability_state()->transitions, "a save keeps the restriction");
    auto replay = take(gc::GalacticSession::from_replay(world.record()));
    std::string replayed;
    while (replay.completed_tick() < world.completed_tick()) replayed = take(replay.step(pool)).state_hash.get();
    expect(replayed == hashes.back() && replay.ability_state()->transitions == world.ability_state()->transitions,
        "the recording replays the restriction");
    for (auto* session : {&world, &restored}) expect(take(session->set_corruption_flag(planet, flag, false)), "zero opens the market again");
    const auto open = [&](gc::GalacticSession& session) {
        return send(session, 3, gc::PrepareGalacticAbility{actor, planet, gc::AbilityKind::black_market}); };
    expect(open(world) == open(restored), "the restored session stays in step");
    expect(!reason(world) && world.ability_state()->preparations.size() == 1, "an opened market prepares its menu");
    expect(take(world.set_corruption_flag(planet, flag, true)), "the story closes the market under an open menu");
    send(world, 4, gc::ExecutePreparedAbility{gc::prepared_ability(world.ability_state()->preparations[0], 0)});
    expect(!reason(world) && world.snapshot()->player_economy()->players[1].credits == f(900), "an open menu still sells");
}
} // namespace
// #7426: the corruption menu is published only for a planet the human player has discovered (WGUI-99), and a lone stealth hero
// does not discover the planet it orbits (WGUI-01). The host refuses such a preparation with a reason the seat is told
// instead of holding an open preparation nobody can see or cancel; a discovered planet still opens the menu, and an AI
// owner, which chooses without a published menu, is not gated. In multiplayer each human's own discovery decides, never the
// other human's. Variants: 0 solo undiscovered, 1 solo discovered, 2 AI undiscovered, 3 AI discovered, 4 multiplayer with
// only the other human discovering it, 5 multiplayer with only the acting human discovering it.
void undiscovered_target(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    std::optional<gc::corruption_fixture::Type> ai_target[2];
    for (unsigned variant = 0; variant < 6; ++variant) {
        const bool ai = variant == 2 || variant == 3, multiplayer = variant >= 4;
        auto config = setup();
        auto& observer = ability_fixture::add_observer(config, ai ? 1 : 2, {1000, 3000});
        if (multiplayer) { observer.human_observers = {1, 2}; observer.solo_reference_human = 0; }
        const auto planet = config.planets[0].id;
        for (auto& record : observer.records) if (record.planet == planet) {
            if (record.player == 2) record.discovered = variant == 1 || variant == 3 || variant == 5;
            if (record.player == 1 && multiplayer) record.discovered = variant == 4;
        }
        if (ai) config.economy_corruption->players[1].human = false;
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, gc::AbilityKind::corruption});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto snapshot = game.galaxy().snapshot();
        const auto events = snapshot->events();
        const bool refused = std::any_of(events.begin(), events.end(), [](const auto& event) {
            return event.kind == gc::GalacticEventKind::command_rejected
                && event.reason == gc::GalacticRejectReason::ability_target_undiscovered; });
        const auto* state = game.galaxy().ability_state();
        // The acting human's own menu: in multiplayer its seat's view, in solo the local snapshot.
        const bool menu_shown = multiplayer ? game.galaxy().view_snapshot({2})->corruption_menu() != nullptr
                                            : snapshot->corruption_menu() != nullptr;
        if (variant == 0 || variant == 4) {
            expect(refused && state->preparations.empty() && !menu_shown
                && game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000),
                variant == 0 ? "a human corruption preparation on an undiscovered planet is refused as undiscovered, with no hidden open menu"
                    : "in multiplayer the acting human's own discovery decides: another human's discovery does not admit it");
        } else if (variant == 1 || variant == 5) {
            expect(!refused && state->preparations.size() == 1 && state->preparations[0].open && menu_shown,
                variant == 1 ? "a discovered planet still opens the corruption menu"
                    : "in multiplayer the acting human's discovery opens its menu although the other human has not discovered the planet");
        } else {
            expect(!refused && state->transitions[0].transition.active() && state->preparations.size() == 1 && !state->preparations[0].open,
                "an AI owner chooses and settles without a published menu, discovered or not");
            ai_target[variant - 2] = state->transitions[0].transition.target;
        }
    }
    expect(ai_target[0] && ai_target[0] == ai_target[1], "an AI's corruption choice is the same with or without its discovery");
}
int case_galactic_ability_corruption_tests(int argc, char** argv) {
    ability_fixture::arm_watchdog();
    if (argc == 5 && std::string(argv[1]) == "--installed-mod") {
        try { return installed_steps(argv[2], argv[3], argv[4]); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    std::size_t phase_index = 0; // names the phase in a thrown failure
    try {
        using Phase = void (*)(const eawr::sim::PartitionExecutor&, std::vector<std::string>&);
        const Phase phases[] = {information, information_admission, story_begins, direct, direct_voice, direct_activation, ai_invocation, staged_ai_invocation, story_policy, story_policy_capture, human_refusal, undiscovered_target, market_refusals, market_restriction, missions, land_timed, stale_units, representative, mission_voice, unsuccessful_missions, accepted_space_mission, stale_owned_target, same_tick_owner_change, startup, removal, removal_landing_story, planting_landing_story, mission_landing_story, tutorial_steps, consumed_company_transport};
        std::vector<std::string> baseline;
        for (std::size_t count : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter workers(count); std::vector<std::string> hashes;
            phase_index = 0;
            for (const Phase phase : phases) { phase(workers, hashes); ++phase_index; }
            if (count == 1) baseline = hashes;
            else expect(hashes == baseline, "corruption command, transition, reward and restore hashes equal on 1/2/4/8");
        }
        observer_idle();
    } catch (const std::exception& error) { std::cerr << "phase " << phase_index << ": " << error.what() << std::endl; return 1; }
    return galactic_test::failures ? 1 : 0;
}
