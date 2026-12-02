#pragma once
// #8552: a script Despawn of a company's dummy (the Remake building upgrades, the sell items) removes its own family
// downwards only. Retail's transport behaviour destroys a transport the moment its contained list becomes empty (the
// detach and remove-from-transport paths), so the emptied company transport must leave with its last content, and the
// existing empty-fleet erase then takes the outer fleet. One rule shared by the live commit, the batch validation
// overlay and the shadow tombstones, so the three agree on which actors a script removal reaches.
#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <set>
#include <vector>

namespace eawr::sim::galactic::session_detail {

[[nodiscard]] inline bool is_company_original(const NestedCreationSetup* setup, TypeId original) noexcept {
    if (!setup) return false;
    const auto at = std::lower_bound(setup->types.begin(), setup->types.end(), original,
        [](const auto& row, TypeId key) { return row.type < key; });
    return at != setup->types.end() && at->type == original && at->role == NestedCreationRole::company;
}

// Adds to `family` every company transport above it whose contents all lie in `family`, climbing while that holds.
// `actor(id)` is the live row or null; `each_child(parent, visit)` calls `visit(row)` for every row the caller still
// holds as contained by `parent` (the callers drop rows an earlier removal step already took). One policy for all
// three callers lives here: a dead or delete-pending row no longer counts as contents (retail detaches a destroyed
// object) and leaves with the emptied transport, and a row inside `family` is going too. A fleet or planet container is
// not a transport row, so the climb stops there. Plain (non-company) transports are not galactic actors of their own: only the company's landing craft is.
template <class ActorOf, class EachChild>
void add_emptied_company_transports(std::set<EntityId>& family, const NestedCreationSetup* setup, ActorOf&& actor,
    EachChild&& each_child) {
    std::vector<EntityId> pending(family.begin(), family.end());
    while (!pending.empty()) {
        const auto id = pending.back(); pending.pop_back();
        const CensusObject* row = actor(id);
        if (!row) continue;
        const auto parent = row->container;
        if (!parent || parent == id || family.contains(parent)) continue;
        const CensusObject* above = actor(parent);
        if (!above || above->dead || above->delete_pending || !is_company_original(setup, above->original_type)) continue;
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

} // namespace eawr::sim::galactic::session_detail
