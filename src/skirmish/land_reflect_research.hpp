#pragma once

#include "eawr/core/text.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "eawr/skirmish/land_start.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <span>

namespace eawr::skirmish::detail {

// Provisional menus for the land start only. The public economy builder
// cannot establish a physical hit pair and keeps these switches disabled.
[[nodiscard]] core::Result<sim::tactical::EconomyRules> land_pad_economy(
    const SkirmishStart& start, const StartInputs& inputs, const units::UnitTables& tables,
    const LandStartBindings& bindings, std::span<const units::UnitType> placed_menus);

void bind_land_command_sources(sim::tactical::EconomyRules& rules, const sim::tactical::TacticalSetup& setup,
    std::span<const units::UnitTables* const> tables);

// WRB-05. Only a single named switch can proceed to physical binding. It lists its
// types; a category beside them adds nothing.
inline bool land_reflector_upgrade(const units::UnitType& type) {
    const auto& p = type.production;
    if (p.ability_enables.size() != 1) return false;
    const auto& rule = p.ability_enables.front();
    return !rule.ability_name.empty() && !rule.types.empty() && rule.all_allies
        && p.current_allies == 1U && type.inactive_abilities.size() == 1 && core::iequals(p.production_queue, "Tactical_Upgrades")
        && !p.increments_tech && !p.level_up && p.next_level.empty() && p.combat_bonuses.empty()
        && p.income.empty() && p.income_bonuses.empty() && p.bounties.empty() && p.stealth_duration_bonuses.empty()
        && p.battlefield_bonuses.empty() && p.retreat_prevention.empty() && type.lua_script.empty()
        && type.abilities.empty() && type.team_abilities.empty() && type.special_abilities.empty()
        && type.team_special_abilities.empty() && type.special_unlocks.empty() && !type.consume_after_special_fire;
}

// WRB-05/06 and LC-27. The company is the purchase and command identity.
// Only its physical members can take a hit or supply the attacker's mask.
inline void bind_land_reflectors(LandStart& land) {
    using namespace sim::tactical;
    const auto& content = land.content;
    auto& rules = land.content.economy;
    if (std::none_of(rules.upgrades.begin(), rules.upgrades.end(),
            [](const auto& row) { return !row.ability_enables.empty(); })) return;

    // Include future company purchases and pad buildings for each actual side. Decoding the
    // other factions' factories in the same pad table gives them no army.
    std::map<PlayerId, std::set<TypeId>> members;
    for (const auto& player : land.start.setup.players) {
        if (!rules.player(player.player_id) || (!rules.pads.capture.empty() && player.player_id == rules.pads.neutral)
            || std::binary_search(content.combat.pad_neutral_factions.begin(), content.combat.pad_neutral_factions.end(),
                player.faction_id)) continue;
        auto& types = members[player.player_id];
        std::set<TypeId> companies;
        for (const auto& unit : land.start.setup.units)
            if (unit.owner == player.player_id) companies.insert(unit.type_id);
        for (const auto& menu : rules.menus) {
            if (menu.faction != player.faction_id) continue;
            for (const auto& option : menu.options) {
                if (!option.available) continue;
                if (menu.station_producer) {
                    if (option.kind == BuildKind::unit) companies.insert(option.type);
                } else if (option.kind == BuildKind::structure) {
                    // WBP-16: a pad's choice is the unfinished type; its result is the body that stands.
                    if (const auto* child = rules.pads.child(option.type)) types.insert(child->constructed);
                }
            }
        }
        for (const auto& company : content.land.companies) if (companies.erase(company.type))
            for (const auto& member : company.members) types.insert(member.type);
        // What remains stands on the map as itself: a building or another single body.
        types.insert(companies.begin(), companies.end());
    }

    const auto handler_for = [&](const AbilityEnableRule& rule, TypeId id) -> const SpecialAbilityProfile* {
        const auto* profile = content.abilities.find(id);
        const SpecialAbilityProfile* found = nullptr;
        if (profile) for (const auto& handler : profile->special) {
            if (handler.kind != SpecialAbilityKind::redirect_blaster || !core::iequals(handler.name, rule.ability_name)) continue;
            if (found || !handler.filter.applicable_categories || handler.initially_enabled != false
                || handler.market_purchase_required || handler.causes_despawn
                || handler.turn_to_face_unblockable || handler.redirect_chance.raw() || handler.block_chance.raw() <= 0
                || handler.reaction_arc.raw() <= 0) return nullptr;
            found = &handler;
        }
        return found;
    };
    const auto can_hit = [&](TypeId id, const CombatProfile& target, const DurabilityProfile& health,
                             const SpecialAbilityProfile& handler) {
        const auto* shooter = content.combat.find(id);
        const auto* body = content.durability.find(id);
        if (!body || body->max_hull.raw() <= 0 || !shooter || !shooter->max_attack_distance
            || shooter->max_attack_distance->raw() <= 0
            || !special_type_matches(handler.filter, id, shooter->category_bits)
            || (shooter->attack_category_restrictions & target.category_bits)) return false;
        return std::any_of(shooter->weapons.begin(), shooter->weapons.end(), [&](const auto& weapon) {
            const auto& shot = weapon.shot;
            return !weapon.requires_manual_target && (!weapon.manual_turret_required || weapon.manual_turret)
                && !(weapon.category_restrictions & target.category_bits) && weapon.range.raw() > 0
                && shot && shot->redirect_blockable && shot->damage.raw() > 0 && shot->hitpoint_damage
                && armor_multiplier(*content.durability.damage, shot->damage_type, health.armor_type).raw() > 0
                && shot->damage_delay.raw() == 0 && shot->speed.raw() > 0 && shot->max_travel.raw() > 0;
        });
    };
    const auto eligible = [&](FactionId faction, const AbilityEnableRule& rule, TypeId id) {
        const auto* handler = handler_for(rule, id);
        const auto* target = content.combat.find(id);
        const auto* health = content.durability.find(id);
        if (!content.durability.damage || !handler || !target || !target->valid_target || !target->collision
            || !target->living_projectile_collision || !health || health->max_hull.raw() <= 0 || health->scenario_invulnerable)
            return false;
        // Menus are per faction. A mirror match cannot use the other
        // team's qualifying opponent to justify a purchase on this team.
        bool present = false;
        for (const auto& owner : land.start.setup.players) {
            const auto own = members.find(owner.player_id);
            if (owner.faction_id != faction || own == members.end()) continue;
            present = true;
            if (!own->second.contains(id)) return false;
            if (std::none_of(land.start.setup.players.begin(), land.start.setup.players.end(), [&](const auto& enemy) {
                const auto other = members.find(enemy.player_id);
                return enemy.team_id != owner.team_id && other != members.end()
                    && std::any_of(other->second.begin(), other->second.end(),
                        [&](TypeId type) { return can_hit(type, *target, *health, *handler); });
            })) return false;
        }
        return present;
    };

    // A logical variant outside every producer menu is not an owned source.
    std::erase_if(rules.upgrades, [&](const auto& profile) {
        return !profile.ability_enables.empty() && std::none_of(rules.menus.begin(), rules.menus.end(), [&](const auto& menu) {
            return menu.station_producer && menu.find(profile.type);
        });
    });
    for (auto& profile : rules.upgrades) for (auto& rule : profile.ability_enables) {
        std::erase_if(rule.applicable, [&](TypeId id) {
            return std::none_of(rules.menus.begin(), rules.menus.end(), [&](const auto& menu) {
                const auto* option = menu.find(profile.type);
                return menu.station_producer && option && option->available && eligible(menu.faction, rule, id);
            });
        });
    }
    for (auto& menu : rules.menus) for (auto& option : menu.options) {
        if (!option.available || option.kind != BuildKind::upgrade) continue;
        const auto* profile = rules.upgrade(option.type);
        if (!profile || profile->ability_enables.empty()) continue;
        const auto& rule = profile->ability_enables.front();
        if (!menu.station_producer || std::none_of(rule.applicable.begin(), rule.applicable.end(),
                [&](TypeId id) { return eligible(menu.faction, rule, id); })) {
            option.available = false;
            option.disabled_reason = "This battle has no eligible target and opposing projectile for this research.";
            continue;
        }
        // WPR-22: only sell a replacement when it improves the resolved
        // block on the same bodies and the previous object is required.
        const auto& prerequisites = option.requirements.prerequisites;
        const auto block_prerequisite = [&](TypeId type) {
            const auto* required = rules.upgrade(type);
            return required && !required->ability_enables.empty();
        };
        if (!profile->removes_previous && std::none_of(prerequisites.begin(), prerequisites.end(), block_prerequisite)) continue;
        const auto* previous = rules.upgrade(profile->removes_previous);
        const bool improves = previous && previous->ability_enables.size() == 1
            && std::find(prerequisites.begin(), prerequisites.end(), previous->type) != prerequisites.end()
            && previous->ability_enables.front().applicable == rule.applicable
            && std::all_of(rule.applicable.begin(), rule.applicable.end(), [&](TypeId id) {
                const auto* old = handler_for(previous->ability_enables.front(), id);
                const auto* next = handler_for(rule, id);
                return old && next && old->filter == next->filter && old->reaction_arc == next->reaction_arc
                    && old->max_redirect_angle == next->max_redirect_angle && old->block_chance < next->block_chance;
            });
        if (!improves) {
            option.available = false;
            option.disabled_reason = "This level cannot improve the previous block in this battle.";
        }
    }
}

} // namespace eawr::skirmish::detail
