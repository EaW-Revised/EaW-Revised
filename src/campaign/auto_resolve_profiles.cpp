#include "eawr/campaign/auto_resolve_profile_content.hpp"

#include "eawr/campaign/auto_resolve_strength.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/object_type_crc.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/units/content_selection.hpp"

#include "eawr/sim/tactical/combat_modifiers.hpp"

#include <algorithm>
#include <atomic>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>

namespace eawr::campaign {
// What a land building spawns, by tech level. A level without rows takes the nearest lower one that has some (WAR-77).
struct AutoResolveGarrison {
    std::array<std::vector<units::GalacticSpawn>, 6> starting, reserves;
    sim::math::Fixed delay_seconds{};
};
namespace {
// What a profile reads from a galactic row. Most names have no tactical body, so their entry stays this small.
struct SourceType {
    std::string name;
    std::vector<std::string> category_mask;
    bool hero{}, counters_superweapon{}, transport{};
    sim::math::Fixed build_cost{}, combat_power{};
};
// Lower-case unit name to its first position. UnitTables::find scans the whole table for a name it does not hold, and
// thousands of galactic names have no unit.
using UnitPositions = std::map<std::string, std::uint32_t>;
UnitPositions unit_positions(const units::UnitTables& tables) {
    UnitPositions out;
    for (std::size_t i = 0; i < tables.units.size(); ++i)
        out.emplace(core::to_lower(tables.units[i].id), static_cast<std::uint32_t>(i));
    return out;
}
const units::UnitType* unit_named(const units::UnitTables& tables, const UnitPositions& positions, const std::string_view name) {
    const auto found = positions.find(core::to_lower(name));
    return found == positions.end() ? nullptr : &tables.units[found->second];
}
} // namespace
struct AutoResolveProfileSource {
    units::UnitTables tables;
    std::map<std::string, units::Hangar> hangars;
    std::vector<core::LoadNote> repairs;
    std::vector<SourceType> types; // those that take part
    std::set<std::string> immune;           // lower case
    std::map<std::string, sim::math::Fixed> select_boxes; // by lower-case unit id
    AutoResolveProfileTuning tuning; // of a land source: its select box share, minimum and default
    bool land{};
    AutoResolveLandTuning land_tuning;
    std::map<std::string, AutoResolveGarrison> garrisons; // by lower-case building name
    std::set<std::string> broken_mounts; // lower-case land bodies with a weapon the loader had to drop
};
namespace {
namespace tt = sim::tactical;
using sim::math::Fixed;

constexpr auto unlisted = std::numeric_limits<std::uint32_t>::max(); // a damage type or craft count without a bound
constexpr auto largest = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
// DG-24, WLEN-19: a space shot scatters twice as far as its inaccuracy says and a land shot, weather apart, exactly as far (a
// fought battle's rules, not auto-resolve numbers).
constexpr std::int64_t space_scatter_factor = 2, land_scatter_factor = 1;

Fixed whole(const std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); }
// Saturating: authored values have no upper bound a mod must keep.
Fixed plus(const Fixed a, const Fixed b) { Fixed out; return sim::math::try_add(a, b, out) ? out : largest; }
Fixed times(const Fixed a, const Fixed b) { Fixed out; return sim::math::try_multiply(a, b, out) ? out : largest; }
Fixed over(const Fixed a, const Fixed b) { Fixed out; return sim::math::try_divide(a, b, out) ? out : largest; }
Fixed positive(const Fixed value) { return std::max(value, Fixed{}); }

bool has_behaviour(const units::GalacticType& type, const std::string_view name) {
    for (const auto* list : {&type.behavior, &type.space_behavior, &type.land_behavior})
        for (const auto& value : *list) if (core::iequals(value, name)) return true;
    return false;
}

std::uint32_t category_index(const std::vector<units::EnumValue>& categories, const std::string_view name) {
    for (std::size_t i = 0; i < categories.size(); ++i)
        if (core::iequals(categories[i].name, name)) return static_cast<std::uint32_t>(i);
    return static_cast<std::uint32_t>(categories.size());
}
// The class a type is targeted and counted as: the first name of its CategoryMask that the enum holds.
std::uint32_t primary_category(const std::vector<units::EnumValue>& categories, const std::vector<std::string>& mask) {
    for (const auto& name : mask) {
        const auto index = category_index(categories, name);
        if (index < categories.size()) return index;
    }
    return static_cast<std::uint32_t>(categories.size());
}

// One name to profile, resolved before the partitioned phase.
struct Entry {
    std::string name;
    const SourceType* galactic{};
    const units::UnitType* unit{};
    std::vector<const units::UnitType*> bodies; // the unit itself, or a squadron's or company's members, one each
    const units::LandCompany* company{};
    bool land{};
    std::uint32_t landing{}; // how many of a company's members leave the transport for the battle
    std::vector<std::string> missing; // those of them without a body or without health: they count for nothing
};

const std::vector<std::string>& entry_mask(const Entry& entry) {
    // On land shots, restrictions and scatter meet the bodies, whose class can differ from the company object's.
    if (entry.land && !entry.bodies.empty() && !entry.bodies.front()->category_mask.empty()) return entry.bodies.front()->category_mask;
    if (entry.galactic && !entry.galactic->category_mask.empty()) return entry.galactic->category_mask;
    if (entry.unit) return entry.unit->category_mask;
    static const std::vector<std::string> none; // a spawned company the galactic table does not hold, without usable members
    return entry.galactic ? entry.galactic->category_mask : none;
}

std::uint32_t entry_category(const std::vector<units::EnumValue>& categories, const Entry& entry) {
    const auto c = primary_category(categories, entry_mask(entry));
    return c == categories.size() && !entry.bodies.empty()
        ? primary_category(categories, entry.bodies.front()->category_mask) : c;
}

struct Tables {
    const units::UnitTables& loaded;
    const tt::CombatTable& combat;
    const tt::DurabilityTable& durability;
    const std::map<std::string, units::Hangar>& hangars;
    std::map<tt::TypeId, std::string> names;  // type CRC -> first unit id
    std::set<std::pair<std::uint32_t, std::uint64_t>> targets;
    std::set<std::uint32_t> classes;          // the categories some listed type is targeted as
    std::map<const units::UnitType*, std::vector<AutoResolveBonus>> bonuses;
    std::vector<Fixed> half_widths;           // by category
    const AutoResolveProfileSource& source;
};

const tt::CombatProfile* combat_of(const tt::CombatTable& table, const tt::TypeId id) {
    const auto found = std::lower_bound(table.profiles.begin(), table.profiles.end(), id,
        [](const tt::CombatProfile& row, const tt::TypeId value) { return row.type_id < value; });
    return found != table.profiles.end() && found->type_id == id ? &*found : nullptr;
}

// DG-24: the share of shots at the weapon's full range that meet a target of each class. The draw is uniform on both
// planar axes within twice the inaccuracy, so the share is the target's part of that square. A homing shot steers.
// On land the draw stays within the inaccuracy itself, and a shot that harms through its blast alone may land beside its target.
std::vector<Fixed> hit_shares(const Tables& tables, const tt::CombatProfile& profile, const tt::ShotProfile& shot) {
    std::vector<Fixed> shares;
    if (shot.homing) return shares;
    const bool land = tables.source.land;
    const auto beside = land && shot.damage.raw() == 0 && shot.blast.enabled()
        ? times(shot.blast.radius, tables.source.land_tuning.blast_share) : Fixed{};
    bool any = false;
    for (std::size_t c = 0; c < tables.loaded.categories.size(); ++c) {
        Fixed scatter = profile.fire_inaccuracy_fixed_radius;
        if (scatter.raw() <= 0) {
            const auto row = std::find_if(shot.inaccuracy.begin(), shot.inaccuracy.end(),
                [&](const tt::InaccuracyRow& entry) { return (entry.category_bits & tables.loaded.categories[c].value) != 0U; });
            scatter = row == shot.inaccuracy.end() ? Fixed{} : row->distance;
        }
        scatter = times(scatter, whole(land ? land_scatter_factor : space_scatter_factor));
        const auto reach = plus(tables.half_widths[c], beside);
        Fixed share = auto_resolve_one;
        if (scatter > reach) {
            const auto side = over(reach, scatter);
            share = times(side, side);
            any = true;
        }
        shares.push_back(share);
    }
    if (!any) shares.clear();
    return shares;
}

void add_weapon(AutoResolveProfile& out, AutoResolveWeapon weapon) {
    for (auto& row : out.weapons)
        if (row.damage_type == weapon.damage_type && row.range == weapon.range && row.targets == weapon.targets
            && row.shield_only == weapon.shield_only && row.ignores_shields == weapon.ignores_shields
            && row.exclusions == weapon.exclusions && row.diminishing == weapon.diminishing
            && row.ready_frames == weapon.ready_frames && row.travel_frames == weapon.travel_frames
            && row.hit_share == weapon.hit_share) {
            row.shots = plus(row.shots, weapon.shots);
            row.first_damage = plus(row.first_damage, weapon.first_damage);
            row.dps = plus(row.dps, weapon.dps);
            return;
        }
    out.weapons.push_back(std::move(weapon));
}

// Average the inclusive hundredths draw after truncating each outcome. The fractional part repeats
// each second, so even the widest interval needs only 100 residues. Jitter precedes the service floor.
Fixed recharge_mean(const tt::WeaponProfile& w) {
    const std::int64_t lo = w.min_recharge_hundredths, hi = w.max_recharge_hundredths;
    const auto jitter = w.hardpoint == tt::object_weapon ? tt::object_recharge_jitter_frames : 0U;
    std::int64_t sum = 0, zeros = 0;
    for (std::int64_t i = lo; i <= hi && i < lo + 100; ++i) {
        const auto count = (hi - i) / 100 + 1;
        const auto base = w.hardpoint == tt::object_weapon
            ? ((i * Fixed::scale + 50) / 100) * tt::logical_frames_per_second / Fixed::scale
            : i * tt::logical_frames_per_second / 100;
        sum += count * base + count * (count - 1) / 2 * tt::logical_frames_per_second;
        zeros += base == 0;
    }
    const auto count = hi - lo + 1;
    return plus(plus(whole(sum / count), over(whole(sum % count), whole(count))),
        plus(over(whole(jitter), whole(2)), over(whole(zeros), whole(count * (jitter + 1)))));
}

// Where a body's targets are: anywhere from one broadside through forward to the other (a ship), held ahead (a craft's attack
// run, and a land unit, which turns to its target), or on any side (a land building).
enum class Facing : std::uint8_t { broadside, ahead, around };

// A-06: integrate heading coverage from one broadside through forward to the other.
// W-07/09: hardpoints author a full width, turrets an extent. Facing-only shots skip the cone.
Fixed bearing(const tt::WeaponProfile& w, const Facing facing) {
    if (w.manual_turret_required && !w.manual_turret) return {};
    const bool object = w.hardpoint == tt::object_weapon;
    if (w.fires_forward || (object && !w.cone_height.raw())) return auto_resolve_one;
    const auto width = w.manual_turret ? w.manual_turret->yaw_extent : w.cone_width;
    if (width.raw() <= 0) return object ? auto_resolve_one : Fixed{};
    const auto extent = over(width, whole(object || w.manual_turret ? 360 : 720));
    if (extent.raw() >= Fixed::scale / 2) return auto_resolve_one;
    if (facing == Facing::around) return times(extent, whole(2)); // the arc's part of the full circle, wherever it points
    Fixed yaw;
    if (!object && (w.fire_axes || w.manual_turret)) {
        // WSW-18: the admitted centre is local -Y. A missing ordinary bone uses body forward.
        const auto& axis = w.manual_turret ? w.manual_turret->coordinate_axes[1] : (*w.fire_axes)[0];
        if (const auto angle = sim::math::atan2_turn(axis.y, axis.x)) {
            auto centre = angle.value().raw() + (w.manual_turret ? Fixed::scale / 2 : 0);
            if (centre > Fixed::scale / 2) centre -= Fixed::scale;
            yaw = Fixed::from_raw(centre);
        }
    }
    // A directed craft attack run holds the target ahead for forward mounts.
    if (facing == Facing::ahead && yaw.raw() >= -extent.raw() && yaw <= extent) return auto_resolve_one;
    const auto side = Fixed::scale / 4;
    std::int64_t covered = 0;
    for (const auto wrap : {-1, 0, 1}) {
        const auto centre = yaw.raw() + wrap * Fixed::scale;
        covered += std::max<std::int64_t>(0, std::min(side, centre + extent.raw()) - std::max(-side, centre - extent.raw()));
    }
    return Fixed::from_raw(covered * 2);
}

// The weapons a battle fires without an order, at their average rate (WWP pulses and recharge; UnitCombat::spend_pulse).
void add_weapons(const Tables& tables, const tt::CombatProfile& profile, AutoResolveProfile& out, const Facing facing) {
    for (const auto& source : profile.weapons) {
        if (!source.shot || source.requires_manual_target || !source.fire_in_normal_mode) continue;
        const auto& shot = *source.shot;
        if (!shot.shield_damage && !shot.hitpoint_damage) continue;
        const auto damage = shot.damage.raw() == 0 && shot.blast.enabled() ? shot.blast.damage : shot.damage; // WAD-03
        if (damage.raw() <= 0) continue;
        const auto pulses = std::max<std::uint32_t>(source.pulse_count, 1);
        const auto gap = whole(std::max<std::uint32_t>(1, source.pulse_delay_frames));
        // Divide the gap sum before forming Q24: (n - 1) * gap can exceed the whole part.
        // Divide the difference once so equal one-frame intervals stay exactly one.
        const auto frames = plus(gap, over(Fixed::from_raw(recharge_mean(source).raw() - gap.raw()), whole(pulses)));
        AutoResolveWeapon weapon;
        weapon.damage_type = shot.damage_type;
        weapon.range = positive(shot.max_travel);
        const auto share = bearing(source, facing);
        const auto rate = over(whole(tt::logical_frames_per_second), frames);
        weapon.shots = times(share, rate);
        out.mounts.push_back({rate, weapon.shots});
        if (!share.raw()) continue;
        weapon.dps = times(damage, weapon.shots);
        weapon.first_damage = times(damage, share);
        const auto max_frames = static_cast<std::int64_t>(source.max_recharge_hundredths) * tt::logical_frames_per_second / 100;
        weapon.ready_frames = whole(source.spawn_limit_frames.value_or(static_cast<std::uint32_t>(max_frames)));
        if (shot.speed.raw() > 0) weapon.travel_frames = over(weapon.range, shot.speed);
        const auto* shooter = tables.durability.find(profile.type_id);
        weapon.diminishing = (!shooter || shooter->allow_diminishing_firepower) && shot.internal_damage_misc;
        weapon.exclusions = source.category_restrictions;
        if (!(source.opportunity_when_idle || source.opportunity_when_targeting || source.ai_opportunity_forced))
            weapon.exclusions |= profile.attack_category_restrictions;
        weapon.shield_only = !shot.hitpoint_damage;
        weapon.ignores_shields = !shot.shield_damage;
        // Positive class list for the report. The mask also vetoes secondary categories.
        if (weapon.exclusions != 0) {
            bool blocks = false;
            for (std::size_t c = 0; c < tables.loaded.categories.size(); ++c) {
                if (!tables.classes.contains(static_cast<std::uint32_t>(c))) continue;
                if ((tables.loaded.categories[c].value & weapon.exclusions) == 0)
                    weapon.targets.push_back(static_cast<std::uint32_t>(c));
                else blocks = true;
            }
            if (!blocks) weapon.targets.clear();
            else if (weapon.targets.empty()) continue; // it may fire at nothing
        }
        weapon.hit_share = hit_shares(tables, profile, shot);
        out.range = std::max(out.range, weapon.range);
        add_weapon(out, std::move(weapon));
    }
}

// HD-02, HD-21: a type that dies with its last destroyable hardpoint is worn down through them; any other through its hull.
Fixed pool_of(const tt::DurabilityProfile& profile) {
    Fixed parts;
    if (profile.destroyed_with_hardpoints)
        for (const auto& part : profile.hardpoints) if (part.destroyable) parts = plus(parts, part.max_health);
    return parts.raw() > 0 ? parts : profile.max_hull;
}

// WHE-13/14/53: resolve the same tactical recipients, including named types and container vetoes.
// `targets` holds each body a filter can name once per entry, in entry order, with its type CRC worked out beforehand.
struct BonusTarget {
    std::uint32_t entry{};
    tt::TypeId type{};
    std::uint64_t category_bits{};
};
std::vector<BonusTarget> bonus_targets(const std::vector<Entry>& entries) {
    std::vector<BonusTarget> out;
    for (std::uint32_t i = 0; i < entries.size(); ++i) {
        const auto first = out.size();
        const auto add = [&](const units::UnitType* target) {
            if (!target || !target->category_bits) return;
            const BonusTarget row{i, core::object_type_crc(target->id), target->category_bits};
            if (std::none_of(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), [&](const BonusTarget& other) {
                    return other.type == row.type && other.category_bits == row.category_bits; })) out.push_back(row);
        };
        add(entries[i].unit);
        for (const auto* body : entries[i].bodies) add(body);
    }
    return out;
}
void resolve_bonuses(const std::vector<BonusTarget>& targets, const units::UnitType& source, const Tables& tables,
    std::vector<AutoResolveBonus>& rows) {
    for (const auto* list : {&source.production.battlefield_bonuses, &source.production.campaign_defence}) {
        for (const auto& authored : *list) {
            if (!authored.defence.raw()) continue;
            AutoResolveBonus b;
            b.player_wide = b.self = true;
            b.enabled = authored.enabled;
            b.stacking_category = authored.category;
            b.percentages[4] = authored.defence;
            for (const auto& lock : tables.loaded.campaign_ability_locks)
                if (core::iequals(lock.type, source.id) && lock.name == authored.name)
                    b.player_overrides.emplace_back(lock.player, lock.enabled);
            rows.push_back(std::move(b));
        }
    }
    for (const auto& authored : source.production.combat_bonuses) {
        if (!authored.enabled) continue;
        AutoResolveBonus b;
        b.percentages = authored.percentages;
        b.stacking_category = authored.stacking_category;
        b.faction = authored.specific_faction.empty() ? 0 : core::object_type_crc(authored.specific_faction);
        b.self = authored.apply_to_self;
        for (const auto& target : targets) {
            if (!b.recipients.empty() && b.recipients.back() == target.entry) continue; // one body is enough
            if (tt::special_type_matches(authored.filter, target.type, target.category_bits)
                && std::find(authored.excluded_containers.begin(), authored.excluded_containers.end(), target.type)
                    == authored.excluded_containers.end()) b.recipients.push_back(target.entry);
        }
        if (!b.recipients.empty()) rows.push_back(std::move(b));
    }
}

