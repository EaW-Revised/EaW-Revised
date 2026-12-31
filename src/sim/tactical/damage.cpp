#include "eawr/sim/tactical/damage.hpp"
#include "eawr/sim/tactical/combat.hpp"

#include "tactical_internal.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <string>

namespace eawr::sim::tactical {
namespace {

using math::Fixed;

[[nodiscard]] std::string fixed_decimal(const math::Fixed value) {
    const auto raw = value.raw();
    const auto magnitude =
        raw < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(raw) : static_cast<std::uint64_t>(raw);
    const auto scale = static_cast<std::uint64_t>(math::Fixed::scale);
    auto text = (raw < 0 ? std::string("-") : std::string{}) + std::to_string(magnitude / scale);
    auto remainder = magnitude % scale;
    if (remainder)
        text += '.';
    while (remainder) {
        remainder *= 10;
        text += static_cast<char>('0' + remainder / scale);
        remainder %= scale;
    }
    return text;
}

constexpr std::int64_t one_raw = Fixed::scale;
constexpr std::int64_t multiplier_limit_raw = max_damage_multiplier * Fixed::scale;
constexpr std::int64_t health_limit_raw = max_durability_health * Fixed::scale;
// The largest product of apply_hit: hit amount (saturated at max_hit_amount_whole, WAB-66) x curve value x armor
// multiplier, in whole units (DG-26's out-of-combat factor is clamped to keep it).
static_assert(max_hit_amount_whole * max_damage_multiplier * max_damage_multiplier
        <= std::numeric_limits<std::int64_t>::max() / Fixed::scale / 4
    && max_hit_damage <= max_hit_amount_whole,
    "the damage pipeline must stay in Q24");
constexpr std::int64_t curve_x_limit_raw = std::int64_t{3600} * Fixed::scale;
// The frames the retail curve sees for a unit never hit before (DG-05).
constexpr std::uint64_t never_hit_frames = 999'999;

// Rounded Q24 arithmetic that remembers its first failure, so a formula reads as one expression.
struct Arithmetic {
    std::optional<core::Diagnostic> error;
    bool saturating{};

