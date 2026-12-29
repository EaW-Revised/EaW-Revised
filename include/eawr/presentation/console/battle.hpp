#pragma once

// DC-6 (#8373): the phase 1 battle commands of the debug console (skirmish and the tactical battles of a campaign), engine
// free. A command line becomes zero or more tactical debug commands (replay opcode 55, DC-4 #8372) or a local speed request;
// nothing here touches a session, a replay or a hash. The mode that hosts the console lends the facts (the local player,
// the selection, the cursor, the names) and submits what comes back through its normal command path.

#include "eawr/presentation/console/core.hpp"
#include "eawr/presentation/console/session.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/sim/tactical/motion.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::console {

// The commands `money spawn kill reveal damage ceasefire victory endbattle remove complete speed selected balance debug_ids`
// (verbs 100-109 of docs/registries/console-verbs.json; `speed`, `selected`, `balance` and `debug_ids` are local).
[[nodiscard]] const std::vector<Command>& battle_commands();

// One spawn command creates at most this many objects (the design's cap; a larger count is refused, not clamped).
inline constexpr std::int64_t spawn_count_cap = 50;
// A creation's script reference (DC-4): the console owns the highest instances of the reference namespace, so it never meets a
// Lua host's reference; the issuer's command sequence picks the block, which is why a sequence must stay below 2^20. In
// multiplayer each issuer has its own instance (#9058): two players' sequences run apart and can be equal.
inline constexpr std::uint64_t spawn_reference_instance = sim::tactical::console_spawn_instance;
// Whether a script reference was minted by a console spawn (its instance bits are the console's own); a unit carrying one is
// a debug creation on every peer, because the reference travels in the journalled order.
[[nodiscard]] constexpr bool is_console_spawn_identity(const std::uint64_t identity) noexcept {
    return (identity & sim::tactical::script_creation_namespace) != 0
        && ((identity & ~sim::tactical::script_creation_namespace) >> (20 + sim::tactical::script_reference_member_bits))
            > spawn_reference_instance - sim::tactical::console_spawn_issuer_limit;
}
inline constexpr std::uint64_t spawn_sequence_limit = sim::tactical::console_spawn_sequence_limit;
// The distance between two objects of one spawn, in world units.
inline constexpr std::int64_t spawn_spacing_units = 250;

struct BattlePlayer {
    sim::tactical::PlayerId id{};
    std::string faction; // the faction's own name; may be empty
    bool commandable{};
    std::string display{}; // the faction's name as the active mod's text database shows it; empty when it has none
    std::uint32_t team{};  // the slot's team (players of one team are allies)
    bool ai{};             // a commandable slot an AI plays (otherwise a human does)
    std::int64_t credits{-1}; // the slot's whole credits now; -1 when the host cannot say (a slot with no ledger)
};
struct BattleType {
    sim::tactical::TypeId id{};
    std::string name;
    bool spawnable{}; // an object the factory can create for a player (the host filters this; the sim refuses the rest)
    bool drawable{true}; // false: a spawn still runs, but the console says its base type is missing and it cannot be drawn
    std::string display{}; // the type's name as the active mod's text database shows it (Text_ID); empty when it has none
    bool creatable{true};  // the original creates an object for it; false: a spawn is refused and the console says why (RCC-031)
};
struct BattleUnit {
    sim::EntityId id{};
    std::string type_name; // the type's own id, shown beside the numeric id; the id is what the console takes
    std::string display{};   // the type's name as the active mod's text database shows it; empty when it has none
    sim::tactical::PlayerId owner{};
    int health_percent{-1}; // hull as a percentage of its maximum; -1 when the unit has no hull figure
};

// The next command sequence of an issuer: strictly increasing per issuer, as the session requires (the host's command sink owns it).
class SequenceSource {
public:
    virtual ~SequenceSource() = default;
    [[nodiscard]] virtual std::uint64_t next(sim::tactical::PlayerId issuer) = 0;
};

