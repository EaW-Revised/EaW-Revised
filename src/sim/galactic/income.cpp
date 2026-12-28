#include "eawr/sim/galactic/income.hpp"

#include <array>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <algorithm>
#include <string>
#include <tuple>
#include "eawr/core/gc_profile.hpp"
#include "encoding.hpp"
#include "session_impl.hpp"
#include "native_income_projection.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/economy_corruption.hpp"
#include "../replay_internal.hpp"

namespace eawr::sim::galactic {

core::Result<std::vector<IncomeCurvePoint>> parse_income_curve(std::string_view text, bool allow_duplicate_x) {
    std::vector<math::Fixed> values;
    while (!text.empty()) {
        const auto first = text.find_first_not_of(" ,\t\r\n");
        if (first == std::string_view::npos) break;
        text.remove_prefix(first);
        const auto end = text.find_first_of(" ,\t\r\n");
        auto number = math::Fixed::from_decimal(text.substr(0, end));
        if (!number) return core::Result<std::vector<IncomeCurvePoint>>::failure(number.error());
        values.push_back(number.value());
        if (values.size() > galactic_max_objects * 2) return core::Result<std::vector<IncomeCurvePoint>>::failure(
            detail::diagnostic(diagnostic_codes::invalid_setup, "income curve exceeds point budget"));
        if (end == std::string_view::npos) break;
        text.remove_prefix(end);
    }
    if (values.size() % 2) return core::Result<std::vector<IncomeCurvePoint>>::failure(
        detail::diagnostic(diagnostic_codes::invalid_setup, "income curve needs x/y pairs"));
    std::vector<IncomeCurvePoint> points;
    for (std::size_t i = 0; i < values.size(); i += 2) points.push_back({values[i], values[i + 1]});
    std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.x < b.x; });
    if (!allow_duplicate_x && std::adjacent_find(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.x == b.x; }) != points.end())
        return core::Result<std::vector<IncomeCurvePoint>>::failure(
            detail::diagnostic(diagnostic_codes::invalid_setup, "duplicate income curve x is unqualified (WGEP-63/U-03)"));
    return core::Result<std::vector<IncomeCurvePoint>>::success(std::move(points));
}

core::Result<math::Fixed> evaluate_income_curve(std::span<const IncomeCurvePoint> points, math::Fixed x) {
    // WGEP-63: no extrapolation, and insufficient points return zero.
    if (points.size() < 2 || x < points.front().x || x > points.back().x)
        return core::Result<math::Fixed>::success({});
    const auto upper = std::lower_bound(points.begin(), points.end(), x,
        [](const auto& point, auto value) { return point.x < value; });
    if (upper->x == x) return core::Result<math::Fixed>::success(upper->y);
    const auto& lower = *(upper - 1);
    auto offset = math::subtract(x, lower.x); if (!offset) return offset;
    auto width = math::subtract(upper->x, lower.x); if (!width) return width;
    auto fraction = math::divide(offset.value(), width.value()); if (!fraction) return fraction;
    auto rise = math::subtract(upper->y, lower.y); if (!rise) return rise;
    auto scaled = math::multiply(fraction.value(), rise.value()); if (!scaled) return scaled;
    return math::add(lower.y, scaled.value());
}

core::Result<PlanetIncomeContribution> planet_income_contribution(math::Fixed basic,
    math::Fixed black_market_multiplier, math::Fixed bonus, math::Fixed alignment_bonus,
    math::Fixed alignment_penalty, math::Fixed maximum_alignment_bonus,
    math::Fixed maximum_alignment_penalty, math::Fixed political_value, math::Fixed route_factor) {
    PlanetIncomeContribution out;
    const auto fail = [](const auto& result) { return core::Result<PlanetIncomeContribution>::failure(result.error()); };
    auto base = math::multiply(basic, black_market_multiplier); if (!base) return fail(base);
    out.base = base.value(); out.bonus = bonus;
    auto aligned = math::multiply(basic, alignment_bonus); if (!aligned) return fail(aligned);
    aligned = math::multiply(aligned.value(), maximum_alignment_bonus); if (!aligned) return fail(aligned);
    if (aligned.value().raw() > 0) out.alignment = aligned.value();
    else {
        auto penalty = math::multiply(basic, alignment_penalty); if (!penalty) return fail(penalty);
        penalty = math::multiply(penalty.value(), maximum_alignment_penalty); if (!penalty) return fail(penalty);
        if (penalty.value().raw() > 0) {
            auto negative = math::subtract({}, penalty.value()); if (!negative) return fail(negative);
            out.alignment = negative.value();
        }
    }
    // WGEP-08: callers preserve their retained source for neutral/nonpositive input.
    if (political_value.raw() > 0) {
        auto factor = math::subtract(political_value, math::Fixed::from_raw(math::Fixed::scale));
        if (!factor) return fail(factor);
        auto political = math::multiply(basic, factor.value()); if (!political) return fail(political);
        out.political = political.value();
    }
    auto trade = math::multiply(basic, route_factor); if (!trade) return fail(trade);
    out.trade = trade.value(); out.total = out.base;
    for (auto value : {out.alignment, out.political, out.trade, out.bonus}) {
        auto sum = math::add(out.total, value); if (!sum) return fail(sum);
        out.total = sum.value();
    }
    return core::Result<PlanetIncomeContribution>::success(out);
}

core::Result<void> validate_planet_income_rules(const GalacticSetup& setup) {
    if (!setup.fiscal || !setup.fiscal->contributions) return core::Result<void>::success();
    const auto& rules = *setup.fiscal->contributions;
    const auto invalid = [] { return core::Result<void>::failure(detail::diagnostic(
        diagnostic_codes::invalid_setup, "invalid planet income contributions")); };
    const auto bounded = [](math::Fixed value) { return value.raw() >= -(std::int64_t{1} << 40) && value.raw() <= (std::int64_t{1} << 40); };
    if (rules.factions.size() != setup.players.size() || rules.planets.size() != setup.planets.size()
        || rules.routes.size() != setup.routes.size() || rules.political_curve.size() > galactic_max_objects
        || !bounded(rules.maximum_alignment_bonus) || !bounded(rules.maximum_alignment_penalty)
        || rules.maximum_alignment_bonus.raw() < 0 || rules.maximum_alignment_bonus.raw() > math::Fixed::scale
        || rules.maximum_alignment_penalty.raw() < 0 || rules.maximum_alignment_penalty.raw() > math::Fixed::scale) return invalid();
    for (std::size_t i = 0; i < rules.factions.size(); ++i)
        if (rules.factions[i].player != setup.players[i].player_id || rules.factions[i].alignment > IncomeAlignment::dark) return invalid();
    // CGS-16: authored strength is unclamped; checked arithmetic owns overflow.
    for (std::size_t i = 0; i < rules.planets.size(); ++i)
        if (rules.planets[i].planet != setup.planets[i].id || rules.planets[i].alignment > IncomeAlignment::invalid) return invalid();
    for (std::size_t i = 0; i < rules.routes.size(); ++i)
        if (rules.routes[i].route != setup.routes[i].id || !bounded(rules.routes[i].factor)) return invalid();
    for (std::size_t i = 0; i < rules.political_curve.size(); ++i)
        if (!bounded(rules.political_curve[i].x) || !bounded(rules.political_curve[i].y)
            || (i && rules.political_curve[i-1].x > rules.political_curve[i].x)) return invalid();
    return core::Result<void>::success();
}

namespace {
// WGEP-31: the strongest reduction per stacking category, summed in ascending category order.
template<class Categories>
core::Result<math::Fixed> combine_reductions(const Categories& categories, bool price) {
    math::Fixed total;
    for (const auto& [category, reduction] : categories) {
        (void)category;
        auto sum = math::add(total, reduction);
        if (!sum) return sum;
        total = sum.value();
    }
    const auto one = math::Fixed::from_raw(math::Fixed::scale);
    // WGEP-31: time deliberately retains zero/negative multipliers.
    if (price && total >= one) total = math::Fixed::from_decimal("0.999999").value();
    return math::subtract(one, total);
}
} // namespace

core::Result<math::Fixed> production_reduction_multiplier(
    std::span<const ProductionReduction> global, std::span<const ProductionReduction> local,
    bool price) {
    std::map<std::uint32_t, math::Fixed> categories;
    for (auto rows : {global, local}) for (const auto& row : rows) {
        const auto [at, inserted] = categories.emplace(row.category, row.reduction);
        if (!inserted && at->second < row.reduction) at->second = row.reduction;
    }
    return combine_reductions(categories, price);
}

core::Result<math::Fixed> mining_income_bonus(math::Fixed basic, math::Fixed percentage,
    math::Fixed absolute, bool mining_colony, math::Fixed colony_multiplier) {
    auto product = math::multiply(basic, percentage);
    if (!product) return product;
    auto sum = math::add(product.value(), absolute);
    if (!sum || !mining_colony) return sum;
    return math::multiply(sum.value(), colony_multiplier);
}

core::Result<math::Fixed> gambling_income_sample(math::Fixed basic, const GamblingIncomeAbility& ability,
    std::uint32_t win_draw, std::uint32_t factor_draw) {
    if (win_draw > 32767 || factor_draw > 32767) return core::Result<math::Fixed>::failure(
        detail::diagnostic(diagnostic_codes::invalid_setup, "gambling requires two 15-bit samples"));
    const auto unit = math::Fixed::from_ratio(win_draw, 32767).value();
    const auto low = unit < ability.chance ? math::Fixed{} : ability.minimum;
    const auto high = unit < ability.chance ? ability.maximum : math::Fixed{};
    auto width = math::subtract(high, low); if (!width) return width;
    auto scaled = math::multiply(width.value(), math::Fixed::from_ratio(factor_draw, 32767).value());
    if (!scaled) return scaled;
    auto factor = math::add(low, scaled.value()); if (!factor) return factor;
    return math::multiply(basic, factor.value());
}

namespace {
template <class Rows, class Key> bool ordered(const Rows& rows, Key key) {
    return std::adjacent_find(rows.begin(), rows.end(), [&](const auto& a, const auto& b) { return key(a) >= key(b); }) == rows.end();
}
// WGEP-165: authored halt seconds become GC frames at the nearest frame (half up), like the
// fiscal cycle and gambling interval conversions: a Q24 decimal such as 0.2 s is not an
// exact multiple of a frame and must not fall one frame short.
core::Result<std::uint64_t> halt_frames(math::Fixed seconds) {
    constexpr std::int64_t half = std::int64_t{1} << (math::Fixed::fractional_bits - 1);
    if (seconds.raw() < 0 || seconds.raw() > static_cast<std::int64_t>(galactic_max_ticks) * math::Fixed::scale / galactic_frames_per_second)
        return core::Result<std::uint64_t>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "credit-halt duration out of range"));
    return core::Result<std::uint64_t>::success(static_cast<std::uint64_t>(
        (seconds.raw() * galactic_frames_per_second + half) >> math::Fixed::fractional_bits));
}
const EconomicType* profile(const IncomeSetup& setup, TypeId type) {
    const auto at = std::lower_bound(setup.types.begin(), setup.types.end(), type,
        [](const auto& row, auto id) { return row.type < id; });
    return at != setup.types.end() && at->type == type ? &*at : nullptr;
}
const EconomicPlanet* location(const IncomeSetup& setup, PlanetId planet) {
    const auto at = std::lower_bound(setup.planets.begin(), setup.planets.end(), planet,
        [](const auto& row, auto id) { return row.planet < id; });
    return at != setup.planets.end() && at->planet == planet ? &*at : nullptr;
}
const EconomicType* profile(std::span<const EconomicType> types, TypeId type) {
    const auto at = std::lower_bound(types.begin(), types.end(), type, [](const auto& row, auto id) { return row.type < id; });
    return at != types.end() && at->type == type ? &*at : nullptr;
}
const EconomicType* profile(const session_detail::IncomeSourceTables& tables, TypeId type) { return profile(tables.types, type); }
const EconomicPlanet* location(const session_detail::IncomeSourceTables& tables, PlanetId planet) {
    const auto at = std::lower_bound(tables.planets.begin(), tables.planets.end(), planet,
        [](const auto& row, auto id) { return row.planet < id; });
    return at != tables.planets.end() && at->planet == planet ? &*at : nullptr;
}
} // namespace

