#pragma once
// #8552: a script Despawn of a company's dummy (the Remake building upgrades, the sell items) removes its own family
// downwards only. Retail's transport behaviour destroys a transport the moment its contained list becomes empty (the
// detach and remove-from-transport paths), so the emptied company transport must leave with its last content, and the
// existing empty-fleet erase then takes the outer fleet. One rule shared by the live commit, the batch validation
// overlay and the shadow tombstones, so the three agree on which actors a script removal reaches.
#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace eawr::sim::galactic::session_detail {

[[nodiscard]] inline bool is_company_original(const NestedCreationSetup* setup, TypeId original) noexcept {
    if (!setup) return false;
    const auto at = std::lower_bound(setup->types.begin(), setup->types.end(), original,
        [](const auto& row, TypeId key) { return row.type < key; });
    return at != setup->types.end() && at->type == original && at->role == NestedCreationRole::company;
}

// Adds to `family` every transport (`is_transport(row)`) above it whose contents all lie in `family`, climbing while that holds.
// `actor(id)` is the live row or null; `each_child(parent, visit)` calls `visit(row)` for every row the caller still
// holds as contained by `parent` (the callers drop rows an earlier removal step already took). One policy for all
// three callers lives here: a dead or delete-pending row no longer counts as contents (retail detaches a destroyed
// object) and leaves with the emptied transport, and a row inside `family` is going too. A fleet or planet container is
// not a transport row, so the climb stops there. Plain (non-company) transports are not galactic actors of their own: only the company's landing craft is.
template <class IsTransport, class ActorOf, class EachChild>
void add_emptied_transports(std::set<EntityId>& family, IsTransport&& is_transport, ActorOf&& actor, EachChild&& each_child) {
    std::vector<EntityId> pending(family.begin(), family.end());
    while (!pending.empty()) {
        const auto id = pending.back(); pending.pop_back();
        const CensusObject* row = actor(id);
        if (!row) continue;
        const auto parent = row->container;
        if (!parent || parent == id || family.contains(parent)) continue;
        const CensusObject* above = actor(parent);
        if (!above || above->dead || above->delete_pending || !is_transport(*above)) continue;
        bool other = false;
        std::vector<EntityId> detached; // dead or delete-pending rows that still name the transport as their container
        each_child(parent, [&](const CensusObject& child) {
            if (child.id == parent || family.contains(child.id)) return;
            if (child.dead || child.delete_pending) detached.push_back(child.id);
            else other = true;
        });
        if (other) continue;
        family.insert(parent);
        // They leave with it, so no row keeps a container that names a removed actor.
        family.insert(detached.begin(), detached.end());
        pending.push_back(parent);
    }
}

// The script removals' form: company transports only.
template <class ActorOf, class EachChild>
void add_emptied_company_transports(std::set<EntityId>& family, const NestedCreationSetup* setup, ActorOf&& actor,
    EachChild&& each_child) {
    add_emptied_transports(family, [&](const CensusObject& row) { return is_company_original(setup, row.original_type); },
        std::forward<ActorOf>(actor), std::forward<EachChild>(each_child));
}

// WGM-56: the actors a battle return takes besides its `lost` ones (ascending), because the losses emptied their transport: a hero
// who fought and died aboard the flagship or his own ship leaves his company's transport with nobody in it. Ascending, never one of
// `lost`. `lost_row(id)` is the record of a lost actor (or null), `live_row(id)` that of an actor the galaxy still holds, and
// `each_live(visit)` visits every actor it still holds. A return whose losses leave no such transport costs no pass over the actors.
template <class LostRow, class LiveRow, class EachLive>
[[nodiscard]] std::vector<EntityId> emptied_by_losses(const std::span<const EntityId> lost, LostRow&& lost_row, LiveRow&& live_row,
    EachLive&& each_live) {
    const auto is_lost = [&](const EntityId id) { return std::binary_search(lost.begin(), lost.end(), id); };
    const auto transport = [](const CensusObject& row) { return row.combat_role == ActorCombatRole::transport; };
    const bool leaves_transport = std::any_of(lost.begin(), lost.end(), [&](const EntityId id) {
        const CensusObject* row = lost_row(id);
        if (!row || !row->container || is_lost(row->container)) return false;
        const CensusObject* above = live_row(row->container);
        return above && transport(*above);
    });
    if (!leaves_transport) return {};
    std::map<EntityId, std::vector<const CensusObject*>> children;
    each_live([&](const CensusObject& row) { if (row.container && row.container != row.id) children[row.container].push_back(&row); });
    std::set<EntityId> family(lost.begin(), lost.end());
    add_emptied_transports(family, transport,
        [&](const EntityId id) -> const CensusObject* { return is_lost(id) ? lost_row(id) : live_row(id); },
        [&](const EntityId parent, auto&& visit) {
            if (const auto found = children.find(parent); found != children.end()) for (const auto* row : found->second) visit(*row);
        });
    std::vector<EntityId> emptied;
    std::set_difference(family.begin(), family.end(), lost.begin(), lost.end(), std::back_inserter(emptied));
    return emptied;
}

} // namespace eawr::sim::galactic::session_detail
