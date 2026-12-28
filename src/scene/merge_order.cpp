#include "eawr/scene/merge_order.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace eawr::scene {
namespace {

// BML-05, all from the original.
constexpr float widest = 325.0F;               // of a group, along x and along y
constexpr std::size_t many = 300;              // from so many objects on the quicker way is taken
constexpr std::size_t most_corners = 65'534;   // of one merged object
constexpr std::size_t most_triangles = 21'844;

struct Group final {
    std::vector<std::uint32_t> members;
    std::array<float, 2> low{}, high{};
};

// The mean distance between the objects of two groups; none when they may not be joined.
[[nodiscard]] std::optional<float> distance(const Group& left, const Group& right, const std::span<const std::array<float, 2>> places) {
    for (std::size_t axis = 0; axis < 2; ++axis)
        if (std::max(left.high[axis], right.high[axis]) - std::min(left.low[axis], right.low[axis]) > widest) return std::nullopt;
    float sum = 0.0F;
    for (const auto a : left.members) for (const auto b : right.members) {
        const float x = places[b][0] - places[a][0], y = places[b][1] - places[a][1];
        const float apart = std::sqrt(x * x + y * y);
        if (apart > widest) return std::nullopt;
        sum += apart;
    }
    const float mean = sum / static_cast<float>(left.members.size() * right.members.size());
    return mean < widest ? std::optional(mean) : std::nullopt;
}

void join(Group& into, const Group& from) {
    into.members.insert(into.members.end(), from.members.begin(), from.members.end());
    for (std::size_t axis = 0; axis < 2; ++axis) {
        into.low[axis] = std::min(into.low[axis], from.low[axis]);
        into.high[axis] = std::max(into.high[axis], from.high[axis]);
    }
}

// The nearest pair of all, again and again. The first of several equal pairs wins.
void join_best(std::vector<Group>& groups, const std::span<const std::array<float, 2>> places) {
    constexpr float never = std::numeric_limits<float>::infinity();
    const std::size_t count = groups.size();
    std::vector<float> apart(count * count, never); // [earlier * count + later]
    const auto measure = [&](const std::size_t left, const std::size_t right) {
        apart[left * count + right] = distance(groups[left], groups[right], places).value_or(never);
    };
    for (std::size_t left = 0; left < count; ++left)
        for (std::size_t right = left + 1U; right < count; ++right) measure(left, right);
    std::vector<std::size_t> left_over(count);
    for (std::size_t i = 0; i < count; ++i) left_over[i] = i;
    for (;;) {
        float nearest = never;
        std::pair<std::size_t, std::size_t> best{};
        for (std::size_t i = 0; i < left_over.size(); ++i) for (std::size_t j = i + 1U; j < left_over.size(); ++j)
            if (const float value = apart[left_over[i] * count + left_over[j]]; value < nearest) {
                nearest = value;
                best = {i, j};
            }
        if (nearest == never) break;
        const std::size_t kept = left_over[best.first];
        join(groups[kept], groups[left_over[best.second]]);
        left_over.erase(left_over.begin() + static_cast<std::ptrdiff_t>(best.second));
        for (const std::size_t other : left_over) if (other != kept) measure(std::min(kept, other), std::max(kept, other));
    }
    std::vector<Group> result;
    for (const std::size_t index : left_over) result.push_back(std::move(groups[index]));
    groups = std::move(result);
}

// Each group in turn takes the nearest one after it, until a round changes nothing.
void join_quick(std::vector<Group>& groups, const std::span<const std::array<float, 2>> places) {
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t left = 0; left < groups.size(); ++left) {
            float nearest = std::numeric_limits<float>::infinity();
            std::size_t best = 0;
            for (std::size_t right = left + 1U; right < groups.size(); ++right)
                if (const auto value = distance(groups[left], groups[right], places); value && *value < nearest) {
                    nearest = *value;
                    best = right;
                }
            if (best == 0) continue;
            join(groups[left], groups[best]);
            groups.erase(groups.begin() + static_cast<std::ptrdiff_t>(best));
            changed = true;
        }
    }
}

} // namespace

std::vector<std::vector<std::uint32_t>> merge_groups(const std::span<const std::array<float, 2>> places) {
    std::vector<Group> groups;
    groups.reserve(places.size());
    for (std::uint32_t index = 0; index < places.size(); ++index) groups.push_back({{index}, places[index], places[index]});
    if (places.size() < many) join_best(groups, places);
    else join_quick(groups, places);
    std::vector<std::vector<std::uint32_t>> result;
    result.reserve(groups.size());
    for (Group& group : groups) result.push_back(std::move(group.members));
    return result;
}

std::vector<SortPlace> merged_sort_places(const std::span<const std::vector<std::uint32_t>> groups,
    const std::span<const MergedPart> parts, const std::size_t corners, const std::size_t triangles) {
    // Every member brings the same mesh, so every merged object is full after the same number of members.
    const std::size_t room = std::max<std::size_t>(1U, std::min(most_corners / std::max<std::size_t>(1U, corners),
        most_triangles / std::max<std::size_t>(1U, triangles)));
    std::vector<SortPlace> result(parts.size());
    for (const auto& group : groups) for (std::size_t first = 0; first < group.size(); first += room) {
        const std::size_t end = std::min(group.size(), first + room);
        MergedPart box = parts[group[first]];
        for (std::size_t member = first; member < end; ++member) for (std::size_t axis = 0; axis < 3; ++axis) {
            box.low[axis] = std::min(box.low[axis], parts[group[member]].low[axis]);
            box.high[axis] = std::max(box.high[axis], parts[group[member]].high[axis]);
        }
        for (std::size_t member = first; member < end; ++member) {
            auto& place = result[group[member]];
            for (std::size_t axis = 0; axis < 3; ++axis) place.middle[axis] = (box.low[axis] + box.high[axis]) * 0.5F;
            place.number = static_cast<std::uint32_t>(member - first);
        }
    }
    return result;
}

} // namespace eawr::scene