    Fixed take(core::Result<Fixed> value, const bool negative = false) {
        if (!value) {
            if (!error) error = value.error();
            if (!saturating) return Fixed{};
            return Fixed::from_raw(negative ? std::numeric_limits<std::int64_t>::min()
                                            : std::numeric_limits<std::int64_t>::max());
        }
        return value.value();
    }
    Fixed add(const Fixed a, const Fixed b) { return take(math::add(a, b), a.raw() < 0); }
    Fixed sub(const Fixed a, const Fixed b) { return take(math::subtract(a, b), a.raw() < 0); }
    Fixed mul(const Fixed a, const Fixed b) { return take(math::multiply(a, b), (a.raw() < 0) != (b.raw() < 0)); }
    Fixed div(const Fixed a, const Fixed b) { return take(math::divide(a, b), (a.raw() < 0) != (b.raw() < 0)); }
};

[[nodiscard]] Fixed whole(const std::int64_t value) noexcept { return Fixed::from_raw(value * Fixed::scale); }

[[nodiscard]] Fixed clamp(const Fixed value, const Fixed low, const Fixed high) noexcept {
    return std::min(std::max(value, low), high);
}

// A pool plus a refresh, saturating instead of failing: the caller clamps the sum to the pool maximum, so the saturated
// value gives the same result as the exact one (WAB-65: the refresh times the ability factor can reach 2^63 raw).
[[nodiscard]] Fixed saturating_sum(const Fixed pool, const Fixed refresh) noexcept {
    constexpr auto top = std::numeric_limits<std::int64_t>::max();
    constexpr auto bottom = std::numeric_limits<std::int64_t>::min();
    if (refresh.raw() > 0 && pool.raw() > top - refresh.raw()) return Fixed::from_raw(top);
    if (refresh.raw() < 0 && pool.raw() < bottom - refresh.raw()) return Fixed::from_raw(bottom);
    return Fixed::from_raw(pool.raw() + refresh.raw());
}

// amount x factor for nonnegative operands; past int64 it is above every hull, which is all a hit needs.
[[nodiscard]] Fixed saturating_product(const Fixed amount, const Fixed factor) noexcept {
    Fixed product;
    return math::try_multiply(amount, factor, product) ? product : Fixed::from_raw(2 * max_raised_health_raw);
}

// DG-14: amount x alive / total, rounded to nearest like the checked path; when that path overflows (a refresh near
// the representable bound) the same share is taken from the split quotient and remainder, which cannot overflow
// because alive <= total.
[[nodiscard]] Fixed generator_share(const Fixed amount, const std::int64_t alive, const std::int64_t total) {
    Arithmetic probe;
    const auto shared = probe.div(probe.mul(amount, whole(alive)), whole(total));
    if (!probe.error) return shared;
    const auto quotient = amount.raw() / total;
    const auto remainder = amount.raw() % total;
    return Fixed::from_raw(quotient * alive + (remainder * alive + (remainder < 0 ? -total / 2 : total / 2)) / total);
}

// Set_Shields (DG-08): clamped to [0, max]; reaching zero starts the depletion effect unless it
// already runs, and a positive value outside the effect clears it.
void set_shields(const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state, const Fixed value,
    const std::uint64_t frame) noexcept {
    const auto clamped = clamp(value, Fixed{}, profile.max_shields);
    const bool active = shield_depleted(rules, state, frame);
    if (clamped.raw() <= 0 && !active) {
        state.depleted_frame = frame;
    }
    if (clamped.raw() > 0 && !active) {
        state.depleted_frame.reset();
    }
    state.shields = clamped;
}

[[nodiscard]] bool has_role(const DurabilityProfile& profile, const HardpointRole role) noexcept {
    return std::any_of(profile.hardpoints.begin(), profile.hardpoints.end(),
        [role](const HardpointProfile& hardpoint) { return hardpoint.role == role; });
}

// CubicInterpolator::Process: the natural spline's second derivatives (zero at both ends).
[[nodiscard]] std::vector<Fixed> spline_seconds(const std::vector<CurvePoint>& points, Arithmetic& q) {
    const auto n = points.size();
    std::vector<Fixed> second(n);
    std::vector<Fixed> u(n);
    for (std::size_t i = 1; i + 1 < n; ++i) {
        const auto sig = q.div(q.sub(points[i].x, points[i - 1].x), q.sub(points[i + 1].x, points[i - 1].x));
        const auto p = q.add(q.mul(sig, second[i - 1]), whole(2));
        second[i] = q.div(q.sub(sig, whole(1)), p);
        const auto slope = q.sub(q.div(q.sub(points[i + 1].y, points[i].y), q.sub(points[i + 1].x, points[i].x)),
            q.div(q.sub(points[i].y, points[i - 1].y), q.sub(points[i].x, points[i - 1].x)));
        u[i] = q.div(q.sub(q.div(q.mul(whole(6), slope), q.sub(points[i + 1].x, points[i - 1].x)), q.mul(sig, u[i - 1])), p);
    }
    if (n == 0) return second;
    second[n - 1] = Fixed{};
    for (std::size_t k = n - 1; k-- > 1;) {
        second[k] = q.add(q.mul(second[k], second[k + 1]), u[k]);
    }
    second[0] = Fixed{};
    return second;
}

} // namespace

void drain_shields(const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state,
    const Fixed amount, const std::uint64_t frame) noexcept {
    if (amount.raw() <= 0 || in_ion_storm(rules, state, frame)) return;
    if (shield_depleted(rules, state, frame)) {
        const auto increment = rules.depleted_increment_seconds.raw() * logical_frames_per_second / Fixed::scale;
        if (increment > 0) state.depleted_frame = std::min(frame, *state.depleted_frame + static_cast<std::uint64_t>(increment));
        return;
    }
    set_shields(profile, rules, state, Fixed::from_raw(std::max<std::int64_t>(0, state.shields.raw() - amount.raw())), frame);
}

void lower_shields(const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state,
    const Fixed amount, const std::uint64_t frame) noexcept {
    if (state.shields.raw() <= 0) return;
    set_shields(profile, rules, state, Fixed::from_raw(std::max<std::int64_t>(0, state.shields.raw() - amount.raw())), frame);
}

void empty_shields(const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state,
    const std::uint64_t frame) noexcept {
    set_shields(profile, rules, state, Fixed{}, frame);
}

void normalize_damage(DurabilityTable& table, core::LoadNoteBuffer& notes) {
    if (!table.damage) return;
    auto& rules = *table.damage;
    const auto record = [&](const char* code, const std::string& tag, const std::string& before,
                            const std::string& after, const std::string& message) {
        core::LoadNote note;
        note.code = code;
        note.tag = tag;
        const auto separator = message.find(": ");
        note.object = separator == std::string::npos ? "damage rules" : message.substr(0, separator);
        constexpr std::string_view prefix = "durability profile of type ";
        if (note.object.starts_with(prefix))
            note.object.erase(0, prefix.size());
        note.authored_value = before;
        note.action = core::LoadAction::clamped;
        note.effective_value = after;
        note.diagnostic_code = "EAWR-SIM-0305";
        note.message = message;
        notes.append(std::move(note));
    };
    const auto clamp_value = [&](Fixed& value, std::int64_t low, std::int64_t high, const char* tag,
                                 const std::string& message) {
        const auto before = value.raw();
        const auto after = std::clamp(before, low, high);
        if (before != after) {
            core::LoadNote helper_note;
            helper_note.code = "EAWR-LOAD-0110";
            core::LoadNoteBuffer temporary;
            const auto effective = core::clamp_note(before, low, high, std::move(helper_note), temporary);
            record("EAWR-LOAD-0110", tag, fixed_decimal(value), fixed_decimal(Fixed::from_raw(effective)), message);
            value = Fixed::from_raw(effective);
        }
    };
    clamp_value(rules.ion_storm_disable_seconds, 0, curve_x_limit_raw, "Ion_Storm_Shield_Disable_Time",
                "damage rules: ion-storm window must be between zero and one hour");
    clamp_value(rules.under_construction_multiplier, 0, multiplier_limit_raw, "Under_Construction_Damage_Multiplier",
                "damage rules: construction damage multiplier exceeds the arithmetic domain");
    if (rules.shield_recharge_frames == 0) {
        record("EAWR-LOAD-0111", "ShieldRechargeIntervalInSecs", "0", "1",
               "damage rules: the shield recharge interval must be at least one frame");
        rules.shield_recharge_frames = 1;
    }
    const auto depleted = "damage rules: depleted-shield values must be >= 0 and bounded by the health limit";
    clamp_value(rules.depleted_disable_seconds, 0, health_limit_raw, "Depleted_Shield_Disable_Time", depleted);
    clamp_value(rules.depleted_increment_seconds, 0, health_limit_raw, "Depleted_Shield_Damage_Increment", depleted);
    clamp_value(rules.depleted_regen_cap, 0, health_limit_raw, "Depleted_Shield_Regen_Cap", depleted);
    auto original_curve = rules.diminishing;
    for (auto& p : rules.diminishing) {
        p.x = Fixed::from_raw(std::clamp(p.x.raw(), std::int64_t{0}, curve_x_limit_raw));
        p.y = Fixed::from_raw(std::clamp(p.y.raw(), std::int64_t{0}, multiplier_limit_raw));
    }
    std::stable_sort(rules.diminishing.begin(), rules.diminishing.end(),
                     [](const auto& a, const auto& b) { return a.x < b.x; });
    std::vector<CurvePoint> unique;
    for (const auto& p : rules.diminishing) {
        if (!unique.empty() && unique.back().x == p.x) unique.back() = p;
        else
            unique.push_back(p);
    }
    if (unique.size() > max_curve_points) unique.resize(max_curve_points);
    rules.diminishing = std::move(unique);
    if (original_curve.size() > max_curve_points)
        record("EAWR-LOAD-0117", "Diminishing_Firepower", std::to_string(original_curve.size()),
               std::to_string(rules.diminishing.size()),
               "damage rules: the diminishing-firepower curve has more than " + std::to_string(max_curve_points) +
                   " points");
    if (rules.diminishing != original_curve)
        record("EAWR-LOAD-0112", "Diminishing_Firepower", std::to_string(original_curve.size()),
               std::to_string(rules.diminishing.size()),
               "damage rules: curve point needs x in [0, 3600] strictly increasing and y in [0, " +
                   std::to_string(max_damage_multiplier) + "]");
    {
        Arithmetic q;
        q.saturating = true;
        const auto second = spline_seconds(rules.diminishing, q);
        for (std::size_t i = 1; i < rules.diminishing.size() && !q.error; ++i) {
            const auto h = q.sub(rules.diminishing[i].x, rules.diminishing[i - 1].x);
            const auto magnitude = [](std::int64_t v) -> std::int64_t {
                return v == std::numeric_limits<std::int64_t>::min() ? std::numeric_limits<std::int64_t>::max()
                                                                     : std::llabs(v);
            };
            const auto reach =
                q.add(Fixed::from_raw(magnitude(second[i - 1].raw())), Fixed::from_raw(magnitude(second[i].raw())));
            (void)q.mul(q.mul(q.add(reach, reach), h), h);
        }
        const bool previous_fallback = rules.diminishing_linear_fallback;
        rules.diminishing_linear_fallback = q.error.has_value();
        if (q.error && !previous_fallback) {
            // Saturated spline intermediates cannot guarantee the curve evaluation; use
            // bounded linear interpolation instead.
            record("EAWR-LOAD-0116", "Diminishing_Firepower", "spline overflow", "bounded linear interpolation",
                   "damage rules: the diminishing-firepower curve overflows between its points");
        }
    }
    const auto old_damage = rules.damage_types, old_armor = rules.armor_types;
    const auto new_damage = std::min(old_damage, max_damage_types), new_armor = std::min(old_armor, max_damage_types);
    if (old_damage != new_damage || old_armor != new_armor ||
        rules.armor_mods.size() != static_cast<std::size_t>(old_damage) * old_armor) {
        std::vector<Fixed> matrix(static_cast<std::size_t>(new_damage) * new_armor, Fixed::from_raw(one_raw));
        for (std::size_t d = 0; d < new_damage; ++d)
            for (std::size_t a = 0; a < new_armor; ++a) {
            const auto old = d * static_cast<std::size_t>(old_armor) + a;
                if (old < rules.armor_mods.size())
                    matrix[d * new_armor + a] = rules.armor_mods[old];
        }
        record("EAWR-LOAD-0113", "Damage_To_Armor_Mod", std::to_string(old_damage) + "x" + std::to_string(old_armor),
               std::to_string(new_damage) + "x" + std::to_string(new_armor),
               "damage rules: the armor table must be damage types x armor types, each at most " +
                   std::to_string(max_damage_types));
        rules.damage_types = new_damage;
        rules.armor_types = new_armor;
        rules.armor_mods = std::move(matrix);
    }
    for (auto& value : rules.armor_mods)
        clamp_value(value, 0, multiplier_limit_raw, "Damage_To_Armor_Mod",
                    "damage rules: armor multipliers must be in [0, " + std::to_string(max_damage_multiplier) + "]");
    for (auto& profile : table.profiles) {
        const auto type_name = "type#" + std::to_string(profile.type_id);
        const auto context = "durability profile of type " + type_name;
        const auto shield = context + ": shields must be in [0, " + std::to_string(max_durability_health) + "]";
        clamp_value(profile.max_shields, 0, health_limit_raw, "Shield_Points", shield);
        clamp_value(profile.shield_refresh, 0, health_limit_raw, "Shield_Refresh_Rate", shield);
        const auto check_armor = [&](auto& armor, const char* tag) {
            if (armor == no_type_index || armor < rules.armor_types) return;
            record("EAWR-LOAD-0114", tag, std::to_string(armor), "no_type_index",
                   context + ": armor type index " + std::to_string(armor) + " is not in the table");
            armor = no_type_index;
        };
        check_armor(profile.armor_type, "Armor_Type");
        check_armor(profile.shield_armor_type, "Shield_Armor_Type");
        const auto energy = context + ": energy must be in [0, " + std::to_string(max_durability_health) + "]";
        clamp_value(profile.max_energy, 0, health_limit_raw, "Energy_Capacity", energy);
        clamp_value(profile.energy_refresh, 0, health_limit_raw, "Energy_Refresh_Rate", energy);
    }
    const auto asteroid = "damage rules: asteroid damage, probability or armor/default damage type is out of range";
    clamp_value(rules.asteroid_damage, 0, health_limit_raw, "Asteroid_Field_Damage", asteroid);
    clamp_value(rules.asteroid_rate, 0, one_raw, "Asteroid_Field_Damage_Rate", asteroid);
    if (rules.attacker_decay)
        clamp_value(*rules.attacker_decay, 0, multiplier_limit_raw, "AI_SpaceThreatDecayStep",
                    "damage rules: the attacker damage decay must be in [0, " + std::to_string(max_damage_multiplier) + "]");
    for (auto* type : {&rules.asteroid_damage_type, &rules.default_damage_type})
        if (*type != no_type_index && *type >= rules.damage_types) {
            record("EAWR-LOAD-0115", "Damage_Type", std::to_string(*type), "no_type_index", asteroid);
            *type = no_type_index;
    }
    clamp_value(rules.energy_to_shield, 0, multiplier_limit_raw, "EnergyToShieldExchangeRate",
                "damage rules: the energy-to-shield rate must be in [0, " + std::to_string(max_damage_multiplier) +
                    "]");
}

core::Result<void> validate_damage(const DurabilityTable& table) {
    const auto invalid = [](const std::string& message) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, message));
    };
    if (!table.damage) {
        return core::Result<void>::success();
    }
    const auto& rules = *table.damage;
    if (rules.under_construction_multiplier.raw() < 0 || rules.under_construction_multiplier.raw() > multiplier_limit_raw
        || !std::is_sorted(rules.under_construction_types.begin(), rules.under_construction_types.end())
        || std::adjacent_find(rules.under_construction_types.begin(), rules.under_construction_types.end())
            != rules.under_construction_types.end()) {
        return invalid("damage rules: invalid construction damage multiplier or type membership");
    }
    if (rules.ion_storm_disable_seconds.raw() < 0 || rules.ion_storm_disable_seconds.raw() > 3600 * Fixed::scale) {
        return invalid("damage rules: ion-storm window must be between zero and one hour");
    }
    if (rules.shield_recharge_frames == 0) {
        return invalid("damage rules: the shield recharge interval must be at least one frame");
    }
    for (const auto value : {rules.depleted_disable_seconds, rules.depleted_increment_seconds, rules.depleted_regen_cap}) {
        if (value.raw() < 0 || value.raw() > health_limit_raw) {
            return invalid("damage rules: depleted-shield values must be >= 0 and bounded by the health limit");
        }
    }
    if (rules.diminishing.size() > max_curve_points) {
        return invalid("damage rules: the diminishing-firepower curve has more than "
            + std::to_string(max_curve_points) + " points");
    }
    for (std::size_t index = 0; index < rules.diminishing.size(); ++index) {
        const auto& point = rules.diminishing[index];
        if (point.x.raw() < 0 || point.x.raw() > curve_x_limit_raw || point.y.raw() < 0
            || point.y.raw() > multiplier_limit_raw
            || (index != 0 && point.x <= rules.diminishing[index - 1].x)) {
            return invalid("damage rules: curve point " + std::to_string(index)
                + " needs x in [0, 3600] strictly increasing and y in [0, "
                + std::to_string(max_damage_multiplier) + "]");
        }
    }
    {
        // The curve must evaluate everywhere: its setup and, per interval, the largest curvature
        // term (|t^3 - t| <= 1 on [0, 1]) stay in Q24.
        Arithmetic q;
        const auto& points = rules.diminishing;
        const auto second = spline_seconds(points, q);
        for (std::size_t i = 1; i < points.size() && !q.error; ++i) {
            const auto h = q.sub(points[i].x, points[i - 1].x);
            const auto reach = q.add(
                Fixed::from_raw(second[i - 1].raw() == std::numeric_limits<std::int64_t>::min()
                    ? std::numeric_limits<std::int64_t>::max() : std::llabs(second[i - 1].raw())),
                Fixed::from_raw(second[i].raw() == std::numeric_limits<std::int64_t>::min()
                    ? std::numeric_limits<std::int64_t>::max() : std::llabs(second[i].raw())));
            // Twice the reach leaves room for the evaluation's rounding.
            (void)q.mul(q.mul(q.add(reach, reach), h), h);
        }
        if (q.error && !rules.diminishing_linear_fallback) {
            return invalid("damage rules: the diminishing-firepower curve overflows between its points");
        }
    }
    if (rules.damage_types > max_damage_types || rules.armor_types > max_damage_types
        || rules.armor_mods.size() != static_cast<std::size_t>(rules.damage_types) * rules.armor_types) {
        return invalid("damage rules: the armor table must be damage types x armor types, each at most "
            + std::to_string(max_damage_types));
    }
    for (const auto value : rules.armor_mods) {
        if (value.raw() < 0 || value.raw() > multiplier_limit_raw) {
            return invalid("damage rules: armor multipliers must be in [0, " + std::to_string(max_damage_multiplier) + "]");
        }
    }
    for (const auto& profile : table.profiles) {
        const auto context = "durability profile of type " + std::to_string(profile.type_id);
        if (profile.max_shields.raw() < 0 || profile.max_shields.raw() > health_limit_raw
            || profile.shield_refresh.raw() < 0 || profile.shield_refresh.raw() > health_limit_raw) {
            return invalid(context + ": shields must be in [0, " + std::to_string(max_durability_health) + "]");
        }
        for (const auto armor : {profile.armor_type, profile.shield_armor_type}) {
            if (armor != no_type_index && armor >= rules.armor_types) {
                return invalid(context + ": armor type index " + std::to_string(armor) + " is not in the table");
            }
        }
        if (profile.max_energy.raw() < 0 || profile.max_energy.raw() > health_limit_raw
            || profile.energy_refresh.raw() < 0 || profile.energy_refresh.raw() > health_limit_raw) {
            return invalid(context + ": energy must be in [0, " + std::to_string(max_durability_health) + "]");
        }
    }
    if (rules.attacker_decay && (rules.attacker_decay->raw() < 0 || rules.attacker_decay->raw() > multiplier_limit_raw)) {
        return invalid("damage rules: the attacker damage decay must be in [0, " + std::to_string(max_damage_multiplier) + "]");
    }
    if (rules.asteroid_damage.raw() < 0 || rules.asteroid_damage.raw() > health_limit_raw
        || rules.asteroid_rate.raw() < 0 || rules.asteroid_rate.raw() > one_raw
        || (rules.asteroid_damage_type != no_type_index && rules.asteroid_damage_type >= rules.damage_types)
        || (rules.default_damage_type != no_type_index && rules.default_damage_type >= rules.damage_types)) {
        return invalid("damage rules: asteroid damage, probability or armor/default damage type is out of range");
    }
    if (rules.energy_to_shield.raw() < 0 || rules.energy_to_shield.raw() > multiplier_limit_raw) {
        return invalid("damage rules: the energy-to-shield rate must be in [0, " + std::to_string(max_damage_multiplier) + "]");
    }
    return core::Result<void>::success();
}

