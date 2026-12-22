#pragma once

// What a presented frame may keep from the frames before it. Each class here answers exactly as the walk it
// replaces; tests/presentation/space/live_units_tests.cpp compares the two.

#include "eawr/sim/tactical/snapshot.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace eawr::presentation::live {

// Lookups over the launch slot list, which only grows and whose slots never change their type, station owner or
// ship. No two slots draw one ship.
class LaunchSlotIndex final {
public:
    // Adds the slots appended since the last call.
    template<class Slot>
    void sync(const std::vector<Slot>& slots) {
        for (; indexed_ < slots.size(); ++indexed_) {
            const Slot& slot = slots[indexed_];
            of_kind_[{slot.type, slot.station_owner}].push_back(static_cast<std::uint32_t>(indexed_));
            if (slot.ship >= of_ship_.size()) of_ship_.resize(slot.ship + 1, 0U);
            of_ship_[slot.ship] = static_cast<std::uint32_t>(indexed_) + 1U;
        }
    }
    // The slots of one type and owner, in list order.
    [[nodiscard]] std::span<const std::uint32_t> of_kind(const sim::tactical::TypeId type,
                                                         const sim::tactical::PlayerId owner) const {
        const auto found = of_kind_.find({type, owner});
        return found == of_kind_.end() ? std::span<const std::uint32_t>{} : std::span<const std::uint32_t>(found->second);
    }
    [[nodiscard]] std::optional<std::size_t> of_ship(const std::size_t ship) const {
        if (ship >= of_ship_.size() || of_ship_[ship] == 0U) return std::nullopt;
        return of_ship_[ship] - 1U;
    }

private:
    std::map<std::pair<sim::tactical::TypeId, sim::tactical::PlayerId>, std::vector<std::uint32_t>> of_kind_;
    std::vector<std::uint32_t> of_ship_;  // slot index + 1; 0: no slot draws this ship
    std::size_t indexed_{};
};

// Releases the bindings of units that are not in the newest snapshot (and no death clone holds). A snapshot is
// walked once; the frames after it only look at what was bound since and at what a clone still held.
class SlotRelease final {
public:
    void bound(const sim::EntityId entity) { pending_.push_back(entity); }

    // `bindings` maps entity to ship, ascending. `release` returns what the binding held; it must not touch
    // `bindings`, and its effects must not depend on the order of the calls.
    template<class Snapshot, class Bindings, class Cloned, class Release>
    void release(const std::shared_ptr<const Snapshot>& latest, Bindings& bindings, const Cloned& cloned,
                 const Release& release_one) {
        const auto instances = latest->instances();
        if (walked_ != latest) {
            walked_ = latest;
            pending_.clear();
            auto standing = instances.begin();
            for (auto binding = bindings.begin(); binding != bindings.end();) {
                while (standing != instances.end() && standing->entity_id < binding->first) ++standing;
                if (standing != instances.end() && standing->entity_id == binding->first) {
                    ++binding;
                } else if (cloned(binding->first)) {
                    pending_.push_back(binding->first);
                    ++binding;
                } else {
                    release_one(binding->first, binding->second);
                    binding = bindings.erase(binding);
                }
            }
            return;
        }
        std::erase_if(pending_, [&](const sim::EntityId entity) {
            const auto found = std::lower_bound(instances.begin(), instances.end(), entity,
                [](const auto& instance, const sim::EntityId id) { return instance.entity_id < id; });
            if (found != instances.end() && found->entity_id == entity) return true;
            if (cloned(entity)) return false;
            if (const auto binding = bindings.find(entity); binding != bindings.end()) {
                release_one(binding->first, binding->second);
                bindings.erase(binding);
            }
            return true;
        });
    }

private:
    std::shared_ptr<const void> walked_;  // pinned, so the address cannot come back as another snapshot
    std::vector<sim::EntityId> pending_;
};

// One value per standing unit while one snapshot is the newest, for walks in ascending entity order.
template<class Value>
class TickMemo final {
public:
    // Starts a walk. The values stay only for the same snapshot and viewer.
    void begin(const std::shared_ptr<const void>& snapshot, const sim::tactical::PlayerId viewer) {
        if (snapshot != snapshot_ || viewer != viewer_) {
            rows_.clear();
            snapshot_ = snapshot;
            viewer_ = viewer;
        }
        cursor_ = 0;
    }
    // Entities ascend within a walk. The pointer holds until the next keep().
    [[nodiscard]] const Value* find(const sim::EntityId entity) {
        while (cursor_ < rows_.size() && rows_[cursor_].first < entity) ++cursor_;
        return cursor_ < rows_.size() && rows_[cursor_].first == entity ? &rows_[cursor_].second : nullptr;
    }
    // Kept only past the last kept entity, so the rows stay in order: a unit a later walk finds for the first
    // time before that is looked up again each time.
    void keep(const sim::EntityId entity, const Value& value) {
        if (rows_.empty() || rows_.back().first < entity) rows_.emplace_back(entity, value);
    }

private:
    std::shared_ptr<const void> snapshot_;
    sim::tactical::PlayerId viewer_{};
    std::vector<std::pair<sim::EntityId, Value>> rows_;
    std::size_t cursor_{};
};

} // namespace eawr::presentation::live
