#pragma once

#include "galaxy_view.hpp"
#include "ability_drop.hpp"
#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/control.hpp"
#include "eawr/sim/galactic/graph.hpp"
#include "eawr/sim/galactic/movement.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#include <type_traits>

namespace eawr::viewer::galactic {

// WGUI-47/55: use the faction's published discovery, never ownership or another
// coop seat's numeric ID. A configured observer with no row fails closed.
[[nodiscard]] inline std::optional<bool> observer_discovery(
    const sim::galactic::GalacticSnapshot& snapshot, PlayerId player, ObjectId id) {
    if (!snapshot.observer()) return std::nullopt;
    const auto rows = snapshot.observations();
    // The validated complete observer table publishes rows in (player, planet) order.
    const auto row = std::lower_bound(rows.begin(), rows.end(), std::pair{player, id}, [](const auto& value, const auto& key) {
        return value.player < key.first || (value.player == key.first && value.planet < key.second);
    });
    return row != rows.end() && row->player == player && row->planet == id && row->discovered;
}

// WGUI-18/28: whether `player` sees a unit of `owner` and `type` at a planet. The unit may be used up already, so this applies the
// map's orbit marker rule to its facts: an allied unit, or a nonstealth one while fleet presence there is known. The planet
// itself must be discovered, for the owner too. An unknown type or planet fails closed.
[[nodiscard]] inline bool unit_seen_at(const sim::galactic::GalacticSnapshot& snapshot, const PlayerId player,
    const PlayerId owner, const sim::galactic::TypeId type, const ObjectId planet) {
    if (!observer_discovery(snapshot, player, planet).value_or(false)) return false;
    const auto& observer = *snapshot.observer();
    if (owner == player) return true;
    for (const auto& row : observer.players)
        if (row.player == player && std::find(row.allies.begin(), row.allies.end(), owner) != row.allies.end()) return true;
    const auto traits = std::find_if(observer.types.begin(), observer.types.end(), [&](const auto& row) { return row.type == type; });
    if (traits == observer.types.end() || traits->stealth_object || traits->stealth_hero) return false;
    const auto rows = snapshot.observations();
    return std::any_of(rows.begin(), rows.end(), [&](const auto& row) {
        return row.player == player && row.planet == planet && row.knowledge.fleet_presence; });
}

// WGUI-05/60/62: the alternate surface set one planet draws. An undiscovered galaxy planet shows the
// authored grid shell (alternate 2) in whatever scene layer it sits, but only when its model has one;
// a model with no alternate-2 surface (a mod planet) keeps the camera's rule so it never vanishes.
// Scene-only art and non-planet objects never take the shell. Only the world layer follows the camera.
struct PlanetShellInput {
    bool galaxy_planet{}, scene_art{}, discovered{}, has_shell{}, world_layer{}, camera_target{};
    int camera_alternate{};
};
[[nodiscard]] inline int planet_alternate(const PlanetShellInput& art) {
    if (!art.galaxy_planet) return 0;
    if (!art.scene_art && !art.discovered && art.has_shell) return 2;
    return art.world_layer && art.camera_target ? art.camera_alternate : 0;
}
// A surface tagged with an alternate draws only when it matches; untagged surfaces always draw.
[[nodiscard]] inline bool surface_drawn(int authored_alternate, int desired_alternate) {
    return authored_alternate < 0 || authored_alternate == desired_alternate;
}
// WGUI-05: a model has the grid shell when one of its drawn surfaces is tagged alternate 2. A mod model
// with only alternate 0/1 surfaces has none, and its planet keeps the camera rule while undiscovered.
template <class Surfaces>
[[nodiscard]] inline bool has_shell_surface(const Surfaces& surfaces) {
    return std::any_of(surfaces.begin(), surfaces.end(), [](const auto& surface) {
        return surface.status == "drawn" && surface.alternate == 2; });
}
// WGUI-05: the galaxy planets that show the shell for lack of discovery; scene-only art never does.
// The HUD resubmits the instances exactly when this list changes between publications.
[[nodiscard]] inline std::vector<ObjectId> undiscovered_planets(std::span<const ObjectId> galaxy_planets,
    std::span<const ObjectId> scene_art, const std::function<bool(ObjectId)>& discovered) {
    std::vector<ObjectId> result;
    for (const auto id : galaxy_planets)
        if (std::find(scene_art.begin(), scene_art.end(), id) == scene_art.end() && !discovered(id)) result.push_back(id);
    return result;
}

// Presentation inputs are copied from an observer snapshot and the owning HUD.
// No guesses about widget activation distance, reverse filters or ability opcodes
// (WGUI-U04); those producers supply explicit intents once qualified.
struct InputPlanet {
    ObjectId id{};
    Vec3 position;
    PlayerId allegiance{};
    bool discovered{};
};
struct InputGates {
    bool galactic{true}, hud_enabled{true}, active_mode{true};
    bool action_menu{}, selection_locked{}, tutorial_locked{};
    bool demo{}, cinematic{}, victory_pending{}, tutorial_scroll{true};
    [[nodiscard]] bool world_allowed() const {
        return active_mode && !demo && !cinematic && !victory_pending;
    }
};
struct SelectionEffects {
    bool accepted{}, changed{}, deferred{}, position{}, refocus{}, zoom{}, toggle_zoom{}, tutorial{};
    // Observed in the debug build: a non-null revealed planet becoming the selection starts the
    // hard-coded GUI event `Planet_Dialog_Appears` (#5503).
    bool sound{};
    ObjectId target{};
};
enum class Navigation { next, previous, next_own, next_other, previous_own, previous_other };
struct InputWidget {
    ObjectId id{}, object{}, planet{};
    float x{}, y{};
    bool ground{}, drag_select{}, visible{}, enabled{}, stacked_drag{};
};
struct PointerPoint { float x{}, y{}; };
enum class DropKind { move, merge, land, orbit_slot, launch, ability };
using AbilityIntent = std::variant<sim::galactic::DeployGroundAbility, sim::galactic::PrepareGalacticAbility,
    sim::galactic::ExecutePreparedAbility, sim::galactic::CancelGalacticAbility, sim::galactic::MoveFleet>;
struct DropIntent {
    DropKind kind{};
    ObjectId source{}, target{}, planet{};
    std::vector<sim::galactic::PlanetId> path;
    std::uint8_t slot{};
    // WGUI-54: a launch drop carries the primary surface unit (`source`) first, then every other
    // multiselected unit in selection order. Empty means the source alone.
    std::vector<ObjectId> members;
    // #3072: a move dropped on a planet's stack icon asks for that orbit slot on arrival.
    std::optional<std::uint8_t> destination_slot;
    std::optional<AbilityIntent> ability{};
    ObjectId destination_actor{};
    bool land_on_arrival{};
};

// One queued execution per published capability, scoped to its session lifetime
// so a replacement/load can publish the same numeric preparation again.
struct PendingAbilityDrop {
    std::weak_ptr<const void> owner{};
    std::optional<sim::galactic::PreparedAbility> prepared{};
    [[nodiscard]] bool matches(const std::weak_ptr<const void>& current_owner,
        const sim::galactic::PreparedAbility& capability) const {
        return prepared && *prepared == capability && !owner.owner_before(current_owner)
            && !current_owner.owner_before(owner);
    }
    void arm(const std::weak_ptr<const void>& current_owner, const sim::galactic::PreparedAbility& capability) {
        owner = current_owner; prepared = capability;
    }
    void observe(const sim::galactic::PreparedAbility* capability) {
        if (prepared && (!capability || *prepared != *capability)) { prepared.reset(); owner.reset(); }
    }
};

// The host answers each hero ability drop later, for the supplied object or a bearer it carries. Every drop waits here
// until the host prepares, settles, cancels or refuses it, so a refusal is shown for its own drop even after a second
// drop, and a settled drop's source no longer claims an unrelated later refusal. At most 16 wait (the oldest goes).
struct DroppedAbilities {
    std::vector<ObjectId> sources;
    void dropped(ObjectId source) {
        if (!source) return;
        std::erase(sources, source);
        sources.push_back(source);
        if (sources.size() > 16) sources.erase(sources.begin());
    }
    // `container(id)` is the published container of an actor (0 when it has none or is unknown). True when `subject`
    // is a waiting source or is carried by one; that drop stops waiting.
    template <class Container>
    bool answered(ObjectId subject, const Container& container) {
        for (std::size_t depth = 0; subject && depth < 64; ++depth) {
            const auto at = std::find(sources.begin(), sources.end(), subject);
            if (at != sources.end()) { sources.erase(at); return true; }
            subject = container(subject);
        }
        return false;
    }
};

// WGUI-172: bind a published actor/container capability to the fleet being dragged.
// Follow current observer identities; missing, dead, foreign or cyclic links fail closed.
[[nodiscard]] inline bool ability_source_in_fleet(const sim::galactic::GalacticSnapshot& snapshot,
    PlayerId local, ObjectId source, ObjectId fleet_id) {
    const auto fleets = snapshot.fleets();
    const auto fleet = std::lower_bound(fleets.begin(), fleets.end(), fleet_id,
        [](const auto& row, auto id) { return row.id < id; });
    if (fleet == fleets.end() || fleet->id != fleet_id || fleet->owner != local || fleet->motion.transit) return false;
    const auto actors = snapshot.actor_records();
    for (std::size_t remaining = actors.size(); source && remaining; --remaining) {
        const auto actor = std::lower_bound(actors.begin(), actors.end(), source,
            [](const auto& row, auto id) { return row.id < id; });
        if (actor == actors.end() || actor->id != source || actor->owner != local || actor->dead || actor->delete_pending)
            return false;
        // Setup/allocation share one object-ID namespace: a transport cannot alias
        // a fleet root, and a direct fleet parent is represented by that fleet's ID.
        if (actor->container == fleet_id) return actor->planet == fleet->orbit;
        source = actor->container;
    }
    return false;
}

// WGCH-155/156: queue the supplied container; the host resolves the live bearer.
[[nodiscard]] inline AbilityIntent ability_drop_order(const AbilityDrop& drop) {
    return sim::galactic::DeployGroundAbility{drop.supplied ? drop.supplied : drop.actor, drop.planet};
}

// WGUI-49/50, WGUI-89-T: a travelling fleet is valid containment but supplies
// no planet. Both fields are zero for an unresolved chain.
struct ActorLocation {
    ObjectId planet{};
    PlayerId transit_owner{};
};
[[nodiscard]] inline ActorLocation actor_location(const sim::galactic::GalacticSnapshot& snapshot,
    ObjectId actor_id) {
    const auto actors = snapshot.actor_records();
    const auto planets = snapshot.planets();
    const auto fleets = snapshot.fleets();
    for (std::size_t remaining = actors.size() + 1; actor_id && remaining; --remaining) {
        const auto fleet = std::lower_bound(fleets.begin(), fleets.end(), actor_id,
            [](const auto& row, auto id) { return row.id < id; });
        const auto actor = std::lower_bound(actors.begin(), actors.end(), actor_id,
            [](const auto& row, auto id) { return row.id < id; });
        const bool recorded = actor != actors.end() && actor->id == actor_id;
        if (recorded && (actor->dead || actor->delete_pending)) return {};
        // Fleet shells need not have census rows. Their motion and orbit are authoritative.
        if (fleet != fleets.end() && fleet->id == actor_id) {
            if (fleet->motion.transit) return {0, fleet->owner};
            if (std::any_of(planets.begin(), planets.end(), [&](const auto& row) { return row.id == fleet->orbit; }))
                return {fleet->orbit};
            return {};
        }
        if (!recorded) return {};
        if (std::any_of(planets.begin(), planets.end(), [&](const auto& row) { return row.id == actor->container; }))
            return {actor->container};
        actor_id = actor->container;
    }
    return {};
}
[[nodiscard]] inline ObjectId actor_containing_planet(const sim::galactic::GalacticSnapshot& snapshot,
    ObjectId actor_id) {
    return actor_location(snapshot, actor_id).planet;
}
[[nodiscard]] inline ObjectId first_hero_planet(const sim::galactic::GalacticSnapshot& snapshot,
    sim::galactic::TypeId type) {
    if (!type) return 0;
    for (const auto& actor : snapshot.actor_records())
        if (actor.current_type == type && !actor.dead && !actor.delete_pending)
            return actor_containing_planet(snapshot, actor.id);
    return 0;
}

// #3072: the local fleets one dragged card or stack icon stands for: every parked
// (not travelling) local fleet at `planet` in one of `slots`, in fleet-id order,
// so the card's first fleet leads (fleet_intelligence.hpp's local slot card).
[[nodiscard]] inline std::vector<ObjectId> stack_fleets(const sim::galactic::GalacticSnapshot& snapshot,
    PlayerId local, ObjectId planet, std::span<const std::uint8_t> slots) {
    std::vector<ObjectId> result;
    for (const auto& fleet : snapshot.fleets())
        if (fleet.owner == local && fleet.orbit == planet && !fleet.motion.transit
            && std::find(slots.begin(), slots.end(), fleet.orbit_slot) != slots.end()) result.push_back(fleet.id);
    return result;
}

// WGM-13/WGUI-55: resolve an orbit icon against the current publication. A named
// fleet must still be local and parked at the surface origin; an empty icon
// carries its mapped orbit slot. Simulation admission remains authoritative.
struct SurfaceOrbitTarget {
    ObjectId fleet{};
    std::uint8_t slot{};
    bool world_destination{}; // A neighbour remains the existing launch-and-move route.
};
[[nodiscard]] inline std::optional<SurfaceOrbitTarget> surface_orbit_target(
    const sim::galactic::GalacticSnapshot& snapshot, PlayerId local, ObjectId origin,
    ObjectId planet, PlayerId owner, ObjectId fleet, std::optional<std::uint8_t> slot) {
    if (!origin || !planet) return std::nullopt;
    if (planet != origin) return SurfaceOrbitTarget{0, 0, true};
    if (owner != local) return std::nullopt;
    if (fleet) {
        for (const auto& row : snapshot.fleets())
            if (row.id == fleet && row.owner == local && row.orbit == origin && !row.motion.transit)
                return SurfaceOrbitTarget{fleet, 0};
        return std::nullopt;
    }
    if (!slot || *slot > 2) return std::nullopt;
    return SurfaceOrbitTarget{0, *slot};
}

// #3072: a dragged stack moves as one. Every other fleet of `stack` first merges
// into the order's fleet (the merge target for a merge drop), then `order` follows.
// One seat submits them in this order, so the merges execute before it.
[[nodiscard]] inline std::vector<sim::galactic::CommandPayload> stack_commands(const DropIntent& intent,
    std::span<const ObjectId> stack, sim::galactic::CommandPayload order) {
    const auto into = intent.kind == DropKind::merge ? intent.target : intent.source;
    std::vector<sim::galactic::CommandPayload> result;
    for (const auto fleet : stack)
        if (fleet && fleet != intent.source && fleet != into) result.emplace_back(sim::galactic::MergeFleets{fleet, into});
    result.push_back(std::move(order));
    return result;
}

// WGM-84, #3072: the fleet those merges leave for the order: `lead`'s members, then each other stack fleet's members last to
// first. MergeFleets takes a source's members from the back, and departure packing breaks equal-cost ties by member order.
[[nodiscard]] inline std::optional<sim::galactic::Fleet> merged_stack_fleet(const sim::galactic::GalacticSnapshot& snapshot,
    ObjectId lead, std::span<const ObjectId> stack) {
    const auto fleets = snapshot.fleets();
    const auto find = [&](const ObjectId id) {
        return std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == id; });
    };
    const auto source = find(lead);
    if (source == fleets.end()) return std::nullopt;
    auto merged = *source;
    for (const auto other : stack) if (other != lead) {
        const auto row = find(other);
        if (row != fleets.end()) merged.members.insert(merged.members.end(), row->members.rbegin(), row->members.rend());
    }
    return merged;
}

