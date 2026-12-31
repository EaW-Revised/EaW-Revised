#include "eawr/sim/galactic/fleet_intelligence.hpp"
#include "container_contents.hpp"

#include "observer_internal.hpp"

namespace eawr::sim::galactic {
namespace {
bool hero_known(const FleetDisplayType& type, const ObserverType& observer,
    const PlanetKnowledge& knowledge, bool allied) {
    if (allied || !type.hero) return true;
    // WGUI-74, the planet hero markers and hero tooltips only (fleet lists do not ask).
    // Categories are independent; force-sensitive permission is not
    // nested beneath the named-hero shortcut. Ordinary contents requires stealth
    // to be absent for each applicable category.
    const bool ordinary = knowledge.fleet_contents && !observer.stealth_object && !observer.stealth_hero;
    return (type.named_hero && (knowledge.major_stealth || ordinary))
        || (!type.named_hero && (knowledge.minor_stealth || ordinary))
        || (type.force_sensitive && (knowledge.force_sensitive || ordinary));
}
// WGUI-72 (#3079): the list groups by the UI's true type, the object's original
// type. A company in orbit is its transport member, whose actor record keeps the
// company as original type, so the card shows the company, not the transport.
// Without an actor record (standalone fixtures) the live member type stands.
TypeId true_type(const GalacticSnapshot& snapshot, const FleetMember& member) {
    const auto rows = snapshot.actor_records();
    const auto at = std::lower_bound(rows.begin(), rows.end(), member.id,
        [](const auto& row, auto key) { return row.id < key; });
    return at != rows.end() && at->id == member.id && at->original_type ? at->original_type : member.type;
}
// Flat sorted lookup tables replace the per-publication std::maps. Building one
// keeps the FIRST row of a duplicate key, as map::emplace did.
template<class Key, class Value> using FlatTable = std::vector<std::pair<Key, Value>>;
template<class Key, class Value> void seal(FlatTable<Key, Value>& table) {
    std::stable_sort(table.begin(), table.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    table.erase(std::unique(table.begin(), table.end(), [](const auto& a, const auto& b) { return a.first == b.first; }), table.end());
}
template<class Key, class Value> auto flat_find(const FlatTable<Key, Value>& table, const std::type_identity_t<Key>& key) {
    const auto at = std::lower_bound(table.begin(), table.end(), key, [](const auto& row, const std::type_identity_t<Key>& k) { return row.first < k; });
    return at != table.end() && at->first == key ? at : table.end();
}
// Insert keeping the table sorted; false (and no change) when the key exists.
template<class Key, class Value> bool flat_emplace(FlatTable<Key, Value>& table, const std::type_identity_t<Key>& key, Value value) {
    const auto at = std::lower_bound(table.begin(), table.end(), key, [](const auto& row, const std::type_identity_t<Key>& k) { return row.first < k; });
    if (at != table.end() && at->first == key) return false;
    table.insert(at, {key, std::move(value)});
    return true;
}
// Group scan state of one published card, kept until every merged fleet of
// its slot has contributed members.
struct CardScan {
    std::size_t card{};
    bool allied{};
    const PlanetKnowledge* knowledge{};
    // One entry per published group, in group order: the true type,
    // the representative member and the fleet owning it. The list is short (at
    // most the group capacity), so lookups scan it.
    struct Entry { TypeId type; const FleetMember* representative; FleetId owner; };
    std::vector<Entry> entries;
    bool full{};
};
}

FleetIntelligence observed_fleets(const GalacticSnapshot& snapshot,
    const PlayerId local_player, const std::span<const FleetDisplayType> traits,
    const std::size_t group_capacity, const std::span<const FleetDisplayVisibility> visibility,
    const std::function<std::optional<std::uint32_t>(TypeId)>& icon_rank,
    const std::span<const std::pair<EntityId, std::int64_t>> presentation_indices,
    const std::function<std::optional<std::int64_t>(TypeId)>& hero_rank,
    const std::span<const EntityId> departing_transports, const UnknownUnitLookup& unknown_look) {
    FleetIntelligence output;
    const auto departing = [&](const FleetMember& member) {
        return std::binary_search(departing_transports.begin(), departing_transports.end(), member.id);
    };
    if (!snapshot.observer() || !local_player || (snapshot.view_player() && snapshot.view_player() != local_player)) return output;
    const auto& observer = *snapshot.observer();
    const auto* player = observer_detail::find(observer.players, local_player, [](const auto& row) { return row.player; });
    if (!player) return output;
    FlatTable<PlanetId, const ObservedPlanet*> planets;
    FlatTable<PlanetId, std::optional<bool>> sight;
    sight.reserve(visibility.size());
    for (const auto& row : visibility) sight.emplace_back(row.planet, row.current_visible);
    seal(sight);
    for (const auto& row : snapshot.observations()) {
        ++output.observation_rows;
        if (row.player != local_player) continue;
        const auto supplied = flat_find(sight, row.planet);
        // current_sight_provider (#1153/WGUI-06/28): a persistent discovery
        // flag/reveal counter is not the independent current visibility predicate.
        // Only an explicitly supplied true result admits existence; no fallback.
        const bool visible = supplied != sight.end() && supplied->second.value_or(false);
        if (visible) planets.emplace_back(row.planet, &row);
    }
    seal(planets);
    for (const auto& [planet, row] : planets)
        if (row->knowledge.fleet_presence) output.presence_planets.push_back(planet);
    FlatTable<TypeId, const FleetDisplayType*> types;
    types.reserve(traits.size());
    for (const auto& row : traits) types.emplace_back(row.type, &row);
    seal(types);
    std::vector<std::pair<PlanetId, PlayerId>> presence;
    // One scan per published card; local fleets of one (planet, slot) share it.
    std::vector<CardScan> scans;
    scans.reserve(snapshot.fleets().size());
    output.cards.reserve(snapshot.fleets().size());
    FlatTable<std::pair<PlanetId, std::uint8_t>, std::size_t> slots;
    FlatTable<EntityId, std::int64_t> gui_indices;
    for (const auto& row : presentation_indices) if (row.second >= 0) gui_indices.emplace_back(row);
    seal(gui_indices);
    struct PanelScan {
        CardScan scan;
        bool contents{};
    };
    FlatTable<PlanetId, PanelScan> panels;
    const auto add_groups = [&](ObservedFleet& card, CardScan& scan, const Fleet& fleet) {
        for (const auto& member : fleet.members) {
            if (departing(member)) continue;
            if (scan.full) return;
            const auto type = true_type(snapshot, member);
            // GHUD-S105: saved cells place a true-type stack, never split it after a merge.
            auto index = std::find_if(scan.entries.begin(), scan.entries.end(), [&](const auto& entry) { return entry.type == type; });
            if (index == scan.entries.end()) {
                // WGUI-72: reaching a new-type limit ends the scan, including
                // later duplicates and later merged fleets. WGUI-U07 keeps the
                // supplied membership order (fleet order, then member order).
                if (card.groups.size() >= group_capacity) { scan.full = true; return; }
                scan.entries.push_back({type, &member, fleet.id});
                index = scan.entries.end() - 1;
                card.groups.emplace_back();
            }
            auto& group = card.groups[static_cast<std::size_t>(index - scan.entries.begin())];
            ++group.count;
            if (scan.allied && !group.gui_index) {
                const auto gui = flat_find(gui_indices, member.id);
                if (gui != gui_indices.end()) group.gui_index = gui->second;
            }
        }
    };
    const auto scan_members = [&](ObservedFleet& card, CardScan& scan, const Fleet& fleet) {
        // GHUD-S76: size-awareness admits the stack before this scan. Rank
        // its image from the real members, independently of the masked group
        // list and its capacity. This never modifies authoritative state.
        const auto image = [&](auto&& self, const FleetMember& member, std::size_t depth) -> void {
            if (!icon_rank || depth > 32) return;
            ++output.members_examined;
            const auto* children = snapshot.movement() ? observer_detail::find(snapshot.movement()->contents,
                member.id, [](const auto& row) { return row.container; }) : nullptr;
            if (children && !children->children.empty()) {
                for (const auto& child : children->children) self(self, child, depth + 1);
                return;
            }
            const auto type = true_type(snapshot, member);
            const auto rank = icon_rank(type);
            if (!rank) return;
            const auto previous = card.overview_type ? icon_rank(*card.overview_type) : std::nullopt;
            if (!previous || *rank > *previous) card.overview_type = type;
        };
        // #6745: the hero-first image asks each top-level ship (not each leaf) for its named hero. A ship that is a
        // named hero counts as itself, contents unexamined; otherwise the first named hero found among its contents
        // counts (depth first, supplied order). Failing that, the ship's own type counts when the supplied rank
        // accepts it (a generic hero with an icon). A carried generic hero never counts.
        std::function<std::optional<TypeId>(const FleetMember&, std::size_t)> named_hero;
        named_hero = [&](const FleetMember& member, const std::size_t depth) -> std::optional<TypeId> {
            if (depth > 32) return std::nullopt;
            const auto type = true_type(snapshot, member);
            const auto trait = flat_find(types, type);
            if (trait != types.end() && trait->second->named_hero) return type;
            const auto* children = snapshot.movement() ? observer_detail::find(snapshot.movement()->contents,
                member.id, [](const auto& row) { return row.container; }) : nullptr;
            if (children)
                for (const auto& child : children->children)
                    if (const auto found = named_hero(child, depth + 1)) return found;
            return std::nullopt;
        };
        if (hero_rank)
            for (const auto& member : fleet.members) {
                if (departing(member)) continue;
                auto candidate = named_hero(member, 0);
                if (!candidate && hero_rank(true_type(snapshot, member))) candidate = true_type(snapshot, member);
                if (!candidate) continue;
                const auto hero = hero_rank(*candidate);
                if (!hero) continue;
                const auto held = card.overview_hero_type ? hero_rank(*card.overview_hero_type) : std::nullopt;
                if (!held || *hero < *held) card.overview_hero_type = *candidate;
            }
        for (const auto& member : fleet.members) if (!departing(member)) image(image, member, 0);
        add_groups(card, scan, fleet);
    };
    for (const auto& fleet : snapshot.fleets()) {
        ++output.fleets_examined;
        if (fleet.motion.transit || !fleet.id) continue;
        const auto count = departing_transports.empty() ? fleet.members.size()
            : static_cast<std::size_t>(std::count_if(fleet.members.begin(), fleet.members.end(),
                [&](const auto& member) { return !departing(member); }));
        if (!count) continue;
        const auto planet = flat_find(planets, fleet.orbit);
        if (planet == planets.end()) continue;
        const auto& knowledge = planet->second->knowledge;
        const bool allied = observer_detail::allied(*player, fleet.owner);
        bool nonstealth = false, resolved = true;
        // WGUI-28/29: mixed fleets are nonstealth; all-stealth fleets remain
        // hidden from hostile orbit awareness. Unknown traits fail closed.
        const auto visit = [&](auto&& self, const FleetMember& member, std::size_t depth) -> void {
            ++output.members_examined;
            if (depth > 32) { resolved = false; return; }
            const auto* children = snapshot.movement() ? observer_detail::find(snapshot.movement()->contents,
                member.id, [](const auto& row) { return row.container; }) : nullptr;
            if (children) {
                for (const auto& child : children->children) self(self, child, depth + 1);
                return;
            }
            const auto* type = observer_detail::find(observer.types, member.type, [](const auto& row) { return row.type; });
            if (!type) { resolved = false; return; }
            nonstealth |= !type->stealth_object && !type->stealth_hero;
        };
        if (snapshot.actor_records().empty() || count != fleet.members.size()) {
            // Standalone fixtures supply explicit observer facts without an actor owner.
            for (const auto& member : fleet.members) if (!departing(member)) visit(visit, member, 0);
        } else {
            const auto skip = snapshot.fleet_combat_skip(fleet.id);
            resolved = bool(skip); nonstealth = skip && !skip.value();
        }
        const bool fleet_stealth = resolved && !nonstealth && !fleet.members.empty();
        const bool visible = allied || (resolved && nonstealth);
        if (visible && (allied || knowledge.fleet_presence)) presence.emplace_back(fleet.orbit, fleet.owner);
        if (!visible || (!allied && !knowledge.fleet_count)) continue;
        // WGEP-40/WGEP-66, GQP-11: fleets are never merged at placement, so the
        // slot's panel shows every local fleet of (planet, slot) as one card. A
        // local fleet is always allied: its contents and identity are known.
        const bool local = fleet.owner == local_player;
        if (!local && group_capacity) {
            // WGUI-42: share one type limit across owners. Keep checking contents permission
            // even after the list fills. WGUI-29 grants allies' contents to this observer.
            if (flat_emplace(panels, fleet.orbit, PanelScan{{output.foreign_panels.size(), false, &knowledge, {}, false}})) {
                auto& panel = output.foreign_panels.emplace_back();
                panel.planet = fleet.orbit;
                panel.owner = fleet.owner;
            }
            auto& state = panels[static_cast<std::size_t>(flat_find(panels, fleet.orbit) - panels.begin())].second;
            state.contents |= allied || knowledge.fleet_contents;
            auto& panel = output.foreign_panels[state.scan.card];
            panel.count += count;
            add_groups(panel, state.scan, fleet);
        }
        const auto slot = std::pair{fleet.orbit, fleet.orbit_slot};
        const auto merged = local ? flat_find(slots, slot) : slots.end();
        if (merged != slots.end()) {
            auto& scan = scans[merged->second];
            auto& card = output.cards[scan.card];
            card.count += count;
            card.all_stealth = card.all_stealth && fleet_stealth;
            scan_members(card, scan, fleet);
            continue;
        }
        ObservedFleet card{fleet.id, fleet.orbit, fleet.owner, fleet.orbit_slot,
            local, count, {}, {}, fleet_stealth};
        // WGUI-29/42: count awareness alone publishes no fleet identity/slot.
        if (!allied && !knowledge.fleet_contents) { card.fleet.reset(); card.orbit_slot.reset(); }
        scans.push_back({output.cards.size(), allied, &knowledge, {}, false});
        {
            const auto expected = std::min(group_capacity, fleet.members.size());
            scans.back().entries.reserve(expected); card.groups.reserve(expected);
        }
        if (local) flat_emplace(slots, slot, scans.size() - 1);
        scan_members(card, scans.back(), fleet);
        output.cards.push_back(std::move(card));
    }
    // WGUI-73: the original picks the strongest ship once from the whole list at the planet, every foreign owner's fleets
    // together. Equal values keep the first listed.
    struct Strongest {
        math::Fixed greatest = math::Fixed::from_raw(-math::Fixed::scale);
        std::optional<TypeId> type; // the listed (true) type
        bool complete{true};
    };
    const auto rank = [&](Strongest& best, const CardScan& scan) {
        for (const auto& entry : scan.entries) {
            const auto type = flat_find(types, entry.representative->type);
            if (type == types.end() || !type->second->damage) { best.complete = false; continue; }
            if (*type->second->damage > best.greatest) { best.greatest = *type->second->damage; best.type = entry.type; }
        }
    };
    FlatTable<PlanetId, Strongest> strongest_ships;
    for (const auto& scan : scans) {
        const auto& card = output.cards[scan.card];
        if (scan.allied || scan.knowledge->fleet_contents || !scan.knowledge->strongest_ship) continue;
        static_cast<void>(flat_emplace(strongest_ships, card.planet, Strongest{}));
        auto& best = strongest_ships[static_cast<std::size_t>(flat_find(strongest_ships, card.planet) - strongest_ships.begin())].second;
        rank(best, scan);
    }
    // GHUD-S104: the undisclosed types of each planet, numbered in the order they are met.
    FlatTable<std::pair<PlanetId, TypeId>, std::uint32_t> unknown_types;
    FlatTable<PlanetId, std::uint32_t> unknown_counts;
    const auto number_unknown = [&](const PlanetId planet, const TypeId type) {
        const auto key = std::pair{planet, type};
        if (const auto known = flat_find(unknown_types, key); known != unknown_types.end()) return known->second;
        static_cast<void>(flat_emplace(unknown_counts, planet, std::uint32_t{}));
        auto& next = unknown_counts[static_cast<std::size_t>(flat_find(unknown_counts, planet) - unknown_counts.begin())].second;
        static_cast<void>(flat_emplace(unknown_types, key, next));
        return next++;
    };
    const auto classify = [&](ObservedFleet& card, const CardScan& scan, const bool contents,
                              const std::optional<TypeId> strongest, const bool panel) {
        const auto& entries = scan.entries;
        const bool allied = scan.allied;
        for (std::size_t index = 0; index < card.groups.size(); ++index) {
            auto& group = card.groups[index];
            const auto& member = *entries[index].representative;
            const auto type = flat_find(types, member.type);
            const auto* observed_type = observer_detail::find(observer.types, member.type, [](const auto& row) { return row.type; });
            if (allied && type == types.end()) {
                // FleetMember is authoritative live direct membership. Its type
                // may be displayed to allies without classifying an enemy hero.
                group.type = true_type(snapshot, member); group.representative = member.id;
                // GHUD-S102 / WGUI-18: the live combat skip of the representative, else (standalone fixtures without
                // actor records) its type's observer facts.
                if (!snapshot.actor_records().empty()) {
                    const auto skip = snapshot.actor_combat_skip(member.id);
                    group.stealth = skip && skip.value();
                } else group.stealth = observed_type && (observed_type->stealth_object || observed_type->stealth_hero);
                group.fleet = entries[index].owner;
                continue;
            }
            if (type == types.end() || !observed_type) continue; // a type without display facts names nothing
            const auto& display = *type->second;
            const bool superweapon = observed_type->superweapon;
            // Every fleet at the planet that holds the strongest type shows it: the original counts them in one cell.
            const bool is_strongest = strongest == entries[index].type;
            const bool details = contents || is_strongest || superweapon;
            auto live_observer = *observed_type;
            if (!snapshot.actor_records().empty()) {
                const auto skip = snapshot.actor_combat_skip(member.id);
                if (!skip && !allied) continue;
                live_observer.stealth_object = skip && skip.value();
                live_observer.stealth_hero = display.hero && live_observer.stealth_object;
            }
            // WGUI-74 (#10578): a fleet list has no hero check. A visible fleet with known contents lists every
            // member, stealth named heroes included, with their mark (GHUD-S102).
            if (!details) continue;
            group.type = entries[index].type;
            if (!panel) group.representative = member.id;
            // Count-only knowledge names no fleet, as the card does (WGUI-29/42).
            if (contents && !panel) group.fleet = entries[index].owner;
            group.gui_slot = display.gui_slot == -1 ? 0 : display.gui_slot;
            group.transport = display.transport;
            group.strongest = is_strongest; group.superweapon = superweapon; group.hero = display.hero;
            group.stealth = live_observer.stealth_object || live_observer.stealth_hero;
        }
        // GHUD-S104: a group known by its count alone is an unknown unit. Its type stays here; the card gets its number and look.
        if (!contents) for (std::size_t index = 0; index < card.groups.size(); ++index) {
            auto& group = card.groups[index];
            if (group.type) continue;
            const TypeId hidden = entries[index].type;
            group.unknown = number_unknown(card.planet, hidden);
            if (unknown_look) group.look = unknown_look(hidden);
        }
    };
    // Groups are classified once per card, after every merged fleet is scanned.
    for (const auto& scan : scans) {
        auto& card = output.cards[scan.card];
        const auto& knowledge = *scan.knowledge;
        const bool allied = scan.allied;
        std::optional<TypeId> strongest;
        if (const auto best = flat_find(strongest_ships, card.planet);
            !allied && best != strongest_ships.end() && best->second.complete) strongest = best->second.type;
        classify(card, scan, allied || knowledge.fleet_contents, strongest, false);
    }
    // Rank only the panel's admitted groups, including allied types, in fleet then member order.
    // Do this after the cards so their anonymous numbers are independent of panel disclosure.
    for (const auto& row : panels) {
        const auto& state = row.second;
        const auto& scan = state.scan;
        Strongest best;
        if (scan.knowledge->strongest_ship && !scan.knowledge->fleet_contents) rank(best, scan);
        classify(output.foreign_panels[scan.card], scan, state.contents, best.complete ? best.type : std::nullopt, true);
    }
    std::sort(presence.begin(), presence.end());
    presence.erase(std::unique(presence.begin(), presence.end()), presence.end());
    for (const auto& [planet, owner] : presence) output.presence.push_back({planet, owner});
    return output;
}

std::optional<ObservedFleet> observed_transit_fleet(const GalacticSnapshot& snapshot, const PlayerId local_player,
    const FleetId fleet_id) {
    if (!snapshot.observer() || !local_player || !fleet_id || (snapshot.view_player() && snapshot.view_player() != local_player))
        return std::nullopt;
    const auto& observer = *snapshot.observer();
    const auto* player = observer_detail::find(observer.players, local_player, [](const auto& row) { return row.player; });
    if (!player) return std::nullopt;
    const auto fleets = snapshot.fleets();
    const auto found = std::find_if(fleets.begin(), fleets.end(), [&](const Fleet& row) { return row.id == fleet_id; });
    if (found == fleets.end() || !found->motion.transit || found->members.empty()) return std::nullopt;
    if (!observer_detail::allied(*player, found->owner)) return std::nullopt;
    ObservedFleet card;
    card.fleet = found->id; card.owner = found->owner; card.local = found->owner == local_player; card.count = found->members.size();
    bool all_stealth = true;
    for (const auto& member : found->members) {
        const auto type = true_type(snapshot, member);
        bool stealth = false;
        if (!snapshot.actor_records().empty()) {
            const auto skip = snapshot.actor_combat_skip(member.id);
            stealth = skip && skip.value();
        } else if (const auto* traits = observer_detail::find(observer.types, member.type, [](const auto& row) { return row.type; })) {
            stealth = traits->stealth_object || traits->stealth_hero;
        }
        all_stealth = all_stealth && stealth;
        auto at = std::find_if(card.groups.begin(), card.groups.end(), [&](const auto& group) { return group.type == type; });
        if (at == card.groups.end()) {
            card.groups.emplace_back();
            at = card.groups.end() - 1;
            at->type = type; at->representative = member.id; at->fleet = found->id; at->stealth = stealth;
        }
        ++at->count;
    }
    card.all_stealth = all_stealth;
    return card;
}

std::vector<ObservedPlanetHeroes> observed_planet_heroes(const GalacticSnapshot& snapshot, const PlayerId local_player,
    const std::span<const FleetDisplayType> traits, const std::span<const FleetDisplayVisibility> visibility) {
    std::vector<ObservedPlanetHeroes> output;
    if (!snapshot.observer() || !local_player || (snapshot.view_player() && snapshot.view_player() != local_player)) return output;
    const auto& observer = *snapshot.observer();
    const auto* player = observer_detail::find(observer.players, local_player, [](const auto& row) { return row.player; });
    if (!player) return output;
    FlatTable<TypeId, const FleetDisplayType*> types;
    for (const auto& row : traits) types.emplace_back(row.type, &row);
    seal(types);
    const detail::ContainerContents contents(snapshot);
    // The first NAMED hero of a ship: the ship itself, else the first one among its contents (depth first).
    std::function<std::optional<FleetMember>(const FleetMember&, std::size_t)> named_hero;
    named_hero = [&](const FleetMember& member, const std::size_t depth) -> std::optional<FleetMember> {
        if (depth > 32) return std::nullopt;
        const auto type = true_type(snapshot, member);
        const auto trait = flat_find(types, type);
        if (trait != types.end() && trait->second->named_hero) return FleetMember{member.id, type};
        std::optional<FleetMember> found;
        contents.visit(member.id, [&](const FleetMember& child) {
            found = named_hero(child, depth + 1);
            return found.has_value();
        });
        return found;
    };
    // One pass over the observations, not one scan per visible planet (#10790).
    FlatTable<PlanetId, const ObservedPlanet*> observed;
    for (const auto& observation : snapshot.observations())
        if (observation.player == local_player) observed.emplace_back(observation.planet, &observation);
    seal(observed);
    FlatTable<PlanetId, const ObservedPlanet*> planets;
    for (const auto& row : visibility) {
        if (!row.current_visible.value_or(false)) continue;
        if (const auto at = flat_find(observed, row.planet); at != observed.end()) planets.emplace_back(row.planet, at->second);
    }
    seal(planets);
    std::vector<std::pair<PlanetId, ObservedPlanetHeroes>> found;
    const auto row_for = [&](const PlanetId planet) -> ObservedPlanetHeroes& {
        for (auto& entry : found) if (entry.first == planet) return entry.second;
        found.push_back({planet, ObservedPlanetHeroes{planet, false, false, {}, {}}});
        return found.back().second;
    };
    // Landed forces set the owner faction whatever the hero's own visibility (`landed`); orbiting fleets need it.
    // GHUD-S102: the hero skips space combat (its live combat skip, else its type's observer facts), so its tooltip cell
    // carries the stealth mark. Only heroes the tooltip lists reach this.
    const auto skips_combat = [&](const FleetMember& hero) {
        if (!snapshot.actor_records().empty()) {
            const auto skip = snapshot.actor_combat_skip(hero.id);
            return skip && skip.value();
        }
        const auto* base = observer_detail::find(observer.types, hero.type, [](const auto& row) { return row.type; });
        return base && (base->stealth_object || base->stealth_hero);
    };
    const auto count = [&](const PlanetId planet, const PlayerId owner, const FleetMember& member, const bool landed, const bool visible) {
        const TypeId hero = member.type;
        const bool allied = observer_detail::allied(*player, owner);
        if (!landed && !allied && !visible) return;
        auto& row = row_for(planet);
        if (allied) row.ally = true; else if (visible) row.foreign = true;
        // The tooltip lists a hero that is allied or that the knowledge admits (a landed hero that only marks its owner is not).
        if (allied || visible) row.heroes.push_back({owner, hero, allied, skips_combat(member)});
        const auto at = std::lower_bound(row.owners.begin(), row.owners.end(), owner);
        if (at == row.owners.end() || *at != owner) row.owners.insert(at, owner);
    };
    const auto hero_visible = [&](const TypeId type, const PlanetKnowledge& knowledge, const bool ground) {
        const auto trait = flat_find(types, type);
        const auto* base = observer_detail::find(observer.types, type, [](const auto& row) { return row.type; });
        if (trait == types.end() || !base) return false;
        auto view = knowledge;
        if (ground) view.fleet_contents = knowledge.ground_contents;
        return hero_known(*trait->second, *base, view, false);
    };
    // Orbiting fleets (WGSI-2).
    for (const auto& fleet : snapshot.fleets()) {
        if (fleet.motion.transit || !fleet.id) continue;
        const auto planet = flat_find(planets, fleet.orbit);
        if (planet == planets.end()) continue;
        const auto& knowledge = planet->second->knowledge;
        for (const auto& member : fleet.members) {
            const auto hero = named_hero(member, 0);
            if (hero) count(fleet.orbit, fleet.owner, *hero, false, hero_visible(hero->type, knowledge, false));
        }
    }
    // Landed forces (WGSI-1).
    for (const auto& [id, observation] : planets) {
        const auto& knowledge = observation->knowledge;
        if (!(knowledge.ground_contents || knowledge.major_stealth || knowledge.force_sensitive)) continue;
        const auto* surface = observer_detail::find(observer.planets, id, [](const auto& row) { return row.planet; });
        if (!surface) continue;
        for (const auto& transport : surface->landed_transports) {
            if (!transport.id || transport.delete_pending || transport.dead) continue;
            const auto hero = named_hero(FleetMember{transport.id, TypeId{}}, 0);
            if (hero) count(id, transport.owner, *hero, true, hero_visible(hero->type, knowledge, true));
        }
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    output.reserve(found.size());
    for (auto& entry : found) output.push_back(std::move(entry.second));
    return output;
}

} // namespace eawr::sim::galactic
