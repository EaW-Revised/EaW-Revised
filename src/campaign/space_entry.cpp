#include "eawr/campaign/space_entry.hpp"
#include "battle_return_internal.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/script/authoritative/clock_rng.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>

namespace eawr::campaign {
namespace {
namespace gc = sim::galactic;
namespace tt = sim::tactical;
using sim::math::Fixed;
using sim::math::Vec3;
template<class T> core::Result<T> fail(std::string message) {
    core::Diagnostic d;
    d.code = std::string(tt::diagnostic_codes::invalid_setup);
    d.message = "space entry: " + std::move(message);
    return core::Result<T>::failure(std::move(d));
}
std::string folded(std::string_view value) {
    std::string out(value);
    for (auto& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
const SpaceEntryType* type_of(const SpaceEntryInputs& input, gc::TypeId id) {
    const auto at = std::find_if(input.types.begin(), input.types.end(), [id](const auto& t) { return t.galactic == id; });
    return at == input.types.end() ? nullptr : &*at;
}
const SpaceEntryType* named_type(const SpaceEntryInputs& input, std::string_view name) {
    const auto at = std::find_if(input.types.begin(), input.types.end(), [&](const auto& t) {
        return folded(t.tactical) == folded(name);
    });
    return at == input.types.end() ? nullptr : &*at;
}
std::vector<const battle::MapPlacement*> markers(const skirmish::StartInputs& map, std::string_view name) {
    std::vector<const battle::MapPlacement*> result;
    for (const auto& p : map.placements) if (p.marker && folded(p.type) == folded(name)) result.push_back(&p);
    return result;
}
constexpr std::string_view death_star_marker = "Death_Star_Position"; // WGT-20: the original looks this marker type up by name
bool complete(const battle::MapPlacement& p) { return p.position && p.orientation_degrees; }
bool usable(const battle::MapPlacement& p) {
    return p.position && p.orientation_degrees && p.orientation_degrees->x == Fixed{}
        && p.orientation_degrees->y == Fixed{};
}
core::Result<Fixed> distance(Vec3 a, Vec3 b) {
    Vec3 d;
    if (!sim::math::try_subtract(a.x, b.x, d.x) || !sim::math::try_subtract(a.y, b.y, d.y)
        || !sim::math::try_subtract(a.z, b.z, d.z)) return fail<Fixed>("marker distance overflow");
    return sim::math::length(d);
}
// WGT-08: a population bucket's key is the name CRC of the type the fleet member represents (the original type when the
// battle deploys another).
std::uint32_t bucket_key(const SpaceEntryType& type) {
    return static_cast<std::uint32_t>(type.purchase_type ? type.purchase_type : battle::type_id(type.tactical));
}
// WGT-08: the side's population buckets, its members that may enter space other than transports, in the order the split
// walks them.
std::vector<gc::TypeId> bucket_walk(const std::vector<const ConflictForce*>& roster, const ConflictRecord& record,
                                    const SpaceEntryInputs& input, const gc::PlayerId owner) {
    std::vector<gc::TypeId> listed;
    std::vector<std::uint32_t> keys;
    for (const auto* row : roster) {
        if (row->owner != owner || row->id == record.station || row->role == ForceRole::escort) continue;
        const auto* type = type_of(input, row->type);
        if (!type || !type->space_allowed || type->transport) continue;
        if (std::find(listed.begin(), listed.end(), row->type) != listed.end()) continue;
        listed.push_back(row->type);
        keys.push_back(bucket_key(*type));
    }
    std::vector<gc::TypeId> walk;
    for (const auto index : population_bucket_order(keys)) walk.push_back(listed[index]);
    return walk;
}
} // namespace

// WGT-07/08: type buckets walked in the original's order, last-listed member first. This load-time
// pass is serial because each admission consumes the same population budget.
core::Result<std::vector<sim::EntityId>> select_initial_force_ids(const ConflictRecord& record,
    const SpaceEntryInputs& input, const SpaceEntrySide& side, std::vector<std::string>& notes) {
    // Authored values, not an invariant: a negative cap or population reads as zero, once noted (no retail source for
    // refusing the battle over it).
    const auto note_once = [&notes](std::string note) {
        if (std::find(notes.begin(), notes.end(), note) == notes.end()) notes.push_back(std::move(note));
    };
    const auto side_cap = side.cap < Fixed{} ? Fixed{} : side.cap;
    if (side_cap != side.cap) note_once("space entry: a negative faction tactical cap is used as zero");
    const auto population_of = [&](const SpaceEntryType& type) {
        if (type.population >= Fixed{}) return type.population;
        note_once("space entry: " + type.tactical + " has a negative population; it is used as zero");
        return Fixed{};
    };
    std::vector<sim::EntityId> selected;
    std::map<gc::TypeId, std::vector<const ConflictForce*>> buckets;
    auto cap = side_cap;
    std::int64_t transports{};
    std::vector<const ConflictForce*> roster;
    for (const auto id : input.roster_order) {
        const auto at = std::find_if(record.forces.begin(), record.forces.end(), [id](const auto& force) { return force.id == id; });
        if (at == record.forces.end() || std::find(roster.begin(), roster.end(), &*at) != roster.end())
            return fail<std::vector<sim::EntityId>>("invalid source roster order");
        roster.push_back(&*at);
    }
    for (const auto& force : record.forces) if (std::find(roster.begin(), roster.end(), &force) == roster.end()) roster.push_back(&force);
    // WGT-06/40: ordinary attacks request explicit flags; a story preferred type
    // is a separate selector. Defenders always retain their normal split.
    if (side.player == record.invader && (input.preferred_pathfinder_type || (input.use_pathfinder && !input.pathfinders.empty()))) {
        const std::set<sim::EntityId> pathfinders(input.pathfinders.begin(), input.pathfinders.end());
        std::vector<AdmissionForce> candidates;
        bool selected_pathfinder = false;
        for (const auto* row : roster) {
            if (row->owner != side.player || row->id == record.station || row->role == ForceRole::escort) continue;
            const auto* type = type_of(input, row->type);
            if (!type) return fail<std::vector<sim::EntityId>>("missing current fleet type binding");
            if (!type->space_allowed) continue;
            AdmissionForce force; force.force = *row; force.population = population_of(*type);
            force.transport = type->transport; force.superweapon = type->superweapon;
            force.pathfinder = pathfinders.contains(row->id);
            selected_pathfinder = selected_pathfinder || (input.preferred_pathfinder_type
                ? row->type == *input.preferred_pathfinder_type : force.pathfinder);
            candidates.push_back(force);
        }
        if (selected_pathfinder) {
            auto split = select_conflict_forces(candidates, side_cap, input.preferred_pathfinder_type, input.use_pathfinder);
            if (!split) return core::Result<std::vector<sim::EntityId>>::failure(split.error());
            for (const auto& force : split.value().initial) selected.push_back(force.id);
            return core::Result<std::vector<sim::EntityId>>::success(std::move(selected));
        }
    }
    for (const auto* row : roster) {
        const auto& force = *row;
        if (force.owner != side.player || force.id == record.station || force.role == ForceRole::escort) continue;
        const auto* type = type_of(input, force.type);
        if (!type) return fail<std::vector<sim::EntityId>>("missing current fleet type binding");
        if (!type->space_allowed) continue;
        if (type->superweapon) { selected.push_back(force.id); continue; }
        if (type->transport) {
            if (transports < side_cap.trunc_to_integer()) { selected.push_back(force.id); ++transports; }
        } else buckets[force.type].push_back(&force);
    }
    const auto take = [&](auto& bucket) {
        selected.push_back(bucket.back()->id); bucket.pop_back();
    };
    // A superweapon's type keeps its place in the walk but has no members here.
    const auto walk = bucket_walk(roster, record, input, side.player);
    for (const auto id : walk) {
        auto& bucket = buckets[id];
        if (bucket.empty()) continue;
        const auto population = population_of(*type_of(input, id));
        if (population < Fixed::from_raw(Fixed::scale)) while (!bucket.empty()) take(bucket);
        else if (population <= cap) { take(bucket); cap = sim::math::subtract(cap, population).value(); }
    }
    std::size_t remaining{};
    for (const auto& [id, bucket] : buckets) { (void)id; remaining += bucket.size(); }
    if (remaining) {
        Fixed used{};
        for (const auto id : walk) {
            auto& bucket = buckets[id];
            if (bucket.empty()) continue;
            const auto population = population_of(*type_of(input, id));
            // Round the exact rational once. Quantizing size/remaining before multiplying
            // would turn an exact half point into less than a half for some bucket sizes.
            const auto denominator = static_cast<std::int64_t>(remaining) * Fixed::scale;
            if (cap.raw() > (std::numeric_limits<std::int64_t>::max() - denominator / 2)
                / static_cast<std::int64_t>(bucket.size())) return fail<std::vector<sim::EntityId>>("split quota exceeds bounded content arithmetic");
            const auto quota = (cap.raw() * static_cast<std::int64_t>(bucket.size()) + denominator / 2) / denominator;
            auto integral = Fixed::from_integer(quota);
            if (!integral) return core::Result<std::vector<sim::EntityId>>::failure(integral.error());
            auto count = sim::math::divide(integral.value(), population);
            if (!count) return core::Result<std::vector<sim::EntityId>>::failure(count.error());
            const auto starts = std::min(bucket.size(), static_cast<std::size_t>(std::max<std::int64_t>(0, count.value().trunc_to_integer())));
            for (std::size_t i = 0; i < starts; ++i) {
                take(bucket);
                if (!sim::math::try_add(used, population, used)) return fail<std::vector<sim::EntityId>>("population total overflow");
            }
        }
        if (!sim::math::try_subtract(cap, used, cap)) return fail<std::vector<sim::EntityId>>("population budget overflow");
    }
    for (const auto id : walk) {
        auto& bucket = buckets[id];
        const auto population = population_of(*type_of(input, id));
        while (!bucket.empty() && population <= cap) { take(bucket); cap = sim::math::subtract(cap, population).value(); }
    }
    return core::Result<std::vector<sim::EntityId>>::success(std::move(selected));
}

namespace {
// WGT-08: the bucket a key falls in before the table mask. The key, widened as a signed value, is mixed with 0xDEADBEEF;
// its low 31 bits then take one Park-Miller step (multiplier 16807, in Schrage's form with 127773 and 2836).
std::size_t population_bucket_hash(const std::uint32_t key) {
    const auto widened = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(key))) ^ 0xdeadbeefULL;
    const auto value = static_cast<std::int64_t>(widened & 0x7fffffffULL);
    auto mixed = 16807 * (value % 127773) - 2836 * (value / 127773);
    if (mixed < 0) mixed += 0x7fffffff;
    return static_cast<std::size_t>(mixed);
}
} // namespace

// WGT-08 (debug build; retail bench 2026-12-07, Underworld M09): the original keeps the buckets in a hash table and walks
// them in its list order. The table starts with 8 buckets and grows eightfold (twofold from 512) before a key would make
// the keys outnumber the buckets; a growth regroups the list in its current order. A key whose bucket is empty goes to
// the end of the list; one whose bucket holds keys joins them, the bucket kept in ascending order of the keys read as
// signed 32-bit values. A key listed again (two types with one name CRC) walks with the first.
std::vector<std::size_t> population_bucket_order(const std::span<const std::uint32_t> keys) {
    std::vector<std::size_t> walk;
    std::size_t buckets = 8;
    std::size_t distinct{};
    const auto ordered = [&](const std::size_t a, const std::size_t b) {
        return static_cast<std::int32_t>(keys[a]) < static_cast<std::int32_t>(keys[b]);
    };
    const auto place = [&](std::vector<std::size_t>& list, const std::size_t index) {
        const auto bucket = population_bucket_hash(keys[index]) & (buckets - 1);
        std::optional<std::size_t> low, high;
        for (std::size_t at = 0; at < list.size(); ++at)
            if ((population_bucket_hash(keys[list[at]]) & (buckets - 1)) == bucket) { if (!low) low = at; high = at; }
        if (!low) { list.push_back(index); return; }
        for (auto at = *high;; --at) {
            if (!ordered(index, list[at])) { list.insert(list.begin() + static_cast<std::ptrdiff_t>(at + 1), index); return; }
            if (at == *low) { list.insert(list.begin() + static_cast<std::ptrdiff_t>(at), index); return; }
        }
    };
    for (std::size_t index = 0; index < keys.size(); ++index) {
        const bool repeated = std::any_of(walk.begin(), walk.end(), [&](const auto at) { return keys[at] == keys[index]; });
        if (!repeated && distinct + 1 > buckets) {
            buckets = buckets < 512 ? buckets * 8 : buckets * 2;
            std::vector<std::size_t> regrouped;
            for (const auto at : walk) place(regrouped, at);
            walk = std::move(regrouped);
        }
        place(walk, index);
        if (!repeated) ++distinct;
    }
    return walk;
}

namespace {
// The phases share only this preparation transaction. Inputs remain immutable;
// plan and creation order are committed in the same sequence as scene admission.
struct SpaceEntryPreparation {
    const ConflictRecord& record;
    const SpaceEntryInputs& input;
    sim::EntityId first_free;
    std::uint64_t session_seed;
    SpaceEntryPlan plan;
    std::map<gc::PlayerId, const SpaceEntrySide*> sides;
    std::vector<const battle::MapPlacement*> defenders;
    std::vector<const battle::MapPlacement*> attackers;
    const battle::MapPlacement* attack{};
    std::uint32_t creation{};
    std::map<gc::PlayerId, std::vector<sim::EntityId>> initial_forces;
    std::map<gc::PlayerId, std::pair<Fixed, sim::EntityId>> flagships;
    std::vector<const ConflictForce*> source_roster;
    // A reserve transport whose passengers are all unique ships arrives as that ship, as in the first wave.
    std::map<sim::EntityId, decltype(ConflictForce::tactical_type)> reserve_unique_arrival;

