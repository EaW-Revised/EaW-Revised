#include "eawr/units/content_selection.hpp"
#include "eawr/units/domain_tags.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/sim/world.hpp"
#include "unit_internal.hpp"
#include "unit_turret_frame.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include "eawr/core/ascii.hpp"
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

// The #73 combat table: weapons, target points, categories and resolved priority sets in the
// shape the tactical session binds (docs/behaviour/space-weapon-fire.md).
namespace eawr::units {
namespace {

namespace tactical = sim::tactical;

[[nodiscard]] core::Diagnostic failure(std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(diagnostic_codes::combat);
    diagnostic.message = std::move(message);
    return diagnostic;
}

// SKP content policy (owner 11-26): a unit type is never refused for a value outside what this build models. The
// unsupported part degrades and this warning names it, once per message.
void degrade_note(std::vector<core::Diagnostic>* const notes, std::string message) {
    if (notes == nullptr) return;
    auto note = failure(std::move(message));
    note.severity = core::Severity::warning;
    const bool known = std::any_of(notes->begin(), notes->end(),
        [&](const core::Diagnostic& other) { return other.message == note.message; });
    if (!known) notes->push_back(std::move(note));
}

// The one lenient gate of this file: the list a degraded part is noted in, or null when the load is strict (or the caller
// keeps no notes, so nothing may degrade silently).
[[nodiscard]] std::vector<core::Diagnostic>* lenient_notes(const ContentErrors policy,
    std::vector<core::Diagnostic>* const skipped) noexcept {
    return policy == ContentErrors::skip_object ? skipped : nullptr;
}

[[nodiscard]] bool same_name(const std::string_view left, const std::string_view right) noexcept {
    return left.size() == right.size()
        && std::equal(left.begin(), left.end(), right.begin(), [](const unsigned char a, const unsigned char b) {
               return core::ascii_lower(a) == core::ascii_lower(b);
           });
}

[[nodiscard]] bool is_weapon(const HardpointType type) noexcept {
    return type == HardpointType::weapon_laser || type == HardpointType::weapon_missile
        || type == HardpointType::weapon_torpedo || type == HardpointType::weapon_ion_cannon
        || type == HardpointType::weapon_mass_driver || type == HardpointType::weapon_special;
}

// Object weapon hundredths retain the Q24 tolerance.
[[nodiscard]] core::Result<std::uint32_t> whole(const Fixed value, const std::int64_t factor, const std::string& what) {
    if (factor == tactical::logical_frames_per_second && value.raw() >= 0) {
        const auto frames = tactical::truncated_frames(value);
        if (frames > std::numeric_limits<std::uint32_t>::max())
            return core::Result<std::uint32_t>::failure(failure(what + " is out of range"));
        return core::Result<std::uint32_t>::success(static_cast<std::uint32_t>(frames));
    }
    auto product = sim::math::multiply(value, Fixed::from_raw(factor * Fixed::scale));
    if (!product) return core::Result<std::uint32_t>::failure(failure(what + ": " + product.error().message));
    const auto tolerance = factor / 2 + 1;
    const auto truncated = Fixed::from_raw(product.value().raw() + (product.value().raw() >= 0 ? tolerance : 0))
                               .trunc_to_integer();
    if (truncated < 0 || truncated > std::int64_t{0xffffffff}) {
        return core::Result<std::uint32_t>::failure(failure(what + " is out of range"));
    }
    return core::Result<std::uint32_t>::success(static_cast<std::uint32_t>(truncated));
}

// #8608 / LSL-P1 (DEV-47): the original range-checks no weapon timing, reach or cone. The combat table does, so a value it
// cannot hold is kept at the nearest edge it can, and every such edge leaves a note in the load summary.
void clamp_note(core::LoadNoteBuffer* const notes, const std::string& object, const std::string_view tag,
                const Fixed authored, const std::int64_t effective_raw, const std::string& message) {
    if (notes == nullptr) return;
    core::LoadNote note;
    note.code = "EAWR-LOAD-0253";
    note.object = object;
    note.tag = std::string(tag);
    note.authored_value = std::to_string(authored.raw());
    note.effective_value = std::to_string(effective_raw);
    note.action = core::LoadAction::clamped;
    note.classification = core::LoadCategory::retail_accepts;
    note.retail = "LSL-P1";
    note.diagnostic_code = std::string(diagnostic_codes::combat);
    note.message = message;
    notes->append(std::move(note));
}

// #8608: a number beyond Q24 reads saturated (it used to read as unauthored). It is kept at the table limit under
// either policy, so reading it never adds a refusal.
[[nodiscard]] std::optional<Fixed> unsaturated(const std::optional<Fixed>& seconds, const std::int64_t factor,
    core::LoadNoteBuffer* const notes, const std::string& what, const std::string_view tag) {
    if (!seconds) return seconds;
    const auto raw = seconds->raw();
    if (raw != std::numeric_limits<std::int64_t>::max() && raw != -std::numeric_limits<std::int64_t>::max()) return seconds;
    const auto edge = raw < 0 ? std::int64_t{0}
        : static_cast<std::int64_t>(tactical::max_recharge_hundredths) / factor * Fixed::scale;
    clamp_note(notes, what, tag, *seconds, edge,
        "a weapon timing beyond the Q24 storage range is kept at the combat table limit (the original range-checks none)");
    return Fixed::from_raw(edge);
}

constexpr std::int64_t max_cone_degrees = 720; // the widest cone the combat table holds
} // namespace

namespace detail {

Fixed held_extent(const Fixed value, const std::int64_t limit, core::LoadNoteBuffer* const notes,
                  const std::string& object, const std::string_view tag) {
    // The sim adds footprints and formation margins to a reach, so one saturated, or nearly so, cannot be carried.
    constexpr auto edge = std::numeric_limits<std::int64_t>::max() - 4 * tactical::max_combat_distance * Fixed::scale;
    if (value.raw() <= edge && value.raw() >= -edge) return value;
    const auto effective = value.raw() < 0 ? std::int64_t{0} : limit * Fixed::scale;
    clamp_note(notes, object, tag, value, effective,
        "a reach or cone beyond the Q24 storage range is kept at the edge the sim holds (the original range-checks none)");
    return Fixed::from_raw(effective);
}

} // namespace detail

namespace {

[[nodiscard]] tactical::TargetFootprint target_footprint(const detail::SpaceGeometry& geometry) {
    const auto& footprint = geometry.footprint;
    return {footprint.type_id, footprint.radius, footprint.x_extent, footprint.y_extent, geometry.bow_extent,
        geometry.beam_extent, geometry.deployed_bow, geometry.deployed_beam};
}

// SKI-08 (SKP-03): retail reads these seconds as unchecked floats, so a lenient load clamps what whole() refuses: a
// negative or unrepresentable product reads as 0 and a product above `limit` as `limit`, and the clamp is named.
[[nodiscard]] std::uint32_t whole_clamped(const Fixed value, const std::int64_t factor, const std::uint32_t limit,
    const std::string& what, std::vector<core::Diagnostic>* const notes) {
    const auto exact = whole(value, factor, what);
    if (exact && exact.value() <= limit) return exact.value();
    const bool negative = value.raw() < 0;
    const auto clamped = negative ? std::uint32_t{0} : limit;
    degrade_note(notes, what + " authors " + (negative ? "a negative value" : "a value above the supported range")
        + ": it reads as " + std::to_string(clamped) + " (SKP-03)");
    return clamped;
}

struct CategoryBits final {
    const UnitTables& tables;

    // ML-53: a restriction name outside the dictionary adds no bit; the other names still count.
    [[nodiscard]] std::uint64_t known_bits(const std::vector<std::string>& names) const {
        std::uint64_t bits = 0;
        for (const auto& name : names) {
            const auto found = std::find_if(tables.categories.begin(), tables.categories.end(),
                [&](const EnumValue& value) { return same_name(value.name, name); });
            if (found != tables.categories.end()) bits |= found->value;
        }
        return bits;
    }

    core::Result<std::uint64_t> operator()(const std::vector<std::string>& names) const {
        std::uint64_t bits = 0;
        for (const auto& name : names) {
            const auto found = std::find_if(tables.categories.begin(), tables.categories.end(),
                [&](const EnumValue& value) { return same_name(value.name, name); });
            if (found == tables.categories.end()) {
                return core::Result<std::uint64_t>::failure(failure("unknown category '" + name + "'"));
            }
            bits |= found->value;
        }
        return core::Result<std::uint64_t>::success(bits);
    }
};

// SKP-02 (SKI-69): retail parses these flight values as unchecked floats and has no bound or sign rule for them (no
// retail bound found). A lenient load keeps the projectile and repairs the part the sim's Q24 arithmetic cannot carry:
// a negative flight distance reads as unauthored, a path input outside the geometry domain is clamped into it, a
// negative lifetime reads as unauthored and one above the sim limit is clamped, and a rocket with no curve distance
// cannot be subdivided (RFL-09) so it flies the ordinary way. Each repair is named once.
void repair_flight(tactical::FlightProfile& flight, const Projectile& projectile, std::vector<core::Diagnostic>* const notes) {
    const auto name = "projectile '" + projectile.id + "' ";
    const auto domain = tactical::max_motion_coordinate * Fixed::scale;
    if (flight.authored_distance.raw() < 0) {
        flight.authored_distance = {};
        degrade_note(notes, name + "authors a negative Projectile_Max_Flight_Distance: it reads as unauthored (SKP-02)");
    }
    const auto clamp_input = [&](Fixed& value, const char* tag) {
        if (value.raw() >= 0 && value.raw() <= domain) return;
        value = Fixed::from_raw(std::clamp<std::int64_t>(value.raw(), 0, domain));
        degrade_note(notes, name + "authors " + tag + " outside the supported geometry domain: it is clamped (SKP-02)");
    };
    clamp_input(flight.curve_distance, "Projectile_Rocket_Curve_Distance");
    clamp_input(flight.straight_distance, "Projectile_Rocket_Straight_Distance");
    clamp_input(flight.curve_offset, "Projectile_Rocket_Curve_Offset");
    constexpr std::int64_t lifetime_limit = (std::int64_t{1} << 18) * Fixed::scale;
    if (flight.lifetime && flight.lifetime->raw() < 0) {
        flight.lifetime.reset();
        degrade_note(notes, name + "authors a negative Projectile_Max_Lifetime: it reads as unauthored (SKP-02)");
    } else if (flight.lifetime && flight.lifetime->raw() > lifetime_limit) {
        flight.lifetime = Fixed::from_raw(lifetime_limit);
        degrade_note(notes, name + "authors a Projectile_Max_Lifetime above the supported range: it is clamped (SKP-02)");
    }
    if (tactical::is_rocket(flight.kind) && flight.curve_distance.raw() == 0) {
        flight.kind = tactical::FlightKind::ordinary;
        degrade_note(notes, name + "is a ROCKET with no Projectile_Rocket_Curve_Distance above 0: it flies as an ordinary shot (SKP-02)");
    }
}

std::optional<core::Diagnostic> bind_projectile_flight(const Projectile& projectile, const tactical::BattleDomain domain,
    tactical::ShotProfile& shot, std::vector<core::Diagnostic>* notes, core::LoadNoteBuffer* load_notes) {
    // RFL-17: on land ROCKET and MPTL_ROCKET share the terrain-following path.
    const bool land = domain == tactical::BattleDomain::land;
    const bool rocket = same_name(projectile.category, "ROCKET") || (land && same_name(projectile.category, "MPTL_ROCKET"));
    // WPJ-43: an unusable gravity leaves the grenade on the straight path of any other shot.
    Fixed gravity{};
    const bool lobbed = land && same_name(projectile.category, "GRENADE") && projectile.grenade_gravity
        && sim::math::try_multiply(*projectile.grenade_gravity,
            projectile.grenade_gravity_mod.value_or(Fixed::from_raw(Fixed::scale)), gravity) && gravity.raw() > 0;
    if (land && !lobbed && same_name(projectile.category, "GRENADE"))
        degrade_note(notes, "projectile '" + projectile.id + "' is a GRENADE without a positive gravity: it flies as an ordinary shot (WPJ-43)");
    // WPJ-19: without a rate a bomb never starts to fall.
    const bool falls = land && same_name(projectile.category, "BOMB") && projectile.bomb_fall_rate && projectile.bomb_fall_rate->raw() > 0;
    if (rocket || lobbed || falls || projectile.max_lifetime || projectile.explode_at_target_radius.value_or(false)) {
        tactical::FlightProfile flight;
        const auto rocket_kind = !land ? tactical::FlightKind::rocket : projectile.target_point_on_terrain
            ? tactical::FlightKind::land_rocket_to_ground : tactical::FlightKind::land_rocket;
        flight.kind = rocket ? rocket_kind : same_name(projectile.category, "DEFAULT")
            ? tactical::FlightKind::default_projectile : lobbed ? tactical::FlightKind::grenade
            : falls ? tactical::FlightKind::falling_bomb : tactical::FlightKind::ordinary;
        if (falls) flight.curve_distance = *projectile.bomb_fall_rate;
        if (lobbed) {
            flight.curve_distance = gravity;
            flight.curve_offset = Fixed::from_raw(projectile.grenade_lobs_slower ? Fixed::scale : 0);
            flight.straight_distance = Fixed::from_raw(projectile.grenade_sticks ? Fixed::scale : 0);
        }
        flight.target_radius = projectile.explode_at_target_radius.value_or(false);
        flight.lifetime = projectile.max_lifetime;
        flight.authored_distance = detail::held_extent(projectile.max_flight_distance.value_or(Fixed{}),
            tactical::max_combat_distance, load_notes,
            "projectile '" + projectile.id + "'", "Projectile_Max_Flight_Distance");
        if (rocket) {
            // ML-54: each absent path input takes the object-type default, independently.
            const auto whole_default = [](const std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); };
            const auto input = [&](const std::optional<Fixed>& authored, const std::int64_t fallback,
                                   const std::string_view tag) {
                if (authored) return *authored;
                if (notes != nullptr) {
                    auto note = failure("projectile '" + projectile.id + "' authors no " + std::string(tag)
                        + "; the object-type default " + std::to_string(fallback) + " applies (ML-54)");
                    note.severity = core::Severity::warning;
                    const bool known = std::any_of(notes->begin(), notes->end(),
                        [&](const core::Diagnostic& other) { return other.message == note.message; });
                    if (!known) notes->push_back(std::move(note));
                }
                return whole_default(fallback);
            };
            flight.curve_distance = input(projectile.rocket_curve_distance, rocket_default_curve_distance,
                "Projectile_Rocket_Curve_Distance");
            flight.curve_offset = input(projectile.rocket_curve_offset, rocket_default_curve_offset,
                "Projectile_Rocket_Curve_Offset");
            flight.straight_distance = input(projectile.rocket_straight_distance, rocket_default_straight_distance,
                "Projectile_Rocket_Straight_Distance");
        }
        if (notes != nullptr) repair_flight(flight, projectile, notes);
        if (const auto reason = tactical::flight_profile_error(flight); !reason.empty())
            return failure("projectile '" + projectile.id + "': " + std::string(reason));
        // #5696: only a lenient load (notes present) takes retail's unchecked lifetime; strict keeps the old 3600 s bound.
        if (notes == nullptr && flight.lifetime && flight.lifetime->raw() > 3600 * Fixed::scale)
            return failure("projectile '" + projectile.id + "': Projectile_Max_Lifetime outside supported [0, 3600] seconds");
        shot.flight = flight;
    }
    return std::nullopt;
}

struct ShotProfileBuilder final {
    const UnitTables& tables;
    const DamageTypeIndex& types;
    const CategoryBits& category_bits;
    std::vector<core::Diagnostic>* notes{}; // lenient loads: warnings about values a rule bounds (#4589)
    core::LoadNoteBuffer* dropped{}; // every load: entries retail skips and the table drops, and values kept at a table edge
    // Weapons repeat few category lists; one builder serves one thread.
    mutable std::map<std::string, std::optional<std::uint64_t>> row_bits{};

