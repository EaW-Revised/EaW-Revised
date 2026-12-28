#include <algorithm>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
// #11374: what the AI says once per session (a fiscal cycle its ledger refused) or again on every rebuild of what is not saved (the
// path-coefficient notes) goes to the degradation ledger only: a loaded campaign hashes like the one that kept running. And the
// ledger hears the AI's runtime lines with the lane thread on, as in a player's campaign.
#include "ai_resume_hash.hpp"

namespace {
using namespace galactic_ai_resume;
using eawr::data::galactic::GalacticData;
using eawr::sim::math::Fixed;

auto& planet(GalacticData& data, const std::string_view name) {
    const auto at = std::find_if(data.planets.begin(), data.planets.end(), [&](const auto& row) { return row.name == name; });
    if (at == data.planets.end()) throw std::runtime_error("the stock campaign has no planet " + std::string(name));
    return *at;
}
void constant(GalacticData& data, const std::string_view tag, std::string text, const Fixed number) {
    const auto at = std::find_if(data.constants.begin(), data.constants.end(), [&](const auto& row) { return row.tag == tag; });
    if (at == data.constants.end()) throw std::runtime_error("the stock data has no constant " + std::string(tag));
    at->text = std::move(text); at->number = number;
}

// Two planets of the AI's Rebels at one position, one of them with a trade route that shortens the way: the way of the other one leads
// through a step of no length, which the coefficients skip with a note. The coefficients exist only where an AI equation reads them;
// no stock equation does, a mod's may.
void coincident_planets(GalacticData& data) {
    planet(data, "Atzerri").galactic_position = planet(data, "Bespin").galactic_position;
    constant(data, "TradeRouteMovementFactor", "2.0", must(Fixed::from_integer(2)));
}
// One planet of the AI's Rebels earns more per second than a ledger can hold, every 7 ticks: the ledger refuses each cycle. The cycle
// of tick 71 is still queued for the AI at the save of tick 75; the loaded AI hears it inside its window of tick 76, before the next
// cycle (tick 78) is refused outside one.
// Mining sources go: the setup refuses such an income together with them.
void refused_income(GalacticData& data) {
    planet(data, "Atzerri").planet_credit_value = must(Fixed::from_integer(140'000'000'000));
    planet(data, "Atzerri").force_strength = Fixed{}; // no alignment bonus or penalty on top
    constant(data, "Fiscal_Cycle_Time_In_Secs", "0.2333333", must(Fixed::from_ratio(7, 30)));
}
void without_mining(cp::CampaignSetupServices& services) {
    services.income = [inner = services.income](const auto& input, const auto& galaxy) {
        auto made = inner(input, galaxy);
        if (made) for (auto& type : made.value().types.mutable_rows()) { type.mining.reset(); type.mining_ability = 0; type.more_mining.clear(); }
        return made;
    };
}

void compare(const std::string_view what, const std::string_view label, const ga::AsyncSchedule& schedule, Change change, const std::string& code) {
    // A runtime line that became visible while the campaign runs, as a refused bill's does.
    const std::string visible = "EAWR-GCAI-ASYNC-0006";
    change.before_tick = [&](const cp::GalacticAiRuntimeSetup& setup, const std::uint64_t tick) {
        if (tick == 40) setup.load_diagnostics.push_back(visible + ": test line");
    };
    const auto name = std::string(what) + " (" + std::string(label) + "): ";
    Outcome out;
    try { out = run(schedule, change); } // the other cases still report
    catch (const std::exception& error) { galactic_test::expect(false, name + error.what()); return; }
    std::cout << "GCAI-SESSION-LINES case=" << what << " schedule=" << label << " said=" << out.kept[code] << " said_after_load=" << out.loaded[code]
        << " visible_line=" << out.kept[visible] << " differing_ticks=" << out.differing << " first=" << out.first << std::endl;
    for (const auto& [row, objects] : out.kept) std::cout << "  ledger " << row << " objects=" << objects << '\n';
    galactic_test::expect(out.kept[code] > 0 && out.loaded[code] > 0, name + "the ledger holds the line, and again after the load");
    galactic_test::expect(out.kept[visible] == 1, name + "the ledger hears the AI's visible runtime lines");
    galactic_test::expect(out.differing == 0, name + "a loaded campaign hashes like the one that kept running");
}

int run_all() {
    std::cout << "CTEST_FULL_OUTPUT\n";
    on_both_schedules([](const std::string_view label, const ga::AsyncSchedule& schedule) {
        Change path; path.data = coincident_planets;
        path.ai = [](cp::GalacticAiRuntimeSetup& setup) { setup.perception.path_coefficients_requested = true; };
        compare("path-coefficients", label, schedule, path, "EAWR-GCAI-PATH-0001");
        Change fiscal; fiscal.data = refused_income; fiscal.services = without_mining; fiscal.save_tick = 75;
        compare("refused-fiscal-cycle", label, schedule, fiscal, "EAWR-GCFUND-0001");
    });
    return galactic_test::failures == 0 ? 0 : 1;
}
}
int case_galactic_ai_session_lines_resume_tests() { try { return run_all(); } catch (const std::exception& error) { std::cerr << error.what() << std::endl; return 1; } }