// WGM-217: what opening a planet does to the local player's fleets: the fleets that share its first orbit slot merge
// into the first of them. The other slots and every other owner keep their fleets.
[[nodiscard]] inline std::vector<sim::galactic::CommandPayload> home_fleet_merges(
    const sim::galactic::GalacticSnapshot& snapshot, PlayerId local, ObjectId planet) {
    constexpr std::array<std::uint8_t, 1> first_slot{0};
    const auto fleets = stack_fleets(snapshot, local, planet, first_slot);
    std::vector<sim::galactic::CommandPayload> result;
    for (std::size_t index = 1; index < fleets.size(); ++index)
        result.emplace_back(sim::galactic::MergeFleets{fleets[index], fleets.front()});
    return result;
}

// One observer search context (graph, access table, options): building the graph is the
// expensive part, so a query over many destinations builds it once.
struct DestinationSearch {
    sim::galactic::PlanetGraph graph;
    std::vector<sim::galactic::PathPlanet> access;
    sim::galactic::PathOptions options;
};
[[nodiscard]] inline std::optional<DestinationSearch> destination_search(
    const sim::galactic::GalacticSnapshot& snapshot, PlayerId local,
    std::span<const InputPlanet> planets, bool combat_skip = false) {
    using namespace sim::galactic;
    const auto* movement = snapshot.movement();
    if (!movement || !snapshot.maximum_movement_distance()) return std::nullopt;
    auto graph = PlanetGraph::build(snapshot.planets(), snapshot.routes(), *snapshot.maximum_movement_distance());
    if (!graph) return std::nullopt;
    std::vector<PathPlanet> access;
    for (const auto& node : graph.value().nodes()) {
        const auto input = std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == node.id; });
        const auto permitted = std::find_if(movement->access.begin(), movement->access.end(),
            [&](const auto& row) { return row.player == local && row.planet == node.id; });
        const auto movement_planet = std::find_if(movement->planets.begin(), movement->planets.end(),
            [&](const auto& row) { return row.planet == node.id; });
        PathPlanet row; row.id = node.id;
        row.revealed = input != planets.end() && input->discovered
            && permitted != movement->access.end() && permitted->accessible;
        row.fleet_presence_visible = true;
        row.nonallied_fleet = permitted == movement->access.end() || permitted->potential_conflict;
        row.corrupted = movement_planet != movement->planets.end() && movement_planet->corrupted; // WGM-21
        access.push_back(row);
    }
    PathOptions options; options.allow_bad_final = true;
    // WGM-19/21: a faction that benefits from corruption passes a corrupted planet's defence (the bribe is WGM-84's).
    const auto mover = std::find_if(movement->players.begin(), movement->players.end(),
        [&](const auto& row) { return row.player == local; });
    options.benefits_from_corruption = mover != movement->players.end() && mover->benefits_from_corruption;
    // WGM-23/38/163: a combat-skipping fleet may also leave a defended
    // source and pass defended intermediate planets on its next order.
    options.allow_neutral = combat_skip;
    options.allow_hostile = combat_skip;
    options.allow_defended = combat_skip;
    // WGM-18: multiplayer omits the local-reveal gate; the saved session flag decides, never the viewer.
    options.multiplayer = snapshot.victory() && snapshot.victory()->context.multiplayer;
    return DestinationSearch{std::move(graph).value(), std::move(access), options};
}
// Project preview binding: a selected local fleet and a map destination become
// an ordinary typed drop. Reuse WGM-16..22 search and the published movement
// access table; never draw a direct line through an intermediate conflict.
[[nodiscard]] inline std::optional<std::vector<sim::galactic::PlanetId>> destination_path(
    const DestinationSearch& search, ObjectId source, ObjectId destination, std::span<const InputPlanet> planets) {
    const auto target = std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == destination; });
    if (target == planets.end() || !target->discovered) return std::nullopt;
    if (destination == source) return std::nullopt;
    auto path = sim::galactic::find_planet_path(search.graph, source, destination, search.access, search.options);
    if (!path || path.value().planets.size() < 2) return std::nullopt;
    return std::move(path).value().planets;
}
[[nodiscard]] inline std::optional<std::vector<sim::galactic::PlanetId>> destination_path(
    const sim::galactic::GalacticSnapshot& snapshot, PlayerId local, ObjectId source,
    ObjectId destination, std::span<const InputPlanet> planets, bool combat_skip = false) {
    const auto target = std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == destination; });
    if (target == planets.end() || !target->discovered || destination == source) return std::nullopt;
    const auto search = destination_search(snapshot, local, planets, combat_skip);
    if (!search) return std::nullopt;
    return destination_path(*search, source, destination, planets);
}