    SpaceEntryPreparation(const ConflictRecord& conflict, const SpaceEntryInputs& inputs,
        sim::EntityId first, std::uint64_t seed)
        : record(conflict), input(inputs), first_free(first), session_seed(seed) {}

    std::optional<sim::EntityId> allocate() {
        if (plan.first_free == std::numeric_limits<sim::EntityId>::max()) return {};
        return plan.first_free++;
    }
    void append(const SpaceEntryType& type, gc::PlayerId owner, std::uint32_t marker,
        sim::EntityId id, bool temporary) {
        ConflictForce force{id, type.galactic, owner, 0, ForceRole::escort};
        force.destroy_after_tactical = temporary;
        plan.conflict.forces.push_back(force);
        plan.placements.push_back({id, marker, true, ++creation});
    }

    core::Result<void> validate_and_select_markers();
    core::Result<void> place_station_and_structures();
    core::Result<void> select_initial_forces();
    core::Result<void> deploy_initial_forces();
    core::Result<void> order_reinforcements();
    core::Result<void> attach_passengers();
    core::Result<void> finalize_forces();
    core::Result<void> bind_scene_owners();
};

core::Result<void> SpaceEntryPreparation::validate_and_select_markers() {
    if (!input.map.tables || record.layer != BattleLayer::space || !record.id || first_free <= record.id
        || record.invader == 0 || record.defender == 0 || record.invader == record.defender
        || record.map_identity != input.map.map || record.forces.size() > gc::galactic_max_objects)
        return fail<void>("invalid admitted space conflict or authored map");
    plan.conflict = record; plan.map = input.map; plan.first_free = first_free;
    plan.fixture.map = input.map.map; plan.fixture.map_sha256 = input.map.map_sha256;
    plan.fixture.free_starting_units = false; plan.fixture.pre_built_base = false;
    plan.fixture.victory_condition = tt::VictoryCondition::all_enemy_units_destroyed;
    for (const auto& side : input.sides) {
        if (!sides.emplace(side.player, &side).second) return fail<void>("duplicate side binding");
    }
    for (const auto owner : {record.invader, record.defender}) if (!sides.contains(owner))
        return fail<void>("both owners need explicit faction/cap bindings");
    sim::EntityId previous{};
    for (const auto& force : record.forces) {
        if (force.id <= previous || force.id >= first_free || force.id == record.id
            || (force.owner != record.invader && force.owner != record.defender) || !type_of(input, force.type))
            return fail<void>("invalid persistent roster identity or binding");
        previous = force.id;
    }
    defenders = markers(input.map, "Defending Forces Position");
    attackers = markers(input.map, "Attacker Entry Position");
    std::erase_if(defenders, [](const auto* p) { return !complete(*p); });
    std::erase_if(attackers, [](const auto* p) { return !complete(*p); });
    // WGT-18/42: ordinary closest-defender branch. The prevention-source qualification
    // is retained explicitly; no ground-scene lookup is guessed from galactic structures.
    // A marker whose distance cannot be computed is not a candidate. If none can be, entry is refused
    // (never a silent retain of the whole invader side).
    attack = nullptr;
    if (!attackers.empty() && defenders.empty()) attack = attackers.front();
    if (!attackers.empty() && !defenders.empty()) {
        std::optional<Fixed> nearest;
        for (const auto* p : attackers) {
            auto d = distance(*p->position, *defenders.front()->position);
            if (!d) continue;
            if (!nearest || d.value() < *nearest) { nearest = d.value(); attack = p; }
        }
        if (!nearest) return fail<void>("no attacker entry marker has a computable distance to the first defender marker");
    }
    return core::Result<void>::success();
}

core::Result<void> SpaceEntryPreparation::place_station_and_structures() {
    auto stations = markers(input.map, "Space Station Position");
    std::erase_if(stations, [](const auto* p) { return !p->position || !p->orientation_degrees; });
    script::authoritative::RandomStream random(child_seed(session_seed, record.id), 0, 0);
    // WGT-09: one draw only for multiple station markers, even if no station exists.
    const auto station_index = stations.size() > 1 ? random.next_below(stations.size()) : 0;
    plan.marker_draws = random.draws();
    if (stations.empty()) { plan.conflict.station = 0; plan.conflict.station_type = 0; }
    if (record.station_level && !stations.empty()) {
        const auto& source = *stations[station_index];
        const auto* station = type_of(input, input.station_galactic_type);
        if (!station || station->tactical != input.station_type || !input.map.tables->find(station->tactical)
            || input.map.tables->find(station->tactical)->kind != units::UnitKind::station)
            return fail<void>("missing current-level station binding");
        if (!plan.conflict.station) {
            const auto id = allocate(); if (!id) return fail<void>("station allocator exhausted");
            plan.conflict.station = *id; plan.conflict.station_type = station->galactic;
            append(*station, station_side(record), stations[station_index]->record, *id, true);
        } else plan.placements.push_back({record.station, stations[station_index]->record, true, ++creation});
        if (!usable(source)) {
            // WGT-09 / R-ROT-01..03: the station copies the marker's full facing.
            // The shared fleet builder stages yaw; restore the authored pose before form-up.
            plan.fixed_poses.emplace_back(plan.conflict.station, source);
            const auto marker = std::find_if(plan.map.placements.begin(), plan.map.placements.end(), [&](const auto& p) {
                return p.marker && p.record == source.record;
            });
            if (marker == plan.map.placements.end()) return fail<void>("selected station marker is absent from staged map");
            marker->orientation_degrees->x = {}; marker->orientation_degrees->y = {};
        }
    }
    auto orbitals = markers(input.map, "Orbital Special Structure Position");
    const bool has_specific = std::any_of(input.map.placements.begin(), input.map.placements.end(), [](const auto& p) {
        return p.marker && !p.marker_for.empty();
    });
    std::set<std::uint32_t> used;
    std::vector<SpaceEntryStructure> structures = input.structures;
    for (const auto& s : input.structures) {
        const auto* type = type_of(input, s.type);
        if (!type) return fail<void>("missing structure binding");
        if (!type->additional_structure.empty()) {
            const auto* added = named_type(input, type->additional_structure);
            if (!added) return fail<void>("missing additional structure type");
            if (std::none_of(structures.begin(), structures.end(), [&](const auto& row) { return row.type == added->galactic; }))
                structures.push_back({0, added->galactic, s.owner, {}});
        }
    }
    if (!orbitals.empty() || has_specific) {
        std::stable_sort(structures.begin(), structures.end(), [&](const auto& a, const auto& b) {
            const auto pass = [&](const auto& row) {
                return !type_of(input, row.type)->every_marker_type.empty() ? 0 : row.remembered_marker ? 1 : 2;
            };
            return pass(a) < pass(b);
        });
        for (const auto& s : structures) {
            const auto* type = type_of(input, s.type);
            if (type->orbital) {
                std::vector<const battle::MapPlacement*> candidates;
                for (const auto& p : input.map.placements) if (p.marker && !used.contains(p.record)
                    && p.position && p.orientation_degrees
                    && std::any_of(p.marker_for.begin(), p.marker_for.end(), [&](const auto& c) {
                        return folded(c.type) == folded(type->every_marker_type.empty() ? type->tactical : type->every_marker_type);
                    })) candidates.push_back(&p);
                if (type->every_marker_type.empty()) {
                    if (s.remembered_marker) {
                        const auto remembered = std::find_if(input.map.placements.begin(), input.map.placements.end(), [&](const auto& p) {
                            return p.record == *s.remembered_marker && p.marker && p.position && p.orientation_degrees && !used.contains(p.record);
                        });
                        if (remembered != input.map.placements.end()) candidates.insert(candidates.begin(), &*remembered);
                    }
                    if (candidates.empty() && folded(type->base_position) == "ORBITAL")
                        for (const auto* p : orbitals) if (p->position && p->orientation_degrees && !used.contains(p->record)) candidates.push_back(p);
                    if (candidates.size() > 1) candidates.resize(1);
                }
                const auto* placed = type->every_marker_type.empty() ? type : named_type(input, type->every_marker_type);
                if (!placed) return fail<void>("missing every-marker type");
                for (const auto* p : candidates) {
                    const auto id = allocate(); if (!id) return fail<void>("structure allocator exhausted");
                    append(*placed, type->every_marker_type.empty() ? record.defender : s.owner, p->record, *id, !s.id);
                    if (s.id) {
                        auto& copy = plan.conflict.forces.back();
                        copy.role = ForceRole::orbital; copy.parent = s.id;
                    }
                    plan.fixed_poses.emplace_back(*id, *p);
                    auto staged = std::find_if(plan.map.placements.begin(), plan.map.placements.end(), [&](const auto& marker) {
                        return marker.marker && marker.record == p->record;
                    });
                    if (staged != plan.map.placements.end()) {
                        staged->orientation_degrees->x = {}; staged->orientation_degrees->y = {};
                    }
                    if (s.id && type->every_marker_type.empty()) plan.structure_markers.emplace_back(s.id, p->record);
                    used.insert(p->record);
                }
            }
            if (type->special_weapon) {
                // WGT-13: first source, or the origin without one. Synthesize a marker from
                // its copied pose; source backdrops need not be designer markers.
                battle::MapPlacement source;
                const auto at = std::find_if(input.map.placements.begin(), input.map.placements.end(), [](const auto& p) { return p.special_weapon_source; });
                source.position = Vec3{}; source.orientation_degrees = Vec3{};
                if (at != input.map.placements.end()) source = *at;
                source.type = "campaign weapon source"; source.marker = true;
                source.record = 1;
                for (const auto& p : plan.map.placements) {
                    if (p.record == std::numeric_limits<std::uint32_t>::max()) return fail<void>("map marker ordinal exhausted");
                    source.record = std::max(source.record, p.record + 1);
                }
                if (!source.position || !source.orientation_degrees) continue;
                // The shared selected-force builder accepts yaw-only marker poses.
                auto yaw_only = source;
                yaw_only.orientation_degrees->x = {}; yaw_only.orientation_degrees->y = {};
                plan.map.placements.push_back(yaw_only);
                const auto id = allocate(); if (!id) return fail<void>("weapon allocator exhausted");
                append(*type, input.planet_owner, source.record, *id, !s.id);
                if (s.id) { auto& copy = plan.conflict.forces.back(); copy.role = ForceRole::orbital; copy.parent = s.id; }
                plan.fixed_poses.emplace_back(*id, source);
            }
        }
    }
    return core::Result<void>::success();
}

core::Result<void> SpaceEntryPreparation::select_initial_forces() {
    core::LoadNoteBuffer load_notes;
    auto durability_table = units::durability_table(*input.map.tables, nullptr, &load_notes);
    if (!durability_table) return core::Result<void>::failure(durability_table.error());
    core::LoadNoteCollector collector;
    collector.merge(load_notes);
    for (const auto& note : collector.snapshot())
        plan.notes.push_back(core::format_diagnostic(core::load_note_diagnostic(note)));
    for (const auto owner : {record.defender, record.invader}) {
        auto initial = select_initial_force_ids(record, input, *sides.at(owner), plan.notes);
        if (!initial) return core::Result<void>::failure(initial.error());
        initial_forces.emplace(owner, std::move(initial).value());
    }
    for (const auto id : input.roster_order) {
        const auto at = std::find_if(record.forces.begin(), record.forces.end(), [id](const auto& f) { return f.id == id; });
        if (at != record.forces.end()) source_roster.push_back(&*at);
    }
    for (const auto& f : record.forces) if (std::find(source_roster.begin(), source_roster.end(), &f) == source_roster.end()) source_roster.push_back(&f);
    // WGT-119: a zero sentinel and strict positive replacement; source context wins. A fighter squadron is a fleet
    // container on the galaxy, so it rates zero like a transport and never carries a flagship rider.
    for (const auto* force : source_roster) {
        const auto* type = type_of(input, force->type);
        const auto& initial = initial_forces.at(force->owner);
        if (type->transport || type->squadron || type->superweapon || std::find(initial.begin(), initial.end(), force->id) == initial.end()) continue;
        const auto* profile = durability_table.value().find(type->purchase_type ? type->purchase_type : battle::type_id(type->tactical));
        if (!type->source_flagship_rating && !profile) {
            // The debug build rates a type with the tag absent by its default hull (100), which the stock entry
            // supplies as the source rating (flagship_rating_source). A type here has no usable source rating at all:
            // an authored non-positive hull without shields. The debug build rates that zero (maximum health plus
            // maximum shields), so it is never the combat flagship (a side whose ratings are all zero has none,
            // WGT-119), and the entry says so once.
            auto note = "space entry: " + type->tactical + " has no durability profile (no positive Tactical_Health "
                "in the effective data); it is not considered for combat flagship";
            if (std::find(plan.notes.begin(), plan.notes.end(), note) == plan.notes.end()) plan.notes.push_back(std::move(note));
            continue;
        }
        auto rating = type->source_flagship_rating ? core::Result<Fixed>::success(*type->source_flagship_rating)
            : sim::math::add(profile ? profile->max_hull : Fixed{}, profile ? profile->max_shields : Fixed{});
        if (!rating) return core::Result<void>::failure(rating.error());
        auto& best = flagships[force->owner];
        if (rating.value() > best.first) best = {rating.value(), force->id};
    }
    return core::Result<void>::success();
}

core::Result<void> SpaceEntryPreparation::deploy_initial_forces() {
    // WGT-05: defender split is committed before invader split.
    for (const auto owner : {record.defender, record.invader}) {
        const auto& initial = initial_forces.at(owner);
        // WGT-52/53: absent markers skip this side's initial objects and escorts.
        // No defender source preserves the authored attacker sequence in plan.map.
        const auto* source = owner == record.defender ? (defenders.empty() ? nullptr : defenders.front()) : attack;
        std::vector<const battle::MapPlacement*> sequence;
        if (owner == record.defender) sequence = defenders;
        else if (defenders.empty()) sequence = attackers;
        else if (source) sequence.push_back(source);
        std::size_t cursor{};
        for (auto& force : plan.conflict.forces) if (force.owner == owner && force.role != ForceRole::escort && force.role != ForceRole::orbital) {
            const auto* type = type_of(input, force.type);
            force.role = !type->space_allowed ? ForceRole::retained
                : std::find(initial.begin(), initial.end(), force.id) != initial.end()
                    ? (source ? ForceRole::deployed : ForceRole::retained) : ForceRole::reinforcement;
        }
        if (!source) continue;
        // WGT-17/18: the defender's first marker always sets its facing; the chosen attacker marker only with a starting force.
        if (owner == record.defender || !initial.empty()) plan.reinforcement_facing.emplace_back(owner, source->orientation_degrees->z);
        for (const auto id : initial) {
            const auto force = std::find_if(record.forces.begin(), record.forces.end(), [id](const auto& f) { return f.id == id; });
            const auto* type = type_of(input, force->type);
            const auto marker = sequence[cursor]->record;
            auto selected_marker = marker;
            if (type->superweapon && !type->transport && !type->squadron) {
                // WGT-20: a superweapon moves to the map's Death Star marker when it has one, else it stays at its side's own.
                // A hero's ship that is a galactic transport, or a squadron, takes its own creation branch (WGT-21) instead.
                const auto death_star = markers(input.map, death_star_marker);
                if (!death_star.empty() && complete(*death_star.front())) selected_marker = death_star.front()->record;
                plan.conflict.superweapon = id;
            }
            plan.placements.push_back({id, selected_marker, true, ++creation});
            // WGT-114: advance once for a qualifying transport, after all passengers.
            if (type->transport && std::any_of(input.riders.begin(), input.riders.end(), [&](const auto& rider) {
                const auto* passenger = type_of(input, rider.force.type);
                return rider.transport == id && rider.force.owner == owner && passenger && (!passenger->unique_space_unit.empty()
                    || !passenger->attach_to_flagship || !flagships[owner].second);
            })) cursor = (cursor + 1) % sequence.size();
            // WGT-17/37: escort objects have child-only identities and are discarded on return.
            for (const auto& name : type->escorts) {
                const auto* escort = named_type(input, name);
                if (!escort) return fail<void>("missing escort type binding");
                const auto escort_id = allocate(); if (!escort_id) return fail<void>("escort allocator exhausted");
                append(*escort, owner, marker, *escort_id, true);
                plan.placements.back().escort_object = true;
            }
        }
    }
    return core::Result<void>::success();
}

core::Result<void> SpaceEntryPreparation::order_reinforcements() {
    // WGT-07/08: transport overflow retains source order; ordinary leftovers
    // walk each type bucket forward after deployment has removed its back.
    // Keep the identity manifest canonical and record the pool order separately.
    for (const auto owner : {record.defender, record.invader}) {
        std::map<gc::TypeId, std::vector<sim::EntityId>> leftovers;
        for (const auto* source : source_roster) {
            const auto force = std::find_if(plan.conflict.forces.begin(), plan.conflict.forces.end(),
                [&](const auto& f) { return f.id == source->id; });
            if (force->owner != owner || force->role != ForceRole::reinforcement || force->carrier) continue;
            if (type_of(input, force->type)->transport) plan.reserve_order.push_back(force->id);
            else leftovers[force->type].push_back(force->id);
        }
        // The buckets in the split's walk (WGT-08); a type outside it follows in identifier order.
        for (const auto type : bucket_walk(source_roster, record, input, owner)) {
            const auto found = leftovers.find(type);
            if (found == leftovers.end()) continue;
            plan.reserve_order.insert(plan.reserve_order.end(), found->second.begin(), found->second.end());
            leftovers.erase(found);
        }
        for (const auto& [type, ids] : leftovers) {
            (void)type;
            plan.reserve_order.insert(plan.reserve_order.end(), ids.begin(), ids.end());
        }
    }
    return core::Result<void>::success();
}

core::Result<void> SpaceEntryPreparation::attach_passengers() {
    std::set<sim::EntityId> stowed;
    std::map<sim::EntityId, std::uint64_t> passenger_counts;
    for (const auto& source : input.riders) {
        auto rider = source;
        const auto* type = type_of(input, rider.force.type);
        if (!type || rider.force.id == 0 || rider.force.id >= first_free || rider.force.id == record.id)
            return fail<void>("invalid passenger identity or binding");
        const auto transport = std::find_if(plan.conflict.forces.begin(), plan.conflict.forces.end(), [&](const auto& f) { return f.id == rider.transport; });
        if (transport == plan.conflict.forces.end() || transport->owner != rider.force.owner) {
            // A passenger whose transport is not in this entry (absent from the conflict forces, or held by
            // another owner) cannot be carried into the scene. It is left out of the entry and stays in its
            // campaign container untouched; the entry still starts.
            plan.notes.push_back("passenger " + std::to_string(rider.force.id) + " left out of the space entry: transport "
                + std::to_string(rider.transport) + (transport == plan.conflict.forces.end() ? " is not part of the conflict"
                    : " belongs to another owner"));
            continue;
        }
        rider.force.tactical_type = battle::type_id(rider.tactical);
        rider.force.carrier = rider.transport;
        rider.force.role = transport->role == ForceRole::retained ? ForceRole::retained : ForceRole::reinforcement;
        if (transport->role == ForceRole::reinforcement && !type->unique_space_unit.empty()
            && !reserve_unique_arrival.contains(rider.transport)
            && std::all_of(input.riders.begin(), input.riders.end(), [&](const auto& other) {
                const auto* other_type = type_of(input, other.force.type);
                return other.transport != rider.transport || (other_type && !other_type->unique_space_unit.empty());
            })) {
            const auto* container = named_type(input, type->unique_space_unit);
            if (!container) return fail<void>("passenger unique container has no binding");
            reserve_unique_arrival.emplace(rider.transport, battle::type_id(container->tactical));
        }
        if (transport->role == ForceRole::deployed) {
            rider.force.role = ForceRole::rider;
            const auto owner = transport->owner;
            const auto placement = std::find_if(plan.placements.begin(), plan.placements.end(), [&](const auto& p) { return p.force == rider.transport; });
            const auto marker = placement->marker;
            const auto passenger_order_wide = static_cast<std::uint64_t>(placement->creation_order) + 1 + passenger_counts[rider.transport];
            if (passenger_order_wide > std::numeric_limits<std::uint32_t>::max()) return fail<void>("passenger creation order exhausted");
            const auto passenger_order = static_cast<std::uint32_t>(passenger_order_wide);
            if (!type->unique_space_unit.empty()) {
                const auto* container = named_type(input, type->unique_space_unit);
                if (!container) return fail<void>("passenger unique container has no binding");
                const auto id = allocate(); if (!id) return fail<void>("passenger container allocator exhausted");
                append(*container, owner, marker, *id, true);
                for (auto& p : plan.placements) if (p.force != *id && p.creation_order >= passenger_order) ++p.creation_order;
                plan.placements.back().creation_order = passenger_order;
                ++passenger_counts[rider.transport];
                rider.force.carrier = *id;
            } else if (type->attach_to_flagship && flagships[owner].second) rider.force.carrier = flagships[owner].second;
            if (rider.force.carrier == rider.transport) stowed.insert(rider.transport);
            plan.riders.push_back(rider);
        }
        if (std::any_of(plan.conflict.forces.begin(), plan.conflict.forces.end(), [&](const auto& f) { return f.id == rider.force.id; }))
            return fail<void>("passenger identity already exists in the flattened roster");
        plan.conflict.forces.push_back(rider.force);
        for (auto member : rider.member_forces) {
            if (!member.id || member.id >= first_free || member.id == record.id || !type_of(input, member.type)
                || member.owner != rider.force.owner || !member.carrier
                || std::any_of(plan.conflict.forces.begin(), plan.conflict.forces.end(), [&](const auto& f) { return f.id == member.id; }))
                return fail<void>("invalid nested passenger identity or binding");
            member.role = rider.force.role;
            plan.conflict.forces.push_back(member);
        }
    }
    for (auto& force : plan.conflict.forces) if (force.role == ForceRole::deployed
        && type_of(input, force.type)->transport && !stowed.contains(force.id)) {
        force.role = ForceRole::retained; // WGT-21: removal without galactic death, never a reserve offer.
        std::erase_if(plan.placements, [&](const auto& p) { return p.force == force.id; });
    }
    return core::Result<void>::success();
}

core::Result<void> SpaceEntryPreparation::finalize_forces() {
    for (auto& force : plan.conflict.forces) {
        if (force.role == ForceRole::rider || force.carrier) continue; // passenger type is its contained identity
        const auto* type = type_of(input, force.type);
        if (!type) return fail<void>("missing final tactical type binding");
        force.tactical_type = battle::type_id(type->tactical);
        force.purchase_type = type->purchase_type;
        if (const auto unique = reserve_unique_arrival.find(force.id); unique != reserve_unique_arrival.end())
            force.tactical_type = unique->second;
    }
    // WGT-113/114: allocate child-only objects in the final creation sequence,
    // including unique passenger ships created inside their transport entry.
    auto ordered = plan.placements;
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.creation_order < b.creation_order; });
    std::map<sim::EntityId, sim::EntityId> remap;
    auto next = first_free;
    for (const auto& p : ordered) if (p.force >= first_free) remap.emplace(p.force, next++);
    const auto translated = [&](sim::EntityId id) { const auto at = remap.find(id); return at == remap.end() ? id : at->second; };
    for (auto& force : plan.conflict.forces) { force.id = translated(force.id); force.carrier = translated(force.carrier); }
    for (auto& p : plan.placements) p.force = translated(p.force);
    for (auto& pose : plan.fixed_poses) pose.first = translated(pose.first);
    for (auto& rider : plan.riders) rider.force.carrier = translated(rider.force.carrier);
    plan.conflict.station = translated(plan.conflict.station);
    plan.conflict.superweapon = translated(plan.conflict.superweapon);
    // Modifier IDs begin after this reserved source/placement boundary. Parents
    // and carriers must already name reserved persistent or temporary identities.
    if (std::any_of(plan.conflict.forces.begin(), plan.conflict.forces.end(), [&](const auto& force) {
        return force.id >= plan.first_free || force.parent >= plan.first_free || force.carrier >= plan.first_free;
    }) || std::any_of(plan.placements.begin(), plan.placements.end(), [&](const auto& placement) { return placement.force >= plan.first_free; }))
        return fail<void>("force, parent, carrier or placement exceeds the reserved scene boundary");
    std::sort(plan.conflict.forces.begin(), plan.conflict.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    plan.conflict.structure_markers = plan.structure_markers;
    std::sort(plan.conflict.structure_markers.begin(), plan.conflict.structure_markers.end());
    return core::Result<void>::success();
}

core::Result<void> SpaceEntryPreparation::bind_scene_owners() {
    // WGT-123: only scene owners need a relation-class label. Unused galactic
    // players do not become tactical sides; neutral scenery retains its binding.
    std::set<gc::PlayerId> active{record.invader, record.defender};
    std::set<gc::PlayerId> legacy_map_owners;
    for (const auto& force : plan.conflict.forces) active.insert(force.owner);
    const auto neutral = [&](gc::PlayerId owner) {
        const auto side = sides.find(owner);
        if (side == sides.end()) return false;
        const auto faction = std::find_if(input.map.factions.begin(), input.map.factions.end(), [&](const auto& f) {
            return folded(f.name) == folded(side->second->faction);
        });
        return faction != input.map.factions.end() && faction->neutral;
    };
    for (const auto& [owner, side] : sides) { (void)side; if (neutral(owner)) active.insert(owner); }
    // WST-120: a story battle (a mission plot that is not a corruption mission) carries every campaign player whose faction
    // is playable, so its script and map find them, and the map objects of every side's faction stay.
    const bool story_battle = !record.story_plot.empty() && !record.corruption_mission;
    if (story_battle) for (const auto& [owner, side] : sides) {
        const auto faction = std::find_if(input.map.factions.begin(), input.map.factions.end(), [&](const auto& f) {
            return folded(f.name) == folded(side->faction);
        });
        if (faction != input.map.factions.end() && faction->playable) active.insert(owner);
    }
    // WGT-121: an admitted authored structure needs its original owner binding
    // before the shared map builder can resolve ownership by faction.
    for (const auto& placement : input.map.placements) {
        if ((!skirmish::is_map_object_placement(placement) && placement.map_load_spawns.empty()) || !placement.owner_index || *placement.owner_index < 0
            || static_cast<std::size_t>(*placement.owner_index) >= input.map.factions.size()
            || static_cast<std::int64_t>(placement.enable_at_level) > static_cast<std::int64_t>(record.station_level)) continue;
        const auto& faction = input.map.factions[static_cast<std::size_t>(*placement.owner_index)];
        if (faction.neutral) continue;
        const auto owner = std::find_if(sides.begin(), sides.end(), [&](const auto& row) {
            return folded(row.second->faction) == folded(faction.name);
        });
        const bool always = story_battle || !placement.branched_discardable || !faction.can_control_planets || placement.marker_behavior;
        // The shared map path owns unbound factions: it may create a phantom
        // nonplayable owner, use neutral scenery ownership, or remove the object.
        if (owner == sides.end()) continue;
        if (always || owner->first == record.defender
            || (owner->first == record.invader && (placement.loads_when_faction_present || record.corruption_mission))) {
            if (!active.contains(owner->first) && !faction.playable && faction.multiplayer_player) legacy_map_owners.insert(owner->first);
            active.insert(owner->first);
        }
    }
    for (const auto& retained : record.upgrades) {
        const auto type = std::find_if(input.map.tables->units.begin(), input.map.tables->units.end(), [&](const auto& t) {
            return battle::type_id(t.id) == retained.type;
        });
        if (type != input.map.tables->units.end() && type->production.upgrade_object) {
            active.insert(retained.owner); legacy_map_owners.erase(retained.owner);
        }
    }
    // WGT-84: the owner of a record that one of the map's pads finds. It never refuses the battle: an owner whose relations do
    // not fit stays out, and the record waits.
    for (const auto& row : input.built_structures) {
        if (!sides.contains(row.owner) || active.contains(row.owner)) continue;
        if (std::any_of(input.map.placements.begin(), input.map.placements.end(), [&](const auto& placement) {
                const auto* type = placement.position && row.stands_at(*placement.position) ? input.map.tables->find(placement.type) : nullptr;
                return type && type->build_pad;
            })) {
            active.insert(row.owner); legacy_map_owners.insert(row.owner);
        }
    }
    for (const auto& player : input.upgrade_players) for (const auto& name : player.planet) {
        const auto* type = input.map.tables->find(name);
        if (!type || !type->production.upgrade_object) continue;
        std::string affiliations = type->affiliation;
        std::replace(affiliations.begin(), affiliations.end(), ',', ' ');
        std::replace(affiliations.begin(), affiliations.end(), ';', ' ');
        std::istringstream stream(affiliations); std::string faction;
        while (stream >> faction) if (folded(faction) == folded(player.faction)) {
            active.insert(player.player); legacy_map_owners.erase(player.player); break;
        }
    }
    const auto bind = [&]() -> core::Result<std::vector<skirmish::LobbySlot>> {
        for (const auto owner : active) if (!sides.contains(owner))
            return fail<std::vector<skirmish::LobbySlot>>("WGT-123 relationship seam: scene owner has no faction binding");
        if (active.size() > 2 && input.relations.empty())
            return fail<std::vector<skirmish::LobbySlot>>("WGT-123 relationship seam: complete scene-owner relationships are required");
        std::map<std::pair<gc::PlayerId, gc::PlayerId>, const SpaceEntryRelation*> relations;
        for (const auto& relation : input.relations) {
            if (!relations.emplace(std::pair{relation.player, relation.other}, &relation).second)
                return fail<std::vector<skirmish::LobbySlot>>("WGT-123 relationship seam: duplicate directed relationship");
        }
        std::map<gc::PlayerId, gc::PlayerId> roots;
        for (const auto owner : active) roots.emplace(owner, owner);
        const auto root = [&](gc::PlayerId owner) { while (roots.at(owner) != owner) owner = roots.at(owner); return owner; };
        const auto combatant_pair = [&](gc::PlayerId a, gc::PlayerId b) {
            return a != b && (a == record.invader || a == record.defender) && (b == record.invader || b == record.defender);
        };
        for (const auto a : active) for (const auto b : active) {
            // WGT-123 qualifies new owners. The admitted combatant pair retains its
            // existing opposing-side contract; directed combatant relations are a
            // separate tactical-model seam, not a new entry refusal.
            if (input.relations.empty() || combatant_pair(a, b)) continue;
            const auto relation = relations.find({a, b});
            if (relation == relations.end())
                return fail<std::vector<skirmish::LobbySlot>>("WGT-123 relationship seam: missing directed scene-owner relationship");
            // Only a mutual alliance can share vision. A one-way stance is stored separately.
            const auto reverse = relations.find({b, a});
            if (relation->second->allied && reverse != relations.end() && reverse->second->allied && !neutral(a) && !neutral(b)) {
                const auto x = root(a), y = root(b);
                if ((x == root(record.invader) && y == root(record.defender))
                    || (y == root(record.invader) && x == root(record.defender))) continue;
                roots.at(std::max(x, y)) = std::min(x, y);
            }
        }
        const auto seated = [&](gc::PlayerId owner) {
            return owner == record.invader || owner == record.defender || (story_battle && sides.at(owner)->human);
        };
        std::map<gc::PlayerId, tt::TeamId> labels{{root(record.invader), 0U}, {root(record.defender), 1U}};
        tt::TeamId next_label = 2;
        for (const auto owner : active) if (!labels.contains(root(owner))) labels.emplace(root(owner), next_label++);
        for (const auto a : active) for (const auto b : active) {
            if (input.relations.empty() || combatant_pair(a, b)) continue;
            // Keep the map-only fallback and the two-seat contract. Required background
            // owners no longer need a directed relation to fit a symmetric team label.
            if (!legacy_map_owners.contains(a) && !legacy_map_owners.contains(b) && (!seated(a) || !seated(b))) continue;
            const auto& relation = *relations.at({a, b});
            const bool allied = a == b || (!neutral(a) && !neutral(b) && labels.at(root(a)) == labels.at(root(b)));
            const bool enemy = !neutral(a) && !neutral(b) && labels.at(root(a)) != labels.at(root(b));
            if (relation.allied != allied || relation.enemy != enemy)
                return fail<std::vector<skirmish::LobbySlot>>("WGT-123 relationship seam: directed allied/enemy/neutral graph is not representable");
        }
        std::vector<skirmish::LobbySlot> slots;
        for (const auto owner : active) {
            const auto& side = *sides.at(owner);
            // WST-120: in a story battle the human plays even as neither side (their own faction, their own relations).
            slots.push_back({owner, side.faction, labels.at(root(owner)),
                side.human && (story_battle || owner == record.invader || owner == record.defender), {}});
        }
        return core::Result<std::vector<skirmish::LobbySlot>>::success(std::move(slots));
    };
    auto binding = bind();
    if (!binding && !legacy_map_owners.empty()) {
        // Map-only NPCs retain the shared phantom path when their graph cannot
        // be projected. Required modifier/galactic owners never use this fallback.
        for (const auto owner : legacy_map_owners) active.erase(owner);
        binding = bind();
    }
    if (!binding) return core::Result<void>::failure(binding.error());
    plan.fixture.slots = std::move(binding).value();
    return core::Result<void>::success();
}

// SSU-11: resolve stand-ins just as on battle return. A live row is authoritative
// even when neither flag is set. Only pairs absent from the galaxy use faction data.
std::vector<tt::CampaignRelations> starting_relations(const tt::TacticalSetup& setup, const SpaceEntryInputs& input) {
    static_assert(tt::max_players <= 64);
    std::map<gc::PlayerId, std::string> names;
    for (const auto& side : input.sides) names.emplace(side.player, side.faction);
    std::map<std::pair<gc::PlayerId, gc::PlayerId>, const SpaceEntryRelation*> live;
    for (const auto& row : input.relations) live.emplace(std::pair{row.player, row.other}, &row);

    std::vector<tt::CampaignRelations> rows;
    std::vector<gc::PlayerId> owners;
    std::vector<const skirmish::StartFaction*> factions;
    for (const auto& player : setup.players) {
        const auto faction = std::find_if(input.map.factions.begin(), input.map.factions.end(), [&](const auto& entry) {
            return battle::faction_id(entry.name) == player.faction_id;
        });
        factions.push_back(faction == input.map.factions.end() ? nullptr : &*faction);
        owners.push_back(campaign_owner(player, names, [](auto) { return true; }));
        rows.push_back({std::uint64_t{1} << rows.size()});
    }
    for (std::size_t i = 0; i < rows.size(); ++i) for (std::size_t j = 0; j < rows.size(); ++j) {
        const auto& from = setup.players[i];
        const auto& to = setup.players[j];
        if (i == j || (from.commandable() && to.commandable()) || !factions[i] || !factions[j]
            || factions[i]->neutral || factions[j]->neutral) continue;
        bool ally{}, enemy{};
        if (const auto row = live.find({owners[i], owners[j]}); row != live.end()) {
            ally = row->second->allied;
            enemy = row->second->enemy;
        } else {
            if (!factions[i]->relations) continue;
            const auto names_target = [&](const auto& list) {
                return std::any_of(list.begin(), list.end(), [&](const auto& name) {
                    return battle::faction_id(name) == to.faction_id;
                });
            };
            enemy = names_target(factions[i]->relations->enemies);
            ally = factions[i] == factions[j] || names_target(factions[i]->relations->allies);
        }
        rows[i].defined |= rows[j].bit;
        if (enemy) rows[i].enemies |= rows[j].bit;
        else if (ally) rows[i].allies |= rows[j].bit;
    }
    // A plot can attach at battle start, after the campaign rules have been bound.
    // Keep the full set in entry content until the story choice is final.
    return rows;
}

} // namespace