bool has_energy_pool(const DurabilityProfile& profile, const DamageRules& rules) noexcept {
    return rules.energy_recharge_frames != 0 && profile.powered;
}

Fixed armor_multiplier(const DamageRules& rules, const std::uint32_t damage_type, const std::uint32_t armor_type) noexcept {
    if (damage_type >= rules.damage_types || armor_type >= rules.armor_types) {
        return Fixed::from_raw(one_raw);
    }
    return rules.armor_mods[static_cast<std::size_t>(damage_type) * rules.armor_types + armor_type];
}

core::Result<Fixed> diminishing_factor(const DamageRules& rules, const std::uint64_t frames) {
    const auto& points = rules.diminishing;
    if (points.empty()) {
        return core::Result<Fixed>::success(Fixed::from_raw(one_raw));
    }
    Arithmetic q;
    // Seconds since the last hit; the curve is flat beyond its last point, so larger gaps clamp.
    const auto capped = std::min<std::uint64_t>(frames, never_hit_frames);
    const auto x = q.div(whole(static_cast<std::int64_t>(capped)), whole(logical_frames_per_second));
    if (q.error) return core::Result<Fixed>::failure(*q.error);
    // CubicInterpolator::Interpolate: the first point above x; the end values outside the range.
    const auto above = std::upper_bound(points.begin(), points.end(), x,
        [](const Fixed value, const CurvePoint& point) { return value < point.x; });
    if (above == points.end()) return core::Result<Fixed>::success(points.back().y);
    if (above == points.begin()) return core::Result<Fixed>::success(points.front().y);

    const auto hi = static_cast<std::size_t>(above - points.begin());
    if (rules.diminishing_linear_fallback) {
        const auto lo = hi - 1;
        const auto t = q.div(q.sub(x, points[lo].x), q.sub(points[hi].x, points[lo].x));
        const auto value = q.add(points[lo].y, q.mul(t, q.sub(points[hi].y, points[lo].y)));
        if (q.error) {
            const auto endpoint = x.raw() - points[lo].x.raw() <= points[hi].x.raw() - x.raw()
                ? points[lo].y : points[hi].y;
            return core::Result<Fixed>::success(clamp(endpoint, Fixed{}, Fixed::from_raw(multiplier_limit_raw)));
        }
        return core::Result<Fixed>::success(clamp(value, Fixed{}, Fixed::from_raw(multiplier_limit_raw)));
    }
    const auto second = spline_seconds(points, q);

    const auto lo = hi - 1;
    const auto h = q.sub(points[hi].x, points[lo].x);
    const auto a = q.div(q.sub(points[hi].x, x), h);
    const auto b = q.div(q.sub(x, points[lo].x), h);
    const auto cube = [&](const Fixed t) { return q.sub(q.mul(q.mul(t, t), t), t); };
    const auto curve = q.div(q.mul(q.mul(q.add(q.mul(cube(a), second[lo]), q.mul(cube(b), second[hi])), h), h), whole(6));
    const auto value = q.add(q.add(q.mul(a, points[lo].y), q.mul(b, points[hi].y)), curve);
    if (q.error) return core::Result<Fixed>::failure(*q.error);
    // A spline can overshoot its points; the cap keeps apply_hit's products in Q24 and is far
    // above FoC's curve (at most about 1.18).
    return core::Result<Fixed>::success(clamp(value, Fixed{}, Fixed::from_raw(multiplier_limit_raw)));
}

