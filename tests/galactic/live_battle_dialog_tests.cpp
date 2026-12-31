#include "../support/result.hpp"
#include "eawr/vfs/vfs.hpp"
#include "galactic_support.hpp"
#include "galactic/live_battle_dialog_view.hpp"
#include "galactic/forecast_card.hpp"
#include "galactic/galactic_save_hints.hpp"
#include "galactic/auto_summary_hint.hpp"
#include "galactic/live_battle_bounty.hpp"
#include "galactic/gc_vote_trace.hpp"
#include "galactic/galactic_mode_seats.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/sim/galactic/synthetic.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {
namespace gc = eawr::sim::galactic;
namespace cp = eawr::campaign;
namespace view = eawr::viewer::galactic;
using galactic_test::expect;
template<class T> T checked(eawr::core::Result<T> result) {
    return eawr::testing::result_code_colon::take(std::move(result));
}
// A retained land defeat and a later returned space victory must both drain.
void retained_results_drain() {
    eawr::platform::LiveGameFrame frame;
    auto land = std::make_shared<eawr::platform::LiveAutoResolveOutcome>();
    land->land = true; land->planet = 2; land->invader = 2; land->defender = 1;
    land->result.conflict = 70; land->result.winner = 2;
    frame.auto_resolve_outcome = land;
    auto space = std::make_shared<cp::ConflictRecord>();
    space->id = 80; space->planet = 2; space->invader = 1; space->defender = 2;
    frame.result_conflict = space;
    cp::BattleResult victory; victory.conflict = 80; victory.winner = 1;
    frame.result = victory;
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Lost planet"); };
    names.side = [](auto) { return view::BattleDialogSide{}; };
    names.type = [](auto) { return view::CampaignResultType{}; };
    view::BattleSummaryAcknowledgements acknowledged;
    std::vector<std::uint64_t> shown;
    for (unsigned close = 0; close < 4; ++close) {
        const auto dialog = view::live_battle_dialog_view(frame, {1}, 1, acknowledged, names);
        if (dialog.phase == view::BattleDialogPhase::hidden) break;
        shown.push_back(dialog.conflict);
        expect(view::acknowledge_battle_summary(acknowledged, frame, dialog.conflict), "published summary can be acknowledged");
    }
    for (const auto id : shown) std::cout << "result-screen " << id << '\n';
    expect(shown == std::vector<std::uint64_t>{80, 70}, "retained_results_drain: each result presents exactly once");
    expect(view::live_battle_dialog_view(frame, {1}, 1, acknowledged, names).phase == view::BattleDialogPhase::hidden,
        "retained_results_drain: closing both results leaves the presentation queue empty");
    using eawr::sim::galactic::story::Consumer;
    const view::ViewHints hints{acknowledged, 2, 9, true, {{10, 3}, {20, 5}}, {7, 8},
        {{{Consumer::gui, "GUI_Component_Visibility", {"Selector", "1"}}, {Consumer::gui, "GUI_Component_Text", {"title", ""}}}, {"Map_01"}}};
    const auto bytes = view::view_hints(hints);
    const auto restored = view::view_hints(bytes);
    expect(restored == hints, "save hints round trip both acknowledgements and the existing UI state");
    expect(view::live_battle_dialog_view(frame, {1}, 1, restored.acknowledgement, names).phase == view::BattleDialogPhase::hidden,
        "loading the drained summary state cannot reopen either result");
    for (std::size_t size = 0; size < bytes.size(); ++size)
        expect(view::view_hints(std::vector<std::uint8_t>(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size))) == view::ViewHints{},
            "truncated save hints never restore a partial acknowledgement");
    auto invalid = bytes; invalid.push_back(0);
    expect(view::view_hints(invalid) == view::ViewHints{}, "save hints reject trailing bytes");
    invalid = bytes; std::fill_n(invalid.end() - 14, 4, std::uint8_t{0xff}); // the count of selected buttons
    expect(view::view_hints(invalid) == view::ViewHints{}, "save hints reject a count beyond the payload");
    invalid = bytes; invalid[7] = 3;
    expect(view::view_hints(invalid) == view::ViewHints{}, "old single-acknowledgement hints use no legacy reader");
    invalid[7] = 4;
    expect(view::view_hints(invalid) == view::ViewHints{}, "previous hints without a summary snapshot use no legacy reader");
    // BVS-01/03: the battle on screen travels with the campaign save, for the seat and the battle it was saved in.
    auto with_battle = hints;
    auto& battle = with_battle.battle.emplace();
    battle.conflict = 80; battle.seat = {2};
    battle.view.camera = eawr::viewer::BattleSaveCamera{{120.0F, 0.0F, -45.5F}, 0.25F, 30.0F, 28.0F};
    battle.view.groups[3] = {41, 17, 23};
    battle.view.groups[0] = {5};
    const auto battle_bytes = view::view_hints(with_battle);
    expect(view::view_hints(battle_bytes) == with_battle, "the battle camera and control groups round trip in a campaign save");
    for (std::size_t size = 0; size < battle_bytes.size(); ++size)
        expect(view::view_hints(std::vector<std::uint8_t>(battle_bytes.begin(), battle_bytes.begin() + static_cast<std::ptrdiff_t>(size))) == view::ViewHints{},
            "truncated battle hints restore no partial UI state");
    auto no_camera = with_battle; no_camera.battle->view.camera.reset();
    expect(view::view_hints(view::view_hints(no_camera)) == no_camera, "a battle without a camera keeps its groups");
    auto plain = hints; plain.story_gui = {};
    // With no dialog state the saved seat and tab immediately precede two empty u32 counts.
    plain.build_tab = {{2}, true};
    auto earlier = view::view_hints(plain);
    expect(earlier[7] == 8 && view::view_hints(earlier).build_tab.space_for({2}), "the saving seat restores space");
    expect(!view::view_hints(earlier).build_tab.space_for({1}), "another seat starts on ground");
    earlier[earlier.size() - 9] = 2;
    expect(view::view_hints(earlier) == view::ViewHints{}, "an invalid tab rejects the damaged presentation hints");
    earlier.erase(earlier.end() - 13, earlier.end() - 8);
    earlier[7] = 7;
    plain.build_tab = {};
    expect(view::view_hints(earlier) == plain, "version 7 keeps the other hints and defaults to ground");
    earlier.resize(earlier.size() - 8); earlier[7] = 6;
    expect(view::view_hints(earlier) == plain, "a save from before the story GUI state keeps its other UI state");
    earlier.pop_back(); earlier[7] = 5;
    expect(view::view_hints(earlier) == plain, "a save from before the battle view keeps its other UI state");
    auto held = with_battle.battle;
    expect(view::take_saved_battle_view(held, 80, {2}) == battle.view && !held, "the restored battle takes its view once");
    expect(view::take_saved_battle_view(held, 80, {2}) == eawr::viewer::BattleSaveView{}, "showing the battle again starts normally");
    held = with_battle.battle;
    expect(view::take_saved_battle_view(held, 80, {1}) == eawr::viewer::BattleSaveView{} && !held, "another seat never takes the saver's screen");
    held = with_battle.battle;
    expect(view::take_saved_battle_view(held, 81, {2}) == eawr::viewer::BattleSaveView{} && !held, "a later battle never takes an older battle's screen");
    const auto dismissed = acknowledged;
    expect(!view::acknowledge_battle_summary(acknowledged, frame, 999) && acknowledged == dismissed,
        "stale callbacks cannot replace either acknowledgement");
    view::LiveBattleSummaryPublication publication;
    expect(!publication.reuse(frame, {1}, 1, {}, 0) && publication.reuse(frame, {1}, 1, {}, 0),
        "unchanged dual-slot summaries reuse their projection");
    expect(!publication.reuse(frame, {1}, 1, {80, 0}, 0), "closing victory invalidates cached projection to show the land defeat");
    expect(!publication.reuse(frame, {1}, 1, acknowledged, 0), "closing the land defeat invalidates cached summary to hide it");
    auto next = std::make_shared<eawr::platform::LiveAutoResolveOutcome>(*land);
    next->result.conflict = 90;
    frame.auto_resolve_outcome = next;
    expect(view::live_battle_dialog_view(frame, {1}, 1, acknowledged, names).conflict == 90,
        "a new automatic result is eligible without reopening the acknowledged returned result");
    expect(view::acknowledge_battle_summary(acknowledged, frame, 90)
        && view::live_battle_dialog_view(frame, {1}, 1, acknowledged, names).phase == view::BattleDialogPhase::hidden,
        "a third result drains without losing the other slot's acknowledgement");
    frame.result->conflict = 90; space->id = 90;
    acknowledged = {};
    expect(view::acknowledge_battle_summary(acknowledged, frame, 90)
        && acknowledged.returned == 90 && acknowledged.automatic == 90
        && view::live_battle_dialog_view(frame, {1}, 1, acknowledged, names).phase == view::BattleDialogPhase::hidden,
        "one result published in both slots is dismissed once");
}
// #8823: a seat that joined a fighting side reads the same end-of-battle scoreboard as that side's own players. A joiner
// onto a human side and a joiner who took over an AI side both get it; a bystander gets none; a native seat is unchanged.
void joiner_reads_side_summary() {
    auto context = std::make_shared<cp::ConflictRecord>();
    context->id = 80; context->planet = 2; context->invader = 1; context->defender = 2;
    context->seats = {cp::BattleSeat{{1}, 1}, cp::BattleSeat{{2}, 2}, cp::BattleSeat{{3}, 1}, cp::BattleSeat{{4}, 2}, cp::BattleSeat{{5}, 0}}; // 3 joined the invader, 4 took over the AI defender, 5 only watches
    eawr::platform::LiveGameFrame frame;
    frame.result_conflict = context;
    cp::BattleResult victory; victory.conflict = 80; victory.winner = 1; victory.tactical_frames = 90;
    frame.result = victory;
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Planet"); };
    names.side = [](auto) { return view::BattleDialogSide{}; };
    names.type = [](auto) { return view::CampaignResultType{}; };
    names.space_picture = [](const auto player, const bool won) { return std::to_string(player) + (won ? "w" : "l"); };
    const view::BattleSummaryAcknowledgements none;
    // seat, own faction (the joiner's own faction is outside the battle: 7 and 8)
    const auto native_invader = view::live_battle_dialog_view(frame, {1}, 1, none, names);
    const auto joined_invader = view::live_battle_dialog_view(frame, {3}, 7, none, names);
    expect(native_invader.phase == view::BattleDialogPhase::summary && native_invader.won && native_invader.local_invader,
        "joiner summary: the native invader sees its win");
    expect(joined_invader.phase == view::BattleDialogPhase::summary && joined_invader.involved && joined_invader.won
        && joined_invader.local_invader && joined_invader.conflict == native_invader.conflict
        && joined_invader.picture == native_invader.picture && joined_invader.picture == "1w"
        && joined_invader.results.elapsed_milliseconds == native_invader.results.elapsed_milliseconds,
        "joiner summary: a joiner on the winning human side reads the same scoreboard as that side's native seat");
    const auto native_defender = view::live_battle_dialog_view(frame, {2}, 2, none, names);
    const auto joined_defender = view::live_battle_dialog_view(frame, {4}, 8, none, names);
    expect(native_defender.phase == view::BattleDialogPhase::summary && !native_defender.won && !native_defender.local_invader,
        "joiner summary: the native defender sees its loss");
    expect(joined_defender.phase == view::BattleDialogPhase::summary && joined_defender.involved && !joined_defender.won
        && !joined_defender.local_invader && joined_defender.picture == native_defender.picture && joined_defender.picture == "2l",
        "joiner summary: a joiner who took over the losing AI side reads that side's scoreboard");
    expect(view::live_battle_dialog_view(frame, {5}, 9, none, names).phase == view::BattleDialogPhase::hidden,
        "joiner summary: a seat bound to no side (a bystander) still gets no scoreboard");
    expect(view::live_battle_dialog_view(frame, {6}, 9, none, names).phase == view::BattleDialogPhase::hidden,
        "joiner summary: a seat with no binding at all gets no scoreboard");
    // A seat of a fighting faction keeps its own perspective even when a stray binding names the other side.
    context->seats.push_back(cp::BattleSeat{{7}, 2});
    expect(view::result_perspective(*context, {7}, 1) == 1 && view::result_perspective(*context, {3}, 7) == 1
        && view::result_perspective(*context, {4}, 8) == 2 && view::result_perspective(*context, {5}, 9) == 9,
        "joiner summary: only a seat outside the fight takes the joined side's perspective");
    // Closing the summary acknowledges it once for the joiner as for anyone.
    view::BattleSummaryAcknowledgements closed;
    expect(view::acknowledge_battle_summary(closed, frame, 80)
        && view::live_battle_dialog_view(frame, {3}, 7, closed, names).phase == view::BattleDialogPhase::hidden,
        "joiner summary: acknowledging the summary closes it for the joiner");
}
void saved_auto_summary_roundtrip() {
    namespace platform = eawr::platform;
    using namespace std::chrono_literals;
    auto initial = gc::synthetic_galaxy({7, 2, 2, 1, 1, true});
    const auto planet = initial.planets.front().id;
    auto services = std::make_shared<platform::CampaignServiceConfiguration>();
    services->restore.script_requirement = cp::ScriptRequirement::none;
    services->configure = [planet](auto& game) {
        cp::AutoResolveOutcomeApplication outcome;
        outcome.planet = planet; outcome.planet_type = "Mod_Planet";
        outcome.invader = 1; outcome.defender = 2; outcome.result.conflict = 9000; outcome.result.winner = 2;
        outcome.record = {{"Mod_Ship", 1}, {"Mod_Station", 2}};
        cp::AutoResolveOutcomeServices apply;
        apply.control = [](auto&, const auto&) { return eawr::core::Result<void>::success(); };
        game.set_auto_resolve_outcome_services(std::move(apply));
        return game.stage_auto_resolve_outcome(outcome);
    };
    const auto directory = std::filesystem::temp_directory_path()
        / ("eawr-summary-hints-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    platform::LiveGameSession::Options options;
    options.pacing = platform::LiveGameSession::Pacing::driven; options.services = services;
    const auto utf8_directory = directory.u8string();
    options.saves.directory.assign(reinterpret_cast<const char*>(utf8_directory.data()), utf8_directory.size());
    auto live = checked(platform::LiveGameSession::start(initial, options));
    live->advance_to(2); expect(live->wait_for(2, 5s), "automatic summary reaches its save boundary");
    const auto source = live->frame().auto_resolve_outcome;
    if (!source) throw std::runtime_error("summary save fixture has no automatic outcome");
    view::ViewHints hints;
    hints.automatic_summary = checked(view::encode_auto_summary_hint(*source, "Mod_Planet"));
    // The hash comparison below includes the seat's production tab, battle camera and control groups.
    hints.build_tab = {{1}, true};
    auto& battle = hints.battle.emplace();
    battle.conflict = 77; battle.seat = {1};
    battle.view.camera = eawr::viewer::BattleSaveCamera{{1.0F, 2.0F, 3.0F}, 0.5F, 15.0F, 30.0F};
    battle.view.groups[1] = {4, 2};
    const auto save = [](auto& owner, const std::string& name, const view::ViewHints& ui) {
        const auto target = owner.completed_tick() + 1;
        platform::LiveSaveRequest request; request.seat = {1}; request.name = name;
        request.presentation_hints = view::view_hints(ui);
        const auto token = owner.request_save(std::move(request)); owner.advance_to(target);
        expect(owner.wait_for(target, 5s) && owner.wait_save(token, 5s), "summary hint save reaches disk");
        const auto result = owner.terminal_save_outcome(token);
        expect(result && result->phase == platform::LiveSavePhase::completed, "summary hint save is completed");
    };
    save(*live, "summary", hints);
    // Compare the same explicit player-load prologue with and without the
    // optional UI section; comparing with the pre-load snapshot skips WGS-43.
    const auto without_hints = [&] {
        std::ifstream file(directory / "summary.eawrsave", std::ios::binary);
        const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
        auto checkpoint = checked(eawr::checkpoint::parse_checkpoint(bytes));
        std::erase_if(checkpoint.sections, [](const auto& section) {
            return section.id == static_cast<std::uint16_t>(eawr::checkpoint::SectionId::presentation_hints);
        });
        return checked(eawr::checkpoint::write_checkpoint(checkpoint));
    }();
    {
        std::ofstream file(directory / "plain.eawrsave", std::ios::binary);
        file.write(reinterpret_cast<const char*>(without_hints.data()), static_cast<std::streamsize>(without_hints.size()));
    }
    const auto reference = checked(live->prepare_load("plain"));
    auto prepared = checked(live->prepare_load("summary"));
    expect(prepared->state_sha256() == reference->state_sha256(),
        "presentation snapshot does not alter the player-loaded galaxy or session");
    const auto loaded = view::view_hints(prepared->presentation_hints());
    expect(loaded == hints, "unacknowledged summary payload survives the existing checkpoint hint section");
    auto fallback = checked(view::decode_auto_summary_hint(loaded.automatic_summary));
    expect(fallback->result == source->result && fallback->planet == source->planet
        && fallback->record.size() == 2 && fallback->record.front().original_type == "Mod_Ship",
        "summary snapshot retains its result, planet and authored casualty names");
    auto restored = checked(platform::LiveGameSession::start(std::move(prepared), options));
    expect(!restored->frame().auto_resolve_outcome, "runtime history ring stays absent after checkpoint restore");
    auto frame = view::frame_with_auto_summary(restored->frame(), fallback);
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Mod_Planet"); };
    names.side = [](auto) { return view::BattleDialogSide{}; };
    names.type = [](auto) { return view::CampaignResultType{}; };
    view::BattleSummaryAcknowledgements acknowledged;
    const auto dialog = view::live_battle_dialog_view(frame, {1}, 1, acknowledged, names);
    expect(dialog.phase == view::BattleDialogPhase::summary && dialog.conflict == source->result.conflict,
        "first restored presentation shows the same unacknowledged summary with Continue");
    expect(loaded.build_tab.space_for({1}), "a campaign save restores the space tab");
    auto ground = loaded;
    ground.build_tab.space = false;
    save(*restored, "resaved", ground);
    const auto again = checked(restored->prepare_load("resaved"));
    expect(view::view_hints(again->presentation_hints()) == ground, "a second save restores ground and retains the summary");
    expect(view::acknowledge_battle_summary(acknowledged, frame, dialog.conflict), "restored summary Continue is admitted");
    for (unsigned sample = 0; sample < 4; ++sample)
        expect(view::live_battle_dialog_view(frame, {1}, 1, acknowledged, names).phase == view::BattleDialogPhase::hidden,
            "acknowledged restored summary stays drained");
    auto newer = std::make_shared<platform::LiveAutoResolveOutcome>(*fallback); newer->result.conflict = 9001;
    frame.auto_resolve_outcome = newer;
    expect(view::frame_with_auto_summary(frame, fallback).auto_resolve_outcome == newer,
        "a current live automatic result takes precedence over the saved snapshot");
    auto invalid = hints.automatic_summary; invalid.pop_back();
    expect(!view::decode_auto_summary_hint(invalid), "truncated summary payload is rejected by the existing outcome codec");
    auto truncated = view::view_hints(hints); truncated.pop_back();
    expect(view::view_hints(truncated) == view::ViewHints{}, "truncated summary hint footer restores no partial UI state");
    live->stop(); restored->stop(); std::filesystem::remove_all(directory);
}
void live_retained_results_drain() {
    namespace platform = eawr::platform;
    namespace tactical = eawr::sim::tactical;
    using Fixed = eawr::sim::math::Fixed;
    using namespace std::chrono_literals;
    auto initial = gc::synthetic_galaxy({7, 2, 2, 1, 1, true});
    const auto planet = initial.planets.front().id;
    initial.planets.front().owner = 2; // Fixture starts at the losing land return.
    for (auto& fleet : initial.fleets) fleet.orbit = planet;
    cp::ConflictRecord space; space.id = 2000; space.planet = planet; space.invader = 1; space.defender = 2;
    space.tactical.content_identity = initial.content_identity;
    space.tactical.first_free_entity_id = space.id + 1;
    space.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    space.seats = {{{1}, 1}, {{2}, 2}};
    tactical::TacticalContent content;
    for (const auto& fleet : initial.fleets) for (const auto& member : fleet.members) {
        space.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        tactical::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = fleet.owner;
        space.tactical.units.push_back(unit);
        if (std::find(content.victory.relevant_types.begin(), content.victory.relevant_types.end(), member.type)
            == content.victory.relevant_types.end()) {
            tactical::DurabilityProfile hull; hull.type_id = member.type; hull.max_hull = Fixed::from_raw(100 * Fixed::scale);
            content.durability.profiles.push_back(hull);
            content.victory.relevant_types.push_back(member.type);
        }
    }
    content.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    content.victory.contenders = {1, 2}; content.victory.controlled_players = {1, 2};
    content.victory.humans = {1}; content.victory.countdown_frames = 2;
    auto services = std::make_shared<platform::CampaignServiceConfiguration>();
    services->configure = [planet](auto& game) {
        cp::AutoResolveOutcomeApplication land;
        land.planet = planet; land.planet_type = "FixturePlanet"; land.land = true;
        land.invader = 2; land.defender = 1; land.result.conflict = 1000; land.result.winner = 2;
        cp::AutoResolveOutcomeServices outcomes;
        outcomes.control = [](auto&, const auto&) { return eawr::core::Result<void>::success(); };
        game.set_auto_resolve_outcome_services(std::move(outcomes));
        return game.stage_auto_resolve_outcome(land);
    };
    platform::LiveGameSession::Options options;
    options.pacing = platform::LiveGameSession::Pacing::driven; options.services = services;
    options.entries.push_back({5, space, content, cp::ScriptRequirement::none});
    auto live = checked(platform::LiveGameSession::start(initial, options));
    live->advance_to(2);
    expect(live->wait_for(2, 5s), "live land outcome application completes");
    auto frame = live->frame();
    expect(frame.auto_resolve_outcome && frame.auto_resolve_outcome->land
        && frame.auto_resolve_outcome->result.winner == 2 && !frame.pending_conflict,
        "host publishes one completed land defeat with no pending conflict");
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Lost planet"); };
    names.side = [](auto) { return view::BattleDialogSide{}; };
    names.type = [](auto) { return view::CampaignResultType{}; };
    view::BattleSummaryAcknowledgements acknowledged;
    auto dialog = view::live_battle_dialog_view(frame, {1}, 1, acknowledged, names);
    expect(dialog.conflict == 1000 && !dialog.won && view::acknowledge_battle_summary(acknowledged, frame, dialog.conflict),
        "land defeat is shown and dismissed through the production projection and acknowledgement");
    live->advance_to(6);
    expect(live->wait_for(6, 5s), "retaking fleet enters its space child");
    auto feed = live->battle_feed(space.id, {1});
    if (!feed) throw std::runtime_error("retaking fleet has no child feed");
    const auto defender = space.forces.back().id;
    feed->command_source([defender](std::uint64_t tick) {
        if (tick != 1) return std::vector<tactical::PlayerCommand>{};
        return std::vector<tactical::PlayerCommand>{{{tick, 1, 1}, {defender}, tactical::DamagePayload{Fixed::from_raw(1000 * Fixed::scale)}}};
    });
    feed->set_paused(false); live->battle_ready(space.id);
    live->advance_to(14);
    expect(live->wait_for(14, 5s), "won space battle returns to the galaxy");
    frame = live->frame();
    expect(frame.result && frame.result->conflict == space.id && frame.result->winner == 1
        && frame.auto_resolve_outcome && frame.auto_resolve_outcome->result.conflict == 1000
        && !frame.pending_conflict && !frame.conflict, "live host retains both results while its conflict queue is empty");
    dialog = view::live_battle_dialog_view(frame, {1}, 1, acknowledged, names);
    expect(dialog.conflict == space.id && dialog.won && view::acknowledge_battle_summary(acknowledged, frame, dialog.conflict),
        "returned space victory is shown and dismissed once");
    for (unsigned sample = 0; sample < 4; ++sample)
        expect(view::live_battle_dialog_view(frame, {1}, 1, acknowledged, names).phase == view::BattleDialogPhase::hidden,
            "live host retained land defeat cannot requeue after victory acknowledgement");
    live->stop(); feed->stop();
    expect(!live->failure() && live->rejected_orders().empty(), "live result drain has no simulation failures or refused orders");
}
void campaign_seats() {
    view::GalaxySnapshotStub authored;
    authored.players = {{1, "Rebel"}, {2, "Empire"}, {3, "Underworld"}};
    authored.seats = {{7, 1, true, true}, {2, 1, true, true}};
    auto single = authored;
    const auto observer = view::configure_campaign_seats(single, 0, false);
    expect(observer && observer->id == 2 && observer->player == 1,
        "ordinary campaign picks the lowest active observer seat independently of player identity");
    expect(single.seats.size() == 3
        && std::count_if(single.seats.begin(), single.seats.end(), [](const auto& seat) { return seat.human; }) == 1,
        "single-player has one human and one seat per faction, with no same-faction AI");
    for (const auto player : {2U, 3U}) expect(std::count_if(single.seats.begin(), single.seats.end(),
        [player](const auto& seat) { return seat.player == player && seat.active && !seat.human; }) == 1,
        "every other faction receives exactly one active AI seat");
    cp::ArbitrationInputs inputs; inputs.queue_tactical = true;
    inputs.local_involved = inputs.invader_human = true;
    inputs.multiplayer = std::count_if(single.seats.begin(), single.seats.end(),
        [](const auto& seat) { return seat.active && seat.human; }) > 1;
    const auto admission = cp::arbitrate_conflict(inputs);
    expect(admission && admission.value().route == cp::ConflictRoute::pending_tactical,
        "ordinary human-versus-AI campaign reaches Fight rather than multiplayer instant auto-resolve");
    auto selected = authored;
    const auto second = view::configure_campaign_seats(selected, 7, false);
    expect(second && second->id == 7 && selected.seats.front().id == 7,
        "explicit local seat selects the only human without changing its player");
    auto coop = authored;
    const auto preview = view::configure_campaign_seats(coop, 7, true);
    expect(preview && std::count_if(coop.seats.begin(), coop.seats.end(),
        [](const auto& seat) { return seat.active && seat.human; }) == 2,
        "explicit co-op preview preserves both human seats");
    inputs.multiplayer = true;
    expect(cp::arbitrate_conflict(inputs).value().route == cp::ConflictRoute::instant_auto,
        "preview keeps the authoritative multiplayer-versus-AI arbitration policy");
    expect(!view::configure_campaign_seats(authored, 99, false), "missing observer never silently selects another seat");
}
void bounty_mapping() {
    gc::GalacticSetup setup;
    setup.players = {{1, 1, 0}, {2, 2, 0}};
    setup.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}};
    setup.planets = {{1, {}, 1}, {2, {}, 2}};
    setup.observer = gc::ObserverSetup{};
    setup.observer->human_observers = {1}; setup.observer->solo_reference_human = 1;
    setup.observer->players = {{1, false, false}, {2, false, true}};
    for (const auto& planet : setup.planets) {
        gc::ObserverPlanet row;
        row.planet = planet.id;
        row.allegiance = row.target_owner = row.current_owner = row.current_controller = planet.owner;
        setup.observer->planets.push_back(row);
    }
    for (const auto& player : setup.players) for (const auto& planet : setup.planets)
        setup.observer->records.push_back({player.player_id, planet.id});
    auto session = checked(gc::GalacticSession::create(std::move(setup)));
    eawr::platform::LiveGameFrame frame; frame.latest = session.snapshot();
    const auto text = [](std::string_view key) {
        expect(key == "TEXT_SUMMARY_BOUNTY_COLLECTED", "bounty uses the authored summary text key");
        return std::string("Salvage collected: $ %d");
    };
    auto context = std::make_shared<cp::ConflictRecord>();
    context->id = 70; context->planet = 2; context->invader = 1; context->defender = 2;
    frame.result_conflict = context;
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Planet"); };
    names.side = [](auto) { return view::BattleDialogSide{}; };
    names.type = [](auto) { return view::CampaignResultType{}; };
    names.bounty = view::live_campaign_bounty_namer(frame, text);
    const auto summary = [&](gc::PlayerId local) {
        const auto dialog = view::live_battle_dialog_view(frame, {1}, local, {}, names);
        expect(dialog.phase == view::BattleDialogPhase::summary, "bounty contract exercises the published summary");
        return dialog;
    };
    cp::BattleResult result; result.conflict = 70;
    frame.result = result;
    expect(!view::live_campaign_bounty(frame, 70, 2, text), "unknown tally stays absent even for corruption faction");
    expect(!summary(2).bounty, "summary preserves an absent published tally");
    const auto whole = [](std::int64_t credits) { return eawr::sim::math::Fixed::from_raw(credits * eawr::sim::math::Fixed::scale); };
    frame.result->bounties = {{1, whole(42)}};
    const auto saved = *frame.result;
    auto bounty = view::live_campaign_bounty(frame, 70, 1, text);
    expect(bounty && bounty->positive && !bounty->benefits_from_corruption
        && bounty->caption == "Salvage collected: $ 42" && *frame.result == saved,
        "returned tally maps to localized whole credits without changing the result");
    expect(summary(1).bounty == bounty && *frame.result == saved,
        "production namer binds the returned tally into the native summary without changing the result");
    expect(!view::live_campaign_bounty(frame, 71, 1, text), "another conflict cannot reuse the tally");
    expect(!view::live_campaign_bounty(frame, 70, 2, text) && !summary(2).bounty, "a player without a row never sees another player's tally");
    // #4476: two humans of one match read the same result; each summary shows its own player's salvage.
    frame.result->bounties = {{1, whole(42)}, {2, whole(7)}};
    const auto shared = *frame.result;
    expect(summary(1).bounty && summary(1).bounty->caption == "Salvage collected: $ 42"
        && summary(2).bounty && summary(2).bounty->caption == "Salvage collected: $ 7" && *frame.result == shared,
        "each player's summary carries that player's own tally");
    frame.result->bounties = {{1, {}}, {2, {}}};
    expect(!view::campaign_bounty_visible(view::live_campaign_bounty(frame, 70, 1, text)),
        "ordinary zero bounty remains hidden");
    expect(summary(1).bounty && !view::campaign_bounty_visible(summary(1).bounty),
        "summary retains the ordinary zero tally and hides its caption");
    bounty = view::live_campaign_bounty(frame, 70, 2, text);
    expect(bounty && !bounty->positive && bounty->benefits_from_corruption
        && bounty->caption == "Salvage collected: $ 0" && view::campaign_bounty_visible(bounty),
        "published observer faction permits a zero tally");
    expect(summary(2).bounty == bounty && view::campaign_bounty_visible(summary(2).bounty),
        "summary shows a known zero tally for the published corruption-benefiting observer");
    auto outcome = std::make_shared<eawr::platform::LiveAutoResolveOutcome>();
    outcome->result = *frame.result;
    outcome->planet = 2; outcome->invader = 1; outcome->defender = 2;
    frame.result.reset(); frame.auto_resolve_outcome = outcome;
    expect(view::live_campaign_bounty(frame, 70, 2, text) == bounty,
        "auto-resolve reads only its own published tally through the same mapping");
    expect(summary(2).auto_resolved && summary(2).bounty == bounty,
        "production namer binds a published auto-resolve tally into the native summary");
    outcome->result.bounties.clear();
    expect(!view::live_campaign_bounty(frame, 70, 2, text), "auto-resolve cannot invent an absent tally");
    expect(!summary(2).bounty, "auto-resolve summary preserves an absent published tally");
}
void publication() {
    auto session = checked(gc::GalacticSession::create(gc::synthetic_galaxy()));
    eawr::platform::LiveGameFrame frame; frame.latest = session.snapshot();
    auto pending = std::make_shared<cp::PendingConflictView>();
    pending->conflict.id = 70; pending->conflict.planet = 2;
    pending->conflict.defender = 2; pending->conflict.invader = 1;
    pending->conflict.forces = {{30, 1000, 1, 10}, {31, 1001, 2, 11}};
    pending->arbitration.route = cp::ConflictRoute::pending_tactical;
    frame.pending_conflict = pending;
    // #5508: the radar blip flash follows the pending alert's audience (involved local player, or multiplayer).
    expect(view::pending_battle_radar_planet(frame, 1) == 2 && view::pending_battle_radar_planet(frame, 2) == 2,
        "pending battle flashes its planet's radar blip for an involved local player");
    expect(view::pending_battle_radar_planet(frame, 3) == 0, "a solo uninvolved player gets no radar flash");
    frame.pending_conflict.reset();
    expect(view::pending_battle_radar_planet(frame, 1) == 0, "no pending battle, no radar flash");
    frame.pending_conflict = pending;
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Kamino"); };
    names.side = [](auto owner) { view::BattleDialogSide side; side.name = std::to_string(owner); return side; };
    names.force = [](auto type) { return std::to_string(type); };
    names.original_type = [](auto type) { return type == 1000 ? std::string("hero") : std::string("ship"); };
    names.tactical_type = [](auto) { return std::string("ship"); };
    names.space_picture = [](auto owner, bool won) { return std::to_string(owner) + (won ? "win" : "loss"); };
    names.type = [](std::string_view name) {
        return view::CampaignResultType{std::string(name), name != "unscored", name == "hero", 2};
    };
    auto dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(dialog.phase == view::BattleDialogPhase::choice && !dialog.choice_ready && !dialog.auto_allowed,
        "announcement is visible without enabling input");
    pending->choice_ready = true;
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(dialog.choice_ready && dialog.auto_allowed && !dialog.tactical_available && !dialog.retreat_allowed
        && dialog.planet == "Kamino" && dialog.sides[0].combatants == std::vector<std::string>{"1001"}
        && dialog.sides[1].combatants == std::vector<std::string>{"1000"},
        "ready publication exposes only supported choice and defender/invader forces");
    {
        const cp::ForecastDisplay skin;
        const auto wide = view::forecast_label_scale(134, 20, 220, 22);
        expect(wide > 0 && wide * 220 <= 134.001F && wide * 22 <= 20 &&
            view::forecast_label_scale(180, 20, 128, 18) == 1,
            "a wide mod font fits the centre losses row without truncating normal labels");
        auto custom = skin;
        expect(custom.assign("ForecastMenu", "verdict_face", "mod_title") &&
            custom.assign("ForecastMenu", "count_face", "mod_icon") && custom.face == skin.face &&
            custom.verdict_face == "mod_title" && custom.count_face == "mod_icon",
            "title and map multipliers can override their own component without changing the labels");
        for (const auto count : {1U, 4U, 5U, 12U, 13U, 27U}) {
            const auto grid = view::forecast_grid(count, skin);
            expect(grid.rows == std::min(3U, (count + 3) / 4) && grid.shown + grid.omitted == count
                && grid.shown == (count > 12 ? 11U : count), "four columns reserve the last cell for additional types");
            for (const auto height : {720, 1080, 1440, 2160}) for (const float aspect : {16.0F / 9, 21.0F / 9, 32.0F / 9})
                for (const float ui : {.5F, .75F, 1.0F, 1.25F, 1.5F, 2.0F}) {
                    const auto room = height * std::min(.9F, .6F / ui);
                    const auto card = static_cast<float>(skin.min_height + (grid.rows - 1) * skin.row_step);
                    const auto scale = view::forecast_scale(skin, height * aspect, static_cast<float>(height), room, card);
                    expect(card * scale <= room && skin.width * scale <= height * aspect, "card fits either anchor");
                }
        }
        for (int bucket = 0; bucket < 32; ++bucket) for (int n = 0; n <= 1000; ++n) for (int half : {10, 20}) {
            const auto share = n / 1000.0;
            const auto range = view::forecast_interval(share, bucket, 474, half);
            expect(range.solid >= 0 && range.end <= 474 && range.solid <= share * 474 && range.end >= share * 474
                && std::abs(range.solid + range.end - share * 948) > 0.000001,
                "a clipped or rounded interval contains the actual share away from its centre");
        }
        std::string missing = "absent";
        int notes{};
        view::resolve_forecast_piece(missing, skin.body, [&](const auto& source) {
            return source == skin.body ? std::string{"mounted"} : std::string{};
        }, [&](const auto&) { ++notes; });
        expect(missing == "mounted" && notes == 1, "an absent override logs once at mount and uses the inherited body");
        view::ForecastHover hover;
        hover.advance(true, 249, skin);
        expect(!hover.open && hover.opacity == 0, "button hover delay leaves the original prompt alone");
        hover.advance(true, 1, skin);
        expect(hover.open && hover.opacity > 0, "hover starts the fade");
        hover.advance(true, 100, skin);
        auto paused = hover;
        paused.advance(true, 1, skin, true);
        expect(!paused.open && !paused.hovered && paused.opacity == 0, "Escape immediately hides even a hovered forecast");
        paused.advance(true, 1, skin);
        expect(!paused.open && !paused.opacity, "closing Escape restarts the hover delay");
        hover.advance(false, 349, skin);
        expect(hover.opacity == 1, "short departure keeps the card");
        hover.advance(false, 1, skin);
        hover.advance(false, 90, skin);
        expect(!hover.open && hover.opacity == 0, "close on leaving the button without a travel corridor");
        const auto original = dialog;
        view::LivePendingBattlePublication publication;
        cp::ForecastTicket next;
        pending->forecast = [&next] { return next; };
        const auto project = [&] { return view::live_battle_dialog_view(frame, {1}, 1, {}, names); };
        expect(!publication.reuse(frame, {1}, 1, 0) && publication.forecast_status() == "waiting", "project the waiting prompt");
        const auto waiting = project();
        expect(waiting.forecast_waiting && !waiting.auto_allowed && waiting.fight_allowed == original.fight_allowed,
            "only auto-resolve waits for the forecast");
        expect(publication.reuse(frame, {1}, 1, 0), "unchanged waiting frame is cached");
        auto result = std::make_shared<cp::AutoResolveForecast>();
        result->status = cp::AutoResolveForecast::Status::ready;
        next = result;
        expect(!publication.reuse(frame, {1}, 1, 0) && publication.forecast_status() == "ready", "finishing without a tick wakes the prompt");
        const auto drawn = project();
        next = std::make_shared<cp::AutoResolveForecast>(*result);
        auto observed = drawn;
        auto hidden_foe = std::make_shared<cp::AutoResolveForecast>(*result);
        hidden_foe->enemy.units = {{123, 61, true}};
        hidden_foe->enemy.losses = cp::forecast_losses[2];
        hidden_foe->comment = cp::forecast_reversal;
        observed.forecast = hidden_foe;
        const auto empty = view::forecast_disclosure(observed, skin);
        expect(empty.hidden && !empty.cells && !empty.population, "no count knowledge invents no cells");
        auto station_only = observed;
        station_only.opposition.push_back({"base", 1, false, false, true});
        const auto no_count = view::forecast_disclosure(station_only, skin);
        station_only.opposition.push_back({"unknown", 2, false, true});
        const auto base_and_unknown = view::forecast_disclosure(station_only, skin);
        expect(no_count.hidden && !no_count.partial && base_and_unknown.hidden && !base_and_unknown.partial,
            "a known station alone cannot narrow the unknown fleet interval");
        station_only.opposition.pop_back();
        station_only.incomplete_intel = false;
        expect(!view::forecast_disclosure(station_only, skin).hidden, "a known undefended base remains fully known");
        observed.opposition.push_back({"unknown", 2, false, true});
        observed.opposing_population = 7;
        auto alternate = observed;
        alternate.forecast = result;
        const auto hidden_card = view::forecast_disclosure(observed, skin);
        expect(hidden_card == view::forecast_disclosure(alternate, skin) && hidden_card.hidden && !hidden_card.partial
            && hidden_card.comment.key.empty() && hidden_card.losses.key.empty() && hidden_card.population == 7,
            "different hidden rosters with the same observation disclose identical cells, losses and comment");
        observed.opposition.push_back({"disclosed", 1, true, false});
        expect(view::forecast_disclosure(observed, skin).partial, "a mixture keeps the partial interval and unknown losses");
        observed.incomplete_intel = false;
        observed.opposition.erase(observed.opposition.begin());
        const auto known = view::forecast_disclosure(observed, skin);
        expect(!known.hidden && known.comment == cp::forecast_reversal && known.losses == cp::forecast_losses[2],
            "only complete observation gives the solver loss band and comment");
        auto changed = observed;
        changed.forecast = next;
        cp::ForecastTicket prior = observed.forecast;
        view::refresh_drawn_forecast(prior, observed, changed);
        expect(prior == observed.forecast, "a replacement ticket must first be drawn in the same conflict");
        ++changed.conflict;
        view::refresh_drawn_forecast(prior, observed, changed);
        expect(!prior, "a new conflict forgets the previously drawn ticket");
        expect(view::forecast_unit_count(std::vector<cp::ForecastUnit>{{100, 3}, {900, 1, false, true}}) == 3 &&
            view::forecast_unit_count(std::vector<view::ForecastCell>{{"ship", 3}, {"base", 1, false, false, true}}) == 3,
            "station cells do not inflate either fleet heading");
        cp::ForecastTicket displayed;
        const auto early = view::drawn_battle_order(frame, {1}, drawn.conflict, false, &drawn, &displayed);
        expect(early && early->forecast == next, "before the first draw one click submits the newest ready ticket");
        displayed = result;
        const auto order = view::drawn_battle_order(frame, {1}, drawn.conflict, false, &drawn, &displayed);
        expect(drawn.auto_allowed && order && order->forecast == result && order->forecast != next,
            "the click carries exactly the published object drawn before a replacement");
        for (const auto status : {cp::AutoResolveForecast::Status::original, cp::AutoResolveForecast::Status::forced,
            cp::AutoResolveForecast::Status::story, cp::AutoResolveForecast::Status::land,
            cp::AutoResolveForecast::Status::fallback, cp::AutoResolveForecast::Status::unavailable}) {
            auto hidden = std::make_shared<cp::AutoResolveForecast>();
            hidden->status = status;
            next = hidden;
            expect(project() == original, "a hidden forecast leaves the authored prompt unchanged");
        }
        pending->forecast = {};
    }
    pending->arbitration.forced_tactical = true;
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(!dialog.auto_allowed && !dialog.refusal.empty(), "forced tactical conflict keeps its explicit unavailable-provider refusal");
    pending->arbitration.forced_tactical = false;
    frame.tactical_refusal_code = "fixture.space.capability";
    frame.tactical_refusal = "reachable ship has an unsupported rocket curve";
    pending->arbitration.forced_tactical = true;
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    const auto diagnostic_report = view::battle_tactical_report_json(dialog,
        [](std::string_view value) { return '"' + std::string(value) + '"'; });
    expect(dialog.refusal == frame.tactical_refusal
        && diagnostic_report.find("\"code\":\"fixture.space.capability\"") != std::string::npos
        && diagnostic_report.find("\"reason\":\"reachable ship has an unsupported rocket curve\"") != std::string::npos,
        "a refused forced conflict reports its actual provider code and reason");
    const auto observer = view::live_battle_dialog_view(frame, {3}, 3, {}, names);
    expect(observer.tactical_refusal.empty() && observer.tactical_refusal_code.empty(),
        "an uninvolved observer receives no local capability diagnostic");
    auto active_refusal = frame;
    active_refusal.pending_conflict.reset();
    active_refusal.conflict = std::make_shared<const cp::ConflictRecord>(pending->conflict);
    expect(view::live_battle_dialog_view(active_refusal, {1}, 1, {}, names).tactical_refusal_code
        == frame.tactical_refusal_code,
        "child presentation preparation refusal remains reportable after pending choice closes");
    // #8822 row 9: a seat of a third faction that joined a side is in the fight through its battle player.
    {
        auto joined = std::make_shared<cp::ConflictRecord>(pending->conflict);
        joined->seats = {{{1}, 1}, {{2}, 2}, {{3}, 2}};
        active_refusal.conflict = joined;
        const auto joiner = view::live_battle_dialog_view(active_refusal, {3}, 3, {}, names);
        expect(joiner.tactical_refusal_code == frame.tactical_refusal_code && joiner.tactical_refusal == frame.tactical_refusal,
            "a seat that joined a side receives the refusal of the battle it fights in");
        joined->seats = {{{1}, 1}, {{2}, 2}, {{3}, 0}};
        const auto bystander = view::live_battle_dialog_view(active_refusal, {3}, 3, {}, names);
        expect(bystander.tactical_refusal.empty() && bystander.tactical_refusal_code.empty(),
            "a seat with no battle player (an open join or an observer) still receives no refusal");
    }
    pending->arbitration.forced_tactical = false;
    frame.battle_choice_responses = {{70, 3, {1}, "unavailable"}, {70, 4, {2}, "other seat"}};
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(dialog.response_revision == 3 && dialog.refusal == "unavailable" && dialog.choice_ready && dialog.auto_allowed,
        "the local authoritative refusal keeps a ready choice and carries its response revision");
    eawr::platform::LiveAutoResolveProgress progress; progress.conflict = 70;
    progress.elapsed_seconds = 2;
    progress.display_seconds = 10;
    progress.combatants = {{{2, "original", "ship"}, {1, "hero", "hero"}}};
    progress.initiated = progress.withdraw_admitted = true;
    frame.auto_resolve_progress = std::make_shared<const eawr::platform::LiveAutoResolveProgress>(progress);
    auto blank = std::make_shared<eawr::platform::LiveAutoResolveProgress>();
    blank->conflict = progress.conflict; blank->elapsed_seconds = progress.elapsed_seconds; blank->display_seconds = progress.display_seconds;
    frame.auto_resolve_observer_progress = blank;
    expect(eawr::platform::auto_resolve_progress_for_observer(frame, {1}) == frame.auto_resolve_progress
        && eawr::platform::auto_resolve_progress_for_observer(frame, {3}) == blank
        && eawr::platform::auto_resolve_progress_for_observer(frame, {99}) == blank
        && !blank->roster && blank->combatants[0].current_type.empty() && !blank->withdraw_admitted,
        "platform observer boundary shares participant facts and returns clock-only publication for other or missing seats");
    expect(eawr::platform::auto_resolve_withdraw_order(frame, {1}, 70).has_value()
        && !eawr::platform::auto_resolve_withdraw_order(frame, {3}, 70)
        && !eawr::platform::auto_resolve_withdraw_order(frame, {1}, 71),
        "withdraw publication admits exact participant and conflict; uninvolved and stale callbacks fail");
    progress.withdraw_admitted = false;
    frame.auto_resolve_progress = std::make_shared<const eawr::platform::LiveAutoResolveProgress>(progress);
    expect(!eawr::platform::auto_resolve_withdraw_order(frame, {1}, 70), "recorded first withdrawal refuses another command");
    progress.withdraw_admitted = true;
    cp::PendingBattleAlertInputs alert;
    alert.local = 1; alert.active_mode = alert.queue_tactical = alert.multiplayer = alert.authorized_issuer = true;
    alert.timeout_ms = 15000; alert.elapsed_wall_ms = 15000;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, alert, true);
    expect(!eawr::platform::pending_battle_timeout_order(frame, {1}), "deadline equality cannot inject a command");
    alert.elapsed_wall_ms = 15001;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, alert, true);
    const auto timeout = eawr::platform::pending_battle_timeout_order(frame, {1});
    expect(timeout && std::get<gc::BattleChoice>(timeout->payload).tactical
        && !eawr::platform::pending_battle_timeout_order(frame, {2}),
        "timeout injects Begin preference for only the owner-admitted local seat");
    alert.untimed = true; alert.elapsed_wall_ms = 10 * 60 * 1000;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, alert, true);
    expect(pending->alert->untimed && !pending->alert->timeout_due && !eawr::platform::pending_battle_timeout_order(frame, {1}),
        "co-op owner deviation: an untimed prompt never reports a due timeout, however long it waits");
    alert.untimed = false; alert.elapsed_wall_ms = 15001;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, alert, true);
    frame.auto_resolve_progress.reset();
    alert.tutorial_forced = true;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, alert, true);
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names, true);
    expect(dialog.single_button && !dialog.retreat_allowed,
        "owner-published Begin-only selection uses the pending shell without retreat");
    alert.tutorial_forced = false;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, alert, true, true);
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names, true);
    expect(!dialog.single_button && dialog.waiting_for_opponent,
        "waiting-for-opponent stays in the ordinary two-button alert");
    view::LivePendingBattlePublication pending_publication;
    expect(!pending_publication.reuse(frame, {1}, 1, 0), "first pending publication needs projection");
    for (unsigned count = 0; count < 1000; ++count)
        expect(pending_publication.reuse(frame, {1}, 1, 0), "unchanged pending publication reuses its projection");
    ++frame.session_tick;
    expect(!pending_publication.reuse(frame, {1}, 1, 0), "new logical publication refreshes pending projection");
    ++frame.battle_choice_responses.front().revision;
    expect(!pending_publication.reuse(frame, {1}, 1, 0), "local refusal revision refreshes pending projection");
    frame.auto_resolve_progress = std::make_shared<const eawr::platform::LiveAutoResolveProgress>(progress);
    pending->alert.reset();
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(dialog.phase == view::BattleDialogPhase::progress && !dialog.auto_allowed && !dialog.fight_allowed
        && dialog.elapsed_seconds == 2 && dialog.display_seconds == 10
        && dialog.sides[0].combatants == std::vector<std::string>{"ship"},
        "resolver publication supplies progress without driving its time");
    auto full_progress = std::make_shared<eawr::platform::LiveAutoResolveProgress>(*frame.auto_resolve_progress);
    full_progress->roster.emplace(std::array<eawr::platform::LiveAutoResolveProgress::SideRoster, 2>{});
    frame.auto_resolve_progress = full_progress;
    auto& roster = *full_progress->roster;
    roster[0].owner = 1; roster[1].owner = 2; // reverse source order
    roster[1].current = eawr::platform::LiveAutoResolveProgress::Combatant{2, "history", "current"};
    roster[1].escort = eawr::platform::LiveAutoResolveProgress::Combatant{2, "history", "escort"};
    roster[1].queue = {{2, "history", "one"}, {2, "history", ""}, {2, "history", "two"},
        {2, "history", "two"}, {2, "history", "four"}};
    roster[0].queue = {{1, "history", "attacker"}};
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(dialog.roster_complete && dialog.retreat_allowed
        && dialog.sides[0].combatants == std::vector<std::string>{"current", "escort", "one", "two", "two", "four"}
        && dialog.sides[1].combatants == std::vector<std::string>{"attacker"},
        "WAR-114/115/121 maps owners then current/escort/full queue, skips absent types and preserves duplicates");
    unsigned observer_names{};
    auto observed_names = names;
    observed_names.planet = [&](auto) { ++observer_names; return std::string{}; };
    observed_names.side = [&](auto) { ++observer_names; return view::BattleDialogSide{}; };
    observed_names.type = [&](auto) { ++observer_names; return view::CampaignResultType{}; };
    const auto solo_observer = view::live_battle_dialog_view(frame, {3}, 3, {}, observed_names);
    expect(solo_observer.phase == view::BattleDialogPhase::hidden && observer_names == 0,
        "WAR-02/WGM-173 a solo conflict the local seat is not part of opens no progress dialog");
    full_progress->withdraw_admitted = false;
    expect(!view::live_battle_dialog_view(frame, {1}, 1, {}, names).retreat_allowed,
        "first recorded withdrawal disables subsequent local admission");
    const auto solo_snapshot = frame.latest;
    auto multiplayer_setup = gc::synthetic_galaxy(); multiplayer_setup.victory.emplace();
    multiplayer_setup.victory->context.multiplayer = true;
    for (const auto& player : multiplayer_setup.players)
        multiplayer_setup.victory->context.players.push_back({player.player_id, {}});
    for (const auto& planet : multiplayer_setup.planets)
        multiplayer_setup.victory->context.planets.push_back({planet.id, 1000, planet.owner, planet.owner, planet.owner});
    auto multiplayer_session = checked(gc::GalacticSession::create(multiplayer_setup));
    frame.latest = multiplayer_session.snapshot();
    expect(view::live_battle_dialog_view(frame, {1}, 1, {}, names).phase == view::BattleDialogPhase::hidden,
        "WGM-178 pinned multiplayer space initializer bypasses both progress resources without a seat-count guess");
    pending->conflict.layer = cp::BattleLayer::land;
    expect(view::live_battle_dialog_view(frame, {1}, 1, {}, names).phase == view::BattleDialogPhase::progress,
        "space multiplayer bypass does not invent a universal land-dialog bypass");
    const auto progress_observer = view::live_battle_dialog_view(frame, {3}, 3, {}, observed_names);
    expect(progress_observer.phase == view::BattleDialogPhase::progress && !progress_observer.involved
        && progress_observer.planet.empty() && !progress_observer.retreat_allowed
        && progress_observer.sides[0].combatants.empty() && progress_observer.sides[1].combatants.empty()
        && observer_names == 0 && progress_observer.elapsed_seconds == 2 && progress_observer.display_seconds == 10,
        "WAR-66/67 multiplayer observer progress retains identical clocks without name lookup, body/list or withdraw permission");
    // Owner deviation 2026-10-30: the multiplayer prompt counts down only when it has a deadline (humans against each
    // other); a co-op prompt shows no countdown.
    const auto saved_alert = pending->alert;
    const auto saved_progress = frame.auto_resolve_progress;
    pending->conflict.layer = cp::BattleLayer::space; frame.auto_resolve_progress.reset();
    cp::PendingBattleAlertInputs countdown;
    countdown.local = 1; countdown.active_mode = countdown.queue_tactical = countdown.multiplayer = countdown.authorized_issuer = true;
    countdown.timeout_ms = 15000; countdown.elapsed_wall_ms = 5000;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, countdown, true);
    const auto timed_prompt = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(timed_prompt.pending_multiplayer && timed_prompt.pending_countdown && *timed_prompt.pending_countdown == 10,
        "a versus multiplayer prompt shows the retail countdown");
    countdown.untimed = true;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, countdown, true);
    const auto untimed_prompt = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(untimed_prompt.pending_multiplayer && !untimed_prompt.pending_countdown, "a co-op prompt shows no countdown");
    {
        // #14121: the forecast of one machine never holds back or travels with a networked vote, and stays after the vote.
        cp::ForecastTicket ticket;
        pending->forecast = [&ticket] { return ticket; };
        const auto project = [&] { return view::live_battle_dialog_view(frame, {1}, 1, {}, names); };
        const auto waiting = project();
        expect(waiting.forecast_waiting && !waiting.forecast && waiting.auto_allowed && waiting.auto_refusal == untimed_prompt.auto_refusal,
            "a networked Auto-Resolve is open while the forecast is worked out");
        const auto early = view::drawn_battle_order(frame, {1}, waiting.conflict, false, &waiting);
        expect(early && !early->forecast, "the vote goes out before the forecast is ready");
        auto ready = std::make_shared<cp::AutoResolveForecast>();
        ready->status = cp::AutoResolveForecast::Status::ready;
        ready->player.units = {{1000, 1}};
        ticket = ready;
        const auto drawn = project();
        cp::ForecastTicket displayed = ticket;
        const auto order = view::drawn_battle_order(frame, {1}, drawn.conflict, false, &drawn, &displayed);
        expect(drawn.forecast == ticket && !drawn.forecast_waiting && drawn.forecast_icons.size() == 1, "a fighting side sees its forecast");
        expect(order && !order->forecast, "a networked vote carries no ticket");
        const auto direct = eawr::platform::battle_choice_order(frame, {1}, drawn.conflict, false, ticket);
        expect(direct && !direct->forecast && !eawr::platform::wait_for_battle_forecast(frame),
            "no order path attaches or waits for a ticket in a networked game");
        pending->alert = cp::pending_battle_alert_view(pending->conflict, countdown, true, false);
        const auto voted = project();
        expect(voted.waiting_for_opponent && !voted.auto_allowed && !voted.fight_allowed && voted.forecast == ticket,
            "the card may still open after the vote");
        pending->forecast = {};
        pending->alert = cp::pending_battle_alert_view(pending->conflict, countdown, true);
    }
    // #8300: in multiplayer a player who is not in the fight gets no pending prompt and no radar flash; a fighting
    // side keeps both. (Player 3 is neither the invader nor the defender of conflict 70.)
    expect(view::live_battle_dialog_view(frame, {3}, 3, {}, names).phase == view::BattleDialogPhase::hidden,
        "a multiplayer player who is not in the fight gets no battle prompt");
    expect(view::pending_battle_radar_planet(frame, 3) == 0 && view::pending_battle_radar_planet(frame, 1) == 2,
        "a multiplayer player who is not in the fight gets no radar flash; a fighting side keeps it");
    expect(view::live_battle_dialog_view(frame, {1}, 1, {}, names).phase == view::BattleDialogPhase::choice,
        "the fighting side keeps its prompt");
    // #8353: when the session publishes its alert for the player outside the fight (a human side is voting), that player
    // sees the same panel, view only. Player 3 is not a side of conflict 70.
    cp::PendingBattleAlertInputs bystander = countdown;
    bystander.local = 3; bystander.untimed = false; bystander.authorized_issuer = false;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, bystander, true);
    const auto passive = view::live_battle_dialog_view(frame, {3}, 3, {}, names);
    const auto fighter = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(passive.phase == view::BattleDialogPhase::choice && passive.passive && !passive.involved
        && passive.conflict == fighter.conflict && passive.planet == "Kamino" && passive.pending_multiplayer
        && passive.pending_land == fighter.pending_land,
        "a multiplayer player outside the fight sees the pending prompt of the same conflict and planet");
    expect(passive.sides[0].name == "2" && passive.sides[1].name == "1" && passive.sides[0].units == 1
        && passive.sides[1].units == 1 && passive.sides[0].combatants == fighter.sides[0].combatants
        && passive.sides[1].combatants == fighter.sides[1].combatants,
        "the passive prompt shows both sides and their forces like the fighting side's prompt");
    expect(passive.pending_countdown && *passive.pending_countdown == 10 && !passive.waiting_for_opponent
        && passive.pending_visible == fighter.pending_visible && passive.single_button == fighter.single_button,
        "the passive prompt carries the same countdown and shell choice");
    expect(!passive.choice_ready && !passive.fight_allowed && !passive.auto_allowed && !passive.retreat_allowed
        && passive.refusal.empty() && passive.tactical_refusal.empty(),
        "the passive prompt answers nothing: no fight, no auto-resolve, no retreat, no refusal text");
    expect(!fighter.passive && fighter.involved, "the fighting side's prompt is not passive");
    expect(view::pending_battle_radar_planet(frame, 3) == 0, "the passive prompt adds no radar flash");
    // #8451: battle-choice refusals never reach the passive panel's advisor line: a forced tactical battle (one button)
    // without a tactical route, and a refusal row published for the bystander's own seat.
    const auto saved_responses = frame.battle_choice_responses;
    const auto saved_refusal = frame.tactical_refusal;
    pending->arbitration.forced_tactical = true;
    frame.tactical_refusal = "reachable ship has an unsupported rocket curve";
    frame.battle_choice_responses = {{70, 9, {3}, "unavailable"}};
    cp::PendingBattleAlertInputs forced = bystander; forced.linked_tactical = true;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, forced, true);
    const auto passive_forced = view::live_battle_dialog_view(frame, {3}, 3, {}, names);
    expect(passive_forced.passive && passive_forced.single_button && passive_forced.refusal.empty()
        && passive_forced.tactical_refusal.empty() && !passive_forced.fight_allowed && !passive_forced.auto_allowed,
        "a forced tactical battle shows the bystander one view-only button and no refusal text");
    expect(view::live_battle_dialog_view(frame, {1}, 1, {}, names).refusal == frame.tactical_refusal,
        "the fighting side of the same forced battle keeps its refusal text");
    // Untimed co-op: the bystander's panel has no countdown and still no refusal text.
    cp::PendingBattleAlertInputs coop = bystander; coop.untimed = true;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, coop, true);
    const auto passive_coop = view::live_battle_dialog_view(frame, {3}, 3, {}, names);
    expect(passive_coop.passive && !passive_coop.pending_countdown && passive_coop.refusal.empty()
        && !passive_coop.choice_ready && !passive_coop.fight_allowed && !passive_coop.auto_allowed,
        "an untimed co-op vote shows the bystander a view-only panel with no countdown and no refusal text");
    pending->arbitration.forced_tactical = false;
    frame.tactical_refusal = saved_refusal;
    frame.battle_choice_responses = saved_responses;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, bystander, true);
    // The alert alone is not enough: a solo game, a fighting side with someone else's alert, or no alert gives no prompt.
    pending->alert = cp::pending_battle_alert_view(pending->conflict, countdown, true);
    expect(view::live_battle_dialog_view(frame, {3}, 3, {}, names).phase == view::BattleDialogPhase::hidden,
        "an alert published for another player never opens a prompt for a bystander");
    pending->alert = cp::pending_battle_alert_view(pending->conflict, bystander, true);
    frame.latest = solo_snapshot;
    expect(view::live_battle_dialog_view(frame, {3}, 3, {}, names).phase == view::BattleDialogPhase::hidden,
        "a solo game gives a bystander no prompt");
    frame.latest = multiplayer_session.snapshot();
    pending->conflict.layer = cp::BattleLayer::land;
    frame.auto_resolve_progress = saved_progress;
    expect(!view::live_battle_dialog_view(frame, {3}, 3, {}, names).passive,
        "once the fight auto-resolves the passive prompt is replaced by the observer progress dialog");
    pending->conflict.layer = cp::BattleLayer::space; frame.auto_resolve_progress.reset();
    pending->alert = saved_alert; frame.auto_resolve_progress = saved_progress;
    pending->conflict.layer = cp::BattleLayer::space; frame.latest = solo_snapshot;
    frame.pending_conflict.reset(); frame.auto_resolve_progress.reset();
    auto outcome = std::make_shared<eawr::platform::LiveAutoResolveOutcome>();
    outcome->planet = 2; outcome->invader = 1; outcome->defender = 2;
    outcome->result.conflict = 70; outcome->result.winner = 1;
    outcome->record = {{"ship", 2}, {"ship", 2}, {"hero", 1}, {"unscored", 2}, {"ship", 3}};
    frame.auto_resolve_outcome = outcome;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> bounty_queries;
    names.bounty = [&](auto conflict, auto local) -> std::optional<view::CampaignBounty> {
        bounty_queries.emplace_back(static_cast<std::uint64_t>(conflict), static_cast<std::uint64_t>(local));
        return view::CampaignBounty{false,true,"Collected: 0"};
    };
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(bounty_queries.size() == 1 && bounty_queries.front() == std::pair<std::uint64_t, std::uint64_t>{70, 1},
        "bounty query is scoped to result and local observer");
    expect(dialog.auto_resolved && dialog.bounty && view::campaign_bounty_visible(dialog.bounty),
        "AR shared builder can show a zero tally for a corruption-benefiting observer");
    expect(dialog.phase == view::BattleDialogPhase::summary && dialog.won && dialog.results.totals[0] == 1
        && dialog.results.totals[1] == 2 && dialog.results.heroes[0].size() == 1
        && dialog.results.losses[1].front().count == 2 && dialog.results.elapsed_milliseconds == 0
        && dialog.results.score_cost == std::array<double, 2>{2, 4},
        "summary groups confirmed original types, filters unscored/unrelated losses and separates heroes");
    {
        // WAR-43a (#8509): the space structures cleared with the loser's base are listed losses like any other scored type.
        auto cleared = std::make_shared<eawr::platform::LiveAutoResolveOutcome>(*outcome);
        cleared->structure_losses = {{"yard", 2}, {"yard", 2}, {"unscored", 2}, {"yard", 3}};
        frame.auto_resolve_outcome = cleared;
        const auto listed = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
        const auto yard = std::find_if(listed.results.losses[1].begin(), listed.results.losses[1].end(),
            [](const auto& row) { return row.type == "yard"; });
        expect(listed.results.totals[1] == 4 && yard != listed.results.losses[1].end() && yard->count == 2
            && listed.results.totals[0] == 1,
            "WAR-43a cleared structures join the enemy losses (scored, by type) and never the winner's");
        const auto hint = checked(view::encode_auto_summary_hint(*cleared, "Mod_Planet"));
        expect(checked(view::decode_auto_summary_hint(hint))->structure_losses.size() == 4,
            "WAR-43a a saved automatic summary keeps its structure losses");
        frame.auto_resolve_outcome = outcome;
    }
    expect(view::live_battle_dialog_view(frame, {1}, 1, {70, 70}, names).phase == view::BattleDialogPhase::hidden,
        "Continue acknowledgement hides the summary without a simulation command");
    expect(view::live_battle_dialog_view(frame, {3}, 3, {}, names).phase == view::BattleDialogPhase::hidden,
        "uninvolved observer never receives a local loss summary");
    const auto returned = pending->conflict;
    frame.auto_resolve_outcome.reset();
    cp::BattleResult result;
    result.conflict = returned.id; result.winner = 1; result.tactical_frames = 1845;
    result.forces = {{30, cp::ForceDisposition::survived, 0, true},
        {31, cp::ForceDisposition::destroyed}, {99, cp::ForceDisposition::destroyed}};
    result.casualties = {{30, 2000, 1000, 1}, {31, 2001, 1001, 2}, {99, 2001, 0, 2}};
    result.invasion_offers = {{2, 80, 1, {300}}, {2, 81, 2, {301}}};
    frame.result = result;
    frame.result_conflict = std::make_shared<const cp::ConflictRecord>(returned);
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names, true, &returned);
    expect(!dialog.invasion_fleet, "prepared candidates never stand in for admitted visible permission");
    auto offer = std::make_shared<cp::ObservedInvasionOffer>();
    offer->conflict = returned.id; offer->observer = 1; offer->candidates = {result.invasion_offers.front()};
    offer->visible_admitted = offer->accept_permitted = true;
    frame.invasion_offer = offer;
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names, true, &returned);
    expect(dialog.phase == view::BattleDialogPhase::summary && dialog.won && dialog.planet == "Kamino"
        && dialog.results.elapsed_milliseconds == 61500 && dialog.results.totals == std::array<std::uint64_t, 2>{1, 2}
        && dialog.results.heroes[0].front().type == "hero" && dialog.invasion_fleet == 80 && dialog.picture == "1win",
        "released child summary retains confirmed persistent and battle-only casualties, time and admitted invasion");
    expect(!dialog.auto_resolved && dialog.bounty && dialog.bounty->caption == "Collected: 0",
        "tactical summary consumes the same copied local bounty without credit mutation");
    {
        // WGP-34 (retail story summary unmeasured): a played battle that had no galactic force (a mission map placed both
        // sides) lists the battle's own tally (the units its map placed and the craft its ships launched); a side that is
        // no enemy of the local player is left out. A battle with galactic forces keeps the galaxy's casualties (WGP-83).
        view::BattleTally tally{returned.id, 1, {2}, {{"ship", 1}, {"ship", 2}, {"ship", 2}, {"yard", 2}, {"hero", 1},
            {"ship", 4}, {"unscored", 2}}};
        names.tally = [&](auto conflict) { return conflict == tally.conflict ? &tally : nullptr; };
        expect(!returned.forces.empty() && view::live_battle_dialog_view(frame, {1}, 1, {}, names, true, &returned).results.totals
            == std::array<std::uint64_t, 2>{1, 2}, "a battle with galactic forces never reads the played tally");
        auto mission = returned;
        mission.forces.clear();
        const auto kept = frame.result_conflict;
        frame.result_conflict = std::make_shared<const cp::ConflictRecord>(mission);
        const auto listed = view::live_battle_dialog_view(frame, {1}, 1, {}, names, true, &mission);
        expect(listed.results.totals == std::array<std::uint64_t, 2>{2, 3} && listed.results.heroes[0].size() == 1
            && listed.results.losses[1].size() == 2, "a battle with no galactic force lists its own tally against its enemies");
        tally.conflict = returned.id + 1000;
        expect(view::live_battle_dialog_view(frame, {1}, 1, {}, names, true, &mission).results.totals
            == std::array<std::uint64_t, 2>{1, 2}, "another battle's tally is never used; the persistent casualties stand");
        frame.result_conflict = kept;
        names.tally = {};
    }
    offer->observer = 2;
    expect(!view::live_battle_dialog_view(frame, {1}, 1, {}, names).invasion_fleet,
        "another observer's invasion permission is never projected");
    offer->observer = 1; offer->accept_permitted = false;
    expect(!view::live_battle_dialog_view(frame, {1}, 1, {}, names).invasion_fleet,
        "revoked acceptance suppresses a previously visible action");
    offer->accept_permitted = true;
    view::LiveBattleSummaryPublication publication;
    unsigned type_reads = 0;
    const auto original_type = names.type;
    names.type = [&](auto type) { ++type_reads; return original_type(type); };
    const auto update = [&](unsigned metadata = 1, unsigned local = 1) {
        if (!publication.reuse(frame, {1}, local, {}, metadata, &returned))
            dialog = view::live_battle_dialog_view(frame, {1}, local, {}, names, true, &returned);
    };
    update();
    const auto initial_reads = type_reads;
    for (unsigned count = 0; count < 1000; ++count) update();
    expect(publication.builds() == 1 && type_reads == initial_reads,
        "unchanged summary frames do no type/name/grouping work");
    update(2);
    expect(publication.builds() == 2 && type_reads > initial_reads, "changed metadata rebuilds summary");
    const auto previous_reads = type_reads;
    frame.result->casualties.push_back({100, 2001, 1001, 2}); update(2);
    expect(publication.builds() == 3 && type_reads > previous_reads && dialog.results.totals[1] == 3,
        "changed confirmed scoring entries rebuild summary even without a new snapshot pointer");
    frame.result->casualties.pop_back(); update(2);
    update(2, 2);
    expect(publication.builds() == 5, "observer identity participates in summary publication");
    update(2, 1);
    auto revoked_offer = std::make_shared<cp::ObservedInvasionOffer>(*offer);
    revoked_offer->accept_permitted = false; frame.invasion_offer = revoked_offer;
    update(2, 1);
    expect(publication.builds() == 7 && !dialog.invasion_fleet,
        "changed immutable invasion permission invalidates the cached summary");
    frame.invasion_offer = offer; update(2, 1);
    expect(view::live_battle_dialog_view(frame, {1}, 1, {70, 70}, names, true, &returned).phase == view::BattleDialogPhase::hidden,
        "tactical acknowledgement is presentation-only and once per conflict");
    expect(view::live_battle_dialog_view(frame, {1}, 1, {}, names).results.totals == dialog.results.totals,
        "restored publication describes first-frame summary without presentation-retained child context");
    frame.result->winner = 2;
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names, true, &returned);
    expect(!dialog.won && !dialog.invasion_fleet && dialog.picture == "1loss",
        "loss picture stays local and an opponent's victory never grants an invasion action");
    frame.result->conflict = 71;
    expect(view::live_battle_dialog_view(frame, {1}, 1, {}, names, true, &returned).phase == view::BattleDialogPhase::hidden,
        "stale retained context cannot describe another battle result");
    expect(std::all_of(bounty_queries.begin(), bounty_queries.end(), [](const auto& query) {
        return query.first == 70 && (query.second == 1 || query.second == 2); }),
        "every later bounty query stays on the returned conflict and an involved observer");
}
// GC #4030: an AI-vs-AI conflict (pending announcement, resolver progress, outcome) never opens or closes any
// battle UI for the local seat that is not part of it, and the party seats see the same publications unchanged.
void uninvolved_conflict_lifecycle() {
    auto session = checked(gc::GalacticSession::create(gc::synthetic_galaxy()));
    eawr::platform::LiveGameFrame frame; frame.latest = session.snapshot();
    auto pending = std::make_shared<cp::PendingConflictView>();
    pending->conflict.id = 90; pending->conflict.planet = 2;
    pending->conflict.defender = 2; pending->conflict.invader = 3;
    pending->conflict.forces = {{40, 1000, 3, 10}, {41, 1001, 2, 11}};
    pending->arbitration.route = cp::ConflictRoute::instant_auto;
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Bestine"); };
    names.side = [](auto owner) { view::BattleDialogSide side; side.name = std::to_string(owner); return side; };
    names.force = [](auto type) { return std::to_string(type); };
    names.type = [](std::string_view name) { return view::CampaignResultType{std::string(name), true, false, 2}; };
    const auto outcome = [] {
        auto value = std::make_shared<eawr::platform::LiveAutoResolveOutcome>();
        value->planet = 2; value->invader = 3; value->defender = 2;
        value->result.conflict = 90; value->result.winner = 3;
        value->record = {{"ship", 2}};
        return value;
    }();
    eawr::platform::LiveAutoResolveProgress progress; progress.conflict = 90;
    progress.elapsed_seconds = 0; progress.display_seconds = 0.01; progress.initiated = true;
    progress.combatants = {{{3, "ship", "ship"}, {2, "ship", "ship"}}};
    unsigned opened = 0, changes = 0;
    auto previous = view::BattleDialogPhase::hidden;
    const auto sample = [&](gc::PlayerId local) {
        const auto dialog = view::live_battle_dialog_view(frame, {local}, local, {}, names, true);
        if (dialog.phase != view::BattleDialogPhase::hidden) ++opened;
        if (dialog.phase != previous) ++changes;
        previous = dialog.phase;
        return dialog.phase;
    };
    // Local player 1 is neither side: the conflict is announced, resolved over several publications, and returned.
    for (unsigned step = 0; step < 4; ++step) {
        frame.pending_conflict = pending; frame.auto_resolve_progress.reset();
        sample(1);
        progress.elapsed_seconds = 0.01 * step;
        frame.auto_resolve_progress = std::make_shared<const eawr::platform::LiveAutoResolveProgress>(progress);
        sample(1);
    }
    frame.pending_conflict.reset(); frame.auto_resolve_progress.reset(); frame.auto_resolve_outcome = outcome;
    sample(1);
    expect(opened == 0 && changes == 0, "an AI-vs-AI conflict opens no battle UI for an uninvolved local player");
    // The same publications still reach the defender: announcement, progress, then summary.
    frame.auto_resolve_outcome.reset(); frame.pending_conflict = pending;
    pending->arbitration.route = cp::ConflictRoute::dialog_auto;
    previous = view::BattleDialogPhase::hidden; opened = changes = 0;
    expect(sample(2) == view::BattleDialogPhase::choice, "a party seat still gets its announcement");
    frame.auto_resolve_progress = std::make_shared<const eawr::platform::LiveAutoResolveProgress>(progress);
    expect(sample(2) == view::BattleDialogPhase::progress, "a party seat still gets the resolver progress");
    frame.pending_conflict.reset(); frame.auto_resolve_progress.reset(); frame.auto_resolve_outcome = outcome;
    expect(sample(2) == view::BattleDialogPhase::summary && changes == 3, "a party seat still gets one summary");
}
// WST-128: a linked battle that starts once loaded opens no battle-pending prompt, even for its own side; a link with the
// battle-pending dialog (option 13, the seventh stored option) on still opens it.
void linked_start_opens_no_prompt() {
    auto session = checked(gc::GalacticSession::create(gc::synthetic_galaxy()));
    eawr::platform::LiveGameFrame frame; frame.latest = session.snapshot();
    auto pending = std::make_shared<cp::PendingConflictView>();
    pending->conflict.id = 91; pending->conflict.planet = 2;
    pending->conflict.defender = 2; pending->conflict.invader = 1;
    pending->conflict.forces = {{40, 1000, 1, 10}, {41, 1001, 2, 11}};
    pending->conflict.linked_mission_options = {1, 0, 0, 1, 0, 1, 0, 0};
    pending->arbitration.route = cp::ConflictRoute::tactical;
    frame.pending_conflict = pending;
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Carida"); };
    names.side = [](auto owner) { view::BattleDialogSide side; side.name = std::to_string(owner); return side; };
    names.force = [](auto type) { return std::to_string(type); };
    expect(view::live_battle_dialog_view(frame, {1}, 1, {}, names, true).phase == view::BattleDialogPhase::hidden,
        "WST-128: a link that starts once loaded opens no battle-pending prompt");
    pending->conflict.linked_mission_options[6] = 1;
    pending->arbitration = {cp::ConflictRoute::pending_tactical, true};
    pending->choice_ready = frame.tactical_available = true;
    auto dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names, true);
    dialog.solo_pending_retreat = true;
    expect(dialog.phase == view::BattleDialogPhase::choice && dialog.single_button && dialog.fight_allowed
        && !dialog.auto_allowed && !view::pending_retreat_visible(dialog), "a prepared link offers Begin alone");
    frame.tactical_available = false;
    frame.tactical_refusal = "preparation refused";
    dialog = view::live_battle_dialog_view(frame, {1}, 1, {}, names, false);
    expect(!dialog.tactical_available && dialog.refusal == frame.tactical_refusal, "the prompt explains a preparation refusal");
}
}
// #8353: the vote trace reports the prompt opening, each vote, the session's route and the close, once each.
void vote_trace() {
    eawr::platform::LiveGameFrame frame;
    auto pending = std::make_shared<cp::PendingConflictView>();
    pending->conflict.id = 70; pending->conflict.invader = 1; pending->conflict.defender = 3;
    pending->arbitration.route = cp::ConflictRoute::vote;
    pending->required = {1}; pending->vote_started = 12; pending->choice_ready = true;
    cp::PendingBattleAlertInputs inputs; inputs.local = 1; inputs.active_mode = inputs.queue_tactical = inputs.multiplayer = true;
    inputs.timeout_ms = 30000; inputs.elapsed_wall_ms = 1000;
    pending->alert = cp::pending_battle_alert_view(pending->conflict, inputs, true);
    frame.pending_conflict = pending; frame.session_tick = 100;
    view::VoteTrace trace;
    const eawr::sim::SeatId seat{1};
    auto lines = trace.observe(frame, seat, 1, "12:00:00.000");
    expect(lines.size() == 1 && lines[0].find("prompt-open") != std::string::npos
            && lines[0].find("required=1") != std::string::npos && lines[0].find("votes=-") != std::string::npos
            && lines[0].find("vote_started=12") != std::string::npos && lines[0].find("timeout_ms=30000") != std::string::npos
            && lines[0].find("tick=100") != std::string::npos && lines[0].find("route=vote") != std::string::npos,
        "the trace opens with the required voters, the vote start and the countdown");
    expect(trace.observe(frame, seat, 1, "12:00:01.000").empty(), "an unchanged frame logs nothing");
    auto voted = std::make_shared<cp::PendingConflictView>(*pending);
    voted->votes = {{1, true}}; voted->arbitration.route = cp::ConflictRoute::tactical;
    frame.pending_conflict = voted; frame.session_tick = 130;
    frame.battle_choice_responses = {{70, 4, seat, {}}};
    lines = trace.observe(frame, seat, 1, "12:00:02.000");
    expect(lines.size() == 3 && lines[0].find("gc-vote: route") != std::string::npos && lines[0].find("route=tactical") != std::string::npos
            && lines[1].find("votes=1:begin") != std::string::npos && lines[2].find("response") != std::string::npos
            && lines[2].find("accepted") != std::string::npos,
        "a vote, the route it selects and the session's answer are each logged once");
    frame.battle_choice_responses = {{70, 5, seat, "refused"}};
    lines = trace.observe(frame, seat, 1, "12:00:03.000");
    expect(lines.size() == 1 && lines[0].find("refused=\"refused\"") != std::string::npos, "a refusal is logged");
    frame.pending_conflict.reset(); frame.session_tick = 140;
    lines = trace.observe(frame, seat, 1, "12:00:04.000");
    expect(lines.size() == 1 && lines[0].find("prompt-closed") != std::string::npos && lines[0].find("next=none") != std::string::npos,
        "the close is logged with what follows");
    expect(trace.observe(frame, seat, 1, "12:00:05.000").empty(), "nothing after the close");
    expect(view::VoteTrace::click(frame, seat, 1, 70, true, false, "t").find("choice=begin dispatched=0") != std::string::npos,
        "a click is logged with whether it was dispatched");
}
// #8802: the prompt says why a press does nothing, and the trace names the local role and the reason of every press.
void prompt_refusals() {
    const auto multiplayer = [](gc::SyntheticGalaxyOptions options) {
        auto setup = gc::synthetic_galaxy(options); setup.victory.emplace();
        setup.victory->context.multiplayer = true;
        for (const auto& player : setup.players) setup.victory->context.players.push_back({player.player_id, {}});
        for (const auto& planet : setup.planets)
            setup.victory->context.planets.push_back({planet.id, 1000, planet.owner, planet.owner, planet.owner});
        return setup;
    };
    gc::SyntheticGalaxyOptions three; three.players = 3; three.human_sides = 3; // seats 1..3 are human versus sides
    gc::SyntheticGalaxyOptions team; team.players = 2; team.coop_seat = true;   // seat 3 is a second human seat of player 1
    auto versus = checked(gc::GalacticSession::create(multiplayer(three)));
    auto coop = checked(gc::GalacticSession::create(multiplayer(team)));
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Kamino"); };
    names.side = [](auto owner) { view::BattleDialogSide side; side.name = std::to_string(owner); return side; };
    names.type = [](auto) { return view::CampaignResultType{}; };
    const auto make = [&](const auto& session) {
        eawr::platform::LiveGameFrame frame; frame.latest = session.snapshot(); frame.tactical_available = true; frame.session_tick = 100;
        auto pending = std::make_shared<cp::PendingConflictView>();
        pending->conflict.id = 70; pending->conflict.planet = 2; pending->conflict.invader = 1; pending->conflict.defender = 2;
        pending->arbitration.route = cp::ConflictRoute::vote; pending->choice_ready = true; pending->vote_started = 10;
        pending->required = {1, 2};
        frame.pending_conflict = pending;
        return frame;
    };
    // Rebuilds the published alert of `local` for the current votes and deadline (a frame's pending view is immutable).
    const auto publish = [](eawr::platform::LiveGameFrame& frame, gc::PlayerId local, bool untimed, std::uint64_t elapsed_ms,
                             std::vector<std::pair<gc::PlayerId, bool>> votes, bool linked = false, bool ready = true) {
        auto pending = std::make_shared<cp::PendingConflictView>(*frame.pending_conflict);
        cp::PendingBattleAlertInputs inputs; inputs.local = local;
        inputs.active_mode = inputs.queue_tactical = inputs.multiplayer = inputs.authorized_issuer = true;
        inputs.untimed = untimed; inputs.linked_tactical = linked; inputs.timeout_ms = 30000; inputs.elapsed_wall_ms = elapsed_ms;
        pending->votes = std::move(votes); pending->choice_ready = ready; pending->arbitration.forced_tactical = linked;
        std::optional<bool> vote;
        for (const auto& row : pending->votes) if (row.first == local) vote = row.second;
        pending->alert = cp::pending_battle_alert_view(pending->conflict, inputs, ready, vote);
        frame.pending_conflict = pending;
    };
    const auto project = [&](const eawr::platform::LiveGameFrame& frame, unsigned seat, gc::PlayerId local) {
        return view::live_battle_dialog_view(frame, {seat}, local, {}, names, frame.tactical_available);
    };
    const auto has = [](const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; };

    // Normal: a voter whose side has not chosen sees working buttons and no sentence.
    auto frame = make(versus);
    publish(frame, 1, false, 1000, {});
    auto normal = project(frame, 1, 1);
    auto state = view::battle_prompt_state(frame, {1}, 1);
    expect(state.role == view::BattleLocalRole::voter && state.begin_shown && state.begin_enabled && state.auto_shown
            && state.auto_enabled && state.begin_refusal == view::BattleClickRefusal::none
            && state.auto_refusal == view::BattleClickRefusal::none,
        "a voter that has not chosen has both buttons shown and enabled");
    expect(normal.fight_refusal == view::BattleClickRefusal::none && normal.auto_refusal == view::BattleClickRefusal::none
            && view::battle_prompt_notice_key(normal).empty() && normal.fight_allowed && normal.auto_allowed,
        "the normal prompt shows no refusal sentence");
    view::VoteTrace trace;
    auto lines = trace.observe(frame, {1}, 1, "t");
    expect(lines.size() == 1 && has(lines[0], "role=voter begin=enabled auto=enabled"),
        "the prompt-open line names the local role and the state of both buttons");
    expect(has(view::VoteTrace::click(frame, {1}, 1, 70, true, true, "t"), "choice=begin dispatched=1 role=voter reason=none"),
        "an accepted press logs no reason");

    // Refused: the side already chose Begin (a co-op teammate's later click, or the voter's own second click).
    publish(frame, 1, true, 1000, {{1, true}});
    auto voted = project(frame, 1, 1);
    expect(voted.fight_refusal == view::BattleClickRefusal::side_voted_begin
            && voted.auto_refusal == view::BattleClickRefusal::side_voted_begin
            && view::battle_prompt_notice_key(voted) == "TEXT_EAWR_BATTLE_SIDE_CHOSE_BEGIN",
        "a side that already chose Begin sees why its buttons do nothing");
    expect(has(view::VoteTrace::click(frame, {1}, 1, 70, false, false, "t"),
        "choice=auto dispatched=0 role=voter reason=side-already-voted-begin"), "the dead press logs the vote that blocks it");
    publish(frame, 1, true, 1000, {{1, false}});
    expect(project(frame, 1, 1).fight_refusal == view::BattleClickRefusal::side_voted_auto
            && view::battle_prompt_notice_key(project(frame, 1, 1)) == "TEXT_EAWR_BATTLE_SIDE_CHOSE_AUTO",
        "a side that chose Auto-Resolve says so");

    // Co-op teammate: the second human seat of player 1 is a teammate, and its click after the first choice is refused.
    auto teamed = make(coop);
    publish(teamed, 1, true, 1000, {{1, true}});
    state = view::battle_prompt_state(teamed, {3}, 1);
    expect(state.role == view::BattleLocalRole::co_op_teammate && !state.begin_enabled
            && state.begin_refusal == view::BattleClickRefusal::side_voted_begin,
        "a co-op teammate whose side already chose gets the side-voted refusal");
    expect(view::battle_prompt_state(teamed, {1}, 1).role == view::BattleLocalRole::co_op_teammate,
        "both seats of a shared side are teammates");
    expect(project(teamed, 3, 1).fight_refusal == view::BattleClickRefusal::side_voted_begin
            && view::battle_prompt_notice_key(project(teamed, 3, 1)) == "TEXT_EAWR_BATTLE_SIDE_CHOSE_BEGIN",
        "the teammate's prompt carries the same sentence");
    expect(has(view::VoteTrace::click(teamed, {3}, 1, 70, true, false, "t"), "role=co-op-teammate reason=side-already-voted-begin"),
        "the teammate's dead press logs its role and reason");

    // Timeout: the deadline has passed, the battle starts; the buttons keep their dispatch, the sentence says why.
    frame = make(versus);
    publish(frame, 1, false, 31000, {});
    auto late = project(frame, 1, 1);
    expect(late.fight_refusal == view::BattleClickRefusal::timeout_passed
            && view::battle_prompt_notice_key(late) == "TEXT_EAWR_BATTLE_TIME_UP" && late.fight_allowed,
        "a prompt past its deadline says that time ran out");
    publish(frame, 1, false, 31000, {{1, true}});
    expect(project(frame, 1, 1).fight_refusal == view::BattleClickRefusal::timeout_passed,
        "the deadline sentence outranks the vote sentence");
    publish(frame, 1, true, 99000, {});
    expect(project(frame, 1, 1).fight_refusal == view::BattleClickRefusal::none, "a co-op vote has no deadline");

    // Forced tactical: the Auto-Resolve choice is not on offer and says why; Begin still works.
    frame = make(versus);
    publish(frame, 1, false, 1000, {}, true);
    auto forced = project(frame, 1, 1);
    state = view::battle_prompt_state(frame, {1}, 1);
    expect(forced.auto_refusal == view::BattleClickRefusal::forced_tactical && forced.fight_refusal == view::BattleClickRefusal::none
            && view::battle_prompt_notice_key(forced) == "TEXT_EAWR_BATTLE_FORCED_TACTICAL" && !forced.auto_allowed
            && state.begin_enabled && !state.auto_shown,
        "a forced tactical battle disables Auto-Resolve with a reason and keeps Begin");
    lines = view::VoteTrace().observe(frame, {1}, 1, "t");
    expect(lines.size() == 1 && has(lines[0], "begin=enabled auto=hidden:forced-tactical"), "the trace names the forced tactical state");
    expect(has(view::VoteTrace::click(frame, {1}, 1, 70, false, false, "t"), "choice=auto dispatched=0 role=voter reason=forced-tactical"),
        "a press on the missing Auto-Resolve logs forced tactical");

    // Not ready: the announcement is up, the choice is not open yet.
    frame = make(versus);
    publish(frame, 1, false, 0, {}, false, false);
    expect(project(frame, 1, 1).fight_refusal == view::BattleClickRefusal::not_ready
            && view::battle_prompt_notice_key(project(frame, 1, 1)).empty()
            && has(view::VoteTrace::click(frame, {1}, 1, 70, true, false, "t"), "reason=not-ready"),
        "a press before the choice opens logs not-ready and shows no standing sentence");

    // Read-only: a human seat whose player is not in the fight sees the panel without buttons and the sentence.
    frame = make(versus);
    publish(frame, 3, false, 1000, {});
    auto bystander = project(frame, 3, 3);
    state = view::battle_prompt_state(frame, {3}, 3);
    expect(state.role == view::BattleLocalRole::read_only && !state.begin_shown && !state.auto_shown && !state.begin_enabled,
        "a human seat outside the fight is read-only with no buttons");
    expect(bystander.passive && bystander.fight_refusal == view::BattleClickRefusal::read_only
            && bystander.auto_refusal == view::BattleClickRefusal::read_only
            && view::battle_prompt_notice_key(bystander) == "TEXT_EAWR_BATTLE_NOT_IN_FIGHT",
        "the bystander's panel says it is not in this fight");
    lines = view::VoteTrace().observe(frame, {3}, 3, "t");
    expect(lines.size() == 1 && has(lines[0], "role=read-only begin=hidden auto=hidden"), "the trace names the read-only role");
    expect(has(view::VoteTrace::click(frame, {3}, 3, 70, true, false, "t"), "role=read-only reason=read-only"),
        "the click formatter names the read-only role and reason (the passive prompt draws no buttons, so no real press exists)");
    // No active human seat at all.
    auto ai_seat = make(coop);
    publish(ai_seat, 2, false, 1000, {});
    expect(view::battle_prompt_state(ai_seat, {2}, 2).role == view::BattleLocalRole::none
            && view::battle_prompt_state(ai_seat, {2}, 2).begin_refusal == view::BattleClickRefusal::read_only,
        "an AI seat has no role and no buttons");
    expect(view::battle_prompt_state(eawr::platform::LiveGameFrame{}, {1}, 1).role == view::BattleLocalRole::none,
        "no pending conflict means no role");
    // The dialog's own latch: a press after a choice was already sent.
    expect(has(view::VoteTrace::click(frame, {1}, 1, 70, true, false, "t", true), "reason=already-sent"),
        "a press swallowed by the dialog latch logs already-sent");
}
// #14112: the projection of a waiting land conflict for the invader, the defender, a side that voted, and a solo player whose
// Retreat option for space battles is off.
void land_prompt_projection() {
    const auto text = [](std::string_view key) { return std::string(key); };
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Kamino"); };
    names.side = [](auto owner) { view::BattleDialogSide side; side.name = std::to_string(owner); return side; };
    names.force = [](auto type) { return std::to_string(type); };
    names.type = [](auto) { return view::CampaignResultType{}; };
    for (const bool multiplayer : {false, true}) {
        gc::SyntheticGalaxyOptions options; options.players = 2; options.human_sides = 2;
        auto setup = gc::synthetic_galaxy(options); setup.victory.emplace();
        setup.victory->context.multiplayer = multiplayer;
        for (const auto& player : setup.players) setup.victory->context.players.push_back({player.player_id, {}});
        for (const auto& planet : setup.planets)
            setup.victory->context.planets.push_back({planet.id, 1000, planet.owner, planet.owner, planet.owner});
        const auto session = checked(gc::GalacticSession::create(setup));
        const auto project = [&](gc::PlayerId local, std::vector<std::pair<gc::PlayerId, bool>> votes = {}) {
            const bool voted = !votes.empty();
            auto pending = std::make_shared<cp::PendingConflictView>();
            pending->conflict.id = 70; pending->conflict.planet = 2; pending->conflict.invader = 1; pending->conflict.defender = 2;
            pending->conflict.layer = cp::BattleLayer::land;
            pending->arbitration.route = multiplayer ? cp::ConflictRoute::vote : cp::ConflictRoute::pending_tactical;
            pending->choice_ready = true; pending->votes = std::move(votes);
            pending->land = {true, !voted, !voted && local == 1};
            pending->retreat = {!voted && local == 1, voted ? cp::PendingRetreatRefusal::already_chose
                : local == 1 ? cp::PendingRetreatRefusal::none : cp::PendingRetreatRefusal::unavailable, 0};
            pending->forecast = [] {
                auto card = std::make_shared<cp::AutoResolveForecast>(); card->status = cp::AutoResolveForecast::Status::ready;
                return cp::ForecastTicket(card);
            };
            if (multiplayer) {
                cp::PendingBattleAlertInputs inputs; inputs.local = local;
                inputs.active_mode = inputs.queue_tactical = inputs.multiplayer = inputs.authorized_issuer = true;
                inputs.timeout_ms = 30000; inputs.elapsed_wall_ms = 1000;
                pending->alert = cp::pending_battle_alert_view(pending->conflict, inputs, true, voted ? std::optional(false) : std::nullopt);
                pending->alert->begin_admitted = pending->alert->timeout_due = false; // as the session publishes a land prompt
            }
            eawr::platform::LiveGameFrame frame; frame.latest = session.snapshot(); frame.session_tick = 100;
            frame.pending_conflict = pending; frame.tactical_available = false;
            frame.tactical_refusal = "land tactical provider is unavailable";
            const auto state = view::battle_prompt_state(frame, {local}, local);
            expect(!state.begin_shown && !state.begin_enabled && state.auto_shown && state.auto_enabled == !voted, "a land prompt shows Auto-Resolve and no Begin");
            return view::live_battle_dialog_view(frame, {local}, local, {}, names, false);
        };
        auto invader = project(1);
        invader.solo_pending_retreat = false; // the solo option for space battles is off
        expect(invader.phase == view::BattleDialogPhase::choice && invader.pending_land && invader.land_prompt && !invader.fight_allowed
                && invader.auto_allowed && !invader.single_button && view::battle_auto_enabled(invader, false)
                && view::pending_retreat_visible(invader) && view::pending_retreat_enabled(invader, false),
            "the invader has Auto-Resolve and Call off the attack, whatever the option for space battles says");
        expect(invader.refusal.empty() && view::battle_prompt_notice_key(invader).empty(), "a prompt without a fight never says why it cannot be fought");
        expect(invader.forecast && !invader.forecast_waiting, "#14131: the forecast card opens at the land prompt, solo and in a room");
        expect(view::pending_battle_title(invader, text) == (multiplayer ? "Kamino: TEXT_MP_TACTICAL_LAND_BATTLE_IS_PENDING 29"
                : "KaminoTEXT_TACTICAL_LAND_BATTLE_IS_PENDING"), "the title names the planet and a land battle");
        const auto defender = project(2);
        expect(defender.land_prompt && defender.auto_allowed && !defender.fight_allowed && !view::pending_retreat_visible(defender),
            "the defender has Auto-Resolve alone");
        if (!multiplayer) continue;
        const auto waiting = project(1, {{1, false}});
        expect(waiting.land_prompt && waiting.waiting_for_opponent && !waiting.auto_allowed && !view::pending_retreat_enabled(waiting, false)
                && view::pending_battle_title(waiting, text) == "Kamino: TEXT_WAITING_FOR_OPPONENT 29"
                && view::battle_prompt_notice_key(waiting) == "TEXT_EAWR_BATTLE_LAND_SIDE_CHOSE_AUTO" && waiting.forecast,
            "a side that voted waits for the other one as in space");
    }
}
// #8802: the battle-start line says who fights, who watches and who stays on the map, and lists #8337's joins when given.
void battle_roles_trace() {
    gc::SyntheticGalaxyOptions three; three.players = 3; three.human_sides = 3;
    auto session = checked(gc::GalacticSession::create(gc::synthetic_galaxy(three)));
    eawr::platform::LiveGameFrame frame; frame.latest = session.snapshot(); frame.session_tick = 200;
    auto record = std::make_shared<cp::ConflictRecord>();
    record->id = 70; record->invader = 1; record->defender = 2;
    record->seats = {{{1}, 1}, {{2}, 2}};
    frame.conflict = record;
    view::VoteTrace trace;
    auto lines = trace.observe(frame, {1}, 1, "t");
    expect(lines.size() == 1 && lines[0].find("gc-vote: battle-roles") != std::string::npos
            && lines[0].find("invader=1 defender=2 fighting_seats=1,2 watching_seats=- map_seats=3 joined=-") != std::string::npos,
        "the battle start names the fighting seats and the human seat that stays on the map");
    expect(trace.observe(frame, {1}, 1, "t").empty(), "the roles are logged once per battle");
    auto watched = std::make_shared<cp::ConflictRecord>(*record);
    watched->id = 71; watched->seats.push_back({{3}, 0});
    frame.conflict = watched;
    lines = trace.observe(frame, {1}, 1, "t");
    expect(lines.size() == 1 && lines[0].find("fighting_seats=1,2 watching_seats=3 map_seats=- joined=-") != std::string::npos,
        "a seat bound to no player is listed as watching");
    // D11: a seat of a third faction bound to a fighting side is a joiner, and its join is traced end to end.
    auto joined = std::make_shared<cp::ConflictRecord>(*record);
    joined->id = 72; joined->seats = {{{1}, 1}, {{2}, 2}, {{3}, 1}};
    frame.conflict = joined;
    auto join = std::make_shared<eawr::platform::LiveBattleJoin>();
    join->conflict = 72; join->first_player = 1; join->second_player = 2; join->started_tick = 100; join->deadline_tick = 400;
    join->pending = {{3}};
    frame.battle_join = join; frame.session_tick = 200;
    lines = trace.observe(frame, {3}, 3, "t");
    expect(lines.size() == 2 && lines[0].find("fighting_seats=1,2,3 watching_seats=- map_seats=- joined=3->1") != std::string::npos
            && lines[1].find("join-open") != std::string::npos && lines[1].find("conflict=72 seat=3 player=3") != std::string::npos,
        "the battle start lists the joiner with its side and the join dialog opening follows");
    expect(trace.observe(frame, {3}, 3, "t").empty(), "an open join logs nothing more until it resolves");
    auto resolved = std::make_shared<eawr::platform::LiveBattleJoin>(*join);
    resolved->resolved = true; resolved->pending.clear();
    frame.battle_join = resolved; frame.session_tick = 450;
    lines = trace.observe(frame, {3}, 3, "t");
    expect(lines.size() == 2 && lines[0].find("join-default") != std::string::npos && lines[0].find("side=1") != std::string::npos
            && lines[1].find("join-resolve") != std::string::npos && lines[1].find("seats=1:1,2:2,3:1") != std::string::npos,
        "a join that ran into its deadline logs the default side and every seat's battle player");
    expect(trace.observe(frame, {3}, 3, "t").empty(), "the resolve is logged once");
    frame.battle_join.reset(); frame.session_tick = 200;
    frame.conflict.reset();
    expect(trace.observe(frame, {1}, 1, "t").empty(), "no line when the battle ends");
    frame.conflict = record;
    expect(trace.observe(frame, {1}, 1, "t").size() == 1, "the next battle logs its roles again");
    // The #8337 join seam: dialog open, a click with its chosen side, the deadline default and the resolve per seat.
    expect(view::VoteTrace::join_dialog_open(frame, {1}, 1, 70, "t", 30000).find("join-open") != std::string::npos
            && view::VoteTrace::join_dialog_open(frame, {1}, 1, 70, "t", 30000).find("timeout_ms=30000") != std::string::npos,
        "the join dialog opening is logged with its deadline");
    expect(view::VoteTrace::join_click(frame, {3}, 3, 70, 2, true, "t").find("join-click utc=t tick=200 conflict=70 seat=3 player=3 side=2 dispatched=1 reason=none")
            != std::string::npos
            && view::VoteTrace::join_click(frame, {3}, 3, 70, 2, false, "t", view::BattleClickRefusal::already_sent).find("dispatched=0 reason=already-sent")
            != std::string::npos,
        "a join click is logged with the chosen side, whether it dispatched and why not");
    expect(view::VoteTrace::join_default(frame, {3}, 3, 70, 1, "t").find("join-default") != std::string::npos
            && view::VoteTrace::join_default(frame, {3}, 3, 70, 1, "t").find("side=1") != std::string::npos,
        "the deadline default side is logged");
    expect(view::VoteTrace::join_resolve(frame, {1}, 1, 70, {{{1}, 1}, {{2}, 2}, {{3}, 0}}, "t").find("seats=1:1,2:2,3:0") != std::string::npos
            && view::VoteTrace::join_resolve(frame, {1}, 1, 70, {}, "t").find("seats=-") != std::string::npos,
        "the join resolve lists each seat's battle player");
}
// #9966 (owner 12-08): the bystander's "Choose a side" prompt after its timeout. The session refuses a fighting join from the
// deadline tick on, so the prompt stays up, Join <side> x2 are disabled and give no command, and the third button keeps working.
void join_prompt_times_out() {
    gc::SyntheticGalaxyOptions three; three.players = 3; three.human_sides = 3;
    auto session = checked(gc::GalacticSession::create(gc::synthetic_galaxy(three)));
    eawr::platform::LiveGameFrame frame; frame.latest = session.snapshot();
    auto record = std::make_shared<cp::ConflictRecord>();
    record->id = 72; record->invader = 1; record->defender = 2; record->seats = {{{1}, 1}, {{2}, 2}};
    frame.conflict = record;
    auto join = std::make_shared<eawr::platform::LiveBattleJoin>();
    join->conflict = 72; join->first_player = 1; join->second_player = 2; join->started_tick = 100; join->deadline_tick = 400;
    join->resolved = true; join->ready_resolved = false; join->pending = {{3}}; // a room with the readiness gate: the window outlives the timeout
    frame.battle_join = join;
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Planet"); };
    names.side = [](auto) { return view::BattleDialogSide{}; };
    const auto project = [&](std::uint64_t tick) { frame.session_tick = tick; return view::live_battle_dialog_view(frame, {3}, 3, {}, names); };
    const auto sent = [](const view::BattleDialogView& dialog, view::BattleChoice choice) { return view::battle_join_enabled(dialog, false, choice); };
    // Before the deadline: both join buttons and the stay-out button work.
    auto open = project(399);
    expect(open.join && !open.join_closed && open.join_allowed && sent(open, view::BattleChoice::join_first)
            && sent(open, view::BattleChoice::join_second) && sent(open, view::BattleChoice::stay_out)
            && view::battle_prompt_notice_key(open).empty(),
        "join timeout: before the deadline tick every choice works and no notice shows");
    // At the deadline tick (the tick the session refuses on) and after it: the prompt stays, the two join buttons are dead.
    for (const std::uint64_t tick : {400ULL, 401ULL, 5000ULL}) {
        const auto late = project(tick);
        expect(late.join && late.phase == view::BattleDialogPhase::choice && late.join_closed && late.join_allowed && !late.join_sides_allowed,
            "join timeout: at and after the deadline tick the prompt stays up");
        expect(!sent(late, view::BattleChoice::join_first) && !sent(late, view::BattleChoice::join_second),
            "join timeout: Join Rebel / Join Empire are disabled and send no command");
        expect(sent(late, view::BattleChoice::stay_out) && !view::battle_join_enabled(late, true, view::BattleChoice::stay_out),
            "join timeout: the third button keeps working until the battle starts");
        expect(view::battle_prompt_notice_key(late) == "TEXT_EAWR_BATTLE_JOIN_TIME_UP", "join timeout: the prompt says time is up");
    }
    // #10803: a retained result of an earlier battle must not freeze the join view: it is projected every time.
    {
        eawr::platform::LiveGameFrame later = frame;
        auto outcome = std::make_shared<eawr::platform::LiveAutoResolveOutcome>(); outcome->result.conflict = 5;
        later.auto_resolve_outcome = outcome;
        view::LiveBattleSummaryPublication publication;
        expect(!publication.reuse(later, {3}, 3, {}, 0) && !publication.reuse(later, {3}, 3, {}, 0),
            "a seat with a join to choose never reuses an earlier battle's summary projection");
        later.battle_join.reset();
        expect(!publication.reuse(later, {3}, 3, {}, 0) && publication.reuse(later, {3}, 3, {}, 0),
            "without a join the summary projection is retained");
    }
    // A seat with nothing to choose (a fighter waiting) has no buttons, so nothing to close.
    frame.battle_join = join; frame.session_tick = 450;
    const auto waiting = view::live_battle_dialog_view(frame, {1}, 1, {}, names);
    expect(!waiting.join_closed && view::battle_prompt_notice_key(waiting).empty(), "join timeout: a waiting fighter's panel is unchanged");
}
// #12690: from the accepted Begin until the battle view is up, the galaxy map of a seat that is going into the battle takes no
// input. Everything before that, every seat outside the fight and a load that failed keep the map open.
void battle_load_closes_the_map() {
    gc::SyntheticGalaxyOptions three; three.players = 3; three.human_sides = 3; // seats 1..3 are the humans of players 1..3
    auto session = checked(gc::GalacticSession::create(gc::synthetic_galaxy(three)));
    eawr::platform::LiveGameFrame frame; frame.latest = session.snapshot();
    const auto closed = [&](const unsigned seat, const bool on_map = false, const eawr::sim::EntityId failed = 0) {
        return view::battle_load_closes_galaxy(frame, {seat}, on_map, failed);
    };
    expect(!closed(1), "battle load: a galaxy without a battle is open");
    const auto publish = [&](const cp::ConflictRoute route, const bool ready, const bool zoom, std::vector<std::pair<gc::PlayerId, bool>> votes) {
        auto pending = std::make_shared<cp::PendingConflictView>();
        pending->conflict.id = 70; pending->conflict.planet = 2; pending->conflict.invader = 1; pending->conflict.defender = 2;
        pending->arbitration.route = route; pending->choice_ready = ready; pending->zoom_wait = zoom; pending->votes = std::move(votes);
        frame.pending_conflict = pending;
    };
    using Route = cp::ConflictRoute;
    publish(Route::pending_tactical, false, false, {});
    expect(!closed(1), "battle load: an announced battle leaves the map open");
    publish(Route::pending_tactical, true, false, {});
    expect(!closed(1), "battle load: an open prompt leaves the map open");
    publish(Route::tactical, false, false, {});
    expect(!closed(1), "battle load: an announced battle without a prompt may wait for the player's own pause, so the map stays open");
    publish(Route::pending_tactical, true, false, {{1, true}});
    expect(!closed(1), "battle load: a refused Begin opens the prompt and the map again");
    publish(Route::vote, true, false, {{1, true}});
    expect(!closed(1) && !closed(2), "battle load: a side that waits for the other side's vote keeps its map");
    publish(Route::instant_auto, false, false, {{1, false}});
    expect(!closed(1), "battle load: an auto-resolve loads no battle");
    publish(Route::tactical, false, true, {{1, true}});
    expect(closed(1) && closed(2), "battle load: the camera flight after Begin closes the map of the fighting seats");
    publish(Route::tactical, false, false, {{1, true}});
    expect(closed(1) && closed(2) && !closed(3) && !closed(9), "battle load: the set-up closes it too, and only for the seats in the fight");

    frame.pending_conflict.reset();
    auto record = std::make_shared<cp::ConflictRecord>();
    record->id = 70; record->planet = 2; record->invader = 1; record->defender = 2; record->seats = {{{1}, 1}, {{2}, 2}, {{3}, 0}};
    frame.conflict = record;
    expect(closed(1) && closed(2) && !closed(3), "battle load: the loading battle closes the map of its seats, a seat that stays out plays on");
    expect(!closed(1, false, 70) && closed(1, false, 69), "battle load: a battle whose view failed opens the map, another battle's failure does not");
    auto join = std::make_shared<eawr::platform::LiveBattleJoin>();
    join->conflict = 70; join->first_player = 1; join->second_player = 2; join->pending = {{3}};
    frame.battle_join = join;
    expect(!closed(1) && !closed(2) && !closed(3), "battle load: nobody loads while a side can still be joined");
    frame.battle_join.reset(); frame.conflict.reset();
    expect(!closed(1), "battle load: the map is open after the battle");

    // The gate itself: everything stops at a closed map, but the loading screen and an open window keep their own input.
    using Gate = view::BattleLoadGate;
    static_assert(Gate{true, false, false}.takes(false) && !Gate{false, false, false}.takes(false));
    static_assert(!Gate{true, true, false}.takes(false) && !Gate{true, false, true}.takes(false));
    static_assert(!Gate{true, false, false}.takes(true), "a button pressed before the gate closed is let go");
}
// #12690: the same rule on a real session with a presentation seat: Begin, the camera flight, the running child, no gap between.
void battle_load_closes_the_map_live() {
    namespace platform = eawr::platform;
    using namespace std::chrono_literals;
    auto initial = gc::synthetic_galaxy({7, 2, 2, 1, 1, true});
    initial.seats[1].kind = gc::SeatKind::ai; initial.seats[1].human_side_id = 0; // one human side: Begin needs no second vote
    auto services = std::make_shared<platform::CampaignServiceConfiguration>();
    cp::ConflictRecord entry;
    services->configure = [&](auto& game) {
        entry.id = game.galaxy().next_entity_id(); entry.planet = initial.planets.front().id;
        entry.invader = 1; entry.defender = 2;
        entry.tactical.content_identity = initial.content_identity;
        entry.tactical.first_free_entity_id = entry.id + 1;
        entry.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
        entry.seats = {{{1}, 1}, {{2}, 2}};
        game.set_conflict_service([](const auto&, const auto&, auto) {
            return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({});
        }, [](const auto&) { return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({}); }, {}, cp::ScriptRequirement::none);
        return game.queue_conflict(entry, {cp::ConflictRoute::pending_tactical, false});
    };
    platform::LiveGameSession::Options options;
    options.pacing = platform::LiveGameSession::Pacing::driven; options.services = services; options.interactive_seat = {1};
    auto live = checked(platform::LiveGameSession::start(initial, options));
    const auto step = [&](const std::uint64_t tick) {
        live->advance_to(tick);
        expect(live->wait_for(tick, 5s), "battle load: tick " + std::to_string(tick) + " is published");
        return live->frame({1});
    };
    const auto closed = [](const platform::LiveGameFrame& frame) { return view::battle_load_closes_galaxy(frame, {1}); };
    static_cast<void>(step(1));
    const auto prompt = step(2);
    const auto begin = platform::battle_choice_order(prompt, {1}, entry.id, true);
    expect(begin && !closed(prompt), "battle load: the live prompt leaves the map open");
    if (!begin) { live->stop(); return; }
    live->submit(*begin);
    const auto flight = step(3);
    expect(flight.pending_conflict && flight.pending_conflict->zoom_wait && !live->loading({1}) && closed(flight),
        "battle load: the map is closed as soon as Begin is accepted, before anything is loading");
    live->submit(platform::LiveGameOrder{{1}, gc::ConflictZoomDone{entry.id}, {}});
    const auto child = step(4);
    expect(!child.pending_conflict && child.conflict && child.battle && closed(child), "battle load: it stays closed when the battle takes over");
    live->stop();
    expect(!live->failure(), "battle load: the live fixture stops cleanly");
}
int case_galactic_live_battle_dialog_tests() {
    try { retained_results_drain(); joiner_reads_side_summary(); saved_auto_summary_roundtrip(); live_retained_results_drain(); campaign_seats(); bounty_mapping(); publication(); vote_trace(); prompt_refusals(); land_prompt_projection(); battle_roles_trace(); join_prompt_times_out(); uninvolved_conflict_lifecycle(); linked_start_opens_no_prompt(); battle_load_closes_the_map(); battle_load_closes_the_map_live(); }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
