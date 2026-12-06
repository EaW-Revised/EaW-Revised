#pragma once
#include "eawr/sim/galactic/session.hpp"
#include <map>
#include <mutex>
#include <set>

namespace eawr::sim::galactic::session_detail {
struct NativePopulationBase {
    struct QueueReservation {
        PlayerId owner{};
        bool included{};
        math::Fixed raw{};
        std::vector<std::vector<TypeId>> queues;
    };
    std::vector<CensusObject> objects;
    std::vector<PopulationTotal> totals;
    std::map<PlayerId, std::map<TypeId, std::uint64_t>> original_counts;
    std::vector<std::map<TypeId, std::uint64_t>> resolved_counts;
    mutable std::mutex queue_mutex;
    mutable std::map<PlanetId, QueueReservation> queue_reservations;
};
// The census is frozen at attach. The guarded memo is only a derived result;
// each caller checks its complete non-queue input key before reusing it.
struct NativePopulationSchema {
    PopulationCensus census;
    std::optional<std::vector<TypeId>> member_order;
    std::set<EntityId> backed;
    std::map<EntityId, EntityId> initial_containers;
    mutable std::mutex base_mutex;
    mutable std::vector<std::uint64_t> base_key;
    mutable std::shared_ptr<const NativePopulationBase> base;
};
[[nodiscard]] std::shared_ptr<const NativePopulationSchema> native_population_schema(const GalacticSetup&);
struct NativePopulationProjection {
    struct Reservation {
        PlayerId owner{};
        bool included{};
        math::Fixed raw{};
    };
    std::vector<PopulationTotal> totals;
    std::map<PlayerId, std::map<TypeId, std::uint64_t>> original_counts;
    std::vector<std::map<TypeId, std::uint64_t>> resolved_counts;
    std::size_t objects{};
    std::map<PlanetId, Reservation> reservations;
};
[[nodiscard]] bool append_native_population_reservation(const NativePopulationSchema&, PlanetId, TypeId,
    NativePopulationProjection&);
[[nodiscard]] core::Result<NativePopulationProjection> project_native_population(
    const NativePopulationSchema&, std::span<const Planet>, std::span<const Fleet>, std::span<const DetachedUnit>,
    const PoliticalControlSetup*, const MovementSetup*, std::span<const CensusObject>,
    const ProductionSetup&, const PartitionExecutor&);
[[nodiscard]] bool apply_native_population(std::vector<ProductionPlayer>&, std::span<const PopulationTotal>,
    std::vector<std::map<TypeId, std::uint64_t>>&);
} // namespace eawr::sim::galactic::session_detail