units::UnitType flagship_rating_source(const units::UnitType& source) {
    auto rated = source;
    if (!rated.hull) {
        // Debug-build object type default maximum health: 100 before any data is read (WGT-119).
        rated.hull = Fixed::from_raw(100 * Fixed::scale);
    }
    return rated;
}

Fixed flagship_shield_rating(const units::UnitType& rated) {
    return rated.shielded && rated.shield_points && rated.shield_points->raw() > 0 ? *rated.shield_points : Fixed{};
}

core::Result<SpaceEntryPlan> prepare_space_entry(const ConflictRecord& record,
    const SpaceEntryInputs& input, sim::EntityId first_free, std::uint64_t session_seed) {
    SpaceEntryPreparation preparation(record, input, first_free, session_seed);
    if (auto phase = preparation.validate_and_select_markers(); !phase)
        return core::Result<SpaceEntryPlan>::failure(phase.error());
    if (auto phase = preparation.place_station_and_structures(); !phase)
        return core::Result<SpaceEntryPlan>::failure(phase.error());
    if (auto phase = preparation.select_initial_forces(); !phase)
        return core::Result<SpaceEntryPlan>::failure(phase.error());
    if (auto phase = preparation.deploy_initial_forces(); !phase)
        return core::Result<SpaceEntryPlan>::failure(phase.error());
    if (auto phase = preparation.order_reinforcements(); !phase)
        return core::Result<SpaceEntryPlan>::failure(phase.error());
    if (auto phase = preparation.attach_passengers(); !phase)
        return core::Result<SpaceEntryPlan>::failure(phase.error());
    if (auto phase = preparation.finalize_forces(); !phase)
        return core::Result<SpaceEntryPlan>::failure(phase.error());
    if (auto phase = preparation.bind_scene_owners(); !phase)
        return core::Result<SpaceEntryPlan>::failure(phase.error());
    return core::Result<SpaceEntryPlan>::success(std::move(preparation.plan));
}

