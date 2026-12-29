#pragma once

#include "eawr/sim/galactic/events.hpp"
#include "galactic/notice_text.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::viewer::galactic {

// WGUI-187-S8 (legacy #9823): the advisor line a hero ability result or a planetary revolt queues. The lines are urgent and
// carry the faction colour resolver's colour of the relevant faction (the acting hero's owner, the neutralized hero's owner or
// the planet's owner; the caller resolves it). Only the wording is decided here, from the authored master text: a key the text
// has no entry for queues nothing (no invented wording).
struct AbilityAdvisorInput {
    sim::galactic::GalacticFeedbackNotice::Advisor advisor{};
    sim::galactic::AbilityKind ability{};
    std::string planet_name;
    std::string target_name;  // the technology (slice success), the neutralized hero's or the sabotaged structure's display name
    std::string actor_name;   // the acting hero's display name (neutralization, sabotage)
    bool actor_named{}, target_named{}; // the types' Is_Named_Hero
};

namespace ability_advisor_detail {
// The master text for `key`: empty when it has no entry (the text lookup answers the key itself, or nothing, then).
template <class Text>
[[nodiscard]] std::string authored(const Text& text, const std::string_view key) {
    auto shown = text(key);
    return shown == key ? std::string{} : shown;
}
// The vigilance pairs of the abilities the remake captures a generic hero for (an auto-captured generic hero): the acting owner is told
// it failed, the other side that it was prevented. The two sabotage keys follow the naming of the other pairs and are unverified until
// the stock text test (galactic_ability_advisor) has run on game data; a key the text lacks queues no line.
[[nodiscard]] inline std::string_view vigilance_key(const sim::galactic::AbilityKind ability, const bool prevented) noexcept {
    using sim::galactic::AbilityKind;
    switch (ability) {
    case AbilityKind::technology_theft:
        return prevented ? "TEXT_SLICE_PREVENTED_VIGILANCE" : "TEXT_SLICE_FAILURE_VIGILANCE";
    case AbilityKind::credit_siphon:
        return prevented ? "TEXT_SIPHON_PREVENTED_VIGILANCE" : "TEXT_SIPHON_FAILURE_VIGILANCE";
    case AbilityKind::structure_sabotage:
        return prevented ? "TEXT_SABOTAGE_PREVENTED_VIGILANCE" : "TEXT_SABOTAGE_FAILURE_VIGILANCE";
    case AbilityKind::hero_neutralization:
        return prevented ? "TEXT_NEUTRALIZE_HERO_PREVENTED_VIGILANCE" : "TEXT_NEUTRALIZE_HERO_FAILURE_VIGILANCE";
    default: return {};
    }
}
} // namespace ability_advisor_detail

// The English neutralization result (the stock text database is English; the other languages of the original compose a keyed
// line from the heroes' internal names instead). The acting hero's owner reads "Your <hero> has[ temporarily] neutralized
// [an enemy ]<victim> on <planet>!", the neutralized hero's owner "Your <victim> has been[ temporarily] neutralized by [an enemy
// ]<hero> on <planet>!"; "Your " stands for a generic hero of the reader's own, "an enemy " for the other side's generic hero, and
// " temporarily" for a named victim (it returns).
[[nodiscard]] inline std::string neutralization_line(const AbilityAdvisorInput& input, const bool attacker) {
    const auto& own = attacker ? input.actor_name : input.target_name;
    const auto& other = attacker ? input.target_name : input.actor_name;
    const bool own_named = attacker ? input.actor_named : input.target_named;
    const bool other_named = attacker ? input.target_named : input.actor_named;
    std::string line = own_named ? std::string() : std::string("Your ");
    line += own;
    line += attacker ? " has" : " has been";
    if (input.target_named) line += " temporarily";
    line += attacker ? " neutralized " : " neutralized by ";
    if (!other_named) line += "an enemy ";
    line += other;
    line += " on " + input.planet_name + "!";
    return line;
}

// The line text, or nothing when the authored text has no entry (or the case names no line). `text` is the master text lookup.
template <class Text>
[[nodiscard]] std::optional<std::string> ability_advisor_text(const AbilityAdvisorInput& input, const Text& text) {
    using Advisor = sim::galactic::GalacticFeedbackNotice::Advisor;
    const auto by_key = [&](const std::string_view key) -> std::optional<std::string> {
        auto shown = ability_advisor_detail::authored(text, key);
        if (shown.empty()) return std::nullopt;
        return shown;
    };
    const auto with_planet = [&](const std::string_view key) -> std::optional<std::string> {
        const auto format = ability_advisor_detail::authored(text, key);
        if (format.empty()) return std::nullopt;
        const std::vector<std::string> arguments{input.planet_name};
        return expand_printf_notice(format, arguments);
    };
    switch (input.advisor) {
    case Advisor::slice_success: {
        const auto success = ability_advisor_detail::authored(text, "TEXT_SLICE_SUCCESS");
        if (success.empty()) return std::nullopt;
        return success + " " + input.target_name; // "%s %s": the stock sentence, then the technology
    }
    case Advisor::slice_captured: return by_key("TEXT_SLICE_FAILURE_CAPTURED");
    case Advisor::slice_lost_effort: return by_key("TEXT_SLICE_FAILURE_LOST_EFFORT");
    case Advisor::slice_cheated: return by_key("TEXT_SLICE_FAILURE_CHEATED");
    case Advisor::vigilance_failure:
    case Advisor::vigilance_prevented: {
        const auto key = ability_advisor_detail::vigilance_key(input.ability, input.advisor == Advisor::vigilance_prevented);
        if (key.empty()) return std::nullopt;
        return by_key(key);
    }
    case Advisor::siphon_begin: return with_planet("TEXT_SIPHON_BEGIN");
    case Advisor::removal_begin: return with_planet("TEXT_REMOVE_CORRUPTION_BEGIN");
    case Advisor::planetary_revolt: return with_planet("TEXT_PLANETARY_REVOLT");
    case Advisor::neutralize_attacker: return neutralization_line(input, true);
    case Advisor::neutralize_victim: return neutralization_line(input, false);
    case Advisor::sabotage_victim: {
        const auto format = ability_advisor_detail::authored(text, "TEXT_SABOTAGE_ACCOMPLISHED_ENEMY");
        if (format.empty()) return std::nullopt;
        // This text numbers its arguments from one ("##1" is the hero), so slot zero stays empty.
        const std::vector<std::string> arguments{{}, input.actor_name, input.target_name, input.planet_name};
        return expand_notice_text(format, arguments);
    }
    case Advisor::none: break;
    }
    return std::nullopt;
}

} // namespace eawr::viewer::galactic