    core::Result<std::optional<tactical::ShotProfile>> operator()(const Weapon& weapon, const bool hardpoint,
        const std::optional<Fixed> unit_reach = std::nullopt) const {
        using ShotResult = core::Result<std::optional<tactical::ShotProfile>>;
        if (weapon.projectile_index == no_index || weapon.projectile_index >= tables.projectiles.size()) {
            return ShotResult::success(std::nullopt);
        }
        const auto& projectile = tables.projectiles[weapon.projectile_index];
        if (!projectile.max_speed || projectile.max_speed->raw() <= 0) return ShotResult::success(std::nullopt);
        tactical::ShotProfile shot;
        shot.damage = weapon.damage && weapon.damage->raw() > 0 ? *weapon.damage : projectile.damage.value_or(Fixed{});
        shot.blast = projectile.blast; // WAD-02/36: independent of instance direct damage
        shot.combat_mod = projectile.combat_mod;
        // #5724: a tolerant load saturates a hit damage above the sim's fixed-point bound (debug build: the tag is an
        // unchecked float, no range message exists; the authored value far exceeds any health). A note names it;
        // strict loads keep refusing, except a number beyond Q24 (#8608: it used to read as unauthored, so it adds no refusal).
        {
            constexpr auto damage_limit = tactical::max_hit_damage * Fixed::scale;
            const auto saturate = [&](Fixed& value, const char* tag) {
                if (value.raw() <= damage_limit) return;
                if (notes == nullptr) {
                    if (value.raw() == std::numeric_limits<std::int64_t>::max()) value = Fixed::from_raw(damage_limit);
                    return;
                }
                auto note = failure("projectile '" + projectile.id + "' authors " + tag + " "
                    + std::to_string(value.raw() / Fixed::scale) + " above the supported "
                    + std::to_string(tactical::max_hit_damage) + "; it saturates there");
                note.severity = core::Severity::warning;
                const bool known = std::any_of(notes->begin(), notes->end(),
                    [&](const core::Diagnostic& other) { return other.message == note.message; });
                if (!known) notes->push_back(std::move(note));
                value = Fixed::from_raw(damage_limit);
            };
            saturate(shot.damage, "Projectile_Damage");
            saturate(shot.blast.damage, "Projectile_Blast_Area_Damage");
        }
        shot.damage_delay = projectile.damage_delay;
        shot.damages_random_hardpoints = projectile.damages_random_hardpoints;
        shot.damage_type = types.damage(!weapon.damage_type.empty() ? weapon.damage_type : projectile.damage_type);
        shot.speed = *projectile.max_speed;
        shot.acceleration = detail::held_acceleration(projectile);
        // WWP-48: the unit's own weapon travels its type's Targeting_Max_Attack_Distance; the
        // projectile's own flight distance only stands in when the type authors none.
        const bool own_range = hardpoint && weapon.range && weapon.range->raw() > 0;
        const bool own_reach = !hardpoint && unit_reach && unit_reach->raw() > 0;
        // Launch adds the target's footprint to this (DG-23): a saturated authored reach is held first (DEV-47).
        shot.max_travel = detail::held_extent(
            own_range ? *weapon.range : own_reach ? *unit_reach : projectile.max_flight_distance.value_or(Fixed{}),
            tactical::max_combat_distance, dropped, "projectile '" + projectile.id + "'",
            own_range ? "Fire_Range_Distance" : own_reach ? "Targeting_Max_Attack_Distance" : "Projectile_Max_Flight_Distance");
        shot.shield_damage = projectile.does_shield_damage;
        shot.hitpoint_damage = projectile.does_hitpoint_damage;
        shot.energy_damage = projectile.does_energy_damage; // EN-07
        if (projectile.disables_engines_when_power_drained) {
            // EN-08: absent is zero; any negative duration has no recovery deadline.
            const auto seconds = projectile.disable_engines_duration.value_or(Fixed{});
            if (seconds.raw() < 0) {
                shot.disable_engines_frames = tactical::indefinite_engine_disable_frames;
            } else {
                auto frames = whole(seconds, tactical::logical_frames_per_second,
                    projectile.id + " Projectile_Disable_Engines_Duration");
                const bool finite = frames && frames.value() != tactical::indefinite_engine_disable_frames;
                if (!finite && notes == nullptr) {
                    return ShotResult::failure(frames ? failure(projectile.id + " engine-disable duration exceeds finite frame storage (EN-08)")
                                                      : frames.error());
                }
                // SKP-04 (EN-08, SKI-07): a duration no finite frame count holds never recovers, like a negative one.
                if (!finite) degrade_note(notes, "projectile '" + projectile.id + "' authors a Projectile_Disable_Engines_Duration "
                    "above the supported range: the engines stay disabled with no recovery (SKP-04)");
                shot.disable_engines_frames = finite ? frames.value() : tactical::indefinite_engine_disable_frames;
            }
        }
        // IS-01: a stun on detonation. IS-08: a positive Projectile_Ion_Stun_Radius stuns the enemies within it.
        if (projectile.ion_stun) {
            tactical::IonStunShot stun;
            stun.radius = Fixed::from_raw(std::max<std::int64_t>(projectile.ion_stun_radius.value_or(Fixed{}).raw(), 0));
            const auto seconds = projectile.ion_stun_duration.value_or(Fixed{});
            // One frame past the supported hour is enough to report the clamp below (SKP-17).
            stun.frames = detail::truncated_frames(seconds, tactical::max_ion_stun_frames + 1);
            // IS-10: FoC range-checks neither reduction; only an absurd magnitude saturates here.
            const auto reduction = [&](const std::optional<Fixed>& authored) {
                constexpr auto limit = tactical::ion_reduction_limit * Fixed::scale;
                const auto raw = authored.value_or(Fixed{}).raw();
                if ((raw > limit || raw < -limit) && notes != nullptr) {
                    auto note = failure("projectile '" + projectile.id + "' authors an ion stun reduction beyond +-"
                        + std::to_string(tactical::ion_reduction_limit) + "; it saturates there (IS-10)");
                    note.severity = core::Severity::warning;
                    const bool known = std::any_of(notes->begin(), notes->end(),
                        [&](const core::Diagnostic& other) { return other.message == note.message; });
                    if (!known) notes->push_back(std::move(note));
                }
                return Fixed::from_raw(std::clamp(raw, -limit, limit));
            };
            stun.speed_reduction = reduction(projectile.ion_stun_speed_reduction);
            stun.rate_reduction = reduction(projectile.ion_stun_shot_rate_reduction);
            stun.stack = projectile.ion_stun_stack_duration;
            bool keep_stun = true;
            if (!tactical::valid_ion_stun(stun)) {
                if (notes == nullptr)
                    return ShotResult::failure(failure("projectile '" + projectile.id + "' has an invalid ion stun (IS-01)"));
                // SKP-17 (IS-01, IS-10): FoC range-checks none of the stun values, so a lenient load keeps the
                // projectile and degrades the stun: a duration above the supported hour is clamped to it, a stun that
                // lasts no frame (no duration, or a negative one) has no effect and is dropped. Both are named.
                const bool too_long = seconds.raw() > static_cast<std::int64_t>(tactical::max_ion_stun_frames) * Fixed::scale / 30;
                if (too_long) {
                    stun.frames = tactical::max_ion_stun_frames;
                    degrade_note(notes, "projectile '" + projectile.id
                        + "' authors a Projectile_Ion_Stun_Duration above the supported hour: it is clamped (SKP-17)");
                } else {
                    keep_stun = false;
                    degrade_note(notes, "projectile '" + projectile.id
                        + "' authors an ion stun that lasts no frame: the stun is dropped, the projectile stays (SKP-17)");
                }
            }
            if (keep_stun) shot.ion_stun = stun;
        }
        // EN-05, EN-06: only the object weapon draws energy per shot.
        if (!hardpoint) shot.energy_per_shot = projectile.energy_per_shot.value_or(Fixed{});
        // MS-01: a MISSILE-category projectile homes, turning at its Max_Rate_Of_Turn.
        shot.homing = same_name(projectile.category, "MISSILE");
        // WLEN-19: the weather accuracy table is read by projectile category.
        using tactical::ShotCategory;
        constexpr std::array<std::pair<std::string_view, ShotCategory>, tactical::shot_category_count - 1> categories{{
            {"LASER", ShotCategory::laser}, {"MISSILE", ShotCategory::missile}, {"ROCKET", ShotCategory::rocket},
            {"MPTL_ROCKET", ShotCategory::mptl_rocket}, {"GRENADE", ShotCategory::grenade}, {"BOMB", ShotCategory::bomb},
            {"STATIC_BOMB", ShotCategory::static_bomb}, {"LIGHT_SABER", ShotCategory::light_saber}}};
        for (const auto& [name, category] : categories) if (same_name(projectile.category, name)) shot.category = category;
        shot.default_category = same_name(projectile.category, "DEFAULT"); // LR2-14
        // WRB-06: the ability's effect refuses missiles, grenades, rockets, light-saber shots, bombs and cluster bombs.
        shot.redirect_blockable = !(same_name(projectile.category, "MISSILE") || same_name(projectile.category, "GRENADE")
            || same_name(projectile.category, "ROCKET") || same_name(projectile.category, "MPTL_ROCKET")
            || same_name(projectile.category, "LIGHT_SABER") || same_name(projectile.category, "BOMB")
            || same_name(projectile.category, "CLUSTER_BOMB"));
        // WABS-03, WABS-04: the ability's effect refuses missiles and grenades only, and reads the type's damage.
        shot.absorbable = !(same_name(projectile.category, "MISSILE") || same_name(projectile.category, "GRENADE"));
        shot.absorb_damage = std::max(projectile.damage.value_or(Fixed{}), Fixed{});
        shot.turn_rate = projectile.max_rate_of_turn.value_or(Fixed{}); // WPJ-09/17: direct deflection turns too
        if (auto flight_error = bind_projectile_flight(projectile, tables.domain, shot, notes, dropped))
            return ShotResult::failure(std::move(*flight_error));
        shot.appearance_delay_frames = weapon.appearance_delay_frames.value_or(0);
        for (const auto& row : weapon.inaccuracy) {
            auto [known, added] = row_bits.try_emplace(row.category);
            if (added) {
                auto names = row.category;
                std::replace(names.begin(), names.end(), '|', ' ');
                if (const auto bits = category_bits(detail::tokens(names))) known->second = bits.value();
            }
            // ML-51: loading reports unknown category/distance rows; synthetic tables may
            // also supply them directly. Neither path rejects the weapon or its owner.
            if (!known->second) continue;
            shot.inaccuracy.push_back({*known->second, row.distance});
        }
        return ShotResult::success(std::move(shot));
    }
};

struct PointPlacement final {
    const UnitType& unit;
    const Fixed& scale;

    core::Result<Vec3> operator()(const Vec3& point) const {
        auto x = sim::math::multiply(point.x, scale);
        auto y = sim::math::multiply(point.y, scale);
        auto z = sim::math::multiply(point.z, scale);
        if (!x || !y || !z) return core::Result<Vec3>::failure(failure(unit.id + ": scaled point overflows"));
        return core::Result<Vec3>::success(Vec3{Fixed::from_raw(-y.value().raw()), x.value(), z.value()});
    }
};

struct WeaponProfileBuilder final {
    const CategoryBits& category_bits;
    const std::optional<Fixed>& opportunity_cutoff;
    std::vector<core::Diagnostic>* notes{}; // lenient loads (SKP-03): a recharge or delay outside the range clamps
    core::LoadNoteBuffer* load_notes{}; // the load summary: a weapon value kept at an edge of the combat table (#8608)

