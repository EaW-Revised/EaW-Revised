#pragma once

// DC-5 (#8378): the phase 1 galaxy commands of the debug console (the galaxy map of a campaign), engine free. A command line
// becomes zero or more galactic commands (the debug envelope, session opcode 20, verbs 200 and 202-205 of
// docs/registries/console-verbs.json, or the shared speed order) or a draw-only reveal toggle; nothing here touches a
// session, a replay or a hash. The mode that hosts the console lends the facts (the local player, the selection, the names)
// and submits what comes back through its normal order path, so replay and multiplayer see the commands like any order.

#include "eawr/presentation/console/core.hpp"
#include "eawr/presentation/console/session.hpp"
#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/types.hpp"
#include "eawr/sim/math/fixed.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::console {

// The commands `money spawn kill owner tech selected speed reveal debug_ids` (`conquer` is owner's alias).
[[nodiscard]] const std::vector<Command>& galaxy_commands();

// `money` takes at most this many credits either way in one command.
inline constexpr std::int64_t galaxy_money_cap = 1'000'000'000;
// `kill` removes at most this many fleets or objects in one command (one envelope each).
inline constexpr std::size_t galaxy_kill_cap = 50;

struct GalaxyPlayer {
    sim::galactic::PlayerId id{};
    std::string faction; // the faction's own name; may be empty
    std::int64_t tech{}; // the current tech level (`tech` with no level adds one)
    bool ai{};           // an AI plays the player (otherwise a human does)
    std::int64_t credits{-1}; // the player's whole credits now; -1 when the host cannot say
    std::optional<std::int64_t> maximum_tech{}; // the player's own maximum tech level; empty when the host cannot say
};
struct GalaxyPlanet {
    sim::galactic::PlanetId id{};
    std::string name;
};
struct GalaxyType {
    sim::galactic::TypeId id{};
    std::string name; // a type the campaign's creation inputs know (the host filters; the executor refuses the rest)
};
struct GalaxyObject {
    sim::EntityId id{};
    std::string name; // shown beside the numeric id (the owner's faction); the id is what the console takes
    std::optional<sim::galactic::PlanetId> planet{}; // the planet it orbits; none on the way between two
    std::uint32_t members{};                         // its units; 0 when the local player does not know the count
};

// What the hosting galaxy lends. Objects must be what the local player can see (the fog-filtered snapshot).
struct GalaxyFacts {
    sim::galactic::PlayerId me{};
    std::vector<GalaxyPlayer> players;
    std::vector<GalaxyPlanet> planets;
    std::vector<GalaxyType> types;
    std::vector<GalaxyObject> objects;      // visible fleets
    std::vector<sim::EntityId> selection;   // selected fleets
    std::optional<sim::galactic::PlanetId> here; // the selected planet
    bool permitted{};                       // the agreed setup permits debug commands (DC-3: flag or a single local human)
    bool reveal{};                          // the draw-only reveal is on
    bool debug_ids{};                       // the debug ID viewer is switched on on this galaxy map (#10137)
    std::string empty_faction_label{"Empty"};
    PlayerWords words;                      // the words of a player's label and of the balance listing
    bool victory_pending{};                 // a winner is already pending
    std::int64_t maximum_tech{5};           // #10793: the highest tech level this galaxy supports
};

// The names a galaxy offers its commands: `me`, `p<N>` and the faction names; `here` and the planets; the creatable types;
// the visible fleets.
class GalaxyNames final : public NameIndex {
public:
    explicit GalaxyNames(const GalaxyFacts& facts) : facts_(facts) {}
    [[nodiscard]] std::vector<Name> names(ArgumentType type) const override;
    [[nodiscard]] std::vector<std::uint64_t> selection(ArgumentType type) const override;
private:
    const GalaxyFacts& facts_;
};

struct GalaxyResult {
    std::string key;  // a TEXT_EAWR_CONSOLE_* key: the command's help key on success, an error key otherwise
    std::string text; // extra output (suggestions, a summary)
    std::string listing; // `balance`: one line per player; `selected`: one per fleet (local, nothing is sent)
    std::vector<sim::galactic::CommandPayload> commands; // galactic commands to submit, in order
    std::optional<sim::math::Fixed> speed;               // `speed`: the strategic factor (the shared speed order)
    std::optional<bool> reveal;                          // `reveal`: the draw-only reveal's new state
    std::optional<bool> debug_ids;                       // `debug_ids`: the debug ID viewer's new state
    bool refused{};
    friend bool operator==(const GalaxyResult&, const GalaxyResult&) = default;
};

// Runs one console line against the galaxy. Only the galaxy commands are known here; the core commands belong to the session.
[[nodiscard]] GalaxyResult execute_galaxy_line(std::string_view line, const GalaxyFacts& facts);

// What the galaxy mode lends the console.
class GalaxyLink {
public:
    virtual ~GalaxyLink() = default;
    // This moment's facts; false while the galaxy takes no commands (loading, a battle on screen, a replay).
    [[nodiscard]] virtual bool facts(GalaxyFacts& out) = 0;
    // Queues the commands in order as the local seat's orders; false when the path refused them.
    [[nodiscard]] virtual bool submit(std::vector<sim::galactic::CommandPayload> commands) = 0;
    // `speed`: the shared strategic speed order (the clock bar's path).
    [[nodiscard]] virtual bool set_speed(sim::math::Fixed factor) = 0;
    // `reveal`: the draw-only galaxy reveal; false when it is refused here (more than one human).
    [[nodiscard]] virtual bool set_reveal(bool shown) = 0;
    // The game has used debug commands (its CHEATS marker).
    [[nodiscard]] virtual bool cheats_used() const = 0;
    // `debug_ids`: switches the debug ID viewer of the galaxy map (draw only); false when the mode has none.
    [[nodiscard]] virtual bool set_debug_ids(bool) { return false; }
};

// The galaxy half of a ConsoleHost, the same shape as BattleConsole. Facts are read again on each call.
class GalaxyConsole final {
public:
    explicit GalaxyConsole(GalaxyLink& link) : link_(link), names_(facts_) {}
    [[nodiscard]] bool active() const;
    [[nodiscard]] CheatStatus cheats() const;
    [[nodiscard]] const NameIndex& names() const;
    [[nodiscard]] const std::vector<Command>& commands() const;
    [[nodiscard]] ConsoleHost::ModeOutcome run(std::string_view line, const ConsoleHost& host);

private:
    bool refresh() const;
    GalaxyLink& link_;
    mutable GalaxyFacts facts_;
    GalaxyNames names_;
};

} // namespace eawr::presentation::console
