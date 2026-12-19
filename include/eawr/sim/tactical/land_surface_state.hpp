#pragma once

#include "eawr/core/result.hpp"
#include "eawr/sim/tactical/land_surface.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace eawr::sim::tactical {

class LandTerrain;
struct Hit;

// LC-16..20. One immutable row per physical type. Keep unresolved links in their
// authored slots for identity and diagnostics, but never service those slots.
class LandSurfaceBinding final {
public:
    LandSurfaceBinding(TypeId type, std::vector<LandSurfaceProfile> occurrences)
        : type_(type), occurrences_(std::move(occurrences)) {}
    [[nodiscard]] TypeId type() const noexcept { return type_; }
    [[nodiscard]] std::span<const LandSurfaceProfile> occurrences() const noexcept { return occurrences_; }

private:
    TypeId type_;
    std::vector<LandSurfaceProfile> occurrences_;
};

enum class LandSurfaceStat : std::uint8_t { defense, damage, reveal_range, fire_range, speed };

// All entries are category zero, without expiry. Actor and type scope the source
// on the enclosing state. Equal triggers may contribute more than once.
struct LandSurfaceModifier {
    std::uint64_t trigger{};
    LandSurfaceStat stat{};
    math::Fixed value;
    bool operator==(const LandSurfaceModifier&) const = default;
};

struct LandSurfaceHazard {
    math::Fixed amount, delay_seconds;
    std::uint64_t deadline{};
    bool operator==(const LandSurfaceHazard&) const = default;
};

// Checkpoint boundary. Empty previous means uninitialized. Once initialized it
// has one slot per bound occurrence, null until that occurrence has sampled.
struct LandSurfaceActor {
    EntityId actor{invalid_entity_id};
    TypeId type{};
    std::vector<std::optional<std::int32_t>> previous;
    std::vector<LandSurfaceModifier> modifiers;
    std::optional<LandSurfaceHazard> hazard; // can survive while inactive
    bool operator==(const LandSurfaceActor&) const = default;
};

struct LandSurfaceTurn {
    std::uint64_t frame{};
    math::Fixed x, y;
    bool converted_to_enemy{};
    bool has_combat_data{};
};

struct LandSurfaceHitRequest {
    EntityId target{};
    std::uint64_t frame{};
    std::size_t occurrence{};
    math::Fixed amount;
    // Payload for ordered delivery. Recipient gates and the terrain damage type
    // belong to the consumer. apply_hit currently gives ordinary nonprojectile
    // hits script privileges. Resolve terrain admission before live delivery.
    [[nodiscard]] Hit ordinary_hit(std::uint32_t terrain_damage_type) const noexcept;
    bool operator==(const LandSurfaceHitRequest&) const = default;
};

// Call once per enabled due turn on disjoint actor state. The first call creates
// slots only. Errors leave the actor unchanged. Commit the returned requests in
// actor service order, preserving occurrence order within each actor.
[[nodiscard]] core::Result<std::vector<LandSurfaceHitRequest>> service_land_surface(
    const LandSurfaceBinding& binding, LandSurfaceActor& actor, const LandTerrain& terrain,
    const LandSurfaceTurn& turn);

} // namespace eawr::sim::tactical
