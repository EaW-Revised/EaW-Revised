#pragma once

// DC-3 #8377: the typed debug-console envelope's rules, shared by admission, the session gate, replay validation and the
// campaign executor. Verb ids are permanent (docs/registries/console-verbs.json); tests keep that file, this table and the
// campaign executor table equal. No text crosses the wire: args are typed, fixed-size numbers.

#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace eawr::sim::galactic {

inline constexpr std::uint8_t debug_console_version = 1;
inline constexpr std::size_t debug_console_max_args = 256;
inline constexpr std::uint8_t debug_spawn_count_cap = 50; // the design's cap: a larger count is refused, not clamped

// S: a simulation cheat, allowed in any session with permission. P: single-player only, refused whenever more than one
// human seat exists, even with permission.
enum class DebugVerbKind : std::uint8_t { sim = 1, single_player = 2 };

struct DebugVerbInfo {
    std::uint16_t verb{};
    std::string_view name;
    DebugVerbKind cls{DebugVerbKind::sim};
    std::size_t args_size{}; // exact encoded length of the args
};

namespace debug_verbs {
inline constexpr std::uint16_t set_planet_owner = 200; // args: planet u64, owner u32 (what session opcode 62 does)
inline constexpr std::uint16_t set_fleet_orbit = 201;  // args: fleet u64, planet u64 (what session opcode 63 does)
// DC-5 #8378: run by the campaign's debug executor (route campaign_effect), never by the galactic session itself.
inline constexpr std::uint16_t money = 202; // args: player u32, amount i64 (whole credits; negative removes)
inline constexpr std::uint16_t spawn = 203; // args: player u32, planet u64, type u64, count u8 (1..50)
inline constexpr std::uint16_t kill = 204;  // args: object u64 (a fleet or a galactic object; removed with no battle death)
inline constexpr std::uint16_t tech = 205;  // args: player u32, level i64 (raises the maximum when needed)
inline constexpr std::uint16_t complete = 206; // RCC-101: player u32
inline constexpr std::uint16_t victory = 207; // RCC-117: player u32
inline constexpr std::uint16_t instant_build = 208; // #13445: player u32 (the issuer's own), mode u8 (0 off, 1 on, 2 flip)
} // namespace debug_verbs

[[nodiscard]] std::span<const DebugVerbInfo> debug_verb_table() noexcept;
[[nodiscard]] const DebugVerbInfo* find_debug_verb(std::uint16_t verb) noexcept;

// Permission is derived, never stored: the agreed lobby switch (`debug_commands`, hashed, DC-7) or a local single-human
// campaign. It adds no byte to any hash, replay or save. A networked session needs the agreed switch.
[[nodiscard]] bool debug_console_permitted(const GalacticSetup& setup) noexcept;

// The ONE human-seat count of the debug gate: the human seats of the agreed setup (`setup.seats`), whether or not a seat is
// still active (a dropped seat still exists for the single-player class). Live admission, the session gates and replay
// validation all read it from the same agreed state, so a seat drop can never split live from replay.
[[nodiscard]] std::size_t debug_console_human_seats(const GalacticSetup& setup) noexcept;

// The structural verdict on an envelope that does not depend on live state: known verb, supported version, exact length.
// Returns an empty view when fine, else the named refusal.
[[nodiscard]] std::string_view debug_console_shape_problem(std::uint16_t verb, std::uint8_t version, std::size_t args) noexcept;

// The full verdict used identically by admission (GalacticSessionAdapter::authorize), the session gate and replay validation:
// permission, shape, and P verbs with more than one human seat (debug_console_human_seats). Empty = admitted.
[[nodiscard]] std::string_view debug_console_admission_problem(
    const GalacticSetup& setup, std::uint16_t verb, std::uint8_t version, std::size_t args) noexcept;

// The verdict that needs the issuing seat's player, taken where the command executes: a standing switch is the issuer's own.
[[nodiscard]] std::string_view debug_console_issuer_problem(const DebugConsoleCommand& command, PlayerId issuer) noexcept;