// WAR-77: the rows of a tech level, else of the nearest lower one that has some.
const std::vector<units::GalacticSpawn>& spawn_rows(const std::array<std::vector<units::GalacticSpawn>, 6>& tiers, std::size_t tech) {
    while (tech > 0 && tiers[tech].empty()) --tech;
    return tiers[tech];
}

// The companies a land building spawns, in the fields a ship's hangar uses. Every row counts, with the first count its type
// authors (WAR-77); a name that is no loaded type spawns nothing (RGC-26).
void add_garrison(const AutoResolveGarrison& garrison, const std::map<std::string, std::uint32_t>& index, AutoResolveProfile& out) {
    for (std::size_t tech = 0; tech < out.tier_craft.size(); ++tech) {
        const auto& rows = spawn_rows(garrison.starting, tech);
        const auto& reserves = spawn_rows(garrison.reserves, tech);
        for (const auto& row : rows) {
            const auto type = index.find(core::to_lower(row.type));
            if (type == index.end()) continue;
            const auto same = [&](const units::GalacticSpawn& other) { return core::iequals(other.type, row.type); };
            const auto starting = std::max(std::find_if(rows.begin(), rows.end(), same)->count, 0);
            const auto held = std::find_if(reserves.begin(), reserves.end(), same);
            const auto reserve = held == reserves.end() ? 0U : held->count < 0 ? unlisted : static_cast<std::uint32_t>(held->count);
            if (starting == 0 && reserve == 0) continue;
            out.tier_craft[tech].push_back({type->second, static_cast<std::uint32_t>(starting), reserve, garrison.delay_seconds});
        }
    }
    out.craft = out.tier_craft.front();
}

