#pragma once

// DC-3 #8377: the campaign layer's debug-console verb executor table. Every verb the sim registry knows
// (include/eawr/sim/galactic/debug_console.hpp) must have exactly one row here; a test keeps the two tables and
// docs/registries/console-verbs.json equal. A console handler never calls a sim setter directly: it encodes an envelope and
// this table decides where the admitted verb runs.

#include "eawr/sim/galactic/debug_console.hpp"

#include <cstdint>
#include <span>

namespace eawr::campaign {

enum class DebugVerbRoute : std::uint8_t {
    world_effect, // forwarded to the galactic session, which applies the effect named by sim::galactic::debug_console_world_effect
    campaign_effect, // DC-5 #8378: applied by the campaign's debug applier (GameSession::set_debug_verbs) through the trusted
                     // writers, which journal it; a step that replays the native journal skips it (the journal applies)
};

struct DebugVerbExecutor {
    std::uint16_t verb{};
    DebugVerbRoute route{DebugVerbRoute::world_effect};
};

[[nodiscard]] std::span<const DebugVerbExecutor> debug_verb_executors() noexcept;
[[nodiscard]] const DebugVerbExecutor* find_debug_verb_executor(std::uint16_t verb) noexcept;

} // namespace eawr::campaign
