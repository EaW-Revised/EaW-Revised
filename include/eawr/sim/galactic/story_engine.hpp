#pragma once

#include "eawr/core/result.hpp"
#include "eawr/sim/galactic/story_adapters.hpp"
#include "eawr/sim/math/fixed.hpp"

#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Live story engine for the plot files of a galactic campaign (docs/behaviour/walks/gc-story.md,
// docs/behaviour/gc-story-engine.md). Part 1 of the engine: loading is done by the caller (campaign
// layer) into the plain definitions below; this class owns the event graph, the evaluation of
// STORY_TRIGGER / STORY_ELAPSED / STORY_FLAG / STORY_TECH_LEVEL events (WST-30, WST-33), the engine's
// own rewards (WST-24..27, WST-46) and the saved state (WST-60..62). Every other reward is recorded as an
// ordered `Triggered` request for the owning service (part 2 of #683). Land and tactical events and
// rewards are refused with `land_battle_refusal` until land battles exist.
namespace eawr::sim::galactic::story {
// #10359: the GuiClick component that stands for the story summary closing (WST-84 STORY_GENERIC CLOSE_STORY_DIALOG). No HUD
// control can carry the name; click_listeners() lists it when a plot has a STORY_GENERIC event naming CLOSE_STORY_DIALOG.
inline constexpr std::string_view close_story_dialog_click = "STORY_GENERIC:CLOSE_STORY_DIALOG";
// WST-140: the command bar's own STORY_GENERIC names ride the click the same way: a mouse press (CLICK) and the start of a
// planet's fleet icon drag (START_FLEET_DRAG). click_listeners() lists each when a plot has a STORY_GENERIC event naming it.
inline constexpr std::string_view click_generic = "STORY_GENERIC:CLICK";
inline constexpr std::string_view start_fleet_drag_generic = "STORY_GENERIC:START_FLEET_DRAG";
inline constexpr std::array<std::string_view, 3> generic_clicks{close_story_dialog_click, click_generic, start_fleet_drag_generic};
// The STORY_GENERIC name a click component stands for (its text after the colon), or empty for an ordinary click.
[[nodiscard]] constexpr std::string_view generic_click_name(const std::string_view component) noexcept {
    for (const auto token : generic_clicks)
        if (component == token) return token.substr(token.find(':') + 1);
    return {};
}
// WST-38: a seat selecting a planet, sent as this prefix and the planet's id in decimal. No authored control carries it;
// click_listeners() lists the bare prefix when a plot has a STORY_SELECT_PLANET event.
inline constexpr std::string_view select_planet_click = "STORY_SELECT_PLANET:";

// WST-99..101 (settles WST-U01): every ordered walk of this engine (same-type events of a sub-plot,
// dependants, sub-plots of a story, branch members, the sub-plots a TRIGGER_EVENT reaches) follows the
// original's table order, computed from the names in story_order.hpp. `document` keeps the earlier interim
// rule (definitions in the order they were loaded) for fixtures that want it; the engine uses `event_order`.
enum class EventOrder : std::uint8_t { document, table };
inline constexpr EventOrder event_order = EventOrder::table;

inline constexpr std::string_view land_battle_refusal = "not available until land battles";
// WST-05: fixed retail reader schema, independent of which slots a plot authors.
namespace retail_schema {
inline constexpr auto event_parameter_tags = std::to_array<std::string_view>({
    "Event_Param1", "Event_Param2", "Event_Param3", "Event_Param4",
    "Event_Param5", "Event_Param6", "Event_Param7"
});
inline constexpr auto reward_parameter_tags = std::to_array<std::string_view>({
    "Reward_Param1", "Reward_Param2", "Reward_Param3", "Reward_Param4",
    "Reward_Param5", "Reward_Param6", "Reward_Param7", "Reward_Param8",
    "Reward_Param9", "Reward_Param10", "Reward_Param11", "Reward_Param12",
    "Reward_Param13", "Reward_Param14"
});
} // namespace retail_schema
inline constexpr std::size_t token_slots_event = retail_schema::event_parameter_tags.size();
inline constexpr std::size_t token_slots_reward = retail_schema::reward_parameter_tags.size();
inline constexpr int max_branch_reset_depth = 3;       // WST-24
inline constexpr int max_trigger_depth = 128;           // recursion guard: dependant chains and TRIGGER_EVENT cycles (WST-21)

// One parsed `Event` (WST-04/05/06). Names are upper-cased by the loader, parameters are token lists
// as authored (WST-05), event and reward type names are kept exactly as written (WST-08).
struct EventDef {
    std::string name;
    std::string authored_name; // the name as written: the spelling the sub-plot's Lua event table is keyed by (WST-55)
    std::string type, reward_type;
    std::array<std::vector<std::string>, token_slots_event> params;
    std::array<std::vector<std::string>, token_slots_reward> reward_params;
    std::vector<std::string> reward_list;
    std::vector<std::string> reward_position; // WST-76: the event's Reward_Position tokens (x, y, z); empty is the origin
    std::vector<std::vector<std::string>> prereqs; // groups: AND inside, OR between (WST-06)
    std::string branch;
    bool perpetual{}, multiplayer{};
    math::Fixed inactive_delay{}; // seconds, WST-17
    math::Fixed timeout{};        // parsed, never serviced (WST-18)
    std::string dialog, tag, variable;
    std::int64_t chapter{};
    bool popup{true}, sound{true};
    std::optional<bool> authored_tag_present{}; // before a nonempty Story_Incoming overrides the tag (WST-58/70)
    friend bool operator==(const EventDef&, const EventDef&) = default;
};
// One sub-plot file of a plot (WST-02/03). `name` is the file name as written.
struct SubPlotDef {
    std::string name;
    std::string script; // attached Lua script, held for the Lua story host (WST-53)
    Player owner{};
    bool active{true};
    std::vector<EventDef> events;
    friend bool operator==(const SubPlotDef&, const SubPlotDef&) = default;
};
struct PlotRecord { // WST-01
    Player owner{};
    std::string file;
    friend bool operator==(const PlotRecord&, const PlotRecord&) = default;
};
// An event or reward the loader or engine refused to run, with the reason.
// `never_fires` marks an `unavailable()` row about the event itself (`what` is its event type): the engine never fires
// it on its own. The other rows are about a reward or one use of an event.
struct Refusal { Player owner{}; std::string subplot, event, what, reason; bool never_fires{}; };

// TRIGGER_AI (WST-49, debug build): a flag keyed by
// player, planet (0 = none) and trigger name, read and cleared by the Lua Check_Story_Flag.
struct AiFlag {
    Player player{};
    std::uint64_t planet{};
    std::string name; // upper-cased
    friend bool operator==(const AiFlag&, const AiFlag&) = default;
    friend auto operator<=>(const AiFlag&, const AiFlag&) = default;
};

struct EventState {
    std::string name; // restore is by event name (WST-61)
    bool triggered{}, active{}, disabled{};
    math::Fixed start{};                        // WST-21
    math::Fixed clock{}, clock_last{};          // elapsed accumulators (WST-12)
    bool tech_primed{};                         // STORY_TECH_LEVEL -1: first value seen
    std::int64_t tech_last{};                   // and the last level seen, to tell a change from a same-level notice
    bool idle_stamped{};                        // WST-17
    math::Fixed idle_stamp{};
};
// WST-32/34/35: the running count of an event that counts notices (battles won or lost, conquests, losses by type).
// One sparse row per event that has begun counting, sorted by (subplot, event). Saved only when a row exists, as a
// checkpoint tail after the AI flags, and folded into the digest only then, so a game that has counted nothing keeps its bytes.
// `values` is one slot for the battle and conquest events and one slot per listed type for STORY_DESTROY.
struct EventCounter {
    std::string subplot, event;
    std::vector<std::int64_t> values;
    friend bool operator==(const EventCounter&, const EventCounter&) = default;
    friend auto operator<=>(const EventCounter&, const EventCounter&) = default;
};
struct SubPlotState {
    std::string name;
    Player owner{};
    bool active{};
    std::vector<EventState> events;
};
// WST-108..110: one story line in the speech queue that every speech shares. Only the lines a story reward queues are kept
// here, in queue order; the presentation plays them (the front one first) and reports each one finished by its id.
struct SpeechLine {
    std::uint64_t line{}; // 1, 2, ... in the order the lines were queued
    Player owner{};       // the plot owner whose reward queued it
    std::string name;     // as the speech table writes it
    friend bool operator==(const SpeechLine&, const SpeechLine&) = default;
};
struct SpeechQueue {
    std::uint64_t issued{}; // the id of the last line queued
    std::uint64_t kills{};  // kills so far: a change tells the presentation to stop every speech it is playing (WST-74)
    std::vector<SpeechLine> lines;
    friend bool operator==(const SpeechQueue&, const SpeechQueue&) = default;
};
// WST-56: what a Lua event object (Get_Story_Plot(file).Get_Event(name)) changed in one event. Indices are
// 0-based (Event_Param1 = 0). The definitions stay as loaded; these rows are applied over them and travel in
// the checkpoint tail only when present (an unedited game has the old bytes).
struct EventEdit {
    std::string subplot; // the sub-plot file name as written
    std::string event;   // upper-cased event name
    std::map<std::uint32_t, std::vector<std::string>> event_params, reward_params;
    std::optional<std::string> reward_type, dialog;
    // Add_Dialog_Text, in order. Each line starts with `line:<text id>`; its arguments follow (story_plot_bindings.cpp).
    std::vector<std::string> dialog_text;
    friend bool operator==(const EventEdit&, const EventEdit&) = default;
};

// Everything the checkpoint keeps (WST-60..62); the definitions are rebuilt from data.
// NEW_POWER_FOR_ALL / REMOVE_POWER_FROM_ALL (WST-41): one player's explicit lock of a named ability of an object type.
struct AbilityTypeLock {
    Player player{};
    std::string type, ability; // upper-cased
    bool locked{};
    friend bool operator==(const AbilityTypeLock&, const AbilityTypeLock&) = default;
};

// WST-35: a tactical plot a STORY_SPACE_TACTICAL event asked for; the battle that is starting loads it for `owner`.
struct BattlePlot {
    Player owner{};
    std::string file; // upper-cased, as the event names it
    friend bool operator==(const BattlePlot&, const BattlePlot&) = default;
};
// WST-43 DISABLE_REINFORCEMENTS: whether a player may call in reinforcements. Player 0 is every player without a row of its own.
struct ReinforcementBlock {
    Player player{};
    bool blocked{};
    friend bool operator==(const ReinforcementBlock&, const ReinforcementBlock&) = default;
};
struct State {
    bool started{};   // the initial tech levels have been delivered
    std::vector<BattlePlot> battle_plots; // of the battle that runs now, in firing order
    math::Fixed now{};
    std::uint64_t sequence{}; // Triggered sequence, strictly increasing
    std::vector<SubPlotState> subplots;
    std::map<std::string, std::int64_t> flags; // upper-cased flag name -> value (WST-27)
    // WST-56 Lua edits, in order of first edit (saved with the state, campaign owner format 8).
    std::vector<EventEdit> edits;
    // TRIGGER_AI flags, sorted (saved with the state).
    std::vector<AiFlag> ai_flags;
    // Counting events in progress (WST-32/34/35), sorted (saved with the state).
    std::vector<EventCounter> counters;
    // The story's speech lines (WST-108..110), saved with the state.
    SpeechQueue speech;
    // Ability locks the plots set, sorted by (player, type, ability), saved with the state.
    std::vector<AbilityTypeLock> ability_locks;
    // DISABLE_RETREAT from a galactic plot (WST-43): players whose tactical retreat is off, ascending; saved with the state and
    // emptied when a battle loads.
    std::vector<Player> retreat_blocked;
    // DISABLE_REINFORCEMENTS (WST-43) and ENABLE_FOW (WST-42) of a galactic or a battle plot, saved with the state: rows sorted
    // by player, and whether the fog was last switched off (true) or on. A battle plot's own state starts without them and
    // holds only what it changed, which its campaign takes over when the battle ends.
    std::vector<ReinforcementBlock> reinforcement_blocks;
    std::optional<bool> fog_off;
    // WST-73: the full-screen movie whose end the story still waits for: the `sequence` of the START_MOVIE that asked for it, or 0.
    // The original has one such end, so a newer movie takes an unfinished one's place. Saved with the state.
    std::uint64_t movie{};
};

// One Lua request on a plot, as plain ordered data (ids are names, never pointers). `subplot` is the file name as
// written; `event` is needed by the event operations.
struct PlotCommand {
    enum class Op : std::uint8_t { activate, suspend, reset, event_param, reward_param, reward_type, dialog, add_dialog_text, clear_dialog_text };
    Op op{};
    std::string subplot, event;
    std::uint32_t index{};            // event_param / reward_param
    std::vector<std::string> values;  // the tokens, or the one name / text argument
    friend bool operator==(const PlotCommand&, const PlotCommand&) = default;
};

// A triggered event and its reward, ordered by `sequence`. Rewards the engine runs itself
// (WST-46 graph/flag rewards) are not listed. WST-20: this record exists after the triggered mark.
struct Triggered {
    std::uint64_t sequence{};
    Player owner{};
    std::string subplot, event, reward_type;
    std::array<std::vector<std::string>, token_slots_reward> reward_params;
    std::vector<std::string> reward_list;
    std::vector<std::string> reward_position; // WST-76
    std::string dialog, tag, variable;
    std::vector<std::string> dialog_text; // WST-56: the event's extra lines when it fired (a goal reads the live ones)
    std::int64_t chapter{};
    bool popup{true}, sound{true};
    bool remove_after_viewed{}; // resolved from authored Story_Tag, independently of Story_Incoming
    bool engine_applied{}; // a graph/flag reward the engine already ran (WST-46); consumers skip it
    std::string refusal; // non-empty: the reward is refused (land_battle_refusal) and must not run
    std::string outcome; // filled by the consumer that applied the record: "applied" or "refused: <reason>"
    friend bool operator==(const Triggered&, const Triggered&) = default;
};

// WST-20 (3): a triggered event of a sub-plot with an attached script asks the Lua story host to call the
// script's `Story_Event_Trigger(name)` before the reward record exists. `subplot` indexes definitions().
struct ScriptCall {
    std::size_t subplot{};
    std::string event; // authored spelling
    friend bool operator==(const ScriptCall&, const ScriptCall&) = default;
};

// What the host has not taken from the engine yet: a step without a story service (a battle holds the galaxy, or returns) leaves the
// rewards and script calls of its triggers to the next service, over a save too. `order`, `places` and `turns` are what the waiting
// rewards need to tell their notices in the original's order (WST-20). Saved beside the state, outside its digest.
struct Waiting {
    struct Place { // of one queued reward: its trigger's sequence and its place in the original's order
        std::uint64_t sequence{};
        std::vector<std::uint64_t> place;
        friend bool operator==(const Place&, const Place&) = default;
    };
    struct Turn { // an event (indices into definitions()) that came alive (`woke`) or stopped being alive while a reward waited
        std::uint64_t subplot{}, event{};
        std::vector<std::uint64_t> place;
        bool woke{};
        friend bool operator==(const Turn&, const Turn&) = default;
    };
    std::vector<Triggered> rewards;
    std::vector<ScriptCall> calls;
    std::uint64_t order{};
    std::vector<Place> places; // ascending sequence
    std::vector<Turn> turns;   // ascending (sub-plot, event), one event's in the order they happened
    [[nodiscard]] bool empty() const noexcept { return rewards.empty() && calls.empty(); }
    friend bool operator==(const Waiting&, const Waiting&) = default;
};

// WST-39: what STORY_CHECK_DESTROYED tests (Event_Param2; absent reads as `all`).
enum class Destruction : std::uint8_t { all, all_units, all_structures, all_spawners };
// The battle's answer: whether the player has nothing left of that kind (`spawner_type` only for `all_spawners`).
class ForceQuery {
public:
    virtual ~ForceQuery() = default;
    [[nodiscard]] virtual bool gone(Player player, Destruction what, std::string_view spawner_type) const = 0;
};

struct Config {
    // WST-14: outside solo and skirmish games only `Multiplayer` events are evaluated.
    bool solo{true};
    // WST-D1 (project, opt-in): a multiplayer game evaluates events without the flag too. Decided once at setup from agreed
    // inputs; solo games never read it.
    bool untagged_events_fire{false};
    // TRIGGER_AI names its faction and planet by text (Reward_Param2/3). Upper-cased faction -> its player (the lowest
    // player id of that faction, WST-91) and upper-cased planet name -> planet id. Empty: such a reward is diagnosed.
    std::map<std::string, Player> factions;
    std::map<std::string, std::uint64_t> planets;
    // WST-32/34: the Event_Param filters (FILTER_FRIENDLY_ONLY ...) are relative to the sub-plot's owning player. A pair
    // listed here is friendly (allied) or enemy; the same player is always friendly and any other pair is neutral.
    // The players never change side in stock data, so this is read once at install.
    enum class Relation : std::uint8_t { friendly, enemy };
    std::map<std::pair<Player, Player>, Relation> relations;
    // WST-108: the speech table (SpeechEvents.xml), upper-cased name -> the name as the table writes it. A name the table does
    // not hold is never queued.
    std::map<std::string, std::string> speech;
    // WST-34: the engine runs a tactical battle's own plot, not the galaxy's: STORY_TACTICAL_DESTROY keeps its tactical
    // meaning there (an object destroyed in the battle) and is not fed from the galaxy's removals.
    bool tactical_plot{};
    // WGT-31: what SET_SANDBOX_OBJECTIVES writes into the battle objectives plot, in order (its objective texts and the
    // faction its win objective waits for). Empty: no such plot is loaded and the reward does nothing.
    std::vector<PlotCommand> sandbox_objectives;
};

// WST-56/68: one event's extra dialog lines, as the goals of its dialog show them.
struct ExtraText {
    std::string subplot, event;
    std::vector<std::string> tokens; // EventEdit::dialog_text
    friend bool operator==(const ExtraText&, const ExtraText&) = default;
};

class Engine final {
public:
    [[nodiscard]] static core::Result<Engine> create(Config config, std::vector<PlotRecord> plots,
        std::vector<SubPlotDef> subplots);
    Engine(Engine&&) noexcept;
    Engine& operator=(Engine&&) noexcept;
    ~Engine();