bool shield_depleted(const DamageRules& rules, const DurabilityState& state, const std::uint64_t frame) noexcept {
    if (!state.depleted_frame || *state.depleted_frame > frame) {
        return false;
    }
    // (frame - depleted) / fps < disable time, compared exactly on raw values.
    const auto elapsed = static_cast<std::int64_t>(std::min<std::uint64_t>(frame - *state.depleted_frame, 1ULL << 30));
    return elapsed * Fixed::scale < rules.depleted_disable_seconds.raw() * logical_frames_per_second;
}

bool in_ion_storm(const DamageRules& rules, const DurabilityState& state, const std::uint64_t frame) noexcept {
    if (!state.ion_storm_contact || *state.ion_storm_contact > frame) return false;
    const auto elapsed = std::min<std::uint64_t>(frame - *state.ion_storm_contact, 1ULL << 30);
    return elapsed * Fixed::scale < static_cast<std::uint64_t>(std::max(rules.ion_storm_disable_seconds.raw(), std::int64_t{})) * logical_frames_per_second;
}

core::Result<HitOutcome> apply_hit(const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state,
    const Hit& hit, const std::uint64_t frame, const Fixed land_cover) {
    if (state.hardpoints.size() != profile.hardpoints.size()
        || (hit.hardpoint != hull_target && hit.hardpoint >= state.hardpoints.size()))
        return core::Result<HitOutcome>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "damage target disagrees with durability state"));
    HitOutcome outcome;
    outcome.routed_hardpoint = hit.hardpoint;
    // DG-40: retain collision/aiming and every hardpoint; script damage remains privileged.
    // TL-03: the per-unit script flag acts exactly like the scenario type flag.
    if ((profile.scenario_invulnerable || hit.target_script_invulnerable) && (hit.projectile || hit.ability_damage || hit.kind != HitKind::ordinary)) {
        return core::Result<HitOutcome>::success(outcome);
    }
    Arithmetic q;
    auto amount = std::max(hit.amount, Fixed{});
    // WHE-51: privileged script damage bypasses arrival protection, but still takes modes.
    if (!hit.bypass_take_damage_mode && hit.take_damage_multiplier.raw() != one_raw)
        amount = scale_hit_amount(amount, hit.take_damage_multiplier);
    if (hit.cause_damage_multiplier.raw() != one_raw) amount = scale_hit_amount(amount, hit.cause_damage_multiplier);
    const bool combat_damage = hit.projectile || hit.kind != HitKind::ordinary;
    if (hit.projectile) {
        if (hit.allow_diminishing_firepower && hit.internal_damage_misc) {
            // DG-05: projectile damage shrinks with the time since the target's last diminishing-
            // eligible hit. Outside this branch (either gate false) the last-hit frame does not
            // advance: a later eligible hit is unaffected by the ones skipped here.
            const auto since = state.last_hit_frame && *state.last_hit_frame <= frame ? frame - *state.last_hit_frame
                                                                                         : never_hit_frames;
            state.last_hit_frame = frame;
            auto factor = diminishing_factor(rules, since);
            if (!factor) return core::Result<HitOutcome>::failure(factor.error());
            amount = q.mul(amount, factor.value());
        }
    }
    // WCC-41: applies to the recipient's behavior, including scripted and environmental hits.
    // The immutable table avoids new mutable state and applies equally to redirected recipients.
    if (rules.under_construction_multiplier.raw() != one_raw
        && std::binary_search(rules.under_construction_types.begin(), rules.under_construction_types.end(), profile.type_id))
        amount = saturating_product(amount, rules.under_construction_multiplier);
    if (combat_damage) {
        // DG-26/WHZ-14: the target's combat defense modifier (a craft out of combat: -1, twice the
        // damage; #530 PU-38, an arriving unit -3 more). Independent of DG-05's two gates above:
        // It also applies to asteroid hits.
        if (hit.defense.raw() != 0) {
            const auto defense = std::clamp(hit.defense, whole(-4), whole(1));
            amount = std::min(q.mul(amount, q.sub(whole(1), defense)),
                Fixed::from_raw(max_hit_damage * max_damage_multiplier * Fixed::scale));
        }
        // LC-21/22: each land impact share takes its own material factor after defense.
        // Preserve the post-curve Q24 budget for armor even for very large mod factors.
        if (land_cover.raw() != one_raw && amount > Fixed{}) {
            constexpr auto limit = Fixed::from_raw(max_hit_amount_whole * max_damage_multiplier * Fixed::scale);
            Fixed covered;
            if (!math::try_multiply(amount, land_cover, covered)) covered = land_cover > Fixed{} ? limit : Fixed{};
            amount = std::clamp(covered, Fixed{}, limit);
        }
    }
    // DG-06, DG-07: the shield takes the damage first, scaled by the shield armor; what it does
    // not absorb goes on, scaled back. Scripted damage has no projectile, so the shield stage
    // uses the default damage type's multiplier (WCC-46, DG-20); the hull stage uses none.
    // EN-07: an energy-damage projectile then drains the pool with what the shield left, still
    // scaled by the shield armor, on a unit with a pool whether or not it has a shield.
    const bool drains = hit.projectile && hit.energy_damage && has_energy_pool(profile, rules);
    if ((profile.max_shields.raw() > 0 || drains) && amount.raw() > 0) {
        const auto modifier = armor_multiplier(
            rules, combat_damage ? hit.damage_type : rules.default_damage_type, hit.ability_armor.value_or(profile.shield_armor_type));
        // A scripted or land-ability kill carries the target's whole hull, which times the armor can pass int64 (#9971).
        // That much empties any shield; what the shield took then comes off the amount itself.
        Fixed shield_damage;
        const bool fits = math::try_multiply(amount, modifier, shield_damage);
        if (!fits) shield_damage = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        Fixed absorbed{};
        if (!hit.shield_stowed && profile.max_shields.raw() > 0 && (!hit.projectile || hit.shield_damage)) {
            if (in_ion_storm(rules, state, frame)) {
                // WHZ-32: the effective shield absorbs zero while its stored pool survives.
                outcome.storm_shield_branch = true;
            } else if (shield_depleted(rules, state, frame)) {
                // DG-09: a depleted shield absorbs nothing; each damaging hit may lengthen the effect.
                const auto increment = q.mul(rules.depleted_increment_seconds, whole(logical_frames_per_second));
                const auto frames = increment.raw() / Fixed::scale;
                if (shield_damage.raw() > 0 && frames > 0) {
                    state.depleted_frame = std::min(*state.depleted_frame + static_cast<std::uint64_t>(frames), frame);
                }
            } else {
                const auto before = state.shields;
                const auto after = std::max(q.sub(before, shield_damage), Fixed{});
                absorbed = q.sub(before, after);
                set_shields(profile, rules, state, after, frame);
                outcome.shields_depleted = before.raw() > 0 && after.raw() == 0;
            }
        }
        outcome.absorbed = absorbed;
        outcome.shield_absorbed = absorbed.raw() > 0 && absorbed >= shield_damage;
        auto rest = q.sub(shield_damage, absorbed);
        if (drains && rest.raw() > 0) {
            outcome.drained = std::min(rest, state.energy);
            state.energy = q.sub(state.energy, outcome.drained);
            rest = q.sub(rest, outcome.drained);
        }
        if (modifier.raw() > 0) {
            amount = fits ? q.div(rest, modifier) : q.sub(amount, q.div(q.sub(shield_damage, rest), modifier));
        }
    }
    // DG-10: the rest is scaled by the hull armor; a projectile without hitpoint damage stops here.
    if (combat_damage) {
        const auto hull_armor = hit.ability_armor.value_or(profile.armor_type);
        if (hit.hitpoint_damage && amount.raw() > 0) {
            outcome.armor_multiplier = armor_multiplier(rules, hit.damage_type, hull_armor);
        }
        amount = hit.hitpoint_damage ? q.mul(amount, armor_multiplier(rules, hit.damage_type, hull_armor)) : Fixed{};
    }
    if (q.error) return core::Result<HitOutcome>::failure(*q.error);
    // DG-11: a hit on a destroyable hardpoint that still has health damages only it; on a
    // destroyed one, nothing; any other hit damages the hull (HD-02, HD-20, HD-21).
    const auto hull_before = state.hull;
    outcome.damage = apply_damage(profile, state, hit.hardpoint, amount);
    // SCK-01 (debug build, direct damage): a lethal hit on a unit flagged by Lua Set_Cannot_Be_Killed puts its health back to
    // max(1, health before the hit): the hit is absorbed whole and the unit lives. Any destruction this hit caused is undone.
    if (hit.target_cannot_be_killed && outcome.damage.unit_destroyed) {
        state.hull = std::max(hull_before, whole(1));
        outcome.damage.unit_destroyed = false;
    }
    if (outcome.damage.destroyed_hardpoint
        && profile.hardpoints[*outcome.damage.destroyed_hardpoint].role == HardpointRole::shield_generator) {
        shield_generators_lost(profile, rules, state, frame);
    }
    return core::Result<HitOutcome>::success(outcome);
}

