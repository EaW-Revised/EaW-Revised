#pragma once

#include "eawr/core/checkpoint_limits.hpp"
#include "eawr/core/result.hpp"
#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

// The galactic replay, EAWRGCR v11 (docs/galactic-replay-format.md): the tick-zero galaxy with its
// identities, seed, players, seats and options, every executed GameCommand in canonical
// (tick, seat, sequence) order, and the final tick. A recorded live run replays itself headless
// with identical per-tick hashes.
namespace eawr::sim::galactic {

class OfferPool;

inline constexpr std::uint16_t galactic_replay_format_version = 16;
inline constexpr std::uint32_t galactic_rules_version = 7;
inline constexpr std::size_t galactic_replay_max_bytes = core::checkpoint_byte_limit;
inline constexpr std::size_t galactic_replay_max_payload = 64U * 1024U;

// Ordered engine effects share the replay journal, while ordinary player
// command ordering stays (tick, seat, sequence). Barrier effects at frontier N
// precede world service N and follow completed world service N-1.
enum class NativeEffectPhase : std::uint8_t { barrier, world_service };
enum class NativeEffectKind : std::uint16_t {
    fleet = 1, launch = 2, land = 3, orbit_recheck = 4,
    production = 5, magic = 6, cash = 7, production_payment = 8, production_finish = 9,
    invasion = 10, actor_land = 11, technology = 12, technology_price = 13,
    ability_lifecycle = 14, tactical_built = 15, corruption_lifecycle = 16,
    planet_ruins = 17, // coordinator-reserved: shared live ruins adapter
    income_block = 18, // coordinator-reserved: WGEP-163 source-scoped income blockers
    production_lock = 19, // coordinator-reserved: story production lock (#683)
    story_reward = 20, // coordinator-reserved: story spawn and credits (#683); its replayer is registered by the campaign owner
    identity_reservation = 21, // coordinator-reserved: S9b entity/invasion ID frontiers (GFS-A22)
    story_ai_usage = 22, // world-owned script actor facts
    object_despawn = 23, // script removal without battle scoring
    debug_console = 24, // DC-5 #8378: a debug-console credit grant or creation, applied by the campaign's debug executor
    player_stance = 25, // #6819: a script's Make_Ally / Make_Enemy, and the reset when a tactical battle returns
    script_deploy = 26, // WGCH-223: a script's galactic Activate_Ability deploys one unit to its planet
    story_changes = 27 // WST-33/34: the credit and starbase changes a step told the plots, applied by the game session
};
// The highest kind a journal may carry (framing checks use it, so a new kind moves only this line).
inline constexpr NativeEffectKind last_native_effect_kind = NativeEffectKind::story_changes;
struct NativeEffect {
    std::uint64_t frontier{}, sequence{};
    NativeEffectPhase phase{};
    NativeEffectKind kind{};
    std::vector<std::uint8_t> payload;
    bool operator==(const NativeEffect&) const = default;
};
// #13296: who wrote a journal entry, as the live game knew it when the entry was made. `script`: a script service of the step, after the AI;
// `resident`: one before the galactic mode of the next step, at the same frontier, after the story. `service` tells the services of one
// frontier apart, from 1 in the order in which they published; 0 for a script without an ordered world host, and for the others.
enum class NativeWriter : std::uint8_t { unknown = 0, ai = 1, story = 2, script = 3, resident = 4 };
struct NativeAuthor {
    NativeWriter writer{};
    std::uint32_t service{};
    bool operator==(const NativeAuthor&) const = default;
};
// The entries from sequence `first` on that one author wrote. A journal keeps such runs in ascending order, without empty ones and
// without two that could be one; an entry in none of them has an unknown writer.
struct NativeAuthorRun {
    std::uint64_t first{}, count{};
    NativeAuthor by;
    bool operator==(const NativeAuthorRun&) const = default;
};
struct GalacticReplay {
    GalacticSetup setup;
    std::uint64_t final_tick_count{};
    std::vector<GameCommand> commands;
    std::vector<NativeEffect> native_effects{};
    std::vector<NativeAuthorRun> native_authors{}; // of native_effects, by their sequence
    friend bool operator==(const GalacticReplay&, const GalacticReplay&) = default;
};

// The setup is valid, every command is a known payload for a listed seat in strictly increasing
// canonical order below the final tick, and the final tick is within the galactic tick limit.
[[nodiscard]] core::Result<void> validate_replay(const GalacticReplay& replay);
// With an offer pool (the checkpoint's embedded recording) the setup's production offer tables are written as indices
// into the pool and read back from it; the replay file format itself, with the tables inline, is the default.
// Reading a pooled recording without its pool, or an inline one with a pool, is malformed.
[[nodiscard]] core::Result<GalacticReplay> parse_replay(
    std::span<const std::uint8_t> bytes, std::string_view logical_path = {}, const OfferPool* pool = nullptr);
// A command window over the primary replay's setup. The capture supplies the live interactive seat
// separately because a campaign recording can override it. Windows carry no native-effect journal.
struct ReplayCommandWindow {
    std::uint64_t final_tick_count{};
    std::vector<GameCommand> commands;
    std::vector<std::uint8_t> encoded;
};
// A checkpoint can request the standalone frontier input at the same time. Both forms share validation and common bytes.
[[nodiscard]] core::Result<std::vector<std::uint8_t>> write_replay(const GalacticReplay& replay, OfferPool* pool = nullptr,
    std::vector<std::uint8_t>* standalone_copy = nullptr, std::span<ReplayCommandWindow> windows = {},
    SeatId window_interactive_seat = {});

} // namespace eawr::sim::galactic
