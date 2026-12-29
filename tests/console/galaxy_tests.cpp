// DC-5 (#8378): the phase 1 galaxy commands against synthetic galaxy facts: the golden transcript (each line's key, output,
// speed, reveal and the bytes of every envelope it queues), the permission, the caps, the fog rule for names and the help
// texts. The campaign side (each verb applied live, replayed from the journal and restored directly on 1/2/4/8 workers) is
// game_checkpoint_tests `debug_console_phase1`.
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/console/galaxy.hpp"
#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/debug_console.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace eawr::presentation::console;
namespace gc = eawr::sim::galactic;
namespace {

int failures = 0;
void check(const bool condition, const std::string& message) {
    if (!condition) { std::cerr << "FAIL: " << message << '\n'; ++failures; }
}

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

GalaxyFacts facts() {
    GalaxyFacts value;
    value.me = 1;
    value.players = {{1, "FACTION_A", 2}, {2, "FACTION_B", 1}};
    value.planets = {{101, "PLANET_A"}, {102, "PLANET_B"}};
    value.types = {{1000, "TYPE_A"}};
    // FACTION_B's fleet 203 is fogged: the host does not lend it.
    value.objects = {{201, "FLEET_A"}, {202, "FLEET_B"}};
    value.selection = {201};
    value.here = 101;
    value.permitted = true;
    return value;
}

} // namespace

