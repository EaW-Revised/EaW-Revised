#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace eawr::presentation::godot_backend::detail {

// A submission normally looks up the same pieces every frame, even when
// additions and removals force a new pass order. Keep a bounded set of node
// pointers for one renderer's instance or resource map. Insertions and rehash
// preserve node addresses. Every removal must go through erase() below.
template <typename Instances, std::size_t Slots = 32768>
class InstanceLookup final {
    static_assert(Slots != 0);
    using Node = typename Instances::value_type;
    using Iterator = typename Instances::iterator;

public:
    InstanceLookup() = default;
    InstanceLookup(const InstanceLookup&) = delete;
    InstanceLookup& operator=(const InstanceLookup&) = delete;

    [[nodiscard]] Node* find(Instances& instances, const std::uint64_t entity) {
        auto& cached = slots_[slot(entity)];
        if (cached && cached->first == entity) return cached;
        const auto current = instances.find(entity);
        if (current == instances.end()) return nullptr;
        cached = std::addressof(*current);
        return cached;
    }

    [[nodiscard]] Node* remember(const Iterator current) noexcept {
        auto* const node = std::addressof(*current);
        slots_[slot(node->first)] = node;
        return node;
    }

    [[nodiscard]] Iterator erase(Instances& instances, const Iterator current) {
        auto& cached = slots_[slot(current->first)];
        if (cached == std::addressof(*current)) cached = nullptr;
        return instances.erase(current);
    }

private:
    // Preserve locality for consecutive pieces while mixing the high ranges
    // of pooled IDs and the pool ordinal at bit 20. A collision only costs a
    // map lookup. Neither allocation size nor correctness depends on ID range.
    [[nodiscard]] static constexpr std::size_t slot(const std::uint64_t entity) noexcept {
        return static_cast<std::size_t>((entity ^ (entity >> 10U) ^ (entity >> 49U)) % Slots);
    }

    std::array<Node*, Slots> slots_{};
};

// The shared-idle preflight and bind visit the same entities in order. Keep
// only *absent* IDs for this batch. An insertion changes the map size; every
// removal clears the list even if a later insertion restores that size. No
// iterator or instance pointer survives the preflight. A full list or a
// different bind order only causes an extra lookup.
template<std::size_t Capacity>
class IdleInstanceMisses final {
public:
    void clear() noexcept { cursor_ = count_ = 0; }

    void record(const std::uint64_t entity, const std::size_t instances) noexcept {
        if (count_ == 0) observed_size_ = instances;
        if (count_ < Capacity && instances == observed_size_) ids_[count_++] = entity;
    }

    [[nodiscard]] bool consume(const std::uint64_t entity, const std::size_t instances) noexcept {
        if (cursor_ == count_ || instances != observed_size_ || ids_[cursor_] != entity) return false;
        ++cursor_;
        return true;
    }

private:
    std::array<std::uint64_t, Capacity> ids_{};
    std::size_t cursor_{}, count_{}, observed_size_{};
};

} // namespace eawr::presentation::godot_backend::detail
