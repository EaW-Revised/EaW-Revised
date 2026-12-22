#include "save_compare.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(const bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

} // namespace

int main() {
    using sim_headless::cli::differing_sections;
    using sim_headless::cli::first_hash_difference;

    // The original holds its whole history, the loaded game only what it ran; both end at tick 13.
    const std::vector<std::string> original{"a", "b", "c", "d", "e"};
    check(!first_hash_difference(original, {"c", "d", "e"}, 13, 3), "equal tails do not differ");
    check(first_hash_difference(original, {"c", "x", "e"}, 13, 3) == std::uint64_t{12}, "the differing tick is named");
    check(first_hash_difference(original, {"x", "d", "y"}, 13, 3) == std::uint64_t{11}, "the first differing tick wins");
    check(first_hash_difference(original, {"d", "e"}, 13, 3) == std::uint64_t{11}, "a short history is a difference");

    eawr::checkpoint::Checkpoint a;
    a.sections = {{1, 1, true, {1, 2}}, {9, 1, true, {3}}};
    auto b = a;
    check(differing_sections(a, b).empty(), "equal checkpoints");
    b.sections[1].bytes = {4};
    check(differing_sections(a, b).size() == 1, "changed bytes are one difference");
    b = a;
    b.sections.pop_back();
    check(differing_sections(a, b).size() == 1, "a section missing from the second");
    check(differing_sections(b, a).size() == 1, "a section missing from the first");

    return failures == 0 ? 0 : 1;
}
