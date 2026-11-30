#include "eawr/presentation/console/battle.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <utility>

namespace eawr::presentation::console {
namespace {

namespace tactical = sim::tactical;
using sim::math::Fixed;

constexpr unsigned skirmish_and_gc_battle = static_cast<unsigned>(Context::skirmish) | static_cast<unsigned>(Context::gc_battle);
constexpr std::uint16_t verb_money = 100, verb_spawn = 101, verb_kill = 102, verb_reveal = 103;
constexpr std::int64_t money_cap = 1'000'000'000;
// A normal kill: far beyond any hull, so the unit dies as in combat.
constexpr std::int64_t lethal_damage = 1'000'000'000;

std::string lower(std::string_view text) {
    std::string out;
    for (const unsigned char c : text) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

BattleResult refuse(std::string key, std::string text = {}) {
    BattleResult result;
    result.key = std::move(key);
    result.text = std::move(text);
    result.refused = true;
    return result;
}
BattleResult bad_argument(std::string text = {}) { return refuse("TEXT_EAWR_CONSOLE_ERROR_ARGUMENT", std::move(text)); }

const BattlePlayer* player_row(const BattleFacts& facts, const tactical::PlayerId id) {
    const auto found = std::find_if(facts.players.begin(), facts.players.end(), [id](const auto& row) { return row.id == id; });
    return found == facts.players.end() ? nullptr : &*found;
}

tactical::PlayerCommand debug_command(const BattleFacts& facts, const tactical::PlayerId issuer,
    std::vector<sim::EntityId> units, tactical::CommandPayload payload) {
    tactical::PlayerCommand command{{facts.tick, issuer, facts.sequences->next(issuer)}, std::move(units), std::move(payload)};
    command.debug = true;
    return command;
}

// The point an argument names, in world coordinates: `cursor`, `camera` or two numbers (x y on the battle plane).
std::optional<sim::math::Vec3> point_of(const ParsedArgument& argument, const BattleFacts& facts) {
    const auto word = lower(argument.text);
    if (word == "cursor") return facts.cursor;
    if (word == "camera") return facts.camera;
    if (!argument.number || !argument.second_number) return std::nullopt;
    return sim::math::Vec3{Fixed::from_raw(*argument.number), Fixed::from_raw(*argument.second_number), Fixed{}};
}

BattleResult run_money(const ParseResult& parsed, const BattleFacts& facts) {
    const auto amount = *parsed.values[0].number;
    // The credit grant adds to the issuer's ledger and takes a positive amount only; removing credits has no command to wrap.
    if (amount <= 0 || amount > money_cap) return bad_argument();
    const auto target = static_cast<tactical::PlayerId>(*parsed.values[1].id);
    const auto* row = player_row(facts, target);
    if (row == nullptr || !row->commandable) return bad_argument();
    // The grant is issued under the target's own key; a command path that does not own that key cannot send it.
    if (!facts.sequences->issues_for(target)) return bad_argument(row->faction.empty() ? "p" + std::to_string(target) : row->faction);
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_MONEY";
    result.commands.push_back(debug_command(facts, target, {}, tactical::CreditGrantPayload{Fixed::from_raw(amount * Fixed::scale)}));
    return result;
}

BattleResult run_spawn(const ParseResult& parsed, const BattleFacts& facts) {
    if (!facts.space) return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    const auto type = static_cast<tactical::TypeId>(*parsed.values[0].id);
    const auto count = parsed.values[1].number.value_or(1);
    if (count < 1 || count > spawn_count_cap) return bad_argument();
    const auto owner = static_cast<tactical::PlayerId>(*parsed.values[2].id);
    const auto* row = player_row(facts, owner);
    if (row == nullptr || !row->commandable) return bad_argument();
    const auto base = point_of(parsed.values[3], facts);
    if (!base) return bad_argument();
    const auto found = std::find_if(facts.types.begin(), facts.types.end(), [type](const auto& entry) { return entry.id == type; });
    if (found == facts.types.end() || !found->spawnable) return bad_argument();
    const auto columns = static_cast<std::int64_t>(std::ceil(std::sqrt(static_cast<double>(count))));
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_SPAWN";
    for (std::int64_t index = 0; index < count; ++index) {
        const auto sequence = facts.sequences->next(facts.me);
        if (sequence >= spawn_sequence_limit) return bad_argument();
        tactical::ScriptCreateObjectPayload create;
        create.type = type;
        create.owner = owner;
        // A centred grid around the point, row by row.
        const auto x = (index % columns) * 2 - (columns - 1);
        const auto y = (index / columns) * 2;
        create.position = {Fixed::from_raw(base->x.raw() + x * (spawn_spacing_units * Fixed::scale / 2)),
            Fixed::from_raw(base->y.raw() + y * (spawn_spacing_units * Fixed::scale / 2)), base->z};
        create.identity = tactical::script_creation_namespace | (spawn_reference_instance << (20 + tactical::script_reference_member_bits))
            | (sequence << tactical::script_reference_member_bits);
        tactical::PlayerCommand command{{facts.tick, facts.me, sequence}, {}, create};
        command.debug = true;
        result.commands.push_back(std::move(command));
    }
    result.text = std::to_string(count);
    return result;
}

BattleResult run_kill(const ParseResult& parsed, const BattleFacts& facts, const bool silent) {
    auto units = parsed.values[0].ids;
    std::sort(units.begin(), units.end());
    units.erase(std::unique(units.begin(), units.end()), units.end());
    if (units.empty() || units.size() > tactical::max_units_per_command) return bad_argument();
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_KILL";
    // A normal kill is damage far beyond any hull (the unit dies as in combat); -silent removes the unit with no death.
    if (silent) result.commands.push_back(debug_command(facts, facts.me, std::move(units), tactical::ScriptDespawnPayload{}));
    else result.commands.push_back(debug_command(facts, facts.me, std::move(units),
        tactical::DamagePayload{Fixed::from_raw(lethal_damage * Fixed::scale), 0xffffffffU}));
    return result;
}

BattleResult run_reveal(const ParseResult& parsed, const BattleFacts& facts) {
    const auto target = static_cast<tactical::PlayerId>(*parsed.values[0].id);
    if (player_row(facts, target) == nullptr) return bad_argument();
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_REVEAL";
    result.commands.push_back(debug_command(facts, facts.me, {}, tactical::RevealAllPayload{target}));
    return result;
}

BattleResult run_speed(const ParseResult& parsed) {
    const auto factor = parsed.values[0].number;
    if (!factor || *factor <= 0) return bad_argument();
    // The viewer's speed steps in logical frames per second (10 20 30 45 60) and fast forward (120); 30 is nominal.
    const auto rate = std::llround(static_cast<double>(*factor) * 30.0 / static_cast<double>(Fixed::scale));
    constexpr std::array<std::int64_t, 6> rates{10, 20, 30, 45, 60, 120};
    if (std::find(rates.begin(), rates.end(), rate) == rates.end()) return bad_argument();
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_SPEED";
    result.speed_rate = static_cast<std::uint32_t>(rate);
    return result;
}

} // namespace

const std::vector<Command>& battle_commands() {
    static const std::vector<Command> commands{
        {"money", {"cash"}, {{"amount", ArgumentType::integer, false, ""}, {"faction", ArgumentType::faction, true, "me"}},
            "TEXT_EAWR_CONSOLE_MONEY", skirmish_and_gc_battle, CommandKind::simulation, verb_money},
        {"spawn", {"su"}, {{"type", ArgumentType::type, false, ""}, {"count", ArgumentType::integer, true, "1"},
            {"faction", ArgumentType::faction, true, "me"}, {"at", ArgumentType::point, true, "cursor"}},
            "TEXT_EAWR_CONSOLE_SPAWN", skirmish_and_gc_battle, CommandKind::simulation, verb_spawn},
        {"kill", {"destroy"}, {{"target", ArgumentType::unit, true, "sel"}},
            "TEXT_EAWR_CONSOLE_KILL", skirmish_and_gc_battle, CommandKind::simulation, verb_kill},
        {"reveal", {"fow"}, {{"faction", ArgumentType::faction, true, "me"}},
            "TEXT_EAWR_CONSOLE_REVEAL", skirmish_and_gc_battle, CommandKind::simulation, verb_reveal},
        {"speed", {"sp"}, {{"factor", ArgumentType::number, false, ""}},
            "TEXT_EAWR_CONSOLE_SPEED", skirmish_and_gc_battle, CommandKind::local, {}},
    };
    return commands;
}

std::vector<Name> BattleNames::names(const ArgumentType type) const {
    std::vector<Name> names;
    switch (type) {
    case ArgumentType::faction:
        names.push_back({"me", "me", facts_.me});
        for (const auto& player : facts_.players) {
            names.push_back({"p" + std::to_string(player.id), "p" + std::to_string(player.id), player.id});
            if (!player.faction.empty()) names.push_back({player.faction, player.faction, player.id});
        }
        break;
    case ArgumentType::type:
        for (const auto& entry : facts_.types) if (entry.spawnable) names.push_back({entry.name, entry.name, entry.id});
        break;
    case ArgumentType::unit:
        for (const auto& unit : facts_.units) names.push_back({std::to_string(unit.id), unit.type_name, unit.id});
        break;
    default:
        break;
    }
    return names;
}

std::vector<std::uint64_t> BattleNames::selection(const ArgumentType type) const {
    return type == ArgumentType::unit ? facts_.selection : std::vector<std::uint64_t>{};
}

BattleResult execute_battle_line(const std::string_view line, const BattleFacts& facts) {
    const auto tokens = tokenize(line);
    if (!tokens.error.empty()) return refuse("TEXT_EAWR_CONSOLE_ERROR_SYNTAX");
    if (tokens.values.empty()) return {};
    const auto* command = find_command(battle_commands(), tokens.values.front());
    if (command == nullptr) return refuse("TEXT_EAWR_CONSOLE_ERROR_UNKNOWN");
    // Simulation commands need the battle's permission; nothing is queued without it (the session refuses it as well).
    if (command->kind != CommandKind::local && (!facts.permitted || facts.sequences == nullptr)) return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    std::vector<std::string> args(tokens.values.begin() + 1, tokens.values.end());
    bool silent = false;
    if (command->name == "kill") {
        const auto flag = std::find_if(args.begin(), args.end(), [](const auto& word) { return lower(word) == "-silent"; });
        if (flag != args.end()) { silent = true; args.erase(flag); }
    }
    const BattleNames names(facts);
    const auto parsed = parse_arguments(*command, args, names);
    if (!parsed.error.empty()) {
        std::string suggestions;
        for (const auto& suggestion : parsed.suggestions) { if (!suggestions.empty()) suggestions += ' '; suggestions += suggestion.name; }
        return refuse(parsed.error, std::move(suggestions));
    }
    if (command->name == "money") return run_money(parsed, facts);
    if (command->name == "spawn") return run_spawn(parsed, facts);
    if (command->name == "kill") return run_kill(parsed, facts, silent);
    if (command->name == "reveal") return run_reveal(parsed, facts);
    return run_speed(parsed);
}

namespace {

std::string player_name(const BattleFacts& facts, const tactical::PlayerId id) {
    const auto* row = player_row(facts, id);
    return row != nullptr && !row->faction.empty() ? row->faction : "p" + std::to_string(id);
}

std::string type_name(const BattleFacts& facts, const tactical::TypeId id) {
    const auto found = std::find_if(facts.types.begin(), facts.types.end(), [id](const auto& entry) { return entry.id == id; });
    return found == facts.types.end() ? std::to_string(id) : found->name;
}

// What a queued result does, in the console's words: the amount and faction, the count and type, the units, the faction.
std::string summary(const BattleResult& result, const BattleFacts& facts) {
    if (result.commands.empty()) return {};
    const auto& first = result.commands.front();
    if (const auto* grant = std::get_if<tactical::CreditGrantPayload>(&first.payload))
        return "money " + std::to_string(grant->amount.raw() / Fixed::scale) + " " + player_name(facts, first.key.player_id);
    if (const auto* create = std::get_if<tactical::ScriptCreateObjectPayload>(&first.payload))
        return "spawn " + std::to_string(result.commands.size()) + " " + type_name(facts, create->type) + " " + player_name(facts, create->owner);
    if (const auto* reveal = std::get_if<tactical::RevealAllPayload>(&first.payload)) return "reveal " + player_name(facts, reveal->player);
    std::string text = std::holds_alternative<tactical::ScriptDespawnPayload>(first.payload) ? "kill -silent" : "kill";
    for (const auto unit : first.units) text += " " + std::to_string(unit);
    return text;
}

} // namespace

bool BattleConsole::refresh() const {
    facts_ = BattleFacts{};
    return link_.facts(facts_);
}

bool BattleConsole::active() const { return refresh(); }

CheatStatus BattleConsole::cheats() const {
    if (!refresh()) return {};
    return {facts_.permitted, link_.cheats_used()};
}

const NameIndex& BattleConsole::names() const {
    refresh();
    return names_;
}

const std::vector<Command>& BattleConsole::commands() const {
    static const std::vector<Command> none;
    return refresh() ? battle_commands() : none;
}

ConsoleHost::ModeOutcome BattleConsole::run(const std::string_view line, const ConsoleHost& host) {
    const auto text = [&host](const std::string_view key) { return host.text(key); };
    if (!refresh()) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
    auto result = execute_battle_line(line, facts_);
    const auto said = [&](const std::string& key, const std::string& detail) {
        return detail.empty() ? text(key) : text(key) + ": " + detail;
    };
    if (result.refused) return {true, said(result.key, result.text)};
    if (result.speed_rate) {
        if (!link_.set_speed(*result.speed_rate)) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
        // The factor as typed (the rate against the nominal 30 frames per second).
        constexpr std::array<std::pair<std::uint32_t, std::string_view>, 6> factors{{
            {10, "0.33"}, {20, "0.67"}, {30, "1"}, {45, "1.5"}, {60, "2"}, {120, "4"}}};
        const auto factor = std::find_if(factors.begin(), factors.end(), [&](const auto& row) { return row.first == *result.speed_rate; });
        return {false, text("TEXT_EAWR_CONSOLE_SPEED_SET") + " " + std::string(factor == factors.end() ? "?" : factor->second) + "x"};
    }
    if (result.commands.empty()) return {};
    const auto done = summary(result, facts_);
    if (!link_.submit(std::move(result.commands))) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
    return {false, text("TEXT_EAWR_CONSOLE_QUEUED") + " " + done};
}

} // namespace eawr::presentation::console
