#include "eawr/sim/tactical/land_abilities.hpp"

#include <algorithm>
#include <limits>
#include <memory>

// Land ability effects, group G2 (#3239, docs/behaviour/walks/land-abilities.md WLAB-12 to WLAB-19, WLAB-37, WLAB-71). The G1
// switch owns the slot, the gate and the timers; a kind's effect is what is left once those ran. The speed, damage and
// weapon-delay multipliers, the spread-out spacing and the diminishing-firepower flag are not applied here: they are
// read by the consumers of the land speed, formation and combat contexts (#1451) through the land_ability_inputs query.
namespace eawr::sim::tactical {
namespace {

// WLAB-20: the command switches a behaviour, with no player-supplied target.
// The squad transition clears targets once and the leader selects the patrol point.
class HuntEffect final : public LandAbilityEffect {
public:
    [[nodiscard]] AbilityTargetRule target_rule() const override { return {false, false}; }
};

// WLAB-29/38: the shared projectile phase reads the active slots and laser handler.
class UntargetedEffect final : public LandAbilityEffect {
public:
    [[nodiscard]] AbilityTargetRule target_rule() const override { return {false, false}; }
};

// WLAB-12 (PR A): SPREAD_OUT. The slot flags of the container and of every member that holds the ability are G1's delegation
// (WLAB-03); the formation rebuild has no runtime object in the land session yet (docs/behaviour/walks/land-pathing.md,
// WLPA-27: runtime row reassignment is missing), so the switch changes the slot alone and the spacing factor is an input.
class SpreadOutEffect final : public LandAbilityEffect {};

// WLAB-14: SPRINT. The multipliers of the row (speed, damage taken) are read from the active slot, not applied here. The reset of
// the parent container's formation state on a switch-on is deferred with the formation consumer (#1451): there is no runtime
// formation state of a container to reset yet.
class SprintEffect final : public LandAbilityEffect {};

// WLAB-35: the timed land barrage aims at a fixed point, never a tracked unit.
class BarrageEffect final : public LandAbilityEffect {
public:
    [[nodiscard]] bool admit(const AbilityUse& use) const override { return use.position.has_value(); }
    [[nodiscard]] AbilityTargetRule target_rule() const override {
        AbilityTargetRule rule;
        rule.object = false;
        return rule;
    }
};

// WLAB-37: land combat consumes the selected victim and override for the duration of the slot.
class MaximumFirepowerEffect final : public LandAbilityEffect {};

// WLAB-15: STIM_PACK. A switch-on first takes Damage_Percent_When_Activated of the unit's maximum health from it, then
// behaves like SPRINT (speed and weapon-delay multipliers of the row).
class StimPackEffect final : public LandAbilityEffect {
public:
    void switched(const AbilityUse& use, const bool on) const override {
        if (!on || use.world == nullptr || use.ability == nullptr || use.ability->activation_damage.raw() <= 0) return;
        use.world->damage_self(use.unit, use.ability->activation_damage);
    }
};

// WLAB-16 (PR B): JET_PACK is a targeted-location ability. It refuses a point farther than Effective_Radius when that is 0 or
// more (the stock -1 is unlimited), then records the jump as pending with the secondary locomotor in use. The jump itself (the
// one-object coordinated move that follows) belongs to the land movement (#7084). The recharge-at-once timer is G1's.
class JetPackEffect final : public LandAbilityEffect {
public:
    [[nodiscard]] bool admit(const AbilityUse& use) const override {
        if (!use.position) return false;
        if (use.world != nullptr && use.world->jump_in_flight(use.unit)) return false;
        if (use.world == nullptr || use.ability == nullptr || use.ability->effective_radius.raw() < 0) return true;
        const auto distance = use.world->planar_distance(use.unit, *use.position);
        return distance && *distance <= use.ability->effective_radius;
    }
    void switched(const AbilityUse& use, const bool on) const override {
        if (on && use.world != nullptr && use.position) use.world->request_jump(use.unit, *use.position);
    }
    [[nodiscard]] AbilityTargetRule target_rule() const override {
        AbilityTargetRule rule;
        rule.object = false;
        return rule;
    }
    // The jump's reach is its Effective_Radius (admit), never the holder's weapon range: the range context names no limit.
    [[nodiscard]] AbilityRangeContext range() const override {
        AbilityRangeContext context;
        context.activation_max = math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        return context;
    }
};

// WLAB-17 (PR B): DEPLOY. Either way the unit stops (it leaves its movement and ends on a stop order) and its deploy phase
// follows the switch. The targeting notification of a switch-off and the weapon gate of a deployed unit belong to land combat.
class DeployEffect final : public LandAbilityEffect {
public:
    void switched(const AbilityUse& use, const bool on) const override {
        if (use.world != nullptr) use.world->set_deployed(use.unit, on);
    }
};

class PayloadEffect final : public LandAbilityEffect {
public:
    bool admit(const AbilityUse& use) const override {
        if (use.kind == AbilityKind::detonate_remote_bomb) return !use.position && !use.target;
        if (!use.ability || !use.ability->land_payload) return false;
        // WLAB-40/41: a bomb is thrown at a unit, never at bare ground.
        if (thrown_bomb_kind(use.kind) || use.kind == AbilityKind::summon) return use.target && !use.position;
        if (ability_kind_flags(use.kind).targeted) return use.position && !use.target;
        return !use.position && !use.target;
    }
    AbilityTargetRule target_rule() const override {
        return {true, true, AbilityTargetRelation::hostile};
    }
};

// WLAB-18 (PR C): ROCKET_ATTACK is modal: the slot goes on or off and the expiration timer follows, both G1's. The effect has
// nothing of its own: the mode is read by the weapon gate, which takes the active slot as rocket_attack in the combat world
// (the same copy a space body gets). `Targeting_Max_Attack_Distance` of the ability has no consumer yet (U-LAB-7).
class ControlEffect final : public LandAbilityEffect {
public:
    [[nodiscard]] bool controls_units() const noexcept override { return true; }
};

class RocketAttackEffect final : public LandAbilityEffect {};

// WLAB-19 (PR C): SWAP_WEAPONS is modal and runs no timer. Each switch toggles the unit's current projectile index between 0 and
// 1; a type with one projectile type does nothing and the switch still succeeds. Only the index is kept: the land weapon fire
// (#1451) reads it. A switch with no world (an expiry) changes nothing; the kind has no expiry.
class SwapWeaponsEffect final : public LandAbilityEffect {
public:
    void switched(const AbilityUse& use, const bool) const override {
        if (use.world != nullptr) use.world->swap_weapon(use.unit);
    }
};

// WLAB-25: a ground ping aims at a point and a protection blast names a friendly actor.
class SpawnProjectileEffect final : public LandAbilityEffect {
public:
    explicit SpawnProjectileEffect(AbilityTargetRule rule) : rule_(rule) {}
    [[nodiscard]] AbilityTargetRule target_rule() const override { return rule_; }
    [[nodiscard]] AbilityRangeContext range() const override {
        AbilityRangeContext range;
        range.activation_max = math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        return range;
    }
    [[nodiscard]] bool admit(const AbilityUse& use) const override {
        return use.world && use.ability && use.ability->spawned && use.world->can_spawn_projectile(use);
    }
    void switched(const AbilityUse& use, bool on) const override {
        if (on && use.world) use.world->spawn_projectile(use);
    }
private:
    AbilityTargetRule rule_;
};

class LandChannelEffect final : public LandAbilityEffect {
public:
    explicit LandChannelEffect(const bool targeted) : targeted_(targeted) {}
    [[nodiscard]] AbilityTargetRule target_rule() const override {
        return {targeted_, false, AbilityTargetRelation::friendly};
    }
    [[nodiscard]] AbilityRangeContext range() const override {
        AbilityRangeContext context;
        // WLAB-68: the matching team member and nested handler determine repair range.
        context.activation_max = math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        return context;
    }
    [[nodiscard]] bool admit(const AbilityUse& use) const override {
        return use.world && use.handler && use.handler->land_channel && use.world->can_start_channel(use);
    }
    void switched(const AbilityUse& use, const bool on) const override {
        if (on && use.world) use.world->start_channel(use);
    }
private:
    bool targeted_;
};

// The session owns the named profiles and the ongoing casts. No point fallback for a hold.
class LandAttackEffect final : public LandAbilityEffect {
public:
    [[nodiscard]] bool named_attack() const override { return true; }
    [[nodiscard]] AbilityTargetRule target_rule() const override {
        return {true, false, AbilityTargetRelation::hostile};
    }
};

} // namespace

std::shared_ptr<const LandAbilityEffects> make_land_ability_effects() {
    auto effects = std::make_shared<LandAbilityEffects>();
    const auto payload = std::make_shared<PayloadEffect>();
    effects->rows = {
        {AbilityKind::self_destruct, payload},
        {AbilityKind::untargeted_sticky_bomb, payload},
        {AbilityKind::sticky_bomb, payload},
        {AbilityKind::proximity_mines, payload},
        {AbilityKind::place_remote_bomb, payload},
        {AbilityKind::detonate_remote_bomb, payload},
        {AbilityKind::radioactive_contaminate, payload},
        {AbilityKind::summon, payload},
        {AbilityKind::deploy_troopers, payload},

        // WLAB-33/34: roster changes need the session's ordered command commit.
        {AbilityKind::force_confuse, std::make_shared<ControlEffect>()},
        {AbilityKind::cable_attack, std::make_shared<ControlEffect>()},
        {AbilityKind::area_effect_convert, std::make_shared<ControlEffect>()},
        {AbilityKind::tactical_bribe, std::make_shared<ControlEffect>()},
        {AbilityKind::targeted_hack, std::make_shared<ControlEffect>()},
        {AbilityKind::capture_vehicle, std::make_shared<ControlEffect>()},
        {AbilityKind::eject_vehicle_thief, std::make_shared<ControlEffect>()},
        {AbilityKind::shield_flare, std::make_shared<UntargetedEffect>()},
        {AbilityKind::missile_shield, std::make_shared<UntargetedEffect>()},
        {AbilityKind::laser_defense, std::make_shared<UntargetedEffect>()},
        {AbilityKind::flame_thrower, std::make_shared<LandAttackEffect>()},
        {AbilityKind::berserker, std::make_shared<LandAttackEffect>()},
        {AbilityKind::infection, std::make_shared<LandAttackEffect>()},
        {AbilityKind::saber_throw, std::make_shared<LandAttackEffect>()},
        {AbilityKind::force_lightning, std::make_shared<LandAttackEffect>()},
        {AbilityKind::drain_life, std::make_shared<LandAttackEffect>()},
        {AbilityKind::area_effect_stun, std::make_shared<LandAttackEffect>()},
        {AbilityKind::stun, std::make_shared<LandAttackEffect>()},
        {AbilityKind::force_telekinesis, std::make_shared<LandAttackEffect>()},
        {AbilityKind::force_whirlwind, std::make_shared<LandAttackEffect>()},
        {AbilityKind::lure, std::make_shared<LandAbilityEffect>()},
        // WLAB-36: the shared slot supplies the mode multipliers and countdown.
        {AbilityKind::power_to_weapons, std::make_shared<LandAbilityEffect>()},
        {AbilityKind::stealth, std::make_shared<LandAbilityEffect>()},
        {AbilityKind::force_cloak, std::make_shared<LandAbilityEffect>()},
        {AbilityKind::hunt, std::make_shared<HuntEffect>()},
        {AbilityKind::deploy, std::make_shared<DeployEffect>()},
        {AbilityKind::spread_out, std::make_shared<SpreadOutEffect>()},
        {AbilityKind::jet_pack, std::make_shared<JetPackEffect>()},
        {AbilityKind::sprint, std::make_shared<SprintEffect>()},
        {AbilityKind::barrage, std::make_shared<BarrageEffect>()},
        {AbilityKind::maximum_firepower, std::make_shared<MaximumFirepowerEffect>()},
        {AbilityKind::stim_pack, std::make_shared<StimPackEffect>()},
        {AbilityKind::swap_weapons, std::make_shared<SwapWeaponsEffect>()},
        {AbilityKind::rocket_attack, std::make_shared<RocketAttackEffect>()},
        {AbilityKind::fow_reveal_ping, std::make_shared<SpawnProjectileEffect>(AbilityTargetRule{false, true})},
        {AbilityKind::targeted_invulnerability,
            std::make_shared<SpawnProjectileEffect>(AbilityTargetRule{true, false, AbilityTargetRelation::friendly})},
        {AbilityKind::force_sight, std::make_shared<LandChannelEffect>(false)},
        {AbilityKind::targeted_repair, std::make_shared<LandChannelEffect>(true)},
    };
    std::sort(effects->rows.begin(), effects->rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return effects;
}

} // namespace eawr::sim::tactical
