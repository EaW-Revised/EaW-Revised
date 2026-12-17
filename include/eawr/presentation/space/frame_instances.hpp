#pragma once

#include "eawr/sim/snapshot.hpp"

#include <cstddef>
#include <set>
#include <span>
#include <vector>

namespace eawr::presentation::space {

// The camera can move after the live step. Read the current sky transforms
// here and append the already composed population (including fog models) once.
// Hidden map indices refer only to the environment, even when IDs overlap.
[[nodiscard]] inline std::vector<sim::RenderInstance> frame_instances(
    const std::span<const sim::RenderInstance> environment, const std::set<std::size_t>& hidden,
    const std::span<const sim::RenderInstance> population) {
    std::vector<sim::RenderInstance> shown;
    shown.reserve(environment.size() + population.size());
    std::size_t first = 0;
    for (const auto index : hidden) {
        if (index >= environment.size()) break;
        const auto run = environment.subspan(first, index - first);
        shown.insert(shown.end(), run.begin(), run.end());
        first = index + 1;
    }
    const auto tail = environment.subspan(first);
    shown.insert(shown.end(), tail.begin(), tail.end());
    shown.insert(shown.end(), population.begin(), population.end());
    return shown;
}

} // namespace eawr::presentation::space
