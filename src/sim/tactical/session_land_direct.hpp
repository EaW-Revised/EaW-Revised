#pragma once

#include "session_land_garrison.hpp"

#include <map>

namespace eawr::sim::tactical::session_detail {

// Check the full company even when the transport placed only a slice of it.
// Capture can change a point's owner without changing its companion row.
inline bool land_direct_company(const LandCompanyBinding& whole, const PadRules& pads) {
    return whole.company.direct_object && whole.company.members.size() == 1 && whole.members.size() == 1
        && whole.members.front().type == whole.type && !pads.point(whole.type);
}

// LC-01, WPR-61..63: the caller supplies the sole member linked to this squad.
inline void land_record_direct(LandSession& land, const auto& session, const LandCompanyBinding& whole,
    EntityId squad, EntityId member, const std::vector<LiveUnit>& roster, bool staged) {
    if (squad == member || !land_direct_company(whole, session.economy.pads)) return;
    const auto* wrapper = land_live_unit(roster, squad);
    const auto* body = land_live_unit(roster, member);
    if (!wrapper || !body || wrapper->state.type_id != whole.type || body->state.type_id != whole.type
        || wrapper->state.owner != body->state.owner || purchase_identity(wrapper->state) != purchase_identity(body->state)) return;
    const auto slot = session.ownership_slot(body->state.owner, purchase_identity(body->state));
    if (slot == land.direct_counts.size()) return;
    auto& marker = land.bindings.at(squad).direct_slot;
    if (marker != LandObjectBinding::no_slot) return;
    marker = slot;
    auto& total = land.direct_counts[slot];
    if (staged) total.stage(session.completed_tick);
    ++total.current;
}

// Setup and checkpoint load only. Use actual surviving links, including detached
// squads, never the historical arrival list or the host's carried-object mirrors.
inline void land_rebuild_direct(LandSession& land, const auto& session, const std::vector<LiveUnit>& live) {
    land.direct_counts.resize(session.ownership_keys.size());
    std::map<TypeId, const LandCompanyBinding*> direct;
    for (const auto& whole : land.content.companies)
        if (land_direct_company(whole, session.economy.pads)) direct.emplace(whole.type, &whole);
    if (direct.empty()) return;
    const auto record = [&](EntityId squad, const LandMovingMember& member, const std::vector<LiveUnit>& roster) {
        const auto whole = direct.find(land.bindings.at(squad).first);
        if (whole != direct.end() && whole->second->company.members.front() == member.source)
            land_record_direct(land, session, *whole->second, squad, member.object, roster, false);
    };
    struct Group { std::size_t count{}; const LandMovingMember* member{}; };
    const auto squads = land.movement.squads();
    std::vector<Group> groups(squads.size());
    for (const auto& member : land.movement.members()) {
        auto& group = groups[member.squad];
        ++group.count;
        group.member = &member;
    }
    for (std::size_t i = 0; i < squads.size(); ++i)
        if (groups[i].count == 1) record(squads[i].object, *groups[i].member, live);
    for (const auto& [id, entry] : land.garrison_entries)
        if (entry.detached && entry.detached->members.size() == 1 && entry.detached->squad.object == id)
            record(id, entry.detached->members.front(), entry.hidden);
}

} // namespace eawr::sim::tactical::session_detail
