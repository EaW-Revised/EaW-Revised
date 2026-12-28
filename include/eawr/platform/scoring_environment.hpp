#pragma once

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"

#include <cstdint>
#include <iosfwd>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::platform {

// The command FogOfWar.Reveal_All(player) stages for the scoring host's owner: one argument, the player handle.
inline constexpr std::string_view scoring_reveal_all_command = "scoring-reveal-all";

// The seed of a scoring host's scheduler: the game's seed on a stream of its own, so the scoring script's draws differ from
// game to game, repeat in a replay, and never repeat the words another host draws for the same tick and instance id.
[[nodiscard]] constexpr std::uint64_t scoring_stream_seed(const std::uint64_t game_seed) noexcept {
    return game_seed ^ 0x73636f72696e6721ULL;
}

// The names every scoring host (the battle one and the campaign one) answers for the mounted scoring module.
// The original runs the scoring script in its normal game Lua environment, so a mod's Base_Definitions may
// find a declared object type by a variable name, keep GlobalValues and look a player up before any battle or
// campaign exists. The host supplies what differs (its handle kinds and id spaces). The environment keeps the
// GlobalValue registry the scoring script builds before a game registry exists; once the game's owner shares its
// registry (share(), L-55: one store for every script in the game) the environment reads that one and stages its
// writes for the owner to commit.
//
// Bound: Find_Object_Type, Find_Player, Get_Game_Mode, GlobalValue.Get, GlobalValue.Set, GameRandom, GameRandom.Get_Float,
// GameRandom.Free_Random; and, for a host that has a live
// battle (hosts_live_objects), Find_All_Objects_Of_Type and FogOfWar.Reveal_All.
// Inert (nil, never an error; presentation only): GUI_Component_Enable, GUI_Component_Visibility.
// Refused with a message that names the call (they return data the scoring phase has no host for): Find_First_Object,
// and Find_All_Objects_Of_Type for a host without a live battle. The scan does not count the refusals as bound.
// What a host knows that the environment does not: its declared types and its players.
class ScoringLookups {
public:
    // One Find_All_Objects_Of_Type request: every set field must hold (owner, original type, overlapping category
    // bits, overlapping property bits). A bit mask that is all ones means "no restriction" (RGC-112).
    struct ObjectFilter {
        std::optional<std::uint64_t> player;
        std::optional<std::uint64_t> type;
        std::uint64_t categories{~std::uint64_t{}};
        std::uint64_t properties{~std::uint64_t{}};
    };
    virtual ~ScoringLookups() = default;
    // A declared object type by its upper-case name: the id its type handle carries, nullopt when undeclared.
    [[nodiscard]] virtual std::optional<std::uint64_t> object_type(const std::string& upper) const = 0;
    // A player by its upper-case faction name.
    [[nodiscard]] virtual std::optional<std::uint64_t> player_by_faction(const std::string& upper) const = 0;
    // True when the host can list the battle's live objects and reveal fog; false (the default) keeps both refused.
    [[nodiscard]] virtual bool hosts_live_objects() const { return false; }
    // A category or property name (upper case) as its bit; nullopt when the data declares no such name.
    [[nodiscard]] virtual std::optional<std::uint64_t> category_bit(const std::string&) const { return std::nullopt; }
    [[nodiscard]] virtual std::optional<std::uint64_t> property_bit(const std::string&) const { return std::nullopt; }
    // The live objects that pass `filter`, ascending identity, and the number of rows visited (for the work charge);
    // nullopt when no battle view is available at this moment.
    [[nodiscard]] virtual std::optional<std::vector<std::uint64_t>> live_objects(
        const ObjectFilter&, std::uint64_t& visited) const {
        visited = 0;
        return std::nullopt;
    }
    // Called when an engine function of the original fails in the scoring script (a Find_All_Objects_Of_Type with no
    // usable filter): the debug build drops the whole script after such an error (L-60), so the host ends its instance.
    // A call the host merely lacks, or cannot answer in this phase, is not that error and does not call this.
    virtual void engine_function_failed() const noexcept {}
};

