#pragma once

#include "eawr/sim/galactic/production.hpp"
#include <cstdint>
#include <memory>
#include <span>

namespace eawr::sim::galactic {
// The rows of one producer, ascending offer order, together with whatever keeps them alive.
struct ProductionOfferRows {
    std::shared_ptr<const void> owner;
    std::span<const ObservedProductionOffer> rows;
    [[nodiscard]] auto begin() const noexcept { return rows.begin(); }
    [[nodiscard]] auto end() const noexcept { return rows.end(); }
    [[nodiscard]] std::size_t size() const noexcept { return rows.size(); }
    [[nodiscard]] bool empty() const noexcept { return rows.empty(); }
};

// Counters of one view's row cache, shared by every publication of that view (diagnostic, never a simulation input).
struct ProductionOfferWork {
    std::uint64_t producers_evaluated{}; // producers whose rows were computed
    std::uint64_t rows_evaluated{};      // rows computed for them
    std::uint64_t producers_reused{};    // lookups answered by rows of an earlier publication with equal inputs
    std::uint64_t all_rows_built{};      // times the full row column was assembled
};

// The production-offer rows of one publication (#9774 part 2). A publication carries the immutable inputs the admission
// reads, not the rows: a producer's rows are evaluated when a reader asks for them (the viewer thread asks for the open
// planet) and cached per producer under the same invalidation keys the whole-column rebuild used (#6933), so rows of a
// producer whose inputs did not change are the same rows as in the previous publication. The rows are a pure function
// of the inputs, equal for any reader, any order of asking and any worker count; they are not part of the state hash.
class ProductionOfferBook {
public:
    virtual ~ProductionOfferBook() = default;
    // Rows of one producer; empty when the planet is not one of the local player's admitted producers.
    [[nodiscard]] virtual ProductionOfferRows rows_for(PlanetId) const = 0;
    // Every producer's rows in producer order, assembled once per publication and kept with it. Meant for drivers, the
    // install CLI and memory accounting: a reader that needs one planet asks rows_for instead.
    [[nodiscard]] virtual std::span<const ObservedProductionOffer> all() const = 0;
    // The size of all(), without evaluating anything.
    [[nodiscard]] virtual std::size_t row_count() const = 0;
    [[nodiscard]] virtual ProductionOfferWork work() const = 0;
    // Equal for two books whose rows come from the same admission inputs over equal columns (#10260).
    [[nodiscard]] virtual const void* inputs_identity() const noexcept { return this; }
};
} // namespace eawr::sim::galactic