namespace {
// CGS-27: worst case of one mining bonus for the largest absolute base income (fiscal table and ruined-planet values), summed over every
// source, in checked arithmetic. With |percentage| <= 2^10 and |absolute| <= 2^24 credits the result is (basic * 2^10 + 2^24) * 2^10
// credits per source: for a base income of 2^16 credits that is about 2^36 credits against the 2^39 credit int64 range (raw scale 2^24).
// The dry run states the same thing for the real data and keeps a further 2x headroom for the base income it is added to.
bool mining_worst_case_fits(const GalacticSetup& setup, const PlanetIncomeAbility& mine) {
    math::Fixed largest;
    const auto widen = [&largest](math::Fixed credits) {
        const auto magnitude = math::negate(credits);
        if (!magnitude) return false;
        const auto value = credits.raw() < 0 ? magnitude.value() : credits;
        if (largest < value) largest = value;
        return true;
    };
    if (setup.fiscal) for (const auto& row : setup.fiscal->planets) if (!widen(row.credits)) return false;
    if (setup.ability_host) for (const auto& row : setup.ability_host->ruined_income) if (!widen(row.credits)) return false;
    const auto magnitude = [](math::Fixed n) { return n.raw() < 0 ? math::negate(n).value() : n; };
    const auto worst = mining_income_bonus(largest, magnitude(mine.percentage), magnitude(mine.absolute), true, magnitude(mine.colony_multiplier));
    if (!worst) return false;
    const auto sources = setup.income ? setup.income->sources.size() : 0;
    const auto total = math::multiply(worst.value(), math::Fixed::from_raw(static_cast<std::int64_t>(sources + 1) * math::Fixed::scale));
    return total && total.value().raw() <= (std::int64_t{1} << 61);
}
} // namespace

core::Result<void> validate_income(const GalacticSetup& setup, const std::function<std::string(TypeId)>& type_name) {
    if (!setup.income) return core::Result<void>::success();
    const auto invalid = [](const std::string& where = {}) { return core::Result<void>::failure(detail::diagnostic(
        diagnostic_codes::invalid_setup, "invalid galactic economic profiles or source bindings" + (where.empty() ? std::string{} : " (" + where + ")"))); };
    const auto label = [&](TypeId type) {
        const auto name = type_name ? type_name(type) : std::string{};
        return "type " + std::to_string(type) + (name.empty() ? std::string{} : " " + name);
    };
    const auto& income = *setup.income;
    if (!setup.fiscal || income.types.size() > galactic_max_objects || income.sources.size() > galactic_max_objects
        || income.planets.size() != setup.planets.size() || !ordered(income.types, [](const auto& row) { return row.type; })
        || !ordered(income.sources, [](const auto& row) { return row.id; })) return invalid();
    for (std::size_t i = 0; i < income.planets.size(); ++i)
        if (income.planets[i].planet != setup.planets[i].id) return invalid();
    for (const auto& type : income.types) {
        if (!type.type || type.reductions.size() > galactic_max_objects) return invalid(label(type.type) + ": no type id or too many reductions");
        if (type.technology_price_reduction) {
            if (!setup.economy_corruption) return invalid(label(type.type) + ": technology price reduction without economy corruption");
            const auto negative = math::subtract({}, *type.technology_price_reduction);
            if (!negative || !technology_purchase_multiplier(std::array{TechnologyPriceModifier{1, negative.value(), {}}})) return invalid(label(type.type) + ": technology price reduction outside the supported range");
        }
        const auto bounded = [](math::Fixed n) { return n.raw() >= -(std::int64_t{1} << 40) && n.raw() <= (std::int64_t{1} << 40); };
        // CGS-27: a mining ability's authored values are bounded WIDELY at setup, so absurd data refuses at the start and never
        // as an income error in a running match: |percentage| and colony multiplier <= 2^10, |absolute| <= 2^24 credits (a mod
        // authors upkeep of tens of thousands of credits). The span alone does not keep a bonus inside int64 because a planet's
        // base income is only sum-bounded, so the worst case is also dry-run below against the largest base income.
        // WGEP-168: every authored block is bounded on its own; the block positions are strictly increasing.
        if (type.mining_ability >= galactic_max_objects || type.more_mining.size() > galactic_max_objects
            || (!type.mining && (type.mining_ability || !type.more_mining.empty())))
            return invalid(label(type.type) + ": mining block table");
        for (std::size_t i = 0; i < type.more_mining.size(); ++i) {
            const auto before = i ? type.more_mining[i - 1].ability : type.mining_ability;
            if (type.more_mining[i].ability >= galactic_max_objects || type.more_mining[i].ability <= before)
                return invalid(label(type.type) + ": mining block positions are not increasing");
        }
        std::string mining_error;
        for_each_mining(type, [&](std::uint32_t, const PlanetIncomeAbility& mine) {
            if (!mining_error.empty()) return;
            const auto wide = [](math::Fixed n, int credit_bits) { return n.raw() >= -(std::int64_t{1} << (24 + credit_bits)) && n.raw() <= (std::int64_t{1} << (24 + credit_bits)); };
            if (mine.colony_multiplier.raw() < 0) mining_error = "negative mining colony multiplier";
            else if (!wide(mine.percentage, 10) || !wide(mine.absolute, 24) || !wide(mine.colony_multiplier, 10)) mining_error = "mining values beyond the supported span";
            else if (!mining_worst_case_fits(setup, mine)) mining_error = "mining values can overflow against the largest base income";
        });
        if (!mining_error.empty()) return invalid(label(type.type) + ": " + mining_error);
        if (type.gambling && (type.gambling->chance.raw() < 0 || type.gambling->chance.raw() > math::Fixed::scale
            || !bounded(type.gambling->minimum) || !bounded(type.gambling->maximum)
            || type.gambling->minimum.raw() > 0 || type.gambling->maximum.raw() < 0
            || type.gambling->interval_frames > 32767)) return invalid(label(type.type) + ": gambling values out of range"); // GFC-09 supported integer span
        // WGEP-163: the authored halt duration must convert to a bounded frame count.
        if (type.credit_halt && (!bounded(type.credit_halt->seconds) || !halt_frames(type.credit_halt->seconds))) return invalid(label(type.type) + ": credit halt duration out of range");
        if (!ordered(type.reductions, [](const auto& row) { return std::tuple{row.type, row.price, row.category, row.galaxy_wide, row.source_owner}; })) return invalid(label(type.type) + ": reductions not in canonical order");
        for (const auto& row : type.reductions) {
            if (!row.type || !bounded(row.reduction)) return invalid(label(type.type) + ": a reduction with no type or an out-of-range value");
            if (row.source_owner && std::none_of(setup.players.begin(), setup.players.end(),
                [&](const auto& player) { return player.player_id == *row.source_owner; }))
                return invalid(label(type.type) + ": a reduction qualified by a source owner that is not a campaign player");
        }
    }
    std::map<EntityId, std::tuple<TypeId, PlanetId, PlayerId>> live_sources;
    for (const auto& row : setup.fleets) for (const auto& member : row.members)
        live_sources.emplace(member.id, std::tuple{member.type, row.orbit, row.owner});
    if (setup.fleet_control) for (const auto& row : setup.fleet_control->detached_units)
        live_sources.emplace(row.member.id, std::tuple{row.member.type, row.planet, row.owner});
    if (setup.control) for (const auto& planet : setup.control->planets) for (const auto& row : planet.landed)
        live_sources.emplace(row.id, std::tuple{row.type, planet.planet, row.owner});
    if (setup.production) for (const auto& planet : setup.production->planets) for (const auto& row : planet.objects)
        live_sources.emplace(row.id, std::tuple{row.type, planet.planet, row.owner});
    // WGEP-10/73/74: a nested original binds at its live parent's location,
    // with the same owner. Static contents alone cannot admit a fiscal source.
    if (setup.census && setup.movement) {
        std::vector<EntityId> pending;
        for (const auto& [id, row] : live_sources) { (void)row; pending.push_back(id); }
        for (std::size_t i = 0; i < pending.size(); ++i) {
            const auto parent = pending[i];
            const auto contents = std::lower_bound(setup.movement->contents.begin(), setup.movement->contents.end(), parent,
                [](const auto& row, auto id) { return row.container < id; });
            if (contents == setup.movement->contents.end() || contents->container != parent) continue;
            const auto [type, planet, owner] = live_sources.at(parent); (void)type;
            for (const auto& child : contents->children) {
                const auto actor = std::lower_bound(setup.census->objects.begin(), setup.census->objects.end(), child.id,
                    [](const auto& row, auto id) { return row.id < id; });
                if (actor == setup.census->objects.end() || actor->id != child.id || actor->dead || actor->delete_pending
                    || actor->container != parent || actor->planet != planet || actor->owner != owner) continue;
                if (live_sources.emplace(actor->id, std::tuple{actor->current_type, planet, owner}).second)
                    pending.push_back(actor->id);
            }
        }
    }
    // The one condition that refuses a source, empty for a good one.
    const auto refusal = [&](const EconomicSource& source) -> std::string {
        const auto* type = profile(income, source.type);
        if (!source.id) return "it has no object id";
        if (!type) return "its type has no income profile";
        // WGEP-167: a traveling holder has no planetary data to register this effect.
        if (type->technology_price_reduction && !source.planet_source) return "a technology price reduction on an object that is not a planet";
        if (!location(income, source.planet)) return "planet " + std::to_string(source.planet) + " has no income row";
        if (source.planet_source) {
            if (source.id != source.planet) return "a planet source whose id is not planet " + std::to_string(source.planet);
        } else {
            const auto live = live_sources.find(source.id);
            if (live == live_sources.end()) return "it is not a live object of the start";
            const auto place = [](const std::tuple<TypeId, PlanetId, PlayerId>& row) {
                return "type " + std::to_string(std::get<0>(row)) + ", planet " + std::to_string(std::get<1>(row))
                    + " and owner " + std::to_string(std::get<2>(row));
            };
            const std::tuple bound{source.type, source.planet, source.owner};
            if (live->second != bound) return "the live object has " + place(live->second) + ", not " + place(bound);
        }
        if (source.owner == 0 ? !source.planet_source : std::none_of(setup.players.begin(), setup.players.end(),
            [&](const auto& row) { return row.player_id == source.owner; }))
            return "owner " + std::to_string(source.owner) + " is not a campaign player";
        return {};
    };
    for (const auto& source : income.sources)
        if (const auto why = refusal(source); !why.empty())
            return invalid("source " + std::to_string(source.id) + " " + label(source.type) + ": " + why);
    if (income.offers.size() > galactic_max_objects || !ordered(income.offers,
        [](const auto& row) { return std::pair{row.planet, row.type}; })) return invalid("production offer table");
    for (const auto& row : income.offers) {
        if (!location(income, row.planet) || !row.type) return invalid("production offer table");
    }
    if (setup.production) for (const auto& planet : setup.production->planets) for (const auto& offer : planet.offers) {
        const auto at = std::lower_bound(income.offers.begin(), income.offers.end(), std::pair{planet.planet, offer.type},
            [](const auto& row, const auto& key) { return std::pair{row.planet, row.type} < key; });
        if (at == income.offers.end() || at->planet != planet.planet || at->type != offer.type) return invalid("production offer table");
    }
    return core::Result<void>::success();
}

