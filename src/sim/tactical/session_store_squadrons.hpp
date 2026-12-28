#pragma once

#include "session_types.hpp"
#include "eawr/sim/tactical/shared_list.hpp"

namespace eawr::sim::tactical::session_detail {

// Ordered fragments preserve the session's original member lifetime order.
struct SessionStoreSquadronRoster {
    SharedList<Squadron> squadrons; // live, ascending container ID (#271); the published snapshot shares it (#5907)
    explicit SessionStoreSquadronRoster(const TacticalSetup& source) : squadrons(source.squadrons) {}
};

struct SessionStoreFlightScratch {
    std::map<EntityId, math::TrigCache> craft_trig; // scratch; one writer per craft
    std::vector<CraftObstacle> craft_obstacles; // FD-10: retain the high-water capacity between ticks
};

struct SessionStoreFlights {
    std::map<EntityId, CraftState> crafts;     // #75: squadron craft that fly by a craft profile
    std::map<EntityId, SquadronState> minds;   // #75: by container, squadrons of a known type
    std::map<EntityId, SpawnerState> spawners; // #75: hangars of SPAWN_SQUADRON units
};

struct SessionStoreDeathSpins {
    std::vector<DeathSpin> spins;              // #447: killed craft spinning away, ascending ID
};

} // namespace eawr::sim::tactical::session_detail