namespace {
// One bounded scene transaction; arithmetic errors are retained until its ordered commit.
struct SceneMath {
    std::optional<core::Diagnostic> error;
    template<class T> T take(core::Result<T> value) {
        if (value) return std::move(value).value();
        if (!error) error = value.error();
        return {};
    }
    Fixed number(std::int64_t n) { return take(Fixed::from_integer(n)); }
    Fixed add(Fixed a, Fixed b) { return take(sim::math::add(a, b)); }
    Fixed sub(Fixed a, Fixed b) { return take(sim::math::subtract(a, b)); }
    Fixed mul(Fixed a, Fixed b) { return take(sim::math::multiply(a, b)); }
    Fixed div(Fixed a, Fixed b) { return take(sim::math::divide(a, b)); }
    Fixed half(Fixed a) { return Fixed::from_raw(a.raw() / 2); }
};
core::Result<void> position_tactical_super_weapons(std::vector<battle::StartUnit>& staged,
    const SpaceEntryInputs& input, const SpaceEntryPlan& plan, SceneMath& math) {
    using Result = core::Result<void>;
    const auto find = [&](sim::EntityId id) -> battle::StartUnit* {
        const auto at = std::find_if(staged.begin(), staged.end(), [id](const auto& u) { return u.state.entity_id == id; });
        return at == staged.end() ? nullptr : &*at;
    };
    // TSW-01: a tactical super weapon is repositioned once, at its first service, from the nearest enemy-owned
    // target, wherever formation put it; the defending player's one stands at its attack distance.
    {
        for (const auto& placement : plan.placements) {
            const auto force = std::find_if(plan.conflict.forces.begin(), plan.conflict.forces.end(), [&](const auto& f) { return f.id == placement.force; });
            auto* object = force == plan.conflict.forces.end() ? nullptr : find(force->id);
            const auto* type = object ? input.map.tables->find(object->type) : nullptr;
            if (!type || !type->tactical_super_weapon) continue;
            const auto side = std::find_if(input.sides.begin(), input.sides.end(), [&](const auto& s) { return s.player == force->owner; });
            const auto targets = battle::tactical_super_weapon_targets(plan.map.placements, side == input.sides.end() ? std::string_view{} : std::string_view{side->faction});
            if (!targets) return Result::failure(targets.error());
            const auto started = battle::tactical_super_weapon_start(*type->tactical_super_weapon, object->state.position,
                targets.value(), force->owner == plan.conflict.defender);
            if (!started) return Result::failure(started.error());
            object->state.position = started.value().position;
            object->state.rotation = math.take(tt::yaw_rotation(started.value().yaw_degrees));
            object->yaw_degrees = started.value().yaw_degrees;
        }
    }
    return Result::success();
}

}
namespace {
// EGT-S3-Q01 (debug build): Ship_Class is read by a case-insensitive scan of eleven words; the land words share the
// space values (infantry = fighter, tank = frigate, artillery = transport, walker = capital). Any other word, and an
// empty one, leaves the class unset. Returns the form-up class name, or empty for an unset class.
std::string_view ship_group(const std::string& word) {
    const auto name = folded(word);
    if (name == "FIGHTER" || name == "INFANTRY") return "FIGHTER";
    if (name == "BOMBER") return "BOMBER";
    if (name == "TRANSPORT" || name == "ARTILLERY") return "TRANSPORT";
    if (name == "CORVETTE") return "CORVETTE";
    if (name == "FRIGATE" || name == "TANK") return "FRIGATE";
    if (name == "CAPITAL" || name == "WALKER") return "CAPITAL";
    if (name == "SUPER") return "SUPER";
    return {};
}
} // namespace

