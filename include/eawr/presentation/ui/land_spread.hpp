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
    if (name == "HUNT") return Kind::hunt;
    return Kind::none;
}

struct LandAbilityCards {
    const std::map<sim::EntityId, sim::EntityId>& company_of;
    const std::map<sim::EntityId, std::vector<sim::EntityId>>& members;

    [[nodiscard]] sim::EntityId root(sim::EntityId card) const {
        const auto member = company_of.find(card);
        return member == company_of.end() ? card : member->second;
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

    // WLAB-03/20: Hunt acts on physical holders. The wrapper only carries the order.
    [[nodiscard]] UnitAbilityState hunt_state(sim::EntityId card, const auto& lookup, const auto& controlled,
                                              const auto& allowed, const sim::tactical::AbilityTable& abilities) const {
        constexpr auto kind = sim::tactical::AbilityKind::hunt;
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
            if (!index) continue;
            if (*index >= body->abilities.size()) return disabled;
            const auto& slot = body->abilities[*index];
            if (slot.kind != kind || (active && *active != slot.active)) return disabled;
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
        if (leader != holders.front() || (timed && untimed)) return disabled;
        if (recharge) return {AbilityStatus::recharging, std::clamp(*recharge, 0.0, 1.0)};
        return {};
    }

    // WLAB-12: both company cards and individual member cards switch the whole company.
    [[nodiscard]] UnitAbilityState state(sim::EntityId card, const auto& lookup, const auto& allowed,
                                         const sim::tactical::AbilityTable& abilities) const {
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
                if (slot.kind != sim::tactical::AbilityKind::spread_out) continue;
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
        visit(*company);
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
        if (kind == sim::tactical::AbilityKind::none || request.targeted
            || request.target != sim::invalid_entity_id || request.position) return std::nullopt;
        const bool on = request.kind == AbilityRequest::Kind::activate;
        if (!on && request.kind != AbilityRequest::Kind::deactivate) return std::nullopt;
        TacticalIntent result;
        result.verb = TacticalVerb::ability;
        result.unit_ability = kind;
        result.ability_action = on ? sim::tactical::AbilityAction::activate : sim::tactical::AbilityAction::deactivate;
        result.origin = CommandOrigin::hud_button;
        // AB-09 chooses the direction for the group. Recheck each company before sending it.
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