namespace {
// WGEP-10: the planet's owner collects every source at the planet, whoever owns the
// object; only an ownership change there has ended some of them.
bool income_withdrawn(std::span<const IncomeWithdrawal> rows, PlanetId planet, EntityId source) {
    const auto at = std::lower_bound(rows.begin(), rows.end(), std::pair{planet, source},
        [](const auto& row, const auto& key) { return std::pair{row.planet, row.source} < key; });
    return at != rows.end() && at->planet == planet && at->source == source;
}
} // namespace

core::Result<math::Fixed> planet_income_bonus(const IncomeSetup& income, PlanetId planet,
    math::Fixed basic, std::span<const IncomeWithdrawal> withdrawn) {
    math::Fixed total;
    const auto* where = location(income, planet);
    if (!where) return core::Result<math::Fixed>::success(total);
    for (const auto& source : income.sources) {
        if (!source.enabled || source.planet != planet || income_withdrawn(withdrawn, planet, source.id)) continue;
        const auto* type = profile(income, source.type);
        if (!type || !type->mining) continue;
        // WGEP-168: each authored block is its own source; the blocks of one object sum.
        std::optional<core::Result<math::Fixed>> failed;
        for_each_mining(*type, [&](std::uint32_t, const PlanetIncomeAbility& mine) {
            if (failed) return;
            auto bonus = mining_income_bonus(basic, mine.percentage, mine.absolute, where->mining_colony, mine.colony_multiplier);
            if (!bonus) { failed = std::move(bonus); return; }
            auto sum = math::add(total, bonus.value());
            if (!sum) { failed = std::move(sum); return; }
            total = sum.value();
        });
        if (failed) return *failed;
    }
    return core::Result<math::Fixed>::success(total);
}

std::vector<ProductionReductionSource> production_reduction_sources(const IncomeSetup& income, std::span<const Planet> planets) {
    std::vector<ProductionReductionSource> out;
    for (const auto& source : income.sources) {
        if (!source.enabled) continue;
        const auto* where = location(income, source.planet);
        const auto* source_type = profile(income, source.type);
        if (!where || where->destroyed || !source_type || source_type->reductions.empty()) continue;
        const auto at = std::lower_bound(planets.begin(), planets.end(), source.planet,
            [](const auto& row, auto id) { return row.id < id; });
        if (at == planets.end() || at->id != source.planet) continue;
        // WGEP-54/74: local planet contributions survive capture; global ones rebind.
        if (!source.planet_source && source.owner != at->owner) continue;
        for (const auto& reduction : source_type->reductions) {
            // A qualified row applies only to its own player's source. A source held by a neutral (non-campaign) owner matches no
            // qualified row, so a nonplanet source of the neutral applies no category reduction.
            if (reduction.source_owner && *reduction.source_owner != source.owner) continue;
            out.push_back({reduction.type, reduction.price, source.id, source.planet, at->owner, source.planet_source,
                where->intimidation, reduction.galaxy_wide, reduction.category, reduction.reduction});
        }
    }
    // Stable: each (type, price) range keeps the income source and authored order.
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return std::pair{a.type, a.price} < std::pair{b.type, b.price}; });
    return out;
}

core::Result<math::Fixed> income_production_multiplier(std::span<const ProductionReductionSource> sources,
    PlanetId planet, PlayerId player, TypeId type, bool price) {
    const auto key = std::pair{type, price};
    const auto first = std::lower_bound(sources.begin(), sources.end(), key,
        [](const auto& row, const auto& wanted) { return std::pair{row.type, row.price} < wanted; });
    const auto last = std::upper_bound(first, sources.end(), key,
        [](const auto& wanted, const auto& row) { return wanted < std::pair{row.type, row.price}; });
    const auto applies = [&](const ProductionReductionSource& source) {
        if (source.planet_source && source.galaxy_wide) return !source.intimidation && source.planet_owner == player;
        return source.planet == planet;
    };
    // The same per-category maximum as production_reduction_multiplier, in an inline buffer kept
    // in ascending category order; more categories than it holds take the general path.
    std::array<std::pair<std::uint32_t, math::Fixed>, 8> categories{};
    std::size_t count{};
    for (auto source = first; source != last; ++source) {
        if (!applies(*source)) continue;
        auto at = std::lower_bound(categories.begin(), categories.begin() + static_cast<std::ptrdiff_t>(count), source->category,
            [](const auto& row, auto category) { return row.first < category; });
        if (at != categories.begin() + static_cast<std::ptrdiff_t>(count) && at->first == source->category) {
            if (at->second < source->reduction) at->second = source->reduction;
            continue;
        }
        if (count == categories.size()) {
            std::vector<ProductionReduction> rows;
            for (auto row = first; row != last; ++row)
                if (applies(*row)) rows.push_back({row->id, row->category, row->reduction});
            return production_reduction_multiplier(rows, {}, price);
        }
        std::move_backward(at, categories.begin() + static_cast<std::ptrdiff_t>(count), categories.begin() + static_cast<std::ptrdiff_t>(count) + 1);
        *at = {source->category, source->reduction};
        ++count;
    }
    return combine_reductions(std::span(categories).first(count), price);
}

core::Result<math::Fixed> income_production_multiplier(const IncomeSetup& income,
    std::span<const Planet> planets, PlanetId planet, PlayerId player, TypeId type, bool price) {
    return income_production_multiplier(production_reduction_sources(income, planets), planet, player, type, price);
}

void session_detail::project_native_income(IncomeSetup& inputs, const IncomeSetup& schema,
    const PoliticalControlSetup* control, std::span<const Planet> planets, std::span<const Fleet> fleets,
    std::span<const DetachedUnit> detached_units, const ProductionSetup* production,
    std::span<const CensusObject> actors, std::vector<NativeIncomeSourceCandidate>& income_source_candidates) {
    for (std::size_t i = 0; i < inputs.planets.size(); ++i)
        inputs.planets[i].destroyed = schema.planets[i].destroyed;
    if (control) for (std::size_t i = 0; i < inputs.planets.size(); ++i)
        inputs.planets[i].destroyed = inputs.planets[i].destroyed || control->planets[i].destroyed;
    income_source_candidates.clear(); // retain the gather buffer across misses
    const auto add = [&](EntityId id, TypeId type, PlanetId planet, PlayerId owner, bool fallback = false) {
        if (profile(inputs, type)) income_source_candidates.push_back({{id, type, planet, owner, false, true}, fallback});
    };
    // Immutable identity gather; arithmetic runs in partitioned staging below.
    for (const auto& fleet : fleets) for (const auto& member : fleet.members)
        add(member.id, member.type, fleet.motion.transit ? 0 : fleet.orbit, fleet.owner);
    for (const auto& row : detached_units) add(row.member.id, row.member.type, row.planet, row.owner);
    if (control) for (const auto& planet : control->planets) for (const auto& row : planet.landed)
        add(row.id, row.type, planet.planet, row.owner);
    if (production) for (const auto& planet : production->planets) for (const auto& row : planet.objects)
        add(row.id, row.type, planet.planet, row.owner, true);
    // WGEP-175: an object registers the abilities of the type it is (current), not of the company it stands for.
    // WGEP-10/73/74: canonical actor writes recursively relocate carried heroes,
    // set their location to zero in transit, and remove them on losses. Reading
    // retained actors also covers detached/landed payloads without rewalking the
    // static contents graph or reviving a child after its destruction.
    for (const auto& actor : actors)
        if (actor.id != actor.planet && !actor.dead && !actor.delete_pending)
            add(actor.id, actor.current_type, actor.planet, actor.owner);
    // Match the former map's precedence exactly: last primary row, otherwise first
    // eligible production fallback. Stable sorting preserves the canonical gather order.
    std::stable_sort(income_source_candidates.begin(), income_source_candidates.end(),
        [](const auto& a, const auto& b) { return a.source.id < b.source.id; });
    inputs.sources.clear();
    for (std::size_t begin = 0; begin < income_source_candidates.size();) {
        auto end = begin + 1;
        while (end < income_source_candidates.size()
            && income_source_candidates[end].source.id == income_source_candidates[begin].source.id) ++end;
        auto selected = begin;
        for (auto i = begin; i < end; ++i)
            if (!income_source_candidates[i].fallback) selected = i;
        inputs.sources.push_back(income_source_candidates[selected].source);
        begin = end;
    }
    for (const auto& declared : schema.sources) {
        const auto at = std::lower_bound(inputs.sources.begin(), inputs.sources.end(), declared.id,
            [](const auto& row, auto id) { return row.id < id; });
        if (declared.planet_source) {
            auto source = declared;
            const auto economic = std::lower_bound(schema.planets.begin(), schema.planets.end(), source.planet,
                [](const auto& row, auto id) { return row.planet < id; });
            if (economic != schema.planets.end() && economic->planet == source.planet && economic->destroyed)
                source.enabled = false;
            if (control) {
                const auto surface = std::lower_bound(control->planets.begin(), control->planets.end(), source.planet,
                    [](const auto& row, auto id) { return row.planet < id; });
                if (surface != control->planets.end() && surface->planet == source.planet
                    && (surface->destroyed || surface->income_ability_terminated))
                    source.enabled = false;
            }
            source.owner = std::lower_bound(planets.begin(), planets.end(), source.planet, [](const auto& row, auto id) { return row.id < id; })->owner;
            if (at != inputs.sources.end() && at->id == source.id) *at = source;
            else inputs.sources.insert(at, source);
        } else if (at != inputs.sources.end() && at->id == declared.id) at->enabled = at->enabled && declared.enabled;
    }
}

