#pragma once
#include "eawr/sim/galactic/session.hpp"
#include "eawr/sim/galactic/income.hpp"
#include "eawr/sim/galactic/snapshot.hpp"

#include <memory>
#include <optional>

namespace eawr::sim::galactic::session_detail {
struct NativeIncomeSourceCandidate { EconomicSource source; bool fallback{}; };
void project_native_income(IncomeSetup&, const IncomeSetup&, const PoliticalControlSetup*,
    std::span<const Planet>, std::span<const Fleet>, std::span<const DetachedUnit>,
    const ProductionSetup*, std::span<const CensusObject>, std::vector<NativeIncomeSourceCandidate>&);
using NativeIncomeEdges = std::vector<std::vector<std::pair<std::size_t, std::size_t>>>;
// The tables the mining/gambling bonus reads from an income setup, borrowed: the shadow view needs no copy of the
// whole setup (its offer rows and type profiles) per projection.
struct IncomeSourceTables {
    std::span<const EconomicType> types;
    std::span<const EconomicPlanet> planets;
    std::span<const EconomicSource> sources;
    std::span<const IncomeWithdrawal> withdrawn;
};
// Reconcile a staged or live roster without changing input tables or values.
[[nodiscard]] bool reconcile_income_order(IncomeState&, const IncomeSourceTables&, std::span<const Planet>);
// The same reconcile on the order rows alone: a shadow view copies the order, not the whole income state, to find out
// whether it changes (the gambling rows are read, never written).
[[nodiscard]] bool reconcile_income_order(std::vector<IncomeModifierIdentity>& order, std::span<const GamblingIncomeState> gambling,
    const IncomeSourceTables&, std::span<const Planet>);
[[nodiscard]] core::Result<std::vector<math::Fixed>> project_native_income_bonuses(
    const IncomeSourceTables*, std::span<const GamblingIncomeState>, std::span<const Planet>,
    std::span<const math::Fixed>, const PartitionExecutor&);
[[nodiscard]] core::Result<std::vector<math::Fixed>> project_native_income_bonuses(
    const IncomeSetup*, std::span<const IncomeWithdrawal>, std::span<const GamblingIncomeState>, std::span<const Planet>,
    std::span<const math::Fixed>, const PartitionExecutor&,
    // #6680: when given, receives each planet's per-source rows in the order they are summed.
    std::vector<std::vector<PlanetIncomeForecast::Line>>* rows = nullptr);
[[nodiscard]] core::Result<std::vector<PlanetIncomeContribution>> project_native_income_contributions(
    const FiscalSetup&, std::span<const Planet>, std::span<const math::Fixed>, const PoliticalControlSetup*,
    const EconomyCorruptionState*, const IncomeState*, std::span<const math::Fixed>, const NativeIncomeEdges&,
    const PartitionExecutor&);

// One gathered income-source candidate with the key of the container row it came from (fleet id, detached member id,
// planet id or actor id), so a view can drop and re-gather exactly the rows it edited.
struct IncomeSourceRow {
    std::uint64_t key{};
    NativeIncomeSourceCandidate candidate;
    friend bool operator==(const IncomeSourceRow& a, const IncomeSourceRow& b) noexcept {
        return a.key == b.key && a.candidate.source == b.candidate.source && a.candidate.fallback == b.candidate.fallback;
    }
};
using IncomeSourceRows = std::vector<IncomeSourceRow>;
// The gather of the income sources, row by row, in the order the full gather walks them. Each appends the candidates of
// one container row; `types` is the setup's profile table (a candidate needs an economic profile).
void gather_fleet_income_sources(std::span<const EconomicType> types, const Fleet&, IncomeSourceRows&);
void gather_detached_income_sources(std::span<const EconomicType> types, const DetachedUnit&, IncomeSourceRows&);
void gather_landed_income_sources(std::span<const EconomicType> types, const ControlPlanet&, IncomeSourceRows&);
void gather_production_income_sources(std::span<const EconomicType> types, const PlanetProduction&, IncomeSourceRows&);
void gather_actor_income_sources(std::span<const EconomicType> types, const CensusObject&, IncomeSourceRows&);
} // namespace eawr::sim::galactic::session_detail

