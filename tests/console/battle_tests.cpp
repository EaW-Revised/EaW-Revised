// DC-6 (#8373): the phase 1 battle commands against a synthetic skirmish: the golden transcript (each line's key, output and
// the bytes of every envelope it queues), the spawn cap, the permission, and live == replay of the queued commands.
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/console/battle.hpp"
#include "eawr/sim/replay.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace eawr::presentation::console;
namespace tactical = eawr::sim::tactical;
namespace {

int failures = 0;
void check(const bool condition, const std::string& message) {
    if (!condition) { std::cerr << "FAIL: " << message << '\n'; ++failures; }
}

tactical::TacticalSetup setup() {
    tactical::TacticalSetup value;
    value.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    value.units = {{10, 1, 1}, {11, 1, 1}, {20, 1, 2}};
    value.debug_permitted = true;
    return value;
}

struct Counter final : SequenceSource {
    std::uint64_t next(const tactical::PlayerId issuer) override { return sequences[issuer]++; }
    std::map<tactical::PlayerId, std::uint64_t> sequences;
};

std::string hex(const std::vector<std::uint8_t>& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (const auto byte : bytes) { text.push_back(digits[byte >> 4]); text.push_back(digits[byte & 15]); }
    return text;
}

std::string json(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out + '"';
}

} // namespace