// The shadow view's incremental income projection (PF #8542). The gather is split by container section so a view can
// drop and re-gather only the rows it edited; the resolution (one winner per identity, then the declared sources), the
// bonus and the contribution are the full projection's own functions, so the basis equals the full projection.
namespace {
using session_detail::IncomeSourceRow;
using session_detail::IncomeSourceRows;
void append_income_source(std::span<const EconomicType> types, std::uint64_t key, EntityId id, TypeId type, PlanetId planet,
    PlayerId owner, bool fallback, IncomeSourceRows& rows) {
    if (profile(types, type)) rows.push_back({key, {{id, type, planet, owner, false, true}, fallback}});
}
std::shared_ptr<const std::vector<EconomicSource>> resolve_income_sources(const IncomeSourceRows* const (&sections)[5],
    const IncomeSetup* schema, std::span<const Planet> planets, const PoliticalControlSetup* control) {
    std::vector<session_detail::NativeIncomeSourceCandidate> candidates;
    std::size_t total = 0;
    for (const auto* section : sections) total += section->size();
    candidates.reserve(total);
    for (const auto* section : sections) for (const auto& row : *section) candidates.push_back(row.candidate);
    // Same precedence as the full gather: last primary row, otherwise first eligible production fallback; the stable
    // sort keeps the canonical gather order inside one identity.
    std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) { return a.source.id < b.source.id; });
    auto sources = std::make_shared<std::vector<EconomicSource>>();
    for (std::size_t begin = 0; begin < candidates.size();) {
        auto end = begin + 1;
        while (end < candidates.size() && candidates[end].source.id == candidates[begin].source.id) ++end;
        auto selected = begin;
        for (auto i = begin; i < end; ++i)
            if (!candidates[i].fallback) selected = i;
        sources->push_back(candidates[selected].source);
        begin = end;
    }
    if (schema) for (const auto& declared : schema->sources) {
        const auto at = std::lower_bound(sources->begin(), sources->end(), declared.id,
            [](const auto& row, auto id) { return row.id < id; });
        if (declared.planet_source) {
            auto source = declared;
            const auto economic = std::lower_bound(schema->planets.begin(), schema->planets.end(), source.planet,
                [](const auto& row, auto id) { return row.planet < id; });
            if (economic != schema->planets.end() && economic->planet == source.planet && economic->destroyed)
                source.enabled = false;
            if (control) {
                const auto surface = std::lower_bound(control->planets.begin(), control->planets.end(), source.planet,
                    [](const auto& row, auto id) { return row.planet < id; });
                if (surface != control->planets.end() && surface->planet == source.planet
                    && (surface->destroyed || surface->income_ability_terminated))
                    source.enabled = false;
            }
            source.owner = std::lower_bound(planets.begin(), planets.end(), source.planet, [](const auto& row, auto id) { return row.id < id; })->owner;
            if (at != sources->end() && at->id == source.id) *at = source;
            else sources->insert(at, source);
        } else if (at != sources->end() && at->id == declared.id) at->enabled = at->enabled && declared.enabled;
    }
    return sources;
}
// One section after the edits: rows of the changed keys dropped, the current rows of those keys gathered in key order.
// `gather(key, rows)` appends the candidates of the container row that carries `key` now (nothing if it is gone).
template<class Gather>
std::shared_ptr<const IncomeSourceRows> update_income_section(const std::shared_ptr<const IncomeSourceRows>& old,
    const std::vector<std::uint64_t>& changed, Gather&& gather, std::size_t& regathered) {
    IncomeSourceRows added;
    for (const auto key : changed) gather(key, added);
    regathered += added.size();
    // A section is ascending by key (the container order its rows are gathered in) and `changed` is ascending, so the old rows
    // of one changed key are one run found by binary search: the section is unchanged when every run equals what was
    // gathered for its key, and only then is it not rebuilt (the vector compare of the whole section is gone).
    const auto by_key = [](const IncomeSourceRow& row, std::uint64_t key) { return row.key < key; };
    const auto key_of = [](std::uint64_t key, const IncomeSourceRow& row) { return key < row.key; };
    bool same = true;
    std::size_t next = 0;
    for (const auto key : changed) {
        const auto first = std::lower_bound(old->begin(), old->end(), key, by_key);
        const auto last = std::upper_bound(first, old->end(), key, key_of);
        auto end = next;
        while (end < added.size() && added[end].key == key) ++end;
        if (static_cast<std::size_t>(last - first) != end - next || !std::equal(first, last, added.begin() + static_cast<std::ptrdiff_t>(next))) { same = false; break; }
        next = end;
    }
    if (same) return old;
    auto out = std::make_shared<IncomeSourceRows>();
    out->reserve(old->size() + added.size());
    next = 0;
    auto at = old->begin();
    for (const auto key : changed) {
        const auto first = std::lower_bound(at, old->end(), key, by_key);
        out->insert(out->end(), at, first);
        at = std::upper_bound(first, old->end(), key, key_of);
        while (next < added.size() && added[next].key == key) out->push_back(added[next++]);
    }
    out->insert(out->end(), at, old->end());
    return out;
}
std::vector<std::pair<PlanetId, math::Fixed>> income_rows(const FiscalSetup& fiscal, std::span<const PlanetIncomeContribution> contributions) {
    std::vector<std::pair<PlanetId, math::Fixed>> rows;
    rows.reserve(contributions.size());
    for (std::size_t i = 0; i < contributions.size(); ++i) rows.emplace_back(fiscal.planets[i].planet, contributions[i].total);
    return rows;
}
} // namespace

void session_detail::gather_fleet_income_sources(std::span<const EconomicType> types, const Fleet& fleet, IncomeSourceRows& rows) {
    for (const auto& member : fleet.members)
        append_income_source(types, fleet.id, member.id, member.type, fleet.motion.transit ? 0 : fleet.orbit, fleet.owner, false, rows);
}
void session_detail::gather_detached_income_sources(std::span<const EconomicType> types, const DetachedUnit& row, IncomeSourceRows& rows) {
    append_income_source(types, row.member.id, row.member.id, row.member.type, row.planet, row.owner, false, rows);
}
void session_detail::gather_landed_income_sources(std::span<const EconomicType> types, const ControlPlanet& planet, IncomeSourceRows& rows) {
    for (const auto& row : planet.landed) append_income_source(types, planet.planet, row.id, row.type, planet.planet, row.owner, false, rows);
}
void session_detail::gather_production_income_sources(std::span<const EconomicType> types, const PlanetProduction& planet, IncomeSourceRows& rows) {
    for (const auto& row : planet.objects) append_income_source(types, planet.planet, row.id, row.type, planet.planet, row.owner, true, rows);
}
void session_detail::gather_actor_income_sources(std::span<const EconomicType> types, const CensusObject& actor, IncomeSourceRows& rows) {
    // WGEP-10/73/74: the retained actors also cover detached/landed payloads; see project_native_income.
    if (actor.id != actor.planet && !actor.dead && !actor.delete_pending)
        append_income_source(types, actor.id, actor.id, actor.current_type, actor.planet, actor.owner, false, rows);
}

std::shared_ptr<const IncomeProjectionBasis> session_detail::project_native_income_basis(const NativeIncomeProjectionState& state,
    const std::shared_ptr<const IncomeProjectionBasis>& previous, const NativeIncomeDelta* delta, const PartitionExecutor& executor,
    NativeIncomeBasisWork* work) {
    NativeIncomeBasisWork local; auto& counts = work ? *work : local;
    const auto types = state.schema ? std::span<const EconomicType>(state.schema->types) : std::span<const EconomicType>{};
    const bool incremental = previous && delta && previous->fleets && previous->detached && previous->landed
        && previous->production && previous->actors && previous->sources && previous->inactive_planets;
    auto basis = std::make_shared<IncomeProjectionBasis>();
    const auto changed_section = [&](const std::shared_ptr<const IncomeSourceRows>& old, const auto* keys, auto&& gather) {
        return keys && !keys->empty() ? update_income_section(old, *keys, gather, counts.rows_regathered) : old;
    };
    if (incremental) {
        basis->inactive_planets = previous->inactive_planets;
        if (delta->landed && state.control) {
            std::shared_ptr<std::vector<PlanetId>> changed;
            for (const auto key : *delta->landed) {
                const auto surface = std::lower_bound(state.control->planets.begin(), state.control->planets.end(), key,
                    [](const auto& row, auto id) { return row.planet < id; });
                const bool inactive = surface != state.control->planets.end() && surface->planet == key
                    && (surface->destroyed || surface->income_ability_terminated);
                const auto& current = changed ? *changed : *basis->inactive_planets;
                const auto at = std::lower_bound(current.begin(), current.end(), key);
                if ((at != current.end() && *at == key) == inactive) continue;
                if (!changed) changed = std::make_shared<std::vector<PlanetId>>(*basis->inactive_planets);
                const auto target = std::lower_bound(changed->begin(), changed->end(), key);
                if (inactive) changed->insert(target, key); else changed->erase(target);
            }
            if (changed) basis->inactive_planets = std::move(changed);
        }
        basis->fleets = changed_section(previous->fleets, delta->fleets, [&](std::uint64_t key, IncomeSourceRows& rows) {
            const auto at = std::lower_bound(state.fleets.begin(), state.fleets.end(), key, [](const auto& row, auto id) { return row.id < id; });
            if (at != state.fleets.end() && at->id == key) gather_fleet_income_sources(types, *at, rows);
        });
        basis->detached = changed_section(previous->detached, delta->detached, [&](std::uint64_t key, IncomeSourceRows& rows) {
            const auto at = std::lower_bound(state.detached.begin(), state.detached.end(), key, [](const auto& row, auto id) { return row.member.id < id; });
            if (at != state.detached.end() && at->member.id == key) gather_detached_income_sources(types, *at, rows);
        });
        basis->landed = changed_section(previous->landed, delta->landed, [&](std::uint64_t key, IncomeSourceRows& rows) {
            if (!state.control) return;
            const auto at = std::lower_bound(state.control->planets.begin(), state.control->planets.end(), key, [](const auto& row, auto id) { return row.planet < id; });
            if (at != state.control->planets.end() && at->planet == key) gather_landed_income_sources(types, *at, rows);
        });
        basis->production = changed_section(previous->production, delta->production, [&](std::uint64_t key, IncomeSourceRows& rows) {
            if (!state.production) return;
            const auto at = std::lower_bound(state.production->planets.begin(), state.production->planets.end(), key, [](const auto& row, auto id) { return row.planet < id; });
            if (at != state.production->planets.end() && at->planet == key) gather_production_income_sources(types, *at, rows);
        });
        basis->actors = changed_section(previous->actors, delta->actors, [&](std::uint64_t key, IncomeSourceRows& rows) {
            const auto at = std::lower_bound(state.actors.begin(), state.actors.end(), key, [](const auto& row, auto id) { return row.id < id; });
            if (at != state.actors.end() && at->id == key) gather_actor_income_sources(types, *at, rows);
        });
    } else {
        auto inactive = std::make_shared<std::vector<PlanetId>>();
        if (state.control) for (const auto& row : state.control->planets)
            if (row.destroyed || row.income_ability_terminated) inactive->push_back(row.planet);
        basis->inactive_planets = std::move(inactive);
        auto fleets = std::make_shared<IncomeSourceRows>(), detached = std::make_shared<IncomeSourceRows>(),
            landed = std::make_shared<IncomeSourceRows>(), production = std::make_shared<IncomeSourceRows>(), actors = std::make_shared<IncomeSourceRows>();
        if (state.schema) {
            for (const auto& fleet : state.fleets) gather_fleet_income_sources(types, fleet, *fleets);
            for (const auto& row : state.detached) gather_detached_income_sources(types, row, *detached);
            if (state.control) for (const auto& planet : state.control->planets) gather_landed_income_sources(types, planet, *landed);
            if (state.production) for (const auto& planet : state.production->planets) gather_production_income_sources(types, planet, *production);
            for (const auto& actor : state.actors) gather_actor_income_sources(types, actor, *actors);
        }
        counts.rows_regathered += fleets->size() + detached->size() + landed->size() + production->size() + actors->size();
        basis->fleets = std::move(fleets); basis->detached = std::move(detached); basis->landed = std::move(landed);
        basis->production = std::move(production); basis->actors = std::move(actors);
    }
    const bool same_sections = incremental && basis->fleets == previous->fleets && basis->detached == previous->detached
        && basis->landed == previous->landed && basis->production == previous->production && basis->actors == previous->actors
        && basis->inactive_planets == previous->inactive_planets;
    if (same_sections) return previous;
    const IncomeSourceRows* const sections[5] = {basis->fleets.get(), basis->detached.get(), basis->landed.get(), basis->production.get(), basis->actors.get()};
    auto sources = resolve_income_sources(sections, state.schema, state.planets, state.control);
    ++counts.sources_rebuilt;
    if (incremental && *sources == *previous->sources) {
        // Same resolved sources: the bonus and the contributions read nothing else this view edits.
        basis->sources = previous->sources; basis->income = previous->income; basis->order = previous->order;
        return basis;
    }
    basis->sources = std::move(sources);
    ++counts.contributions_rebuilt;
    const IncomeSourceTables tables{types, state.schema ? std::span<const EconomicPlanet>(state.schema->planets) : std::span<const EconomicPlanet>{}, *basis->sources,
        state.income ? std::span<const IncomeWithdrawal>(state.income->withdrawn) : std::span<const IncomeWithdrawal>{}};
    const auto gambling = state.income ? std::span<const GamblingIncomeState>(state.income->gambling) : std::span<const GamblingIncomeState>{};
    auto bonuses = project_native_income_bonuses(state.schema ? &tables : static_cast<const IncomeSourceTables*>(nullptr), gambling, state.planets, state.base_credits, executor);
    if (bonuses) {
        auto contributions = project_native_income_contributions(*state.fiscal, state.planets, state.base_credits, state.control, state.corruption,
            state.income, bonuses.value(), *state.edges, executor);
        if (contributions) basis->income = income_rows(*state.fiscal, contributions.value());
    }
    return basis;
}

