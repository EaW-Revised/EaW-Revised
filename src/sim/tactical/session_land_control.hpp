#pragma once

#include <set>
#include "combat_internal.hpp"
#include "eawr/sim/math/trig.hpp"
#include "session_impl.hpp"
#include "session_land_chase.hpp"
#include "session_land_hunt.hpp"
#include "session_land_garrison.hpp"
#include "session_land_formation.hpp"

namespace eawr::sim::tactical {
namespace session_detail {

// WLAB-42/67/68: the cast turns its caster to the target on the ground plane, without a turn.
inline void face_target(LandSession& land, const LiveUnit& actor, const LiveUnit& target) {
    math::Fixed dx, dy;
    if (!math::try_subtract(target.state.position.x, actor.state.position.x, dx)
        || !math::try_subtract(target.state.position.y, actor.state.position.y, dy)
        || (dx == math::Fixed{} && dy == math::Fixed{})) return;
    if (const auto heading = math::atan2_turn(dy, dx)) land.movement.face(actor.state.entity_id, heading.value());
}

// Only a physically independent vehicle can change sides without transferring
// unrelated troops. Both a hit on its hull and a hit on its command card work.
struct VehicleTarget {
    LiveUnit* body{};
    LiveUnit* root{};
    std::size_t squad{};
};

inline VehicleTarget vehicle_target(LandSession& land, std::vector<LiveUnit>& live, EntityId target) {
    const auto squads = land.movement.squads();
    const auto members = land.movement.members();
    for (const auto& member : members) {
        const auto root = squads[member.squad].object;
        if (member.object != target && root != target) continue;
        if (land.garrison_entries.contains(root) || std::count_if(members.begin(), members.end(),
                [&](const auto& row) { return row.squad == member.squad; }) != 1) return {};
        return {land_live_unit(live, member.object), land_live_unit(live, root), member.squad};
    }
    return {};
}

inline LiveUnit* control_root(LandSession& land, std::vector<LiveUnit>& live, EntityId id) {
    for (const auto& member : land.movement.members())
        if (member.object == id) return land_live_unit(live, land.movement.squads()[member.squad].object);
    return land_live_unit(live, id);
}

// UNVERIFIED: refuse either squad while a thief is aboard. Changing just one
// owner would split the occupant from the vehicle, including on delayed hits.
inline bool control_occupied(LandSession& land, std::vector<LiveUnit>& live, const LiveUnit* root) {
    for (const auto& effect : land.ongoing_effects) {
        const auto* theft = std::get_if<LandVehicleTheft>(&effect);
        if (theft && (control_root(land, live, theft->vehicle) == root || control_root(land, live, theft->thief) == root))
            return true;
    }
    return false;
}

inline LiveUnit* hacker(LandSession& land, std::vector<LiveUnit>& live, EntityId root, TypeId type) {
    for (const auto& member : land.movement.members()) {
        if (land.movement.squads()[member.squad].object != root) continue;
        auto* body = land_live_unit(live, member.object);
        if (body && body->state.type_id == type) return body;
    }
    return nullptr;
}

inline bool control_range(const LiveUnit& source, const LiveUnit& target, math::Fixed low, math::Fixed high) {
    math::Vec2 delta;
    math::Fixed distance;
    return math::try_subtract(source.state.position.x, target.state.position.x, delta.x)
        && math::try_subtract(source.state.position.y, target.state.position.y, delta.y)
        && math::try_length(delta, distance) && distance >= low && distance <= high;
}

inline math::Fixed bribe_price(const LandSession& land, const LiveUnit& root, const LiveUnit& body) {
    const auto& prices = land.content.bribe_prices;
    auto price = prices.find(root.state.type_id);
    if (price == prices.end()) price = prices.find(body.state.type_id);
    // LR11-30: land skirmish has no conflict-planet corruption data.
    return price != prices.end() && price->second.raw() > math::Fixed::scale ? price->second : math::Fixed{};
}

} // namespace session_detail

inline bool TacticalSession::Impl::land_control_admit(std::vector<LiveUnit>& live, const LiveUnit& source,
    const AbilityPayload& use, std::uint64_t sequence) const {
    if (use.ability == AbilityKind::force_confuse)
        return land->content.confusion.contains(source.state.type_id);
    if (use.ability == AbilityKind::cable_attack) {
        const auto row = land->content.cables.find(source.state.type_id);
        const auto target = session_detail::vehicle_target(*land, live, use.target);
        if (row == land->content.cables.end() || use.position || !target.body || !target.root || !target.body->durability
            || !is_hostile_to(source.state.owner, target.body->state.owner)) return false;
        const auto& rule = row->second;
        if (!std::binary_search(rule.targets.begin(), rule.targets.end(), target.body->state.type_id)
            || !session_detail::control_range(source, *target.body, rule.minimum, rule.maximum)) return false;
        for (const auto& effect : land->ongoing_effects) {
            const auto* cable = std::get_if<session_detail::LandCable>(&effect);
            if (cable && (cable->caster == source.state.entity_id || cable->target == target.body->state.entity_id)) return false;
        }
        CombatRandom roll(setup.seed, completed_tick, source.state.entity_id, land_attack_activation_slot);
        return roll.uniform(0, math::Fixed::scale - 1) < rule.chance.raw();
    }
    const auto& rules = land->content;
    if (use.ability == AbilityKind::area_effect_convert)
        return rules.conversion_blasts.contains(source.state.type_id);
    if (use.ability == AbilityKind::targeted_hack || use.ability == AbilityKind::tactical_bribe) {
        const auto* target = session_detail::land_live_unit(live, use.target);
        if (!target || use.position || !is_hostile_to(source.state.owner, target->state.owner)) return false;
        const auto* root = session_detail::control_root(*land, live, use.target);
        if (!root || session_detail::control_occupied(*land, live, root)) return false;
        if (use.ability == AbilityKind::targeted_hack) {
            const auto rule = rules.hacks.find(source.state.type_id);
            if (rule == rules.hacks.end() || !std::binary_search(rule->second.targets.begin(), rule->second.targets.end(),
                    target->state.type_id)) return false;
            const auto* member = session_detail::hacker(*land, live, source.state.entity_id, rule->second.member);
            if (!member || !session_detail::control_range(*member, *target, rule->second.minimum, rule->second.maximum))
                return false;
            return std::none_of(land->ongoing_effects.begin(), land->ongoing_effects.end(), [&](const auto& effect) {
                const auto* hold = std::get_if<session_detail::LandHack>(&effect);
                return hold && hold->root == source.state.entity_id;
            });
        }
        const auto rule = rules.bribes.find(source.state.type_id);
        if (rule == rules.bribes.end()
            || !session_detail::control_range(source, *root, rule->second.first, rule->second.second)) return false;
        return true; // the price is the caller's test: failing it is heard (WLAB-85)
    }
    if (use.ability == AbilityKind::eject_vehicle_thief)
        return !use.target && !use.position;
    if (use.ability != AbilityKind::capture_vehicle) return true;
    const auto found = land->content.vehicle_thieves.find(source.state.type_id);
    if (!use.target || use.position || found == land->content.vehicle_thieves.end()
        || (source.script_view && (source.script_view->hidden || source.script_view->unselectable))) return false;
    const auto& rule = found->second;
    const auto target = session_detail::vehicle_target(*land, live, use.target);
    if (!target.body || !target.root || target.body->state.owner != target.root->state.owner
        || !is_hostile_to(source.state.owner, target.body->state.owner)
        || !target.body->state.contained.empty() || !target.body->durability || target.body->durability->hull.raw() <= 0
        || !std::binary_search(rule.targets.begin(), rule.targets.end(), target.body->state.type_id)) return false;
    const auto clone = land->content.captured_vehicles.find(target.body->state.type_id);
    if (clone == land->content.captured_vehicles.end()) return false;
    const auto* replacement = abilities.find(clone->second);
    if (!replacement || !ability_slot(*replacement, AbilityKind::eject_vehicle_thief)) return false;
    for (const auto& effect : land->ongoing_effects) {
        const auto* theft = std::get_if<session_detail::LandVehicleTheft>(&effect);
        if (theft && theft->vehicle == target.body->state.entity_id) return false;
    }
    // WLAB-34: both endpoints are inclusive, measured to the soft footprint.
    math::Vec2 delta;
    math::Fixed distance, gap;
    const auto& point = target.body->state.position;
    if (!math::try_subtract(point.x, source.state.position.x, delta.x)
        || !math::try_subtract(point.y, source.state.position.y, delta.y)
        || !math::try_length(delta, distance)
        || !math::try_subtract(distance, detail::type_soft_radius(combat, &motion, target.body->state.type_id), gap)
        || gap < rule.minimum || gap > rule.maximum) return false;
    CombatRandom roll(setup.seed ^ sequence, completed_tick, source.state.entity_id,
        static_cast<std::uint32_t>(use.ability));
    return roll.uniform(0, math::Fixed::scale - 1) < rule.chance.raw();
}

inline bool TacticalSession::Impl::land_bribe_payable(std::vector<LiveUnit>& live, const LiveUnit& source,
    const EntityId target) const {
    const auto* body = session_detail::land_live_unit(live, target);
    const auto* root = session_detail::control_root(*land, live, target);
    if (!body || !root) return false;
    const auto amount = session_detail::bribe_price(*land, *root, *body);
    return amount.raw() > 0 && std::any_of(ledgers.begin(), ledgers.end(), [&](const auto& account) {
        return account.player == source.state.owner && account.credits >= amount;
    });
}

inline void TacticalSession::Impl::land_control_apply(std::vector<LiveUnit>& live, LiveUnit& source,
    const AbilityPayload& use) {
    if (use.ability == AbilityKind::cable_attack) {
        const auto target = session_detail::vehicle_target(*land, live, use.target);
        land->ongoing_effects.emplace_back(session_detail::LandCable{source.state.entity_id,
            target.body->state.entity_id, target.root->state.entity_id, completed_tick, 0});
        // LR11-24: preparation starts the recharge. The tow has its own lifecycle.
        const auto& profile = *abilities.find(source.state.type_id);
        const auto index = *ability_slot(profile, use.ability);
        auto& slot = source.abilities->slots[index];
        slot.active = false;
        slot.expires_tick = 0;
        slot.ready_tick = completed_tick + land_recharge(live, source, profile.abilities[index]);
        return;
    }
    if (use.ability == AbilityKind::force_confuse) {
        const auto& rule = land->content.confusion.at(source.state.type_id);
        // UNVERIFIED WLAB-53: project the wave arrival from the leader's cast-time position.
        std::vector<bool> visited(land->movement.squads().size());
        for (const auto& member : land->movement.members()) {
            if (visited[member.squad]) continue;
            visited[member.squad] = true;
            const auto* target = session_detail::land_live_unit(live, member.object);
            if (!target || !is_hostile_to(source.state.owner, target->state.owner)) continue;
            const auto* profile = combat.find(target->state.type_id);
            if (!(profile && (profile->category_bits & rule.categories))
                && !std::binary_search(rule.targets.begin(), rule.targets.end(), target->state.type_id)) continue;
            math::Vec2 delta;
            math::Fixed distance, ratio;
            if (!math::try_subtract(source.state.position.x, target->state.position.x, delta.x)
                || !math::try_subtract(source.state.position.y, target->state.position.y, delta.y)
                || !math::try_length(delta, distance) || distance > rule.maximum
                || !math::try_divide(distance, rule.maximum, ratio)) continue;
            const auto root = land->movement.squads()[member.squad].object;
            const auto arrival = completed_tick + rule.arrival_delay(ratio);
            land->ongoing_effects.emplace_back(session_detail::LandConfusion{source.state.entity_id,
                root, member.object, arrival, arrival + rule.duration, false});
        }
        return;
    }
    if (use.ability == AbilityKind::targeted_hack) {
        const auto& rule = land->content.hacks.at(source.state.type_id);
        const auto root = source.state.entity_id;
        const auto* member = session_detail::hacker(*land, live, root, rule.member);
        session_detail::release_land_formation_member(*land, root);
        land->searches.erase(root);
        const auto squads = land->movement.squads();
        for (std::size_t i = 0; i < squads.size(); ++i)
            if (squads[i].object == root) static_cast<void>(land->movement.drop_order(i));
        if (const auto* target = session_detail::land_live_unit(live, use.target)) session_detail::face_target(*land, *member, *target);
        land->ongoing_effects.emplace_back(session_detail::LandHack{root, member->state.entity_id, use.target,
            completed_tick + rule.frames});
        return;
    }
    if (use.ability == AbilityKind::tactical_bribe) {
        const auto* target = session_detail::land_live_unit(live, use.target);
        const auto* root = session_detail::control_root(*land, live, use.target);
        const auto amount = session_detail::bribe_price(*land, *root, *target);
        for (auto& account : ledgers) if (account.player == source.state.owner) {
            account.credits = math::Fixed::from_raw(account.credits.raw() - amount.raw());
            break;
        }
        // WLAB-69: a cloaked briber is revealed with the 0.3 s fade.
        if (source.abilities && source.abilities->stealth_on) land->quick_reveals.insert(source.state.entity_id);
        clear_stealth(source);
        land_transfer(live, source, use.target, true);
        return;
    }
    if (use.ability == AbilityKind::area_effect_convert) {
        // WLAB-25/27, LR11-14: resolve the caster-centred detonation in stable roster order.
        const auto& blast = land->content.conversion_blasts.at(source.state.type_id);
        for (const auto& target : live) {
            if (!is_hostile_to(source.state.owner, target.state.owner)) continue;
            const auto* profile = combat.find(target.state.type_id);
            if (!profile || !profile->living_projectile_collision || !(profile->category_bits & blast.categories)
                || !session_detail::control_range(source, target, {}, blast.radius)) continue;
            land_transfer(live, source, target.state.entity_id, true, true);
        }
        return;
    }
    if (use.ability != AbilityKind::capture_vehicle) return;
    const auto target = session_detail::vehicle_target(*land, live, use.target);
    auto& vehicle = *target.body;
    const auto clone = land->content.captured_vehicles.at(vehicle.state.type_id);
    const auto& profile = *abilities.find(clone);
    const auto eject = *ability_slot(profile, AbilityKind::eject_vehicle_thief);
    const auto deployment = land_hold_deployment(live, target.squad);
    // UNVERIFIED WLAB-34: hand control over on capture. Keep the existing movement
    // identity and footprint, replacing the type and switches in place.
    session_detail::release_land_formation_member(*land, target.root->state.entity_id);
    land->searches.erase(target.root->state.entity_id);
    static_cast<void>(land->movement.drop_order(target.squad));
    land->combat_state.targets.at(target.root->state.entity_id) = {};
    const auto original = vehicle.state.type_id;
    std::array before{target.root->state, vehicle.state};
    vehicle.state.type_id = clone;
    land->ability_motion.erase(vehicle.state.entity_id);
    for (auto* object : {target.root, target.body}) {
        auto& state = object->state;
        state.owner = source.state.owner;
        state.controller_seat = source.state.controller_seat;
        state.purchase_token = 0; // WLAI-24: a token counts purchases of the former owner only
        state.order = {};
        auto& binding = land->bindings.at(state.entity_id);
        binding.first = state.type_id;
        binding.second = state.owner;
        // A vehicle can already have changed sides before capture. Keep its
        // purchased type for restore, but retire the previous owner's claim.
        for (auto& entry : land->ongoing_effects) {
            auto* prior = std::get_if<session_detail::LandConversion>(&entry);
            if (prior && prior->object == state.entity_id) prior->owner = state.owner;
        }
    }
    if (target.root != target.body) land_owner_changed(std::move(before[0]), target.root->state);
    land_owner_changed(std::move(before[1]), vehicle.state);
    vehicle.abilities = initial_abilities(profile, autofire_default(source.state.owner));
    vehicle.abilities->slots[eject].ready_tick = completed_tick + land_recharge(live, vehicle, profile.abilities[eject]);
    auto view = source.script_view.value_or(ScriptViewState{});
    view.hidden = view.unselectable = true;
    source.script_view = view;
    if (deployment.member) land_keep_deployment(live, deployment);
    land->ongoing_effects.emplace_back(session_detail::LandVehicleTheft{
        source.state.entity_id, vehicle.state.entity_id, original, completed_tick});
}

// The bookkeeping of one object that changed sides: its population share (LC-48) moves now, its victory test (WLAB-67/69)
// waits for the census of this tick.
inline void TacticalSession::Impl::land_owner_changed(UnitState before, const UnitState& after) {
    if (const auto share = shares.find(after.entity_id); share != shares.end()) share->second.owner = after.owner;
    land->owner_changes.push_back({std::move(before), after});
}

// Sparse ability commits run in command order. All members change ownership together.
inline void TacticalSession::Impl::land_transfer(std::vector<LiveUnit>& live, const LiveUnit& source,
    EntityId target, bool change_type, bool blast) {
    auto* root = session_detail::control_root(*land, live, target);
    if (!root || !is_hostile_to(source.state.owner, root->state.owner)
        || session_detail::control_occupied(*land, live, root)) return;
    const auto id = root->state.entity_id;
    const auto transfer = [&](LiveUnit& object) {
        auto& state = object.state;
        if (state.owner == source.state.owner) return;
        auto& binding = land->bindings.at(state.entity_id);
        auto before = state;
        const auto original = state.type_id;
        const auto replacement = land->content.conversion_replacements.find(original);
        if (change_type && replacement != land->content.conversion_replacements.end()
            && combat.find(replacement->second) && durability.find(replacement->second)) {
            state.type_id = replacement->second;
            const auto* profile = abilities.find(state.type_id);
            object.abilities = profile ? std::optional(initial_abilities(*profile, autofire_default(source.state.owner)))
                                       : std::nullopt;
            land->ability_motion.erase(state.entity_id);
        }
        state.owner = source.state.owner;
        state.controller_seat = source.state.controller_seat;
        state.purchase_token = 0; // WLAI-24: a token counts purchases of the former owner only
        state.order = {};
        session_detail::land_forget_bribe(abilities, object); // an order of the former owner
        if (object.combat) {
            object.combat->attack_target = invalid_entity_id;
            object.combat->direct = false;
            for (auto& weapon : object.combat->weapons) weapon.opportunity.target = invalid_entity_id;
        }
        binding.first = state.type_id;
        binding.second = state.owner;
        land_owner_changed(std::move(before), state);
        if (auto entry = land->static_roots.find(state.entity_id); entry != land->static_roots.end())
            entry->second.owner = state.owner;
        if (!land->garrison_entries.empty()) {
            PlayerCommand unload;
            unload.units = {state.entity_id};
            static_cast<void>(session_detail::admit_land_unload(*land, live, state.owner, unload,
                LandUnloadPayload{invalid_entity_id, true}, snapshot_players, combat, completed_tick));
            session_detail::land_garrison_owner_changed(*land, live, state.entity_id, state.owner, snapshot_players, combat, completed_tick);
        }
        for (auto& entry : land->ongoing_effects) {
            auto* prior = std::get_if<session_detail::LandConversion>(&entry);
            if (!prior || prior->object != state.entity_id) continue;
            prior->owner = state.owner;
            prior->started = completed_tick;
            prior->blast = prior->blast || blast; // WLAB-83: the mark is never cleared
            return;
        }
        land->ongoing_effects.emplace_back(session_detail::LandConversion{state.entity_id, original, state.owner, completed_tick, blast});
    };
    session_detail::release_land_formation_member(*land, id);
    land->searches.erase(id);
    session_detail::LandDeploymentHold deployment;
    for (std::size_t index = 0; index < land->movement.squads().size(); ++index)
        if (land->movement.squads()[index].object == id) {
            deployment = land_hold_deployment(live, index);
            break;
        }
    transfer(*root);
    const auto squads = land->movement.squads();
    for (std::size_t index = 0; index < squads.size(); ++index) {
        if (squads[index].object != id) continue;
        static_cast<void>(land->movement.drop_order(index));
        land->combat_state.targets.at(id) = {};
        for (const auto& member : land->movement.members()) {
            if (member.squad != index) continue;
            if (auto* body = session_detail::land_live_unit(live, member.object)) transfer(*body);
        }
        break;
    }
    // WLAB-67: a hacked child also transfers the pad which owns it.
    if (!change_type) for (auto& [parent, site] : pads) {
        if (site.constructed != id) continue;
        if (auto* object = session_detail::land_live_unit(live, parent)) {
            transfer(*object);
            site.target = source.state.owner;
            site.progress = {};
        }
    }
    if (deployment.member) land_keep_deployment(live, deployment);
}

// WLAB-84: a deploying, deployed or undeploying independent member keeps its transition through an owner change.
inline session_detail::LandDeploymentHold TacticalSession::Impl::land_hold_deployment(
    const std::vector<LiveUnit>& live, const std::size_t squad) const {
    if (!land->movement.builder_locked(squad)) return {};
    constexpr auto no_slot = static_cast<std::size_t>(-1);
    for (const auto& member : land->movement.members()) {
        if (member.squad != squad) continue;
        const auto* body = session_detail::land_live_unit(live, member.object);
        const auto* profile = body && body->abilities ? abilities.find(body->state.type_id) : nullptr;
        const auto index = profile ? ability_slot(*profile, AbilityKind::deploy).value_or(no_slot) : no_slot;
        if (index == no_slot || index >= body->abilities->slots.size()) return {};
        return session_detail::LandDeploymentHold{squad, member.object, body->state.type_id,
            body->abilities->slots[index], body->state.order.issued_tick};
    }
    return {};
}

// The owner change dropped the orders. The new owner gets the switch's stop with the tick the transition's clock runs
// from, as WLAB-17 issues it. A new type keeps the transition only with a DEPLOY of its own and the same clip; otherwise
// the unit stands free.
inline void TacticalSession::Impl::land_keep_deployment(std::vector<LiveUnit>& live, const session_detail::LandDeploymentHold& hold) {
    const auto squads = land->movement.squads();
    const auto members = land->movement.members();
    const auto member = std::lower_bound(members.begin(), members.end(), hold.member,
        [](const auto& row, const EntityId key) { return row.object < key; });
    auto* body = session_detail::land_live_unit(live, hold.member);
    auto* wrapper = hold.squad < squads.size() ? session_detail::land_live_unit(live, squads[hold.squad].object) : nullptr;
    if (!body || !wrapper || member == members.end() || member->object != hold.member) return;
    const bool entering = member->state != LandWalkState::undeploying;
    const auto type = body->state.type_id;
    constexpr auto no_slot = static_cast<std::size_t>(-1);
    const auto* profile = body->abilities ? abilities.find(type) : nullptr;
    const auto index = profile ? ability_slot(*profile, AbilityKind::deploy).value_or(no_slot) : no_slot;
    bool keep = index != no_slot && index < body->abilities->slots.size();
    if (keep && type != hold.type) {
        const auto* before = land->content.deployment_clip(hold.type, entering);
        const auto* after = land->content.deployment_clip(type, entering);
        keep = before && after && before->almost_finished_ticks == after->almost_finished_ticks
            && before->held_ticks == after->held_ticks
            && land->content.combat_deployment(hold.type) == land->content.combat_deployment(type);
        if (keep) {
            body->abilities->slots[index] = hold.slot;
            if (hold.slot.active) land->ability_motion[hold.member].deploy = 1;
        }
    }
    if (!keep) {
        auto gates = member->gates;
        gates.animation_prevents_movement = false;
        gates.deployment_almost_finished = false;
        const auto transition = member->transition_frame;
        static_cast<void>(land->movement.set_gates(hold.member, gates));
        static_cast<void>(land->movement.set_walk_state(hold.member, LandWalkState::stopped));
        static_cast<void>(land->movement.set_animation_progress(hold.member, transition, math::Fixed{}));
        return;
    }
    Order order{};
    order.kind = OrderKind::stop;
    order.issued_tick = entering ? hold.slot.started_tick : hold.issued;
    body->state.order = order;
    wrapper->state.order = order;
}

namespace session_detail {
// A forced walk (WLAB-53, LR11-41): replaces the squad's order with a move the game itself chose. A boarding walk (LC-38) names
// its host's position as the destination, as the garrison order does, and places no formation box.
inline bool send_land_squad(LandSession& land, std::vector<LiveUnit>& live, const std::size_t index, const math::Vec2 end,
    const std::uint64_t now, const std::optional<math::Vec3>& boarding = std::nullopt) {
    const auto squad = land.movement.squads()[index];
    auto* root = land_live_unit(live, squad.object);
    const auto held = land.requests.find(squad.object);
    if (!root || held == land.requests.end()) return false;
    auto request = held->second;
    request.start = squad.position;
    request.end = end;
    if (!place_land_move(land, request, squad.generic_team || boarding, false)) return false;
    release_land_formation_member(land, squad.object);
    static_cast<void>(land.movement.drop_order(index));
    static_cast<void>(land.movement.set_formation(index, 0, {}));
    land.searches.erase(squad.object);
    held->second = request;
    land.searches.emplace(squad.object, LandPathService::begin(land.occupancy, land.arena, request));
    root->state.order = {};
    root->state.order.kind = OrderKind::move;
    root->state.order.issued_tick = now;
    root->state.order.destination = boarding ? *boarding : math::Vec3{request.end.x, request.end.y, {}};
    for (const auto& member : land.movement.members()) if (member.squad == index)
        if (auto* child = land_live_unit(live, member.object)) child->state.order = root->state.order;
    return true;
}
[[nodiscard]] inline LandBounds land_walk_bounds(const LandTerrain& terrain) {
    return terrain.map_bounds().value_or(terrain.playable_bounds().value_or(LandBounds{
        {}, {}, math::Fixed::from_raw(terrain.spacing().raw() * (terrain.width() - 1)),
        math::Fixed::from_raw(terrain.spacing().raw() * (terrain.height() - 1))}));
}
} // namespace session_detail

inline void TacticalSession::Impl::land_control_service(std::vector<LiveUnit>& live, std::vector<session_detail::LandObjectCommand>& damage) {
    if (land->ongoing_effects.empty()) return;
    using math::Fixed;
    const auto now = completed_tick;
    const auto squads = land->movement.squads();
    const auto bounds = session_detail::land_walk_bounds(land->occupancy.terrain());
    // The path arena and order commits are shared. Visit only outstanding effects, in cast order.
    std::set<EntityId> confused;
    for (const auto& effect : land->ongoing_effects)
        if (const auto* wave = std::get_if<session_detail::LandConfusion>(&effect);
            wave && wave->applied && now < wave->finish) confused.insert(wave->root);
    std::erase_if(land->ongoing_effects, [&](auto& entry) {
        if (auto* wave = std::get_if<session_detail::LandConfusion>(&entry)) {
            auto* root = session_detail::land_live_unit(live, wave->root);
            if (!root || !session_detail::land_live_unit(live, wave->leader) || now >= wave->finish) return true;
            if (wave->applied) return false;
            if (land_force_disabled(wave->caster, now)) return true;
            if (now < wave->arrival) return false;
            if (!confused.insert(wave->root).second) return true;
            const auto group = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == wave->root; });
            if (group == squads.end()) return true;
            CombatRandom random(setup.seed, now, wave->leader, land_confusion_destination_slot);
            const auto draw = [&](Fixed low, Fixed high) {
                Fixed width, offset, result;
                const auto ratio = Fixed::from_raw(random.uniform(0, Fixed::scale));
                if (!math::try_subtract(high, low, width) || !math::try_multiply(width, ratio, offset)
                    || !math::try_add(low, offset, result)) return low;
                return result;
            };
            const math::Vec2 end{draw(bounds.min_x, bounds.max_x), draw(bounds.min_y, bounds.max_y)};
            if (!session_detail::send_land_squad(*land, live, static_cast<std::size_t>(group - squads.begin()), end, now)) return true;
            wave->applied = true;
            return false;
        }
        auto* cable = std::get_if<session_detail::LandCable>(&entry);
        if (!cable) return false;
        const auto* caster = session_detail::land_live_unit(live, cable->caster);
        auto* target = session_detail::land_live_unit(live, cable->target);
        if (!caster || !target || !target->durability) return true;
        const auto row = land->content.cables.find(caster->state.type_id);
        if (row == land->content.cables.end()) return true;
        const auto& rule = row->second;
        if (cable->release) return now >= cable->release;
        if (rule.cancel_on_move && caster->state.order.issued_tick > cable->started
            && caster->state.order.kind == OrderKind::move) return true;
        // LR11-24: drop, pull, then strictly more than 30 receding steps.
        // UNVERIFIED: one service per logical frame from preparation.
        if (now - cable->started <= static_cast<std::uint64_t>(rule.drop) + rule.pull + 30) return false;
        const auto body = session_detail::vehicle_target(*land, live, cable->target);
        if (!body.body || !body.root) return true;
        const auto& squad = squads[body.squad];
        if (squad.speed.raw() <= 0 && squad.order != LandMoveOrder::following && !land->searches.contains(cable->root)) {
            cable->release = now + std::max(70U, rule.duration);
            return false;
        }
        PlayerCommand hit;
        hit.key = {now, caster->state.owner, 0};
        hit.units = {cable->target};
        hit.payload = DamagePayload{target->durability->hull};
        damage.push_back(std::move(hit));
        return true;
    });
}

