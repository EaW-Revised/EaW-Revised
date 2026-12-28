#include "eawr/platform/campaign_end_inputs.hpp"
#include "eawr/platform/campaign_end_provider.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/data/tag_trace.hpp"

#include <bit>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::platform {
namespace {
// An unresolved faction or an absent tag supplies nothing (WGP-97 shows the absent
// scoring half as `0%`); the end boundary itself must not fail on missing art.
std::optional<data::EffectiveObject> faction_object(const data::Catalog& catalog, std::string_view name) {
    if (name.empty()) return std::nullopt;
    auto resolved = catalog.resolve(name, data::Category::faction);
    if (!resolved) return std::nullopt;
    return std::move(resolved).value();
}
std::string authored(const std::optional<data::EffectiveObject>& faction, std::string_view tag) {
    if (!faction) return {};
    const auto* value = faction->value(tag);
    if (!value) return {};
    data::tag_trace::used(value->value);
    return value->value.raw_text;
}

// WGP-97/178: the resident scoring script's own answers.
struct LiveScoring {
    std::optional<CampaignScoringOutcome> outcome; // nothing without such a script, or when it answers no control
    std::string unanswered;                        // why a script that is there answered no control
    std::string ended;                             // it ended while it was asked: there are no scores, and why
};
LiveScoring live_campaign_scoring(const campaign::GameSession& game, const sim::galactic::PlayerId local) {
    LiveScoring live;
    auto asked = game.ask_scoring_script(local, campaign_scoring_controls);
    if (!asked) {
        live.unanswered = asked.error().message;
        return live;
    }
    if (!asked.value()) return live;
    const auto& answers = *asked.value();
    const auto text_of = [](const script::authoritative::ScriptDiagnostic& diagnostic) { return diagnostic.code + ": " + diagnostic.message; };
    using script::authoritative::InstanceOutcome;
    // An exit that only an engine call requested with its report (L-61, WST-90) takes effect at the script's next service: the call
    // ran on and its answer stands, with the report, as in the fresh script's host.
    if (answers.outcome == InstanceOutcome::faulted || answers.exit_called) {
        // Nothing it answered counts, whether before that point or, after its own exit, still in the same service.
        live.ended = "the scoring script has ended";
        if (!answers.diagnostics.empty())
            live.ended += ": " + text_of(answers.outcome == InstanceOutcome::faulted ? answers.diagnostics.back() : answers.diagnostics.front());
        return live;
    }
    CampaignScoringOutcome outcome;
    bool answered = false;
    for (std::size_t index = 0; index < outcome.efficiencies.size(); ++index)
        if (const auto& value = answers.values[index])
            if (const auto* number = std::get_if<script::numeric::LuaNumber>(&value->data)) {
                outcome.efficiencies[index] = std::bit_cast<double>(number->repr);
                answered = true;
            }
    if (const auto& value = answers.values[outcome.efficiencies.size()])
        if (const auto* text = std::get_if<std::string>(&value->data); text && !text->empty()) {
            outcome.title_key = *text;
            answered = true;
        }
    outcome.report_count = answers.diagnostics.size();
    if (!answers.diagnostics.empty()) outcome.first_report = text_of(answers.diagnostics.front());
    if (answered) live.outcome = std::move(outcome);
    else live.unanswered = outcome.first_report.empty() ? std::string("no control has a value") : outcome.first_report;
    return live;
}
} // namespace

core::Result<CampaignEndInputs> campaign_end_inputs_from_catalog(
    const data::Catalog& catalog, std::string_view local_faction, std::string_view winner_faction) {
    CampaignEndInputs inputs;
    const auto local = faction_object(catalog, local_faction);
    const auto winner = faction_object(catalog, winner_faction);
    inputs.victory_text = authored(local, "Victory_Text");
    inputs.defeat_text = authored(local, "Defeat_Text");
    inputs.space_win_image = authored(local, "Space_Win_Image");
    inputs.land_win_image = authored(local, "Land_Win_Image");
    inputs.space_lose_image = authored(local, "Space_Lose_Image");
    inputs.land_lose_image = authored(local, "Land_Lose_Image");
    inputs.generic_win_movie = authored(winner, "Generic_Win_Movie");
    inputs.superweapon_win_movie = authored(winner, "Superweapon_Win_Movie");
    inputs.finale_movie = authored(winner, "Finale_Movie");
    inputs.second_finale_movie = authored(winner, "Finale_Movie_2");
    inputs.post_credits_movie = authored(winner, "Post_Credits_Movie");
    return core::Result<CampaignEndInputs>::success(std::move(inputs));
}