AutoResolveProfile profile_of(const Tables& tables, const Entry& entry,
    const std::map<std::string, std::uint32_t>& index, const std::set<std::string>& immune) {
    const auto& categories = tables.loaded.categories;
    AutoResolveProfile out;
    out.type = entry.name;
    const auto& mask = entry_mask(entry);
    out.category = entry_category(categories, entry);
    for (const auto& name : mask)
        if (const auto at = category_index(categories, name); at < categories.size()) out.role_mask |= categories[at].value;
    out.superweapon = auto_resolve_is_superweapon(entry.land && entry.galactic ? entry.galactic->category_mask : mask, categories);
    out.immune = immune.contains(core::to_lower(entry.name));
    if (const auto* type = entry.galactic) {
        out.hero = type->hero;
        out.transport = type->transport;
        out.counters_superweapon = type->counters_superweapon;
        out.build_cost = type->build_cost;
        out.combat_power = type->combat_power;
    }
    if (const auto* unit = entry.unit) {
        out.hero = out.hero || unit->named_hero || unit->team_named_hero;
        out.station = unit->kind == units::UnitKind::station;
    }
    if (entry.company) {
        out.members = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(entry.bodies.size())); // each brings hull and weapons
        for (const auto& member : entry.company->members) out.hero = out.hero || member.named_hero;
    }
    out.armour_type = out.shield_type = unlisted;
    const auto include_source = [&](const units::UnitType* source) {
        const auto it = tables.bonuses.find(source);
        if (it == tables.bonuses.end()) return;
        for (const auto& b : it->second)
            if (std::find(out.bonuses.begin(), out.bonuses.end(), b) == out.bonuses.end()) out.bonuses.push_back(b);
    };
    // Max_Speed is distance per logical frame, times the domain's speed multiplier (MV-01). The exchange steps in seconds.
    Fixed per_second = whole(tt::logical_frames_per_second);
    for (const auto& constant : tables.loaded.constants.scalars)
        if (constant.value && constant.tag == (entry.land ? "Object_Max_Speed_Multiplier_Land" : "Object_Max_Speed_Multiplier_Space"))
            per_second = times(*constant.value, per_second);
    bool hull = false, first = true, missing_weapon = false;
    for (const auto* body : entry.bodies) {
        const auto id = core::object_type_crc(body->id);
        out.role_mask |= body->category_bits;
        if (const auto* durable = tables.durability.find(id)) {
            hull = true;
            out.hull = plus(out.hull, pool_of(*durable));
            out.shields = plus(out.shields, durable->max_shields);
            out.recharge = plus(out.recharge, durable->shield_refresh);
            const auto speed = times(positive(durable->max_speed.value_or(Fixed{})), per_second);
            if (first) {
                out.armour_type = durable->armor_type;
                out.shield_type = durable->shield_armor_type;
                out.speed = speed;
                first = false;
            } else {
                out.speed = std::min(out.speed, speed);
            }
        }
        const auto* armed = combat_of(tables.combat, id);
        const auto facing = entry.land
            ? (body->movement.max_speed.value_or(Fixed{}).raw() > 0 ? Facing::ahead : Facing::around)
            : body->kind == units::UnitKind::craft ? Facing::ahead : Facing::broadside;
        if (armed) add_weapons(tables, *armed, out, facing);
        // Only a missing automatic definition warrants an estimate. A measured
        // manual weapon, a blocked arc or an intentionally empty body does not.
        const auto missing = [&](const units::Weapon& weapon, std::uint32_t slot) {
            return weapon.fire_in_normal_mode && !weapon.projectile.empty() && (!armed
                || std::none_of(armed->weapons.begin(), armed->weapons.end(), [&](const auto& w) {
                    return w.hardpoint == slot && w.shot.has_value();
                }));
        };
        if (body->weapon && missing(*body->weapon, tt::object_weapon)) missing_weapon = true;
        for (std::uint32_t slot = 0; slot < body->hardpoints.size(); ++slot) {
            const auto& part = body->hardpoints[slot];
            if (part.weapon && !part.requires_manual_target && missing(*part.weapon, slot)) missing_weapon = true;
        }
        if (entry.land && tables.source.broken_mounts.contains(core::to_lower(body->id))) missing_weapon = true;
        include_source(body);
    }
    if (entry.land) {
        // LC-06: a formation moves at its container's speed. A generic team only hands its route on, so the slowest member counts.
        if (entry.company && !entry.company->members.empty() && entry.company->members.front().create_team
            && entry.company->team_max_speed && !entry.company->team_locomotor.empty()
            && !core::iequals(entry.company->team_locomotor, "TEAM_LOCOMOTOR"))
            out.speed = times(positive(*entry.company->team_max_speed), per_second);
        const auto garrison = tables.source.garrisons.find(core::to_lower(entry.name));
        if (garrison != tables.source.garrisons.end()) add_garrison(garrison->second, index, out);
    } else if (entry.unit && entry.unit->kind == units::UnitKind::squadron) include_source(entry.unit);
    else if (entry.unit) {
        // The carrier keeps its own guns above; its craft are profiles of their own.
        const auto& hangar = tables.hangars.at(entry.unit->id);
        const auto release = over(whole(hangar.delay_frames), whole(tt::logical_frames_per_second));
        for (std::size_t tech = 0; tech < hangar.tiers.size(); ++tech) {
            for (const auto& row : hangar.tiers[tech]) {
                const auto name = tables.names.find(row.squadron);
                if (name == tables.names.end()) continue;
                const auto type = index.find(core::to_lower(name->second));
                if (type == index.end()) continue;
                // FL-02: negative is unlimited. An unlimited reserve is the largest count; an unlimited number alive at
                // once has no finite stand-in a solver could field, so it counts as one that is always replaced.
                const auto starting = row.starting < 0 ? 1U : static_cast<std::uint32_t>(row.starting);
                const auto reserve = row.reserve < 0 || row.starting < 0 ? unlisted : static_cast<std::uint32_t>(row.reserve);
                out.tier_craft[tech].push_back({type->second, starting, reserve, release});
            }
        }
        out.craft = out.tier_craft.front();
    }
    // DG-05: this battery's eligible hit stream against one target. The first shot has
    // no predecessor. Keep its damage and startup separate from this sustained rate.
    if (!out.weapons.empty() && tables.durability.damage && !tables.durability.damage->diminishing.empty()) {
        const auto& rules = *tables.durability.damage;
        if (auto first_hit = tt::diminishing_factor(rules, std::numeric_limits<std::uint64_t>::max()))
            out.first_factor = first_hit.value();
        for (const auto& w : out.weapons) if (w.diminishing) out.repeat_mask |= w.exclusions;
        // Every value below depends on the category and the roles in repeat_mask alone, and `targets` is ordered by category,
        // so the many targets that differ only in other roles are worked out once.
        std::vector<std::uint64_t> seen;
        std::optional<std::uint32_t> seen_category;
        for (const auto& [c, roles] : tables.targets) {
            if (seen_category != c) { seen.clear(); seen_category = c; }
            if (std::find(seen.begin(), seen.end(), roles & out.repeat_mask) != seen.end()) continue;
            seen.push_back(roles & out.repeat_mask);
            const auto primary = c < categories.size() ? categories[c].value : 0;
            const auto mixed = ((roles ^ primary) & out.repeat_mask) != 0;
            const auto key = std::pair{c, roles & out.repeat_mask};
            if (mixed && out.mixed_repeat.contains(key)) continue;
            if (!mixed && c < categories.size() && std::any_of(out.weapons.begin(), out.weapons.end(),
                [&](const auto& w) { return w.diminishing && c < w.repeat_factor.size() && w.repeat_factor[c] != auto_resolve_one; }))
                continue;
            Fixed rate;
            for (const auto& w : out.weapons) {
                if (!w.diminishing || !auto_resolve_matches(w, c, roles)) continue;
                rate = plus(rate, times(w.shots, c < w.hit_share.size() ? w.hit_share[c] : auto_resolve_one));
            }
            if (!rate.raw()) continue;
            const auto interval = over(whole(tt::logical_frames_per_second), rate);
            const auto factor = tt::diminishing_factor(*tables.durability.damage,
                static_cast<std::uint64_t>(interval.raw() / Fixed::scale));
            if (!factor) continue;
            if (mixed) { out.mixed_repeat.emplace(key, factor.value()); continue; }
            if (c >= categories.size()) continue;
            for (auto& w : out.weapons) if (w.diminishing) {
                w.repeat_factor.resize(tables.loaded.categories.size(), auto_resolve_one);
                w.repeat_factor[c] = factor.value();
            }
        }
    }
    const auto reason = entry.company && !entry.landing ? "no member that leaves the transport"
        : (entry.land ? entry.bodies.empty() : !entry.unit) ? "no tactical data"
        : missing_weapon ? "missing weapon data"
        : !hull || out.hull.raw() <= 0 ? "no hull data" : nullptr;
    if (reason) {
        out.fallback = true;
        out.fallback_reason = reason;
    }
    return out;
}

