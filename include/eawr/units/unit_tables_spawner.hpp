#pragma once

#include "eawr/units/unit_tables_common.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eawr::units {

struct SpawnEntry final {
    std::string squadron;
    std::uint32_t squadron_index{no_index};
    std::int32_t count{};
    bool operator==(const SpawnEntry&) const = default;
};

// SPAWN_SQUADRON lists. The six authored tiers are selected at hangar setup;
// the Tech_0 aliases remain available to existing content consumers.
struct Spawner final {
    std::vector<SpawnEntry> starting;
    std::optional<Fixed> delay_seconds;
    std::vector<SpawnEntry> reserves;
    bool reserves_used{false};
    std::array<std::vector<SpawnEntry>, 6> campaign_starting, campaign_reserves;
    bool operator==(const Spawner&) const = default;
};

// WGT-103 (legacy #3231): the SPAWN_INDIGENOUS_UNITS data of a placed land object (land tables only). Names are resolved
// object ids; an entry that does not resolve stays as written and spawns nothing. Absent tags take the debug build's defaults.
struct IndigenousSpawner final {
    std::vector<std::string> units; // Spawned_Indigenous_Units_Type, authored order
    std::string pack;               // Spawned_Indigenous_Pack_Type; empty when unauthored
    std::int32_t quantity{1};       // Spawned_Indigenous_Units_Quantity
    // xml-fallback: Spawned_Indigenous_Units_Delay_Seconds; load: src/units/unit_tables_land.cpp#load_indigenous_spawner
    Fixed delay_seconds{Fixed::from_raw(5 * Fixed::scale)};
    // xml-fallback: Spawn_Indigenous_Units_Radius; load: src/units/unit_tables_land.cpp#load_indigenous_spawner
    Fixed radius{Fixed::from_raw(200 * Fixed::scale)};
    Fixed chance{Fixed::from_raw(Fixed::scale)};             // Spawn_Indigenous_Units_Chance
    // xml-fallback: Max_Distance_From_Spawner; load: src/units/unit_tables_land.cpp#load_indigenous_spawner
    Fixed leash{Fixed::from_raw(500 * Fixed::scale)};
    bool packs{};                   // Spawn_Indigenous_Units_In_Packs
    bool operator==(const IndigenousSpawner&) const = default;
};

struct SquadronMember final {
    std::string craft;
    std::uint32_t craft_index{no_index};
    std::optional<Vec3> offset; // Squadron_Offsets by member order
    bool operator==(const SquadronMember&) const = default;
};

} // namespace eawr::units
