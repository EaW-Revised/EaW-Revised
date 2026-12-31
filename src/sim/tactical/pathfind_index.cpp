#include "pathfind_internal.hpp"

namespace eawr::sim::tactical::pathfind_detail {

constexpr std::size_t grid_leaves = 8; // fewer leaves: a plain scan

[[nodiscard]] std::int64_t cell_of(const Grid& grid, const Fixed value) noexcept { return value.raw() >> grid.shift; }

[[nodiscard]] std::uint64_t cell_key(const std::int64_t x, const std::int64_t y) noexcept {
    return (static_cast<std::uint64_t>(x) << 32U) ^ (static_cast<std::uint64_t>(y) & 0xffffffffU);
}

[[nodiscard]] std::size_t hash_cell_key(const std::uint64_t key, const std::size_t mask) noexcept {
    std::uint64_t h = key * 0x9e3779b97f4a7c15ULL;
    h ^= h >> 30U;
    h *= 0xbf58476d1ce4e5b9ULL;
    return static_cast<std::size_t>(h ^ (h >> 27U)) & mask;
}

[[nodiscard]] const CellBucket* find_bucket(const BoxIndex& index, const std::uint64_t key) noexcept {
    for (std::size_t slot = hash_cell_key(key, index.bucket_mask);; slot = (slot + 1U) & index.bucket_mask) {
        const CellBucket& b = index.buckets[slot];
        if (!b.used) return nullptr;
        if (b.key == key) return &b;
    }
}

// Avoid overflowing the area calculation for opposite ends of the Q24 domain.
[[nodiscard]] bool too_wide(const Grid& grid, const std::int64_t width, const std::int64_t height) noexcept {
    return width <= 0 || height <= 0 || width > grid.span || height > grid.span || width * height > grid.span;
}

// AV-03/04, FM-05: many short-lived windows contain compact fleets. Count their cell
// references and scatter backwards so the same ascending leaf order needs no pair sort.
// The sentinel is the end of the final slice. The storage cap depends on leaf count,
// never map coordinates; sparse windows fall back to the hashed directory.
[[nodiscard]] bool build_compact(BoxIndex& index) {
    auto min_x = cell_of(index.grid, index.boxes.front().low_x);
    auto max_x = cell_of(index.grid, index.boxes.front().high_x);
    auto min_y = cell_of(index.grid, index.boxes.front().low_y);
    auto max_y = cell_of(index.grid, index.boxes.front().high_y);
    for (const auto& box : index.boxes) {
        min_x = std::min(min_x, cell_of(index.grid, box.low_x));
        max_x = std::max(max_x, cell_of(index.grid, box.high_x));
        min_y = std::min(min_y, cell_of(index.grid, box.low_y));
        max_y = std::max(max_y, cell_of(index.grid, box.high_y));
    }
    const auto width = max_x - min_x + 1;
    const auto height = max_y - min_y + 1;
    const auto budget = 256 + 16 * static_cast<std::int64_t>(index.boxes.size());
    if (width <= 0 || height <= 0 || width > budget / height) return false;
    index.origin_x = min_x;
    index.origin_y = min_y;
    index.width = width;
    index.height = height;
    index.offsets.assign(static_cast<std::size_t>(width * height) + 1, 0);
    const auto visit = [&](const Box& box, auto&& add) {
        const auto x0 = cell_of(index.grid, box.low_x), x1 = cell_of(index.grid, box.high_x);
        const auto y0 = cell_of(index.grid, box.low_y), y1 = cell_of(index.grid, box.high_y);
        if (too_wide(index.grid, x1 - x0 + 1, y1 - y0 + 1)) return false;
        for (auto x = x0; x <= x1; ++x) {
            auto cell = static_cast<std::size_t>((x - min_x) * height + (y0 - min_y));
            for (auto y = y0; y <= y1; ++y) add(index.offsets[cell++]);
        }
        return true;
    };
    for (std::uint32_t i = 0; i < index.boxes.size(); ++i) {
        if (!visit(index.boxes[i], [](auto& count) { ++count; })) index.wide.push_back(i);
    }
    std::uint32_t total = 0;
    for (auto& count : index.offsets) {
        total += count;
        count = total;
    }
    index.leaves.resize(total);
    for (auto i = index.boxes.size(); i-- > 0;) {
        visit(index.boxes[i], [&](auto& end) { index.leaves[--end] = static_cast<std::uint32_t>(i); });
    }
    return true;
}

void build_index(Calc& calc, const std::vector<TrackedLeaf>& leaves, BoxIndex& index) {
    index.boxes.clear();
    index.offsets.clear();
    index.buckets.clear();
    index.bucket_mask = 0;
    index.leaves.clear();
    index.wide.clear();
    index.boxes.reserve(leaves.size());
    index.largest_room = {};
    for (const auto& leaf : leaves) {
        index.boxes.push_back(box_of(calc, leaf));
        index.largest_room = std::max(index.largest_room, leaf.parking_room);
    }
    if (leaves.size() < grid_leaves || !calc.ok() || build_compact(index)) return;
    std::vector<std::pair<std::uint64_t, std::uint32_t>> pairs;
    pairs.reserve(leaves.size() * 2U);
    for (std::uint32_t leaf = 0; leaf < index.boxes.size(); ++leaf) {
        const Box& box = index.boxes[leaf];
        const std::int64_t low_x = cell_of(index.grid, box.low_x);
        const std::int64_t high_x = cell_of(index.grid, box.high_x);
        const std::int64_t low_y = cell_of(index.grid, box.low_y);
        const std::int64_t high_y = cell_of(index.grid, box.high_y);
        if (too_wide(index.grid, high_x - low_x + 1, high_y - low_y + 1)) {
            index.wide.push_back(leaf);
            continue;
        }
        for (std::int64_t x = low_x; x <= high_x; ++x) {
            for (std::int64_t y = low_y; y <= high_y; ++y) pairs.emplace_back(cell_key(x, y), leaf);
        }
    }
    if (pairs.empty()) return;
    std::sort(pairs.begin(), pairs.end());
    std::size_t unique_cells = 1;
    for (std::size_t i = 1; i < pairs.size(); ++i) {
        if (pairs[i].first != pairs[i - 1].first) ++unique_cells;
    }
    std::size_t cap = 16;
    while (cap < unique_cells * 2U) cap *= 2U;
    index.buckets.assign(cap, {});
    index.bucket_mask = cap - 1U;
    index.leaves.resize(pairs.size());
    for (std::size_t i = 0; i < pairs.size();) {
        const std::uint64_t key = pairs[i].first;
        const auto begin = static_cast<std::uint32_t>(i);
        while (i < pairs.size() && pairs[i].first == key) {
            index.leaves[i] = pairs[i].second;
            ++i;
        }
        const auto count = static_cast<std::uint32_t>(i - begin);
        for (std::size_t slot = hash_cell_key(key, index.bucket_mask);; slot = (slot + 1U) & index.bucket_mask) {
            if (!index.buckets[slot].used) {
                index.buckets[slot] = {key, begin, count, true};
                break;
            }
        }
    }
}

// The prefilter rectangles and grids of the windows and static objects one call queries, each
// built on first use (#520): a search queries the same few windows thousands of times. The
// views outlive the call and do not change during it.
[[nodiscard]] const BoxIndex& Boxes::window(Calc& calc, const TrackingLayerView& layer, const std::size_t index) {
        if (layer_ != &layer) {
            layer_ = &layer;
            windows_.assign(layer.windows.size(), {});
            built_.assign(layer.windows.size(), 0);
        }
        if (built_[index] == 0) {
            windows_[index].grid = pair_budget != nullptr ? charged_grid : fine_grid;
            build_index(calc, layer.windows[index], windows_[index]);
            built_[index] = 1;
        }
        return windows_[index];
    }

[[nodiscard]] const BoxIndex& Boxes::statics(Calc& calc, const std::vector<TrackedLeaf>& leaves) {
        if (statics_of_ != &leaves) {
            statics_of_ = &leaves;
            statics_.grid = pair_budget != nullptr ? charged_grid : fine_grid;
            build_index(calc, leaves, statics_);
        }
        return statics_;
    }

[[nodiscard]] std::span<const std::uint32_t> Boxes::candidates(const BoxIndex& index, const Fixed low_x,
    const Fixed high_x, const Fixed low_y, const Fixed high_y) {
    candidates_.clear();
    auto first_x = cell_of(index.grid, low_x), last_x = cell_of(index.grid, high_x);
    auto first_y = cell_of(index.grid, low_y), last_y = cell_of(index.grid, high_y);
    const bool compact = !index.offsets.empty();
    if ((!compact && index.buckets.empty()) || too_wide(index.grid, last_x - first_x + 1, last_y - first_y + 1)) {
        for (std::uint32_t leaf = 0; leaf < index.boxes.size(); ++leaf) candidates_.push_back(leaf);
        return candidates_;
    }
    if (compact) {
        first_x = std::max(first_x, index.origin_x);
        last_x = std::min(last_x, index.origin_x + index.width - 1);
        first_y = std::max(first_y, index.origin_y);
        last_y = std::min(last_y, index.origin_y + index.height - 1);
        if (first_x > last_x || first_y > last_y) return index.wide;
    }
    const std::span<const std::uint32_t> leaves(index.leaves);
    const auto slice = [&](const std::int64_t x, const std::int64_t y) -> std::span<const std::uint32_t> {
        if (compact) {
            const auto cell = static_cast<std::size_t>((x - index.origin_x) * index.height + (y - index.origin_y));
            const auto begin = index.offsets[cell];
            return leaves.subspan(begin, index.offsets[cell + 1] - begin);
        }
        const auto* b = find_bucket(index, cell_key(x, y));
        return b != nullptr ? leaves.subspan(b->begin, b->count) : std::span<const std::uint32_t>{};
    };
    if (first_x == last_x && first_y == last_y && index.wide.empty()) return slice(first_x, first_y);
    if (seen_stamp_.size() < index.boxes.size()) seen_stamp_.resize(index.boxes.size(), 0);
    if (++stamp_ == 0) {
        std::fill(seen_stamp_.begin(), seen_stamp_.end(), 0);
        stamp_ = 1;
    }
    // Wide leaves have no cell entries and cannot duplicate an indexed leaf.
    candidates_.insert(candidates_.end(), index.wide.begin(), index.wide.end());
    for (auto x = first_x; x <= last_x; ++x) {
        for (auto y = first_y; y <= last_y; ++y) {
            for (const auto leaf : slice(x, y)) {
                if (seen_stamp_[leaf] != stamp_) {
                    seen_stamp_[leaf] = stamp_;
                    candidates_.push_back(leaf);
                }
            }
        }
    }
    return candidates_;
}

} // namespace eawr::sim::tactical::pathfind_detail
