#include "eawr/campaign/debug_console_verbs.hpp"

#include <algorithm>
#include <array>

namespace eawr::campaign {

namespace {
namespace verbs = sim::galactic::debug_verbs;
constexpr std::array<DebugVerbExecutor, 9> table{{
    {verbs::set_planet_owner, DebugVerbRoute::world_effect},
    {verbs::set_fleet_orbit, DebugVerbRoute::world_effect},
    {verbs::money, DebugVerbRoute::campaign_effect},
    {verbs::spawn, DebugVerbRoute::campaign_effect},
    {verbs::kill, DebugVerbRoute::campaign_effect},
    {verbs::tech, DebugVerbRoute::campaign_effect},
    {verbs::complete, DebugVerbRoute::campaign_effect},
    {verbs::victory, DebugVerbRoute::campaign_effect},
    {verbs::instant_build, DebugVerbRoute::campaign_effect},
}};
} // namespace

std::span<const DebugVerbExecutor> debug_verb_executors() noexcept { return table; }

const DebugVerbExecutor* find_debug_verb_executor(const std::uint16_t verb) noexcept {
    const auto found = std::find_if(table.begin(), table.end(), [verb](const auto& row) { return row.verb == verb; });
    return found == table.end() ? nullptr : &*found;
}

} // namespace eawr::campaign
