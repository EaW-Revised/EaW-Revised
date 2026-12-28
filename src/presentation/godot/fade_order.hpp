#pragma once

#include "eawr/sim/commands.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace eawr::presentation::godot_backend::detail {

// The engine draws blended surfaces of one priority from far to near. The distance is the straight one from the camera to the
// instance's own place, minus an offset (Godot 4.7.2, perspective cameras; no scene of ours has a parallel one). With this offset the
// distance is minus the part's rank and nothing else, so only the rank decides. A whole step between two ranks is far above the
// rounding of the distance on the largest maps.
[[nodiscard]] constexpr float fade_sort_offset(const float depth, const std::size_t rank) noexcept {
    return depth + static_cast<float>(rank);
}

// How far a part is from the camera, measured as the engine does it. The distance along the view is smaller away from the middle
// of the picture, and differently so for parts that stand apart.
[[nodiscard]] inline float fade_part_depth(const std::array<float, 3>& eye, const std::array<float, 3>& place) noexcept {
    return std::hypot(place[0] - eye[0], place[1] - eye[1], place[2] - eye[2]);
}

// SAC-33: which fading object is drawn when. First the objects are ranked, the farther one first, then the solid parts inside each
// of them in the order in which the object is put together. Two objects never share a rank, however close they are.
class FadingObjects final {
public:
    // What the renderer knows of a part that is drawn now and neither solid nor gone: its distance from the camera, whether it is a
    // solid part, and the renderer's own handle of it.
    template<class Handle>
    struct Drawn final {
        float depth{};
        bool solid{};
        Handle handle{};
    };

    // The strength of an object, with all its parts in their order.
    void set(const std::span<const sim::EntityId> parts, const float alpha) {
        if (parts.empty()) return;
        if (alpha >= 1.0F) {
            for (const auto part : parts) forget(part);
            return;
        }
        auto found = objects_.find(parts.front());
        if (found == objects_.end() || !std::equal(found->second.parts.begin(), found->second.parts.end(), parts.begin(), parts.end())) {
            for (const auto part : parts) forget(part);
            while (objects_.contains(parts.front())) forget(objects_.at(parts.front()).parts.back());
            found = objects_.insert_or_assign(parts.front(), Object{{parts.begin(), parts.end()}, false}).first;
            for (const auto part : parts) owners_[part] = parts.front();
        }
        if (alpha > 0.0F) wake(found->first, found->second);
    }
    // A part came back into the picture, perhaps with the strength it had when it left.
    void returned(const sim::EntityId part) {
        const auto owner = owners_.find(part);
        if (owner == owners_.end()) return;
        if (const auto found = objects_.find(owner->second); found != objects_.end()) wake(found->first, found->second);
    }
    void forget(const sim::EntityId part) {
        const auto owner = owners_.find(part);
        if (owner == owners_.end()) return;
        const auto found = objects_.find(owner->second);
        owners_.erase(owner);
        if (found == objects_.end()) return;
        std::erase(found->second.parts, part);
        if (!found->second.parts.empty()) return;
        std::erase(awake_, found->first);
        objects_.erase(found);
    }
    // Only these cost something before a picture.
    [[nodiscard]] bool idle() const noexcept { return awake_.empty(); }

    // `look` gives an optional Drawn for a part, `place` takes the handle and the offset of a solid part, or no offset for another.
    // An object of which nothing is drawn falls asleep until set() or returned() wakes it.
    template<class Handle, class Look, class Place>
    void order(const Look& look, const Place& place) {
        struct Ranked final { float depth{}; sim::EntityId id{}; std::vector<Drawn<Handle>> parts; };
        std::vector<Ranked> ranked;
        ranked.reserve(awake_.size());
        std::erase_if(awake_, [&](const sim::EntityId id) {
            auto& object = objects_.at(id);
            Ranked next{0.0F, id, {}};
            for (const auto part : object.parts) if (const std::optional<Drawn<Handle>> drawn = look(part)) next.parts.push_back(*drawn);
            object.awake = !next.parts.empty();
            if (!object.awake) return true;
            next.depth = next.parts.front().depth;
            ranked.push_back(std::move(next));
            return false;
        });
        std::sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
            return a.depth != b.depth ? a.depth > b.depth : a.id < b.id;
        });
        std::size_t rank = 0;
        for (const auto& object : ranked) for (const auto& part : object.parts)
            place(part.handle, part.solid ? std::optional(fade_sort_offset(part.depth, rank++)) : std::nullopt);
    }

private:
    struct Object final {
        std::vector<sim::EntityId> parts;
        bool awake{};
    };
    void wake(const sim::EntityId id, Object& object) {
        if (object.awake) return;
        object.awake = true;
        awake_.push_back(id);
    }
    std::unordered_map<sim::EntityId, Object> objects_;       // by the first part
    std::unordered_map<sim::EntityId, sim::EntityId> owners_; // of every part: the first part of its object
    std::vector<sim::EntityId> awake_;
};

} // namespace eawr::presentation::godot_backend::detail