std::uint32_t random_destroyable_hardpoint(const DurabilityProfile& profile, const DurabilityState& state,
    CombatRandom& random) noexcept {
    const auto count = static_cast<std::uint32_t>(std::min(profile.hardpoints.size(), state.hardpoints.size()));
    const auto alive = [&](const std::uint32_t slot) {
        return profile.hardpoints[slot].destroyable && state.hardpoints[slot].raw() > 0;
    };
    bool available = false;
    for (std::uint32_t slot = 0; slot < count; ++slot) available = available || alive(slot);
    if (!available) return hull_target;
    auto slot = random.uniform(0, count - 1);
    for (std::uint32_t scanned = 0; scanned < count; ++scanned) {
        if (alive(slot)) return slot;
        slot = (slot + 1) % count;
    }
    return hull_target;
}

std::uint32_t random_hardpoint_route(const DurabilityProfile& profile, const DurabilityState& state,
    const std::span<const std::string> selectors, const std::uint32_t current, CombatRandom& random) noexcept {
    const auto selected = random_destroyable_hardpoint(profile, state, random);
    if (selected == hull_target) return current;
    const auto route = damage_mesh_route(selectors, selected);
    return route != hull_target && damage_target_valid(profile, route) ? route : current;
}

std::uint32_t damage_mesh_route(const std::span<const std::string> selectors, const std::uint32_t selected) noexcept {
    if (selected >= selectors.size() || selectors[selected].empty()) return hull_target;
    const auto fold = [](const unsigned char c) { return c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c; };
    const auto& name = selectors[selected];
    for (std::uint32_t slot = 0; slot < selectors.size(); ++slot) {
        const auto& candidate = selectors[slot];
        if (name.size() == candidate.size() && std::equal(name.begin(), name.end(), candidate.begin(),
                [&](const unsigned char a, const unsigned char b) { return fold(a) == fold(b); })) return slot;
    }
    return hull_target;
}