std::optional<std::vector<std::pair<PlanetId, math::Fixed>>> session_detail::project_native_income_full(
    const NativeIncomeProjectionState& state, const PartitionExecutor& executor, std::vector<EconomicSource>* sources) {
    std::optional<IncomeSetup> inputs;
    std::vector<NativeIncomeSourceCandidate> candidates;
    if (state.schema) {
        inputs = *state.schema;
        project_native_income(*inputs, *state.schema, state.control, state.planets, state.fleets, state.detached, state.production, state.actors, candidates);
        if (sources) *sources = inputs->sources;
    }
    const auto gambling = state.income ? std::span<const GamblingIncomeState>(state.income->gambling) : std::span<const GamblingIncomeState>{};
    const auto withdrawn = state.income ? std::span<const IncomeWithdrawal>(state.income->withdrawn) : std::span<const IncomeWithdrawal>{};
    auto bonuses = project_native_income_bonuses(inputs ? &*inputs : nullptr, withdrawn, gambling, state.planets, state.base_credits, executor);
    if (!bonuses) return std::nullopt;
    auto contributions = project_native_income_contributions(*state.fiscal, state.planets, state.base_credits, state.control, state.corruption,
        state.income, bonuses.value(), *state.edges, executor);
    if (!contributions) return std::nullopt;
    return income_rows(*state.fiscal, contributions.value());
}

const IncomeSetup& GalacticSession::Impl::live_income_inputs() const {
    if (gathered_income_inputs && income_gather_generation == income_input_generation)
        return *gathered_income_inputs;
    if (!gathered_income_inputs) gathered_income_inputs = *setup.income;
    auto& inputs = *gathered_income_inputs;
    std::vector<DetachedUnit> detached;
    detached.reserve(detached_units.size());
    for (const auto& [id, row] : detached_units) { (void)id; detached.push_back(row); }
    session_detail::project_native_income(inputs, *setup.income, control ? &*control : nullptr,
        sorted_planets(), sorted_fleets(), detached, production ? &*production : nullptr, actor_inputs(), income_source_candidates);
    income_sources_gathered += income_source_candidates.size();
    income_gather_generation = income_input_generation;
    return inputs;
}

static bool set_modifier_order(std::vector<IncomeModifierIdentity>& order, PlanetId planet, PlanetIncomeForecast::Line::Kind kind,
    EntityId source, bool present) {
    const IncomeModifierIdentity key{planet, source, static_cast<std::uint8_t>(kind)};
    const auto first = std::lower_bound(order.begin(), order.end(), planet,
        [](const auto& entry, auto id) { return entry.planet < id; });
    const auto last = std::upper_bound(first, order.end(), planet,
        [](auto id, const auto& entry) { return id < entry.planet; });
    const auto at = std::find(first, last, key);
    if (present && at == last) order.insert(last, key);
    else if (!present && at != last) order.erase(at);
    else return false;
    return true;
}

void GalacticSession::Impl::set_income_modifier_order(PlanetId planet, PlanetIncomeForecast::Line::Kind kind,
    EntityId source, bool present) {
    if (!income || !set_modifier_order(income->modifier_order, planet, kind, source, present)) return;
    dirty[static_cast<std::size_t>(StateSection::income)] = true;
    income_breakdown_key = 0;
}

void GalacticSession::Impl::refresh_income_modifiers(PlanetId planet, const PlanetIncomeContribution& row) {
    using Kind = PlanetIncomeForecast::Line::Kind;
    set_income_modifier_order(planet, Kind::base, {}, true);
    set_income_modifier_order(planet, Kind::alignment, {}, row.alignment.raw() != 0);
    set_income_modifier_order(planet, Kind::political, {}, row.political.raw() != 0);
    set_income_modifier_order(planet, Kind::trade, {}, row.trade.raw() != 0);
}

void GalacticSession::Impl::refresh_shown_income_modifiers(const PartitionExecutor& executor) {
    if (!income || !setup.fiscal || !observer) return;
    const auto current = sorted_planets();
    const auto contributions = forecast_contributions(executor, current);
    if (!contributions || contributions.value().size() != current.size()) return; // the payment reports a failed calculation
    ShownIncome next{income_forecast_rebuilds, std::vector<std::uint8_t>(current.size())};
    const auto human = [&](PlayerId player) {
        return std::binary_search(observer->human_observers.begin(), observer->human_observers.end(), player);
    };
    for (std::size_t i = 0; i < current.size(); ++i) next.planets[i] = human(current[i].owner);
    // WGUI-13: either bit shows the actual income. The records hold one row per player and planet, in planet order.
    constexpr auto income_known = bit(Intelligence::income) | bit(Intelligence::income_breakdown);
    if (observer->planets.size() == current.size())
        for (std::size_t i = 0; i < observer->records.size(); ++i)
            if ((observer->records[i].mask & income_known) && human(observer->records[i].player)) next.planets[i % current.size()] = 1;
    if (shown_income && shown_income->forecast == next.forecast && shown_income->planets == next.planets) return;
    for (std::size_t i = 0; i < current.size(); ++i) {
        const auto& row = contributions.value()[i];
        if (next.planets[i] && !row.blocked) refresh_income_modifiers(current[i].id, row); // WGEP-05: a blocked planet returns first
    }
    shown_income = std::move(next);
}

bool session_detail::reconcile_income_order(IncomeState& state, const IncomeSourceTables& live,
    std::span<const Planet> owners) {
    return reconcile_income_order(state.modifier_order, state.gambling, live, owners);
}

bool session_detail::reconcile_income_order(std::vector<IncomeModifierIdentity>& order, std::span<const GamblingIncomeState> gambling,
    const IncomeSourceTables& live, std::span<const Planet> owners) {
    // WGEP-10/77: loss, departure and qualifying ownership changes remove the
    // old source; a later activation or arrival installs a new entry at the end.
    using Kind = PlanetIncomeForecast::Line::Kind;
    std::vector<IncomeModifierIdentity> active;
    // The keys are looked up in sorted vectors, not node sets: the lookups and so the resulting order are the same.
    std::vector<std::pair<PlanetId, EntityId>> active_keys;
    active.reserve(live.sources.size()); active_keys.reserve(live.sources.size());
    for (const auto& source : live.sources) {
        const auto* type = profile(live, source.type);
        const auto owner = std::lower_bound(owners.begin(), owners.end(), source.planet,
            [](const auto& value, auto id) { return value.id < id; });
        // WGEP-10: the planet's owner collects every source there; only a withdrawal has ended one.
        if (!source.enabled || !type || !type->mining || !location(live, source.planet)
            || owner == owners.end() || owner->id != source.planet
            || income_withdrawn(live.withdrawn, source.planet, source.id)) continue;
        active.push_back({source.planet, source.id, static_cast<std::uint8_t>(Kind::source)});
        active_keys.emplace_back(source.planet, source.id);
    }
    std::sort(active_keys.begin(), active_keys.end());
    const auto old_size = order.size();
    std::erase_if(order, [&](const auto& entry) {
        if (entry.kind == static_cast<std::uint8_t>(Kind::source))
            return !std::binary_search(active_keys.begin(), active_keys.end(), std::pair{entry.planet, entry.source});
        if (entry.kind != static_cast<std::uint8_t>(Kind::gambling)) return false;
        const auto source = std::lower_bound(live.sources.begin(), live.sources.end(), entry.source,
            [](const auto& value, auto id) { return value.id < id; });
        const auto old = std::lower_bound(gambling.begin(), gambling.end(), entry.source,
            [](const auto& value, auto id) { return value.source < id; });
        const auto owner = std::lower_bound(owners.begin(), owners.end(), entry.planet,
            [](const auto& value, auto id) { return value.id < id; });
        if (source == live.sources.end() || source->id != entry.source || !source->enabled
            || source->planet != entry.planet || old == gambling.end() || old->source != entry.source
            || owner == owners.end() || owner->id != entry.planet) return true;
        return !source->planet_source && owner->owner != old->planet_owner
            && (old->planet_owner == 0 || old->planet_owner == source->owner);
    });
    bool changed = order.size() != old_size;
    std::vector<std::pair<PlanetId, EntityId>> retained;
    for (const auto& entry : order)
        if (entry.kind == static_cast<std::uint8_t>(Kind::source)) retained.emplace_back(entry.planet, entry.source);
    std::sort(retained.begin(), retained.end());
    for (const auto& entry : active)
        if (!std::binary_search(retained.begin(), retained.end(), std::pair{entry.planet, entry.source}))
            changed |= set_modifier_order(order, entry.planet, Kind::source, entry.source, true);
    return changed;
}

void GalacticSession::Impl::reconcile_income_source_order() {
    // A story spawn batch commits hundreds of objects; re-gathering the whole galaxy after each one took minutes (#11054).
    // The batch's end reconciles once.
    if (snapshot_batch_depth || !income || income_order_generation == income_input_generation) return;
    const auto& live = live_income_inputs();
    const auto owners = sorted_planets();
    const session_detail::IncomeSourceTables tables{live.types, live.planets, live.sources, income->withdrawn};
    if (session_detail::reconcile_income_order(*income, tables, owners)) {
        dirty[static_cast<std::size_t>(StateSection::income)] = true;
        income_breakdown_key = 0;
    }
    income_order_generation = income_input_generation;
}

