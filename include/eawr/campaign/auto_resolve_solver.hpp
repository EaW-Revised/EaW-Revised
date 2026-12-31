#pragma once

#include "eawr/campaign/auto_resolve_round.hpp"
#include "eawr/sim/galactic/auto_resolve_selection.hpp"

#include <array>
#include <string_view>
#include <optional>
#include <span>
#include <vector>

namespace eawr::campaign {

// #3148: the type profiles a solver may read besides the gathered roster. The original reads none.
struct AutoResolveProfiles;
struct AutoResolveTuning;
struct AutoResolveLandRules;

// Prepared tables live for the campaign. Step 2 supplies the name-to-profile mapping.
struct AutoResolveBattleTables {
    const AutoResolveProfiles* profiles{};
    const AutoResolveTuning* tuning{};
    std::function<std::optional<std::uint32_t>(std::string_view)> profile_index;
    const AutoResolveLandRules* land_rules{}; // null: the built-in ones
};
struct AutoResolveBattleEntry {
    friend bool operator==(const AutoResolveBattleEntry&, const AutoResolveBattleEntry&) = default;
    AutoResolveCombatant unit;
    std::optional<std::uint32_t> profile;
    sim::math::Fixed population{};
    std::string learning_type;
    bool waiting{}, can_leave{true}; // WR-45/47
    std::vector<std::string> station_levels;
    std::uint32_t count{1}; // land: how many of the type a row of `local` stands for
};
struct AutoResolveBattleSide {
    friend bool operator==(const AutoResolveBattleSide&, const AutoResolveBattleSide&) = default;
    sim::galactic::PlayerId owner{};
    std::vector<AutoResolveBattleEntry> roster;
    // Land only: the turrets on the planet's build pads and the native units that fight for this side, what the invader's
    // landing points hold (none: no such limit), and the bomber. Only the call that solves the battle reads them. They are not
    // saved and are empty after a load: a save after that call holds the result, a save before it holds no context at all.
    std::vector<AutoResolveBattleEntry> local;
    std::vector<sim::math::Fixed> landing;
    std::optional<std::uint32_t> bomber;
    sim::EntityId first_combatant{};
    std::uint32_t tech{};
    std::optional<sim::math::Fixed> capacity{sim::math::Fixed{}}; // nullopt means unlimited, a missing side admits nothing
    sim::math::Fixed countdown{};
    bool can_retreat{}, computer{};
    struct Difficulty {
        friend bool operator==(const Difficulty&, const Difficulty&) = default;
        sim::math::Fixed health{sim::math::Fixed::from_raw(sim::math::Fixed::scale)};
        sim::math::Fixed shield{health}, damage{health};
    } difficulty;
};
struct AutoResolveBattleContext {
    std::uint64_t campaign_seed{}, conflict{};
    std::array<AutoResolveBattleSide, 2> sides;
    std::size_t defender{};
    bool land{}, difficulty_enabled{}, unavailable{};
    std::vector<std::uint64_t> category_bits;
    std::vector<std::string> notes;
    AutoResolveBattleTables tables;
};

// What a solver may record beyond the round outcome; the original records nothing.
struct AutoResolveSolverUnit {
    sim::EntityId id{};
    sim::math::Fixed damage{};
    friend bool operator==(const AutoResolveSolverUnit&, const AutoResolveSolverUnit&) = default;
};
struct AutoResolveSolverRecord {
    std::uint8_t verdict{};
    std::array<std::uint8_t, 2> losses{};
    std::array<sim::math::Fixed, 2> share{};
    std::uint32_t scale_shift{};
    // WGT-24: hull damage is informational. The wire reserves an empty lasting-damage list.
    std::array<sim::math::Fixed, 2> starting_strength{}; // gathered side order
    std::vector<AutoResolveSolverUnit> units;
    friend bool operator==(const AutoResolveSolverRecord&, const AutoResolveSolverRecord&) = default;
};

[[nodiscard]] bool valid_solver_record(const AutoResolveSolverRecord&);

// One service of the pending battle. The references live for the call only.
struct AutoResolveSolverResult;
struct AutoResolveSolverRequest {
    bool fresh{}; // the initiating service (`previous` is then empty)
    const AutoResolveRoundState& previous;
    sim::math::Fixed now_seconds{};
    const AutoResolveStrength& strength; // the gathered roster
    const units::GalacticTypeTable& types;
    std::span<const units::EnumValue> bits;
    const AutoResolveRoundRules& rules;
    const AutoResolveRoundContext& context;
    const AutoResolveAttackServices& services;
    script::authoritative::RandomStream& random; // advanced only by a successful call
    sim::galactic::PlayerId overrun_loser{};
    const sim::galactic::AutoResolveSelection& selection;
    const AutoResolveBattleContext* battle{};
    const AutoResolveSolverResult* forecast{};
};
struct AutoResolveSolverResult {
    AutoResolveRoundStep step; // its outcome goes through the one casualty, control and history path
    std::optional<AutoResolveSolverRecord> record;
    std::string fallback_reason{};
};

// Read the live transport and passenger identity into an exchange copy. False means the payload is unavailable.
[[nodiscard]] bool resolve_exchange_hero(AutoResolveCombatant&, const AutoResolveAttackServices&);
// The pure exchange, shared by prompt and resolver. A fallback leaves record empty.
[[nodiscard]] AutoResolveSolverResult modern_exchange(const AutoResolveBattleContext&, const AutoResolveAttackServices* = nullptr);

// The one seam a set of auto-resolve rules plugs into. Gathering before it and the outcome's application after it are shared.
class AutoResolveSolver {
public:
    virtual ~AutoResolveSolver() = default;
    [[nodiscard]] virtual sim::galactic::AutoResolveSolverId id() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t version() const noexcept = 0;
    [[nodiscard]] virtual core::Result<AutoResolveSolverResult> solve(const AutoResolveSolverRequest& request) const = 0;
};

// Null when this build has no solver of that id.
[[nodiscard]] const AutoResolveSolver* find_auto_resolve_solver(sim::galactic::AutoResolveSolverId id) noexcept;

} // namespace eawr::campaign