// GFDH-03: everything a reachable set depends on besides the static graph: the source, combat
// skipping, the session flag and the observer's access and discovery rows. Equal keys give equal
// sets, so a held stack searches again only when one of these changes, never per publication.
struct ReachKey {
    ObjectId origin{};
    bool combat_skip{}, multiplayer{};
    std::optional<sim::math::Fixed> maximum_distance;
    std::size_t routes{};
    std::vector<sim::galactic::MovementAccess> access;
    std::vector<std::pair<ObjectId, bool>> discovered;
    std::vector<ObjectId> corrupted; // WGM-21: corruption changes what a corruption-benefiting mover passes
    friend bool operator==(const ReachKey&, const ReachKey&) = default;
};
[[nodiscard]] inline ReachKey reach_key(const sim::galactic::GalacticSnapshot& snapshot, PlayerId local,
    ObjectId origin, std::span<const InputPlanet> planets, bool combat_skip) {
    ReachKey key;
    key.origin = origin; key.combat_skip = combat_skip;
    key.multiplayer = snapshot.victory() && snapshot.victory()->context.multiplayer;
    key.maximum_distance = snapshot.maximum_movement_distance();
    key.routes = snapshot.routes().size();
    if (const auto* movement = snapshot.movement()) {
        for (const auto& row : movement->access) if (row.player == local) key.access.push_back(row);
        for (const auto& row : movement->planets) if (row.corrupted) key.corrupted.push_back(row.planet);
    }
    key.discovered.reserve(planets.size());
    for (const auto& planet : planets) key.discovered.emplace_back(planet.id, planet.discovered);
    return key;
}

