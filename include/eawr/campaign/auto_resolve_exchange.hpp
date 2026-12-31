#pragma once

#include "eawr/campaign/auto_resolve_profile.hpp"
#include "eawr/campaign/auto_resolve_round.hpp"

#include <optional>

namespace eawr::campaign {

enum class ExchangeLoss;
struct AutoResolveTuning {
    friend bool operator==(const AutoResolveTuning&, const AutoResolveTuning&) = default;
    using Q = sim::math::Fixed;
    static constexpr Q percent(std::int64_t n) { return Q::from_raw((Q::scale * n + 50) / 100); }
    static constexpr std::uint32_t max_steps = 3600;
    std::uint32_t step_seconds{1}, default_population{1}, seconds{600}, recharge_seconds{3}, pyrrhic_units{8};
    Q focus{percent(50)}, quit{percent(40)}, retreat_fire{percent(50)}, pursuit{percent(50)};
    Q minimum_fire{percent(40)}, cripple{percent(10)}, equal{percent(10)};
    Q dominance{percent(200)}, trial_fire{percent(75)}, one_sided_loss{percent(20)}, luck{percent(5)};
    Q heroic_strength{percent(60)}, heroic_loss{percent(50)};
    Q upset_strength{percent(80)}, upset_loss{percent(25)};
    Q decisive_strength{percent(120)}, decisive_loss{percent(25)}, pyrrhic_loss{percent(40)};
    Q low{percent(25)}, medium{percent(66)}, even_low{percent(45)}, even_high{percent(55)};
    Q catch_threshold{auto_resolve_one}, default_cell{auto_resolve_one};
    Q empty_share{percent(50)};
    bool difficulty{true};
    [[nodiscard]] bool even_share(Q share) const { return share >= even_low && share <= even_high; }
    [[nodiscard]] ExchangeLoss casualty_level(Q loss) const;
};

// #14131: what a ground battle adds. Every value is provisional and stands in the Land group of the settings file.
struct AutoResolveLandRules {
    friend bool operator==(const AutoResolveLandRules&, const AutoResolveLandRules&) = default;
    std::uint32_t seconds{900};        // the longest ground battle
    std::uint32_t advance_seconds{30}; // the invader takes one more landing point after each such span
    std::uint32_t bombing_seconds{5};  // a bombing run is worth this much of the bomber's sustained fire
    std::uint32_t reserve_waves{4};    // a building replaces each unit it starts with this often at most
};

struct ExchangeEntry {
    AutoResolveCombatant unit;
    std::uint32_t profile{};
    std::optional<sim::math::Fixed> population;
    std::string learning_type;
    bool can_leave{true};
    bool waiting{}; // initial split supplied by conflict policy
    std::vector<std::string> station_levels; // ascending from level one to current
    // Land only.
    bool idle{};            // no usable profile: takes no part and shares its side's fate
    bool local{};           // a turret or native unit of the planet: fights, but the campaign holds no force for it
    std::uint32_t count{1}; // how many of the type this entry stands for
};

struct ExchangeSide {
    sim::galactic::PlayerId owner{};
    std::vector<ExchangeEntry> roster;
    std::optional<sim::math::Fixed> capacity; // nullopt is unlimited, zero admits no population
    bool can_retreat{}, computer{};
    sim::EntityId first_combatant{}; // gathered order, independent of input permutation
    sim::math::Fixed countdown{};
    std::optional<std::uint32_t> tech;
    std::uint32_t faction{}; // player faction CRC
    // Land only: what the landing points hold, in the order the invader takes them (none: no limit but `capacity`), and
    // the profile of the bomber that flies its one run before the first exchange.
    std::vector<sim::math::Fixed> landing;
    std::optional<std::uint32_t> bomber;
};

struct ExchangeBattle {
    std::array<ExchangeSide, 2> sides;
    std::size_t defender{1};
    bool land{};
    std::vector<std::uint64_t> category_bits; // loaded category order for role masks and WAR totals
    std::uint64_t campaign_seed{}, conflict{};
    AutoResolveLandRules land_rules;
};

enum class ExchangeVerdict { heroic, decisive, pyrrhic, close };
enum class ExchangeLoss { low, medium, high };
inline ExchangeLoss AutoResolveTuning::casualty_level(Q loss) const {
    return loss <= low ? ExchangeLoss::low : loss <= medium ? ExchangeLoss::medium : ExchangeLoss::high;
}

struct ExchangeSurvival {
    sim::EntityId id{};
    sim::math::Fixed hull{}, strength{};
    std::uint32_t levels_lost{};
    bool destroyed{}, escaped{};
    sim::math::Fixed damage{};
    friend bool operator==(const ExchangeSurvival&, const ExchangeSurvival&) = default;
};

struct ExchangeOutcome {
    AutoResolveRoundOutcome round;
    std::array<std::vector<ExchangeSurvival>, 2> units;
    std::array<sim::math::Fixed, 2> strength{}, value_lost{}, strength_lost{}, hull_lost{}, share{};
    std::array<ExchangeLoss, 2> losses{};
    ExchangeVerdict verdict{ExchangeVerdict::close};
    bool one_sided{}, even{};
    // Hull and strength quantities share this binary scale for exceptionally large fleets.
    unsigned scale_shift{};
    enum class Error { none, overflow, invalid_profile, invalid_step };
    Error error{}; // caller records a load note and uses the original solver
    bool used_fallback{}, invalid_overkill{};
    std::uint64_t ledger_errors{}, max_aim_passes{};
    std::array<sim::math::Fixed, 2> committed{}, missing{}, overkill{};
    sim::math::Fixed transferred{};
    std::array<std::uint64_t, 2> launches{}, craft_kills{};
    friend bool operator==(const ExchangeOutcome&, const ExchangeOutcome&) = default;
};

[[nodiscard]] ExchangeOutcome auto_resolve_exchange(const ExchangeBattle&, const AutoResolveProfiles&,
    const AutoResolveDifficulty& = {}, const AutoResolveTuning& = {});

} // namespace eawr::campaign
