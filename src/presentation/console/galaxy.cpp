#include "eawr/presentation/console/galaxy.hpp"

#include "eawr/sim/galactic/debug_console.hpp"

#include <algorithm>
#include <utility>

namespace eawr::presentation::console {
namespace {

namespace gc = sim::galactic;
using sim::math::Fixed;

constexpr unsigned galaxy_context = static_cast<unsigned>(Context::galaxy);

GalaxyResult refuse(std::string key, std::string text = {}) {
    GalaxyResult result;
    result.key = std::move(key);
    result.text = std::move(text);
    result.refused = true;
    return result;
}
GalaxyResult bad_argument(std::string text = {}) { return refuse("TEXT_EAWR_CONSOLE_ERROR_ARGUMENT", std::move(text)); }

const GalaxyPlayer* player_row(const GalaxyFacts& facts, const gc::PlayerId id) {
    const auto found = std::find_if(facts.players.begin(), facts.players.end(), [id](const auto& row) { return row.id == id; });
    return found == facts.players.end() ? nullptr : &*found;
}
// A player as the lists show it: slot, name and who plays it (`p2 Rebel Alliance (AI)`).
FactionHint hint_of(const GalaxyFacts& facts, const GalaxyPlayer& player) {
    return {player.id, player.faction.empty() ? facts.empty_faction_label : player.faction, player.ai ? facts.words.ai : facts.words.human};
}

std::string player_name(const GalaxyFacts& facts, const gc::PlayerId id) {
    const auto* row = player_row(facts, id);
    return faction_echo({id, row != nullptr && !row->faction.empty() ? row->faction : facts.empty_faction_label});
}
std::string planet_name(const GalaxyFacts& facts, const gc::PlanetId id) {
    const auto found = std::find_if(facts.planets.begin(), facts.planets.end(), [id](const auto& row) { return row.id == id; });
    return found == facts.planets.end() ? std::to_string(id) : found->name;
}
std::string type_name(const GalaxyFacts& facts, const gc::TypeId id) {
    const auto found = std::find_if(facts.types.begin(), facts.types.end(), [id](const auto& row) { return row.id == id; });
    return found == facts.types.end() ? std::to_string(id) : found->name;
}

// A fleet as the player reads it: its owner's faction and the planet it orbits, `Rebel Alliance @ Kuat`.
std::string fleet_label(const GalaxyFacts& facts, const GalaxyObject& fleet) {
    return fleet.planet ? fleet.name + " @ " + planet_name(facts, *fleet.planet) : fleet.name;
}

GalaxyResult queued(std::string key, std::string text, std::vector<gc::CommandPayload> commands) {
    GalaxyResult result;
    result.key = std::move(key);
    result.text = std::move(text);
    result.commands = std::move(commands);
    return result;
}

GalaxyResult run_money(const ParseResult& parsed, const GalaxyFacts& facts) {
    const auto amount = *parsed.values[0].number;
    if (amount == 0 || amount > galaxy_money_cap || amount < -galaxy_money_cap) return bad_argument();
    const auto player = static_cast<gc::PlayerId>(*parsed.values[1].id);
    if (player_row(facts, player) == nullptr) return bad_argument();
    return queued("TEXT_EAWR_CONSOLE_GC_MONEY", "money " + std::to_string(amount) + " " + player_name(facts, player),
        {gc::encode_debug_verb(gc::DebugMoneyArgs{player, amount})});
}

GalaxyResult run_spawn(const ParseResult& parsed, const GalaxyFacts& facts) {
    const auto type = static_cast<gc::TypeId>(*parsed.values[0].id);
    const auto count = parsed.values[1].number.value_or(1);
    if (count < 1 || count > gc::debug_spawn_count_cap) return bad_argument();
    const auto player = static_cast<gc::PlayerId>(*parsed.values[2].id);
    if (player_row(facts, player) == nullptr) return bad_argument();
    const auto planet = static_cast<gc::PlanetId>(*parsed.values[3].id);
    return queued("TEXT_EAWR_CONSOLE_GC_SPAWN", "spawn " + std::to_string(count) + " " + type_name(facts, type) + " "
        + player_name(facts, player) + " " + planet_name(facts, planet),
        {gc::encode_debug_verb(gc::DebugSpawnArgs{player, planet, type, static_cast<std::uint8_t>(count)})});
}

GalaxyResult run_kill(const ParseResult& parsed) {
    auto objects = parsed.values[0].ids;
    std::sort(objects.begin(), objects.end());
    objects.erase(std::unique(objects.begin(), objects.end()), objects.end());
    if (objects.empty() || objects.size() > galaxy_kill_cap) return bad_argument();
    std::vector<gc::CommandPayload> commands;
    std::string text = "kill";
    for (const auto object : objects) {
        commands.push_back(gc::encode_debug_verb(gc::DebugKillArgs{object}));
        text += " " + std::to_string(object);
    }
    return queued("TEXT_EAWR_CONSOLE_GC_KILL", std::move(text), std::move(commands));
}

GalaxyResult run_owner(const ParseResult& parsed, const GalaxyFacts& facts) {
    const auto planet = static_cast<gc::PlanetId>(*parsed.values[0].id);
    const auto player = static_cast<gc::PlayerId>(*parsed.values[1].id);
    if (player_row(facts, player) == nullptr) return bad_argument();
    return queued("TEXT_EAWR_CONSOLE_GC_OWNER", "owner " + planet_name(facts, planet) + " -> " + player_name(facts, player),
        {gc::encode_debug_verb(gc::DebugPlanetOwnerArgs{planet, player})});
}

GalaxyResult run_tech(const ParseResult& parsed, const GalaxyFacts& facts) {
    const auto player = static_cast<gc::PlayerId>(*parsed.values[1].id);
    const auto* row = player_row(facts, player);
    if (row == nullptr) return bad_argument();
    // No level: one above the current level.
    const auto level = parsed.values[0].number.value_or(row->tech + 1);
    if (level < 0) return bad_argument();
    if (level > facts.maximum_tech) {
        GalaxyResult refused;
        refused.refused = true;
        refused.key = "TEXT_EAWR_CONSOLE_GC_TECH_LIMIT";
        refused.text = std::to_string(facts.maximum_tech);
        return refused;
    }
    // WGEP-42: the simulation clamps the level to the player's own maximum, so the line names the level that will be set.
    const auto shown = row->maximum_tech ? std::min(level, *row->maximum_tech) : level;
    return queued("TEXT_EAWR_CONSOLE_GC_TECH", "tech " + std::to_string(shown) + " " + player_name(facts, player),
        {gc::encode_debug_verb(gc::DebugTechArgs{player, level})});
}

// `balance [player]`: one line per player (or the one named): slot, name, who plays it and its credits. Local; nothing is sent.
GalaxyResult run_balance(const ParseResult& parsed, const GalaxyFacts& facts) {
    GalaxyResult result;
    result.key = "TEXT_EAWR_CONSOLE_GC_BALANCE";
    for (const auto& row : facts.players) {
        if (parsed.values[0].id && *parsed.values[0].id != row.id) continue;
        if (!result.listing.empty()) result.listing += '\n';
        result.listing += faction_label(hint_of(facts, row)) + ": " + (row.credits < 0 ? std::string("?") : std::to_string(row.credits))
            + " " + facts.words.credits;
    }
    if (result.listing.empty()) return bad_argument();
    return result;
}

// `selected`: one line per selected fleet, `id Faction @ Planet, 4 units`. Local; nothing is sent.
GalaxyResult run_selected(const GalaxyFacts& facts) {
    GalaxyResult result;
    result.key = "TEXT_EAWR_CONSOLE_GC_SELECTED";
    for (const auto id : facts.selection) {
        const auto fleet = std::find_if(facts.objects.begin(), facts.objects.end(), [id](const auto& row) { return row.id == id; });
        if (fleet == facts.objects.end()) continue; // no longer on the map this player sees
        if (!result.listing.empty()) result.listing += '\n';
        result.listing += std::to_string(id) + " " + fleet_label(facts, *fleet);
        if (fleet->members != 0) result.listing += ", " + std::to_string(fleet->members) + " " + facts.words.units;
    }
    if (result.listing.empty()) return refuse("TEXT_EAWR_CONSOLE_GC_SELECTED_NONE");
    return result;
}

GalaxyResult run_speed(const ParseResult& parsed) {
    const auto factor = parsed.values[0].number;
    if (!factor || *factor <= 0) return bad_argument();
    GalaxyResult result;
    result.key = "TEXT_EAWR_CONSOLE_GC_SPEED";
    result.speed = Fixed::from_raw(*factor);
    return result;
}

GalaxyResult run_reveal(const ParseResult& parsed, const GalaxyFacts& facts) {
    GalaxyResult result;
    result.key = "TEXT_EAWR_CONSOLE_GC_REVEAL";
    result.reveal = parsed.values[0].boolean.value_or(!facts.reveal);
    return result;
}

} // namespace

const std::vector<Command>& galaxy_commands() {
    static const std::vector<Command> commands{
        {"money", {"cash"}, {{"amount", ArgumentType::integer, false, ""}, {"faction", ArgumentType::faction, true, "me"}},
            "TEXT_EAWR_CONSOLE_GC_MONEY", galaxy_context, CommandKind::simulation, gc::debug_verbs::money},
        {"spawn", {"su"}, {{"type", ArgumentType::type, false, ""}, {"count", ArgumentType::integer, true, "1"},
            {"faction", ArgumentType::faction, true, "me"}, {"planet", ArgumentType::planet, true, "here"}},
            "TEXT_EAWR_CONSOLE_GC_SPAWN", galaxy_context, CommandKind::simulation, gc::debug_verbs::spawn},
        {"kill", {"destroy"}, {{"target", ArgumentType::fleet, true, "sel"}},
            "TEXT_EAWR_CONSOLE_GC_KILL", galaxy_context, CommandKind::simulation, gc::debug_verbs::kill},
        {"owner", {"conquer"}, {{"planet", ArgumentType::planet, false, ""}, {"faction", ArgumentType::faction, true, "me"}},
            "TEXT_EAWR_CONSOLE_GC_OWNER", galaxy_context, CommandKind::simulation, gc::debug_verbs::set_planet_owner},
        {"tech", {"techup"}, {{"level", ArgumentType::integer, true, ""}, {"faction", ArgumentType::faction, true, "me"}},
            "TEXT_EAWR_CONSOLE_GC_TECH", galaxy_context, CommandKind::simulation, gc::debug_verbs::tech},
        {"balance", {"credits", "bal"}, {{"faction", ArgumentType::faction, true, ""}},
            "TEXT_EAWR_CONSOLE_GC_BALANCE", galaxy_context, CommandKind::local, {}},
        {"selected", {}, {}, "TEXT_EAWR_CONSOLE_GC_SELECTED", galaxy_context, CommandKind::local, {}},
        {"complete", {}, {{"player", ArgumentType::faction, false, ""}},
            "TEXT_EAWR_CONSOLE_GC_COMPLETE", galaxy_context, CommandKind::simulation, gc::debug_verbs::complete},
        {"instantbuild", {}, {{"shown", ArgumentType::boolean, true, ""}},
            "TEXT_EAWR_CONSOLE_GC_INSTANTBUILD", galaxy_context, CommandKind::simulation, gc::debug_verbs::instant_build},
        {"victory", {}, {{"faction", ArgumentType::faction, false, ""}},
            "TEXT_EAWR_CONSOLE_GC_VICTORY", galaxy_context, CommandKind::simulation, gc::debug_verbs::victory},
        // The shared speed order the clock bar sends (not a cheat: the session applies its own limits).
        {"speed", {"sp"}, {{"factor", ArgumentType::number, false, ""}},
            "TEXT_EAWR_CONSOLE_GC_SPEED", galaxy_context, CommandKind::local, {}},
        // Draw-only and local to this screen: the simulation, saves and replays never see it (no verb).
        {"reveal", {"fow"}, {{"shown", ArgumentType::boolean, true, ""}},
            "TEXT_EAWR_CONSOLE_GC_REVEAL", galaxy_context, CommandKind::local, {}},
        // Draw-only and local too (#10137).
        {"debug_ids", {}, {{"shown", ArgumentType::boolean, true, ""}},
            "TEXT_EAWR_CONSOLE_DEBUG_IDS", galaxy_context, CommandKind::local, {}},
    };
    return commands;
}

std::vector<Name> GalaxyNames::names(const ArgumentType type) const {
    std::vector<Name> names;
    switch (type) {
    case ArgumentType::faction:
        names.push_back({"me", "me", facts_.me});
        for (const auto& player : facts_.players)
            names.push_back(faction_hints({hint_of(facts_, player)}).front());
        break;
    case ArgumentType::planet:
        if (facts_.here) names.push_back({"here", planet_name(facts_, *facts_.here), *facts_.here});
        for (const auto& planet : facts_.planets) names.push_back({planet.name, planet.name, planet.id});
        break;
    case ArgumentType::type:
        for (const auto& entry : facts_.types) names.push_back({entry.name, entry.name, entry.id});
        break;
    case ArgumentType::fleet:
        for (const auto& object : facts_.objects) names.push_back({std::to_string(object.id), fleet_label(facts_, object), object.id});
        break;
    default:
        break;
    }
    return names;
}

std::vector<std::uint64_t> GalaxyNames::selection(const ArgumentType type) const {
    return type == ArgumentType::fleet ? facts_.selection : std::vector<std::uint64_t>{};
}

GalaxyResult execute_galaxy_line(const std::string_view line, const GalaxyFacts& facts) {
    const auto tokens = tokenize(line);
    if (!tokens.error.empty()) return refuse("TEXT_EAWR_CONSOLE_ERROR_SYNTAX");
    if (tokens.values.empty()) return {};
    const auto* command = find_command(galaxy_commands(), tokens.values.front());
    if (command == nullptr) return refuse("TEXT_EAWR_CONSOLE_ERROR_UNKNOWN");
    // Simulation commands need the galaxy's permission; nothing is queued without it (the session refuses it as well).
    if (command->kind == CommandKind::simulation && !facts.permitted) return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    std::vector<std::string> args(tokens.values.begin() + 1, tokens.values.end());
    if (const auto* alias = find_retail_alias(tokens.values.front(), galaxy_context); alias && !alias->argument.empty()) {
        if (!args.empty()) return bad_argument();
        args.emplace_back(alias->argument);
    }
    const GalaxyNames names(facts);
    const auto parsed = parse_arguments(*command, args, names);
    if (!parsed.error.empty()) {
        std::string suggestions;
        for (const auto& suggestion : parsed.suggestions) { if (!suggestions.empty()) suggestions += ' '; suggestions += suggestion.faction_hint ? suggestion.display : suggestion.name; }
        return refuse(parsed.error, std::move(suggestions));
    }
    if (command->name == "money") return run_money(parsed, facts);
    if (command->name == "spawn") return run_spawn(parsed, facts);
    if (command->name == "kill") return run_kill(parsed);
    if (command->name == "owner") return run_owner(parsed, facts);
    if (command->name == "tech") return run_tech(parsed, facts);
    if (command->name == "complete" || command->name == "victory") {
        if (command->name == "victory" && facts.victory_pending)
            return refuse("TEXT_EAWR_CONSOLE_GC_VICTORY_PENDING");
        const auto player = static_cast<gc::PlayerId>(*parsed.values[0].id);
        if (!player_row(facts, player)) return bad_argument();
        const auto payload = command->name == "complete" ? gc::encode_debug_verb(gc::DebugCompleteArgs{player})
                                                          : gc::encode_debug_verb(gc::DebugVictoryArgs{player});
        return queued(command->help_key, command->name + " " + player_name(facts, player), {payload});
    }
    if (command->name == "instantbuild") {
        // #13445: always the typist's own faction. With no word the session flips its own state, in command order.
        const auto word = parsed.values[0].boolean;
        const auto mode = word ? static_cast<std::uint8_t>(*word ? 1 : 0) : gc::debug_switch_flip;
        return queued(command->help_key, std::string("instantbuild ") + (!word ? "toggled" : *word ? "on" : "off"),
            {gc::encode_debug_verb(gc::DebugInstantBuildArgs{facts.me, mode})});
    }
    if (command->name == "balance") return facts.permitted ? run_balance(parsed, facts) : refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    if (command->name == "selected") return run_selected(facts);
    if (command->name == "speed") return run_speed(parsed);
    if (command->name == "debug_ids") {
        // Sends nothing, but the viewer shows only where the console could run a command on the id.
        if (!facts.permitted) return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
        GalaxyResult result;
        result.key = "TEXT_EAWR_CONSOLE_DEBUG_IDS";
        result.debug_ids = parsed.values[0].boolean.value_or(!facts.debug_ids);
        return result;
    }
    return run_reveal(parsed, facts);
}

bool GalaxyConsole::refresh() const {
    facts_ = GalaxyFacts{};
    return link_.facts(facts_);
}

bool GalaxyConsole::active() const { return refresh(); }

CheatStatus GalaxyConsole::cheats() const {
    if (!refresh()) return {};
    return {facts_.permitted, link_.cheats_used()};
}

const NameIndex& GalaxyConsole::names() const {
    refresh();
    return names_;
}

const std::vector<Command>& GalaxyConsole::commands() const {
    static const std::vector<Command> none;
    return refresh() ? galaxy_commands() : none;
}

ConsoleHost::ModeOutcome GalaxyConsole::run(const std::string_view line, const ConsoleHost& host) {
    const auto text = [&host](const std::string_view key) { return host.text(key); };
    if (!refresh()) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
    auto result = execute_galaxy_line(line, facts_);
    if (result.refused) return {true, result.text.empty() ? text(result.key) : text(result.key) + ": " + result.text};
    if (!result.listing.empty()) return {false, result.listing};
    if (result.speed) {
        if (!link_.set_speed(*result.speed)) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
        return {false, text("TEXT_EAWR_CONSOLE_GC_SPEED_SET")};
    }
    if (result.reveal) {
        if (!link_.set_reveal(*result.reveal)) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
        return {false, text(*result.reveal ? "TEXT_EAWR_CONSOLE_GC_REVEAL_ON" : "TEXT_EAWR_CONSOLE_GC_REVEAL_OFF")};
    }
    if (result.debug_ids) {
        if (!link_.set_debug_ids(*result.debug_ids)) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
        return {false, text(*result.debug_ids ? "TEXT_EAWR_CONSOLE_DEBUG_IDS_ON" : "TEXT_EAWR_CONSOLE_DEBUG_IDS_OFF")};
    }
    if (result.commands.empty()) return {};
    if (!link_.submit(std::move(result.commands))) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
    return {false, text("TEXT_EAWR_CONSOLE_GC_QUEUED") + " " + result.text};
}

} // namespace eawr::presentation::console