inline void TacticalSession::Impl::land_complete_hacks(std::vector<LiveUnit>& live) {
    std::vector<session_detail::LandHack> completed;
    std::erase_if(land->ongoing_effects, [&](const auto& entry) {
        const auto* hack = std::get_if<session_detail::LandHack>(&entry);
        if (!hack) return false;
        if (!session_detail::land_live_unit(live, hack->member) || !session_detail::land_live_unit(live, hack->target)) return true;
        if (completed_tick < hack->finish) return false;
        completed.push_back(*hack);
        return true;
    });
    for (const auto& hack : completed)
        if (const auto* actor = session_detail::land_live_unit(live, hack.member)) land_transfer(live, *actor, hack.target, false);
}

inline void TacticalSession::Impl::land_control_after_combat(std::vector<LiveUnit>& live) {
    // UNVERIFIED WLAB-33: release on the host death commit, including manual ejection.
    std::erase_if(land->ongoing_effects, [&](const auto& effect) {
        const auto* theft = std::get_if<session_detail::LandVehicleTheft>(&effect);
        if (!theft || session_detail::land_live_unit(live, theft->vehicle)) return false;
        auto* thief = session_detail::land_live_unit(live, theft->thief);
        if (!thief) return true;
        if (thief->script_view) {
            thief->script_view->hidden = thief->script_view->unselectable = false;
            if (!thief->script_view->any()) thief->script_view.reset();
        }
        const auto* profile = abilities.find(thief->state.type_id);
        const auto slot = profile ? ability_slot(*profile, AbilityKind::capture_vehicle) : std::nullopt;
        if (slot && thief->abilities) {
            const auto& ability = profile->abilities[*slot];
            auto& capture = thief->abilities->slots[*slot];
            static_cast<void>(deactivate_ability(ability, capture, completed_tick, AbilityEndCause::target_lost));
            // WLAB-33 overrides the ordinary untimed modal switch (AB-12).
            capture.ready_tick = completed_tick + land_recharge(live, *thief, ability);
        }
        return true;
    });
}

} // namespace eawr::sim::tactical
