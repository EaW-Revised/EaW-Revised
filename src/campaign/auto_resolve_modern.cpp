#include "eawr/campaign/auto_resolve_solver.hpp"
#include "eawr/campaign/auto_resolve_exchange.hpp"
#include "eawr/core/gc_load_trace.hpp"

#include <algorithm>
#include <set>

namespace eawr::campaign {
namespace {
namespace gc = sim::galactic;

class ModernSolver final : public AutoResolveSolver {
public:
    gc::AutoResolveSolverId id() const noexcept override { return gc::AutoResolveSolverId::modern; }
    std::uint32_t version() const noexcept override { return gc::auto_resolve_modern_version; }

    core::Result<AutoResolveSolverResult> solve(const AutoResolveSolverRequest& request) const override {
        const auto original = [&](std::string reason) {
            auto result = find_auto_resolve_solver(gc::AutoResolveSolverId::original)->solve(request);
            if (result) result.value().fallback_reason = std::move(reason);
            return result;
        };
        // A retained outcome just finishes the display timer (WAR-28). A failed exchange stays
        // on the original round across subsequent calls, including a checkpoint restore.
        const auto* context = request.battle;
        if (!request.fresh) return original({});
        if (request.overrun_loser) return original("overrun retreat (WAR-50)");
        if (!context) return original("missing battle context");
        auto result = request.forecast ? *request.forecast : modern_exchange(*context, &request.services);
        if (!result.record) return original(std::move(result.fallback_reason));
        result.step.state.start_seconds = request.now_seconds;
        if (request.rules.display_seconds <= sim::math::Fixed{})
            result.step.progress = result.step.state.retreating_player
                ? AutoResolveRoundProgress::done_with_retreat : AutoResolveRoundProgress::done;
        return core::Result<AutoResolveSolverResult>::success(std::move(result));
    }
};
} // namespace

bool resolve_exchange_hero(AutoResolveCombatant& unit, const AutoResolveAttackServices& services) {
    if (services.named_hero_objects.contains(unit.id)) unit.named_hero = true;
    if (unit.transport_object && services.contains_named_hero) {
        const auto passenger = services.contains_named_hero(unit);
        if (!passenger) return false;
        unit.named_hero |= passenger.value();
    }
    return true;
}

AutoResolveSolverResult modern_exchange(const AutoResolveBattleContext& input, const AutoResolveAttackServices* services) {
    if (core::gc_load::trace.active()) core::gc_load::trace.mark("battle.modern_exchange");
    const auto* context = &input;
    const auto original = [](std::string reason) {
        AutoResolveSolverResult failed;
        failed.fallback_reason = std::move(reason);
        return failed;
    };
    const bool land = context->land;
    if (context->unavailable) return original(!context->notes.empty() ? context->notes.front()
        : land ? "missing land rules" : "missing space rules");
    if (!context->tables.profiles || context->tables.profiles->types.empty()) return original("unit profiles unavailable");
    ExchangeBattle battle;
    battle.campaign_seed = context->campaign_seed;
    battle.conflict = context->conflict;
    battle.defender = context->defender;
    battle.category_bits = context->category_bits;
    battle.land = land;
    if (land && !context->tables.profiles->land) return original("land profiles unavailable");
    if (context->tables.land_rules) battle.land_rules = *context->tables.land_rules;
    AutoResolveDifficulty difficulty;
    difficulty.enabled = context->difficulty_enabled;
    for (std::size_t i = 0; i < battle.sides.size(); ++i) {
        const auto& from = context->sides[i];
        // WAR-22: a planet without a base stands in the gathered list without a type. It is no combatant here.
        const auto bare = [&](const AutoResolveBattleEntry& entry) { return land && entry.unit.planet && entry.unit.type.empty(); };
        if (std::all_of(from.roster.begin(), from.roster.end(), bare) && from.local.empty())
            return original(land ? "empty land roster" : "empty space roster");
        auto& side = battle.sides[i];
        side.owner = from.owner;
        side.capacity = from.capacity;
        side.tech = from.tech;
        side.first_combatant = from.first_combatant;
        side.can_retreat = from.can_retreat;
        side.countdown = from.countdown;
        side.computer = from.computer;
        difficulty.sides[i] = {from.difficulty.health, from.difficulty.shield, from.difficulty.damage};
        side.landing = from.landing;
        side.bomber = from.bomber;
        std::string without;
        bool fights = false;
        const auto add = [&](const AutoResolveBattleEntry& entry, bool local) {
            auto& row = side.roster.emplace_back();
            row.unit = entry.unit;
            row.profile = entry.profile.value_or(0);
            row.population = entry.population;
            row.learning_type = entry.learning_type;
            row.can_leave = entry.can_leave;
            row.waiting = entry.waiting;
            row.station_levels = entry.station_levels;
            row.local = local;
            row.count = entry.count;
            const auto* profile = entry.profile && *entry.profile < context->tables.profiles->types.size()
                ? &context->tables.profiles->types[*entry.profile] : nullptr;
            // On land a unit that cannot be measured shares the fate of its side instead of stopping the battle.
            row.idle = land && (!entry.profile || (profile && (profile->transport || profile->hull <= sim::math::Fixed{})));
            if (row.idle && without.empty()) without = entry.unit.type;
            fights |= !row.idle;
        };
        for (const auto& entry : from.roster) {
            if (bare(entry)) continue;
            if (!entry.profile && !land) return original("missing profile for " + entry.unit.type);
            add(entry, false);
            if (services && !resolve_exchange_hero(side.roster.back().unit, *services))
                return original("missing transport payload");
        }
        for (const auto& entry : from.local) if (entry.profile) add(entry, true);
        if (!fights) return original("no usable land profile for " + without);
    }
    auto tuning = context->tables.tuning ? *context->tables.tuning : AutoResolveTuning{};
    if (land) tuning.seconds = static_cast<std::uint32_t>(std::min<std::uint64_t>(battle.land_rules.seconds,
        std::uint64_t{tuning.step_seconds} * AutoResolveTuning::max_steps));
    auto outcome = auto_resolve_exchange(battle, *context->tables.profiles, difficulty, tuning);
    switch (outcome.error) {
    case ExchangeOutcome::Error::overflow: return original("exchange arithmetic overflow");
    case ExchangeOutcome::Error::invalid_profile: return original("invalid exchange profile");
    case ExchangeOutcome::Error::invalid_step: return original("invalid exchange step");
    case ExchangeOutcome::Error::none: break;
    }
    if (land) {
        // The campaign holds no force for a turret on a pad or a native unit. The result speaks of its own units only.
        std::set<sim::EntityId> local;
        for (const auto& side : context->sides) for (const auto& entry : side.local) local.insert(entry.unit.id);
        const auto strange = [&](const auto& row) { return local.contains(row.id); };
        std::erase_if(outcome.round.allocations, strange);
        std::erase_if(outcome.round.learning, strange);
        for (auto& queue : outcome.round.retained_queues) std::erase_if(queue, strange);
        for (auto& units : outcome.units) std::erase_if(units, strange);
    }
    AutoResolveSolverResult result;
    auto& record = result.record.emplace();
    record.verdict = static_cast<std::uint8_t>(outcome.verdict);
    record.share = outcome.share;
    record.starting_strength = outcome.strength;
    record.scale_shift = outcome.scale_shift;
    for (std::size_t i = 0; i < battle.sides.size(); ++i) {
        record.losses[i] = static_cast<std::uint8_t>(outcome.losses[i]);
        for (const auto& unit : outcome.units[i]) record.units.push_back({unit.id, unit.damage});
    }
    if (!valid_solver_record(record)) return original("invalid exchange record");
    result.step.state = {{}, outcome.round.retreating_player, std::move(outcome.round)};
    return result;
}

const AutoResolveSolver& modern_auto_resolve_solver() noexcept {
    static const ModernSolver modern;
    return modern;
}
} // namespace eawr::campaign