namespace eawr::sim::galactic {
// What one view's income projection keeps for the next view: the gathered candidates by section, the sources they resolve
// to, and the per-planet income those sources give. Derived cache, never state: excluded from every hash and byte stream.
// The income modifier order a view reconciled against one resolved source list: `to` is the fixed point of the reconcile for
// exactly those sources, so a later view of the same lineage that starts from `to` and resolves the same sources (the same
// vector object, pinned here) needs no reconcile. Everything else the reconcile reads (planet owners, withdrawals, gambling
// rows, type and planet tables) is a column a view never edits, so it is the same along one lineage.
struct IncomeOrderMemo {
    std::shared_ptr<const std::vector<EconomicSource>> sources;
    std::vector<IncomeModifierIdentity> to;
};
struct IncomeProjectionBasis {
    std::shared_ptr<const session_detail::IncomeSourceRows> fleets, detached, landed, production, actors;
    std::shared_ptr<const std::vector<PlanetId>> inactive_planets;
    std::shared_ptr<const std::vector<EconomicSource>> sources;
    std::optional<std::vector<std::pair<PlanetId, math::Fixed>>> income;
    std::shared_ptr<const IncomeOrderMemo> order; // derived cache, see IncomeOrderMemo
};
} // namespace eawr::sim::galactic

namespace eawr::sim::galactic::session_detail {
// The state one projection reads (the new view's columns plus the lineage's constant schemas).
struct NativeIncomeProjectionState {
    const IncomeSetup* schema{};   // null: the lineage has no income setup (no sources, zero bonus)
    const FiscalSetup* fiscal{};
    std::span<const math::Fixed> base_credits;
    const NativeIncomeEdges* edges{};
    std::span<const Planet> planets;
    std::span<const Fleet> fleets;
    std::span<const DetachedUnit> detached;
    const PoliticalControlSetup* control{};
    const ProductionSetup* production{};
    std::span<const CensusObject> actors;
    const EconomyCorruptionState* corruption{};
    const IncomeState* income{};
};
// The rows a view edited against its predecessor. A section whose pointer is null is unchanged.
struct NativeIncomeDelta {
    const std::vector<std::uint64_t>* fleets{};   // fleet ids, ascending unique
    const std::vector<std::uint64_t>* detached{}; // detached member ids, ascending unique
    const std::vector<std::uint64_t>* actors{};   // actor ids, ascending unique
    const std::vector<std::uint64_t>* landed{};   // planet ids whose control row may differ, ascending unique
    const std::vector<std::uint64_t>* production{}; // planet ids whose production row may differ, ascending unique
};
struct NativeIncomeBasisWork { std::size_t rows_regathered{}, sources_rebuilt{}, contributions_rebuilt{}; };
// Builds the basis of `state`. With `previous` and `delta` it re-gathers only the edited rows and reruns the bonus and the
// contribution only when the resolved sources changed; without them it gathers everything. Either way the result equals
// the full projection byte for byte.
[[nodiscard]] std::shared_ptr<const IncomeProjectionBasis> project_native_income_basis(const NativeIncomeProjectionState& state,
    const std::shared_ptr<const IncomeProjectionBasis>& previous, const NativeIncomeDelta* delta, const PartitionExecutor& executor,
    NativeIncomeBasisWork* work = nullptr);
// The legacy whole-state projection of the same totals (project_native_income + bonuses + contributions); the test hooks
// check the basis against it.
[[nodiscard]] std::optional<std::vector<std::pair<PlanetId, math::Fixed>>> project_native_income_full(
    const NativeIncomeProjectionState& state, const PartitionExecutor& executor,
    std::vector<EconomicSource>* sources = nullptr);
} // namespace eawr::sim::galactic::session_detail
