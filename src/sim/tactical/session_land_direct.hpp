#pragma once

#include "session_land_garrison.hpp"
#include "eawr/core/object_type_crc.hpp"

#include <map>

namespace eawr::sim::tactical::session_detail {

// LC-43a: setup and typed orders require the same resolved physical identity.
inline bool land_mounted_pair(const LandCompanyBinding& binding, std::size_t index) {
    const auto& member = binding.company.members[index];
    const auto body = binding.members[index].type;
    const auto rider = core::object_type_crc(member.type);
    return !binding.company.direct_object && member.kind == units::LandObjectKind::hero
        && rider && rider != binding.type && body && body != binding.type && body != rider
        && body == core::object_type_crc(member.body_type());
}

// Check the full company even when the transport placed only a slice of it.
// Capture can change a point's owner without changing its companion row.
inline bool land_direct_company(const LandCompanyBinding& whole, const PadRules& pads) {
    return whole.company.direct_object && whole.company.members.size() == 1 && whole.members.size() == 1
        && whole.members.front().type == whole.type && !pads.point(whole.type);
}

// The live census still tracks every entity. Subtract non-production objects
// from both prerequisite and active-limit queries, including within this tick.
inline void land_exclude_from_production(LandSession& land, const auto& session, const UnitState& unit, bool staged) {
    const auto slot = session.ownership_slot(unit.owner, purchase_identity(unit));
    if (slot == land.direct_counts.size()) return;
    auto& marker = land.bindings.at(unit.entity_id).direct_slot;
    if (marker != LandObjectBinding::no_slot) return;
    marker = slot;
    auto& total = land.direct_counts[slot];
    if (staged) total.stage(session.completed_tick);
    ++total.current;
}

// LC-01, WPR-61..63: the caller supplies the sole member linked to this squad.
inline void land_record_direct(LandSession& land, const auto& session, const LandCompanyBinding& whole,
    EntityId squad, EntityId member, const std::vector<LiveUnit>& roster, bool staged) {
    if (squad == member || !land_direct_company(whole, session.economy.pads)) return;
    const auto* wrapper = land_live_unit(roster, squad);
    const auto* body = land_live_unit(roster, member);
    if (!wrapper || !body || wrapper->state.type_id != whole.type || body->state.type_id != whole.type
        || wrapper->state.owner != body->state.owner || purchase_identity(wrapper->state) != purchase_identity(body->state)) return;
    land_exclude_from_production(land, session, wrapper->state, staged);
}

// Setup and checkpoint load only. Use actual surviving links, including detached
// squads, never the historical arrival list or the host's carried-object mirrors.
inline void land_rebuild_direct(LandSession& land, const auto& session, const std::vector<LiveUnit>& live) {
    land.direct_counts.resize(session.ownership_keys.size());
    if (session.setup.debug_permitted) {
        for (const auto& unit : live)
            if (unit.script_view && is_land_console_spawn(unit.script_view->identity))
                land_exclude_from_production(land, session, unit.state, false);
    }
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
