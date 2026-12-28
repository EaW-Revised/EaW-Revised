#pragma once

#include "eawr/presentation/ui/ability_buttons.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/sim/tactical/instance.hpp"
#include "eawr/sim/tactical/land_session.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <vector>

namespace eawr::presentation::ui {

// Only admit switches with a live state reader and a bound land effect.
[[nodiscard]] inline sim::tactical::AbilityKind land_toggle_kind(std::uint32_t ability) {
    using Kind = sim::tactical::AbilityKind;
    const auto name = ability_name(ability);
    if (name == "SPREAD_OUT") return Kind::spread_out;
    if (name == "DEPLOY") return Kind::deploy;
    if (name == "FORCE_CONFUSE") return Kind::force_confuse;
    if (name == "CABLE_ATTACK") return Kind::cable_attack;
    if (name == "TACTICAL_BRIBE") return Kind::tactical_bribe;
    if (name == "TARGETED_HACK") return Kind::targeted_hack;
    if (name == "AREA_EFFECT_CONVERT") return Kind::area_effect_convert;
    if (name == "CAPTURE_VEHICLE") return Kind::capture_vehicle;
    if (name == "EJECT_VEHICLE_THIEF") return Kind::eject_vehicle_thief;
    if (name == "HUNT") return Kind::hunt;
    if (name == "SELF_DESTRUCT") return Kind::self_destruct;
    if (name == "UNTARGETED_STICKY_BOMB") return Kind::untargeted_sticky_bomb;
    if (name == "STICKY_BOMB") return Kind::sticky_bomb;
    if (name == "PROXIMITY_MINES") return Kind::proximity_mines;
    if (name == "PLACE_REMOTE_BOMB") return Kind::place_remote_bomb;
    if (name == "DETONATE_REMOTE_BOMB") return Kind::detonate_remote_bomb;
    if (name == "RADIOACTIVE_CONTAMINATE") return Kind::radioactive_contaminate;
    if (name == "SUMMON") return Kind::summon;
    if (name == "DEPLOY_TROOPERS") return Kind::deploy_troopers;
    if (name == "FOW_REVEAL_PING") return Kind::fow_reveal_ping;
    if (name == "TARGETED_INVULNERABILITY") return Kind::targeted_invulnerability;
    if (name == "FORCE_SIGHT") return Kind::force_sight;
    if (name == "TARGETED_REPAIR") return Kind::targeted_repair;
    if (name == "SHIELD_FLARE") return Kind::shield_flare;
    if (name == "BARRAGE") return Kind::barrage;
    if (name == "MAXIMUM_FIREPOWER") return Kind::maximum_firepower;
    if (name == "MISSILE_SHIELD") return Kind::missile_shield;
    if (name == "LASER_DEFENSE") return Kind::laser_defense;
    if (name == "FLAME_THROWER") return Kind::flame_thrower;
    if (name == "BERSERKER") return Kind::berserker;
    if (name == "AREA_EFFECT_STUN") return Kind::area_effect_stun;
    if (name == "LURE") return Kind::lure;
    if (name == "INFECTION") return Kind::infection;
    if (name == "SABER_THROW") return Kind::saber_throw;
    if (name == "FORCE_LIGHTNING") return Kind::force_lightning;
    if (name == "DRAIN_LIFE") return Kind::drain_life;
    if (name == "STUN") return Kind::stun;
    if (name == "FORCE_TELEKINESIS") return Kind::force_telekinesis;
    if (name == "FORCE_WHIRLWIND") return Kind::force_whirlwind;
    if (name == "STEALTH") return Kind::stealth;
    if (name == "FORCE_CLOAK") return Kind::force_cloak;
    if (name == "POWER_TO_WEAPONS") return Kind::power_to_weapons;
    if (name == "SPRINT") return Kind::sprint;
    if (name == "JET_PACK") return Kind::jet_pack;
    if (name == "ROCKET_ATTACK") return Kind::rocket_attack;
    if (name == "STIM_PACK") return Kind::stim_pack;
    if (name == "SWAP_WEAPONS") return Kind::swap_weapons;
    return Kind::none;
}

struct LandAbilityCards {
    const std::map<sim::EntityId, sim::EntityId>& company_of;
    const std::map<sim::EntityId, std::vector<sim::EntityId>>& members;

    [[nodiscard]] sim::EntityId root(sim::EntityId card) const {
        const auto member = company_of.find(card);
        return member == company_of.end() ? card : member->second;
    }