core::Result<void> GalacticSession::Impl::service_income(const PartitionExecutor& executor,
    std::uint64_t tick, std::vector<GalacticEvent>& events, bool sample) {
    if (!income) return core::Result<void>::success();
    reconcile_income_source_order();
    // The new rows come from the live gather and the saved rows; the whole saved state is neither copied nor compared
    // unless something in it actually changes (it used to be copied twice and compared in full on every tick).
    std::optional<gc_profile::Scope> part(std::in_place, gc_profile::Phase::inc_gather);
    const auto& live = live_income_inputs();
    const auto& saved_rows = income->gambling;
    part.emplace(gc_profile::Phase::inc_phase);
    const auto owners = sorted_planets();
    std::vector<std::optional<GamblingIncomeState>> rows(live.sources.size());
    std::vector<std::optional<GalacticEvent>> notices(rows.size());
    std::vector<std::optional<core::Diagnostic>> errors(rows.size());
    std::vector<std::uint32_t> draws(rows.size());
    constexpr std::uint32_t deadline_slot = 0xfffe000cU; // coordinator-reserved, GFC-09
    constexpr std::uint32_t sample_slot = 0xfffe000dU; // coordinator-reserved, WGEP-76
    const auto phase = executor.execute_phase("galactic-income-sources", tick_partition_count, [&](std::size_t partition) {
        for (std::size_t i = partition; i < rows.size(); i += tick_partition_count) {
            const auto& source = live.sources[i]; const auto* type = profile(live, source.type);
            if (!type || !type->gambling) continue;
            const auto& ability = *type->gambling;
            const auto* where = location(live, source.planet);
            const auto owner = std::lower_bound(owners.begin(), owners.end(), source.planet,
                [](const auto& value, auto id) { return value.id < id; });
            const bool valid = source.enabled && where && owner != owners.end()
                && owner->id == source.planet; // WGEP-76 has no source-owner comparison
            GamblingIncomeState row{source.id, source.planet, std::numeric_limits<std::uint32_t>::max(), {}};
            const auto old = std::lower_bound(saved_rows.begin(), saved_rows.end(), row.source,
                [](const auto& value, auto id) { return value.source < id; });
            if (old != saved_rows.end() && old->source == row.source) row = *old;
            // WGEP-77: an ownership callback removes a nonplanet source's old
            // contribution; the next due WGEP-76 service may install a new one.
            if (old != saved_rows.end() && old->source == row.source && !source.planet_source
                && owner != owners.end() && owner->id == source.planet && row.planet == source.planet
                && row.planet_owner != owner->owner && (row.planet_owner == 0 || row.planet_owner == source.owner)) row.income = {};
            if (!valid || row.planet != source.planet) { row.income = {}; row.planet = source.planet; }
            row.planet_owner = owner != owners.end() && owner->id == source.planet ? owner->owner : 0;
            if (!source.enabled) {
                row.scheduled = false; row.deadline = std::numeric_limits<std::uint32_t>::max();
            }
            if (source.enabled && ability.interval_frames && !row.scheduled) {
                // GFC-09: inclusive first phase; activation itself does not sample.
                tactical::CombatRandom random(setup.seed, clock.galactic_frame, row.source, deadline_slot);
                row.deadline = clock.galactic_frame + random.uniform(0, ability.interval_frames);
                draws[i] += random.draws(); row.scheduled = true;
            }
            if (sample && row.scheduled && clock.galactic_frame >= row.deadline) {
                if (valid) {
                    tactical::CombatRandom random(setup.seed, clock.galactic_frame, row.source, sample_slot);
                    const auto win = random.uniform(0, 32767), factor = random.uniform(0, 32767);
                    draws[i] += random.draws();
                    const auto index = static_cast<std::size_t>(owner - owners.begin());
                    auto value = gambling_income_sample(planet_base_credits(index), ability, win, factor);
                    if (!value) { errors[i] = value.error(); continue; }
                    row.income = value.value();
                    notices[i] = GalacticEvent{tick, GalacticEventKind::gambling_income_sampled, {0}, row.source, 0,
                        static_cast<std::uint64_t>(row.income.raw()), GalacticRejectReason::none};
                }
                // GFC-09: missing target still resets once; no catch-up loop.
                row.deadline = clock.galactic_frame + ability.interval_frames;
            }
            rows[i] = row;
        }
    });
    part.emplace(gc_profile::Phase::inc_commit);
    if (!phase) return core::Result<void>::failure(phase.error());
    for (const auto& error : errors) if (error) return core::Result<void>::failure(*error);
    std::vector<GamblingIncomeState> gambling;
    gambling.reserve(rows.size());
    auto random_draws = income->random_draws;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i]) gambling.push_back(*rows[i]);
        random_draws += draws[i];
    }
    // `income->inputs` is only ever assigned here, from the live gather, and the gather changes only with its
    // generation: when that generation is the one stored last time, the stored inputs are the live ones.
    const bool shortcut = income_inputs_stored == income_gather_generation;
    // Hash verification checks the shortcut like every other kept result in this area: a future writer of `income->inputs`
    // that forgets to reset `income_inputs_stored` would otherwise leave stale inputs silently, and the stale value is saved.
    if (shortcut && verify_cached_hash && income->inputs != live)
        throw std::runtime_error("galactic stored income inputs differ from the live gather");
    const bool inputs_equal = shortcut || income->inputs == live;
    using Kind = PlanetIncomeForecast::Line::Kind;
    for (const auto& old : income->gambling) {
        const auto next = std::lower_bound(gambling.begin(), gambling.end(), old.source,
            [](const auto& value, auto id) { return value.source < id; });
        const auto source = std::lower_bound(live.sources.begin(), live.sources.end(), old.source,
            [](const auto& value, auto id) { return value.id < id; });
        const bool ended = next == gambling.end() || next->source != old.source || next->planet != old.planet
            || source == live.sources.end() || source->id != old.source || !source->enabled
            || (!source->planet_source && next->planet_owner != old.planet_owner
                && (old.planet_owner == 0 || old.planet_owner == source->owner));
        if (ended) set_income_modifier_order(old.planet, Kind::gambling, old.source, false);
    }
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (notices[i] && rows[i]) set_income_modifier_order(rows[i]->planet, Kind::gambling, rows[i]->source, true);
    if (!inputs_equal || gambling != income->gambling || random_draws != income->random_draws) {
        if (!inputs_equal) income->inputs = live;
        income->gambling = std::move(gambling); income->random_draws = random_draws;
        dirty[15] = true;
    }
    income_inputs_stored = income_gather_generation;
    // WGEP-10: leaving the planet ends the withdrawn source too; the next arrival starts it again.
    if (!income->withdrawn.empty() && std::erase_if(income->withdrawn, [&](const IncomeWithdrawal& row) {
            const auto source = std::lower_bound(live.sources.begin(), live.sources.end(), row.source,
                [](const auto& value, auto id) { return value.id < id; });
            return source == live.sources.end() || source->id != row.source || source->planet != row.planet;
        }) > 0) dirty[15] = true;
    for (const auto& notice : notices) if (notice) events.push_back(*notice);
    return core::Result<void>::success();
}

static core::Result<std::vector<math::Fixed>> native_income_bonuses_core(
    const session_detail::IncomeSourceTables* source_inputs, std::span<const GamblingIncomeState> gambling, std::span<const Planet> current,
    std::span<const math::Fixed> base_credits, const PartitionExecutor& executor,
    std::vector<std::vector<PlanetIncomeForecast::Line>>* rows) {
    using Line = PlanetIncomeForecast::Line;
    std::vector<math::Fixed> totals(current.size());
    if (rows) rows->assign(current.size(), {});
    if (!source_inputs) return core::Result<std::vector<math::Fixed>>::success(std::move(totals));
    const auto& inputs = *source_inputs;
    std::vector<math::Fixed> bonuses(inputs.sources.size());
    std::vector<std::optional<core::Diagnostic>> errors(inputs.sources.size());
    // #6680: which sources the mining rule evaluated, so a source that yields zero still shows as a row.
    std::vector<std::uint8_t> evaluated(rows ? inputs.sources.size() : 0);
    // WGEP-168: with rows requested, each authored block of a source keeps its own value; `bonuses` is the sum of the blocks.
    std::vector<std::vector<std::pair<std::uint32_t, math::Fixed>>> blocks(rows ? inputs.sources.size() : 0);
    const auto phase = executor.execute_phase("galactic-income-bonuses", tick_partition_count, [&](std::size_t partition) {
        for (std::size_t i = partition; i < inputs.sources.size(); i += tick_partition_count) {
            const auto& source = inputs.sources[i];
            if (!source.enabled || !source.planet) continue;
            const auto planet = std::lower_bound(current.begin(), current.end(), source.planet,
                [](const auto& row, auto id) { return row.id < id; });
            if (planet == current.end() || planet->id != source.planet
                || income_withdrawn(inputs.withdrawn, source.planet, source.id)) continue;
            const auto* where = location(inputs, source.planet); const auto* type = profile(inputs, source.type);
            if (!where || !type || !type->mining) continue;
            const auto index = static_cast<std::size_t>(planet - current.begin());
            for_each_mining(*type, [&](std::uint32_t position, const PlanetIncomeAbility& mine) {
                if (errors[i]) return;
                auto value = mining_income_bonus(base_credits[index],
                    mine.percentage, mine.absolute, where->mining_colony, mine.colony_multiplier);
                if (!value) { errors[i] = value.error(); return; }
                auto sum = math::add(bonuses[i], value.value());
                if (!sum) { errors[i] = sum.error(); return; }
                bonuses[i] = sum.value();
                if (rows) blocks[i].emplace_back(position, value.value());
            });
            if (rows) evaluated[i] = 1;
        }
    });
    if (!phase) return core::Result<std::vector<math::Fixed>>::failure(phase.error());
    for (std::size_t i = 0; i < bonuses.size(); ++i) {
        if (errors[i]) return core::Result<std::vector<math::Fixed>>::failure(*errors[i]);
        const auto planet = std::lower_bound(current.begin(), current.end(), inputs.sources[i].planet,
            [](const auto& row, auto id) { return row.id < id; });
        if (planet == current.end() || planet->id != inputs.sources[i].planet) continue;
        const auto index = static_cast<std::size_t>(planet - current.begin());
        auto sum = math::add(totals[index], bonuses[i]);
        if (!sum) return core::Result<std::vector<math::Fixed>>::failure(sum.error());
        totals[index] = sum.value();
        if (rows && evaluated[i]) for (const auto& [position, value] : blocks[i]) {
            Line line{Line::Kind::source, inputs.sources[i].type, value};
            line.ability = position;
            line.source = inputs.sources[i].id;
            (*rows)[index].push_back(line);
        }
    }
    for (const auto& row : gambling) if (row.planet && row.income.raw()) {
        const auto source = std::lower_bound(inputs.sources.begin(), inputs.sources.end(), row.source,
            [](const auto& value, auto id) { return value.id < id; });
        if (source == inputs.sources.end() || source->id != row.source || !source->enabled || source->planet != row.planet) continue;
        const auto planet = std::lower_bound(current.begin(), current.end(), row.planet,
            [](const auto& value, auto id) { return value.id < id; });
        if (planet == current.end() || planet->id != row.planet) continue;
        const auto* where = location(inputs, row.planet);
        if (!where) continue;
        const auto index = static_cast<std::size_t>(planet - current.begin());
        auto sum = math::add(totals[index], row.income);
        if (!sum) return core::Result<std::vector<math::Fixed>>::failure(sum.error());
        totals[index] = sum.value();
        if (rows) (*rows)[index].push_back({Line::Kind::gambling, source->type, row.income, 0, row.source});
    }
    return core::Result<std::vector<math::Fixed>>::success(std::move(totals));
}

core::Result<std::vector<math::Fixed>> session_detail::project_native_income_bonuses(
    const IncomeSourceTables* source_inputs, std::span<const GamblingIncomeState> gambling, std::span<const Planet> current,
    std::span<const math::Fixed> base_credits, const PartitionExecutor& executor) {
    return native_income_bonuses_core(source_inputs, gambling, current, base_credits, executor, nullptr);
}
core::Result<std::vector<math::Fixed>> session_detail::project_native_income_bonuses(
    const IncomeSetup* source_inputs, std::span<const IncomeWithdrawal> withdrawn,
    std::span<const GamblingIncomeState> gambling, std::span<const Planet> current,
    std::span<const math::Fixed> base_credits, const PartitionExecutor& executor,
    std::vector<std::vector<PlanetIncomeForecast::Line>>* rows) {
    if (!source_inputs) return native_income_bonuses_core(nullptr, gambling, current, base_credits, executor, rows);
    const session_detail::IncomeSourceTables tables{source_inputs->types, source_inputs->planets, source_inputs->sources, withdrawn};
    return native_income_bonuses_core(&tables, gambling, current, base_credits, executor, rows);
}

core::Result<std::vector<math::Fixed>> GalacticSession::Impl::income_bonuses(const PartitionExecutor& executor) const {
    if (!income) return core::Result<std::vector<math::Fixed>>::success(std::vector<math::Fixed>(setup.planets.size()));
    const auto& inputs = live_income_inputs();
    const auto current = sorted_planets();
    std::vector<math::Fixed> base_credits; base_credits.reserve(current.size());
    for (std::size_t i = 0; i < current.size(); ++i) base_credits.push_back(planet_base_credits(i));
    return session_detail::project_native_income_bonuses(&inputs, income->withdrawn, income->gambling, current, base_credits, executor);
}

