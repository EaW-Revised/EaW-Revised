#include "eawr/sim/galactic/story_engine.hpp"

#include "checkpoint_fields_internal.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/sim/galactic/story_order.hpp"

#include <algorithm>
#include <tuple>
#include <charconv>
#include <memory>
#include <set>
#include <utility>

namespace eawr::sim::galactic::story {
namespace {
// The list stays sorted by (player, type, ability); a later write for the same row replaces the earlier one.
void put_ability_lock(std::vector<AbilityTypeLock>& locks, AbilityTypeLock row) {
    const auto key = [](const AbilityTypeLock& value) { return std::tie(value.player, value.type, value.ability); };
    const auto at = std::lower_bound(locks.begin(), locks.end(), row,
        [&](const auto& left, const auto& right) { return key(left) < key(right); });
    if (at != locks.end() && key(*at) == key(row)) at->locked = row.locked;
    else locks.insert(at, std::move(row));
}
// WST-43: one row per player, ascending. A row for every player (0) replaces all the others.
void put_reinforcement_block(std::vector<ReinforcementBlock>& blocks, const ReinforcementBlock row) {
    if (row.player == 0) blocks.clear();
    const auto at = std::lower_bound(blocks.begin(), blocks.end(), row.player,
        [](const auto& left, const Player player) { return left.player < player; });
    if (at != blocks.end() && at->player == row.player) at->blocked = row.blocked;
    else blocks.insert(at, row);
}
using math::Fixed;

core::Result<void> ok() { return core::Result<void>::success(); }
core::Diagnostic problem(std::string message) {
    core::Diagnostic error;
    error.code = std::string(diagnostic_codes::invalid_setup);
    error.message = "story engine: " + std::move(message);
    return error;
}
core::Result<void> invalid(std::string message) { return core::Result<void>::failure(problem(std::move(message))); }

bool one_of(std::string_view value, std::initializer_list<std::string_view> list) noexcept {
    return std::find(list.begin(), list.end(), value) != list.end();
}

// WST-08: the shared name table. Event types the original evaluates. STORY_POLITICAL_CONTROL has no
// evaluator (WST-32), STORY_BASE_DESTROYED and STORY_MISSION_FAILED are not names (WST-34).
constexpr std::string_view known_events[] = {
    "STORY_TRIGGER", "STORY_ELAPSED", "STORY_FLAG", "STORY_ENTER", "STORY_MOVE", "STORY_LAND_ON", "STORY_DEPLOY",
    "STORY_FLEET_BOUNCED", "STORY_INVASION_BOUNCED", "STORY_PLANET_DESTROYED", "STORY_CONQUER", "STORY_CONQUER_COUNT",
    "STORY_CONSTRUCT", "STORY_CONSTRUCT_LEVEL", "STORY_ACCUMULATE", "STORY_TECH_LEVEL", "STORY_BEGIN_ERA",
    "STORY_DESTROY", "STORY_TACTICAL_DESTROY", "STORY_DESTROY_BASE", "STORY_WIN_BATTLES", "STORY_LOSE_BATTLES",
    "STORY_RETREAT", "STORY_REINFORCE", "STORY_CAPTURE_HERO", "STORY_DEFEAT_HERO", "STORY_GARRISON_UNIT",
    "STORY_ATTACK_HARDPOINT", "STORY_SPACE_TACTICAL", "STORY_LAND_TACTICAL", "STORY_LOAD_TACTICAL_MAP",
    "STORY_VICTORY", "STORY_MISSION_LOST", "STORY_CORRUPTION_CHANGED", "STORY_CORRUPTION_INCREASED",
    "STORY_CORRUPTION_TACTICAL_COMPLETE", "STORY_CORRUPTION_TACTICAL_FAILED", "STORY_OPEN_CORRUPTION",
    "STORY_BUY_BLACK_MARKET", "STORY_GALACTIC_SABOTAGE", "STORY_AI_NOTIFICATION", "STORY_SPEECH_DONE",
    "STORY_GENERIC", "STORY_CLICK_GUI", "STORY_SELECT_PLANET", "STORY_ZOOM_INTO_PLANET", "STORY_ZOOM_OUT_PLANET",
    "STORY_SELECT_UNIT", "STORY_UNIT_ARRIVED", "STORY_FULL_STOP", "STORY_COMMAND_UNIT", "STORY_GUARD_UNIT",
    "STORY_UNIT_PROXIMITY", "STORY_FOG_OBJECT_REVEAL", "STORY_FOG_POSITION_REVEAL", "STORY_DIFFICULTY_LEVEL",
    "STORY_MOVIE_DONE", "STORY_OBJECTIVE_TIMEOUT", "STORY_CHECK_DESTROYED", "STORY_CAPTURE_STRUCTURE"};

// WST-40..49: every reward name the original dispatches (or recognises). A name outside the table
// resolves to no reward (WST-08).
constexpr std::string_view known_rewards[] = {
    "SPAWN_HERO", "UNIQUE_UNIT", "BUILDABLE_UNIT", "LOCK_UNIT", "DISABLE_BUILDABLE", "ENABLE_BUILDABLE", "REMOVE_UNIT",
    "DESTROY_OBJECT", "SET_HEALTH", "CHANGE_OWNER", "FORCE_RESPAWN",
    "CREDITS", "SET_TECH_LEVEL", "SET_MAX_TECH_LEVEL", "STATISTIC_CHANGE", "GIVE_BLACK_MARKET", "NEW_POWER_FOR_ALL",
    "REMOVE_POWER_FROM_ALL",
    "REVEAL_PLANET", "REVEAL_ALL_PLANETS", "ENABLE_GALACTIC_REVEAL", "SET_PLANET_VISIBILITY_LEVEL", "PLANET_FACTION",
    "SET_PLANET_RESTRICTED", "SET_PLANET_SPAWN", "SET_SPAWN", "DISABLE_SPAWN", "ENABLE_INVASION", "RESTRICT_AUTORESOLVE",
    "RESTRICT_CORRUPTION", "RESTRICT_SABOTAGE", "RESTRICT_BLACK_MARKET", "RESTRICT_ALL_ABILITIES", "REMOVE_CORRUPTION",
    "SABOTAGE_STRUCTURE", "ENABLE_SABOTAGE", "ENABLE_FLEET_COMBINE", "ENABLE_DIRECT_INVASION", "DISABLE_DIRECT_INVASION",
    "ENABLE_BOUNTY_COLLECTION", "DISABLE_BOUNTY_COLLECTION", "DISABLE_SPECIAL_STRUCTURE", "BOMBARD_DELAY",
    "DISABLE_AUTORESOLVE", "ENABLE_AUTORESOLVE", "ENABLE_OVERWHELMING_ODDS", "ENABLE_FOW",
    "MOVE_FLEET", "INVADE_PLANET", "FORCE_RETREAT", "DISABLE_RETREAT", "DISABLE_REINFORCEMENTS",
    "LINK_TACTICAL", "SET_TACTICAL_MAP", "SKIRMISH_RULES", "LOAD_CAMPAIGN",
    "VICTORY", "ENABLE_VICTORY", "ACTIVATE_RETRY_DIALOG", "USE_RETRY_DIALOG", "FINISHED_TUTORIAL",
    "TRIGGER_EVENT", "RESET_BRANCH", "DISABLE_BRANCH", "RESET_EVENT", "DISABLE_STORY_EVENT", "SET_FLAG",
    "INCREMENT_FLAG", "STORY_ELEMENT", "RANDOM_STORY", "PICK_PLANET",
    "ADD_OBJECTIVE", "REMOVE_OBJECTIVE", "OBJECTIVE_COMPLETE", "OBJECTIVE_FAILED", "UPDATE_OBJECTIVE",
    "REMOVE_ALL_OBJECTIVES", "ENABLE_OBJECTIVE_DISPLAY", "STORY_GOAL_COMPLETED", "REMOVE_STORY_GOAL",
    "SET_SANDBOX_OBJECTIVES",
    "MULTIMEDIA", "SCREEN_TEXT", "SPEECH", "COMMANDBAR_MOVIE", "STOP_COMMANDBAR_MOVIE", "START_MOVIE", "SFX",
    "DISABLE_MOVIES", "ENABLE_COMBAT_CINEMATIC", "ENABLE_CAMPAIGN_VICTORY_MOVIE", "START_CINEMATIC_MODE",
    "STOP_CINEMATIC_MODE",
    "FLASH_GUI", "FLASH_PLANET_GUI", "FLASH_PLANET", "FLASH_OBJECT", "FLASH_UNIT", "FLASH_TERRAIN",
    "FLASH_FLEET_WITH_UNIT", "FLASH_PRODUCTION_CHOICE", "FLASH_SPECIAL_ABILITY", "FLASH_ADVANCED_MAP_OBJECT",
    "DUAL_FLASH", "HIGHLIGHT_OBJECT", "HIDE_TUTORIAL_CURSOR", "HIDE_CURSOR_ON_CLICK", "FORCE_CLICK_GUI",
    "POSITION_CAMERA", "SCROLL_CAMERA", "SCROLL_LOCK", "ZOOM_IN", "ZOOM_OUT", "SELECT_PLANET",
    "LOCK_PLANET_SELECTION", "LOCK_CONTROLS", "SHOW_COMMAND_BAR", "HIDE_AUTORESOLVE", "RESET_GALACTIC_FILTERS",
    "SHOW_SPECIAL_SLOT", "SHOW_SMUGGLE_SLOT", "HIDE_SMUGGLE_SLOT", "SHOW_RAID_SLOT", "HIDE_RAID_SLOT",
    "SHOW_STEAL_SLOT", "HIDE_STEAL_SLOT", "ENABLE_GALACTIC_CORRUPTION_HOLOGRAM", "TUTORIAL_DIALOG",
    "TUTORIAL_PLAYER", "SET_ADVISOR", "PAUSE_GAME", "PAUSE_GALACTIC", "UNPAUSE_GALACTIC", "PAUSE_GALACTIC_GAME",
    "SWITCH_SIDES", "SWITCH_CONTROL", "TRIGGER_AI", "SET_WEATHER", "INFORMATION", "ENABLE_EVENT", "DISABLE_EVENT"};

enum class Kind : std::uint8_t { trigger, elapsed, flag, tech, click, open_corruption, ai_notification, speech_done, generic, black_market,
    sabotage, corruption_changed, corruption_complete, corruption_failed, victory, mission_lost, win, lose, conquer, conquer_count, destroy, destroy_base, defeat_hero,
    enter, move_hero, land_on, deploy, fleet_bounced, invasion_bounced, planet_destroyed, construct, construct_level, tactical_destroy, check_destroyed, select_planet, movie_done, space_tactical, accumulate, tactical, pending };

Kind kind_of(std::string_view type) noexcept {
    if (type == "STORY_TRIGGER") return Kind::trigger;
    if (type == "STORY_ELAPSED") return Kind::elapsed;
    if (type == "STORY_FLAG") return Kind::flag;
    if (type == "STORY_TECH_LEVEL") return Kind::tech;
    if (type == "STORY_OPEN_CORRUPTION") return Kind::open_corruption; // WGCH-121
    if (type == "STORY_CLICK_GUI") return Kind::click; // WST-37
    if (type == "STORY_AI_NOTIFICATION") return Kind::ai_notification; // WST-37, WST-55
    if (type == "STORY_SPEECH_DONE") return Kind::speech_done; // WST-109, WST-111
    if (type == "STORY_GENERIC") return Kind::generic; // WST-111
    if (type == "STORY_MOVIE_DONE") return Kind::movie_done; // WST-39, WST-73
    if (type == "STORY_BUY_BLACK_MARKET") return Kind::black_market;
    if (type == "STORY_GALACTIC_SABOTAGE") return Kind::sabotage;
    if (type == "STORY_CORRUPTION_CHANGED") return Kind::corruption_changed; // WST-112
    if (type == "STORY_CORRUPTION_TACTICAL_COMPLETE") return Kind::corruption_complete;
    if (type == "STORY_CORRUPTION_TACTICAL_FAILED") return Kind::corruption_failed;
    if (type == "STORY_VICTORY") return Kind::victory; // WST-115
    if (type == "STORY_MISSION_LOST") return Kind::mission_lost; // WST-35, WST-51
    if (type == "STORY_WIN_BATTLES") return Kind::win; // WST-35
    if (type == "STORY_LOSE_BATTLES") return Kind::lose;
    if (type == "STORY_CONQUER") return Kind::conquer; // WST-32
    if (type == "STORY_CONQUER_COUNT") return Kind::conquer_count;
    if (type == "STORY_DESTROY") return Kind::destroy; // WST-34
    if (type == "STORY_TACTICAL_DESTROY") return Kind::tactical_destroy; // WST-34; a battle's own plot refuses it (create)
    if (type == "STORY_DESTROY_BASE") return Kind::destroy_base;
    if (type == "STORY_DEFEAT_HERO") return Kind::defeat_hero; // WST-35
    if (type == "STORY_CONSTRUCT") return Kind::construct; // WST-33
    if (type == "STORY_CONSTRUCT_LEVEL") return Kind::construct_level;
    if (type == "STORY_ACCUMULATE") return Kind::accumulate; // WST-33
    if (type == "STORY_ENTER") return Kind::enter; // WST-31
    if (type == "STORY_MOVE") return Kind::move_hero;
    if (type == "STORY_FLEET_BOUNCED") return Kind::fleet_bounced;
    if (type == "STORY_INVASION_BOUNCED") return Kind::invasion_bounced;
    if (type == "STORY_PLANET_DESTROYED") return Kind::planet_destroyed;
    if (type == "STORY_LAND_ON") return Kind::land_on; // WST-31, WST-118
    if (type == "STORY_DEPLOY") return Kind::deploy;
    if (type == "STORY_SELECT_PLANET") return Kind::select_planet; // WST-38
    if (type == "STORY_SPACE_TACTICAL") return Kind::space_tactical; // WST-35
    if (tactical_event_type(type)) return Kind::tactical;
    return Kind::pending;
}

std::int64_t integer(const std::vector<std::string>& tokens, std::int64_t fallback) {
    if (tokens.empty()) return fallback;
    std::int64_t value{};
    const auto& text = tokens.front();
    const auto* begin = text.data();
    const auto* end = begin + text.size();
    if (begin != end && *begin == '+') ++begin;
    const auto [stop, error] = std::from_chars(begin, end, value);
    return error == std::errc{} && stop == end ? value : fallback;
}
Fixed seconds(const std::vector<std::string>& tokens) {
    if (tokens.empty()) return {};
    auto parsed = Fixed::from_decimal(tokens.front());
    return parsed ? parsed.value() : Fixed{};
}
std::string first(const std::vector<std::string>& tokens) { return tokens.empty() ? std::string{} : tokens.front(); }
// WST-102: the graph rewards read a number the way the C runtime's atoi reads text: an optional sign, then the digits up to
// the first other character (none: 0), held to the 32-bit range.
std::int64_t leading_integer(const std::vector<std::string>& tokens) noexcept {
    if (tokens.empty()) return 0;
    const std::string_view text = tokens.front();
    std::size_t at = 0;
    bool negative = false;
    if (at < text.size() && (text[at] == '+' || text[at] == '-')) negative = text[at++] == '-';
    std::int64_t value = 0;
    for (; at < text.size() && text[at] >= '0' && text[at] <= '9'; ++at)
        value = std::min<std::int64_t>(value * 10 + (text[at] - '0'), std::int64_t{1} << 31);
    return negative ? -value : std::min<std::int64_t>(value, (std::int64_t{1} << 31) - 1);
}

// WST-27 comparisons; the keyword is matched exactly (WST-08). Unknown or missing = greater-than,
// NOT_EQUAL_TO has no branch and never fires.
bool compare(std::int64_t flag, std::int64_t value, std::string_view keyword) noexcept {
    if (keyword == "LESS_THAN") return flag < value;
    if (keyword == "EQUAL_TO") return flag == value;
    if (keyword == "GREATER_THAN_EQUAL_TO") return flag >= value;
    if (keyword == "LESS_THAN_EQUAL_TO") return flag <= value;
    if (keyword == "NOT_EQUAL_TO") return false;
    return flag > value;
}

bool counting(Kind kind) noexcept {
    return kind == Kind::win || kind == Kind::lose || kind == Kind::conquer || kind == Kind::conquer_count || kind == Kind::destroy
        || kind == Kind::tactical_destroy || kind == Kind::construct || kind == Kind::defeat_hero;
}

// WST-08: the base-kind keyword is looked up exact-case; a spelling that is not in the table reads as the first value
// (ground), so `Land` and `LAND` are ground and any non-`SPACE` spelling is too. An absent parameter is not a keyword:
// it accepts either kind (unverified, WST-U16).
enum class Domain : std::uint8_t { ground, space, either };
Domain domain_of(const std::vector<std::string>& tokens) noexcept {
    if (tokens.empty()) return Domain::either;
    if (tokens.front() == "SPACE") return Domain::space;
    if (tokens.front() == "EITHER") return Domain::either;
    return Domain::ground;
}
bool domain_matches(Domain wanted, BaseKind notice) noexcept {
    return wanted == Domain::either || notice == BaseKind::either
        || (wanted == Domain::space) == (notice == BaseKind::space);
}

// WST-08, WST-32/34: relation filters, relative to the sub-plot's owning player. An absent or unknown keyword is the
// first value, no restriction.
enum class Relation : std::uint8_t { friendly, neutral, enemy };
bool filter_passes(const std::vector<std::string>& tokens, Relation relation) noexcept {
    if (tokens.empty()) return true;
    const auto& key = tokens.front();
    const bool f = relation == Relation::friendly, n = relation == Relation::neutral, e = relation == Relation::enemy;
    if (key == "FILTER_FRIENDLY_ONLY") return f;
    if (key == "FILTER_NEUTRAL_ONLY") return n;
    if (key == "FILTER_ENEMY_ONLY") return e;
    if (key == "FILTER_FRIENDLY_AND_NEUTRAL") return f || n;
    if (key == "FILTER_ENEMY_AND_NEUTRAL") return e || n;
    if (key == "FILTER_FRIENDLY_AND_ENEMY") return f || e;
    return true; // FILTER_NONE, or a spelling outside the table
}
// A planet list: empty accepts any planet, otherwise the notice's planet must be named (case-insensitive).
bool planet_listed(const std::vector<std::string>& tokens, std::string_view planet) {
    if (tokens.empty()) return true;
    const auto wanted = upper(planet);
    return std::any_of(tokens.begin(), tokens.end(), [&](const std::string& name) { return upper(name) == wanted; });
}

// WST-112: corruption kinds as keyword codes, not data values. The event's keyword (its second event parameter) is read
// through the shared name table, exact
// spelling (WST-08): absent is CORRUPTION_ANY, a spelling outside the corruption rows reads as the table's fallback 0. The
// session's corruption notices spell each kind with the CORRUPTION_ prefix.
constexpr int corruption_none = -1, corruption_any = 8;
int corruption_keyword(const std::vector<std::string>& tokens) noexcept {
    if (tokens.empty()) return corruption_any;
    constexpr std::pair<std::string_view, int> table[] = {{"CORRUPTION_NONE", corruption_none}, {"INTIMIDATION", 0}, {"PIRACY", 1},
        {"KIDNAPPING", 2}, {"RACKETEERING", 3}, {"CORRUPT_MILITIA", 4}, {"BRIBERY", 5}, {"BLACK_MARKET", 6}, {"BONDED_CITIZENS", 7},
        {"CORRUPTION_ANY", corruption_any}};
    for (const auto& [name, value] : table) if (tokens.front() == name) return value;
    return 0;
}
std::optional<int> corruption_notice_kind(std::string_view text) noexcept {
    constexpr std::string_view names[] = {"CORRUPTION_INTIMIDATION", "CORRUPTION_PIRACY", "CORRUPTION_KIDNAPPING",
        "CORRUPTION_RACKETEERING", "CORRUPTION_CORRUPT_MILITIA", "CORRUPTION_BRIBERY", "CORRUPTION_BLACK_MARKET",
        "CORRUPTION_BONDED_CITIZENS"};
    if (text == "CORRUPTION_NONE") return corruption_none;
    for (std::size_t i = 0; i < std::size(names); ++i) if (text == names[i]) return static_cast<int>(i);
    return std::nullopt;
}

struct Index {
    Kind kind{Kind::pending};
    bool declared_prereqs{};                        // WST-06: any group declared, even one emptied of names
    std::vector<std::vector<std::uint32_t>> groups; // resolved prerequisite events
    std::vector<std::uint32_t> dependants;          // in the sub-plot's walk order (WST-100)
};
} // namespace

std::string upper(std::string_view text) {
    std::string out(text);
    for (auto& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
bool known_event_type(std::string_view type) noexcept {
    return std::find(std::begin(known_events), std::end(known_events), type) != std::end(known_events);
}
bool tactical_event_type(std::string_view type) noexcept {
    return one_of(type, {"STORY_LAND_TACTICAL", "STORY_LOAD_TACTICAL_MAP",
        "STORY_MISSION_LOST", "STORY_SELECT_UNIT", "STORY_UNIT_ARRIVED",
        "STORY_FULL_STOP", "STORY_COMMAND_UNIT", "STORY_GUARD_UNIT", "STORY_UNIT_PROXIMITY",
        "STORY_FOG_OBJECT_REVEAL", "STORY_FOG_POSITION_REVEAL", "STORY_CAPTURE_STRUCTURE", "STORY_REINFORCE",
        "STORY_CAPTURE_HERO", "STORY_DEFEAT_HERO", "STORY_GARRISON_UNIT", "STORY_ATTACK_HARDPOINT",
        "STORY_OBJECTIVE_TIMEOUT", "STORY_CHECK_DESTROYED"});
}
// LINK_TACTICAL belongs to the session (WST-44, WST-116); SET_TACTICAL_MAP waits for land battles.
bool tactical_reward_type(std::string_view reward) noexcept { return reward == "SET_TACTICAL_MAP"; }
bool reward_tells_at_once(std::string_view reward) noexcept { return reward != "INVADE_PLANET"; }

struct Engine::Impl {
    Config config;
    std::vector<PlotRecord> plots;
    std::vector<SubPlotDef> defs;
    State state;
    std::vector<std::vector<Index>> index;
    std::vector<std::map<std::string, std::uint32_t>> by_name;
    // WST-99..101: the walk orders, the story's sub-plots and each sub-plot's events.
    std::vector<std::size_t> subplot_walk;
    std::vector<std::vector<std::uint32_t>> event_walk;
    std::vector<Triggered> queue;
    std::vector<ScriptCall> script_calls;
    std::vector<Refusal> unavailable, diagnostics;
    int reset_depth{};
    // WST-20: the place in the original's order of each queued reward record and of each event that came alive or stopped being
    // alive, and the places of the rewards that run now, the innermost last. The original runs a reward at its trigger, so the place
    // of what happens inside a reward is that reward's place and a number of its own. A record keeps its place however late it runs here.
    using Place = std::vector<std::uint64_t>;
    std::uint64_t order{};
    std::map<std::uint64_t, Place> record_order;                            // trigger sequence -> place
    struct Turn { Place place; bool woke{}; };
    std::map<std::pair<std::size_t, std::size_t>, std::vector<Turn>> turns; // event -> its turns
    std::vector<Place> running_rewards;
    std::map<std::pair<std::size_t, std::size_t>, EventDef> originals; // WST-56: an edited event as loaded
    mutable std::string digest_cache;
    mutable bool digest_dirty{true};
    std::uint64_t extra_text_revision{}; // bumped when a Lua edit changes an event's extra dialog lines
    std::uint64_t listener_revision{}; // bumped when an Event_Param edit can change which components the click events name

    void diagnose(std::size_t s, std::size_t e, std::string what, std::string reason) {
        diagnostics.push_back({defs[s].owner, defs[s].name, defs[s].events[e].name, std::move(what), std::move(reason), false});
    }
    [[nodiscard]] std::optional<std::uint32_t> find_event(std::size_t s, std::string_view name) const {
        const auto at = by_name[s].find(upper(name));
        if (at == by_name[s].end()) return std::nullopt;
        return at->second;
    }
    [[nodiscard]] bool eligible(std::size_t s, std::size_t e) const {
        return alive(s, e)
            && (config.solo || config.untagged_events_fire || defs[s].events[e].multiplayer) // WST-14, WST-D1
            && !woke_after_running_reward(s, e); // WST-20
    }
    void touch() noexcept { digest_dirty = true; }
    [[nodiscard]] bool alive(std::size_t s, std::size_t e) const {
        const auto& es = state.subplots[s].events[e];
        return state.subplots[s].active && es.active && !es.triggered && !es.disabled;
    }
    [[nodiscard]] Place next_place() {
        auto place = running_rewards.empty() ? Place{} : running_rewards.back();
        place.push_back(++order);
        return place;
    }
    // Whether the place comes after the whole of a reward, not before it or inside it.
    [[nodiscard]] static bool follows(const Place& place, const Place& reward) {
        const auto [at, own] = std::mismatch(place.begin(), place.end(), reward.begin(), reward.end());
        return own != reward.end() && at != place.end() && *at > *own;
    }
    // A turn while no reward waits is no news to any later one.
    void turn(std::size_t s, std::size_t e, const bool lives) { if (!record_order.empty()) turns[{s, e}].push_back({next_place(), lives}); }
    void woke(std::size_t s, std::size_t e) { turn(s, e, true); }
    // Whether the event was not alive yet when a reward that runs now was given: its first turn after that reward is a waking. One
    // that was alive then hears the reward, also when it has fired and armed itself again before the reward ran.
    [[nodiscard]] bool woke_after_running_reward(std::size_t s, std::size_t e) const {
        if (running_rewards.empty()) return false;
        const auto at = turns.find({s, e});
        return at != turns.end() && std::any_of(running_rewards.begin(), running_rewards.end(), [&](const Place& reward) {
            const Turn* next = nullptr;
            for (const auto& row : at->second) if (follows(row.place, reward) && (!next || row.place < next->place)) next = &row;
            return next && next->woke;
        });
    }
    // WST-32/34/35 counters (State::counters): sparse rows, sorted by (sub-plot, event).
    [[nodiscard]] std::vector<EventCounter>::iterator counter_at(std::size_t s, std::size_t e) {
        const std::pair<std::string_view, std::string_view> key{defs[s].name, defs[s].events[e].name};
        return std::lower_bound(state.counters.begin(), state.counters.end(), key,
            [](const EventCounter& row, const std::pair<std::string_view, std::string_view>& wanted) {
                return std::pair<std::string_view, std::string_view>{row.subplot, row.event} < wanted; });
    }
    // The event's running values; a row begins counting from `initial` and stays only until the event fires or resets.
    std::vector<std::int64_t>& counter(std::size_t s, std::size_t e, const std::vector<std::int64_t>& initial) {
        auto at = counter_at(s, e);
        if (at == state.counters.end() || at->subplot != defs[s].name || at->event != defs[s].events[e].name)
            at = state.counters.insert(at, EventCounter{defs[s].name, defs[s].events[e].name, initial});
        else if (at->values.size() != initial.size()) at->values = initial; // a Lua edit changed the type list
        touch();
        return at->values;
    }
    void drop_counter(std::size_t s, std::size_t e) {
        const auto at = counter_at(s, e);
        if (at == state.counters.end() || at->subplot != defs[s].name || at->event != defs[s].events[e].name) return;
        state.counters.erase(at);
        touch();
    }
    [[nodiscard]] Relation relation(Player owner, Player other) const {
        if (owner == other) return Relation::friendly;
        const auto at = config.relations.find({owner, other});
        if (at == config.relations.end()) return Relation::neutral;
        return at->second == Config::Relation::friendly ? Relation::friendly : Relation::enemy;
    }
    // One diagnostic per event and reason, however many notices reach it.
    void diagnose_once(std::size_t s, std::size_t e, const std::string& what, const std::string& reason) {
        for (const auto& row : diagnostics)
            if (row.subplot == defs[s].name && row.event == defs[s].events[e].name && row.what == what && row.reason == reason) return;
        diagnose(s, e, what, reason);
    }
    void reset_counters(EventState& es) const {
        es.clock = {}; es.clock_last = state.now; es.tech_primed = false; es.idle_stamped = false; es.idle_stamp = {};
    }
    // WST-22.
    void rearm(std::size_t s, std::size_t e) {
        touch();
        auto& es = state.subplots[s].events[e];
        es.triggered = false;
        reset_counters(es);
        drop_counter(s, e);
        if (index[s][e].kind == Kind::trigger) es.active = false; // fires again per activation by its prerequisites
        else { es.active = true; es.start = state.now; woke(s, e); }
    }
    // WST-26: a reset event is active again only when it has no prerequisites.
    void reset_event(std::size_t s, std::size_t e) {
        touch();
        auto& es = state.subplots[s].events[e];
        const bool was_alive = alive(s, e);
        es.triggered = false;
        reset_counters(es);
        drop_counter(s, e);
        es.active = !index[s][e].declared_prereqs;
        es.start = state.now;
        if (alive(s, e) != was_alive) turn(s, e, !was_alive);
    }
    void switch_event(std::size_t s, std::size_t e, bool disabled) {
        auto& es = state.subplots[s].events[e];
        const bool was_alive = alive(s, e);
        es.disabled = disabled;
        if (alive(s, e) != was_alive) turn(s, e, !was_alive);
    }

    // Sub-plot switch shared by STORY_ELEMENT and Lua Activate (WST-26): clocks of waiting elapsed events start now.
    void open_subplot(std::size_t target) {
        auto& sub = state.subplots[target];
        if (sub.active) return;
        sub.active = true; touch();
        for (std::size_t j = 0; j < sub.events.size(); ++j) woke(target, j);
        for (std::size_t j = 0; j < sub.events.size(); ++j)
            if (index[target][j].kind == Kind::elapsed && sub.events[j].active && !sub.events[j].triggered)
                reset_counters(sub.events[j]);
    }
    [[nodiscard]] std::optional<std::size_t> find_subplot(std::string_view name) const {
        for (std::size_t s = 0; s < defs.size(); ++s) if (defs[s].name == name) return s;
        return std::nullopt;
    }
    EventEdit& edit_row(std::size_t s, std::size_t e) {
        originals.emplace(std::pair{s, e}, defs[s].events[e]);
        for (auto& row : state.edits) if (row.subplot == defs[s].name && row.event == defs[s].events[e].name) return row;
        state.edits.push_back({defs[s].name, defs[s].events[e].name, {}, {}, {}, {}, {}});
        return state.edits.back();
    }
    core::Result<void> apply_edit(const EventEdit& row);
    // Refuses saved waiting rewards that this engine, whose last trigger was `triggered`, cannot have left.
    [[nodiscard]] core::Result<void> check_waiting(const Waiting& waiting, std::uint64_t triggered) const;
    core::Result<void> apply_command(const PlotCommand& command);
    void revert_edits() {
        for (const auto& [key, original] : originals) defs[key.first].events[key.second] = original;
        originals.clear();
        state.edits.clear();
    }

    core::Result<void> activate(std::size_t s, std::size_t e, int depth);
    core::Result<void> trigger(std::size_t s, std::size_t e, bool forced, int depth);
    core::Result<void> reward(std::size_t s, std::size_t e, int depth);
    core::Result<void> graph_reward(std::size_t s, std::size_t e, int depth, bool& handled);
    core::Result<void> dispatch_elapsed(Fixed time, bool paused);
    core::Result<void> dispatch_tech(std::optional<Player> player, std::int64_t level);
    core::Result<void> dispatch_click(std::optional<Player> player, std::string_view component, Kind kind = Kind::click);
    core::Result<void> dispatch_ai_notification(std::optional<Player> player, const TextNotice& notice);
    core::Result<void> dispatch_corruption(std::optional<Player> player, const CorruptionNotice& notice, Kind kind);
    core::Result<void> dispatch_select_planet(std::optional<Player> player, std::string_view planet);
    core::Result<void> dispatch_victory(std::optional<Player> player, const BattleNotice& notice);
    core::Result<void> dispatch_mission_lost(std::optional<Player> player, const BattleNotice& notice);
    // WST-32/34/35: `step(s, e)` decides whether one eligible event of the kind fires for the notice (and counts it).
    template <class Step> core::Result<void> dispatch_counting(std::optional<Player> player, Kind kind, Step&& step);
    core::Result<void> dispatch_battle(std::optional<Player> player, const BattleNotice& notice);
    core::Result<void> dispatch_conquest(std::optional<Player> player, const ConquestNotice& notice);
    core::Result<void> dispatch_conquest_count(std::optional<Player> player);
    core::Result<void> dispatch_loss(std::optional<Player> player, const LossNotice& notice);
    core::Result<void> dispatch_tactical_destroy(std::optional<Player> player, const TacticalNotice& notice);
    core::Result<void> dispatch_travel(std::optional<Player> player, const TravelNotice& notice);
    core::Result<void> dispatch_move(std::optional<Player> player, const TravelNotice& notice, Kind kind);
    core::Result<void> dispatch_economy(std::optional<Player> player, const EconomyNotice& notice);
    // WST-33/34: the per-type countdown of STORY_CONSTRUCT and STORY_DESTROY: the matched type of the list counts down from
    // its entry of the count list (a short list leaves the rest at one); true when that count reaches zero.
    bool count_down_type(std::size_t s, std::size_t e, const std::vector<std::string>& types, const std::vector<std::string>& counts,
        std::string_view type);
    core::Result<void> poll(Fixed time);
};

core::Result<void> Engine::Impl::activate(std::size_t s, std::size_t e, int depth) {
    auto& es = state.subplots[s].events[e];
    if (es.active || es.triggered) return ok(); // WST-21
    for (const auto& group : index[s][e].groups) { // WST-106: a group left empty by unknown names counts as met
        if (!std::all_of(group.begin(), group.end(), [&](std::uint32_t p) {
                return state.subplots[s].events[p].triggered; })) continue;
        touch();
        es.active = true; es.start = state.now;
        woke(s, e);
        if (index[s][e].kind == Kind::trigger) return trigger(s, e, false, depth); // recursive, same frame
        reset_counters(es); // elapsed clocks start on activation
        return ok();
    }
    return ok();
}

core::Result<void> Engine::Impl::trigger(std::size_t s, std::size_t e, bool forced, int depth) {
    auto& es = state.subplots[s].events[e];
    const auto& def = defs[s].events[e];
    if (es.disabled) return ok(); // WST-20 (1)
    if (index[s][e].kind == Kind::tactical) { // reached by TRIGGER_EVENT or a branch reset: still refused
        diagnose(s, e, def.type, std::string(land_battle_refusal));
        return ok();
    }
    if (def.inactive_delay > Fixed{} && !forced) { // (2) activity restarts the timer
        es.idle_stamp = state.now; es.idle_stamped = true; touch();
        return ok();
    }
    if (depth > max_trigger_depth) {
        diagnose(s, e, "trigger", "trigger chain exceeds the recursion limit of " + std::to_string(max_trigger_depth)
            + " (a TRIGGER_EVENT or prerequisite cycle in the data)");
        return ok();
    }
    // (3) The sub-plot Lua callback runs before the reward (WST-20, WST-55); the host takes the request.
    if (!defs[s].script.empty())
        script_calls.push_back({s, def.authored_name.empty() ? def.name : def.authored_name});
    if (alive(s, e)) turn(s, e, false);
    es.triggered = true; touch(); // (4)
    drop_counter(s, e); // a fired event counts no more (a perpetual one starts again from zero, WST-22)
    if (index[s][e].kind == Kind::space_tactical && !first(def.params[0]).empty()) // WST-35: the plot the starting battle loads
        {
        std::string_view file = def.params[0].front(); // trimmed, as the loader names the plot
        const auto space = [](char value) { return value == ' ' || value == '\t' || value == '\r' || value == '\n'; };
        while (!file.empty() && space(file.front())) file.remove_prefix(1);
        while (!file.empty() && space(file.back())) file.remove_suffix(1);
        state.battle_plots.push_back({defs[s].owner, upper(file)});
    }
    if (auto done = reward(s, e, depth); !done) return done; // (5)/(6)
    for (const auto dependant : index[s][e].dependants) // (7)
        if (auto done = activate(s, dependant, depth + 1); !done) return done;
    if (def.perpetual) rearm(s, e); // (8)
    return ok();
}

core::Result<void> Engine::Impl::reward(std::size_t s, std::size_t e, int depth) {
    const auto& def = defs[s].events[e];
    const auto known = std::find(std::begin(known_rewards), std::end(known_rewards), def.reward_type) != std::end(known_rewards);
    const bool rewarded = !def.reward_type.empty() && known; // WST-08: an unknown reward name is no reward
    if (!rewarded && def.dialog.empty()) return ok();
    Triggered record;
    record.sequence = ++state.sequence;
    record_order[record.sequence] = next_place();
    record.owner = defs[s].owner; record.subplot = defs[s].name; record.event = def.name;
    record.dialog = def.dialog; record.tag = def.tag; record.variable = def.variable;
    for (const auto& row : state.edits)
        if (row.subplot == defs[s].name && row.event == def.name) record.dialog_text = row.dialog_text;
    record.chapter = def.chapter; record.popup = def.popup; record.sound = def.sound;
    record.remove_after_viewed = !def.authored_tag_present.value_or(!def.tag.empty());
    if (rewarded) {
        record.reward_type = def.reward_type; record.reward_params = def.reward_params; record.reward_list = def.reward_list;
        record.reward_position = def.reward_position;
        if (tactical_reward_type(def.reward_type)) record.refusal = std::string(land_battle_refusal);
    }
    const auto at = queue.size();
    queue.push_back(std::move(record)); // the record precedes what the reward triggers (WST-20 order)
    if (!rewarded) return ok();
    bool handled{};
    if (auto done = graph_reward(s, e, depth, handled); !done) return done;
    queue[at].engine_applied = handled;
    return ok();
}

core::Result<void> Engine::Impl::graph_reward(std::size_t s, std::size_t e, int depth, bool& handled) {
    const auto& def = defs[s].events[e];
    const auto& type = def.reward_type;
    const auto& p = def.reward_params;
    handled = true;
    touch();
    if (type == "TRIGGER_EVENT") {
        // WST-103: the named event of every sub-plot that holds it, in the story's walk order; none named, nothing.
        if (p[0].empty()) { diagnose(s, e, type, "names no event: nothing happens"); return ok(); }
        bool found{};
        for (const auto other : subplot_walk) {
            const auto at = find_event(other, first(p[0]));
            if (!at) continue;
            found = true;
            if (auto done = trigger(other, *at, false, depth + 1); !done) return done;
        }
        if (!found) diagnose(s, e, type, "unknown event " + first(p[0]));
        return ok();
    }
    // WGT-31: the battle objectives plot takes the battle's objective texts and winner before the events that follow this one
    // in the same chain read them. Without that plot the original only logs.
    if (type == "SET_SANDBOX_OBJECTIVES") {
        if (config.sandbox_objectives.empty()) { diagnose(s, e, type, "no battle objectives plot is loaded: nothing happens"); return ok(); }
        for (const auto& command : config.sandbox_objectives)
            if (auto done = apply_command(command); !done) diagnose(s, e, type, done.error().message);
        return ok();
    }
    if (type == "RESET_EVENT") { // WST-104: the event of parameter 1, then each event of Reward_Param_List
        std::vector<std::string> names;
        if (!p[0].empty()) names.push_back(first(p[0]));
        names.insert(names.end(), def.reward_list.begin(), def.reward_list.end());
        for (const auto& name : names) {
            if (const auto at = find_event(s, name)) reset_event(s, *at);
            else diagnose(s, e, type, "unknown event " + name);
        }
        return ok();
    }
    if (type == "DISABLE_STORY_EVENT") { // WST-25; WST-102: both parameters or nothing
        if (p[0].empty() || p[1].empty()) { diagnose(s, e, type, "needs an event and a switch: nothing happens"); return ok(); }
        const bool disable = leading_integer(p[1]) != 0;
        const bool everywhere = leading_integer(p[2]) != 0;
        bool found{};
        for (const auto other : subplot_walk) {
            if (other != s && !everywhere) continue;
            if (const auto at = find_event(other, first(p[0]))) { switch_event(other, *at, disable); found = true; }
        }
        if (!found) diagnose(s, e, type, "unknown event " + first(p[0]));
        return ok();
    }
    if (type == "DISABLE_BRANCH" || type == "RESET_BRANCH") {
        // WST-105: branch members match the branch name exactly as written, and are visited in the sub-plot's walk order.
        const auto branch = first(p[0]);
        if (branch.empty() || (type == "DISABLE_BRANCH" && p[1].empty())) { // WST-102
            diagnose(s, e, type, type == "DISABLE_BRANCH" ? "needs a branch and a switch: nothing happens" : "names no branch: nothing happens");
            return ok();
        }
        std::vector<std::uint32_t> members;
        for (const auto j : event_walk[s])
            if (defs[s].events[j].branch == branch) members.push_back(j);
        if (type == "DISABLE_BRANCH") {
            const bool disable = leading_integer(p[1]) != 0;
            for (const auto j : members) switch_event(s, j, disable);
            return ok();
        }
        if (reset_depth >= max_branch_reset_depth) { // WST-24
            diagnose(s, e, type, "branch reset nesting limit reached");
            return ok();
        }
        struct Level {
            int& depth;
            explicit Level(int& d) : depth(d) { ++depth; }
            ~Level() { --depth; }
        } level(reset_depth);
        for (const auto j : members) reset_event(s, j);
        for (const auto j : members) if (auto done = activate(s, j, depth + 1); !done) return done;
        if (!p[1].empty()) {
            if (const auto at = find_event(s, first(p[1]))) return trigger(s, *at, false, depth + 1);
            diagnose(s, e, type, "unknown event " + first(p[1]));
        }
        return ok();
    }
    if (type == "SET_FLAG" || type == "INCREMENT_FLAG") { // WST-27; WST-102: a name and a value, or nothing
        if (p[0].empty() || p[1].empty()) { diagnose(s, e, type, "needs a flag and a value: nothing happens"); return ok(); }
        const auto value = leading_integer(p[1]);
        if (type == "SET_FLAG") { state.flags[upper(first(p[0]))] = value; return ok(); }
        const auto at = state.flags.find(upper(first(p[0])));
        if (at == state.flags.end()) { diagnose(s, e, type, "undefined flag " + first(p[0])); return ok(); }
        at->second += value;
        return ok();
    }
    if (type == "STORY_ELEMENT") { // WST-26: the sub-plot file named by parameter 1 with `.xml` appended
        const auto wanted = first(p[0]) + ".xml";
        std::optional<std::size_t> target;
        for (std::size_t other = 0; other < defs.size() && !target; ++other)
            if (defs[other].name == wanted && defs[other].owner == defs[s].owner) target = other;
        for (std::size_t other = 0; other < defs.size() && !target; ++other)
            if (defs[other].name == wanted) target = other;
        if (!target) { diagnose(s, e, type, "unknown sub-plot " + wanted); return ok(); }
        open_subplot(*target);
        return ok();
    }
    if (type == "TRIGGER_AI") { // the debug build's TRIGGER_AI reward (WST-49): parameter 1 the trigger, 2 the faction, 3 the planet (both optional here)
        const auto name = upper(first(p[0]));
        if (name.empty()) { diagnose(s, e, type, "names no trigger"); return ok(); } // the original needs parameters 1 and 2
        Player target = defs[s].owner;
        if (const auto faction = upper(first(p[1])); !faction.empty()) {
            const auto at = config.factions.find(faction);
            if (at == config.factions.end()) { diagnose(s, e, type, "no player of faction " + first(p[1])); return ok(); }
            target = at->second;
        }
        std::uint64_t planet{};
        if (const auto wanted = upper(first(p[2])); !wanted.empty()) {
            const auto at = config.planets.find(wanted);
            if (at == config.planets.end()) { diagnose(s, e, type, "unknown planet " + first(p[2])); return ok(); }
            planet = at->second;
        }
        const AiFlag flag{target, planet, name};
        const auto where = std::lower_bound(state.ai_flags.begin(), state.ai_flags.end(), flag);
        if (where == state.ai_flags.end() || *where != flag) state.ai_flags.insert(where, flag);
        return ok();
    }
    // WST-41: (1 type, 2 ability) for the plot owner: NEW_POWER unlocks the named ability of that type, REMOVE_POWER locks it;
    // both parameters or nothing. A type or ability that does not exist matches no unit later, as the original ignores it.
    if (type == "NEW_POWER_FOR_ALL" || type == "REMOVE_POWER_FROM_ALL") {
        if (first(p[0]).empty() || first(p[1]).empty()) { diagnose(s, e, type, "needs a type and an ability: nothing happens"); return ok(); }
        AbilityTypeLock row{defs[s].owner, upper(first(p[0])), upper(first(p[1])), type == "REMOVE_POWER_FROM_ALL"};
        put_ability_lock(state.ability_locks, std::move(row));
        return ok();
    }
    // WST-43: (1 faction, 2 on/off) from a galactic plot: the original keeps the faction on a list its retreat coordinators
    // read, and empties that list when a battle loads (clear_retreat_blocks). A battle's own plot changes its battle instead.
    if (type == "DISABLE_RETREAT" && !config.tactical_plot) {
        if (p[0].empty() || p[1].empty()) { diagnose(s, e, type, "needs a faction and a flag: nothing happens"); return ok(); }
        const auto at = config.factions.find(upper(first(p[0])));
        if (at == config.factions.end()) { diagnose(s, e, type, "no player of faction " + first(p[0])); return ok(); }
        auto& blocked = state.retreat_blocked;
        const auto row = std::lower_bound(blocked.begin(), blocked.end(), at->second);
        const bool present = row != blocked.end() && *row == at->second;
        if (leading_integer(p[1]) != 0) { if (!present) blocked.insert(row, at->second); }
        else if (present) blocked.erase(row);
        return ok();
    }
    // WST-43: (1 flag, 2 optional faction, none = every player). The original keeps the flag on the player until the reward runs
    // again, whichever mode ran it. A battle's own plot also changes its running battle (StoryBattleRuntime).
    if (type == "DISABLE_REINFORCEMENTS") {
        if (first(p[0]).empty()) { diagnose(s, e, type, "needs a flag: nothing happens"); return ok(); }
        ReinforcementBlock row{0, leading_integer(p[0]) != 0};
        if (const auto faction = upper(first(p[1])); !faction.empty()) {
            const auto at = config.factions.find(faction);
            if (at == config.factions.end()) { diagnose(s, e, type, "no player of faction " + first(p[1])); return ok(); }
            row.player = at->second;
        }
        put_reinforcement_block(state.reinforcement_blocks, row);
        return ok();
    }
    // WST-42: (1 flag, empty or 0 = off) one switch that stays until the reward runs again or a land battle loads.
    if (type == "ENABLE_FOW") {
        state.fog_off = leading_integer(p[0]) == 0;
        return ok();
    }
    handled = false; // everything else belongs to the owning service (part 2)
    return ok();
}

core::Result<void> Engine::Impl::dispatch_elapsed(Fixed time, bool paused) {
    for (const auto s : subplot_walk) {
        if (!state.subplots[s].active) continue;
        for (const auto e : event_walk[s]) {
            if (index[s][e].kind != Kind::elapsed || !eligible(s, e)) continue;
            auto& es = state.subplots[s].events[e];
            // WST-12: unpaused time only; time going backwards resynchronises without adding.
            const auto before = std::pair{es.clock, es.clock_last};
            if (time < es.clock_last) es.clock_last = time;
            else {
                if (!paused) es.clock = Fixed::from_raw(es.clock.raw() + (time.raw() - es.clock_last.raw()));
                es.clock_last = time;
            }
            if (before != std::pair{es.clock, es.clock_last}) touch();
            if (es.clock >= seconds(defs[s].events[e].params[0]))
                if (auto done = trigger(s, e, false, 0); !done) return done;
        }
    }
    return ok();
}

core::Result<void> Engine::Impl::dispatch_tech(std::optional<Player> player, std::int64_t level) {
    for (const auto s : subplot_walk) {
        if (!state.subplots[s].active || (player && defs[s].owner != *player)) continue; // WST-14
        for (const auto e : event_walk[s]) {
            if (index[s][e].kind != Kind::tech || !eligible(s, e)) continue;
            auto& es = state.subplots[s].events[e];
            const auto wanted = integer(defs[s].events[e].params[0], 0);
            if (wanted == -1) { // the first change after the first value seen; a same-level notice is no change
                if (!es.tech_primed) { es.tech_primed = true; es.tech_last = level; touch(); continue; }
                if (level == es.tech_last) continue;
                es.tech_last = level; touch();
            } else if (level < wanted) continue;
            if (auto done = trigger(s, e, false, 0); !done) return done;
        }
    }
    return ok();
}

// WST-37: a clicked component fires every STORY_CLICK_GUI event of the target player whose Event_Param1 list names it
// (case-insensitive). Each event follows the ordinary eligibility rules, so a spent one-shot event stays quiet. WST-111: the
// same string evaluator serves STORY_SPEECH_DONE (the finished speech's name), STORY_GENERIC, STORY_BUY_BLACK_MARKET (the
// item), STORY_GALACTIC_SABOTAGE (the structure type) and STORY_OPEN_CORRUPTION.
core::Result<void> Engine::Impl::dispatch_click(std::optional<Player> player, std::string_view component, const Kind kind) {
    const auto wanted = upper(std::string(component));
    for (const auto s : subplot_walk) {
        if (!state.subplots[s].active || (player && defs[s].owner != *player)) continue; // WST-14
        for (const auto e : event_walk[s]) {
            if (index[s][e].kind != kind || !eligible(s, e)) continue;
            const auto& names = defs[s].events[e].params[0];
            if (std::none_of(names.begin(), names.end(), [&](const std::string& name) { return upper(name) == wanted; })) continue;
            if (auto done = trigger(s, e, false, 0); !done) return done;
        }
    }
    return ok();
}

// WST-38: a selected planet fires the events whose planet list (Event_Param1) names it, an empty list every planet.
core::Result<void> Engine::Impl::dispatch_select_planet(std::optional<Player> player, std::string_view planet) {
    for (const auto s : subplot_walk) {
        if (!state.subplots[s].active || (player && defs[s].owner != *player)) continue; // WST-14
        for (const auto e : event_walk[s]) {
            if (index[s][e].kind != Kind::select_planet || !eligible(s, e)) continue;
            const auto& named = defs[s].events[e].params[0];
            if (!named.empty() && !planet_listed(named, planet)) continue;
            if (auto done = trigger(s, e, false, 0); !done) return done;
        }
    }
    return ok();
}

// WST-37/55: Lua Story_Event(name[, planet]) reaches every active sub-plot's STORY_AI_NOTIFICATION events (the debug
// build walks the sub-plots and dispatches synchronously, WST-55). Parameter 1 is the planet list; parameters 2..7 are all
// notification strings. The parameters are set in order, empty ones skipped, and setting any of them empties the planet list
// first, so a notification string after it drops the list. With a planet the list must be non-empty and name it, without one
// empty.
core::Result<void> Engine::Impl::dispatch_ai_notification(std::optional<Player> player, const TextNotice& notice) {
    for (const auto s : subplot_walk) {
        if (!state.subplots[s].active || (player && defs[s].owner != *player)) continue; // WST-14
        for (const auto e : event_walk[s]) {
            if (index[s][e].kind != Kind::ai_notification || !eligible(s, e)) continue;
            const auto& params = defs[s].events[e].params;
            std::vector<std::string> planets, texts;
            for (std::size_t slot = 0; slot < token_slots_event; ++slot) {
                if (params[slot].empty()) continue;
                planets.clear();
                for (const auto& value : params[slot]) (slot == 0 ? planets : texts).push_back(upper(value));
            }
            TextNotice wanted = notice;
            wanted.text = upper(notice.text);
            if (wanted.planet) wanted.planet = upper(*wanted.planet);
            if (!matches_ai(wanted, planets, texts)) continue;
            if (auto done = trigger(s, e, false, 0); !done) return done;
        }
    }
    return ok();
}

// WST-112: a corruption that took hold (or was removed, CORRUPTION_NONE) fires the events whose planet list (Event_Param1) names
// the planet and whose kind (Event_Param2) is the notice's, or CORRUPTION_ANY for any corruption but none. An empty planet list
// never fires. The tactical corruption missions' complete and failed notices use the same test.
core::Result<void> Engine::Impl::dispatch_corruption(std::optional<Player> player, const CorruptionNotice& notice, const Kind kind) {
    const auto value = corruption_notice_kind(notice.corruption);
    if (!value || notice.planet.empty()) return ok();
    for (const auto s : subplot_walk) {
        if (!state.subplots[s].active || (player && defs[s].owner != *player)) continue; // WST-14
        for (const auto e : event_walk[s]) {
            if (index[s][e].kind != kind || !eligible(s, e)) continue;
            const auto& params = defs[s].events[e].params;
            if (params[0].empty() || !planet_listed(params[0], notice.planet)) continue;
            const auto wanted = corruption_keyword(params[1]);
            if (*value != wanted && !(wanted == corruption_any && *value != corruption_none)) continue;
            if (auto done = trigger(s, e, false, 0); !done) return done;
        }
    }
    return ok();
}

// WST-115: STORY_VICTORY (Event_Param1 a faction) fires when that faction wins its mode's battle or game. A faction the
// story's faction table does not hold never fires.
// WST-35/51: a story mission's tactical plot that ended in another player's victory fires the events whose plot list names it.
core::Result<void> Engine::Impl::dispatch_mission_lost(std::optional<Player> player, const BattleNotice& notice) {
    const auto lost = upper(notice.plot);
    if (lost.empty()) return ok();
    for (const auto s : subplot_walk) {
        if (!state.subplots[s].active || (player && defs[s].owner != *player)) continue;
        for (const auto e : event_walk[s]) {
            if (index[s][e].kind != Kind::mission_lost || !eligible(s, e)) continue;
            const auto& named = defs[s].events[e].params[0];
            if (std::none_of(named.begin(), named.end(), [&](const auto& name) { return upper(name) == lost; })) continue;
            if (auto done = trigger(s, e, false, 0); !done) return done;
        }
    }
    return ok();
}

core::Result<void> Engine::Impl::dispatch_victory(std::optional<Player> player, const BattleNotice& notice) {
    const auto winner = upper(notice.faction);
    if (winner.empty()) return ok();
    for (const auto s : subplot_walk) {
        if (!state.subplots[s].active || (player && defs[s].owner != *player)) continue; // WST-14
        for (const auto e : event_walk[s]) {
            if (index[s][e].kind != Kind::victory || !eligible(s, e)) continue;
            const auto& named = defs[s].events[e].params[0];
            if (named.empty()) continue;
            const auto wanted = upper(named.front());
            if (wanted != winner || (!config.factions.empty() && !config.factions.contains(wanted))) continue;
            if (auto done = trigger(s, e, false, 0); !done) return done;
        }
    }
    return ok();
}

template <class Step>
core::Result<void> Engine::Impl::dispatch_counting(std::optional<Player> player, Kind kind, Step&& step) {
    for (const auto s : subplot_walk) {
        if (!state.subplots[s].active || (player && defs[s].owner != *player)) continue; // WST-14
        for (const auto e : event_walk[s]) {
            if (index[s][e].kind != kind || !eligible(s, e)) continue;
            if (!step(s, e)) continue;
            if (auto done = trigger(s, e, false, 0); !done) return done;
        }
    }
    return ok();
}

// WST-35: a battle result for a player. The notice kind picks the event type, the base kind (space or ground) must
// match, the count runs to Event_Param1 (default 1), and only then the planet list is read. The fleet-content test
// (Event_Param3: a content kind plus ship classes) needs per-side ship classes that the session does not supply yet:
// an event that lists classes is refused with a diagnostic and never matches (never a wrong match).
core::Result<void> Engine::Impl::dispatch_battle(std::optional<Player> player, const BattleNotice& notice) {
    if (notice.kind == Battle::victory) return dispatch_victory(player, notice);
    if (notice.kind == Battle::mission_lost) return dispatch_mission_lost(player, notice);
    if (notice.kind != Battle::won && notice.kind != Battle::lost) return ok(); // retreats wait for part 2
    return dispatch_counting(player, notice.kind == Battle::won ? Kind::win : Kind::lose, [&](std::size_t s, std::size_t e) {
        const auto& p = defs[s].events[e].params;
        if (!domain_matches(domain_of(p[1]), notice.base)) return false;
        if (std::any_of(p[2].begin(), p[2].end(), [](const std::string& token) { return token.starts_with("CLASS_"); })) {
            diagnose_once(s, e, defs[s].events[e].type, "the fleet-content filter lists ship classes but the session supplies no per-side class data yet: the event never matches");
            return false;
        }
        auto& values = counter(s, e, {0});
        ++values[0];
        if (values[0] < integer(p[0], 1)) return false;
        return planet_listed(p[3], notice.planet);
    });
}

// WST-32: a planet changing hands. The planet list (empty = any) and the owner filter (relative to the sub-plot's owner,
// applied to the new owner: unverified, WST-U16) must pass, then the countdown from Event_Param2 (default 1) runs down.
core::Result<void> Engine::Impl::dispatch_conquest(std::optional<Player> player, const ConquestNotice& notice) {
    return dispatch_counting(player, Kind::conquer, [&](std::size_t s, std::size_t e) {
        const auto& p = defs[s].events[e].params;
        if (!planet_listed(p[0], notice.planet) || !filter_passes(p[2], relation(defs[s].owner, notice.new_owner))) return false;
        auto& values = counter(s, e, {std::max<std::int64_t>(integer(p[1], 1), 1)});
        return --values[0] <= 0;
    });
}

// WST-32: every conquest adds one to every conquer-count event; no filter, no planet; it fires at Event_Param1.
core::Result<void> Engine::Impl::dispatch_conquest_count(std::optional<Player> player) {
    return dispatch_counting(player, Kind::conquer_count, [&](std::size_t s, std::size_t e) {
        auto& values = counter(s, e, {0});
        ++values[0];
        return values[0] >= integer(defs[s].events[e].params[0], 1);
    });
}

// WST-34: STORY_DESTROY counts the loss of a listed type down from its entry of the count list (a short list leaves the
// rest at one). With a planet list the loss must happen at a listed planet and the destroyed object's owner must pass
// the filter. STORY_DESTROY_BASE fires for a starbase lost at a listed planet (empty = any) of the listed base kind
// whose owner passes the filter.
// WST-35: STORY_DEFEAT_HERO counts the defeat of a listed hero type down from its entry of the count list (parameter 2, a
// short list leaves the rest at one); the owner filter (parameter 3) is relative to the plot's owner and applied to the
// defeated hero's owner. There is no planet list.
core::Result<void> Engine::Impl::dispatch_loss(std::optional<Player> player, const LossNotice& notice) {
    if (notice.kind == Loss::hero_defeat)
        return dispatch_counting(player, Kind::defeat_hero, [&](std::size_t s, std::size_t e) {
            const auto& p = defs[s].events[e].params;
            if (!filter_passes(p[2], relation(defs[s].owner, notice.object_owner))) return false;
            return count_down_type(s, e, p[0], p[1], notice.type);
        });
    if (notice.kind == Loss::destroy_base)
        return dispatch_counting(player, Kind::destroy_base, [&](std::size_t s, std::size_t e) {
            const auto& p = defs[s].events[e].params;
            return planet_listed(p[0], notice.planet) && domain_matches(domain_of(p[1]), notice.base)
                && filter_passes(p[2], relation(defs[s].owner, notice.object_owner));
        });
    return dispatch_counting(player, Kind::destroy, [&](std::size_t s, std::size_t e) {
        const auto& p = defs[s].events[e].params;
        const auto wanted = upper(notice.type);
        if (std::none_of(p[0].begin(), p[0].end(), [&](const std::string& type) { return upper(type) == wanted; })) return false;
        if (!p[1].empty() && (!planet_listed(p[1], notice.planet) || !filter_passes(p[3], relation(defs[s].owner, notice.object_owner)))) return false;
        return count_down_type(s, e, p[0], p[2], notice.type);
    });
}

// WST-34: STORY_TACTICAL_DESTROY shares STORY_DESTROY's reader and test but is a notice of its own, and it names no planet:
// an event with a planet list never matches it (the owner filter is read only beside a planet list, so it is not read either).
core::Result<void> Engine::Impl::dispatch_tactical_destroy(std::optional<Player> player, const TacticalNotice& notice) {
    return dispatch_counting(player, Kind::tactical_destroy, [&](std::size_t s, std::size_t e) {
        const auto& p = defs[s].events[e].params;
        return p[1].empty() && count_down_type(s, e, p[0], p[2], notice.type);
    });
}

bool Engine::Impl::count_down_type(std::size_t s, std::size_t e, const std::vector<std::string>& types,
    const std::vector<std::string>& counts, std::string_view type) {
    const auto wanted = upper(type);
    const auto hit = std::find_if(types.begin(), types.end(), [&](const std::string& listed) { return upper(listed) == wanted; });
    if (hit == types.end()) return false;
    std::vector<std::int64_t> initial;
    for (std::size_t i = 0; i < types.size(); ++i)
        initial.push_back(std::max<std::int64_t>(i < counts.size() ? integer(std::vector<std::string>{counts[i]}, 1) : 1, 1));
    auto& values = counter(s, e, initial);
    return --values[static_cast<std::size_t>(hit - types.begin())] <= 0;
}

// WST-33: a construction (STORY_CONSTRUCT) counts its type down from the count list, after the owner filter
// (Event_Param3, relative to the sub-plot's owner, applied to the planet's owner). A starbase also sends its base
// level (STORY_CONSTRUCT_LEVEL): the planet list (empty = any), a level at or above Event_Param2 (default 1) and a base
// kind that matches Event_Param3 (absent = either). Both notices reach every plot (RGC-91); ground base levels are not
// announced. A credit change (STORY_ACCUMULATE) carries the owning player's whole balance: it is compared with Event_Param1
// under the flag comparisons (Event_Param2, WST-27) and keeps no count.
core::Result<void> Engine::Impl::dispatch_economy(std::optional<Player> player, const EconomyNotice& notice) {
    if (notice.kind == Economy::credits)
        return dispatch_counting(player, Kind::accumulate, [&](std::size_t s, std::size_t e) {
            const auto& p = defs[s].events[e].params;
            return compare(notice.value, integer(p[0], 0), first(p[1]));
        });
    if (notice.kind == Economy::construct_level)
        return dispatch_counting(player, Kind::construct_level, [&](std::size_t s, std::size_t e) {
            const auto& p = defs[s].events[e].params;
            return planet_listed(p[0], notice.planet) && domain_matches(domain_of(p[2]), notice.base) && notice.value >= integer(p[1], 1);
        });
    return dispatch_counting(player, Kind::construct, [&](std::size_t s, std::size_t e) {
        const auto& p = defs[s].events[e].params;
        if (!filter_passes(p[2], relation(defs[s].owner, notice.object_owner))) return false;
        return count_down_type(s, e, p[0], p[1], notice.type);
    });
}

// WST-31: a fleet linking to a planet's orbit (STORY_ENTER), bounced off a planet (STORY_FLEET_BOUNCED) or a refused
// invasion (STORY_INVASION_BOUNCED) share one test. Without a planet list only stealth is read: the event fires unless the fleet
// is a stealth fleet and Event_Param5 does not allow stealth. With one: the planet must be named, the owner filter (Event_Param2,
// relative to the sub-plot's owner, applied to the fleet's owner), every required type (Event_Param3) inside the fleet,
// exclusive (Event_Param6: the unflattened member count equals the number of required types), and, with no required
// types, a stealth fleet passes only when Event_Param5 allows stealth. The orbit-type list (Event_Param4) and the raid
// flag (Event_Param7) need data the session does not supply: an event that uses them is refused with one diagnostic
// and never matches.
// WST-31: STORY_MOVE is sent once per hero (named or generic) in an arriving fleet or in its transports, STORY_DEPLOY once
// per hero that lands (WST-118): the hero list (Event_Param1) and the planet list (Event_Param2) both match, so an event that
// leaves either list empty never fires. There is no owner filter.
core::Result<void> Engine::Impl::dispatch_move(std::optional<Player> player, const TravelNotice& notice, const Kind kind) {
    return dispatch_counting(player, kind, [&](std::size_t s, std::size_t e) {
        const auto& p = defs[s].events[e].params;
        if (!notice.hero || p[1].empty() || !planet_listed(p[1], notice.planet)) return false;
        const auto hero = upper(*notice.hero);
        return std::any_of(p[0].begin(), p[0].end(), [&](const auto& name) { return upper(name) == hero; });
    });
}

core::Result<void> Engine::Impl::dispatch_travel(std::optional<Player> player, const TravelNotice& notice) {
    Kind kind{};
    switch (notice.kind) {
    case Travel::enter: kind = Kind::enter; break;
    case Travel::move_hero: return dispatch_move(player, notice, Kind::move_hero);
    case Travel::deploy_hero: return dispatch_move(player, notice, Kind::deploy); // WST-118
    case Travel::land: kind = Kind::land_on; break; // WST-118: the landing transport's fleet as the fleet
    case Travel::fleet_bounced: kind = Kind::fleet_bounced; break;
    case Travel::invasion_bounced: kind = Kind::invasion_bounced; break;
    case Travel::planet_destroyed: // WST-31: only the planet is tested; no fleet is involved, so the fleet parameters are not read
        return dispatch_counting(player, Kind::planet_destroyed, [&](std::size_t s, std::size_t e) {
            return planet_listed(defs[s].events[e].params[0], notice.planet);
        });
    default: return ok();
    }
    return dispatch_counting(player, kind, [&](std::size_t s, std::size_t e) {
        const auto& p = defs[s].events[e].params;
        const bool fleet = !notice.fleet.absent; // WGCH-134: with no fleet only the planet and the orbit list are read
        const bool seen = !fleet || !notice.fleet.stealth || integer(p[4], 0) != 0;
        if (p[0].empty()) return seen; // no planet list: nothing else is read
        if (!planet_listed(p[0], notice.planet) || (fleet && !filter_passes(p[1], relation(defs[s].owner, notice.fleet.owner)))) return false;
        if (!p[3].empty() || (fleet && integer(p[6], 0) != 0)) {
            diagnose_once(s, e, defs[s].events[e].type, "the orbit-type list or the raid flag needs data the session does not supply yet: the event never matches");
            return false;
        }
        if (!fleet) return true;
        std::vector<std::string> have;
        for (const auto& type : notice.fleet.types) have.push_back(upper(type));
        for (const auto& wanted : p[2])
            if (std::find(have.begin(), have.end(), upper(wanted)) == have.end()) return false;
        if (!p[2].empty() && integer(p[5], 0) != 0) {
            const auto direct = notice.fleet.direct_members ? notice.fleet.direct_members : notice.fleet.types.size();
            if (direct != p[2].size()) return false;
        }
        return !p[2].empty() || seen;
    });
}

core::Result<void> Engine::Impl::poll(Fixed time) {
    for (const auto s : subplot_walk) {
        if (!state.subplots[s].active) continue;
        for (const auto e : event_walk[s]) { // WST-17 inactivity triggers
            const auto& def = defs[s].events[e];
            if (!(def.inactive_delay > Fixed{}) || !eligible(s, e)) continue;
            auto& es = state.subplots[s].events[e];
            if (!es.idle_stamped) { es.idle_stamped = true; es.idle_stamp = time; touch(); continue; }
            if (time.raw() - es.idle_stamp.raw() >= def.inactive_delay.raw())
                if (auto done = trigger(s, e, true, 0); !done) return done;
        }
        for (const auto e : event_walk[s]) { // WST-15/27 flag polling
            if (index[s][e].kind != Kind::flag || !eligible(s, e)) continue;
            const auto& def = defs[s].events[e];
            const auto value = integer(def.params[1], 0);
            const auto keyword = first(def.params[2]);
            for (const auto& name : def.params[0]) { // WST-23: no triggered re-check between names
                const auto at = state.flags.find(upper(name));
                if (at == state.flags.end() || !compare(at->second, value, keyword)) continue;
                if (auto done = trigger(s, e, false, 0); !done) return done;
            }
        }
    }
    return ok();
}

core::Result<Engine> Engine::create(Config config, std::vector<PlotRecord> plots, std::vector<SubPlotDef> subplots) {
    auto impl = std::make_unique<Impl>();
    impl->config = config; impl->plots = std::move(plots); impl->defs = std::move(subplots);
    auto& defs = impl->defs;
    impl->index.resize(defs.size()); impl->by_name.resize(defs.size());
    impl->state.subplots.reserve(defs.size());
    for (std::size_t s = 0; s < defs.size(); ++s) {
        auto& sub = defs[s];
        SubPlotState saved;
        saved.name = sub.name; saved.owner = sub.owner; saved.active = sub.active;
        impl->index[s].resize(sub.events.size());
        for (std::uint32_t e = 0; e < sub.events.size(); ++e) {
            auto& def = sub.events[e];
            if (def.name.empty() || def.name != upper(def.name)) return core::Result<Engine>::failure(problem("event names are upper-case and non-empty (WST-04)"));
            if (!impl->by_name[s].emplace(def.name, e).second) // WST-04: a later definition replaces the earlier one
                return core::Result<Engine>::failure(problem("duplicate event " + def.name + " in " + sub.name));
            auto& kind = impl->index[s][e].kind;
            kind = kind_of(def.type);
            // WST-34: in a battle's own plot the event means an object destroyed in that battle, which no battle announces yet.
            if (config.tactical_plot && kind == Kind::tactical_destroy) kind = Kind::tactical;
            // WST-39: only a battle's own plot has a force to count.
            if (config.tactical_plot && def.type == "STORY_CHECK_DESTROYED") kind = Kind::check_destroyed;
            impl->index[s][e].declared_prereqs = !def.prereqs.empty();
            EventState es;
            es.name = def.name; es.active = def.prereqs.empty(); // WST-06
            saved.events.push_back(std::move(es));
        }
        impl->state.subplots.push_back(std::move(saved));
    }
    // WST-99/100: the sub-plots are keyed by their file names as written, the events of a sub-plot by their upper-cased
    // names (the loader passes them upper-cased, WST-04).
    const auto walk = [](const std::vector<std::uint32_t>& keys) {
        std::vector<std::size_t> order;
        if constexpr (event_order == EventOrder::table) order = table_walk_order(keys);
        std::vector<bool> placed(keys.size());
        for (const auto at : order) placed[at] = true;
        for (std::size_t i = 0; i < keys.size(); ++i) if (!placed[i]) order.push_back(i); // document order, or a key repeated by chance
        return order;
    };
    {
        std::vector<std::uint32_t> keys;
        for (const auto& sub : defs) keys.push_back(name_key(sub.name));
        impl->subplot_walk = walk(keys);
    }
    impl->event_walk.resize(defs.size());
    for (std::size_t s = 0; s < defs.size(); ++s) {
        std::vector<std::uint32_t> keys;
        for (const auto& def : defs[s].events) keys.push_back(name_key(def.name));
        for (const auto e : walk(keys)) impl->event_walk[s].push_back(static_cast<std::uint32_t>(e));
    }
    for (std::size_t s = 0; s < defs.size(); ++s) {
        for (std::uint32_t e = 0; e < defs[s].events.size(); ++e) {
            const auto& def = defs[s].events[e];
            auto& index = impl->index[s][e];
            for (const auto& group : def.prereqs) { // WST-06/07: names resolve inside the same sub-plot
                std::vector<std::uint32_t> resolved;
                for (const auto& name : group) {
                    const auto at = impl->by_name[s].find(upper(name));
                    if (at == impl->by_name[s].end()) {
                        impl->diagnose(s, e, "prereq", "unknown prerequisite " + name); // asserts and is skipped
                        continue;
                    }
                    resolved.push_back(at->second);
                }
                index.groups.push_back(std::move(resolved));
            }
            const auto never_fires = [&](std::string reason) {
                impl->unavailable.push_back({defs[s].owner, defs[s].name, def.name, def.type, std::move(reason), true});
            };
            if (index.kind == Kind::tactical)
                never_fires(std::string(land_battle_refusal));
            else if (index.kind == Kind::construct_level && !def.params[2].empty() && domain_of(def.params[2]) == Domain::ground)
                never_fires("evaluated, but only starbase completions send a base level: a ground base level is not announced yet and the event cannot fire");
            else if (index.kind == Kind::destroy_base && !def.params[1].empty() && domain_of(def.params[1]) == Domain::ground)
                never_fires("evaluated, but only a lost starbase is announced: a ground base is not and the event cannot fire");
            else if (index.kind == Kind::pending)
                never_fires("no evaluator yet (the story engine evaluates STORY_TRIGGER, STORY_ELAPSED, STORY_FLAG, STORY_TECH_LEVEL, STORY_CLICK_GUI, STORY_OPEN_CORRUPTION, STORY_AI_NOTIFICATION, STORY_SPEECH_DONE, STORY_GENERIC, STORY_BUY_BLACK_MARKET, STORY_GALACTIC_SABOTAGE, STORY_CORRUPTION_CHANGED, STORY_CORRUPTION_TACTICAL_COMPLETE, STORY_CORRUPTION_TACTICAL_FAILED, STORY_VICTORY, STORY_MISSION_LOST, STORY_WIN_BATTLES, STORY_LOSE_BATTLES, STORY_CONQUER, STORY_CONQUER_COUNT, STORY_DESTROY, STORY_TACTICAL_DESTROY, STORY_DESTROY_BASE, STORY_DEFEAT_HERO, STORY_ENTER, STORY_MOVE, STORY_FLEET_BOUNCED, STORY_INVASION_BOUNCED, STORY_PLANET_DESTROYED, STORY_MOVIE_DONE, STORY_SPACE_TACTICAL, STORY_CONSTRUCT, STORY_CONSTRUCT_LEVEL and STORY_ACCUMULATE)");
            if (tactical_reward_type(def.reward_type))
                impl->unavailable.push_back({defs[s].owner, defs[s].name, def.name, def.reward_type, std::string(land_battle_refusal), false});
            else if (!def.reward_type.empty() && std::find(std::begin(known_rewards), std::end(known_rewards), def.reward_type) == std::end(known_rewards))
                impl->unavailable.push_back({defs[s].owner, defs[s].name, def.name, def.reward_type, "unknown reward type: no reward (WST-08)", false});
        }
    }
    // WST-100: each event, in its sub-plot's walk order, joins the dependants of the events its prerequisites name (once).
    for (std::size_t s = 0; s < defs.size(); ++s)
        for (const auto e : impl->event_walk[s])
            for (const auto& group : impl->index[s][e].groups)
                for (const auto prereq : group) {
                    auto& dependants = impl->index[s][prereq].dependants;
                    if (std::find(dependants.begin(), dependants.end(), e) == dependants.end()) dependants.push_back(e);
                }
    return core::Result<Engine>::success(Engine(std::move(impl)));
}

Engine::Engine(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
Engine::Engine(Engine&&) noexcept = default;
Engine& Engine::operator=(Engine&&) noexcept = default;
Engine::~Engine() = default;

core::Result<void> Engine::notify(std::optional<Player> player, const Payload& payload) {
    if (const auto* elapsed = std::get_if<ElapsedNotice>(&payload)) return service(elapsed->time_seconds, elapsed->paused);
    if (const auto* economy = std::get_if<EconomyNotice>(&payload); economy && economy->kind == Economy::tech_level) // WST-33
        return impl_->dispatch_tech(player, economy->value);
    if (const auto* economy = std::get_if<EconomyNotice>(&payload);
        economy && (economy->kind == Economy::construct || economy->kind == Economy::construct_level || economy->kind == Economy::credits)) // WST-33
        return impl_->dispatch_economy(player, *economy);
    if (const auto* text = std::get_if<TextNotice>(&payload); text && text->kind == Text::open_corruption)
        return impl_->dispatch_click(player, text->text, Kind::open_corruption);
    if (const auto* text = std::get_if<TextNotice>(&payload); text && text->kind == Text::click_gui) // WST-37
        return impl_->dispatch_click(player, text->text);
    if (const auto* text = std::get_if<TextNotice>(&payload); text && text->kind == Text::ai_notification) // WST-37, WST-55
        return impl_->dispatch_ai_notification(player, *text);
    if (const auto* text = std::get_if<TextNotice>(&payload); text && text->kind == Text::speech_done) // WST-109
        return impl_->dispatch_click(player, text->text, Kind::speech_done);
    if (const auto* text = std::get_if<TextNotice>(&payload); text && text->kind == Text::generic) // WST-111
        return impl_->dispatch_click(player, text->text, Kind::generic);
    if (const auto* text = std::get_if<TextNotice>(&payload); text && text->kind == Text::black_market)
        return impl_->dispatch_click(player, text->text, Kind::black_market);
    if (const auto* text = std::get_if<TextNotice>(&payload); text && text->kind == Text::sabotage)
        return impl_->dispatch_click(player, text->text, Kind::sabotage);
    if (const auto* view = std::get_if<ViewNotice>(&payload); view && view->kind == View::select_planet) // WST-38
        return impl_->dispatch_select_planet(player, view->planet);
    if (const auto* corruption = std::get_if<CorruptionNotice>(&payload)) // WST-112
        return impl_->dispatch_corruption(player, *corruption, corruption->kind == Corruption::changed ? Kind::corruption_changed
            : corruption->kind == Corruption::complete ? Kind::corruption_complete : Kind::corruption_failed);
    if (const auto* battle = std::get_if<BattleNotice>(&payload)) return impl_->dispatch_battle(player, *battle); // WST-35
    if (const auto* conquest = std::get_if<ConquestNotice>(&payload)) return impl_->dispatch_conquest(player, *conquest); // WST-32
    if (std::holds_alternative<ConquestCountNotice>(payload)) return impl_->dispatch_conquest_count(player);
    if (std::holds_alternative<MovieDoneNotice>(payload)) // WST-39: no filter, no parameter
        return impl_->dispatch_counting(player, Kind::movie_done, [](std::size_t, std::size_t) { return true; });
    if (const auto* loss = std::get_if<LossNotice>(&payload)) return impl_->dispatch_loss(player, *loss); // WST-34
    if (const auto* tactical = std::get_if<TacticalNotice>(&payload); tactical && tactical->kind == Tactical::destroy)
        return impl_->dispatch_tactical_destroy(player, *tactical); // WST-34
    if (const auto* travel = std::get_if<TravelNotice>(&payload)) return impl_->dispatch_travel(player, *travel); // WST-31
    if (const auto* tactical = std::get_if<TacticalNotice>(&payload); tactical && tactical->kind == Tactical::space_started) {
        // WST-35: the planet matches one of parameter 2's names, or the list is empty. The original names no player.
        const auto planet = upper(tactical->planet);
        return impl_->dispatch_counting(player, Kind::space_tactical, [&](const std::size_t s, const std::size_t e) {
            const auto& wanted = impl_->defs[s].events[e].params[1];
            return std::all_of(wanted.begin(), wanted.end(), [](const auto& name) { return name.empty(); }) || std::any_of(wanted.begin(), wanted.end(), [&](const auto& name) { return upper(name) == planet; });
        });
    }
    return ok(); // WST-31, 36..39 evaluators arrive with the next batches; the walk names each seam
}

core::Result<void> Engine::service(Fixed time, bool paused) {
    auto& impl = *impl_;
    impl.state.now = time;
    if (auto done = impl.dispatch_elapsed(time, paused); !done) return done; // WST-11
    return impl.poll(time);
}

core::Result<void> Engine::service_destroyed(const ForceQuery& battle) {
    auto& impl = *impl_;
    return impl.dispatch_counting(std::nullopt, Kind::check_destroyed, [&](const std::size_t s, const std::size_t e) {
        const auto& p = impl.defs[s].events[e].params;
        const auto player = impl.config.factions.find(upper(first(p[0])));
        if (player == impl.config.factions.end()) return false;
        const auto keyword = first(p[1]);
        const auto what = keyword.empty() || keyword == "DESTROY_ALL" ? std::optional(Destruction::all)
            : keyword == "DESTROY_ALL_UNITS" ? std::optional(Destruction::all_units)
            : keyword == "DESTROY_ALL_STRUCTURES" ? std::optional(Destruction::all_structures)
            : keyword == "DESTROY_ALL_INDIGENOUS_SPAWNERS" ? std::optional(Destruction::all_spawners)
                                                           : std::nullopt;
        return what && battle.gone(player->second, *what, first(p[2]));
    });
}

std::uint64_t Engine::click_listener_revision() const noexcept { return impl_->listener_revision; }
std::vector<ExtraText> Engine::extra_texts() const {
    std::vector<ExtraText> result;
    for (const auto& row : impl_->state.edits)
        if (!row.dialog_text.empty()) result.push_back({row.subplot, row.event, row.dialog_text});
    return result;
}
std::uint64_t Engine::extra_text_revision() const noexcept { return impl_->extra_text_revision; }
// #5857: every component name a STORY_CLICK_GUI event of any sub-plot, owner or state lists. Definition-wide on purpose:
// a plot that switches on later must hear the click that comes after it, and the set then changes only by an edit.
std::vector<std::string> Engine::click_listeners() const {
    std::set<std::string> names;
    for (std::size_t s = 0; s < impl_->defs.size(); ++s)
        for (std::size_t e = 0; e < impl_->defs[s].events.size(); ++e)
            if (impl_->index[s][e].kind == Kind::click)
                for (const auto& name : impl_->defs[s].events[e].params[0]) names.insert(upper(name));
            else if (impl_->index[s][e].kind == Kind::select_planet)
                names.insert(std::string(select_planet_click));
            else if (impl_->index[s][e].kind == Kind::generic) // #10359, WST-140: the HUD's own generic names are raised as clicks
                for (const auto& name : impl_->defs[s].events[e].params[0])
                    for (const auto token : generic_clicks)
                        if (upper(name) == generic_click_name(token)) names.insert(std::string(token));
    return {names.begin(), names.end()};
}
// WST-74/108: a kill empties the queue, whether or not it held a line, and is counted so the presentation stops its own speech.
std::vector<SpeechLine> Engine::kill_speech() {
    auto& speech = impl_->state.speech;
    ++speech.kills;
    impl_->touch();
    return std::exchange(speech.lines, {});
}
std::optional<SpeechLine> Engine::queue_speech(const Player owner, const std::string_view name) {
    const auto known = impl_->config.speech.find(upper(name));
    if (known == impl_->config.speech.end()) return std::nullopt;
    auto& speech = impl_->state.speech;
    speech.lines.push_back({++speech.issued, owner, known->second});
    impl_->touch();
    return speech.lines.back();
}
// WST-109: only the front line plays, so only it can finish. A line that was killed meanwhile was already reported done.
std::optional<SpeechLine> Engine::finish_speech(const std::uint64_t line) {
    auto& lines = impl_->state.speech.lines;
    if (lines.empty() || lines.front().line != line) return std::nullopt;
    auto finished = std::move(lines.front());
    lines.erase(lines.begin());
    impl_->touch();
    return finished;
}
const SpeechQueue& Engine::speech() const noexcept { return impl_->state.speech; }
void Engine::start_movie(const std::uint64_t sequence) {
    impl_->state.movie = sequence;
    impl_->touch();
}
bool Engine::finish_movie(const std::uint64_t movie) {
    if (movie == 0 || impl_->state.movie != movie) return false;
    impl_->state.movie = 0;
    impl_->touch();
    return true;
}
std::uint64_t Engine::movie() const noexcept { return impl_->state.movie; }
// WST-46: the trigger TRIGGER_EVENT makes, for one event of one sub-plot: refused only when the event is disabled.
core::Result<bool> Engine::force_trigger(const std::string_view subplot, const std::string_view event) {
    const auto s = impl_->find_subplot(subplot);
    const auto e = s ? impl_->find_event(*s, event) : std::nullopt;
    if (!e) return core::Result<bool>::failure(problem("no event " + std::string(event) + " in " + std::string(subplot)));
    if (impl_->state.subplots[*s].events[*e].disabled) return core::Result<bool>::success(false);
    if (auto done = impl_->trigger(*s, *e, true, 0); !done) return core::Result<bool>::failure(done.error());
    return core::Result<bool>::success(true);
}
// WST-27/62: one flag table serves every story; a story mission's engine reads it at its start and hands it back at its end.
void Engine::set_flag(const std::string_view name, const std::int64_t value) {
    impl_->state.flags[upper(name)] = value;
    impl_->touch();
}
void Engine::clear_battle_plots() {
    if (impl_->state.battle_plots.empty()) return;
    impl_->state.battle_plots.clear();
    impl_->touch();
}
void Engine::clear_retreat_blocks() {
    if (impl_->state.retreat_blocked.empty()) return;
    impl_->state.retreat_blocked.clear();
    impl_->touch();
}
void Engine::set_ability_lock(AbilityTypeLock row) {
    put_ability_lock(impl_->state.ability_locks, std::move(row));
    impl_->touch();
}
bool Engine::reinforcement_blocked(const Player player) const noexcept {
    bool blocked = false;
    for (const auto& row : impl_->state.reinforcement_blocks) // ascending: the row for every player comes first
        if (row.player == 0 || row.player == player) blocked = row.blocked;
    return blocked;
}
void Engine::take_battle_switches(const State& battle) {
    if (battle.reinforcement_blocks.empty() && !battle.fog_off) return;
    for (const auto& row : battle.reinforcement_blocks) put_reinforcement_block(impl_->state.reinforcement_blocks, row);
    if (battle.fog_off) impl_->state.fog_off = battle.fog_off;
    impl_->touch();
}
void Engine::turn_fog_on() {
    if (!impl_->state.fog_off.value_or(false)) return;
    impl_->state.fog_off = false;
    impl_->touch();
}
std::vector<Triggered> Engine::take_triggered() {
    auto& impl = *impl_;
    if (impl.queue.empty() && impl.running_rewards.empty()) { // every reward has run: the order starts afresh
        impl.record_order.clear(); impl.turns.clear(); impl.order = 0;
    }
    return std::exchange(impl.queue, {});
}
void Engine::begin_reward(const std::uint64_t sequence) {
    const auto at = impl_->record_order.find(sequence);
    // A trigger of another engine instance (none in play) would hold nothing back.
    impl_->running_rewards.push_back(at == impl_->record_order.end() ? impl_->next_place() : at->second);
}
void Engine::end_reward() {
    if (!impl_->running_rewards.empty()) impl_->running_rewards.pop_back();
}
std::uint64_t Engine::triggered_sequence() const noexcept { return impl_->state.sequence; }
std::vector<ScriptCall> Engine::take_script_calls() { return std::exchange(impl_->script_calls, {}); }
const State& Engine::state() const noexcept { return impl_->state; }
Waiting Engine::waiting() const {
    const auto& impl = *impl_;
    Waiting out;
    out.rewards = impl.queue; out.calls = impl.script_calls; out.order = impl.order;
    for (const auto& [sequence, place] : impl.record_order) out.places.push_back({sequence, place});
    for (const auto& [event, rows] : impl.turns)
        for (const auto& row : rows) out.turns.push_back({event.first, event.second, row.place, row.woke});
    return out;
}
bool Engine::started() const noexcept { return impl_->state.started; }
void Engine::mark_started() noexcept { impl_->state.started = true; impl_->touch(); }
std::span<const PlotRecord> Engine::plots() const noexcept { return impl_->plots; }
std::span<const SubPlotDef> Engine::definitions() const noexcept { return impl_->defs; }
std::span<const Refusal> Engine::unavailable() const noexcept { return impl_->unavailable; }
std::span<const Refusal> Engine::diagnostics() const noexcept { return impl_->diagnostics; }

// Applies one saved edit row over the loaded definition of its event.
core::Result<void> Engine::Impl::apply_edit(const EventEdit& row) {
    const auto s = find_subplot(row.subplot);
    const auto e = s ? find_event(*s, row.event) : std::nullopt;
    if (!s || !e) return invalid("edit names an event that is not loaded: " + row.subplot + " " + row.event);
    for (const auto& [slot, tokens] : row.event_params) if (slot >= token_slots_event) return invalid("edit event parameter outside its slots");
    for (const auto& [slot, tokens] : row.reward_params) if (slot >= token_slots_reward) return invalid("edit reward parameter outside its slots");
    originals.emplace(std::pair{*s, static_cast<std::size_t>(*e)}, defs[*s].events[*e]);
    auto& def = defs[*s].events[*e];
    for (const auto& [slot, tokens] : row.event_params) def.params[slot] = tokens;
    if (!row.event_params.empty()) ++listener_revision;
    for (const auto& [slot, tokens] : row.reward_params) def.reward_params[slot] = tokens;
    if (row.reward_type) def.reward_type = *row.reward_type;
    if (row.dialog) def.dialog = *row.dialog;
    touch();
    return ok();
}

core::Result<void> Engine::apply(const PlotCommand& command) { return impl_->apply_command(command); }
core::Result<void> Engine::Impl::apply_command(const PlotCommand& command) {
    auto& impl = *this;
    const auto s = impl.find_subplot(command.subplot);
    if (!s) return invalid("Lua names a sub-plot that is not loaded: " + command.subplot);
    using Op = PlotCommand::Op;
    switch (command.op) {
    case Op::activate: impl.open_subplot(*s); return ok();
    case Op::suspend: impl.state.subplots[*s].active = false; impl.touch(); return ok();
    case Op::reset: // WST-26
        for (std::size_t e = 0; e < impl.defs[*s].events.size(); ++e) impl.reset_event(*s, e);
        impl.touch();
        return ok();
    default: break;
    }
    const auto e = impl.find_event(*s, command.event);
    if (!e) return invalid("Lua names an event that is not loaded: " + command.subplot + " " + command.event);
    if (command.op == Op::event_param && command.index >= token_slots_event) return invalid("event parameter index outside Event_Param1..7");
    if (command.op == Op::reward_param && command.index >= token_slots_reward) return invalid("reward parameter index outside Reward_Param1..14");
    auto& row = impl.edit_row(*s, *e);
    auto& def = impl.defs[*s].events[*e];
    const auto text = command.values.empty() ? std::string{} : command.values.front();
    switch (command.op) {
    case Op::event_param: // a counting event starts again from zero: its count or lists may have changed (WST-56)
        row.event_params[command.index] = command.values; def.params[command.index] = command.values; ++impl.listener_revision;
        impl.drop_counter(*s, *e);
        break;
    case Op::reward_param: row.reward_params[command.index] = command.values; def.reward_params[command.index] = command.values; break;
    case Op::reward_type: row.reward_type = text; def.reward_type = text; break;
    case Op::dialog: row.dialog = text; def.dialog = text; break;
    case Op::add_dialog_text:
        row.dialog_text.insert(row.dialog_text.end(), command.values.begin(), command.values.end());
        ++impl.extra_text_revision;
        break;
    case Op::clear_dialog_text: row.dialog_text.clear(); ++impl.extra_text_revision; break;
    default: break;
    }
    impl.touch();
    return ok();
}

bool Engine::landing_blocked(std::string_view planet, std::optional<std::string_view> object, const bool land_on) const {
    const auto& impl = *impl_;
    const auto listed = [&](const std::vector<std::string>& names, std::string_view name) {
        const auto wanted = upper(name);
        return std::any_of(names.begin(), names.end(), [&](const std::string& entry) { return upper(entry) == wanted; });
    };
    for (const auto s : impl.subplot_walk) {
        if (!impl.state.subplots[s].active) continue;
        for (const auto e : impl.event_walk[s]) {
            const auto kind = impl.index[s][e].kind;
            const auto& def = impl.defs[s].events[e];
            if ((kind != Kind::deploy && !(land_on && kind == Kind::land_on)) || !impl.eligible(s, e)
                || upper(def.reward_type) != "LINK_TACTICAL") continue;
            if (kind == Kind::land_on) { if (listed(def.params[0], planet)) return true; continue; }
            if (listed(def.params[1], planet) && (!object || listed(def.params[0], *object))) return true;
        }
    }
    return false;
}
bool Engine::has_event_type(std::string_view type) const {
    for (const auto& sub : impl_->defs)
        for (const auto& event : sub.events) if (event.type == type) return true;
    return false;
}
bool Engine::has_subplot(std::string_view name) const { return impl_->find_subplot(name).has_value(); }
bool Engine::has_event(std::string_view subplot, std::string_view event) const {
    const auto s = impl_->find_subplot(subplot);
    return s && impl_->find_event(*s, event);
}

core::Result<void> Engine::Impl::check_waiting(const Waiting& waiting, const std::uint64_t triggered) const {
    const auto known = [&](const std::uint64_t s, const std::uint64_t e) { return s < defs.size() && e < defs[s].events.size(); };
    const auto placed = [&](const Place& place) {
        return !place.empty() && std::all_of(place.begin(), place.end(), [&](const auto at) { return at && at <= waiting.order; });
    };
    std::uint64_t before = 0;
    for (const auto& row : waiting.places) {
        if (row.sequence <= before || row.sequence > triggered || !placed(row.place)) return invalid("saved reward places are not in trigger order");
        before = row.sequence;
    }
    before = 0;
    for (const auto& record : waiting.rewards) {
        if (record.sequence <= before) return invalid("saved waiting rewards are not in trigger order");
        before = record.sequence;
        if (!std::any_of(waiting.places.begin(), waiting.places.end(), [&](const auto& row) { return row.sequence == record.sequence; }))
            return invalid("a saved waiting reward has no place");
        const auto s = find_subplot(record.subplot);
        if (!s || !find_event(*s, record.event)) return invalid("a saved waiting reward names an event that is not loaded: " + record.subplot + " " + record.event);
    }
    for (std::size_t i = 0; i < waiting.turns.size(); ++i) {
        const auto& row = waiting.turns[i];
        if (!known(row.subplot, row.event) || !placed(row.place)) return invalid("a saved event turn is out of range");
        if (!i) continue;
        const auto& last = waiting.turns[i - 1];
        if (std::tuple{last.subplot, last.event, last.place.back()} >= std::tuple{row.subplot, row.event, row.place.back()})
            return invalid("saved event turns are not sorted and unique");
    }
    for (const auto& call : waiting.calls) if (call.subplot >= defs.size()) return invalid("a saved script call names a sub-plot that is not loaded");
    return ok();
}

core::Result<void> Engine::restore(State saved, Waiting waiting) {
    auto& impl = *impl_;
    if (saved.subplots.size() != impl.defs.size()) return invalid("saved sub-plot list differs from the loaded plots");
    for (std::size_t s = 0; s < saved.subplots.size(); ++s) {
        const auto& row = saved.subplots[s];
        if (row.name != impl.defs[s].name || row.owner != impl.defs[s].owner || row.events.size() != impl.defs[s].events.size())
            return invalid("saved sub-plot " + row.name + " differs from the loaded plots");
        for (std::size_t e = 0; e < row.events.size(); ++e)
            if (row.events[e].name != impl.defs[s].events[e].name)
                return invalid("saved event " + row.events[e].name + " differs from the loaded plots");
    }
    for (const auto& [name, value] : saved.flags) if (name != upper(name)) return invalid("saved flag name is not upper-case");
    if (!std::is_sorted(saved.ai_flags.begin(), saved.ai_flags.end()) ||
        std::adjacent_find(saved.ai_flags.begin(), saved.ai_flags.end()) != saved.ai_flags.end())
        return invalid("saved AI flags are not sorted and unique");
    for (const auto& flag : saved.ai_flags) if (flag.name != upper(flag.name)) return invalid("saved AI flag name is not upper-case");
    for (std::size_t i = 1; i < saved.ability_locks.size(); ++i) {
        const auto& before = saved.ability_locks[i - 1];
        const auto& row = saved.ability_locks[i];
        if (!(std::tie(before.player, before.type, before.ability) < std::tie(row.player, row.type, row.ability)))
            return invalid("saved ability locks are not sorted and unique");
    }
    if (!std::is_sorted(saved.retreat_blocked.begin(), saved.retreat_blocked.end())
        || std::adjacent_find(saved.retreat_blocked.begin(), saved.retreat_blocked.end()) != saved.retreat_blocked.end())
        return invalid("saved retreat blocks are not sorted and unique");
    for (std::size_t i = 1; i < saved.reinforcement_blocks.size(); ++i)
        if (saved.reinforcement_blocks[i].player <= saved.reinforcement_blocks[i - 1].player)
            return invalid("saved reinforcement blocks are not sorted and unique");
    for (std::size_t i = 0; i < saved.counters.size(); ++i) {
        const auto& row = saved.counters[i];
        // Sorted and unique on the key (sub-plot, event): a second row for one event would come back as stale state
        // after the first is dropped when the event fires or re-arms.
        if (i > 0 && !(std::pair{std::string_view(saved.counters[i - 1].subplot), std::string_view(saved.counters[i - 1].event)}
            < std::pair{std::string_view(row.subplot), std::string_view(row.event)}))
            return invalid("saved event counters are not sorted and unique by (sub-plot, event)");
        const auto s = impl.find_subplot(row.subplot);
        const auto e = s ? impl.find_event(*s, row.event) : std::nullopt;
        if (!e || !counting(impl.index[*s][*e].kind)) return invalid("saved event counter names an event that does not count: " + row.subplot + " " + row.event);
        if (row.values.empty() || row.values.size() > token_slots_event * 64) return invalid("saved event counter has no values");
    }
    if (auto checked = impl.check_waiting(waiting, saved.sequence); !checked) return checked;
    if (saved.movie > saved.sequence) return invalid("saved story movie was never asked for");
    std::uint64_t previous_line = 0;
    for (const auto& line : saved.speech.lines) {
        if (line.line <= previous_line || line.line > saved.speech.issued || line.name.empty())
            return invalid("saved speech lines need increasing ids up to the last one issued and a name");
        previous_line = line.line;
    }
    // Lua edits: the loaded definitions first, then the saved rows over them.
    // Transactional: a failing row puts the definitions, the originals and the edit rows back as they were.
    auto defs_backup = impl.defs;
    auto originals_backup = impl.originals;
    auto edits_backup = impl.state.edits;
    impl.revert_edits();
    auto edits = std::move(saved.edits);
    saved.edits.clear();
    for (const auto& row : edits) {
        if (auto applied = impl.apply_edit(row); !applied) {
            impl.defs = std::move(defs_backup);
            impl.originals = std::move(originals_backup);
            impl.state.edits = std::move(edits_backup);
            impl.touch();
            return applied;
        }
    }
    impl.state = std::move(saved);
    impl.state.edits = std::move(edits);
    impl.record_order.clear(); impl.turns.clear(); impl.running_rewards.clear();
    impl.queue = std::move(waiting.rewards); impl.script_calls = std::move(waiting.calls); impl.order = waiting.order;
    for (auto& row : waiting.places) impl.record_order.emplace(row.sequence, std::move(row.place));
    for (auto& row : waiting.turns) impl.turns[{static_cast<std::size_t>(row.subplot), static_cast<std::size_t>(row.event)}].push_back({std::move(row.place), row.woke});
    impl.reset_depth = 0; impl.touch();
    return ok();
}

const std::string& Engine::digest() const {
    if (impl_->digest_dirty) {
        using namespace checkpoint_detail;
        // Everything saved except the story clock, so peers whose event clocks diverged are caught; the digest is
        // recomputed only after something changed (a trigger, an activation, a flag, a moving clock).
        State kept = impl_->state;
        kept.now = {};
        Writer out;
        // v2 (campaign owner format 8): the Lua edits, AI flags, counters and speech queue are ordinary state fields.
        constexpr std::string_view domain = "eawr-story-engine-v2";
        out(std::string(domain), kept);
        impl_->digest_cache = core::sha256_hex(out.bytes);
        impl_->digest_dirty = false;
    }
    return impl_->digest_cache;
}

bool Engine::triggered(std::string_view subplot, std::string_view event) const {
    for (std::size_t s = 0; s < impl_->defs.size(); ++s) {
        if (impl_->defs[s].name != subplot) continue;
        if (const auto at = impl_->find_event(s, event)) return impl_->state.subplots[s].events[*at].triggered;
    }
    return false;
}
bool Engine::active(std::string_view subplot, std::string_view event) const {
    for (std::size_t s = 0; s < impl_->defs.size(); ++s) {
        if (impl_->defs[s].name != subplot) continue;
        if (const auto at = impl_->find_event(s, event)) return impl_->state.subplots[s].events[*at].active;
    }
    return false;
}
bool Engine::ai_flag(Player player, std::uint64_t planet, std::string_view name) const {
    const AiFlag key{player, planet, upper(name)};
    return std::binary_search(impl_->state.ai_flags.begin(), impl_->state.ai_flags.end(), key);
}
void Engine::clear_ai_flag(Player player, std::uint64_t planet, std::string_view name) {
    const AiFlag key{player, planet, upper(name)};
    auto& flags = impl_->state.ai_flags;
    const auto at = std::lower_bound(flags.begin(), flags.end(), key);
    if (at == flags.end() || *at != key) return;
    flags.erase(at);
    impl_->touch();
}
std::optional<std::int64_t> Engine::flag(std::string_view name) const {
    const auto at = impl_->state.flags.find(upper(name));
    if (at == impl_->state.flags.end()) return std::nullopt;
    return at->second;
}

} // namespace eawr::sim::galactic::story