// AI_Combat_Power scaled to what the measured types of the same class reach per point of it.
void apply_fallbacks(std::vector<AutoResolveProfile>& types) {
    struct Class {
        Fixed power, toughness, attack, range;
        std::int64_t count{};
    };
    std::map<std::uint32_t, Class> classes;
    Class all;
    for (const auto& type : types) {
        if (type.fallback || type.combat_power.raw() <= 0) continue;
        Fixed attack;
        for (const auto& weapon : type.weapons) attack = plus(attack, weapon.dps);
        if (attack.raw() <= 0) continue;
        for (auto* row : {&classes[type.category], &all}) {
            row->power = plus(row->power, type.combat_power);
            row->toughness = plus(row->toughness, plus(type.hull, type.shields));
            row->attack = plus(row->attack, attack);
            row->range = plus(row->range, type.range);
            ++row->count;
        }
    }
    for (auto& type : types) {
        if (!type.fallback) continue;
        const auto found = classes.find(type.category);
        const auto& measured = found != classes.end() ? found->second : all;
        const auto scaled = [&](const Fixed total) {
            return measured.count ? times(type.combat_power, over(total, measured.power)) : type.combat_power; };
        if (type.hull.raw() <= 0) type.hull = scaled(measured.toughness);
        if (type.fallback_reason == "no hull data" || !type.weapons.empty() || type.transport) continue;
        type.range = measured.count ? over(measured.range, whole(measured.count)) : Fixed{};
        if (const auto attack = scaled(measured.attack); attack.raw() > 0) {
            AutoResolveWeapon weapon;
            weapon.damage_type = unlisted;
            weapon.range = type.range;
            weapon.dps = attack;
            type.weapons.push_back(std::move(weapon));
        }
    }
}

// The damage and armour indices of one load depend on every type it holds, so they are renumbered by name over the
// types the profiles use: a shared unit-table load and an own one give the same profiles.
void bind_armour(AutoResolveProfiles& out, const units::DamageTypeIndex& names, const tt::DurabilityTable& durability) {
    if (!durability.damage) return;
    const auto& rules = *durability.damage;
    const auto used = [](const std::set<std::uint32_t>& indices, const std::vector<std::string>& all) {
        std::map<std::string, std::uint32_t> ordered;
        for (const auto index : indices) if (index < all.size()) ordered.emplace(all[index], index);
        return ordered;
    };
    std::set<std::uint32_t> damage_used, armour_used;
    for (const auto& type : out.types) {
        armour_used.insert(type.armour_type);
        armour_used.insert(type.shield_type);
        for (const auto& weapon : type.weapons) damage_used.insert(weapon.damage_type);
    }
    std::map<std::uint32_t, std::uint32_t> damage_at, armour_at;
    std::vector<std::uint32_t> damage_from, armour_from;
    for (const auto& [name, index] : used(damage_used, names.damage_types)) {
        if (index >= rules.damage_types) continue;
        damage_at.emplace(index, static_cast<std::uint32_t>(out.damage_types.size()));
        damage_from.push_back(index);
        out.damage_types.push_back(name);
    }
    for (const auto& [name, index] : used(armour_used, names.armor_types)) {
        if (index >= rules.armor_types) continue;
        armour_at.emplace(index, static_cast<std::uint32_t>(out.armour_types.size()));
        armour_from.push_back(index);
        out.armour_types.push_back(name);
    }
    const auto renumber = [](std::uint32_t& value, const std::map<std::uint32_t, std::uint32_t>& map) {
        const auto found = map.find(value);
        value = found == map.end() ? unlisted : found->second;
    };
    for (auto& type : out.types) {
        renumber(type.armour_type, armour_at);
        renumber(type.shield_type, armour_at);
        for (auto& weapon : type.weapons) renumber(weapon.damage_type, damage_at);
    }
    for (const auto d : damage_from) {
        auto& row = out.armour.emplace_back();
        for (const auto a : armour_from)
            row.push_back(rules.armor_mods[static_cast<std::size_t>(d) * rules.armor_types + a]);
    }
    out.shields = out.armour; // DG-06: one table; a shield is met through its own armour type
    out.recharge_seconds = over(whole(rules.shield_recharge_frames), whole(tt::logical_frames_per_second));
}

core::LoadNote profile_note(std::string message) {
    core::LoadNote note;
    note.code = "EAWR-LOAD-1260";
    note.classification = core::LoadCategory::unknown_degrade;
    note.object = "auto-resolve profiles";
    note.tag = "AI_Combat_Power";
    note.action = core::LoadAction::runtime_degraded;
    note.effective_value = "AI_Combat_Power stand-in";
    note.message = std::move(message);
    return note;
}

// The galactic fields profile_of reads.
SourceType retained_fields(const units::GalacticType& type) {
    return {type.name, type.category_mask, type.named_hero.value_or(false), type.superweapon_killer.value_or(false),
        has_behaviour(type, "TRANSPORT"), positive(type.build_cost_credits.value_or(Fixed{})),
        positive(type.ai_combat_power.value_or(Fixed{}))};
}

// HD-06: use the same zero default as the XML loader, including for partial tables.
void repair_part_health(units::UnitType& unit, std::vector<core::LoadNote>& repairs) {
    for (auto& part : unit.hardpoints) if (part.destroyable && !part.health) {
        part.health = Fixed{};
        auto note = profile_note(unit.id + ": missing destroyable hardpoint health on " + part.id);
        note.object = unit.id;
        note.tag = "Health";
        note.effective_value = "0";
        repairs.push_back(std::move(note));
    }
}

bool is_company(const std::string_view object_class) { return core::to_lower(object_class).ends_with("company"); }

// The land battle's own rule: only a building with the spawning behaviour uses its lists.
bool spawns_garrison(const units::GalacticType& type) {
    for (const auto* list : {&type.behavior, &type.land_behavior})
        for (const auto& value : *list) if (core::iequals(value, "SPAWN_SQUADRON")) return true;
    return false;
}

// Every occurrence of a spawn list, its first type and count pair each (AU-82).
std::vector<units::GalacticSpawn> spawn_list(const data::Catalog& catalog, const data::EffectiveObject& object, const std::string& tag) {
    std::vector<const data::Definition*> layers;
    for (const auto& name : object.chain)
        if (const auto* layer = catalog.find(name, data::Category::game_object)) layers.push_back(layer);
    std::vector<units::GalacticSpawn> out;
    for (const auto* node : data::retail::list(layers, tag, data::retail::ListRule::append)) {
        data::tag_trace::used(*node);
        constexpr std::string_view separators = ", \t\r\n";
        const auto text = core::trim_view(node->raw_text);
        const auto end = text.find_first_of(separators);
        const auto number = end == std::string_view::npos ? end : text.find_first_not_of(separators, end);
        if (number == std::string_view::npos) continue;
        if (const auto count = data::retail::integer_value(text.substr(number, text.find_first_of(separators, number) - number)))
            out.push_back({std::string(text.substr(0, end)), static_cast<std::int32_t>(count->value)});
    }
    return out;
}
} // namespace