    core::Result<tactical::WeaponProfile> operator()(const Weapon& weapon, const std::uint32_t hardpoint,
        const std::string& what) const {
        using WeaponResult = core::Result<tactical::WeaponProfile>;
        tactical::WeaponProfile entry;
        entry.hardpoint = hardpoint;
        entry.fire_in_rocket_mode = weapon.fire_in_rocket_mode;
        entry.fire_in_normal_mode = weapon.fire_in_normal_mode;
        constexpr std::int64_t hundredths = 100; // the combat table holds recharge in hundredths of a second
        const auto read = [&](const std::optional<Fixed>& seconds, const std::int64_t factor, const std::string_view tag) {
            return unsaturated(seconds, factor, load_notes, what, tag).value_or(Fixed{});
        };
        const auto min_seconds = read(weapon.min_recharge_seconds, hundredths, "Fire_Min_Recharge_Seconds");
        const auto max_seconds = read(weapon.max_recharge_seconds, hundredths, "Fire_Max_Recharge_Seconds");
        const auto recharge = [&](Fixed seconds) {
            // Hardpoints round the seconds and the product to binary32 before truncating.
            // Leave out-of-range values to the usual clamp.
            constexpr auto max_raw = tactical::max_recharge_hundredths * Fixed::scale / hundredths;
            if (hardpoint == tactical::object_weapon || seconds.raw() < 0 || seconds.raw() > max_raw)
                return whole(seconds, hundredths, what + " recharge");
            using tactical::frame_time_detail::single;
            constexpr auto scale = static_cast<std::uint64_t>(Fixed::scale);
            constexpr auto factor = static_cast<std::uint64_t>(hundredths);
            const auto raw = static_cast<std::uint64_t>(seconds.raw());
            // Below half a second restore half a Q24 step to the exact product, as TC-05 does: 0.4 s is 40.
            const auto product = raw < scale / 2 ? raw * factor + factor / 2 : single(single(raw) * factor);
            return core::Result<std::uint32_t>::success(static_cast<std::uint32_t>(product / scale));
        };
        auto minimum = recharge(min_seconds);
        auto maximum = recharge(max_seconds);
        auto delay = whole(read(weapon.pulse_delay_seconds, tactical::logical_frames_per_second, "Fire_Pulse_Delay_Seconds"),
            tactical::logical_frames_per_second, what + " pulse delay");
        const auto restrictions = category_bits.known_bits(weapon.category_restrictions);
        if (notes != nullptr) {
            // SKP-03 (SKI-08): clamp into the range the combat table checks instead of refusing the owner type.
            const auto clamp = [&](auto& result, const std::optional<Fixed>& seconds, const std::int64_t factor,
                                   const std::string& label, const std::string_view tag) {
                const auto limit = tactical::max_recharge_hundredths;
                if (result && result.value() <= limit) return;
                const auto authored = seconds.value_or(Fixed{});
                const auto clamped = whole_clamped(authored, factor, limit, label, notes);
                clamp_note(load_notes, what, tag, authored, static_cast<std::int64_t>(clamped) * Fixed::scale / factor,
                    "a weapon timing the combat table cannot hold is kept at its nearest edge (the original range-checks none)");
                result = core::Result<std::uint32_t>::success(clamped);
            };
            clamp(minimum, unsaturated(weapon.min_recharge_seconds, hundredths, nullptr, what, "Fire_Min_Recharge_Seconds"), hundredths, what + " recharge", "Fire_Min_Recharge_Seconds");
            clamp(maximum, unsaturated(weapon.max_recharge_seconds, hundredths, nullptr, what, "Fire_Max_Recharge_Seconds"), hundredths, what + " recharge", "Fire_Max_Recharge_Seconds");
            clamp(delay, unsaturated(weapon.pulse_delay_seconds, tactical::logical_frames_per_second, nullptr, what, "Fire_Pulse_Delay_Seconds"), tactical::logical_frames_per_second, what + " pulse delay", "Fire_Pulse_Delay_Seconds");
        }
        if (!minimum) return WeaponResult::failure(minimum.error());
        if (!maximum) return WeaponResult::failure(maximum.error());
        if (!delay) return WeaponResult::failure(delay.error());
        entry.min_recharge_hundredths = minimum.value();
        entry.max_recharge_hundredths = std::max(minimum.value(), maximum.value());
        entry.spawn_limit_frames = tactical::truncated_frames(std::max(min_seconds, max_seconds),
            tactical::max_recharge_hundredths * tactical::logical_frames_per_second / hundredths);
        entry.pulse_count = std::max<std::uint32_t>(1, weapon.pulse_count.value_or(1));
        entry.pulse_delay_frames = delay.value();
        if (weapon.full_salvo_delay_multiplier) entry.full_salvo_delay = *weapon.full_salvo_delay_multiplier;
        if (weapon.defend_delay_multiplier) entry.defend_delay = *weapon.defend_delay_multiplier;
        if (weapon.turbo_delay_multiplier) entry.turbo_delay = *weapon.turbo_delay_multiplier;
        if (weapon.power_to_weapons_delay_multiplier) entry.power_to_weapons_delay = *weapon.power_to_weapons_delay_multiplier;
        entry.fire_in_defend_mode = weapon.fire_in_defend_mode;
        entry.fire_in_turbo_mode = weapon.fire_in_turbo_mode;
        entry.fire_in_power_to_weapons_mode = weapon.fire_in_power_to_weapons_mode;
        entry.category_restrictions = restrictions;
        entry.opportunity_when_idle = weapon.opportunity_fire_when_idle;
        entry.opportunity_when_targeting = weapon.opportunity_fire_when_targeting;
        // R-01: the cutoff compares the authored seconds, before the hundredths truncation.
        entry.ai_opportunity_forced = hardpoint != tactical::object_weapon && opportunity_cutoff
            && weapon.max_recharge_seconds.value_or(Fixed{}) <= *opportunity_cutoff;
        return WeaponResult::success(entry);
    }
};

struct ProjectilePower final {
    const UnitTables& tables;

    Fixed operator()(const Hardpoint& hardpoint) const {
        if (!is_weapon(hardpoint.type) || !hardpoint.weapon || hardpoint.weapon->projectile_index == no_index
            || hardpoint.weapon->projectile_index >= tables.projectiles.size()) {
            return Fixed{};
        }
        return tables.projectiles[hardpoint.weapon->projectile_index].ai_combat_power.value_or(Fixed{});
    }
};

void apply_hardpoint_weapon_limits(core::Result<tactical::WeaponProfile>& entry,
    const Weapon& weapon, const Hardpoint& hardpoint, core::LoadNoteBuffer* const notes, const std::string& object) {
    entry.value().range = detail::held_extent(weapon.range.value_or(Fixed{}), tactical::max_combat_distance, notes, object,
        "Fire_Range_Distance");
    entry.value().min_range = weapon.min_range.value_or(Fixed{});
    entry.value().cone_width = detail::held_extent(weapon.cone_width_degrees.value_or(Fixed{}), max_cone_degrees, notes, object, "Fire_Cone_Width");
    entry.value().cone_height = detail::held_extent(weapon.cone_height_degrees.value_or(Fixed{}), max_cone_degrees, notes, object, "Fire_Cone_Height");
    entry.value().special = hardpoint.type == HardpointType::weapon_special;
    entry.value().requires_manual_target = hardpoint.requires_manual_target;
}

struct ModeProjectiles {
    std::optional<std::uint32_t> barrage;
    std::optional<std::uint32_t> firepower;
};

std::optional<core::Diagnostic> append_hardpoint_combat_profiles(const UnitType& unit, tactical::CombatProfile& profile,
    const PointPlacement& place, const WeaponProfileBuilder& weapon_profile, const ShotProfileBuilder& shot_profile,
    const ProjectilePower& projectile_power, const Fixed& power_sum, const ModeProjectiles& modes,
    const std::map<std::size_t, std::uint32_t>::iterator& override_projectile,
    const std::map<std::size_t, std::uint32_t>& ion_override, std::vector<core::Diagnostic>* notes,
    core::LoadNoteBuffer* load_notes, const bool lenient) {
    for (std::uint32_t index = 0; index < unit.hardpoints.size(); ++index) {
        const auto& hardpoint = unit.hardpoints[index];
        // SKP-01: on a lenient load a hardpoint this build cannot carry loses its weapon and the type stays. A refusal
        // of any shot_profile still refuses the type; a lenient load repairs every known one first (SKP-02, 04, 17).
        bool shot_refused = false;
        const auto append_one = [&]() -> std::optional<core::Diagnostic> {
        profile.hardpoint_meshes.push_back(hardpoint.collision_mesh);
        // Priority-set selection scans every entry. Only publish selectable land parts, never
        // ordinary mount positions or non-targetable equipment. The ID remains the XML slot.
        const bool land = shot_profile.tables.domain == tactical::BattleDomain::land;
        if (hardpoint.attachment.position && (!land || (hardpoint.destroyable && hardpoint.targetable))) {
            auto position = place(*hardpoint.attachment.position);
            if (!position) return position.error();
            profile.hardpoints.push_back(
                {index, position.value(), hardpoint.targetable, static_cast<std::uint8_t>(hardpoint.type)});
        }
        if (!is_weapon(hardpoint.type) || !hardpoint.weapon) return std::nullopt;
        const auto& weapon = *hardpoint.weapon;
        auto entry = weapon_profile(weapon, index, unit.id + " " + hardpoint.id);
        if (!entry) return entry.error();
        apply_hardpoint_weapon_limits(entry, weapon, hardpoint, load_notes, unit.id + " " + hardpoint.id);
        if (hardpoint.requires_manual_target || hardpoint.manual_is_turret) {
            entry.value().manual_turret_required = hardpoint.manual_is_turret;
            const auto seconds = hardpoint.manual_cooldown_seconds.value_or(Fixed{});
            auto frames = sim::math::multiply(seconds, Fixed::from_raw(30 * Fixed::scale));
            if (!frames || frames.value().raw() < 0 || frames.value().raw() > 108000LL * Fixed::scale) {
                if (!lenient) return failure(unit.id + " manual cooldown out of range");
                // SKP-05 (SKI-09): retail reads the cooldown as an unchecked float. A negative one is no cooldown and
                // a huge one is the longest the player clock holds; the clamp is named.
                const bool negative = seconds.raw() < 0;
                frames = core::Result<Fixed>::success(Fixed::from_raw(negative ? 0 : 108000LL * Fixed::scale));
                degrade_note(notes, "unit type '" + unit.id + "' hardpoint '" + hardpoint.id
                    + "' authors a manual cooldown outside the supported range: it reads as "
                    + (negative ? "no cooldown" : "the longest supported cooldown") + " (SKP-05)");
            }
            // WAD-39: the player clock stores nearest whole frames, independently of weapon recharge.
            entry.value().manual_cooldown_frames = static_cast<std::uint32_t>(
                (frames.value().raw() + Fixed::scale / 2) / Fixed::scale);
            if (hardpoint.manual_is_turret && hardpoint.manual_turret.position && hardpoint.manual_turret.axes
                && hardpoint.attachment.position && hardpoint.attachment.axes) {
                tactical::ManualTurretProfile turret;
                auto pivot = place(*hardpoint.manual_turret.position);
                if (!pivot) return pivot.error();
                turret.pivot = pivot.value();
                auto coordinate_pivot = place(*hardpoint.attachment.position);
                if (!coordinate_pivot) return coordinate_pivot.error();
                turret.coordinate_pivot = coordinate_pivot.value();
                bool usable = true;
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const auto& value = (*hardpoint.attachment.axes)[axis];
                    auto turned = sim::math::normalize(Vec3{Fixed::from_raw(-value.y.raw()), value.x, value.z});
                    if (!turned) { usable = false; break; }
                    turret.coordinate_axes[axis] = turned.value();
                }
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const auto& value = (*hardpoint.manual_turret.axes)[axis];
                    auto turned = sim::math::normalize(Vec3{Fixed::from_raw(-value.y.raw()), value.x, value.z});
                    if (!turned) { usable = false; break; }
                    turret.axes[axis] = turned.value();
                }
                turret.rest = hardpoint.manual_rest;
                turret.offset = hardpoint.manual_offset;
                turret.speed = hardpoint.manual_rotate_speed.value_or(Fixed{});
                turret.yaw_extent = hardpoint.manual_yaw_extent.value_or(Fixed{});
                turret.pitch_extent = hardpoint.manual_pitch_extent.value_or(Fixed{});
                turret.barrel = hardpoint.manual_barrel.position.has_value() && hardpoint.manual_barrel.axes.has_value();
                if (turret.barrel) {
                    auto barrel_pivot = place(*hardpoint.manual_barrel.position);
                    if (!barrel_pivot) return barrel_pivot.error();
                    turret.barrel_pivot = barrel_pivot.value();
                    for (std::size_t axis = 0; axis < 3; ++axis) {
                        const auto& value = (*hardpoint.manual_barrel.axes)[axis];
                        auto turned = sim::math::normalize(Vec3{Fixed::from_raw(-value.y.raw()), value.x, value.z});
                        if (!turned) { usable = false; break; }
                        turret.barrel_axes[axis] = turned.value();
                    }
                }
                if (usable) {
                    bool conditioned = false;
                    bool frame_refused = false;
                    for (auto* axes : {&turret.coordinate_axes, &turret.axes,
                             turret.barrel ? &turret.barrel_axes : nullptr}) {
                        if (axes == nullptr) continue;
                        auto result = detail::condition_turret_frame(*axes);
                        if (!result) {
                            if (!lenient) return failure(unit.id + " " + hardpoint.id + ": " + result.error().message);
                            // SKP-06 (HPT-09): a turret frame that cannot be made orthonormal drives no manual turret;
                            // the weapon keeps its other data.
                            degrade_note(notes, "unit type '" + unit.id + "' hardpoint '" + hardpoint.id
                                + "': " + result.error().message + ": the manual turret geometry is dropped (SKP-06)");
                            frame_refused = true;
                            break;
                        }
                        conditioned = conditioned || result.value();
                    }
                    if (!frame_refused && conditioned && notes != nullptr) {
                        core::Diagnostic note;
                        note.code = std::string(diagnostic_codes::bone_frame);
                        note.severity = core::Severity::info;
                        note.message = unit.id + " " + hardpoint.id
                            + ": HPT-09: slightly sheared authored turret frames orthonormalized in X/Y/Z order";
                        notes->push_back(std::move(note));
                    }
                    // a refused frame leaves the manual turret unset, as for a hardpoint with no bone frames
                    if (!frame_refused) entry.value().manual_turret = turret;
                }
            }
        }
        if (power_sum.raw() > 0 && unit.ai_combat_power) {
            const auto object = unit.id + " " + hardpoint.id;
            const auto context = object + " AI combat power: ";
            const auto projectile_rating = projectile_power(hardpoint);
            const auto share = saturated_power(sim::math::divide(projectile_rating, power_sum),
                projectile_rating.raw() < 0, object, std::to_string(projectile_rating.raw()) + " / "
                    + std::to_string(power_sum.raw()), context, diagnostic_codes::combat, load_notes);
            const auto power = saturated_power(sim::math::multiply(share, *unit.ai_combat_power),
                (share.raw() < 0) != (unit.ai_combat_power->raw() < 0), object,
                std::to_string(share.raw()) + " * " + std::to_string(unit.ai_combat_power->raw()),
                context, diagnostic_codes::combat, load_notes);
            entry.value().ai_combat_power = bounded_power(std::max(power, Fixed{}), object,
                "combat table: type " + std::to_string(profile.type_id) + ": invalid weapon "
                    + std::to_string(index), diagnostic_codes::combat, load_notes);
        }
        auto shot = shot_profile(weapon, true);
        if (!shot) { shot_refused = true; return shot.error(); }
        entry.value().shot = std::move(shot).value();
        if (shot_profile.tables.domain == tactical::BattleDomain::land
            && (!entry.value().shot || (entry.value().manual_turret_required && !entry.value().manual_turret)))
            return failure(unit.id + " " + hardpoint.id + ": incomplete land mount shot or turret");
        if (weapon.charged_projectile_index != no_index) {
            auto swapped = weapon;
            swapped.projectile_index = weapon.charged_projectile_index;
            auto charged_shot = shot_profile(swapped, true);
            if (!charged_shot) { shot_refused = true; return charged_shot.error(); }
            entry.value().charged_shot = std::move(charged_shot).value();
        }
        if (modes.barrage) {
            auto swapped = weapon;
            swapped.projectile_index = *modes.barrage;
            auto barrage_shot = shot_profile(swapped, true);
            if (!barrage_shot) { shot_refused = true; return barrage_shot.error(); }
            entry.value().barrage_shot = std::move(barrage_shot).value();
        }
        if (modes.firepower) {
            auto swapped = weapon;
            swapped.projectile_index = *modes.firepower;
            auto maximum_firepower_shot = shot_profile(swapped, true);
            if (!maximum_firepower_shot) { shot_refused = true; return maximum_firepower_shot.error(); }
            entry.value().maximum_firepower_shot = std::move(maximum_firepower_shot).value();
        }
        if (override_projectile != ion_override.end()) {
            // The override keeps the hardpoint's damage type and range (DG-12, DG-23).
            auto swapped = weapon;
            swapped.projectile_index = override_projectile->second;
            auto ability_shot = shot_profile(swapped, true);
            if (!ability_shot) { shot_refused = true; return ability_shot.error(); }
            entry.value().ability_shot = std::move(ability_shot).value();
        }
        // Fire bones fall back to the attachment bone, then to the unit's origin.
        const auto& fire_bone = hardpoint.fire_a.position ? hardpoint.fire_a : hardpoint.attachment;
        if (fire_bone.position) {
            auto placed = place(*fire_bone.position);
            if (!placed) return placed.error();
            entry.value().fire_a = placed.value();
        }
        // Its bind frame orients the cone (W-07): each axis turned like a point, unit length.
        if (fire_bone.axes) {
            std::array<Vec3, 3> turned{};
            bool usable = true;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const auto& value = (*fire_bone.axes)[axis];
                auto unit_axis = sim::math::normalize(Vec3{Fixed::from_raw(-value.y.raw()), value.x, value.z});
                if (!unit_axis) {
                    usable = false;
                    break;
                }
                turned[axis] = unit_axis.value();
            }
            if (usable) entry.value().fire_axes = turned;
        }
        entry.value().fire_b = entry.value().fire_a;
        entry.value().randomize_between_fire_bones = hardpoint.randomize_between_fire_bones;
        if (!hardpoint.fire_b.bone.empty() && hardpoint.fire_b.position) {
            auto placed = place(*hardpoint.fire_b.position);
            if (!placed) return placed.error();
            entry.value().fire_b = placed.value();
            entry.value().has_fire_b = true;
        }
        profile.weapons.push_back(entry.value());
        return std::nullopt;
        };
        auto error = append_one();
        if (!error) continue;
        if (!lenient || shot_refused) return error;
        degrade_note(notes, "unit type '" + unit.id + "' hardpoint '" + hardpoint.id + "': " + error->message
            + ": the hardpoint's weapon is dropped and the type keeps its other parts (SKP-01)");
    }
    return std::nullopt;
}