    // WST-13/14: deliver one game notification. `player` names the dispatch target (only that
    // player's sub-plots), absence broadcasts. Evaluated: the elapsed notice (same as service), tech level (WST-33),
    // click and AI notifications (WST-37), finished speech (WST-109), battles won or lost (WST-35), conquest and its count
    // (WST-32), losses and the galaxy's tactical-destroy notice (WST-34). Other kinds have no evaluator yet and are ignored.
    [[nodiscard]] core::Result<void> notify(std::optional<Player> player, const Payload& payload);
    // WST-11: one story service. Sends the elapsed notice with the mode time, then polls the flag
    // events of every active sub-plot in table order.
    [[nodiscard]] core::Result<void> service(math::Fixed time_seconds, bool paused);
    // WST-39: asks every STORY_CHECK_DESTROYED event of a battle's own plot that can fire whether its faction's force is gone.
    // The battle is asked only for such an event. An unknown faction or keyword never fires.
    [[nodiscard]] core::Result<void> service_destroyed(const ForceQuery& battle);
    // #5857: the upper-cased component names STORY_CLICK_GUI events list (any sub-plot, owner or state, sorted). A HUD
    // raises a click only for a listed component, so campaigns whose plots never name a control add no commands.
    // The revision changes when a Lua edit of Event_Param1 can have changed the list.
    [[nodiscard]] std::vector<std::string> click_listeners() const;
    [[nodiscard]] std::uint64_t click_listener_revision() const noexcept;
    // WST-56/68: the events that hold extra dialog lines now, for the presentation. The revision changes when a Lua edit
    // changed the lines; a restore does not change it.
    [[nodiscard]] std::vector<ExtraText> extra_texts() const;
    [[nodiscard]] std::uint64_t extra_text_revision() const noexcept;
    // WST-108..110: the story speech queue. `kill_speech` empties it and returns the killed lines in queue order; the caller
    // sends each one's STORY_SPEECH_DONE (a TextNotice of kind speech_done) before it queues anything new. `queue_speech`
    // appends a line when the speech table holds the name (case-insensitive) and returns it; an unknown name queues nothing.
    // `finish_speech` removes the front line when it has this id and returns it; any other id changes nothing.
    [[nodiscard]] std::vector<SpeechLine> kill_speech();
    [[nodiscard]] std::optional<SpeechLine> queue_speech(Player owner, std::string_view name);
    [[nodiscard]] std::optional<SpeechLine> finish_speech(std::uint64_t line);
    [[nodiscard]] const SpeechQueue& speech() const noexcept;
    // WST-73: START_MOVIE number `sequence` plays; `finish_movie` is true once, for the movie the story waits for.
    void start_movie(std::uint64_t sequence);
    [[nodiscard]] bool finish_movie(std::uint64_t movie);
    [[nodiscard]] std::uint64_t movie() const noexcept; // 0 when none plays
    // The triggers since the last call, in order.
    [[nodiscard]] std::vector<Triggered> take_triggered();
    // WST-20: the original runs a reward inside its event, before the event wakes its dependants or arms itself again; here the
    // host applies the queued rewards later. Between these two calls (they nest) every notice is one that the reward of trigger
    // `sequence` raises, and only an event that was alive at that trigger or came alive while its reward runs hears it. A reward
    // whose notices the original sends later (INVADE_PLANET) is not bracketed. No reward runs at a save barrier.
    void begin_reward(std::uint64_t sequence);
    void end_reward();
    // The `sequence` of the newest trigger so far: a caller brackets a notice with it to know which triggers it caused.
    [[nodiscard]] std::uint64_t triggered_sequence() const noexcept;
    // The Lua callbacks the triggers since the last call asked for, in trigger order (WST-20 (3)).
    [[nodiscard]] std::vector<ScriptCall> take_script_calls();

