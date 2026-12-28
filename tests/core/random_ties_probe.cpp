// Prints how std::sort, std::partial_sort and std::nth_element order equal elements in this process (#4333).
#include <algorithm>
#include <cstdio>
#include <utility>
#include <vector>

int main() {
    const auto less = [](const std::pair<int, int>& a, const std::pair<int, int>& b) { return a.first < b.first; };
    std::vector<std::pair<int, int>> rows;
    for (int id = 0; id < 12; ++id) rows.emplace_back(0, id);
    auto sorted = rows, partial = rows, nth = rows;
    std::sort(sorted.begin(), sorted.end(), less);
    std::partial_sort(partial.begin(), partial.begin() + 6, partial.end(), less);
    std::nth_element(nth.begin(), nth.begin() + 6, nth.end(), less);
    for (const auto* order : {&sorted, &partial, &nth}) {
        for (const auto& [key, id] : *order) std::printf("%d ", id);
        std::printf("\n");
    }
}