std::shared_ptr<AutoResolveProfileSource> prepare_auto_resolve_profiles(const units::UnitTables& full,
    const units::GalacticTypeTable& types, const std::set<std::string>& immune, const AutoResolveProfileTuning& tuning,
    const sim::PartitionExecutor* const executor) {
    std::optional<core::gc_load::Scope> step(std::in_place, "prep.resolver_inputs.profiles.select");
    auto out = std::make_shared<AutoResolveProfileSource>();
    out->tuning = tuning;
    for (const auto& name : immune) out->immune.insert(core::to_lower(name));
    const units::ContentTypeSelection selection(full);
    const auto positions = unit_positions(full);
    std::vector<bool> taken(full.units.size());
    std::vector<std::size_t> pending;
    const auto take = [&](const units::UnitType* unit) {
        if (!unit) return;
        const auto at = static_cast<std::size_t>(unit - full.units.data());
        if (!taken[at]) { taken[at] = true; pending.push_back(at); }
    };
    std::set<std::string> bonus_sources;
    for (const auto& type : types.types) {
        if (!type.company_units.empty()) bonus_sources.insert(core::to_lower(type.company_units.front()));
        if (!type.squadron_units.empty()) bonus_sources.insert(core::to_lower(type.squadron_units.front()));
        if (!type.unique_space_unit.empty()) {
            bonus_sources.insert(core::to_lower(type.unique_space_unit));
            bonus_sources.insert(core::to_lower(type.name));
        }
    }
    out->types.reserve(types.types.size());
    for (const auto& type : types.types) {
        // WAR-15: absent participation defaults to yes. Every name can independently
        // resolve as a base. Retain only the fields read by profile_of.
        out->types.push_back(retained_fields(type));
        const auto* unit = unit_named(full, positions, type.name);
        if (!unit) continue;
        if (type.can_participate_in_space.value_or(true) || bonus_sources.contains(core::to_lower(type.name))
            || has_behaviour(type, "DUMMY_GROUND_BASE") || !unit->production.combat_bonuses.empty()
            || !unit->production.battlefield_bonuses.empty() || !unit->production.campaign_defence.empty()) take(unit);
    }
    // Squadron craft, and what carriers launch at any tech level.
    while (!pending.empty()) {
        const auto& unit = full.units[pending.back()];
        pending.pop_back();
        for (const auto& member : unit.members)
            if (member.craft_index < full.units.size()) take(&full.units[member.craft_index]);
        if (unit.kind == units::UnitKind::squadron) continue;
        const auto& hangar = out->hangars.try_emplace(unit.id, units::hangar_of(selection, unit)).first->second;
        for (const auto& rows : hangar.tiers)
            for (const auto& row : rows) take(selection.find_by_id(row.squadron));
    }
    step.emplace("prep.resolver_inputs.profiles.copy_bodies");
    std::vector<std::uint32_t> moved(full.units.size(), units::no_index);
    std::vector<std::size_t> from;
    for (std::size_t i = 0; i < full.units.size(); ++i) {
        if (!taken[i]) continue;
        moved[i] = static_cast<std::uint32_t>(from.size());
        from.push_back(i);
    }
    auto& tables = out->tables;
    tables.units.resize(from.size());
    const auto copy = [&](const std::size_t part) {
        const auto range = sim::partition_range(part, from.size());
        for (auto i = range.begin; i < range.end; ++i) tables.units[i] = full.units[from[i]];
    };
    // An executor that fails leaves the copy to this thread; copying a row again changes nothing.
    if (!executor || !executor->execute_phase("auto-resolve-bodies", sim::tick_partition_count, copy))
        for (std::size_t part = 0; part < sim::tick_partition_count; ++part) copy(part);
    for (auto& unit : tables.units) {
        for (auto& member : unit.members)
            member.craft_index = member.craft_index < moved.size() ? moved[member.craft_index] : units::no_index;
        repair_part_health(unit, out->repairs);
        unit.destruction_survivors.clear(); // indices into the full table; no profile reads them
    }
    tables.domain = full.domain;
    tables.projectiles = full.projectiles;
    tables.campaign_ability_locks = full.campaign_ability_locks;
    tables.categories = full.categories;
    tables.properties = full.properties;
    tables.constants = full.constants;
    // hardpoint_health_defaults only feeds load notes that this reader does not collect.
    tables.rebuild_unit_name_index();
    return out;
}

std::vector<std::string> auto_resolve_land_types(const data::Catalog& catalog, const units::GalacticTypeTable& types,
    const sim::PartitionExecutor* const executor, const std::atomic<bool>* const cancel) {
    const core::gc_load::Scope scope("prep.resolver_inputs.land_profiles.select");
    std::vector<std::uint8_t> taken(types.types.size()); // bytes: the ranges write side by side
    const auto select = [&](const std::size_t part) {
        const auto range = sim::partition_range(part, types.types.size());
        for (auto i = range.begin; i < range.end; ++i) {
            if (cancel && cancel->load()) return;
            const auto& type = types.types[i];
            // The catalog keeps the merged object, so the load that follows finds it made.
            const auto effective = catalog.resolve_shared(type.name, data::Category::game_object);
            if (!effective) continue;
            const auto& object = *effective.value();
            const auto authors = [&](const std::string_view tag) { return !object.single_text(tag).empty(); };
            // Most land models are scenery. Only what can shoot, be shot, spawn or count as strength is worth loading.
            taken[i] = is_company(object.type_name)
                || (!core::iequals(object.type_name, "UpgradeObject") && !core::iequals(object.type_name, "Projectile")
                    && authors("Land_Model_Name")
                    && (authors("Tactical_Health") || authors("Projectile_Types") || authors("HardPoints") || spawns_garrison(type)
                        || type.ai_combat_power.value_or(Fixed{}).raw() > 0));
        }
    };
    // An executor that fails leaves the ranges to this thread; a tag recording keeps the order of one thread.
    if (!executor || data::tag_trace::enabled()
        || !executor->execute_phase("auto-resolve-land-types", sim::tick_partition_count, select))
        for (std::size_t part = 0; part < sim::tick_partition_count; ++part) select(part);
    std::vector<std::string> out, spawned;
    for (std::size_t i = 0; i < taken.size(); ++i) {
        if (!taken[i]) continue;
        const auto& type = types.types[i];
        out.push_back(type.name);
        if (!spawns_garrison(type)) continue;
        for (const auto& tier : type.starting_spawned_units)
            for (const auto& row : tier)
                if (catalog.find(row.type, data::Category::game_object)) spawned.push_back(row.type);
    }
    // What a build pad raises and what a map's spawner releases stand in a battle too, whether or not the galactic table
    // holds them. The authored rows of the definition itself are enough: no variant chain has to be resolved for this.
    for (const auto& definition : catalog.definitions()) {
        if (definition.category != data::Category::game_object || !definition.active) continue;
        for (const auto& child : definition.root.children) {
            if (!core::iequals(child.name, "Tactical_Buildable_Constructed")
                && !core::iequals(child.name, "Spawned_Indigenous_Units_Type")) continue;
            data::tag_trace::used(child);
            std::string text = child.raw_text;
            std::replace(text.begin(), text.end(), ',', ' ');
            std::istringstream names(text);
            for (std::string name; names >> name;)
                if (catalog.find(name, data::Category::game_object) && !types.find(name)) spawned.push_back(name);
        }
    }
    out.insert(out.end(), spawned.begin(), spawned.end()); // the loader takes a repeated name once
    return out;
}

std::shared_ptr<AutoResolveProfileSource> prepare_auto_resolve_land_profiles(units::UnitTables land,
    const units::GalacticTypeTable& types, const std::vector<std::string>& requested, const std::set<std::string>& immune,
    const AutoResolveLandTuning& tuning) {
    auto out = std::make_shared<AutoResolveProfileSource>();
    out->land = true;
    out->land_tuning = tuning;
    out->tuning = {tuning.select_box_share, tuning.minimum_half_width, tuning.default_half_width};
    for (const auto& name : immune) out->immune.insert(core::to_lower(name));
    out->tables = std::move(land);
    auto& tables = out->tables;
    tables.domain = tt::BattleDomain::land;
    tables.rebuild_unit_name_index();
    // The loader reports a weapon it cannot use and leaves the mount out, or empty.
    std::set<std::string> lost;
    for (const auto& row : tables.unresolved)
        if (row.field == "HardPoints" || row.field == "Fire_Projectile_Type") lost.insert(core::to_lower(row.owner));
    for (auto& unit : tables.units) {
        repair_part_health(unit, out->repairs);
        if (lost.contains(core::to_lower(unit.id))) out->broken_mounts.insert(core::to_lower(unit.id));
        for (auto& part : unit.hardpoints) {
            if (!part.weapon) {
                if (lost.contains(core::to_lower(part.id))) out->broken_mounts.insert(core::to_lower(unit.id));
                continue;
            }
            // Without a model a mounted turret has no frame. Its authored swing stands in as the mount's full arc.
            if (!part.manual_is_turret || part.requires_manual_target || part.manual_turret.axes) continue;
            part.manual_is_turret = false;
            part.weapon->cone_width_degrees = std::min(times(positive(part.manual_yaw_extent.value_or(Fixed{})), whole(2)), whole(360));
        }
    }
    // No profile reads these.
    tables.unresolved.clear();
    tables.notes.clear();
    tables.inputs.clear();
    tables.priority_sets.clear();
    const auto positions = unit_positions(tables);
    std::set<std::string> loaded_for, companies;
    for (const auto& name : requested) loaded_for.insert(core::to_lower(name));
    for (const auto& company : tables.land_companies) companies.insert(core::to_lower(company.id));
    for (const auto& type : types.types) {
        const auto name = core::to_lower(type.name);
        if (!loaded_for.contains(name)) continue;
        const bool garrison = spawns_garrison(type) && std::any_of(type.starting_spawned_units.begin(),
            type.starting_spawned_units.end(), [](const auto& tier) { return !tier.empty(); });
        if (garrison) out->garrisons[name].starting = type.starting_spawned_units;
        // Scenery with a land model stays out: it has neither strength nor a weapon, and no class to be shot as.
        const auto* unit = unit_named(tables, positions, type.name);
        const bool armed = unit && (unit->weapon || std::any_of(unit->hardpoints.begin(), unit->hardpoints.end(),
            [](const units::Hardpoint& part) { return part.weapon.has_value(); }));
        const bool target = unit && unit->hull && primary_category(tables.categories, unit->category_mask) < tables.categories.size();
        if (garrison || armed || target || companies.contains(name) || is_company(type.object_class)
            || type.ai_combat_power.value_or(Fixed{}).raw() > 0) out->types.push_back(retained_fields(type));
        loaded_for.erase(name);
    }
    // Requested without a galactic row: a mod's turret on a build pad or a native unit. Its body is all there is.
    for (const auto& name : requested) {
        if (!loaded_for.erase(core::to_lower(name)) || types.find(name)) continue;
        const auto* unit = unit_named(tables, positions, name);
        if (!unit || !unit->hull || primary_category(tables.categories, unit->category_mask) >= tables.categories.size()) continue;
        auto& row = out->types.emplace_back();
        row.name = unit->id;
        row.category_mask = unit->category_mask;
    }
    return out;
}