// `collision` (#12420): which collision shapes this screen draws. Draw only: the simulation, saves and replays never see it.
struct CollisionDraw {
    bool hull{};    // what a shot hits
    bool route{};   // what the movement planner keeps clear of
    bool parking{}; // space: the circle a group slot or an attack position keeps free
    [[nodiscard]] constexpr bool any() const noexcept { return hull || route || parking; }
    friend constexpr bool operator==(const CollisionDraw&, const CollisionDraw&) noexcept = default;
};
// `navmesh` (#12420): which layer of the land path grid this screen draws. Draw only, like `collision`.
struct NavmeshDraw {
    bool shown{};
    bool follow{};                       // the plain command: the last selected unit's class and radius, now and after every selection
    sim::EntityId unit{};                // else, not zero: the movement class and radius of this unit's squad
    std::string layer;                   // else this movement class (its name in the map's movement classes)
    sim::math::Fixed radius{};           // and this mover radius; zero shows the bare cells
    friend bool operator==(const NavmeshDraw&, const NavmeshDraw&) = default;
};

// What the hosting battle lends. Units must be what the local player can see (the fog-filtered snapshot).
struct BattleFacts {
    sim::tactical::PlayerId me{};
    std::uint32_t seat{};       // the local controller seat of a battle whose sides are shared; 0 in any other battle
    std::vector<BattlePlayer> players;
    std::string unnamed_label; // the host's localised label for a slot that names no faction
    PlayerWords words;         // the words of a slot's `AI, team 1` label
    std::vector<BattleType> types;
    std::vector<BattleUnit> units;
    std::vector<sim::EntityId> selection;
    std::optional<sim::math::Vec3> cursor;
    std::optional<sim::math::Vec3> camera;
    std::uint64_t tick{};       // the tick the commands are stamped for (the next open one)
    bool permitted{};           // the battle permits debug commands (the agreed setup)
    bool multiplayer{};         // other humans play this battle: `reveal` draws on this screen only and sends nothing (#10794)
    bool local_permitted{};     // multiplayer: the lobby host allowed cheats (also where `permitted` is not, as in a land battle)
    bool space{true};           // land skirmishes take money, complete, reveal, damage, ceasefire, endbattle and spawn
    bool debug_ids{};           // the debug ID viewer is switched on in this battle (#10137)
    CollisionDraw collision;    // the collision shapes this screen draws now
    bool navmesh{};             // this screen draws the land path grid now
    std::vector<std::string> navmesh_layers; // the map's movement classes, in its own order (empty in space)
    SequenceSource* sequences{};
    bool movement_host{};
    sim::tactical::SpaceMovementRules movement_rules{}, initial_movement{};
};

// The names a battle offers its commands: `me`, `p<N>` and the faction names; the spawnable types; the visible units.
class BattleNames final : public NameIndex {
public:
    explicit BattleNames(const BattleFacts& facts) : facts_(facts) {}
    [[nodiscard]] std::vector<Name> names(ArgumentType type) const override;
    [[nodiscard]] std::vector<std::uint64_t> selection(ArgumentType type) const override;
private:
    const BattleFacts& facts_;
};

struct BattleResult {
    std::string key;  // a TEXT_EAWR_CONSOLE_* key: the command's help key on success, an error key otherwise
    std::string text; // extra output (suggestions, a count)
    std::string listing; // `selected` and `balance`: one line per unit or slot (local, nothing is sent)
    std::vector<sim::tactical::PlayerCommand> commands; // debug commands to submit, in order
    std::optional<std::uint32_t> speed_rate; // `speed`: the requested logical frames per second (local, no command)
    std::optional<bool> debug_ids;           // `debug_ids`: the debug ID viewer's new state (local, no command)
    std::optional<CollisionDraw> collision;  // `collision`: the shapes to draw from now on (local, no command)
    std::optional<NavmeshDraw> navmesh;      // `navmesh`: the grid layer to draw from now on (local, no command)
    std::optional<bool> reveal;              // multiplayer `reveal`: this screen's new state (local, no command; #10794)
    bool refused{};
    friend bool operator==(const BattleResult&, const BattleResult&) = default;
};

