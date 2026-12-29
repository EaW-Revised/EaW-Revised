#include "eawr/presentation/console/battle.hpp"
#include "movement_internal.hpp"

#include "eawr/sim/tactical/durability.hpp"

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
constexpr std::uint16_t verb_damage = 104, verb_ceasefire = 105, verb_victory = 106, verb_endbattle = 107, verb_remove = 108, verb_complete = 109;
constexpr std::uint16_t verb_recharge = 110, verb_instant_build = 111, verb_heal = 112, verb_movement = 113;
constexpr std::int64_t money_cap = 1'000'000'000;
// A normal kill: far beyond any hull (SKI-64), a health bonus included, so the unit dies as in combat. The simulation
// applies it whole, past the target's damage-taken factor, unless that factor is zero.
constexpr std::int64_t lethal_damage = 16 * tactical::max_hull_health;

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

// A slot's name as the player reads it: the faction's display name from the active mod, else its own id, else the host's label
// for a slot that names no faction (never a bare slot number).
std::string faction_name(const BattleFacts& facts, const BattlePlayer& player) {
    if (!player.display.empty()) return player.display;
    if (!player.faction.empty()) return player.faction;
    return facts.unnamed_label.empty() ? std::string("?") : facts.unnamed_label;
}

// A slot as the lists show it: slot, name and what the slot is (`p2 New Republic (AI, team 1)`).
FactionHint hint_of(const BattleFacts& facts, const BattlePlayer& player) {
    std::string detail = !player.commandable ? facts.words.passive : player.ai ? facts.words.ai : facts.words.human;
    if (player.commandable) detail += ", " + facts.words.team + " " + std::to_string(player.team);
    return {player.id, faction_name(facts, player), std::move(detail)};
}

std::string player_name(const BattleFacts& facts, const tactical::PlayerId id) {
    const auto* row = player_row(facts, id);
    return row == nullptr ? "p" + std::to_string(id) : faction_echo({id, faction_name(facts, *row)});
}

// A unit as the player reads it: the mod's name for its type (else the type id) and its faction, `Stormtrooper (Empire)`.
std::string unit_label(const BattleFacts& facts, const BattleUnit& unit) {
    std::string label = unit.display.empty() ? unit.type_name : unit.display;
    if (const auto* row = player_row(facts, unit.owner)) label += " (" + faction_name(facts, *row) + ")";
    return label;
}

const BattleUnit* unit_row(const BattleFacts& facts, const sim::EntityId id) {
    const auto found = std::find_if(facts.units.begin(), facts.units.end(), [id](const auto& row) { return row.id == id; });
    return found == facts.units.end() ? nullptr : &*found;
}