core::Result<std::vector<PlanetIncomeContribution>> session_detail::project_native_income_contributions(
    const FiscalSetup& fiscal, std::span<const Planet> current, std::span<const math::Fixed> base_credits,
    const PoliticalControlSetup* control, const EconomyCorruptionState* economy_corruption, const IncomeState* income,
    std::span<const math::Fixed> bonuses, const NativeIncomeEdges& income_edges, const PartitionExecutor& executor) {
    const auto* rules = fiscal.contributions ? &*fiscal.contributions : nullptr;
    std::vector<PlanetIncomeContribution> out(current.size());
    std::vector<std::optional<core::Diagnostic>> errors(current.size());
    // WGEP-05: the same unexpired-blocker predicate serves actual collection and the pure forecast.
    std::vector<std::uint8_t> blocked(current.size());
    if (income) for (const auto& row : income->blockers) {
        const auto at = std::lower_bound(current.begin(), current.end(), row.planet,
            [](const auto& p, auto id) { return p.id < id; });
        if (at != current.end() && at->id == row.planet) blocked[static_cast<std::size_t>(at - current.begin())] = 1;
    }
    const auto phase = executor.execute_phase("galactic-planet-income", tick_partition_count, [&](std::size_t partition) {
        for (std::size_t i = partition; i < current.size(); i += tick_partition_count) {
            // WGEP-05/75: zero before any source refresh or siphon subtraction; the
            // retained political/source state is not touched (collection skips `blocked`).
            if (blocked[i]) { out[i].blocked = true; continue; }
            math::Fixed like, opposing, route_factor, political_value;
            bool replace_political = false;
            const ControlPlayer* owner = nullptr;
            if (rules && control) {
                const auto row = std::lower_bound(control->players.begin(), control->players.end(), current[i].owner,
                    [](const auto& player, auto id) { return player.player < id; });
                if (row != control->players.end() && row->player == current[i].owner) owner = &*row;
                if (owner && !owner->neutral) {
                    auto curve = evaluate_income_curve(rules->political_curve, control->state[i].current);
                    if (!curve) { errors[i] = curve.error(); continue; }
                    political_value = curve.value(); replace_political = political_value.raw() > 0;
                }
            }
            if (rules) {
                const auto faction = std::lower_bound(rules->factions.begin(), rules->factions.end(), current[i].owner,
                    [](const auto& f, auto id) { return f.player < id; });
                // WGEP-75: nonneutral faction vs neutral planet is opposing too. CGS-16/RGC-17: "neutral" is the faction's own
                // mark, not its alignment enum; without control rows nothing carries the mark and the enum stands in.
                if (faction != rules->factions.end() && faction->player == current[i].owner
                    && !(owner ? owner->neutral : faction->alignment == IncomeAlignment::neutral)) {
                    if (faction->alignment == rules->planets[i].alignment) like = rules->planets[i].strength;
                    else opposing = rules->planets[i].strength;
                }
                for (const auto& [edge, other_index] : std::as_const(income_edges)[i]) {
                    const auto* other = &current[other_index];
                    bool allied = current[i].owner != 0 && current[i].owner == other->owner;
                    if (!allied && control) {
                        const auto relation = std::lower_bound(control->relations.begin(), control->relations.end(),
                            std::pair{current[i].owner, other->owner}, [](const auto& r, const auto& key) { return std::pair{r.player, r.other} < key; });
                        allied = relation != control->relations.end() && relation->player == current[i].owner
                            && relation->other == other->owner && relation->allied;
                    }
                    if (!allied || rules->routes[edge].factor.raw() <= 0) continue;
                    auto sum = math::add(route_factor, rules->routes[edge].factor);
                    if (!sum) { errors[i] = sum.error(); break; }
                    route_factor = sum.value();
                }
            }
            if (errors[i]) continue;
            // WGEP-06/14: last post-payment roll affects this cycle.
            auto value = planet_income_contribution(base_credits[i], // WGCH-143: ruined planets read their authored destroyed value
                economy_corruption ? economy_corruption->planets[i].factor : math::Fixed::from_raw(math::Fixed::scale), bonuses[i], like, opposing,
                rules ? rules->maximum_alignment_bonus : math::Fixed{},
                rules ? rules->maximum_alignment_penalty : math::Fixed{}, political_value, route_factor);
            if (!value) { errors[i] = value.error(); continue; }
            // WGEP-08/75: zero calculated contribution removes the source;
            // neutral/nonpositive curve returns retain it. Preview never writes it.
            if (rules && control && !replace_political) {
                value.value().political = control->state[i].political_income;
                auto total = math::add(value.value().total, value.value().political);
                if (!total) { errors[i] = total.error(); continue; }
                value.value().total = total.value();
            }
            out[i] = value.value();
        }
    });
    if (!phase) return core::Result<std::vector<PlanetIncomeContribution>>::failure(phase.error());
    for (const auto& error : errors) if (error) return core::Result<std::vector<PlanetIncomeContribution>>::failure(*error);
    return core::Result<std::vector<PlanetIncomeContribution>>::success(std::move(out));
}

core::Result<std::vector<PlanetIncomeContribution>> GalacticSession::Impl::income_contributions(const PartitionExecutor& executor) const {
    auto bonuses = income_bonuses(executor);
    if (!bonuses) return core::Result<std::vector<PlanetIncomeContribution>>::failure(bonuses.error());
    const auto current = sorted_planets();
    const auto& fiscal = *setup.fiscal;
    const auto* rules = fiscal.contributions ? &*fiscal.contributions : nullptr;
    // The route graph is immutable: index endpoints once, not on every fiscal query.
    if (rules && income_edges.size() != current.size()) {
        income_edges.resize(current.size());
        for (std::size_t i = 0; i < setup.routes.size(); ++i) {
            const auto from = std::lower_bound(current.begin(), current.end(), setup.routes[i].from,
                [](const auto& p, auto id) { return p.id < id; });
            const auto to = std::lower_bound(current.begin(), current.end(), setup.routes[i].to,
                [](const auto& p, auto id) { return p.id < id; });
            const auto a = static_cast<std::size_t>(from - current.begin());
            const auto b = static_cast<std::size_t>(to - current.begin());
            income_edges[a].push_back({i, b}); income_edges[b].push_back({i, a});
        }
    }
    std::vector<math::Fixed> base_credits; base_credits.reserve(current.size());
    for (std::size_t i = 0; i < current.size(); ++i) base_credits.push_back(planet_base_credits(i));
    return session_detail::project_native_income_contributions(fiscal, current, base_credits,
        control ? &*control : nullptr, economy_corruption ? &*economy_corruption : nullptr,
        income ? &*income : nullptr, bonuses.value(), income_edges, executor);
}

core::Result<std::span<const PlanetIncomeContribution>> GalacticSession::Impl::forecast_contributions(
    const PartitionExecutor& executor, const std::vector<Planet>& current) const {
    // Value keys cover every live consumer input; no clock/account/observer dependency.
    // The cache is derived, omitted from hashes/checkpoints and rebuilt after load.
    if (income) (void)live_income_inputs();
    const auto input_generation = income ? income_gather_generation : 0;
    const std::vector<ControlRelation> empty_relations;
    const std::vector<GamblingIncomeState> empty_gambling;
    const auto& relations = control ? control->relations : empty_relations;
    const auto& gambling = income ? income->gambling : empty_gambling;
    if (!income_forecast_cache || income_forecast_cache->planets != current
        || income_forecast_cache->relations != relations || income_forecast_cache->input_generation != input_generation
        || income_forecast_cache->control_generation != income_control_generation
        || income_forecast_cache->gambling != gambling) {
        auto values = income_contributions(executor);
        if (!values) return core::Result<std::span<const PlanetIncomeContribution>>::failure(values.error());
        income_forecast_cache = IncomeForecastCache{current, relations, input_generation, income_control_generation, gambling, std::move(values.value())};
        ++income_forecast_rebuilds;
    }
    return core::Result<std::span<const PlanetIncomeContribution>>::success(income_forecast_cache->values);
}

// WGEP-05/163..165: source-scoped Boolean income blockers. The ledger holds only
// unexpired rows (ordered expiry commits at the GC frame advance), so the OR of
// "unexpired modifiers" is "the planet has a row". Nothing else writes a row.
void GalacticSession::Impl::rebind_income_sources(PlanetId planet, PlayerId old_owner, PlayerId new_owner) {
    if (!income || old_owner == new_owner) return;
    auto& rows = income->withdrawn;
    for (const auto& source : live_income_inputs().sources) {
        if (source.planet != planet || source.planet_source) continue;
        const auto at = std::lower_bound(rows.begin(), rows.end(), std::pair{planet, source.id},
            [](const auto& row, const auto& key) { return std::pair{row.planet, row.source} < key; });
        const bool present = at != rows.end() && at->planet == planet && at->source == source.id;
        // WGEP-10: the old owner's objects (all of them if there was none) end; the new owner's start again.
        if (source.owner == new_owner) {
            if (!present) continue;
            rows.erase(at);
        } else if (!present && (old_owner == 0 || source.owner == old_owner)) {
            rows.insert(at, {planet, source.id});
        } else continue;
        dirty[15] = true;
    }
}

bool GalacticSession::Impl::income_blocked(PlanetId planet) const {
    if (!income) return false;
    const auto& rows = income->blockers;
    const auto at = std::lower_bound(rows.begin(), rows.end(), planet,
        [](const auto& row, auto id) { return row.planet < id; });
    return at != rows.end() && at->planet == planet;
}

void GalacticSession::Impl::apply_income_blocker(PlanetId planet, EntityId source,
    const std::optional<IncomeBlocker>& row) {
    auto& rows = income->blockers;
    auto at = std::lower_bound(rows.begin(), rows.end(), std::pair{planet, source},
        [](const auto& value, const auto& key) { return std::pair{value.planet, value.source} < key; });
    const bool present = at != rows.end() && at->planet == planet && at->source == source;
    if (row) { if (present) *at = *row; else rows.insert(at, *row); }
    else if (present) rows.erase(at);
    income_blocker_next_expiry = std::numeric_limits<std::uint64_t>::max();
    for (const auto& value : rows) income_blocker_next_expiry = std::min(income_blocker_next_expiry, value.first_expired_frame);
    dirty[static_cast<std::size_t>(StateSection::income)] = true;
    // Derived gathers, modifier breakdowns and the forecast cache all key on this generation.
    invalidate_income_inputs();
}

void GalacticSession::Impl::expire_income_blockers() {
    if (!income || income->blockers.empty() || clock.galactic_frame < income_blocker_next_expiry) return;
    auto& rows = income->blockers;
    rows.erase(std::remove_if(rows.begin(), rows.end(),
        [&](const auto& row) { return row.first_expired_frame <= clock.galactic_frame; }), rows.end());
    income_blocker_next_expiry = std::numeric_limits<std::uint64_t>::max();
    for (const auto& value : rows) income_blocker_next_expiry = std::min(income_blocker_next_expiry, value.first_expired_frame);
    dirty[static_cast<std::size_t>(StateSection::income)] = true;
    invalidate_income_inputs();
}

namespace {
core::Result<void> blocker_failure(std::string_view message) {
    return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
        std::string("income blocker: ") + std::string(message)));
}
constexpr std::uint8_t blocker_set = 1, blocker_remove = 2;
// Operation, planet, source, then the row being written (set) or removed (remove).
std::vector<std::uint8_t> blocker_journal(std::uint8_t operation, const IncomeBlocker& row) {
    std::vector<std::uint8_t> bytes;
    detail::put_u8(bytes, operation); detail::put_u64(bytes, row.planet); detail::put_u64(bytes, row.source);
    detail::put_u64(bytes, row.first_frame); detail::put_u64(bytes, row.first_expired_frame);
    return bytes;
}
} // namespace