// Runs one console line against a battle. Only the battle commands are known here; the core commands belong to the session.
[[nodiscard]] BattleResult execute_battle_line(std::string_view line, const BattleFacts& facts);

// DC-6 viewer attachment (#9035, #8991): what a mode that runs a battle lends the console. The mode fills the facts and
// takes the commands back through its normal command path (the one orders use: replay and multiplayer see them like any
// order); nothing here touches the session. A skirmish lends one, a battle inside a campaign can lend another the same way.
class BattleLink {
public:
    virtual ~BattleLink() = default;
    // This moment's facts, `sequences` included; false while no battle takes commands (loading, results, a replay, a
    // watched battle). `permitted` is the battle's ONE permission input: the agreed setup's debug-commands flag (replay
    // header tag 21; a single-player skirmish sets it, a multiplayer battle only when the host allowed it).
    [[nodiscard]] virtual bool facts(BattleFacts& out) = 0;
    // Queues the commands in order for the facts' tick; false when the path refused them (nothing is half queued).
    [[nodiscard]] virtual bool submit(std::vector<sim::tactical::PlayerCommand> commands) = 0;
    // `speed`: the requested logical frames per second (local pacing, or the shared request in multiplayer).
    [[nodiscard]] virtual bool set_speed(std::uint32_t rate) = 0;
    // The battle has used debug commands (its CHEATS marker).
    [[nodiscard]] virtual bool cheats_used() const = 0;
    // Multiplayer `reveal` (#10794): draws the whole battle on this screen only; false when the mode cannot.
    [[nodiscard]] virtual bool set_reveal(bool) { return false; }
    // `debug_ids`: switches the debug ID viewer of this battle (draw only); false when the mode has none.
    [[nodiscard]] virtual bool set_debug_ids(bool) { return false; }
    // `collision` and `navmesh` (#12420): what this screen draws from now on; false or nothing when the mode cannot draw it.
    [[nodiscard]] virtual bool set_collision_draw(const CollisionDraw&) { return false; }
    // The movement class it draws now: empty when off, and while `follow` waits for the first selected unit.
    [[nodiscard]] virtual std::optional<std::string> set_navmesh_draw(const NavmeshDraw&) { return std::nullopt; }
    // #9969: the reasons (plain text, oldest first) the battle gave since the last call for debug commands this player queued and
    // it did not apply. Submit only queues: a refusal arrives later, at the agreed tick, so the console reports it then.
    [[nodiscard]] virtual std::vector<std::string> take_refusals() { return {}; }
};

// The battle half of a ConsoleHost: a host whose running mode lends a BattleLink forwards these calls here. Facts are
// read again on each call, so names and the permission follow the battle.
class BattleConsole final {
public:
    explicit BattleConsole(BattleLink& link) : link_(link), names_(facts_) {}
    // False while the link has no battle; then none of the calls below offers anything.
    [[nodiscard]] bool active() const;
    [[nodiscard]] CheatStatus cheats() const;
    // The battle's names (refreshed): `me`, `p<N>`, factions, spawnable types, the visible units.
    [[nodiscard]] const NameIndex& names() const;
    // battle_commands() while a battle runs, else none.
    [[nodiscard]] const std::vector<Command>& commands() const;
    // Runs a battle line and submits what it queues; `host` gives the localised texts.
    [[nodiscard]] ConsoleHost::ModeOutcome run(std::string_view line, const ConsoleHost& host);
    // #9969: the battle's later refusals of queued commands (see BattleLink::take_refusals), as console lines.
    [[nodiscard]] std::vector<std::string> refusals(const ConsoleHost& host);

private:
    bool refresh() const;
    BattleLink& link_;
    mutable BattleFacts facts_;
    BattleNames names_;
};

} // namespace eawr::presentation::console