core::Result<SpaceFormationResult> form_space_entry(battle::BattleStart& scene,
    const SpaceEntryInputs& input, const SpaceEntryPlan& plan, std::optional<Vec3> invader_target) {
    using Result = core::Result<SpaceFormationResult>;
    SpaceFormationResult result;
    const auto add_note = [&result](std::string note) {
        if (std::find(result.notes.begin(), result.notes.end(), note) == result.notes.end()) result.notes.push_back(std::move(note));
    };
    SceneMath math;
    auto staged = scene.units;
    const auto find = [&](sim::EntityId id) -> battle::StartUnit* {
        const auto at = std::find_if(staged.begin(), staged.end(), [id](const auto& u) { return u.state.entity_id == id; });
        return at == staged.end() ? nullptr : &*at;
    };
    const auto extent = [&](const units::UnitType& type, sim::math::Quat rotation) {
        // WGT-46 / EGT-S3-Q03: collision model box, transformed by the current pose.
        const auto box = type.collision.value_or(units::CollisionBounds{{math.number(-1), math.number(-1), math.number(-1)}, {math.number(1), math.number(1), math.number(1)}});
        const auto scale = type.scale_factor.value_or(math.number(1));
        const Vec3 local{math.mul(math.half(math.sub(box.max.x, box.min.x)),scale),
            math.mul(math.half(math.sub(box.max.y, box.min.y)),scale),
            math.mul(math.half(math.sub(box.max.z, box.min.z)),scale)};
        const auto frame=math.take(sim::math::to_matrix(rotation,{}));
        const auto absolute=[&](Fixed value){return value < Fixed{} ? math.take(sim::math::negate(value)) : value;};
        const auto dimension=[&](unsigned axis){return math.add(math.add(math.mul(absolute(frame.rows[axis][0]),local.x),math.mul(absolute(frame.rows[axis][1]),local.y)),math.mul(absolute(frame.rows[axis][2]),local.z));};
        return Vec3{dimension(0),dimension(1),{}};
    };
    const auto bounds = [&](const auto& objects) {
        Vec3 maximum;
        for (const auto* object : objects) {
            const auto* type = input.map.tables->find(object->type);
            if (!type) { if (!math.error) math.error = fail<void>("formation type absent").error(); continue; }
            auto box = extent(*type,object->state.rotation);
            if (type->kind == units::UnitKind::squadron) {
                Vec3 low,high;
                const auto team=std::find_if(scene.setup.squadrons.begin(),scene.setup.squadrons.end(),[&](const auto& binding){return binding.container==object->state.entity_id;});
                for (std::size_t i=0; i<type->members.size(); ++i) {
                    const auto& member=type->members[i]; const auto* craft=input.map.tables->find(member.craft);
                    if (!craft) { add_note("space entry: " + type->id + " names a squadron craft that is not loaded; its bounds leave it out"); continue; }
                    const auto* live=team!=scene.setup.squadrons.end() && i<team->members.size() ? find(team->members[i]) : nullptr;
                    const auto member_box=extent(*craft,live?live->state.rotation:object->state.rotation);
                    const auto offset=member.offset.value_or(Vec3{});
                    low.x=std::min(low.x,math.sub(offset.x,member_box.x)); high.x=std::max(high.x,math.add(offset.x,member_box.x));
                    low.y=std::min(low.y,math.sub(offset.y,member_box.y)); high.y=std::max(high.y,math.add(offset.y,member_box.y));
                }
                box={math.half(math.sub(high.x,low.x)),math.half(math.sub(high.y,low.y)),{}};
            }
            maximum.x = std::max(maximum.x, box.x); maximum.y = std::max(maximum.y, box.y);
        }
        return Vec3{math.mul(maximum.y, math.number(2)), math.mul(maximum.x, math.number(2)), {}};
    };
    bool attacker{};
    std::set<sim::EntityId> registered;
    for (const auto& marker : plan.map.placements) {
        if (!marker.marker || !marker.position || !marker.orientation_degrees) continue;
        std::array<std::vector<battle::StartUnit*>, 6> buckets; // capital, medium, empty screen, small, transports, super
        auto placements = plan.placements;
        std::stable_sort(placements.begin(), placements.end(), [](const auto& a, const auto& b) { return a.creation_order < b.creation_order; });
        for (const auto& placement : placements) {
            if (placement.marker != marker.record) continue;
            const auto force = std::find_if(plan.conflict.forces.begin(), plan.conflict.forces.end(), [&](const auto& f) { return f.id == placement.force; });
            if (force == plan.conflict.forces.end() || force->id == plan.conflict.station || force->role == ForceRole::orbital
                || force->role == ForceRole::retained
                || std::any_of(plan.fixed_poses.begin(), plan.fixed_poses.end(), [&](const auto& pose) { return pose.first == force->id; })) continue;
            auto* object = find(force->id); if (!object || !registered.insert(force->id).second) continue;
            const auto* binding = type_of(input, force->type); const auto* type = input.map.tables->find(object->type);
            if (!binding || !type) return fail<SpaceFormationResult>("formation registration is unbound");
            // WGT-20: form-up never registers a superweapon of the roster. Without a Death Star marker it keeps the free space
            // it was created in at its side's marker; with one, the marker's zero spacing below puts it exactly on it. A
            // passenger's own ship (WGT-21) and a squadron register whatever their category.
            const bool superweapon = binding->superweapon && !binding->squadron
                && (force->role == ForceRole::deployed || placement.escort_object);
            if (superweapon && folded(marker.type) != folded(death_star_marker)) continue;
            // The prebattle cinematic is about who attacks, not about the class (#6075). The debug build's
            // formation pass (WGT-23) runs its cinematic step over every registered fleet member, whatever class it
            // has: an object with no valid class only misses the bucket switch.
            attacker |= force->owner == plan.conflict.invader;
            const auto* leader = type;
            if (type->kind == units::UnitKind::squadron && !type->members.empty()) leader = input.map.tables->find(type->members.front().craft);
            if (!leader) {
                // A squadron naming a craft that did not load: it has no leader to class it, so it joins no bucket.
                add_note("space entry: " + type->id + " names a squadron craft that is not loaded; form-up does not move it");
                continue;
            }
            const auto ship_class = ship_group(leader->campaign_ship_class);
            if (ship_class.empty()) {
                // EGT-S3-Q01 (debug build): a Ship_Class word outside the table leaves the class unset; form-up gives an
                // unset class no bucket, so the object keeps the pose it was created with.
                add_note("space entry: " + leader->id + " has Ship_Class '" + leader->campaign_ship_class
                    + "', which is not a ship class word; form-up does not move it");
                continue;
            }
            const auto bucket = ship_class == "SUPER" ? 5U : ship_class == "TRANSPORT" ? 4U
                : ship_class == "CAPITAL" ? 0U
                : ship_class == "FIGHTER" || ship_class == "BOMBER" ? 3U : 1U;
            buckets[bucket].push_back(object);
            // OA-01: every classed form-up member of the attacker arrives by hyperspace, but not a super weapon.
            if (force->owner == plan.conflict.invader && !superweapon)
                result.arriving.push_back(object->state.entity_id);
        }
        auto& small = buckets[3];
        // WGT-45: balanced interleave, retaining registration order within each kind.
        std::vector<battle::StartUnit*> fighters, bombers;
        for (auto* object : small) {
            const auto* type = input.map.tables->find(object->type);
            if (type->kind == units::UnitKind::squadron && !type->members.empty()) type = input.map.tables->find(type->members.front().craft);
            (ship_group(type->campaign_ship_class) == "FIGHTER" ? fighters : bombers).push_back(object);
        }
        if (!fighters.empty() && !bombers.empty()) {
            small.clear();
            std::size_t fighter{}, bomber{};
            const auto pairs = [&](std::size_t count) { for (std::size_t i=0; i<count; ++i) { small.push_back(bombers[bomber++]); small.push_back(fighters[fighter++]); } };
            if (bombers.size() > fighters.size()) {
                const auto leading = (bombers.size()-fighters.size())/2;
                while (bomber < leading) small.push_back(bombers[bomber++]);
                pairs(fighters.size());
                while (bomber < bombers.size()) small.push_back(bombers[bomber++]);
            } else {
                pairs(bombers.size()/2);
                for (std::size_t i=0; i<fighters.size()-bombers.size(); ++i) small.push_back(fighters[fighter++]);
                pairs(bombers.size()-bomber);
            }
        }
        const auto yaw = marker.orientation_degrees->z;
        const auto basis = sim::math::sin_cos_turn(math.div(math.add(yaw, math.number(270)), math.number(360)));
        const auto facing = math.take(tt::yaw_rotation(yaw));
        const auto place = [&](battle::StartUnit& object, Fixed x, Fixed y) {
            object.state.position.x = math.add(marker.position->x, math.sub(math.mul(x, basis.cosine), math.mul(y, basis.sine)));
            object.state.position.y = math.add(marker.position->y, math.add(math.mul(x, basis.sine), math.mul(y, basis.cosine)));
            object.state.rotation = facing; object.state.order = {}; object.yaw_degrees = yaw;
            const auto team = std::find_if(scene.setup.squadrons.begin(), scene.setup.squadrons.end(), [&](const auto& s) { return s.container == object.state.entity_id; });
            const auto* type = input.map.tables->find(object.type);
            if (team == scene.setup.squadrons.end() || !type) return;
            const auto rotation = sim::math::sin_cos_turn(math.div(yaw, math.number(360)));
            for (std::size_t i = 0; i < team->members.size() && i < type->members.size(); ++i) if (auto* craft = find(team->members[i])) {
                const auto offset = type->members[i].offset.value_or(Vec3{});
                craft->state.position.x = math.add(object.state.position.x, math.sub(math.mul(offset.x, rotation.cosine), math.mul(offset.y, rotation.sine)));
                craft->state.position.y = math.add(object.state.position.y, math.add(math.mul(offset.x, rotation.sine), math.mul(offset.y, rotation.cosine)));
                craft->state.rotation = facing; craft->state.order = {}; craft->yaw_degrees = yaw;
            }
        };
        const auto grid = [&](auto& objects, bool zero) {
            Vec3 footprint; if (objects.empty()) return footprint;
            auto spacing = bounds(objects); if (zero) spacing = {};
            const auto n = objects.size(); const std::size_t rows = n <= 2 ? 1 : n <= 6 ? 2 : n <= 9 ? 3 : n <= 16 ? 4 : n <= 25 ? 5 : 6;
            std::array<std::size_t, 6> counts{}; std::fill_n(counts.begin(), rows, n / rows);
            static constexpr int extras[6][5][5] = {
                {{0},{0},{0},{0},{0}}, {{0},{0},{0},{0},{0}}, {{1},{0,2},{0},{0},{0}},
                {{0},{0,2},{0,1,2},{0},{0}}, {{0},{1,3},{0,2,4},{0,1,2,3},{0}},
                {{0},{2,3},{1,3,5},{1,2,3,4},{0,1,2,3,4}}};
            const auto remainder = n % rows;
            if (remainder) for (std::size_t i = 0; i < remainder; ++i) ++counts[static_cast<std::size_t>(extras[rows-1][remainder-1][i])];
            Fixed shift{}; bool toggle{}; std::size_t index{}, previous{};
            auto depth = math.half(math.mul(math.number(static_cast<std::int64_t>(rows - 1)), spacing.y));
            for (std::size_t row = 0; row < rows; ++row) {
                if (row && counts[row] == previous) { if (!toggle) shift = math.add(shift, spacing.x); toggle = !toggle; }
                else if (toggle) { shift = math.sub(shift, spacing.x); toggle = false; }
                const auto start = math.sub(math.half(shift), math.half(math.mul(math.number(static_cast<std::int64_t>(counts[row] - 1)), spacing.x)));
                for (std::size_t col = 0; col < counts[row]; ++col) place(*objects[index++], math.add(start, math.mul(math.number(static_cast<std::int64_t>(col)), spacing.x)), depth);
                depth = math.sub(depth, spacing.y); previous = counts[row];
            }
            const auto columns = *std::max_element(counts.begin(), counts.begin() + static_cast<std::ptrdiff_t>(rows));
            footprint.x = columns == 1 ? math.half(spacing.x) : math.half(math.mul(math.number(static_cast<std::int64_t>(columns - 1)), spacing.x));
            footprint.y = footprint.x; return footprint;
        };
        grid(buckets[5], true);
        std::size_t central{}; while (central < 4 && buckets[central].empty()) ++central;
        if (central == 4) { grid(buckets[4], false); continue; }
        const auto footprint = grid(buckets[central], false);
        auto radius = math.take(sim::math::length(footprint));
        for (std::size_t bucket = central + 1; bucket < 4; ++bucket) {
            auto& objects = buckets[bucket]; if (objects.empty()) continue;
            auto D = math.take(sim::math::length(bounds(objects)));
            if (D <= Fixed{}) {
                // Model bounds of zero size leave the ring capacity undefined (unverified in retail). Use one unit of
                // spacing so the ships are still placed, and say so.
                add_note("space entry: the formation ring has zero model bounds; it uses a spacing of one unit (unverified)");
                D = math.number(1);
            }
            const bool screen = bucket == central + 1;
            auto ring = math.add(radius, math.half(D)); auto capacity_radius = ring; std::size_t index{};
            while (index < objects.size()) {
                const auto numerator = screen ? std::max(math.mul(capacity_radius, math.take(Fixed::from_decimal("3.926991"))), math.mul(D, math.number(3)))
                    : std::max(math.mul(capacity_radius, math.number(2)), math.mul(D, math.number(2)));
                const auto capacity = math.div(numerator, screen ? math.half(D) : D).trunc_to_integer() + (screen ? 0 : 1);
                const auto count = std::min(objects.size() - index, static_cast<std::size_t>(std::max<std::int64_t>(1, capacity)));
                for (std::size_t i = 0; i < count; ++i) {
                    const auto angle = count == 1 ? math.number(90) : math.add(screen ? math.take(Fixed::from_decimal("337.5")) : math.number(25),
                        math.div(math.mul(math.number(static_cast<std::int64_t>(i)), screen ? math.number(225) : math.number(130)), math.number(static_cast<std::int64_t>(count - 1))));
                    const auto direction = sim::math::sin_cos_turn(math.div(angle, math.number(360)));
                    place(*objects[index++], math.mul(ring, direction.cosine), math.mul(ring, direction.sine));
                }
                ring = math.add(ring, D); capacity_radius = math.add(capacity_radius, screen ? math.half(D) : D);
            }
            radius = capacity_radius;
        }
        auto& transports = buckets[4];
        if (!transports.empty()) {
            const auto spacing = bounds(transports);
            const auto root = math.take(sim::math::sqrt(math.number(static_cast<std::int64_t>(transports.size()))));
            const auto columns = static_cast<std::size_t>(std::max<std::int64_t>(2,
                math.add(root, math.take(Fixed::from_decimal("0.99"))).trunc_to_integer()));
            std::size_t index{}; auto depth = math.sub(math.sub(Fixed{}, footprint.y), math.number(200));
            while (index < transports.size()) {
                const auto count = std::min(columns, transports.size() - index);
                const auto width = math.add(spacing.x, math.number(20));
                const auto start = math.take(sim::math::negate(math.half(math.mul(math.number(static_cast<std::int64_t>(count - 1)), width))));
                for (std::size_t col = 0; col < count; ++col) place(*transports[index++], math.add(start, math.mul(math.number(static_cast<std::int64_t>(col)), width)), depth);
                depth = math.sub(depth, math.add(spacing.y, math.number(20)));
            }
        }
    }
    auto positioned = position_tactical_super_weapons(staged, input, plan, math);
    if (!positioned) return Result::failure(positioned.error());
    // TSW-03/04: a battle with a tactical super weapon object carries the sim's target list and the conflict gate.
    if (std::any_of(staged.begin(), staged.end(), [&](const auto& unit) {
            const auto* type = input.map.tables->find(unit.type);
            return type != nullptr && type->tactical_super_weapon.has_value();
        })) {
        auto tsw = battle::tactical_super_weapon_setup(plan.map.placements);
        // WGT-100: the gate's planet facts come from the conflict record (the type's Planet_Is_Destroyable_By_TSW, absent =
        // destroyable, and the planet's destroyed flag), copied at entry.
        tsw.conflict = sim::tactical::TswConflictSetup{plan.conflict.defender, plan.conflict.planet_destroyable_by_tsw,
            plan.conflict.planet_destroyed};
        scene.setup.tsw = std::move(tsw);
    }
    if (math.error) return Result::failure(*math.error);
    scene.units = std::move(staged);
    std::sort(result.arriving.begin(), result.arriving.end());
    result.attacker_cinematic_admitted = attacker && invader_target.has_value();
    return Result::success(std::move(result));
}

