#include "galactic_ai_selection.hpp"

#include <iostream>
#include <string>

// WGA-508: the validity tests of a domain, classified and total force. Both ask only an attempted domain.
namespace gg = eawr::script::foc::ai::galactic_goals;
using eawr::script::foc::ai::real;
using eawr::script::foc::ai::Real;

namespace {
int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) { std::cerr << "FAILED: " << what << '\n'; ++failures; }
}
} // namespace

int main() {
    const Real third = real(1) / real(3);
    check(gg::total_force_unmet(real(100), real(100), third), "nothing matched: unmet");
    check(gg::total_force_unmet(real(100), real(40), third), "40 percent left is above a one third limit");
    check(!gg::total_force_unmet(real(100), real(30), third), "30 percent left is within a one third limit");
    check(!gg::total_force_unmet(real(100), real(-14607), third), "an over-met target (negative remainder) is met");
    check(!gg::total_force_unmet(Real{}, real(50), third), "a target with no force is never unmet");
    check(!gg::total_force_unmet(real(100), Real{}, Real{}), "exactly met with a zero limit is met");
    check(gg::total_force_unmet(real(100), real(1), Real{}), "anything left with a zero limit is unmet");
    check(gg::contrast_domain_unmet(true, true, real(100), real(40), third), "total refuses when classified test passes");
    check(!gg::contrast_domain_unmet(true, false, real(100), real(100), third), "unattempted domain is not refused by total");
    check(!gg::contrast_domain_unmet(false, false, real(100), Real{}, third), "nor by its classified deficit");
    check(!gg::contrast_domain_unmet(false, false, real(100), real(100), third), "nor by both together");
    check(gg::contrast_domain_unmet(false, true, real(100), Real{}, third), "classified deficit refuses an attempted domain");
    check(gg::contrast_domain_unmet(false, true, Real{}, Real{}, third), "also when the target has no total force");
    check(!gg::contrast_domain_unmet(true, true, real(100), real(30), third), "an attempted domain that meets both tests is met");
    check(!gg::total_force_unmet(real(100), real(50), real(1) / real(2)), "equality at threshold is met");
    if (failures) return 1;
    std::cout << "galactic total-force contrast contracts passed\n";
    return 0;
}