// The world-effect verbs (200, 201) are executed by the session as the equivalent opcode-62/63 payload. Returns that payload,
// or nothing when the verb is not a world-effect verb or its args do not decode.
[[nodiscard]] std::optional<CommandPayload> debug_console_world_effect(const DebugConsoleCommand& command);

// DC-5 #8378: the typed arguments of each galactic verb. The encoders are the only writers of `args` (little-endian, the
// registry's layout); a decoder returns nothing for another verb, a bad shape or an out-of-range field.
struct DebugPlanetOwnerArgs { PlanetId planet{}; PlayerId owner{}; friend bool operator==(const DebugPlanetOwnerArgs&, const DebugPlanetOwnerArgs&) = default; };
struct DebugMoneyArgs { PlayerId player{}; std::int64_t amount{}; friend bool operator==(const DebugMoneyArgs&, const DebugMoneyArgs&) = default; };
struct DebugSpawnArgs { PlayerId player{}; PlanetId planet{}; TypeId type{}; std::uint8_t count{1}; friend bool operator==(const DebugSpawnArgs&, const DebugSpawnArgs&) = default; };
struct DebugKillArgs { EntityId object{}; friend bool operator==(const DebugKillArgs&, const DebugKillArgs&) = default; };
struct DebugTechArgs { PlayerId player{}; std::int64_t level{}; friend bool operator==(const DebugTechArgs&, const DebugTechArgs&) = default; };
struct DebugCompleteArgs { PlayerId player{}; };
struct DebugVictoryArgs { PlayerId player{}; };
inline constexpr std::uint8_t debug_switch_flip = 2; // a switch's mode that turns the state the command finds
struct DebugInstantBuildArgs { PlayerId player{}; std::uint8_t mode{}; friend bool operator==(const DebugInstantBuildArgs&, const DebugInstantBuildArgs&) = default; };
[[nodiscard]] DebugConsoleCommand encode_debug_verb(const DebugCompleteArgs&);
[[nodiscard]] DebugConsoleCommand encode_debug_verb(const DebugVictoryArgs&);
[[nodiscard]] DebugConsoleCommand encode_debug_verb(const DebugInstantBuildArgs&);
[[nodiscard]] std::optional<DebugInstantBuildArgs> decode_debug_instant_build(const DebugConsoleCommand&); // mode 0 to 2
[[nodiscard]] std::optional<DebugCompleteArgs> decode_debug_complete(const DebugConsoleCommand&);
[[nodiscard]] std::optional<DebugVictoryArgs> decode_debug_victory(const DebugConsoleCommand&);
[[nodiscard]] DebugConsoleCommand encode_debug_verb(const DebugPlanetOwnerArgs&);
[[nodiscard]] DebugConsoleCommand encode_debug_verb(const DebugMoneyArgs&);
[[nodiscard]] DebugConsoleCommand encode_debug_verb(const DebugSpawnArgs&);
[[nodiscard]] DebugConsoleCommand encode_debug_verb(const DebugKillArgs&);
[[nodiscard]] DebugConsoleCommand encode_debug_verb(const DebugTechArgs&);
[[nodiscard]] std::optional<DebugMoneyArgs> decode_debug_money(const DebugConsoleCommand&);
[[nodiscard]] std::optional<DebugSpawnArgs> decode_debug_spawn(const DebugConsoleCommand&); // count 1..debug_spawn_count_cap
[[nodiscard]] std::optional<DebugKillArgs> decode_debug_kill(const DebugConsoleCommand&);
[[nodiscard]] std::optional<DebugTechArgs> decode_debug_tech(const DebugConsoleCommand&); // level >= 0

// The "debug used" latch. Absent from every state, hash and save while `count == 0`.
struct DebugUsedLatch {
    std::uint64_t first_tick{};
    std::uint32_t count{};
    std::uint16_t last_verb{};
    [[nodiscard]] bool used() const noexcept { return count != 0; }
    void record(std::uint64_t tick, std::uint16_t verb) noexcept;
    friend constexpr bool operator==(const DebugUsedLatch&, const DebugUsedLatch&) noexcept = default;
};

} // namespace eawr::sim::galactic