    // WLAB-03/68: the repair slot belongs to the squad. Only the repair member
    // or the squad card may issue the command.
    [[nodiscard]] UnitAbilityState repair_state(sim::EntityId card, const auto& lookup, const auto& controlled,
                                                const sim::tactical::AbilityTable& abilities) const {
        using Kind = sim::tactical::AbilityKind;
        const UnitAbilityState disabled{AbilityStatus::disabled};
        const auto id = root(card);
        const auto roster = members.find(id);
        const auto* company = lookup(id);
        if (!company || !controlled(*company) || company->script_hidden || company->script_unselectable
            || company->arrival_hidden() || roster == members.end()) return disabled;
        const auto* profile = abilities.find(company->type_id);
        const auto index = profile ? sim::tactical::ability_slot(*profile, Kind::targeted_repair) : std::nullopt;
        if (!index || *index >= company->abilities.size()) return disabled;
        const auto handler = std::find_if(profile->special.begin(), profile->special.end(),
            [](const auto& special) { return special.kind == sim::tactical::SpecialAbilityKind::repair && special.land_channel; });
        if (handler == profile->special.end()) return disabled;
        const auto actor = std::find_if(roster->second.begin(), roster->second.end(), [&](sim::EntityId entity) {
            const auto* unit = lookup(entity);
            return (card == id || card == entity) && unit && unit->type_id == handler->land_channel->team_member
                && controlled(*unit) && !unit->script_hidden && !unit->script_unselectable && !unit->arrival_hidden()
                && (!unit->durability || unit->durability->hull.raw() > 0);
        });
        if (actor == roster->second.end()) return disabled;
        const auto& slot = company->abilities[*index];
        if (slot.kind != Kind::targeted_repair) return disabled;
        if (slot.ready) return {};
        if (!slot.remaining_frames || !slot.total_frames) return disabled;
        const auto done = 1.0 - static_cast<double>(slot.remaining_frames) / slot.total_frames;
        return {AbilityStatus::recharging, std::clamp(done, 0.0, 1.0)};
    }

    // WLAB-03/17: one independent command root per physical member. Even a
    // matching slot on its company wrapper cannot make a spotter deploy.
    [[nodiscard]] UnitAbilityState deploy_state(sim::EntityId card, const auto& lookup, const auto& controlled,
                                                const auto& allowed, const sim::tactical::LandSessionContent& land,
                                                const sim::tactical::AbilityTable& abilities) const {
        constexpr auto kind = sim::tactical::AbilityKind::deploy;
        const UnitAbilityState disabled{AbilityStatus::disabled};
        const auto id = root(card);
        const auto roster = members.find(id);
        if (!id || roster == members.end() || roster->second.size() != 1) return disabled;
        const auto member = roster->second.front();
        if (!member || member == id || root(member) != id || (card != id && card != member)) return disabled;
        const auto* company = lookup(id);
        const auto* body = lookup(member);
        const auto usable = [&](const auto* unit) {
            return unit && !unit->script_hidden && !unit->script_unselectable && !unit->arrival_hidden()
                && (!unit->durability || unit->durability->hull.raw() > 0) && controlled(*unit);
        };
        if (!usable(company) || !usable(body) || body->owner != company->owner
            || !land.deployment_clip(body->type_id, true) || !land.deployment_clip(body->type_id, false)) return disabled;
        const auto* profile = abilities.find(body->type_id);
        const auto index = profile ? sim::tactical::ability_slot(*profile, kind) : std::nullopt;
        if (!index || *index >= body->abilities.size() || profile->abilities[*index].expiration_frames) return disabled;
        const auto& slot = body->abilities[*index];
        if (slot.kind != kind || !allowed(id, member)) return disabled;
        if (slot.active) return {AbilityStatus::active};
        return slot.ready ? UnitAbilityState{} : disabled;
    }