core::Result<GalacticSession::IncomeBlockerReceipt> GalacticSession::halt_planet_credits(
    EntityId actor, PlanetId planet) {
    using Receipt = core::Result<IncomeBlockerReceipt>;
    auto& impl = *impl_;
    const auto refuse = [](std::string_view message) {
        return Receipt::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            std::string("income blocker: ") + std::string(message)));
    };
    if (impl.failed || !impl.income) return refuse("requires a live income section");
    if (!actor || !planet || !impl.planets.contains(planet)) return refuse("unknown actor or planet");
    // The actor is a live object of the same ordered gather the other income abilities use
    // (fleet members, detached units, landed forces, production objects); it acts on the
    // planet it is located on. Admission, price and actor consumption belong to the host.
    const auto& inputs = impl.live_income_inputs();
    const auto source = std::lower_bound(inputs.sources.begin(), inputs.sources.end(), actor,
        [](const auto& row, auto id) { return row.id < id; });
    if (source == inputs.sources.end() || source->id != actor || source->planet_source)
        return refuse("the sabotage actor is not a live object");
    if (source->planet != planet) return refuse("the sabotage actor is not on the target planet");
    // The authored profile is data: any registered type with a halt ability may write.
    const auto* type = profile(inputs, source->type);
    if (!type || !type->credit_halt) return refuse("actor type has no authored credit-halt ability");
    auto frames = halt_frames(type->credit_halt->seconds);
    if (!frames) return Receipt::failure(frames.error());
    // A zero-length authored halt is never true for any frame: nothing registers.
    if (!frames.value()) return Receipt::success({false, 0});
    const auto first = impl.clock.galactic_frame;
    if (frames.value() > galactic_max_ticks || first > galactic_max_ticks - frames.value())
        return refuse("authored halt exceeds the galactic tick bound");
    const auto& rows = impl.income->blockers;
    const auto live = std::lower_bound(rows.begin(), rows.end(), std::pair{planet, actor},
        [](const auto& value, const auto& key) { return std::pair{value.planet, value.source} < key; });
    if (live != rows.end() && live->planet == planet && live->source == actor)
        return Receipt::success({false, live->first_expired_frame}); // never duplicate or extend
    const IncomeBlocker row{planet, actor, first, first + frames.value()};
    if (auto recorded = append_native_effect(NativeEffectKind::income_block, blocker_journal(blocker_set, row)); !recorded)
        return Receipt::failure(recorded.error());
    impl.apply_income_blocker(planet, actor, row);
    impl.refresh_snapshot();
    return Receipt::success({true, row.first_expired_frame});
}

core::Result<bool> GalacticSession::remove_income_blocker(PlanetId planet, EntityId source) {
    auto& impl = *impl_;
    if (impl.failed || !impl.income || !planet || !source)
        return core::Result<bool>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "income blocker: removal requires a live income section and identities"));
    const auto& rows = impl.income->blockers;
    const auto live = std::lower_bound(rows.begin(), rows.end(), std::pair{planet, source},
        [](const auto& value, const auto& key) { return std::pair{value.planet, value.source} < key; });
    if (live == rows.end() || live->planet != planet || live->source != source)
        return core::Result<bool>::success(false); // no duplicate journal for an absent source
    const IncomeBlocker removed = *live;
    if (auto recorded = append_native_effect(NativeEffectKind::income_block, blocker_journal(blocker_remove, removed)); !recorded)
        return core::Result<bool>::failure(recorded.error());
    impl.apply_income_blocker(planet, source, std::nullopt);
    impl.refresh_snapshot();
    return core::Result<bool>::success(true);
}

core::Result<void> GalacticSession::Impl::replay_income_blocker(GalacticSession&, const NativeEffect& effect) {
    sim::detail::Reader in(effect.payload);
    std::uint8_t operation{}; IncomeBlocker row;
    if (!in.read_u8(operation) || (operation != blocker_set && operation != blocker_remove)
        || !in.read_u64(row.planet) || !in.read_u64(row.source) || !in.read_u64(row.first_frame)
        || !in.read_u64(row.first_expired_frame) || in.remaining() || !income || !row.planet || !row.source
        || row.first_expired_frame <= row.first_frame || row.first_expired_frame > galactic_max_ticks
        || !planets.contains(row.planet))
        return blocker_failure("invalid journal");
    const auto& rows = income->blockers;
    const auto at = std::lower_bound(rows.begin(), rows.end(), std::pair{row.planet, row.source},
        [](const auto& value, const auto& key) { return std::pair{value.planet, value.source} < key; });
    const bool present = at != rows.end() && at->planet == row.planet && at->source == row.source;
    // Reconstruction never duplicates or extends: the recorded absolute frames are
    // applied as written, a set needs an absent source that has not yet expired, and a
    // removal must name the exact retained row.
    if (operation == blocker_set) {
        if (present || row.first_frame > clock.galactic_frame || row.first_expired_frame <= clock.galactic_frame)
            return blocker_failure("reconstruction differs from the retained ledger");
        apply_income_blocker(row.planet, row.source, row);
    } else {
        if (!present || *at != row) return blocker_failure("reconstruction differs from the retained ledger");
        apply_income_blocker(row.planet, row.source, std::nullopt);
    }
    refresh_snapshot();
    return core::Result<void>::success();
}

void GalacticSession::Impl::publish_income_modifiers(EconomyForecast& value,
    const std::vector<Planet>& current_planets) const {
    if (!income) return;
    const auto& inputs = live_income_inputs();
    if (income_modifier_generation != income_gather_generation) {
        income_modifiers.resize(value.planets.size());
        for (auto& row : income_modifiers) {
            if (!row) row.emplace(); else row->clear();
        }
        for (const auto& source : inputs.sources) {
            if (!source.enabled) continue;
            const auto at = std::lower_bound(value.planets.begin(), value.planets.end(), source.planet,
                [](const auto& row, auto id) { return row.planet < id; });
            const auto owner = std::lower_bound(current_planets.begin(), current_planets.end(), source.planet,
                [](const auto& row, auto id) { return row.id < id; });
            const auto* type = profile(inputs, source.type);
            const auto* where = location(inputs, source.planet);
            // WGEP-05: an income-blocked planet's actual income is zero, so no source
            // modifier is part of its published breakdown.
            if (at == value.planets.end() || at->planet != source.planet || income_blocked(source.planet)
                || owner == current_planets.end() || owner->id != source.planet
                || income_withdrawn(income->withdrawn, source.planet, source.id)
                || !type || !type->mining || !where) continue;
            auto& modifiers = income_modifiers[static_cast<std::size_t>(at - value.planets.begin())];
            // WGEP-168: one modifier per authored block of the source.
            for_each_mining(*type, [&](std::uint32_t position, const PlanetIncomeAbility& mine) {
                if (!modifiers) return;
                auto amount = mining_income_bonus(at->basic, mine.percentage, mine.absolute,
                    where->mining_colony, mine.colony_multiplier);
                if (!amount) { modifiers.reset(); return; }
                PlanetIncomeForecast::Modifier row{source.type, amount.value()};
                row.ability = position;
                modifiers->push_back(row);
            });
        }
        income_modifier_generation = income_gather_generation;
        ++income_modifier_rebuilds;
    }
    // Snapshot ownership requires a copy; the retained gather and breakdown stay reusable.
    for (std::size_t i = 0; i < value.planets.size(); ++i) value.planets[i].modifiers = income_modifiers[i];
}

// #6680 GIB-01/02: each planet's income as named rows. The source rows come from the same projection the fiscal
// cycle sums (project_native_income_bonuses), the mechanism rows from the contribution it pays; whatever the named
// rows do not explain is an `other` row, so the rows always sum to the planet's actual income.
std::optional<std::vector<PlanetIncomeForecast::Line>> income_breakdown_rows(const PlanetIncomeContribution& row,
    math::Fixed basic, std::span<const PlanetIncomeForecast::Line> sources) {
    using Line = PlanetIncomeForecast::Line;
    std::vector<Line> out;
    // WGEP-05: a blocked planet earns nothing; its retained sources are not part of this cycle.
    if (row.blocked) { out.push_back({Line::Kind::blocked, {}, {}}); return out; }
    math::Fixed sum;
    const auto push = [&](Line::Kind kind, TypeId type, math::Fixed value, std::uint32_t ability = 0, EntityId source = {}) {
        Line line{kind, type, value};
        line.ability = ability; // WGEP-168: a source row keeps the position of its income block
        line.source = source;
        out.push_back(line);
        return math::try_add(sum, value, sum);
    };
    math::Fixed black_market;
    bool ok = push(Line::Kind::base, {}, basic) && math::try_subtract(row.base, basic, black_market);
    if (ok && black_market.raw()) ok = push(Line::Kind::black_market, {}, black_market);
    for (const auto& source : sources) if (ok) ok = push(source.kind, source.source_type, source.income, source.ability, source.source);
    ok = ok && push(Line::Kind::alignment, {}, row.alignment) && push(Line::Kind::political, {}, row.political)
        && push(Line::Kind::trade, {}, row.trade);
    math::Fixed other;
    if (!ok || !math::try_subtract(row.total, sum, other)) return std::nullopt;
    if (other.raw()) out.push_back({Line::Kind::other, {}, other});
    return out;
}

void GalacticSession::Impl::publish_income_breakdown(EconomyForecast& value,
    std::span<const PlanetIncomeContribution> contributions, const std::vector<Planet>& current_planets,
    const PartitionExecutor& executor) const {
    if (income_breakdown_key != income_forecast_rebuilds || income_breakdowns.size() != value.planets.size()) {
        income_breakdowns.assign(value.planets.size(), std::nullopt);
        std::vector<std::vector<PlanetIncomeForecast::Line>> sources;
        std::vector<math::Fixed> base_credits; base_credits.reserve(current_planets.size());
        for (std::size_t i = 0; i < current_planets.size(); ++i) base_credits.push_back(planet_base_credits(i));
        bool have_sources = true;
        if (income) {
            const auto& inputs = live_income_inputs();
            have_sources = session_detail::project_native_income_bonuses(&inputs, income->withdrawn, income->gambling, current_planets,
                base_credits, executor, &sources).has_value();
        } else sources.assign(current_planets.size(), {});
        if (have_sources && contributions.size() == value.planets.size() && sources.size() == value.planets.size())
            for (std::size_t i = 0; i < value.planets.size(); ++i) {
                income_breakdowns[i] = income_breakdown_rows(contributions[i], base_credits[i], sources[i]);
                if (!income || !income_breakdowns[i] || contributions[i].blocked) continue;
                const auto& order = income->modifier_order;
                const auto first = std::lower_bound(order.begin(), order.end(), value.planets[i].planet,
                    [](const auto& entry, auto id) { return entry.planet < id; });
                const auto last = std::upper_bound(first, order.end(), value.planets[i].planet,
                    [](auto id, const auto& entry) { return id < entry.planet; });
                std::map<std::pair<std::uint8_t, EntityId>, std::size_t> ranks;
                for (auto at = first; at != last; ++at)
                    ranks.emplace(std::pair{at->kind, at->source}, static_cast<std::size_t>(at - first));
                const auto rank = [&](const PlanetIncomeForecast::Line& line) {
                    // The black-market amount is our split of retail's base modifier (WGEP-177).
                    const auto kind = line.kind == PlanetIncomeForecast::Line::Kind::black_market
                        ? PlanetIncomeForecast::Line::Kind::base : line.kind;
                    const auto at = ranks.find({static_cast<std::uint8_t>(kind), line.source});
                    return at == ranks.end() ? ranks.size() : at->second;
                };
                std::stable_sort(income_breakdowns[i]->begin(), income_breakdowns[i]->end(),
                    [&](const auto& a, const auto& b) { return rank(a) < rank(b); });
            }
        income_breakdown_key = income_forecast_rebuilds;
    }
    for (std::size_t i = 0; i < value.planets.size(); ++i) value.planets[i].breakdown = income_breakdowns[i];
}

} // namespace eawr::sim::galactic