core::Result<CampaignEndInputs> campaign_end_inputs_from_game(
    const data::Catalog& catalog, const campaign::GameSession& game,
    const sim::galactic::CampaignResult& result, sim::galactic::PlayerId local) {
    std::string local_faction, winner_faction;
    if (const auto& monitor = game.galaxy().victory()) for (const auto& row : monitor->context.players) {
        if (row.player == local) local_faction = row.faction;
        if (row.player == result.condition.player) winner_faction = row.faction;
    }
    return campaign_end_inputs_from_catalog(catalog, local_faction, winner_faction);
}

CampaignEndInputsProvider campaign_end_inputs_provider(
    std::shared_ptr<const data::Catalog> catalog, std::shared_ptr<const CampaignScoringSource> scoring) {
    return [catalog = std::move(catalog), scoring = std::move(scoring)](const campaign::GameSession& game,
        const sim::galactic::CampaignResult& result, sim::galactic::PlayerId local) -> core::Result<CampaignEndInputs> {
        auto inputs = campaign_end_inputs_from_game(*catalog, game, result, local);
        if (!inputs || !scoring) return inputs;
        auto value = std::move(inputs).value();
        const auto fill = [&value](const CampaignScoringOutcome& outcome) {
            value.title_key = outcome.title_key;
            value.efficiencies = outcome.efficiencies;
            if (outcome.report_count)
                value.scoring_seam = "the scoring script reported " + std::to_string(outcome.report_count) + " time(s), first: " + outcome.first_report;
        };
        // The original asks the one scoring script that ran through the campaign (WGP-97, L-55). The ledger is told to a fresh
        // script only where no resident one answers; one that ends while it is asked leaves no scores.
        const auto live = live_campaign_scoring(game, local);
        if (!live.ended.empty()) {
            value.scoring_seam = "scoring module failed: " + live.ended;
            return core::Result<CampaignEndInputs>::success(std::move(value));
        }
        if (live.outcome) {
            fill(*live.outcome);
            return core::Result<CampaignEndInputs>::success(std::move(value));
        }
        std::vector<CampaignScoringPlayer> players;
        if (const auto& monitor = game.galaxy().victory())
            for (const auto& row : monitor->context.players) players.push_back({row.player, row.faction});
        // WGEP-132: a star base level and a technology change the planet or the player and make no object.
        std::set<sim::galactic::TypeId> built_without_object;
        if (const auto snapshot = game.galaxy().snapshot(); snapshot && snapshot->production())
            for (const auto& planet : snapshot->production()->planets) for (const auto& offer : planet.offers)
                if (offer.kind == sim::galactic::ProductionKind::starbase || offer.kind == sim::galactic::ProductionKind::technology)
                    built_without_object.insert(offer.type);
        auto outcome = evaluate_campaign_scoring(*scoring, game.galaxy().score_ledger(), players, local,
            game.galaxy().setup().seed, built_without_object);
        if (!outcome) value.scoring_seam = "scoring module failed: " + outcome.error().message;
        else if (!outcome.value()) value.scoring_seam = "authored scoring module is absent";
        else fill(*outcome.value());
        if (!live.unanswered.empty())
            value.scoring_seam = "the campaign's scoring script did not answer (" + live.unanswered + ")"
                + (value.scoring_seam.empty() ? std::string() : "; " + value.scoring_seam);
        return core::Result<CampaignEndInputs>::success(std::move(value));
    };
}

std::shared_ptr<const CampaignServiceConfiguration> campaign_end_services(
    std::shared_ptr<const data::Catalog> catalog, std::optional<SyntheticCampaignScoring> scoring) {
    auto services = std::make_shared<CampaignServiceConfiguration>();
    services->campaign_end_inputs = [catalog = std::move(catalog), scoring = std::move(scoring)](
        const campaign::GameSession& game, const sim::galactic::CampaignResult& result,
        sim::galactic::PlayerId local) -> core::Result<CampaignEndInputs> {
        auto inputs = campaign_end_inputs_from_game(*catalog, game, result, local);
        if (!inputs || !scoring) return inputs;
        auto value = std::move(inputs).value();
        value.title_key = scoring->title_key;
        value.efficiencies = scoring->efficiencies;
        return core::Result<CampaignEndInputs>::success(std::move(value));
    };
    return services;
}

std::shared_ptr<const CampaignServiceConfiguration> campaign_end_services_scored(
    std::shared_ptr<const data::Catalog> catalog, std::shared_ptr<const CampaignScoringSource> scoring) {
    auto services = std::make_shared<CampaignServiceConfiguration>();
    services->campaign_end_inputs = campaign_end_inputs_provider(std::move(catalog), std::move(scoring));
    return services;
}

} // namespace eawr::platform