int main(const int argc, const char* const argv[]) {
    if (argc != 3) { std::cerr << "usage: console_battle_tests <script.txt> <golden.jsonl>\n"; return 2; }
    const auto world = setup();
    BattleFacts facts;
    facts.me = 1;
    facts.players = {{1, "FACTION_A", true}, {2, "FACTION_B", true}};
    facts.types = {{1, "TYPE_A", true}, {2, "TYPE_B", false}};
    facts.units = {{10, "TYPE_A"}, {11, "TYPE_A"}, {20, "TYPE_A"}};
    facts.selection = {10, 11};
    facts.cursor = {eawr::sim::math::Fixed::from_raw(1000 * eawr::sim::math::Fixed::scale),
        eawr::sim::math::Fixed::from_raw(2000 * eawr::sim::math::Fixed::scale), {}};
    facts.tick = 5;
    facts.permitted = true;
    Counter counter;
    facts.sequences = &counter;

    std::ifstream script(argv[1]);
    std::ifstream golden_file(argv[2]);
    std::vector<std::string> golden;
    for (std::string line; std::getline(golden_file, line);) { if (!line.empty() && line.back() == '\r') line.pop_back(); golden.push_back(line); }
    std::vector<tactical::PlayerCommand> queued;
    std::vector<std::string> transcript;
    for (std::string line; std::getline(script, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto result = execute_battle_line(line, facts);
        std::ostringstream row;
        row << "{\"input\":" << json(line) << ",\"key\":" << json(result.key) << ",\"text\":" << json(result.text)
            << ",\"speed_rate\":" << (result.speed_rate ? std::to_string(*result.speed_rate) : "null") << ",\"envelopes\":[";
        bool first = true;
        for (const auto& command : result.commands) {
            const auto bytes = tactical::encode_command_body(command, world);
            check(static_cast<bool>(bytes), "an envelope the console queues encodes against the setup: " + line);
            if (!bytes) continue;
            row << (first ? "" : ",") << json(hex(bytes.value()));
            first = false;
            check(command.debug && tactical::command_body_opcode(command) == 55, "every queued command is a debug command");
            queued.push_back(command);
        }
        row << "]}";
        transcript.push_back(row.str());
    }
    check(transcript.size() == golden.size(), "the golden transcript has one row per script line");
    for (std::size_t index = 0; index < transcript.size() && index < golden.size(); ++index)
        if (transcript[index] != golden[index]) {
            check(false, "row " + std::to_string(index) + " differs from the golden transcript");
            std::cerr << "  actual:   " << transcript[index] << "\n  expected: " << golden[index] << '\n';
        }

    // The permission gates the simulation commands, not the local one.
    auto denied = facts;
    denied.permitted = false;
    check(execute_battle_line("money 5", denied).key == "TEXT_EAWR_CONSOLE_ERROR_CONTEXT", "money is refused without the battle's permission");
    check(execute_battle_line("speed 2", denied).speed_rate == 60U, "speed is local and needs no permission");
    // Land uses one complete company per command, with the same reserved reference and typed place.
    auto land = facts;
    land.space = false;
    Counter land_counter;
    land.sequences = &land_counter;
    check(execute_battle_line("spawn TYPE_A 2", land).refused && execute_battle_line("spawn TYPE_B", land).refused
        && land_counter.sequences.empty(), "unsupported land companies and counts reserve no sequence");
    auto ground = world;
    ground.domain = tactical::BattleDomain::land;
    const auto one = execute_battle_line("su TYPE_A 1 p2 5 6", land);
    check(one.commands.size() == 1 && one.commands.front().debug && one.commands.front().key.player_id == 1
        && std::get<tactical::ScriptCreateObjectPayload>(one.commands.front().payload).owner == 2
        && static_cast<bool>(tactical::encode_command_body(one.commands.front(), ground)), "land accepts a typed spawn for another player");
    check(execute_battle_line("spawnunit TYPE_A", land).refused, "the typed command does not claim the armed-click verb");
    // The cap: exactly 50 passes, 51 does not.
    check(execute_battle_line("spawn TYPE_A 50", facts).commands.size() == 50, "a spawn of 50 queues 50 creations");
    check(execute_battle_line("spawn TYPE_A 51", facts).refused && execute_battle_line("spawn TYPE_A 0", facts).refused, "the count is capped, not clamped");
    // No cursor, no creation at it.
    auto blind = facts;
    blind.cursor.reset();
    check(execute_battle_line("spawn TYPE_A", blind).refused && !execute_battle_line("spawn TYPE_A 1 me 5 6", blind).refused,
        "the cursor target needs a cursor; explicit coordinates do not");
    // Every creation names its own reference block.
    {
        const auto many = execute_battle_line("spawn TYPE_A 50", facts);
        std::map<std::uint64_t, int> references;
        for (const auto& command : many.commands) ++references[std::get<tactical::ScriptCreateObjectPayload>(command.payload).identity];
        check(references.size() == 50, "fifty creations hold fifty distinct references");
    }

    // live == replay: the queued commands run on a live session, are recorded, and replay to the same hashes.
    auto live = tactical::TacticalSession::create(world);
    check(static_cast<bool>(live), "the live session creates");
    if (live) {
        std::stable_sort(queued.begin(), queued.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
        for (const auto& command : queued) check(static_cast<bool>(live.value().submit(command)), "the live session accepts a queued command");
        std::vector<std::string> live_hashes;
        for (unsigned tick = 0; tick < 8; ++tick) {
            auto stepped = live.value().step(eawr::sim::InlineExecutor{});
            check(static_cast<bool>(stepped), "the live battle steps");
            if (!stepped) break;
            live_hashes.push_back(stepped.value().state_sha256);
        }
        const auto bytes = tactical::write_replay(live.value().record());
        check(static_cast<bool>(bytes), "the battle records");
        if (bytes) {
            const auto parsed = tactical::parse_replay(bytes.value());
            check(static_cast<bool>(parsed), "the recording parses");
            if (parsed) {
                auto replayed = tactical::TacticalSession::from_replay(parsed.value(), tactical::TacticalContent{});
                check(static_cast<bool>(replayed), "the recording replays");
                if (replayed) {
                    std::vector<std::string> replay_hashes;
                    for (unsigned tick = 0; tick < 8; ++tick) {
                        auto stepped = replayed.value().step(eawr::sim::InlineExecutor{});
                        if (!stepped) break;
                        replay_hashes.push_back(stepped.value().state_sha256);
                    }
                    check(live_hashes.size() == 8 && live_hashes == replay_hashes, "live == replay for the console's commands");
                    check(replayed.value().debug_use() == live.value().debug_use() && live.value().debug_use().count == queued.size(),
                        "every queued command executed and is counted as a cheat");
                }
            }
        }
    }

    // Registry: every battle command registers (a verb for each non-local one) and has a help text.
    Registry registry;
    for (const auto& command : battle_commands()) check(registry.add(command), "register " + command.name);
    eawr::data::ui::TextDatabase database;
    eawr::data::ui::TextLookup lookup(database);
    for (const auto& command : battle_commands()) check(lookup.contains(command.help_key), "help text for " + command.name);
    return failures == 0 ? 0 : 1;
}