// GFDH-03: the planets whose empty orbit slots show while a fleet or ground stack is held: the
// source itself and every planet a hyperspace path reaches (one graph build for the whole set).
[[nodiscard]] inline std::vector<ObjectId> reachable_destinations(const sim::galactic::GalacticSnapshot& snapshot,
    PlayerId local, ObjectId source, std::span<const InputPlanet> planets, bool combat_skip = false) {
    std::vector<ObjectId> result;
    if (!source) return result;
    result.push_back(source);
    const auto search = destination_search(snapshot, local, planets, combat_skip);
    if (!search) return result;
    for (const auto& planet : planets)
        if (planet.id != source && destination_path(*search, source, planet.id, planets)) result.push_back(planet.id);
    std::sort(result.begin(), result.end());
    return result;
}

// GGS-11: use the same transport and destination-alliance admission as command execution.
[[nodiscard]] inline bool transport_can_land(const sim::galactic::GalacticSnapshot& snapshot,
    PlayerId local, ObjectId planet, const sim::galactic::FleetMember& member) {
    if (!snapshot.control() || !snapshot.fleet_control()) return false;
    const auto planets = snapshot.planets();
    const auto destination = std::find_if(planets.begin(), planets.end(),
        [&](const auto& row) { return row.id == planet; });
    if (destination == planets.end()) return false;
    const auto qualified = sim::galactic::can_land_transport(*snapshot.control(), *snapshot.fleet_control(),
        local, sim::galactic::surface_defended_against(*snapshot.control(), local, planet, snapshot.movement())
            ? PlayerId{} : destination->owner, member, snapshot.movement());
    return qualified && qualified.value();
}

