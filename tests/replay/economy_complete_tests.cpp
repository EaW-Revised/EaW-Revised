// #9996: the battle console's `complete [player]` (battle cheat kind complete). It is the battle's analogue of the galactic command:
// the first entry of each of the named player's build queues is made due now and the tick's own production rules finish it. One
// contract per queue kind (the unit queue, the upgrade queue), the queue front only, another player's queues, the refusals, the
// replay round trip and the same result at 1, 2, 4 and 8 workers. The pad structure contract is in pads_tests.cpp.

#include "economy_support.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/replay.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace economy_test_support {
namespace {

constexpr tactical::TypeId queued_upgrade = 91;

// The economy of the other purchasing tests plus one upgrade that can be bought (the upgrade queue).
tactical::EconomyRules complete_rules() {
    auto content = rules();
    for (auto& menu : content.menus)
        menu.options.push_back({queued_upgrade, tactical::BuildKind::upgrade, tactical::BuildQueue::upgrades, units(100), 900, 900, 0, true});
    return content;
}

std::optional<tactical::TacticalSession> debug_session(const bool permitted = true) {
    auto start = setup();
    start.debug_permitted = permitted;
    auto created = tactical::TacticalSession::create(start, sensors, {}, motion(), std::nullopt, {}, {}, {}, complete_rules());
    expect(static_cast<bool>(created), "the complete session is created");
    if (!created) return std::nullopt;
    return std::move(created).value();
}

tactical::PlayerCommand complete_for(const std::uint64_t tick, const tactical::PlayerId issuer, const std::uint64_t sequence,
    const tactical::PlayerId target) {
    tactical::PlayerCommand command{{tick, issuer, sequence}, {}, tactical::BattleCheatPayload{tactical::BattleCheatKind::complete, target, 0}};
    command.debug = true;
    return command;
}

// The unit queue: the front buy is finished by the command and joins the pool, the next one starts its own normal timer.
void test_complete_unit_queue() {
    auto world = debug_session();
    if (!world) return;
    expect(static_cast<bool>(world->submit(buy(10, human, 0, human_station, ship_type)))
        && static_cast<bool>(world->submit(buy(10, human, 1, human_station, ship_type))), "two ships are queued");
    step_to(*world, 20);
    expect(ledger(*world, human)->pool.empty() && ledger(*world, human)->queues[0].size() == 2, "nothing is done before the command");
    expect(static_cast<bool>(world->submit(complete_for(20, human, 2, human))), "complete submits");
    step_to(*world, 21);
    const auto* account = ledger(*world, human);
    expect(account->pool == std::vector<tactical::TypeId>{ship_type}, "the front ship is finished at once");
    expect(account->queues[0].size() == 1 && account->queues[0].front().complete_frame > 20 + 400,
        "only the front entry: the next one starts its own normal build time");
    expect(static_cast<bool>(world->submit(complete_for(30, human, 3, human))), "a second press submits");
    step_to(*world, 31);
    expect(ledger(*world, human)->pool.size() == 2 && ledger(*world, human)->queues[0].empty(), "each press finishes one more entry");
}

// The upgrade queue: an upgrade is recorded as completed by the same press, through the normal production service.
void test_complete_upgrade_queue() {
    auto world = debug_session();
    if (!world) return;
    expect(static_cast<bool>(world->submit(buy(10, human, 0, human_station, queued_upgrade)))
        && static_cast<bool>(world->submit(buy(10, human, 1, human_station, ship_type))), "an upgrade and a ship are queued");
    step_to(*world, 20);
    expect(ledger(*world, human)->queues[1].size() == 1 && ledger(*world, human)->completed.empty(), "the upgrade is pending");
    expect(static_cast<bool>(world->submit(complete_for(20, human, 2, human))), "complete submits");
    step_to(*world, 21);
    const auto* account = ledger(*world, human);
    expect(account->queues[1].empty() && account->completed.size() == 1 && account->completed.front().type == queued_upgrade,
        "the upgrade queue's front is finished and held by its station");
    expect(account->pool == std::vector<tactical::TypeId>{ship_type} && account->queues[0].empty(), "and the unit queue's front with it");
}

// The named player only: the issuer can finish another faction's queues, and its own stay as they were.
void test_complete_other_player() {
    auto world = debug_session();
    if (!world) return;
    expect(static_cast<bool>(world->submit(buy(10, human, 0, human_station, ship_type)))
        && static_cast<bool>(world->submit(buy(10, ai, 0, ai_station, ship_type))), "both sides queue a ship");
    step_to(*world, 20);
    expect(static_cast<bool>(world->submit(complete_for(20, human, 1, ai))), "complete for the other faction submits");
    step_to(*world, 21);
    expect(ledger(*world, ai)->pool == std::vector<tactical::TypeId>{ship_type} && ledger(*world, ai)->queues[0].empty(), "the named player's queue is finished");
    expect(ledger(*world, human)->pool.empty() && ledger(*world, human)->queues[0].size() == 1, "the issuer's own queue is left alone");
}

// An empty queue is a no-op: nothing is invented, the command is still a journaled cheat.
void test_complete_nothing_pending() {
    auto world = debug_session();
    if (!world) return;
    expect(static_cast<bool>(world->submit(complete_for(5, human, 0, human))), "complete with nothing queued submits");
    step_to(*world, 6);
    expect(ledger(*world, human)->pool.empty() && ledger(*world, human)->completed.empty(), "nothing is created");
    expect(world->debug_use().count == 1, "it still counts as a used cheat");
    const auto records = world->debug_use_records(0, 4);
    expect(records.size() == 1 && records.front().verb == "complete" && records.front().accepted, "and is announced as complete");
}

// The refusals: without cheats in the setup, an unknown player, a unit list, no debug wrapper.
void test_complete_refusals() {
    auto locked = debug_session(false);
    if (!locked) return;
    expect(!locked->submit(complete_for(1, human, 0, human)), "a battle that does not permit cheats refuses complete");
    auto world = debug_session();
    if (!world) return;
    expect(!world->submit(complete_for(1, human, 0, 9)), "complete names a declared player");
    auto with_units = complete_for(1, human, 1, human);
    with_units.units = {human_station};
    expect(!world->submit(with_units), "complete lists no unit");
    auto plain = complete_for(1, human, 2, human);
    plain.debug = false;
    expect(!world->submit(plain), "complete needs the debug wrapper");
    auto typed = complete_for(1, human, 3, human);
    std::get<tactical::BattleCheatPayload>(typed.payload).type = ship_type;
    expect(!world->submit(typed), "complete carries no type");
    expect(static_cast<bool>(world->submit(complete_for(1, human, 4, human))), "a valid complete submits");
}

// The replay keeps the command byte for byte, replays to the same state, and every worker count agrees.
void test_complete_replay_and_workers() {
    std::vector<std::vector<std::string>> hashes;
    std::vector<std::vector<std::uint8_t>> replays;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        auto world = debug_session();
        if (!world) return;
        expect(static_cast<bool>(world->submit(buy(10, human, 0, human_station, ship_type)))
            && static_cast<bool>(world->submit(buy(10, human, 1, human_station, queued_upgrade)))
            && static_cast<bool>(world->submit(buy(10, ai, 0, ai_station, ship_type)))
            && static_cast<bool>(world->submit(complete_for(20, human, 2, human)))
            && static_cast<bool>(world->submit(complete_for(25, ai, 1, ai))), "the script submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> row;
        while (world->completed_tick() < 40) {
            const auto stepped = world->step(executor);
            expect(static_cast<bool>(stepped), "the complete script steps");
            if (!stepped) return;
            row.push_back(stepped.value().state_sha256);
        }
        hashes.push_back(std::move(row));
        const auto bytes = tactical::write_replay(world->record());
        expect(static_cast<bool>(bytes), "the replay with the complete command writes");
        if (!bytes) return;
        replays.push_back(bytes.value());
    }
    for (std::size_t index = 1; index < hashes.size(); ++index)
        expect(hashes[index] == hashes[0] && replays[index] == replays[0], "complete gives the same hashes and replay at 1/2/4/8 workers");
    const auto parsed = tactical::parse_replay(replays.front());
    expect(static_cast<bool>(parsed), "the replay parses");
    if (!parsed) return;
    std::size_t completes = 0;
    for (const auto& command : parsed.value().commands) {
        const auto* cheat = std::get_if<tactical::BattleCheatPayload>(&command.payload);
        if (cheat != nullptr && cheat->kind == tactical::BattleCheatKind::complete && command.debug) ++completes;
    }
    expect(completes == 2, "both complete commands round-trip through the replay");
}

// #13444: the standing form of `complete`. From the tick after the switch every build of the issuer finishes at once, one entry
// per queue and tick, with no further command; the other side's builds and a build after `off` take their normal time.
tactical::PlayerCommand instant_build(const std::uint64_t tick, const tactical::PlayerId issuer, const std::uint64_t sequence,
    const std::uint32_t value) {
    tactical::PlayerCommand command{{tick, issuer, sequence}, {}, tactical::BattleCheatPayload{tactical::BattleCheatKind::instant_build, value, 0}};
    command.debug = true;
    return command;
}

void test_instant_build() {
    std::vector<std::vector<std::string>> hashes;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        auto world = debug_session();
        if (!world) return;
        expect(static_cast<bool>(world->submit(instant_build(0, human, 0, 1)))
            && static_cast<bool>(world->submit(buy(10, human, 1, human_station, ship_type)))
            && static_cast<bool>(world->submit(buy(10, human, 2, human_station, ship_type)))
            && static_cast<bool>(world->submit(buy(10, human, 3, human_station, queued_upgrade)))
            && static_cast<bool>(world->submit(buy(10, ai, 0, ai_station, ship_type)))
            && static_cast<bool>(world->submit(instant_build(20, human, 4, tactical::battle_cheat_flip)))
            && static_cast<bool>(world->submit(buy(30, human, 5, human_station, ship_type))), "the instant build script submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> row;
        while (world->completed_tick() < 40) {
            const auto stepped = world->step(executor);
            expect(static_cast<bool>(stepped), "the instant build script steps");
            if (!stepped) return;
            row.push_back(stepped.value().state_sha256);
            const auto* account = ledger(*world, human);
            if (world->completed_tick() == 11)
                expect(account->pool.size() == 1 && account->queues[0].size() == 1 && account->completed.size() == 1,
                    "the front of each queue finishes in the tick it is bought");
            if (world->completed_tick() == 12)
                expect(account->pool.size() == 2 && account->queues[0].empty(), "the next entry finishes one tick later");
        }
        expect(ledger(*world, ai)->pool.empty() && ledger(*world, ai)->queues[0].size() == 1, "the other side builds at its normal pace");
        expect(world->debug_use().instant_build.empty() && ledger(*world, human)->pool.size() == 2
            && ledger(*world, human)->queues[0].size() == 1, "after the flip off a build takes its normal time again");
        const auto records = world->debug_use_records(0, 4);
        expect(records.size() == 2 && records.front().verb == "instantbuild" && records.front().accepted, "both switches are announced");
        hashes.push_back(std::move(row));
        const auto bytes = tactical::write_replay(world->record());
        const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure({});
        expect(parsed && parsed.value() == world->record(), "the switch survives the replay format");
    }
    for (std::size_t index = 1; index < hashes.size(); ++index)
        expect(hashes[index] == hashes[0], "instant build gives the same hashes at 1/2/4/8 workers");

    // A side the computer plays gains nothing from a switch that is on for it.
    auto played = debug_session();
    if (!played) return;
    const auto policy = played->economy().player_at(ai, 0);
    expect(policy && policy->ai, "the fixture's second side is an AI");
    expect(static_cast<bool>(played->submit(instant_build(0, ai, 0, 1)))
        && static_cast<bool>(played->submit(buy(10, ai, 1, ai_station, ship_type))), "the AI side's switch submits");
    step_to(*played, 20);
    expect(ledger(*played, ai)->pool.empty() && ledger(*played, ai)->queues[0].size() == 1, "an AI's builds keep their normal time");
}

} // namespace

void test_battle_complete() {
    test_complete_unit_queue();
    test_complete_upgrade_queue();
    test_complete_other_player();
    test_complete_nothing_pending();
    test_complete_refusals();
    test_complete_replay_and_workers();
    test_instant_build();
}

} // namespace economy_test_support
