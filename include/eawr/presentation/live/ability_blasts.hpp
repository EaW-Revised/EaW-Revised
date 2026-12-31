#pragma once

#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/sim/tactical/snapshot.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

// Which spawned ability objects blew up in one step, for the blast's effect and sound. It reads the published snapshots
// only and never writes sim state.
namespace eawr::presentation::live {

// BA-85, WLAB-26, WLAB-39: `before` is a spawn of the snapshot before `tick`, `after` the snapshot at `tick`. A countdown
// names its tick. A remote bomb has none until the order, which sets it off in the same step, so it went off when it is
// gone from `after` (or marked as spent there). Without `after` nothing is known.
[[nodiscard]] inline bool ability_spawn_blasted(const sim::tactical::AbilitySpawnState& before,
    const sim::tactical::TacticalSnapshot* const after, const std::uint64_t tick) {
    if (before.detonated) return false;
    if (before.kind != sim::tactical::AbilityKind::place_remote_bomb) return before.due + 1 == tick;
    if (after == nullptr) return false;
    const auto spawns = after->ability_spawns(); // in id order
    const auto found = std::lower_bound(spawns.begin(), spawns.end(), before.id,
        [](const auto& spawn, const std::uint64_t id) { return spawn.id < id; });
    return found == spawns.end() || found->id != before.id || found->detonated;
}

// WHE-62, WLAB-39, WPJ-35: the particle a spawned ability object shows when it goes off: its first Death_Explosions entry,
// or its own lifetime detonation when it lists none. `entry` is the object that entry names (null: not in the catalog).
// A remote bomb's entry is a projectile, which has no picture of its own: it is created at the bomb and ends there without
// a contact, so its lifetime detonation is what shows, and nothing when it names none.
[[nodiscard]] inline std::string ability_blast_particle(const std::string_view death_explosion,
    const data::EffectiveObject* const entry, const std::string_view own_lifetime_detonation) {
    if (death_explosion.empty()) return std::string(own_lifetime_detonation);
    if (entry == nullptr || !core::iequals(entry->type_name, "Projectile")) return std::string(death_explosion);
    const auto* const particle = entry->value("Projectile_Lifetime_Detonation_Particle");
    return particle == nullptr ? std::string{}
        : std::string(core::trim_view(particle->value.raw_text, core::xml_whitespace));
}

} // namespace eawr::presentation::live
