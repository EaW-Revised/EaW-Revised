#pragma once

#include "eawr/sim/tactical/abilities.hpp"

#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

// Which status particle each recipient of a delivered ability projectile shows (WHE-28, WHE-62, AB-71). It reads the
// published deliveries only and never writes sim state.
namespace eawr::presentation::live {

// The Spawn_Effect names of one projectile type; an empty one shows nothing.
struct StatusParticleNames final {
    std::string weaken;   // on a recipient for as long as its timed weaken entry lasts
    std::string attached; // the object an invulnerability or heal delivery attaches (status_particle_entry)
};

// An attached entry does not say which delivery made it. For a type that does both, the heal's particle is taken, as the
// script world does.
[[nodiscard]] inline StatusParticleNames status_particle_names(const sim::tactical::WeakenProfile& weaken,
    const sim::tactical::InvulnerabilityProfile& invulnerability, const sim::tactical::InstantHealProfile& heal) {
    return {weaken.status_effect, heal.on_detonation ? heal.status_effect : invulnerability.status_effect};
}

struct StatusParticle final {
    using Key = std::tuple<std::uint64_t, sim::EntityId, bool>; // delivery, recipient, attached
    Key key;
    const std::string* particle{}; // points into the names
    std::uint64_t expires{};       // the tick the entry ends, without the marker bit

    [[nodiscard]] sim::EntityId target() const noexcept { return std::get<1>(key); }
    [[nodiscard]] bool attached() const noexcept { return std::get<2>(key); }
};

// One row per recipient entry that shows a particle. A timed invulnerability entry shows none: its delivery added an
// attached entry beside it, which has the particle's own lifetime.
[[nodiscard]] inline std::vector<StatusParticle> status_particles(const sim::tactical::AbilitySpawnState& spawn,
                                                                  const StatusParticleNames& names) {
    std::vector<StatusParticle> shown;
    for (const auto& recipient : spawn.recipients) {
        const bool attached = (recipient.expires & sim::tactical::status_particle_entry) != 0;
        const std::string& particle = attached ? names.attached : names.weaken;
        if (particle.empty()) continue;
        shown.push_back({{spawn.id, recipient.target, attached}, &particle,
            recipient.expires & ~sim::tactical::status_particle_entry});
    }
    return shown;
}

} // namespace eawr::presentation::live