core::Result<void> recharge_shields(const DurabilityProfile& profile, const DamageRules& rules,
    DurabilityState& state, const std::uint64_t frame, const Fixed multiplier) {
    // DG-17: without a live shield generator (on a type that has them) the shield never recharges.
    if (profile.max_shields.raw() <= 0 || !shields_online(profile, state)) {
        return core::Result<void>::success();
    }
    Arithmetic q;
    // AB-22: the refresh times the ability multiplier, before the generator share.
    auto amount = multiplier.raw() == one_raw ? profile.shield_refresh : q.mul(profile.shield_refresh, multiplier);
    std::int64_t total = 0;
    std::int64_t alive = 0;
    for (std::size_t index = 0; index < profile.hardpoints.size(); ++index) {
        if (profile.hardpoints[index].role != HardpointRole::shield_generator) continue;
        ++total;
        alive += hardpoint_destroyed(profile, state, index) ? 0 : 1;
    }
    // DG-14: scaled by the fraction of shield generators still standing.
    if (total > 0) {
        amount = generator_share(amount, alive, total);
    }
    auto raised = clamp(saturating_sum(state.shields, amount), Fixed{}, profile.max_shields);
    // DG-15: while the depletion effect runs the shield recharges only up to the cap.
    if (shield_depleted(rules, state, frame) && raised > rules.depleted_regen_cap) {
        raised = rules.depleted_regen_cap;
    }
    // EN-04 (DG-16): a unit with a pool pays for the shield it gains, at EnergyToShieldExchangeRate
    // per point, and gains nothing when the pool holds less.
    const auto gain = q.sub(raised, state.shields);
    if (gain.raw() > 0 && has_energy_pool(profile, rules)) {
        const auto cost = q.mul(gain, rules.energy_to_shield);
        if (q.error) return core::Result<void>::failure(*q.error);
        if (cost > state.energy) return core::Result<void>::success();
        state.energy = q.sub(state.energy, cost);
    }
    if (q.error) return core::Result<void>::failure(*q.error);
    set_shields(profile, rules, state, raised, frame);
    return core::Result<void>::success();
}