class ScoringEnvironment final {
public:
    using Globals = std::map<std::string, script::authoritative::Value>;
    struct Handles {
        std::uint32_t type_kind{};
        std::uint32_t player_kind{};
        std::uint32_t object_kind{};     // the handle kind of a live battle object (hosts_live_objects only)
        const ScoringLookups* lookups{}; // must outlive the scheduler
        // Find_Player("local"); nil when absent. A per-peer value: never part of a copy that feeds hashed sim state.
        std::optional<std::uint64_t> local_player;
        std::string mode;                          // Get_Game_Mode
    };

    ScoringEnvironment() = default;
    ScoringEnvironment(const ScoringEnvironment&) = delete;
    ScoringEnvironment& operator=(const ScoringEnvironment&) = delete;

    // Registers the bindings. The environment must outlive the scheduler (the bindings point at it).
    [[nodiscard]] core::Result<void> bind(script::authoritative::ScriptScheduler& scheduler, Handles handles);
    // GlobalValue.Set arrives as a staged command; the host hands it here after each service. Any other verb is false.
    [[nodiscard]] bool owns(const script::authoritative::ScriptCommand& command) const noexcept;
    [[nodiscard]] core::Result<void> apply(const script::authoritative::ScriptCommand& command);

    [[nodiscard]] const Globals& globals() const noexcept { return globals_; }
    [[nodiscard]] script::numeric::LuaNumber allow_ai_fog_reveal() const noexcept { return allow_ai_fog_reveal_; }

    // L-55: from now on GlobalValue.Get reads `reader` (after this environment's own staged writes) and apply() stages
    // instead of storing. The answer is the registry kept so far as writes in key order; the local registry empties.
    [[nodiscard]] core::Result<std::vector<script::authoritative::ScriptCommand>> share(script::authoritative::GlobalValueReader reader);
    [[nodiscard]] bool shared() const noexcept { return static_cast<bool>(shared_); }
    // The writes staged since the last take, in apply() order; the owner commits them.
    [[nodiscard]] std::vector<script::authoritative::ScriptCommand> take_writes();

    // The registry in the host's continuation text, and its checked read (nothing changes until replace()).
    // A shared environment keeps no registry, so it writes an empty one.
    void write(std::ostream& out) const;
    [[nodiscard]] static core::Result<Globals> read(std::istream& in, std::uint64_t byte_bound);
    void replace(Globals globals) { globals_ = std::move(globals); }

private:
    Globals globals_;
    script::authoritative::GlobalValueReader shared_;
    std::vector<script::authoritative::ScriptCommand> staged_;
    std::map<std::string, std::optional<script::authoritative::Value>> staged_values_; // read before shared_
    script::numeric::LuaNumber allow_ai_fog_reveal_{1}; // never an AI decision input
};

[[nodiscard]] std::string scoring_upper(std::string text);

// What a scoring host (battle or campaign end) does with a code the scheduler reports. A script's own faults never fail a
// battle start, a visit or the campaign end (L-60, FH-17); every other code, the host's own refusals included, keeps failing
// it. Allow-lists, so a code added later refuses until it is named here.
// Creating the scoring instance: the codes a script's own content raises (the module is absent or does not parse, its top
// level fails, a budget or quota is spent): reported, the battle runs without the scoring script.
[[nodiscard]] bool is_scoring_creation_fault(std::string_view code) noexcept;
// A diagnostic of a running service: the creation codes plus the script's own misuse of a host call (EAWR-SCRIPT-0210),
// a known engine API the host lacks (0215), a documented stand-in answer (0216) and a script warning (0217).
[[nodiscard]] bool is_scoring_script_report(std::string_view code) noexcept;

} // namespace eawr::platform
