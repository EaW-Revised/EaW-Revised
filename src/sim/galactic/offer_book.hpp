#pragma once

// The inputs of the production-offer rows and their lazy evaluation (#9774 part 2). Internal to the galactic session:
// the public face is ProductionOfferBook (eawr/sim/galactic/offer_book.hpp).

#include "eawr/sim/galactic/income.hpp"
#include "eawr/sim/galactic/offer_book.hpp"
#include "eawr/sim/galactic/production.hpp"

#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace eawr::sim::galactic {

// What only one visible producer's rows read besides the shared inputs (#6933), with the facts the rows take from it.
struct ProductionOfferProducer {
    PlanetId planet{};
    std::vector<std::uint8_t> segment; // the producer's own menu inputs; equal segments mean equal rows
    bool present{};                    // the planet exists in the owner table (a missing one is not admitted)
    PlayerId owner{};
    std::vector<TypeId> unlocks;       // the local player's corruption build unlocks on this planet
    friend bool operator==(const ProductionOfferProducer&, const ProductionOfferProducer&) = default;
};

// Exact local admission inputs: queue membership, local account/population/limits, visible producers, fleet
// prerequisites, reductions and local corruption unlocks. Queue countdowns and AI account payments do not affect them.
struct ProductionOfferKey {
    std::vector<PlanetId> visible;
    std::vector<std::uint64_t> fleets;
    std::vector<ProductionReductionSource> reductions;
    std::vector<std::uint8_t> admission; // what every producer's rows share
    std::vector<ProductionOfferProducer> producers; // the visible producers, ascending planet
    friend bool operator==(const ProductionOfferKey&, const ProductionOfferKey&) = default;
    [[nodiscard]] const ProductionOfferProducer* producer(PlanetId planet) const noexcept {
        const auto at = std::lower_bound(producers.begin(), producers.end(), planet,
            [](const auto& row, auto id) { return row.planet < id; });
        return at != producers.end() && at->planet == planet ? &*at : nullptr;
    }
    // The inputs every producer's rows share; with equal producer segments the producer's rows are equal.
    [[nodiscard]] bool shared_equal(const ProductionOfferKey& other) const {
        return admission == other.admission && fleets == other.fleets && reductions == other.reductions;
    }
};

// Everything one producer's rows read, by reference.
struct OfferEvaluation {
    const ProductionSetup& production;
    const ProductionPlayer& player;
    const GalacticPlayerEconomy& account;
    std::span<const Fleet> fleets;
    const std::vector<IncomeSetup::OfferBasis>* basis{}; // null: no income owner
    std::span<const ProductionReductionSource> reductions;
    const EconomyCorruptionState* corruption{};
    const PopulationTotal* total{}; // null unless the campaign counts population
    EntityId next_id{};
    std::size_t live_object_count{};
    const ProductionReservations& reservations;
    PlayerId local{};
};
// The rows of one producer, in the producer's offer order.
[[nodiscard]] std::vector<ObservedProductionOffer> evaluate_offer_rows(const OfferEvaluation&, const PlanetProduction&,
    PlayerId planet_owner, std::span<const TypeId> unlocks);

// The local human's production and account rows; null when the view has no admitted local human (no rows at all).
struct OfferLocal { const ProductionPlayer* player{}; const GalacticPlayerEconomy* account{}; };
[[nodiscard]] OfferLocal find_offer_local(const std::optional<ProductionSetup>&, const std::optional<PlayerEconomySetup>&, PlayerId);

// The rows evaluated for earlier publications of one view, shared by all of them: a producer whose inputs equal the
// ones its cached rows were computed under keeps them. Readers on different threads share it under the mutex.
class OfferRowCache {
public:
    static constexpr std::size_t capacity = 32; // producers kept; the open planet needs one
    struct Entry {
        PlanetId planet{};
        std::shared_ptr<const ProductionOfferKey> key; // the inputs the rows were computed under
        std::shared_ptr<const std::vector<ObservedProductionOffer>> rows;
        std::uint64_t used{};
    };
    mutable std::mutex mutex;
    std::vector<Entry> entries;
    std::uint64_t clock{};
    // The assembled full column of the newest key that asked for it; publications under that key share it.
    std::shared_ptr<const ProductionOfferKey> all_key;
    std::shared_ptr<const std::vector<ObservedProductionOffer>> all_rows;
    ProductionOfferWork work;
};

// The immutable columns a publication holds for the rows; shared with the publication's other readers by pointer.
struct OfferBookInputs {
    PlayerId local{};
    std::shared_ptr<const ProductionOfferKey> key;
    std::shared_ptr<const std::optional<ProductionSetup>> production;
    std::shared_ptr<const std::optional<PlayerEconomySetup>> economy;
    std::shared_ptr<const std::vector<Fleet>> fleets;
    std::shared_ptr<const std::optional<EconomyCorruptionState>> corruption;
    std::shared_ptr<const std::vector<IncomeSetup::OfferBasis>> basis; // null: no income owner
    bool census{};
    std::optional<PopulationTotal> total; // the local player's, when the campaign counts population
    EntityId next_id{};
    std::size_t live_object_count{};
};
[[nodiscard]] std::shared_ptr<const ProductionOfferBook> make_offer_book(OfferBookInputs, std::shared_ptr<OfferRowCache>);

} // namespace eawr::sim::galactic