std::optional<core::Diagnostic> append_object_combat_weapon(const UnitType& unit, tactical::CombatProfile& profile,
    const PointPlacement& place, const WeaponProfileBuilder& weapon_profile, const ShotProfileBuilder& shot_profile,
    const ModeProjectiles& modes, std::vector<core::Diagnostic>* const notes, const bool lenient) {
    if (!unit.weapon) return std::nullopt;
    // SKP-01: on a lenient load an object weapon this build cannot carry is dropped and the type stays. A refusal of
    // any shot_profile still refuses the type; a lenient load repairs every known one first (SKP-02, 04, 17).
    bool shot_refused = false;
    const auto append_weapon = [&]() -> std::optional<core::Diagnostic> {
        auto entry = weapon_profile(*unit.weapon, tactical::object_weapon, unit.id + " object weapon");
        if (!entry) return entry.error();
        // A required but unbound turret clears the shared attack target on every pointing call.
        // Keep land bodies on their ordinary gun until we can actually drive the pivot.
        const bool land = shot_profile.tables.domain == tactical::BattleDomain::land;
        entry.value().object_turret_required = !land && unit.object_turret.has_value();
        // The turret and barrel bones as `turret`'s pivots and axes; false when an axis has no length (UA-05).
        const auto place_turret = [&](tactical::ManualTurretProfile& turret, const BonePoint& base,
                                      const BonePoint& barrel) -> core::Result<bool> {
            bool usable = true;
            const auto turn_axes = [&usable](const std::array<Vec3, 3>& source) {
                std::array<Vec3, 3> result;
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const auto& v = source[axis];
                    const auto normalized = sim::math::normalize(Vec3{Fixed::from_raw(-v.y.raw()), v.x, v.z});
                    if (!normalized) { usable = false; break; }
                    result[axis] = normalized.value();
                }
                return result;
            };
            auto pivot = place(*base.position);
            if (!pivot) return core::Result<bool>::failure(pivot.error());
            turret.pivot = turret.coordinate_pivot = pivot.value();
            turret.axes = turn_axes(*base.axes);
            turret.barrel = barrel.position.has_value() && barrel.axes.has_value();
            if (turret.barrel) {
                auto barrel_pivot = place(*barrel.position);
                if (!barrel_pivot) return core::Result<bool>::failure(barrel_pivot.error());
                turret.barrel_pivot = barrel_pivot.value();
                turret.barrel_axes = turn_axes(*barrel.axes);
            }
            return core::Result<bool>::success(usable);
        };
        const auto bind_turret = [&]() -> std::optional<core::Diagnostic> {
            if (!unit.object_turret || !unit.object_turret->turret.position || !unit.object_turret->turret.axes
                || (land && !unit.object_turret->speed)) return std::nullopt;
            const auto& authored = *unit.object_turret;
            tactical::ManualTurretProfile turret;
            turret.rest = authored.rest;
            entry.value().object_turret_rest_delay = authored.rest_delay.value_or(tactical::default_object_turret_rest_delay);
            entry.value().object_turret_power_up_frames = authored.power_up_frames;
            turret.speed = authored.speed.value_or(Fixed{});
            turret.yaw_extent = authored.yaw_extent.value_or(Fixed{});
            turret.pitch_extent = authored.pitch_extent.value_or(Fixed{});
            turret.xy_only = authored.xy_only;
            auto usable = place_turret(turret, authored.turret, authored.barrel);
            if (!usable) return usable.error();
            if (!usable.value() && !lenient) return failure(unit.id + ": ordinary turret has unusable bone axes (UA-05)");
            if (usable.value()) {
                entry.value().object_turret = turret;
                entry.value().object_turret_required = true;
            } else {
                degrade_note(notes, "unit type '" + unit.id + "' ordinary turret has unusable bone axes: the turret geometry is dropped (SKP-08)");
            }
            return std::nullopt;
        };
        if (auto error = bind_turret()) {
            if (!land || !lenient) return error;
            degrade_note(notes, "unit type '" + unit.id + "': " + error->message + ": the turret geometry is dropped (SKP-08)");
        }
        entry.value().range = detail::held_extent(unit.targeting_max_attack_distance.value_or(Fixed{}), tactical::max_combat_distance, weapon_profile.load_notes,
            unit.id + " object weapon", "Targeting_Max_Attack_Distance");
        entry.value().fires_forward = unit.weapon->fires_forward;
        // W-09: the turret extents, both authored, else no cone.
        if (unit.weapon->cone_width_degrees && unit.weapon->cone_height_degrees) {
            entry.value().cone_width = detail::held_extent(*unit.weapon->cone_width_degrees, max_cone_degrees, weapon_profile.load_notes,
                unit.id + " object weapon", "Fire_Cone_Width");
            entry.value().cone_height = detail::held_extent(*unit.weapon->cone_height_degrees, max_cone_degrees, weapon_profile.load_notes,
                unit.id + " object weapon", "Fire_Cone_Height");
        }
        auto shot = shot_profile(*unit.weapon, false, unit.targeting_max_attack_distance);
        if (!shot) { shot_refused = true; return shot.error(); }
        entry.value().shot = std::move(shot).value();
        // WLAB-19/71: the land object's second projectile uses the weapon's existing ability-shot binding.
        if (land && unit.alternate_projectile_index != no_index) {
            auto alternate = *unit.weapon;
            alternate.projectile_index = unit.alternate_projectile_index;
            auto held = shot_profile(alternate, false, unit.targeting_max_attack_distance);
            if (!held) { shot_refused = true; return held.error(); }
            entry.value().ability_shot = std::move(held).value();
        }
        if (unit.planetary_weapon) {
            tactical::PlanetaryWeaponProfile special;
            special.index = unit.planetary_weapon->index;
            special.target_action = unit.planetary_weapon->target_action;
            special.valid_targets = unit.planetary_weapon->valid_targets;
            const auto nearest_frames = [&](const std::optional<Fixed> seconds) -> core::Result<std::uint32_t> {
                const auto value = seconds.value_or(Fixed{});
                if (value.raw() < 0 || value.raw() > 3600 * Fixed::scale) {
                    if (!lenient) return core::Result<std::uint32_t>::failure(failure(unit.id + " special timing out of range"));
                    // SKP-07 (SKI-10): retail reads these timings as unchecked floats; a negative one reads as 0 and one
                    // above an hour as an hour.
                    degrade_note(notes, "unit type '" + unit.id + "' authors a planetary weapon timing outside [0, 3600] s: it is clamped (SKP-07)");
                    return core::Result<std::uint32_t>::success(value.raw() < 0 ? 0U : 3600U * 30U);
                }
                return core::Result<std::uint32_t>::success(static_cast<std::uint32_t>(
                    (value.raw() * 30 + Fixed::scale / 2) / Fixed::scale));
            };
            auto recharge = nearest_frames(unit.weapon->min_recharge_seconds);
            auto pulse = nearest_frames(unit.weapon->pulse_delay_seconds);
            if (!recharge || !pulse) return !recharge ? recharge.error() : pulse.error();
            special.recharge_frames = recharge.value();
            // WSW-05: the seconds a merged weapon divides, clamped as the frames are.
            special.recharge_seconds = std::clamp(unit.weapon->min_recharge_seconds.value_or(Fixed{}), Fixed{},
                Fixed::from_raw(3600 * Fixed::scale));
            special.pulse_delay_frames = pulse.value();
            profile.planetary_weapon = special;
        }
        if (modes.barrage) {
            auto swapped = *unit.weapon;
            swapped.projectile_index = *modes.barrage;
            auto barrage_shot = shot_profile(swapped, false, unit.targeting_max_attack_distance);
            if (!barrage_shot) { shot_refused = true; return barrage_shot.error(); }
            entry.value().barrage_shot = std::move(barrage_shot).value();
        }
        if (modes.firepower) {
            auto swapped = *unit.weapon;
            swapped.projectile_index = *modes.firepower;
            auto maximum_firepower_shot = shot_profile(swapped, false, unit.targeting_max_attack_distance);
            if (!maximum_firepower_shot) { shot_refused = true; return maximum_firepower_shot.error(); }
            entry.value().maximum_firepower_shot = std::move(maximum_firepower_shot).value();
        }
        const auto place_muzzles = [&](const std::vector<BonePoint>& bones, std::vector<Vec3>& muzzles,
                                       std::vector<Vec3>& axes) -> std::optional<core::Diagnostic> {
            for (const auto& bone : bones) {
                if (!bone.position) continue;
                auto placed = place(*bone.position);
                if (!placed) return placed.error();
                muzzles.push_back(placed.value());
                // RFL-15: the bone's x axis, turned like a point and unit length (zero without a frame).
                Vec3 axis{};
                if (bone.axes) {
                    const auto& x = (*bone.axes)[0];
                    if (auto turned = sim::math::normalize(Vec3{Fixed::from_raw(-x.y.raw()), x.x, x.z})) axis = turned.value();
                }
                axes.push_back(axis);
            }
            return std::nullopt;
        };
        if (auto error = place_muzzles(unit.muzzle_bones, entry.value().muzzles, entry.value().muzzle_axes)) return error;
        entry.value().muzzle_delays = unit.weapon->muzzle_delay_frames;
        if (entry.value().muzzle_delays.size() > entry.value().muzzles.size())
            entry.value().muzzle_delays.resize(entry.value().muzzles.size());
        entry.value().holds_fire_moving = unit.weapon->holds_fire_moving;
        if (unit.deployed_weapon) {
            // WDP-07: only the bones differ; limits, speed and rest stay the turret's own.
            tactical::WeaponBonePose pose{entry.value().fire_a, entry.value().fire_b, {}, {}, entry.value().object_turret};
            if (auto error = place_muzzles(unit.deployed_weapon->muzzle_bones, pose.muzzles, pose.muzzle_axes)) return error;
            bool usable = true;
            if (pose.object_turret) {
                auto placed = place_turret(*pose.object_turret, unit.deployed_weapon->turret, unit.deployed_weapon->barrel);
                if (!placed) return placed.error();
                usable = placed.value();
            }
            if (usable) entry.value().deployed = std::move(pose);
        }
        profile.weapons.push_back(entry.value());
        return std::nullopt;
    };
    auto error = append_weapon();
    if (!error) return std::nullopt;
    if (!lenient || shot_refused) return error;
    profile.planetary_weapon.reset(); // it needs the object weapon this load dropped
    degrade_note(notes, "unit type '" + unit.id + "': " + error->message
        + ": the object weapon is dropped and the type keeps its other parts (SKP-01)");
    return std::nullopt;
}

