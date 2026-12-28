#include <algorithm>
#include <cstddef>
#include <exception>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
// #10363: an offer whose build time is negative is refused, and its type is named once per session. What was already named is not
// saved, so the naming may not reach the saved and hashed AI state: a loaded campaign hashes like the one that kept running.
#include "ai_resume_hash.hpp"

namespace {
using namespace galactic_ai_resume;

// The most offered type gets a negative time on every planet, as stacked reductions would give it.
void negative_time(cp::CampaignSetupServices& services) {
    services.income = [inner = services.income](const auto& input, const auto& galaxy) {
        auto made = inner(input, galaxy);
        if (!made) return made;
        std::map<gc::TypeId, std::size_t> offered;
        for (const auto& row : made.value().offers) ++offered[row.type];
        const auto most = std::max_element(offered.begin(), offered.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
        if (most == offered.end()) return made;
        for (auto& row : made.value().offers.mutable_rows())
            if (row.type == most->first) row.seconds = must(eawr::sim::math::Fixed::from_integer(-3));
        return made;
    };
}

int run_all() {
    std::cout << "CTEST_FULL_OUTPUT\n";
    on_both_schedules([](const std::string_view label, const ga::AsyncSchedule& schedule) {
        Change change; change.services = negative_time;
        auto out = run(schedule, change);
        const std::string code = "EAWR-GCAI-OFFER-0001";
        std::cout << "GCAI-REFUSED-OFFER schedule=" << label << " refused=" << out.kept[code] << " refused_after_load=" << out.loaded[code]
            << " differing_ticks=" << out.differing << " first=" << out.first << std::endl;
        galactic_test::expect(out.kept[code] == 1 && out.loaded[code] == 1, "the refused type is named in the campaign and again after the load");
        galactic_test::expect(out.differing == 0, "a loaded campaign with a refused offer hashes like the one that kept running");
    });
    return galactic_test::failures == 0 ? 0 : 1;
}
}
int case_galactic_ai_refused_offer_resume_tests() { try { return run_all(); } catch (const std::exception& error) { std::cerr << error.what() << std::endl; return 1; } }
