#include "offer_book.hpp"

#include <algorithm>
#include <stdexcept>

namespace eawr::sim::galactic {
namespace {
class LiveOfferBook final : public ProductionOfferBook {
public:
    LiveOfferBook(OfferBookInputs inputs, std::shared_ptr<OfferRowCache> cache)
        : in_(std::move(inputs)), cache_(std::move(cache)) {
        if (in_.production && in_.economy && in_.key)
            local_ = find_offer_local(*in_.production, *in_.economy, in_.local);
    }

    [[nodiscard]] ProductionOfferRows rows_for(const PlanetId planet) const override {
        const auto* producer = admitted(planet);
        if (!producer) return {};
        auto rows = rows_of(*producer, true);
        const std::span<const ObservedProductionOffer> view(*rows);
        return {std::move(rows), view};
    }

    [[nodiscard]] std::span<const ObservedProductionOffer> all() const override {
        const std::lock_guard lock(mutex_);
        if (all_) return *all_;
        {
            const std::lock_guard shared(cache_->mutex);
            if (cache_->all_key == in_.key && cache_->all_rows) { all_ = cache_->all_rows; return *all_; }
        }
        auto built = std::make_shared<std::vector<ObservedProductionOffer>>();
        if (local_.player) {
            built->reserve(count());
            for (const auto& planet : in_.production->value().planets) {
                const auto* producer = admitted(planet.planet);
                if (!producer) continue;
                const auto rows = rows_of(*producer, false);
                built->insert(built->end(), rows->begin(), rows->end());
            }
        }
        all_ = std::move(built);
        const std::lock_guard shared(cache_->mutex);
        cache_->all_key = in_.key; cache_->all_rows = all_;
        ++cache_->work.all_rows_built;
        return *all_;
    }

    [[nodiscard]] std::size_t row_count() const override {
        const std::lock_guard lock(mutex_);
        return count();
    }

    [[nodiscard]] ProductionOfferWork work() const override {
        const std::lock_guard lock(cache_->mutex);
        return cache_->work;
    }

    [[nodiscard]] const void* inputs_identity() const noexcept override { return in_.key.get(); }

private:
    // An admitted producer: a visible planet of the local human that has a production row and an owner row, and, when the
    // campaign counts population, a total for the local player.
    [[nodiscard]] const PlanetProduction* admitted(const PlanetId planet) const {
        if (!local_.player || !local_.account) return nullptr;
        if (in_.census && !in_.total) return nullptr;
        const auto& key = *in_.key;
        if (!std::binary_search(key.visible.begin(), key.visible.end(), planet)) return nullptr;
        const auto* producer = key.producer(planet);
        if (!producer || !producer->present) return nullptr;
        const auto& planets = in_.production->value().planets;
        const auto at = std::lower_bound(planets.begin(), planets.end(), planet,
            [](const auto& row, auto id) { return row.planet < id; });
        return at != planets.end() && at->planet == planet ? &*at : nullptr;
    }

    [[nodiscard]] std::size_t count() const {
        if (!counted_) {
            std::size_t total = 0;
            if (local_.player)
                for (const auto& planet : in_.production->value().planets)
                    if (admitted(planet.planet)) total += planet.offers.size();
            count_ = total; counted_ = true;
        }
        return count_;
    }

    [[nodiscard]] const ProductionReservations& reservations() const {
        const std::lock_guard lock(reservation_mutex_);
        if (!reservations_) reservations_ = production_reservations(in_.production->value(), in_.local);
        return *reservations_;
    }

    [[nodiscard]] std::shared_ptr<const std::vector<ObservedProductionOffer>> rows_of(const PlanetProduction& planet, bool keep) const {
        const auto& key = *in_.key;
        const auto* producer = key.producer(planet.planet);
        {
            const std::lock_guard lock(cache_->mutex);
            for (auto& entry : cache_->entries) {
                if (entry.planet != planet.planet) continue;
                const auto* before = entry.key->producer(planet.planet);
                // The rows are a pure function of the shared inputs and the producer's own segment (#6933).
                if (entry.key != in_.key && !(before && before->segment == producer->segment && entry.key->shared_equal(key))) break;
                entry.key = in_.key; // the next lookup of this publication's key is a pointer compare
                entry.used = ++cache_->clock;
                ++cache_->work.producers_reused;
                return entry.rows;
            }
        }
        const OfferEvaluation evaluation{in_.production->value(), *local_.player, *local_.account,
            in_.fleets ? std::span<const Fleet>(*in_.fleets) : std::span<const Fleet>{}, in_.basis.get(),
            std::span<const ProductionReductionSource>(key.reductions), in_.corruption && in_.corruption->has_value() ? &**in_.corruption : nullptr,
            in_.census && in_.total ? &*in_.total : nullptr, in_.next_id, in_.live_object_count, reservations(), in_.local};
        auto rows = std::make_shared<const std::vector<ObservedProductionOffer>>(
            evaluate_offer_rows(evaluation, planet, producer->owner, producer->unlocks));
        const std::lock_guard lock(cache_->mutex);
        ++cache_->work.producers_evaluated;
        cache_->work.rows_evaluated += rows->size();
        if (keep) {
            auto at = std::find_if(cache_->entries.begin(), cache_->entries.end(), [&](const auto& e) { return e.planet == planet.planet; });
            if (at == cache_->entries.end()) {
                if (cache_->entries.size() >= OfferRowCache::capacity)
                    at = std::min_element(cache_->entries.begin(), cache_->entries.end(), [](const auto& a, const auto& b) { return a.used < b.used; });
                else { cache_->entries.emplace_back(); at = cache_->entries.end() - 1; }
            }
            *at = {planet.planet, in_.key, rows, ++cache_->clock};
        }
        return rows;
    }

    OfferBookInputs in_;
    std::shared_ptr<OfferRowCache> cache_;
    OfferLocal local_;
    mutable std::mutex mutex_;
    mutable std::shared_ptr<const std::vector<ObservedProductionOffer>> all_;
    mutable bool counted_{};
    mutable std::size_t count_{};
    mutable std::mutex reservation_mutex_;
    mutable std::optional<ProductionReservations> reservations_;
};
} // namespace

std::shared_ptr<const ProductionOfferBook> make_offer_book(OfferBookInputs inputs, std::shared_ptr<OfferRowCache> cache) {
    {
        // The assembled column belongs to the newest key; a book of another key no longer shares it, so the cache stops pinning it.
        const std::lock_guard lock(cache->mutex);
        if (cache->all_key != inputs.key) { cache->all_key.reset(); cache->all_rows.reset(); }
    }
    return std::make_shared<const LiveOfferBook>(std::move(inputs), std::move(cache));
}
} // namespace eawr::sim::galactic