// WDP-01: the weapon bone places of a type's DEPLOY/UNDEPLOY clips in the unit's frame, one pose per weapon of the
// profile; a bone the clips do not name keeps the weapon's bind point.
std::optional<core::Diagnostic> append_deploy_pose_table(const UnitType& unit, tactical::CombatProfile& profile,
    const PointPlacement& place) {
    if (!unit.deploy_poses) return std::nullopt;
    const auto& data = *unit.deploy_poses;
    const auto slot_of = [&](const BonePoint& bone) -> std::optional<std::size_t> {
        if (!bone.position || bone.from_attached_model || !bone.owner_bone_index) return std::nullopt;
        const auto found = std::lower_bound(data.bones.begin(), data.bones.end(), *bone.owner_bone_index);
        if (found == data.bones.end() || *found != *bone.owner_bone_index) return std::nullopt;
        return static_cast<std::size_t>(found - data.bones.begin());
    };
    tactical::DeployPoseTable table;
    const std::array<std::pair<const DeployPoseData::Clip*, tactical::DeployPoseClip*>, 2> clips{{{&data.deploy, &table.deploy}, {&data.undeploy, &table.undeploy}}};
    for (const auto& [from, to] : clips) {
        to->frames = from->frames;
        to->frames_per_tick = from->frames_per_tick;
        for (const auto& segment : from->segments) {
            tactical::DeployPoseSegment posed;
            posed.from_frame = segment.from_frame;
            for (const auto& weapon : profile.weapons) {
                tactical::WeaponBonePose pose{weapon.fire_a, weapon.fire_b, weapon.muzzles, {}, {}};
                const auto put = [&](const BonePoint& bone, Vec3& target) -> std::optional<core::Diagnostic> {
                    const auto slot = slot_of(bone);
                    if (!slot) return std::nullopt;
                    auto placed = place(segment.points[*slot]);
                    if (!placed) return placed.error();
                    target = placed.value();
                    return std::nullopt;
                };
                if (weapon.hardpoint == tactical::object_weapon) {
                    std::size_t muzzle = 0;
                    for (const auto& bone : unit.muzzle_bones) {
                        if (!bone.position) continue;
                        if (muzzle < pose.muzzles.size()) {
                            if (auto error = put(bone, pose.muzzles[muzzle])) return error;
                        }
                        ++muzzle;
                    }
                } else if (weapon.hardpoint < unit.hardpoints.size()) {
                    const auto& hardpoint = unit.hardpoints[weapon.hardpoint];
                    if (auto error = put(hardpoint.fire_a.position ? hardpoint.fire_a : hardpoint.attachment, pose.fire_a)) return error;
                    if (weapon.has_fire_b) {
                        if (auto error = put(hardpoint.fire_b, pose.fire_b)) return error;
                    } else {
                        pose.fire_b = pose.fire_a;
                    }
                }
                posed.weapons.push_back(std::move(pose));
            }
            to->segments.push_back(std::move(posed));
        }
    }
    profile.deploy_poses = std::move(table);
    return std::nullopt;
}

// The placed collision meshes of one combat table. A placed mesh depends on the shape and the scale alone (PointPlacement),
// and the unit tables hold a shape once for every variant and hardpoint that uses it, so types that share both share the
// placed triangles and their tree. The keys are addresses inside the unit tables, which outlive the build.
class PlacedShapes final {
public:
    using Key = std::tuple<const Vec3*, const IndexedCollisionTriangles::Indices*, std::int64_t>;
    [[nodiscard]] static Key key(const IndexedCollisionTriangles& shape, const Fixed scale) {
        return {shape.vertices().data(), shape.indices().data(), scale.raw()};
    }
    [[nodiscard]] const tactical::CollisionMesh* find(const Key& key) const {
        const auto found = shapes_.find(key);
        return found == shapes_.end() ? nullptr : &found->second;
    }
    void add(const Key& key, const tactical::CollisionMesh& mesh) { shapes_.emplace(key, mesh); }

private:
    std::map<Key, tactical::CollisionMesh> shapes_;
};

// SKP-09 (FD-10, owner 11-26): on a lenient load a type whose model or collision geometry this build cannot place
// (a scaled coordinate or broad radius that overflows the Q24 arithmetic, a Collision_Box_Modifier above the limit)
// keeps the type and loses that geometry, as an oversized prop does (#5704); a target bone that cannot be placed is
// left out. The notes name each loss.
std::optional<core::Diagnostic> append_combat_collision_geometry(const UnitType& unit, tactical::CombatProfile& profile,
    const PointPlacement& place, PlacedShapes& shapes, std::vector<core::Diagnostic>* const notes = nullptr,
    const bool lenient = false) {
    const auto geometry = [&]() -> std::optional<core::Diagnostic> {
    for (const auto& box : unit.crusher_boxes) {
        const auto low = place(box.min), high = place(box.max);
        if (!low || !high) return failure(unit.id + ": scaled crusher box overflows");
        const auto& a = low.value();
        const auto& b = high.value();
        profile.crusher_boxes.push_back({{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)},
            {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}});
    }
    if (unit.model_collision_box) {
        auto low = place(unit.model_collision_box->min);
        auto high = place(unit.model_collision_box->max);
        if (!low || !high) return failure(unit.id + ": scaled model collision box overflows");
        const auto& a = low.value();
        const auto& b = high.value();
        profile.model_collision_box = tactical::CollisionBox{
            Vec3{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)},
            Vec3{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}};
    }
    if (unit.collision) {
        // The turned box: x from -max.y to -min.y, y from min.x to max.x.
        auto low = place(unit.collision->min);
        auto high = place(unit.collision->max);
        if (!low || !high) return failure(unit.id + ": scaled collision box overflows");
        const auto& a = low.value();
        const auto& b = high.value();
        profile.collision = tactical::CollisionBox{Vec3{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)},
            Vec3{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}};
    }
    // #536 (DG-36 to DG-38): the collidable meshes, placed like the box. A mesh named as a
    // hardpoint's Collision_Mesh damages that hardpoint (the first such hardpoint in HardPoints
    // order); the mesh named "shield" is the shield mesh.
    if (unit.collision && !unit.collision_meshes.empty()) {
        std::optional<tactical::CollisionBox> bounds;
        for (const auto& mesh : unit.collision_meshes) {
            const auto shape = PlacedShapes::key(mesh.triangles, place.scale);
            const auto* known = shapes.find(shape);
            if (known == nullptr) {
                std::vector<tactical::CollisionTriangle> triangles;
                triangles.reserve(mesh.triangles.size());
                for (const auto corners : mesh.triangles) {
                    std::array<Vec3, 3> placed{};
                    for (std::size_t corner = 0; corner < 3; ++corner) {
                        auto point = place(corners[corner]);
                        if (!point) return point.error();
                        placed[corner] = point.value();
                    }
                    triangles.push_back({placed[0], placed[1], placed[2]});
                }
                shapes.add(shape, tactical::collision_mesh(std::move(triangles), tactical::no_hardpoint, tactical::no_hardpoint, false));
                known = shapes.find(shape);
            }
            if (!known->nodes.empty()) {
                const auto& box = known->nodes[0]; // the root holds every placed corner
                if (!bounds) {
                    bounds = tactical::CollisionBox{box.min, box.max};
                } else {
                    bounds->min = {std::min(bounds->min.x, box.min.x), std::min(bounds->min.y, box.min.y), std::min(bounds->min.z, box.min.z)};
                    bounds->max = {std::max(bounds->max.x, box.max.x), std::max(bounds->max.y, box.max.y), std::max(bounds->max.z, box.max.z)};
                }
            }
            std::uint32_t damaged = tactical::no_hardpoint;
            for (std::uint32_t index = 0; index < unit.hardpoints.size(); ++index) {
                if (!unit.hardpoints[index].collision_mesh.empty()
                    && same_name(unit.hardpoints[index].collision_mesh, mesh.name)) {
                    damaged = index;
                    break;
                }
            }
            const auto source = mesh.hardpoint == no_index ? tactical::no_hardpoint : mesh.hardpoint;
            auto& placed = profile.meshes.emplace_back(*known); // shares the triangles and the tree
            placed.hardpoint = damaged;
            placed.source_hardpoint = source;
            placed.shield = same_name(mesh.name, "shield");
            placed.pose_visible = mesh.pose_visible;
        }
        profile.mesh_bounds = bounds;
        // #669 (DG-39): a shot aimed at a hardpoint damages the hardpoint its Collision_Mesh
        // names, whichever mesh it met.
        profile.aimed_routes.assign(unit.hardpoints.size(), tactical::no_hardpoint);
        for (std::uint32_t aimed = 0; aimed < unit.hardpoints.size(); ++aimed) {
            const auto& name = unit.hardpoints[aimed].collision_mesh;
            if (name.empty()) continue;
            for (std::uint32_t index = 0; index < unit.hardpoints.size(); ++index) {
                if (same_name(unit.hardpoints[index].collision_mesh, name)) {
                    profile.aimed_routes[aimed] = index;
                    break;
                }
            }
        }
        if (unit.collision_box_modifier && unit.collision_box_modifier->raw() > Fixed::scale && profile.collision) {
            if (unit.collision_box_modifier->raw() > tactical::max_sphere_modifier * Fixed::scale) {
                if (!lenient) return failure(unit.id + ": Collision_Box_Modifier above the limit");
                degrade_note(notes, "unit type '" + unit.id + "' authors a Collision_Box_Modifier above "
                    + std::to_string(tactical::max_sphere_modifier) + ": it is clamped there (SKP-09)");
                profile.sphere_modifier = Fixed::from_raw(tactical::max_sphere_modifier * Fixed::scale);
            } else {
                profile.sphere_modifier = *unit.collision_box_modifier;
            }
        }
    }
    // LBS-05: the base shield's dome, placed like the meshes, with its own gate box.
    if (unit.base_shield && !unit.base_shield->dome.triangles.empty()) {
        std::optional<tactical::CollisionBox> bounds;
        std::vector<tactical::CollisionTriangle> triangles;
        triangles.reserve(unit.base_shield->dome.triangles.size());
        for (const auto corners : unit.base_shield->dome.triangles) {
            std::array<Vec3, 3> placed{};
            for (std::size_t corner = 0; corner < 3; ++corner) {
                auto point = place(corners[corner]);
                if (!point) return point.error();
                placed[corner] = point.value();
                const auto& p = placed[corner];
                if (!bounds) {
                    bounds = tactical::CollisionBox{p, p};
                } else {
                    bounds->min = {std::min(bounds->min.x, p.x), std::min(bounds->min.y, p.y), std::min(bounds->min.z, p.z)};
                    bounds->max = {std::max(bounds->max.x, p.x), std::max(bounds->max.y, p.y), std::max(bounds->max.z, p.z)};
                }
            }
            triangles.push_back({placed[0], placed[1], placed[2]});
        }
        profile.dome = tactical::collision_mesh(std::move(triangles), tactical::no_hardpoint, tactical::no_hardpoint, true);
        profile.dome_bounds = bounds;
    }
    // FD-10: enclose every corner under any rotation, including attachments. Pad for mesh
    // endpoint/vertex grid rounding and Q24 placement; none of this changes the narrow shape.
    const auto* bounds = profile.model_collision_box ? &*profile.model_collision_box
        : (profile.mesh_bounds ? &*profile.mesh_bounds : nullptr);
    if (bounds != nullptr) {
        const std::array<Fixed, 3> low{bounds->min.x, bounds->min.y, bounds->min.z};
        const std::array<Fixed, 3> high{bounds->max.x, bounds->max.y, bounds->max.z};
        std::array<Fixed, 3> extent{};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            auto opposite = sim::math::negate(low[axis]);
            if (!opposite) return failure(unit.id + ": model collision broad radius overflows");
            extent[axis] = std::max(opposite.value(), high[axis]);
        }
        auto radius = sim::math::length(Vec3{extent[0], extent[1], extent[2]});
        if (!radius) return failure(unit.id + ": model collision broad radius overflows");
        auto placement_guard = sim::math::multiply(radius.value(), Fixed::from_raw(32));
        if (!placement_guard) return failure(unit.id + ": model collision broad radius overflows");
        Fixed grid_guard{};
        if (!profile.model_collision_box) for (const auto& mesh : profile.meshes) {
            if (mesh.grid_exponent <= 6) grid_guard = std::max(grid_guard,
                Fixed::from_raw((Fixed::scale / 16) * (std::int64_t{1} << mesh.grid_exponent)));
        }
        auto padding = sim::math::add(grid_guard, placement_guard.value());
        if (!padding) return failure(unit.id + ": model collision broad radius overflows");
        auto conservative = sim::math::add(radius.value(), padding.value());
        if (!conservative) return failure(unit.id + ": model collision broad radius overflows");
        auto rounded = sim::math::add(conservative.value(), Fixed::from_raw(1));
        if (!rounded) return failure(unit.id + ": model collision broad radius overflows");
        profile.model_collision_radius = rounded.value();
    }
    return std::nullopt;
    };
    if (auto error = geometry()) {
        if (!lenient) return error;
        profile.model_collision_box.reset();
        profile.collision.reset();
        profile.meshes.clear();
        profile.mesh_bounds.reset();
        profile.dome.reset();
        profile.dome_bounds.reset();
        profile.aimed_routes.clear();
        profile.sphere_modifier.reset();
        profile.model_collision_radius = {};
        degrade_note(notes, "unit type '" + unit.id + "': " + error->message
            + ": the type keeps no collision geometry (SKP-09)");
    }
    for (const auto& bone : unit.target_bones) {
        if (!bone.position) continue;
        auto placed = place(*bone.position);
        if (!placed) {
            if (!lenient) return placed.error();
            degrade_note(notes, "unit type '" + unit.id + "' has a target bone this build cannot place: the bone is left out (SKP-09)");
            continue;
        }
        profile.target_bones.push_back(placed.value());
    }
    return std::nullopt;
}

