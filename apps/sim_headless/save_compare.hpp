#pragma once

#include "eawr/checkpoint/checkpoint.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The two comparisons of --live-save-continue: a loaded save run beside the game that wrote it.
namespace sim_headless::cli {

// Both histories hold one hash per tick and end at `end`. The first tick among the last `ticks` that differs, or
// nullopt when all are equal. A history shorter than `ticks` differs at the first tick it lacks.
[[nodiscard]] inline std::optional<std::uint64_t> first_hash_difference(const std::vector<std::string>& original,
    const std::vector<std::string>& loaded, const std::uint64_t end, const std::uint64_t ticks) {
    for (auto back = ticks; back > 0; --back) {
        if (back > original.size() || back > loaded.size()
            || original[original.size() - back] != loaded[loaded.size() - back]) return end - back + 1;
    }
    return std::nullopt;
}

// The names of the sections that are not byte-identical between two checkpoints, including a section only one holds.
[[nodiscard]] inline std::vector<std::string> differing_sections(const eawr::checkpoint::Checkpoint& a,
    const eawr::checkpoint::Checkpoint& b) {
    std::vector<std::string> out;
    const auto name = [](const eawr::checkpoint::Section& section) {
        return std::string(eawr::checkpoint::section_name(section.id)) + '(' + std::to_string(section.id) + ')';
    };
    for (const auto& section : a.sections) {
        const auto other = std::find_if(b.sections.begin(), b.sections.end(),
            [&](const auto& row) { return row.id == section.id; });
        if (other == b.sections.end() || !(*other == section)) out.push_back(name(section));
    }
    for (const auto& section : b.sections) {
        if (std::none_of(a.sections.begin(), a.sections.end(), [&](const auto& row) { return row.id == section.id; }))
            out.push_back(name(section));
    }
    return out;
}

} // namespace sim_headless::cli