// `selected`: one line per selected unit, `id Name (Faction) health%`.
BattleResult run_selected(const BattleFacts& facts) {
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_SELECTED";
    for (const auto id : facts.selection) {
        const auto* unit = unit_row(facts, id);
        if (!result.listing.empty()) result.listing += '\n';
        result.listing += std::to_string(id);
        if (unit == nullptr) continue;
        result.listing += " " + unit_label(facts, *unit);
        if (unit->health_percent >= 0) result.listing += " " + std::to_string(unit->health_percent) + "%";
    }
    if (result.listing.empty()) return refuse("TEXT_EAWR_CONSOLE_SELECTED_NONE");
    return result;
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

// `money <amount> [player]`: any commandable slot, teammate or enemy, human or AI; a negative amount takes credits away (the
// balance stops at zero). The order is always the typist's own (the key a battle's command path owns); a grant to the typist
// stays the plain credit grant, every other case names its recipient in a battle cheat order.
BattleResult run_money(const ParseResult& parsed, const BattleFacts& facts) {
    const auto amount = *parsed.values[0].number;
    if (amount == 0 || amount > money_cap || amount < -money_cap) return bad_argument();
    const auto target = static_cast<tactical::PlayerId>(*parsed.values[1].id);
    const auto* row = player_row(facts, target);
    if (row == nullptr) return bad_argument();
    // #9969: say why (the faction is no player's, so there is no ledger to change).
    if (!row->commandable) return refuse("TEXT_EAWR_CONSOLE_ERROR_FACTION_PASSIVE", player_name(facts, target));
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_MONEY";
    if (target == facts.me && amount > 0) {
        result.commands.push_back(debug_command(facts, facts.me, {}, tactical::CreditGrantPayload{Fixed::from_raw(amount * Fixed::scale)}));
        return result;
    }
    result.commands.push_back(debug_command(facts, facts.me, {}, tactical::BattleCheatPayload{
        tactical::BattleCheatKind::grant_credits, target, static_cast<tactical::TypeId>(amount * Fixed::scale)}));
    return result;
}

// `balance [player]`: one line per slot (or the one named): slot, name, what it is, and its credits. Local; nothing is sent.
BattleResult run_balance(const ParseResult& parsed, const BattleFacts& facts) {
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_BALANCE";
    for (const auto& row : facts.players) {
        if (parsed.values[0].id && *parsed.values[0].id != row.id) continue;
        if (!row.commandable && !parsed.values[0].id) continue; // the list is the players; a passive slot only when asked for
        if (!result.listing.empty()) result.listing += '\n';
        result.listing += faction_label(hint_of(facts, row)) + ": " + (row.credits < 0 ? std::string("?") : std::to_string(row.credits))
            + " " + facts.words.credits;
    }
    if (result.listing.empty()) return bad_argument();
    return result;
}

BattleResult run_spawn(const ParseResult& parsed, const BattleFacts& facts) {
    const auto type = static_cast<tactical::TypeId>(*parsed.values[0].id);
    const auto count = parsed.values[1].number.value_or(1);
    if (count < 1 || count > spawn_count_cap || (!facts.space && count != 1)) return bad_argument();
    const auto owner = static_cast<tactical::PlayerId>(*parsed.values[2].id);
    const auto* row = player_row(facts, owner);
    if (row == nullptr) return bad_argument();
    if (!row->commandable) return refuse("TEXT_EAWR_CONSOLE_ERROR_FACTION_PASSIVE", player_name(facts, owner));
    const auto base = point_of(parsed.values[3], facts);
    if (!base) return bad_argument();
    const auto found = std::find_if(facts.types.begin(), facts.types.end(), [type](const auto& entry) { return entry.id == type; });
    if (found == facts.types.end() || !found->spawnable) return bad_argument();
    // RCC-031: the original places nothing when the type names no model for this kind of battle.
    if (!found->creatable) return refuse("TEXT_EAWR_CONSOLE_SPAWN_NO_MODEL", found->name);
    const auto columns = static_cast<std::int64_t>(std::ceil(std::sqrt(static_cast<double>(count))));
    // #9058: players of one side share its number, so a seat goes before it. A battle with one console keeps issuer 0.
    const std::uint64_t typist = facts.multiplayer && facts.space ? (facts.seat != 0 ? facts.seat : facts.me) : 0U;
    const auto issuer = typist < tactical::console_spawn_issuer_limit ? typist : 0U;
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
        create.identity = tactical::console_spawn_reference(sequence, issuer);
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

// `heal [sel | id]` (#13483): the named units at full health, whoever owns them. The session restores them, so every peer agrees.
BattleResult run_heal(const Command& command, const ParseResult& parsed, const BattleFacts& facts) {
    auto units = parsed.values[0].ids;
    std::sort(units.begin(), units.end());
    units.erase(std::unique(units.begin(), units.end()), units.end());
    if (units.empty() || units.size() > tactical::max_units_per_command) return bad_argument();
    BattleResult result;
    result.key = command.help_key;
    result.commands.push_back(debug_command(facts, facts.me, std::move(units), tactical::BattleCheatPayload{tactical::BattleCheatKind::heal, 0, 0}));
    return result;
}

// `restore`: `reveal off` puts the faction's own fog back (the reveal's undo); `reveal` again reveals the map once more.
BattleResult run_reveal(const ParseResult& parsed, const BattleFacts& facts, const bool restore) {
    const auto target = static_cast<tactical::PlayerId>(*parsed.values[0].id);
    if (player_row(facts, target) == nullptr) return bad_argument();
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_REVEAL";
    result.commands.push_back(debug_command(facts, facts.me, {}, tactical::RevealAllPayload{target, restore}));
    return result;
}

// `damage` / `ceasefire`: the battle-wide switches; `recharge` / `instantbuild`: the typist's own (#13443, #13444). `on` / `off` set the state; with no word the session flips its own state in
// command order (the echo says `toggled`, never a state guessed from a snapshot that two presses in a row would both read).
BattleResult run_switch(const Command& command, const ParseResult& parsed, const BattleFacts& facts, const tactical::BattleCheatKind kind) {
    const auto word = parsed.values[0].boolean;
    const std::uint32_t next = word ? (*word ? 1U : 0U) : tactical::battle_cheat_flip;
    BattleResult result;
    result.key = command.help_key;
    result.commands.push_back(debug_command(facts, facts.me, {}, tactical::BattleCheatPayload{kind, next, 0}));
    return result;
}

// `victory <faction>` / `endbattle [faction]`: decide the battle for a commandable faction at once; `victory` also removes every
// object of the factions hostile to it (the session picks them, so fog and the viewer's own view make no difference).
BattleResult run_decide(const ParseResult& parsed, const BattleFacts& facts, const bool victory) {
    const auto winner = static_cast<tactical::PlayerId>(*parsed.values[0].id);
    const auto* row = player_row(facts, winner);
    if (row == nullptr) return bad_argument();
    if (!row->commandable) return refuse("TEXT_EAWR_CONSOLE_ERROR_FACTION_PASSIVE", player_name(facts, winner));
    BattleResult result;
    result.key = victory ? "TEXT_EAWR_CONSOLE_VICTORY" : "TEXT_EAWR_CONSOLE_ENDBATTLE";
    result.commands.push_back(debug_command(facts, facts.me, {}, tactical::BattleCheatPayload{
        victory ? tactical::BattleCheatKind::victory : tactical::BattleCheatKind::end_battle, winner, 0}));
    return result;
}

// `remove <type>`: the session removes the first object of the type (any owner, seen or not), with no death.
BattleResult run_remove(const ParseResult& parsed, const BattleFacts& facts) {
    const auto type = static_cast<tactical::TypeId>(*parsed.values[0].id);
    const auto found = std::find_if(facts.types.begin(), facts.types.end(), [type](const auto& entry) { return entry.id == type; });
    if (found == facts.types.end()) return bad_argument();
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_REMOVE";
    result.commands.push_back(debug_command(facts, facts.me, {}, tactical::BattleCheatPayload{tactical::BattleCheatKind::remove_type, 0, type}));
    return result;
}

// `complete [player]` (#9996): the galactic command's meaning for a battle. The session makes the first entry of each of the player's
// build queues and each structure it is building due now, in command order, so every peer and a replay finish the same ones.
BattleResult run_complete(const ParseResult& parsed, const BattleFacts& facts) {
    const auto target = static_cast<tactical::PlayerId>(*parsed.values[0].id);
    const auto* row = player_row(facts, target);
    if (row == nullptr) return bad_argument();
    if (!row->commandable) return refuse("TEXT_EAWR_CONSOLE_ERROR_FACTION_PASSIVE", player_name(facts, target));
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_COMPLETE";
    result.commands.push_back(debug_command(facts, facts.me, {}, tactical::BattleCheatPayload{tactical::BattleCheatKind::complete, target, 0}));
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

namespace {

// `collision [hull | route | parking] [on | off]`: no word flips everything, a shape alone flips that shape.
BattleResult run_collision(const std::vector<std::string>& args, const BattleFacts& facts) {
    if (args.size() > 2) return bad_argument();
    bool CollisionDraw::* shape = nullptr;
    std::optional<bool> shown;
    for (const auto& word : args) {
        const auto name = lower(word);
        const auto flag = parse_boolean(word);
        if (flag && !shown) shown = flag;
        else if (!flag && shape == nullptr && name == "hull") shape = &CollisionDraw::hull;
        else if (!flag && shape == nullptr && name == "route") shape = &CollisionDraw::route;
        else if (!flag && shape == nullptr && name == "parking") shape = &CollisionDraw::parking;
        else return bad_argument("hull, route, parking");
    }
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_COLLISION";
    auto draw = facts.collision;
    if (shape != nullptr) {
        draw.*shape = shown.value_or(!(draw.*shape));
    } else {
        const bool all = shown.value_or(!draw.any());
        draw = {all, all, all};
    }
    result.collision = draw;
    return result;
}

// `navmesh [layer | sel | on | off] [radius]`: no word flips it. It follows the last selected unit, `on` too; `sel` and a class stay put.
BattleResult run_navmesh(const std::vector<std::string>& args, const BattleFacts& facts) {
    if (facts.space || facts.navmesh_layers.empty()) return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    if (args.size() > 2) return bad_argument();
    BattleResult result;
    result.key = "TEXT_EAWR_CONSOLE_NAVMESH";
    NavmeshDraw draw;
    const auto word = args.empty() ? std::string{} : lower(args.front());
    const auto flag = args.empty() ? std::optional(!facts.navmesh) : parse_boolean(args.front());
    if (flag && !*flag) {
        if (args.size() > 1) return bad_argument();
        result.navmesh = draw;
        return result;
    }
    draw.shown = true;
    if (word == "sel" && facts.selection.empty()) return refuse("TEXT_EAWR_CONSOLE_ERROR_NO_SELECTION");
    if (flag) {
        draw.follow = true;
    } else if (word == "sel") {
        draw.unit = facts.selection.back();
    } else {
        std::string list;
        std::vector<std::string> matches;
        for (const auto& layer : facts.navmesh_layers) {
            list += (list.empty() ? "" : ", ") + layer;
            const auto name = lower(layer);
            if (name == word) { matches.assign(1, layer); break; }
            if (name.rfind(word, 0) == 0) matches.push_back(layer);
        }
        if (matches.size() != 1) return bad_argument(list);
        draw.layer = matches.front();
    }
    if (args.size() > 1) {
        // A unit brings its own radius.
        const auto radius = parse_number(args[1]);
        if (draw.follow || draw.unit != 0 || !radius || *radius < 0 || *radius > 1000 * Fixed::scale) return bad_argument();
        draw.radius = Fixed::from_raw(*radius);
    }
    result.navmesh = std::move(draw);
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
        {"movement", {}, {{"part", ArgumentType::text, true, ""}, {"value", ArgumentType::text, true, ""}},
            "TEXT_EAWR_CONSOLE_MOVEMENT", skirmish_and_gc_battle, CommandKind::simulation, verb_movement},
        {"heal", {}, {{"target", ArgumentType::unit, true, "sel"}},
            "TEXT_EAWR_CONSOLE_HEAL", skirmish_and_gc_battle, CommandKind::simulation, verb_heal},
        {"selected", {}, {}, "TEXT_EAWR_CONSOLE_SELECTED", skirmish_and_gc_battle, CommandKind::local, {}},
        {"balance", {"credits", "bal"}, {{"faction", ArgumentType::faction, true, ""}},
            "TEXT_EAWR_CONSOLE_BALANCE", skirmish_and_gc_battle, CommandKind::local, {}},
        {"damage", {}, {{"shown", ArgumentType::boolean, true, ""}},
            "TEXT_EAWR_CONSOLE_DAMAGE", skirmish_and_gc_battle, CommandKind::simulation, verb_damage},
        {"ceasefire", {}, {{"shown", ArgumentType::boolean, true, ""}},
            "TEXT_EAWR_CONSOLE_CEASEFIRE", skirmish_and_gc_battle, CommandKind::simulation, verb_ceasefire},
        {"victory", {}, {{"faction", ArgumentType::faction, false, ""}},
            "TEXT_EAWR_CONSOLE_VICTORY", skirmish_and_gc_battle, CommandKind::simulation, verb_victory},
        {"endbattle", {}, {{"faction", ArgumentType::faction, true, "me"}},
            "TEXT_EAWR_CONSOLE_ENDBATTLE", skirmish_and_gc_battle, CommandKind::simulation, verb_endbattle},
        {"remove", {}, {{"type", ArgumentType::type, false, ""}},
            "TEXT_EAWR_CONSOLE_REMOVE", skirmish_and_gc_battle, CommandKind::simulation, verb_remove},
        {"complete", {}, {{"player", ArgumentType::faction, true, "me"}},
            "TEXT_EAWR_CONSOLE_COMPLETE", skirmish_and_gc_battle, CommandKind::simulation, verb_complete},
        {"recharge", {}, {{"shown", ArgumentType::boolean, true, ""}},
            "TEXT_EAWR_CONSOLE_RECHARGE", skirmish_and_gc_battle, CommandKind::simulation, verb_recharge},
        {"instantbuild", {}, {{"shown", ArgumentType::boolean, true, ""}},
            "TEXT_EAWR_CONSOLE_INSTANTBUILD", skirmish_and_gc_battle, CommandKind::simulation, verb_instant_build},
        // Draw-only and local to this screen (#10137): the simulation, saves and replays never see it (no verb).
        {"debug_ids", {}, {{"shown", ArgumentType::boolean, true, ""}},
            "TEXT_EAWR_CONSOLE_DEBUG_IDS", skirmish_and_gc_battle, CommandKind::local, {}},
        // #12420, draw-only like debug_ids.
        {"collision", {}, {{"shape", ArgumentType::text, true, ""}, {"shown", ArgumentType::boolean, true, ""}},
            "TEXT_EAWR_CONSOLE_COLLISION", skirmish_and_gc_battle, CommandKind::local, {}},
        {"navmesh", {}, {{"layer", ArgumentType::text, true, ""}, {"radius", ArgumentType::number, true, ""}},
            "TEXT_EAWR_CONSOLE_NAVMESH", skirmish_and_gc_battle, CommandKind::local, {}},
    };
    return commands;
}

std::vector<Name> BattleNames::names(const ArgumentType type) const {
    std::vector<Name> names;
    switch (type) {
    case ArgumentType::faction: {
        // One row per slot, `N Name` (GC's shared helper), and `me` for the local player's own slot.
        std::vector<FactionHint> rows;
        for (const auto& player : facts_.players) rows.push_back(hint_of(facts_, player));
        names = faction_hints(rows);
        names.push_back({"me", "me", facts_.me});
        break;
    }
    case ArgumentType::type:
        for (const auto& entry : facts_.types) if (entry.spawnable) names.push_back({entry.name, entry.display.empty() ? entry.name : entry.display, entry.id});
        break;
    case ArgumentType::unit:
        // `id Name (Faction)`: the id the command takes, the unit's name from the mod and who owns it.
        for (const auto& unit : facts_.units) names.push_back({std::to_string(unit.id), unit_label(facts_, unit), unit.id});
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
    // #10794: a multiplayer `reveal` is local to this screen; it needs the host's permission but queues nothing.
    const bool local_reveal = command->name == "reveal" && facts.multiplayer;
    if (local_reveal && !facts.local_permitted) return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    // Simulation commands need the battle's permission; nothing is queued without it (the session refuses it as well).
    if (command->kind != CommandKind::local && !local_reveal && (!facts.permitted || facts.sequences == nullptr))
        return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    // Refuse unsupported land orders before reserving a sequence on the live scheduler.
    if (!facts.space && command->kind == CommandKind::simulation && command->name != "money"
        && command->name != "complete" && command->name != "reveal" && command->name != "damage"
        && command->name != "ceasefire" && command->name != "recharge" && command->name != "instantbuild" && command->name != "endbattle" && command->name != "spawn" && command->name != "kill"
        && command->name != "heal")
        return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    // `balance` sends nothing, but it shows the other players' money: only where cheats are permitted (a multiplayer room's switch).
    if (command->name == "balance" && !facts.permitted) return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    // `debug_ids` sends nothing either, but the viewer shows only where the console could run a command on the id.
    if (command->name == "debug_ids" && !facts.permitted) return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    // Nor do the two debug draws, but they show more than a player should see of an opponent's plans.
    if ((command->name == "collision" || command->name == "navmesh") && !facts.permitted)
        return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    std::vector<std::string> args(tokens.values.begin() + 1, tokens.values.end());
    if (command->name == "movement") {
        if (facts.multiplayer && !facts.movement_host) return refuse("TEXT_EAWR_CONSOLE_MOVEMENT_HOST");
        BattleResult result;
        result.key = command->help_key;
        if (args.empty()) {
            result.listing = movement::listing(facts.movement_rules, facts.initial_movement);
            return result;
        }
        const auto part = lower(args[0]);
        const auto found = std::find(movement::parts.begin(), movement::parts.end(), part);
        if (found == movement::parts.end()) return refuse(command->help_key);
        const auto error = [&] { return bad_argument(part + " expects " + std::string(movement::range(part))); };
        if (args.size() != (part == "reset" ? 1U : 2U)) return error();
        const auto value = part == "reset" ? std::optional<tactical::TypeId>{0} : movement::parse(part, lower(args[1]));
        if (!value) return error();
        const tactical::BattleCheatPayload edit{tactical::BattleCheatKind::movement,
            static_cast<std::uint32_t>(found - movement::parts.begin()), *value};
        if (!tactical::movement_change(facts.movement_rules, facts.initial_movement, edit)) return error();
        result.commands.push_back(debug_command(facts, facts.me, {}, edit));
        result.text = "movement " + part;
        if (args.size() == 2) result.text += " " + lower(args[1]);
        return result;
    }
    if (command->name == "collision") return run_collision(args, facts);
    if (command->name == "navmesh") return run_navmesh(args, facts);
    bool silent = false;
    bool restore = false;
    if (command->name == "reveal") {
        // `on` `true` `1` reveal (the default), `off` `false` `0` restore the fog; the word may stand before or after the faction.
        const auto flag = std::find_if(args.begin(), args.end(), [](const auto& word) { return parse_boolean(word).has_value(); });
        if (flag != args.end()) { restore = !*parse_boolean(*flag); args.erase(flag); }
    }
    if (command->name == "kill") {
        const auto flag = std::find_if(args.begin(), args.end(), [](const auto& word) { return lower(word) == "-silent"; });
        if (flag != args.end()) { silent = true; args.erase(flag); }
        // Land has no removal without a death.
        if (silent && !facts.space) return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    }
    const BattleNames names(facts);
    const auto parsed = parse_arguments(*command, args, names);
    if (!parsed.error.empty()) {
        // #9969: a faction word the battle does not know (`5`, `Hostile`, `Neutral`) says so and lists the factions it has.
        if (parsed.error == "TEXT_EAWR_CONSOLE_ERROR_ARGUMENT" && parsed.suggestions.empty()) {
            for (std::size_t index = 0; index < command->arguments.size() && index < args.size(); ++index) {
                if (command->arguments[index].type != ArgumentType::faction) continue;
                const Command probe{"", {}, {command->arguments[index]}, "", 0, CommandKind::local, {}};
                if (parse_arguments(probe, {args[index]}, names).error.empty()) continue;
                std::string list;
                for (const auto& row : facts.players) {
                    if (!list.empty()) list += ", ";
                    list += faction_label(hint_of(facts, row));
                }
                return refuse("TEXT_EAWR_CONSOLE_ERROR_FACTION", list);
            }
        }
        std::string suggestions;
        for (const auto& suggestion : parsed.suggestions) {
            if (!suggestions.empty()) suggestions += suggestion.faction_hint ? ", " : " ";
            // A faction row is already its whole label (`p2 Name (AI, team 1)`); any other name shows its display next to it.
            if (suggestion.faction_hint) { suggestions += suggestion.display; continue; }
            suggestions += suggestion.name;
            if (!suggestion.display.empty() && suggestion.display != suggestion.name) suggestions += " (" + suggestion.display + ")";
        }
        return refuse(parsed.error, std::move(suggestions));
    }
    if (command->name == "money") return run_money(parsed, facts);
    if (command->name == "spawn") return run_spawn(parsed, facts);
    if (command->name == "kill") return run_kill(parsed, facts, silent);
    if (command->name == "heal") return run_heal(*command, parsed, facts);
    if (local_reveal) {
        // Only the typist's own screen changes: another faction's fog is not theirs to lift.
        if (static_cast<tactical::PlayerId>(*parsed.values[0].id) != facts.me) return refuse("TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
        BattleResult result;
        result.key = "TEXT_EAWR_CONSOLE_REVEAL";
        result.reveal = !restore;
        return result;
    }
    if (command->name == "reveal") return run_reveal(parsed, facts, restore);
    if (command->name == "selected") return run_selected(facts);
    if (command->name == "balance") return run_balance(parsed, facts);
    if (command->name == "debug_ids") {
        BattleResult result;
        result.key = "TEXT_EAWR_CONSOLE_DEBUG_IDS";
        result.debug_ids = parsed.values[0].boolean.value_or(!facts.debug_ids);
        return result;
    }
    if (command->name == "damage") return run_switch(*command, parsed, facts, tactical::BattleCheatKind::objects_damaged);
    if (command->name == "ceasefire") return run_switch(*command, parsed, facts, tactical::BattleCheatKind::cease_fire);
    if (command->name == "recharge") return run_switch(*command, parsed, facts, tactical::BattleCheatKind::instant_recharge);
    if (command->name == "instantbuild") return run_switch(*command, parsed, facts, tactical::BattleCheatKind::instant_build);
    if (command->name == "victory") return run_decide(parsed, facts, true);
    if (command->name == "endbattle") return run_decide(parsed, facts, false);
    if (command->name == "remove") return run_remove(parsed, facts);
    if (command->name == "complete") return run_complete(parsed, facts);
    return run_speed(parsed);
}

namespace {

std::string type_name(const BattleFacts& facts, const tactical::TypeId id) {
    const auto found = std::find_if(facts.types.begin(), facts.types.end(), [id](const auto& entry) { return entry.id == id; });
    if (found == facts.types.end()) return std::to_string(id);
    return found->display.empty() || found->display == found->name ? found->name : found->display + " (" + found->name + ")";
}

// What a queued result does, in the console's words: the amount and faction, the count and type, the units, the faction.
const char* switch_word(const std::uint32_t value) { return value == tactical::battle_cheat_flip ? "toggled" : value != 0 ? "on" : "off"; }

std::string summary(const BattleResult& result, const BattleFacts& facts) {
    if (result.commands.empty()) return {};
    const auto& first = result.commands.front();
    if (const auto* grant = std::get_if<tactical::CreditGrantPayload>(&first.payload))
        return "money " + std::to_string(grant->amount.raw() / Fixed::scale) + " " + player_name(facts, first.key.player_id);
    if (const auto* create = std::get_if<tactical::ScriptCreateObjectPayload>(&first.payload))
        return "spawn " + std::to_string(result.commands.size()) + " " + type_name(facts, create->type) + " " + player_name(facts, create->owner);
    if (const auto* reveal = std::get_if<tactical::RevealAllPayload>(&first.payload))
        return std::string(reveal->restore ? "reveal off " : "reveal ") + player_name(facts, reveal->player);
    if (const auto* cheat = std::get_if<tactical::BattleCheatPayload>(&first.payload)) {
        switch (cheat->kind) {
        case tactical::BattleCheatKind::objects_damaged: return std::string("damage ") + switch_word(cheat->value);
        case tactical::BattleCheatKind::cease_fire: return std::string("ceasefire ") + switch_word(cheat->value);
        case tactical::BattleCheatKind::instant_recharge: return std::string("recharge ") + switch_word(cheat->value);
        case tactical::BattleCheatKind::instant_build: return std::string("instantbuild ") + switch_word(cheat->value);
        case tactical::BattleCheatKind::movement: return result.text;
        case tactical::BattleCheatKind::heal: break; // named by its units below
        case tactical::BattleCheatKind::victory: return "victory " + player_name(facts, cheat->value);
        case tactical::BattleCheatKind::end_battle: return "endbattle " + player_name(facts, cheat->value);
        case tactical::BattleCheatKind::remove_type: return "remove " + type_name(facts, cheat->type);
        case tactical::BattleCheatKind::complete: return "complete " + player_name(facts, cheat->value);
        case tactical::BattleCheatKind::grant_credits:
            return "money " + std::to_string(static_cast<std::int64_t>(cheat->type) / Fixed::scale) + " " + player_name(facts, cheat->value);
        }
    }
    std::string text = tactical::battle_heal(first.payload) ? "heal"
        : std::holds_alternative<tactical::ScriptDespawnPayload>(first.payload) ? "kill -silent" : "kill";
    // The units by name: `kill 4012 Stormtrooper (Empire)`; several: the count, the first three and how many more.
    const auto named = [&](const sim::EntityId id) {
        const auto* unit = unit_row(facts, id);
        return std::to_string(id) + (unit == nullptr ? std::string{} : " " + unit_label(facts, *unit));
    };
    if (first.units.size() > 1) text += " " + std::to_string(first.units.size()) + " units:";
    for (std::size_t index = 0; index < first.units.size() && index < 3; ++index)
        text += (index == 0 ? " " : ", ") + named(first.units[index]);
    if (first.units.size() > 3) text += ", +" + std::to_string(first.units.size() - 3) + " more";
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
    return {facts_.permitted || facts_.local_permitted, link_.cheats_used()};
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
    if (!result.listing.empty()) return {false, result.listing};
    if (result.debug_ids) {
        if (!link_.set_debug_ids(*result.debug_ids)) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
        return {false, text(*result.debug_ids ? "TEXT_EAWR_CONSOLE_DEBUG_IDS_ON" : "TEXT_EAWR_CONSOLE_DEBUG_IDS_OFF")};
    }
    if (result.collision) {
        if (!link_.set_collision_draw(*result.collision)) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
        std::string shapes;
        const auto add = [&shapes](const bool on, const std::string_view name) {
            if (on) shapes += (shapes.empty() ? "" : ", ") + std::string(name);
        };
        add(result.collision->hull, "hull");
        add(result.collision->route, "route");
        add(result.collision->parking, "parking");
        return {false, shapes.empty() ? text("TEXT_EAWR_CONSOLE_COLLISION_OFF") : text("TEXT_EAWR_CONSOLE_COLLISION_ON") + " " + shapes};
    }
    if (result.navmesh) {
        const auto drawn = link_.set_navmesh_draw(*result.navmesh);
        if (!drawn) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
        if (!result.navmesh->shown) return {false, text("TEXT_EAWR_CONSOLE_NAVMESH_OFF")};
        if (result.navmesh->follow)
            return {false, drawn->empty() ? text("TEXT_EAWR_CONSOLE_NAVMESH_SELECT") : text("TEXT_EAWR_CONSOLE_NAVMESH_FOLLOW") + " " + *drawn};
        return {false, text("TEXT_EAWR_CONSOLE_NAVMESH_ON") + " "
            + (result.navmesh->unit != 0 ? std::to_string(result.navmesh->unit) + ", " : std::string{}) + *drawn};
    }
    if (result.reveal) {
        if (!link_.set_reveal(*result.reveal)) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
        return {false, text(*result.reveal ? "TEXT_EAWR_CONSOLE_REVEAL_LOCAL_ON" : "TEXT_EAWR_CONSOLE_REVEAL_LOCAL_OFF")};
    }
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
    // #9156: a variant whose base type is missing still spawns (the unit is simulated); the console says why
    // nothing appears instead of leaving the player with a silent invisible unit.
    std::string undrawn;
    if (const auto* create = std::get_if<tactical::ScriptCreateObjectPayload>(&result.commands.front().payload)) {
        const auto found = std::find_if(facts_.types.begin(), facts_.types.end(), [&](const auto& entry) { return entry.id == create->type; });
        if (found != facts_.types.end() && !found->drawable) undrawn = "\n" + text("TEXT_EAWR_CONSOLE_SPAWN_NOT_DRAWN") + " " + found->name;
    }
    if (!link_.submit(std::move(result.commands))) return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
    return {false, text("TEXT_EAWR_CONSOLE_QUEUED") + " " + done + undrawn};
}

std::vector<std::string> BattleConsole::refusals(const ConsoleHost& host) {
    std::vector<std::string> lines;
    for (auto& reason : link_.take_refusals()) lines.push_back(host.text("TEXT_EAWR_CONSOLE_NOT_APPLIED") + " " + reason);
    return lines;
}

} // namespace eawr::presentation::console