std::vector<ReturnedUpgrade> space_entry_unbound_upgrades(const ConflictRecord& record, const units::UnitTables& tables) {
    std::vector<ReturnedUpgrade> unbound;
    for (const auto& retained : record.upgrades) {
        const auto type = std::find_if(tables.units.begin(), tables.units.end(), [&](const auto& row) { return battle::type_id(row.id) == retained.type; });
        if (type == tables.units.end() || !type->production.upgrade_object) unbound.push_back(retained);
    }
    return unbound;
}

core::Result<std::vector<tt::CampaignUpgrade>> space_entry_upgrades(const ConflictRecord& record,
    const SpaceEntryInputs& input, const SpaceEntryPlan& plan, battle::BattleStart& scene) {
    using Result = core::Result<std::vector<tt::CampaignUpgrade>>;
    std::vector<tt::CampaignUpgrade> result;
    const auto& tables = *input.map.tables;
    auto players = input.upgrade_players;
    if (players.empty()) for (const auto& side : input.sides) players.push_back({side.player, side.faction, true, {side.player}, {}, {}, {}});
    const auto affiliation = [&](const auto& type, const auto& player) {
        auto value = type.affiliation;
        for (auto& c : value) if (c == ',' || c == ';') c = ' ';
        std::istringstream stream(value); std::string token;
        while (stream >> token) if (folded(token) == folded(player.faction)) return true;
        return false;
    };
    const auto preforce = [&](const auto& unit) {
        return unit.role == battle::UnitRole::map_object || unit.role == battle::UnitRole::placed
            || unit.state.entity_id == plan.conflict.station
            || std::any_of(plan.fixed_poses.begin(), plan.fixed_poses.end(), [&](const auto& pose) { return pose.first == unit.state.entity_id; });
    };
    std::vector<battle::StartUnit> frozen;
    for (const auto& unit : scene.units) if (preforce(unit)) frozen.push_back(unit);
    std::vector<const battle::StartUnit*> existing;
    for (const auto& unit : frozen) existing.push_back(&unit);
    // Map load first, then prepared station/structure registration order, never ID sorting.
    std::stable_sort(existing.begin(), existing.end(), [&](const auto* a, const auto* b) {
        const auto order = [&](const auto* u) {
            if (u->role == battle::UnitRole::map_object) return std::pair{0U, u->record};
            if (u->role == battle::UnitRole::placed) return std::pair{1U, u->record};
            const auto at = std::find_if(plan.placements.begin(), plan.placements.end(), [&](const auto& p) { return p.force == u->state.entity_id; });
            return std::pair{2U, at == plan.placements.end() ? 0U : at->creation_order};
        };
        return order(a) < order(b);
    });
    for (const auto& retained : record.upgrades) {
        const auto type = std::find_if(tables.units.begin(), tables.units.end(), [&](const auto& row) { return battle::type_id(row.id) == retained.type; });
        // WGT-14, WGCH-163: an entry with no upgrade object in this layer (planetary corruption markers, a mod's
        // galactic-only upgrade) is not admitted and is never a reason to refuse the battle.
        if (type == tables.units.end() || !type->production.upgrade_object) continue;
        const auto owner = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.player == retained.owner; });
        if (owner == players.end()) return fail<std::vector<tt::CampaignUpgrade>>("retained upgrade owner is absent from player traversal");
        sim::EntityId holder{};
        for (const auto& candidate_player : players) {
            if (!candidate_player.playable || (candidate_player.player != owner->player
                && std::find(owner->allies.begin(), owner->allies.end(), candidate_player.player) == owner->allies.end())) continue;
            for (const auto* object : existing) {
                if (object->state.owner != candidate_player.player) continue;
                const auto* candidate = tables.find(object->type);
                if (!candidate) continue;
                if (std::any_of(candidate->production.buildable_campaign.begin(), candidate->production.buildable_campaign.end(), [&](const auto& group) {
                    return folded(group.faction) == folded(owner->faction) && std::any_of(group.types.begin(), group.types.end(), [&](const auto& name) { return folded(name) == folded(type->id); });
                })) { holder = object->state.entity_id; break; }
            }
            if (holder) break;
        }
        if (holder) result.push_back({retained.type, holder, retained.owner}); // no previous-holder preference
    }
    const auto origin = [&](const auto& type, const auto& owner) -> core::Result<void> {
        auto& next = *scene.setup.first_free_entity_id;
        if (next == std::numeric_limits<sim::EntityId>::max()) return fail<void>("upgrade allocator exhausted");
        if (std::none_of(scene.setup.players.begin(), scene.setup.players.end(), [&](const auto& p) { return p.player_id == owner.player; }))
            return fail<void>("origin upgrade owner needs an explicit scene player/team binding");
        battle::StartUnit unit;
        unit.state.entity_id = next++; unit.state.type_id = battle::type_id(type.id); unit.state.owner = owner.player;
        unit.type = type.id; unit.role = battle::UnitRole::map_object;
        unit.map_record = false; // presentation only: no map placement stands behind it (#8103)
        scene.units.push_back(unit);
        result.push_back({unit.state.type_id, unit.state.entity_id, owner.player});
        return core::Result<void>::success();
    };
    // WGT-117: invader before defender; first-level admission, all same-owner scene objects.
    for (const auto owner_id : {record.invader, record.defender}) {
        const auto owner = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.player == owner_id; });
        if (owner == players.end()) continue;
        for (const auto& name : owner->galaxy) {
            const auto* type = tables.find(name);
            if (!type) return fail<std::vector<tt::CampaignUpgrade>>("missing galaxy upgrade binding");
            if (!affiliation(*type, *owner) || std::any_of(owner->nonfirst_galaxy.begin(), owner->nonfirst_galaxy.end(), [&](const auto& name) { return folded(name) == folded(type->id); }) || std::any_of(tables.units.begin(), tables.units.end(), [&](const auto& previous) { return folded(previous.production.next_upgrade) == folded(type->id); })) continue;
            bool owned{}; std::set<std::string> visited;
            for (const auto* level = type; level && visited.insert(folded(level->id)).second;
                level = level->production.next_upgrade.empty() ? nullptr : tables.find(level->production.next_upgrade)) {
                const auto id = battle::type_id(level->id);
                owned |= std::any_of(existing.begin(), existing.end(), [&](const auto* u) { return u->state.owner == owner_id && u->state.type_id == id; });
                owned |= std::any_of(result.begin(), result.end(), [&](const auto& u) { return u.owner == owner_id && u.type == id; });
            }
            if (!owned) { auto added = origin(*type, *owner); if (!added) return Result::failure(added.error()); }
        }
    }
    // WGT-118: no first-level or ownership-chain deduplication, including duplicate entries.
    for (const auto& owner : players) for (const auto& name : owner.planet) {
        const auto* type = tables.find(name);
        if (!type) return fail<std::vector<tt::CampaignUpgrade>>("missing planet upgrade binding");
        if (!affiliation(*type, owner) || !type->production.upgrade_object) continue;
        auto added = origin(*type, owner); if (!added) return Result::failure(added.error());
    }
    std::sort(scene.units.begin(), scene.units.end(), [](const auto& a, const auto& b) { return a.state.entity_id < b.state.entity_id; });
    scene.setup.units.clear(); for (const auto& u : scene.units) scene.setup.units.push_back(u.state);
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return std::tuple{a.owner, a.holder, a.type} < std::tuple{b.owner, b.holder, b.type}; });
    return Result::success(std::move(result));
}

