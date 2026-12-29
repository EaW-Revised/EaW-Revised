#pragma once

#include "galactic_ai_estimates.hpp"

#include "eawr/sim/world.hpp"

#include <optional>

namespace eawr::script::foc::ai::galactic_goals {

// WGA-60: array order is the stage order. Facts/weights come from the owned
// world, funding and plan adapters; this component does not fabricate them.
enum class SelectionStage : std::uint8_t {
    freestore, budget, tech, team, production, hero, terrain, contrast, survival, count
};
struct StageContribution {
    Real weight{};
    bool permanent_failure{};
};
struct SelectionCandidate {
    gc::TypeId type{};
    std::array<StageContribution, static_cast<std::size_t>(SelectionStage::count)> stages{};
    std::uint32_t selected_count{};
};
struct CandidateScore {
    Real weight{};
    bool removed{};
    std::optional<SelectionStage> rejection;
    std::uint32_t stages_visited{};
};
struct SelectionScores {
    std::vector<CandidateScore> candidates;
    std::optional<std::size_t> best;
};

// Immutable input, disjoint stage evaluation, ordered variety/tie commit.
[[nodiscard]] core::Result<SelectionScores> score_candidates(std::span<const SelectionCandidate>,
    std::uint32_t selected_total, const sim::PartitionExecutor&);
[[nodiscard]] Real freestore_preference(Real path_cost, Real maximum_cost, bool garrison, bool reserved);
[[nodiscard]] std::vector<Real> production_preferences(std::span<const Real> excess_seconds);
// WGA-508: the total-force validity test of one attempted domain. The plan is refused when the force of the target
// still unmatched, over the target's total force, is above the contrast threshold. A target with no force is never unmet.
[[nodiscard]] bool total_force_unmet(Real target_total, Real unmatched_total, Real threshold);
// WGA-508/252: whether one domain refuses the plan. A domain that no proposal attempted never does; an attempted one does when its
// classified breakdown or its total force is unmet.
[[nodiscard]] bool contrast_domain_unmet(bool classified_met, bool attempted, Real target_total, Real unmatched_total, Real threshold);

} // namespace eawr::script::foc::ai::galactic_goals