std::optional<core::Diagnostic> bind_combat_profile_identity(const UnitType& unit, tactical::CombatProfile& profile,
    const ShotProfileBuilder& shot_profile, std::map<std::uint32_t, std::uint32_t>& set_index, bool weapons_only) {
    profile.type_id = assets::object_type_crc(unit.id);
    profile.living_projectile_collision = unit.living_projectile_collision;
    profile.valid_target = unit.valid_target;
    profile.special_weapon = unit.special_weapon;
    profile.star_base = unit.star_base;
    profile.capture_point = unit.capture_point;
    profile.category_bits = unit.category_bits;
    profile.attack_category_restrictions = unit.attack_category_restrictions;
    profile.hero = unit.named_hero || unit.generic_hero;
    if (unit.tactical_super_weapon) {
        // TSW-01..05: seconds become whole frames by truncation (the debris delay and post wait are authored as frames);
        // Max_Speed and Max_Thrust are the object's own tags, read as authored (the approach is not a locomotor move).
        const auto& weapon = *unit.tactical_super_weapon;
        constexpr auto frame_cap = 3600U * tactical::logical_frames_per_second;
        const auto authored_frames = [](const Fixed value) {
            return static_cast<std::uint32_t>(std::clamp<std::int64_t>(value.raw() / Fixed::scale, 0, frame_cap));
        };
        tactical::TswProfile tsw;
        tsw.attack_distance = weapon.attack_distance;
        tsw.max_speed = unit.movement.max_speed.value_or(Fixed{});
        tsw.max_thrust = unit.movement.max_thrust.value_or(Fixed{});
        tsw.power_up_frames = detail::truncated_frames(weapon.power_up_countdown_seconds, frame_cap);
        tsw.attack_anim_frames = detail::truncated_frames(weapon.attack_clip_seconds, frame_cap);
        tsw.debris_delay_frames = authored_frames(weapon.explosion_debris_creation_frame_delay);
        tsw.post_destruction_wait_frames = authored_frames(weapon.post_destruction_wait_frames);
        profile.tactical_super_weapon = tsw;
    }
    profile.redirect_damage_to_teammates = unit.redirect_damage_to_teammates;
    profile.passive_missile_shield_radius = unit.passive_missile_shield_radius.value_or(Fixed{});
    profile.ranged_target_z_adjust = unit.ranged_target_z_adjust.value_or(Fixed{});
    profile.has_ranged_target_z_adjust = unit.ranged_target_z_adjust.has_value();
    // DG-24: a radius of zero or less is no fixed radius; the cap is the one every other inaccuracy has.
    profile.fire_inaccuracy_fixed_radius = Fixed::from_raw(std::clamp<std::int64_t>(
        unit.fire_inaccuracy_fixed_radius.value_or(Fixed{}).raw(), 0, (std::int64_t{1} << 18) * Fixed::scale));
    // WST-07/08: the type-level reveal range, whether or not the type has REVEAL.
    profile.target_stealth = unit.target_stealth_units;
    profile.squashable = unit.squashable;
    profile.squashable_by_supercrusher = unit.squashable_by_supercrusher;
    profile.supercrusher = unit.supercrusher;
    if (!unit.squash_damage_type.empty()) {
        profile.squash_damage_type = shot_profile.types.damage(unit.squash_damage_type);
        profile.squash_damage_kind = tactical::damage_kind(unit.squash_damage_type);
    }
    profile.turns_limited_turrets = unit.turns_limited_turrets;
    if (unit.target_stealth_units) profile.stealth_detection_range = unit.fow_reveal_range.value_or(Fixed{});
    std::uint32_t death_slot = 0;
    for (const auto index : unit.death_projectile_indices) {
        const auto slot = death_slot++;
        Weapon payload;
        payload.projectile_index = index;
        auto shot = shot_profile(payload, false);
        if (!shot) return shot.error();
        if (!shot.value()) {
            // #5696: a Death_Projectiles name that no projectile (with a speed) answers spawns nothing at death;
            // a tolerant load drops that entry and keeps the type.
            if (shot_profile.notes == nullptr) {
                // A strict load takes retail's rule as well: the entry spawns nothing at death, the type stays (never stricter than
                // retail, which builds no effect for a name it cannot find).
                if (shot_profile.dropped != nullptr) {
                    core::LoadNote dropped_note;
                    dropped_note.code = "EAWR-LOAD-0453";
                    dropped_note.object = unit.id;
                    dropped_note.tag = "Death_Projectiles";
                    dropped_note.action = core::LoadAction::skipped_object;
                    dropped_note.effective_value = "no death effect for this entry";
                    dropped_note.message = "unit type '" + unit.id + "' Death_Projectiles entry names no projectile with a speed: the entry is dropped";
                    shot_profile.dropped->append(std::move(dropped_note));
                }
                continue;
            }
            auto note = failure("unit type '" + unit.id + "' Death_Projectiles entry"
                + " names no projectile with a speed: the entry is dropped");
            note.severity = core::Severity::warning;
            shot_profile.notes->push_back(std::move(note));
            continue;
        }
        profile.death_projectiles.push_back(*shot.value());
        profile.death_projectile_slots.push_back(slot);
    }
    // WAR-108: the death draw covers every authored entry; keep the slots only when one was dropped.
    if (profile.death_projectiles.size() == unit.death_projectile_indices.size()) profile.death_projectile_slots.clear();
    else profile.death_projectile_authored = static_cast<std::uint32_t>(unit.death_projectile_indices.size());
    // #5696 rule: UNVERIFIED - retail may have no load check for Retreat_Self_Destruct_Explosion (inferred from the absence
    // of a validation string in the debug build; the parse itself was not decompiled). An unresolved name leaves the
    // station without a retreat blast (RP-09). Both a strict and a tolerant load keep the type and note it.
    const auto unresolved_retreat = [&]() -> std::optional<core::Diagnostic> {
        if (shot_profile.notes == nullptr) {
            // A strict load keeps the type too and says so: a name retail cannot find is a missing effect there, never a refused battle.
            if (shot_profile.dropped != nullptr) {
                core::LoadNote dropped_note;
                dropped_note.code = "EAWR-LOAD-0454";
                dropped_note.object = unit.id;
                dropped_note.tag = "Retreat_Self_Destruct_Explosion";
                dropped_note.authored_value = unit.retreat_self_destruct;
                dropped_note.action = core::LoadAction::skipped_object;
                dropped_note.effective_value = "no retreat blast";
                dropped_note.message = "unit type '" + unit.id + "' Retreat_Self_Destruct_Explosion names no projectile with a speed: no retreat blast";
                shot_profile.dropped->append(std::move(dropped_note));
            }
            return std::nullopt;
        }
        auto note = failure("unit type '" + unit.id + "' Retreat_Self_Destruct_Explosion '" + unit.retreat_self_destruct
            + "' names no projectile with a speed: no retreat blast");
        note.severity = core::Severity::warning;
        shot_profile.notes->push_back(std::move(note));
        return std::nullopt;
    };
    if (unit.retreat_self_destruct_index != no_index) {
        Weapon payload;
        payload.projectile_index = unit.retreat_self_destruct_index;
        auto shot = shot_profile(payload, false);
        if (!shot) return shot.error();
        if (!shot.value()) {
            if (auto refused = unresolved_retreat()) return refused;
        } else {
            profile.retreat_explosion = *shot.value();
        }
    } else if (!unit.retreat_self_destruct.empty()) {
        if (auto refused = unresolved_retreat()) return refused;
    }
    if (unit.targeting_max_attack_distance) {
        profile.max_attack_distance = detail::held_extent(*unit.targeting_max_attack_distance, tactical::max_combat_distance,
            shot_profile.dropped, unit.id, "Targeting_Max_Attack_Distance");
    }
    profile.stickiness = unit.targeting_stickiness_seconds.value_or(Fixed{}); // WCC-15
    profile.min_attack_distance = unit.targeting_min_attack_distance.value_or(Fixed{});
    if (!weapons_only && unit.targeting_priority_set_index != no_index) {
        const auto [entry, inserted] =
            set_index.emplace(unit.targeting_priority_set_index, static_cast<std::uint32_t>(set_index.size()));
        static_cast<void>(inserted);
        profile.priority_set = entry->second;
    }
    return std::nullopt;
}

// The weapon number a combat-table refusal names ("... of hardpoint 3", "invalid weapon 3", "... object weapon").
[[nodiscard]] std::optional<std::uint32_t> refused_weapon(const std::string& message) {
    if (message.find("object weapon") != std::string::npos) return tactical::object_weapon;
    for (const std::string_view key : {"hardpoint ", "weapon "}) {
        const auto at = message.rfind(key);
        if (at == std::string::npos) continue;
        std::uint64_t number = 0;
        std::size_t digits = 0;
        for (auto i = at + key.size(); i < message.size() && message[i] >= '0' && message[i] <= '9'; ++i, ++digits)
            number = number * 10 + static_cast<std::uint64_t>(message[i] - '0');
        if (digits != 0 && number <= std::numeric_limits<std::uint32_t>::max()) return static_cast<std::uint32_t>(number);
    }
    return std::nullopt;
}