namespace {
// WGT-84: each build pad of the scene looks up its own X and Y in the planet's records; the first match gives the child's type
// and owner. The pad's owner, its build list and its attachment play no part, no other pad is tried, and a record that no pad
// finds stays as it is. The children get their final place once the pads' attachments are known (stand_pad_children).
core::Result<std::vector<tt::PadChild>> create_pad_children(battle::BattleStart& start, const SpaceEntryInputs& input) {
    using Result = core::Result<std::vector<tt::PadChild>>;
    std::vector<tt::PadChild> links;
    if (input.built_structures.empty()) return Result::success(std::move(links));
    const auto& tables = *input.map.tables;
    std::vector<battle::StartUnit> children;
    for (const auto& pad : start.units) {
        const auto* pad_type = tables.find(pad.type);
        if (!pad_type || !pad_type->build_pad) continue;
        // A pad the battle rules cannot bind (a capture point without its radius or time) holds nothing and refuses nothing.
        if (pad_type->capture_point ? !pad_type->capture_radius || !pad_type->capture_seconds : !tables.campaign_scene) continue;
        const auto row = std::find_if(input.built_structures.begin(), input.built_structures.end(),
            [&](const auto& candidate) { return candidate.stands_at(pad.state.position); });
        if (row == input.built_structures.end()) continue;
        const auto type = std::find_if(tables.units.begin(), tables.units.end(), [&](const auto& t) { return battle::type_id(t.id) == row->type; });
        // The link of a battle's setup is read back from the construction that makes this type.
        if (type == tables.units.end() || std::none_of(tables.units.begin(), tables.units.end(), [&](const auto& site) {
                return site.under_construction && site.production.build_time_seconds && folded(site.constructed_type) == folded(type->id);
            })) continue;
        // The owner has no place in this battle; a background player of the map may carry the same number.
        const auto side = std::find_if(input.sides.begin(), input.sides.end(), [&](const auto& s) { return s.player == row->owner; });
        if (side == input.sides.end() || std::none_of(start.setup.players.begin(), start.setup.players.end(), [&](const auto& p) {
                return p.player_id == side->player && p.faction_id == battle::faction_id(side->faction);
            })) continue;
        auto& next = *start.setup.first_free_entity_id;
        if (next == std::numeric_limits<sim::EntityId>::max()) return fail<std::vector<tt::PadChild>>("pad child allocator exhausted");
        battle::StartUnit child;
        child.state.entity_id = next++; child.state.type_id = row->type; child.state.owner = row->owner;
        child.state.position = pad.state.position; child.state.rotation = pad.state.rotation;
        child.type = type->id; child.role = battle::UnitRole::placed; child.yaw_degrees = pad.yaw_degrees;
        child.map_record = false; // no map placement stands behind it (#8103)
        links.push_back({pad.state.entity_id, child.state.entity_id});
        children.push_back(std::move(child));
    }
    start.units.insert(start.units.end(), std::make_move_iterator(children.begin()), std::make_move_iterator(children.end()));
    std::sort(start.units.begin(), start.units.end(), [](const auto& a, const auto& b) { return a.state.entity_id < b.state.entity_id; });
    return Result::success(std::move(links));
}
// The attachment without the rise of a construction finished in the battle (WBP-18).
core::Result<void> stand_pad_children(ConflictEntry& entry, const std::vector<tt::PadChild>& links) {
    if (links.empty()) return core::Result<void>::success();
    const auto unit_of = [&](const sim::EntityId id) {
        return std::find_if(entry.start.units.begin(), entry.start.units.end(), [&](const auto& unit) { return unit.state.entity_id == id; });
    };
    for (const auto& link : links) {
        const auto pad = unit_of(link.pad), child = unit_of(link.child);
        const auto* profile = entry.content.economy.pads.point(pad->state.type_id);
        if (!profile) return fail<void>("a build pad has no profile");
        const auto position = tt::pad_attachment_position(*profile, pad->state.position, pad->state.rotation);
        if (!position) return core::Result<void>::failure(position.error());
        child->state.position = position.value();
    }
    entry.start.setup.units.clear();
    for (const auto& unit : entry.start.units) entry.start.setup.units.push_back(unit.state);
    entry.conflict.tactical = entry.start.setup;
    return tt::validate_setup(entry.conflict.tactical);
}
} // namespace

