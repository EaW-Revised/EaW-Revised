#include "eawr/sim/galactic/story_order.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <utility>
#include <vector>

namespace eawr::sim::galactic::story {
namespace {
struct Entry { std::uint32_t key; std::size_t source; };
using Run = std::vector<Entry>;

std::size_t bucket(std::uint32_t key, std::size_t count) {
    const std::int64_t x = (key ^ 0xDEADBEEFU) & 0x7FFFFFFFU;
    auto value = 16807 * (x % 127773) - 2836 * (x / 127773);
    if (value < 0) value += 0x7FFFFFFF;
    return static_cast<std::size_t>(value) & (count - 1);
}

void add_to_runs(std::vector<Run>& runs, Entry entry, std::size_t count) {
    const auto id = bucket(entry.key, count);
    auto run = std::find_if(runs.begin(), runs.end(), [=](const Run& r) { return bucket(r.front().key, count) == id; });
    if (run == runs.end()) {
        runs.push_back(Run{entry});
        return;
    }
    const auto at = std::lower_bound(run->begin(), run->end(), entry.key,
        [](const Entry& e, std::uint32_t key) { return e.key < key; });
    run->insert(at, entry);
}
} // namespace

std::uint32_t name_key(std::string_view text) noexcept {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const unsigned char c : text) {
        crc ^= c;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1U) ^ ((crc & 1U) != 0U ? 0xEDB88320U : 0U);
    }
    return ~crc;
}

std::vector<std::size_t> table_walk_order(std::span<const std::uint32_t> keys) {
    std::vector<Run> runs;
    std::unordered_set<std::uint32_t> seen;
    std::size_t count = 8;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (!seen.insert(keys[i]).second) continue;
        if (seen.size() > count) {
            count *= count < 512 ? 8 : 2;
            std::vector<Run> regrouped;
            for (const auto& run : runs)
                for (const auto& entry : run) add_to_runs(regrouped, entry, count);
            runs = std::move(regrouped);
        }
        add_to_runs(runs, Entry{keys[i], i}, count);
    }
    std::vector<std::size_t> result;
    result.reserve(seen.size());
    for (const auto& run : runs)
        for (const auto& entry : run) result.push_back(entry.source);
    return result;
}
} // namespace eawr::sim::galactic::story
