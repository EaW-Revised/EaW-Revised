#pragma once

#include "eawr/platform/campaign_end_view.hpp"
#include "eawr/presentation/ui/cheat_notice.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace eawr::viewer::galactic {

// GHUD-S48/H120: the score dialog's texts, derived once from the copied end view
// (WGP-37/38/97, WGS-118). Pure data: the Godot adapter only places these in the
// authored IDD_CAMPAIGN_SCORE_DIALOG controls.
struct CampaignScoreCaptions {
    std::string heading_key;                 // IDC_VICTORY_STATIC
    std::string title_key;                   // IDC_TITLE_STATIC, a localization key (WGP-97)
    std::array<std::string, 3> efficiencies; // military, conquest, kill (WGP-97 request order)
    std::string list_key;                    // IDC_VICTORY_LIST: authored Victory_Text / Defeat_Text
    std::string picture;                     // IDC_BATTLE_VICTORY_IMAGE texture name
    std::string button_key;                  // IDC_QUIT_BUTTON
    friend bool operator==(const CampaignScoreCaptions&, const CampaignScoreCaptions&) = default;
};

// WGP-37: ordinary multiplayer results show nothing; only the score route or an
// explicit quit (WGS-118) opens the dialog.
[[nodiscard]] inline bool campaign_score_shown(const platform::CampaignEndView& view) {
    return view.route == platform::CampaignEndRoute::score || view.explicit_quit;
}

// `space_draw` is the presentation-stream 50/50 draw of WGP-38; the simulation
// never sees it.
[[nodiscard]] inline CampaignScoreCaptions campaign_score_captions(
    const platform::CampaignEndView& view, bool space_draw) {
    CampaignScoreCaptions captions;
    captions.heading_key = platform::campaign_heading(view);
    captions.list_key = platform::campaign_score_text(view);
    captions.picture = platform::campaign_score_picture(view, space_draw);
    // WGP-37: the quit button reads TEXT_BUTTON_MAIN_MENU, multiplayer TEXT_BUTTON_CONTINUE.
    captions.button_key = view.ending_mode == platform::CampaignEndingMode::solo
        ? "TEXT_BUTTON_MAIN_MENU" : "TEXT_BUTTON_CONTINUE";
    // GHUD-S48: absent stats zero. A missing provider is the same `0%` as an absent control.
    std::array<std::optional<double>, 3> values{};
    if (view.inputs) {
        captions.title_key = view.inputs->title_key;
        values = view.inputs->efficiencies;
    }
    for (std::size_t index = 0; index < values.size(); ++index)
        captions.efficiencies[index] = platform::campaign_efficiency_text(values[index]);
    return captions;
}

// The score list's cheats line (DC-3 #8377, DC-7 #8374); empty for a clean game or no result.
[[nodiscard]] inline presentation::ui::CheatText campaign_score_cheats(const platform::CampaignEndView* view) noexcept {
    if (view == nullptr) return {};
    return presentation::ui::cheat_campaign_result(
        presentation::ui::cheat_notice(view->cheats_allowed, view->cheats_allowed, view->cheated));
}

// WGP-111, WGS-116/117: Escape or the quit button only act while the score is the
// topmost dialog; the destination is the presentation callback's decision.
using CampaignScoreExit = std::function<void(platform::CampaignScoreDestination)>;

// WGP-107..110: what the score screen plays for one movie request of the end chain. A declaration with `Has_Credits`
// (the stock `Credits`) rolls the credits over it, under the score dialog. Unverified (ECE-U02, #7332): the layering.
// Any other movie (a faction win or finale movie, only reachable once a story enables victory movies, WGP-105) has no
// full-screen player yet (#1951) and opens as a failure, which WGP-108 continues synchronously.
struct CampaignMovieDeclaration {
    bool has_credits{}, cannot_skip{};
};
struct CampaignMovieState {
    std::uint64_t token{};   // the request last handled
    bool rolling{};          // that request is the credits roll now on screen
    bool cannot_skip{};
    std::string name;
};
// Hands every new request of `chain` to `declare` (name -> declaration, absent when it cannot be resolved) until one
// plays or none is left. A request that cannot play is reported as an initialized-scene open failure.
template <class Declare>
void advance_campaign_movies(platform::CampaignEndPresentation& chain, CampaignMovieState& state, const Declare& declare) {
    for (int guard = 0; guard < 8; ++guard) {
        const auto& request = chain.movie_request();
        if (!request) { state.rolling = false; state.name.clear(); return; }
        if (request->token == state.token) return;
        state.token = request->token;
        state.name = request->name;
        const std::optional<CampaignMovieDeclaration> declared = declare(request->name);
        state.rolling = declared && declared->has_credits;
        state.cannot_skip = declared && declared->cannot_skip;
        chain.movie_open_result(state.token, state.rolling, true);
        if (state.rolling) return;
    }
}

} // namespace eawr::viewer::galactic