core::Result<ConflictEntry> build_space_entry(const ConflictRecord& record, const SpaceEntryInputs& input,
    sim::EntityId first_free, std::uint64_t session_seed) {
    auto prepared = prepare_space_entry(record, input, first_free, session_seed);
    if (!prepared) return core::Result<ConflictEntry>::failure(prepared.error());
    const auto& plan = prepared.value();
    // WGT-113: map load -> station/structure registration -> retained, galaxy,
    // all-player planet modifiers -> defender/invader forces and escorts.
    // Both builds are pure scene DTO assembly; no child services run until staging.
    auto prefix = plan.conflict; prefix.superweapon = 0;
    const auto preforce = [&](sim::EntityId id) {
        return id == prefix.station || std::any_of(plan.fixed_poses.begin(), plan.fixed_poses.end(), [&](const auto& pose) { return pose.first == id; });
    };
    std::erase_if(prefix.forces, [&](const auto& force) { return !preforce(force.id); });
    std::vector<ForcePlacement> prefix_placements;
    for (const auto& placement : plan.placements) if (preforce(placement.force)) prefix_placements.push_back(placement);
    std::optional<gc_profile::Scope> phase; // #9742: diagnostic counters only
    phase.emplace(gc_profile::Phase::bld_prefix);
    // The content of both scene builds is discarded below (space_entry_content rebuilds it from the final setup).
    auto prefix_scene = build_conflict_entry(prefix, plan.fixture, plan.map, prefix_placements, plan.first_free, session_seed, false);
    if (!prefix_scene) return prefix_scene;
    phase.emplace(gc_profile::Phase::bld_upgrades);
    const auto modifier_first = *prefix_scene.value().start.setup.first_free_entity_id;
    auto upgrades = space_entry_upgrades(record, input, plan, prefix_scene.value().start);
    if (!upgrades) return core::Result<ConflictEntry>::failure(upgrades.error());
    const auto modifier_count = *prefix_scene.value().start.setup.first_free_entity_id - modifier_first;
    phase.emplace(gc_profile::Phase::bld_main);
    auto built = build_conflict_entry(plan.conflict, plan.fixture, plan.map, plan.placements, plan.first_free, session_seed, false);
    if (!built) return built;
    phase.emplace(gc_profile::Phase::bld_form);
    auto& entry = built.value();
    entry.scene_upgrades = std::move(upgrades).value();
    entry.notes = plan.notes;
    if (modifier_count) {
        const auto translate = [&](sim::EntityId id) { return id >= modifier_first ? id + modifier_count : id; };
        if (*entry.start.setup.first_free_entity_id > std::numeric_limits<sim::EntityId>::max() - modifier_count)
            return fail<ConflictEntry>("modifier/craft allocator exhausted");
        for (auto& unit : entry.start.units) unit.state.entity_id = translate(unit.state.entity_id);
        for (auto& squadron : entry.start.setup.squadrons) {
            squadron.container = translate(squadron.container);
            for (auto& member : squadron.members) member = translate(member);
            if (squadron.company) squadron.company = translate(squadron.company);
        }
        for (auto& launch : entry.start.launches) launch.spawner = translate(launch.spawner);
        for (const auto& modifier : prefix_scene.value().start.units)
            if (modifier.state.entity_id >= modifier_first) entry.start.units.push_back(modifier);
        *entry.start.setup.first_free_entity_id += modifier_count;
        std::sort(entry.start.units.begin(), entry.start.units.end(), [](const auto& a, const auto& b) { return a.state.entity_id < b.state.entity_id; });
    }
    for (auto& unit : entry.start.units) {
        const auto force = std::find_if(plan.conflict.forces.begin(), plan.conflict.forces.end(), [&](const auto& f) { return f.id == unit.state.entity_id; });
        if (force == plan.conflict.forces.end()) continue;
        const auto* type = type_of(input, force->type);
        const auto pose = std::find_if(plan.fixed_poses.begin(), plan.fixed_poses.end(), [&](const auto& p) { return p.first == unit.state.entity_id; });
        if (pose != plan.fixed_poses.end()) {
            const auto& source = pose->second;
            unit.state.position = *source.position;
            const auto* table = input.map.tables->find(type->tactical);
            // LZ-05: the marker or backdrop stands where the map puts it; only the created object's own height is added.
            const auto height = table->movement.layer_z_adjust.value_or(Fixed{});
            if (!sim::math::try_add(unit.state.position.z, height, unit.state.position.z))
                return fail<ConflictEntry>("fixed object height overflow");
            auto yaw = tt::yaw_rotation(source.orientation_degrees->z);
            auto pitch = tt::yaw_rotation(source.orientation_degrees->y);
            auto roll = tt::yaw_rotation(source.orientation_degrees->x);
            if (!yaw || !pitch || !roll) return fail<ConflictEntry>("fixed object facing invalid");
            auto facing = sim::math::compose(yaw.value(), {Fixed{}, pitch.value().z, Fixed{}, pitch.value().w});
            if (!facing) return core::Result<ConflictEntry>::failure(facing.error());
            facing = sim::math::compose(facing.value(), {roll.value().z, Fixed{}, Fixed{}, roll.value().w});
            if (!facing) return core::Result<ConflictEntry>::failure(facing.error());
            auto normalized = sim::math::normalize(facing.value());
            if (!normalized) return core::Result<ConflictEntry>::failure(normalized.error());
            unit.state.rotation = normalized.value();
            if (type->special_weapon) unit.role = battle::UnitRole::special_weapon;
        } else if (type->hover_offset && !type->squadron && force->id != plan.conflict.station) {
            const auto* table = input.map.tables->find(type->tactical);
            if (!sim::math::try_subtract(unit.state.position.z, table->movement.layer_z_adjust.value_or(Fixed{}), unit.state.position.z)
                || !sim::math::try_add(unit.state.position.z, *type->hover_offset, unit.state.position.z))
                return fail<ConflictEntry>("fleet hover offset overflow");
        }
    }
    for (const auto& rider : plan.riders) {
        const auto* type = type_of(input, rider.force.type);
        auto host = std::find_if(entry.start.units.begin(), entry.start.units.end(), [&](const auto& u) {
            return u.state.entity_id == rider.force.carrier;
        });
        if (host == entry.start.units.end()) return fail<ConflictEntry>("resolved rider carrier is absent");
        tt::CarriedObject carried;
        carried.entity_id = rider.force.id; carried.type_id = rider.force.tactical_type;
        carried.named_hero = type->named_hero; carried.generic_hero = type->generic_hero;
        carried.members = rider.members;
        if (!tt::contain_object(host->state, carried, false)) return fail<ConflictEntry>("rider attachment failed");
    }
    // WGT-112: all initial objects and deferred passengers exist before final form-up.
    auto formed = form_space_entry(entry.start, input, plan, input.invader_target);
    if (!formed) return core::Result<ConflictEntry>::failure(formed.error());
    entry.start.campaign_intro_admitted = formed.value().attacker_cinematic_admitted;
    // OA-02/05: the pre-battle cinematic mode: 1, or a linked battle's LINK_TACTICAL option 9 (a corruption mission
    // queues 0). 0 gives no arrival; 2 holds it for the story script.
    const std::uint8_t cinematic_mode = record.corruption_mission ? 0U
        : record.linked_mission_options.size() > 2 ? record.linked_mission_options[2] : 1U;
    if (input.in_game_cinematics && cinematic_mode != 0 && !formed.value().arriving.empty())
        entry.start.setup.opening_arrival = tt::OpeningArrivalSetup{formed.value().arriving,
            cinematic_mode == 2 && !record.story_plot.empty()};
    entry.notes.insert(entry.notes.end(), formed.value().notes.begin(), formed.value().notes.end());
    const auto pad_children = create_pad_children(entry.start, input);
    if (!pad_children) return core::Result<ConflictEntry>::failure(pad_children.error());
    entry.start.setup.story = record.tactical.story;
    entry.start.setup.units.clear();
    for (const auto& u : entry.start.units) entry.start.setup.units.push_back(u.state);
    entry.conflict.tactical = entry.start.setup;
    if (auto valid = tt::validate_setup(entry.conflict.tactical); !valid)
        return core::Result<ConflictEntry>::failure(valid.error());
    phase.emplace(gc_profile::Phase::bld_content);
    auto content = space_entry_content(entry.conflict.tactical, plan.map);
    if (!content) return core::Result<ConflictEntry>::failure(content.error());
    entry.content = std::move(content).value();
    entry.content.combat.campaign_relations = starting_relations(entry.conflict.tactical, input);
    if (auto standing = stand_pad_children(entry, pad_children.value()); !standing) return core::Result<ConflictEntry>::failure(standing.error());
    entry.controller_policy = record.tactical.controllers;
    phase.emplace(gc_profile::Phase::bld_arrivals);
    entry.start.arrivals = battle::plan_start_arrivals(entry.start, *input.map.tables, &entry.content.economy);
    return built;
}

core::Result<void> prepare_battle_controllers(tt::TacticalSetup& setup, const tt::TacticalContent& content) {
    if (!setup.controllers) return core::Result<void>::success();
    for (auto& unit : setup.units) {
        if (unit.control != tt::UnitControl::none) continue;
        const auto* combat = content.combat.find(unit.type_id);
        const auto* footprint = content.motion.footprint(unit.type_id);
        const bool mobile = content.motion.find(unit.type_id) || (footprint && footprint->locomotor)
            || content.motion.squadrons.find_squadron(unit.type_id) || content.motion.squadrons.find_craft(unit.type_id);
        const bool structure = (combat && (combat->star_base || combat->planetary_weapon))
            || (!mobile && std::any_of(content.economy.menus.begin(), content.economy.menus.end(),
                [&](const auto& menu) { return menu.station == unit.type_id; }))
            || (footprint && footprint->layer == tt::SpaceLayer::static_object && !footprint->locomotor);
        if (structure && std::any_of(setup.controllers->factions.begin(), setup.controllers->factions.end(),
            [&](const auto& faction) { return faction.player == unit.owner; }))
            unit.control = tt::UnitControl::shared_structure;
    }
    return tt::split_initial_controllers(setup, content.economy);
}

core::Result<tt::TacticalContent> space_entry_content(const tt::TacticalSetup& setup, const skirmish::StartInputs& inputs) {
    units::SpawnPolicy policy;
    policy.mode = units::SpawnPolicy::Mode::campaign;
    if (setup.campaign) for (const auto& owner : setup.campaign->players)
        policy.owners.push_back({owner.player, owner.start_tech});
    return conflict_entry_content(setup, inputs, policy);
}

} // namespace eawr::campaign