[[nodiscard]] inline bool fleet_can_land(const sim::galactic::GalacticSnapshot& snapshot,
    PlayerId local, ObjectId id, std::span<const ObjectId> stack = {}) {
    if (!snapshot.control() || !snapshot.fleet_control()) return false;
    const auto fleets = snapshot.fleets();
    const auto fleet = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == id; });
    if (fleet == fleets.end() || fleet->owner != local || !fleet->orbit || fleet->motion.transit) return false;
    auto merged = *fleet;
    for (const auto other_id : stack) if (other_id && other_id != id) {
        const auto other = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == other_id; });
        if (other == fleets.end() || other->owner != local || other->orbit != fleet->orbit || other->motion.transit)
            return false;
        merged.members.insert(merged.members.end(), other->members.begin(), other->members.end());
    }
    const auto planets = snapshot.planets();
    const auto destination = std::find_if(planets.begin(), planets.end(),
        [&](const auto& row) { return row.id == fleet->orbit; });
    if (destination == planets.end()) return false;
    bool capable = false;
    for (const auto& member : merged.members) {
        capable = capable || transport_can_land(snapshot, local, fleet->orbit, member);
    }
    return capable;
}

// #7178: a dragged unit cell lands only the units it names, never the other members of their fleet. Each named
// unit must be a local transport in a non-transit orbit fleet at the planet that the landing command would take
// (the simulation re-checks every admission, capacity included). The ids keep the dragged order.
[[nodiscard]] inline std::optional<std::vector<ObjectId>> dragged_units_landing(
    const sim::galactic::GalacticSnapshot& snapshot, PlayerId local, ObjectId planet,
    std::span<const sim::galactic::FleetMemberRef> members) {
    if (members.empty() || !planet || !snapshot.control() || !snapshot.fleet_control()) return std::nullopt;
    const auto fleets = snapshot.fleets();
    std::vector<ObjectId> units;
    for (const auto& ref : members) {
        if (!ref.member || std::find(units.begin(), units.end(), ref.member) != units.end()) return std::nullopt;
        const auto fleet = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == ref.fleet; });
        if (fleet == fleets.end() || fleet->owner != local || fleet->orbit != planet || fleet->motion.transit)
            return std::nullopt;
        const auto member = std::find_if(fleet->members.begin(), fleet->members.end(),
            [&](const auto& row) { return row.id == ref.member; });
        if (member == fleet->members.end()) return std::nullopt;
        const auto& types = snapshot.fleet_control()->types;
        const auto type = std::find_if(types.begin(), types.end(), [&](const auto& row) { return row.type == member->type; });
        if (type == types.end() || !type->transport) return std::nullopt;
        if (!transport_can_land(snapshot, local, planet, *member)) return std::nullopt;
        units.push_back(ref.member);
    }
    return units;
}

[[nodiscard]] inline std::optional<std::vector<sim::galactic::CommandPayload>> fleet_stack_orders(
    const sim::galactic::GalacticSnapshot& snapshot, PlayerId local, const DropIntent& intent,
    std::span<const ObjectId> stack, sim::galactic::CommandPayload order,
    const std::function<std::optional<AbilityDrop>(ObjectId, ObjectId)>& ability) {
    auto commands = stack_commands(intent, stack, std::move(order));
    for (auto& command : commands) {
        if (const auto* move = std::get_if<sim::galactic::MoveFleet>(&command)) {
            if (move->path.size() < 2) return std::nullopt;
            const auto prepared = ability_move_order(snapshot, local, *move,
                ability ? ability(move->fleet, move->path.back()) : std::nullopt, stack);
            if (!prepared) return std::nullopt;
            command = *prepared;
        } else if (const auto* land = std::get_if<sim::galactic::LandFleet>(&command)) {
            if (!fleet_can_land(snapshot, local, land->fleet, stack)) return std::nullopt;
        }
    }
    return commands;
}

// Stack is explicit at every call: empty means an individually selected fleet,
// while card clicks, previews and releases must supply their complete stack.
[[nodiscard]] inline std::optional<DropIntent> fleet_destination_intent(
    const sim::galactic::GalacticSnapshot& snapshot, PlayerId local, ObjectId selected_fleet,
    ObjectId destination, std::span<const InputPlanet> planets, std::span<const ObjectId> stack) {
    const auto fleets = snapshot.fleets();
    const auto fleet = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == selected_fleet; });
    if (fleet == fleets.end() || fleet->owner != local || fleet->motion.transit) return std::nullopt;
    const auto target = std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == destination; });
    if (target == planets.end() || !target->discovered) return std::nullopt;
    if (destination == fleet->orbit) return DropIntent{DropKind::land, selected_fleet, 0, destination, {}, 0, {}, std::nullopt};
    const auto skips = [&](ObjectId id) {
        const auto skip = snapshot.fleet_combat_skip(id);
        return skip && skip.value();
    };
    // A card drag merges its native fleets before departure. One ordinary
    // companion defeats skipping for that resulting fleet (WGM-38).
    const bool combat_skip = skips(selected_fleet) && std::all_of(stack.begin(), stack.end(), skips);
    auto path = destination_path(snapshot, local, fleet->orbit, destination, planets, combat_skip);
    if (!path) return std::nullopt;
    return DropIntent{DropKind::move, selected_fleet, 0, destination, std::move(*path), 0, {}, std::nullopt};
}

