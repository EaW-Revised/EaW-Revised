// DC-4 #8372: the tactical debug command (replay opcode 55). Wire round trip, the allow-list, the permission gate,
// live == replay, the derived cheat marker and the battle-debug save section.
#include "../support/check.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/sim/replay.hpp"
#include "eawr/sim/tactical/admission.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace tactical = eawr::sim::tactical;
namespace checkpoint = eawr::checkpoint;

eawr::testing::Checker checker;

void expect(const bool condition, const std::string_view message) { checker.check(condition, message, std::cerr, "FAIL: "); }

tactical::TacticalSetup base_setup(const bool permitted) {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 0, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 1, 1}, {11, 1, 2}};
    setup.debug_permitted = permitted;
    return setup;
}

tactical::PlayerCommand debug_command(const std::uint64_t tick, const std::uint64_t sequence, const std::vector<std::uint64_t> units,
    tactical::CommandPayload payload) {
    tactical::PlayerCommand command{{tick, 1, sequence}, units, std::move(payload)};
    command.debug = true;
    return command;
}

// Two debug commands: invulnerability of unit 10 at tick 0, despawn of unit 11 at tick 1.
std::vector<tactical::PlayerCommand> script() {
    return {debug_command(0, 0, {10}, tactical::ScriptInvulnerablePayload{true}),
        debug_command(1, 1, {11}, tactical::ScriptDespawnPayload{})};
}