    // WLAB-03/33/34: the physical holder owns the clock even on a company card.
    [[nodiscard]] UnitAbilityState control_state(sim::EntityId card, sim::tactical::AbilityKind kind,
        const auto& lookup, const auto& controlled, const sim::tactical::LandSessionContent& land) const {
        const UnitAbilityState disabled{AbilityStatus::disabled};
        const auto id = root(card);
        const auto roster = members.find(id);
        const auto* company = lookup(id);
        if (!company || !controlled(*company) || roster == members.end()) return disabled;
        for (const auto member : roster->second) {
            const auto* unit = lookup(member);
            if (!unit || root(member) != id || unit->owner != company->owner || !controlled(*unit)
                || unit->script_hidden || unit->script_unselectable || unit->arrival_hidden()
                || (unit->durability && unit->durability->hull.raw() <= 0)) continue;
            if (kind == sim::tactical::AbilityKind::force_confuse && !land.confusion.contains(unit->type_id)) continue;
            if (kind == sim::tactical::AbilityKind::cable_attack && !land.cables.contains(unit->type_id)) continue;
            if (kind == sim::tactical::AbilityKind::targeted_hack) {
                const auto rule = land.hacks.find(company->type_id);
                if (rule == land.hacks.end() || unit->type_id != rule->second.member) continue;
                unit = company;
            }
            if (kind == sim::tactical::AbilityKind::tactical_bribe && !land.bribes.contains(unit->type_id)) continue;
            if (kind == sim::tactical::AbilityKind::area_effect_convert && !land.conversion_blasts.contains(unit->type_id)) continue;
            if (kind == sim::tactical::AbilityKind::capture_vehicle && !land.vehicle_thieves.contains(unit->type_id)) continue;
            for (const auto& slot : unit->abilities) {
                if (slot.kind != kind || slot.active) continue;
                if (slot.ready) return {};
                if (slot.total_frames && slot.remaining_frames)
                    return {AbilityStatus::recharging, 1.0 - static_cast<double>(slot.remaining_frames) / slot.total_frames};
            }
        }
        return disabled;
    }

    // A company card issues one command to its physical holders. The wrapper's own timer
    // never runs for a delegated switch, so only member slots can supply the countdown.
    [[nodiscard]] UnitAbilityState attack_state(sim::EntityId card, sim::tactical::AbilityKind kind,
        const auto& lookup, const auto& controlled, const sim::tactical::LandSessionContent& land,
        const sim::tactical::AbilityTable& abilities) const {
        const UnitAbilityState disabled{AbilityStatus::disabled};
        const auto id = root(card);
        const auto* company = lookup(id);
        const auto roster = members.find(id);
        if (!company || !controlled(*company) || roster == members.end()) return disabled;
        bool holder = false, live_card = card == id, active = false;
        std::optional<double> progress;
        for (const auto member : roster->second) {
            const auto* body = lookup(member);
            if (!body || member == id) continue;
            const auto* profile = abilities.find(body->type_id);
            const auto index = profile ? sim::tactical::ability_slot(*profile, kind) : std::nullopt;
            if (!index) continue;
            if (root(member) != id || !controlled(*body) || body->owner != company->owner
                || body->script_hidden || body->script_unselectable || body->arrival_hidden()
                || (body->durability && body->durability->hull.raw() <= 0)
                || *index >= body->abilities.size()) return disabled;
            // WLU-01: a LURE that lists no type still switches on.
            if (kind != sim::tactical::AbilityKind::lure && !land.attack(body->type_id, kind)) return disabled;
            const auto& slot = body->abilities[*index];
            if (slot.kind != kind || (slot.active && kind != sim::tactical::AbilityKind::lure)
                || (holder && slot.active != active)) return disabled;
            active = slot.active;
            holder = true;
            live_card = live_card || member == card;
            if (active || slot.ready) continue;
            if (!slot.remaining_frames || !slot.total_frames) return disabled;
            progress = std::min(progress.value_or(1.0), 1.0 - static_cast<double>(slot.remaining_frames) / slot.total_frames);
        }
        if (!holder || !live_card) return disabled;
        if (active) return {AbilityStatus::active, 1.0};
        if (progress) return {AbilityStatus::recharging, std::clamp(*progress, 0.0, 1.0)};
        return {};
    }