// #7428: where a held hero stands and the one route search of its ability drop. The tile and the release both ask it, so a
// planet shows an ability tile only where the release gives an order.
struct AbilityDropRoute {
    ObjectId from{};
    bool surface{};
    std::optional<DestinationSearch> search;
};
[[nodiscard]] inline AbilityDropRoute ability_drop_route(const sim::galactic::GalacticSnapshot& snapshot, PlayerId local,
    ObjectId source, std::span<const InputPlanet> planets) {
    AbilityDropRoute route;
    const auto fleets = snapshot.fleets();
    const auto fleet = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == source; });
    route.surface = fleet == fleets.end();
    bool combat_skip = false;
    if (route.surface) route.from = actor_containing_planet(snapshot, source);
    else if (fleet->owner == local && !fleet->motion.transit) {
        route.from = fleet->orbit;
        const auto skip = snapshot.fleet_combat_skip(source);
        combat_skip = skip && skip.value();
    }
    if (route.from) route.search = destination_search(snapshot, local, planets, combat_skip);
    return route;
}
// The order a release on `drop`'s tile gives: deploy at the hero's own planet, else travel there with the bearer as the
// destination actor (WGCH-154). None where the release is refused: an undiscovered planet (WGM-18) or no route.
[[nodiscard]] inline std::optional<DropIntent> ability_drop_intent(const AbilityDropRoute& route, ObjectId source,
    const AbilityDrop& drop, std::span<const InputPlanet> planets) {
    const auto target = std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == drop.planet; });
    if (!route.from || target == planets.end() || !target->discovered) return std::nullopt;
    DropIntent intent;
    if (route.from == drop.planet) {
        intent.kind = DropKind::ability; intent.source = drop.supplied; intent.planet = drop.planet;
        intent.ability = ability_drop_order(drop);
        return intent;
    }
    auto path = route.search ? destination_path(*route.search, route.from, drop.planet, planets) : std::nullopt;
    if (!path) return std::nullopt;
    intent.kind = route.surface ? DropKind::launch : DropKind::move;
    intent.source = route.surface ? drop.supplied : source;
    intent.planet = route.surface ? route.from : drop.planet;
    intent.path = std::move(*path);
    intent.destination_actor = drop.supplied;
    return intent;
}
// The held hero's ability tiles: the candidates whose release gives an order.
[[nodiscard]] inline std::vector<AbilityDrop> orderable_ability_drops(const sim::galactic::GalacticSnapshot& snapshot,
    PlayerId local, ObjectId source, std::vector<AbilityDrop> drops, std::span<const InputPlanet> planets) {
    if (drops.empty()) return drops;
    const auto route = ability_drop_route(snapshot, local, source, planets);
    std::erase_if(drops, [&](const auto& drop) { return !ability_drop_intent(route, source, drop, planets); });
    return drops;
}

// WGM-84/85, the drag readout: the bribe the original shows beside a held stack, by the rule departure charges
// (sim::galactic::quote_route_bribe), so the readout and the debit agree. `departing` holds the members that leave
// (departing_members for a fleet). Whole credits; 0 shows nothing.
[[nodiscard]] inline std::int64_t route_bribe(const sim::galactic::GalacticSnapshot& snapshot, PlayerId local,
    std::span<const sim::galactic::PlanetId> path, std::span<const sim::galactic::FleetMember> departing) {
    const auto* movement = snapshot.movement();
    if (!movement || departing.empty()) return 0;
    const auto& production = snapshot.production();
    const auto quote = sim::galactic::quote_route_bribe(local, departing, path, *movement, snapshot.planets(),
        snapshot.control(), production ? &*production : nullptr);
    return quote && quote->raw() > 0 ? quote->raw() / sim::math::Fixed::scale : 0;
}

// The members a fleet's departure takes along: all but the ones WGM-87 packing leaves behind (as departure decides).
[[nodiscard]] inline std::vector<sim::galactic::FleetMember> departing_members(const sim::galactic::Fleet& fleet,
    const sim::galactic::MovementSetup& movement) {
    auto members = fleet.members;
    if (const auto departure = sim::galactic::prepare_fleet_departure(fleet, movement)) {
        const auto& left = departure.value().left_behind;
        std::erase_if(members, [&](const auto& member) { return std::find(left.begin(), left.end(), member.id) != left.end(); });
    }
    return members;
}

// The planet the campaign starts on (WGP-42), for a player whose faction has discovered nothing yet: a faction the computer played
// (hot join, or a loaded save) discovers its planets one tick after the person takes it, and the view before that shows them
// undiscovered, which clears the start selection. The home planet is selected once it is discovered. The wait ends when the player
// selects another planet, or when the faction has discovered planets but not its home. Local view only.
struct StartHome {
    ObjectId waiting{};
    // Once per publication, before the selection is checked against it. The planet to select now, or zero.
    [[nodiscard]] ObjectId service(std::span<const InputPlanet> planets, ObjectId selected) {
        if (!waiting) return 0;
        const auto home = waiting;
        if (selected && selected != home) { waiting = 0; return 0; }
        if (std::none_of(planets.begin(), planets.end(), [](const auto& row) { return row.discovered; })) return 0;
        waiting = 0;
        return !selected && std::any_of(planets.begin(), planets.end(), [&](const auto& row) { return row.id == home && row.discovered; })
            ? home : 0;
    }
};

class MapInput final {
public:
    InputGates gates;
    ObjectId selected{}, deferred{}, home{};
    unsigned delay{};
    bool held_scroll{}, held_rotate{}, hyperspace{}, double_release{}, tooltip{};
    std::optional<PointerPoint> box_start, box_end;
    ObjectId dragged{};
    std::vector<ObjectId> multiselection;
    // WST-142: while a plot has switched fleet combining off, this player's merges, launches into the same planet's
    // orbit and landings on a planet it owns are refused.
    std::optional<PlayerId> combine_off_for;
    // WGUI-52: these describe the rectangle only, never widget drag activation.
    static constexpr float rectangle_outline = 3.0F, rectangle_alpha = 0.2F;