// SKP-16 (the #4589 per-profile fallback, owner 11-26): the profile in table.profiles.front() fails the combat table's
// check alone. Instead of dropping the type, the part the refusal names is neutralised (its weapon, turret, geometry,
// payload or limit) with a note, and the check runs again, until it passes or nothing the refusal names is left to
// neutralise. Returns whether the type could be kept; the caller drops the type only when it returns false.
[[nodiscard]] bool neutralise_combat_profile(tactical::CombatTable& table, const std::string& name,
    std::vector<core::Diagnostic>* const notes, const tactical::BattleDomain domain) {
    const auto has = [](const std::string& text, const std::string_view part) { return text.find(part) != std::string::npos; };
    std::string previous;
    bool payload_cleared = false;
    for (std::size_t round = 0; round < 4096; ++round) {
        const auto result = tactical::validate_combat(table);
        if (result) return true;
        const auto message = result.error().message;
        auto& profile = table.profiles.front();
        const auto note = [&](const std::string& part) {
            degrade_note(notes, "unit type " + name + ": " + message + ": " + part + " (SKP-16)");
        };
        const auto drop_weapon = [&](const std::uint32_t id, const std::string_view what) {
            const auto found = std::find_if(profile.weapons.begin(), profile.weapons.end(),
                [&](const tactical::WeaponProfile& weapon) { return weapon.hardpoint == id; });
            if (found == profile.weapons.end()) return false;
            profile.weapons.erase(found);
            note(std::string(what));
            return true;
        };
        const auto clear_payload = [&] {
            if (profile.death_projectiles.empty() && !profile.retreat_explosion) return false;
            profile.death_projectiles.clear();
            profile.death_projectile_slots.clear();
            profile.death_projectile_authored = 0;
            profile.retreat_explosion.reset();
            note("the death and retreat projectiles are dropped");
            return true;
        };
        // The death payloads are checked as object weapons of a copy, so a refusal that names a weapon may mean a payload:
        // it does when the check without the payloads no longer reports it.
        const auto payload_refused = [&] {
            if (profile.death_projectiles.empty() && !profile.retreat_explosion) return false;
            auto probe = table;
            probe.profiles.front().death_projectiles.clear();
            probe.profiles.front().retreat_explosion.reset();
            const auto rest = tactical::validate_combat(probe);
            return static_cast<bool>(rest) || rest.error().message != message;
        };
        const auto clear_geometry = [&] {
            profile.model_collision_box.reset();
            profile.collision.reset();
            profile.meshes.clear();
            profile.mesh_bounds.reset();
            profile.dome.reset();
            profile.dome_bounds.reset();
            profile.aimed_routes.clear();
            profile.sphere_modifier.reset();
            profile.model_collision_radius = {};
            note("the collision geometry is dropped");
            return true;
        };
        bool changed = false;
        if (message == previous) {
            // The same refusal after its fix: the death payloads are validated through a copy of the weapon check, so
            // the weapon the message names may be a payload. Drop the payloads once, then give up.
            if (payload_cleared) return false;
            payload_cleared = true;
            changed = clear_payload();
        } else if (has(message, "destruction survivor")) {
            profile.destruction_survivors.reset();
            note("the destruction survivors are dropped");
            changed = true;
        } else if (has(message, "projectile defence radius")) {
            const auto limit = tactical::max_combat_distance * Fixed::scale;
            profile.passive_missile_shield_radius = Fixed::from_raw(std::clamp<std::int64_t>(
                profile.passive_missile_shield_radius.raw(), 0, limit));
            profile.ranged_target_z_adjust = Fixed::from_raw(std::clamp<std::int64_t>(
                profile.ranged_target_z_adjust.raw(), -limit, limit));
            note("the missile-shield radius and ranged-target height are clamped");
            changed = true;
        } else if (has(message, "death projectile height")) {
            profile.ranged_target_z_adjust = {};
            note("the ranged-target height reads as 0");
            changed = true;
        } else if (has(message, "attack distance out of range")) {
            profile.max_attack_distance.reset();
            note("the attack distance reads as unauthored");
            changed = true;
        } else if (has(message, "too many weapons")) {
            profile.weapons.resize(tactical::max_weapons_per_type);
            note("the weapons beyond the supported count are dropped");
            changed = true;
        } else if (has(message, "planetary weapon")) {
            profile.planetary_weapon.reset();
            note("the planetary weapon is dropped");
            changed = true;
        } else if (has(message, "tactical super weapon")) {
            profile.tactical_super_weapon.reset();
            note("the tactical super weapon is dropped");
            changed = true;
        } else if (has(message, "holder projectile override")) {
            for (auto& weapon : profile.weapons) weapon.lucky_shots.clear();
            note("the lucky-shot projectile overrides are dropped");
            changed = true;
        } else if (has(message, "invalid object turret") || has(message, "invalid manual turret")) {
            const auto id = has(message, "invalid object turret") ? std::optional<std::uint32_t>(tactical::object_weapon)
                                                                  : refused_weapon(message);
            for (auto& weapon : profile.weapons) {
                if (!id || weapon.hardpoint != *id) continue;
                weapon.object_turret.reset();
                if (domain == tactical::BattleDomain::land) weapon.object_turret_required = false;
                weapon.deployed.reset();
                weapon.manual_turret.reset();
                changed = true;
            }
            if (changed) note("the turret geometry is dropped");
        } else if (has(message, "muzzle bones of deployed weapon")) {
            for (auto& weapon : profile.weapons) changed = std::exchange(weapon.deployed, std::nullopt).has_value() || changed;
            if (changed) note("the deployed weapon bones are dropped");
        } else if (has(message, "muzzle bones")) {
            if (const auto id = refused_weapon(message)) {
                for (auto& weapon : profile.weapons) {
                    if (weapon.hardpoint != *id) continue;
                    weapon.muzzles.clear();
                    weapon.muzzle_axes.clear();
                    weapon.muzzle_delays.clear();
                    weapon.deployed.reset();
                    changed = true;
                }
                if (changed) note("the muzzle bones are dropped");
            }
        } else if (has(message, "death projectile speed")) {
            changed = clear_payload();
        } else if (has(message, "collision meshes need") || has(message, "collision mesh") || has(message, "invalid collision")
                   || has(message, "mesh bounds") || has(message, "aimed hardpoint route")
                   || has(message, "with collision meshes")) {
            changed = clear_geometry();
        } else if (has(message, "invalid target hardpoint")) {
            constexpr auto limit = tactical::max_combat_distance * Fixed::scale;
            const auto outside = [](const Fixed value) { return value.raw() < -limit || value.raw() > limit; };
            changed = std::erase_if(profile.hardpoints, [&](const tactical::TargetHardpoint& hardpoint) {
                return hardpoint.hardpoint >= tactical::max_hardpoints_per_type || outside(hardpoint.position.x)
                    || outside(hardpoint.position.y) || outside(hardpoint.position.z);
            }) != 0;
            if (changed) note("the hardpoint target points outside the supported range are dropped");
        } else if (has(message, "weapon") || has(message, "hardpoint") || has(message, "projectile of")) {
            if (payload_refused()) changed = clear_payload();
            else if (const auto id = refused_weapon(message)) changed = drop_weapon(*id, "the weapon is dropped");
            // a refusal naming a weapon the profile does not hold comes from a death or retreat payload
            if (!changed) changed = clear_payload();
        } else if (has(message, "target bone")) {
            profile.target_bones.clear();
            note("the target bones are dropped");
            changed = true;
        }
        if (!changed) return false;
        previous = message;
    }
    return false;
}

} // namespace

namespace detail {
std::optional<tactical::FlightProfile> land_thrown_flight(const Projectile& projectile, core::LoadNoteBuffer* const notes) {
    tactical::ShotProfile shot;
    std::vector<core::Diagnostic> repairs;
    if (bind_projectile_flight(projectile, tactical::BattleDomain::land, shot, &repairs, notes)) return std::nullopt;
    return shot.flight && shot.flight->kind == tactical::FlightKind::grenade ? shot.flight : std::nullopt;
}

std::optional<Vec3> unit_frame_point(const Vec3& point, const std::optional<Fixed>& scale) {
    UnitType unit;
    const auto placed = PointPlacement{unit, scale.value_or(Fixed::from_raw(Fixed::scale))}(point);
    return placed ? std::optional{placed.value()} : std::nullopt;
}
} // namespace detail