    // WLAB-03: a delegated ability acts on physical holders. The wrapper only carries the order.
    [[nodiscard]] UnitAbilityState member_state(sim::tactical::AbilityKind kind, sim::EntityId card, const auto& lookup, const auto& controlled,
                                              const auto& allowed, const sim::tactical::AbilityTable& abilities) const {
        const UnitAbilityState disabled{AbilityStatus::disabled};
        const auto id = root(card);
        const auto roster = members.find(id);
        if (!id || roster == members.end() || roster->second.empty()) return disabled;
        const auto usable = [&](const auto& unit) {
            return !unit.script_hidden && !unit.script_unselectable && !unit.arrival_hidden()
                && (!unit.durability || unit.durability->hull.raw() > 0) && controlled(unit);
        };
        const auto* company = lookup(id);
        if (!company || !usable(*company)) return disabled;

        sim::EntityId leader{};
        std::vector<sim::EntityId> holders;
        std::optional<bool> active;
        bool timed = false, untimed = false;
        double remaining = 0.0;
        std::optional<double> recharge;
        for (const auto member : roster->second) {
            const auto* body = lookup(member);
            if (!body) continue; // the card roster outlives casualties
            if (!member || member == id || root(member) != id || body->owner != company->owner || !usable(*body))
                return disabled;
            if (!leader || member < leader) leader = member;
            const auto* profile = abilities.find(body->type_id);
            const auto index = profile ? sim::tactical::ability_slot(*profile, kind) : std::nullopt;
            if (!index) {
                // WLAB-16: the whole squad must have a jump request to lift off.
                if (kind == sim::tactical::AbilityKind::jet_pack) return disabled;
                continue;
            }
            if (kind == sim::tactical::AbilityKind::force_sight
                && std::none_of(profile->special.begin(), profile->special.end(), [](const auto& handler) {
                    return handler.kind == sim::tactical::SpecialAbilityKind::force_sight && handler.land_channel;
                })) continue;
            if (*index >= body->abilities.size()) return disabled;
            const auto& slot = body->abilities[*index];
            if (slot.kind != kind || (active && *active != slot.active)) return disabled;
            if (kind == sim::tactical::AbilityKind::shield_flare && slot.ready && !slot.active
                && (!body->durability || !body->durability->shields || body->durability->shields->raw() <= 0)) return disabled;
            active = slot.active;
            holders.push_back(member);
            if (slot.active) {
                remaining = std::max(remaining, slot.total_frames == 0 ? 1.0
                    : static_cast<double>(slot.remaining_frames) / slot.total_frames);
            } else {
                if (profile->abilities[*index].expiration_frames) timed = true;
                else untimed = true;
                if (slot.ready) continue;
                if (!slot.remaining_frames || !slot.total_frames) return disabled;
                const double done = 1.0 - static_cast<double>(slot.remaining_frames) / slot.total_frames;
                recharge = std::min(recharge.value_or(1.0), done);
            }
        }
        if (!active.has_value()) return disabled;
        std::sort(holders.begin(), holders.end());
        if (card != id && !std::binary_search(holders.begin(), holders.end(), card)) return disabled;
        if (!allowed(id, holders, *active)) return disabled;
        // The surviving leader chooses the destination. Its loss must not strand an active group.
        if (*active) return {AbilityStatus::active, std::clamp(remaining, 0.0, 1.0)};
        // Different finite timers eventually clear. Mixed finite and unbounded timers could strand a holder.
        if ((kind == sim::tactical::AbilityKind::hunt && leader != holders.front()) || (timed && untimed)) return disabled;
        if (recharge) return {AbilityStatus::recharging, std::clamp(*recharge, 0.0, 1.0)};
        return {};
    }