core::Result<void> recharge_energy(
    const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state, const Fixed multiplier) {
    if (!has_energy_pool(profile, rules)) return core::Result<void>::success();
    Arithmetic q;
    const auto refresh = multiplier.raw() == one_raw ? profile.energy_refresh : q.mul(profile.energy_refresh, multiplier);
    const auto raised = clamp(saturating_sum(state.energy, refresh), Fixed{}, profile.max_energy);
    if (q.error) return core::Result<void>::failure(*q.error);
    state.energy = raised;
    return core::Result<void>::success();
}

bool draw_energy(const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state, const Fixed amount) noexcept {
    if (amount.raw() <= 0) return true;
    if (!has_energy_pool(profile, rules) || amount > state.energy) return false;
    state.energy = Fixed::from_raw(state.energy.raw() - amount.raw());
    return true;
}

void shield_generators_lost(
    const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state, const std::uint64_t frame) noexcept {
    if (profile.max_shields.raw() > 0 && has_role(profile, HardpointRole::shield_generator)
        && !shields_online(profile, state)) {
        set_shields(profile, rules, state, Fixed{}, frame);
    }
}

core::Result<std::optional<Fixed>> segment_enters_box(
    const CollisionBox& box, const math::Mat3x4& transform, const math::Vec3& from, const math::Vec3& to) {
    Arithmetic q;
    const auto& m = transform.rows;
    const math::Vec3 origin{m[0][3], m[1][3], m[2][3]};
    // Model-space coordinates: the rotation's columns are the model axes in the world.
    const auto local = [&](const math::Vec3& point) {
        const math::Vec3 delta{q.sub(point.x, origin.x), q.sub(point.y, origin.y), q.sub(point.z, origin.z)};
        std::array<Fixed, 3> result{};
        for (std::size_t column = 0; column < 3; ++column) {
            result[column] = q.take(math::dot(math::Vec3{m[0][column], m[1][column], m[2][column]}, delta));
        }
        return result;
    };
    const auto start = local(from);
    const auto end = local(to);
    if (q.error) return core::Result<std::optional<Fixed>>::failure(*q.error);
    const std::array<Fixed, 3> low{box.min.x, box.min.y, box.min.z};
    const std::array<Fixed, 3> high{box.max.x, box.max.y, box.max.z};
    // Slab test on raw values. A fraction beyond [-4, 4] is saturated: only [0, 1] matters.
    const auto fraction = [&](const std::int64_t numerator, const std::int64_t denominator) {
        const auto limit = std::llabs(denominator) * 4;
        if (std::llabs(numerator) > limit) {
            return Fixed::from_raw(((numerator < 0) != (denominator < 0) ? -4 : 4) * one_raw);
        }
        return q.div(Fixed::from_raw(numerator), Fixed::from_raw(denominator));
    };
    auto enter = Fixed::from_raw(-4 * one_raw);
    auto leave = Fixed::from_raw(4 * one_raw);
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const auto p = start[axis].raw();
        const auto d = end[axis].raw() - p;
        if (d == 0) {
            if (p < low[axis].raw() || p > high[axis].raw()) {
                return core::Result<std::optional<Fixed>>::success(std::nullopt);
            }
            continue;
        }
        auto first = fraction(low[axis].raw() - p, d);
        auto second = fraction(high[axis].raw() - p, d);
        if (second < first) std::swap(first, second);
        enter = std::max(enter, first);
        leave = std::min(leave, second);
        if (!q.error && (enter > leave || leave.raw() < 0 || enter.raw() > one_raw)) {
            return core::Result<std::optional<Fixed>>::success(std::nullopt);
        }
    }
    if (q.error) return core::Result<std::optional<Fixed>>::failure(*q.error);
    if (enter > leave || leave.raw() < 0 || enter.raw() > one_raw) {
        return core::Result<std::optional<Fixed>>::success(std::nullopt);
    }
    return core::Result<std::optional<Fixed>>::success(std::max(enter, Fixed{}));
}

} // namespace eawr::sim::tactical
