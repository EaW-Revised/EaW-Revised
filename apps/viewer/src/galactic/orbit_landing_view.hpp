#pragma once

#include "eawr/platform/live_game_session.hpp"
#include "eawr/sim/galactic/control.hpp"

#include <algorithm>
#include <map>
#include <vector>

namespace eawr::viewer::galactic {
// GGS-12: remember each landing request that opened a land conflict until that conflict ends. A request whose conflict
// waits behind another one is kept, and hidden, too (#7530). This is presentation state only. A loaded mid-prompt save has
// no request event to reconstruct it.
class OrbitLandingView {
public:
    [[nodiscard]] const std::vector<sim::EntityId>& observe(const platform::LiveGameFrame& frame,
        std::span<const platform::LiveGalacticEvent> retained = {}) {
        const auto* conflict = frame.pending_conflict ? &frame.pending_conflict->conflict : frame.conflict.get();
        const bool changed = publication_ != frame.latest || conflict_ != (conflict ? conflict->id : 0) || !retained.empty();
        if (!changed) return hidden_;
        for (const auto& row : retained) note(row.event);
        if (frame.latest && publication_ != frame.latest)
            for (const auto& event : frame.latest->events()) note(event);
        publication_ = frame.latest;
        // Conflicts are served in the order of their ids: everything before the current one has ended, and so has the
        // one that was current when none is. A request nothing admitted opened no conflict.
        const auto ended = conflict_;
        conflict_ = conflict ? conflict->id : 0;
        std::erase_if(requests_, [&](auto& row) {
            auto& request = row.second;
            if (!request.conflict && conflict && conflict->layer == campaign::BattleLayer::land && request.planet == conflict->planet)
                request.conflict = conflict_;
            return !request.conflict || (conflict ? request.conflict < conflict_ : request.conflict <= ended);
        });
        hidden_.clear();
        if (!frame.latest || !conflict) return hidden_;
        const auto& snapshot = *frame.latest;
        if (!snapshot.control() || !snapshot.fleet_control()) return hidden_;
        for (const auto& fleet : snapshot.fleets()) {
            const auto request = requests_.find(fleet.id);
            if (request == requests_.end() || fleet.orbit != request->second.planet
                || (request->second.conflict == conflict_ && fleet.owner != conflict->invader)) continue;
            for (const auto& member : fleet.members) {
                const auto& types = snapshot.fleet_control()->types;
                const auto type = std::find_if(types.begin(), types.end(), [&](const auto& row) { return row.type == member.type; });
                if (type == types.end() || !type->transport) continue;
                const auto capable = sim::galactic::has_ground_capability(*snapshot.control(), member, snapshot.movement());
                if (capable && capable.value()) hidden_.push_back(member.id);
            }
        }
        std::sort(hidden_.begin(), hidden_.end());
        return hidden_;
    }
private:
    struct Request { sim::galactic::PlanetId planet{}; sim::EntityId conflict{}; }; // conflict: 0 until one is admitted
    void note(const sim::galactic::GalacticEvent& event) {
        using Kind = sim::galactic::GalacticEventKind;
        if (event.kind == Kind::land_conflict_requested) requests_.insert_or_assign(event.subject, Request{event.value, 0});
        // The admission follows its request in the same tick (subject planet, value conflict).
        if (event.kind == Kind::planet_combat_begin)
            for (auto& [fleet, request] : requests_)
                if (!request.conflict && request.planet == event.subject) request.conflict = event.value;
    }
    std::map<sim::EntityId, Request> requests_;
    std::shared_ptr<const sim::galactic::GalacticSnapshot> publication_;
    sim::EntityId conflict_{};
    std::vector<sim::EntityId> hidden_;
};
} // namespace eawr::viewer::galactic