    [[nodiscard]] static const InputPlanet* planet(std::span<const InputPlanet> planets, ObjectId id) {
        const auto it = std::find_if(planets.begin(), planets.end(), [id](const auto& p) { return p.id == id; });
        return it == planets.end() ? nullptr : &*it;
    }
    // WGUI-47/48: caller locks are deliberately absent from the core setter.
    SelectionEffects select(std::span<const InputPlanet> planets, ObjectId id,
        CameraState camera, bool delayed = false) {
        SelectionEffects effect;
        effect.target = id;
        if (!gates.galactic || gates.action_menu) return effect;
        effect.tutorial = true;
        if (id == selected) { effect.accepted = true; return effect; }
        const auto* target = planet(planets, id);
        if (id && !target) return effect;
        if (id && delayed && camera != CameraState::focused) {
            deferred = id; delay = 2;
            effect.accepted = effect.deferred = effect.position = true;
            return effect;
        }
        if (target && !target->discovered) return effect;
        selected = id;
        effect.accepted = effect.changed = true;
        effect.sound = id != 0;
        effect.refocus = id && (camera == CameraState::focused || camera == CameraState::inward);
        return effect;
    }
    // The HUD service owns when this is called (WGUI-U01). Revalidate on delivery.
    SelectionEffects service_deferred(std::span<const InputPlanet> planets, CameraState camera) {
        if (!delay || --delay) return {};
        const auto target = deferred;
        deferred = 0;
        return select(planets, target, camera);
    }
    SelectionEffects world_select(std::span<const InputPlanet> planets, ObjectId id,
        CameraState camera, bool twice = false) {
        if (!gates.world_allowed() || gates.selection_locked) return {};
        const bool same = id && id == selected;
        auto effect = select(planets, id, camera);
        effect.zoom = effect.accepted && same && twice;
        effect.toggle_zoom = effect.zoom;
        double_release = twice && effect.accepted;
        return effect;
    }
    SelectionEffects cancel_world(std::span<const InputPlanet> planets, CameraState camera) {
        if (!gates.world_allowed()) return {};
        multiselection.clear();
        if (gates.galactic && !gates.selection_locked && camera == CameraState::overview)
            return select(planets, 0, camera);
        return {};
    }
    // WGUI-146: the next/previous-unit commands walk the player's own planets while the current one is theirs, every other
    // planet otherwise (nothing selected counts as not theirs).
    [[nodiscard]] Navigation filtered_step(std::span<const InputPlanet> planets, PlayerId local, bool reverse) const {
        const auto* current = planet(planets, selected);
        const bool own = current && current->allegiance == local;
        return reverse ? (own ? Navigation::previous_own : Navigation::previous_other)
            : (own ? Navigation::next_own : Navigation::next_other);
    }
    // WGUI-49/75/147: own and other intentionally differ in lock and return testing.
    SelectionEffects navigate(std::span<const InputPlanet> planets, PlayerId local,
        Navigation direction, CameraState camera) {
        const bool reverse = direction == Navigation::previous || direction == Navigation::previous_own
            || direction == Navigation::previous_other;
        const bool own = direction == Navigation::next_own || direction == Navigation::previous_own;
        const bool other = direction == Navigation::next_other || direction == Navigation::previous_other;
        if (planets.empty() || (own && gates.selection_locked)) return {};
        const auto current = std::find_if(planets.begin(), planets.end(), [&](const auto& p) { return p.id == selected; });
        const auto count = planets.size();
        const auto start = current == planets.end() ? (reverse ? 0 : count - 1)
            : static_cast<std::size_t>(current - planets.begin());
        for (std::size_t offset = 1; offset <= count; ++offset) {
            const auto index = reverse ? (start + count - offset) % count
                : (start + offset) % count;
            const auto& candidate = planets[index];
            if (own && candidate.allegiance != local) continue;
            if (other && candidate.allegiance == local) continue;
            if (!own && !other && !candidate.discovered) continue;
            auto effect = select(planets, candidate.id, camera);
            if (effect.accepted || own) {
                effect.position = effect.tutorial = true;
                return effect;
            }
        }
        SelectionEffects effect; effect.tutorial = true; return effect;
    }
    SelectionEffects display_index(std::span<const InputPlanet> planets, std::size_t index, CameraState camera) {
        if (index >= planets.size() || !planets[index].discovered) return {};
        return select(planets, planets[index].id, camera);
    }
    // The snapshot producer resolves first-match leader/hero containment (WGUI-49/50).
    SelectionEffects go_home(std::span<const InputPlanet> planets, ObjectId first_leader_planet, CameraState camera) {
        if (!home && planet(planets, first_leader_planet)) home = first_leader_planet;
        if (!planet(planets, home)) return {};
        auto effect = select(planets, home, camera); effect.position = true; return effect;
    }
    SelectionEffects hero(std::span<const InputPlanet> planets, bool nonnull_type, bool inactive,
        ObjectId containing_planet, CameraState camera, bool twice) {
        if (gates.selection_locked || !nonnull_type || inactive || !planet(planets, containing_planet)) return {};
        auto effect = select(planets, containing_planet, camera);
        effect.position = true; effect.zoom = twice && effect.accepted; return effect;
    }
    void cancel_pointer() {
        held_scroll = held_rotate = hyperspace = double_release = tooltip = false;
        box_start.reset(); box_end.reset(); dragged = 0;
    }
    bool hud_event() {
        if (!gates.galactic || !gates.hud_enabled) return false;
        if (gates.tutorial_locked) { cancel_pointer(); return false; }
        return true;
    }
    bool begin_box(PointerPoint point, bool allied, bool valid_index) {
        if (!hud_event()) return false;
        if (dragged || box_start) return true;
        if (!allied || !valid_index) return false;
        box_start = point; return true;
    }
    void move_box(PointerPoint point) {
        if (!box_start) return;
        const float x = point.x - box_start->x, y = point.y - box_start->y;
        if (box_end || x * x + y * y > 144.0F) box_end = point;
    }
    void preview_box(std::span<const InputWidget> widgets) {
        if (!box_start || !box_end) return;
        multiselection.clear();
        const auto a = *box_start, b = *box_end;
        for (const auto& w : widgets) {
            if (w.ground && w.drag_select && w.visible && w.enabled && w.object
                && w.x >= std::min(a.x, b.x) && w.x <= std::max(a.x, b.x)
                && w.y >= std::min(a.y, b.y) && w.y <= std::max(a.y, b.y)) multiselection.push_back(w.id);
        }
    }
    bool release_box(std::span<const InputWidget> widgets) {
        if (!box_start || !box_end) { box_start.reset(); return false; }
        preview_box(widgets);
        box_start.reset(); box_end.reset(); return true;
    }
    bool begin_widget(const InputWidget& widget, bool control, bool focused_fleet,
        const std::function<void()>& merge_home) {
        if (!hud_event() || dragged || !widget.visible || !widget.enabled || !widget.object) return false;
        if (control && !widget.stacked_drag) return false;
        if (control && focused_fleet) {
            if (!merge_home) return false; // #2263: require the focused-fleet producer.
            merge_home(); // WGUI-54: precedes activation.
        }
        dragged = widget.id; return true;
    }
    bool release_widget(const std::function<void(ObjectId)>& drop) {
        if (!dragged) {
            if (double_release) { double_release = false; return true; }
            return false;
        }
        drop(dragged);
        for (const auto id : multiselection) if (id != dragged) drop(id);
        dragged = 0; double_release = false; return true;
    }
    [[nodiscard]] bool wheel_zoom() const {
        return gates.world_allowed() && !held_scroll && !held_rotate && !box_start && !dragged;
    }
    [[nodiscard]] std::optional<Vec3> radar(PointerPoint point, float width, float height, RadarExtents extents = {}) const {
        if (!gates.tutorial_scroll || !gates.world_allowed()) return std::nullopt;
        return radar_to_world({point.x, point.y, 0}, width, height, extents);
    }
    // WGUI-55 / WGM-23: typed intents enter the ordinary seat-issued command sink.
    // Path search/acceptance stays in movement; the UI rechecks discovery at dispatch.
    [[nodiscard]] std::optional<sim::galactic::CommandPayload> command(
        const DropIntent& intent, std::span<const InputPlanet> planets) const {
        if (!gates.galactic || !gates.world_allowed() || gates.tutorial_locked || !intent.source) return std::nullopt;
        using namespace sim::galactic;
        switch (intent.kind) {
        case DropKind::move:
            if (intent.path.size() < 2 || intent.path.back() != intent.planet) return std::nullopt;
            for (const auto id : intent.path) {
                const auto* target = planet(planets, id);
                if (!target || !target->discovered) return std::nullopt;
            }
            if (intent.destination_slot && *intent.destination_slot > 2) return std::nullopt;
            return MoveFleet{intent.source, intent.path, intent.destination_slot, false, intent.destination_actor};
        case DropKind::merge:
            if (!intent.target || intent.source == intent.target || combine_off_for) return std::nullopt;
            return MergeFleets{intent.source, intent.target};
        case DropKind::land: {
            const auto* target = planet(planets, intent.planet);
            if (!target || !target->discovered || (combine_off_for && target->allegiance == *combine_off_for)) return std::nullopt;
            return LandFleet{intent.source, intent.planet};
        }
        case DropKind::orbit_slot: return SetFleetOrbitSlot{intent.source, intent.slot};
        case DropKind::launch: {
            // WGM-13/WGUI-55 (#2880): surface units onto a same-planet orbit fleet or orbit slot.
            // The simulation owns the transport, ownership, blockade and capacity admission.
            const auto* origin = planet(planets, intent.planet);
            if (!origin || !origin->discovered || intent.slot > 2 || (intent.target && intent.slot)) return std::nullopt;
            LaunchFromSurface order;
            order.target = intent.target; order.slot = intent.slot;
            order.units = intent.members.empty() ? std::vector<ObjectId>{intent.source} : intent.members;
            if (order.units.front() != intent.source) return std::nullopt;
            for (std::size_t i = 0; i < order.units.size(); ++i)
                if (!order.units[i] || std::find(order.units.begin(), order.units.begin() + static_cast<std::ptrdiff_t>(i),
                    order.units[i]) != order.units.begin() + static_cast<std::ptrdiff_t>(i)) return std::nullopt;
            if (!intent.path.empty()) {
                if (intent.target || intent.path.size() < 2 || intent.path.front() != intent.planet
                    || intent.path.back() == intent.planet || (intent.destination_slot && *intent.destination_slot > 2)) return std::nullopt;
                for (const auto id : intent.path) {
                    const auto* node = planet(planets, id);
                    if (!node || !node->discovered) return std::nullopt;
                }
                if (intent.land_on_arrival) {
                    if (intent.destination_slot || intent.destination_actor) return std::nullopt;
                    return TransferSurface{std::move(order.units), intent.path};
                }
                return LaunchFleet{std::move(order.units), intent.path, intent.destination_slot, intent.destination_actor};
            }
            if (intent.land_on_arrival || combine_off_for) return std::nullopt;
            return order;
        }
        case DropKind::ability: {
            // WGUI-172: preserve the producer's typed capability. The sim revalidates
            // eligibility, ownership, price and preparation identity at execution.
            if (!gates.hud_enabled || gates.action_menu || !intent.ability) return std::nullopt;
            return std::visit([&](const auto& order) -> std::optional<CommandPayload> {
                using Order = std::decay_t<decltype(order)>;
                if constexpr (std::is_same_v<Order, MoveFleet>) {
                    if (!order.raid || order.fleet != intent.source || order.destination_slot
                        || order.path.size() < 2 || order.path.back() != intent.planet) return std::nullopt;
                    for (const auto id : order.path) {
                        const auto* target = planet(planets, id);
                        if (!target || !target->discovered) return std::nullopt;
                    }
                } else if constexpr (std::is_same_v<Order, CancelGalacticAbility>) {
                    if (order.actor != intent.source || !order.preparation) return std::nullopt;
                } else {
                    const auto actor = [&] {
                        if constexpr ((std::is_same_v<Order, PrepareGalacticAbility> || std::is_same_v<Order, DeployGroundAbility>)) return order.actor;
                        else return order.prepared.actor;
                    }();
                    const auto destination = [&] {
                        if constexpr ((std::is_same_v<Order, PrepareGalacticAbility> || std::is_same_v<Order, DeployGroundAbility>)) return order.planet;
                        else return order.prepared.planet;
                    }();
                    const auto* target = planet(planets, intent.planet);
                    if (actor != intent.source || destination != intent.planet || !target || !target->discovered)
                        return std::nullopt;
                }
                return CommandPayload{order};
            }, *intent.ability);
        }
        }
        return std::nullopt;
    }
};

} // namespace eawr::viewer::galactic