namespace {
// The names a load cannot take, found by halving. Runs only after the whole load has failed.
std::vector<std::string> unloadable(const std::span<const std::string> names, const std::function<bool(std::span<const std::string>)>& loads) {
    if (names.empty() || loads(names)) return {};
    if (names.size() == 1) return {names.front()};
    const auto half = names.size() / 2;
    auto out = unloadable(names.first(half), loads);
    const auto rest = unloadable(names.subspan(half), loads);
    out.insert(out.end(), rest.begin(), rest.end());
    return out;
}
core::LoadNote left_out_note(const std::string& name, const std::string& reason) {
    auto note = profile_note(name + " left out of land battles: " + reason);
    note.object = name;
    note.action = core::LoadAction::skipped_object;
    note.effective_value = "no land profile";
    return note;
}
} // namespace

void set_auto_resolve_garrison(AutoResolveProfileSource& source, const std::string_view building, const Fixed delay_seconds,
    std::array<std::vector<units::GalacticSpawn>, 6> reserves) {
    const auto found = source.garrisons.find(core::to_lower(building));
    if (found == source.garrisons.end()) return;
    found->second.delay_seconds = positive(delay_seconds);
    found->second.reserves = std::move(reserves);
}

core::Result<std::shared_ptr<AutoResolveProfileSource>> load_auto_resolve_land_source(const vfs::Vfs& files,
    const data::Catalog& catalog, const units::GalacticTypeTable& types, std::vector<std::string> requested,
    const std::set<std::string>& immune, const AutoResolveLandTuning& tuning, const std::atomic<bool>* const cancel) {
    using Result = core::Result<std::shared_ptr<AutoResolveProfileSource>>;
    units::LoadInput input;
    input.domain = tt::BattleDomain::land;
    input.catalog = &catalog;
    input.filesystem = &files;
    input.types = std::move(requested);
    input.cancel = cancel;
    input.types_may_be_empty = true;
    input.script_named_types = false;
    input.land_mounts_without_bones = true; // no models are loaded, as for the space tables of the resolver
    std::optional<core::gc_load::Scope> step(std::in_place, "prep.resolver_inputs.land_profiles.unit_tables");
    const auto load = [&]() -> core::Result<units::UnitTables> {
        try {
            return units::load_unit_tables(input);
        } catch (const std::exception& error) {
            auto failed = profile_note(error.what());
            core::Diagnostic diagnostic;
            diagnostic.code = failed.code;
            diagnostic.message = std::move(failed.message);
            return core::Result<units::UnitTables>::failure(std::move(diagnostic));
        }
    };
    auto loaded = load();
    std::vector<core::LoadNote> left_out;
    const auto cancelled = [&] { return cancel && cancel->load(); };
    if (!loaded && !cancelled()) {
        // One broken type of a mod must not cost the others their profiles.
        const auto reason = loaded.error().message;
        const auto all = input.types;
        const auto broken = unloadable(all, [&](const std::span<const std::string> names) {
            input.types.assign(names.begin(), names.end());
            return cancelled() || load();
        });
        input.types.clear();
        for (const auto& name : all)
            if (std::find(broken.begin(), broken.end(), name) == broken.end()) input.types.push_back(name);
        for (const auto& name : broken) left_out.push_back(left_out_note(name, reason));
        if (!broken.empty()) loaded = load();
    }
    if (!loaded) return Result::failure(loaded.error());
    step.emplace("prep.resolver_inputs.land_profiles.source");
    auto out = prepare_auto_resolve_land_profiles(std::move(loaded).value(), types, input.types, immune, tuning);
    out->repairs.insert(out->repairs.end(), left_out.begin(), left_out.end());
    read_auto_resolve_sizes(*out, catalog);
    const auto number = [](const data::EffectiveObject& object, const std::string_view tag) {
        const auto value = object.single(tag);
        if (!value) return std::optional<Fixed>{};
        data::tag_trace::used(value->value);
        const auto parsed = data::retail::leading_number(value->value.raw_text);
        return parsed ? std::optional<Fixed>{parsed->value} : std::nullopt;
    };
    for (auto& unit : out->tables.units) {
        // WLEN-19: it replaces the rows of every weapon of the type. The land unit loader does not read it.
        if (const auto effective = catalog.resolve_shared(unit.id, data::Category::game_object))
            unit.fire_inaccuracy_fixed_radius = number(*effective.value(), "Targeting_Fire_Inaccuracy_Fixed_Radius");
    }
    for (const auto& type : out->types) {
        if (!out->garrisons.contains(core::to_lower(type.name))) continue;
        const auto effective = catalog.resolve_shared(type.name, data::Category::game_object);
        if (!effective) continue;
        std::array<std::vector<units::GalacticSpawn>, 6> reserves;
        for (std::size_t tech = 0; tech < reserves.size(); ++tech)
            reserves[tech] = spawn_list(catalog, *effective.value(), "Reserve_Spawned_Units_Tech_" + std::to_string(tech));
        set_auto_resolve_garrison(*out, type.name, number(*effective.value(), "Spawned_Squadron_Delay_Seconds").value_or(Fixed{}),
            std::move(reserves));
    }
    return Result::success(std::move(out));
}

void read_auto_resolve_sizes(AutoResolveProfileSource& source, const data::Catalog& catalog) {
    const core::gc_load::Scope scope(source.land ? "prep.resolver_inputs.land_profiles.sizes" : "prep.resolver_inputs.profiles.sizes");
    for (const auto& unit : source.tables.units) {
        const auto effective = catalog.resolve_shared(unit.id, data::Category::game_object); // the catalog's row, not a copy
        if (!effective) continue;
        const auto* value = effective.value()->value("Select_Box_Scale");
        if (!value) continue;
        data::tag_trace::used(value->value);
        if (const auto number = data::retail::leading_number(value->value.raw_text); number && number->value.raw() > 0)
            set_auto_resolve_select_box(source, unit.id, number->value);
    }
}

void set_auto_resolve_select_box(AutoResolveProfileSource& source, const std::string_view type, const Fixed value) {
    source.select_boxes[core::to_lower(type)] = value;
}

