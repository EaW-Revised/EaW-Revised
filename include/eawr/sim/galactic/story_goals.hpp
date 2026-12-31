#pragma once
#include "eawr/sim/galactic/story_adapters.hpp"
#include <functional>
#include <string_view>

// Rules scoped to docs/behaviour/walks/gc-story.md. Fixture boundary, no live wiring.
namespace eawr::sim::galactic::story {
enum class ObjectiveStatus { incomplete, complete, failed };
struct Objective {
    std::string text_id;
    bool suggestion{}; // WST-65: the Boolean suggestion flag
    std::int64_t number{};
    ObjectiveStatus status{ObjectiveStatus::incomplete};
    bool operator==(const Objective&) const = default;
};
struct Goal {
    std::string dialog, variable, tag;
    std::int64_t chapter{};
    bool completed{}, hidden{};
    bool remove_after_viewed{}; // WST-58: set exactly when the event authored no Story_Tag
    // WST-68/69: the goal's link to its event's extra text. The lines stay with the event (Engine::extra_texts), so a script
    // that edits them after the event fired changes what the goal shows.
    std::string subplot{}, event{};
    bool operator==(const Goal&) const = default;
};
struct GoalsState { // WST-47/58/60: authoritative fixture copy, excluding local UI state.
    std::vector<Objective> objectives;
    std::vector<Goal> goals;
    bool objectives_visible{true};
    // WST-65/67: the story's objective numbering counter. An add takes it and increments it; removing entries never
    // rewinds it. The start value is unverified (WST-U10); 1 is the least visible reading.
    std::int64_t next_number{1};
};
// One owner's goals and objectives, as the campaign checkpoint carries them. The tail is deliberately outside the
// state digest: the goal rows derive from the digested plot state (an event triggers once), so they add no
// independent state to compare between peers; they only need to survive a save.
struct OwnerGoals { Player owner{}; GoalsState state; };
enum class ObjectiveAction { add, replace, complete, fail, remove, remove_all, display };
// add: objective.text_id is the identity, suggestion as given, `index` the insertion position (WST-65: 0..size inserts
// there, anything else appends; the number comes from the counter, not from the reward). complete, fail, remove: the
// first entry whose text identity equals `identity` (WST-66). replace: `identity` is the old identity and
// objective.text_id the new one. display: `visible`.
struct ObjectiveReward {
    ObjectiveAction action{};
    std::string identity;
    Objective objective;
    bool visible{true};
    std::int64_t index{-1};
};
enum class GoalAction { complete, remove, hide };
struct GoalReward { GoalAction action{}; std::string tag; bool hidden{true}; };
struct Dialog {
    std::string file, variable, tag;
    std::int64_t chapter{};
    bool popup{}, sound{};
    std::optional<bool> remove_after_viewed{}; // authored Story_Tag presence before Story_Incoming replaces the tag
    std::string subplot{}, event{}; // the event that triggered it (WST-68: the extra-text link)
};
struct LocalPresentation {
    bool summary_open{};
    std::string transmission_text, mission_added_sound;
    bool defer_summary_state{}; // a live renderer resolves its own open/closed state
};
// `index` is where an add inserted the objective (WST-65), so a mirror of the list can place it the same way; -1 otherwise.
struct ObjectiveChanged { ObjectiveAction action{}; std::string identity; std::optional<Objective> value; bool visible{}; std::int64_t index{-1}; };
struct GoalChanged { std::string tag; std::optional<Goal> value; };
enum class SummaryAction { refresh, open, flash_button, refresh_or_flash };
struct SummaryRequest {
    SummaryAction action{}; std::string tag; std::int64_t chapter{};
    // WST-70 closed-summary advisor/history and sound payload. A live host leaves the strings empty and the local presentation
    // reads its own faction's Default_Transmission_Message and SFXEvent_Mission_Added; `mission_sound` is the event's
    // Story_Dialog_SFX flag.
    std::string transmission_text{}, mission_added_sound{};
    bool mission_sound{};
};
struct AdvisorRequest { std::string text_id; };
struct SoundRequest { std::string sound_id; };
// WST-48/49: consumer-owned execution and U09 layouts. Preserve authored inputs.
enum class Consumer { text, speech, movie, gui, camera, control, tray };
struct ConsumerRequest { Consumer consumer{}; std::string reward_name; std::vector<std::string> parameters; };
using Presentation = std::variant<ObjectiveChanged, GoalChanged, SummaryRequest, AdvisorRequest, SoundRequest, ConsumerRequest>;
struct PresentationEvent { Player owner{}; Presentation payload; };
// The two requests of Consumer::tray (docs/ui/tray-lua-api.md; a project addition). The first parameter is the seat
// the request is for, "0" for every seat of the owner. Hide: then the upper-case type names to hide (replacing the
// seat's list). Selected: then the command-bar control's name and "1" or "0".
inline constexpr std::string_view tray_hide_request = "EawrTray.Hide_Types";
inline constexpr std::string_view tray_selected_request = "EawrTray.Set_Selected";
// WGUI-115: a script's Game_Message, a text request (its parameter is the text key) every player's HUD shows as urgent advisor
// text. Local presentation only.
inline constexpr std::string_view game_message_request = "GAME_MESSAGE";
// WGUI-104: a script switches one mode's advisor hints for the player the request names; parameters: mode name, "1" or "0".
inline constexpr std::string_view advisor_hints_request = "ENABLE_ADVISOR_HINTS";
// WST-73: START_MOVIE's full-screen movie, a movie request: 1 the name in the movie table, 2 the movie's number (StoryMovieDone
// reports its end), 3 whether the galaxy stands still while it plays ("1") or runs on behind it ("0").
inline constexpr std::string_view full_movie_request = "START_MOVIE";
class PresentationSink {
public:
    virtual ~PresentationSink() = default;
    virtual void receive(const PresentationEvent& event) = 0;
};
class FakePresentationSink final : public PresentationSink {
public:
    std::vector<PresentationEvent> events;
    void receive(const PresentationEvent& event) override { events.push_back(event); }
};
using GoalCommand = std::variant<ObjectiveReward, GoalReward, ConsumerRequest>;
// Unverified objective identity/order seam: exact authored text/tag keys, stable insertion order,
// duplicate add updates in place; replace keeps its slot and refuses a conflicting key.
// Repeated dialog tags update content while preserving completed/hidden flags.
// Hide is a fixture-only policy (WST-58 verifies removal, not a hide operation).
inline constexpr std::string_view goals_policy_seam =
    "WST-47/58: objective key/case, duplicate/update/order, goal update preservation, chapter default and hide semantics unverified; "
    "WST-70: quiet advisor/history and mission-sound local providers/sinks are not wired";
class Goals {
public:
    explicit Goals(Player owner, GoalsState state = {});
    [[nodiscard]] const GoalsState& state() const noexcept { return state_; }
    [[nodiscard]] bool apply(const GoalCommand& command, PresentationSink& sink);
    [[nodiscard]] bool dialog(const Dialog& dialog, const LocalPresentation& local, PresentationSink& sink);
private:
    Player owner_;
    GoalsState state_;
};
// Engine resolves matching/eligibility before this boundary. WST-U01 graph order is not inferred.
struct GoalTrigger {
    std::optional<GoalCommand> reward;
    std::optional<Dialog> dialog;
};
// WST-20: callback, reward, dialog, dependants. Delivery comes from FakeFeed (WST-13/14).
// Returns false for a delivery belonging to another plot; caller owns exactly-once triggering.
[[nodiscard]] bool trigger_goals(Goals& goals, const Delivery& delivery, std::string_view plot,
    const GoalTrigger& trigger, const LocalPresentation& local, PresentationSink& sink,
    const std::function<void()>& callback, const std::function<void()>& dependants);
} // namespace eawr::sim::galactic::story