    // WLAB-12: both company cards and individual member cards switch the whole company.
    [[nodiscard]] UnitAbilityState state(sim::EntityId card, const auto& lookup, const auto& allowed,
                                         const sim::tactical::AbilityTable& abilities,
                                         sim::tactical::AbilityKind kind = sim::tactical::AbilityKind::spread_out) const {
        const UnitAbilityState disabled{AbilityStatus::disabled};
        const auto id = root(card);
        const auto roster = members.find(id);
        if (id == sim::invalid_entity_id || roster == members.end() || roster->second.empty()) return disabled;
        const auto* company = lookup(id);
        if (!company || !allowed(*company)) return disabled;

        // WLAB-03: the first matching slot on each live holder participates, including the root.
        bool any_active = false;
        bool any_inactive = false;
        bool timed = false;
        bool untimed = false;
        bool blocked = false;
        double remaining = 0.0;
        std::optional<double> recharge;
        const auto visit = [&](const sim::tactical::TacticalInstance& holder) {
            for (std::size_t index = 0; index < holder.abilities.size(); ++index) {
                const auto& slot = holder.abilities[index];
                if (slot.kind != kind) continue;
                if (kind != sim::tactical::AbilityKind::spread_out && kind != sim::tactical::AbilityKind::detonate_remote_bomb) {
                    const auto* profile = abilities.find(holder.type_id);
                    if (!profile || index >= profile->abilities.size() || !profile->abilities[index].land_payload) continue;
                }
                if (slot.active) {
                    any_active = true;
                    remaining = std::max(remaining, slot.total_frames == 0 ? 1.0
                        : static_cast<double>(slot.remaining_frames) / slot.total_frames);
                } else {
                    any_inactive = true;
                    if (slot.ready) {
                        // Ready slots publish no duration. Statuses follow the resolved profile in order.
                        const auto* profile = abilities.find(holder.type_id);
                        if (profile && index < profile->abilities.size() && profile->abilities[index].kind == slot.kind) {
                            if (profile->abilities[index].expiration_frames) timed = true;
                            else untimed = true;
                        }
                        break;
                    }
                    if (slot.remaining_frames && slot.total_frames) {
                        const double done = 1.0 - static_cast<double>(slot.remaining_frames) / slot.total_frames;
                        recharge = std::min(recharge.value_or(1.0), done);
                    } else blocked = true;
                }
                break;
            }
        };
        if (kind == sim::tactical::AbilityKind::spread_out) visit(*company);
        bool live_card = card == id;
        for (const auto member : roster->second) {
            const auto* instance = lookup(member);
            if (!instance) continue;
            if (member == card) live_card = true;
            visit(*instance);
        }
        // One order reaches every holder. A partial switch cannot safely be retried on just the others.
        if (!live_card || (!any_active && !any_inactive)) return disabled;
        if (any_active && any_inactive) return disabled;
        if (any_active) return {AbilityStatus::active, std::clamp(remaining, 0.0, 1.0)};
        if (recharge) return {AbilityStatus::recharging, std::clamp(*recharge, 0.0, 1.0)};
        // WLAB-03: expiry would strand the untimed holders on, with no clean company switch-off.
        return blocked || (timed && untimed) ? disabled : UnitAbilityState{};
    }

    [[nodiscard]] std::optional<TacticalIntent> intent(const AbilityRequest& request, const AbilityState& states) const {
        const auto kind = land_toggle_kind(request.ability);
        using Kind = sim::tactical::AbilityKind;
        const bool on = request.kind == AbilityRequest::Kind::activate;
        const bool payload_point = kind == Kind::proximity_mines || kind == Kind::radioactive_contaminate;
        const bool point = payload_point || (on && (kind == Kind::fow_reveal_ping || kind == Kind::jet_pack || kind == Kind::barrage));
        const bool aimed = kind == Kind::force_telekinesis || kind == Kind::force_lightning
            || kind == Kind::sticky_bomb || kind == Kind::place_remote_bomb || kind == Kind::summon
            || kind == Kind::flame_thrower || kind == Kind::berserker
            || kind == Kind::infection || kind == Kind::saber_throw
            || (on && (kind == Kind::capture_vehicle || kind == Kind::cable_attack
                || kind == Kind::tactical_bribe || kind == Kind::targeted_hack));
        const bool object = aimed || (on && (kind == Kind::targeted_invulnerability
            || kind == Kind::targeted_repair || kind == Kind::maximum_firepower));
        if (kind == Kind::none || request.targeted != (point || object) || request.position.has_value() != point
            || (request.target != sim::invalid_entity_id) != object) return std::nullopt;
        if (!on && request.kind != AbilityRequest::Kind::deactivate) return std::nullopt;
        TacticalIntent result;
        result.verb = TacticalVerb::ability;
        result.unit_ability = kind;
        if (request.position) result.destination = *request.position;
        result.ability_action = on ? sim::tactical::AbilityAction::activate : sim::tactical::AbilityAction::deactivate;
        result.origin = aimed || payload_point ? CommandOrigin::world_click : CommandOrigin::hud_button;
        result.target = request.target;
        // CBA-09 chooses the direction for the group. Recheck each company before sending it.
        for (const auto card : request.units) {
            const auto current = states.state(card, request.ability);
            if (on && (!current || current->status != AbilityStatus::ready)) continue;
            if (!on && (!current || current->status != AbilityStatus::active)) return std::nullopt;
            result.units.push_back(root(card));
        }
        if (result.units.empty()) return std::nullopt;
        std::sort(result.units.begin(), result.units.end());
        result.units.erase(std::unique(result.units.begin(), result.units.end()), result.units.end());
        return result;
    }
};

} // namespace eawr::presentation::ui