core::Result<AutoResolveProfiles> build_auto_resolve_profiles(const AutoResolveProfileSource& source,
    const sim::PartitionExecutor& executor, std::vector<core::LoadNote>* const notes) {
    const auto& loaded = source.tables;
    // The load trace shows the two sides apart: a load builds both.
    const auto named = [&](const std::string_view space, const std::string_view land) { return source.land ? land : space; };
    if (notes) notes->insert(notes->end(), source.repairs.begin(), source.repairs.end());
    std::vector<core::Diagnostic> skipped;
    tt::CombatTable combat;
    tt::DurabilityTable durability;
    // The tables are pure functions of the unit tables: the combat rows split over the workers, the durability table
    // built beside them.
    std::optional<core::Result<tt::CombatTable>> built_combat;
    std::optional<core::Result<tt::DurabilityTable>> built_durability;
    units::CombatPhase phase{executor, [&] {
        const core::gc_load::Scope scope(named("prep.resolver_inputs.profiles.durability_table", "prep.resolver_inputs.land_profiles.durability_table"));
        built_durability.emplace(units::durability_table(loaded));
    }, {}, {}};
    {
        const core::gc_load::Scope scope(named("prep.resolver_inputs.profiles.combat_table", "prep.resolver_inputs.land_profiles.combat_table"));
        built_combat.emplace(units::combat_table(loaded, units::ContentErrors::skip_object, &skipped, nullptr, true, &phase));
    }
    if (phase.failed) return core::Result<AutoResolveProfiles>::failure(*phase.failed);
    if (source.land && built_durability && !*built_durability) {
        // The table is made or refused as a whole. Leave out the types that spoil it and build again.
        std::vector<std::string> names;
        for (const auto& unit : loaded.units) names.push_back(unit.id);
        units::UnitTables some = loaded;
        const auto keep = [&](const auto& kept) {
            some.units.clear();
            for (const auto& unit : loaded.units) if (kept(unit.id)) some.units.push_back(unit);
            some.rebuild_unit_name_index();
        };
        const auto broken = unloadable(names, [&](const std::span<const std::string> part) {
            keep([&](const std::string& id) { return std::find(part.begin(), part.end(), id) != part.end(); });
            return static_cast<bool>(units::durability_table(some));
        });
        if (!broken.empty() && broken.size() < names.size()) {
            keep([&](const std::string& id) { return std::find(broken.begin(), broken.end(), id) == broken.end(); });
            auto rest = source;
            rest.tables = std::move(some);
            if (notes) notes->resize(notes->size() - source.repairs.size()); // the build below hands them out
            for (const auto& name : broken) rest.repairs.push_back(left_out_note(name, built_durability->error().message));
            return build_auto_resolve_profiles(rest, executor, notes);
        }
    }
    const auto& damage_names = phase.damage_names;
    const auto unusable = [&](const std::string_view table, const core::Diagnostic& error) {
        if (notes) notes->push_back(profile_note("auto-resolve cannot read the " + std::string(table) + " table: " + error.message));
    };
    // On land a type that lost a weapon this way says so in its own note below.
    if (notes && !source.land) for (const auto& diagnostic : skipped) {
        auto note = profile_note(diagnostic.message);
        note.tag = "weapon";
        note.effective_value = "usable rows retained";
        notes->push_back(std::move(note));
    }
    if (*built_combat) combat = std::move(*built_combat).value();
    else unusable("combat", built_combat->error());
    if (*built_durability) durability = std::move(*built_durability).value();
    else unusable("durability", built_durability->error());
    std::optional<core::gc_load::Scope> step(std::in_place, named("prep.resolver_inputs.profiles.entries",
        "prep.resolver_inputs.land_profiles.entries"));
    Tables tables{loaded, combat, durability, source.hangars, {}, {}, {}, {}, {}, source};
    for (const auto& unit : loaded.units) tables.names.emplace(core::object_type_crc(unit.id), unit.id);

    std::vector<Entry> entries;
    std::map<std::string, std::uint32_t> index;
    std::map<std::string, const units::LandCompany*> companies;
    for (const auto& company : loaded.land_companies) companies.emplace(core::to_lower(company.id), &company);
    const auto positions = unit_positions(loaded);
    const auto list = [&](const std::string& name, const SourceType* galactic) {
        if (!index.emplace(core::to_lower(name), static_cast<std::uint32_t>(entries.size())).second) return;
        Entry entry{name, galactic, unit_named(loaded, positions, name), {}, nullptr, source.land, 0, {}};
        if (const auto company = companies.find(core::to_lower(name)); source.land && company != companies.end()) {
            entry.company = company->second;
            // LC-43: a hero that fights in a vehicle is that vehicle.
            for (const auto& member : entry.company->members) {
                if (member.stay_in_transport) continue;
                ++entry.landing;
                const auto* body = unit_named(loaded, positions, member.body_type());
                const auto* health = body ? durability.find(core::object_type_crc(body->id)) : nullptr;
                if (health && pool_of(*health).raw() > 0) entry.bodies.push_back(body);
                else if (std::find(entry.missing.begin(), entry.missing.end(), member.body_type()) == entry.missing.end())
                    entry.missing.push_back(member.body_type());
            }
        } else if (entry.unit && entry.unit->kind == units::UnitKind::squadron) {
            for (const auto& member : entry.unit->members)
                if (member.craft_index < loaded.units.size()) entry.bodies.push_back(&loaded.units[member.craft_index]);
        } else if (entry.unit) {
            entry.bodies.push_back(entry.unit);
        }
        entries.push_back(std::move(entry));
    };
    for (const auto& type : source.types) list(type.name, &type);
    // Carried squadrons (and what those carry) that the galactic table does not hold.
    for (std::size_t i = 0; !source.land && i < entries.size(); ++i) {
        const auto* unit = entries[i].unit;
        if (!unit || unit->kind == units::UnitKind::squadron) continue;
        for (const auto& rows : source.hangars.at(unit->id).tiers) {
            for (const auto& row : rows)
                if (const auto name = tables.names.find(row.squadron); name != tables.names.end()) list(name->second, nullptr);
        }
    }
    // Spawned land types that it does not hold either.
    for (const auto& [building, garrison] : source.garrisons)
        for (const auto& tier : garrison.starting)
            for (const auto& row : tier)
                if (companies.contains(core::to_lower(row.type)) || unit_named(loaded, positions, row.type)) list(row.type, nullptr);
    for (const auto& entry : entries) {
        const auto category = entry_category(loaded.categories, entry);
        if (category < loaded.categories.size()) tables.classes.insert(category);
        std::uint64_t roles{};
        for (const auto& name : entry_mask(entry))
            if (const auto at = category_index(loaded.categories, name); at < loaded.categories.size()) roles |= loaded.categories[at].value;
        for (const auto* body : entry.bodies) roles |= body->category_bits;
        tables.targets.emplace(category, roles);
    }
    // A class's half width: the mean authored size of its types, else of every type that authors one, else the default.
    std::map<std::uint32_t, std::pair<Fixed, std::int64_t>> sizes;
    std::pair<Fixed, std::int64_t> all_sizes;
    for (const auto& entry : entries) {
        for (const auto* body : entry.bodies) {
            auto size = Fixed{};
            auto share = source.tuning.half_width_share;
            if (source.land) {
                // The authored ground footprint: the mean of the two half extents, else the soft radius.
                const auto x = body->footprint.custom_hard_x.value_or(Fixed{}), y = body->footprint.custom_hard_y.value_or(Fixed{});
                size = x.raw() > 0 && y.raw() > 0 ? over(plus(x, y), whole(2)) : positive(body->footprint.custom_soft_radius.value_or(Fixed{}));
                if (size.raw() > 0) share = source.land_tuning.half_width_share;
            }
            if (size.raw() <= 0) {
                const auto found = source.select_boxes.find(core::to_lower(body->id));
                if (found == source.select_boxes.end()) continue;
                size = found->second;
            }
            const auto width = times(times(size, body->scale_factor.value_or(auto_resolve_one)), share);
            if (width < source.tuning.minimum_half_width) continue;
            for (auto* row : {&sizes[primary_category(loaded.categories, body->category_mask)], &all_sizes}) {
                row->first = plus(row->first, width);
                ++row->second;
            }
        }
    }
    for (std::uint32_t c = 0; c < loaded.categories.size(); ++c) {
        const auto found = sizes.find(c);
        const auto& row = found != sizes.end() ? found->second : all_sizes;
        tables.half_widths.push_back(row.second ? over(row.first, whole(row.second)) : source.tuning.default_half_width);
    }

    AutoResolveProfiles out;
    out.land = source.land;
    out.half_widths = tables.half_widths;
    for (const auto& category : loaded.categories) out.categories.push_back(category.name);
    std::vector<const units::UnitType*> sources;
    for (const auto& unit : loaded.units) {
        const auto& prod = unit.production;
        if (!prod.combat_bonuses.empty() || !prod.battlefield_bonuses.empty() || !prod.campaign_defence.empty())
            sources.push_back(&unit);
    }
    step.emplace(named("prep.resolver_inputs.profiles.bonuses", "prep.resolver_inputs.land_profiles.bonuses"));
    const auto targets = bonus_targets(entries);
    std::vector<std::vector<AutoResolveBonus>> bonuses(sources.size());
    const auto resolved = executor.execute_phase("auto-resolve-bonuses", sim::tick_partition_count, [&](std::size_t part) {
        const auto range = sim::partition_range(part, sources.size());
        for (auto i = range.begin; i < range.end; ++i) resolve_bonuses(targets, *sources[i], tables, bonuses[i]);
    });
    if (!resolved) return core::Result<AutoResolveProfiles>::failure(resolved.error());
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto& unit = *sources[i];
        auto& rows = tables.bonuses.emplace(&unit, std::move(bonuses[i])).first->second;
        for (auto& row : rows) for (auto& value : row.percentages) {
            const auto bounded = tt::bounded_command_bonus(value);
            if (bounded == value) continue;
            value = bounded;
            if (notes) {
                auto note = profile_note(unit.id + ": command bonus outside supported bounds");
                note.object = unit.id;
                note.effective_value = units::fixed_decimal(value);
                notes->push_back(std::move(note));
            }
        }
    }
    step.emplace(named("prep.resolver_inputs.profiles.types", "prep.resolver_inputs.land_profiles.types"));
    out.types.resize(entries.size());
    const auto built = executor.execute_phase("auto-resolve-profiles", sim::tick_partition_count, [&](const std::size_t part) {
        const auto range = sim::partition_range(part, entries.size());
        for (std::size_t i = range.begin; i < range.end; ++i) out.types[i] = profile_of(tables, entries[i], index, source.immune);
    });
    if (!built) return core::Result<AutoResolveProfiles>::failure(built.error());
    step.emplace(named("prep.resolver_inputs.profiles.finish", "prep.resolver_inputs.land_profiles.finish"));
    // A type that keeps its own hull and weapons is not estimated, whatever else it lacks.
    std::vector<bool> own_data(out.types.size());
    for (std::size_t i = 0; source.land && i < out.types.size(); ++i)
        own_data[i] = out.types[i].hull.raw() > 0 && !out.types[i].weapons.empty();
    apply_fallbacks(out.types);
    bind_armour(out, damage_names, durability);
    if (notes) {
        for (std::size_t i = 0; i < out.types.size(); ++i) {
            const auto& type = out.types[i];
            if (const auto& missing = entries[i].missing; !missing.empty()) {
                std::string names;
                for (const auto& name : missing) names += (names.empty() ? "" : ", ") + name;
                const bool rest = !entries[i].bodies.empty();
                auto note = profile_note(type.type + ": no usable land data for its member " + names
                    + (rest ? ", the others count" : type.combat_power.raw() > 0 ? ", estimated from AI_Combat_Power"
                        : ", and no AI_Combat_Power to estimate it from"));
                note.object = type.type;
                if (rest) note.effective_value = "the other members";
                else if (type.combat_power.raw() <= 0) note.effective_value = "what the data holds";
                notes->push_back(std::move(note));
                if (!rest) continue; // one note names it
            }
            const bool estimated = type.combat_power.raw() > 0 && !own_data[i];
            if (!type.fallback || (!estimated && !source.land)) continue;
            auto note = profile_note(type.type + ": " + type.fallback_reason + (source.land ? " for land battles" : "")
                + (estimated ? ", estimated from AI_Combat_Power" : own_data[i] ? ", the rest counts"
                    : ", and no AI_Combat_Power to estimate it from"));
            note.object = type.type;
            if (!estimated) note.effective_value = "what the data holds";
            notes->push_back(std::move(note));
        }
    }
    return core::Result<AutoResolveProfiles>::success(std::move(out));
}

