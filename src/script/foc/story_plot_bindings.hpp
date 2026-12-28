#pragma once

// WST-56 (docs/behaviour/walks/gc-story.md): Get_Story_Plot and the plot and event objects it returns, for the Lua
// of the AI plans (the retail interventions edit and switch their story plots). The plot engine itself lives in
// sim/galactic/story_engine; these bindings only validate and stage ordered, plain-data requests, which the AI
// engine commits to it (StoryPlotLink::apply) in command order.

#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/story_engine.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::script::foc {

inline constexpr std::uint32_t handle_story_plot = 19;  // id: sub-plot index + 1
inline constexpr std::uint32_t handle_story_event = 20; // id: (sub-plot index + 1) << 32 | (event index + 1)
inline constexpr std::string_view verb_story_plot = "foc.story_plot"; // issuer, op, sub-plot, event, index, tokens...

// What the campaign tells the AI host about the loaded plots: immutable names (so lookups are thread-safe and
// identical on every peer) and the sink that commits a request to the plot engine. Empty where no plots are hosted.
struct StoryPlotLink {
    struct Plot {
        std::string name;                                // the sub-plot file name as written
        std::map<std::string, std::uint32_t> events;     // upper-cased event name -> index
    };
    std::vector<Plot> plots;
    std::map<std::string, std::uint32_t> by_name;        // exact file name -> index
    std::function<core::Result<void>(const sim::galactic::story::PlotCommand&)> apply;
    // TL-S3: the TRIGGER_AI flags of a battle's own plot, for Check_Story_Flag: the read, and the clear of a reset check,
    // which is committed in command order like the plot requests. Empty where the host keeps no such flags.
    std::function<bool(sim::galactic::story::Player, std::string_view name)> flag;
    std::function<void(sim::galactic::story::Player, std::string_view name)> clear_flag;

    [[nodiscard]] static std::shared_ptr<StoryPlotLink> from(std::span<const sim::galactic::story::SubPlotDef> definitions,
        std::function<core::Result<void>(const sim::galactic::story::PlotCommand&)> apply);
};

// A holder a non-AI host fills after its scheduler is built (the galactic story scheduler's link).
struct StoryPlotLinkHolder { std::shared_ptr<StoryPlotLink> link; };

// Where the bindings find the loaded plots when they run; null while no plot engine is hosted.
using StoryPlotAccess = std::function<const StoryPlotLink*()>;

// WST-56: the name an object-type or planet handle stands for when a script hands it to an event or reward parameter
// (the parameter reads the name as its XML token would). Empty for a handle the host cannot name.
using StoryTokenNames = std::function<std::optional<std::string>(const authoritative::Handle&)>;

namespace detail {
struct Host;
void register_story_plot_bindings(authoritative::ScriptScheduler&, const std::shared_ptr<Host>&, std::vector<core::Diagnostic>& errors);
// The same bindings for a host that is not the AI host (the galactic story scheduler's sub-plot scripts).
void register_story_plot_bindings(authoritative::ScriptScheduler&, StoryPlotAccess, std::vector<core::Diagnostic>& errors, StoryTokenNames names = {});
// TL-S3: whether the battle plot's flag `name` is set for `player`; `reset` stages its clear.
[[nodiscard]] bool check_story_flag(authoritative::BindingContext&, const StoryPlotLink&, sim::galactic::story::Player player,
    const std::string& name, bool reset);
// The AI engine's commit of one staged request. Returns an empty string, or why the request was not applied.
[[nodiscard]] std::string commit_story_plot(const Host&, const authoritative::ScriptCommand&);
[[nodiscard]] std::string commit_story_plot(const StoryPlotLink*, const authoritative::ScriptCommand&);
} // namespace detail

} // namespace eawr::script::foc