    // WST-56/26: Lua Activate / Suspend / Reset on a sub-plot and the event edits. A sub-plot or event that is not
    // loaded, or an index outside the parameter slots, is refused without changing anything.
    [[nodiscard]] core::Result<void> apply(const PlotCommand& command);
    // WST-46: triggers one event as TRIGGER_EVENT does (a disabled event refuses: false). An unknown event is an error.
    [[nodiscard]] core::Result<bool> force_trigger(std::string_view subplot, std::string_view event);
    // WST-27/62: writes one entry of the flag table (the name is upper-cased), as SET_FLAG does without its events.
    void set_flag(std::string_view name, std::int64_t value);
    // WST-35: drop the battle's plot list (before a battle starts and when it has ended).
    void clear_battle_plots();
    // WST-43: a battle that loads empties the retreat list, before the plots hear that it starts.
    void clear_retreat_blocks();
    // WST-41: a lock a battle's plot set stays in the player's list.
    void set_ability_lock(AbilityTypeLock row);
    // WST-43: whether the plots keep `player` from reinforcing.
    [[nodiscard]] bool reinforcement_blocked(Player player) const noexcept;
    // WST-42/43: takes over what an ended battle's plot changed of the reinforcement blocks and the fog switch.
    void take_battle_switches(const State& battle);
    // WST-42: a land battle that loads turns the fog on again, and so does loading a save from the menu.
    void turn_fog_on();
    [[nodiscard]] bool has_subplot(std::string_view name) const;
    [[nodiscard]] bool has_event(std::string_view subplot, std::string_view event) const;
    // True when any loaded sub-plot, in any state, holds an event of this exact type name (definition-wide: a plot that
    // switches on later is still heard). The type of an event never changes after load.
    [[nodiscard]] bool has_event_type(std::string_view type) const;
    // WST-118: whether an armed STORY_DEPLOY (and, with `land_on`, STORY_LAND_ON) event whose reward is LINK_TACTICAL turns a
    // landing on `planet` into its story mission. `object` is the type a landing transport represents or the type of an object
    // it carries; nullopt asks for the planet alone. Every active plot is asked.
    [[nodiscard]] bool landing_blocked(std::string_view planet, std::optional<std::string_view> object, bool land_on) const;