AutoResolveAttack auto_resolve_attack(
    const AutoResolveProfiles& profiles, const AutoResolveProfile& attacker, const AutoResolveProfile& target, const std::uint32_t elapsed_frames) {
    const auto cell = [](const std::vector<std::vector<Fixed>>& matrix, const std::uint32_t damage, const std::uint32_t armour) {
        return damage < matrix.size() && armour < matrix[damage].size() ? matrix[damage][armour] : auto_resolve_one; };
    AutoResolveAttack out;
    Fixed weighted_start, weight, eligible, extra;
    for (const auto& weapon : attacker.weapons) {
        if (!auto_resolve_matches(weapon, target.category, target.role_mask)) continue;
        const auto hit = target.category < weapon.hit_share.size() ? weapon.hit_share[target.category] : auto_resolve_one;
        const auto factor = auto_resolve_repeat(attacker, weapon, target);
        const auto dps = times(times(weapon.dps, hit), factor);
        // Mean positive remainder of the inclusive uniform initial countdown after approach/order time.
        const auto left = positive(Fixed::from_raw(weapon.ready_frames.raw() - whole(elapsed_frames).raw()));
        const auto residual = over(times(left, plus(left, auto_resolve_one)),
            times(whole(2), plus(weapon.ready_frames, auto_resolve_one)));
        weighted_start = plus(weighted_start, times(dps, plus(residual, weapon.travel_frames)));
        weight = plus(weight, dps);
        if (weapon.diminishing) {
            eligible = plus(eligible, times(weapon.shots, hit));
            extra = plus(extra, times(times(weapon.dps, hit), Fixed::from_raw(attacker.first_factor.raw() - factor.raw())));
        }
        const auto hull = times(dps, cell(profiles.armour, weapon.damage_type, target.armour_type));
        const auto shields = times(dps, cell(profiles.shields, weapon.damage_type, target.shield_type));
        if (weapon.shield_only) out.shields = plus(out.shields, shields);
        else if (weapon.ignores_shields) out.bypass = plus(out.bypass, hull);
        else {
            out.shields = plus(out.shields, shields);
            out.hull = plus(out.hull, hull);
        }
    }
    if (weight.raw() > 0) {
        out.startup_seconds = over(over(weighted_start, weight), whole(tt::logical_frames_per_second));
        if (eligible.raw() > 0) out.first_hit_credit = over(over(extra, eligible), weight);
    }
    return out;
}

AutoResolveDifficulty::Side auto_resolve_side_difficulty(const script::foc::AiDifficultyTable& table,
    const std::string_view ai_player_type, const sim::tactical::AiLevel level, const bool human, const bool multiplayer) {
    if (human || ai_player_type.empty()) return {};
    const auto own = multiplayer ? choose_mp_ai_difficulty(table.level_entries(ai_player_type), level).level : level;
    const auto scale = campaign_difficulty_scale(table.resolve(ai_player_type, own), {});
    return {scale.health, scale.shield, scale.damage};
}

const AutoResolveProfile* find_auto_resolve_profile(const AutoResolveProfiles& profiles, const std::string_view type) noexcept {
    const auto found = std::find_if(profiles.types.begin(), profiles.types.end(),
        [&](const AutoResolveProfile& row) { return core::iequals(row.type, type); });
    return found == profiles.types.end() ? nullptr : &*found;
}

sim::tactical::DifficultyScale campaign_difficulty_scale(
    const script::foc::AiDifficultyAdjustment& adjustment, const sim::tactical::PlayerId player) {
    const auto scale = campaign_battle_scales(adjustment);
    return {player, scale.hull, scale.shields, scale.damage};
}

std::string describe_auto_resolve_profiles(const AutoResolveProfiles& profiles) {
    const auto text = [](const Fixed value) {
        const auto tenths = value.raw() / (Fixed::scale / 10);
        return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
    };
    std::ostringstream out;
    std::size_t fallbacks{}, no_power{};
    for (const auto& type : profiles.types) {
        fallbacks += type.fallback ? 1U : 0U;
        no_power += type.combat_power.raw() == 0 ? 1U : 0U;
        out << type.type << " class="
            << (type.category < profiles.categories.size() ? profiles.categories[type.category] : std::string("-"))
            << " power=" << text(type.combat_power) << " hull=" << text(type.hull) << " shields=" << text(type.shields)
            << " recharge=" << text(type.recharge) << " speed=" << text(type.speed) << " range=" << text(type.range)
            << " attack=";
        bool any = false;
        for (std::size_t c = 0; c < profiles.categories.size(); ++c) {
            Fixed attack;
            for (const auto& weapon : type.weapons) {
                if (!weapon.targets.empty()
                    && std::find(weapon.targets.begin(), weapon.targets.end(), c) == weapon.targets.end()) continue;
                const auto factor = c < weapon.repeat_factor.size() ? weapon.repeat_factor[c] : auto_resolve_one;
                attack = plus(attack, times(times(weapon.dps, factor), c < weapon.hit_share.size() ? weapon.hit_share[c] : auto_resolve_one));
            }
            // Only the classes some profile belongs to: the enum holds many role flags nothing is targeted as.
            const bool targeted = std::any_of(profiles.types.begin(), profiles.types.end(),
                [&](const AutoResolveProfile& other) { return other.category == c; });
            if (!targeted || attack.raw() == 0) continue;
            out << (any ? "," : "") << profiles.categories[c] << ':' << text(attack);
            any = true;
        }
        if (!any) out << '-';
        out << " role=" << type.role_mask;
        if (type.members > 1) out << " members=" << type.members;
        for (const auto& craft : type.craft)
            out << " craft=" << profiles.types[craft.type].type << ':' << craft.starting << '+'
                << (craft.reserve == unlisted ? std::string("unlimited") : std::to_string(craft.reserve));
        for (const auto& [mark, name] : {std::pair{type.hero, "hero"}, std::pair{type.station, "station"},
                 std::pair{type.transport, "transport"}, std::pair{type.immune, "immune"},
                 std::pair{type.superweapon, "superweapon"}, std::pair{type.counters_superweapon, "counter"}})
            if (mark) out << ' ' << name;
        if (!type.bonuses.empty()) out << " bonuses=" << type.bonuses.size();
        if (type.fallback) out << " fallback=\"" << type.fallback_reason << '"';
        out << '\n';
        for (const auto& mount : type.mounts)
            out << "  mount shots/s before=" << units::fixed_decimal(mount.shots) << " bearing=" << units::fixed_decimal(mount.bearing_shots) << '\n';
        for (const auto& weapon : type.weapons) {
            out << "  weapon "
                << (weapon.damage_type < profiles.damage_types.size() ? profiles.damage_types[weapon.damage_type] : std::string("-"))
                << " dps=" << text(weapon.dps) << " range=" << text(weapon.range);
            if (weapon.shield_only) out << " shields-only";
            if (weapon.ignores_shields) out << " ignores-shields";
            for (std::size_t c = 0; c < weapon.hit_share.size(); ++c)
                if (weapon.hit_share[c] != auto_resolve_one)
                    out << " hit[" << profiles.categories[c] << "]=" << text(times(weapon.hit_share[c], whole(100))) << '%';
            if (!weapon.targets.empty()) {
                out << " only";
                for (const auto c : weapon.targets) out << ' ' << profiles.categories[c];
            }
            out << '\n';
        }
    }
    for (std::size_t d = 0; d < profiles.armour.size(); ++d) {
        out << "damage " << profiles.damage_types[d];
        for (std::size_t a = 0; a < profiles.armour[d].size(); ++a)
            if (profiles.armour[d][a] != auto_resolve_one) out << ' ' << profiles.armour_types[a] << '=' << text(profiles.armour[d][a]);
        out << '\n';
    }
    for (std::size_t c = 0; c < profiles.categories.size() && c < profiles.half_widths.size(); ++c)
        if (std::any_of(profiles.types.begin(), profiles.types.end(),
                [&](const AutoResolveProfile& type) { return type.category == c; }))
            out << "half width " << profiles.categories[c] << '=' << text(profiles.half_widths[c]) << '\n';
    out << "types=" << profiles.types.size() << " fallback=" << fallbacks << " without_ai_combat_power=" << no_power
        << " damage_types=" << profiles.damage_types.size() << " armour_types=" << profiles.armour_types.size() << '\n';
    return out.str();
}

} // namespace eawr::campaign