int main(const int argc, const char* const argv[]) {
    if (argc != 3) { std::cerr << "usage: console_galaxy_tests <script.txt> <golden.jsonl>\n"; return 2; }
    const auto world = facts();
    std::ifstream script(argv[1]);
    std::ifstream golden_file(argv[2]);
    std::vector<std::string> golden;
    for (std::string line; std::getline(golden_file, line);) { if (!line.empty() && line.back() == '\r') line.pop_back(); golden.push_back(line); }
    std::vector<std::string> transcript;
    for (std::string line; std::getline(script, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto result = execute_galaxy_line(line, world);
        std::ostringstream row;
        row << "{\"input\":" << json(line) << ",\"key\":" << json(result.key) << ",\"text\":" << json(result.text)
            << ",\"speed\":" << (result.speed ? std::to_string(result.speed->raw()) : "null")
            << ",\"reveal\":" << (result.reveal ? (*result.reveal ? "true" : "false") : "null") << ",\"envelopes\":[";
        bool first = true;
        for (const auto& payload : result.commands) {
            const auto* envelope = std::get_if<gc::DebugConsoleCommand>(&payload);
            check(envelope != nullptr && gc::debug_console_shape_problem(envelope->verb, envelope->version, envelope->args.size()).empty(),
                "every queued command is a well-shaped debug envelope: " + line);
            row << (first ? "" : ",") << json(hex(gc::encode_payload(payload)));
            first = false;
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

    // RCC-014/100/111/096: aliases dispatch through the normal permission and order paths.
    check(execute_galaxy_line("$ 5", world).commands == execute_galaxy_line("money 5", world).commands, "RCC-014 money alias");
    check(execute_galaxy_line("TechLevel 3", world).commands == execute_galaxy_line("tech 3", world).commands, "RCC-100 tech alias");
    // #10840: the line names the level the simulation sets, at most the player's own maximum (WGEP-42).
    auto capped = world; capped.players.front().maximum_tech = 3;
    check(execute_galaxy_line("tech 5", capped).text == "tech 3 FACTION_A (p1)" && !execute_galaxy_line("tech 5", capped).refused,
        "WGEP-42 the tech line shows the clamped level");
    check(execute_galaxy_line("tech 6", capped).refused, "a level past the supported maximum is still refused");
    auto revealed = world; revealed.reveal = true;
    check(execute_galaxy_line("RevealAll", revealed).reveal == true, "RCC-111 one-way reveal alias");
    check(execute_galaxy_line("viewall", revealed).refused, "RCC-096 distinct diagnostic view is unavailable");
    check(execute_galaxy_line("RevealAll off", world).refused, "RCC-111 takes no arguments");
    check(execute_galaxy_line("$", world).refused, "RCC-014 missing amount difference");
    check(execute_galaxy_line("techleve 3", world).refused, "RCC-M03 unknown prefix refused");
    check(!execute_galaxy_line("complete 1", world).refused && !execute_galaxy_line("Victory FACTION_A", world).refused,
        "RCC-101/117 player id and faction resolve");
    auto pending = world; pending.victory_pending = true;
    check(execute_galaxy_line("Victory FACTION_A", pending).refused &&
        execute_galaxy_line("Victory FACTION_A", pending).key == "TEXT_EAWR_CONSOLE_GC_VICTORY_PENDING", "RCC-117 pending winner refusal");
    // The permission gates the simulation commands; speed (the shared order) and the draw-only reveal need none.
    auto denied = world;
    denied.permitted = false;
    for (const auto* line : {"money 5", "spawn TYPE_A", "kill sel", "conquer PLANET_B", "tech"})
        check(execute_galaxy_line(line, denied).key == "TEXT_EAWR_CONSOLE_ERROR_CONTEXT", std::string(line) + " is refused without permission");
    check(execute_galaxy_line("speed 2", denied).speed.has_value(), "speed needs no debug permission");
    check(execute_galaxy_line("reveal on", denied).reveal == true, "reveal is draw-only and needs no debug permission");
    // The spawn cap: exactly 50 passes, 51 does not; no planet selected, no `here`.
    check(!execute_galaxy_line("spawn TYPE_A 50", world).refused && execute_galaxy_line("spawn TYPE_A 51", world).refused,
        "the spawn count is capped, not clamped");
    auto nowhere = world;
    nowhere.here.reset();
    check(execute_galaxy_line("spawn TYPE_A", nowhere).refused && !execute_galaxy_line("spawn TYPE_A 1 me PLANET_A", nowhere).refused,
        "spawn needs a selected planet or a named one");
    // Owner 12-09: money, tech, owner, spawn, complete and victory take any player (an AI enemy included); balance lists them all.
    {
        auto rich = world;
        rich.players = {{1, "FACTION_A", 2, false, 1000}, {2, "FACTION_B", 1, true, 25}};
        check(!execute_galaxy_line("money 50 p2", rich).refused && !execute_galaxy_line("tech 3 FACTION_B", rich).refused
            && !execute_galaxy_line("complete p2", rich).refused, "the galaxy's player commands take an AI enemy");
        const auto all = execute_galaxy_line("balance", rich);
        check(!all.refused && all.commands.empty() && all.listing == "p1 FACTION_A (human): 1000 credits\np2 FACTION_B (AI): 25 credits",
            "balance lists every player: " + all.listing);
        check(execute_galaxy_line("bal 2", rich).listing == "p2 FACTION_B (AI): 25 credits", "balance takes one player");
        check(execute_galaxy_line("balance", denied).refused, "balance needs the game's cheat permission");
        const auto rows = GalaxyNames(rich).names(ArgumentType::faction);
        check(std::any_of(rows.begin(), rows.end(), [](const auto& name) { return name.display == "p2 FACTION_B (AI)"; }),
            "the suggestions carry slot and human or AI");
    }
    // #13445: the standing build switch is always the typist's own faction, and the session decides a flip.
    for (const auto& [line, mode] : {std::pair{"instantbuild", gc::debug_switch_flip}, std::pair{"instantbuild on", std::uint8_t{1}},
             std::pair{"InstantBuild off", std::uint8_t{0}}}) {
        const auto result = execute_galaxy_line(line, world);
        const auto* envelope = result.commands.size() == 1 ? std::get_if<gc::DebugConsoleCommand>(&result.commands.front()) : nullptr;
        check(!result.refused && envelope && gc::decode_debug_instant_build(*envelope) == gc::DebugInstantBuildArgs{world.me, mode},
            std::string(line) + " sends the typist's faction and the wanted state");
    }
    check(execute_galaxy_line("instantbuild p2", world).refused && execute_galaxy_line("instantbuild on p2", world).refused,
        "instantbuild takes no player");
    check(execute_galaxy_line("instantbuild", denied).refused, "instantbuild needs the game's cheat permission");
    // #10012: the id a player needs for `kill`: `selected` names the selected fleet, and every fleet name carries its planet.
    {
        auto map = world;
        map.objects = {{201, "FACTION_A", 101, 4}, {202, "FACTION_B", 102, 0}, {204, "FACTION_B", {}, 2}};
        const auto one = execute_galaxy_line("selected", map);
        check(!one.refused && one.commands.empty() && one.listing == "201 FACTION_A @ PLANET_A, 4 units", "selected names the fleet: " + one.listing);
        map.selection = {202, 204};
        check(execute_galaxy_line("selected", map).listing == "202 FACTION_B @ PLANET_B\n204 FACTION_B, 2 units",
            "an unknown count is left out and a fleet on the move has no planet: " + execute_galaxy_line("selected", map).listing);
        for (const auto& none : {std::vector<eawr::sim::EntityId>{}, std::vector<eawr::sim::EntityId>{203}}) {
            map.selection = none;
            const auto refused = execute_galaxy_line("selected", map);
            check(refused.refused && refused.key == "TEXT_EAWR_CONSOLE_GC_SELECTED_NONE" && refused.text.empty(),
                "no selection, or a fogged one, says so and names nothing");
        }
        const auto rows = GalaxyNames(map).names(ArgumentType::fleet);
        check(rows.size() == 3 && rows[0].name == "201" && rows[0].display == "FACTION_A @ PLANET_A" && rows[1].display == "FACTION_B @ PLANET_B"
            && rows[2].display == "FACTION_B", "the list and the suggestions show id, faction and planet");
    }
    // Fog: a fleet the host does not lend is neither offered nor taken.
    const GalaxyNames names(world);
    const auto fleets = names.names(ArgumentType::fleet);
    check(std::none_of(fleets.begin(), fleets.end(), [](const auto& name) { return name.id == 203; }), "a fogged fleet is never listed");
    check(execute_galaxy_line("kill 203", world).refused, "a fogged fleet cannot be killed by id");
    // Registry: every galaxy command registers, each simulation command names its verb, and has a help text.
    Registry registry;
    for (const auto& command : galaxy_commands()) {
        check(registry.add(command), "register " + command.name);
        check((command.kind == CommandKind::simulation) == command.verb.has_value(), "a verb for each simulation command: " + command.name);
        if (command.verb) check(gc::find_debug_verb(*command.verb) != nullptr, "the verb is in the sim table: " + command.name);
    }
    eawr::data::ui::TextDatabase database;
    eawr::data::ui::TextLookup lookup(database);
    for (const auto& command : galaxy_commands()) check(lookup.contains(command.help_key), "help text for " + command.name);
    for (const auto* key : {"TEXT_EAWR_CONSOLE_GC_REVEAL_ON", "TEXT_EAWR_CONSOLE_GC_REVEAL_OFF", "TEXT_EAWR_CONSOLE_GC_QUEUED",
             "TEXT_EAWR_CONSOLE_GC_SPEED_SET", "TEXT_EAWR_CONSOLE_GC_SELECTED_NONE", "TEXT_EAWR_CONSOLE_UNITS_WORD"})
        check(lookup.contains(key), std::string("text ") + key);
    return failures == 0 ? 0 : 1;
}