    [[nodiscard]] const State& state() const noexcept;
    // The rewards and script calls nobody has taken yet, for a save.
    [[nodiscard]] Waiting waiting() const;
    [[nodiscard]] core::Result<void> restore(State state, Waiting waiting = {});
    // Hex digest of the saved state (not the story clock), recomputed only after a change.
    [[nodiscard]] const std::string& digest() const;
    [[nodiscard]] bool started() const noexcept;
    void mark_started() noexcept;

    [[nodiscard]] std::span<const PlotRecord> plots() const noexcept;
    [[nodiscard]] std::span<const SubPlotDef> definitions() const noexcept;
    // Events or rewards that exist in the data but never run: land and tactical types (refused with
    // land_battle_refusal) and types without an evaluator in this part. Loader drops are separate.
    [[nodiscard]] std::span<const Refusal> unavailable() const noexcept;
    // Engine-reward diagnostics (depth limits, unknown targets) in occurrence order.
    [[nodiscard]] std::span<const Refusal> diagnostics() const noexcept;

    [[nodiscard]] bool triggered(std::string_view subplot, std::string_view event) const;
    [[nodiscard]] bool active(std::string_view subplot, std::string_view event) const;
    [[nodiscard]] std::optional<std::int64_t> flag(std::string_view name) const;
    // TRIGGER_AI flags for the Lua Check_Story_Flag: a read, and the clear that a "reset" check asks for.
    [[nodiscard]] bool ai_flag(Player player, std::uint64_t planet, std::string_view name) const;
    void clear_ai_flag(Player player, std::uint64_t planet, std::string_view name);

    struct Impl;
private:
    explicit Engine(std::unique_ptr<Impl>) noexcept;
    std::unique_ptr<Impl> impl_;
};

// Upper-case ASCII copy (WST-04 names, WST-27 flags).
[[nodiscard]] std::string upper(std::string_view text);
// True for the event types the original recognises (WST-08, the shared name table).
[[nodiscard]] bool known_event_type(std::string_view type) noexcept;
// True for the event types that need a tactical mode (land_battle_refusal).
[[nodiscard]] bool tactical_event_type(std::string_view type) noexcept;
[[nodiscard]] bool tactical_reward_type(std::string_view reward) noexcept;
// WST-20/43: whether the notices of this reward are sent while it runs. INVADE_PLANET only queues its order: the landing comes later.
[[nodiscard]] bool reward_tells_at_once(std::string_view reward) noexcept;

} // namespace eawr::sim::galactic::story