std::vector<std::uint8_t> read_bytes(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void test_wire() {
    tactical::TacticalReplay replay{base_setup(true), 4, script()};
    const auto bytes = tactical::write_replay(replay);
    expect(static_cast<bool>(bytes), "a permitted battle's debug commands encode");
    if (!bytes) return;
    const auto parsed = tactical::parse_replay(bytes.value());
    expect(parsed && parsed.value().setup.debug_permitted && parsed.value().commands == replay.commands,
        "the debug permission and every debug command round trip");
    expect(parsed && tactical::write_replay(parsed.value()).value() == bytes.value(), "one encoding per replay");
    // The header carries tag 21; the command record carries opcode 55 and the inner opcode in the flags byte.
    const std::array<std::uint8_t, 4> tag{static_cast<std::uint8_t>(tactical::replay_extension_debug_permitted), 0, 4, 0};
    expect(std::search(bytes.value().begin(), bytes.value().end(), tag.begin(), tag.end()) != bytes.value().end(),
        "header tag 21 is written");
    const std::array<std::uint8_t, 4> record{55, 34, 0, 0};
    expect(std::search(bytes.value().begin(), bytes.value().end(), record.begin(), record.end()) != bytes.value().end(),
        "the invulnerable debug command is opcode 55 with inner opcode 34");

    // Allow-list: an inner opcode that is not listed is refused on parse, whatever the permission.
    for (const std::uint8_t inner : {std::uint8_t{3}, std::uint8_t{2}, std::uint8_t{50}, std::uint8_t{55}, std::uint8_t{0}}) {
        auto forged = bytes.value();
        const auto at = std::search(forged.begin(), forged.end(), record.begin(), record.end());
        if (at == forged.end()) break;
        *(at + 1) = inner;
        expect(!tactical::parse_replay(forged), "a debug command wrapping inner opcode " + std::to_string(inner) + " is refused");
    }
    // An opcode a later change has not registered yet (51 to 54 are batch A) is refused as unsupported, not read as a command.
    {
        auto forged = bytes.value();
        const auto at = std::search(forged.begin(), forged.end(), record.begin(), record.end());
        if (at != forged.end()) {
            *at = 52;
            *(at + 1) = 0;
            expect(!tactical::parse_replay(forged), "an unregistered opcode 52 is refused");
        }
    }
    // ... and on encode: a payload outside the allow-list cannot be marked debug.
    tactical::TacticalReplay listed{base_setup(true), 2,
        {debug_command(0, 0, {10}, tactical::AttackPayload{11})}};
    expect(!tactical::write_replay(listed), "a debug command cannot carry an attack order");
    listed.commands = {debug_command(0, 0, {}, tactical::BuyPayload{1})};
    expect(!tactical::write_replay(listed), "a debug command cannot carry a buy");

    // The permission is part of the agreed setup: without tag 21 every debug command is refused.
    tactical::TacticalReplay unpermitted{base_setup(false), 4, script()};
    expect(!tactical::write_replay(unpermitted), "a battle without the debug tag refuses to record a debug command");
    auto stripped = bytes.value();
    // Remove the 8-byte tag record (tag u16, length u16, version u32) and shrink the header length: the parse refuses.
    const auto found = std::search(stripped.begin(), stripped.end(), tag.begin(), tag.end());
    if (found != stripped.end()) {
        stripped.erase(found, found + 8);
        expect(!tactical::parse_replay(stripped), "a replay with debug commands but no permission tag does not parse");
    }
}

void test_clean_bytes(const std::string& fixtures) {
    // Absent tag = off: the recorded fixture and a plain session write exactly the bytes they always did.
    const auto legacy = read_bytes(fixtures + "/tactical-v2.eawr-replay");
    const auto replay = tactical::parse_replay(legacy);
    expect(replay && !replay.value().setup.debug_permitted, "an existing replay reads as debug off");
    expect(replay && tactical::write_replay(replay.value()).value() == legacy, "debug off keeps every fixture byte");
}

void test_gate() {
    auto denied = tactical::TacticalSession::create(base_setup(false));
    auto allowed = tactical::TacticalSession::create(base_setup(true));
    expect(denied && allowed, "both sessions create");
    if (!denied || !allowed) return;
    expect(!denied.value().debug_permitted() && allowed.value().debug_permitted(), "the session reports its permission");
    const auto command = debug_command(0, 0, {10}, tactical::ScriptInvulnerablePayload{true});
    expect(!denied.value().submit(command), "submit refuses a debug command without permission");
    expect(static_cast<bool>(allowed.value().submit(command)), "submit accepts it with permission");
    tactical::SeatBinding binding{{1}, 1};
    tactical::SeatCommand intent{{0, {1}, 0}, 1, {10}, tactical::ScriptInvulnerablePayload{true}, true};
    expect(static_cast<bool>(tactical::admit_human_command(binding, intent)), "admission passes an allow-listed debug command");
    expect(!denied.value().submit_human(binding, intent, 0), "a human seat is refused without permission");
    intent.payload = tactical::AttackPayload{11};
    expect(!tactical::admit_human_command(binding, intent), "admission refuses a debug command wrapping a non-listed payload");
    intent.debug = false;
    intent.payload = tactical::ScriptInvulnerablePayload{true};
    expect(!tactical::admit_human_command(binding, intent), "the same payload without the debug marker stays engine-only");
    tactical::SeatCommand ok{{0, {1}, 0}, 1, {10}, tactical::ScriptInvulnerablePayload{true}, true};
    auto routed = allowed.value().submit_human(binding, ok, 5);
    expect(routed && routed.value().command.debug && routed.value().command.key.sequence == 5,
        "a human seat's debug command is routed with the permission on and keeps its marker");
}

std::vector<std::string> run_hashes(tactical::TacticalSession& session, const unsigned ticks) {
    std::vector<std::string> hashes;
    for (unsigned tick = 0; tick < ticks; ++tick) {
        auto stepped = session.step(eawr::sim::InlineExecutor{});
        if (!stepped) { hashes.push_back("error:" + stepped.error().message); break; }
        hashes.push_back(stepped.value().state_sha256);
    }
    return hashes;
}

void test_live_equals_replay_and_marker() {
    auto live = tactical::TacticalSession::create(base_setup(true));
    expect(static_cast<bool>(live), "live session creates");
    if (!live) return;
    for (const auto& command : script()) expect(static_cast<bool>(live.value().submit(command)), "debug command submits");
    expect(live.value().debug_use().count == 0, "no debug command has executed before the first tick");
    const auto live_hashes = run_hashes(live.value(), 4);
    expect(live_hashes.size() == 4, "the battle runs");
    const auto use = live.value().debug_use();
    expect(use.count == 2 && use.first_tick == 0 && use.last_tick == 1 && use.last_opcode == 40,
        "the cheat marker is read off the executed commands: count, first tick, last tick, last inner opcode");
    const auto snapshot = live.value().snapshot();
    expect(snapshot && snapshot->debug_use() == use, "the published snapshot carries the same tally");
    expect(snapshot && snapshot->instances().size() == 1, "the despawn debug command removed unit 11 through its own path");

    const auto recorded = tactical::write_replay(live.value().record());
    expect(static_cast<bool>(recorded), "the live battle records");
    if (!recorded) return;
    const auto parsed = tactical::parse_replay(recorded.value());
    expect(static_cast<bool>(parsed), "the recording parses");
    if (!parsed) return;
    auto replayed = tactical::TacticalSession::from_replay(parsed.value(), tactical::TacticalContent{});
    expect(static_cast<bool>(replayed), "the recording replays");
    if (!replayed) return;
    expect(run_hashes(replayed.value(), 4) == live_hashes, "live == replay: every per-tick hash agrees");
    expect(replayed.value().debug_use() == use, "the replayed battle reads the same marker");

    auto clean = tactical::TacticalSession::create(base_setup(true));
    if (clean) {
        run_hashes(clean.value(), 4);
        expect(clean.value().debug_use().count == 0, "a permitted battle that used nothing is clean");
        expect(clean.value().snapshot()->debug_use().count == 0, "its snapshot says so");
    }
}

void test_save_section() {
    namespace cp = checkpoint;
    const eawr::sim::InlineExecutor executor;
    const cp::TacticalSessionFactory factory = [](const tactical::TacticalReplay& log) {
        return tactical::TacticalSession::from_replay(log, tactical::TacticalContent{});
    };
    auto setup = base_setup(true);
    const auto build = cp::tactical_identities(setup.content_identity);
    const auto seats = cp::default_seats(setup);

    auto clean = tactical::TacticalSession::create(setup);
    auto used = tactical::TacticalSession::create(setup);
    if (!clean || !used) { expect(false, "sessions create"); return; }
    for (const auto& command : script()) static_cast<void>(used.value().submit(command));
    run_hashes(clean.value(), 4);
    run_hashes(used.value(), 4);

    const auto clean_bytes = cp::save_tactical_checkpoint(clean.value(), clean.value().pending_commands(), seats, build);
    const auto used_bytes = cp::save_tactical_checkpoint(used.value(), used.value().pending_commands(), seats, build);
    expect(clean_bytes && used_bytes, "both battles save");
    if (!clean_bytes || !used_bytes) return;
    const auto clean_parsed = cp::parse_checkpoint(clean_bytes.value());
    const auto used_parsed = cp::parse_checkpoint(used_bytes.value());
    expect(clean_parsed && !clean_parsed.value().find(cp::SectionId::battle_debug), "a clean save has no battle-debug section");
    expect(used_parsed && used_parsed.value().find(cp::SectionId::battle_debug), "a cheated save carries the battle-debug section");

    auto loaded = cp::load_tactical_checkpoint(used_bytes.value(), build, factory, executor);
    expect(loaded && loaded.value().session.debug_use() == used.value().debug_use(),
        "the marker survives a save and load: the loaded battle reads the same tally");
    expect(loaded && cp::save_tactical_checkpoint(loaded.value().session, loaded.value().session.pending_commands(), loaded.value().seats,
        build).value() == used_bytes.value(), "a loaded cheated battle saves the same bytes");
    expect(static_cast<bool>(cp::load_tactical_checkpoint(clean_bytes.value(), build, factory, executor)), "a clean save loads");

    if (used_parsed) {
        // The section must say what the battle's own log says: removed or altered, the load is refused.
        auto removed = used_parsed.value();
        std::erase_if(removed.sections, [](const cp::Section& section) {
            return section.id == static_cast<std::uint16_t>(cp::SectionId::battle_debug);
        });
        expect(!cp::load_tactical_checkpoint(cp::write_checkpoint(removed).value(), build, factory, executor),
            "a cheated battle's save without its marker is refused");
        auto altered = used_parsed.value();
        for (auto& section : altered.sections)
            if (section.id == static_cast<std::uint16_t>(cp::SectionId::battle_debug)) section.bytes[4] ^= 1U;
        expect(!cp::load_tactical_checkpoint(cp::write_checkpoint(altered).value(), build, factory, executor),
            "an altered marker is refused");
    }
    if (clean_parsed) {
        auto forged = clean_parsed.value();
        forged.sections.push_back({static_cast<std::uint16_t>(cp::SectionId::battle_debug), cp::battle_debug_section_version, false,
            std::vector<std::uint8_t>(32, 0)});
        std::sort(forged.sections.begin(), forged.sections.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        expect(!cp::load_tactical_checkpoint(cp::write_checkpoint(forged).value(), build, factory, executor),
            "a marker on a clean battle is refused");
    }
}

} // namespace

int main(const int argc, const char* const argv[]) {
    if (argc != 2) {
        std::cerr << "usage: tactical_debug_command_tests <fixture-dir>\n";
        return 2;
    }
    test_wire();
    test_clean_bytes(argv[1]);
    test_gate();
    test_live_equals_replay_and_marker();
    test_save_section();
    return checker.finish();
}
