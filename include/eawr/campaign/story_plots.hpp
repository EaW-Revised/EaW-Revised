#pragma once

#include "eawr/campaign/setup_plan.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/core/result.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstddef>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::data { class Catalog; }

namespace eawr::campaign {

// The plots of one campaign start (WGS-07, WST-01..08): the plot list and the sub-plot files in
// table order (plot order, then file order inside the plot). `notes` carries what the original
// logs or asserts on (missing files, unknown event types, duplicate names), without failing the load.
struct StoryPlots {
    std::vector<sim::galactic::story::PlotRecord> plots;
    std::vector<sim::galactic::story::SubPlotDef> subplots;
    std::vector<std::string> notes;
};

// One plot file named by the campaign for `owner` (WST-01..03). An empty name loads nothing.
core::Result<void> load_story_plot(const vfs::Vfs&, sim::galactic::story::Player owner, std::string_view plot_file, StoryPlots& out);

// The unit types the plots create (SPAWN_HERO, UNIQUE_UNIT; reward parameter 1), in first-use order without repeats (#683).
// Setup binds them into the creation inputs so a plot can place them whenever it fires (WST-40).
[[nodiscard]] std::vector<std::string> story_unit_names(const StoryPlots&);

// WST-108: the speech table (Data/XML/SpeechEvents.xml) for SPEECH and MULTIMEDIA rewards: every entry's Name, upper-cased ->
// as written. A repeated name keeps its first entry. Fails only when the table cannot be read.
[[nodiscard]] core::Result<std::map<std::string, std::string>> load_speech_event_names(const vfs::Vfs&);

// WST-44: the story missions the plots link to (LINK_TACTICAL parameter 7, a plot file) and the other mission plots named in
// `files` (the corruption missions' tactical plots), each loaded as a plot of its own (its sub-plots, owner left at zero for
// the mission to set), by upper-cased file name. A file that loads no sub-plot is noted. The battle objectives plot
// (sandbox_plot_file) is loaded too.
struct StoryMissions {
    std::map<std::string, std::vector<sim::galactic::story::SubPlotDef>> plots;
    std::vector<std::string> notes;
};
// WGT-31: the battle objectives plot an ordinary battle loads; load_story_missions also loads it, as a plot of its own
// sub-plot under its upper-cased name.
inline constexpr std::string_view sandbox_plot_file = "sandbox_standard.xml";
[[nodiscard]] StoryMissions load_story_missions(const vfs::Vfs&, std::span<const sim::galactic::story::SubPlotDef> subplots,
    std::span<const std::string> files = {});

// WST-45: the object types the scripts of `missions` name (a quoted name that is an object type), by plot, each script's in name
// order. `load_types`, the names a campaign loads, gains every one it does not hold yet; a type it holds in another case keeps
// that spelling (the first in name order), so no type is named twice.
struct StoryScriptTypes {
    std::map<std::string, std::vector<std::string>> by_plot;
    std::size_t scripts{}, names{}; // load trace: scripts read, names found over all scripts
};
[[nodiscard]] StoryScriptTypes story_script_types(const vfs::Vfs&, const data::Catalog&, const StoryMissions& missions,
    std::set<std::string>& load_types);

// WST-50: the maps of the space story battles the plots link to (LINK_TACTICAL with parameter 2 SPACE, parameter 4), in
// plot order without repeats.
[[nodiscard]] std::vector<std::string> story_space_maps(std::span<const sim::galactic::story::SubPlotDef> subplots);

// One load note (EAWR-LOAD-1500) per sub-plot and event that the story engine never fires on its own (the `never_fires`
// rows of Engine::unavailable(), #10174), so a log names the plot, the event and its type. `files` gives the layer that
// supplied the plot file.
[[nodiscard]] std::vector<core::LoadNote> story_load_notes(const vfs::Vfs& files, std::span<const sim::galactic::story::Refusal>);

// WGS-07: for each active player, the campaign's `*_Story_Name` that matches the player's side
// (GameConstants Good/Evil/Corrupt_Side_Name -> Rebel/Empire/Underworld plot), in that order.
// WST-87/88: then ordered Story_Name pairs; an absent/inactive player ends that traversal.
[[nodiscard]] core::Result<StoryPlots> load_story_plots(const vfs::Vfs&, const data::galactic::GalacticData&,
    const CampaignSetupPlan&);

// WST-D1: whether the story engine also evaluates events without the `Multiplayer` flag: a multiplayer-rules game whose setup
// opted in, and only when no loaded event carries the flag (a stack that ships flagged events keeps the original rule, so
// nothing fires twice). Setup and plot content are agreed, so every peer answers the same.
[[nodiscard]] bool untagged_story_events_fire(const CampaignSetupPlan&, const StoryPlots&) noexcept;

} // namespace eawr::campaign
