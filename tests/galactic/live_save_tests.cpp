#include <cstddef>
#include <cstdint>
#include <exception>
#include <ios>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/sim/galactic/offer_pool.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "../../apps/viewer/src/galactic/campaign_seed.hpp"
#include "../../apps/viewer/src/galactic/save_input.hpp"
#include "../../apps/viewer/src/galactic/save_dialog_model.hpp"
#include "../../src/platform/galactic/live_save_transport.hpp"
#include "../../src/platform/galactic/save_names.hpp"
#include "eawr/script/program_identity.hpp"
#include "eawr/vfs/vfs.hpp"

#include <chrono>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <span>
#include <stdexcept>

namespace {
using namespace galactic_test;
namespace platform = eawr::platform;
namespace campaign = eawr::campaign;
namespace tactical = eawr::sim::tactical;
using Fixed = eawr::sim::math::Fixed;
using namespace std::chrono_literals;
void save_input_contract() {
    using namespace eawr::viewer::galactic;
    const SaveInputProfile profile;
    expect(save_input_action(profile, "F6", true, false, false) == SaveInputAction::quick_save
        && save_input_action(profile, "F5", true, false, false) == SaveInputAction::quick_load,
        "WGS-97 observed profile routes F6 save and F5 load");
    expect(save_input_action({"F8", "F9"}, "F8", true, false, false) == SaveInputAction::quick_save
        && save_input_action({"F8", "F9"}, "F5", true, false, false) == SaveInputAction::none,
        "quick routes follow the configured profile rather than fixed physical keys");
    for (const auto action : {save_input_action(profile, "F6", false, false, false),
        save_input_action(profile, "F6", true, true, false), save_input_action(profile, "F6", true, false, true),
        save_input_action(profile, "Ctrl+F6", true, false, false), save_input_action({"", ""}, "F6", true, false, false)})
        expect(action == SaveInputAction::none, "release/repeat/Meta/modifier/unbound bindings do not issue quick input");
    expect(save_input_action({"Ctrl+S", "F5"}, "Ctrl+S", true, false, false) == SaveInputAction::quick_save
        && save_input_action({"F6", "F6"}, "F6", true, false, false) == SaveInputAction::quick_save,
        "a chord with its modifier binds; a shared chord goes to the save, the lower key-map index (KM-S5)");
    expect(cinematic_drops_input(true, false, false) && cinematic_drops_input(false, true, false),
        "SK-ARR-06/RP-12: Escape and the quick keys do not reach the save layer during the arrival or the retreat cinematic");
    expect(!cinematic_drops_input(true, false, true) && !cinematic_drops_input(false, true, true)
        && !cinematic_drops_input(false, false, false), "an open menu and ordinary play keep their input");
    expect(save_menu_enabled({}).open && save_menu_enabled({}).save && save_menu_enabled({}).load,
        "WGS-152 solo galaxy admits Escape/save/load");
    for (auto member : {&SaveMenuAdmission::cinematic, &SaveMenuAdmission::letterbox,
        &SaveMenuAdmission::tutorial, &SaveMenuAdmission::multiplayer_skirmish}) {
        SaveMenuAdmission facts; facts.*member = true; const auto menu = save_menu_enabled(facts);
        expect(!menu.save && !menu.load, "each WGS-152 both-entry gate works independently");
    }
    SaveMenuAdmission child; child.tactical = true;
    expect(save_menu_enabled(child).save && save_menu_enabled(child).load,
        "active solo tactical is not a general refusal");
    SaveMenuAdmission pending; pending.pending_battle = true;
    expect(save_menu_enabled(pending).open && save_menu_enabled(pending).save && save_menu_enabled(pending).load,
        "WGS-P01 pending choice/progress allows both manual recovery routes");
    pending.tactical = true;
    expect(save_menu_enabled(pending).save && save_menu_enabled(pending).load,
        "WGS-P01 pending and tactical publications together still allow solo recovery");
    child.multiplayer_campaign = true;
    expect(!save_menu_enabled(child).save && !save_menu_enabled(child).load, "multiplayer child refuses both");
    child.tactical = false;
    expect(save_menu_enabled(child).save && !save_menu_enabled(child).load, "multiplayer galaxy refuses only load");
    // #8807: leaving a match writes the quit autosave only in a plain single-player galaxy; a co-op preview, a network match
    // (its autosave would wait for a barrier with every other peer) and a tactical child leave without one.
    expect(quit_writes_autosave(false, false, false), "single-player quit writes the reserved autosave");
    expect(!quit_writes_autosave(true, false, false) && !quit_writes_autosave(false, true, false)
        && !quit_writes_autosave(true, true, false) && !quit_writes_autosave(false, false, true)
        && !quit_writes_autosave(false, true, true), "co-op preview, network match and tactical quits write no autosave");
    // #8807, #8954: a multiplayer save gives up after the patience limit without progress, never earlier, never in single player.
    constexpr std::int64_t clicked = 5000;
    const auto waiting = [&] { MultiplayerSaveWait wait; wait.start(clicked, 40); return wait; };
    {
        auto wait = waiting();
        expect(!wait.expired(true, clicked, 40, false, false) && !wait.expired(true, clicked + multiplayer_save_patience_ms - 1, 40, false, false)
            && wait.expired(true, clicked + multiplayer_save_patience_ms, 40, false, false), "a save nothing comes of ends at the limit");
        expect(!waiting().expired(false, clicked + multiplayer_save_cap_ms * 10, 40, false, false), "a single-player save is never given up on");
    }
    {   // A player known to be missing: the Saving window makes room for the disconnect dialog, which opens after more than 3 s.
        static_assert(multiplayer_save_missing_ms <= 3000);
        auto wait = waiting();
        expect(!wait.expired(true, clicked + 20'000, 40, false, false) && wait.expired(true, clicked + 20'016, 40, false, true),
            "a standstill ends the wait the moment the player counts as missing");
        wait = waiting();
        expect(!wait.expired(true, clicked, 40, false, true) && wait.expired(true, clicked + multiplayer_save_missing_ms, 40, false, true),
            "a save asked for while a player is missing ends right away");
        wait = waiting();
        expect(!wait.expired(true, clicked + 40'000, 40, true, true) && !wait.expired(true, clicked + 40'016, 40, false, true),
            "a barrier that closed this moment still gets its result out");
        expect(!waiting().expired(false, clicked + 90'000, 40, false, true), "nobody is missing in a single-player game");
    }
    {   // The two-player save of 82 MB: 15.8 s of capture on one PC, then 16.8 s on the other, with the barrier open all the time.
        auto wait = waiting(); bool gave_up = false;
        for (std::int64_t at = 0; at <= 32'600; at += 16) gave_up = gave_up || wait.expired(true, clicked + at, 43, true, false);
        expect(!gave_up, "a big save is not given up on while the players capture it");
        for (std::int64_t at = 32'600; at <= 200'000; at += 16) gave_up = gave_up || wait.expired(true, clicked + at, 43, true, false);
        expect(!gave_up, "an open barrier counts as progress for as long as the match keeps it open");
    }
    {   // A save asked for during a legitimate stall of 55 s: the match stands still, goes on, and the save is agreed.
        auto wait = waiting();
        expect(!wait.expired(true, clicked + 55'000, 40, false, false) && !wait.expired(true, clicked + 56'000, 41, false, false)
            && !wait.expired(true, clicked + 56'000 + multiplayer_save_patience_ms - 1, 41, false, false)
            && wait.expired(true, clicked + 56'000 + multiplayer_save_patience_ms, 41, false, false), "a completed tick starts the limit again");
    }
    {   // Progress without an end is bounded too.
        auto wait = waiting(); std::int64_t at = 0;
        while (at < 2 * multiplayer_save_cap_ms && !wait.expired(true, clicked + at, 40 + static_cast<std::uint64_t>(at), at % 2000 == 0, false)) at += 1000;
        expect(at == multiplayer_save_cap_ms, "a wait that progresses for ever ends at the cap");
    }
    // #8889: a deliberate leave of a running network match sends SeatLeave first, for at most the bound; nothing else does.
    expect(leave_signal_due(true, LeaveMatchPhase::active), "a running network match tells the others");
    expect(!leave_signal_due(true, LeaveMatchPhase::connecting) && !leave_signal_due(true, LeaveMatchPhase::ended)
        && !leave_signal_due(true, LeaveMatchPhase::none), "a match that has not started, has ended or is absent sends nothing");
    expect(!leave_signal_due(false, LeaveMatchPhase::active), "a single-player game has no one to tell");
    expect(!leave_signal_expired(0) && !leave_signal_expired(leave_signal_bound_ms - 1), "the leave wait runs up to the bound");
    expect(leave_signal_expired(leave_signal_bound_ms) && leave_signal_expired(60000), "and is over at the bound");
    expect(leave_signal_bound_ms == 750, "the bound is 750 ms");
    {   // #8972: closing a match submits the leave once, before it waits, and stops waiting when it was sent or the bound passed.
        std::string calls; std::int64_t clock = 90'000, settles_at = 0;
        const auto leave = [&](const bool network, const LeaveMatchPhase phase, const std::int64_t sent_after) {
            calls.clear(); const auto began = clock; settles_at = clock + sent_after;
            signal_leave(network, phase, [&] { calls += 'S'; }, [&] { if (calls.back() != '?') calls += '?'; return clock >= settles_at; },
                [&] { return clock; }, [&](const std::int64_t ms) { clock += ms; });
            return clock - began;
        };
        expect(leave(true, LeaveMatchPhase::active, 0) == 0 && calls == "S?", "a leave that is sent at once holds nothing");
        expect(leave(true, LeaveMatchPhase::active, 40) == 40 && calls == "S?", "the wait ends when the leave was sent");
        expect(leave(true, LeaveMatchPhase::active, 60'000) == leave_signal_bound_ms && calls == "S?",
            "a leave that is never sent holds the close for the bound only");
        for (const auto phase : {LeaveMatchPhase::none, LeaveMatchPhase::connecting, LeaveMatchPhase::ended})
            expect(leave(true, phase, 60'000) == 0 && calls.empty(), "without a running match nothing is sent and nothing waits");
        expect(leave(false, LeaveMatchPhase::active, 60'000) == 0 && calls.empty(), "single player sends nothing and does not wait");
    }
    expect(!save_menu_enabled({true}).open, "cinematic blocks Escape activation");
    expect(selected_save_overwrite("Alpha", "Alpha") && !selected_save_overwrite("alpha", "Alpha")
        && !selected_save_overwrite("", "Alpha"), "WGS-157 selected description comparison is exact");
    expect(reserved_save_name("[AutoSave]") && reserved_save_name("[QuickSave]")
        && !reserved_save_name("[Quick Save]"), "reserved description identities are exact");
    expect(save_list_key("[AutoSave]", 2026, 10, 10, 12, 0, 0) == 0
        && save_list_key("[QuickSave]", 2026, 10, 10, 12, 0, 0) == 1,
        "WGS-156 reserved keys do not depend on file time");
    expect(save_list_key("A", 2026, 10, 10, 12, 0, 1) < save_list_key("B", 2026, 10, 10, 12, 0, 0)
        && save_list_key("A", 2026, 10, 10, 12, 0, 0) == save_list_key("B", 2026, 10, 10, 12, 0, 0),
        "ordinary newest first and equal-time rows have no filename key");

}
using eawr::testing::result_diagnostic::take;
galactic::GalacticSetup setup() {
    galactic::SyntheticGalaxyOptions spec; spec.planets = 8; spec.players = 2;
    spec.fleets_per_player = 1; spec.members_per_fleet = 2; spec.debug_commands = true;
    auto result = galactic::synthetic_galaxy(spec);
    result.seats[1].kind = galactic::SeatKind::ai; result.seats[1].human_side_id = 0;
    return result;
}
platform::LiveGameSession::Options options(std::size_t workers, const std::string& directory) {
    platform::LiveGameSession::Options value;
    value.workers = workers; value.pacing = platform::LiveGameSession::Pacing::driven;
    value.saves.directory = directory; return value;
}
void retained_invasion_input() {
    const auto initial = setup();
    platform::save_detail::Input input;
    // GCMP-04: a deferred invasion acceptance is an ordinary typed order; no side metadata carries it.
    input.orders = {{{1}, galactic::InvasionAccept{90}, 5}, {{1}, galactic::ResumeGalaxy{}, 6}};
    auto section = take(platform::save_detail::encode_input(initial, 4, input));
    expect(section.version == 3, "the live-input section is version 3 (invasion intent metadata retired)");
    eawr::checkpoint::Checkpoint saved;
    saved.header.identities = eawr::checkpoint::game_identities(initial);
    saved.header.seed = initial.seed; saved.header.completed_tick = 4;
    saved.sections.push_back(section);
    const auto restored = take(platform::save_detail::decode_input(saved));
    expect(restored.orders.size() == 2 && restored.orders[0].tick == 5
        && restored.orders[0].payload == galactic::CommandPayload{galactic::InvasionAccept{90}}
        && restored.orders[1].payload == galactic::CommandPayload{galactic::ResumeGalaxy{}},
        "saved deferred invasion acceptance round-trips as its typed command beside ordinary input");
    saved.sections.front().bytes.pop_back();
    expect(!platform::save_detail::decode_input(saved), "a truncated deferred-order blob refuses the save");
    // Version 4: the recordings reference the checkpoint's own offer pool, which the container must carry.
    galactic::OfferPool pool;
    auto pooled = take(platform::save_detail::encode_input(initial, 4, input, &pool));
    expect(pooled.version == 4, "a pooled live-input section is version 4");
    auto recording = galactic::GalacticReplay{initial, 4, {}};
    recording.setup.interactive_seat = {1};
    recording.native_effects.push_back({2, 1, galactic::NativeEffectPhase::barrier,
        galactic::NativeEffectKind::production, {7}});
    auto windows = take(platform::save_detail::input_windows(4, input));
    const auto canonical = take(galactic::write_replay(recording, &pool));
    std::vector<std::uint8_t> standalone;
    expect(take(galactic::write_replay(recording, &pool, &standalone, windows, initial.interactive_seat)) == canonical
        && standalone == take(galactic::write_replay(recording)), "sharing preserves both primary encodings");
    expect(take(platform::save_detail::input_section_from(windows, true)).bytes == pooled.bytes,
        "queued windows keep their own ticks, seat and commands without inheriting the capture journal");
    // The writer's API accepts one setup snapshot, so later changes to its source cannot leak into either window.
    auto live_setup = initial;
    auto snapshot = galactic::GalacticReplay{live_setup, 4, {}};
    ++live_setup.seed;
    auto snapshot_windows = take(platform::save_detail::input_windows(4, input));
    take(galactic::write_replay(snapshot, nullptr, nullptr, snapshot_windows, live_setup.interactive_seat));
    for (const auto& window : snapshot_windows) {
        const auto decoded = take(galactic::parse_replay(window.encoded));
        expect(decoded.setup.seed == snapshot.setup.seed && decoded.setup.seed != live_setup.seed,
            "both windows use the recorded non-seat setup, even if its source changes");
    }
    auto fresh_windows = take(platform::save_detail::input_windows(4, input));
    take(galactic::write_replay({live_setup, 4, {}}, nullptr, nullptr, fresh_windows, live_setup.interactive_seat));
    for (const auto& window : fresh_windows)
        expect(take(galactic::parse_replay(window.encoded)).setup.seed == live_setup.seed,
            "a fresh recording uses the changed non-seat setup");
    windows[0].final_tick_count = 5;
    expect(!galactic::write_replay(recording, &pool, nullptr, windows, initial.interactive_seat),
        "a shared setup still refuses a command on or past its own window frontier");
    input.orders.front().tick = 3;
    expect(!platform::save_detail::input_windows(4, input), "a command before the save frontier is rejected");
    eawr::checkpoint::Checkpoint with_pool;
    with_pool.header = saved.header;
    with_pool.sections.push_back({static_cast<std::uint16_t>(eawr::checkpoint::SectionId::offer_pool), eawr::checkpoint::galaxy_section_version, true, pool.encode()});
    with_pool.sections.push_back(pooled);
    expect(take(platform::save_detail::decode_input(with_pool)).orders.size() == 2, "a pooled live-input section reads back against the container's pool");
    eawr::checkpoint::Checkpoint without_pool;
    without_pool.header = saved.header; without_pool.sections.push_back(pooled);
    expect(!platform::save_detail::decode_input(without_pool), "a pooled live-input section without the container's pool refuses the save");
}
std::uint64_t save(platform::LiveGameSession& live, std::string name, bool quick = false,
    bool wait_before_poll = false) {
    // A paused owner may service the save as soon as request_save wakes it.
    // Fix the expected frontier before admission, while the driven owner is idle.
    const auto target = live.completed_tick() + 1;
    platform::LiveSaveRequest request; request.seat = {1}; request.name = std::move(name); request.overwrite = true;
    request.quick = quick;
    request.presentation_hints = {7, 9};
    const auto token = live.request_save(std::move(request));
    if (wait_before_poll) {
        expect(live.wait_save(token, 5s), "paused save completes before the caller polls");
        expect(live.completed_tick() == target, "completed paused save publishes its admitted frontier");
    }
    const auto immediate = live.terminal_save_outcome(token);
    expect(!live.terminal_save_outcome(0) && (!immediate || (immediate->phase != platform::LiveSavePhase::requested
        && immediate->phase != platform::LiveSavePhase::captured)),
        "poll exposes only terminal outcomes, including when the live worker completes immediately");
    live.advance_to(target);
    expect(live.wait_for(target, 5s) && live.wait_save(token, 5s), "save reaches actual disk completion");
    const auto terminal = live.terminal_save_outcome(token);
    expect(terminal && terminal->token == token && terminal->phase == platform::LiveSavePhase::completed,
        "terminal poll returns actual completed publication");
    expect(terminal && terminal->published_off_capture_thread,
        "checkpoint encoding, compression and disk publication run off the game thread that captured the save");
    const auto outcomes = live.save_outcomes();
    const auto found = std::find_if(outcomes.begin(), outcomes.end(), [token](const auto& row) { return row.token == token; });
    expect(found != outcomes.end() && found->phase == platform::LiveSavePhase::completed
        && found->completed_tick == target, "save outcome separates capture from completed file");
    return token;
}
// #9031: a galactic speed set from an Options step is part of the saved clock: a restored game runs at the saved speed.
void speed_step_roundtrip(std::size_t workers, const std::string& directory) {
    auto initial = setup(); auto live = take(platform::LiveGameSession::start(initial, options(workers, directory)));
    live->advance_to(2); expect(live->wait_for(2, 5s), "live galaxy reaches the speed order boundary");
    live->set_galactic_speed_step({1}, 4);
    live->advance_to(4); expect(live->wait_for(4, 5s), "the speed step order executes");
    expect(live->frame().latest->clock().strategic_speed == platform::galactic_speed_step_factor(4)
        && platform::galactic_speed_step_factor(4).raw() == 2 * Fixed::scale, "step 4 is the 2x galactic speed");
    (void)save(*live, "speed-step");
    auto prepared = take(live->prepare_load("speed-step", false));
    auto restored = take(platform::LiveGameSession::start(std::move(prepared), options(workers, directory)));
    expect(restored->frame().latest->clock().strategic_speed == platform::galactic_speed_step_factor(4),
        "a restored game keeps the saved galactic speed");
    live->stop(); restored->stop();
}
// #10153 (CGS-28): which seed a local campaign start uses.
void campaign_seed_choice() {
    using eawr::viewer::galactic::local_campaign_seed;
    std::uint64_t draws{};
    const auto draw = [&draws] { return std::uint64_t{1000} + ++draws; };
    const auto first = local_campaign_seed({}, draw), second = local_campaign_seed({}, draw);
    expect(first == 1001 && second == 1002 && draws == 2, "each new campaign draws once");
    expect(local_campaign_seed({std::uint64_t{0}, std::uint64_t{7}, true, true}, draw) == 0
        && local_campaign_seed({std::uint64_t{5}, std::nullopt, false, false}, draw) == 5, "a restore uses the saved seed, also 0");
    expect(local_campaign_seed({std::nullopt, std::uint64_t{37}, false, false}, draw) == 37
        && local_campaign_seed({std::nullopt, std::uint64_t{37}, true, true}, draw) == 37, "a requested seed is kept");
    expect(local_campaign_seed({std::nullopt, std::nullopt, true, true}, draw) == 1, "the all-AI proof keeps seed 1");
    expect(local_campaign_seed({std::nullopt, std::nullopt, false, true}, draw) == 0, "a capture or fixture run keeps seed 0");
    expect(draws == 2, "no fixed or restored start draws");
}
// #10153 (CGS-30): a load keeps the saved seed. The services hold their campaign's seed, so a save of the same campaign
// started from another seed asks for services for the saved one; the same seed, or another campaign, does not.
void seed_restore(std::size_t workers, const std::string& directory) {
    using Configuration = platform::CampaignServiceConfiguration;
    using Services = eawr::core::Result<std::shared_ptr<const Configuration>>;
    std::vector<std::uint64_t> asked;
    bool refuse{};
    std::function<std::shared_ptr<const Configuration>(std::uint64_t)> services_for = [&](const std::uint64_t seed) {
        auto services = std::make_shared<Configuration>();
        services->seed = seed;
        services->for_seed = [&](const std::uint64_t wanted, const std::span<const std::uint8_t> bytes) -> Services {
            asked.push_back(wanted);
            expect(!bytes.empty(), "the reseed sees the save it prepares for");
            if (refuse) {
                eawr::core::Diagnostic error; error.code = "EAWR-SAVE-0104"; error.message = "no services for this seed";
                return Services::failure(error);
            }
            return Services::success(services_for(wanted));
        };
        return std::shared_ptr<const Configuration>(services);
    };
    const auto start = [&](const std::uint64_t seed) {
        auto initial = setup(); initial.seed = seed;
        auto value = options(workers, directory); value.services = services_for(seed);
        return take(platform::LiveGameSession::start(initial, value));
    };
    for (const std::uint64_t seed : {std::uint64_t{0x9E3779B9U}, std::uint64_t{0}}) {
        // Seed 0 is every single-player campaign saved before new campaigns drew one.
        const std::string name = seed == 0 ? "seed-old" : "seed-new";
        const std::uint64_t other_seed = 4242;
        asked.clear();
        auto live = start(seed);
        live->advance_to(4); expect(live->wait_for(4, 5s), "seeded galaxy reaches the save boundary");
        (void)save(*live, name);
        const auto barrier = live->completed_tick();
        expect(take(platform::read_save_slot(directory, name)).seed == seed, "the save slot publishes the header seed");
        auto same = take(live->prepare_load(name, false));
        expect(asked.empty(), "the running campaign's own seed needs no new services");

        auto other = start(other_seed);
        other->advance_to(barrier); expect(other->wait_for(barrier, 5s), "another campaign of the same setup runs");
        refuse = true;
        const auto before = other->frame().latest;
        expect(!other->prepare_load(name, false) && other->frame().latest == before && !other->failure(),
            "a failed reseed refuses the load and keeps the running campaign");
        refuse = false; asked.clear();
        auto restored = take(platform::LiveGameSession::start(take(other->prepare_load(name, false)), options(workers, directory)));
        expect(asked == std::vector<std::uint64_t>{seed}, "another run's save asks once for services for its seed");
        expect(restored->record().setup.seed == seed && restored->completed_tick() == barrier
            && restored->frame().latest->sha256() == live->frame().latest->sha256(), "the load keeps the saved seed, with no redraw");
        auto again = take(restored->prepare_load(name, false));
        expect(asked.size() == 1 && again->state_sha256() == same->state_sha256(), "the loaded game's services are seeded as it is");

        const auto end = barrier + 10;
        for (auto* owner : {live.get(), restored.get(), other.get()}) {
            owner->advance_to(end); expect(owner->wait_for(end, 5s), "continuation runs");
        }
        live->stop(); restored->stop(); other->stop();
        const auto whole = live->tick_hashes(), loaded = restored->tick_hashes(), foreign = other->tick_hashes();
        expect(std::vector<std::string>(whole.begin() + static_cast<std::ptrdiff_t>(barrier), whole.end()) == loaded,
            "the run that saved and loaded keeps the hashes of the run that did not");
        expect(foreign.back() != whole.back(), "the state hash covers the seed");
        expect(restored->record().setup.seed == seed, "the continued recording carries the seed");
    }
    auto foreign_setup = setup(); foreign_setup.content_identity[0] ^= 1; foreign_setup.seed = 4242;
    auto foreign_options = options(workers, directory); foreign_options.services = services_for(4242);
    auto foreign = take(platform::LiveGameSession::start(foreign_setup, foreign_options));
    asked.clear();
    expect(!foreign->prepare_load("seed-new", false) && asked.empty(), "another campaign's save is refused without preparing");
    foreign->stop();
}
void galaxy_roundtrip(std::size_t workers, const std::string& directory) {
    auto initial = setup(); auto live = take(platform::LiveGameSession::start(initial, options(workers, directory)));
    live->advance_to(4); expect(live->wait_for(4, 5s), "live galaxy reaches save boundary");
    live->submit(platform::LiveGameOrder{{1}, galactic::DebugSetPlanetOwner{initial.planets[1].id, 2}, 9});
    live->submit(galactic::GameCommand{{11, {2}, 20}, galactic::SetSpeed{false, Fixed::from_raw(2 * Fixed::scale)}});
    expect(!live->save_menu_facts().pending_battle && !live->save_menu_facts().tactical,
        "idle admission copies only session-owned mode facts");
    (void)save(*live, "galaxy"); const auto barrier = live->completed_tick();
    auto prepared = take(live->prepare_load("galaxy", false));
    expect(prepared->completed_tick() == barrier && prepared->presentation_hints() == std::vector<std::uint8_t>({7, 9}),
        "opaque prepared owner retains completed frontier and optional hints");
    auto restored = take(platform::LiveGameSession::start(std::move(prepared), options(workers, directory)));
    expect(restored->completed_tick() == barrier && restored->frame().latest->sha256() == live->frame().latest->sha256(),
        "first restored live frame is the saved galaxy, without startup or a tick-zero publication");
    for (auto* owner : {live.get(), restored.get()}) {
        owner->submit(platform::LiveGameOrder{{1}, galactic::DebugSetPlanetOwner{initial.planets[2].id, 2}, {}});
        owner->advance_to(14); expect(owner->wait_for(14, 5s), "continued input runs after runtime restore"); owner->stop();
    }
    const auto a = live->tick_hashes(), b = restored->tick_hashes();
    expect(std::vector<std::string>(a.begin() + static_cast<std::ptrdiff_t>(barrier), a.end()) == b,
        "continued hashes preserve held future input and deferred seat sequences");
    expect(live->record().commands == restored->record().commands && restored->rejected_orders().empty(),
        "restored live command keys equal uninterrupted keys");
    const auto lifetime = live->lifetime(); const auto before = live->frame().latest;
    { std::ofstream damaged(std::filesystem::path(directory) / "corrupt.eawrsave", std::ios::binary); damaged << "corrupt"; }
    expect(!live->prepare_load("corrupt") && !live->prepare_load("missing")
        && !lifetime.expired() && live->frame().latest == before, "bad/missing load preserves original owner/publication");
    auto other = initial; other.content_identity[0] ^= 1;
    auto wrong = take(platform::LiveGameSession::start(other, options(workers, directory)));
    expect(!wrong->prepare_load("galaxy") && wrong->completed_tick() == 0, "wrong identity refuses without replacement");
    wrong->stop();
    const auto slots = take(live->save_slots());
    expect(std::any_of(slots.begin(), slots.end(), [barrier](const auto& row) { return row.name == "galaxy" && row.description == "galaxy" && row.last_write_seconds.has_value()
        && row.completed_tick == barrier && !row.diagnostic; }),
        "save list metadata describes the completed file");
    expect(!live->delete_save("../galaxy") && !live->prepare_load("../galaxy"), "repository forbids paths as slot names");
    expect(bool(live->delete_save("corrupt")), "delete removes only the selected slot");
}
void discovery_roundtrip(std::size_t workers, const std::string& directory) {
    for (const bool paused : {false, true}) {
        auto initial = setup();
        auto& observer = initial.observer.emplace(); observer.human_observers = {1}; observer.solo_reference_human = 1;
        observer.reveal_delay_seconds = take(Fixed::from_decimal("0.5"));
        for (const auto& player : initial.players) {
            galactic::ObserverPlayer row; row.player = player.player_id; row.ai = row.player != 1;
            row.allies = {row.player}; row.default_intelligence = galactic::bit(galactic::Intelligence::ownership);
            observer.players.push_back(row);
        }
        for (const auto& planet : initial.planets) {
            galactic::ObserverPlanet row; row.planet = planet.id;
            row.allegiance = row.target_owner = row.current_owner = row.current_controller = planet.owner;
            observer.planets.push_back(row);
        }
        for (const auto& fleet : initial.fleets) for (const auto& member : fleet.members)
            if (std::none_of(observer.types.begin(), observer.types.end(), [&](const auto& row) { return row.type == member.type; }))
                observer.types.push_back({member.type, false, false, false});
        std::sort(observer.types.begin(), observer.types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
        const auto initialized = galactic::initialize_campaign_observer(initial, initial.planets.front().id);
        if (!initialized) throw std::runtime_error(eawr::core::format_diagnostic(initialized.error()));
        auto live = take(platform::LiveGameSession::start(initial, options(workers, directory)));
        if (paused) live->submit(platform::LiveGameOrder{{1}, galactic::PauseGalaxy{}, {}});
        live->advance_to(1); expect(live->wait_for(1, 5s), "initial discovery publication settles before save");
        const auto before = live->frame().latest;
        const auto discovered = [](const auto& snapshot) {
            std::vector<galactic::PlanetId> result;
            for (const auto& row : snapshot.observations()) if (row.player == 1 && row.discovered) result.push_back(row.planet);
            return result;
        };
        const auto expected = discovered(*before);
        expect(expected.size() > 1 && expected.size() < initial.planets.size(),
            "save fixture includes newly discovered own planets and hidden foreign controls");
        const auto name = paused ? "discovery-paused" : "discovery-live";
        (void)save(*live, name);
        const auto saved = live->frame().latest;
        expect(discovered(*saved) == expected, "paused and unpaused disk capture preserve the settled discovery set");
        for (const bool player_load : {false, true}) {
            auto prepared = take(live->prepare_load(name, player_load));
            auto restored = take(platform::LiveGameSession::start(std::move(prepared), options(workers, directory)));
            const auto first = restored->frame().latest;
            expect(discovered(*first) == expected,
                "first exact/player load publication preserves discovery before any new tick");
            if (!player_load) {
                expect(std::ranges::equal(first->observations(), saved->observations()),
                    "exact restore preserves every observer fact");
                expect(first->sha256() == saved->sha256(), "exact restore retains the full state hash");
            } else {
                // WGUI-102: player load refreshes local intelligence at the active
                // mode clock. That may change owner knowledge, never discovery.
                std::size_t local_rows{};
                for (const auto& row : first->observations()) if (row.player == 1) {
                    ++local_rows;
                    const auto planet = std::find_if(initial.planets.begin(), initial.planets.end(),
                        [&](const auto& value) { return value.id == row.planet; });
                    expect(planet != initial.planets.end()
                        && row.known_owner == (planet->owner ? std::optional(planet->owner) : std::nullopt),
                        "player-load refresh publishes the fixture's actual owner even at undiscovered planets");
                }
                expect(local_rows == initial.planets.size(), "player-load ownership check covers every local observer row");
            }
            restored->stop();
        }
        live->stop();
    }
}
std::vector<std::vector<std::uint8_t>> saved_bytes(const std::string& directory) {
    std::vector<std::vector<std::uint8_t>> result;
    for (const auto* name : {"galaxy", "paused", "pending", "Quick Save", "child", "returned", "identity", "identity-again", "discovery-paused", "discovery-live", "seated", "unseated"}) {
        std::ifstream file(std::filesystem::path(directory) / (std::string(name) + ".eawrsave"), std::ios::binary);
        expect(bool(file), "cross-worker save fixture exists");
        result.emplace_back(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    return result;
}
void player_load(std::size_t workers, const std::string& directory) {
    auto live = take(platform::LiveGameSession::start(setup(), options(workers, directory)));
    live->submit(platform::LiveGameOrder{{1}, galactic::PauseGalaxy{}, {}}); live->advance_to(1);
    expect(live->wait_for(1, 5s), "player pause admitted");
    // Exercise the scheduler order that formerly made the helper wait for an
    // extra paused frame after the save had already completed.
    (void)save(*live, "paused", false, true);
    auto prepared = take(live->prepare_load("paused"));
    auto restored = take(platform::LiveGameSession::start(std::move(prepared), options(workers, directory)));
    expect(restored->frame().latest->clock().pause_depth == 0 && restored->completed_tick() == live->completed_tick(),
        "player load applies explicit normalization once before the first live frame");
    auto exact = take(live->prepare_load("paused", false));
    expect(exact->completed_tick() == restored->completed_tick(), "runtime restore retains original barrier");
    // Compare to the checkpoint's explicit player prologue, never an implicit viewer resume.
    std::ifstream file(std::filesystem::path(directory) / "paused.eawrsave", std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
    eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none; load.player_load = true; const eawr::sim::InlineExecutor executor;
    auto reference = take(eawr::checkpoint::load_game_checkpoint(bytes, eawr::checkpoint::game_identities(setup()), load, executor));
    std::vector<std::string> hashes;
    while (reference.session.completed_tick() < 8) hashes.push_back(take(reference.session.step(executor)).state_sha256);
    restored->advance_to(8); expect(restored->wait_for(8, 5s), "normalized player load continues"); restored->stop(); live->stop();
    expect(hashes == restored->tick_hashes(), "player continuation equals reference with the same explicit prologue");
}
// WST-42 (#11370): the save of a campaign whose plot switched the fog off. The running game, which has it off, loads it with the
// fog off; a game started from the menu, which has it on, turns it on; an exact restore keeps the saved state.
void fog_switch_load(std::size_t workers, const std::string& directory) {
    namespace st = galactic::story;
    const auto install = [](campaign::GameSession& game) {
        st::EventDef dark; dark.name = "DARK"; dark.type = "STORY_ELAPSED"; dark.params[0] = {"0"};
        dark.reward_type = "ENABLE_FOW"; dark.reward_params[0] = {"0"};
        st::SubPlotDef plot; plot.name = "G.xml"; plot.owner = 1; plot.active = true; plot.events = {dark};
        st::Config config; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}};
        return game.install_story(config, {{1, "g.xml"}}, {plot});
    };
    auto services = std::make_shared<platform::CampaignServiceConfiguration>();
    services->configure = install;
    services->restore.script_requirement = campaign::ScriptRequirement::none;
    services->restore.configure_session = install;
    auto with_story = options(workers, directory); with_story.services = services;
    auto live = take(platform::LiveGameSession::start(setup(), with_story));
    live->advance_to(3); expect(live->wait_for(3, 5s), "the plot switches the fog off");
    (void)save(*live, "fog-off");
    auto menu = take(platform::LiveGameSession::start(setup(), with_story));

    std::ifstream file(std::filesystem::path(directory) / "fog-off.eawrsave", std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
    const eawr::sim::InlineExecutor executor;
    const auto reference = [&](const bool as_player, const bool fog_on) {
        auto load = services->restore; load.player_load = as_player; load.fog_on = fog_on;
        auto restored = take(eawr::checkpoint::load_game_checkpoint(bytes, eawr::checkpoint::game_identities(setup()), load, executor));
        expect(restored.session.fog_switched_off() == !(as_player && fog_on), "only a player load that asks for it turns the fog on");
        return restored.session.state_sha256();
    };
    const auto kept = reference(true, false), lit = reference(true, true), exact = reference(false, true);
    expect(kept != lit, "the fog switch is part of the campaign's state");
    expect(take(live->prepare_load("fog-off"))->state_sha256() == kept, "a running game with the fog off keeps the saved switch");
    expect(take(menu->prepare_load("fog-off"))->state_sha256() == lit, "a game from the menu turns the fog on");
    expect(take(menu->prepare_load("fog-off", false))->state_sha256() == exact, "an exact restore keeps the saved state");
    menu->stop(); live->stop();
}
platform::LiveGameSession::Options child_options(std::size_t workers, const std::string& directory) {
    const auto initial = setup(); auto value = options(workers, directory);
    campaign::ConflictRecord entry; auto game = take(campaign::GameSession::create(initial));
    entry.id = game.galaxy().next_entity_id(); entry.planet = initial.planets.front().id;
    entry.invader = 1; entry.defender = 2; entry.tactical.content_identity = initial.content_identity;
    entry.tactical.first_free_entity_id = entry.id + 1; entry.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    for (const auto& fleet : initial.fleets) {
        const auto member = fleet.members.front(); entry.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        tactical::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = fleet.owner;
        entry.tactical.units.push_back(unit);
    }
    entry.seats = {{{1}, 1}, {{2}, 2}};
    tactical::TacticalContent content; tactical::DurabilityProfile hull; hull.type_id = entry.forces.front().type;
    hull.max_hull = Fixed::from_integer(100).value(); content.durability.profiles.push_back(hull);
    content.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    content.victory.contenders = {1, 2}; content.victory.controlled_players = {1, 2};
    content.victory.humans = {1}; content.victory.countdown_frames = 2; content.victory.relevant_types = {hull.type_id};
    value.entries.push_back({1, entry, content, eawr::campaign::ScriptRequirement::none}); return value;
}
void child_roundtrip(std::size_t workers, const std::string& directory) {
    auto original_options = child_options(workers, directory); const auto entry = original_options.entries.front();
    const auto parent_setup = setup();
    auto live = take(platform::LiveGameSession::start(parent_setup, original_options));
    live->advance_to(2); expect(live->wait_for(2, 5s), "child activation barrier published");
    auto feed = live->battle_feed(entry.conflict.id, {1}); live->battle_ready(entry.conflict.id);
    const auto before_save = feed->completed_tick();
    expect(!parent_setup.seat_control, "save-only accounting proof has no role-readiness waits");
    // A recorded control-only boundary followed by the actual save creates two
    // parent ticks that must both be excluded from the exact child elapsed time.
    const auto first_barrier = live->completed_tick() + 1;
    live->submit(platform::LiveGameOrder{{1}, galactic::SaveRequest{91, false, false, false}, {}});
    // Raw replay input has no disk request to wake the paused live pacer.
    // Drive this boundary while unpaused; GameSession still freezes the child.
    feed->set_paused(false);
    live->advance_to(first_barrier);
    expect(live->wait_for(first_barrier, 5s) && feed->completed_tick() == before_save,
        "raw SaveRequest-only barrier advances parent without child world/Lua");
    feed->set_paused(true);
    expect(live->save_menu_facts().tactical && !live->save_menu_facts().pending_battle,
        "active child admission is distinct from the pending prompt");
    (void)save(*live, "child"); // The feed remains paused while the save request executes.
    expect(feed->completed_tick() == before_save, "a paused save-only control barrier does not advance the child world");
    const auto frontier = live->completed_tick(), child_tick = feed->completed_tick();
    auto prepared = take(live->prepare_load("child", false));
    auto restored = take(platform::LiveGameSession::start(std::move(prepared), options(workers, directory)));
    expect(restored->frame().battle && restored->frame().battle->completed_tick() == child_tick
        && restored->completed_tick() == frontier, "first restored child frame has saved tactical/session frontiers");
    auto restored_feed = restored->battle_feed(entry.conflict.id, {1});
    expect(restored_feed && restored_feed->completed_tick() == feed->completed_tick(), "restored feed is immediately bindable");
    for (auto* owner : {live.get(), restored.get()}) {
        auto current = owner->battle_feed(entry.conflict.id, {1}); current->set_paused(false); owner->battle_ready(entry.conflict.id);
        current->submit({1, {entry.conflict.forces.back().id}, tactical::DamagePayload{Fixed::from_integer(1000).value()}, {}});
        owner->advance_to(frontier + 7); expect(owner->wait_for(frontier + 7, 5s), "saved child completes ordered return");
        expect(!owner->frame().battle && owner->frame().result, "post-return galaxy and result publication retained");
    }
    const auto a = live->tick_hashes(), b = restored->tick_hashes();
    expect(std::vector<std::string>(a.begin() + static_cast<std::ptrdiff_t>(frontier), a.end()) == b,
        "child and return continuation matches uninterrupted live owner");
    (void)save(*live, "returned");
    auto returned = take(live->prepare_load("returned", false));
    auto resumed = take(platform::LiveGameSession::start(std::move(returned), options(workers, directory)));
    expect(!resumed->frame().battle && resumed->completed_tick() == live->completed_tick(), "post-return save restores galaxy without resurrecting child");
    expect(resumed->frame().result == live->frame().result && resumed->frame().result_conflict
        && live->frame().result_conflict && *resumed->frame().result_conflict == *live->frame().result_conflict,
        "first post-return publication retains the complete result and its roster context");
    live->stop(); restored->stop(); resumed->stop();
    feed->submit({1, {}, tactical::StopPayload{}, {}});
    expect(!live->failure(), "stopped owner's feed cannot submit a later child command");
}
void pending_roundtrip(std::size_t workers, const std::string& directory) {
    const auto fixture = child_options(workers, directory).entries.front();
    auto configured = options(workers, directory);
    auto services = std::make_shared<platform::CampaignServiceConfiguration>();
    auto content = [fixture](const auto&) { return eawr::core::Result<tactical::TacticalContent>::success(fixture.content); };
    campaign::GameSession::ConflictService admission = [](const auto&, const auto&, auto) {
        return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success({});
    };
    services->configure = [fixture, content, admission](auto& game) {
        game.set_conflict_service(admission, content, {}, eawr::campaign::ScriptRequirement::none);
        return game.queue_conflict(fixture.conflict, {campaign::ConflictRoute::pending_tactical, false});
    };
    services->restore.content = content; services->restore.conflict_service = admission;
    services->restore.script_requirement = eawr::campaign::ScriptRequirement::none;
    configured.services = services;
    auto live = take(platform::LiveGameSession::start(setup(), configured));
    live->advance_to(2); expect(live->wait_for(2, 5s) && live->frame().pending_conflict, "admitted pending conflict is published");
    expect(live->save_menu_facts().pending_battle && !live->save_menu_facts().tactical,
        "pending admission does not fabricate a tactical child");
    (void)save(*live, "pending");
    (void)save(*live, "Quick Save", true);
    (void)save(*live, "Quick Save", true); // Reserved quick slot overwrites without a manual confirmation.
    const auto frontier = live->completed_tick();
    auto restored = take(platform::LiveGameSession::start(take(live->prepare_load("Quick Save", false)), options(workers, directory)));
    auto player = take(platform::LiveGameSession::start(take(live->prepare_load("Quick Save", true)), options(workers, directory)));
    expect(player->frame().pending_conflict && player->frame().latest->clock().pause_depth == 1,
        "player load reestablishes the pending battle's one pause token");
    expect(restored->completed_tick() == frontier && restored->frame().pending_conflict
        && restored->frame().pending_conflict->conflict == live->frame().pending_conflict->conflict
        && restored->frame().pending_conflict->choice_ready == live->frame().pending_conflict->choice_ready,
        "first restored frame retains pending choice and its conflict pause");
    for (auto* owner : {live.get(), restored.get(), player.get()}) {
        owner->submit(platform::LiveGameOrder{{1}, galactic::BattleChoice{fixture.conflict.id, true}, {}});
        // WGS-99/142: the choice waits one tick behind the reserved prebattle autosave.
        owner->advance_to(frontier + 2); expect(owner->wait_for(frontier + 2, 5s), "restored pending choice selects its recorded child");
        expect(owner->frame().battle && !owner->frame().pending_conflict, "pending load does not recreate campaign startup");
        const auto child = owner->battle_feed(fixture.conflict.id, {1});
        expect(bool(child), "selected child exposes its local presentation feed");
        if (child) child->set_paused(false);
        owner->battle_ready(fixture.conflict.id);
        owner->advance_to(frontier + 3); expect(owner->wait_for(frontier + 3, 5s), "selected child continues once");
        expect(owner->frame().battle && owner->frame().conflict->id == fixture.conflict.id
            && !owner->frame().pending_conflict, "consumed prompt does not return on the next publication");
        owner->stop();
    }
    expect(live->tick_hashes().back() == restored->tick_hashes().back(), "pending continuation preserves canonical selection");
    expect(live->tick_hashes().back() == player->tick_hashes().back(), "pending player-load prologue preserves the same child selection");
}
// WGS-99/142/143/145/165: Begin on the pending space battle writes the reserved "Auto Save" first.
void prebattle_autosave(std::size_t workers, const std::string& directory) {
    const auto fixture = child_options(workers, directory).entries.front();
    auto content = [fixture](const auto&) { return eawr::core::Result<tactical::TacticalContent>::success(fixture.content); };
    campaign::GameSession::ConflictService admission = [](const auto&, const auto&, auto) {
        return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success({});
    };
    const auto pending_options = [&](const std::string& root) {
        auto configured = options(workers, root);
        auto services = std::make_shared<platform::CampaignServiceConfiguration>();
        services->configure = [fixture, content, admission](auto& game) {
            game.set_conflict_service(admission, content, {}, eawr::campaign::ScriptRequirement::none);
            return game.queue_conflict(fixture.conflict, {campaign::ConflictRoute::pending_tactical, false});
        };
        services->restore.content = content; services->restore.conflict_service = admission;
        services->restore.script_requirement = eawr::campaign::ScriptRequirement::none;
        configured.services = services; return configured;
    };
    const auto autosaves = [](platform::LiveGameSession& live) {
        std::size_t count{};
        for (const auto& row : live.save_outcomes()) if (row.name == "Auto Save") ++count;
        return count;
    };
    std::filesystem::remove_all(directory);
    auto live = take(platform::LiveGameSession::start(setup(), pending_options(directory)));
    live->advance_to(2); expect(live->wait_for(2, 5s) && live->frame().pending_conflict, "prebattle fixture waits at the prompt");
    expect(autosaves(*live) == 0, "arrival at the prompt does not invoke the producer");
    const auto frontier = live->completed_tick();
    live->submit(platform::LiveGameOrder{{1}, galactic::BattleChoice{fixture.conflict.id, true}, {}});
    live->advance_to(frontier + 1); expect(live->wait_for(frontier + 1, 5s), "the autosave tick runs");
    // The choice waits one tick behind the save and then runs on its own (a paused session steps on due input), so a frame
    // read here may already be the next tick's. The autosave tick's state is the published snapshot of tick frontier + 1,
    // and the choice has not entered the child in it. Under load (#7116) the reader can be late; the tick decides, not the clock.
    const auto frame_after_save = live->frame();
    const auto at_save_tick = [&](const std::shared_ptr<const galactic::GalacticSnapshot>& snapshot) {
        return snapshot && snapshot->completed_tick() == frontier + 1;
    };
    const auto save_tick_state = at_save_tick(frame_after_save.latest) ? frame_after_save.latest : frame_after_save.previous;
    expect(at_save_tick(save_tick_state), "the autosave tick's snapshot is published");
    if (!at_save_tick(save_tick_state)) return;
    if (frame_after_save.session_tick == frontier + 1)
        expect(frame_after_save.pending_conflict && !frame_after_save.battle, "the choice has not entered the child during the autosave tick");
    const auto saved_hash = save_tick_state->sha256();
    std::uint64_t token{};
    for (const auto& row : live->save_outcomes()) if (row.name == "Auto Save") token = row.token;
    expect(token != 0 && autosaves(*live) == 1 && live->wait_save(token, 5s), "exactly one autosave is requested and reaches disk");
    const auto outcome = live->terminal_save_outcome(token);
    expect(outcome && outcome->phase == platform::LiveSavePhase::completed, "the prebattle autosave is a completed publication");
    live->advance_to(frontier + 2); expect(live->wait_for(frontier + 2, 5s), "the choice follows the autosave");
    expect(live->frame().battle && !live->frame().pending_conflict && autosaves(*live) == 1, "Begin enters the child with no second autosave");
    const auto slots = take(live->save_slots());
    const auto at = std::find_if(slots.begin(), slots.end(), [](const auto& slot) { return slot.name == "Auto Save"; });
    expect(at != slots.end() && at->description == "[AutoSave]", "the Load list shows the reserved autosave label");
    auto runtime = take(platform::LiveGameSession::start(take(live->prepare_load("Auto Save", false)), options(workers, directory)));
    expect(runtime->frame().latest->sha256() == saved_hash && runtime->frame().pending_conflict,
        "restoring the autosave reaches the hash of the pre-battle state");
    runtime->stop();
    auto restored = take(platform::LiveGameSession::start(take(live->prepare_load("Auto Save", true)), options(workers, directory)));
    expect(static_cast<bool>(restored->frame().pending_conflict), "the autosave restores at the pending prompt");
    // #10366: the Begin held behind the autosave is not part of it. Both load routes (runtime and player load) stay at the
    // open choice when they run on, until the player chooses again.
    auto idle = take(platform::LiveGameSession::start(take(live->prepare_load("Auto Save", false)), options(workers, directory)));
    for (auto* owner : {idle.get(), restored.get()}) {
        const auto from = owner->completed_tick();
        owner->advance_to(from + 3);
        (void)owner->wait_for(from + 3, 500ms); // a held galaxy with no input does not step; a replayed Begin would
        const auto frame = owner->frame();
        expect(!frame.battle && frame.pending_conflict && frame.pending_conflict->choice_ready,
            "a loaded prebattle autosave keeps the choice open");
    }
    idle->stop();
    // WGS-142: the first Begin after loading the autosave itself is not a second producer.
    const auto restored_tick = restored->completed_tick();
    restored->submit(platform::LiveGameOrder{{1}, galactic::BattleChoice{fixture.conflict.id, true}, {}});
    restored->advance_to(restored_tick + 1); expect(restored->wait_for(restored_tick + 1, 5s), "restored Begin runs");
    expect(restored->frame().battle && autosaves(*restored) == 0, "loading an autosave suppresses the next prebattle producer");
    restored->stop();
    live->stop();
    // WGS-165: the quit producer is the same reserved slot through an ordinary autosave request,
    // issued from the paused galaxy (the Escape menu's pause) and finished before the host leaves.
    auto quitter = take(platform::LiveGameSession::start(setup(), pending_options(directory + "-quit")));
    quitter->advance_to(2); expect(quitter->wait_for(2, 5s), "quit fixture runs");
    platform::LiveSaveRequest quit; quit.seat = {1}; quit.name = "Auto Save"; quit.overwrite = true; quit.autosave = true;
    const auto quit_token = quitter->request_save(std::move(quit)); quitter->advance_to(3);
    expect(quitter->wait_for(3, 5s) && quitter->wait_save(quit_token, 5s), "the quit autosave request terminates");
    const auto quit_outcome = quitter->terminal_save_outcome(quit_token);
    expect(quit_outcome && quit_outcome->phase == platform::LiveSavePhase::completed, "the quit autosave reaches disk");
    const auto quit_slots = take(quitter->save_slots());
    expect(std::any_of(quit_slots.begin(), quit_slots.end(), [](const auto& slot) { return slot.name == "Auto Save" && slot.description == "[AutoSave]"; }),
        "the quit autosave is listed with the reserved label");
    quitter->stop();
    // Multiplayer writes the prebattle autosave only through the lockstep driver (#7852): without one, none.
    auto coop = setup(); coop.seats[1].kind = galactic::SeatKind::human; coop.seats[1].human_side_id = 2;
    auto multi = take(platform::LiveGameSession::start(coop, pending_options(directory + "-multi")));
    multi->advance_to(2); expect(multi->wait_for(2, 5s), "multiplayer fixture runs");
    multi->submit(platform::LiveGameOrder{{1}, galactic::BattleChoice{fixture.conflict.id, true}, {}});
    multi->advance_to(3); expect(multi->wait_for(3, 5s) && autosaves(*multi) == 0, "multiplayer never writes the prebattle autosave");
    multi->stop();
    // GCMP-24/WGS-33: the saved multiplayer flag decides, so a multiplayer game down to one human still writes none.
    auto flagged = setup(); galactic_test::mark_multiplayer(flagged);
    auto lone = take(platform::LiveGameSession::start(flagged, pending_options(directory + "-flag")));
    lone->advance_to(2); expect(lone->wait_for(2, 5s), "flagged fixture runs");
    lone->submit(platform::LiveGameOrder{{1}, galactic::BattleChoice{fixture.conflict.id, true}, {}});
    lone->advance_to(3); expect(lone->wait_for(3, 5s) && autosaves(*lone) == 0, "the multiplayer flag alone suppresses the prebattle autosave");
    lone->stop();
}
// #3035: the authored identity rides with the save (unhashed section 0x8002), lists without a
// restore and survives a restore; a fresh owner of the same campaign restores the same state.
void campaign_identity(std::size_t workers, const std::string& directory) {
    auto initial = setup();
    initial.auto_resolve_selection.difficulty_modifiers = false;
    auto with_identity = options(workers, directory);
    platform::LiveSaveCampaignSource source;
    source.campaign = "Mod Campaign_Outer-Rim"; source.campaign_set = "Mod_Set"; source.difficulty = "Mod_Hard";
    source.custom = campaign::CampaignCustomOptions{12000, 4, 5, true};
    for (const auto& player : initial.players) source.factions.push_back({player.player_id,
        "Mod_Faction_" + std::to_string(player.player_id), "Player " + std::to_string(player.player_id)});
    with_identity.saves.campaign = source;
    auto live = take(platform::LiveGameSession::start(initial, with_identity));
    live->advance_to(3); expect(live->wait_for(3, 5s), "identity galaxy reaches its save boundary");
    (void)save(*live, "identity");
    platform::LiveSaveCampaign expected{source.campaign, source.campaign_set,
        "Mod_Faction_" + std::to_string(initial.seats[0].player), source.difficulty, 1, false, source.custom};
    for (const auto& player : source.factions) expected.player_names.emplace_back(player.player, player.display_name);
    // A human who joined a loaded save has a seat in the running game's table only; their own file names their faction all the same.
    auto joined = initial.seats;
    joined.push_back({{joined.back().seat_id.value + 1}, initial.players.back().player_id, galactic::SeatKind::human, 0, true, 2});
    const auto joiner = platform::save_detail::save_campaign(with_identity.saves, joined, joined.back().seat_id);
    expect(joiner && joiner->seat == joined.back().seat_id.value
        && joiner->faction == "Mod_Faction_" + std::to_string(joined.back().player),
        "a save by a player who joined later carries the campaign and that player's faction");
    expect(!platform::save_detail::save_campaign(with_identity.saves, initial.seats, joined.back().seat_id), "a seat the game does not have names no campaign");
    const auto slot = take(platform::read_save_slot(directory, "identity"));
    expect(!slot.diagnostic && slot.campaign == expected && slot.completed_tick == live->completed_tick(),
        "session-free slot read returns the saving seat's authored campaign, set, faction and difficulty");
    expect(slot.auto_resolve_selection == initial.auto_resolve_selection, "menu reads the campaign auto-resolve rule");
    const auto slots = take(live->save_slots());
    expect(std::any_of(slots.begin(), slots.end(), [&](const auto& row) { return row.name == "identity" && row.campaign == expected; })
        && std::any_of(slots.begin(), slots.end(), [](const auto& row) { return row.name == "galaxy" && !row.campaign && !row.diagnostic; }),
        "the list publishes identity per slot; a synthetic galaxy's save has none");
    expect(!platform::read_save_slot(directory, "absent") && !platform::read_save_slot(directory, "../identity")
        && !platform::read_save_slot("", "identity"), "slot reads refuse missing slots, paths and no directory");
    // In-campaign load vs a fresh owner of the same campaign (the restore-at-start route).
    auto running = take(live->prepare_load("identity"));
    auto rebuilt = setup();
    rebuilt.auto_resolve_selection = slot.auto_resolve_selection;
    auto fresh_owner = take(platform::LiveGameSession::start(rebuilt, with_identity));
    auto at_start = take(fresh_owner->prepare_load("identity"));
    expect(!running->state_sha256().empty() && running->state_sha256() == at_start->state_sha256()
        && running->completed_tick() == at_start->completed_tick(),
        "restoring from a fresh campaign owner lands in the in-campaign load's state");
    fresh_owner->stop();
    auto restored = take(platform::LiveGameSession::start(std::move(at_start), options(workers, directory)));
    (void)save(*restored, "identity-again");
    expect(take(platform::read_save_slot(directory, "identity-again")).campaign == expected,
        "a restored owner keeps writing its campaign identity");
    const auto legacy_bytes = take(platform::read_saved_game_bytes(directory, "identity"));
    {
        std::ofstream legacy(std::filesystem::path(directory) / "legacy-identity.eawrsave", std::ios::binary);
        legacy.write(reinterpret_cast<const char*>(legacy_bytes.data()), static_cast<std::streamsize>(legacy_bytes.size()));
    }
    expect(take(live->prepare_load("legacy-identity", false))->state_sha256()
        == take(live->prepare_load("identity", false))->state_sha256(), "uncompressed and compressed player files restore identical state");
    restored->stop(); live->stop();
    // A malformed identity is a listed diagnostic, never a silently absent campaign.
    std::ifstream file(std::filesystem::path(directory) / "identity.eawrsave", std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
    auto parsed = take(eawr::checkpoint::parse_checkpoint(bytes));
    expect(take(platform::save_detail::decode_campaign(parsed)) == expected, "section decodes to the listed identity");
    const auto section = std::find_if(parsed.sections.begin(), parsed.sections.end(), [](const auto& s) {
        return s.id == static_cast<std::uint16_t>(eawr::checkpoint::SectionId::campaign_identity); });
    expect(section != parsed.sections.end(), "the identity section is stored");
    expect(section->version == 3 && slot.campaign->custom == source.custom,
        "WGP-190 session-free main-menu metadata retains the original custom startup options");
    auto legacy = parsed;
    auto legacy_section = std::find_if(legacy.sections.begin(), legacy.sections.end(), [](const auto& s) {
        return s.id == static_cast<std::uint16_t>(eawr::checkpoint::SectionId::campaign_identity); });
    std::size_t names_size = 4;
    for (const auto& [id, name] : expected.player_names) { (void)id; names_size += 8 + name.size(); }
    legacy_section->version = 2;
    legacy_section->bytes.resize(legacy_section->bytes.size() - names_size);
    auto legacy_expected = expected; legacy_expected.player_names.clear();
    expect(take(platform::save_detail::decode_campaign(legacy)) == legacy_expected, "v2 identity loads without player names");
    // WGP-71: a campaign that always auto-resolves writes the option; the others keep the version 3 bytes.
    auto always = expected; always.custom->auto_resolve = campaign::CampaignCustomOptions::auto_resolve_always;
    auto chosen = parsed;
    auto& chosen_section = *std::find_if(chosen.sections.begin(), chosen.sections.end(), [](const auto& s) {
        return s.id == static_cast<std::uint16_t>(eawr::checkpoint::SectionId::campaign_identity); });
    chosen_section = platform::save_detail::encode_campaign(always);
    expect(chosen_section.version == 4 && take(platform::save_detail::decode_campaign(chosen)) == always,
        "the auto-resolve option survives a save");
    expect(platform::save_detail::encode_campaign(expected).bytes == section->bytes, "Ask writes the same bytes as before the option");
    chosen_section.version = 3;
    expect(!platform::save_detail::decode_campaign(chosen), "the option is refused in a version 3 section");
    // #8876: a save of one PC keeps the option next to its own mark, whichever option the campaign has.
    for (const auto option : {campaign::CampaignCustomOptions::auto_resolve_always, campaign::CampaignCustomOptions::auto_resolve_ask}) {
        auto alone = expected; alone.custom->auto_resolve = option; alone.this_pc_only = true;
        chosen_section = platform::save_detail::encode_campaign(alone);
        expect(chosen_section.version == 5 && take(platform::save_detail::decode_campaign(chosen)) == alone,
            "a save of one PC keeps the auto-resolve option and its mark");
        chosen_section.version = 4;
        expect(!platform::save_detail::decode_campaign(chosen), "the mark is refused in a version 4 section");
    }
    legacy_section->version = 3;
    expect(!platform::save_detail::decode_campaign(legacy), "v3 identity requires the player-name count");
    legacy_section->version = 2;
    legacy_section->bytes.push_back(0);
    expect(!platform::save_detail::decode_campaign(legacy), "v2 trailing identity bytes refuse");
    section->bytes.push_back(0);
    expect(!platform::save_detail::decode_campaign(parsed), "trailing identity bytes refuse");
    section->bytes.resize(6);
    expect(!platform::save_detail::decode_campaign(parsed), "truncated identity refuses");
    const auto damaged = take(eawr::checkpoint::write_checkpoint(parsed));
    { std::ofstream out(std::filesystem::path(directory) / "bad-identity.eawrsave", std::ios::binary);
      out.write(reinterpret_cast<const char*>(damaged.data()), static_cast<std::streamsize>(damaged.size())); }
    const auto bad = take(platform::read_save_slot(directory, "bad-identity"));
    expect(bad.diagnostic && !bad.campaign, "a malformed identity section is listed with its diagnostic");
    std::filesystem::remove(std::filesystem::path(directory) / "bad-identity.eawrsave");
}
void mounted_mod_notes(std::size_t workers, const std::string& directory) {
    namespace mods = eawr::mods;
    const mods::DescriptionEntry x{mods::DescriptionKeyKind::workshop, "workshop:1", "X", "1", {}};
    const mods::DescriptionEntry y{mods::DescriptionKeyKind::mods_folder, "mods:Y", "Y", "2", {}};
    auto source = options(workers, directory); source.saves.mounted_mods = {true, {x, y}};
    auto writer = take(platform::LiveGameSession::start(setup(), source));
    source.saves.mounted_mods.entries.clear();
    (void)save(*writer, "mods");
    auto local = options(workers, directory); local.saves.mounted_mods = {true, {x}};
    auto reader = take(platform::LiveGameSession::start(setup(), local));
    auto prepared = take(reader->prepare_load("mods", false));
    std::vector<eawr::core::LoadNote> notes;
    local.load_note_sink = [&](std::span<const eawr::core::LoadNote> batch) { notes.insert(notes.end(), batch.begin(), batch.end()); };
    auto restored = take(platform::LiveGameSession::start(std::move(prepared), local));
    expect(std::any_of(notes.begin(), notes.end(), [](const auto& note) { return note.object == "Y"; }),
        "local restore reports the missing mounted mod while permitting the restore");
    writer->stop(); reader->stop(); restored->stop();
}
void disk_failure(std::size_t workers, const std::string& directory) {
    const auto blocked = std::filesystem::path(directory) / "blocked-directory";
    { std::ofstream file(blocked, std::ios::binary); file << "keep"; }
    auto live = take(platform::LiveGameSession::start(setup(), options(workers, blocked.string())));
    platform::LiveSaveRequest request; request.seat = {1}; request.name = "failure";
    const auto token = live->request_save(request);
    live->advance_to(1);
    expect(live->wait_for(1, 5s) && live->wait_save(token, 5s), "failed publication still terminalizes the admitted request");
    const auto outcomes = live->save_outcomes();
    const auto found = std::find_if(outcomes.begin(), outcomes.end(), [token](const auto& row) { return row.token == token; });
    expect(found != outcomes.end() && found->phase == platform::LiveSavePhase::failed && found->diagnostic,
        "a captured checkpoint is not reported completed when its directory cannot be created");
    live->advance_to(2); expect(live->wait_for(2, 5s) && !live->failure(), "disk failure preserves the live owner");
    live->stop();
}
// #11344: a refused save tells the player why and what to do instead: quick save in multiplayer, or a save beside a running one.
void refused_save_says_why(std::size_t workers, const std::string& directory) {
    const auto request = [](const std::string& name, const bool quick) {
        platform::LiveSaveRequest value; value.seat = {1}; value.name = name; value.overwrite = true; value.quick = quick; return value;
    };
    const auto refusal = [](platform::LiveGameSession& live, const std::uint64_t token) {
        const auto outcome = live.terminal_save_outcome(token);
        expect(outcome && outcome->phase == platform::LiveSavePhase::rejected && outcome->diagnostic, "the save is refused with a reason");
        return outcome && outcome->diagnostic ? outcome->diagnostic->message : std::string{};
    };
    auto flagged = setup(); galactic_test::mark_multiplayer(flagged);
    auto multi = take(platform::LiveGameSession::start(flagged, options(workers, directory)));
    const auto quick = multi->request_save(request("Quick Save", true));
    multi->advance_to(1);
    expect(multi->wait_for(1, 5s) && multi->wait_save(quick, 5s), "the refused quick save terminates");
    expect(refusal(*multi, quick) == "Quick save is not available in a multiplayer game. To save, press Esc and choose Save Game.",
        "a multiplayer quick save names the reason and the way to save");
    multi->stop();
    auto solo = take(platform::LiveGameSession::start(setup(), options(workers, directory)));
    const auto first = solo->request_save(request("busy", false)), second = solo->request_save(request("busy-too", false));
    expect(refusal(*solo, second) == "Another save is still running. Wait until it has finished, then try again.",
        "a save beside a running one says so");
    solo->advance_to(1);
    expect(solo->wait_for(1, 5s) && solo->wait_save(first, 5s), "the running save still finishes");
    solo->stop();
}
// #9796: the live session writes the seating record (section 0x8004) with a save when the session knows who holds each seat, and
// writes none otherwise; the record reads back from the file on disk through the same reader the lobby uses.
void seating_record_written(std::size_t workers, const std::string& directory) {
    const auto read_slot = [&](const char* name) {
        std::ifstream file(std::filesystem::path(directory) / (std::string(name) + ".eawrsave"), std::ios::binary);
        expect(bool(file), "seating fixture slot exists");
        const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
        return take(eawr::checkpoint::parse_checkpoint(bytes));
    };
    auto seated_options = options(workers, directory);
    seated_options.saves.seating = {{{1}, "Alice"}, {{2}, "Bob"}, {{3}, "Cara"}};
    auto live = take(platform::LiveGameSession::start(setup(), seated_options));
    live->advance_to(3); expect(live->wait_for(3, 5s), "seating galaxy reaches its save boundary");
    (void)save(*live, "seated");
    const auto saved = read_slot("seated");
    const std::vector<eawr::checkpoint::SeatName> expected{{{1}, "Alice"}, {{2}, "Bob"}, {{3}, "Cara"}};
    expect(eawr::checkpoint::inspect_game_seating(saved) == expected,
        "a live save writes the seating record: who held each seat, read back from the file");
    expect(std::count_if(saved.sections.begin(), saved.sections.end(), [](const auto& section) {
        return section.id == static_cast<std::uint16_t>(eawr::checkpoint::SectionId::seating_record); }) == 1
        && saved.find(eawr::checkpoint::SectionId::seating_record) && !saved.find(eawr::checkpoint::SectionId::seating_record)->required,
        "the file carries exactly one seating section, optional");
    expect(take(eawr::checkpoint::inspect_game_resume(saved)).seat_names == expected, "the resume summary reports the saved seat names");
    live->stop();
    auto plain = take(platform::LiveGameSession::start(setup(), options(workers, directory)));
    plain->advance_to(3); expect(plain->wait_for(3, 5s), "plain galaxy reaches its save boundary");
    (void)save(*plain, "unseated");
    expect(eawr::checkpoint::inspect_game_seating(read_slot("unseated")).empty(),
        "a session that knows no seating writes no record: the save has no names");
    plain->stop();
}
// The name record (section 0x8005) rides with every save of a prepared campaign and changes nothing else: a build that does not know
// the section loads the save, a save without the section loads here, and a damaged record refuses nothing.
void name_record_written(std::size_t workers, const std::string& directory) {
    namespace ck = eawr::checkpoint;
    constexpr auto id = static_cast<std::uint16_t>(ck::SectionId::name_record);
    const auto file = [&](const std::string& name) { return std::filesystem::path(directory) / (name + ".eawrsave"); };
    const auto read_slot = [&](const std::string& name) {
        std::ifstream input(file(name), std::ios::binary);
        const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
        return take(ck::parse_checkpoint(bytes));
    };
    ck::NameRecord record;
    record.types = {{1, ck::NamedTypeUse::placed, "Mod_Cruiser", "SpaceUnit", {1}}, {2, ck::NamedTypeUse::planet, "Mod_World", "Planet", {2}}};
    record.planets = {{1, "Mod_World"}}; record.factions = {{1, 1, "Mod_Faction"}};
    auto services = std::make_shared<platform::CampaignServiceConfiguration>();
    services->save_names = std::make_shared<const platform::SaveNames>(record);
    auto named = options(workers, directory); named.services = services;
    named.saves.seating = {{{1}, "Alice"}};
    auto live = take(platform::LiveGameSession::start(setup(), named));
    live->advance_to(3); expect(live->wait_for(3, 5s), "name record galaxy reaches its save boundary");
    (void)save(*live, "named"); (void)save(*live, "named-again");
    const auto saved = read_slot("named");
    expect(saved.sections.back().id == id && !saved.sections.back().required && saved.find(ck::SectionId::seating_record),
        "a live save ends with one optional name record, after the seating record");
    expect(take(ck::inspect_name_record(saved)) == record, "the record reads back from the file");
    expect(take(ck::inspect_name_record(read_slot("named-again"))) == record, "a later save of the session carries it too");
    // The same moment of the same game without the record.
    auto plain_options = named; plain_options.services = std::make_shared<platform::CampaignServiceConfiguration>();
    auto plain = take(platform::LiveGameSession::start(setup(), plain_options));
    plain->advance_to(3); expect(plain->wait_for(3, 5s), "plain galaxy reaches its save boundary");
    (void)save(*plain, "unnamed");
    const auto unnamed = read_slot("unnamed");
    expect(!take(ck::inspect_name_record(unnamed)), "a campaign without names writes no record");
    if (saved.sections.back().id == id) {
        auto stripped = saved; stripped.sections.pop_back();
        expect(stripped == unnamed, "header and every other section are the same with and without the record");
    }
    expect(ck::game_capture_commitment(saved) == ck::game_capture_commitment(unnamed), "the record is outside the capture commitment");
    // This build meets the number 0x80f5 as an older build meets 0x8005: an optional section it has no name for.
    const auto rewrite = [&](const std::string& name, const auto& change) {
        auto copy = saved; change(copy.sections.back());
        const auto bytes = take(ck::write_checkpoint(copy));
        std::ofstream(file(name), std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    expect(!ck::known_section(0x80f5), "0x80f5 is a section number this build does not know");
    rewrite("names-unknown", [](auto& section) { section.id = 0x80f5; });
    rewrite("names-damaged", [](auto& section) { section.bytes.resize(section.bytes.size() / 2); });
    rewrite("names-newer", [](auto& section) { section.version = 9; });
    expect(!ck::inspect_name_record(read_slot("names-damaged")) && !ck::inspect_name_record(read_slot("names-newer")),
        "the rewritten records are unreadable");
    const auto expected = take(plain->prepare_load("unnamed", false))->state_sha256();
    for (const auto* name : {"named", "unnamed", "names-unknown", "names-damaged", "names-newer"})
        for (const auto* owner : {live.get(), plain.get()})
            expect(take(owner->prepare_load(name, false))->state_sha256() == expected, std::string(name) + " loads to the same state");
    // An old save is given the record by the next save after loading it.
    auto restored = take(platform::LiveGameSession::start(take(live->prepare_load("unnamed", false)), options(workers, directory)));
    (void)save(*restored, "named-after-load");
    expect(take(ck::inspect_name_record(read_slot("named-after-load"))) == record, "a game loaded from a save without names writes them");
    restored->stop(); plain->stop(); live->stop();
}
// The script text record (section 0x8006) rides with every save of a prepared campaign, after the name record, and changes nothing
// else: the same three rows of compatibility as the name record.
void script_texts_written(std::size_t workers, const std::string& directory) {
    namespace ck = eawr::checkpoint;
    constexpr auto id = static_cast<std::uint16_t>(ck::SectionId::script_text_record);
    const auto file = [&](const std::string& name) { return std::filesystem::path(directory) / (name + ".eawrsave"); };
    const auto read_slot = [&](const std::string& name) {
        std::ifstream input(file(name), std::ios::binary);
        const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
        return take(ck::parse_checkpoint(bytes));
    };
    ck::NameRecord names;
    names.types = {{1, ck::NamedTypeUse::placed, "Mod_Cruiser", "SpaceUnit", {1}}};
    names.planets = {{1, "Mod_World"}}; names.factions = {{1, 1, "Mod_Faction"}};
    ck::ScriptTextRecord texts;
    texts.scripts = {{"data/scripts/library/pgbase.lua", ck::script_host_story, {1}, ck::ScriptTextOrigin::original_game, nullptr},
        {"data/scripts/story/mod.lua", ck::script_host_story, {2}, ck::ScriptTextOrigin::stored,
            std::make_shared<const std::string>("function Base_Definitions() end\n")}};
    auto services = std::make_shared<platform::CampaignServiceConfiguration>();
    services->save_names = std::make_shared<const platform::SaveNames>(names, texts);
    auto with = options(workers, directory); with.services = services;
    auto live = take(platform::LiveGameSession::start(setup(), with));
    live->advance_to(3); expect(live->wait_for(3, 5s), "script text galaxy reaches its save boundary");
    (void)save(*live, "texts"); (void)save(*live, "texts-again");
    const auto saved = read_slot("texts");
    expect(saved.sections.back().id == id && !saved.sections.back().required && take(ck::inspect_name_record(saved)) == names,
        "a live save ends with one optional script text record, after the name record");
    expect(take(ck::inspect_script_text_record(saved)) == texts, "the script texts read back from the file");
    expect(take(ck::inspect_script_text_record(read_slot("texts-again"))) == texts, "a later save of the session carries them too");
    // The same moment of the same game without the texts.
    auto plain_services = std::make_shared<platform::CampaignServiceConfiguration>();
    plain_services->save_names = std::make_shared<const platform::SaveNames>(names);
    auto without = with; without.services = plain_services;
    auto plain = take(platform::LiveGameSession::start(setup(), without));
    plain->advance_to(3); expect(plain->wait_for(3, 5s), "plain galaxy reaches its save boundary");
    (void)save(*plain, "textless");
    const auto textless = read_slot("textless");
    expect(!take(ck::inspect_script_text_record(textless)), "a campaign without script texts writes no record");
    if (saved.sections.back().id == id) {
        auto stripped = saved; stripped.sections.pop_back();
        expect(stripped == textless, "header and every other section are the same with and without the script texts");
        // This build meets the number 0x80f6 as an older build meets 0x8006: an optional section it has no name for.
        expect(!ck::known_section(0x80f6), "0x80f6 is a section number this build does not know");
        const auto rewrite = [&](const std::string& name, const auto& change) {
            auto copy = saved; change(copy.sections.back());
            const auto bytes = take(ck::write_checkpoint(copy));
            std::ofstream(file(name), std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        };
        rewrite("texts-unknown", [](auto& section) { section.id = 0x80f6; });
        rewrite("texts-damaged", [](auto& section) { section.bytes.resize(section.bytes.size() / 2); });
        rewrite("texts-newer", [](auto& section) { section.version = 9; });
        expect(!ck::inspect_script_text_record(read_slot("texts-damaged")) && !ck::inspect_script_text_record(read_slot("texts-newer")),
            "the rewritten records are unreadable");
        const auto expected = take(plain->prepare_load("textless", false))->state_sha256();
        for (const auto* name : {"texts", "textless", "texts-unknown", "texts-damaged", "texts-newer"})
            for (const auto* owner : {live.get(), plain.get()})
                expect(take(owner->prepare_load(name, false))->state_sha256() == expected, std::string(name) + " loads to the same state");
    }
    expect(ck::game_capture_commitment(saved) == ck::game_capture_commitment(textless), "the script texts are outside the capture commitment");
    plain->stop(); live->stop();
}

// Whose script a text is, by where the mounted file comes from: the original game's scripts are named without their text.
void script_text_origins(const std::filesystem::path& root) {
    namespace ck = eawr::checkpoint;
    namespace vfs = eawr::vfs;
    using Origin = ck::ScriptTextOrigin;
    std::filesystem::remove_all(root); // this test's own scratch folder
    const auto write = [&](const std::string& layer, const std::string& path, const std::string& text) {
        const auto file = root / layer / path;
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    };
    const std::string game = "function Score()\n    return 1\nend\n";
    for (const auto* name : {"stock", "copied", "commented", "changed", "patched"}) write("base", std::string("Scripts/Library/") + name + ".lua", game);
    write("expansion", "Scripts/Story/addon.lua", game + "Addon = 1\n");
    write("mod", "Scripts/Library/copied.lua", game);
    write("mod", "Scripts/Library/commented.lua", "-- by a mod author\n" + game);
    write("mod", "Scripts/Library/changed.lua", "function Score()\n    return 2\nend\n");
    write("mod", "Scripts/GameObject/unit.lua", "Unit = 1\n");
    write("mod", "Scripts/GameObject/binary.lua", "\x1bLua");
    write("mod", "EAWR/Patches/one.eawpatch",
        "<patch><file path=\"Scripts/Library/patched.lua\"><append adds=\"Added\">function Added() end</append></file></patch>");
    std::vector<vfs::MountSpec> layers;
    for (const auto* layer : {"mod", "expansion", "base"})
        layers.push_back({.layer_id = layer, .data_root = root / layer, .loose_logical_prefix = "data", .active_archives = {}});
    const auto files = std::make_shared<const vfs::Vfs>(take(vfs::Vfs::mount(layers)));
    const auto modules = [&](const std::vector<std::string>& paths) {
        auto out = std::make_shared<eawr::script::ScriptModules>();
        for (const auto& path : paths) out->emplace("data/scripts/" + path, take(eawr::script::read_script(*files, "data/scripts/" + path)));
        return std::shared_ptr<const eawr::script::ScriptModules>(std::move(out));
    };
    const auto library = [&](std::string extra) {
        return modules({"library/stock.lua", "library/copied.lua", "library/commented.lua", "library/changed.lua", "library/patched.lua", std::move(extra)});
    };
    const std::vector<platform::HostedScripts> scripts{{ck::script_host_ai, modules({"gameobject/unit.lua"})},
        {ck::script_host_story, library("story/addon.lua")}, {ck::script_host_object, library("gameobject/binary.lua")}};
    const auto record = take(platform::saved_script_texts(*files, scripts));
    const auto both = static_cast<std::uint8_t>(ck::script_host_story | ck::script_host_object);
    const std::vector<std::tuple<std::string, std::uint8_t, Origin>> expected{{"gameobject/binary.lua", ck::script_host_object, Origin::compiled},
        {"library/changed.lua", both, Origin::stored}, {"library/commented.lua", both, Origin::original_game},
        {"library/copied.lua", both, Origin::original_game}, {"library/patched.lua", both, Origin::stored},
        {"library/stock.lua", both, Origin::original_game}, {"story/addon.lua", ck::script_host_story, Origin::original_game}};
    expect(record.scripts.size() == expected.size(), "every story and object script has a row, a script only the AI runs has none");
    for (std::size_t i = 0; i < std::min(expected.size(), record.scripts.size()); ++i) {
        const auto& row = record.scripts[i];
        const auto& [path, hosts, origin] = expected[i];
        expect(row.path == "data/scripts/" + path && row.hosts == hosts && row.origin == origin, "row " + std::to_string(i) + " is " + path);
        if (row.text) expect(eawr::script::program_digest(*row.text) == row.program, path + ": the text is the program that runs");
    }
    if (record.scripts.size() == expected.size() && record.scripts[4].text)
        expect(record.scripts[4].text->find("Added") != std::string::npos, "a patched script of the original game is stored as it runs");
    // A multiplayer match reads through a view that refuses a file it did not agree on, such as the original below a mod's copy.
    const auto view = take(vfs::Vfs::preparation_view(files, {}));
    (void)take(view.seal_content());
    expect(take(platform::saved_script_texts(view, scripts)) == record, "the record is the same through a sealed multiplayer view");
}
// DC-7 #8374: a multiplayer game whose host allowed cheats is marked in the save information from its first save, before any cheat,
// and stays marked after a load. The switch off and single player leave a save clean.
void host_cheats_mark(std::size_t workers, const std::string& directory) {
    const auto listed = [&](const bool multiplayer, const bool switch_on, const std::string& name) {
        auto initial = setup(); initial.debug_commands = switch_on;
        if (multiplayer) mark_multiplayer(initial);
        auto with_identity = options(workers, directory);
        platform::LiveSaveCampaignSource source;
        source.campaign = "Mod_Campaign"; source.campaign_set = "Mod_Set"; source.difficulty = "Mod_Hard"; source.multiplayer = multiplayer;
        for (const auto& player : initial.players)
            source.factions.push_back({player.player_id, "Mod_Faction_" + std::to_string(player.player_id)});
        with_identity.saves.campaign = source;
        // A multiplayer load needs an auto-resolver; this galaxy has no battle to give it.
        auto services = std::make_shared<platform::CampaignServiceConfiguration>();
        services->restore.auto_resolve = [](const auto&, const auto&, const auto&, const auto&) {
            return eawr::core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success(std::nullopt);
        };
        with_identity.services = services;
        auto live = take(platform::LiveGameSession::start(initial, with_identity));
        live->advance_to(2); expect(live->wait_for(2, 5s), name + ": the galaxy reaches its save boundary");
        (void)save(*live, name);
        expect(!live->debug_used(), name + ": no cheat was used");
        const auto slot = take(platform::read_save_slot(directory, name));
        expect(!slot.diagnostic && slot.campaign && slot.campaign->multiplayer == multiplayer, name + ": the slot reads");
        auto restored = take(platform::LiveGameSession::start(take(live->prepare_load(name)), with_identity));
        (void)save(*restored, name + "-again");
        expect(take(platform::read_save_slot(directory, name + "-again")).cheated == slot.cheated, name + ": the mark survives a load");
        restored->stop(); live->stop();
        return slot.cheated;
    };
    expect(listed(true, true, "mp-on"), "a multiplayer save whose host allowed cheats is marked before any cheat");
    expect(!listed(true, false, "mp-off"), "a multiplayer save with the switch off is clean");
    expect(!listed(false, true, "sp"), "a single-player save is clean until a cheat is used");
}
}
int case_galactic_live_save_tests(int argc, char** argv) {
    try {
        save_input_contract();
        retained_invasion_input();
        campaign_seed_choice();
        const auto directory = argc > 1 ? std::string(argv[1]) : "live-save-contract";
        script_text_origins(directory + "-script-origins");
        std::vector<std::vector<std::uint8_t>> reference_bytes;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const auto root = (std::filesystem::path(directory) / std::to_string(workers)).string();
            galaxy_roundtrip(workers, root); speed_step_roundtrip(workers, root + "-speed"); seed_restore(workers, root + "-seed"); player_load(workers, root); fog_switch_load(workers, root + "-fog"); pending_roundtrip(workers, root); prebattle_autosave(workers, root + "-prebattle"); child_roundtrip(workers, root);
            disk_failure(workers, root); refused_save_says_why(workers, root + "-refused"); campaign_identity(workers, root); discovery_roundtrip(workers, root); mounted_mod_notes(workers, root); seating_record_written(workers, root); name_record_written(workers, root); script_texts_written(workers, root);
            host_cheats_mark(workers, root + "-cheats");
            const auto bytes = saved_bytes(root);
            if (reference_bytes.empty()) reference_bytes = bytes;
            else expect(reference_bytes == bytes, "all live save boundaries have identical bytes on 1/2/4/8 workers");
        }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return failures ? 1 : 0;
}
