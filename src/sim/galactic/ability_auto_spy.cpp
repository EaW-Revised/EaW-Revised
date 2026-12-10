#include "session_impl.hpp"
#include "observer_internal.hpp"

#include <algorithm>
#include <set>

namespace eawr::sim::galactic {
namespace od = observer_detail;
namespace {
void widen_spy_range(const auto& profiles, const CensusObject& member, math::Fixed& maximum) {
    if (member.dead || member.delete_pending) return;
    const auto* profile = od::find(profiles, member.current_type, [](const auto& value) { return value.type; });
    if (profile) for (const auto& spy : profile->auto_spies)
        if (spy.influence_range > maximum) maximum = spy.influence_range;
}
} // namespace

// WGUI-19/21/22/101: a Galactic_Automatic spy applies the moment its source object is present at a planet and
// is removed the moment it is not (death, deletion, departure, type change). The source's CURRENT owner is the
// recipient, so an owner change moves the effect. Everything is derived from the census row and compared with
// the retained per-player source lists, so the call is idempotent and adds no persisted state.
void GalacticSession::Impl::sync_auto_spies(EntityId id, TypeId type, const CensusObject* live,
    std::optional<std::pair<EntityId, math::Fixed>> group_range) {
    if (!observer || !setup.ability_host) return;
    const auto* profile = od::find(setup.ability_host->profiles, type, [](const auto& row) { return row.type; });
    if (!profile || profile->auto_spies.empty()) return;
    const auto player_count = observer->players.size(), planet_count = observer->planets.size();
    if (!planet_count || observer->records.size() != player_count * planet_count) return;
    const auto world = sorted_planets();
    const bool present = live && !live->dead && !live->delete_pending && live->planet;
    const auto* center = present ? od::find(world, live->planet, [](const auto& p) { return p.id; }) : nullptr;
    // WGUI-180/181: a transport linked to the planet's surface, and its direct cargo, form a group. The group's generic nearby query runs at
    // the largest range of the group's sources and is strict; only for such a group is each source then compared INCLUSIVELY against its own
    // range, so a planet exactly at a source's range is admitted when that range is below the group maximum (a source that carries the
    // maximum stays strict). Every other path (a source on its own, a fleet member, a transport in an orbiting fleet) is strict at its own range.
    math::Fixed group_maximum{};
    bool linked_group = false;
    if (present && observer) {
        const auto row = std::lower_bound(observer->planets.begin(), observer->planets.end(), live->planet,
            [](const auto& planet, auto planet_id) { return planet.planet < planet_id; });
        const auto landed = [&](EntityId transport) {
            return transport && row != observer->planets.end() && row->planet == live->planet && std::any_of(row->landed_transports.begin(),
                row->landed_transports.end(), [&](const auto& value) { return value.id == transport && !value.delete_pending; });
        };
        const EntityId transport = landed(id) ? id : landed(live->container) ? live->container : EntityId{};
        if (transport) {
            linked_group = true;
            if (group_range && group_range->first == transport) {
                group_maximum = group_range->second;
            } else {
                const auto& profiles = setup.ability_host->profiles;
                if (const auto self = actor_records.find(transport); self != actor_records.end())
                    widen_spy_range(profiles, self->second, group_maximum);
                for (const auto& [member_id, member] : actor_records)
                    if (member.container == transport && member_id != transport)
                        widen_spy_range(profiles, member, group_maximum);
            }
            for (const auto& own : profile->auto_spies)
                if (own.influence_range > group_maximum) group_maximum = own.influence_range;
        }
    }
    std::set<PlanetId> touched;
    for (const auto& spy : profile->auto_spies) {
        std::vector<bool> wanted_planet(planet_count, false);
        const auto expiry = intelligence_expiry(spy.duration, clock.galactic_frame, observer->logical_fps);
        if (center && expiry) {
            for (std::size_t t = 0; t < planet_count; ++t) {
                const auto target = observer->planets[t].planet;
                const auto* at = od::find(world, target, [](const auto& p) { return p.id; });
                // WGUI-24/102: nonpositive range stays local; a positive range is the nearby-planet query.
                wanted_planet[t] = at && (spy.influence_range <= math::Fixed{} ? target == live->planet
                    : linked_group ? od::nearby(center->position, at->position, group_maximum) && od::nearby(center->position, at->position, spy.influence_range, true)
                    : od::nearby(center->position, at->position, spy.influence_range));
            }
        }
        for (std::size_t p = 0; p < player_count; ++p) for (std::size_t t = 0; t < planet_count; ++t) {
            auto& record = observer->records[p * planet_count + t];
            const bool wanted = center && expiry && wanted_planet[t] && record.player == live->owner;
            const auto same = [&](const auto& row) { return row.source == id && row.ability == spy.identity; };
            const bool has = std::any_of(record.sources.begin(), record.sources.end(), same);
            if (wanted && !has) {
                record.sources.push_back({id, spy.identity, spy.text_identity, spy.mask, expiry.value()});
                touched.insert(record.planet);
            } else if (!wanted && has) {
                std::erase_if(record.sources, same);
                touched.insert(record.planet);
            }
        }
    }
    if (touched.empty()) return;
    const auto table = od::presence(*observer, sorted_fleets(), movement_inputs.get(), actor_inputs());
    // WGUI-21/22: every successful insertion or removal refreshes all recipients at the affected planets.
    for (std::size_t i = 0; i < observer->records.size(); ++i) if (touched.contains(observer->records[i].planet))
        od::refresh(observer->records[i], observer->players[i / planet_count], observer->planets[i % planet_count],
            table, clock.galactic_frame);
    dirty[static_cast<std::size_t>(StateSection::observer)] = true;
    invalidate_observer_projection(false);
}
// WGUI-180/181: a transport linking to or leaving a planet's surface changes how its own and its cargo's range is compared, so the group
// is evaluated again (idempotent, like every call of sync_auto_spies).
void GalacticSession::Impl::resync_auto_spy_group(EntityId transport) {
    if (!observer || !setup.ability_host || !transport) return;
    const auto& profiles = setup.ability_host->profiles;
    math::Fixed maximum{};
    std::vector<const CensusObject*> members;
    const auto collect = [&](const CensusObject& row) {
        if (row.dead || row.delete_pending) return;
        members.push_back(&row);
        widen_spy_range(profiles, row, maximum);
    };
    if (const auto self = actor_records.find(transport); self != actor_records.end()) collect(self->second);
    for (const auto& [member_id, member] : actor_records)
        if (member.container == transport && member_id != transport) collect(member);
    for (const auto* member : members)
        sync_auto_spies(member->id, member->current_type, member, std::pair{transport, maximum});
}
} // namespace eawr::sim::galactic