core::Result<tactical::CombatTable> combat_table(const UnitTables& tables, const ContentErrors policy,
    std::vector<core::Diagnostic>* const skipped, core::LoadNoteBuffer* load_notes, const bool weapons_only,
    CombatPhase* const phase) {
    core::LoadNoteBuffer ignored_notes;
    auto& load = load_notes ? *load_notes : ignored_notes;
    using Result = core::Result<tactical::CombatTable>;
    const ContentTypeSelection type_selection(tables);
    type_selection.emit_notes(tables, diagnostic_codes::combat, load_notes);
    const CategoryBits category_bits{tables};

    const auto types = damage_type_index(tables);
    // AB-66 (#561): the craft of a squadron whose team container has ION_CANNON_SHOT fire its
    // override projectile from their hardpoints while it is on; craft unit index -> projectile.
    std::map<std::size_t, std::uint32_t> ion_override;
    for (const auto& squadron : tables.units) {
        if (!type_selection.keeps(squadron)) continue;
        if (squadron.kind != UnitKind::squadron) continue;
        for (const auto& ability : squadron.team_abilities) {
            if (!same_name(ability.type, "ION_CANNON_SHOT") || ability.projectile_index == no_index) continue;
            for (const auto& member : squadron.members) {
                if (member.craft_index < tables.units.size()) {
                    const auto* winner = type_selection.find(tables.units[member.craft_index].id);
                    const auto winner_index = static_cast<std::size_t>(winner - tables.units.data());
                    ion_override.emplace(winner_index, ability.projectile_index);
                }
            }
        }
    }

    std::map<std::size_t, std::map<tactical::TypeId, std::uint32_t>> lucky_override;
    for (std::size_t index = 0; index < tables.units.size(); ++index) {
        const auto& holder = tables.units[index];
        if (!type_selection.keeps(holder)) continue;
        const auto& authored = holder.kind == UnitKind::squadron ? holder.team_abilities : holder.abilities;
        for (const auto& ability : authored) {
            if (!same_name(ability.type, "LUCKY_SHOT") || ability.projectile_index == no_index) continue;
            if (holder.kind != UnitKind::squadron) lucky_override[index].insert_or_assign(assets::object_type_crc(holder.id), ability.projectile_index);
            else for (const auto& member : holder.members) {
                if (member.craft_index >= tables.units.size()) continue;
                const auto* winner = type_selection.find(tables.units[member.craft_index].id);
                if (winner) lucky_override[static_cast<std::size_t>(winner - tables.units.data())].insert_or_assign(assets::object_type_crc(holder.id), ability.projectile_index);
            }
        }
    }

    // space-targeting R-01: Hardpoint_Recharge_Cutoff_For_Opportunity_Fire. A mod without the tag
    // forces nothing.
    std::optional<Fixed> opportunity_cutoff;
    for (const auto& constant : tables.constants.scalars) {
        if (constant.tag == "Hardpoint_Recharge_Cutoff_For_Opportunity_Fire") opportunity_cutoff = constant.value;
    }

    tactical::CombatTable table;
    table.pad_neutral_factions = tables.pad_neutral_factions;
    table.land_scattering_factions = tables.land_scattering_factions;
    for (const auto& constant : tables.constants.scalars) {
        if (constant.tag == "Melee_Cutoff_Range") table.melee_cutoff = constant.value.value_or(Fixed{});
        // A-05: a boolean loads as 0/1; a mod without the tag keeps FoC's shipped false.
        if (constant.tag == "Auto_Rotate_For_Space_Targeting") {
            table.auto_rotate_for_targeting = constant.value.has_value() && constant.value->raw() != 0;
        }
    }
    std::map<std::uint32_t, std::uint32_t> set_index; // unit tables' set index -> combat table's
    // WTA-21: every loaded set is in the combat table at its unit-tables index, so Lua Set_Targeting_Priorities can name any
    // of them and the script host reads the same index from the tables.
    for (std::uint32_t source = 0; !weapons_only && source < tables.priority_sets.size(); ++source) set_index.emplace(source, source);
    const auto clear_oversized_geometry = [&](tactical::CombatProfile& profile, const std::string& id,
                                              std::vector<core::Diagnostic>* const notes) {
        if (policy != ContentErrors::skip_object) return;
        // #5704: oversized scaled props keep their type and lose unsupported collision geometry.
        const auto limit = tactical::max_combat_distance * Fixed::scale;
        const auto inside = [&](const Vec3& p) {
            return p.x.raw() >= -limit && p.x.raw() <= limit && p.y.raw() >= -limit && p.y.raw() <= limit
                && p.z.raw() >= -limit && p.z.raw() <= limit;
        };
        const auto outside = [&](const std::optional<tactical::CollisionBox>& box) {
            return box && (!inside(box->min) || !inside(box->max));
        };
        if (!outside(profile.collision) && !outside(profile.model_collision_box)) return;
        profile.collision.reset();
        profile.model_collision_box.reset();
        profile.model_collision_radius = {};
        profile.meshes.clear();
        profile.mesh_bounds.reset();
        profile.dome.reset();
        profile.dome_bounds.reset();
        if (notes != nullptr) {
            auto note = failure("unit type '" + id + "' collision box exceeds the supported combat domain: "
                "the type keeps no collision box (retail has no such limit)");
            note.severity = core::Severity::warning;
            notes->push_back(std::move(note));
        }
    };
    PlacedShapes shapes; // touched only with collision geometry, which the parallel build never has
    // The rows of the unit types [begin, end). Everything it writes is a parameter, so ranges may run side by side.
    const auto build_range = [&](const std::size_t begin, const std::size_t end, tactical::CombatTable& out,
        std::vector<core::Diagnostic>* const noted, core::LoadNoteBuffer& load_out,
        std::map<std::uint32_t, std::uint32_t>& sets) -> std::optional<core::Diagnostic> {
    // The projectile a weapon fires (#74, DG-21 to DG-25): its damage (a hardpoint's own positive
    // damage before the projectile's), speed and flags; the weapon's own Damage_Type before the
    // projectile's; a hardpoint's range limits its travel.
    const ShotProfileBuilder shot_profile{tables, types, category_bits,
        lenient_notes(policy, noted), &load_out};
    // One unit type's rows, built whole before any is added: a type that fails adds nothing.
    const auto build_unit = [&](const std::size_t unit_index) -> std::optional<core::Diagnostic> {
        const auto& unit = tables.units[unit_index];
        const auto footprint = detail::space_footprint(unit.id, unit.scale_factor, unit.footprint, load_out,
            unit.kind != UnitKind::craft && unit.kind != UnitKind::squadron);
        if (!footprint) return footprint.error();
        if (unit.kind == UnitKind::squadron) {
            tactical::CombatProfile company;
            company.type_id = assets::object_type_crc(unit.id);
            company.category_bits = unit.category_bits;
            company.special_weapon = unit.special_weapon;
            out.footprints.push_back(target_footprint(footprint.value()));
            if (unit.unit_ai) out.unit_ai_types.push_back(assets::object_type_crc(unit.id));
            out.retaliation_team_types.push_back(std::move(company));
            return std::nullopt; // squadrons act through their craft (#75)
        }
        const auto override_projectile = ion_override.find(unit_index);
        ModeProjectiles modes;
        for (const auto& ability : unit.abilities) {
            if (ability.projectile_index == no_index) continue;
            if (same_name(ability.type, "BARRAGE")) modes.barrage = ability.projectile_index;
            if (tables.domain == tactical::BattleDomain::land && same_name(ability.type, "MAXIMUM_FIREPOWER"))
                modes.firepower = ability.projectile_index;
        }
        const auto scale = unit.scale_factor.value_or(Fixed::from_raw(Fixed::scale));
        // A model point in the unit's frame: scaled by Scale_Factor, then turned by FoC's fixed
        // +90 degrees about Z (R-ROT-01, R-ROT-04: ship noses lie on model -Y, the unit faces +X),
        // so (x, y, z) becomes (-y, x, z).
        const PointPlacement place{unit, scale};
        tactical::CombatProfile profile;
        profile.land_rig = unit.land_rig;
        profile.projectile_selects_muzzle = tables.domain == tactical::BattleDomain::land && unit.projectile_type_count > 1;
        if (profile.land_rig.data) {
            const auto speed = domain_tag(tables.domain, DomainTag::speed_multiplier);
            for (const auto& constant : tables.constants.scalars)
                if (core::iequals(constant.tag, speed) && constant.value && *constant.value > Fixed{})
                    profile.land_speed_factor = *constant.value;
            for (const auto& constant : tables.land_animation_constants) {
                if (!constant.value) continue;
                if (constant.tag == "WalkAnimationCutoff") profile.land_walk_cutoff = *constant.value;
                if (constant.tag != "IdleWalkBlendTime" && constant.tag != "MoveBlendTime") continue;
                auto ticks = sim::math::multiply(*constant.value, Fixed::from_integer(tactical::logical_frames_per_second).value());
                if (!ticks) continue;
                if (constant.tag == "MoveBlendTime") profile.land_move_blend_ticks = ticks.value();
                else profile.land_blend_ticks = ticks.value();
            }
        }
        auto unit_set_index = sets; // committed only when the whole type builds
        if (auto phase_error = bind_combat_profile_identity(unit, profile, shot_profile, unit_set_index, weapons_only))
            return phase_error;
        if (!unit.destruction_survivors.empty()) {
            auto& survivors = profile.destruction_survivors.emplace();
            survivors.minimum = unit.survivor_minimum;
            survivors.maximum = unit.survivor_maximum;
            survivors.flyout_distance = unit.survivor_flyout_distance;
            survivors.ejection = unit.survivor_ejection;
            if (unit.survivor_bay.axes) {
                const auto& axis = (*unit.survivor_bay.axes)[0];
                const auto turned_x = sim::math::subtract(Fixed{}, axis.y);
                if (!turned_x && !shot_profile.notes) return turned_x.error();
                if (turned_x) survivors.bay_direction = Vec3{turned_x.value(), axis.x, axis.z};
                else degrade_note(shot_profile.notes, "unit type '" + unit.id
                    + "' has a survivor bay axis this build cannot turn: survivors leave without a bay direction (SKP-11)");
            }
            for (const auto& authored : unit.destruction_survivors) {
                tactical::DestructionSurvivorChoice choice;
                choice.weight = authored.weight;
                if (authored.type_index < tables.units.size()) {
                    const auto& target = tables.units[authored.type_index];
                    if (type_selection.keeps(target) && (!target.model_path.empty() || target.kind == UnitKind::squadron)) {
                        choice.type = assets::object_type_crc(target.id);
                        for (const auto& faction : detail::tokens(target.affiliation))
                            choice.affiliations.push_back(assets::object_type_crc(faction));
                        if (target.kind == UnitKind::squadron) {
                            choice.company = true;
                            choice.max_squad_size = target.max_squad_size;
                            for (const auto& member : target.members) {
                                if (member.craft_index >= tables.units.size()) continue;
                                const auto& body = tables.units[member.craft_index];
                                if (!type_selection.keeps(body) || body.model_path.empty()) continue;
                                if (choice.members.empty()) choice.create_team = body.creates_team;
                                choice.members.push_back(assets::object_type_crc(body.id));
                            }
                        }
                    }
                }
                survivors.choices.push_back(std::move(choice));
            }
        }
        auto* const degraded = lenient_notes(policy, noted);
        const bool lenient = degraded != nullptr;
        const WeaponProfileBuilder weapon_profile{category_bits, opportunity_cutoff, degraded, load_notes};
        // The AI's combat power figure (A-06, research AT-09): a weapon hardpoint's share of the type's
        // AI_Combat_Power is its projectile's AI_Combat_Power over the sum of all its weapon
        // hardpoints' projectiles'.
        const ProjectilePower projectile_power{tables};
        Fixed power_sum{};
        for (const auto& hardpoint : unit.hardpoints) {
            power_sum = add_power(power_sum, projectile_power(hardpoint), unit.id,
                unit.id + " AI combat power: ", diagnostic_codes::combat, load_notes);
        }
        if (auto phase_error = append_hardpoint_combat_profiles(unit, profile, place, weapon_profile, shot_profile,
                projectile_power, power_sum, modes, override_projectile, ion_override, noted, load_notes,
                lenient))
            return phase_error;
        if (auto phase_error = append_object_combat_weapon(unit, profile, place, weapon_profile, shot_profile, modes,
                noted, lenient))
            return phase_error;
        if (auto phase_error = append_deploy_pose_table(unit, profile, place)) {
            if (!lenient) return phase_error;
            // SKP-10 (WDP-01): deploy poses this build cannot place leave the weapons at their bind points.
            profile.deploy_poses.reset();
            degrade_note(noted, "unit type '" + unit.id + "': " + phase_error->message
                + ": the deploy pose table is dropped (SKP-10)");
        }
        if (const auto lucky = lucky_override.find(unit_index); lucky != lucky_override.end()
            && !unit.abilities.empty() && same_name(unit.abilities.front().type, "LUCKY_SHOT")) {
            for (auto& weapon : profile.weapons) {
                const auto* authored = weapon.hardpoint == tactical::object_weapon ? (unit.weapon ? &*unit.weapon : nullptr)
                    : weapon.hardpoint < unit.hardpoints.size() && unit.hardpoints[weapon.hardpoint].weapon
                        ? &*unit.hardpoints[weapon.hardpoint].weapon : nullptr;
                if (!authored) continue;
                for (const auto& [holder, projectile] : lucky->second) {
                    auto swapped = *authored;
                    swapped.projectile_index = projectile;
                    auto shot = shot_profile(swapped, weapon.hardpoint != tactical::object_weapon);
                    if (!shot) return shot.error();
                    weapon.lucky_shots.push_back({holder, std::move(shot).value()});
                }
            }
        }
        if (weapons_only) {
            profile.priority_set.reset();
        } else {
            if (auto phase_error = append_combat_collision_geometry(unit, profile, place, shapes, noted, lenient))
                return phase_error;
            clear_oversized_geometry(profile, unit.id, shot_profile.notes);
        }
        out.footprints.push_back(target_footprint(footprint.value()));
        if (unit.unit_ai) out.unit_ai_types.push_back(assets::object_type_crc(unit.id));
        sets = std::move(unit_set_index);
        out.profiles.push_back(std::move(profile));
        return std::nullopt;
    };
    for (std::size_t unit_index = begin; unit_index < end; ++unit_index) {
        if (!type_selection.keeps(tables.units[unit_index])) continue;
        auto error = build_unit(unit_index);
        if (!error) continue;
        // Content-error policy (#4589): FoC loads a game with a bad object in it. A lenient load skips that
        // type and reports it; AG-11 omits its placements and launches. Strict refuses the table.
        if (policy == ContentErrors::strict) return error;
        error->message = "skipped unit type '" + tables.units[unit_index].id + "': " + error->message;
        if (skipped != nullptr) noted->push_back(std::move(*error));
    }
    return std::nullopt;
    };
    if (phase != nullptr && weapons_only && policy == ContentErrors::skip_object && load_notes == nullptr) {
        struct Part {
            tactical::CombatTable table;
            std::vector<core::Diagnostic> skipped;
        };
        std::vector<Part> parts(sim::tick_partition_count);
        const auto ran = phase->executor.execute_phase("auto-resolve-tables", sim::tick_partition_count + 1,
            [&](const std::size_t job) {
                if (job == 0) {
                    if (phase->beside) phase->beside();
                    return;
                }
                auto& part = parts[job - 1];
                const auto range = sim::partition_range(job - 1, tables.units.size());
                core::LoadNoteBuffer unused;
                auto sets = set_index;
                static_cast<void>(build_range(range.begin, range.end, part.table, skipped ? &part.skipped : nullptr, unused, sets));
            });
        if (!ran) {
            phase->failed = ran.error();
            return Result::failure(ran.error());
        }
        phase->damage_names = types;
        // In range order, which is unit order. A warning names a thing once, also across ranges.
        std::set<std::string> said;
        if (skipped != nullptr) for (const auto& note : *skipped) said.insert(note.message);
        const auto append = [](auto& into, auto& from) {
            into.insert(into.end(), std::make_move_iterator(from.begin()), std::make_move_iterator(from.end()));
        };
        for (auto& part : parts) {
            append(table.profiles, part.table.profiles);
            append(table.footprints, part.table.footprints);
            append(table.unit_ai_types, part.table.unit_ai_types);
            append(table.retaliation_team_types, part.table.retaliation_team_types);
            if (skipped == nullptr) continue;
            std::vector<std::string> added;
            for (auto& note : part.skipped) {
                if (said.contains(note.message)) continue;
                added.push_back(note.message);
                skipped->push_back(std::move(note));
            }
            said.insert(std::make_move_iterator(added.begin()), std::make_move_iterator(added.end()));
        }
    } else if (auto refused = build_range(0, tables.units.size(), table, skipped, load, set_index)) {
        return Result::failure(std::move(*refused));
    }
    std::sort(table.profiles.begin(), table.profiles.end(),
        [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    for (std::size_t index = 1; index < table.profiles.size(); ++index) {
        if (table.profiles[index].type_id == table.profiles[index - 1].type_id) {
            return Result::failure(failure("two unit types share type ID " + std::to_string(table.profiles[index].type_id)));
        }
    }
    if (weapons_only) {
        std::sort(table.footprints.begin(), table.footprints.end(),
            [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
        return Result::success(std::move(table));
    }
    // WHZ-08 / FD-10: solid map props borrow the same placed model geometry without becoming combat targets.
    const FootprintTypeSelection obstacle_selection(tables);
    for (const auto& obstacle : tables.obstacles) {
        if (!obstacle_selection.keeps(obstacle) || !obstacle.footprint.hazard.impassable_asteroid) continue;
        UnitType shape;
        shape.id = obstacle.id;
        shape.scale_factor = obstacle.scale_factor;
        shape.collision = obstacle.collision;
        shape.model_collision_box = obstacle.model_collision_box;
        shape.collision_meshes = obstacle.collision_meshes; // indexed triangle buffers share immutable storage
        const auto scale = shape.scale_factor.value_or(Fixed::from_raw(Fixed::scale));
        const auto footprint_profile = [&] {
            tactical::CombatProfile fallback;
            fallback.type_id = assets::object_type_crc(obstacle.id);
            fallback.living_projectile_collision = false;
            return fallback;
        };
        auto profile = footprint_profile();
        const PointPlacement place{shape, scale};
        const auto bind_geometry = [&]() -> std::optional<core::Diagnostic> {
            if (const auto error = append_combat_collision_geometry(shape, profile, place, shapes)) return error;
            clear_oversized_geometry(profile, obstacle.id, lenient_notes(policy, skipped));
            tactical::CombatTable checked;
            checked.avoidance_obstacles.push_back(std::move(profile));
            if (const auto valid = tactical::validate_combat(checked); !valid) return valid.error();
            profile = std::move(checked.avoidance_obstacles.front());
            return std::nullopt;
        };
        if (const auto error = bind_geometry()) {
            if (policy == ContentErrors::strict) return Result::failure(*error);
            if (skipped != nullptr) skipped->push_back(*error);
            profile = footprint_profile();
        }
        // The ordinary FD-10 mesh query ignores shield surfaces and pose-hidden meshes.
        // A solid prop with no eligible surface must retain its footprint avoidance.
        if (!profile.model_collision_box && std::none_of(profile.meshes.begin(), profile.meshes.end(),
                [](const auto& mesh) { return mesh.pose_visible && !mesh.shield; })) {
            profile = footprint_profile();
            // Geometry-free authored props already emitted the loader note. Warn here only
            // when authored geometry became unusable during combat binding.
            if (skipped != nullptr && (obstacle.model_collision_box || !obstacle.collision_meshes.empty())) {
                auto note = failure("unit type '" + obstacle.id
                    + "' has no usable model collision shape: solid-asteroid avoidance uses its footprint sphere (FD-10)");
                note.severity = core::Severity::warning;
                skipped->push_back(std::move(note));
            }
        }
        table.avoidance_obstacles.push_back(std::move(profile));
    }
    std::sort(table.avoidance_obstacles.begin(), table.avoidance_obstacles.end(),
        [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    std::sort(table.unit_ai_types.begin(), table.unit_ai_types.end());
    std::sort(table.retaliation_team_types.begin(), table.retaliation_team_types.end(),
        [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    table.priority_sets.resize(set_index.size());
    table.priority_set_ids.resize(set_index.size());
    // Each used set, resolved against every type of the table (R-09 set side, attack_priority).
    for (const auto& [source, target] : set_index) {
        auto& set = table.priority_sets[target];
        table.priority_set_ids[target] = tables.priority_sets[source].id;
        set.unlisted = unlisted_priority;
        for (const auto& unit : tables.units) {
            if (!type_selection.keeps(unit)) continue;
            set.rows.push_back({assets::object_type_crc(unit.id), attack_priority(tables.priority_sets[source], unit)});
        }
        std::sort(set.rows.begin(), set.rows.end(),
            [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
        // WCC-18: each hardpoint type's rank (Hard_Point_Priorities, Hard_Point_Exclusions).
        for (auto type = static_cast<std::uint8_t>(HardpointType::unknown);
             type <= static_cast<std::uint8_t>(HardpointType::weapon_special); ++type) {
            set.hardpoint_ranks.push_back(hard_point_priority(tables.priority_sets[source], static_cast<HardpointType>(type)));
        }
    }
    std::sort(table.footprints.begin(), table.footprints.end(),
        [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    auto valid = tactical::validate_combat(table);
    if (!valid && policy == ContentErrors::skip_object) {
        // The whole-table check names no type, so a lenient load tries each profile alone and drops the
        // ones the check refuses (#4589); what remains is checked again as a table.
        std::vector<tactical::CombatProfile> candidates = std::move(table.profiles);
        table.profiles.clear();
        std::vector<tactical::CombatProfile> kept;
        for (auto& candidate : candidates) {
            table.profiles.assign(1, candidate);
            auto alone = tactical::validate_combat(table);
            if (alone) {
                kept.push_back(std::move(candidate));
                continue;
            }
            std::string name = "type " + std::to_string(candidate.type_id);
            for (const auto& unit : tables.units) {
                if (type_selection.keeps(unit) && assets::object_type_crc(unit.id) == candidate.type_id) name = "'" + unit.id + "'";
            }
            // SKP-16: neutralise the part the refusal names before giving the type up.
            if (neutralise_combat_profile(table, name, skipped, tables.domain)) {
                kept.push_back(std::move(table.profiles.front()));
                continue;
            }
            if (skipped != nullptr) {
                skipped->push_back(failure("skipped unit type " + name + ": " + alone.error().message));
            }
        }
        table.profiles = std::move(kept);
        valid = tactical::validate_combat(table);
    }
    if (!valid) return Result::failure(failure(valid.error().message));
    return Result::success(std::move(table));
}

core::Result<std::optional<tactical::ShotProfile>> land_strike_shot(const UnitTables& tables, const Projectile& projectile) {
    UnitTables carrier;
    carrier.domain = tables.domain;
    carrier.projectiles.push_back(projectile);
    const CategoryBits category_bits{tables};
    const auto types = damage_type_index(tables);
    const ShotProfileBuilder shot_profile{carrier, types, category_bits};
    Weapon payload;
    payload.projectile_index = 0;
    return shot_profile(payload, false);
}

} // namespace eawr::units
