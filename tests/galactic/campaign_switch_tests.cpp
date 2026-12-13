#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/campaign_switch.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/sim/galactic/synthetic.hpp"

#include <algorithm>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

// The LOAD_CAMPAIGN story reward (WST-95): the request a reward records, what resolves it, and the refusals. The
// simulation never restarts itself: the reward only publishes a CampaignSwitchRequest in its tick's output, a save
// refuses while it is pending, and the host settles it between ticks. The stock-data half is
// story_load_campaign_stock_tests.cpp.
namespace {
namespace cp = eawr::checkpoint;
namespace gc = eawr::sim::galactic;
namespace st = eawr::sim::galactic::story;
namespace ec = eawr::campaign;
using eawr::sim::math::Fixed;
using eawr::testing::take;
using galactic_test::expect;

eawr::data::galactic::GalacticData data_with_factions() {
    eawr::data::galactic::GalacticData data;
    for (const auto& [name, playable, neutral] : {std::tuple<const char*, bool, bool>{"Azure", true, false},
            {"Copper", true, false}, {"Rogue", false, true}, {"Husk", false, false}}) {
        eawr::data::galactic::Faction faction;
        faction.name = name; faction.is_playable = playable; faction.is_neutral = neutral;
        data.factions.push_back(std::move(faction));
    }
    for (const auto& [name, starter] : {std::pair<const char*, const char*>{"Solo_Azure", "Azure"}, {"Solo_Copper", "Copper"},
            {"Solo_Husk", "Husk"}, {"Solo_Nobody", ""}}) {
        eawr::data::galactic::Campaign campaign;
        campaign.name = name; campaign.starting_active_player = starter; campaign.is_multiplayer = false;
        campaign.campaign_set = "Shared";
        data.campaigns.push_back(std::move(campaign));
    }
    return data;
}
ec::CampaignSwitchRequest request(std::string campaign, std::string side = {}, std::string difficulty = {}, std::string tech = {}) {
    ec::CampaignSwitchRequest out;
    out.campaign = std::move(campaign); out.side = std::move(side); out.difficulty = std::move(difficulty); out.tech = std::move(tech);
    return out;
}
bool refused_with(const eawr::core::Result<ec::CampaignSwitchTarget>& result, std::string_view text) {
    return !result && result.error().message.find(text) != std::string::npos
        && result.error().code == ec::campaign_switch_warning_code;
}

// Retail resolves a faction index to the matching starting-player entry in the named campaign's set.
void resolution() {
    const auto data = data_with_factions();
    auto target = take(ec::resolve_campaign_switch(data, request("solo_azure", "1", "2", "4")));
    expect(target.campaign == "Solo_Copper" && target.faction == "Copper" && target.difficulty == "hard" && target.tech == 4,
        "the side index selects a sibling entry in the same set");
    target = take(ec::resolve_campaign_switch(data, request("Solo_Copper", "not-a-number", "Hard", "x")));
    expect(target.campaign == "Solo_Azure" && target.faction == "Azure" && target.difficulty == "easy" && target.tech == 0,
        "nonempty nonnumeric inputs use the retail integer conversion's zero result");
    target = take(ec::resolve_campaign_switch(data, request("Solo_Copper", "+1suffix", "2suffix", "5suffix")));
    expect(target.campaign == "Solo_Copper" && target.difficulty == "hard" && target.tech == 5,
        "numeric prefixes and the upper tech bound are accepted");
    for (const char* level : {"", "1", "7", "-1"})
        expect(take(ec::resolve_campaign_switch(data, request("Solo_Azure", "0", level))).difficulty == "normal",
            std::string("level ") + level + " leaves Normal");
    expect(!take(ec::resolve_campaign_switch(data, request("Solo_Azure", "0", "", "6"))).tech,
        "an out-of-range tech level is not queued");

    // Refusals, each named.
    expect(refused_with(ec::resolve_campaign_switch(data, request("")), "names no campaign"), "an empty campaign is refused");
    expect(refused_with(ec::resolve_campaign_switch(data, request("No_Such_Campaign", "0")), "unknown campaign No_Such_Campaign"),
        "an unknown campaign is refused");
    expect(refused_with(ec::resolve_campaign_switch(data, request("Solo_Azure")), "names no faction index"),
        "a missing faction index is refused");
    expect(refused_with(ec::resolve_campaign_switch(data, request("Solo_Azure", "2")), "has no entry for side Rogue"),
        "a set without a matching faction entry is refused");
    expect(refused_with(ec::resolve_campaign_switch(data, request("Solo_Azure", "9")), "not a faction index"),
        "a side index past the faction table is refused");
    expect(refused_with(ec::resolve_campaign_switch(data, request("Solo_Azure", "-1")), "not a faction index"), "a negative side index is refused");
    auto no_set = data;
    no_set.campaigns.front().campaign_set.clear();
    expect(refused_with(ec::resolve_campaign_switch(no_set, request("Solo_Azure", "0")), "has no campaign set"),
        "an absent campaign set is not replaced with the campaign name");
    auto other_case = data;
    other_case.campaigns[1].campaign_set = "shared";
    expect(refused_with(ec::resolve_campaign_switch(other_case, request("Solo_Azure", "1")), "has no entry for side Copper"),
        "campaign-set identity uses the authored bytes rather than folding case");
    expect(ec::campaign_switch_warning("because").rfind("EAWR-SCRIPT-0217 [warning]: LOAD_CAMPAIGN refused: because", 0) == 0,
        "the published text names the code, the severity and the reward");
}

// ---- the reward inside a session
st::SubPlotDef sub(std::string name, std::vector<st::EventDef> events) {
    st::SubPlotDef s;
    s.name = std::move(name); s.owner = 1; s.active = true; s.events = std::move(events);
    return s;
}
st::EventDef load(std::string name, const char* seconds, std::vector<std::string> campaign, std::vector<std::string> side = {},
    std::vector<std::string> level = {}, std::vector<std::string> tech = {}, bool perpetual = false) {
    st::EventDef e;
    e.name = std::move(name); e.type = "STORY_ELAPSED"; e.params[0] = {seconds}; e.perpetual = perpetual;
    e.reward_type = "LOAD_CAMPAIGN";
    e.reward_params[0] = std::move(campaign); e.reward_params[1] = std::move(side);
    e.reward_params[2] = std::move(level); e.reward_params[3] = std::move(tech);
    return e;
}
gc::GalacticSetup session_setup(bool multiplayer) {
    gc::SyntheticGalaxyOptions options; options.players = 2; options.planets = 4;
    options.fleets_per_player = 1; options.members_per_fleet = 1;
    auto config = gc::synthetic_galaxy(options);
    config.rules.maximum_fleet_movement_distance = Fixed::from_raw(10000 * Fixed::scale);
    config.rules.fiscal_cycle_frames = 1000;
    if (multiplayer) galactic_test::mark_multiplayer(config);
    return config;
}
std::vector<st::SubPlotDef> plots(bool multiplayer) {
    if (multiplayer) return {sub("L.xml", {load("AGAIN", "1", {"Next_Campaign"}, {}, {}, {}, true)})};
    return {sub("L.xml", {load("FIRST", "1", {"Next_Campaign"}, {"1"}, {"2"}, {"4"}),
        load("SECOND", "2", {"Other_Campaign"}), load("UNNAMED", "3", {})})};
}
std::size_t warnings(const eawr::campaign::GameTick& tick) {
    return static_cast<std::size_t>(std::count_if(tick.diagnostics.begin(), tick.diagnostics.end(), [](const auto& row) {
        return row.code == ec::campaign_switch_warning_code && row.severity == eawr::core::Severity::warning; }));
}

void session_cases() {
    std::vector<std::string> baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const auto setup = session_setup(false);
        const auto ids = cp::game_identities(setup);
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(setup));
        take(game.install_story({}, {{1, "l.xml"}}, plots(false)));
        std::map<std::string, std::string> outcome;
        std::optional<ec::CampaignSwitchRequest> published;
        std::uint64_t recorded_tick{};
        std::size_t published_count = 0, warned_second = 0, warned_unnamed = 0;
        bool saved_refused = false, frontier_refused = false, pending_matches = false, settled = false, saved_after = false;
        std::string refusal_text;
        for (int i = 0; i < 400 && warned_unnamed == 0; ++i) {
            auto tick = take(game.step(executor));
            for (const auto& row : tick.story_triggers) outcome[row.event] = row.outcome;
            if (tick.campaign_switch) {
                ++published_count; published = tick.campaign_switch; recorded_tick = tick.completed_tick;
                // The request is pending: the session cannot be saved, by the checkpoint or by the history frontier.
                pending_matches = game.pending_campaign_switch() == published;
                const auto saved = cp::save_game_checkpoint(game, ids);
                saved_refused = !saved && saved.error().message.find("a switch to campaign Next_Campaign is pending") != std::string::npos;
                frontier_refused = !game.history_frontier() && !game.checkpoint_recording();
            }
            if (outcome.contains("SECOND") && warned_second == 0) warned_second = warnings(tick);
            if (outcome.contains("SECOND") && !settled) {
                // The host settles the request between ticks: the session saves again and round-trips.
                const auto taken = game.settle_campaign_switch();
                settled = taken == published && !game.pending_campaign_switch();
                cp::GameLoadOptions options;
                options.configure_session = [&](eawr::campaign::GameSession& fresh) { return fresh.install_story({}, {{1, "l.xml"}}, plots(false)); };
                const auto saved = cp::save_game_checkpoint(game, ids);
                saved_after = static_cast<bool>(saved);
                if (saved) {
                    auto restored = take(cp::load_game_checkpoint(saved.value(), ids, options, executor));
                    saved_after = saved_after && restored.session.state_sha256() == game.state_sha256()
                        && !restored.session.pending_campaign_switch();
                }
            }
            if (outcome.contains("UNNAMED")) warned_unnamed = warnings(tick);
        }
        expect(published && published->campaign == "Next_Campaign" && published->side == "1" && published->difficulty == "2"
                && published->tech == "4" && published->tick == recorded_tick && published_count == 1,
            "the reward publishes its authored parameters once, in the step that fired it");
        expect(outcome["FIRST"] == "applied", "the recorded request is an applied reward");
        expect(pending_matches, "the session holds the request as pending until the host settles it");
        expect(saved_refused, "a save taken while a switch is pending is refused, by name");
        expect(frontier_refused, "the history frontier and the recording refuse too");
        expect(outcome["SECOND"].rfind("refused: a switch to campaign Next_Campaign is already pending", 0) == 0 && warned_second == 1,
            "a second request while one is pending is refused with a warning");
        expect(settled && saved_after, "once settled the session saves, loads and carries no request");
        expect(outcome["UNNAMED"].rfind("refused: the reward names no campaign", 0) == 0 && warned_unnamed == 1,
            "a reward that names no campaign is refused with a warning");
        const std::vector<std::string> trail{game.state_sha256(), std::to_string(recorded_tick)};
        if (workers == 1) baseline = trail;
        else expect(trail == baseline, "1/2/4/8 workers record the request on the same tick and reach the same state");
    }
}

// Multiplayer refuses the reward, logs it once per reason however often the plot fires it, and never holds a request.
void multiplayer_refusal() {
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const auto setup = session_setup(true);
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(setup));
        take(game.install_story({}, {{1, "l.xml"}}, plots(true)));
        std::size_t fired = 0, warned = 0, published = 0;
        std::string last;
        for (int i = 0; i < 260; ++i) {
            const auto tick = take(game.step(executor));
            for (const auto& row : tick.story_triggers) { ++fired; last = row.outcome; }
            warned += warnings(tick);
            if (tick.campaign_switch) ++published;
        }
        expect(fired >= 3 && last == "refused: a multiplayer game cannot switch campaigns",
            "a multiplayer game refuses the reward every time its plot fires it");
        expect(warned == 1, "the refusal is logged once");
        expect(published == 0 && !game.pending_campaign_switch() && game.checkpoint_recording(), "no request is held, the game still saves");
    }
}
} // namespace

int case_galactic_campaign_switch_tests() {
    try {
        resolution();
        session_cases();
        multiplayer_refusal();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
