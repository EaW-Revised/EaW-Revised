#pragma once

#include "eawr/core/result.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/sim/galactic/scoring.hpp"
#include "eawr/units/galactic_types.hpp"
#include "eawr/vfs/vfs.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>

namespace eawr::platform {

// WGP-97..103, GHUD-S61: everything the authored scoring module needs from a campaign besides
// the ledger. Copied once at preparation, so evaluation never touches live campaign owners.
struct CampaignScoringSource {
    std::shared_ptr<const vfs::Vfs> files;
    std::shared_ptr<const data::Catalog> catalog;
    std::shared_ptr<const units::GalacticTypeTable> types;
    // The campaign's bound original type per galactic type id (the setup's type bindings).
    std::map<sim::galactic::TypeId, std::string> type_names;
    // Authored planet type per galactic planet id (the scoring tables key conquests by it).
    std::map<sim::galactic::PlanetId, std::string> planet_types;
    std::string campaign_name;
};

struct CampaignScoringPlayer {
    sim::galactic::PlayerId player{};
    std::string faction;
};

// WGP-97: the controls the end screen asks the scoring script for: military, conquest, kill, title.
inline constexpr std::array<std::string_view, 4> campaign_scoring_controls{"IDC_MILITARY_EFFICIENCY_STATIC",
    "IDC_CONQUEST_EFFICIENCY_STATIC", "IDC_KILL_EFFICIENCY_STATIC", "IDC_TITLE_STATIC"};

struct CampaignScoringOutcome {
    std::string title_key;
    std::array<std::optional<double>, 3> efficiencies; // military, conquest, kill (WGP-97 order)
    // What the scoring script reported on the way (L-60): the first text and how many. A report ends the failing call only.
    std::string first_report;
    std::uint64_t report_count{};
};

// For a campaign without a resident scoring script (GameSession::ask_scoring_script answers for the others): this host has the
// ledger only, no GlobalValues of the campaign and no live objects. Mounts the module named by the effective Game_Scoring_Script_Name in the existing script
// sandbox, replays the raw ledger into its galactic event handlers and reads the four score
// controls for `local`. Every equation stays in the mounted module, so a mod that replaces it
// keeps its own scoring. The campaign ledger is the galactic one (WGP-99: tactical resets
// never reach it). Absent module or constants file: no outcome, never an error. A script that
// ends, or that reports errors and answers no control, is a failure.
[[nodiscard]] core::Result<std::optional<CampaignScoringOutcome>> evaluate_campaign_scoring(
    const CampaignScoringSource& source, const sim::galactic::CampaignScoreLedger& ledger,
    std::span<const CampaignScoringPlayer> players, sim::galactic::PlayerId local,
    std::uint64_t seed = 0, // the campaign's seed: the scoring script's GameRandom draws
    const std::set<sim::galactic::TypeId>& built_without_object = {}); // WGEP-132: types whose finished build makes no object

} // namespace eawr::platform
