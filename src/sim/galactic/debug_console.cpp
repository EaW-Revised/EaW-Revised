#include "eawr/sim/galactic/debug_console.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>
#include <vector>

namespace eawr::sim::galactic {

namespace {
constexpr std::array<DebugVerbInfo, 9> verbs{{
    {debug_verbs::set_planet_owner, "set_planet_owner", DebugVerbKind::sim, 12},
    {debug_verbs::set_fleet_orbit, "set_fleet_orbit", DebugVerbKind::sim, 16},
    {debug_verbs::money, "money", DebugVerbKind::sim, 12},
    {debug_verbs::spawn, "spawn", DebugVerbKind::sim, 21},
    {debug_verbs::kill, "kill", DebugVerbKind::sim, 8},
    {debug_verbs::tech, "tech", DebugVerbKind::sim, 12},
    {debug_verbs::complete, "complete", DebugVerbKind::sim, 4},
    {debug_verbs::victory, "victory", DebugVerbKind::sim, 4},
    {debug_verbs::instant_build, "instantbuild", DebugVerbKind::sim, 5},
}};
} // namespace

std::span<const DebugVerbInfo> debug_verb_table() noexcept { return verbs; }

const DebugVerbInfo* find_debug_verb(const std::uint16_t verb) noexcept {
    const auto found = std::find_if(verbs.begin(), verbs.end(), [verb](const auto& row) { return row.verb == verb; });
    return found == verbs.end() ? nullptr : &*found;
}

std::size_t debug_console_human_seats(const GalacticSetup& setup) noexcept {
    return static_cast<std::size_t>(std::count_if(setup.seats.begin(), setup.seats.end(),
        [](const Seat& seat) { return seat.kind == SeatKind::human && seat.player != 0; }));
}

bool debug_console_permitted(const GalacticSetup& setup) noexcept {
    if (setup.debug_commands) return true;
    if (setup.uses_network_transport()) return false;
    return debug_console_human_seats(setup) <= 1;
}

std::string_view debug_console_shape_problem(const std::uint16_t verb, const std::uint8_t version, const std::size_t args) noexcept {
    const auto* info = find_debug_verb(verb);
    if (info == nullptr) return "unknown debug verb";
    if (version != debug_console_version) return "unsupported debug verb version";
    if (args > debug_console_max_args || args != info->args_size) return "debug verb arguments have the wrong length";
    return {};
}

std::string_view debug_console_admission_problem(const GalacticSetup& setup, const std::uint16_t verb,
    const std::uint8_t version, const std::size_t args) noexcept {
    if (!debug_console_permitted(setup)) return "debug commands are off in this session";
    if (const auto shape = debug_console_shape_problem(verb, version, args); !shape.empty()) return shape;
    if (find_debug_verb(verb)->cls == DebugVerbKind::single_player && debug_console_human_seats(setup) > 1)
        return "this debug verb is single-player only";
    return {};
}

std::optional<CommandPayload> debug_console_world_effect(const DebugConsoleCommand& command) {
    if (!debug_console_shape_problem(command.verb, command.version, command.args.size()).empty()) return std::nullopt;
    const auto bytes = std::span<const std::uint8_t>(command.args);
    const auto u64 = [&](const std::size_t at) {
        std::uint64_t value{};
        for (std::size_t i = 0; i < 8; ++i) value |= std::uint64_t{bytes[at + i]} << (8 * i);
        return value;
    };
    if (command.verb == debug_verbs::set_planet_owner) {
        DebugSetPlanetOwner effect;
        effect.planet = u64(0);
        effect.owner = 0;
        for (std::size_t i = 0; i < 4; ++i) effect.owner |= static_cast<PlayerId>(bytes[8 + i]) << (8 * i);
        return CommandPayload{effect};
    }
    if (command.verb == debug_verbs::set_fleet_orbit) return CommandPayload{DebugSetFleetOrbit{u64(0), u64(8)}};
    return std::nullopt;
}

namespace {
void put(std::vector<std::uint8_t>& bytes, std::uint64_t value, const unsigned size) {
    for (unsigned i = 0; i < size; ++i) { bytes.push_back(static_cast<std::uint8_t>(value)); value >>= 8U; }
}
std::uint64_t get(const std::vector<std::uint8_t>& bytes, const std::size_t at, const unsigned size) {
    std::uint64_t value{};
    for (unsigned i = 0; i < size; ++i) value |= std::uint64_t{bytes[at + i]} << (8U * i);
    return value;
}
DebugConsoleCommand envelope(const std::uint16_t verb, std::vector<std::uint8_t> args) {
    DebugConsoleCommand command;
    command.verb = verb; command.version = debug_console_version; command.args = std::move(args);
    return command;
}
bool shaped(const DebugConsoleCommand& command, const std::uint16_t verb) {
    return command.verb == verb && debug_console_shape_problem(command.verb, command.version, command.args.size()).empty();
}
} // namespace

DebugConsoleCommand encode_debug_verb(const DebugCompleteArgs& args) {
    std::vector<std::uint8_t> bytes; put(bytes, args.player, 4); return envelope(debug_verbs::complete, std::move(bytes));
}
DebugConsoleCommand encode_debug_verb(const DebugVictoryArgs& args) {
    std::vector<std::uint8_t> bytes; put(bytes, args.player, 4); return envelope(debug_verbs::victory, std::move(bytes));
}
DebugConsoleCommand encode_debug_verb(const DebugInstantBuildArgs& args) {
    std::vector<std::uint8_t> bytes; put(bytes, args.player, 4); put(bytes, args.mode, 1);
    return envelope(debug_verbs::instant_build, std::move(bytes));
}
std::optional<DebugInstantBuildArgs> decode_debug_instant_build(const DebugConsoleCommand& command) {
    if (!shaped(command, debug_verbs::instant_build)) return std::nullopt;
    DebugInstantBuildArgs args{static_cast<PlayerId>(get(command.args, 0, 4)), static_cast<std::uint8_t>(get(command.args, 4, 1))};
    if (args.mode > debug_switch_flip) return std::nullopt;
    return args;
}
std::string_view debug_console_issuer_problem(const DebugConsoleCommand& command, const PlayerId issuer) noexcept {
    if (!shaped(command, debug_verbs::instant_build)) return {};
    return static_cast<PlayerId>(get(command.args, 0, 4)) == issuer ? std::string_view{}
        : std::string_view{"instantbuild switches only the issuing player's own faction"};
}
std::optional<DebugCompleteArgs> decode_debug_complete(const DebugConsoleCommand& command) {
    if (!shaped(command, debug_verbs::complete)) return std::nullopt;
    return DebugCompleteArgs{static_cast<PlayerId>(get(command.args, 0, 4))};
}
std::optional<DebugVictoryArgs> decode_debug_victory(const DebugConsoleCommand& command) {
    if (!shaped(command, debug_verbs::victory)) return std::nullopt;
    return DebugVictoryArgs{static_cast<PlayerId>(get(command.args, 0, 4))};
}
DebugConsoleCommand encode_debug_verb(const DebugPlanetOwnerArgs& args) {
    std::vector<std::uint8_t> bytes; put(bytes, args.planet, 8); put(bytes, args.owner, 4);
    return envelope(debug_verbs::set_planet_owner, std::move(bytes));
}
DebugConsoleCommand encode_debug_verb(const DebugMoneyArgs& args) {
    std::vector<std::uint8_t> bytes; put(bytes, args.player, 4); put(bytes, static_cast<std::uint64_t>(args.amount), 8);
    return envelope(debug_verbs::money, std::move(bytes));
}
DebugConsoleCommand encode_debug_verb(const DebugSpawnArgs& args) {
    std::vector<std::uint8_t> bytes; put(bytes, args.player, 4); put(bytes, args.planet, 8); put(bytes, args.type, 8); put(bytes, args.count, 1);
    return envelope(debug_verbs::spawn, std::move(bytes));
}
DebugConsoleCommand encode_debug_verb(const DebugKillArgs& args) {
    std::vector<std::uint8_t> bytes; put(bytes, args.object, 8);
    return envelope(debug_verbs::kill, std::move(bytes));
}
DebugConsoleCommand encode_debug_verb(const DebugTechArgs& args) {
    std::vector<std::uint8_t> bytes; put(bytes, args.player, 4); put(bytes, static_cast<std::uint64_t>(args.level), 8);
    return envelope(debug_verbs::tech, std::move(bytes));
}
std::optional<DebugMoneyArgs> decode_debug_money(const DebugConsoleCommand& command) {
    if (!shaped(command, debug_verbs::money)) return std::nullopt;
    return DebugMoneyArgs{static_cast<PlayerId>(get(command.args, 0, 4)), static_cast<std::int64_t>(get(command.args, 4, 8))};
}
std::optional<DebugSpawnArgs> decode_debug_spawn(const DebugConsoleCommand& command) {
    if (!shaped(command, debug_verbs::spawn)) return std::nullopt;
    DebugSpawnArgs args{static_cast<PlayerId>(get(command.args, 0, 4)), get(command.args, 4, 8), get(command.args, 12, 8),
        static_cast<std::uint8_t>(get(command.args, 20, 1))};
    if (args.count < 1 || args.count > debug_spawn_count_cap) return std::nullopt;
    return args;
}
std::optional<DebugKillArgs> decode_debug_kill(const DebugConsoleCommand& command) {
    if (!shaped(command, debug_verbs::kill)) return std::nullopt;
    return DebugKillArgs{get(command.args, 0, 8)};
}
std::optional<DebugTechArgs> decode_debug_tech(const DebugConsoleCommand& command) {
    if (!shaped(command, debug_verbs::tech)) return std::nullopt;
    DebugTechArgs args{static_cast<PlayerId>(get(command.args, 0, 4)), static_cast<std::int64_t>(get(command.args, 4, 8))};
    if (args.level < 0) return std::nullopt;
    return args;
}

void DebugUsedLatch::record(const std::uint64_t tick, const std::uint16_t verb) noexcept {
    if (count == 0) first_tick = tick;
    if (count != std::numeric_limits<std::uint32_t>::max()) ++count;
    last_verb = verb;
}

} // namespace eawr::sim::galactic
