#include "galactic/ability_advisor.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "ui_test_support.hpp"

#include <map>
#include <string>
#include <string_view>

// WGUI-187-S8 (legacy #9823): the wording of the hero ability result lines and the planetary-revolt line.
namespace {
using eawr::test::ui::expect;
namespace view = eawr::viewer::galactic;
using Advisor = eawr::sim::galactic::GalacticFeedbackNotice::Advisor;
using Ability = eawr::sim::galactic::AbilityKind;

// The stock lines as the master text carries them (the authored wording this test depends on is checked against the real
// database below when a corpus is present).
const std::map<std::string, std::string> stock{
    {"TEXT_SLICE_SUCCESS", "Steal attempt succeeded!  New technology acquired:"},
    {"TEXT_SLICE_FAILURE_CAPTURED", "captured"}, {"TEXT_SLICE_FAILURE_LOST_EFFORT", "lost"}, {"TEXT_SLICE_FAILURE_CHEATED", "cheated"},
    {"TEXT_SLICE_FAILURE_VIGILANCE", "slice-failed"}, {"TEXT_SLICE_PREVENTED_VIGILANCE", "slice-prevented"},
    {"TEXT_SIPHON_FAILURE_VIGILANCE", "siphon-failed"}, {"TEXT_SIPHON_PREVENTED_VIGILANCE", "siphon-prevented"},
    {"TEXT_SABOTAGE_FAILURE_VIGILANCE", "sabotage-failed"}, {"TEXT_SABOTAGE_PREVENTED_VIGILANCE", "sabotage-prevented"},
    {"TEXT_NEUTRALIZE_HERO_FAILURE_VIGILANCE", "neutralize-failed"}, {"TEXT_NEUTRALIZE_HERO_PREVENTED_VIGILANCE", "neutralize-prevented"},
    {"TEXT_SIPHON_BEGIN", "Credits smuggling established at: %s "}, {"TEXT_REMOVE_CORRUPTION_BEGIN", "Corruption removal underway at: %s"},
    {"TEXT_PLANETARY_REVOLT", "Planetary revolt on %s!"},
    {"TEXT_SABOTAGE_ACCOMPLISHED_ENEMY", "##1 sabotaged ##2 at ##3"},
};
view::AbilityAdvisorInput input(const Advisor advisor, const Ability ability = Ability::technology_theft) {
    view::AbilityAdvisorInput result;
    result.advisor = advisor; result.ability = ability; result.planet_name = "Kuat"; result.target_name = "Target"; result.actor_name = "Actor";
    return result;
}
// The text database answers the key itself for an unknown key.
std::string stock_text(const std::string_view key) {
    const auto found = stock.find(std::string(key));
    return found == stock.end() ? std::string(key) : found->second;
}
std::string line(const view::AbilityAdvisorInput& in) { return view::ability_advisor_text(in, stock_text).value_or("<none>"); }

void slice() {
    expect(line(input(Advisor::slice_success)) == "Steal attempt succeeded!  New technology acquired: Target",
        "a successful slice reads the stock sentence, a space, then the technology's display name");
    expect(line(input(Advisor::slice_captured)) == "captured" && line(input(Advisor::slice_lost_effort)) == "lost"
        && line(input(Advisor::slice_cheated)) == "cheated", "each failure branch takes its own authored line");
}
void vigilance() {
    expect(line(input(Advisor::vigilance_failure, Ability::technology_theft)) == "slice-failed"
        && line(input(Advisor::vigilance_prevented, Ability::technology_theft)) == "slice-prevented", "slice vigilance pair");
    expect(line(input(Advisor::vigilance_failure, Ability::credit_siphon)) == "siphon-failed"
        && line(input(Advisor::vigilance_prevented, Ability::credit_siphon)) == "siphon-prevented", "siphon vigilance pair");
    expect(line(input(Advisor::vigilance_failure, Ability::structure_sabotage)) == "sabotage-failed"
        && line(input(Advisor::vigilance_prevented, Ability::structure_sabotage)) == "sabotage-prevented", "sabotage vigilance pair");
    expect(line(input(Advisor::vigilance_failure, Ability::hero_neutralization)) == "neutralize-failed"
        && line(input(Advisor::vigilance_prevented, Ability::hero_neutralization)) == "neutralize-prevented", "neutralization vigilance pair");
    expect(line(input(Advisor::vigilance_failure, Ability::planet_destruction)) == "<none>", "an ability without a vigilance pair names no line");
}
void planet_lines() {
    expect(line(input(Advisor::siphon_begin, Ability::credit_siphon)) == "Credits smuggling established at: Kuat ", "siphon begin names the planet");
    expect(line(input(Advisor::removal_begin, Ability::remove_corruption)) == "Corruption removal underway at: Kuat", "removal begin names the planet");
    expect(line(input(Advisor::planetary_revolt)) == "Planetary revolt on Kuat!", "the revolt line names the planet");
}
void sabotage() {
    expect(line(input(Advisor::sabotage_victim, Ability::structure_sabotage)) == "Actor sabotaged Target at Kuat",
        "the sabotage line names the hero, then the structure, then the planet");
}
void neutralization() {
    // Generic actor, generic victim: "Your" for the reader's own generic hero, "an enemy" for the other side's.
    auto in = input(Advisor::neutralize_attacker, Ability::hero_neutralization);
    expect(line(in) == "Your Actor has neutralized an enemy Target on Kuat!", "attacker line, generic against generic");
    in.advisor = Advisor::neutralize_victim;
    expect(line(in) == "Your Target has been neutralized by an enemy Actor on Kuat!", "victim line, generic against generic");
    // Named victim: it is only neutralized for a while; no "Your"/"an enemy" before a named hero.
    in.target_named = true; in.advisor = Advisor::neutralize_attacker;
    expect(line(in) == "Your Actor has temporarily neutralized Target on Kuat!", "attacker line, generic actor against a named victim");
    in.advisor = Advisor::neutralize_victim;
    expect(line(in) == "Target has been temporarily neutralized by an enemy Actor on Kuat!", "victim line, named victim");
    in.actor_named = true; in.advisor = Advisor::neutralize_attacker;
    expect(line(in) == "Actor has temporarily neutralized Target on Kuat!", "attacker line, named against named");
    in.advisor = Advisor::neutralize_victim;
    expect(line(in) == "Target has been temporarily neutralized by Actor on Kuat!", "victim line, named against named");
    in.target_named = false; in.advisor = Advisor::neutralize_attacker;
    expect(line(in) == "Actor has neutralized an enemy Target on Kuat!", "attacker line, named actor against a generic victim");
}
std::string empty_text(const std::string_view key) { return std::string(key); }
void no_invented_wording() {
    for (const auto advisor : {Advisor::slice_success, Advisor::slice_captured, Advisor::siphon_begin, Advisor::removal_begin,
            Advisor::planetary_revolt, Advisor::vigilance_failure, Advisor::sabotage_victim})
        expect(!view::ability_advisor_text(input(advisor, Ability::credit_siphon), empty_text), "a key the text has no entry for queues no line");
    expect(!view::ability_advisor_text(input(Advisor::none), stock_text), "no case, no line");
}
// The authored wording the cases above rest on is in the real master text.
void stock_database() {
    auto filesystem = eawr::test::ui::foc_corpus("galactic ability advisor text");
    if (!filesystem) return;
    auto database = eawr::data::ui::load_language_text_database(*filesystem, "english");
    expect(static_cast<bool>(database), "FoC text database loads");
    if (!database) return;
    for (const auto& [key, unused] : stock) {
        static_cast<void>(unused);
        const auto* entry = database.value().find(key);
        expect(entry != nullptr, "the stock master text has the authored key");
    }
    auto in = input(Advisor::planetary_revolt);
    const auto text = [&](const std::string_view key) {
        const auto* entry = database.value().find(std::string(key));
        return entry ? eawr::data::ui::to_utf8(entry->value) : std::string(key);
    };
    const auto revolt = view::ability_advisor_text(in, text).value_or("<none>");
    expect(revolt.find("Kuat") != std::string::npos && revolt.find('%') == std::string::npos, "the stock revolt line names the planet");
    in.advisor = Advisor::slice_success;
    const auto success = view::ability_advisor_text(in, text).value_or("<none>");
    expect(success.find("Target") != std::string::npos && success.find('%') == std::string::npos, "the stock slice line ends with the technology");
    in.advisor = Advisor::sabotage_victim;
    const auto sabotaged = view::ability_advisor_text(in, text).value_or("<none>");
    const auto hero = sabotaged.find("Actor"), structure = sabotaged.find("Target"), planet = sabotaged.find("Kuat");
    expect(hero != std::string::npos && structure != std::string::npos && planet != std::string::npos && hero < structure && structure < planet
        && sabotaged.find('#') == std::string::npos, "the stock sabotage line names the hero, the structure and the planet");
}
}

int main() {
    slice();
    vigilance();
    planet_lines();
    sabotage();
    neutralization();
    no_invented_wording();
    stock_database();
    return eawr::test::ui::failures() ? 1 : 0;
}
