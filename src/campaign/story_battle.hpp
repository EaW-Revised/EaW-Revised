#pragma once

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/tactical_bridge.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::script::foc { struct StoryPlotLink; }

namespace eawr::campaign {

// WST-45/50/51/55: the battle side of a story mission. The mission's plot and its Lua script run inside the mission's
// battle: Lua `Story_Event` and the plot API reach the plot, the plot's events call the script's `Story_Event_Trigger`, and
// the plot's battle rewards act on the battle (victory, victory waits, retreat blocks) or are handed to the battle's
// presentation (text, speech, objectives; speech also joins the battle's speech queue, WST-121). The session makes one for a story battle's child, fresh or restored; the child's
// script engine runs it (`wrap`), and the session reads its plot when the battle ends.
class StoryBattleRuntime {
public:
    struct Spec {
        std::string plot; // the mission's plot file as the conflict names it
        std::vector<sim::galactic::story::SubPlotDef> subplots; // owned by the local player
        sim::galactic::story::Config config;                    // the galactic plots' tables (factions, speech)
        std::map<std::string, std::int64_t> flags;              // the one flag table at battle entry (WST-62)
        sim::tactical::PlayerId owner{};                        // the local player, who issues the battle commands
    };
    [[nodiscard]] static core::Result<std::shared_ptr<StoryBattleRuntime>> create(Spec spec);
    StoryBattleRuntime(const StoryBattleRuntime&) = delete;
    StoryBattleRuntime& operator=(const StoryBattleRuntime&) = delete;
    ~StoryBattleRuntime();

    // Get_Story_Plot's view of the mission plot (the battle host's link).
    [[nodiscard]] std::shared_ptr<const script::foc::StoryPlotLink> link() const;
    // Wraps the battle host's engine and registers the story verbs on the child.
    [[nodiscard]] core::Result<std::shared_ptr<script::authoritative::ScriptEngine>> wrap(
        script::authoritative::ScriptedTacticalSession& session, std::shared_ptr<script::authoritative::ScriptEngine> inner);
    // WGS-136: the (faction, AI player type) pairs the mission plot's SWITCH_CONTROL rewards name as written.
    [[nodiscard]] std::vector<std::pair<std::string, std::string>> control_switches() const;
    [[nodiscard]] const sim::galactic::story::Engine& engine() const;
    [[nodiscard]] const std::string& plot() const;
    // The battle's object types by upper-case name (sorted), for the rewards that name one.
    void set_types(std::shared_ptr<const std::vector<std::pair<std::string, sim::tactical::TypeId>>> types);
    // What the runtime could not apply, once per reason, since the last call.
    [[nodiscard]] std::vector<std::string> take_notes();
    // WST-121: the presentation finished the battle's front speech line; it leaves the queue only while it is still the front
    // one, and its STORY_SPEECH_DONE reaches the plot. The rewards run at the next story service, which is in the session step
    // that takes the report: a story battle is solo, and there a paused step that takes a command steps the battle too.
    [[nodiscard]] core::Result<void> speech_finished(std::uint64_t line);
    // WST-122: the player's Escape during the battle's cinematic; the script hears Story_Handle_Esc at the next story service.
    // It is saved until then (the battle's first tick has no story service).
    void escape();
    // WST-37: a battle player's click on a HUD control; that player's STORY_CLICK_GUI events hear it at the next story
    // service. It is saved until then, so a save taken while the battle is paused keeps it.
    void click(sim::tactical::PlayerId player, std::string_view component);
    // WST-42: the fog switch the plot hands to the campaign when the battle ends is on; the running battle does not change.
    void turn_fog_on();

    struct State;
private:
    explicit StoryBattleRuntime(std::shared_ptr<State> state) noexcept;
    std::shared_ptr<State> state_;
};

} // namespace eawr::campaign
