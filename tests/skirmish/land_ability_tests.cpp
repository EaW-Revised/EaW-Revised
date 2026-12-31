// WLAB-01..WLAB-11, WLAB-77 (#3238, land abilities G1): the 75-name vocabulary and its flag table, the enabled gate in its
// documented order, the timer choice per kind, the range context, and the land session's switch: company delegation, the
// kinds that fail closed, targeted routing, expiry and recharge on the shared timers, and determinism (workers, reversed
// partitions, a checkpoint taken mid-ability, a replay). Synthetic content on a plain field; no game data.
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/presentation/live/ability_blasts.hpp"
#include "eawr/presentation/live/land_deployment.hpp"
#include "eawr/presentation/ui/land_spread.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/skirmish/land_fog.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "land_test_support.hpp"
#include "../support/reverse_partition_executor.hpp"
#include "../../src/sim/tactical/checkpoint_access_internal.hpp"
#include "../../src/sim/tactical/checkpoint_fields_internal.hpp"
#include "../../src/sim/tactical/land_checkpoint_fields_internal.hpp"
#include "../../src/sim/tactical/land_charge_internal.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <span>
#include <string>
#include <tuple>

namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
using sim::EntityId;
using sim::invalid_entity_id;
using Bytes = std::vector<std::uint8_t>;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
template <class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
void must(core::Result<void> result) { if (!result) throw std::runtime_error(result.error().message); }

// ---- the pure framework ---------------------------------------------------------------------------------------------

void charge_and_stock_contracts() {
    namespace math = sim::math;
    using session_detail::ChargeTrigger;
    using session_detail::LandCharge;
    const auto one = math::Fixed::from_raw(math::Fixed::scale);
    const auto two = math::Fixed::from_raw(2 * math::Fixed::scale);
    const auto locate = [&](EntityId id) -> std::optional<math::Vec3> {
        if (id == 7) return math::Vec3{one, {}, {}};
        return std::nullopt;
    };
    unsigned scans{};
    const auto scan = [&](PlayerId owner, math::Vec3 center, math::Fixed radius, auto inside) {
        ++scans;
        return owner == 1 && center.x == one && radius == one
            && !inside({two, one, {}}) && inside({two, {}, two});
    };
    LandCharge charge{1, 21, 7, {one, {}, {}}, ChargeTrigger::timer, 2, 3, 5, {}};
    expect(charge.valid(4) && !charge.valid(1) && !charge.valid(6)
        && !charge.detonation(4, 1, locate, scan)
        && charge.detonation(5, std::nullopt, locate, scan) == math::Vec3{two, {}, {}},
        "timed charges follow their host and ignore early remote commands");
    charge.host = 8;
    expect(!charge.detonation(5, 1, locate, scan), "missing hosts cannot redirect blasts to the origin");
    charge.host = invalid_entity_id;
    charge.trigger = ChargeTrigger::remote;
    expect(!charge.valid(4), "remote charges reject timer state");
    charge.deadline = 0;
    expect(charge.valid(4) && !charge.detonation(2, 1, locate, scan)
        && !charge.detonation(4, 2, locate, scan) && !charge.detonation(4, std::nullopt, locate, scan)
        && charge.detonation(4, 1, locate, scan) == charge.point, "only the placing player can fire an armed remote charge");
    charge.trigger = ChargeTrigger::proximity;
    expect(!charge.valid(4), "proximity charges require a positive radius");
    charge.radius = one;
    expect(charge.valid(4) && !charge.detonation(2, 1, locate, scan) && scans == 0
        && charge.detonation(3, std::nullopt, locate, scan) == charge.point && scans == 1,
        "only armed mines query candidates and the planar radius includes its boundary");
    expect(session_detail::LandDeployment{7, 8}.valid(3) && !session_detail::LandDeployment{7, 7}.valid(3)
        && !session_detail::LandDeployment{7, invalid_entity_id}.valid(3), "deployment needs a distinct tracked team");
}

void vocabulary_and_flags() {
    const auto vocabulary = ability_vocabulary();
    expect(vocabulary.size() == ability_vocabulary_count && ability_vocabulary_count == 75, "WLAB-01: the vocabulary has 75 kinds");
    std::set<std::string> names;
    std::set<std::uint8_t> kinds;
    bool lookups = true;
    for (std::size_t index = 0; index < vocabulary.size(); ++index) {
        names.insert(std::string(vocabulary[index].name));
        kinds.insert(static_cast<std::uint8_t>(vocabulary[index].kind));
        lookups = lookups && ability_vocabulary_index(vocabulary[index].kind) == index + 1
            && ability_kind_of_index(static_cast<std::uint32_t>(index + 1)) == vocabulary[index].kind
            && land_ability_kind(vocabulary[index].name) == vocabulary[index].kind
            && to_string(vocabulary[index].kind) == vocabulary[index].name;
    }
    expect(names.size() == 75 && kinds.size() == 75 && lookups, "WLAB-01: names, kinds and engine indices are one-to-one, and to_string names every kind");
    expect(vocabulary.front().name == "DEFEND" && vocabulary[6].name == "SPREAD_OUT" && vocabulary[12].name == "FORCE_TELEKINESIS"
        && vocabulary.back().name == "DEPLOY_SQUAD", "WLAB-01: the engine order (index 1 DEFEND, 7 SPREAD_OUT, 13 FORCE_TELEKINESIS, 75 DEPLOY_SQUAD)");
    expect(land_ability_kind("sprint") == AbilityKind::sprint && land_ability_kind("Stim_Pack") == AbilityKind::stim_pack,
        "WLAB-01: kind names match in any case");
    expect(land_ability_kind("NO_SUCH_KIND") == AbilityKind::none && land_ability_kind("GARRISON_NONE") == AbilityKind::none
        && ability_kind_of_index(0) == AbilityKind::none && ability_kind_of_index(76) == AbilityKind::none,
        "WLAB-02: a name or index outside the 75 is no kind");
    // The space kinds keep their replay bytes and their space spelling; the space lookup does not name a land kind.
    expect(static_cast<std::uint8_t>(AbilityKind::defend) == 1 && static_cast<std::uint8_t>(AbilityKind::lucky_shot) == 32
        && ability_kind("SPRINT") == AbilityKind::none && ability_kind("DEFEND") == AbilityKind::defend,
        "WLAB-01: the 32 space AbilityKind values are unchanged and space ability_kind() does not name a land kind");

    // WLAB-04: the flag table.
    const auto flags = [](const AbilityKind kind) { return ability_kind_flags(kind); };
    for (const auto kind : {AbilityKind::spread_out, AbilityKind::deploy, AbilityKind::rocket_attack, AbilityKind::missile_shield,
             AbilityKind::invulnerability, AbilityKind::swap_weapons, AbilityKind::stealth, AbilityKind::force_cloak,
             AbilityKind::capture_vehicle, AbilityKind::sensor_jamming, AbilityKind::hunt, AbilityKind::lure,
             AbilityKind::self_destruct, AbilityKind::sprint, AbilityKind::stim_pack})
        expect(flags(kind).modal, "WLAB-04: the named modal kinds are modal");
    for (const auto kind : {AbilityKind::force_telekinesis, AbilityKind::force_whirlwind, AbilityKind::force_lightning,
             AbilityKind::jet_pack, AbilityKind::flame_thrower, AbilityKind::sticky_bomb, AbilityKind::place_remote_bomb,
             AbilityKind::targeted_hack, AbilityKind::targeted_repair, AbilityKind::targeted_invulnerability,
             AbilityKind::deploy_troopers, AbilityKind::drain_life, AbilityKind::stun, AbilityKind::tactical_bribe})
        expect(!flags(kind).modal, "WLAB-04: the named instant kinds are not modal");
    expect(flags(AbilityKind::force_cloak).force_cancelled && flags(AbilityKind::force_cloak).modal,
        "WLAB-04: FORCE_CLOAK is the one Force power that is modal, and it is cancelled by Force disabling");
    std::size_t cancelled = 0, team = 0;
    for (const auto& entry : vocabulary) {
        cancelled += flags(entry.kind).force_cancelled ? 1 : 0;
        team += flags(entry.kind).team ? 1 : 0;
        expect(flags(entry.kind).nebula_disabled, "WLAB-04: every kind is disabled by a nebula");
    }
    expect(cancelled == 10, "WLAB-08: ten kinds are cancelled by Force disabling");
    expect(team == 5 && flags(AbilityKind::ion_cannon_shot).team && flags(AbilityKind::lucky_shot).team
        && flags(AbilityKind::targeted_hack).team && flags(AbilityKind::targeted_repair).team && flags(AbilityKind::buzz_droids).team,
        "WLAB-03: five team kinds");
    expect(flags(AbilityKind::hunt).behaviour == AbilityBehaviour::hunt && flags(AbilityKind::lure).behaviour == AbilityBehaviour::lure
        && flags(AbilityKind::deploy_troopers).behaviour == AbilityBehaviour::deploy_troopers
        && flags(AbilityKind::self_destruct).behaviour == AbilityBehaviour::self_destruct
        && flags(AbilityKind::sprint).behaviour == AbilityBehaviour::none, "WLAB-04: the four behaviour types");
    // Uninitialised entries read as the defaults.
    expect(ability_kind_flags(AbilityKind::none) == AbilityKindFlags{} && ability_kind_flags(static_cast<AbilityKind>(200)) == AbilityKindFlags{},
        "WLAB-04: an unknown kind reads as modal, nebula-disabled, not team");
    // WLAB-10 / WLAB-11: the routes.
    std::size_t targeted_only = 0, by_name = 0;
    for (const auto& entry : vocabulary) {
        targeted_only += flags(entry.kind).route == AbilityRoute::targeted_only ? 1 : 0;
        by_name += flags(entry.kind).route == AbilityRoute::handler_by_name ? 1 : 0;
    }
    expect(targeted_only == 18 && by_name == 9, "WLAB-10/11: eighteen kinds start only through a targeted order, nine look their handler up by name");
}

void timers() {
    // WLAB-09.
    expect(ability_timer(AbilityKind::deploy, true) == AbilityTimer::none && ability_timer(AbilityKind::swap_weapons, false) == AbilityTimer::none,
        "WLAB-09: DEPLOY and SWAP_WEAPONS have no timer");
    expect(ability_timer(AbilityKind::sprint, true) == AbilityTimer::expiration
        && ability_timer(AbilityKind::spread_out, false) == AbilityTimer::expiration
        && ability_timer(AbilityKind::stealth, true) == AbilityTimer::expiration, "WLAB-09: modal kinds run the expiration countdown");
    expect(ability_timer(AbilityKind::capture_vehicle, false) == AbilityTimer::expiration,
        "WLAB-09: a modal kind the rule does not list shares the slot countdown, which follows its authored time limit");
    expect(ability_timer(AbilityKind::jet_pack, true) == AbilityTimer::expiration
        && ability_timer(AbilityKind::jet_pack, false) == AbilityTimer::recharge_at_switch,
        "WLAB-09: JET_PACK counts down only with an Expiration_Seconds above zero");
    expect(ability_timer(AbilityKind::force_lightning, false) == AbilityTimer::recharge_at_switch
        && ability_timer(AbilityKind::targeted_hack, false) == AbilityTimer::recharge_at_switch,
        "WLAB-09: instant kinds recharge from the switch");
}

AbilityGateInput clean() { return {}; }

void gate() {
    const auto kind = AbilityKind::force_lightning; // a Force-cancelled, instant kind
    expect(land_ability_enabled(kind, clean(), true, true) == AbilityRefusal::none, "WLAB-06: a clean unit passes");
    expect(land_ability_enabled(AbilityKind::none, clean(), true, true) == AbilityRefusal::kind_out_of_range
        && land_ability_enabled(static_cast<AbilityKind>(99), clean(), true, true) == AbilityRefusal::kind_out_of_range,
        "WLAB-06 (1): a kind outside 1 to 75 fails");
    // Each step alone.
    auto in = clean(); in.in_nebula = true;
    expect(land_ability_enabled(kind, in, true, true) == AbilityRefusal::in_nebula
        && land_ability_enabled(kind, in, true, false) == AbilityRefusal::none, "WLAB-06 (2): a nebula fails only when asked");
    in = clean(); in.force_disabled = true;
    expect(land_ability_enabled(kind, in, true, true) == AbilityRefusal::force_disabled
        && land_ability_enabled(AbilityKind::sprint, in, true, true) == AbilityRefusal::none,
        "WLAB-06 (3): Force disabling fails only the kinds the table marks");
    in = clean(); in.limbo = true;
    expect(land_ability_enabled(kind, in, true, true) == AbilityRefusal::limbo, "WLAB-06 (4): a unit in limbo fails");
    in.garrisoned = true;
    expect(land_ability_enabled(kind, in, true, true) == AbilityRefusal::none, "WLAB-06 (4): a garrisoned unit in limbo passes");
    in = clean(); in.abilities_cancelled = true;
    for (const auto delegated : {AbilityKind::jet_pack, AbilityKind::sprint, AbilityKind::stim_pack,
                                 AbilityKind::rocket_attack, AbilityKind::swap_weapons})
        expect(land_ability_enabled(delegated, in, true, true) == AbilityRefusal::abilities_cancelled,
            "WLAB-06: cancelled service blocks delegated activation");
    expect(land_ability_enabled(kind, in, true, true) == AbilityRefusal::abilities_cancelled, "WLAB-06 (5): the cancel flag fails");
    in = clean(); in.excluded_behaviour = true;
    expect(land_ability_enabled(kind, in, true, true) == AbilityRefusal::excluded_behaviour, "WLAB-06 (6): the excluded behaviour class fails");
    in = clean(); in.recharging = true;
    expect(land_ability_enabled(kind, in, true, true) == AbilityRefusal::recharging
        && land_ability_enabled(kind, in, false, true) == AbilityRefusal::none, "WLAB-06 (7): a recharging unit fails only when asked");
    in = clean(); in.team_member_fails = true;
    expect(land_ability_enabled(AbilityKind::targeted_hack, in, true, true) == AbilityRefusal::team_member
        && land_ability_enabled(AbilityKind::sprint, in, true, true) == AbilityRefusal::none,
        "WLAB-06 (8): a team container needs every member to pass; another kind does not ask");
    in = clean(); in.locomotor_hold = true;
    expect(land_ability_enabled(kind, in, true, true) == AbilityRefusal::locomotor_hold, "WLAB-06 (9): a locomotor hold fails");
    // The documented order: with every step failing, the first one is reported, then the next as each is cleared.
    in = {}; in.in_nebula = in.force_disabled = in.limbo = in.abilities_cancelled = in.excluded_behaviour = in.recharging
        = in.locomotor_hold = true; in.team_member_fails = true;
    const auto order = [&](const AbilityKind k, const AbilityGateInput start, const std::initializer_list<AbilityRefusal> expected) {
        auto input = start;
        bool ok = true;
        for (const auto refusal : expected) {
            ok = ok && land_ability_enabled(k, input, true, true) == refusal;
            switch (refusal) {
            case AbilityRefusal::in_nebula: input.in_nebula = false; break;
            case AbilityRefusal::force_disabled: input.force_disabled = false; break;
            case AbilityRefusal::limbo: input.limbo = false; break;
            case AbilityRefusal::abilities_cancelled: input.abilities_cancelled = false; break;
            case AbilityRefusal::excluded_behaviour: input.excluded_behaviour = false; break;
            case AbilityRefusal::recharging: input.recharging = false; break;
            case AbilityRefusal::team_member: input.team_member_fails = false; break;
            case AbilityRefusal::locomotor_hold: input.locomotor_hold = false; break;
            default: break;
            }
        }
        return ok && land_ability_enabled(k, input, true, true) == AbilityRefusal::none;
    };
    expect(order(AbilityKind::targeted_hack, in, {AbilityRefusal::in_nebula, AbilityRefusal::limbo, AbilityRefusal::abilities_cancelled,
        AbilityRefusal::excluded_behaviour, AbilityRefusal::recharging, AbilityRefusal::team_member, AbilityRefusal::locomotor_hold}),
        "WLAB-06: nebula, limbo, cancel flag, excluded class, recharge, team members, locomotor hold, in that order");
    AbilityGateInput force_case{};
    force_case.in_nebula = force_case.force_disabled = force_case.limbo = true;
    expect(order(AbilityKind::force_lightning, force_case, {AbilityRefusal::in_nebula, AbilityRefusal::force_disabled, AbilityRefusal::limbo}),
        "WLAB-06: Force disabling sits between the nebula and limbo tests");
    // WLAB-07: the per-kind tests, after the general ones.
    in = clean(); in.movement_locked = true;
    for (const auto k : {AbilityKind::defend, AbilityKind::interdict, AbilityKind::hunt, AbilityKind::lure})
        expect(land_ability_enabled(k, in, true, true) == AbilityRefusal::movement_locked, "WLAB-07: DEFEND, INTERDICT, HUNT and LURE fail while movement is locked");
    expect(land_ability_enabled(AbilityKind::sprint, in, true, true) == AbilityRefusal::none, "WLAB-07: another kind ignores a movement lock");
    in = clean(); in.limbo = true; in.garrisoned = true;
    for (const auto k : {AbilityKind::capture_vehicle, AbilityKind::targeted_invulnerability, AbilityKind::area_effect_stun,
             AbilityKind::area_effect_heal, AbilityKind::area_effect_convert, AbilityKind::corrupt_systems})
        expect(land_ability_enabled(k, in, true, true) == AbilityRefusal::in_limbo, "WLAB-07: the listed kinds fail in limbo even when garrisoned");
    in = clean(); in.stunned = true;
    expect(land_ability_enabled(AbilityKind::lucky_shot, in, true, true) == AbilityRefusal::stunned, "WLAB-07: LUCKY_SHOT fails while stunned");
    in = clean();
    expect(land_ability_enabled(AbilityKind::deploy_troopers, in, true, true) == AbilityRefusal::deploy_troopers
        && land_ability_enabled(AbilityKind::leech_shields, in, true, true) == AbilityRefusal::special_hardpoint
        && land_ability_enabled(AbilityKind::blast, in, true, true) == AbilityRefusal::special_hardpoint
        && land_ability_enabled(AbilityKind::summon, in, true, true) == AbilityRefusal::summon
        && land_ability_enabled(AbilityKind::fire_lobbing_superweapon, in, true, true) == AbilityRefusal::base_power
        && land_ability_enabled(AbilityKind::deploy_squad, in, true, true) == AbilityRefusal::deploy_squad,
        "WLAB-07: a subsystem that is not supplied fails the kinds that need it, never passes");
    in.deploy_troopers_ready = in.special_hardpoint_live = in.summon_ready = in.base_power_ok = in.deploy_squad_ready = true;
    expect(land_ability_enabled(AbilityKind::deploy_troopers, in, true, true) == AbilityRefusal::none
        && land_ability_enabled(AbilityKind::blast, in, true, true) == AbilityRefusal::none
        && land_ability_enabled(AbilityKind::summon, in, true, true) == AbilityRefusal::none
        && land_ability_enabled(AbilityKind::fire_lobbing_superweapon, in, true, true) == AbilityRefusal::none
        && land_ability_enabled(AbilityKind::deploy_squad, in, true, true) == AbilityRefusal::none,
        "WLAB-07: the same kinds pass once the subsystem says so");
    in = clean(); in.channelling = true;
    expect(land_ability_enabled(AbilityKind::force_sight, in, true, true) == AbilityRefusal::channelling
        && land_ability_enabled(AbilityKind::force_lightning, in, true, true) == AbilityRefusal::none,
        "WLAB-07: FORCE_SIGHT fails while the unit channels another special ability");
    in = clean(); in.remote_bomb_cap = 20; in.remote_bombs = 19;
    expect(land_ability_enabled(AbilityKind::place_remote_bomb, in, true, true) == AbilityRefusal::none, "WLAB-07: PLACE_REMOTE_BOMB passes under the cap");
    in.remote_bombs = 20;
    expect(land_ability_enabled(AbilityKind::place_remote_bomb, in, true, true) == AbilityRefusal::remote_bomb_cap, "WLAB-07: PLACE_REMOTE_BOMB fails at the cap");
    // Every other kind passes the per-kind tests.
    std::size_t passing = 0;
    for (const auto& entry : ability_vocabulary()) {
        const auto k = entry.kind;
        if (k == AbilityKind::deploy_troopers || k == AbilityKind::leech_shields || k == AbilityKind::blast || k == AbilityKind::summon
            || k == AbilityKind::fire_lobbing_superweapon || k == AbilityKind::deploy_squad || k == AbilityKind::place_remote_bomb) continue;
        passing += land_ability_enabled(k, clean(), true, true) == AbilityRefusal::none ? 1 : 0;
    }
    expect(passing == 75 - 7, "WLAB-07: every other kind passes");
}

void range() {
    const auto whole_fixed = [](const std::int64_t value) { return Fixed::from_integer(value).value(); };
    AbilityRangeContext none;
    expect(land_ability_range(none, false, whole_fixed(5000), whole_fixed(10)) == AbilityRange::in_range,
        "WLAB-77: with no target a handler is close enough and not too close");
    expect(land_ability_range(none, true, whole_fixed(50), whole_fixed(100)) == AbilityRange::in_range
        && land_ability_range(none, true, whole_fixed(150), whole_fixed(100)) == AbilityRange::too_far,
        "WLAB-77: without a context the weapon's own range decides");
    AbilityRangeContext context;
    context.activation_min = whole_fixed(20); context.activation_max = whole_fixed(60);
    expect(land_ability_range(context, true, whole_fixed(40), whole_fixed(10)) == AbilityRange::in_range
        && land_ability_range(context, true, whole_fixed(70), whole_fixed(1000)) == AbilityRange::too_far
        && land_ability_range(context, true, whole_fixed(10), whole_fixed(1000)) == AbilityRange::too_close,
        "WLAB-77: the ability's Activation_Min_Range and Activation_Max_Range replace the weapon's");
    context.activation_max = Fixed{};
    expect(land_ability_range(context, true, whole_fixed(90), whole_fixed(100)) == AbilityRange::in_range,
        "WLAB-77: a non-positive maximum leaves the weapon's range");
    context.activation_max = whole_fixed(60);
    expect(land_ability_range(context, true, whole_fixed(70), whole_fixed(10), whole_fixed(10)) == AbilityRange::in_range
        && land_ability_range(context, true, whole_fixed(71), whole_fixed(10), whole_fixed(10)) == AbilityRange::too_far
        && land_ability_range(context, true, whole_fixed(19), whole_fixed(10), whole_fixed(10)) == AbilityRange::too_close,
        "WLAB-77: the maximum reaches to the target's soft radius, the minimum does not count it");
}

// ---- the land session --------------------------------------------------------------------------------------------------

constexpr TypeId container_type = 13, member_a = 12, member_b = 16, enemy_company = 14, enemy_member = 15;
constexpr std::uint32_t sprint_exp = 10, sprint_rech = 20, hack_rech = 40, light_rech = 25;

struct Counting final : LandAbilityEffect {
    AbilityRangeContext context;
    AbilityTargetRule rule;
    bool admit_result{true};
    mutable std::vector<std::pair<EntityId, bool>> calls;
    bool admit(const AbilityUse&) const override { return admit_result; }
    void switched(const AbilityUse& use, const bool on) const override { calls.emplace_back(use.unit, on); }
    AbilityRangeContext range() const override { return context; }
    AbilityTargetRule target_rule() const override { return rule; }
};

AbilityProfile row(const AbilityKind kind, const std::uint32_t expiration, const std::uint32_t recharge) {
    AbilityProfile result;
    result.kind = kind; result.expiration_frames = expiration; result.recharge_frames = recharge;
    result.team = ability_kind_flags(kind).team;
    return result;
}
AbilityProfile barrage_row() {
    auto result = row(AbilityKind::barrage, 5, 10);
    result.barrage_target_type = 99; // the marker type the loader binds; the land session does not read it
    return result;
}
UnitAbilityProfile profile(const TypeId type, std::vector<AbilityProfile> rows) {
    UnitAbilityProfile result;
    result.type_id = type; result.abilities = std::move(rows);
    return result;
}

struct Scene {
    TacticalSetup setup;
    TacticalContent content;
    std::shared_ptr<Counting> sprint, spread, hack, lightning, barrage;
};

// One player-1 company: a container with two members. Member A holds SPRINT (10 frames, recharge 20), SPREAD_OUT, FORCE_LIGHTNING,
// STIM_PACK (no registered effect) and FORCE_SIGHT (no nested handler); member B holds a SPRINT that never expires and SPREAD_OUT
// is its container's. The container holds SPREAD_OUT and TARGETED_HACK (a team kind).
Scene make_scene(const std::shared_ptr<const LandTerrain>& terrain) {
    Scene result;
    auto& content = result.content;
    content.domain = BattleDomain::land; content.land_terrain = terrain;
    content.land.clear_bit = clear;
    content.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    const auto bind = [&](const TypeId type, const std::vector<TypeId>& member_types) {
        LandCompanyBinding binding;
        binding.type = type; binding.company.id = "synthetic-company-" + std::to_string(type);
        binding.company.team_max_speed = whole(60); binding.company.max_squad_size = static_cast<std::uint32_t>(member_types.size());
        binding.company.team_collision_class = units::LandCollisionGroup::infantry;
        binding.company.population_value = 0;
        binding.effective_team_max_speed = whole(60);
        binding.formation_spacing = Fixed::from_ratio(1, 5).value();
        for (const auto member_type : member_types) {
            units::LandCompanyMember member;
            member.type = "synthetic-member"; member.kind = units::LandObjectKind::infantry;
            member.create_team = true; member.movement_class = "walker"; member.max_speed = whole(80);
            member.locomotor = "synthetic-walking";
            binding.company.members.push_back(member);
            binding.members.push_back({member_type, {whole(80), whole(120), whole(150), whole(2), whole(1), false,
                units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
        }
        content.land.companies.push_back(std::move(binding));
    };
    bind(container_type, {member_a, member_b});
    bind(enemy_company, {enemy_member});
    content.economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1;
    damage.armor_mods = {whole(1)}; content.durability.damage = damage;
    for (const auto type : {member_a, enemy_member, member_b}) {
        DurabilityProfile health;
        health.type_id = type; health.max_hull = whole(100000);
        health.allow_diminishing_firepower = false;
        content.durability.profiles.push_back(health);
        CombatProfile gun;
        gun.type_id = type; gun.max_attack_distance = whole(300); gun.living_projectile_collision = true;
        gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
        WeaponProfile weapon;
        weapon.range = whole(300); weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
        weapon.pulse_count = 1;
        ShotProfile shot; shot.damage = whole(4); shot.speed = whole(20); shot.max_travel = whole(600);
        weapon.shot = shot; gun.weapons.push_back(weapon); content.combat.profiles.push_back(gun);
        content.combat.footprints.push_back({type, whole(2), whole(2), whole(2)});
    }
    // The ability table, ascending type id.
    content.abilities.profiles = {
        profile(member_a, {row(AbilityKind::sprint, sprint_exp, sprint_rech), row(AbilityKind::spread_out, 0, 0),
            row(AbilityKind::force_lightning, 0, light_rech), row(AbilityKind::stim_pack, 5, 5), row(AbilityKind::force_sight, 0, 5),
            row(AbilityKind::deploy, 7, 7), barrage_row(), row(AbilityKind::afterburner, 0, 5)}),
        profile(container_type, {row(AbilityKind::spread_out, 0, 0), row(AbilityKind::targeted_hack, 0, hack_rech)}),
        profile(member_b, {row(AbilityKind::sprint, 0, sprint_rech)}),
    };
    result.sprint = std::make_shared<Counting>(); result.spread = std::make_shared<Counting>();
    result.hack = std::make_shared<Counting>(); result.lightning = std::make_shared<Counting>();
    result.barrage = std::make_shared<Counting>();
    result.lightning->context.activation_min = whole(1); result.lightning->context.activation_max = whole(100);
    auto effects = std::make_shared<LandAbilityEffects>();
    effects->rows = {{AbilityKind::spread_out, result.spread}, {AbilityKind::sprint, result.sprint},
        {AbilityKind::force_lightning, result.lightning}, {AbilityKind::targeted_hack, result.hack},
        {AbilityKind::barrage, result.barrage}};
    std::sort(effects->rows.begin(), effects->rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    content.land.ability_effects = effects;
    auto& setup = result.setup;
    setup.domain = BattleDomain::land; setup.seed = 49; setup.content_identity[0] = 7;
    setup.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    const auto place = [&](sim::EntityId id, TypeId type, PlayerId owner, std::int64_t x, std::int64_t y) {
        UnitState unit; unit.entity_id = id; unit.type_id = type; unit.owner = owner;
        unit.position = {whole(x), whole(y), {}};
        setup.units.push_back(unit);
    };
    place(1, container_type, 1, 150, 150);
    place(2, enemy_company, 2, 800, 700);
    return result;
}

Bytes checkpoint_bytes(const TacticalSession& session) {
    return take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
        checkpoint::default_seats(session.record().setup), checkpoint::tactical_identities(session.record().setup.content_identity)));
}
checkpoint::TacticalSessionFactory factory(const TacticalContent& tables) {
    return [&tables](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, tables); };
}

struct Ids { EntityId container{}, a{}, b{}; };
Ids find_ids(const TacticalSession& session) {
    Ids ids;
    ids.container = 1;
    for (const auto& instance : session.snapshot()->instances()) {
        if (instance.type_id == member_a) ids.a = instance.entity_id;
        if (instance.type_id == member_b) ids.b = instance.entity_id;
    }
    return ids;
}

AbilitySlot slot_of(const TacticalSession& session, const EntityId unit, const AbilityKind kind) {
    TypeId type{};
    for (const auto& instance : session.snapshot()->instances()) if (instance.entity_id == unit) type = instance.type_id;
    const auto state = session.ability_state(unit);
    const auto* held = session.abilities().find(type);
    if (!state || held == nullptr) throw std::runtime_error("no ability state for unit");
    const auto index = ability_slot(*held, kind);
    if (!index) throw std::runtime_error("unit holds no such ability");
    return state->slots[*index];
}

const TacticalInstance& instance_of(const TacticalSession& session, const EntityId id) {
    for (const auto& instance : session.snapshot()->instances()) if (instance.entity_id == id) return instance;
    throw std::runtime_error("missing instance");
}

struct Driver {
    Scene scene;
    TacticalSession session;
    std::uint64_t sequence{100};
    std::size_t diagnostics{};
    std::vector<std::string> messages;
    std::map<EntityId, DamageKind> deaths; // UA-07: what each unit destroyed since the start died of
    explicit Driver(Scene source) : scene(std::move(source)), session(take(TacticalSession::create(scene.setup, scene.content))) {}
    void step(const sim::PartitionExecutor& executor, const std::uint64_t count = 1) {
        for (std::uint64_t index = 0; index < count; ++index) {
            const auto stepped = take(session.step(executor));
            for (const auto& event : stepped.snapshot->events())
                if (event.kind == EventKind::unit_destroyed) deaths.emplace(event.unit, event.damage_kind);
            for (const auto& diagnostic : stepped.diagnostics) {
                if (diagnostic.message.find("land ability") == std::string::npos) continue;
                ++diagnostics;
                messages.push_back(diagnostic.message);
            }
        }
    }
    void order(const std::vector<EntityId>& units, AbilityPayload payload) {
        must(session.submit({{session.completed_tick(), 1, sequence++}, units, payload}));
    }
};

// WLAB-85: the recent cues of one moment, oldest first.
std::vector<LandAbilityCue> cues_of(const TacticalSession& session, const LandAbilityCue::Moment moment) {
    std::vector<LandAbilityCue> result;
    for (const auto& cue : session.snapshot()->land_cues()) if (cue.moment == moment) result.push_back(cue);
    return result;
}
using Moment = LandAbilityCue::Moment;

bool last_mentions(const Driver& driver, const std::string_view text) {
    return !driver.messages.empty() && driver.messages.back().find(text) != std::string::npos;
}

// WPR-22/51, WLAB-03/09, WAB-11. A different-faction ally purchases both tiers.
// Only the second tier reaches the team switch. Both shorten the member timers.
void paid_recharge(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_scene(terrain);
    scene.setup.players.push_back({3, 1, 3, player_flag_commandable});
    UnitState producer;
    producer.entity_id = 3; producer.owner = 3; producer.type_id = 31;
    producer.position = {whole(400), whole(400), {}};
    scene.setup.units.push_back(producer);
    scene.content.land.point_objects = {producer.type_id};
    auto& economy = scene.content.economy;
    economy.players.push_back({3, whole(1000), 0});
    StationMenu menu;
    menu.station = producer.type_id; menu.faction = 3;
    constexpr TypeId first = 41, second = 42;
    for (const auto type : {first, second}) {
        BuildOption option;
        option.type = type; option.kind = BuildKind::upgrade; option.queue = BuildQueue::upgrades;
        option.price = whole(100); option.build_frames = option.ai_build_frames = 2; option.available = true;
        option.requirements.current_allies = 1;
        if (type == second) option.requirements.prerequisites = {first};
        menu.options.push_back(option);
        UpgradeProfile upgrade;
        upgrade.type = type;
        if (type == second) upgrade.removes_previous = first;
        UpgradeBonus bonus;
        bonus.stacking_category = 3; bonus.ability_recharge = take(Fixed::from_decimal("-0.15"));
        bonus.applicable = {member_a};
        if (type == second) bonus.applicable.push_back(container_type);
        upgrade.bonuses.push_back(bonus);
        economy.upgrades.push_back(upgrade);
    }
    economy.menus.push_back(menu);
    enum class InvalidRecharge { mixed, empty, no_deadline, no_effect };
    for (const auto reason : {InvalidRecharge::mixed, InvalidRecharge::empty, InvalidRecharge::no_deadline, InvalidRecharge::no_effect}) {
        auto invalid = scene;
        auto& bonus = invalid.content.economy.upgrades.front().bonuses.front();
        if (reason == InvalidRecharge::mixed) bonus.percentages[1] = take(Fixed::from_ratio(1, 2));
        if (reason == InvalidRecharge::empty) bonus.applicable.clear();
        if (reason == InvalidRecharge::no_deadline) bonus.applicable = {member_b};
        if (reason == InvalidRecharge::no_effect) invalid.content.land.ability_effects.reset();
        Driver driver(std::move(invalid));
        expect(!driver.session.build_allowed(3, 3, first), "partial or unbound recharge is unavailable");
        must(driver.session.submit({{0, 3, 1}, {3}, BuyPayload{first}}));
        driver.step(sim::InlineExecutor{});
        const auto& buyer = driver.session.ledgers().back();
        expect(buyer.credits == whole(1000) && buyer.queues[1].empty() && buyer.completed.empty(),
            "a direct order cannot pay for partial or unbound recharge");
    }
    // 0.864 x 30 = 25.92. Truncating before scaling gives 21 instead of 22.
    scene.content.abilities.profiles.front().abilities[2].land_recharge_seconds = take(Fixed::from_decimal("0.864"));
    const auto run = [&](const sim::PartitionExecutor& executor, bool restore) {
        Driver driver(scene);
        auto& session = driver.session;
        const auto ids = find_ids(session);
        const auto resume = [&] {
            if (!restore) return;
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
                checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), executor));
            expect(!resumed.work.resimulated_ticks && checkpoint_bytes(resumed.session) == saved,
                "paid land recharge restores held objects and absolute deadlines directly");
            session = std::move(resumed.session);
        };
        const auto aim = [&](AbilityKind kind, EntityId target) {
            driver.order({ids.container}, AbilityPayload{kind, AbilityAction::activate, target});
        };
        must(session.submit({{0, 3, 1}, {3}, BuyPayload{first}}));
        driver.order({1}, {AbilityKind::sprint, AbilityAction::activate});
        driver.step(executor, 2);
        aim(AbilityKind::force_lightning, ids.b);
        driver.step(executor);
        expect(slot_of(session, ids.a, AbilityKind::force_lightning).ready_tick == 2 + light_rech
            && session.ledgers().back().completed.size() == 1, "command precedes completion on the same tick");
        resume();
        must(session.submit({{3, 3, 2}, {3}, BuyPayload{second}}));
        driver.step(executor, 3);
        const auto& buyer = session.ledgers().back();
        expect(buyer.credits == whole(800) && buyer.completed.size() == 1 && buyer.completed.front().type == second,
            "a paid widening tier replaces its predecessor");
        aim(AbilityKind::targeted_hack, ids.a);
        driver.step(executor, 5);
        expect(slot_of(session, ids.container, AbilityKind::targeted_hack).ready_tick == 6 + 34
            && slot_of(session, ids.a, AbilityKind::sprint).ready_tick == 10 + 17
            && slot_of(session, ids.a, AbilityKind::force_lightning).ready_tick == 27,
            "expiry samples held research once and leaves earlier deadlines intact");
        resume();
        driver.step(executor, 16);
        aim(AbilityKind::force_lightning, ids.b);
        driver.order({1}, {AbilityKind::sprint, AbilityAction::activate});
        driver.step(executor, 5);
        driver.order({1}, {AbilityKind::sprint, AbilityAction::deactivate});
        driver.step(executor);
        expect(slot_of(session, ids.a, AbilityKind::force_lightning).ready_tick == 27 + 22
            && slot_of(session, ids.a, AbilityKind::sprint).ready_tick == 32 + 9,
            "truncate the full recharge once before rounding an early half-duration switch-off");
        resume();
        // Isolate last-holder loss from the producer destruction tests in land_session_contracts.
        checkpoint_detail::Access::state_for_testing(session).ledgers.back().completed.clear();
        driver.step(executor, 16);
        expect(slot_of(session, ids.a, AbilityKind::force_lightning).ready_tick == 49,
            "loss after direct restore leaves the running recharge alone");
        aim(AbilityKind::force_lightning, ids.b);
        driver.step(executor);
        expect(slot_of(session, ids.a, AbilityKind::force_lightning).ready_tick == 49 + light_rech,
            "the first switch after loss uses the full duration");
        return session.canonical_state_bytes();
    };
    sim::InlineExecutor serial;
    const auto straight = run(serial, false);
    test_support::ReverseOrderExecutor reverse(4);
    expect(run(reverse, true) == straight, "paid clocks agree after direct restores and reversed partitions");

    // Isolate WHE-55 with two categories on a held source. The less
    // negative value wins the first category before the categories add.
    for (const bool capped : {false, true}) {
        auto stacked = scene;
        auto& bonuses = stacked.content.economy.upgrades.back().bonuses;
        auto extra = bonuses.front();
        extra.ability_recharge = take(Fixed::from_ratio(-1, 2));
        bonuses.push_back(extra);
        extra.stacking_category = 4;
        extra.ability_recharge = take(Fixed::from_ratio(capped ? -9 : -1, 10));
        bonuses.push_back(extra);
        stacked.content.abilities.profiles[1].abilities[1].recharge_frames = 300;
        Driver driver(std::move(stacked));
        checkpoint_detail::Access::state_for_testing(driver.session).ledgers.back().completed.push_back({second, 3, 100});
        const auto ids = find_ids(driver.session);
        driver.order({1}, {AbilityKind::targeted_hack, AbilityAction::activate, ids.a});
        driver.step(serial);
        // The nearest Q24 value of 0.01 lies just below the decimal.
        expect(slot_of(driver.session, 1, AbilityKind::targeted_hack).ready_tick == (capped ? 2U : 225U),
            "signed category maxima add, with the WHE-55 floor before truncation");
    }

    for (const auto holder : {EntityId{1}, EntityId{2}, EntityId{3}}) {
        auto refusal = scene;
        if (holder == 3) refusal.setup.players.back().team_id = 2;
        Driver driver(std::move(refusal));
        auto& held = checkpoint_detail::Access::state_for_testing(driver.session).ledgers.back().completed;
        held.push_back({second, holder, 100});
        const auto ids = find_ids(driver.session);
        driver.order({1}, {AbilityKind::targeted_hack, AbilityAction::activate, ids.a});
        driver.step(serial);
        expect(slot_of(driver.session, 1, AbilityKind::targeted_hack).ready_tick == hack_rech,
            "a holder's own type, a hostile holder and an enemy's research confer no reduction");
    }
}

void session_contracts(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    Driver driver(make_scene(terrain));
    driver.step(serial, 2);
    const auto ids = find_ids(driver.session);
    expect(ids.a != 0 && ids.b != 0 && ids.a != ids.b, "the squad's two members exist");
    expect(driver.session.ability_state(ids.a).has_value() && driver.session.ability_state(ids.container).has_value(),
        "land units carry the ability state of their profile");
    auto& scene = driver.scene;

    // WLAB-03, WLAB-05, WLAB-09: a non-team kind is delegated to the members that hold it; the container is untouched.
    const auto started = driver.session.completed_tick();
    driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == 0, "WLAB-02: a delegated switch-on with every gate open is accepted");
    {
        const auto a = slot_of(driver.session, ids.a, AbilityKind::sprint), b = slot_of(driver.session, ids.b, AbilityKind::sprint);
        expect(a.active && b.active && a.started_tick == started && a.expires_tick == started + sprint_exp && b.expires_tick == 0,
            "WLAB-03/09: both members switch on; a timed ability counts down from the switch, one without a time limit does not");
        expect(scene.sprint->calls.size() == 2 && scene.sprint->calls[0] == std::pair{std::min(ids.a, ids.b), true}
            && scene.sprint->calls[1] == std::pair{std::max(ids.a, ids.b), true}, "WLAB-03: the effect hears each member once, ascending");
    }
    // WLAB-09, WLAB-05: expiry ends the timed ability and starts its recharge; the other stays on.
    driver.step(serial, sprint_exp);
    {
        const auto a = slot_of(driver.session, ids.a, AbilityKind::sprint), b = slot_of(driver.session, ids.b, AbilityKind::sprint);
        expect(!a.active && a.ready_tick == started + sprint_exp + sprint_rech && b.active,
            "WLAB-09: expiry switches the timed ability off and starts the recharge at the end (WAB-13)");
        expect(scene.sprint->calls.size() == 3 && scene.sprint->calls.back() == std::pair{ids.a, false}, "WLAB-09: the effect hears the expiry");
    }
    // WLAB-03: one failing member fails the command (A recharges, B is on); an accepted switch-off of the other stays.
    const auto before = driver.diagnostics;
    driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::deactivate});
    driver.step(serial);
    expect(driver.diagnostics == before + 1 && last_mentions(driver, "not on"), "WLAB-03: a switch-off that one member cannot take fails the command");
    expect(!slot_of(driver.session, ids.b, AbilityKind::sprint).active, "WLAB-03: the member that could, switched off");
    // A switch-on during the recharge is refused by the enabled gate (WLAB-06 step 7), the slot untouched.
    const auto before_gate = driver.diagnostics;
    driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == before_gate + 1 && last_mentions(driver, "recharging"), "WLAB-06: a recharging ability is refused by the gate");

    // WLAB-03: SPREAD_OUT is the one kind the container's own switch also runs for.
    driver.order({ids.container}, AbilityPayload{AbilityKind::spread_out, AbilityAction::activate});
    driver.step(serial);
    expect(slot_of(driver.session, ids.container, AbilityKind::spread_out).active && slot_of(driver.session, ids.a, AbilityKind::spread_out).active,
        "WLAB-03: SPREAD_OUT switches the container and the member that holds it");
    expect(scene.spread->calls.size() == 2, "WLAB-03: the effect hears the member and the container");
    // A second switch-on while on is refused (WLAB-02).
    const auto before_twice = driver.diagnostics;
    driver.order({ids.container}, AbilityPayload{AbilityKind::spread_out, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == before_twice + 1 && last_mentions(driver, "already on"), "WLAB-02: a switch-on while the ability is on is refused");

    // WLAB-11/WLAB-10: fail closed.
    const auto closed = driver.diagnostics;
    driver.order({ids.container}, AbilityPayload{AbilityKind::stim_pack, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == closed + 1 && last_mentions(driver, "no land effect") && !slot_of(driver.session, ids.a, AbilityKind::stim_pack).active,
        "a kind with no registered effect fails closed and leaves its slot alone");
    driver.order({ids.container}, AbilityPayload{AbilityKind::force_sight, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == closed + 2 && last_mentions(driver, "nested handler"), "WLAB-11: a handler kind with no bound nested handler fails");
    // WLAB-77: a kind the command bar targets first never reaches the session without an object or a point; submission refuses it.
    const auto bare = driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.container},
        AbilityPayload{AbilityKind::force_lightning, AbilityAction::activate}});
    expect(!bare && bare.error().message.find("object or a point") != std::string::npos,
        "WLAB-77: a targeted kind switched on with neither an object nor a point is refused at submission");
    // WLAB-10: AFTERBURNER starts only through a targeted order but is not asked for a target by the bar, so it reaches the session.
    driver.order({ids.container}, AbilityPayload{AbilityKind::afterburner, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == closed + 3 && last_mentions(driver, "targeted order"), "WLAB-10: a no-target switch of a targeted-only kind fails");
    driver.order({ids.container}, AbilityPayload{AbilityKind::deploy, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == closed + 4 && last_mentions(driver, "no land effect"), "a timerless kind with no registered effect fails closed too");
    // A kind no member holds is refused (WLAB-02/03).
    driver.order({ids.container}, AbilityPayload{AbilityKind::sticky_bomb, AbilityAction::autofire_on});
    driver.step(serial);
    expect(driver.diagnostics == closed + 5 && last_mentions(driver, "holds the ability"), "WLAB-02: a kind nobody holds is refused");

    // WLAB-77: a targeted order is range-checked through the effect's context (1 to 100), and the target must be live.
    const auto aimed = driver.diagnostics;
    const auto aim = [&](const AbilityKind kind, const std::optional<sim::math::Vec3> position, const EntityId target) {
        AbilityPayload payload{kind, AbilityAction::activate, target, 0xffffffffU, position};
        driver.order({ids.container}, payload);
        driver.step(serial);
    };
    const auto where = [&](const std::int64_t x, const std::int64_t y) { return std::optional<sim::math::Vec3>{{whole(x), whole(y), {}}}; };
    aim(AbilityKind::force_lightning, where(700, 700), invalid_entity_id);
    expect(driver.diagnostics == aimed + 1 && last_mentions(driver, "out of range"), "WLAB-77: a point beyond the ability's maximum is refused");
    aim(AbilityKind::force_lightning, std::nullopt, 9999);
    expect(driver.diagnostics == aimed + 2 && last_mentions(driver, "not live"), "WLAB-77: a target that is not live is refused");
    aim(AbilityKind::force_lightning, std::nullopt, ids.a);
    expect(driver.diagnostics == aimed + 3 && last_mentions(driver, "too close"), "WLAB-77: a target closer than the ability's minimum is refused");
    const auto self = scene.lightning->calls.size();
    aim(AbilityKind::force_lightning, std::nullopt, ids.b);
    const auto member_a_state = slot_of(driver.session, ids.a, AbilityKind::force_lightning);
    expect(driver.diagnostics == aimed + 3 && scene.lightning->calls.size() == self + 1 && !member_a_state.active
        && member_a_state.ready_tick > driver.session.completed_tick(),
        "WLAB-77/05/09: a targeted order within the ability's range reaches the effect; an instant kind stays off and recharges from the switch");
    aim(AbilityKind::force_lightning, where(160, 150), invalid_entity_id);
    expect(last_mentions(driver, "recharging"), "WLAB-06: an instant kind in its recharge is refused by the gate");
    // The team kind acts on the container with the team's gate (WLAB-03).
    const auto team_before = driver.diagnostics;
    aim(AbilityKind::targeted_hack, std::nullopt, ids.a);
    expect(driver.diagnostics == team_before && scene.hack->calls.size() == 1 && scene.hack->calls.front().first == ids.container,
        "WLAB-03: a team ability acts on the container, not on its members");
    expect(!slot_of(driver.session, ids.container, AbilityKind::targeted_hack).active
        && slot_of(driver.session, ids.container, AbilityKind::targeted_hack).ready_tick > driver.session.completed_tick(),
        "WLAB-05: an instant team kind never stays on");
    // WLAB-77: the kind's target rule: a hostile-only kind refuses an object of the caster's own side, a point-only kind an object.
    scene.lightning->rule.relation = AbilityTargetRelation::hostile;
    scene.lightning->context.activation_max = whole(1000);
    const auto ruled = driver.diagnostics;
    driver.step(serial, light_rech + 2); // out of the recharge
    aim(AbilityKind::force_lightning, std::nullopt, ids.b);
    expect(driver.diagnostics == ruled + 1 && last_mentions(driver, "not one this kind takes"),
        "WLAB-77: a hostile-only kind refuses an object of the caster's own side");
    scene.lightning->rule.relation = AbilityTargetRelation::friendly;
    scene.lightning->rule.point = false;
    aim(AbilityKind::force_lightning, where(160, 150), invalid_entity_id);
    expect(driver.diagnostics == ruled + 2 && last_mentions(driver, "not one this kind takes"),
        "WLAB-77: an object-only kind refuses a point");
    aim(AbilityKind::force_lightning, std::nullopt, ids.b);
    expect(driver.diagnostics == ruled + 2 && slot_of(driver.session, ids.a, AbilityKind::force_lightning).ready_tick > driver.session.completed_tick(),
        "WLAB-77: a friendly object-only kind takes an object of the caster's own side");
    // WLAB-77: an area order (barrage) routes as a point-targeted switch-on.
    must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.container},
        AreaAbilityPayload{AbilityKind::barrage, {whole(200), whole(150), {}}}}));
    driver.step(serial);
    expect(scene.barrage->calls.size() == 1 && scene.barrage->calls.front().first == ids.a
        && slot_of(driver.session, ids.a, AbilityKind::barrage).active, "WLAB-77: an area ability order reaches the holder's effect at its point");
    // A switch-off or autofire of an unsupported kind: autofire needs Supports_Autofire.
    driver.order({ids.container}, AbilityPayload{AbilityKind::spread_out, AbilityAction::autofire_on});
    driver.step(serial);
    expect(last_mentions(driver, "autofire"), "an ability without Supports_Autofire refuses autofire");
}

// LBS-01..06: land base shields. Player 1's generator (3) and the neutral player's generator (4) are seen on tick 0, so their
// rechecks fall on ticks 15, 30, ...; tick t runs during step t + 1.
constexpr TypeId shield_type = 51, shield_card = 61;
Scene shield_scene(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_scene(terrain);
    scene.setup.players.push_back({3, 3, 9, player_flag_commandable});
    scene.content.combat.pad_neutral_factions = {9};
    scene.content.economy.players.push_back({3, whole(1000), 0});
    scene.content.land.base_shields = {{shield_type, whole(100), true}};
    scene.content.land.base_shield_delay_frames = whole(20);
    scene.content.land.point_objects = {shield_type}; // a static root without an instance occupation
    DurabilityProfile health;
    health.type_id = shield_type; health.max_hull = whole(500); health.allow_diminishing_firepower = false;
    scene.content.durability.profiles.push_back(health);
    std::sort(scene.content.durability.profiles.begin(), scene.content.durability.profiles.end(),
        [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    for (const auto& [id, owner, x] : std::array{std::tuple{EntityId{3}, PlayerId{1}, 400}, std::tuple{EntityId{4}, PlayerId{3}, 1200}}) {
        UnitState unit; unit.entity_id = id; unit.type_id = shield_type; unit.owner = owner;
        unit.position = {whole(x), whole(400), {}};
        scene.setup.units.push_back(unit);
    }
    CommandBonusProfile card;
    card.type = shield_card; card.battlefield = true; card.all_allies = true; card.base_shield_upgrade = true;
    scene.content.economy.command_bonuses = {card};
    UpgradeProfile upgrade; upgrade.type = shield_card;
    scene.content.economy.upgrades = {upgrade};
    return scene;
}

std::optional<TacticalSession::LandBaseShieldView> shield_of(const TacticalSession& session, const EntityId id) {
    for (const auto& row : session.land_base_shields()) if (row.object == id) return row;
    return std::nullopt;
}

void base_shields(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    auto scene = shield_scene(terrain);
    StationMenu generator;
    generator.station = shield_type; generator.faction = 1;
    BuildOption option;
    option.type = shield_card; option.kind = BuildKind::upgrade; option.queue = BuildQueue::upgrades;
    option.price = whole(100); option.build_frames = option.ai_build_frames = 2; option.available = true;
    option.requirements.current_allies = 1;
    generator.options.push_back(option);
    scene.content.economy.menus.push_back(generator);
    expect(scene.content.economy.base_shield_upgrade(shield_card) && !scene.content.economy.capture_upgrade(shield_card)
            && !scene.content.economy.deploy_upgrade(shield_card),
        "LBS-04: the held shield card is neither a capture nor a deployment card");
    Driver driver(scene);
    expect(driver.session.land_base_shields().empty(), "LBS-02: no shield has a state before the first service");
    driver.step(serial);
    const auto own = shield_of(driver.session, 3);
    const auto neutral = shield_of(driver.session, 4);
    expect(own && own->up && !own->upgraded && own->owner == 1 && own->radius == whole(100)
            && own->position.x == whole(400) && own->position.y == whole(400),
        "LBS-02/03: a player's live generator rises on the tick it is first seen");
    const auto published = [](const TacticalSession& session) {
        const auto snapshot = session.snapshot();
        const auto rows = snapshot->land_base_shields();
        return std::vector<TacticalSession::LandBaseShieldView>(rows.begin(), rows.end()) == session.land_base_shields();
    };
    expect(published(driver.session) && driver.session.snapshot()->land_base_shields().size() == 2,
        "LBS-05: the snapshot shows the viewer every shield as the tick left it");
    expect(neutral && !neutral->up, "LBS-03: a neutral owner's shield never rises");
    if (!own || !neutral) return;
    const auto ground = own->position.z;
    const auto at = [&](std::int64_t x, std::int64_t y, std::int64_t z) {
        return sim::math::Vec3{whole(x), whole(y), Fixed::from_raw(ground.raw() + whole(z).raw())};
    };
    expect(driver.session.land_base_shield_covers(at(450, 400, 0)) && driver.session.land_base_shield_covers(at(400, 400, 99))
            && !driver.session.land_base_shield_covers(at(500, 400, 0)) && !driver.session.land_base_shield_covers(at(400, 400, 100))
            && !driver.session.land_base_shield_covers(at(1200, 400, 0)),
        "LBS-06: a raised shield covers a point at 3D distance strictly below its radius; a lowered one covers nothing");

    // LBS-04: an ordinary generator sells the card without a capture point. Exercise the same order as the HUD.
    expect(driver.session.build_allowed(1, 3, shield_card), "LBS-04: the generator offers Enhanced Base Shield");
    must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {3}, BuyPayload{shield_card}}));
    driver.step(serial, 14);
    const auto& buyer = driver.session.ledgers().front();
    expect(buyer.credits == whole(900) && buyer.completed.size() == 1
            && buyer.completed.front().type == shield_card && buyer.completed.front().station == 3
            && !driver.session.build_allowed(1, 3, shield_card),
        "LBS-04: the buyer pays once and holds the card at its generator");
    expect(!shield_of(driver.session, 3)->upgraded, "LBS-02/04: the flag waits for the half-second recheck");
    driver.step(serial);
    expect(shield_of(driver.session, 3)->upgraded && driver.session.land_base_shield_covers(at(450, 400, 0)),
        "LBS-04: the recheck on tick 15 takes the held card; the covered area is unchanged");
    expect(published(driver.session), "LBS-05: the snapshot has the upgraded dome");
    {
        const auto saved = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), serial));
        expect(checkpoint_bytes(resumed.session) == saved && resumed.session.land_base_shields() == driver.session.land_base_shields(),
            "LBS-02: shield states restore byte for byte");
    }

    // LBS-03/04: a lowered shield that may rise again waits Base_Shield_Delay_Time (20 frames here) from its last failed
    // recheck. A row lowered at tick 30 that is able to stand rises at tick 60, the first recheck at least 20 frames on.
    driver.step(serial, 15); // tick 30 has run
    auto& state = checkpoint_detail::Access::state_for_testing(driver.session);
    auto& row = state.land->base_shields.front();
    expect(row.object == 3 && row.first_tick == 0, "the generator's row is first");
    row.state = 2; row.down_tick = 30;
    driver.step(serial, 15); // tick 45: 15 frames on, refused
    expect(!shield_of(driver.session, 3)->up && state.land->base_shields.front().down_tick == 30,
        "LBS-03: a recheck inside the wait leaves the shield down and does not restart the wait");
    driver.step(serial, 15); // tick 60
    expect(shield_of(driver.session, 3)->up, "LBS-03: the first recheck past the wait raises the shield");
    {
        const auto saved = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), serial));
        driver.step(serial, 20);
        for (int index = 0; index < 20; ++index) take(resumed.session.step(serial));
        expect(resumed.session.canonical_state_bytes() == driver.session.canonical_state_bytes(),
            "LBS-02: a restored session with shields ends in the state of the straight run");
    }

    // LBS-03: a dead generator leaves the list at once; the area it covered is open.
    state.registry.get<session_detail::Health>(state.handles.at(3)).value.hull = {};
    driver.step(serial);
    expect(!shield_of(driver.session, 3) && !driver.session.land_base_shield_covers(at(450, 400, 0)),
        "LBS-03: a dying shield is lowered at once");
    expect(published(driver.session), "LBS-05: the snapshot drops a dying shield with it");

    // A content without shields keeps no state.
    auto plain = scene;
    plain.content.land.base_shields.clear();
    Driver bare(plain);
    bare.step(serial, 2);
    expect(bare.session.land_base_shields().empty() && bare.session.snapshot()->land_base_shields().empty() && !bare.session.land_base_shield_covers(at(400, 400, 0)),
        "LBS-01: a battle without shield types has no shields");
}

// LBS-03, BP-01: a shield whose type requires base power stands only while its owner has base power. Player 1's generator (3)
// requires it and its bearer (5) gives it; player 2 holds the other bearer (7). Player 1's second generator (6) is of a type
// that does not require it. The rechecks fall on ticks 15, 30, ...; tick t runs during step t + 1.
constexpr TypeId bearer_type = 52, plain_shield_type = 53;
Scene power_scene(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = shield_scene(terrain);
    scene.content.land.base_shields = {{shield_type, whole(100), true, true}, {plain_shield_type, whole(100), true, false}};
    scene.content.land.point_objects = {shield_type, bearer_type, plain_shield_type};
    for (const TypeId type : {bearer_type, plain_shield_type}) {
        DurabilityProfile health;
        health.type_id = type; health.max_hull = whole(500); health.allow_diminishing_firepower = false;
        health.provides_base_power = type == bearer_type;
        scene.content.durability.profiles.push_back(health);
    }
    std::sort(scene.content.durability.profiles.begin(), scene.content.durability.profiles.end(),
        [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    for (const auto& [id, type, owner, x] : std::array{std::tuple{EntityId{5}, bearer_type, PlayerId{1}, 600},
             std::tuple{EntityId{6}, plain_shield_type, PlayerId{1}, 800}, std::tuple{EntityId{7}, bearer_type, PlayerId{2}, 1000}}) {
        UnitState unit; unit.entity_id = id; unit.type_id = type; unit.owner = owner;
        unit.position = {whole(x), whole(400), {}};
        scene.setup.units.push_back(unit);
    }
    return scene;
}

void base_shield_power(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto scene = power_scene(terrain);
    const auto up = [](const TacticalSession& session, const EntityId id) {
        const auto row = shield_of(session, id);
        return row && row->up;
    };
    // The checks of one run, then its final state.
    const auto run = [&](const sim::PartitionExecutor& executor, const bool restore) {
        std::vector<bool> checks;
        Driver driver(scene);
        driver.step(executor);
        checks.push_back(up(driver.session, 3) && up(driver.session, 6));
        auto& state = checkpoint_detail::Access::state_for_testing(driver.session);
        driver.step(executor, 10); // tick 10 has run
        state.registry.get<session_detail::Health>(state.handles.at(5)).value.hull = {};
        driver.step(executor, 4); // tick 14
        checks.push_back(up(driver.session, 3));
        driver.step(executor); // tick 15
        checks.push_back(!up(driver.session, 3) && up(driver.session, 6) && state.land->base_shields.front().down_tick == 15);
        std::optional<Driver> resumed;
        if (restore) {
            resumed.emplace(scene);
            resumed->session = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(driver.session),
                checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), executor)).session;
        }
        auto& active = resumed ? *resumed : driver;
        auto& now = checkpoint_detail::Access::state_for_testing(active.session);
        now.registry.get<session_detail::Identity>(now.handles.at(7)).owner = 1; // a bearer of player 1 again
        active.step(executor, 15); // tick 30
        checks.push_back(!up(active.session, 3));
        active.step(executor, 15); // tick 45
        checks.push_back(up(active.session, 3) && up(active.session, 6));
        return std::pair{checks, active.session.canonical_state_bytes()};
    };
    const auto straight = run(serial, false);
    expect(straight.first[0], "LBS-03: a shield that needs power rises while its owner's bearer lives");
    expect(straight.first[1], "LBS-02/03: the bearer's death reaches the shield at its next recheck, not before");
    expect(straight.first[2], "LBS-03: without base power the recheck lowers the shield; a type without the need stays up");
    expect(straight.first[3], "LBS-03: with a bearer again the shield still waits Base_Shield_Delay_Time from the failed recheck");
    expect(straight.first[4], "LBS-03: the first recheck past the wait raises the powered shield");
    expect(run(serial, true) == straight, "LBS-03: base power is derived, so a restored session ends in the straight run's state");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(run(threads, false) == straight, "LBS-03: shield power agrees at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(run(reverse, false) == straight, "LBS-03: shield power agrees with reversed partitions");
    }
}

// LBS-07..09: an enemy unit on the edge of a raised dome. Player 2's company (one member) stands left of player 1's generator
// (3). A dry run without the shield effects finds where the member stands after tick 0; the generator's radius is then set
// to its distance, and the dome is a wall through that point, so the member touches the dome from tick 0. Nobody is armed.
Scene crossing_scene(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = shield_scene(terrain);
    for (auto& unit : scene.setup.units) {
        if (unit.entity_id == 2) unit.position = {whole(300), whole(400), {}};
    }
    for (auto& profile : scene.content.combat.profiles) profile.weapons.clear();
    return scene;
}

sim::math::Vec3 point_minus(const sim::math::Vec3& a, const sim::math::Vec3& b) {
    return {Fixed::from_raw(a.x.raw() - b.x.raw()), Fixed::from_raw(a.y.raw() - b.y.raw()), Fixed::from_raw(a.z.raw() - b.z.raw())};
}

void shield_crossings(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    auto scene = crossing_scene(terrain);
    EntityId member{};
    sim::math::Vec3 stand{}, generator{};
    {
        Driver dry(scene);
        dry.step(serial);
        for (const auto& instance : dry.session.snapshot()->instances()) if (instance.type_id == enemy_member) member = instance.entity_id;
        expect(member != 0 && dry.session.land_shield_crossings().empty(), "LBS-07: without AFFECTED_BY_SHIELD types nobody crosses");
        if (member == 0) return;
        stand = dry.session.unit_state(member)->position;
        generator = dry.session.unit_state(3)->position;
    }
    const auto offset = point_minus(stand, generator);
    const auto radius = take(sim::math::length(offset));
    const auto x = offset.x;
    CombatProfile wall;
    wall.type_id = shield_type;
    wall.dome = collision_mesh({{{x, whole(-200), whole(-200)}, {x, whole(200), whole(-200)}, {x, whole(200), whole(200)}},
        {{x, whole(-200), whole(-200)}, {x, whole(200), whole(200)}, {x, whole(-200), whole(200)}}}, no_hardpoint, no_hardpoint, true);
    wall.dome_bounds = CollisionBox{{x, whole(-200), whole(-200)}, {x, whole(200), whole(200)}};
    scene.content.combat.profiles.push_back(wall);
    std::sort(scene.content.combat.profiles.begin(), scene.content.combat.profiles.end(),
        [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    scene.content.land.base_shields = {{shield_type, radius, true}};
    scene.content.land.shield_affected = {enemy_member};
    scene.content.land.base_shield_speed = Fixed::from_ratio(1, 2).value();
    scene.content.land.base_shield_vulnerability = whole(2);

    Driver driver(scene);
    auto& state = checkpoint_detail::Access::state_for_testing(driver.session);
    const auto limit = [&]() -> std::optional<Fixed> {
        for (const auto& row : state.land->movement.members()) if (row.object == member) return row.speed_limit();
        return std::nullopt;
    };
    expect(limit() == whole(80), "the member's own top speed is 80");
    driver.step(serial);
    const auto crossings = driver.session.land_shield_crossings();
    expect(crossings.size() == 1 && crossings.front().unit == member && crossings.front().shield == 3
            && std::llabs(crossings.front().contact.x.raw() - stand.x.raw()) <= Fixed::scale,
        "LBS-07/09: the member touching the raised enemy dome crosses it, met where its segment meets the dome");
    expect(limit() == whole(40), "LBS-08: a crossing unit moves at Base_Shield_Speed_Modifier times its top speed");
    const auto root = driver.session.unit_state(2);
    const auto pushed = root ? take(sim::math::length(sim::math::Vec2{Fixed::from_raw(root->order.destination.x.raw() - stand.x.raw()),
        Fixed::from_raw(root->order.destination.y.raw() - stand.y.raw())})) : Fixed{};
    expect(root && root->order.kind == OrderKind::move && pushed > whole(1) && pushed < whole(10),
        "LBS-08: a crossing unit that stands still is ordered on along its facing, 1.25 times its squad's half diagonal");

    const auto hull = driver.session.durability_state(member)->hull;
    must(driver.session.submit({{driver.session.completed_tick(), 2, driver.sequence++}, {member}, DamagePayload{whole(10)}}));
    driver.step(serial);
    expect(driver.session.land_shield_crossings().size() == 1
            && driver.session.durability_state(member)->hull == Fixed::from_raw(hull.raw() - whole(20).raw()),
        "LBS-08: a crossing unit takes Base_Shield_Vulnerability_Modifier times the damage");
    {
        const auto saved = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(scene.setup.content_identity), factory(scene.content), serial));
        expect(checkpoint_bytes(resumed.session) == saved
                && resumed.session.land_shield_crossings() == driver.session.land_shield_crossings(),
            "LBS-07: the crossings restore byte for byte");
        for (int index = 0; index < 10; ++index) take(resumed.session.step(serial));
        driver.step(serial, 10);
        expect(resumed.session.canonical_state_bytes() == driver.session.canonical_state_bytes(),
            "LBS-07/08: a restored session with a crossing unit ends in the state of the straight run");
    }

    // LBS-07: a lowered enemy shield lets the unit go; its speed and damage factors are 1 again.
    Driver lowered(scene);
    lowered.step(serial);
    auto& held = checkpoint_detail::Access::state_for_testing(lowered.session);
    held.land->base_shields.front().state = session_detail::land_shield_down;
    held.land->base_shields.front().down_tick = lowered.session.completed_tick();
    const auto before = lowered.session.durability_state(member)->hull;
    must(lowered.session.submit({{lowered.session.completed_tick(), 2, lowered.sequence++}, {member}, DamagePayload{whole(10)}}));
    lowered.step(serial);
    std::optional<Fixed> after_limit;
    for (const auto& row : held.land->movement.members()) if (row.object == member) after_limit = row.speed_limit();
    expect(lowered.session.land_shield_crossings().empty() && after_limit == whole(80)
            && lowered.session.durability_state(member)->hull == Fixed::from_raw(before.raw() - whole(10).raw()),
        "LBS-07/08: a lowered shield lets its crossing unit go at the next service");

    // LBS-07: the shield's own side is not affected.
    auto own = scene;
    for (auto& unit : own.setup.units) if (unit.entity_id == 3) unit.owner = 2;
    Driver friendly(own);
    friendly.step(serial, 2);
    expect(friendly.session.land_shield_crossings().empty(), "LBS-07: a unit crosses only the domes of its enemies");
}

// WLAB-08 (#3238): Force disabling. The carrier is the enemy company's member (player 2), the units it reaches are player 1's,
// so the scan crosses owners. The distance from the squad (150, 150) to the carrier (800, 700) is about 851.
Scene force_scene(const std::shared_ptr<const LandTerrain>& terrain, const std::int64_t radius, const std::uint32_t frames = 3) {
    auto scene = make_scene(terrain);
    scene.content.land.force_disablers = {{enemy_member, whole(radius)}};
    scene.content.land.force_disable_frames = frames;
    return scene;
}

// One tick: the command is issued, the tick runs, and the outcome of a FORCE_SIGHT switch-on is read: refused by Force
// disabling, refused past the gate (no nested handler is bound, which is how a passing gate shows), or neither.
enum class Sight { disabled, past_gate, silent };
Sight probe_force_sight(Driver& driver, const EntityId container, const sim::PartitionExecutor& executor) {
    const auto before = driver.messages.size();
    driver.order({container}, AbilityPayload{AbilityKind::force_sight, AbilityAction::activate});
    driver.step(executor);
    if (driver.messages.size() == before) return Sight::silent;
    if (driver.messages.back().find("Force disabled") != std::string::npos) return Sight::disabled;
    return driver.messages.back().find("nested handler") != std::string::npos ? Sight::past_gate : Sight::silent;
}

void force_disabling(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    // Inside the radius: the Force-cancelled kinds are refused, every other kind and every switch-off is not.
    {
        Driver driver(force_scene(terrain, 900));
        driver.step(serial, 2);
        const auto ids = find_ids(driver.session);
        expect(driver.session.land_force_disable_stamp(ids.a).has_value() && !driver.session.land_force_disable_stamp(ids.container).has_value()
                && !driver.session.land_force_disable_stamp(ids.b).has_value(),
            "WLAB-08: the scan stamps the units that hold a Force-cancelled kind inside the radius, whatever their owner, and no other");
        expect(probe_force_sight(driver, ids.container, serial) == Sight::disabled,
            "WLAB-08: a Force-disabled unit's FORCE_SIGHT is refused by the gate");
        const auto refused = driver.diagnostics;
        driver.order({ids.container}, AbilityPayload{AbilityKind::force_lightning, AbilityAction::activate, ids.b});
        driver.step(serial);
        expect(driver.diagnostics == refused + 1 && last_mentions(driver, "Force disabled")
                && driver.scene.lightning->calls.empty(),
            "WLAB-08: a targeted Force-cancelled kind is refused by the gate before the handler and range steps");
        driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::activate});
        driver.step(serial);
        expect(driver.diagnostics == refused + 1 && slot_of(driver.session, ids.a, AbilityKind::sprint).active,
            "WLAB-08: a kind the table does not mark is accepted while Force disabled");
        driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::deactivate});
        driver.step(serial);
        expect(driver.diagnostics == refused + 1 && !slot_of(driver.session, ids.a, AbilityKind::sprint).active,
            "WLAB-06/08: a switch-off never needs the gate");
        // A save inside the window keeps it: the stamps are saved state, and the restore continues byte for byte.
        const auto saved = checkpoint_bytes(driver.session);
        const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(driver.scene.content), serial));
        expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved
                && resumed.session.land_force_disable_stamp(ids.a) == driver.session.land_force_disable_stamp(ids.a),
            "WLAB-08: a checkpoint with an open window restores byte for byte and keeps the stamps");
        driver.step(serial, 5);
        for (int index = 0; index < 5; ++index) take(resumed.session.step(serial));
        expect(resumed.session.canonical_state_bytes() == driver.session.canonical_state_bytes(),
            "WLAB-08: a restored session with an open window ends in the state of the straight run");
    }
    // Outside the radius nothing is stamped, and the same switch reaches the handler step.
    {
        Driver driver(force_scene(terrain, 800));
        driver.step(serial, 2);
        const auto ids = find_ids(driver.session);
        expect(!driver.session.land_force_disable_stamp(ids.a).has_value() && probe_force_sight(driver, ids.container, serial) == Sight::past_gate,
            "WLAB-08: a unit outside the radius is not disabled");
    }
    // A content with no carrier never disables, and its saved map is empty.
    {
        Driver driver(make_scene(terrain));
        driver.step(serial, 2);
        const auto ids = find_ids(driver.session);
        expect(!driver.session.land_force_disable_stamp(ids.a).has_value() && probe_force_sight(driver, ids.container, serial) == Sight::past_gate,
            "WLAB-08: with no Force-disabling carrier no unit is disabled");
    }
    // The window: the carrier walks out of reach; a unit is disabled for the three commands after the last scan that
    // reached it and accepted from the fourth, and the stamp stops advancing once the carrier is out of range.
    for (const std::uint32_t frames : {3U, 7U}) {
        Driver driver(force_scene(terrain, 900, frames));
        driver.step(serial, 2);
        const auto ids = find_ids(driver.session);
        must(driver.session.submit({{driver.session.completed_tick(), 2, driver.sequence++}, {2},
            MovePayload{{whole(900), whole(780), {}}}}));
        std::optional<std::uint64_t> last_stamp;
        std::optional<std::uint64_t> first_open;
        bool consistent = true;
        std::size_t disabled_ticks = 0;
        for (int index = 0; index < 400; ++index) {
            const auto tick = driver.session.completed_tick();
            const auto stamp = driver.session.land_force_disable_stamp(ids.a);
            const auto outcome = probe_force_sight(driver, ids.container, serial);
            const bool expected = stamp && tick - *stamp <= frames;
            consistent = consistent && ((outcome == Sight::disabled) == expected);
            disabled_ticks += outcome == Sight::disabled ? 1 : 0;
            if (const auto after = driver.session.land_force_disable_stamp(ids.a); after && (!last_stamp || *after > *last_stamp)) last_stamp = after;
            if (outcome == Sight::past_gate && !first_open) first_open = tick;
        }
        expect(consistent && disabled_ticks > 0 && last_stamp && first_open,
            "WLAB-08: every command inside the window is refused and every one after it is accepted");
        expect(last_stamp && first_open && *first_open == *last_stamp + frames + 1,
            "WLAB-08: the window ends frames after the last scan that reached the unit (three stock frames; a longer time adds its frames)");
        // The scan drops a stamp older than the window, so a unit the carrier left holds none, and the saved map is empty.
        expect(!driver.session.land_force_disable_stamp(ids.a).has_value() && !driver.session.land_force_disable_stamp(ids.b).has_value(),
            "WLAB-08: an expired stamp is dropped by the next scan");
    }
    // The stamps in a land section: the v18 tail, and what a restore refuses.
    {
        Driver source(force_scene(terrain, 900));
        source.step(serial, 4);
        const auto ids = find_ids(source.session);
        const auto stamp = source.session.land_force_disable_stamp(ids.a);
        expect(stamp.has_value(), "the saved-state cases start with a stamped unit");
        const auto saved = take(source.session.save_land_checkpoint_state());
        const std::map<EntityId, std::uint64_t> original{{ids.a, *stamp}};
        const auto encode = [](const auto& value) { sim::tactical::checkpoint_detail::Writer out; out(value); return std::move(out.bytes); };
        // The section ends with the stamps map, the ability motion map (none used here: empty), the records below, then the
        // search count (no unit walks, so none).
        const auto stamps_bytes = encode(original);
        const auto motion_bytes = encode(std::map<EntityId, session_detail::LandAbilityMotion>{});
        const std::uint64_t no_searches = 0;
        // LBS-02/07, LC-66, LC-60: the base shield states, the shield crossings, the bombardment and the bombing run records (none
        // here) follow the motion map, before the search count.
        auto searches_bytes = encode(std::vector<session_detail::LandBaseShield>{});
        const auto crossing_bytes = encode(std::vector<session_detail::LandShieldCrossing>{});
        searches_bytes.insert(searches_bytes.end(), crossing_bytes.begin(), crossing_bytes.end());
        const auto bombard_bytes = encode(std::vector<session_detail::LandBombardment>{});
        searches_bytes.insert(searches_bytes.end(), bombard_bytes.begin(), bombard_bytes.end());
        const auto bombing_bytes = encode(std::vector<session_detail::LandBombingRun>{});
        searches_bytes.insert(searches_bytes.end(), bombing_bytes.begin(), bombing_bytes.end());
        const auto count_bytes = encode(no_searches);
        searches_bytes.insert(searches_bytes.end(), count_bytes.begin(), count_bytes.end());
        const auto tail_of = [&](const Bytes& bytes) { return bytes.size() - searches_bytes.size() - motion_bytes.size(); };
        bool layout = saved.size() > stamps_bytes.size() + motion_bytes.size() + searches_bytes.size()
            && std::equal(searches_bytes.begin(), searches_bytes.end(), saved.end() - static_cast<std::ptrdiff_t>(searches_bytes.size()))
            && std::equal(motion_bytes.begin(), motion_bytes.end(), saved.begin() + static_cast<std::ptrdiff_t>(tail_of(saved)))
            && std::equal(stamps_bytes.begin(), stamps_bytes.end(),
                saved.begin() + static_cast<std::ptrdiff_t>(tail_of(saved) - stamps_bytes.size()));
        expect(layout, "WLAB-08: the land section ends with the stamps map, ascending id to tick, the ability motion map, then the (empty) base shield states and crossings and the search count");
        if (!layout) return;
        const auto with_stamps = [&](const std::map<EntityId, std::uint64_t>& stamps) {
            Bytes bytes(saved.begin(), saved.begin() + static_cast<std::ptrdiff_t>(tail_of(saved) - stamps_bytes.size()));
            const auto replaced = encode(stamps);
            bytes.insert(bytes.end(), replaced.begin(), replaced.end());
            bytes.insert(bytes.end(), motion_bytes.begin(), motion_bytes.end());
            bytes.insert(bytes.end(), searches_bytes.begin(), searches_bytes.end());
            return bytes;
        };
        // A peer at the same tick: restores load into a session whose live roster and tick match.
        const auto peer = [&](const Scene& scene) {
            auto session = std::make_unique<Driver>(scene);
            session->step(serial, 4);
            return session;
        };
        const auto loads = [&](const Scene& scene, const Bytes& bytes) {
            auto target = peer(scene);
            const auto result = target->session.load_land_checkpoint_state(bytes);
            return static_cast<bool>(result);
        };
        const auto with = force_scene(terrain, 900);
        expect(loads(with, saved) && loads(with, with_stamps({{ids.a, *stamp}, {ids.b, 1}})),
            "WLAB-08: a restore takes its own section, and a section with more stamps in range");
        expect(!loads(with, with_stamps({{invalid_entity_id, 1}})),
            "WLAB-08: a restore refuses a stamp for the invalid id");
        expect(!loads(with, with_stamps({{ids.a, source.session.completed_tick() + 1}})),
            "WLAB-08: a restore refuses a stamp later than the saved tick");
        expect(loads(with, with_stamps({})) && !loads(make_scene(terrain), saved),
            "WLAB-08: a restore refuses any stamp when the content has no Force-disabling carrier");
        // Section 30 stores the duel list between effects and walker records.
        // This scene has no detached occupants.
        sim::tactical::checkpoint_detail::Writer walkers;
        for (const auto& member : source.session.land_movement()->members()) walkers(member.walker, member.hover, member.settling);
        const auto stamps_offset = tail_of(saved) - stamps_bytes.size();
        if (walkers.bytes.empty() || walkers.bytes.size() > stamps_offset) {
            expect(false, "the walker block fits before the stamps");
            return;
        }
        const auto walkers_offset = stamps_offset - walkers.bytes.size();
        expect(std::equal(walkers.bytes.begin(), walkers.bytes.end(),
            saved.begin() + static_cast<std::ptrdiff_t>(walkers_offset)), "walker rows precede the stamps");
        const auto empty_duels = encode(std::vector<session_detail::LandDuel>{});
        using Effects = std::vector<session_detail::LandOngoingEffect>;
        if (walkers_offset < empty_duels.size() + encode(Effects{}).size()) {
            expect(false, "the effects and duel lists fit before the walker block");
            return;
        }
        const auto duels_offset = walkers_offset - empty_duels.size();
        expect(std::equal(empty_duels.begin(), empty_duels.end(),
            saved.begin() + static_cast<std::ptrdiff_t>(duels_offset)), "the duel list precedes walker records");
        const auto with_effects = [&](const Effects& effects) {
            const auto offset = duels_offset;
            Bytes bytes(saved.begin(), saved.begin() + static_cast<std::ptrdiff_t>(offset - encode(Effects{}).size()));
            const auto rows = encode(effects);
            bytes.insert(bytes.end(), rows.begin(), rows.end());
            bytes.insert(bytes.end(), saved.begin() + static_cast<std::ptrdiff_t>(offset), saved.end());
            return bytes;
        };
        const auto tick = source.session.completed_tick();
        expect(!loads(with, with_effects({session_detail::LandVehicleTheft{ids.a, ids.b, enemy_member, tick}})),
            "WLAB-34: refuse a fabricated occupant on an ordinary unit");
        const auto both = with_effects({session_detail::LandTelekinesis{ids.a, ids.b, tick - 1, tick + 2},
            session_detail::LandWhirlwind{ids.b, tick, {ids.a}}});
        auto restored = peer(with);
        expect(restored->session.load_land_checkpoint_state(both)
            && take(restored->session.save_land_checkpoint_state()) == both,
            "ongoing land effects preserve tag, activation order, next damage and the hit list");
        expect(!loads(with, with_effects({session_detail::LandTelekinesis{ids.a, ids.b, 0, tick - 1}}))
            && !loads(with, with_effects({session_detail::LandTelekinesis{ids.a, ids.a, tick, tick + 1}}))
            && !loads(with, with_effects({session_detail::LandWhirlwind{ids.b, tick + 1, {}}}))
            && !loads(with, with_effects({session_detail::LandWhirlwind{ids.b, tick, {ids.a, ids.a}}})),
            "ongoing land effects refuse expired deadlines, self holds, future starts and duplicate hits");
        session_detail::LandCharge attached{1, 21, ids.b, {}, session_detail::ChargeTrigger::timer, tick, tick, tick + 3, {}};
        const Effects payloads{session_detail::LandEarthquake{{ids.a, ids.b, tick - 1, tick + 2}},
            session_detail::LandMelee{ids.b, ids.a, 0, tick}, attached, session_detail::LandDeployment{ids.a, ids.container},
            session_detail::LandSpawnClock{ids.a, tick + 2}, session_detail::LandSummon{ids.a, ids.b},
            session_detail::LandCharge{1, 22, invalid_entity_id, {}, session_detail::ChargeTrigger::proximity, tick, tick, 0, whole(9)},
            session_detail::LandCharge{1, 22, invalid_entity_id, {}, session_detail::ChargeTrigger::remote, tick, tick, 0, {}}};
        expect(payloads[0].index() == 6 && payloads[1].index() == 7 && payloads[2].index() == 12
            && payloads[3].index() == 13 && payloads[4].index() == 14 && payloads[5].index() == 15,
            "the ongoing-effect block appends payload tags after the control effects");
        const auto charges = with_effects(payloads);
        auto resumed = peer(with);
        expect(resumed->session.load_land_checkpoint_state(charges)
            && take(resumed->session.save_land_checkpoint_state()) == charges,
            "Earthquake, melee, charges, deployed teams, spawn clocks and summons survive restore in activation order");
        attached.deadline = tick - 1;
        expect(!loads(with, with_effects({attached}))
            && !loads(with, with_effects({session_detail::LandDeployment{invalid_entity_id, 1}})),
            "restore rejects stale charges and deployments without a carrier");
        // Both a truncated current section and the actual prior version must fail.
        const auto version_bytes = encode(static_cast<std::uint16_t>(checkpoint::land_state_section_version));
        const auto old_version = encode(static_cast<std::uint16_t>(checkpoint::land_state_section_version - 1));
        Bytes old = saved;
        old.erase(old.begin() + static_cast<std::ptrdiff_t>(walkers_offset),
            old.begin() + static_cast<std::ptrdiff_t>(stamps_offset));
        expect(!loads(with, old), "a section without its walker records is refused");
        // Section 29 has the same walker records but no duel list.
        old = saved;
        old.erase(old.begin() + static_cast<std::ptrdiff_t>(duels_offset),
            old.begin() + static_cast<std::ptrdiff_t>(walkers_offset));
        expect(!loads(with, old), "a section without its duel list is refused");
        const bool at_offset = std::equal(version_bytes.begin(), version_bytes.end(), old.begin() + 2);
        expect(at_offset, "the land section carries its version after its id");
        if (at_offset) {
            std::copy(old_version.begin(), old_version.end(), old.begin() + 2);
            expect(!loads(with, old), "WLAB-08: the previous land section version is refused");
        }
    }
}

struct Run {
    Bytes state, checkpoint, replay;
    std::vector<std::pair<EntityId, bool>> calls;
    std::vector<std::string> messages;
    bool restored{};
};

// The same orders every time, with an optional restore before the first expiry.
Run script(const Scene& source, const sim::PartitionExecutor& executor, const bool restore) {
    Driver driver(source);
    driver.step(executor, 2);
    const auto ids = find_ids(driver.session);
    Run result;
    const auto started = driver.session.completed_tick();
    driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::activate});
    driver.order({ids.container}, AbilityPayload{AbilityKind::spread_out, AbilityAction::activate});
    driver.step(executor, 4);
    if (restore) {
        // Mid-ability: SPRINT is on and counting down, SPREAD_OUT is on without a limit.
        const auto saved = checkpoint_bytes(driver.session);
        const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(driver.scene.content), executor));
        expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved,
            "a land checkpoint taken while abilities are on restores byte for byte");
        driver.session = std::move(resumed.session);
        result.restored = true;
    }
    driver.step(executor, 12);
    // WLAB-03/06: A expired and is cooling. B's untimed SPRINT ends without a recharge (AB-12).
    const auto cooling = slot_of(driver.session, ids.a, AbilityKind::sprint);
    driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::deactivate});
    driver.step(executor);
    expect(driver.diagnostics == 1 && last_mentions(driver, "not on") && driver.scene.sprint->calls.size() == 4
        && !slot_of(driver.session, ids.b, AbilityKind::sprint).active, "only B takes the switch-off");
    const auto retry = driver.session.completed_tick();
    driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::activate});
    driver.step(executor);
    const auto running = slot_of(driver.session, ids.b, AbilityKind::sprint);
    expect(driver.diagnostics == 2 && last_mentions(driver, "recharging") && !cooling.active
        && cooling.ready_tick == started + sprint_exp + sprint_rech && cooling.ready_tick > retry
        && slot_of(driver.session, ids.a, AbilityKind::sprint) == cooling
        && running.active && running.started_tick == retry && running.ready_tick == 0,
        "A's recharge refusal leaves B's successful activation intact");
    expect(driver.scene.sprint->calls == decltype(result.calls){{std::min(ids.a, ids.b), true},
        {std::max(ids.a, ids.b), true}, {ids.a, false}, {ids.b, false}, {ids.b, true}},
        "SPRINT switches in member order, expires on A and restarts only on B");

    // A also holds the team kind in a different slot. Its SPRINT cooldown must not block the hack.
    const auto& hacks = driver.scene.hack->calls;
    expect(hacks.empty(), "SPRINT and SPREAD_OUT never switch the team hack");
    const AbilityPayload hack{AbilityKind::targeted_hack, AbilityAction::activate, ids.a};
    const auto cast = driver.session.completed_tick();
    driver.order({ids.container}, hack);
    driver.step(executor);
    const auto charged = slot_of(driver.session, ids.container, AbilityKind::targeted_hack);
    expect(driver.diagnostics == 2 && hacks.size() == 1 && hacks.front() == std::pair{ids.container, true}
        && !charged.active && charged.ready_tick == cast + hack_rech
        && slot_of(driver.session, ids.a, AbilityKind::targeted_hack) == AbilitySlot{},
        "only the container switches and starts the team recharge");
    driver.order({ids.container}, hack);
    driver.step(executor);
    expect(driver.diagnostics == 3 && last_mentions(driver, "recharging") && hacks.size() == 1
        && slot_of(driver.session, ids.container, AbilityKind::targeted_hack) == charged
        && slot_of(driver.session, ids.a, AbilityKind::targeted_hack) == AbilitySlot{},
        "the repeat is refused without another team switch or timer change");
    driver.step(executor, 36); // Finish the original 40 ticks including the four command steps.
    result.state = driver.session.canonical_state_bytes();
    result.checkpoint = checkpoint_bytes(driver.session);
    result.replay = take(write_replay(driver.session.record()));
    result.calls = driver.scene.sprint->calls;
    result.messages = driver.messages;
    return result;
}

void determinism(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto dispatch_scene = [&] {
        auto scene = make_scene(terrain);
        scene.content.abilities.profiles[0].abilities.push_back(row(AbilityKind::targeted_hack, 0, hack_rech));
        return scene;
    };
    const auto base = script(dispatch_scene(), serial, false);
    const auto agrees = [&](const Run& run) {
        return run.state == base.state && run.checkpoint == base.checkpoint
            && run.calls == base.calls && run.messages == base.messages;
    };
    expect(!base.state.empty() && !base.calls.empty(), "the land ability script ran");
    const auto restored = script(dispatch_scene(), serial, true);
    expect(restored.restored && agrees(restored),
        "WLAB: save and restore mid-ability ends in the state of the straight run");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(agrees(script(dispatch_scene(), threads, workers == 4U)),
            "land ability state, switches and refusals agree at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(agrees(script(dispatch_scene(), reverse, false)),
            "land ability state, switches and refusals agree with reversed partitions");
    }
    // A replay reproduces the battle (the ability commands are in the record).
    auto scene = dispatch_scene();
    auto replay = take(parse_replay(base.replay));
    auto playback = take(TacticalSession::from_replay(replay, scene.content));
    for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(playback.step(serial));
    expect(playback.canonical_state_bytes() == base.state, "a land ability battle replays to the same state");
}

// AB-45: each human's new land units start on that player's own preference; the toggle works from both, and a save, a load and a
// replay keep the values. Two people with different settings step to the same state on 1/2/4/8 workers.
void autofire_preference(const std::shared_ptr<const LandTerrain>& terrain) {
    const auto preferring = [&](const bool first, const bool second) {
        auto scene = make_scene(terrain);
        auto& abilities = scene.content.abilities;
        abilities.humans = abilities.autofire_defaults = {1, 2};
        abilities.profiles[0].abilities[0].supports_autofire = true; // member A: SPRINT
        auto enemy = profile(enemy_member, {row(AbilityKind::sprint, sprint_exp, sprint_rech)});
        enemy.abilities.front().supports_autofire = true;
        abilities.profiles.push_back(enemy);
        std::ranges::sort(abilities.profiles, {}, &UnitAbilityProfile::type_id);
        if (!first) scene.setup.players[0].flags |= player_flag_manual_abilities;
        if (!second) scene.setup.players[1].flags |= player_flag_manual_abilities;
        return scene;
    };
    const auto enemy_of = [](const TacticalSession& session) {
        for (const auto& instance : session.snapshot()->instances())
            if (instance.type_id == enemy_member) return instance.entity_id;
        throw std::runtime_error("no enemy member");
    };
    for (const bool first : {true, false}) {
        const bool second = !first;
        Bytes agreed;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            Driver driver(preferring(first, second));
            driver.step(threads);
            const auto ids = find_ids(driver.session);
            const auto enemy = enemy_of(driver.session);
            const auto armed = [&](const TacticalSession& session, const EntityId unit) {
                return slot_of(session, unit, AbilityKind::sprint).autofire;
            };
            expect(armed(driver.session, ids.a) == first && armed(driver.session, enemy) == second,
                "AB-45: each player's land units start on that player's own preference");
            expect(!slot_of(driver.session, ids.b, AbilityKind::sprint).autofire,
                "AB-45: an ability without Supports_Autofire is never armed");
            driver.order({ids.container}, {AbilityKind::sprint, first ? AbilityAction::autofire_off : AbilityAction::autofire_on});
            driver.step(threads);
            expect(armed(driver.session, ids.a) == !first && armed(driver.session, enemy) == second,
                "AB-40: the toggle changes the ordered land unit from either starting state");
            const auto saved = checkpoint_bytes(driver.session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
                checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), threads));
            expect(checkpoint_bytes(resumed.session) == saved && armed(resumed.session, ids.a) == !first
                && resumed.session.record().setup.players == driver.scene.setup.players,
                "AB-45: a land save keeps each unit's autofire and each player's preference");
            driver.step(threads, 3);
            const auto record = take(parse_replay(take(write_replay(driver.session.record()))));
            auto playback = take(TacticalSession::from_replay(record, driver.scene.content));
            for (std::uint64_t tick = 0; tick < record.final_tick_count; ++tick) take(playback.step(threads));
            expect(record.setup.players == driver.scene.setup.players
                && playback.canonical_state_bytes() == driver.session.canonical_state_bytes(),
                "AB-45: a land replay keeps the preferences and ends in the same state");
            if (agreed.empty()) agreed = driver.session.canonical_state_bytes();
            else expect(driver.session.canonical_state_bytes() == agreed, "AB-45: the preferences agree at 1/2/4/8 workers");
        }
    }
}

// A land session without land ability content is what it was: no ability state, no effect hears anything.
void no_content(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    auto scene = make_scene(terrain);
    scene.content.abilities = {};
    Driver driver(std::move(scene));
    driver.step(serial, 2);
    const auto ids = find_ids(driver.session);
    expect(!driver.session.ability_state(ids.a).has_value(), "a land type without ability rows carries no ability state");
    driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == 1 && last_mentions(driver, "holds the ability"), "an ability command to a squad whose units hold nothing is refused");
}

// A space battle names only the 32 space kinds: a land-only kind is refused when the command is shaped, as it was before the
// land vocabulary existed; the same command is a valid land command.
void space_refuses_land_kinds() {
    TacticalSetup setup;
    setup.domain = BattleDomain::space;
    setup.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    const PlayerCommand land_kind{{0, 1, 1}, {1}, AbilityPayload{AbilityKind::sprint, AbilityAction::activate}};
    const PlayerCommand space_kind{{0, 1, 2}, {1}, AbilityPayload{AbilityKind::defend, AbilityAction::activate}};
    expect(!encode_command_body(land_kind, setup), "a space battle refuses a land-only ability kind");
    expect(encode_command_body(space_kind, setup).has_value(), "a space battle still takes a space ability kind");
    setup.domain = BattleDomain::land;
    expect(encode_command_body(land_kind, setup).has_value(), "a land battle takes the land-only ability kind");
}

// ---- G2 (#3239) movement and weapon-mode kinds: SPRINT, STIM_PACK, MAXIMUM_FIREPOWER, SPREAD_OUT -------------------------

// The production effects on the same company. Member A holds SPRINT (speed 1.5, damage taken 0.5), SPREAD_OUT and STIM_PACK
// (speed 2, weapon delay 0.5, a quarter of its health); member B holds MAXIMUM_FIREPOWER (delay 0.3, diminishing firepower off).
Scene make_movement_scene(const std::shared_ptr<const LandTerrain>& terrain, const Fixed stim_share) {
    auto scene = make_scene(terrain);
    scene.content.land.ability_effects = make_land_ability_effects();
    scene.content.land.spread_out_spacing = Fixed::from_ratio(9, 5).value();
    for (auto& ability : scene.content.abilities.profiles[0].abilities) { // member A: the table is ascending by type
        if (ability.kind == AbilityKind::sprint) {
            ability.list_entry = 0; // AB-20: only a type's first two listed abilities carry mode multipliers
            ability.modifiers.speed = Fixed::from_ratio(3, 2).value(); ability.modifiers.take_damage = Fixed::from_ratio(1, 2).value();
        } else if (ability.kind == AbilityKind::stim_pack) {
            ability.list_entry = 1;
            ability.modifiers.speed = whole(2); ability.modifiers.weapon_delay = Fixed::from_ratio(1, 2).value();
            ability.activation_damage = stim_share;
        }
    }
    auto maximum = row(AbilityKind::maximum_firepower, 4, 30);
    maximum.list_entry = 0;
    maximum.modifiers.weapon_delay = Fixed::from_ratio(3, 10).value(); maximum.modifiers.allow_target_diminishing_firepower = false;
    scene.content.abilities.profiles[2].abilities.push_back(maximum); // member B
    return scene;
}

void moving_spread_checkpoint(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_movement_scene(terrain, Fixed::from_ratio(1, 4).value());
    for (auto& member : scene.content.land.companies.front().members) {
        member.hard_x = member.hard_y = whole(2);
        member.formation_spacing = Fixed::from_ratio(1, 5).value();
    }
    auto& abilities = scene.content.abilities.profiles.front().abilities;
    auto spread = row(AbilityKind::spread_out, 0, 0);
    spread.list_entry = 0;
    spread.modifiers.speed = Fixed::from_ratio(1, 2).value();
    abilities = {spread};
    const sim::InlineExecutor serial;
    {
        Driver stationary(scene);
        const auto team = find_ids(stationary.session);
        const auto width = [&] {
            const auto members = stationary.session.land_movement()->members();
            const auto a = std::ranges::find(members, team.a, &LandMovingMember::object)->slot.y.raw();
            const auto b = std::ranges::find(members, team.b, &LandMovingMember::object)->slot.y.raw();
            return std::max(a, b) - std::min(a, b);
        };
        const auto compact = width();
        stationary.order({team.container}, {AbilityKind::spread_out, AbilityAction::activate});
        stationary.step(serial);
        expect(!stationary.diagnostics && width() > compact, "Take Cover widens idle rows without a move order");
        stationary.order({team.container}, {AbilityKind::spread_out, AbilityAction::deactivate});
        stationary.step(serial);
        expect(!stationary.diagnostics && width() == compact, "cancelling Take Cover restores compact rows");
    }
    Driver run(std::move(scene));
    const auto ids = find_ids(run.session);
    must(run.session.submit({{0, 1, run.sequence++}, {ids.container}, MovePayload{{whole(700), whole(300), {}}}}));
    run.step(serial, 30);
    run.order({ids.container}, {AbilityKind::spread_out, AbilityAction::activate});
    run.step(serial, 12);
    const auto holder = [&](const TacticalSession& game) {
        const auto members = game.land_movement()->members();
        return *std::ranges::find(members, ids.a, &LandMovingMember::object);
    };
    const auto moving = holder(run.session);
    expect(!run.diagnostics && moving.speed > Fixed{} && moving.speed_limit() == whole(40)
        && slot_of(run.session, ids.container, AbilityKind::spread_out).active,
        "WLAB-13: the moving holder uses the reduced speed cap");
    const auto saved = checkpoint_bytes(run.session);
    auto restored = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(run.scene.setup.content_identity),
        factory(run.scene.content), serial));
    const auto resumed = holder(restored.session);
    expect(!restored.work.resimulated_ticks && checkpoint_bytes(restored.session) == saved
        && resumed.slot == moving.slot && resumed.speed_limit() == moving.speed_limit(),
        "a moving Spread Out checkpoint restores row geometry and the derived speed cap");
    for (int tick = 0; tick < 30; ++tick) {
        run.step(serial);
        static_cast<void>(take(restored.session.step(serial)));
    }
    expect(checkpoint_bytes(restored.session) == checkpoint_bytes(run.session),
        "the restored formation follows the same route as uninterrupted play");
}

void live_spread_out(const std::shared_ptr<const LandTerrain>& terrain) {
    const auto scene = make_scene(terrain);
    platform::LiveSession::Options options;
    options.workers = 2;
    options.pacing = platform::LiveSession::Pacing::driven;
    auto live = take(platform::LiveSession::start(scene.setup, scene.content, options));
    const auto initial = live->frame().latest;
    EntityId a{}, b{};
    for (const auto& instance : initial->instances()) {
        if (instance.type_id == member_a) a = instance.entity_id;
        if (instance.type_id == member_b) b = instance.entity_id;
    }
    const auto matches = [a, b](const platform::LiveLandMotion& motion, bool active) {
        const auto holder = std::ranges::find(motion.members, a, &platform::LiveLandMemberMotion::entity);
        const auto other = std::ranges::find(motion.members, b, &platform::LiveLandMemberMotion::entity);
        return holder != motion.members.end() && holder->spread_out == active && !holder->stop_point
            && other != motion.members.end() && !other->spread_out && !other->stop_point;
    };
    const auto before = live->land_motion();
    expect(before && before->tick == 0 && matches(*before, false), "WLAB-12: both members start unspread");
    must(live->submit({1, {1}, AbilityPayload{AbilityKind::spread_out, AbilityAction::activate}, 0}));
    live->advance_to(1);
    expect(live->wait_for(1, std::chrono::seconds(30)), "live spread-out activation completes");
    const auto active = live->land_motion();
    expect(active && active->tick == 1 && matches(*active, true), "WLAB-12: only the holder publishes spread-out");
    must(live->submit({1, {1}, AbilityPayload{AbilityKind::spread_out, AbilityAction::deactivate}, 1}));
    live->advance_to(2);
    expect(live->wait_for(2, std::chrono::seconds(30)), "live spread-out cancellation completes");
    live->stop();
    expect(!live->failure() && live->rejected_orders().empty(), "both spread-out orders are admitted");
    const auto after = live->land_motion();
    expect(after && after->tick == 2 && matches(*after, false), "WLAB-12: cancellation clears spread-out");
    const auto history = live->land_motion_after(0);
    expect(history.size() == 2 && history.front().tick == 1 && matches(history.front(), true)
        && history.back().tick == 2 && matches(history.back(), false), "motion history retains the active sample");
}

void movement_abilities(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const bool protected_before : {false, true}) {
        auto scene = make_movement_scene(terrain, Fixed::from_ratio(1, 4).value());
        scene.setup.debug_permitted = true;
        Driver probe(std::move(scene));
        probe.step(serial, 2);
        const auto units = find_ids(probe.session);
        PlayerCommand off{{probe.session.completed_tick(), 1, probe.sequence++}, {},
            BattleCheatPayload{BattleCheatKind::objects_damaged, 0, 0}};
        off.debug = true;
        must(probe.session.submit(off));
        if (protected_before) probe.step(serial);
        probe.order({units.container}, AbilityPayload{AbilityKind::stim_pack, AbilityAction::activate});
        probe.step(serial);
        expect(slot_of(probe.session, units.a, AbilityKind::stim_pack).active
            && probe.session.durability_state(units.a).value().hull == whole(protected_before ? 100000 : 75000),
            "damage off suppresses stim hull loss from the next tick without preventing activation");
    }
    {
        // #13483: the console's heal takes a squad by its own ID and fills every member's hull.
        auto scene = make_movement_scene(terrain, Fixed::from_ratio(1, 4).value());
        scene.setup.debug_permitted = true;
        Driver hurt(std::move(scene));
        hurt.step(serial, 2);
        const auto units = find_ids(hurt.session);
        auto members = std::vector<EntityId>{units.a, units.b};
        std::ranges::sort(members);
        const auto hull = [&](const EntityId id) { return hurt.session.durability_state(id).value().hull; };
        must(hurt.session.submit({{hurt.session.completed_tick(), 1, hurt.sequence++}, members, DamagePayload{whole(40000)}}));
        hurt.step(serial);
        expect(hull(units.a) == whole(60000) && hull(units.b) == whole(60000), "the heal fixture damages both members");
        PlayerCommand heal{{hurt.session.completed_tick(), 1, hurt.sequence++}, {units.container}, BattleCheatPayload{BattleCheatKind::heal, 0, 0}};
        heal.debug = true;
        must(hurt.session.submit(heal));
        hurt.step(serial);
        expect(hull(units.a) == whole(100000) && hull(units.b) == whole(100000)
            && hurt.session.debug_use_records(0).back().verb == "heal" && hurt.session.debug_use_records(0).back().accepted,
            "heal restores the whole squad");
    }
    // #13443: the standing recharge switch on land, across a save. Off by default, the same expiry recharges for its full length.
    for (const bool instant : {true, false}) {
        auto scene = make_movement_scene(terrain, Fixed::from_ratio(1, 4).value());
        scene.setup.debug_permitted = true;
        Driver quick(std::move(scene));
        quick.step(serial, 2);
        const auto units = find_ids(quick.session);
        if (instant) {
            PlayerCommand on{{quick.session.completed_tick(), 1, quick.sequence++}, {},
                BattleCheatPayload{BattleCheatKind::instant_recharge, 1, 0}};
            on.debug = true;
            must(quick.session.submit(on));
        }
        const auto started = quick.session.completed_tick();
        quick.order({units.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::activate});
        quick.step(serial, 4);
        const auto saved = checkpoint_bytes(quick.session);
        const auto identities = checkpoint::tactical_identities(quick.scene.setup.content_identity);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(quick.scene.content), serial));
        expect(checkpoint_bytes(resumed.session) == saved
            && resumed.session.debug_use().instant_recharge.size() == (instant ? 1U : 0U), "a save keeps the recharge switch");
        quick.session = std::move(resumed.session);
        quick.step(serial, sprint_exp - 3);
        const auto spent = slot_of(quick.session, units.a, AbilityKind::sprint);
        expect(!spent.active && spent.ready_tick == started + sprint_exp + (instant ? 1U : sprint_rech),
            "the switch ends a land recharge on the next tick");
        // B's untimed SPRINT ends without a recharge, so the next order can switch both members.
        quick.order({units.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::deactivate});
        quick.step(serial);
        quick.order({units.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::activate});
        quick.step(serial);
        expect(slot_of(quick.session, units.a, AbilityKind::sprint).active == instant, "and the ability can be used again at once");
    }
    const auto one = Fixed::from_raw(Fixed::scale);
    const auto where = [&](const std::int64_t x, const std::int64_t y) { return std::optional<sim::math::Vec3>{{whole(x), whole(y), {}}}; };
    Driver driver(make_movement_scene(terrain, Fixed::from_ratio(1, 4).value()));
    driver.step(serial, 2);
    const auto ids = find_ids(driver.session);
    const auto inputs = [&](const EntityId unit) { return driver.session.land_ability_inputs(unit).value(); };
    expect(inputs(ids.a).speed == one && inputs(ids.a).weapon_delay == one && inputs(ids.container).spacing == one
        && !inputs(ids.a).allow_target_diminishing_firepower && !driver.session.land_ability_inputs(9999).has_value(),
        "WLAB-14/37: with nothing on, every ability input is neutral");

    for (const auto kind : {AbilityKind::stealth, AbilityKind::force_cloak}) {
        auto scene = make_movement_scene(terrain, Fixed::from_ratio(1, 4).value());
        auto cloak = row(kind, 6, 9);
        cloak.gui_activated_ability_name = "Hide";
        auto& holder = scene.content.abilities.profiles[2];
        holder.abilities = {cloak};
        holder.stealth_detection_frames = 0;
        auto& handler = holder.special.emplace_back();
        handler.kind = SpecialAbilityKind::stealth;
        handler.style = SpecialActivationStyle::user_input;
        handler.name = cloak.gui_activated_ability_name;
        Driver mode(std::move(scene));
        mode.step(serial, 2);
        const auto holders = find_ids(mode.session);
        const auto start = mode.session.completed_tick();
        mode.order({holders.container}, AbilityPayload{kind, AbilityAction::activate});
        mode.step(serial);
        const auto state = mode.session.ability_state(holders.b).value();
        expect(mode.diagnostics == 0 && state.stealth_on && stealth_invisible(state, start + 1,
            mode.session.abilities().find(member_b)) && !mode.session.ability_state(holders.a)->stealth_on,
            "WLAB-31: cloak hides only a physical holder");
        mode.step(serial, 6);
        expect(!mode.session.ability_state(holders.b)->stealth_on && !slot_of(mode.session, holders.b, kind).active
            && slot_of(mode.session, holders.b, kind).ready_tick == start + 6 + 9,
            "WLAB-31: expiry reveals the holder and starts recharge");
        mode.step(serial, 9);
        mode.order({holders.container}, AbilityPayload{kind, AbilityAction::activate});
        mode.step(serial);
        mode.order({holders.container}, AbilityPayload{kind, AbilityAction::deactivate});
        mode.step(serial);
        expect(mode.diagnostics == 0 && !mode.session.ability_state(holders.b)->stealth_on
            && !slot_of(mode.session, holders.b, kind).active, "WLAB-31: manual cancellation clears the cloak");
    }

    // WLAB-36: only the armed member holds the timed power mode.
    {
        auto scene = make_movement_scene(terrain, Fixed::from_ratio(1, 4).value());
        auto power = row(AbilityKind::power_to_weapons, 4, 7);
        power.list_entry = 0;
        power.modifiers.cause_damage = whole(2);
        power.modifiers.weapon_delay = Fixed::from_ratio(1, 2).value();
        power.modifiers.speed = Fixed::from_ratio(1, 3).value();
        scene.content.abilities.profiles[2].abilities = {power};
        Driver mode(std::move(scene));
        mode.step(serial, 2);
        const auto holders = find_ids(mode.session);
        const auto start = mode.session.completed_tick();
        mode.order({holders.container}, AbilityPayload{AbilityKind::power_to_weapons, AbilityAction::activate});
        mode.step(serial);
        const auto active = mode.session.land_ability_inputs(holders.b).value();
        expect(mode.diagnostics == 0 && active.cause_damage == whole(2) && active.weapon_delay == power.modifiers.weapon_delay
            && active.speed == power.modifiers.speed && mode.session.land_ability_inputs(holders.a)->cause_damage == one,
            "WLAB-36: power mode uses the holder's authored modifiers only");
        mode.step(serial, 4);
        const auto expired = slot_of(mode.session, holders.b, AbilityKind::power_to_weapons);
        expect(!expired.active && expired.ready_tick == start + 4 + 7
            && mode.session.land_ability_inputs(holders.b)->cause_damage == one,
            "WLAB-36: power mode ends at expiry and starts its recharge");
        mode.order({holders.container}, AbilityPayload{AbilityKind::power_to_weapons, AbilityAction::activate});
        mode.step(serial);
        expect(mode.diagnostics == 1 && !slot_of(mode.session, holders.b, AbilityKind::power_to_weapons).active,
            "WLAB-36: a cooling power mode cannot reactivate");
    }

    // WLAB-15: STIM_PACK takes a quarter of the unit maximum health once, at the switch-on, then runs as SPRINT with its own
    // multipliers (speed 2, weapon delay 0.5); only the member that holds it is hurt.
    const auto before = driver.session.durability_state(ids.a).value().hull;
    const auto stim_at = driver.session.completed_tick();
    driver.order({ids.container}, AbilityPayload{AbilityKind::stim_pack, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == 0 && slot_of(driver.session, ids.a, AbilityKind::stim_pack).active,
        "WLAB-15: STIM_PACK switches on through its registered effect");
    expect(before == whole(100000) && driver.session.durability_state(ids.a).value().hull == whole(75000)
        && driver.session.durability_state(ids.b).value().hull == whole(100000),
        "WLAB-15: the switch-on takes Damage_Percent_When_Activated of the maximum health from the unit that holds it");
    expect(inputs(ids.a).speed == whole(2) && inputs(ids.a).weapon_delay == Fixed::from_ratio(1, 2).value()
        && inputs(ids.b).speed == one, "WLAB-15: the active STIM_PACK supplies its speed and weapon-delay multipliers to that unit only");
    driver.step(serial, 5);
    expect(!slot_of(driver.session, ids.a, AbilityKind::stim_pack).active
        && slot_of(driver.session, ids.a, AbilityKind::stim_pack).ready_tick == stim_at + 5 + 5
        && inputs(ids.a).speed == one && driver.session.durability_state(ids.a).value().hull == whole(75000),
        "WLAB-15/09: expiry ends the multipliers and starts the recharge; the self-damage is not given back");

    // WLAB-14: SPRINT supplies its speed multiplier and its damage-taken cut to the member that authors them.
    driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::activate});
    driver.step(serial);
    expect(inputs(ids.a).speed == Fixed::from_ratio(3, 2).value() && inputs(ids.a).take_damage == Fixed::from_ratio(1, 2).value()
        && inputs(ids.b).speed == one && driver.session.durability_state(ids.a).value().hull == whole(75000),
        "WLAB-14: SPRINT supplies speed 1.5 and damage taken 0.5; it deals no self-damage");
    driver.order({ids.container}, AbilityPayload{AbilityKind::sprint, AbilityAction::deactivate});
    driver.step(serial);
    expect(inputs(ids.a).speed == one && inputs(ids.a).take_damage == one, "WLAB-14: the switch-off removes the multipliers");

    // WLAB-12/13: SPREAD_OUT widens the formation row spacing of the container and of its members (1.8), and only while on.
    driver.order({ids.container}, AbilityPayload{AbilityKind::spread_out, AbilityAction::activate});
    driver.step(serial);
    expect(inputs(ids.container).spacing == Fixed::from_ratio(9, 5).value() && inputs(ids.a).spacing == Fixed::from_ratio(9, 5).value()
        && inputs(ids.b).spacing == Fixed::from_ratio(9, 5).value(), "WLAB-13: a spread-out container widens its members spacing by the coefficient");
    driver.order({ids.container}, AbilityPayload{AbilityKind::spread_out, AbilityAction::deactivate});
    driver.step(serial);
    expect(inputs(ids.container).spacing == one && inputs(ids.a).spacing == one, "WLAB-12: switch-off restores the spacing of 1");
    moving_spread_checkpoint(terrain);
    live_spread_out(terrain);

    // WLAB-37: MAXIMUM_FIREPOWER succeeds with no unit-level effect; its row supplies the weapon delay and the flag while it is on.
    const auto fired_at = driver.session.completed_tick();
    AbilityPayload aimed{AbilityKind::maximum_firepower, AbilityAction::activate, invalid_entity_id, 0xffffffffU, where(160, 150)};
    driver.order({ids.container}, aimed);
    driver.step(serial);
    expect(driver.diagnostics == 0 && slot_of(driver.session, ids.b, AbilityKind::maximum_firepower).active
        && inputs(ids.b).weapon_delay == Fixed::from_ratio(3, 10).value()
        && inputs(ids.b).allow_target_diminishing_firepower == std::optional<bool>(false),
        "WLAB-37: MAXIMUM_FIREPOWER supplies weapon delay 0.3 and the diminishing-firepower flag while on");
    driver.step(serial, 4);
    expect(!slot_of(driver.session, ids.b, AbilityKind::maximum_firepower).active
        && slot_of(driver.session, ids.b, AbilityKind::maximum_firepower).ready_tick == fired_at + 4 + 30
        && inputs(ids.b).weapon_delay == one && !inputs(ids.b).allow_target_diminishing_firepower,
        "WLAB-37/09: it ends after its 4 frames and recharges for 30");

    // U-LAB-3 (unverified): a self-damage at or above the whole health leaves the unit alive at the smallest positive hull.
    Driver lethal(make_movement_scene(terrain, whole(2)));
    lethal.step(serial, 2);
    const auto lethal_ids = find_ids(lethal.session);
    lethal.order({lethal_ids.container}, AbilityPayload{AbilityKind::stim_pack, AbilityAction::activate});
    lethal.step(serial);
    expect(lethal.diagnostics == 0 && lethal.session.durability_state(lethal_ids.a).value().hull.raw() == 1,
        "U-LAB-3: a stim self-damage never kills in this build; the hull stops at its smallest positive value");

    // Determinism: the same script at 1/2/4/8 workers, and with reversed partitions, ends in one state.
    const auto run = [&](const sim::PartitionExecutor& executor) {
        Driver replay(make_movement_scene(terrain, Fixed::from_ratio(1, 4).value()));
        replay.step(executor, 2);
        const auto replay_ids = find_ids(replay.session);
        replay.order({replay_ids.container}, AbilityPayload{AbilityKind::stim_pack, AbilityAction::activate});
        replay.step(executor, 3);
        replay.order({replay_ids.container}, AbilityPayload{AbilityKind::spread_out, AbilityAction::activate});
        replay.step(executor, 20);
        return replay.session.canonical_state_bytes();
    };
    const auto base = run(serial);
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(count);
        expect(run(threads) == base, "G2 abilities end in one state at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(count);
        expect(run(reverse) == base, "G2 abilities end in one state with reversed partitions at 1/2/4/8 workers");
    }
}

// ---- G2 PR B (#3239): JET_PACK's ability part and DEPLOY ----------------------------------------------------------------

// Member A holds JET_PACK (radius 200, recharge 45) and is the one multi-locomotor type; member B holds JET_PACK with the
// stock -1 (unlimited) and a single locomotor. DEPLOY has no timer (WLAB-09), so its row carries none.
Scene make_jump_scene(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_movement_scene(terrain, Fixed::from_ratio(1, 4).value());
    auto& a = scene.content.abilities.profiles[0].abilities;
    for (auto& ability : a) if (ability.kind == AbilityKind::deploy) { ability.expiration_frames = 0; ability.recharge_frames = 0; }
    auto jump_a = row(AbilityKind::jet_pack, 0, 45);
    jump_a.effective_radius = whole(200);
    a.push_back(jump_a);
    auto jump_b = row(AbilityKind::jet_pack, 0, 45);
    jump_b.effective_radius = Fixed::from_raw(-Fixed::scale);
    scene.content.abilities.profiles[2].abilities.push_back(jump_b);
    auto deploy_b = row(AbilityKind::deploy, 0, 0);
    scene.content.abilities.profiles[2].abilities.push_back(deploy_b);
    scene.content.land.multi_locomotor_types = {member_a};
    return scene;
}

// WDP-09, WLAB-71: only the second barrel can bear on a level target inside deployment range.
Scene swapped_launcher(Scene source) {
    source.content.land.weapon_swaps.push_back({member_a, std::uint8_t{1}});
    auto& launcher = source.content.combat.profiles.front();
    launcher.projectile_selects_muzzle = true;
    auto& gun = launcher.weapons.front();
    gun.ability_shot = gun.shot;
    // The inactive grenade cannot reach even from the squad position.
    gun.shot->speed = whole(4);
    auto& short_arc = gun.shot->flight.emplace();
    short_arc.kind = FlightKind::grenade;
    short_arc.curve_distance = whole(1);
    gun.muzzles = {{{}, {}, whole(30)}, {}};
    gun.cone_width = whole(180);
    gun.cone_height = whole(5);
    return source;
}

// LC-31/WLAB-17: one clocked body gun, no mobile weapon or alternate battery.
void deployment_orders(const Scene& source) {
    const sim::InlineExecutor serial;
    test_support::ReverseOrderExecutor reverse(4);
    Driver driver(source);
    auto& session = driver.session;
    const auto ids = find_ids(session);
    const auto body = [&](const TacticalSession& game, EntityId id) -> LandMovingMember {
        const auto all = game.land_movement()->members();
        const auto found = std::ranges::find(all, id, &LandMovingMember::object);
        if (found == all.end()) throw std::runtime_error("missing artillery member");
        return *found;
    };
    const auto root = session.land_movement()->squads()[body(session, ids.a).squad].object;
    const auto spotter = session.land_movement()->squads()[body(session, ids.b).squad].object;
    const auto identities = checkpoint::tactical_identities(source.setup.content_identity);
    const auto restore = [&](const TacticalSession& game) {
        const auto bytes = checkpoint_bytes(game);
        auto peer = take(checkpoint::load_tactical_checkpoint(bytes, identities, factory(source.content), serial));
        expect(peer.work.resimulated_ticks == 0 && checkpoint_bytes(peer.session) == bytes,
            "LC-31: restore the switch, order and clock directly");
        return peer;
    };
    const auto advance = [&](int count, bool fire) {
        bool fired = false;
        for (int i = 0; i < count; ++i) {
            const auto output = take(session.step(serial));
            for (const auto& event : output.snapshot->combat_events())
                if (event.shooter == ids.a && event.kind == CombatEventKind::weapon_fired) {
                    expect(body(session, ids.a).state == LandWalkState::deployed && event.weapon == object_weapon,
                        "LC-31: only a ready body fires");
                    fired = true;
                }
        }
        expect(fired == fire, "LC-31: firing respects the physical switch");
    };
    const auto resume = [&](int count, bool fire) {
        auto peer = restore(session);
        advance(count, fire);
        for (int i = 0; i < count; ++i) take(peer.session.step(reverse));
        expect(checkpoint_bytes(peer.session) == checkpoint_bytes(session),
            "LC-31: restored order continues identically across reversed partitions");
    };
    const auto issue = [&](CommandPayload payload) {
        must(session.submit({{session.completed_tick(), 1, driver.sequence++}, {root}, std::move(payload)}));
    };
    const auto origin = session.unit_state(ids.a)->position;
    advance(60, false);
    const auto target = session.combat_state(ids.a)->attack_target;
    expect(target && session.unit_state(target)->type_id == enemy_member && !session.combat_state(ids.a)->direct
        && !slot_of(session, ids.a, AbilityKind::deploy).active && session.unit_state(ids.a)->position == origin,
        "LC-31: passive sight tracks the hostile while packed, without movement or activation");
    issue(AttackPayload{2});
    advance(1, false);
    expect(body(session, ids.a).state == LandWalkState::deploying && body(session, ids.a).deployment_frame == Fixed{}
        && session.unit_state(root)->order.target == 2 && session.combat_state(ids.a)->attack_target == target
        && session.combat_state(ids.a)->direct && slot_of(session, ids.a, AbilityKind::deploy).active,
        "LC-31: explicit attack deploys at zero and keeps the resolved physical target");
    resume(3, false);
    resume(90, true);
    {
        Driver swapped(swapped_launcher(source));
        auto& game = swapped.session;
        swapped.step(serial, 60);
        must(game.submit({{game.completed_tick(), 1, swapped.sequence++}, {root}, AttackPayload{2}}));
        swapped.step(serial);
        expect(body(game, ids.a).state == LandWalkState::deploying && slot_of(game, ids.a, AbilityKind::deploy).active,
            "LC-31: the attack order previews the active barrel and deploys immediately");
        bool fired = false;
        for (int tick = 0; tick < 90 && !fired; ++tick) {
            const auto frame = take(game.step(serial));
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired || event.shooter != ids.a) continue;
                expect(body(game, ids.a).state == LandWalkState::deployed && event.presentation_muzzle == 1U
                    && (event.outcome & fired_ability_shot) && event.launch.z == Fixed{},
                    "the deployed launcher fires the direct shot from the same second barrel");
                fired = true;
            }
        }
        expect(fired, "the swapped launcher fires after deployment");
    }
    issue(MovePayload{{whole(-500), whole(150), {}}});
    driver.step(serial);
    expect(body(session, ids.a).state == LandWalkState::deployed && session.unit_state(root)->order.target == 2,
        "LC-31: a refused destination cannot pack a held launcher");

    const MovePayload move{{whole(150), whole(50), {}}};
    auto cancelled = restore(session);
    auto& mixed = cancelled.session;
    const auto tick = mixed.completed_tick();
    must(mixed.submit({{tick, 1, driver.sequence++}, {root, spotter}, MovePayload{{whole(150), whole(250), {}}}}));
    take(mixed.step(serial));
    expect(body(mixed, ids.a).state == LandWalkState::undeploying && mixed.unit_state(ids.b)->order.kind == OrderKind::move
        && mixed.record().commands.back().units == std::vector<EntityId>{root, spotter},
        "LC-31: mixed selection keeps both roots and gives the spotter independent travel");
    must(mixed.submit({{tick + 1, 1, driver.sequence++}, {root}, StopPayload{}}));
    take(mixed.step(serial));
    expect(body(mixed, ids.a).deployment_frame == whole(1) && mixed.unit_state(root)->order.issued_tick == tick,
        "LC-31: cancellation preserves the exit visit and timestamp");
    auto stopped = restore(mixed);
    for (int i = 0; i < 30; ++i) {
        take(mixed.step(serial));
        take(stopped.session.step(reverse));
    }
    expect(mixed.unit_state(ids.a)->order.kind == OrderKind::stop && mixed.unit_state(ids.a)->position == origin
        && body(mixed, ids.a).state == LandWalkState::stopped && checkpoint_bytes(mixed) == checkpoint_bytes(stopped.session),
        "LC-31: stop cancels pending travel without extending pack-up or reviving the destination on restore");

    issue(move);
    advance(1, false);
    expect(body(session, ids.a).state == LandWalkState::undeploying && body(session, ids.a).deployment_frame == Fixed{}
        && session.unit_state(ids.a)->order.destination == move.destination && !slot_of(session, ids.a, AbilityKind::deploy).active,
        "LC-31: accepted move starts pack-up at zero with the requested destination");
    resume(4, false);
    expect(body(session, ids.a).deployment_frame == whole(4) && session.unit_state(ids.a)->position == origin
        && body(session, ids.a).speed == Fixed{} && session.combat_state(ids.a)->attack_target == target,
        "LC-31: pack-up keeps the target with no early path or drift");
    {
        auto peer = restore(session);
        auto bytes = take(session.save_land_checkpoint_state());
        const auto start = session.land_movement()->squads()[body(session, ids.a).squad].position;
        sim::tactical::checkpoint_detail::Writer before, after;
        before(start, move.destination.x, move.destination.y);
        after(start, move.destination.x, whole(70));
        const auto found = std::search(bytes.begin(), bytes.end(), before.bytes.begin(), before.bytes.end());
        if (found == bytes.end() || before.bytes.size() != after.bytes.size()) throw std::runtime_error("held move encoding");
        std::copy(after.bytes.begin(), after.bytes.end(), found);
        expect(!peer.session.load_land_checkpoint_state(bytes), "LC-31: a substituted pack-up destination fails restore");
    }
    resume(1, false);
    expect(body(session, ids.a).state == LandWalkState::stopped && session.unit_state(ids.a)->position == origin,
        "LC-31: exit releases only after the last frozen visit");
    resume(150, false);
    expect(session.unit_state(root)->position == move.destination && session.unit_state(ids.a)->position != origin
        && session.combat_state(ids.a)->attack_target == target, "LC-31: the held move completes with target retained");
    const auto parked = session.unit_state(ids.a)->position;
    issue(AbilityPayload{AbilityKind::deploy, AbilityAction::activate});
    advance(90, true);
    issue(AbilityPayload{AbilityKind::deploy, AbilityAction::deactivate});
    advance(40, false);
    expect(session.unit_state(ids.a)->position == parked && session.unit_state(root)->order.kind == OrderKind::stop
        && session.combat_state(ids.a)->attack_target == target, "LC-31: manual pack-up retains contact without travel");
    const auto replay = take(parse_replay(take(write_replay(session.record()))));
    expect(replay.commands.size() == 5 && std::holds_alternative<AttackPayload>(replay.commands.front().payload)
        && std::get<MovePayload>(replay.commands[2].payload).destination == move.destination,
        "LC-31: only issued orders in replay, including the refused click");
    auto playback = take(TacticalSession::from_replay(replay, source.content));
    for (std::uint64_t i = 0; i < replay.final_tick_count; ++i) take(playback.step(reverse));
    expect(playback.canonical_state_bytes() == session.canonical_state_bytes(), "LC-31: replay reconstructs both switches");

    const auto stays_packed = [&](Scene scene, PlayerId issuer, AttackPayload attack) {
        Driver refused(std::move(scene));
        must(refused.session.submit({{0, issuer, 1}, {root}, attack}));
        refused.step(serial, 40); // past the chase's second look at its target
        expect(!slot_of(refused.session, ids.a, AbilityKind::deploy).active && refused.session.unit_state(ids.a)->position == origin,
            "LC-31: a refused attack does not deploy or walk");
    };
    stays_packed(source, 2, AttackPayload{2});
    stays_packed(source, 1, AttackPayload{spotter});
    stays_packed(source, 1, AttackPayload{2, 0});
    // A replacement may meet a pending search. Only a successful switch
    // can discard that search and install the new attack.
    for (const bool enabled : {false, true}) {
        auto queued = source;
        if (!enabled) queued.content.land.ability_effects.reset();
        Driver pending(std::move(queued));
        must(pending.session.submit({{0, 1, 1}, {root}, move}));
        must(pending.session.submit({{0, 1, 2}, {root}, AttackPayload{2}}));
        pending.step(serial, 20);
        const auto unit = pending.session.unit_state(ids.a).value();
        expect(enabled ? unit.order.kind == OrderKind::attack && unit.position == origin
                           && body(pending.session, ids.a).state == LandWalkState::deployed
                       : unit.order.kind == OrderKind::move && unit.position != origin && pending.diagnostics != 0,
            "LC-31: the WLAB-17 result controls replacement of a pending move");
    }
    auto distant = source;
    distant.setup.units[1].position.x = whole(700);
    // LC-29: out of reach the piece walks in, still packed (deployment_chase follows it to its shot).
    Driver walking(std::move(distant));
    must(walking.session.submit({{0, 1, 1}, {root}, AttackPayload{2}}));
    walking.step(serial, 40);
    expect(!slot_of(walking.session, ids.a, AbilityKind::deploy).active && walking.session.unit_state(ids.a)->position.x > origin.x,
        "LC-29: an attack beyond reach walks towards its target without deploying");
    // Just outside: past the hard extent its deploy test reads (300 + 2), inside the soft radius its gun reads (300 + 40).
    auto strip = source;
    strip.setup.units[1].position.x = whole(470);
    for (auto& row : strip.content.combat.footprints) if (row.type_id == enemy_member) row.radius = whole(40);
    Driver edge(std::move(strip));
    must(edge.session.submit({{0, 1, 1}, {root}, AttackPayload{2}}));
    edge.step(serial, 600);
    expect(edge.session.unit_state(ids.a)->position.x > origin.x && slot_of(edge.session, ids.a, AbilityKind::deploy).active,
        "LC-29: a launcher just outside its deploy range walks the last bit and deploys");
    auto too_close = source;
    too_close.content.combat.profiles.front().min_attack_distance = whole(140);
    // Inside its minimum range it walks out, packed, and deploys there (the original's MPTL and SPMA-T both walk out).
    // The search widens its rings by the body's hard radius (LP-24), here 5. It stops once it is
    // more than 142 away (the minimum and the target's half size), plus its braking distance of 21.
    for (auto& member : too_close.content.land.companies.front().members)
        if (member.type == member_a) { member.hard_x = whole(4); member.hard_y = whole(3); }
    const auto aim = too_close.setup.units[1].position.x;
    Driver backing(std::move(too_close));
    const auto packed_at = backing.session.unit_state(ids.a)->position;
    must(backing.session.submit({{0, 1, 1}, {root}, AttackPayload{2}}));
    backing.step(serial, 40);
    expect(!slot_of(backing.session, ids.a, AbilityKind::deploy).active
            && backing.session.unit_state(ids.a)->position.x < packed_at.x,
        "LC-31: a launcher inside its minimum range walks away from its target without deploying");
    backing.step(serial, 600);
    const auto out = aim.raw() - backing.session.unit_state(ids.a)->position.x.raw();
    expect(slot_of(backing.session, ids.a, AbilityKind::deploy).active, "LC-31: and deploys once it is out");
    expect(out > whole(142).raw() && out <= whole(166).raw(), "LC-31: just past its minimum and the target's half size");
    // In reach, but of a category that no gun of the piece may fire at.
    auto barred = source;
    auto& profiles = barred.content.combat.profiles;
    const auto quarry = std::ranges::find(profiles, enemy_member, &CombatProfile::type_id);
    if (quarry == profiles.end()) throw std::runtime_error("missing target profile");
    quarry->category_bits = 1;
    for (auto& gun : profiles) for (auto& weapon : gun.weapons) weapon.category_restrictions |= 1;
    stays_packed(std::move(barred), 1, AttackPayload{2});
    auto hidden = source;
    const auto& terrain = *hidden.content.land_terrain;
    hidden.content.fog = take(skirmish::land_fog_rules(terrain.width(), terrain.height(), terrain.spacing(), whole(20), whole(6)));
    stays_packed(std::move(hidden), 1, AttackPayload{2});
}

// LC-29/LC-31: a packed launcher ordered on a target beyond its range walks into range, deploys there and only then fires.
void deployment_chase(Scene source) {
    const sim::InlineExecutor serial;
    source.setup.units[1].position = {whole(850), whole(150), {}};
    Driver driver(swapped_launcher(std::move(source)));
    auto& session = driver.session;
    const auto ids = find_ids(session);
    const auto all = session.land_movement()->members();
    const auto member = std::ranges::find(all, ids.a, &LandMovingMember::object);
    expect(member != all.end(), "LC-29: the launcher is a movement member");
    const auto root = session.land_movement()->squads()[member->squad].object;
    const auto origin = session.unit_state(ids.a)->position;
    must(session.submit({{session.completed_tick(), 1, driver.sequence++}, {root}, AttackPayload{2}}));
    bool fired = false, deployed_first = true;
    Fixed fired_at{};
    Bytes deploying;
    for (int tick = 0; tick < 1800 && !fired; ++tick) {
        const auto output = take(session.step(serial));
        const auto members = session.land_movement()->members();
        const auto body = std::ranges::find(members, ids.a, &LandMovingMember::object);
        if (deploying.empty() && body != members.end() && body->state == LandWalkState::deploying)
            deploying = checkpoint_bytes(session);
        for (const auto& event : output.snapshot->combat_events()) {
            if (event.shooter != ids.a || event.kind != CombatEventKind::weapon_fired) continue;
            expect(event.presentation_muzzle == 1U, "the chase retries deployment with the active barrel");
            deployed_first = body != members.end() && body->state == LandWalkState::deployed;
            fired_at = session.unit_state(ids.a)->position.x;
            fired = true;
        }
    }
    expect(fired && deployed_first, "LC-29: the launcher walks into range, deploys and fires only deployed");
    expect(fired && fired_at.raw() > origin.x.raw() + whole(300).raw() && whole(850).raw() - fired_at.raw() <= whole(300).raw(),
        "LC-29: it fires from inside its 300 range, having walked there from beyond it");
    expect(session.unit_state(root)->order.kind == OrderKind::attack && session.unit_state(root)->order.target == 2,
        "LC-29: the deployment keeps the attack order on its target");
    expect(!deploying.empty(), "the chase passes through automatic deployment");
    const auto firing = checkpoint_bytes(session);
    driver.step(serial, 30);
    for (const auto& bytes : {deploying, firing}) {
        auto restored = take(checkpoint::load_tactical_checkpoint(bytes,
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        expect(!restored.work.resimulated_ticks && checkpoint_bytes(restored.session) == bytes,
            "automatic deployment restores directly during the transition and after firing");
        while (restored.session.completed_tick() < session.completed_tick()) take(restored.session.step(serial));
        expect(checkpoint_bytes(restored.session) == checkpoint_bytes(session),
            "the restored launcher continues the original attack identically");
    }
}

// WLAB-07/17/20: a mod can give both switches to one independent member.
void deployment_hunt(const Scene& scene) {
    const sim::InlineExecutor serial;
    test_support::ReverseOrderExecutor reverse(4);
    const AbilityPayload hunt{AbilityKind::hunt, AbilityAction::activate};
    for (const bool timed : {false, true}) {
        auto source = scene;
        source.content.abilities.profiles.front().abilities.push_back(row(AbilityKind::hunt, timed ? 3U : 0U, 0));
        Driver driver(std::move(source));
        auto& session = driver.session;
        const auto ids = find_ids(session);
        driver.order({ids.container}, hunt);
        driver.order({ids.container}, {AbilityKind::deploy, AbilityAction::activate});
        driver.step(serial);
        driver.order({ids.container}, {AbilityKind::deploy, AbilityAction::deactivate});
        driver.step(serial, 2);
        expect(!driver.diagnostics && slot_of(session, ids.a, AbilityKind::hunt).active
            && !slot_of(session, ids.a, AbilityKind::deploy).active, "manual pack-up keeps the earlier Hunt switch");
        if (!timed) driver.order({ids.container}, {AbilityKind::hunt, AbilityAction::deactivate});
        driver.step(serial);
        const auto stop = session.unit_state(ids.a)->order;
        expect(!slot_of(session, ids.a, AbilityKind::hunt).active && stop.kind == OrderKind::stop
            && stop.issued_tick == 1 && session.unit_state(ids.container)->order == stop,
            "cancelling or expiring Hunt preserves the exit timestamp on both orders");
        driver.order({ids.container}, hunt);
        driver.step(serial);
        expect(last_mentions(driver, "movement locked") && !slot_of(session, ids.a, AbilityKind::hunt).active,
            "the physical exit still blocks a new Hunt after the deploy slot clears");
        const auto saved = checkpoint_bytes(session);
        auto peer = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        driver.step(serial, 2);
        take(peer.session.step(reverse));
        take(peer.session.step(reverse));
        expect(peer.work.resimulated_ticks == 0 && checkpoint_bytes(peer.session) == checkpoint_bytes(session),
            "the original exit clock survives direct restore and reversed continuation");
        driver.order({ids.container}, hunt);
        driver.step(serial);
        expect(driver.diagnostics == 1 && slot_of(session, ids.a, AbilityKind::hunt).active,
            "Hunt can start again after physical release");
    }
}

// Present an older frame while the driven session is already mobile again.
void live_deployment_pose(Scene scene) {
    namespace clips = presentation::animation::clip_types;
    using presentation::live::land_deployment_pose;
    constexpr auto frame = presentation::animation::land_clip_subdivisions;
    platform::LiveSession::Options options;
    options.workers = 2;
    options.local_land_player = 1;
    options.pacing = platform::LiveSession::Pacing::driven;
    scene.content.abilities.profiles.front().abilities.push_back(row(AbilityKind::hunt, 0, 0));
    auto live = take(platform::LiveSession::start(scene.setup, scene.content, options));
    EntityId launcher{}, spotter{}, root{};
    for (const auto& instance : live->frame().latest->instances()) {
        if (instance.type_id == member_a) launcher = instance.entity_id;
        if (instance.type_id == member_b) spotter = instance.entity_id;
    }
    for (const auto& [entity, squad] : live->land_roster()) if (entity == launcher) root = squad;
    if (!launcher || !spotter || !root) throw std::runtime_error("missing live deployment roster");
    must(live->submit({1, {root}, AbilityPayload{AbilityKind::deploy, AbilityAction::activate}, 0}));
    live->advance_to(10);
    expect(live->wait_for(10, std::chrono::seconds(30)), "live deployment reaches hold");
    must(live->submit({1, {root}, AbilityPayload{AbilityKind::deploy, AbilityAction::deactivate}, 10}));
    live->advance_to(16);
    expect(live->wait_for(16, std::chrono::seconds(30)), "live deployment exits");
    // Repeat with the ordinary attack and move. The same publications drive the
    // HUD and the hull, even when the viewer reads them after both switches.
    must(live->submit({1, {root}, AttackPayload{2}, 16}));
    must(live->submit({1, {root}, MovePayload{{whole(150), whole(50), {}}}, 26}));
    live->advance_to(32);
    expect(live->wait_for(32, std::chrono::seconds(30)), "live move releases the launcher");
    live->stop();
    expect(!live->failure() && live->rejected_orders().empty(), "manual and order-driven switches admitted");
    const auto commands = live->record().commands;
    expect(commands.size() == 4 && commands[0].key.tick == 0 && commands[1].key.tick == 10
        && commands[2].key.tick == 16 && commands[3].key.tick == 26
        && std::holds_alternative<AttackPayload>(commands[2].payload) && std::holds_alternative<MovePayload>(commands[3].payload)
        && std::ranges::all_of(commands, [&](const auto& command) {
            return command.units.size() == 1 && command.units.front() == root;
        }), "LC-31: automatic switches add no commands and retain the independent root and issued ticks");

    auto& content = scene.content.land;
    const auto frames = [](std::size_t type) { return type == clips::deploy ? 9U : type == clips::undeploy ? 10U : 0U; };
    std::vector<platform::LiveLandMotion> history;
    const auto member = [&](std::uint64_t tick, EntityId entity) {
        const auto count = live->land_motion_through(tick - 1, tick, history);
        if (count != 1 || history.front().tick != tick) throw std::runtime_error("missing live deployment tick");
        const auto& members = history.front().members;
        const auto found = std::ranges::find(members, entity, &platform::LiveLandMemberMotion::entity);
        if (found == members.end()) throw std::runtime_error("missing live deployment member");
        return *found;
    };
    const auto matches = [&](std::uint64_t tick, LandWalkState state, std::uint64_t elapsed,
                             std::size_t clip, std::uint64_t position) {
        const auto sample = member(tick, launcher);
        const auto pose = land_deployment_pose(content, member_a, sample, frames);
        return sample.state == state && sample.deployment_ticks == elapsed && pose && pose->type == clip
            && pose->rate == whole(2) && pose->position == position;
    };
    expect(matches(1, LandWalkState::deploying, 0, clips::deploy, 0)
        && matches(5, LandWalkState::deploying, 4, clips::deploy, 4 * frame)
        && matches(7, LandWalkState::deployed, 6, clips::deploy, 6 * frame)
        && matches(9, LandWalkState::deployed, 8, clips::deploy, 8 * frame)
        && matches(10, LandWalkState::deployed, 8, clips::deploy, 8 * frame),
        "LC-31: readiness precedes the saturated pose, excluding the duplicate sample");
    expect(matches(11, LandWalkState::undeploying, 0, clips::undeploy, 0)
        && matches(15, LandWalkState::undeploying, 4, clips::undeploy, 4 * 24 * 2 * frame / 30),
        "LC-31: exit restarts at zero and uses its own FPS without accumulating step rounding");
    const auto hud = [&](std::uint64_t tick, bool active, bool allowed) {
        const auto snapshot = live->snapshot_at(tick);
        if (!snapshot) return false;
        for (const auto& body : snapshot->instances()) if (body.entity_id == launcher) {
            const auto slot = std::ranges::find(body.abilities, AbilityKind::deploy, &AbilityStatus::kind);
            return slot != body.abilities.end() && slot->active == active && (!active || slot->started_tick == 16)
                && live->land_deploy_allowed(tick, root, launcher) == allowed;
        }
        return false;
    };
    expect(hud(17, true, true) && matches(17, LandWalkState::deploying, 0, clips::deploy, 0)
        && hud(23, true, true) && matches(23, LandWalkState::deployed, 6, clips::deploy, 6 * frame)
        && hud(27, false, false) && matches(27, LandWalkState::undeploying, 0, clips::undeploy, 0)
        && hud(31, false, false) && hud(32, false, true) && member(32, launcher).state == LandWalkState::stopped
        && member(32, launcher).position == member(16, launcher).position
        && !live->land_deploy_allowed(17, root, spotter),
        "WLAB-17: attack marks entry before readiness, move clears the mark before travel and exit blocks re-entry");
    const auto can_hunt = [&](std::uint64_t tick) {
        return live->land_hunt_allowed(tick, root, std::span<const EntityId>(&launcher, 1), false);
    };
    expect(can_hunt(0) && !can_hunt(1) && !can_hunt(10) && !can_hunt(15) && can_hunt(16)
        && !can_hunt(17) && !can_hunt(23) && !can_hunt(27) && !can_hunt(31) && can_hunt(32),
        "WLAB-07: the retained Hunt gate follows both physical cycles at the displayed tick");
    const auto released = member(16, launcher);
    expect(released.state == LandWalkState::stopped && !released.deployment_ticks
        && !land_deployment_pose(content, member_a, released, frames)
        && !land_deployment_pose(content, member_a, member(9, spotter), frames),
        "LC-31: no deployment on recovery or on a different physical member");
    const auto held = member(9, launcher);
    expect(matches(15, LandWalkState::undeploying, 4, clips::undeploy, 4 * 24 * 2 * frame / 30),
        "LC-31: presenting the same exit tick again after other samples preserves its phase");
    expect(!land_deployment_pose(content, member_a, held, [](std::size_t) { return 0U; })
        && !land_deployment_pose(content, member_a, held, [](std::size_t) { return 10U; })
        && !land_deployment_pose(content, member_b, held, frames),
        "LC-31: a missing clip, mismatched player or unbound type cannot reuse the held pose");
    auto& builder = content.builders[member_b];
    builder.rate = whole(1);
    builder.deploy = {10, Fixed::from_ratio(45, 2).value(), 10, 11};
    auto ready = held;
    ready.deployment_ticks = builder.deploy.almost_finished_ticks;
    const auto partial = land_deployment_pose(content, member_b, ready, frames);
    expect(partial && partial->type == clips::deploy && partial->position == 15 * frame / 2,
        "WLAB-17: a builder uses its own fractional mounted FPS and rate even at deployed readiness");
}

void automatic_deployment(Scene source) {
    std::erase_if(source.content.abilities.profiles.front().abilities,
        [](const auto& ability) { return ability.kind == AbilityKind::deploy; });
    auto& policy = source.content.land.fire_deployments.at(member_a);
    policy.automatic = policy.shield_only_deployed = true;
    policy.walk_distance = whole(45);
    policy.walk_speed = whole(30);
    policy.clocks = LandFireDeployment::Clocks{{14, whole(30), 5, 6}, {14, whole(30), 5, 6}, whole(2)};
    auto& health = source.content.durability.profiles.front();
    health.max_shields = whole(100);
    health.shield_armor_type = 0;
    source.content.durability.damage->default_damage_type = 0;
    source.setup.units[1].position = {whole(800), whole(700), {}};
    const sim::InlineExecutor serial;
    test_support::ReverseOrderExecutor reverse(4);
    Driver driver(source);
    auto& game = driver.session;
    const auto id = find_ids(game).a;
    const auto body = [&]() -> const LandMovingMember& {
        return *std::ranges::find(game.land_movement()->members(), id, &LandMovingMember::object);
    };
    const auto root = game.land_movement()->squads()[body().squad].object;
    const auto resume = [&](std::uint64_t steps) {
        const auto bytes = checkpoint_bytes(game);
        auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(source.setup.content_identity),
            factory(source.content), serial));
        expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == bytes,
            "LDA-03: restore a partial clip without replaying an order");
        driver.step(serial, steps);
        for (std::uint64_t i = 0; i < steps; ++i) take(loaded.session.step(reverse));
        expect(checkpoint_bytes(game) == checkpoint_bytes(loaded.session),
            "LDA-03: restored deployment continues identically in reversed partitions");
    };
    const auto issue = [&](EntityId target, CommandPayload payload) {
        must(game.submit({{game.completed_tick(), 1, driver.sequence++}, {target}, std::move(payload)}));
        driver.step(serial);
    };
    const auto origin = body().position;
    driver.step(serial, 3);
    expect(body().state == LandWalkState::deploying && body().deployment_frame == whole(4),
        "LDA-01: idle without a target or manual slot starts the authored clip");
    resume(5);
    expect(body().state == LandWalkState::deployed && body().position == origin,
        "LDA-01: the final stance holds at rest");
    issue(id, DamagePayload{whole(10)});
    expect(game.durability_state(id)->shields == whole(90) && game.durability_state(id)->hull == health.max_hull,
        "LDA-04: deployed shield absorbs damage");
    const MovePayload move{{whole(150), whole(50), {}}};
    issue(root, move);
    for (int i = 0; i < 10 && body().state == LandWalkState::deployed; ++i) driver.step(serial);
    expect(body().state == LandWalkState::undeploying && body().position == origin,
        "LDA-02: travel waits for the pack animation");
    resume(2);
    issue(root, StopPayload{});
    expect(body().state == LandWalkState::deploying && body().deployment_frame == whole(8),
        "LDA-03: stop during pack mirrors the partial pose");
    resume(3);
    expect(body().state == LandWalkState::deployed, "LDA-03: interruption returns to the standing pose");
    issue(root, move);
    driver.step(serial, 15);
    expect(body().state < LandWalkState::deploying && body().position != origin, "LDA-02: packed unit moves");
    issue(id, DamagePayload{whole(10)});
    expect(game.durability_state(id)->shields == whole(90)
        && game.durability_state(id)->hull.raw() == health.max_hull.raw() - whole(10).raw(),
        "LDA-04: rolling preserves charge and passes damage to hull");
    driver.step(serial, 120);
    expect(body().state == LandWalkState::deployed, "LDA-01: arrival deploys again without a target");
    const auto arrived = body().position;
    issue(root, MovePayload{{whole(150), whole(80), {}}});
    for (int tick = 0; tick < 60 && body().position == arrived; ++tick) driver.step(serial);
    expect(body().state == LandWalkState::deployed && body().position != arrived
        && body().speed <= policy.walk_speed, "LDA-02: short routes use the deployed gait");
    issue(id, DamagePayload{whole(10)});
    expect(game.durability_state(id)->shields == whole(80), "LDA-04: walking deployed retains the shield");
    resume(5);
}

// WLAB-90: Auto_Deploys decides whether an order packs a deployed holder up. Neither the gun layout nor a second
// ability counts. `scene` has one independent launcher (member_a), its spotter and a hostile squad 130 away.
void deployed_orders(const Scene& scene) {
    const sim::InlineExecutor serial;
    test_support::ReverseOrderExecutor reverse(4);
    const AbilityPayload deploy{AbilityKind::deploy, AbilityAction::activate};
    const AbilityPayload pack{AbilityKind::deploy, AbilityAction::deactivate};
    const MovePayload away{{whole(150), whole(450), {}}};
    struct Run {
        Driver driver;
        EntityId body{}, root{};
        explicit Run(Scene source) : driver(std::move(source)) {
            body = find_ids(driver.session).a;
            root = driver.session.land_movement()->squads()[member().squad].object;
        }
        LandMovingMember member() const {
            const auto all = driver.session.land_movement()->members();
            const auto found = std::ranges::find(all, body, &LandMovingMember::object);
            if (found == all.end()) throw std::runtime_error("missing holder");
            return *found;
        }
        void order(CommandPayload payload) {
            must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {root}, std::move(payload)}));
        }
        UnitState unit() const { return driver.session.unit_state(body).value(); }
    };
    // The restored session has to reach the same state as the one that never stopped.
    const auto resume = [&](Run& run, const int ticks, const char* message) {
        const auto bytes = checkpoint_bytes(run.driver.session);
        auto peer = take(checkpoint::load_tactical_checkpoint(bytes,
            checkpoint::tactical_identities(run.driver.scene.setup.content_identity), factory(run.driver.scene.content), serial));
        expect(!peer.work.resimulated_ticks && checkpoint_bytes(peer.session) == bytes, message);
        run.driver.step(serial, ticks);
        for (int i = 0; i < ticks; ++i) take(peer.session.step(reverse));
        expect(checkpoint_bytes(peer.session) == checkpoint_bytes(run.driver.session), message);
    };
    enum class Holder { launcher, swaps_weapons, fires_packed, mounted, builder };
    const auto make = [&](const Holder holder, const bool automatic) {
        auto result = scene;
        for (auto& gun : result.content.combat.profiles) if (gun.type_id != member_a) gun.weapons.clear();
        auto& land = result.content.land;
        auto& policy = land.fire_deployments.at(member_a);
        policy.auto_deploys = automatic;
        if (holder == Holder::swaps_weapons)
            result.content.abilities.profiles.front().abilities.push_back(row(AbilityKind::swap_weapons, 0, 0));
        if (holder == Holder::fires_packed) policy.body = {true, false};
        if (holder == Holder::mounted) {
            policy.mounts = {{}, {true, false}};
            for (auto& gun : result.content.combat.profiles) if (gun.type_id == member_a) {
                auto weapon = gun.weapons.front();
                weapon.hardpoint = 1;
                gun.weapons.insert(gun.weapons.begin(), weapon);
            }
        }
        if (holder == Holder::builder) {
            land.builders[member_a] = {policy.clocks->deploy, policy.clocks->undeploy, policy.clocks->rate,
                {whole(1), whole(2), whole(3)}, automatic};
            land.fire_deployments.clear();
        }
        return result;
    };
    for (const auto holder : {Holder::launcher, Holder::swaps_weapons, Holder::fires_packed, Holder::mounted, Holder::builder}) {
        // While it deploys and once it stands deployed.
        for (const int wait : {3, 12}) {
            Run run(make(holder, true));
            run.order(deploy);
            run.driver.step(serial, wait);
            const auto origin = run.unit().position;
            run.order(away);
            run.driver.step(serial);
            expect(run.member().state == LandWalkState::undeploying && run.member().deployment_frame == Fixed{}
                && !slot_of(run.driver.session, run.body, AbilityKind::deploy).active
                && run.unit().order.kind == OrderKind::move && run.unit().order.destination == away.destination,
                "WLAB-90: a move order packs the holder up and keeps the destination");
            resume(run, 4, "WLAB-90: a pending move restores during the pack-up");
            expect(run.member().state == LandWalkState::undeploying && run.unit().position == origin,
                "WLAB-90: nothing moves before the clip is almost finished");
            run.driver.step(serial);
            expect(run.member().state == LandWalkState::stopped && run.unit().position == origin,
                "WLAB-90: the clip releases the holder");
            run.driver.step(serial, 400);
            expect(run.driver.session.unit_state(run.root)->position == away.destination
                && run.member().state == LandWalkState::stopped && !slot_of(run.driver.session, run.body, AbilityKind::deploy).active,
                "WLAB-90: it drives to the point and does not deploy there by itself");
        }
        Run manual(make(holder, false));
        manual.order(deploy);
        manual.driver.step(serial, 12);
        const auto before = manual.unit();
        manual.order(away);
        const auto refused = take(manual.driver.session.step(serial));
        manual.driver.step(serial, 60);
        expect(refused.diagnostics.size() == 1 && manual.member().state == LandWalkState::deployed
            && manual.unit().position == before.position && manual.unit().order == before.order,
            "WLAB-90: Auto_Deploys No leaves the deployed holder out of the move");
        // A pack-up under way takes the order whatever the flag says, on the clock that runs already.
        manual.order(pack);
        manual.driver.step(serial, 3);
        const auto exit = manual.unit().order.issued_tick;
        manual.order(MovePayload{{whole(150), whole(250), {}}});
        manual.driver.step(serial);
        manual.order(away);
        manual.driver.step(serial);
        expect(manual.member().state == LandWalkState::undeploying && manual.member().deployment_frame == whole(4)
            && manual.unit().order.issued_tick == exit && manual.unit().order.destination == away.destination,
            "WLAB-90: the last destination given during a pack-up counts and the clip goes on");
        resume(manual, 400, "WLAB-90: a destination given during a pack-up restores");
        expect(manual.driver.session.unit_state(manual.root)->position == away.destination,
            "WLAB-90: it drives to the last destination");
    }
    // A holder that swaps weapons deploys on an attack order, as the plain launcher does.
    {
        Run run(make(Holder::swaps_weapons, true));
        run.order(AttackPayload{2});
        run.driver.step(serial);
        expect(run.member().state == LandWalkState::deploying, "WLAB-90: an attack order in reach deploys it");
        Run manual(make(Holder::swaps_weapons, false));
        manual.order(AttackPayload{2});
        manual.driver.step(serial, 40);
        expect(manual.member().state == LandWalkState::stopped, "WLAB-90: Auto_Deploys No waits for the button");
    }
    // An attack order beyond the reach: pack up, walk in, deploy and fire.
    {
        auto distant = make(Holder::swaps_weapons, true);
        distant.setup.units[1].position.x = whole(850);
        Run run(std::move(distant));
        run.order(deploy);
        run.driver.step(serial, 12);
        const auto origin = run.unit().position;
        run.order(AttackPayload{2});
        run.driver.step(serial);
        expect(run.member().state == LandWalkState::undeploying && run.unit().order.kind == OrderKind::attack
            && run.unit().order.target == 2, "WLAB-90: an attack order beyond the reach packs the holder up");
        resume(run, 6, "WLAB-90: a pending attack restores during the pack-up");
        bool fired = false;
        for (int tick = 0; tick < 1800 && !fired; ++tick)
            for (const auto& event : take(run.driver.session.step(serial)).snapshot->combat_events())
                fired = fired || (event.shooter == run.body && event.kind == CombatEventKind::weapon_fired);
        expect(fired && run.member().state == LandWalkState::deployed && run.unit().position.x > origin.x,
            "WLAB-90: it walks into reach, deploys again and fires");
    }
    // A body gun that fires packed only, alone or beside mounts that fire deployed only (Dark Trooper III): the same
    // order packs the holder up, and it fires packed.
    for (const bool mounts : {true, false}) for (const bool automatic : {true, false}) for (const bool distant : {true, false}) {
        auto input = make(Holder::fires_packed, automatic);
        if (mounts) {
            input.content.land.fire_deployments.at(member_a).mounts = {{}, {false, true}, {false, true}};
            for (auto& gun : input.content.combat.profiles) if (gun.type_id == member_a) {
                auto weapon = gun.weapons.front();
                weapon.cone_width = whole(360);
                weapon.cone_height = whole(180);
                for (const std::uint32_t mount : {2U, 1U}) {
                    weapon.hardpoint = mount;
                    gun.weapons.insert(gun.weapons.begin(), weapon);
                }
            }
        }
        if (distant) input.setup.units[1].position.x = whole(850);
        Run run(std::move(input));
        run.order(deploy);
        run.driver.step(serial, 12);
        expect(run.member().state == LandWalkState::deployed, "setup: the holder that fires packed stands deployed");
        const auto origin = run.unit().position;
        run.order(AttackPayload{2});
        run.driver.step(serial);
        if (!automatic || !distant) {
            run.driver.step(serial, 60);
            expect(run.member().state == LandWalkState::deployed && run.unit().position == origin,
                "WLAB-90: it stays deployed for a target in reach, and always with Auto_Deploys No");
            continue;
        }
        expect(run.member().state == LandWalkState::undeploying && run.unit().order.kind == OrderKind::attack
            && run.unit().order.target == 2, "WLAB-90: neither its mounts nor a gun that fires packed keeps it deployed");
        resume(run, 6, "WLAB-90: its pending attack restores during the pack-up");
        bool fired = false, deployed = false;
        for (int tick = 0; tick < 1800 && !fired; ++tick) {
            for (const auto& event : take(run.driver.session.step(serial)).snapshot->combat_events())
                fired = fired || (event.shooter == run.body && event.kind == CombatEventKind::weapon_fired);
            deployed = deployed || run.member().state >= LandWalkState::deploying;
        }
        expect(fired && !deployed && run.unit().position.x > origin.x,
            "WLAB-90: it walks into reach and fires packed, without deploying again");
    }
    // A standing child holds its builder in place.
    {
        constexpr TypeId site = 17, result = 18;
        auto input = make(Holder::builder, true);
        input.setup.units[1].position.x = whole(850);
        for (const auto type : {site, result}) {
            auto health = input.content.durability.profiles.front();
            health.type_id = type;
            input.content.durability.profiles.push_back(health);
        }
        auto& seller = input.content.land.builder_sellers[member_a];
        seller.blocking_radius = whole(10);
        seller.offers.push_back({1, {site, result, whole(185), 10, 10, false}, {}, PadSaleProfile{result}});
        Run run(std::move(input));
        run.order(deploy);
        run.driver.step(serial, 12);
        must(run.driver.session.submit({{run.driver.session.completed_tick(), 1, run.driver.sequence++}, {run.body}, PadBuildPayload{site}}));
        run.driver.step(serial);
        expect(run.driver.session.pads().contains(run.body), "setup: the builder has a site");
        const auto origin = run.unit().position;
        run.order(away);
        run.driver.step(serial, 60);
        expect(run.member().state == LandWalkState::deployed && run.unit().position == origin
            && run.driver.session.pads().contains(run.body), "WLAB-90: a builder with a site stays deployed");
    }
}

// A-07: an enemy abeam, just beyond its reach to the packed launcher, finds it once it deploys wide and loses it again when it packs.
void deployed_target_width(Scene source) {
    const sim::InlineExecutor serial;
    for (auto& row : source.content.combat.footprints) if (row.type_id == member_a) row.deployed_beam_extent = whole(20);
    source.setup.units[0].position = {whole(400), whole(400), {}};
    const auto places = [](const TacticalSession& session) {
        const auto ids = find_ids(session);
        return std::pair{session.unit_state(ids.a)->position, session.unit_state(ids.b)->position};
    };
    // 310 away on the side the spotter is not on: the guns reach 300 plus the target's half width (2 packed, 20 deployed).
    const auto [launcher, spotter] = places(take(TacticalSession::create(source.setup, source.content)));
    const auto aside = spotter.y > launcher.y ? whole(-310) : whole(310);
    source.setup.units[1].position = {launcher.x, Fixed::from_raw(launcher.y.raw() + aside.raw()), {}};
    Driver driver(source);
    auto& session = driver.session;
    const auto ids = find_ids(session);
    EntityId enemy{}, root{};
    for (const auto& instance : session.snapshot()->instances()) if (instance.type_id == enemy_member) enemy = instance.entity_id;
    const auto body = [&] { return *std::ranges::find(session.land_movement()->members(), ids.a, &LandMovingMember::object); };
    root = session.land_movement()->squads()[body().squad].object;
    const auto order = [&](const AbilityAction action) {
        must(session.submit({{session.completed_tick(), 1, driver.sequence++}, {root}, AbilityPayload{AbilityKind::deploy, action}}));
    };
    const auto held = [&] { return session.combat_state(enemy)->attack_target; };
    driver.step(serial, 90);
    expect(body().state == LandWalkState::stopped && held() == invalid_entity_id, "A-07: a packed launcher is out of reach");
    order(AbilityAction::activate);
    driver.step(serial, 90);
    expect(body().state == LandWalkState::deployed && held() == ids.a, "A-07: its deployed width brings it into reach");
    order(AbilityAction::deactivate);
    driver.step(serial, 90);
    expect(body().state == LandWalkState::stopped && held() == invalid_entity_id, "A-07: packed up, it is out of reach again");
}

// LC-31, #10881 (the SPMA-T's layout): small guns that fire packed keep an artillery piece an artillery piece. They fire at what
// it finds while it is packed. An attack order still deploys it, and from then on its body gun alone fires.
void escorted_artillery(Scene source) {
    const sim::InlineExecutor serial;
    Driver driver(std::move(source));
    auto& session = driver.session;
    driver.step(serial);
    const auto id = find_ids(session).a;
    const auto body = [&]() -> const LandMovingMember& {
        return *std::ranges::find(session.land_movement()->members(), id, &LandMovingMember::object);
    };
    const auto root = session.land_movement()->squads()[body().squad].object;
    const auto fires = [&](const int count, const std::uint32_t allowed) {
        bool fired = false;
        for (int i = 0; i < count; ++i) {
            const auto output = take(session.step(serial));
            for (const auto& event : output.snapshot->combat_events()) {
                if (event.shooter != id || event.kind != CombatEventKind::weapon_fired) continue;
                expect(event.weapon == allowed, "LC-31: only the guns of the piece's present form fire");
                fired = true;
            }
        }
        return fired;
    };
    expect(fires(90, 1U) && body().state == LandWalkState::stopped && !slot_of(session, id, AbilityKind::deploy).active,
        "LC-31: a packed piece fires its small guns without an order and stays packed");
    must(session.submit({{session.completed_tick(), 1, driver.sequence++}, {root}, AttackPayload{2}}));
    driver.step(serial);
    expect(body().state == LandWalkState::deploying && slot_of(session, id, AbilityKind::deploy).active,
        "WLAB-17: small guns do not keep an attack order from deploying the piece");
    expect(fires(90, object_weapon) && body().state == LandWalkState::deployed,
        "LC-31: the deployed piece fires its body gun and its small guns fall silent");
}

// LC-31: body only, mobile escort mounts, then a mobile body with deployed mounts.
// The second independent wrapper has no DEPLOY slot (the spotter shape).
void deployment_fire(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const AbilityPayload deploy{AbilityKind::deploy, AbilityAction::activate};
    const AbilityPayload pack{AbilityKind::deploy, AbilityAction::deactivate};
    const auto scene = [&](bool mount, bool mobile_body) {
        auto result = make_jump_scene(terrain);
        result.setup.units[1].position = {whole(230), whole(150), {}};
        for (auto& member : result.content.land.companies.front().company.members) member.create_team = false;
        std::erase_if(result.content.abilities.profiles[2].abilities,
            [](const auto& ability) { return ability.kind == AbilityKind::deploy; });
        auto& policy = result.content.land.fire_deployments[member_a];
        policy.body = {mobile_body, !mobile_body};
        policy.clocks = LandFireDeployment::Clocks{{10, whole(15), 6, 8}, {11, whole(24), 5, 6}, whole(2)};
        if (mount) {
            // An inert slot before the gun discriminates hardpoint ID from weapon ordinal.
            policy.mounts = {{}, {!mobile_body, mobile_body}};
            for (auto& gun : result.content.combat.profiles) if (gun.type_id == member_a) {
                auto weapon = gun.weapons.front();
                weapon.hardpoint = 1;
                weapon.cone_width = whole(360);
                weapon.cone_height = whole(180);
                gun.weapons.insert(gun.weapons.begin(), weapon);
            }
        }
        return result;
    };
    automatic_deployment(scene(false, false));
    deployment_orders(scene(false, false));
    escorted_artillery(scene(true, false));
    deployed_target_width(scene(false, false));
    deployment_chase(scene(false, false));
    deployment_hunt(scene(false, false));
    deployed_orders(scene(false, false));
    live_deployment_pose(scene(false, false));
    // The local HUD reads a particular published tick, even when the sim has
    // already completed the next one. Use the same independent launcher/spotter pair.
    {
        const auto example = scene(false, false);
        platform::LiveSession::Options options;
        options.pacing = platform::LiveSession::Pacing::driven;
        options.workers = 2;
        options.land_landing_player = 1;
        auto spectator = take(platform::LiveSession::start(example.setup, example.content, options));
        spectator->stop();
        options.local_land_player = 1;
        auto live = take(platform::LiveSession::start(example.setup, example.content, options));
        EntityId launcher{}, spotter{};
        const auto initial = live->frame().latest;
        for (const auto& instance : initial->instances()) {
            if (instance.type_id == member_a) launcher = instance.entity_id;
            if (instance.type_id == member_b) spotter = instance.entity_id;
        }
        EntityId root{}, other{};
        for (const auto& [member, squad] : live->land_roster()) {
            if (member == launcher) root = squad;
            if (member == spotter) other = squad;
        }
        const auto allowed = [&](std::uint64_t tick) { return live->land_deploy_allowed(tick, root, launcher); };
        expect(root && other && root != other && allowed(0) && !allowed(1)
            && !live->land_deploy_allowed(0, other, launcher) && !live->land_deploy_allowed(0, other, spotter)
            && !spectator->land_deploy_allowed(0, root, launcher),
            "WLAB-17: require local authority, a matching motion sample and the independent physical holder");
        must(live->submit({1, {root}, deploy, 0}));
        live->advance_to(1);
        expect(live->wait_for(1, std::chrono::seconds(30)) && allowed(1), "WLAB-17: entry is cancellable");
        must(live->submit({1, {root}, pack, 1}));
        live->advance_to(7);
        expect(live->wait_for(7, std::chrono::seconds(30)) && allowed(1) && !allowed(2) && !allowed(6) && allowed(7),
            "WLAB-17: exit frame zero through four block re-entry, the fifth frame releases it");
        live->stop();
        expect(!live->failure() && live->rejected_orders().empty(), "WLAB-17: local deployment and cancellation admitted");
    }
    // LC-31: an enemy structure clips the launcher's front sample until the lethal shot.
    // Save on that very tick, before another movement publication can hide a stale transform.
    {
        auto manual = scene(false, false);
        auto& chassis = manual.content.land.companies.front().company;
        chassis.members.front().locomotor = "WALK_LOCOMOTOR";
        chassis.locomotion.resize(chassis.members.size());
        chassis.locomotion.front().overall_length = whole(160);
        LandTerrainInput ramp;
        ramp.width = 48; ramp.height = 40; ramp.spacing = whole(20);
        ramp.movement_masks = {{"walker", walker}};
        ramp.surfaces.resize(48 * 40); ramp.passability.assign(48 * 40, clear);
        for (int j = 0; j < 48 * 40; ++j) ramp.heights.push_back(whole(j % 48));
        manual.content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(ramp))));
        auto& target = manual.setup.units[1];
        target.type_id = enemy_member;
        target.position = {whole(210), whole(150), whole(18)};
        manual.content.land.static_objects = {enemy_member};
        LandOccupation blocker;
        blocker.object = target.entity_id;
        blocker.primary_passability = wall;
        for (std::uint32_t y = 5; y <= 9; ++y) blocker.primary_cells.push_back(y * 48 + 10);
        manual.content.land.occupations.push_back(blocker);
        for (auto& health : manual.content.durability.profiles)
            if (health.type_id == enemy_member) health.max_hull = whole(1);
        // Aim above the ramp at the centre of a tall structure. Only the launcher can fire.
        for (auto& gun : manual.content.combat.profiles) {
            if (gun.type_id == member_a) {
                gun.weapons.front().shot->damage_type = 0;
                gun.weapons.front().cone_width = whole(360);
                gun.weapons.front().cone_height = whole(180);
            } else {
                gun.weapons.clear();
                if (gun.type_id == member_b) gun.living_projectile_collision = false;
                else gun.collision = CollisionBox{{whole(-10), whole(-10), whole(-10)}, {whole(10), whole(10), whole(10)}};
            }
        }
        Driver driver(std::move(manual));
        auto& session = driver.session;
        driver.step(serial);
        const auto id = find_ids(session).a;
        const auto members = session.land_movement()->members();
        const auto launcher = std::ranges::find(members, id, &LandMovingMember::object);
        if (launcher == members.end()) throw std::runtime_error("missing slope launcher");
        const auto root = session.land_movement()->squads()[launcher->squad].object;
        driver.order({root}, deploy);
        driver.step(serial);
        const auto clipped = session.unit_state(id)->position.z;
        must(session.submit({{session.completed_tick(), 1, driver.sequence++}, {root}, AttackPayload{blocker.object}}));
        bool fired = false;
        for (int i = 0; i < 90 && session.unit_state(blocker.object); ++i) {
            const auto tick = take(session.step(serial));
            for (const auto& event : tick.snapshot->combat_events())
                if (event.kind == CombatEventKind::weapon_fired && event.shooter == id) fired = true;
        }
        expect(fired, "LC-31: deployed launcher fires at the slope blocker");
        expect(!session.unit_state(blocker.object), "LC-31: the lethal shot removes the static blocker");
        expect(session.unit_state(id)->position.z > clipped,
            "LC-31: destruction opens the sample arm and lifts the deployed body on the same tick");
        const auto saved = checkpoint_bytes(session);
        const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
        auto peer = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(driver.scene.content), serial));
        expect(peer.work.resimulated_ticks == 0 && checkpoint_bytes(peer.session) == saved,
            "LC-31: destruction-tick deployment restores against the final occupancy");
    }
    for (const auto& [mount, mobile_body] : {std::pair{false, false}, std::pair{true, false}, std::pair{true, true}}) {
        auto manual = scene(mount, mobile_body);
        // WLAB-90: with Auto_Deploys No only the button switches the holder. deployed_orders covers the default.
        manual.content.land.fire_deployments.at(member_a).auto_deploys = false;
        Driver driver(std::move(manual));
        auto& session = driver.session;
        driver.step(serial);
        const auto ids = find_ids(session);
        const auto body = [&](EntityId id) -> LandMovingMember {
            const auto all = session.land_movement()->members();
            const auto found = std::ranges::find(all, id, &LandMovingMember::object);
            if (found == all.end()) throw std::runtime_error("missing independent member");
            return *found;
        };
        const auto root = session.land_movement()->squads()[body(ids.a).squad].object;
        const auto spotter = session.land_movement()->squads()[body(ids.b).squad].object;
        expect(root != spotter, "LC-31: the spotter keeps a separate command root");
        const auto attack = [&] {
            must(session.submit({{session.completed_tick(), 1, driver.sequence++}, {root}, AttackPayload{2}}));
        };
        const auto move = [&] {
            must(session.submit({{session.completed_tick(), 1, driver.sequence++}, {root, spotter},
                MovePayload{{whole(400), whole(150), {}}}}));
        };
        const auto shots = [&](int count, std::optional<std::uint32_t> allowed) {
            bool fired = false;
            for (int i = 0; i < count; ++i) {
                const auto output = take(session.step(serial));
                for (const auto& event : output.snapshot->combat_events()) {
                    if (event.shooter != ids.a || (event.kind != CombatEventKind::weapon_fired
                        && event.kind != CombatEventKind::target_acquired)) continue;
                    expect(allowed && event.weapon == *allowed, "LC-31: no shot or opportunity acquisition by a closed weapon");
                    fired = fired || event.kind == CombatEventKind::weapon_fired;
                }
                if (!allowed) {
                    const auto state = session.combat_state(ids.a);
                    expect(state && !state->direct && !state->attack_target,
                        "LC-31: a closed battery acquires neither an ordered nor an idle target");
                }
            }
            if (allowed) expect(fired, "LC-31: the eligible weapon actually fires");
        };
        const auto mobile = mobile_body ? object_weapon : 1U;
        attack();
        if (mount) shots(90, mobile);
        else shots(90, std::nullopt);
        driver.order({root}, deploy);
        shots(1, std::nullopt);
        attack();
        move();
        shots(4, std::nullopt);
        const auto at = session.unit_state(ids.a).value();
        expect(at.order.kind == OrderKind::attack && body(ids.a).deployment_frame == whole(4)
            && session.unit_state(ids.b)->order.kind == OrderKind::move && !session.land_builder_attachment(ids.a),
            "LC-31: retargeting leaves entry intact and a mixed move moves only the spotter");
        const auto saved = checkpoint_bytes(session);
        const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
        auto peer = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(driver.scene.content), serial));
        expect(peer.work.resimulated_ticks == 0 && checkpoint_bytes(peer.session) == saved,
            "LC-31: restore the deployment start and the later attack order independently");
        // A holder with Auto_Deploys No cannot deploy on an attack chase.
        // Backdate both copies of the order, leaving the switch and clip in sync.
        {
            auto invalid = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(driver.scene.content), serial));
            auto& state = checkpoint_detail::Access::state_for_testing(invalid.session);
            const auto start = slot_of(invalid.session, ids.a, AbilityKind::deploy).started_tick;
            for (const auto id : {root, ids.a})
                state.registry.get<session_detail::CurrentOrder>(state.handles.at(id)).value.issued_tick = start - 1;
            const auto result = checkpoint::load_tactical_checkpoint(checkpoint_bytes(invalid.session), identities,
                factory(driver.scene.content), serial);
            expect(!result && result.error().message.find("land deployment has no stationary transition") != std::string::npos,
                "LC-31: a manually deployed battery rejects an attack predating its switch");
        }
        auto forged = body(ids.a);
        sim::tactical::checkpoint_detail::Writer before, after;
        before(forged);
        forged.state = LandWalkState::deployed;
        forged.gates.deployment_almost_finished = true;
        after(forged);
        auto bytes = take(session.save_land_checkpoint_state());
        const auto found = std::search(bytes.begin(), bytes.end(), before.bytes.begin(), before.bytes.end());
        if (found == bytes.end() || before.bytes.size() != after.bytes.size()) throw std::runtime_error("deployment encoding");
        std::copy(after.bytes.begin(), after.bytes.end(), found);
        expect(!peer.session.load_land_checkpoint_state(bytes), "LC-31: a forged early deployed state fails restore");
        test_support::ReverseOrderExecutor reverse(4);
        shots(1, std::nullopt);
        shots(90, mobile_body ? 1U : object_weapon);
        for (int i = 0; i < 91; ++i) take(peer.session.step(reverse));
        expect(session.canonical_state_bytes() == peer.session.canonical_state_bytes()
            && body(ids.a).state == LandWalkState::deployed && body(ids.a).deployment_frame == whole(8)
            && session.unit_state(ids.a)->position == at.position,
            "LC-31: reverse partitions agree through completion and the held frame");
        driver.order({root}, pack);
        shots(5, std::nullopt);
        expect(body(ids.a).state == LandWalkState::undeploying && body(ids.a).deployment_frame == whole(4)
            && session.unit_state(ids.a)->order.kind == OrderKind::stop, "LC-31: pack-up keeps mobility and guns locked");
        const auto exiting = checkpoint_bytes(session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(exiting, identities, factory(driver.scene.content), serial));
        driver.step(serial);
        take(resumed.session.step(reverse));
        expect(body(ids.a).state == LandWalkState::stopped && body(ids.a).deployment_frame == Fixed{}
            && checkpoint_bytes(resumed.session) == checkpoint_bytes(session), "LC-31: restored exit retires at completion");
        attack();
        if (mount) shots(90, mobile);
        else shots(90, std::nullopt);
        must(session.submit({{session.completed_tick(), 1, driver.sequence++}, {root},
            MovePayload{{whole(150), whole(450), {}}}}));
        bool travelling_shot = false;
        for (int i = 0; i < 80; ++i) {
            const auto output = take(session.step(serial));
            for (const auto& event : output.snapshot->combat_events()) {
                if (event.shooter != ids.a || event.kind != CombatEventKind::weapon_fired) continue;
                expect(mount && event.weapon == mobile, "LC-31: automatic fire after release uses only the mobile gun");
                travelling_shot = travelling_shot || body(ids.a).speed > Fixed{};
            }
        }
        expect(session.unit_state(ids.a)->order.kind == OrderKind::move && session.unit_state(ids.a)->position != at.position
            && travelling_shot == mount, "LC-31: normal travel resumes with the mobile weapon after explicit pack-up");
    }
    auto missing = scene(false, false);
    missing.content.land.fire_deployments.at(member_a).clocks.reset();
    Driver closed(std::move(missing));
    closed.order({1}, deploy);
    closed.step(serial);
    expect(closed.diagnostics && !slot_of(closed.session, find_ids(closed.session).a, AbilityKind::deploy).active,
        "LC-31: missing clips cannot create an active slot or a ready gun");
}

// Synthetic selected-only UC and replacement. No fixed menu, capture or sale profile.
void paid_builders(Scene input, EntityId a, EntityId b, const std::vector<EntityId>& commands) {
    constexpr TypeId site = 17, result = 18;
    const sim::InlineExecutor serial;
    test_support::ReverseOrderExecutor reverse(4);
    const AbilityPayload deploy{AbilityKind::deploy, AbilityAction::activate};
    const AbilityPayload pack{AbilityKind::deploy, AbilityAction::deactivate};
    for (const auto type : {site, result}) {
        auto body = input.content.durability.profiles.front();
        body.type_id = type;
        body.max_hull = whole(type == site ? 300 : 600);
        input.content.durability.profiles.push_back(body);
    }
    auto& seller = input.content.land.builder_sellers[member_a];
    seller.blocking_radius = whole(10);
    seller.offers.push_back({1, {site, result, whole(185), 10, 10, false}, {}, PadSaleProfile{result}});
    const auto send = [](Driver& run, EntityId id, CommandPayload payload, PlayerId owner = 1) {
        must(run.session.submit({{run.session.completed_tick(), owner, run.sequence++}, {id}, std::move(payload)}));
    };
    const auto ready = [&](Driver& run) {
        run.order(commands, deploy);
        run.step(serial, 9);
    };
    const auto restore = [&](const Driver& run) {
        const auto bytes = checkpoint_bytes(run.session);
        auto loaded = take(checkpoint::load_tactical_checkpoint(bytes,
            checkpoint::tactical_identities(run.scene.setup.content_identity), factory(run.scene.content), serial));
        expect(!loaded.work.resimulated_ticks && checkpoint_bytes(loaded.session) == bytes,
            "WBP-13: paid links restore directly without a second debit");
        return std::move(loaded.session);
    };
    const auto refused = [&](Scene changed, const char* message) {
        Driver run(std::move(changed));
        ready(run);
        const auto balance = run.session.ledgers().front().credits;
        send(run, a, PadBuildPayload{site});
        run.step(serial);
        expect(run.session.pads().empty() && run.session.construction().empty()
            && run.session.ledgers().front().credits == balance, message);
    };
    auto changed = input;
    changed.content.economy.players.front().credits = whole(184);
    refused(std::move(changed), "WBP-09: insufficient funds");
    changed = input;
    changed.content.land.builder_sellers.at(member_a).offers.front().faction = 2;
    refused(std::move(changed), "WBP-06: no offer for this faction");
    changed = input;
    changed.content.land.builder_sellers.at(member_a).offers.front().requirements.prerequisites = {42};
    refused(std::move(changed), "WBP-09: missing prerequisite");
    changed = input;
    changed.content.economy.players.front().ai = true;
    refused(std::move(changed), "WBP-10: no AI reservation shortcut");
    changed = input;
    changed.content.land.builders.at(member_a).attachment.x = whole(9000);
    refused(std::move(changed), "WBP-13: socket outside terrain");
    changed = input;
    changed.content.land.builder_sellers.at(member_a).blocking_radius = whole(1500);
    refused(std::move(changed), "WBP-07: hostile physical body inside the blocking radius");
    changed = input;
    changed.content.fog = FogRules{{}, whole(1000), whole(10), 100, 100};
    refused(std::move(changed), "WBP-09: a fogged seller with no revealing sensor");

    Driver run(input);
    auto& session = run.session;
    send(run, a, PadBuildPayload{site});
    run.order(commands, deploy);
    run.step(serial, 2);
    run.order({commands.back()}, pack);
    run.step(serial, 7);
    send(run, b, PadBuildPayload{site});
    send(run, commands.front(), PadBuildPayload{site});
    send(run, a, PadBuildPayload{result});
    send(run, a, BuyPayload{site});
    run.step(serial);
    expect(session.land_builder_seller(a) && !session.land_builder_seller(b)
        && take(session.pad_build_allowed(1, a)) && !take(session.pad_build_allowed(1, b))
        && session.pads().empty() && session.ledgers().front().credits == whole(1000),
        "WBP-09: stowed, cancelled, wrapper, wrong type and ordinary queue requests all fail");
    const auto start = session.completed_tick();
    send(run, a, PadBuildPayload{site});
    send(run, a, PadBuildPayload{site});
    run.step(serial);
    const auto uc = session.pads().at(a).under_construction;
    const auto timer = session.construction().at(uc);
    expect(uc && timer.parent == a && timer.builder == 1 && timer.start_frame == start && timer.finish_frame == start + 300
        && session.construction().size() == 1 && !session.pads().contains(b) && session.unit_state(uc)->owner == 1
        && session.unit_state(uc)->position == *session.land_builder_attachment(a)
        && session.ledgers().front().credits == whole(815) && session.ledgers().front().lifetime.at(site) == 1
        && !take(session.pad_build_allowed(1, a)), "WBP-10/13: ordered duplicate requests pay and create exactly once");
    run.order({commands.front()}, pack);
    run.order({commands.back()}, deploy);
    send(run, a, PadBuildPayload{site});
    send(run, uc, PadSellPayload{});
    run.step(serial, 12);
    expect(session.land_builder_seller(a) && session.land_builder_seller(b) && take(session.pad_build_allowed(1, b))
        && session.construction().at(uc) == timer, "WBP-13: UC vetoes pack and sale while the sibling deploys");

    // Corrupt the reciprocal timer in child-state, leaving the candidate land pose unchanged.
    auto corrupted = take(session.save_checkpoint_state());
    auto wrong = timer;
    wrong.parent = b;
    sim::tactical::checkpoint_detail::Writer original, replacement;
    original(timer); replacement(wrong);
    const auto offset = std::search(corrupted.begin(), corrupted.end(), original.bytes.begin(), original.bytes.end());
    if (offset == corrupted.end()) throw std::runtime_error("missing mobile timer");
    std::copy(replacement.bytes.begin(), replacement.bytes.end(), offset);
    auto invalid = take(TacticalSession::from_replay(session.record(), run.scene.content));
    expect(!invalid.load_checkpoint_state(corrupted)
        || !invalid.load_land_checkpoint_state(take(session.save_land_checkpoint_state())),
        "WBP-13: a sibling cannot adopt the timer on restore");

    auto peer = restore(run);
    while (session.completed_tick() < timer.finish_frame) {
        run.step(serial);
        take(peer.step(reverse));
    }
    expect(session.canonical_state_bytes() == peer.canonical_state_bytes()
        && session.pads().at(a).under_construction == uc, "WBP-16: restored UC grows to the same last frame");
    run.order({commands.front()}, pack);
    run.step(serial);
    const auto final_id = session.pads().at(a).constructed;
    expect(final_id && !session.unit_state(uc) && session.construction().empty() && session.land_builder_seller(a)
        && session.unit_state(final_id)->type_id == result && session.unit_state(final_id)->owner == 1
        && session.pad_sale_allowed(1, final_id) && !session.pad_sale_allowed(2, final_id)
        && session.ledgers().front().credits == whole(815), "WBP-18: replacement has no pack-up gap or second payment");
    auto finished = restore(run);
    expect(finished.pads().at(a).constructed == final_id, "WBP-19: restore the completed link");
    run.order({commands.front()}, pack);
    send(run, a, PadBuildPayload{site});
    send(run, final_id, DamagePayload{whole(20)});
    run.step(serial);
    expect(session.land_builder_seller(a) && session.pads().at(a).constructed == final_id
        && session.durability_state(final_id)->hull < whole(600), "WBP-19: a damaged result still vetoes pack-up");
    send(run, final_id, PadSellPayload{});
    send(run, final_id, PadSellPayload{});
    run.step(serial);
    expect(!session.unit_state(final_id) && session.pads().empty() && session.unit_state(a)->owner == 1
        && session.ledgers().front().credits == whole(908), "WBP-31/32: damaged result sells once for rounded half");
    send(run, a, PadBuildPayload{site});
    run.order({commands.front()}, pack);
    run.step(serial);
    expect(!session.land_builder_seller(a) && session.land_builder_seller(b) && session.pads().empty()
        && session.ledgers().front().credits == whole(908), "WBP-10: unpaid request loses readiness before delivery");
    const auto replay = take(parse_replay(take(write_replay(session.record()))));
    auto playback = take(TacticalSession::from_replay(replay, input.content));
    for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(playback.step(reverse));
    expect(playback.canonical_state_bytes() == session.canonical_state_bytes(),
        "WBP-10: paid construction, refusals and sale replay with reversed partitions");

    seller.offers.front().product.seconds = 1;
    auto allied = input;
    allied.setup.players.push_back({3, 1, 3, player_flag_commandable});
    allied.content.economy.players.push_back({3, whole(400), 0});
    auto& allied_offer = allied.content.land.builder_sellers.at(member_a).offers.front();
    allied_offer.faction = 3;
    allied_offer.requirements.current_player = 1;
    Driver paying(std::move(allied));
    ready(paying);
    send(paying, a, PadBuildPayload{site}, 3);
    send(paying, b, PadBuildPayload{site}, 3);
    paying.step(serial, 31);
    const auto tower = paying.session.pads().at(a).constructed;
    expect(tower && !paying.session.pads().contains(b) && paying.session.unit_state(tower)->owner == 3
        && paying.session.unit_state(a)->owner == 1 && paying.session.ledgers().front().credits == whole(1000)
        && paying.session.ledgers().back().credits == whole(215) && !paying.session.pad_sale_allowed(1, tower)
        && paying.session.pad_sale_allowed(3, tower), "WBP-10: allied buyer owns the result and consumes one current slot");

    for (const bool complete : {false, true}) for (const bool carrier : {false, true}) {
        Driver loss(input);
        ready(loss);
        send(loss, a, PadBuildPayload{site});
        loss.step(serial, complete ? 31 : 12);
        const auto& before = loss.session.pads().at(a);
        const auto id = complete ? before.constructed : before.under_construction;
        const auto hull = loss.session.durability_state(id)->hull;
        const auto victim = carrier ? a : id;
        send(loss, victim, DamagePayload{loss.session.durability_state(victim)->hull});
        loss.step(serial);
        expect(!loss.session.unit_state(victim) && loss.session.pads().empty() && loss.session.land_builder_seller(b)
            && loss.session.ledgers().front().credits == whole(815), "WBP-27: loss clears links without a refund or adoption");
        if (!carrier) {
            expect(loss.session.unit_state(a)->owner == 1 && take(loss.session.pad_build_allowed(1, a))
                && loss.session.construction().empty(), "WBP-28: child loss retains a ready owned carrier");
            continue;
        }
        auto detached = restore(loss);
        for (int step = 0; step < 32; ++step) take(detached.step(reverse));
        expect(detached.unit_state(id)->owner == 1 && detached.durability_state(id)->hull == hull
            && !detached.pad_sale_allowed(1, id) && detached.ledgers().front().credits == whole(815)
            && (complete ? detached.construction().empty() : !detached.construction().at(id).parent),
            "WBP-49: detached result or frozen UC survives the old deadline without sale or payment");
    }
}

void builder_transitions(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto scene = [&] {
        auto result = make_jump_scene(terrain);
        auto& company = result.content.land.companies.front();
        for (auto& source : company.company.members) source.create_team = false;
        company.members.back().type = member_a;
        result.content.land.builders[member_a] = {
            {10, whole(15), 6, 8}, {11, whole(24), 5, 6}, whole(2), {whole(1), whole(2), whole(3)}, false};
        return result;
    };
    const AbilityPayload deploy{AbilityKind::deploy, AbilityAction::activate};
    const AbilityPayload pack{AbilityKind::deploy, AbilityAction::deactivate};
    Driver driver(scene());
    const auto& session = driver.session;
    std::vector<EntityId> bodies, commands;
    for (const auto& member : session.land_movement()->members()) {
        if (session.unit_state(member.object).value().type_id != member_a) continue;
        bodies.push_back(member.object);
        commands.push_back(session.land_movement()->squads()[member.squad].object);
    }
    expect(bodies.size() == 2 && commands.front() != commands.back(), "WLAB-17: independent builder wrappers");
    if (bodies.size() != 2) return;
    const auto a = bodies.front(), b = bodies.back();
    paid_builders(scene(), a, b, commands);
    const auto body = [&](EntityId id) -> LandMovingMember {
        const auto all = session.land_movement()->members();
        const auto found = std::ranges::find(all, id, &LandMovingMember::object);
        if (found == all.end()) throw std::runtime_error("missing builder");
        return *found;
    };
    must(driver.session.submit({{session.completed_tick(), 1, driver.sequence++}, {commands.front()},
        MovePayload{{whole(400), whole(150), {}}}}));
    driver.step(serial, 4);
    expect(session.unit_state(a)->order.kind == OrderKind::move, "WLAB-17: independent builder accepted a walk");
    driver.order(commands, deploy);
    driver.step(serial);
    const auto initial = session.unit_state(a).value();
    expect(initial.order.kind == OrderKind::stop && body(a).speed == Fixed{} && body(a).stop_velocity == Fixed{}
        && slot_of(session, a, AbilityKind::deploy).active && body(a).state == LandWalkState::deploying
        && body(a).deployment_frame == Fixed{} && !session.land_builder_attachment(a),
        "WLAB-17: the switch starts at zero and cannot sell");
    driver.step(serial, 2);
    driver.order({commands.back()}, pack);
    driver.step(serial);
    expect(body(b).state == LandWalkState::undeploying && body(b).deployment_frame == Fixed{}
        && !session.land_ability_motion(b)->deployed && !session.land_builder_attachment(b),
        "WLAB-17: a cancelled entry starts a separate exit and never opens a site");
    driver.order({commands.back()}, deploy);
    must(driver.session.submit({{session.completed_tick(), 1, driver.sequence++}, {commands.front()},
        MovePayload{{whole(400), whole(150), {}}}}));
    driver.step(serial, 2);
    expect(body(a).state == LandWalkState::deploying && body(a).deployment_frame == whole(5)
        && !body(a).gates.deployment_almost_finished && body(b).deployment_frame == whole(2)
        && !slot_of(session, b, AbilityKind::deploy).active && session.unit_state(a)->order == initial.order,
        "WLAB-17: neither move nor re-entry bypasses either clock");

    const auto saved = checkpoint_bytes(session);
    const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
    auto peer = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(driver.scene.content), serial));
    expect(peer.work.resimulated_ticks == 0 && checkpoint_bytes(peer.session) == saved,
        "WLAB-17: restore both directions directly and byte for byte");
    const auto section = take(session.save_land_checkpoint_state());
    const auto accepts = [&](const LandMovingMember& changed) {
        sim::tactical::checkpoint_detail::Writer before, after;
        before(body(changed.object)); after(changed);
        auto bytes = section;
        const auto start = std::search(bytes.begin(), bytes.end(), before.bytes.begin(), before.bytes.end());
        if (start == bytes.end() || before.bytes.size() != after.bytes.size()) throw std::runtime_error("builder encoding");
        std::copy(after.bytes.begin(), after.bytes.end(), start);
        return static_cast<bool>(peer.session.load_land_checkpoint_state(bytes));
    };
    auto invalid = body(a);
    expect(accepts(invalid), "WLAB-17: valid progress loads");
    invalid.deployment_frame = whole(6);
    expect(!accepts(invalid), "WLAB-17: premature completion refused");
    invalid = body(a); invalid.gates.animation_prevents_movement = false;
    expect(!accepts(invalid), "WLAB-17: unlocked entry refused");
    invalid = body(a); invalid.state = LandWalkState::undeploying;
    expect(!accepts(invalid), "WLAB-17: modal mismatch refused");
    invalid = body(b); invalid.deployment_frame = whole(5);
    expect(!accepts(invalid), "WLAB-17: expired exit refused");
    invalid = body(b); invalid.facing = Fixed::from_ratio(1, 4).value();
    expect(!accepts(invalid), "WLAB-17: movement and published facing must agree");
    test_support::ReverseOrderExecutor reverse(4);
    const auto advance = [&] {
        driver.step(serial);
        take(peer.session.step(reverse));
        expect(session.canonical_state_bytes() == peer.session.canonical_state_bytes(),
            "WLAB-17: reverse partitions after direct restore keep the uninterrupted state");
    };
    advance();
    expect(body(a).state == LandWalkState::deployed && body(a).gates.deployment_almost_finished
        && !session.land_builder_attachment(a), "LR13-19: completion precedes the held socket");
    advance();
    expect(!session.land_builder_attachment(a) && body(b).state == LandWalkState::undeploying,
        "WLAB-17: both gates hold one visit short");
    advance();
    const auto ready = session.land_builder_attachment(a);
    expect(ready && body(a).deployment_frame == whole(8) && !session.land_builder_attachment(commands.front())
        && body(b).state == LandWalkState::stopped && !body(b).gates.animation_prevents_movement
        && body(b).deployment_frame == Fixed{}, "WLAB-17: entry holds while the other member stows");
    driver.order({commands.back()}, deploy);
    driver.step(serial, 9);
    const auto sibling = session.land_builder_attachment(b);
    expect(sibling && sibling != ready && session.land_builder_attachment(a) == ready
        && session.unit_state(a)->position == initial.position && session.unit_state(a)->rotation == initial.rotation,
        "WBP-13: two held sockets follow their own stable member poses");
    std::map<EntityId, PadState> links;
    links[a].under_construction = 91;
    expect(session_detail::builder_has_child(links, a) && !session_detail::builder_has_child(links, b),
        "WBP-13: an unfinished child vetoes only its builder");
    links[a].under_construction = 0; links[a].constructed = 92;
    expect(session_detail::builder_has_child(links, a), "WBP-19: the replacement also vetoes pack-up");
    driver.order({commands.front()}, pack);
    driver.step(serial, 5);
    expect(!session.land_builder_attachment(a) && body(a).state == LandWalkState::undeploying
        && body(a).deployment_frame == whole(4), "WLAB-17: normal pack-up retires the socket and holds movement");
    driver.step(serial);
    expect(body(a).state == LandWalkState::stopped && session.land_builder_attachment(b) == sibling,
        "WLAB-17: pack-up completes at the exit threshold without disturbing the sibling");
    must(driver.session.submit({{session.completed_tick(), 1, driver.sequence++}, {commands.front()},
        MovePayload{{whole(400), whole(150), {}}}}));
    driver.step(serial, 4);
    expect(session.unit_state(a)->order.kind == OrderKind::move && session.unit_state(a)->position != initial.position,
        "WLAB-17: stowing admits a fresh walk");
    const auto replay = take(parse_replay(take(write_replay(session.record()))));
    auto playback = take(TacticalSession::from_replay(replay, driver.scene.content));
    for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(playback.step(reverse));
    expect(playback.canonical_state_bytes() == session.canonical_state_bytes(),
        "WLAB-17: the original selections and refusals replay across both transitions");

    auto short_scene = scene();
    auto& short_clip = short_scene.content.land.builders.at(member_a);
    short_clip.deploy = short_clip.undeploy = {3, whole(15), 0, 1};
    Driver brief(std::move(short_scene));
    brief.order({commands.front()}, deploy);
    brief.step(serial);
    expect(!brief.session.land_builder_attachment(a), "WLAB-17: zero lead threshold still waits for held playback");
    brief.step(serial);
    expect(brief.session.land_builder_attachment(a).has_value(), "WLAB-17: one elapsed tick reaches the socket");
    brief.order({commands.front()}, pack);
    brief.step(serial);
    expect(!brief.session.land_builder_attachment(a) && !brief.session.land_movement()->builder_locked(body(a).squad),
        "WLAB-17: zero exit threshold finishes on the switch visit");
    auto team_scene = make_jump_scene(terrain);
    team_scene.content.land.builders = driver.scene.content.land.builders;
    Driver team(std::move(team_scene));
    const auto ids = find_ids(team.session);
    team.order({ids.container}, deploy);
    team.step(serial, 9);
    expect(team.session.land_ability_motion(ids.a)->deployed && !team.session.land_builder_attachment(ids.a)
        && !team.session.land_movement()->builder_locked(0),
        "WLAB-17: the same type in a team keeps its ordinary modal switch");
}

void jump_and_deploy(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto where = [&](const std::int64_t x, const std::int64_t y) { return std::optional<sim::math::Vec3>{{whole(x), whole(y), {}}}; };
    Driver driver(make_jump_scene(terrain));
    driver.step(serial, 2);
    const auto ids = find_ids(driver.session);
    const auto jump = [&](const std::optional<sim::math::Vec3> point, const EntityId target = invalid_entity_id) {
        driver.order({ids.container}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, target, 0xffffffffU, point});
        driver.step(serial);
    };
    const auto motion = [&](const EntityId unit) { return driver.session.land_ability_motion(unit).value(); };
    expect(motion(ids.a).locomotor == 0 && !motion(ids.a).jump_pending && !motion(ids.a).deployed
        && !driver.session.land_ability_motion(9999).has_value(), "WLAB-16: a unit that used no ability reads the default motion");

    // WLAB-16: a point beyond a finite Effective_Radius is refused for that member; the member whose radius is -1 takes it.
    const auto far_point = where(700, 700);
    jump(far_point);
    expect(driver.diagnostics == 1 && last_mentions(driver, "effect refused"), "WLAB-16: a point beyond the Effective_Radius is refused");
    expect(!motion(ids.a).jump_pending && motion(ids.a).locomotor == 0
        && slot_of(driver.session, ids.a, AbilityKind::jet_pack).ready_tick <= driver.session.completed_tick(),
        "WLAB-16: the refused member keeps its locomotor and starts no recharge");
    expect(motion(ids.b).jump_pending && motion(ids.b).jump_point == *far_point && motion(ids.b).locomotor == 0,
        "WLAB-16: a radius of -1 is unlimited; a type with one locomotor keeps it and the jump is pending");
    // An object target is refused (a jump names a point).
    const auto refused = driver.diagnostics;
    jump(std::nullopt, ids.b);
    expect(driver.diagnostics == refused + 1 && last_mentions(driver, "not one this kind takes"), "WLAB-16: a jump takes a point, not an object");

    // WLAB-16: a point inside the radius: the secondary locomotor is in use, the jump is pending and the recharge starts at once.
    const auto near_point = where(160, 150);
    driver.step(serial, 50); // out of member B's first recharge
    const auto before_near = driver.diagnostics;
    const auto switch_tick = driver.session.completed_tick();
    jump(near_point);
    expect(driver.diagnostics == before_near, "WLAB-16: a jump within the radius is accepted");
    expect(motion(ids.a).locomotor == 1 && motion(ids.a).jump_pending && motion(ids.a).jump_point == *near_point,
        "WLAB-16: a multi-locomotor type switches to its secondary locomotor and holds the pending jump");
    const auto jetpack = slot_of(driver.session, ids.a, AbilityKind::jet_pack);
    expect(!jetpack.active && jetpack.ready_tick == switch_tick + 45,
        "WLAB-16/09: with no Expiration_Seconds the recharge starts at the switch and the slot stays off");
    jump(near_point);
    expect(last_mentions(driver, "recharging"), "WLAB-06: the next jump waits for the recharge");

    // WLAB-17: DEPLOY stops the squad and holds the deploy phase; the switch-off stows it.
    must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.container}, MovePayload{{whole(400), whole(150), {}}}}));
    driver.step(serial, 3);
    expect(driver.session.unit_state(ids.container).value().order.kind == OrderKind::move, "the squad is walking before it deploys");
    const auto deploy_start = driver.diagnostics;
    driver.order({ids.container}, AbilityPayload{AbilityKind::deploy, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == deploy_start && motion(ids.a).deployed && motion(ids.b).deployed
        && slot_of(driver.session, ids.a, AbilityKind::deploy).active, "WLAB-17: DEPLOY switches on and the members are deployed");
    expect(driver.session.unit_state(ids.container).value().order.kind == OrderKind::stop
        && driver.session.unit_state(ids.a).value().order.kind == OrderKind::stop, "WLAB-17: deploying stops the squad");
    driver.order({ids.container}, AbilityPayload{AbilityKind::deploy, AbilityAction::deactivate});
    driver.step(serial);
    expect(!motion(ids.a).deployed && !motion(ids.b).deployed && !slot_of(driver.session, ids.a, AbilityKind::deploy).active,
        "WLAB-17: switching DEPLOY off stows the unit");

    // Saved state: the records ride the land section and restore byte for byte.
    driver.order({ids.container}, AbilityPayload{AbilityKind::deploy, AbilityAction::activate});
    driver.step(serial);
    const auto saved_bytes = checkpoint_bytes(driver.session);
    {
        const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved_bytes, identities, factory(driver.scene.content), serial));
        const auto restored = resumed.session.land_ability_motion(ids.a).value();
        expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved_bytes
            && restored.locomotor == 1 && restored.jump_pending && restored.deployed && restored.jump_point == *near_point,
            "WLAB-16/17: the ability motion records restore byte for byte");
    }
    const auto section = take(driver.session.save_land_checkpoint_state());
    const std::map<EntityId, session_detail::LandAbilityMotion> records{
        {ids.a, {1, 1, true, *near_point, 0}}, {ids.b, {0, 1, true, *near_point, 0}}}; // B took the near point too (radius -1)
    const auto encode = [](const auto& value) { sim::tactical::checkpoint_detail::Writer out; out(value); return std::move(out.bytes); };
    const auto records_bytes = encode(records);
    const std::uint64_t no_searches = 0;
    // LBS-02/07, LC-66, LC-60: the base shield states, the shield crossings, the bombardment and the bombing run records (none
    // here) follow the motion map, before the search count.
    auto searches_bytes = encode(std::vector<session_detail::LandBaseShield>{});
    const auto crossing_bytes = encode(std::vector<session_detail::LandShieldCrossing>{});
    searches_bytes.insert(searches_bytes.end(), crossing_bytes.begin(), crossing_bytes.end());
    const auto bombard_bytes = encode(std::vector<session_detail::LandBombardment>{});
    searches_bytes.insert(searches_bytes.end(), bombard_bytes.begin(), bombard_bytes.end());
    const auto bombing_bytes = encode(std::vector<session_detail::LandBombingRun>{});
    searches_bytes.insert(searches_bytes.end(), bombing_bytes.begin(), bombing_bytes.end());
    const auto count_bytes = encode(no_searches);
    searches_bytes.insert(searches_bytes.end(), count_bytes.begin(), count_bytes.end());
    const bool layout = section.size() > records_bytes.size() + searches_bytes.size()
        && std::equal(searches_bytes.begin(), searches_bytes.end(), section.end() - static_cast<std::ptrdiff_t>(searches_bytes.size()))
        && std::equal(records_bytes.begin(), records_bytes.end(),
            section.end() - static_cast<std::ptrdiff_t>(searches_bytes.size() + records_bytes.size()));
    expect(layout, "WLAB-16/17: the land section ends with the ability motion map, ascending id, then the (empty) base shield states and crossings and the search count");
    if (!layout) return;
    const auto with_records = [&](const std::map<EntityId, session_detail::LandAbilityMotion>& changed) {
        Bytes bytes(section.begin(), section.end() - static_cast<std::ptrdiff_t>(searches_bytes.size() + records_bytes.size()));
        const auto replaced = encode(changed);
        bytes.insert(bytes.end(), replaced.begin(), replaced.end());
        bytes.insert(bytes.end(), searches_bytes.begin(), searches_bytes.end());
        return bytes;
    };
    // A peer in the same state: the whole saved battle restored, then the land section swapped for the bytes under test.
    const auto peer_loads = [&](const Bytes& bytes) {
        const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
        auto peer = take(checkpoint::load_tactical_checkpoint(saved_bytes, identities, factory(driver.scene.content), serial));
        return static_cast<bool>(peer.session.load_land_checkpoint_state(bytes));
    };
    expect(peer_loads(section) && peer_loads(with_records({})), "WLAB-16/17: a restore takes its own section and a section with no records");
    expect(!peer_loads(with_records({{invalid_entity_id, {1, 0, false, {}, 0}}})), "a restore refuses a record for the invalid id");
    expect(!peer_loads(with_records({{ids.a, {}}})), "a restore refuses a record that is the default one");
    expect(!peer_loads(with_records({{ids.a, {2, 0, false, {}, 0}}})) && !peer_loads(with_records({{ids.a, {0, 2, false, {}, 0}}})),
        "a restore refuses a locomotor or deploy phase out of range");
    expect(!peer_loads(with_records({{ids.a, {1, 0, false, *near_point, 0}}})), "a restore refuses a jump point with no jump pending");
    // Version 21 (#7084): the jump phase is 0 to 3, and the point, the frames, the speed and the position are kept only in their phase.
    expect(!peer_loads(with_records({{ids.a, {1, 0, 4, {}, 0}}})) && !peer_loads(with_records({{ids.a, {1, 0, 2, *near_point, 0}}}))
            && !peer_loads(with_records({{ids.a, {1, 0, 2, {}, 0, 5}}}))
            && !peer_loads(with_records({{ids.a, {1, 0, 1, *near_point, 0, 0, whole(1)}}}))
            && !peer_loads(with_records({{ids.a, {1, 0, 1, *near_point, 0, 0, {}, *near_point}}})),
        "a restore refuses a jump phase above 3 and a point, frames, speed or position kept outside its phase");
    // A unit that is coming down stands where its record says (its movement body is elsewhere); the saved unit is the one at rest.
    const auto standing = driver.session.unit_state(ids.a).value().position;
    expect(peer_loads(with_records({{ids.a, {1, 0, 3, {}, 0, 0, {}, standing}}})), "a restore takes a record that is coming down");
    expect(!peer_loads(with_records({{ids.a, {1, 0, 3, {}, 0, 0, {}, *near_point}}})),
        "a restore refuses a flying record whose position is not the unit's own");
    {
        Bytes old_version(section.begin(), section.end());
        expect(old_version.size() > 4 && old_version[2] == checkpoint::land_state_section_version && old_version[3] == 0,
            "the land section carries its version after its id");
        old_version[2] = 22;
        expect(!peer_loads(old_version), "a version 22 land section without path pass work bases is refused");
        old_version[2] = 21;
        expect(!peer_loads(old_version), "a version 21 land section without transport phases is refused");
        old_version[2] = 20;
        expect(!peer_loads(old_version), "a version 20 land section without jump phases is refused");
    }
    expect(!peer_loads(with_records({{ids.a, {0, 0, false, {}, 1}}})) && !peer_loads(with_records({{ids.a, {0, 0, false, {}, 2}}})),
        "a restore refuses a projectile index when the content has no type with several projectile types, and one above 1");
    // The map is read strictly ascending: a descending pair or a repeated id is refused by the state reader.
    const auto raw_records = [&](const std::vector<std::pair<EntityId, session_detail::LandAbilityMotion>>& rows) {
        sim::tactical::checkpoint_detail::Writer out;
        out(static_cast<std::uint64_t>(rows.size()));
        for (const auto& [id, record] : rows) out(id, record);
        Bytes bytes(section.begin(), section.end() - static_cast<std::ptrdiff_t>(searches_bytes.size() + records_bytes.size()));
        bytes.insert(bytes.end(), out.bytes.begin(), out.bytes.end());
        bytes.insert(bytes.end(), searches_bytes.begin(), searches_bytes.end());
        return bytes;
    };
    const auto low = std::min(ids.a, ids.b), high = std::max(ids.a, ids.b);
    const session_detail::LandAbilityMotion deployed{0, 1, false, {}, 0};
    expect(peer_loads(raw_records({{low, deployed}, {high, deployed}})), "the hand-built ascending map restores");
    expect(!peer_loads(raw_records({{high, deployed}, {low, deployed}})), "a restore refuses an ability motion map out of order");
    expect(!peer_loads(raw_records({{low, deployed}, {low, deployed}})), "a restore refuses an ability motion map with a repeated id");

    // Determinism: JET_PACK and DEPLOY issued in one script end in one state at 1/2/4/8 workers and with reversed partitions.
    const auto run = [&](const sim::PartitionExecutor& executor) {
        Driver replay(make_jump_scene(terrain));
        replay.step(executor, 2);
        const auto replay_ids = find_ids(replay.session);
        replay.order({replay_ids.container}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, invalid_entity_id, 0xffffffffU, near_point});
        replay.step(executor, 3);
        replay.order({replay_ids.container}, AbilityPayload{AbilityKind::deploy, AbilityAction::activate});
        replay.step(executor, 20);
        return std::pair{replay.session.canonical_state_bytes(), checkpoint_bytes(replay.session)};
    };
    const auto base = run(serial);
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(count);
        expect(run(threads) == base, "JET_PACK and DEPLOY end in one state at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(count);
        expect(run(reverse) == base, "JET_PACK and DEPLOY end in one state with reversed partitions at 1/2/4/8 workers");
    }
}

// ---- #7084: the JET_PACK flight -----------------------------------------------------------------------------------------

// The jump scene with a flight row for member A (and for member B when `both_types`; the rows ascend by type): cruise 2.5 times the
// walking speed, climb and descent at 0.6 times it, hover 16, a wait of six frames. Member A's radius is unlimited, so both members
// accept a far point. The field is flat, so the ground height is 0.
Scene make_flight_scene(const std::shared_ptr<const LandTerrain>& terrain, const bool both_types) {
    auto scene = make_jump_scene(terrain);
    for (auto& ability : scene.content.abilities.profiles[0].abilities)
        if (ability.kind == AbilityKind::jet_pack) ability.effective_radius = Fixed::from_raw(-Fixed::scale);
    LandSessionContent::Jump jump;
    jump.cruise_ratio = Fixed::from_ratio(5, 2).value(); jump.lift_ratio = Fixed::from_ratio(3, 5).value();
    jump.hover = whole(16); jump.takeoff_frames = 6;
    jump.type = member_a; scene.content.land.jumps.push_back(jump);
    if (both_types) { jump.type = member_b; scene.content.land.jumps.push_back(jump); }
    return scene;
}

void jump_capability(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const sim::math::Vec3 point{whole(600), whole(140), {}};
    const auto motion = [](const Driver& driver, const EntityId id) { return driver.session.land_ability_motion(id).value(); };
    const auto state = [](const Driver& driver, const EntityId id) { return driver.session.unit_state(id).value(); };
    const auto wait = [&](Driver& driver, const sim::math::Vec3 target) {
        const auto crew = find_ids(driver.session);
        driver.order({crew.container}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, invalid_entity_id, 0xffffffffU, target});
        driver.step(serial, 5);
        expect(driver.diagnostics == 0 && motion(driver, crew.a).jump_phase == 1 && motion(driver, crew.b).jump_phase == 1
            && motion(driver, crew.a).locomotor == 1, "WLAB-16: both members accept the point and wait through frame five");
    };
    const auto cannot_land = [&](Scene scene) {
        Driver driver(std::move(scene));
        driver.step(serial, 2);
        const auto crew = find_ids(driver.session);
        const auto root = state(driver, crew.container);
        const auto a = state(driver, crew.a).position, b = state(driver, crew.b).position;
        const auto switched = driver.session.completed_tick();
        wait(driver, point);
        const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
        auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(driver.session), identities,
            factory(driver.scene.content), serial));
        driver.step(serial);
        static_cast<void>(take(resumed.session.step(serial)));
        expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == checkpoint_bytes(driver.session),
            "WLAB-16: the same failed lift-off follows a phase 1 restore");
        for (const auto id : {crew.a, crew.b}) {
            const auto record = motion(driver, id);
            expect(record.jump_phase == 0 && !record.jump_pending && record.locomotor == 0
                && slot_of(driver.session, id, AbilityKind::jet_pack).ready_tick == switched + 45,
                "WLAB-16: one stranded member cancels both flights and keeps both recharges");
        }
        const auto squads = driver.session.land_movement()->squads();
        const auto body = std::ranges::find(squads, crew.container, &LandMovingSquad::object);
        expect(body != squads.end() && body->position == sim::math::Vec2{root.position.x, root.position.y}
            && state(driver, crew.container).order == root.order && state(driver, crew.container).position == root.position
            && state(driver, crew.a).position == a && state(driver, crew.b).position == b,
            "WLAB-16: a failed lift-off neither stops nor relocates the squad");
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {crew.container},
            MovePayload{{whole(400), whole(150), {}}}}));
        driver.step(serial, 3);
        expect(state(driver, crew.container).order.kind == OrderKind::move, "WLAB-16: the squad takes the next move order");
    };
    // At speed 8 a ratio of one raw unit gives a positive rate but a zero step.
    const auto tiny = Fixed::from_raw(1);
    for (const auto cruise : {Fixed{}, tiny}) {
        auto scene = make_flight_scene(terrain, true);
        auto& profile = scene.content.land.companies.front().members.back().locomotion;
        profile.maximum_speed = whole(8); profile.acceleration = {};
        scene.content.land.jumps.back().cruise_ratio = cruise;
        cannot_land(std::move(scene));
    }
    {
        auto scene = make_flight_scene(terrain, true);
        scene.content.land.companies.front().members.back().locomotion.acceleration = tiny;
        cannot_land(std::move(scene));
    }
    // The point itself is level. B's offset along +Y puts it on the slope. With a blocked point the search tries every ring from
    // the squad's facing, +X here. The rings of 1, 2.8, 5.4 and 8.8 stay inside the closed cell, 10 to each side of the point. The
    // first place on the ring of 13 is open, in the next column east. `rise` is that column, 31, or the one west of the point, 29,
    // which the search does not reach. The requested column stays level.
    const auto field = [](const int height, const bool blocked, const int rise = 31) {
        LandTerrainInput input;
        input.width = 48; input.height = 40; input.spacing = whole(20);
        input.movement_masks = {{"walker", walker}};
        input.heights.resize(48 * 40); input.surfaces.resize(48 * 40); input.passability.assign(48 * 40, clear);
        input.heights[7 * 48 + 20] = whole(10); // intermediate ridge
        if (blocked) {
            input.passability[7 * 48 + 30] = wall;
            input.heights[static_cast<std::size_t>(7 * 48 + rise)] = input.heights[static_cast<std::size_t>(8 * 48 + rise)] = whole(height);
        } else input.heights[8 * 48 + 30] = whole(height);
        return std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(input))));
    };
    for (const auto height : {10, -10}) {
        auto scene = make_flight_scene(field(height, false), true);
        scene.content.land.companies.front().members.back().locomotion.maximum_speed = whole(8);
        scene.content.land.jumps.back().lift_ratio = height > 0 ? tiny : Fixed{};
        cannot_land(std::move(scene));
    }
    {
        auto scene = make_flight_scene(field(10, true), true);
        scene.content.land.jumps.back().lift_ratio = {};
        cannot_land(std::move(scene));
    }
    {
        auto scene = make_flight_scene(field(10, true, 29), true);
        scene.content.land.jumps.back().lift_ratio = {};
        Driver driver(std::move(scene));
        driver.step(serial, 2);
        const auto crew = find_ids(driver.session);
        wait(driver, point);
        driver.step(serial);
        const auto landing = state(driver, crew.container).position;
        expect(motion(driver, crew.a).jump_phase == 2 && motion(driver, crew.b).jump_phase == 2
            && landing.x > whole(612) && landing.x < whole(614) && landing.y > whole(139) && landing.y < whole(141),
            "WLAB-16: beside a closed point the squad lands on the side it faces, whatever rises behind it");
    }
    {
        auto scene = make_flight_scene(terrain, true);
        scene.content.land.jumps.back().cruise_ratio = {};
        scene.content.land.companies.front().members.back().locomotion.acceleration = tiny;
        Driver driver(std::move(scene));
        driver.step(serial, 2);
        const auto crew = find_ids(driver.session);
        wait(driver, state(driver, crew.container).position);
        driver.step(serial);
        expect(state(driver, crew.container).order.kind == OrderKind::stop && motion(driver, crew.b).jump_phase == 0,
            "WLAB-16: an in-place jump needs no planar progress and lands at once");
    }
    {
        auto scene = make_flight_scene(field(0, false), true);
        scene.content.land.companies.front().members.front().locomotion.acceleration = {};
        for (auto& row : scene.content.land.jumps) row.lift_ratio = {};
        Driver driver(std::move(scene));
        driver.step(serial, 2);
        const auto crew = find_ids(driver.session);
        const auto a = state(driver, crew.a).position;
        wait(driver, point);
        driver.step(serial);
        expect(motion(driver, crew.a).jump_phase == 2 && state(driver, crew.a).position.x.raw() - a.x.raw() > whole(6).raw(),
            "WLAB-16: zero acceleration gives instant cruise");
        driver.step(serial, 120);
        expect(motion(driver, crew.a).jump_phase == 0 && motion(driver, crew.b).jump_phase == 0
            && state(driver, crew.a).position.x == point.x && state(driver, crew.a).position.z == a.z,
            "WLAB-16: equal endpoint heights need no lift even with hover over a ridge");
    }
    {
        auto scene = make_flight_scene(terrain, true);
        auto& members = scene.content.land.companies.front().members;
        members.front().locomotion.maximum_speed = whole(15);
        scene.content.land.jumps.front().cruise_ratio = tiny; // cruise 15 raw, advance 1
        members.back().locomotion.acceleration = Fixed::from_raw(240); // increment 8, first advance 0, second 1
        Driver driver(std::move(scene));
        driver.step(serial, 2);
        const auto crew = find_ids(driver.session);
        const auto a = state(driver, crew.a).position, b = state(driver, crew.b).position;
        wait(driver, {point.x, a.y, {}});
        driver.step(serial);
        expect(motion(driver, crew.a).jump_phase == 2 && state(driver, crew.a).position.x.raw() == a.x.raw() + 1
            && motion(driver, crew.b).jump_phase == 2 && state(driver, crew.b).position.x == b.x,
            "WLAB-16: one raw step suffices and a positive ramp may start stationary");
        driver.step(serial);
        expect(state(driver, crew.b).position.x.raw() == b.x.raw() + 1, "WLAB-16: the next ramp step advances");
    }
}

// WLAB-16: a refused squad must neither lead the shared search nor receive its path.
void group_move_during_jump(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto run = [&](EntityId jumper, bool airborne) {
        auto scene = make_flight_scene(terrain, true);
        scene.content.land.formation = {true, whole(14), whole(100), whole(60), whole(5), whole(60), true,
            Fixed::from_ratio(1, 10).value(), whole(30)};
        // Squad 1 is in the middle at y = 150, so it would normally lead.
        for (const auto& [id, y] : {std::pair{EntityId{3}, 120}, std::pair{EntityId{4}, 180}}) {
            auto squad = scene.setup.units.front();
            squad.entity_id = id;
            squad.position.y = whole(y);
            scene.setup.units.push_back(squad);
        }
        Driver driver(std::move(scene));
        driver.step(serial, 2);
        auto landing = driver.session.unit_state(jumper).value().position;
        landing.x = whole(190);
        driver.order({jumper}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, invalid_entity_id, 0xffffffffU, landing});
        driver.step(serial, airborne ? 10 : 3);

        const std::vector<EntityId> group{1, 3, 4};
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, group,
            MovePayload{{whole(600), whole(150), {}}}}));
        driver.step(serial, 900);
        for (const auto id : group) {
            const auto state = driver.session.unit_state(id).value();
            if (id == jumper)
                expect(state.order.kind == OrderKind::stop && std::abs(state.position.x.raw() - landing.x.raw()) < 2 * Fixed::scale,
                    "WLAB-16: the refused squad stays at its landing site after the group moves");
            else
                expect(state.position.x > whole(550), "WLAB-16: both walking squads reach the group destination");
        }
    };
    run(1, false);
    run(1, true);
    run(3, true);
}

void jump_flight(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const sim::math::Vec3 point{whole(600), whole(150), {}};
    const auto jump_to = [&](Driver& driver, const EntityId container) {
        driver.order({container}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, invalid_entity_id, 0xffffffffU, point});
    };
    const auto motion = [&](Driver& from, const EntityId unit) { return from.session.land_ability_motion(unit).value(); };
    const auto position = [&](Driver& from, const EntityId unit) { return from.session.unit_state(unit).value().position; };
    // At walking speed 80 the large ratio fits Fixed but its physical product does not.
    // The smaller lift product fits Fixed and still exceeds LSL-13. A high hover exposes the exact cap.
    const auto huge = whole(100'000'000'000LL);
    const auto dt = Fixed::from_ratio(1, logical_frames_per_second).value();
    Fixed capped_step;
    expect(sim::math::try_multiply(whole(1 << 24), dt, capped_step), "LSL-13: the limited lift step fits");
    const auto check_rate = [&](const Fixed cruise_ratio, const Fixed lift_ratio, const Fixed hover_height, const Fixed first_z) {
        auto scene = make_flight_scene(terrain, true);
        auto& row = scene.content.land.jumps.front();
        row.cruise_ratio = cruise_ratio; row.lift_ratio = lift_ratio; row.hover = hover_height;
        Driver flight(std::move(scene));
        flight.step(serial, 2);
        const auto crew = find_ids(flight.session);
        const auto start = position(flight, crew.a);
        jump_to(flight, crew.container);
        flight.step(serial);
        for (int tick = 0; tick < 20 && motion(flight, crew.a).jump_phase == 1; ++tick) flight.step(serial);
        const auto first = position(flight, crew.a);
        expect(motion(flight, crew.a).jump_phase == 2 && motion(flight, crew.a).jump_position == first
            && start.x < first.x && first.x < point.x && first.z == first_z,
            "WLAB-16: a large physical rate keeps the first accelerated step in flight");
        flight.step(serial);
        expect(motion(flight, crew.a).jump_phase == 2 && position(flight, crew.a).x > first.x,
            "WLAB-16: the next step advances toward the landing site");
        const auto identities = checkpoint::tactical_identities(flight.scene.setup.content_identity);
        auto restored = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(flight.session), identities,
            factory(flight.scene.content), serial));
        expect(restored.session.land_ability_motion(crew.a).value().jump_phase == 2
            && restored.session.unit_state(crew.a).value().position == position(flight, crew.a),
            "WLAB-16: restore preserves the airborne pose after the second step");
        for (int tick = 0; tick < 400 && motion(flight, crew.a).jump_phase != 0; ++tick) {
            flight.step(serial);
            static_cast<void>(take(restored.session.step(serial)));
        }
        expect(motion(flight, crew.a).jump_phase == 0 && motion(flight, crew.a).locomotor == 0
            && position(flight, crew.a).z == Fixed{} && checkpoint_bytes(restored.session) == checkpoint_bytes(flight.session),
            "WLAB-16: the resumed flight returns to walking on the same tick and in the same state");
    };
    check_rate(whole(2), huge, whole(16), whole(16));
    check_rate(huge, whole(1), whole(1), whole(1));
    check_rate(whole(2), whole(300'000), whole(600'000), capped_step);

    Driver driver(make_flight_scene(terrain, true));
    driver.step(serial, 2);
    const auto ids = find_ids(driver.session);
    const auto start_a = position(driver, ids.a);
    jump_to(driver, ids.container);
    driver.step(serial);
    expect(motion(driver, ids.a).jump_phase == 1 && motion(driver, ids.b).jump_phase == 1 && motion(driver, ids.a).locomotor == 1,
        "WLAB-16: the jump waits for the lift-off with the secondary locomotor in use");
    driver.step(serial, 3);
    expect(motion(driver, ids.a).jump_phase == 1 && position(driver, ids.a) == start_a,
        "WLAB-16: the squad stands where it is during the take-off wait");
    for (int tick = 0; tick < 20 && motion(driver, ids.a).jump_phase == 1; ++tick) driver.step(serial);
    expect(motion(driver, ids.a).jump_phase == 2 && motion(driver, ids.b).jump_phase == 2,
        "WLAB-16: both members lift off together when the wait is over");
    {
        const auto squads = driver.session.land_movement()->squads();
        const auto body = std::ranges::find(squads, ids.container, &LandMovingSquad::object);
        const auto root = driver.session.unit_state(ids.container).value();
        expect(body != squads.end() && root.position.x == body->position.x && root.position.y == body->position.y
            && root.position.z == terrain->height_at(body->position.x, body->position.y).value()
            && root.order.kind == OrderKind::stop && root.order.issued_tick + 1 == driver.session.completed_tick(),
            "WLAB-16: the root stops on the relocated movement body at lift-off");
        const auto members = driver.session.land_movement()->members();
        for (const auto id : {ids.a, ids.b}) {
            const auto member = std::ranges::find(members, id, &LandMovingMember::object);
            const auto pose = position(driver, id);
            expect(member != members.end() && pose == motion(driver, id).jump_position
                && pose.x < member->position.x && pose.z > root.position.z,
                "WLAB-16: each member flies toward its landing body from the first airborne step");
        }
        const auto saved = checkpoint_bytes(driver.session);
        const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(driver.scene.content), serial));
        expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved,
            "WLAB-16: the lift-off checkpoint round-trips without resimulation");
    }
    // The flight: level at the hover height, never faster than the cruise speed (2.5 x 80 = 200 per second), and the squad takes no
    // order while it lasts.
    Fixed highest{}, fastest{};
    auto last = position(driver, ids.a);
    std::uint64_t flying = 0;
    Bytes mid_flight;
    bool order_refused = false;
    for (int tick = 0; tick < 400 && motion(driver, ids.a).jump_phase != 0; ++tick) {
        if (flying == 5) {
            must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.container},
                MovePayload{{whole(100), whole(100), {}}}}));
        }
        if (flying == 7) mid_flight = checkpoint_bytes(driver.session);
        const auto stepped = take(driver.session.step(serial));
        for (const auto& diagnostic : stepped.diagnostics)
            if (diagnostic.message.find("is jumping") != std::string::npos) order_refused = true;
        ++flying;
        const auto now = position(driver, ids.a);
        Fixed step{};
        static_cast<void>(sim::math::try_length(sim::math::Vec2{Fixed::from_raw(now.x.raw() - last.x.raw()),
            Fixed::from_raw(now.y.raw() - last.y.raw())}, step));
        fastest = std::max(fastest, step); highest = std::max(highest, now.z);
        last = now;
    }
    expect(motion(driver, ids.a).jump_phase == 0 && motion(driver, ids.a).locomotor == 0 && motion(driver, ids.b).jump_phase == 0
        && !motion(driver, ids.a).jump_pending, "WLAB-16: the flight ends with the members walking again on the primary locomotor");
    expect(highest == whole(16), "WLAB-16: the flight holds Hover_Offset above the flat ground");
    expect(fastest > whole(6) && fastest <= whole(7), "WLAB-16: the planar speed reaches the cruise speed and never passes it");
    expect(position(driver, ids.a).z == Fixed{} && position(driver, ids.b).z == Fixed{}, "WLAB-16: the members come down to the ground");
    const auto landing = position(driver, ids.container);
    expect(std::abs(landing.x.raw() - point.x.raw()) < 2 * Fixed::scale && std::abs(landing.y.raw() - point.y.raw()) < 2 * Fixed::scale,
        "WLAB-16: the squad lands on the point");
    expect(order_refused && driver.session.unit_state(ids.container).value().order.kind == OrderKind::stop,
        "WLAB-16: an order given during the flight is refused with a diagnostic and the squad keeps its stop");
    const auto landed_bytes = checkpoint_bytes(driver.session);
    // The same flight resumed from a save taken in the air ends in the same state.
    expect(!mid_flight.empty(), "the flight lasted long enough to save in the air");
    if (!mid_flight.empty()) {
        const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
        auto resumed = take(checkpoint::load_tactical_checkpoint(mid_flight, identities, factory(driver.scene.content), serial));
        expect(resumed.session.land_ability_motion(ids.a).value().jump_phase == 2, "WLAB-16: a save taken in the air restores in the air");
        for (int tick = 0; tick < 400 && resumed.session.land_ability_motion(ids.a).value().jump_phase != 0; ++tick)
            static_cast<void>(take(resumed.session.step(serial)));
        expect(checkpoint_bytes(resumed.session) == landed_bytes, "WLAB-16: the resumed flight lands in the same state");
    }
    // A landed squad takes orders again.
    must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.container},
        MovePayload{{whole(550), whole(150), {}}}}));
    driver.step(serial, 3);
    expect(driver.session.unit_state(ids.container).value().order.kind == OrderKind::move, "WLAB-16: a landed squad takes a move order");

    // LC-41 / G-07: the carrier's stopped movement body is ahead of its flying pose.
    {
        auto scene = make_flight_scene(terrain, true);
        auto passenger = scene.setup.units.back();
        passenger.entity_id = 3; passenger.owner = 1; passenger.position = {whole(210), whole(150), {}};
        scene.setup.units.push_back(passenger);
        units::LandGarrisonData entrant, host;
        entrant.entrant = true; entrant.categories = {"Infantry"}; entrant.value = 1;
        host.host = true; host.categories = entrant.categories; host.slots = 1; host.radius = whole(100); host.exit_distance = whole(30);
        scene.content.land.garrisons = {{member_a, host}, {enemy_company, entrant}};
        Driver carrying(std::move(scene));
        carrying.step(serial, 2);
        const auto carrier = find_ids(carrying.session);
        const auto aboard = [&] {
            return carrying.session.unit_state(carrier.a).value().contained.size() == 1
                && !carrying.session.unit_state(passenger.entity_id).has_value();
        };
        must(carrying.session.submit({{carrying.session.completed_tick(), 1, carrying.sequence++}, {passenger.entity_id},
            LandGarrisonPayload{carrier.a, 0}}));
        carrying.step(serial, 10);
        expect(aboard(), "G-05: the jumping member carries the friendly squad");
        jump_to(carrying, carrier.container);
        carrying.step(serial, 10);
        const auto airborne = position(carrying, carrier.a);
        bool ahead = false;
        for (const auto& member : carrying.session.land_movement()->members())
            if (member.object == carrier.a) ahead = member.position.x > airborne.x;
        expect(motion(carrying, carrier.a).jump_phase == 2 && airborne.z > Fixed{} && ahead,
            "LC-41: the carrier is still flying toward its movement body");
        const auto identities = checkpoint::tactical_identities(carrying.scene.setup.content_identity);
        auto casualty = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(carrying.session), identities,
            factory(carrying.scene.content), serial));
        must(casualty.session.submit({{casualty.session.completed_tick(), 1, carrying.sequence}, {carrier.a},
            DamagePayload{carrying.session.durability_state(carrier.a).value().hull}}));
        static_cast<void>(take(casualty.session.step(serial)));
        must(carrying.session.submit({{carrying.session.completed_tick(), 1, carrying.sequence++}, {carrier.a},
            LandUnloadPayload{0, true}}));
        carrying.step(serial);
        expect(aboard() && motion(carrying, carrier.a).jump_phase == 2, "G-07: unload waits during flight");
        // G-09: the surviving control gives the flying pose on the damage tick.
        const auto at_hit = position(carrying, carrier.a);
        const auto released = casualty.session.unit_state(passenger.entity_id);
        Fixed gap;
        expect(!casualty.session.unit_state(carrier.a) && casualty.session.unit_state(carrier.b) && released
            && at_hit.x < whole(250) && released->position.z == Fixed{}
            && sim::math::try_length(sim::math::Vec2{Fixed::from_raw(released->position.x.raw() - at_hit.x.raw()),
                Fixed::from_raw(released->position.y.raw() - at_hit.y.raw())}, gap)
            && std::abs(gap.raw() - host.exit_distance.raw()) < Fixed::scale / 10,
            "G-09: the squad exits at the authored distance from the destroyed flying member");
        const auto waiting = checkpoint_bytes(carrying.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(waiting, identities, factory(carrying.scene.content), serial));
        bool descended = false;
        for (int tick = 0; tick < 400 && motion(carrying, carrier.a).jump_phase != 0; ++tick) {
            if (motion(carrying, carrier.a).jump_phase == 3) descended = true;
            expect(aboard(), "G-07: the passenger stays aboard through descent");
            carrying.step(serial);
            static_cast<void>(take(resumed.session.step(serial)));
        }
        expect(descended && motion(carrying, carrier.a).jump_phase == 0, "LC-41: the carrier finishes descending");
        carrying.step(serial);
        static_cast<void>(take(resumed.session.step(serial)));
        expect(carrying.session.unit_state(carrier.a).value().contained.empty()
            && carrying.session.unit_state(passenger.entity_id).has_value(), "G-07: landing releases the passenger without another order");
        expect(checkpoint_bytes(resumed.session) == checkpoint_bytes(carrying.session),
            "G-07: restoring the airborne unload preserves the automatic exit");
    }
    // G-04 / G-05: only the moving entrant polls the entrance. A fade can span lift-off.
    enum class Approach { landing_site, flight, before_lift };
    for (const auto approach : {Approach::landing_site, Approach::flight, Approach::before_lift}) {
        const bool should_board = approach != Approach::landing_site;
        auto scene = make_flight_scene(terrain, true);
        auto passenger = scene.setup.units.back();
        passenger.entity_id = 3; passenger.owner = 1;
        passenger.position = {whole(should_board ? 210 : 660), whole(150), {}};
        scene.setup.units.push_back(passenger);
        units::LandGarrisonData entrant, host;
        entrant.entrant = true; entrant.categories = {"Infantry"}; entrant.value = 1;
        host.host = true; host.categories = entrant.categories; host.slots = 1; host.radius = whole(100);
        scene.content.land.garrisons = {{member_a, host}, {enemy_company, entrant}};
        Driver boarding(std::move(scene));
        boarding.step(serial, 2);
        const auto carrier = find_ids(boarding.session);
        jump_to(boarding, carrier.container);
        boarding.step(serial, approach == Approach::before_lift ? 5 : 10);
        const auto prior = motion(boarding, carrier.a);
        if (approach == Approach::before_lift) {
            expect(prior.jump_phase == 1, "G-04: the entrance is still at departure");
        } else {
            bool at_landing = false;
            for (const auto& member : boarding.session.land_movement()->members())
                if (member.object == carrier.a) at_landing = member.position.x > whole(580);
            expect(prior.jump_phase == 2 && prior.jump_position == position(boarding, carrier.a)
                && prior.jump_position.x < whole(250) && at_landing, "G-04: the flying entrance trails the landing body");
        }
        must(boarding.session.submit({{boarding.session.completed_tick(), 1, boarding.sequence++}, {passenger.entity_id},
            LandGarrisonPayload{carrier.a, 0}}));
        boarding.step(serial);
        expect(motion(boarding, carrier.a).jump_phase == 2, "G-04: the carrier is airborne after the entrance poll");
        expect(boarding.session.unit_state(passenger.entity_id).value().order.kind == (should_board ? OrderKind::stop : OrderKind::move),
            "G-04: the nearby entrant stops to fade while the landing-side entrant keeps walking");
        const auto saved = checkpoint_bytes(boarding.session);
        const auto identities = checkpoint::tactical_identities(boarding.scene.setup.content_identity);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(boarding.scene.content), serial));
        boarding.step(serial, 2);
        for (int tick = 0; tick < 2; ++tick) static_cast<void>(take(resumed.session.step(serial)));
        expect(motion(boarding, carrier.a).jump_phase == 2
            && boarding.session.unit_state(carrier.a).value().contained.size() == (should_board ? 1U : 0U)
            && boarding.session.unit_state(passenger.entity_id).has_value() == !should_board,
            "G-05: only an entrant near the carrier at the poll finishes boarding in flight");
        expect(checkpoint_bytes(resumed.session) == checkpoint_bytes(boarding.session),
            "G-04: restoring the approach or fade preserves boarding progress");
    }
    // G-02 / DEV-24: the movement body is already within boarding range while its members are still flying.
    {
        auto scene = make_flight_scene(terrain, true);
        auto transport = scene.setup.units.back();
        transport.entity_id = 3; transport.owner = 1; transport.position = {whole(660), whole(150), {}};
        scene.setup.units.push_back(transport);
        units::LandGarrisonData entrant, host;
        entrant.entrant = true; entrant.categories = {"Infantry"}; entrant.value = 1;
        host.host = true; host.categories = entrant.categories; host.slots = 1; host.radius = whole(100); host.exit_distance = whole(30);
        scene.content.land.garrisons = {{container_type, entrant}, {enemy_member, host}};
        Driver boarding(std::move(scene));
        boarding.step(serial, 2);
        const auto crew = find_ids(boarding.session);
        EntityId carrier = invalid_entity_id;
        for (const auto& member : boarding.session.land_movement()->members())
            if (boarding.session.land_movement()->squads()[member.squad].object == transport.entity_id) carrier = member.object;
        const auto board = [&] {
            must(boarding.session.submit({{boarding.session.completed_tick(), 1, boarding.sequence++}, {crew.container},
                LandGarrisonPayload{carrier, 0}}));
        };
        jump_to(boarding, crew.container);
        boarding.step(serial, 10);
        expect(motion(boarding, crew.a).jump_phase == 2, "WLAB-16: the entrant is airborne");
        const auto stopped = boarding.session.unit_state(crew.container).value().order.issued_tick;
        const auto host_order = boarding.session.unit_state(transport.entity_id).value().order.issued_tick;
        must(boarding.session.submit({{boarding.session.completed_tick(), 1, boarding.sequence++}, {crew.container}, StopPayload{}}));
        board();
        boarding.step(serial);
        expect(boarding.session.unit_state(crew.container).value().order.issued_tick == stopped,
            "WLAB-16: neither stop nor boarding replaces the flight's stop");
        expect(boarding.session.unit_state(transport.entity_id).value().order.issued_tick == host_order,
            "G-02: a refused airborne entrant does not stop the transport");
        const auto saved = checkpoint_bytes(boarding.session);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(boarding.scene.setup.content_identity),
            factory(boarding.scene.content), serial));
        boarding.session = std::move(loaded.session);
        boarding.step(serial, 4);
        expect(boarding.session.unit_state(crew.a).has_value() && boarding.session.unit_state(carrier).value().contained.empty()
            && motion(boarding, crew.a).jump_phase == 2, "G-02: no deferred boarding after restoring the airborne refusal");
        for (int tick = 0; tick < 400 && (motion(boarding, crew.a).jump_phase || motion(boarding, crew.b).jump_phase); ++tick)
            boarding.step(serial);
        expect(motion(boarding, crew.a).jump_phase == 0 && motion(boarding, crew.a).locomotor == 0 && motion(boarding, crew.b).jump_phase == 0,
            "WLAB-16: the restored squad lands on its primary locomotor");
        board();
        boarding.step(serial, 4);
        expect(boarding.session.unit_state(carrier).value().contained.size() == 2, "G-02: the same order boards both members after landing");
    }

    // A point the enemy company holds: seven frames before the landing the squad goes for a place at least 50 units away.
    {
        Driver blocked(make_flight_scene(terrain, true));
        blocked.step(serial, 2);
        const auto blocked_ids = find_ids(blocked.session);
        const auto enemy = position(blocked, 2);
        blocked.order({blocked_ids.container}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, invalid_entity_id,
            0xffffffffU, sim::math::Vec3{enemy.x, enemy.y, {}}});
        for (int tick = 0; tick < 600 && (blocked.session.completed_tick() < 8 || motion(blocked, blocked_ids.a).jump_phase != 0); ++tick)
            blocked.step(serial);
        const auto there = position(blocked, blocked_ids.container);
        Fixed away{};
        static_cast<void>(sim::math::try_length(sim::math::Vec2{Fixed::from_raw(there.x.raw() - enemy.x.raw()),
            Fixed::from_raw(there.y.raw() - enemy.y.raw())}, away));
        expect(motion(blocked, blocked_ids.a).jump_phase == 0 && away > whole(49) && away < whole(150),
            "WLAB-16: a squad whose landing place holds another body lands on a new one, 50 units or more away");
        expect(position(blocked, 2) == enemy, "WLAB-16: the body on the ground is not pushed aside by the squad in the air");
    }

    // The place is looked at until it is found clear, not up to the last frame: a body that walks in after that does not send the
    // squad away. The enemy company walks over the point, in each run two ticks later. Its box meets the squad's within 4 units.
    {
        int walked_in = 0;
        for (int start = 0; start <= 60; start += 2) {
            auto scene = make_flight_scene(terrain, true);
            scene.setup.units[1].position = {whole(600), whole(290), {}};
            Driver late(std::move(scene));
            late.step(serial, 2);
            const auto crew = find_ids(late.session);
            const auto apart = [&](const EntityId unit) {
                const auto now = position(late, unit);
                return distance({now.x, now.y}, {point.x, point.y});
            };
            jump_to(late, crew.container);
            bool arriving = false, clear_first = false, held_later = false;
            Bytes saved;
            std::uint64_t saved_at = 0;
            for (int tick = 0; tick < 200 && motion(late, crew.a).jump_phase != 3; ++tick) {
                if (tick == start)
                    must(late.session.submit({{late.session.completed_tick(), 2, late.sequence++}, {2}, MovePayload{{whole(600), whole(30), {}}}}));
                late.step(serial);
                if (motion(late, crew.a).jump_phase != 2) continue;
                if (arriving) {
                    if (saved.empty()) { saved = checkpoint_bytes(late.session); saved_at = late.session.completed_tick(); }
                    held_later = held_later || apart(2) < whole(3);
                } else if (apart(crew.a) <= whole(46)) { // seven frames of 6.67 units are left
                    arriving = true; clear_first = apart(2) > whole(8);
                }
            }
            if (!clear_first || !held_later) continue;
            ++walked_in;
            expect(motion(late, crew.a).jump_phase == 3 && apart(crew.container) < whole(1),
                "WLAB-16: a body that walks in after the place was found clear does not send the squad away");
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(late.scene.setup.content_identity),
                factory(late.scene.content), serial));
            while (saved_at++ < late.session.completed_tick()) static_cast<void>(take(resumed.session.step(serial)));
            expect(checkpoint_bytes(resumed.session) == checkpoint_bytes(late.session), "WLAB-16: a save keeps that the place was found clear");
        }
        expect(walked_in > 0, "WLAB-16: a run has the enemy walk in during the last frames");
    }

    // A ground unit on the flight line neither stops nor pushes the flight: the enemy company stands on the line to the point.
    {
        Driver line(make_flight_scene(terrain, true));
        line.step(serial, 2);
        const auto line_ids = find_ids(line.session);
        const auto enemy = position(line, 2);
        const sim::math::Vec3 beyond{whole(880), whole(766), {}};
        line.order({line_ids.container}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, invalid_entity_id, 0xffffffffU, beyond});
        Fixed closest = whole(10000);
        bool level_over = false;
        for (int tick = 0; tick < 600 && (line.session.completed_tick() < 8 || motion(line, line_ids.a).jump_phase != 0); ++tick) {
            line.step(serial);
            const auto now = position(line, line_ids.a);
            Fixed gap{};
            static_cast<void>(sim::math::try_length(sim::math::Vec2{Fixed::from_raw(now.x.raw() - enemy.x.raw()),
                Fixed::from_raw(now.y.raw() - enemy.y.raw())}, gap));
            if (motion(line, line_ids.a).jump_phase == 2 && gap < closest) { closest = gap; level_over = now.z == whole(16); }
        }
        const auto end = position(line, line_ids.container);
        Fixed short_of{};
        static_cast<void>(sim::math::try_length(sim::math::Vec2{Fixed::from_raw(end.x.raw() - beyond.x.raw()),
            Fixed::from_raw(end.y.raw() - beyond.y.raw())}, short_of));
        expect(motion(line, line_ids.a).jump_phase == 0 && closest < whole(30) && level_over && short_of < whole(40)
                && position(line, 2) == enemy,
            "WLAB-16: the flight passes over a ground unit on its line at the hover height and the unit stays where it was");
    }

    // A second JET_PACK order during the flight (a mod recharge shorter than the flight) is refused and leaves the record as it was:
    // the save taken afterwards loads.
    {
        auto scene = make_flight_scene(terrain, true);
        for (const std::size_t index : {std::size_t{0}, std::size_t{2}})
            for (auto& ability : scene.content.abilities.profiles[index].abilities)
                if (ability.kind == AbilityKind::jet_pack) ability.recharge_frames = 2;
        Driver quick(std::move(scene));
        quick.step(serial, 2);
        const auto quick_ids = find_ids(quick.session);
        jump_to(quick, quick_ids.container);
        for (int tick = 0; tick < 30 && motion(quick, quick_ids.a).jump_phase != 2; ++tick) quick.step(serial);
        quick.step(serial, 5);
        const auto refusals = quick.diagnostics;
        jump_to(quick, quick_ids.container);
        quick.step(serial);
        expect(quick.diagnostics > refusals && last_mentions(quick, "effect refused") && motion(quick, quick_ids.a).jump_phase == 2
                && !motion(quick, quick_ids.a).jump_pending,
            "WLAB-16: a second jump is refused while the unit is flying and the flight goes on");
        const auto quick_bytes = checkpoint_bytes(quick.session);
        const auto identities = checkpoint::tactical_identities(quick.scene.setup.content_identity);
        auto resumed = take(checkpoint::load_tactical_checkpoint(quick_bytes, identities, factory(quick.scene.content), serial));
        expect(resumed.session.land_ability_motion(quick_ids.a).value().jump_phase == 2 && checkpoint_bytes(resumed.session) == quick_bytes,
            "WLAB-16: a save taken after the refused second jump loads and restores byte for byte");
    }

    // A squad with a member that has no flight row does not lift off: the member with a row drops the request, the other keeps it.
    {
        Driver mixed(make_flight_scene(terrain, false));
        mixed.step(serial, 2);
        const auto mixed_ids = find_ids(mixed.session);
        const auto before = position(mixed, mixed_ids.a);
        jump_to(mixed, mixed_ids.container);
        mixed.step(serial, 12);
        expect(motion(mixed, mixed_ids.a).jump_phase == 0 && motion(mixed, mixed_ids.a).locomotor == 0
            && position(mixed, mixed_ids.a) == before && motion(mixed, mixed_ids.b).jump_pending,
            "WLAB-16: part of a squad does not lift off; the member with no flight row keeps its request");
    }

    // Both members can reach the first point. Only long-range members can replace it before lift-off.
    enum class Retarget { a_only, b_only, neither, both, height_only };
    const auto retarget = [&](const sim::PartitionExecutor& executor, const Retarget scenario) {
        const bool height_only = scenario == Retarget::height_only;
        const bool accepts_a = scenario == Retarget::a_only || scenario == Retarget::both || height_only;
        const bool accepts_b = scenario == Retarget::b_only || scenario == Retarget::both;
        auto scene = make_flight_scene(terrain, true);
        for (const std::size_t index : {std::size_t{0}, std::size_t{2}}) {
            const bool long_range = index == 0 ? accepts_a : accepts_b;
            for (auto& ability : scene.content.abilities.profiles[index].abilities) {
                if (ability.kind != AbilityKind::jet_pack) continue;
                ability.effective_radius = whole(long_range ? 600 : 200);
                // Leave B recharging for the second order to produce distinct Z values at the same XY.
                ability.recharge_frames = height_only && index == 2 ? 5 : 2;
            }
        }
        Driver retry(std::move(scene));
        retry.step(executor, 2);
        const auto crew = find_ids(retry.session);
        expect(crew.a < crew.b, "WLAB-16: member A has the lower ID");
        const auto a_start = position(retry, crew.a), b_start = position(retry, crew.b);
        const sim::math::Vec3 first{whole(250), whole(150), {}};
        auto second = point;
        if (scenario == Retarget::b_only) second = {first.x, whole(600), {}};
        if (height_only) second = {first.x, first.y, whole(10)};
        const auto request = [&](const sim::math::Vec3 target) {
            retry.order({crew.container}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, invalid_entity_id,
                0xffffffffU, target});
        };
        request(first);
        retry.step(executor, 2);
        expect(retry.diagnostics == 0 && motion(retry, crew.a).jump_point == first && motion(retry, crew.b).jump_point == first,
            "WLAB-16: both members wait for the first point");
        request(second);
        retry.step(executor);
        expect(accepts_a && accepts_b ? retry.diagnostics == 0
            : retry.diagnostics == 1 && last_mentions(retry, height_only ? "recharging" : "effect refused"),
            "WLAB-03: a retarget reports only the first refusal");
        expect(slot_of(retry.session, crew.a, AbilityKind::jet_pack).ready_tick == (accepts_a ? 6U : 4U)
            && slot_of(retry.session, crew.b, AbilityKind::jet_pack).ready_tick == (height_only ? 7U : accepts_b ? 6U : 4U),
            "WLAB-16: only a successful retarget restarts that member's recharge");
        if (!height_only && accepts_a != accepts_b) {
            for (const auto id : {crew.a, crew.b}) {
                const auto state = motion(retry, id);
                expect(state.jump_phase == 0 && state.jump_point == sim::math::Vec3{} && state.locomotor == 0,
                    "WLAB-16: incompatible requests drop together regardless of which ID accepted");
            }
            retry.step(executor, 5);
            expect(position(retry, crew.a) == a_start && position(retry, crew.b) == b_start,
                "WLAB-16: neither member flies on the discarded requests");
        } else {
            expect(motion(retry, crew.a).jump_point == (accepts_a ? second : first)
                && motion(retry, crew.b).jump_point == (accepts_b ? second : first),
                "WLAB-16: matching XY retains each member's point even with different heights");
            retry.step(executor, accepts_a ? 4 : 2);
            expect(motion(retry, crew.a).jump_pending && motion(retry, crew.b).jump_pending,
                "WLAB-16: the squad waits for the last accepted request");
            retry.step(executor);
            expect(motion(retry, crew.a).jump_phase == 2 && motion(retry, crew.b).jump_phase == 2,
                "WLAB-16: both lift on the sixth frame of the newest wait");
        }
        return std::pair{retry.session.canonical_state_bytes(), checkpoint_bytes(retry.session)};
    };
    const auto split = retarget(serial, Retarget::a_only);
    retarget(serial, Retarget::b_only);
    retarget(serial, Retarget::neither);
    retarget(serial, Retarget::both);
    retarget(serial, Retarget::height_only);

    // Determinism: one flight ends in one state at 1/2/4/8 workers and with reversed partitions.
    const auto run = [&](const sim::PartitionExecutor& executor) {
        Driver replay(make_flight_scene(terrain, true));
        replay.step(executor, 2);
        const auto replay_ids = find_ids(replay.session);
        jump_to(replay, replay_ids.container);
        replay.step(executor, 60);
        return std::pair{replay.session.canonical_state_bytes(), checkpoint_bytes(replay.session)};
    };
    const auto base = run(serial);
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(count);
        expect(run(threads) == base, "a JET_PACK flight ends in one state at 1/2/4/8 workers");
        expect(retarget(threads, Retarget::a_only) == split, "a split jump drops identically at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(count);
        expect(run(reverse) == base, "a JET_PACK flight ends in one state with reversed partitions at 1/2/4/8 workers");
        expect(retarget(reverse, Retarget::a_only) == split, "a split jump drops identically with reversed partitions");
    }
}

void force_disabling_in_flight(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    test_support::ReverseOrderExecutor reverse(4);
    for (const bool flying_carrier : {false, true}) {
        auto scene = make_flight_scene(terrain, true);
        // The enemy at (800,700) is outside reach of the start (150,150) and inside reach of (600,150).
        scene.content.land.force_disablers = {{flying_carrier ? member_a : enemy_member, whole(700)}};
        scene.content.land.force_disable_frames = 3;
        if (flying_carrier) {
            auto& profiles = scene.content.abilities.profiles;
            profiles.insert(profiles.end() - 1, profile(enemy_member, {row(AbilityKind::force_sight, 0, 5)}));
        }
        Driver driver(std::move(scene));
        driver.step(serial, 2);
        const auto ids = find_ids(driver.session);
        EntityId enemy = invalid_entity_id;
        for (const auto& instance : driver.session.snapshot()->instances())
            if (instance.type_id == enemy_member) enemy = instance.entity_id;
        const auto recipient = flying_carrier ? enemy : ids.a;
        const sim::math::Vec3 point{whole(600), whole(150), {}};
        driver.order({ids.container}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, invalid_entity_id, 0xffffffffU, point});
        const auto flight = [&] { return driver.session.land_ability_motion(ids.a).value(); };
        for (int tick = 0; tick < 20 && flight().jump_phase != 2; ++tick) driver.step(serial);
        expect(flight().jump_phase == 2 && flight().jump_position.x < whole(200)
                && !driver.session.land_force_disable_stamp(recipient),
            "WLAB-08: the receiver is outside Force range at lift-off");
        const auto saved = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(driver.scene.setup.content_identity),
            factory(driver.scene.content), reverse));
        const auto advance = [&] {
            driver.step(serial);
            static_cast<void>(take(resumed.session.step(reverse)));
        };
        advance();
        expect(resumed.work.resimulated_ticks == 0 && !driver.session.land_force_disable_stamp(recipient)
                && checkpoint_bytes(resumed.session) == checkpoint_bytes(driver.session),
            "WLAB-08: neither a flying carrier nor a flying receiver uses the landing body after lift-off or restore");

        // Sample well inside the radius while still in transit. Each scan reads the preceding flight step.
        for (int tick = 0; tick < 400 && flight().jump_phase == 2 && flight().jump_position.x < whole(460); ++tick) advance();
        const auto scan_tick = driver.session.completed_tick();
        advance();
        expect(flight().jump_phase == 2 && flight().jump_position.x >= whole(460)
                && driver.session.land_force_disable_stamp(recipient) == scan_tick
                && checkpoint_bytes(resumed.session) == checkpoint_bytes(driver.session),
            "WLAB-08: both directions refresh the receiver in range during flight, including after restore");
    }
}

void boarding_cards(Scene scene, const bool near_host) {
    namespace ui = presentation::ui;
    using Status = ui::AbilityStatus;
    auto& profiles = scene.content.abilities.profiles;
    profiles[2].abilities.front().expiration_frames = sprint_exp;
    for (auto kind : {AbilityKind::rocket_attack, AbilityKind::swap_weapons})
        profiles.front().abilities.push_back(row(kind, 0, 0));
    platform::LiveSession::Options options;
    options.workers = 2;
    options.pacing = platform::LiveSession::Pacing::driven;
    options.local_land_player = 1;
    auto live = take(platform::LiveSession::start(scene.setup, scene.content, options));
    std::map<EntityId, EntityId> roots;
    std::map<EntityId, std::vector<EntityId>> members;
    for (const auto& [member, root] : live->land_roster()) {
        roots.emplace(member, root);
        members[root].push_back(member);
    }
    const ui::LandAbilityCards cards{roots, members};
    const auto check = [&](Status expected) {
        const auto frame = live->frame().latest;
        const auto lookup = [&](EntityId id) -> const TacticalInstance* {
            const auto bodies = frame->instances();
            const auto body = std::ranges::find(bodies, id, &TacticalInstance::entity_id);
            return body == bodies.end() ? nullptr : &*body;
        };
        for (auto kind : {AbilityKind::jet_pack, AbilityKind::sprint, AbilityKind::stim_pack,
                          AbilityKind::rocket_attack, AbilityKind::swap_weapons}) {
            const auto state = cards.member_state(kind, 1, lookup, [](const auto& body) { return body.owner == 1; },
                [](auto, const auto&, bool) { return true; }, scene.content.abilities);
            expect(state.status == expected, "WLAB-06: live member card follows the boarding gate");
        }
    };
    const auto advance = [&](std::uint64_t tick) {
        live->advance_to(tick);
        expect(live->wait_for(tick, std::chrono::seconds(30)), "live boarding step completed");
    };
    const auto carrier = members.at(3).at(0);
    advance(2);
    check(Status::ready);
    must(live->submit({1, {1}, LandGarrisonPayload{carrier, 0}, 2}));
    advance(3);
    check(Status::disabled);
    if (near_host) {
        advance(12);
        must(live->submit({1, {carrier}, LandUnloadPayload{0, true}, 12}));
        advance(20);
        check(Status::ready);
    }
    live->stop();
    expect(!live->failure() && live->rejected_orders().empty(), "live boarding and unload accepted");
}

void jump_during_boarding(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const bool in_range : {false, true}) {
        auto scene = make_flight_scene(terrain, true);
        auto transport = scene.setup.units.back();
        transport.entity_id = 3; transport.owner = 1; transport.position = {whole(in_range ? 210 : 660), whole(150), {}};
        scene.setup.units.push_back(transport);
        units::LandGarrisonData entrant, host;
        entrant.entrant = true; entrant.categories = {"Infantry"}; entrant.value = 1;
        host.host = true; host.categories = entrant.categories; host.slots = 1; host.radius = whole(100); host.exit_distance = whole(30);
        scene.content.land.garrisons = {{container_type, entrant}, {enemy_member, host}};
        boarding_cards(scene, in_range);
        Driver driver(std::move(scene));
        driver.step(serial, 2);
        const auto crew = find_ids(driver.session);
        EntityId carrier = invalid_entity_id;
        for (const auto& member : driver.session.land_movement()->members())
            if (driver.session.land_movement()->squads()[member.squad].object == transport.entity_id) carrier = member.object;
        const auto jump = [&] {
            driver.order({crew.container}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, invalid_entity_id,
                0xffffffffU, sim::math::Vec3{whole(600), whole(150), {}}});
        };
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {crew.container},
            LandGarrisonPayload{carrier, 0}}));
        driver.step(serial); // The near host starts the fade here. The distant host still requires a walk.
        jump();
        driver.step(serial);
        expect(last_mentions(driver, "locomotor hold"), in_range ? "WLAB-06: fade holds the jump" : "WLAB-06: walk holds the jump");
        for (const auto id : {crew.a, crew.b}) {
            const auto motion = driver.session.land_ability_motion(id).value();
            expect(motion.jump_phase == 0 && motion.locomotor == 0
                && slot_of(driver.session, id, AbilityKind::jet_pack).ready_tick <= driver.session.completed_tick(),
                "WLAB-06: a held member neither starts a jump nor spends its recharge");
        }
        if (!in_range) continue;
        driver.step(serial, 8);
        expect(driver.session.unit_state(carrier).value().contained.size() == 2, "G-05: the refused jump leaves boarding intact");
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {carrier}, LandUnloadPayload{0, true}}));
        driver.step(serial, 8);
        for (const auto id : {crew.a, crew.b})
            expect(driver.session.unit_state(id).has_value() && driver.session.land_ability_motion(id).value().jump_phase == 0,
                "G-07: unloading restores each member without a delayed jump");
        jump();
        driver.step(serial);
        for (const auto id : {crew.a, crew.b})
            expect(driver.session.land_ability_motion(id).value().jump_pending, "WLAB-16: a fresh jump works after unloading");
    }
}

// ---- G2 PR C (#3239): ROCKET_ATTACK, SWAP_WEAPONS and the permanent weapon swap ------------------------------------------

// Member A holds ROCKET_ATTACK and SWAP_WEAPONS and its weapon authors rocket mode No (the stock T4B shape); member B holds
// SWAP_WEAPONS with a single projectile type. A and the enemy member have several projectile types; the enemy member and the
// containers are permanent-swap rows (the container of each side is skipped). The enemy company stands in range of ours.
Scene make_weapon_scene(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_movement_scene(terrain, Fixed::from_ratio(1, 4).value());
    scene.setup.units[1].position = {whole(230), whole(150), {}};
    for (auto& gun : scene.content.combat.profiles)
        if (gun.type_id == member_a) gun.weapons[0].fire_in_rocket_mode = false;
    scene.content.abilities.profiles[0].abilities.push_back(row(AbilityKind::rocket_attack, 0, 0));
    scene.content.abilities.profiles[0].abilities.push_back(row(AbilityKind::swap_weapons, 0, 0));
    scene.content.abilities.profiles[2].abilities.push_back(row(AbilityKind::swap_weapons, 0, 0));
    scene.content.land.weapon_swaps = {{member_a, std::nullopt}, {container_type, std::uint8_t{1}}, {enemy_member, std::uint8_t{1}}};
    return scene;
}

void cloak_orders(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const auto kind : {AbilityKind::stealth, AbilityKind::force_cloak}) {
        auto scene = make_movement_scene(terrain, Fixed::from_ratio(1, 4).value());
        scene.setup.units[1].position = {whole(230), whole(150), {}};
        for (auto& holder : scene.content.abilities.profiles) {
            if (holder.type_id != member_a && holder.type_id != member_b) continue;
            auto cloak = row(kind, 240, 30);
            cloak.gui_activated_ability_name = "Hide";
            holder.abilities = {cloak};
            holder.stealth_detection_frames = 0;
            auto& handler = holder.special.emplace_back();
            handler.kind = SpecialAbilityKind::stealth;
            handler.style = SpecialActivationStyle::user_input;
            handler.name = cloak.gui_activated_ability_name;
        }
        Driver run(scene);
        const auto ids = find_ids(run.session);
        const auto attack = [&] {
            must(run.session.submit({{run.session.completed_tick(), 1, run.sequence++}, {ids.container}, AttackPayload{2}}));
        };
        const auto fired = [&] {
            for (int i = 0; i < 60; ++i) {
                const auto output = take(run.session.step(serial));
                for (const auto& event : output.snapshot->combat_events())
                    if (event.kind == CombatEventKind::weapon_fired && (event.shooter == ids.a || event.shooter == ids.b))
                        return event.shooter;
            }
            return invalid_entity_id;
        };
        attack();
        expect(fired() != invalid_entity_id, "the initial attack reaches the first shot");
        run.order({ids.container}, {kind, AbilityAction::activate});
        run.step(serial);
        expect(!run.diagnostics && run.session.unit_state(ids.container).value().order.kind != OrderKind::attack
            && fired() == invalid_entity_id && run.session.ability_state(ids.a)->stealth_on
            && run.session.ability_state(ids.b)->stealth_on, "WST-03: cloak drops the shared attack through the next reload");
        attack();
        run.order({ids.container}, {kind, AbilityAction::activate});
        run.step(serial);
        expect(run.diagnostics && run.session.unit_state(ids.container).value().order.kind == OrderKind::attack,
            "refusing an already active cloak preserves a fresh attack");
        EntityId revealed = invalid_entity_id;
        for (const auto& event : run.session.snapshot()->combat_events())
            if (event.kind == CombatEventKind::weapon_fired && (event.shooter == ids.a || event.shooter == ids.b))
                revealed = event.shooter;
        if (revealed == invalid_entity_id) revealed = fired();
        expect(revealed != invalid_entity_id && !run.session.ability_state(revealed)->stealth_on
            && slot_of(run.session, revealed, kind).active, "WST-05: a fresh attack reveals its shooter but keeps the timer");
        expect(revealed != invalid_entity_id && instance_of(run.session, revealed).stun_revealed,
            "WST-05: the first shot ends the cloak with the 0.3 s fade");

        Driver moving(std::move(scene));
        must(moving.session.submit({{0, 1, moving.sequence++}, {ids.container}, MovePayload{{whole(500), whole(300), {}}}}));
        moving.step(serial, 3);
        moving.order({ids.container}, {kind, AbilityAction::activate});
        moving.step(serial);
        expect(!moving.diagnostics && moving.session.unit_state(ids.container).value().order.kind == OrderKind::move,
            "WST-03: cloak preserves the current move");
    }
}

void weapon_modes_and_swaps(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    Driver driver(make_weapon_scene(terrain));
    driver.step(serial, 2);
    const auto ids = find_ids(driver.session);
    EntityId enemy_unit = invalid_entity_id;
    for (const auto& instance : driver.session.snapshot()->instances())
        if (instance.type_id == enemy_member) enemy_unit = instance.entity_id;
    const auto projectile = [&](const EntityId unit) { return driver.session.land_ability_motion(unit).value().projectile; };

    // WLAB-71: the permanent swap holds the index at Weapon_Index for a unit that carries it; a team container never does.
    expect(enemy_unit != invalid_entity_id && projectile(enemy_unit) == 1, "WLAB-71: a unit with the permanent swap is held at its Weapon_Index");
    expect(projectile(ids.container) == 0 && projectile(ids.a) == 0 && projectile(ids.b) == 0,
        "WLAB-71: a team container, and a unit that has no permanent swap, keep the first projectile type");

    // WLAB-19: SWAP_WEAPONS toggles A (several projectile types) and does nothing to B (one), and the switch succeeds for both.
    driver.order({ids.container}, AbilityPayload{AbilityKind::swap_weapons, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == 0 && slot_of(driver.session, ids.a, AbilityKind::swap_weapons).active
        && slot_of(driver.session, ids.b, AbilityKind::swap_weapons).active, "WLAB-19: the switch is accepted for every holder");
    expect(projectile(ids.a) == 1 && projectile(ids.b) == 0, "WLAB-19: a type with several projectile types toggles; a type with one does nothing");
    driver.order({ids.container}, AbilityPayload{AbilityKind::swap_weapons, AbilityAction::deactivate});
    driver.step(serial);
    expect(driver.diagnostics == 0 && projectile(ids.a) == 0 && projectile(ids.b) == 0, "WLAB-19: the switch-off toggles back");
    // A unit that carries the permanent swap keeps its value: the next tick holds the index again (DEV-23).
    expect(projectile(enemy_unit) == 1, "WLAB-71: a unit the swap holds is not undone");

    // WLAB-18: the attack-mode gate of the weapon. A's weapon fires only in normal mode; B's fires in both. A shot of each is
    // counted by shooter over a stretch of ticks with the company ordered to attack the enemy company.
    const auto fires = [&](const std::uint64_t ticks) {
        std::pair<std::size_t, std::size_t> count{};
        for (std::uint64_t index = 0; index < ticks; ++index) {
            const auto output = take(driver.session.step(serial));
            for (const auto& event : output.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired) continue;
                if (event.shooter == ids.a) ++count.first;
                if (event.shooter == ids.b) ++count.second;
            }
        }
        return count;
    };
    must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.container}, AttackPayload{2}}));
    const auto normal = fires(90);
    expect(normal.first > 0 && normal.second > 0, "WLAB-18: in normal mode both weapons fire");
    driver.order({ids.container}, AbilityPayload{AbilityKind::rocket_attack, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == 0 && slot_of(driver.session, ids.a, AbilityKind::rocket_attack).active,
        "WLAB-18: ROCKET_ATTACK switches on");
    const auto rocket = fires(90);
    expect(rocket.first == 0 && rocket.second > 0, "WLAB-18: in rocket mode the weapon that authors rocket mode No holds fire");
    driver.order({ids.container}, AbilityPayload{AbilityKind::rocket_attack, AbilityAction::deactivate});
    driver.step(serial);
    const auto back = fires(90);
    expect(back.first > 0 && back.second > 0, "WLAB-18: switching ROCKET_ATTACK off returns the weapon to normal mode");

    // Saved state: the index rides the ability motion record (version 21) and restores byte for byte.
    Driver saved(make_weapon_scene(terrain));
    saved.step(serial, 2);
    saved.order({ids.container}, AbilityPayload{AbilityKind::swap_weapons, AbilityAction::activate});
    saved.step(serial);
    const auto saved_bytes = checkpoint_bytes(saved.session);
    {
        const auto identities = checkpoint::tactical_identities(saved.scene.setup.content_identity);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved_bytes, identities, factory(saved.scene.content), serial));
        expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved_bytes
            && resumed.session.land_ability_motion(ids.a).value().projectile == 1
            && resumed.session.land_ability_motion(enemy_unit).value().projectile == 1,
            "WLAB-19/71: the projectile indices restore byte for byte");
    }

    // A restore checks the index against the unit own type: member B (one projectile type) refuses an index of 1 although the
    // content has a type with several; member A takes it.
    {
        const auto section = take(saved.session.save_land_checkpoint_state());
        const std::map<EntityId, session_detail::LandAbilityMotion> records{
            {ids.a, {0, 0, false, {}, 1}}, {enemy_unit, {0, 0, false, {}, 1}}};
        const auto encode = [](const auto& value) { sim::tactical::checkpoint_detail::Writer out; out(value); return std::move(out.bytes); };
        const auto records_bytes = encode(records);
        const std::uint64_t no_searches = 0;
        // LBS-02/07, LC-66, LC-60: the base shield states, the shield crossings, the bombardment and the bombing run records (none
        // here) follow the motion map, before the search count.
        auto searches_bytes = encode(std::vector<session_detail::LandBaseShield>{});
        const auto crossing_bytes = encode(std::vector<session_detail::LandShieldCrossing>{});
        searches_bytes.insert(searches_bytes.end(), crossing_bytes.begin(), crossing_bytes.end());
        const auto bombard_bytes = encode(std::vector<session_detail::LandBombardment>{});
        searches_bytes.insert(searches_bytes.end(), bombard_bytes.begin(), bombard_bytes.end());
        const auto bombing_bytes = encode(std::vector<session_detail::LandBombingRun>{});
        searches_bytes.insert(searches_bytes.end(), bombing_bytes.begin(), bombing_bytes.end());
        const auto count_bytes = encode(no_searches);
        searches_bytes.insert(searches_bytes.end(), count_bytes.begin(), count_bytes.end());
        const bool layout = section.size() > records_bytes.size() + searches_bytes.size()
            && std::equal(searches_bytes.begin(), searches_bytes.end(), section.end() - static_cast<std::ptrdiff_t>(searches_bytes.size()))
            && std::equal(records_bytes.begin(), records_bytes.end(),
                section.end() - static_cast<std::ptrdiff_t>(searches_bytes.size() + records_bytes.size()));
        expect(layout, "WLAB-19/71: the land section ends with the ability motion map carrying the projectile indices, then the base shield states and crossings and the search count");
        if (layout) {
            const auto with_records = [&](const std::map<EntityId, session_detail::LandAbilityMotion>& changed) {
                Bytes bytes(section.begin(), section.end() - static_cast<std::ptrdiff_t>(searches_bytes.size() + records_bytes.size()));
                const auto replaced = encode(changed);
                bytes.insert(bytes.end(), replaced.begin(), replaced.end());
                bytes.insert(bytes.end(), searches_bytes.begin(), searches_bytes.end());
                return bytes;
            };
            const auto peer_loads = [&](const Bytes& bytes) {
                const auto identities = checkpoint::tactical_identities(saved.scene.setup.content_identity);
                auto peer = take(checkpoint::load_tactical_checkpoint(saved_bytes, identities, factory(saved.scene.content), serial));
                return static_cast<bool>(peer.session.load_land_checkpoint_state(bytes));
            };
            expect(peer_loads(section) && peer_loads(with_records({{ids.a, {0, 0, false, {}, 1}}})),
                "WLAB-19: a restore takes an index of 1 for a unit whose type has several projectile types");
            expect(!peer_loads(with_records({{ids.b, {0, 0, false, {}, 1}}})),
                "WLAB-19: a restore refuses an index of 1 for a unit whose type has one projectile type");
        }
    }

    // Determinism: the same script at 1/2/4/8 workers, and with reversed partitions, ends in one state.
    const auto run = [&](const sim::PartitionExecutor& executor) {
        Driver replay(make_weapon_scene(terrain));
        replay.step(executor, 2);
        replay.order({ids.container}, AbilityPayload{AbilityKind::swap_weapons, AbilityAction::activate});
        replay.step(executor, 3);
        replay.order({ids.container}, AbilityPayload{AbilityKind::rocket_attack, AbilityAction::activate});
        replay.step(executor, 20);
        return std::pair{replay.session.canonical_state_bytes(), checkpoint_bytes(replay.session)};
    };
    const auto base = run(serial);
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(count);
        expect(run(threads) == base, "the weapon abilities end in one state at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(count);
        expect(run(reverse) == base, "the weapon abilities end in one state with reversed partitions at 1/2/4/8 workers");
    }
}

void hunt_orders(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    test_support::ReverseOrderExecutor reverse(4);
    const auto scene = [&](const bool visible, const bool sensitive) {
        auto source = make_scene(terrain);
        source.content.land.ability_effects = make_land_ability_effects();
        source.content.fog = take(skirmish::land_fog_rules(terrain->width(), terrain->height(), terrain->spacing(),
            whole(20), whole(6)));
        SensorProfile eyes;
        eyes.type_id = member_a;
        eyes.reveal_range = visible ? whole(1200) : whole(50);
        source.content.sensors.push_back(eyes);
        source.setup.units[1].position = {whole(520), whole(150), {}};
        for (auto& holder : source.content.abilities.profiles) {
            if (holder.type_id == container_type) continue;
            holder.abilities = {row(AbilityKind::hunt, 0, 0)};
            holder.force_sensitive = sensitive;
            holder.hunt_reveal_range = eyes.reveal_range;
        }
        return source;
    };
    const AbilityPayload on{AbilityKind::hunt, AbilityAction::activate};
    const AbilityPayload off{AbilityKind::hunt, AbilityAction::deactivate};
    {
        auto source = scene(true, false);
        // A second authored mode on one member locks the whole group's activation.
        auto lock = row(AbilityKind::sprint, 0, 0);
        lock.disable_movement = true;
        source.content.abilities.profiles.back().abilities.push_back(lock);
        platform::LiveSession::Options options;
        options.workers = 2;
        options.pacing = platform::LiveSession::Pacing::driven;
        options.land_landing_player = 1;
        auto watched = take(platform::LiveSession::start(source.setup, source.content, options));
        watched->stop();
        options.local_land_player = 1;
        auto live = take(platform::LiveSession::start(source.setup, source.content, options));
        std::vector<EntityId> members;
        for (const auto& [member, root] : live->land_roster()) if (root == 1) members.push_back(member);
        const auto allowed = [&](std::uint64_t tick, bool cancelling) {
            return live->land_hunt_allowed(tick, 1, members, cancelling);
        };
        expect(members.size() == 2 && allowed(0, false) && !allowed(0, true) && !allowed(1, false)
            && !watched->land_hunt_allowed(0, 1, members, false) && !live->land_hunt_allowed(0, 2, members, false)
            && !live->land_hunt_allowed(0, 1, std::span<const EntityId>(members).first(1), false),
            "WLAB-03: exact member list, tick, direction, root and local seat");
        const auto step = [&](std::uint64_t tick, const AbilityPayload& payload) {
            must(live->submit({1, {1}, payload, tick}));
            live->advance_to(tick + 1);
            expect(live->wait_for(tick + 1, std::chrono::seconds(30)), "live Hunt command completed");
        };
        step(0, on);
        step(1, {AbilityKind::sprint, AbilityAction::activate});
        expect(allowed(0, false) && allowed(1, true) && allowed(2, true) && !allowed(2, false),
            "WLAB-02: cancellation bypasses the movement lock and older samples retain their direction");
        step(2, off);
        expect(!allowed(3, false) && !allowed(3, true), "WLAB-07: the lock prevents another activation");
        step(3, {AbilityKind::sprint, AbilityAction::deactivate});
        expect(allowed(4, false) && !allowed(3, false), "the release only reaches the matching snapshot");
        live->stop();
        expect(!live->failure() && live->rejected_orders().empty(), "admitted live Hunt toggles reach the session");
    }
    const auto order = [](const Driver& run, const EntityId id) { return run.session.unit_state(id).value().order; };
    const auto active = [](const Driver& run, const EntityId id) { return slot_of(run.session, id, AbilityKind::hunt).active; };
    {
        auto source = scene(true, false);
        source.setup.units[1].position.x = whole(230);
        Driver normal(std::move(source));
        const auto crew = find_ids(normal.session);
        must(normal.session.submit({{0, 1, normal.sequence++}, {crew.container}, AttackPayload{2}}));
        bool shot = false;
        for (int tick = 0; tick < 60; ++tick) {
            const auto output = take(normal.session.step(serial));
            for (const auto& event : output.snapshot->combat_events())
                if (event.kind == CombatEventKind::weapon_fired && event.shooter == crew.a) shot = true;
        }
        expect(shot && !active(normal, crew.a) && order(normal, crew.container).kind == OrderKind::attack,
            "a Hunt holder can fire a direct attack without switching on Hunt");
    }
    Driver run(scene(true, true));
    const auto ids = find_ids(run.session);
    const auto issue = [&](const auto& payload) {
        must(run.session.submit({{run.session.completed_tick(), 1, run.sequence++}, {ids.container}, payload}));
    };
    EntityId enemy{};
    for (const auto& instance : run.session.snapshot()->instances())
        if (instance.type_id == enemy_member) enemy = instance.entity_id;
    const auto destination = run.session.unit_state(enemy).value().position;
    const auto start = run.session.unit_state(ids.container).value().position;
    issue(AttackPayload{2});
    issue(on);
    run.step(serial);
    const auto patrol = order(run, ids.container);
    expect(!run.diagnostics && active(run, ids.a) && active(run, ids.b) && patrol.kind == OrderKind::attack_move
        && patrol.target == invalid_entity_id && patrol.destination == destination
        && order(run, ids.a) == patrol && order(run, ids.b) == patrol && !run.session.combat_state(ids.a).value().direct,
        "LR11-03/04: Hunt replaces a direct target with one leader point for the entire squad");
    issue(AttackPayload{ids.a});
    run.step(serial);
    expect(active(run, ids.a) && order(run, ids.container) == patrol, "WAB-51: a refused friendly attack preserves Hunt");
    const auto bytes = checkpoint_bytes(run.session);
    auto restored = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(run.scene.setup.content_identity),
        factory(run.scene.content), reverse));
    bool fired = false;
    for (int tick = 0; tick < 140; ++tick) {
        const auto output = take(run.session.step(serial));
        static_cast<void>(take(restored.session.step(reverse)));
        for (const auto& event : output.snapshot->combat_events())
            if (event.kind == CombatEventKind::weapon_fired && (event.shooter == ids.a || event.shooter == ids.b)) fired = true;
    }
    expect(run.session.unit_state(ids.container).value().position.x > start.x && fired && active(run, ids.a),
        "WAB-56: the actual path brings the patrol into ordinary weapon range");
    expect(restored.work.resimulated_ticks == 0 && checkpoint_bytes(restored.session) == checkpoint_bytes(run.session),
        "a mid-patrol checkpoint resumes under reversed partitions with the same orders, targeting and fire");
    const auto replay = take(parse_replay(take(write_replay(run.session.record()))));
    auto playback = take(TacticalSession::from_replay(replay, run.scene.content));
    for (std::uint64_t t = 0; t < replay.final_tick_count; ++t) static_cast<void>(take(playback.step(reverse)));
    expect(playback.canonical_state_bytes() == run.session.canonical_state_bytes(), "Hunt patrols derive from replayed commands");

    issue(StopPayload{});
    run.step(serial);
    expect(!active(run, ids.a) && !active(run, ids.b) && order(run, ids.container).kind == OrderKind::stop,
        "WAB-51: Stop cancels Hunt on both members");
    issue(MovePayload{{whole(100), whole(300), {}}});
    issue(on);
    run.step(serial);
    expect(active(run, ids.a) && order(run, ids.container).kind == OrderKind::move, "WAB-04: Hunt preserves an accepted move");
    issue(AttackPayload{2});
    run.step(serial);
    expect(!active(run, ids.a) && !active(run, ids.b) && order(run, ids.container).kind == OrderKind::attack
        && order(run, ids.a).target == 2, "WAB-51: the player's new target survives Hunt cancellation");
    issue(on);
    issue(MovePayload{{whole(300), whole(300), {}}});
    run.step(serial);
    expect(!active(run, ids.a) && order(run, ids.container).kind == OrderKind::move, "WAB-51: a new move cancels Hunt");

    // Force sensitivity skips the fog-probe draw branch, so an illicit hidden candidate
    // would select its exact coordinates instead of the common no-candidate result.
    const auto hidden_point = [&](const std::int64_t x) {
        auto source = scene(false, true);
        source.setup.units[1].position.x = whole(x);
        Driver hidden(std::move(source));
        hidden.order({ids.container}, on);
        hidden.step(reverse);
        const auto search = order(hidden, ids.container);
        expect(search.kind == OrderKind::attack_move && search.target == invalid_entity_id
            && hidden.session.combat_state(ids.a).value().attack_target == invalid_entity_id,
            "LC-90: no visible target permits exploration without a combat lock");
        hidden.order({ids.container}, off);
        hidden.step(serial, 32);
        expect(!active(hidden, ids.a) && order(hidden, ids.container).kind == OrderKind::stop,
            "WAB-05: explicit switch-off stops exploration across the next service turn");
        return search.destination;
    };
    expect(hidden_point(520) == hidden_point(780), "a hidden enemy's position cannot steer the patrol");
    {
        Driver moving(scene(false, true));
        must(moving.session.submit({{0, 1, moving.sequence++}, {ids.container}, MovePayload{{whole(210), whole(150), {}}}}));
        moving.step(serial);
        moving.order({ids.container}, on);
        moving.step(serial);
        expect(order(moving, ids.container).kind == OrderKind::move, "Hunt waits for the current route to finish");
        moving.step(reverse, 120);
        const auto next = order(moving, ids.container);
        expect(next.kind == OrderKind::attack_move && next.issued_tick > 1 && (next.issued_tick - 1) % 30 == 0,
            "FC-49: the next idle Hunt turn uses the phase of a nonzero activation tick");
    }
    Driver ordinary(scene(true, false));
    ordinary.order({ids.container}, on);
    ordinary.step(serial);
    const auto point = order(ordinary, ids.container).destination;
    expect(point.x > destination.x && point.y > destination.y && point.z == start.z,
        "LR11-05: a non-sensitive holder offsets both axes and keeps its height");
}

// #10864: A has a rocket-only mount plus a normal body. B has only a mount, with an earlier nonweapon slot.
void mounted_weapon_fire(const std::shared_ptr<const LandTerrain>& terrain) {
    auto scene = make_weapon_scene(terrain);
    for (auto& gun : scene.content.combat.profiles) {
        if (gun.type_id != member_a && gun.type_id != member_b) continue;
        auto mount = gun.weapons.front();
        mount.hardpoint = gun.type_id == member_a ? 0U : 1U;
        mount.fire_in_normal_mode = gun.type_id == member_b;
        mount.fire_in_rocket_mode = true;
        mount.cone_width = whole(360);
        mount.cone_height = whole(180);
        if (gun.type_id == member_b) {
            gun.weapons.clear();
            mount.manual_turret_required = true;
            mount.cone_width = whole(20);
            auto& turret = mount.manual_turret.emplace();
            const sim::math::Vec3 x{whole(1), {}, {}}, y{{}, whole(1), {}}, z{{}, {}, whole(1)};
            turret.axes = {sim::math::Vec3{{}, whole(-1), {}}, x, z};
            turret.coordinate_axes = {x, y, z};
            turret.speed = whole(10);
            turret.yaw_extent = whole(180);
            turret.pitch_extent = whole(90);
        }
        gun.weapons.insert(gun.weapons.begin(), mount);
    }
    Driver driver(std::move(scene));
    const sim::InlineExecutor serial;
    driver.step(serial, 2);
    const auto ids = find_ids(driver.session);
    const auto turret_view = [&](const TacticalSession& session) -> std::optional<ManualWeaponView> {
        for (const auto& unit : session.snapshot()->instances()) {
            if (unit.entity_id != ids.b) continue;
            if (unit.durability && unit.durability->hardpoints.empty() && unit.manual_weapons.empty()
                && unit.hardpoint_turrets.size() == 1) return unit.hardpoint_turrets.front();
        }
        return std::nullopt;
    };
    const auto initial = turret_view(driver.session);
    expect(initial && initial->hardpoint == 1 && initial->available && initial->admission_profile
        && initial->admission_profile->hardpoint == 1 && initial->admission_profile->manual_turret_required
        && initial->admission_profile->manual_turret && !initial->admission_profile->requires_manual_target,
        "#10864: a hull without parts publishes its automatic turret and the matching mount profile");
    expect(!take(manual_special_fire_admission(*driver.session.snapshot(), ids.b, 2, false)),
        "#10864: an automatic land turret cannot accept a manual target");
    must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.container}, AttackPayload{2}}));
    const auto firing = [&](bool rocket) {
        bool switched = false, mounted = false;
        for (int tick = 0; tick < 90; ++tick) {
            const auto output = take(driver.session.step(serial));
            bool a = false, b = false;
            for (const auto& event : output.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired) continue;
                if (event.shooter == ids.a) {
                    expect(!a && event.weapon == (rocket ? 0U : object_weapon),
                        "#10864: body and rocket mount never double fire or fire in each other's mode");
                    a = true;
                }
                if (event.shooter == ids.b) {
                    expect(!b && event.weapon == 1, "#10864: mounted-only shooter fires once from its authored slot");
                    b = true;
                }
            }
            switched = switched || a;
            mounted = mounted || b;
        }
        expect(switched && mounted, "#10864: both the mode-switching unit and mounted-only unit fire");
    };
    firing(false);
    driver.order({ids.container}, AbilityPayload{AbilityKind::rocket_attack, AbilityAction::activate});
    driver.step(serial);
    firing(true);
    const auto saved = checkpoint_bytes(driver.session);
    auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
        checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
    expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved,
        "#10864: mounted fire and active Rocket mode restore directly");
    const auto fired = turret_view(driver.session);
    expect(fired && fired->available && fired->target != invalid_entity_id && turret_view(resumed.session) == fired,
        "#10864: direct restore republishes the fired turret's pose, target, availability and profile");
    driver.order({ids.container}, AbilityPayload{AbilityKind::rocket_attack, AbilityAction::deactivate});
    driver.step(serial);
    firing(false);
}

// Grid widths come from content and are absent from checkpoint bytes.
// Check the restored movement data as well as the serialized state.
void check_restored_grid(const TacticalSession& session, EntityId object) {
    const auto* movement = session.land_movement();
    const auto members = movement->members();
    const auto found = std::find_if(members.begin(), members.end(), [object](const auto& member) { return member.object == object; });
    expect(found != members.end() && found->profile.occupation_width == 1
        && movement->squads()[found->squad].occupation_width == 1,
        "restored replacement keeps the original company's member and squad grids");
}

void check_control_restore(const Driver& driver, const char* message, EntityId replacement = invalid_entity_id) {
    const auto saved = checkpoint_bytes(driver.session);
    const sim::InlineExecutor serial;
    const auto loaded = checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(driver.scene.setup.content_identity),
        factory(driver.scene.content), serial);
    if (!loaded) std::cerr << message << ": " << loaded.error().message << '\n';
    expect(loaded && checkpoint_bytes(loaded.value().session) == saved, message);
    if (loaded && replacement != invalid_entity_id) check_restored_grid(loaded.value().session, replacement);
}

// WLAB-83: a unit a conversion blast turned keeps its shield but never recharges it, and loses its maximum hull over its
// die time, a keyed tenth either way each frame, straight from the hull and with no killer.
void land_conversion_decay(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto scene = [&](const std::uint64_t categories) {
        auto setup = make_scene(terrain);
        setup.content.land.ability_effects = make_land_ability_effects();
        setup.content.abilities.profiles.front().abilities = {row(AbilityKind::area_effect_convert, 0, 7)};
        setup.content.land.conversion_blasts[member_a] = {whole(1000), categories};
        setup.content.combat.profiles[1].category_bits = 4;
        auto& enemy = setup.content.durability.profiles[1];
        enemy.max_shields = whole(1000);
        enemy.shield_refresh = whole(50);
        return setup;
    };
    const auto target = [](const Driver& driver) -> EntityId {
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) return unit.entity_id;
        throw std::runtime_error("missing enemy member");
    };
    // A shield below its maximum, then the blast.
    const auto start = [&](Driver& driver) {
        const auto victim = target(driver);
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {victim}, DamagePayload{whole(500)}}));
        driver.step(serial);
        driver.order({1}, {AbilityKind::area_effect_convert, AbilityAction::activate});
        driver.step(serial);
        return victim;
    };
    // The share of one frame at 100000 hull: whole hull over the die time, then over 30 frames.
    const auto share = [](const std::int64_t seconds) { return whole(100000).raw() / seconds / 30; };
    const auto within = [](const std::int64_t loss, const std::int64_t frames, const std::int64_t each) {
        return loss >= frames * (each - each / 10) - frames && loss <= frames * (each + each / 10) + frames;
    };
    // Mara Jade's variant converts infantry only; the Emperor's infantry and vehicles. Both mark the unit alike.
    for (const std::uint64_t categories : {std::uint64_t{4}, std::uint64_t{4 | 8}}) {
        auto setup = scene(categories);
        Driver driver(setup);
        const auto victim = start(driver);
        expect(driver.session.unit_state(victim)->owner == 1, "WLAB-83: the blast turns the unit");
        const auto shields = driver.session.durability_state(victim)->shields;
        const auto hull = driver.session.durability_state(victim)->hull;
        driver.step(serial, 60);
        const auto after = *driver.session.durability_state(victim);
        expect(shields < whole(1000) && after.shields == shields, "WLAB-83: a converted unit's shield never recharges");
        expect(hull < whole(100000) && within(hull.raw() - after.hull.raw(), 60, share(120)),
            "WLAB-83: without an authored time the unit loses its hull over 120 s, a tenth either way per frame");
        check_control_restore(driver, "WLAB-83: the conversion mark restores with the battle");
        auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(driver.session),
            checkpoint::tactical_identities(setup.setup.content_identity), factory(driver.scene.content), serial));
        take(resumed.session.step(serial));
        driver.step(serial);
        expect(resumed.session.durability_state(victim)->hull == driver.session.durability_state(victim)->hull,
            "WLAB-83: a restored battle draws the same decay");
    }
    {
        auto setup = scene(2);
        Driver driver(setup);
        const auto victim = start(driver);
        const auto shields = driver.session.durability_state(victim)->shields;
        driver.step(serial, 60);
        const auto after = *driver.session.durability_state(victim);
        expect(driver.session.unit_state(victim)->owner == 2 && after.hull == whole(100000) && shields < whole(1000)
            && after.shields > shields,
            "WLAB-83: a unit the blast did not turn keeps its hull and recharges its shield");
    }
    {
        auto setup = scene(4);
        setup.content.land.converted_die_seconds[enemy_member] = whole(1);
        Driver driver(setup);
        const auto victim = start(driver);
        std::uint64_t frames = 0;
        while (driver.session.unit_state(victim) && frames < 40) { driver.step(serial); ++frames; }
        expect(!driver.session.unit_state(victim) && frames >= 27 && frames <= 34 && driver.deaths.contains(victim),
            "WLAB-83: an authored die time of 1 s destroys the unit in about 30 frames");
        const auto losses = driver.session.snapshot()->losses();
        expect(std::any_of(losses.begin(), losses.end(), [](const auto& loss) {
            return loss.type == enemy_member && loss.owner == 1 && loss.killer == 0;
        }), "WLAB-83: the decay death credits no player");
    }
    {
        auto setup = scene(4);
        setup.content.land.converted_die_seconds[enemy_member] = {};
        Driver driver(setup);
        const auto victim = start(driver);
        driver.step(serial, 30);
        expect(driver.session.unit_state(victim)->owner == 1 && driver.session.durability_state(victim)->hull == whole(100000),
            "WLAB-83: a die time of 0 turns the unit without decay");
    }
}

void land_conversions(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto scene = [&](AbilityKind kind) {
        auto setup = make_scene(terrain);
        setup.content.land.ability_effects = make_land_ability_effects();
        setup.content.abilities.profiles.front().abilities = {row(kind, 0, 7)};
        return setup;
    };
    const auto target = [](const Driver& driver) -> EntityId {
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) return unit.entity_id;
        throw std::runtime_error("missing enemy member");
    };
    const auto check = [&](Driver& driver, EntityId victim) {
        expect(driver.session.unit_state(victim)->owner == 1 && driver.session.unit_state(2)->owner == 1,
            "the command root and its surviving member transfer together");
        const auto bytes = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(driver.scene.setup.content_identity),
            factory(driver.scene.content), serial));
        expect(checkpoint_bytes(resumed.session) == bytes, "the owner transfer survives direct checkpoint restore");
    };
    {
        auto setup = scene(AbilityKind::area_effect_convert);
        constexpr TypeId station = 18;
        setup.setup.units.back().type_id = station;
        auto& land = setup.content.land;
        land.point_objects = {station};
        land.reinforcement.enabled = land.reinforcement.multiplayer = true;
        land.reinforcement.use_points = false;
        land.reinforcement.base_capacity = 4;
        land.reinforcement.max_ground_forces = 5;
        land.reinforcement.delay_frames = land.reinforcement.unload_frames = 1;
        land.reinforcement.caps = {{1, 4}, {2, 4}};
        auto& company = land.companies.back().company;
        company.container_occupation_width = 1;
        land.companies.back().members.front().locomotion.occupation_width = 1;
        company.population_value = 1;
        company.landing.present = true;
        company.landing.type = "synthetic-transport";
        company.landing.landing_clip_frames = 1;
        company.landing.landing_clip_fps = whole(30);
        StationMenu menu;
        menu.station = station;
        menu.faction = 2;
        BuildOption option;
        option.type = enemy_company;
        option.kind = BuildKind::unit;
        option.queue = BuildQueue::units;
        option.price = whole(100);
        option.build_frames = option.ai_build_frames = 10;
        option.available = true;
        menu.options = {option};
        setup.content.economy.menus = {menu};
        land.conversion_blasts[member_a] = {whole(1000), 4};
        land.conversion_replacements[enemy_member] = member_b;
        setup.content.combat.profiles[1].category_bits = 4;
        Driver driver(setup);
        must(driver.session.submit({{0, 2, 1}, {2}, BuyPayload{enemy_company}}));
        must(driver.session.submit({{20, 2, 2}, {}, ReinforcePayload{enemy_company, {whole(600), whole(450), {}}}}));
        driver.step(serial, 60);
        const auto victim = target(driver);
        check_control_restore(driver, "LR11-14: landed infantry restores before conversion");
        driver.order({1}, {AbilityKind::area_effect_convert, AbilityAction::activate});
        driver.step(serial);
        expect(driver.session.unit_state(victim)->type_id == member_b && driver.session.unit_state(victim)->owner == 1,
            "LR11-14: landed infantry uses the converted type and owner");
        check_control_restore(driver, "LR11-14: converted reinforcement restores with its purchased company", victim);
    }
    {
        auto setup = scene(AbilityKind::force_confuse);
        auto& wave = setup.content.land.confusion[member_a];
        wave.maximum = whole(1000);
        wave.categories = 4;
        wave.duration = 8;
        wave.travel_seconds = Fixed::from_ratio(6, 5).value();
        expect(wave.arrival_delay(whole(1)) == 35 && wave.arrival_delay(Fixed::from_ratio(1, 2).value()) == 17,
            "WLAB-53: a 1.2 second wave reaches half range 17 frames after the cast and full range after 35");
        expect(wave.arrival_delay({}) == 0 && wave.arrival_delay(Fixed::from_ratio(1, 100).value()) == 0,
            "WLAB-53: targets at the origin and inside the first step are reached on the cast frame");
        wave.travel_seconds = Fixed::from_ratio(121, 100).value();
        expect(wave.arrival_delay(whole(1)) == 36 && wave.arrival_delay(Fixed::from_ratio(1, 3).value()) == 12,
            "WLAB-53: fractional travel survives until the wave reaches each target");
        wave.travel_seconds = {};
        setup.content.combat.profiles[1].category_bits = 4;
        Driver driver(setup);
        const auto actor = find_ids(driver.session).a;
        driver.order({1}, {AbilityKind::force_confuse, AbilityAction::activate});
        driver.step(serial);
        expect(driver.session.unit_state(2)->order.kind == OrderKind::move
            && slot_of(driver.session, actor, AbilityKind::force_confuse).ready_tick == 7,
            "WLAB-53: the confused leader moves its squad and the caster recharges");
        const auto heard = cues_of(driver.session, Moment::activated);
        expect(heard.size() == 1 && heard.front().object == actor && heard.front().kind == AbilityKind::force_confuse
            && heard.front().tick + 1 == driver.session.completed_tick(), "WLAB-85: the wave sounds once, on its caster, with the order");
        const auto saved = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(setup.setup.content_identity),
            factory(setup.content), serial));
        expect(checkpoint_bytes(resumed.session) == saved, "WLAB-53: the confused move and remaining lock restore together");
    }
    {
        auto setup = scene(AbilityKind::cable_attack);
        auto& rule = setup.content.land.cables[member_a];
        rule.maximum = whole(1000);
        rule.chance = whole(1);
        rule.targets = {enemy_member};
        rule.drop = rule.pull = 1;
        Driver driver(setup);
        const auto victim = target(driver);
        const auto actor = find_ids(driver.session).a;
        driver.order({1}, {AbilityKind::cable_attack, AbilityAction::activate, victim});
        driver.step(serial);
        expect(slot_of(driver.session, actor, AbilityKind::cable_attack).ready_tick == 7,
            "WLAB-51: preparation starts cable recharge");
        const auto saved = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(setup.setup.content_identity),
            factory(setup.content), serial));
        expect(checkpoint_bytes(resumed.session) == saved, "WLAB-51: the tow persists independently of the switch");
        driver.step(serial, 33);
        const auto locked = checkpoint_bytes(driver.session);
        auto tow = take(checkpoint::load_tactical_checkpoint(locked, checkpoint::tactical_identities(setup.setup.content_identity),
            factory(setup.content), serial));
        expect(checkpoint_bytes(tow.session) == locked, "WLAB-51: the stationary cable lock restores with its release tick");
        const auto move = [&] {
            must(driver.session.submit({{driver.session.completed_tick(), 2, driver.sequence++}, {2},
                MovePayload{{whole(900), whole(780), {}}}}));
            driver.step(serial);
        };
        move();
        expect(driver.session.unit_state(2)->order.kind != OrderKind::move,
            "WLAB-51: the stationary target is immobilised after the pull");
        driver.step(serial, 68);
        move();
        expect(driver.session.unit_state(2)->order.kind == OrderKind::move,
            "WLAB-51: the target accepts movement again after the recovery window");
    }
    {
        auto setup = scene(AbilityKind::tactical_bribe);
        setup.content.land.bribes[member_a] = {{}, whole(1000)};
        setup.content.land.bribe_prices[enemy_company] = whole(600);
        Driver driver(setup);
        const auto victim = target(driver);
        const auto actor = find_ids(driver.session).a;
        const auto before = driver.session.ledgers().front().credits;
        driver.order({1}, {AbilityKind::tactical_bribe, AbilityAction::activate, victim});
        driver.step(serial);
        expect(driver.session.ledgers().front().credits.raw() == before.raw() - whole(600).raw()
            && slot_of(driver.session, actor, AbilityKind::tactical_bribe).ready_tick == 7,
            "WLAB-69: pay the container price once and start recharge on success");
        const auto paid = cues_of(driver.session, Moment::succeeded);
        expect(paid.size() == 1 && paid.front().object == actor && paid.front().target == victim && paid.front().holder == member_a
            && paid.front().owner == 1 && (paid.front().visible_to & 1U) != 0 && cues_of(driver.session, Moment::refused).empty(),
            "WLAB-85: a paid bribe sounds once on the caster");
        check(driver, victim);
        setup.content.land.bribe_prices[enemy_company] = whole(1001);
        Driver poor(setup);
        poor.order({1}, {AbilityKind::tactical_bribe, AbilityAction::activate, victim});
        poor.step(serial);
        expect(poor.session.unit_state(victim)->owner == 2 && poor.session.ledgers().front().credits == before
            && slot_of(poor.session, actor, AbilityKind::tactical_bribe).ready_tick == 0,
            "WLAB-69: insufficient funds spend neither credits nor recharge");
        const auto refused = cues_of(poor.session, Moment::refused);
        expect(refused.size() == 1 && refused.front().object == actor && cues_of(poor.session, Moment::succeeded).empty(),
            "WLAB-85: a bribe the player cannot pay gives the refusal");
        expect(poor.diagnostics == 0 && slot_of(poor.session, actor, AbilityKind::tactical_bribe).target == victim,
            "WLAB-69: the bribe without credits is accepted and stands");
        // The standing order asks again on every tick, without a new click.
        poor.step(serial, 3);
        expect(cues_of(poor.session, Moment::refused).size() == 4, "WLAB-69: every retry requests the fail sound once");
        const auto standing = checkpoint_bytes(poor.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(standing, checkpoint::tactical_identities(setup.setup.content_identity),
            factory(setup.content), serial));
        expect(checkpoint_bytes(resumed.session) == standing
            && slot_of(resumed.session, actor, AbilityKind::tactical_bribe).target == victim,
            "WLAB-69: the standing bribe survives a save");
        poor.step(serial, land_cue_services + 1);
        const auto left = poor.session.snapshot()->land_cues();
        expect(left.size() == land_cue_services && left.back().tick + 1 == poor.session.completed_tick()
            && left.front().tick + land_cue_services == poor.session.completed_tick(), "WLAB-85: old cues leave the list");
        // Another order takes its place.
        must(poor.session.submit({{poor.session.completed_tick(), 1, poor.sequence++}, {1}, StopPayload{}}));
        poor.step(serial);
        expect(slot_of(poor.session, actor, AbilityKind::tactical_bribe).target == invalid_entity_id
            && poor.session.snapshot()->land_cues().back().tick + 1 < poor.session.completed_tick(),
            "WLAB-69: a new order ends the standing bribe and its fail sound");
        // The credits arrive: the standing order goes through on its own, and sounds once.
        poor.order({1}, {AbilityKind::tactical_bribe, AbilityAction::activate, victim});
        poor.step(serial, 2);
        auto& accounts = checkpoint_detail::Access::state_for_testing(poor.session).ledgers;
        for (auto& account : accounts) if (account.player == 1) account.credits = whole(1500);
        poor.step(serial, 2);
        const auto bought = cues_of(poor.session, Moment::succeeded);
        expect(bought.size() == 1 && bought.front().object == actor && bought.front().target == victim
            && poor.session.ledgers().front().credits == whole(499)
            && slot_of(poor.session, actor, AbilityKind::tactical_bribe).target == invalid_entity_id,
            "WLAB-69: the standing bribe is paid once, without a new order, when the credits are there");
        check(poor, victim);
    }
    {
        auto setup = scene(AbilityKind::area_effect_convert);
        setup.content.land.conversion_blasts[member_a] = {whole(1000), 4};
        setup.content.combat.profiles[1].category_bits = 4;
        Driver driver(setup);
        const auto victim = target(driver);
        driver.order({1}, {AbilityKind::area_effect_convert, AbilityAction::activate});
        driver.step(serial);
        expect(slot_of(driver.session, find_ids(driver.session).a, AbilityKind::area_effect_convert).ready_tick == 7,
            "LR11-14: conversion consumes the caster's recharge");
        check(driver, victim);
        units::LandGarrisonData entrant, host;
        entrant.entrant = true; entrant.categories = {"Infantry"}; entrant.value = 1;
        host.host = true; host.categories = entrant.categories; host.slots = 1; host.radius = whole(100); host.exit_distance = whole(30);
        setup.content.land.garrisons = {{member_a, host}, {enemy_company, entrant}};
        setup.setup.units.back().position = {whole(210), whole(150), {}};
        setup.content.land.conversion_replacements[enemy_member] = member_b;
        Driver resident(setup);
        resident.order({1}, {AbilityKind::area_effect_convert, AbilityAction::activate});
        resident.step(serial);
        expect(resident.session.unit_state(victim)->type_id == member_b, "LR11-14: conversion replaces the entrant body");
        must(resident.session.submit({{resident.session.completed_tick(), 1, resident.sequence++}, {2},
            LandGarrisonPayload{find_ids(resident.session).a, 0}}));
        resident.step(serial, 10);
        expect(!resident.session.unit_state(2), "LR11-14: converted infantry enters the allied host");
        check_control_restore(resident, "LR11-14: hidden converted infantry retains its original company");

        setup.content.land.conversion_blasts[member_a].categories = 2;
        Driver filtered(setup);
        filtered.order({1}, {AbilityKind::area_effect_convert, AbilityAction::activate});
        filtered.step(serial);
        expect(filtered.session.unit_state(victim)->owner == 2, "LR11-14: an excluded category keeps its owner");
    }
    {
        auto setup = make_scene(terrain);
        setup.content.land.ability_effects = make_land_ability_effects();
        setup.content.land.hacks[container_type] = {member_a, 3, whole(1), whole(1000), {enemy_member}};
        Driver driver(setup);
        const auto victim = target(driver);
        driver.order({1}, {AbilityKind::targeted_hack, AbilityAction::activate, victim});
        driver.step(serial, 3);
        expect(driver.session.unit_state(victim)->owner == 2
            && slot_of(driver.session, 1, AbilityKind::targeted_hack).ready_tick == hack_rech,
            "WLAB-67: the container recharges while the individual hacker animates");
        const auto shown = driver.session.snapshot()->land_beams();
        expect(shown.size() == 1 && shown.front().caster == find_ids(driver.session).a && shown.front().victim == victim
            && shown.front().kind == AbilityKind::targeted_hack && shown.front().holder == container_type
            && shown.front().started == shown.front().cast && shown.front().finish == shown.front().cast + 3
            && checkpoint_detail::Access::state_for_testing(driver.session).land->held_by_attack(shown.front().caster),
            "WLAB-67, WLAB-87: the hacker stands and its lightning runs from the order to the end of the clip");
        const auto pending = checkpoint_bytes(driver.session);
        auto hack = take(checkpoint::load_tactical_checkpoint(pending, checkpoint::tactical_identities(setup.setup.content_identity),
            factory(setup.content), serial));
        expect(checkpoint_bytes(hack.session) == pending, "WLAB-67: pending hack restores before ownership changes");
        static_cast<void>(take(hack.session.step(serial)));
        expect(hack.session.unit_state(victim)->owner == 1, "WLAB-67: restored hack completes at the original deadline");
        driver.step(serial);
        check(driver, victim);
        expect(driver.session.snapshot()->land_beams().empty(), "WLAB-87: the hack's lightning ends with its clip");
    }
}

// #12465, #12466: every ability that takes a unit over hands on its population share (LC-48) and tests the old owner's
// defeat (WLAB-67/69), in the same way as a loss.
void takeover_bookkeeping(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    constexpr TypeId clone = 17, station = 18;
    constexpr std::uint32_t animation = 3;
    const auto name = [](const AbilityKind kind, const char* text) {
        return std::to_string(static_cast<unsigned>(kind)) + ": " + text;
    };
    const auto scene = [&](const AbilityKind kind) {
        auto result = make_scene(terrain);
        auto& content = result.content;
        auto& land = content.land;
        land.ability_effects = make_land_ability_effects();
        if (kind != AbilityKind::targeted_hack) content.abilities.profiles.front().abilities = {row(kind, 0, 7)};
        land.bribes[member_a] = {{}, whole(1000)};
        land.bribe_prices[enemy_company] = whole(600);
        land.hacks[container_type] = {member_a, animation, whole(1), whole(1000), {enemy_member}};
        land.conversion_blasts[member_a] = {whole(560), 4};
        content.combat.profiles[1].category_bits = 4;
        land.vehicle_thieves[member_a] = {{}, whole(1000), whole(1), {enemy_member}};
        land.captured_vehicles[enemy_member] = clone;
        content.abilities.profiles.push_back(profile(clone, {row(AbilityKind::eject_vehicle_thief, 0, 3)}));
        auto health = content.durability.profiles[1];
        health.type_id = clone;
        content.durability.profiles.push_back(health);
        auto gun = content.combat.profiles[1];
        gun.type_id = clone;
        content.combat.profiles.push_back(gun);
        return result;
    };
    const auto body = [](const Driver& driver) -> EntityId {
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) return unit.entity_id;
        return invalid_entity_id;
    };
    const auto take_over = [&](Driver& driver, const AbilityKind kind, const EntityId victim) {
        AbilityPayload use{kind, AbilityAction::activate};
        if (kind != AbilityKind::area_effect_convert) use.target = victim;
        driver.order({1}, use);
        driver.step(serial, kind == AbilityKind::targeted_hack ? animation + 1 : 1);
        const auto taken = driver.session.unit_state(victim);
        expect(taken && taken->owner == 1, name(kind, "setup: the unit changes sides").c_str());
    };
    const auto kinds = {AbilityKind::tactical_bribe, AbilityKind::area_effect_convert, AbilityKind::targeted_hack,
        AbilityKind::capture_vehicle};
    for (const auto kind : kinds) for (const bool unloading : {false, true}) {
        auto setup = scene(kind);
        setup.setup.units.back().type_id = station;
        auto& land = setup.content.land;
        land.point_objects = {station};
        auto& rules = land.reinforcement;
        rules.enabled = rules.multiplayer = true;
        rules.use_points = false;
        rules.base_capacity = 4;
        rules.max_ground_forces = 5;
        rules.delay_frames = 1;
        rules.unload_frames = unloading ? 30 : 1;
        rules.caps = {{1, 4}, {2, 4}};
        auto& company = land.companies.back().company;
        company.population_value = 2;
        company.landing.present = true;
        company.landing.type = "synthetic-transport";
        company.landing.landing_clip_frames = 1;
        company.landing.landing_clip_fps = whole(30);
        StationMenu menu;
        menu.station = station;
        menu.faction = 2;
        BuildOption option;
        option.type = enemy_company;
        option.kind = BuildKind::unit;
        option.queue = BuildQueue::units;
        option.price = whole(100);
        option.build_frames = option.ai_build_frames = 10;
        option.available = true;
        menu.options = {option};
        setup.content.economy.menus = {menu};
        Driver driver(setup);
        must(driver.session.submit({{0, 2, 1}, {2}, BuyPayload{enemy_company}}));
        must(driver.session.submit({{20, 2, 2}, {}, ReinforcePayload{enemy_company, {whole(600), whole(450), {}}}}));
        if (unloading) for (int i = 0; i < 60 && body(driver) == invalid_entity_id; ++i) driver.step(serial);
        else driver.step(serial, 60);
        const auto victim = body(driver);
        expect(driver.session.land_reinforcement_room(1) == 4 && driver.session.land_reinforcement_room(2) == 2,
            name(kind, "setup: the landed company costs its owner 2").c_str());
        take_over(driver, kind, victim);
        if (unloading) driver.step(serial, 60);
        expect(driver.session.land_reinforcement_room(1) == 2 && driver.session.land_reinforcement_room(2) == 4,
            name(kind, unloading ? "#12465: a company taken over while it unloads counts for its new owner"
                : "#12465: a company taken over counts for its new owner").c_str());
        const auto saved = checkpoint_bytes(driver.session);
        const auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(setup.setup.content_identity), factory(setup.content), serial));
        expect(checkpoint_bytes(resumed.session) == saved && resumed.session.land_reinforcement_room(1) == 2
            && resumed.session.land_reinforcement_room(2) == 4, name(kind, "#12465: a save keeps the new count").c_str());
    }
    for (const auto condition : {VictoryCondition::all_enemy_units_destroyed, VictoryCondition::enemy_base_components_destroyed})
        for (const auto kind : kinds) for (const bool last : {true, false}) {
            auto setup = scene(kind);
            // The wrapper and its body both count, so the old owner is tested between the two as well.
            std::vector<TypeId> types{container_type, enemy_company, member_a, member_b, enemy_member, clone};
            std::sort(types.begin(), types.end());
            auto& victory = setup.content.victory;
            victory.condition = condition;
            (condition == VictoryCondition::all_enemy_units_destroyed ? victory.relevant_types : victory.starbase_types) = types;
            victory.contenders = victory.controlled_players = victory.installed_players = {1, 2};
            auto& first = setup.setup.units.back();
            first.position = {whole(450), whole(150), {}};
            if (!last) {
                auto other = first;
                other.entity_id = 3;
                other.position = {whole(800), whole(700), {}};
                setup.setup.units.push_back(other);
            }
            Driver driver(setup);
            driver.step(serial);
            const auto victim = body(driver);
            take_over(driver, kind, victim);
            const auto outcome = driver.session.outcome();
            if (!last) {
                expect(!outcome, name(kind, "#12466: the battle goes on while the old owner has units left").c_str());
                continue;
            }
            Driver killed(setup);
            killed.step(serial);
            must(killed.session.submit({{killed.session.completed_tick(), 2, 1}, {body(killed)}, DamagePayload{whole(200000)}}));
            killed.step(serial);
            const auto lost = killed.session.outcome();
            expect(lost && lost->winner == 1, name(kind, "setup: destroying the last unit ends the battle").c_str());
            expect(outcome && lost && outcome->winner == lost->winner && outcome->condition == lost->condition
                && outcome->end_tick - outcome->decided_tick == lost->end_tick - lost->decided_tick,
                name(kind, "#12466: taking over the last unit ends the battle like destroying it").c_str());
            if (kind != AbilityKind::capture_vehicle) check_control_restore(driver, "#12466: the decided battle restores");
        }
}

void payload_contracts(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    using K = AbilityKind;
    const auto half = Fixed::from_ratio(1, 2).value();
    auto protection = row(K::sprint, 10, 0);
    protection.list_entry = 0;
    protection.modifiers.take_damage = half;
    {
        auto scene = make_scene(terrain);
        auto& attack = scene.content.land.spawn_attacks[member_a];
        attack.object = enemy_company;
        attack.max_range = whole(1400);
        attack.radius = attack.trigger_radius = whole(100);
        attack.damage = whole(31);
        attack.delay = 1;
        attack.interval = 20;
        Driver driver(std::move(scene));
        auto& state = checkpoint_detail::Access::state_for_testing(driver.session);
        EntityId target{};
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) target = unit.entity_id;
        state.land->combat_state.targets.at(1).first = target;
        const auto count = driver.session.snapshot()->instances().size();
        driver.step(serial, 2);
        expect(driver.session.snapshot()->instances().size() > count, "special attack creates its delayed body");
        driver.step(serial);
        expect(driver.session.durability_state(target)->hull == whole(99969), "spawned body detonates in trigger range");
        expect(std::any_of(state.land->ongoing_effects.begin(), state.land->ongoing_effects.end(), [](const auto& item) {
            return std::holds_alternative<session_detail::LandSpawnClock>(item);
        }), "automatic attack retains its recharge");
    }
    {
        auto scene = make_scene(terrain);
        auto& attack = scene.content.land.spawn_attacks[member_a];
        attack.object = enemy_company;
        attack.max_range = whole(1400);
        attack.radius = attack.trigger_radius = whole(100);
        attack.damage = whole(31);
        attack.delay = 2;
        attack.interval = 3;
        // A scripted hit for hull + shields leaves hull behind at this shield factor.
        auto& health = scene.content.durability.profiles.back();
        health.max_shields = whole(100);
        health.shield_armor_type = 0;
        scene.content.durability.damage->default_damage_type = 0;
        scene.content.durability.damage->armor_mods = {half};
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        auto& land = *checkpoint_detail::Access::state_for_testing(driver.session).land;
        EntityId target{};
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) target = unit.entity_id;
        expect(driver.session.durability_state(ids.b)->shields == whole(100), "WLAB-63: spawn starts shielded");
        // A live spawn remains out of trigger range after its carrier has recharged.
        land.ongoing_effects.emplace_back(session_detail::LandCharge{1, member_a, ids.b, {},
            session_detail::ChargeTrigger::proximity, 0, 0, 0, whole(1), K::none, ids.a});
        const auto orders = [&] {
            land.combat_state.targets.at(1).first = target;
            driver.step(serial);
        };
        const auto pending = [&] {
            return std::any_of(land.ongoing_effects.begin(), land.ongoing_effects.end(), [](const auto& item) {
                const auto* charge = std::get_if<session_detail::LandCharge>(&item);
                return charge && charge->kind == K::none && !charge->host;
            });
        };
        orders();
        expect(!pending(), "WLAB-63: a live spawn blocks another release even with recharge spent");
        for (auto& item : land.ongoing_effects)
            if (auto* charge = std::get_if<session_detail::LandCharge>(&item); charge && charge->host == ids.b)
                charge->radius = whole(1400);
        orders();
        expect(!driver.session.unit_state(ids.b), "WLAB-63: trigger destroys the live spawn despite a weak shield damage factor");
        driver.step(serial, logical_frames_per_second - 2);
        orders();
        expect(!pending(), "WLAB-63: the frame before one second is too early");
        orders();
        expect(pending(), "WLAB-63: one second after explosion admits another release");
    }
    {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto ability = row(K::self_destruct, 2, 0);
        ability.unresolved_spawn = "";
        ability.land_payload.emplace();
        scene.content.abilities.profiles.front().abilities = {protection, ability};
        scene.content.combat.profiles.front().redirect_damage_to_teammates = true;
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        driver.order({ids.container}, {K::sprint, AbilityAction::activate});
        driver.step(serial);
        driver.order({ids.container}, {K::self_destruct, AbilityAction::activate});
        driver.step(serial, 2);
        expect(driver.session.unit_state(ids.a).has_value(), "LR11-09: absent blast retains the countdown");
        expect(driver.session.land_ability_inputs(ids.a)->take_damage == half, "LR11-09: carrier takes half damage");
        driver.step(serial);
        expect(!driver.session.unit_state(ids.a), "LR11-09: expiration destroys a protected redirecting carrier");
        expect(driver.session.durability_state(ids.b)->hull == whole(100000),
            "LR11-09: the carrier's death does not damage its teammate");
    }
    for (const auto kind : {K::self_destruct, K::untargeted_sticky_bomb, K::sticky_bomb, K::place_remote_bomb,
             K::radioactive_contaminate, K::summon, K::deploy_troopers}) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto ability = row(kind, kind == K::self_destruct ? 2 : 0, 30);
        auto& payload = ability.land_payload.emplace();
        payload.object = enemy_company;
        payload.radius = whole(1400);
        payload.damage = whole(77);
        payload.trigger_radius = whole(20);
        payload.max_range = whole(1400);
        payload.limit = 1;
        payload.delay = 1;
        payload.interval = 2;
        payload.fuse = kind == K::radioactive_contaminate ? 4 : 0;
        if (kind == K::self_destruct || kind == K::untargeted_sticky_bomb) {
            auto& spawn = ability.spawned.emplace();
            spawn.type = payload.object;
            spawn.blast.damage = payload.damage;
            spawn.blast.radius = payload.radius;
            spawn.blast.max_delay = {}; // WAD-17: every stock blast sets it
        }
        auto& rows = scene.content.abilities.profiles.front().abilities;
        rows = {ability};
        if (kind == K::place_remote_bomb) rows.push_back(row(K::detonate_remote_bomb, 0, 0));
        if (kind == K::summon) scene.content.abilities.profiles.insert(
            scene.content.abilities.profiles.end() - 1, profile(enemy_member, {protection}));
        // WLAB-41 is a handler rule. Both members must pass the WLAB-06 gate to exercise it.
        if (kind == K::sticky_bomb) scene.content.abilities.profiles.back().abilities = {ability};
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        EntityId enemy{};
        AbilityPayload command{kind, AbilityAction::activate};
        for (const auto& unit : driver.session.snapshot()->instances()) if (unit.type_id == enemy_member) {
            enemy = unit.entity_id;
            if (kind == K::sticky_bomb || kind == K::place_remote_bomb || kind == K::summon) command.target = enemy;
            else if (ability_kind_flags(kind).targeted) command.position = driver.session.unit_state(enemy)->position;
        }
        if (kind == K::summon) {
            must(driver.session.submit({{driver.session.completed_tick(), 2, driver.sequence++}, {2},
                AbilityPayload{K::sprint, AbilityAction::activate}}));
            driver.step(serial);
            expect(driver.session.land_ability_inputs(enemy)->take_damage == half, "WLAB-62: victim takes half damage");
        }
        const auto victim_position = driver.session.unit_state(enemy)->position;
        const auto count = driver.session.snapshot()->instances().size();
        driver.order({ids.container}, command);
        driver.step(serial);
        expect(driver.diagnostics == 0, "a correctly targeted payload switches on its physical holder");
        if (kind == K::sticky_bomb) {
            const auto& effects = checkpoint_detail::Access::state_for_testing(driver.session).land->ongoing_effects;
            expect(std::count_if(effects.begin(), effects.end(), [](const auto& item) {
                const auto* charge = std::get_if<session_detail::LandCharge>(&item);
                return charge && charge->kind == K::sticky_bomb;
            }) == 1 && slot_of(driver.session, ids.b, kind).ready_tick == 0,
                "WLAB-41: the second ready holder succeeds without another charge or cooldown");
            driver.order({ids.container}, command);
            driver.step(serial);
            expect(driver.diagnostics == 1 && last_mentions(driver, "recharging"),
                "WLAB-06: the original thrower remains subject to recharge before handler admission");
        }
        const auto started = cues_of(driver.session, Moment::activated);
        const bool sounds = kind == K::sticky_bomb || kind == K::radioactive_contaminate;
        expect(started.size() == (sounds ? 1U : 0U) && (!sounds || started.front().object == ids.a),
            "WLAB-85: a grenade and a spray sound on the caster with the order, and a second thrower adds nothing");
        auto slot = slot_of(driver.session, ids.a, kind);
        expect(kind == K::self_destruct ? slot.active : !slot.active && slot.ready_tick == (kind == K::summon ? 31U : 30U),
            "payload starts the authored countdown or cooldown");
        if (kind == K::summon) {
            expect(!driver.session.unit_state(enemy), "WLAB-62: the victim is consumed before the delayed release");
            const auto& effects = checkpoint_detail::Access::state_for_testing(driver.session).land->ongoing_effects;
            expect(std::any_of(effects.begin(), effects.end(), [&](const auto& item) {
                const auto* release = std::get_if<session_detail::LandCharge>(&item);
                return release && release->kind == K::summon && !release->host && release->point == victim_position;
            }), "WLAB-62: pending summon keeps the consumed target's location");
        }
        if (kind == K::place_remote_bomb) {
            driver.step(serial);
            expect(driver.session.durability_state(enemy)->hull == whole(100000), "remote charge waits for command");
            driver.order({ids.container}, {K::detonate_remote_bomb, AbilityAction::activate});
        }
        if (kind == K::radioactive_contaminate) {
            expect(cues_of(driver.session, Moment::contaminated).empty() && driver.session.snapshot()->land_runs().empty(),
                "WLAB-85: the contamination is not there before its delay");
            driver.step(serial);
            const auto runs = driver.session.snapshot()->land_runs();
            expect(runs.size() == 1 && runs.front().caster == ids.a && runs.front().kind == kind && runs.front().holder == member_a
                && runs.front().started + 1 == driver.session.completed_tick(), "WLAB-85: the spray runs from the contamination on");
        }
        driver.step(serial, kind == K::radioactive_contaminate ? 3 : 4);
        if (kind == K::radioactive_contaminate) {
            const auto appeared = cues_of(driver.session, Moment::contaminated);
            expect(appeared.size() == 1 && appeared.front().caster == ids.a && appeared.front().object == invalid_entity_id
                && appeared.front().type == enemy_company && appeared.front().owner == 1 && appeared.front().position == victim_position
                && (appeared.front().visible_to & 1U) != 0, "WLAB-85: the contamination sounds once, at its point, however often it hurts");
        }
        const auto arrived = cues_of(driver.session, Moment::summoned);
        expect(arrived.size() == (kind == K::summon ? 1U : 0U), "WLAB-85: only a summoned creature has the arrival cue");
        if (!arrived.empty()) expect(arrived.front().caster == ids.a && arrived.front().type == enemy_member
            && driver.session.unit_state(arrived.front().object)->owner == 1, "WLAB-85: the creature itself sounds, not its command wrapper");
        if (kind == K::summon || kind == K::deploy_troopers) {
            const auto released = [&] {
                for (const auto& body : driver.session.snapshot()->instances())
                    if (body.owner == 1 && body.type_id == enemy_member) return body.entity_id;
                return invalid_entity_id;
            };
            const auto first = released();
            expect(first != invalid_entity_id, "company release creates a squad for the caster");
            if (kind == K::deploy_troopers && first) {
                expect(driver.session.snapshot()->instances().size() > count, "deployment adds a team");
                driver.step(serial, 26);
                driver.order({ids.container}, command);
                driver.step(serial);
                expect(driver.diagnostics == 1, "LR11-06: one live team fills a cap of one after recharge");
                must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {first},
                    DamagePayload{driver.session.durability_state(first)->hull}}));
                driver.step(serial);
                expect(!released(), "LR11-06: wiping the team removes its member");
                driver.order({ids.container}, command);
                driver.step(serial, 2);
                expect(released() && released() != first && driver.diagnostics == 1,
                    "LR11-06: losing the tracked team frees a concurrent deployment slot");
            }
        } else {
            expect(driver.session.durability_state(enemy)->hull == whole(kind == K::radioactive_contaminate ? 99846 : 99923),
                "a placed blast or timed spray reaches the hostile body");
            if (kind == K::self_destruct) expect(!driver.session.unit_state(ids.a), "self destruct removes its carrier");
        }
    }
}

// WLAB-70, WHZ-61: a team lays one set of mines. Each is a body with one point of health that can be shot, and its death makes
// the blast, whether an enemy came near or a shot hit it.
void land_mines(const std::shared_ptr<const LandTerrain>& terrain) {
    constexpr TypeId mine_type = 17;
    constexpr std::uint32_t count = 6, delay = 90, recharge = 300;
    const sim::InlineExecutor serial;
    using K = AbilityKind;
    const auto mine_scene = [&](const std::int64_t scatter, const bool armed_enemy) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        for (auto& gun : scene.content.combat.profiles)
            if (gun.type_id != enemy_member || !armed_enemy) gun.weapons.clear();
        DurabilityProfile health;
        health.type_id = mine_type; health.max_hull = whole(1); health.allow_diminishing_firepower = false;
        scene.content.durability.profiles.push_back(health);
        CombatProfile body;
        body.type_id = mine_type; body.living_projectile_collision = true;
        body.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
        ShotProfile blast;
        blast.speed = whole(6); blast.damage_type = 0;
        blast.blast.damage = whole(20); blast.blast.radius = whole(30); blast.blast.max_delay = {};
        body.death_projectiles.push_back(blast);
        scene.content.combat.profiles.push_back(body);
        auto ability = row(K::proximity_mines, 0, recharge);
        auto& payload = ability.land_payload.emplace();
        payload.object = mine_type;
        payload.max_range = whole(1400); payload.trigger_radius = whole(30);
        payload.count = count; payload.delay = delay;
        payload.scatter = whole(50);
        for (auto& held : scene.content.abilities.profiles) held.abilities = {ability};
        for (auto& held : scene.content.abilities.profiles)
            if (held.type_id == container_type) held.abilities.front().land_payload->scatter = whole(scatter);
        return scene;
    };
    const auto of_type = [](const TacticalSession& session, const TypeId type) {
        std::vector<TacticalInstance> result;
        for (const auto& unit : session.snapshot()->instances()) if (unit.type_id == type) result.push_back(unit);
        return result;
    };
    const auto lay = [&](Driver& driver, const sim::math::Vec3 point, const sim::PartitionExecutor& executor) {
        AbilityPayload order{K::proximity_mines, AbilityAction::activate};
        order.position = point;
        driver.order({find_ids(driver.session).container}, order);
        driver.step(executor);
    };
    {
        Driver driver(mine_scene(60, false));
        const auto ids = find_ids(driver.session);
        const sim::math::Vec3 marker{whole(300), whole(300), {}};
        lay(driver, marker, serial);
        const auto mines = of_type(driver.session, mine_type);
        expect(driver.diagnostics == 0 && mines.size() == count, "WLAB-70: a team of two lays one set of six mines");
        std::set<std::pair<std::int64_t, std::int64_t>> places;
        std::int64_t widest = 0;
        bool near = true, sound = true;
        for (const auto& mine : mines) {
            const auto at = driver.session.unit_state(mine.entity_id)->position;
            const auto x = (at.x.raw() - marker.x.raw()) / Fixed::scale, y = (at.y.raw() - marker.y.raw()) / Fixed::scale;
            places.emplace(at.x.raw(), at.y.raw());
            near = near && x * x + y * y <= 60 * 60;
            widest = std::max(widest, x * x + y * y);
            const auto hull = driver.session.durability_state(mine.entity_id);
            sound = sound && mine.owner == 1 && hull && hull->hull == whole(1)
                && at.z == terrain->height_at(at.x, at.y).value_or(whole(-1));
        }
        expect(places.size() == count && near && widest > 15 * 15, "WLAB-70: the mines are scattered around the marker, not on it");
        expect(sound, "WLAB-70: each mine stands on the ground, belongs to the player and has its own health");
        expect(slot_of(driver.session, ids.a, K::proximity_mines).ready_tick == recharge
            && slot_of(driver.session, ids.b, K::proximity_mines).ready_tick == recharge,
            "WLAB-70: every member of the team recharges");
        const auto saved = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved, "laid mines restore directly");
        lay(driver, marker, serial);
        expect(driver.diagnostics == 1 && of_type(driver.session, mine_type).size() == count, "WLAB-06: no second set while it recharges");
        driver.step(serial, delay + 20);
        expect(of_type(driver.session, mine_type).size() == count, "WLAB-70: mines do not go off by themselves");
    }
    {
        // The player's own team stands on the mines.
        Driver driver(mine_scene(0, false));
        lay(driver, driver.session.unit_state(find_ids(driver.session).a)->position, serial);
        driver.step(serial, delay + 20);
        expect(of_type(driver.session, mine_type).size() == count, "WHZ-61: a mine spares its own side");
    }
    const auto trigger = [&](const sim::PartitionExecutor& executor, const std::int64_t distance) {
        Driver driver(mine_scene(0, false));
        const auto enemy = of_type(driver.session, enemy_member).front().entity_id;
        auto point = driver.session.unit_state(enemy)->position;
        point.x = Fixed::from_raw(point.x.raw() + distance * Fixed::scale);
        lay(driver, point, executor);
        // Laid on frame 0, so armed on frame 91. The first look after that is on frame 95.
        while (driver.session.completed_tick() < 95) driver.step(executor);
        expect(of_type(driver.session, mine_type).size() == count && driver.session.durability_state(enemy)->hull == whole(100000),
            "WHZ-61: a mine waits until it is armed and looks every fifth frame");
        driver.step(executor);
        const bool gone = of_type(driver.session, mine_type).empty();
        driver.step(executor, 5);
        return std::tuple{gone, driver.session.durability_state(enemy)->hull, driver.session.projectiles().size(),
            driver.session.canonical_state_bytes()};
    };
    // The blast drifts along its facing until it ends (WPJ-33), here towards the enemy.
    const auto close = trigger(serial, -25);
    expect(std::get<0>(close), "WHZ-61: an armed mine goes off under an enemy");
    expect(std::get<1>(close) == whole(100000 - 20 * std::int64_t{count}) && std::get<2>(close) == 0,
        "WLAB-70: each mine deals its own blast once");
    test_support::ReverseOrderExecutor reverse(4);
    expect(trigger(reverse, -25) == close, "mines agree with reversed partitions");
    const auto far = trigger(serial, 40);
    expect(!std::get<0>(far) && std::get<1>(far) == whole(100000), "WHZ-61: an enemy outside the trigger radius is safe");
    {
        // Not armed yet, but a hit sets it off as well.
        Driver driver(mine_scene(0, false));
        const auto enemy = of_type(driver.session, enemy_member).front().entity_id;
        lay(driver, driver.session.unit_state(enemy)->position, serial);
        const auto mine = of_type(driver.session, mine_type).front().entity_id;
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {mine}, DamagePayload{whole(1)}}));
        driver.step(serial, 5);
        expect(!driver.session.unit_state(mine) && of_type(driver.session, mine_type).size() == count - 1,
            "WLAB-70: one hit destroys a mine and leaves the others");
        expect(driver.session.durability_state(enemy)->hull == whole(100000 - 20), "WLAB-70: a mine that is shot goes off too");
    }
    {
        Driver driver(mine_scene(0, true));
        auto place = driver.session.unit_state(of_type(driver.session, enemy_member).front().entity_id)->position;
        place.x = Fixed::from_raw(place.x.raw() - 200 * Fixed::scale);
        lay(driver, place, serial);
        driver.step(serial, 600);
        expect(of_type(driver.session, mine_type).size() < count, "WLAB-70: the enemy's guns pick the mines as targets");
    }
    // An order beyond the reach (70 plus the marker's 100): the squad walks towards the point and lays on the first frame in reach.
    constexpr std::int64_t reach = 170;
    const sim::math::Vec3 point{whole(550), whole(150), {}};
    const auto far_scene = [&] {
        auto scene = mine_scene(0, false);
        for (auto& held : scene.content.abilities.profiles) {
            auto& payload = *held.abilities.front().land_payload;
            payload.max_range = whole(70);
            payload.mark_front = payload.mark_side = whole(100);
        }
        return scene;
    };
    const auto centre = [&](const TacticalSession& session) {
        const auto container = find_ids(session).container;
        for (const auto& squad : session.land_movement()->squads())
            if (squad.object == container) return sim::math::Vec3{squad.position.x, squad.position.y, {}};
        return sim::math::Vec3{};
    };
    const auto inside = [&](const TacticalSession& session, const sim::math::Vec3& at, const std::int64_t distance) {
        return within_range(centre(session), at, whole(distance), RangeMetric::planar);
    };
    const auto rested = [&](const TacticalSession& session) {
        const auto ids = find_ids(session);
        return slot_of(session, ids.a, K::proximity_mines).ready_tick == 0 && slot_of(session, ids.b, K::proximity_mines).ready_tick == 0;
    };
    // Steps until the mines lie there. Every frame before that one began out of reach.
    const auto walk = [&](TacticalSession& session, const sim::math::Vec3& at, const sim::PartitionExecutor& executor) {
        for (unsigned frame = 0; frame < 3000; ++frame) {
            const bool reached = inside(session, at, reach);
            const bool ready = rested(session);
            take(session.step(executor));
            const auto mines = of_type(session, mine_type);
            if (mines.empty()) {
                if (reached) return false;
                continue;
            }
            const auto ids = find_ids(session);
            const auto laid = session.completed_tick() - 1;
            return reached && ready && mines.size() == count
                && slot_of(session, ids.a, K::proximity_mines).ready_tick == laid + recharge
                && slot_of(session, ids.b, K::proximity_mines).ready_tick == laid + recharge
                && !slot_of(session, ids.container, K::proximity_mines).position
                && std::all_of(mines.begin(), mines.end(), [&](const auto& mine) {
                       const auto place = session.unit_state(mine.entity_id)->position;
                       return place.x == at.x && place.y == at.y;
                   });
        }
        return false;
    };
    {
        Driver driver(far_scene());
        const auto start = centre(driver.session);
        lay(driver, point, serial);
        expect(driver.diagnostics == 0 && of_type(driver.session, mine_type).empty() && rested(driver.session),
            "WLAB-70: an order beyond the reach is accepted, lays nothing yet and leaves the ability ready");
        const auto saved = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        expect(walk(driver.session, point, serial), "WLAB-70: the squad lays one set at the point on the first frame in reach");
        test_support::ReverseOrderExecutor reverse(4);
        expect(walk(resumed.session, point, reverse)
            && resumed.session.canonical_state_bytes() == driver.session.canonical_state_bytes(),
            "a waiting mine order survives a checkpoint and agrees with reversed partitions");
        driver.step(serial, 300);
        const auto stop = centre(driver.session);
        driver.step(serial, 10);
        expect(centre(driver.session) == stop && stop.x > start.x && !inside(driver.session, point, 50),
            "WLAB-70: the squad stops after laying and does not walk on to the point");
    }
    {
        Driver driver(far_scene());
        const auto start = centre(driver.session);
        lay(driver, {whole(250), whole(150), {}}, serial);
        expect(of_type(driver.session, mine_type).size() == count && centre(driver.session) == start,
            "WLAB-70: within the reach the mines are laid at once, without a walk");
    }
    for (const bool move : {true, false}) {
        Driver driver(far_scene());
        lay(driver, point, serial);
        driver.step(serial);
        testing::require(of_type(driver.session, mine_type).empty(), "the squad is still on its way");
        const auto container = find_ids(driver.session).container;
        const sim::CommandKey key{driver.session.completed_tick(), 1, driver.sequence++};
        if (move) must(driver.session.submit({key, {container}, MovePayload{{whole(150), whole(400), {}}}}));
        else must(driver.session.submit({key, {container}, StopPayload{}}));
        driver.step(serial, 900);
        expect(of_type(driver.session, mine_type).empty() && rested(driver.session)
            && !slot_of(driver.session, container, K::proximity_mines).position,
            move ? "WLAB-70: a move order replaces a waiting mine order" : "WLAB-70: Stop drops a waiting mine order");
    }
    {
        Driver driver(far_scene());
        lay(driver, point, serial);
        const sim::math::Vec3 second{whole(150), whole(550), {}};
        lay(driver, second, serial);
        expect(walk(driver.session, second, serial), "WLAB-70: a second mine order replaces the first");
    }
}

// WLAB-39 to WLAB-41, WLAB-66, WPJ-44: the thrown sticky and remote bomb.
void thrown_bombs(const std::shared_ptr<const LandTerrain>& terrain) {
    constexpr std::uint32_t wind = 5, fuse = 90;
    const auto bomb_scene = [&](const AbilityKind kind) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto ability = row(kind, 0, 0);
        auto& payload = ability.land_payload.emplace();
        payload.object = 900;
        payload.radius = whole(60); payload.damage = whole(77); payload.max_range = whole(1400);
        payload.limit = 2; payload.delay = wind;
        payload.fuse = kind == AbilityKind::sticky_bomb ? fuse : 0;
        auto& bomb = ability.spawned.emplace();
        bomb.type = payload.object;
        bomb.blast.damage = payload.damage; bomb.blast.radius = payload.radius;
        bomb.speed = whole(30); bomb.max_travel = whole(2000);
        bomb.hand = {whole(3), {}, whole(8)};
        auto& flight = bomb.flight.emplace();
        flight.kind = FlightKind::grenade;
        flight.curve_distance = whole(1);
        flight.straight_distance = whole(1);
        flight.lifetime = whole(900);
        auto& rows = scene.content.abilities.profiles.front().abilities;
        rows = {ability};
        if (kind == AbilityKind::place_remote_bomb) rows.push_back(row(AbilityKind::detonate_remote_bomb, 0, 0));
        return scene;
    };
    const sim::InlineExecutor serial;
    const auto enemy_of = [](const TacticalSession& session) {
        for (const auto& unit : session.snapshot()->instances()) if (unit.type_id == enemy_member) return unit.entity_id;
        return invalid_entity_id;
    };
    // BA-85: the blasts the viewer draws and sounds over these steps, read from the snapshots it gets.
    const auto blasts = [&](Driver& driver, const std::uint32_t steps) {
        std::uint32_t count = 0;
        for (std::uint32_t step = 0; step < steps; ++step) {
            const auto before = driver.session.snapshot();
            driver.step(serial);
            const auto after = driver.session.snapshot();
            for (const auto& spawn : before->ability_spawns())
                if (eawr::presentation::live::ability_spawn_blasted(spawn, after.get(), after->completed_tick())) ++count;
        }
        return count;
    };
    {
        Driver driver(bomb_scene(AbilityKind::sticky_bomb));
        const auto ids = find_ids(driver.session);
        const auto enemy = enemy_of(driver.session);
        driver.order({ids.container}, {AbilityKind::sticky_bomb, AbilityAction::activate, enemy});
        driver.step(serial);
        expect(driver.diagnostics == 0 && driver.session.projectiles().empty(), "WLAB-66: the bomb is still in the hand");
        const auto ordered = driver.session.completed_tick();
        driver.order({ids.container}, {AbilityKind::sticky_bomb, AbilityAction::activate, enemy});
        while (driver.session.projectiles().empty() && driver.session.completed_tick() < ordered + 20) driver.step(serial);
        expect(driver.session.projectiles().size() == 1 && driver.session.completed_tick() == ordered + wind,
            "WLAB-66: one bomb leaves the hand at the spawn frame");
        if (driver.session.projectiles().size() != 1) return;
        const auto thrown = driver.session.completed_tick();
        while (driver.session.projectiles().size() == 1 && !driver.session.projectiles().front().locked
            && driver.session.completed_tick() < thrown + fuse) driver.step(serial);
        expect(driver.session.projectiles().size() == 1 && driver.session.projectiles().front().locked
            && driver.session.projectiles().front().target == enemy, "WPJ-44: the bomb sticks to the unit it hits");
        if (driver.session.projectiles().empty()) return;
        const auto saved = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved, "a stuck bomb restores directly");
        must(driver.session.submit({{driver.session.completed_tick(), 2, driver.sequence++}, {2}, MovePayload{{whole(700), whole(600), {}}}}));
        const auto offset = [&] {
            const auto bomb = driver.session.projectiles().front().position;
            const auto host = driver.session.unit_state(enemy)->position;
            const auto x = bomb.x.raw() - host.x.raw(), y = bomb.y.raw() - host.y.raw();
            return std::max(x < 0 ? -x : x, y < 0 ? -y : y);
        };
        const auto stood = driver.session.unit_state(enemy)->position;
        std::uint32_t early = 0;
        while (driver.session.completed_tick() + 1 < thrown + fuse) {
            early += blasts(driver, 1);
            if (driver.session.projectiles().empty()) break;
            // The body moves after the bomb was placed on it, by at most a frame's step.
            expect(offset() < 8 * Fixed::scale, "WPJ-44: the bomb rides on its host");
        }
        expect(driver.session.unit_state(enemy)->position != stood, "the host moved with the bomb on it");
        expect(driver.session.projectiles().size() == 1 && driver.session.durability_state(enemy)->hull == whole(100000),
            "WLAB-41: the bomb waits for its fuse");
        expect(early == 0 && blasts(driver, 2) == 1, "BA-85: one blast when the sticky bomb's fuse ends");
        expect(driver.session.projectiles().empty() && driver.session.durability_state(enemy)->hull == whole(99923),
            "WLAB-41: the fuse runs from the throw");
    }
    {
        Driver driver(bomb_scene(AbilityKind::place_remote_bomb));
        const auto ids = find_ids(driver.session);
        const auto enemy = enemy_of(driver.session);
        AbilityPayload place{AbilityKind::place_remote_bomb, AbilityAction::activate};
        place.position = driver.session.unit_state(enemy)->position;
        driver.order({ids.container}, place);
        driver.step(serial, wind + 2);
        expect(driver.diagnostics == 1 && driver.session.projectiles().empty(), "WLAB-40: bare ground is no target");
        driver.diagnostics = 0;
        place.position.reset();
        place.target = enemy;
        for (int bomb = 0; bomb < 2; ++bomb) {
            driver.order({ids.container}, place);
            driver.step(serial, wind + 2);
        }
        expect(driver.diagnostics == 0 && driver.session.projectiles().size() == 2, "WLAB-39: two bombs fly");
        driver.order({ids.container}, place);
        driver.step(serial);
        expect(driver.diagnostics == 1, "WLAB-39: thrown bombs count against the player's cap");
        expect(blasts(driver, 200) == 0, "BA-85: a waiting remote bomb has not blasted");
        expect(driver.session.projectiles().size() == 2 && driver.session.durability_state(enemy)->hull == whole(100000),
            "WLAB-39: a remote bomb has no fuse");
        driver.order({ids.container}, {AbilityKind::detonate_remote_bomb, AbilityAction::activate});
        expect(blasts(driver, 3) == 2, "BA-85: each remote bomb blasts once when the order sets it off");
        expect(driver.session.projectiles().empty() && driver.session.durability_state(enemy)->hull == whole(100000 - 2 * 77),
            "WLAB-39: the order sets off every bomb of the player");
        driver.order({ids.container}, place);
        driver.step(serial);
        expect(driver.diagnostics == 1, "WLAB-39: spent bombs free the cap");
    }
    {
        // The target is about 850 away. 28 per frame under a gravity of 1 reaches 784.
        auto scene = bomb_scene(AbilityKind::sticky_bomb);
        scene.content.abilities.profiles.front().abilities.front().spawned->speed = whole(28);
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        driver.order({ids.container}, {AbilityKind::sticky_bomb, AbilityAction::activate, enemy_of(driver.session)});
        driver.step(serial, wind + 2);
        expect(driver.diagnostics == 1 && driver.session.projectiles().empty(), "WLAB-41: no arc, no throw");
    }
}

// WLAB-25/26: the speeder bike's bomb. It stays where it was dropped, spares its own side and outlives its unit.
void dropped_bomb(const std::shared_ptr<const LandTerrain>& terrain) {
    constexpr std::uint32_t fuse = 120;
    auto scene = make_scene(terrain);
    scene.content.land.ability_effects = make_land_ability_effects();
    for (auto& gun : scene.content.combat.profiles) gun.weapons.clear(); // only the bomb does harm
    auto ability = row(AbilityKind::untargeted_sticky_bomb, 0, 200);
    auto& payload = ability.land_payload.emplace();
    payload.object = 900;
    payload.radius = whole(80); payload.damage = whole(77); payload.fuse = fuse;
    auto& bomb = ability.spawned.emplace();
    bomb.type = payload.object;
    bomb.countdown_frames = fuse;
    bomb.blast.damage = payload.damage; bomb.blast.radius = payload.radius; bomb.blast.max_delay = {}; // WAD-17, as stock
    scene.content.abilities.profiles.front().abilities = {ability};
    const sim::InlineExecutor serial;
    // The dropper stands or rides, and lives or dies before the bomb goes off.
    for (const auto& [rides, dies] : {std::pair{false, false}, std::pair{true, false}, std::pair{false, true}}) {
        auto trial = scene;
        trial.setup.units.back().position = {whole(190), whole(150), {}};
        Driver driver(std::move(trial));
        const auto ids = find_ids(driver.session);
        EntityId enemy{};
        for (const auto& unit : driver.session.snapshot()->instances()) if (unit.type_id == enemy_member) enemy = unit.entity_id;
        if (rides) must(driver.session.submit({{0, 1, driver.sequence++}, {ids.container}, MovePayload{{whole(700), whole(150), {}}}}));
        driver.order({ids.container}, {AbilityKind::untargeted_sticky_bomb, AbilityAction::activate});
        const auto stood = driver.session.unit_state(ids.a)->position;
        driver.step(serial);
        const auto dropped = driver.session.completed_tick();
        expect(driver.diagnostics == 0 && driver.session.projectiles().size() == 1
            && driver.session.projectiles().front().position == stood
            && driver.session.snapshot()->ability_spawns().size() == 1
            && driver.session.snapshot()->ability_spawns().front().type == payload.object,
            "WLAB-25: one bomb lies where its unit stood");
        if (driver.session.projectiles().size() != 1) return;
        expect(slot_of(driver.session, ids.a, AbilityKind::untargeted_sticky_bomb).ready_tick == 200,
            "WLAB-05: the recharge starts at the drop");
        if (dies) must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.a}, DamagePayload{whole(100000)}}));
        driver.step(serial, 30);
        expect(driver.session.unit_state(ids.a).has_value() != dies, "the dropper dies only where the scene kills it");
        const auto saved = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved, "a ticking bomb restores directly");
        bool lies = true, harmless = true;
        while (!driver.session.projectiles().empty() && driver.session.completed_tick() < dropped + 2 * fuse) {
            lies = lies && driver.session.projectiles().front().position == stood;
            harmless = harmless && driver.session.durability_state(enemy)->hull == whole(100000);
            driver.step(serial);
        }
        expect(lies && harmless, "WLAB-26: the bomb lies still and harmless until its countdown ends");
        expect(driver.session.completed_tick() == dropped + fuse, "WLAB-26: the countdown runs from the drop");
        driver.step(serial);
        expect(driver.session.durability_state(enemy)->hull == whole(99923), "WLAB-26: the blast reaches the enemy beside it");
        expect(driver.session.durability_state(ids.b)->hull == whole(100000)
            && (dies || driver.session.durability_state(ids.a)->hull == whole(100000)), "WAD-08: the blast spares its own side");
        expect(!checkpoint_detail::Access::state_for_testing(driver.session).land->held_by_attack(enemy),
            "WLAB-26: the countdown's blast does not stun");
        expect(driver.session.snapshot()->ability_spawns().empty(), "a spent bomb leaves nothing behind");
        if (rides) expect(driver.session.unit_state(ids.a)->position.x.raw() - stood.x.raw() > 80 * Fixed::scale,
            "the rider left its bomb behind");
    }
}

void command_source_contract(const std::string_view kind) {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto scene = make_scene(field.terrain);
    const sim::InlineExecutor serial;
    const auto bonus = Fixed::from_ratio(1, 2).value();
    CommandBonusProfile source;
    source.type = member_a;
    if (kind == "combat") {
        source.bonus.applicable = {member_a, member_b, enemy_member};
        std::sort(source.bonus.applicable.begin(), source.bonus.applicable.end());
        source.bonus.percentages[0] = bonus;
    } else {
        source.battlefield = true;
        source.enabled_players = {1, 2};
        if (kind == "reveal") {
            source.all_allies = true;
            source.reveal_delta = bonus;
            scene.content.sensors = {{member_b, whole(100)}};
            scene.content.fog = take(skirmish::land_fog_rules(field.terrain->width(), field.terrain->height(),
                field.terrain->spacing(), whole(20), whole(6)));
        } else {
            source.bonus.percentages[4] = bonus;
            scene.setup.units.back().position = {whole(270), whole(150), {}};
        }
    }

    auto plain = take(TacticalSession::create(scene.setup, scene.content));
    scene.content.economy.command_bonuses = {source};
    Driver enabled(std::move(scene));
    auto& world = enabled.session;
    const auto ids = find_ids(world);
    const auto instance = [](const TacticalSnapshot& snapshot, const EntityId entity) -> const TacticalInstance& {
        const auto rows = snapshot.instances();
        const auto found = std::ranges::find(rows, entity, &TacticalInstance::entity_id);
        if (found == rows.end()) throw std::runtime_error("missing command bonus recipient");
        return *found;
    };
    if (kind == "defense") {
        // The attacking company gets the same order against both sessions.
        // Compare the first hit to avoid conflating damage and later targeting.
        const auto damage = [&](TacticalSession& battle) {
            must(battle.submit({{battle.completed_tick(), 2, 1}, {2}, AttackPayload{1}}));
            for (int tick = 0; tick < 180; ++tick) {
                take(battle.step(serial));
                for (const auto entity : {ids.a, ids.b}) {
                    const auto hull = battle.durability_state(entity)->hull;
                    if (hull < whole(100000)) return sim::math::subtract(whole(100000), hull).value();
                }
            }
            return Fixed{};
        };
        const auto full = damage(plain);
        const auto guarded = damage(world);
        expect(full > Fixed{} && guarded == sim::math::multiply(full, bonus).value(),
            "a live land commander halves incoming damage for its owner");
        const auto identity = checkpoint::tactical_identities(enabled.scene.setup.content_identity);
        auto restored = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(world), identity,
            factory(enabled.scene.content), serial));
        expect(checkpoint_bytes(restored.session) == checkpoint_bytes(world), "defence-only source restores without extra fields");
        return;
    }
    const auto effective = [&] {
        const auto snapshot = world.snapshot();
        const auto& row = instance(*snapshot, ids.b);
        return kind == "combat" ? row.durability->max_hull : row.reveal_range.value_or(Fixed{});
    };
    if (kind == "combat") {
        const auto snapshot = world.snapshot();
        const auto enemy = std::ranges::find(snapshot->instances(), enemy_member, &TacticalInstance::type_id);
        expect(instance(*snapshot, ids.a).durability->max_hull == whole(100000)
            && enemy != snapshot->instances().end() && enemy->durability->max_hull == whole(100000),
            "the per-recipient command bonus excludes its own source and opposing units");
        expect(effective() == whole(150000), "a commander boosts a matching allied land body at creation");
    } else {
        // The land constructor seeds fog before publishing the initial instance;
        // the first tick also publishes the resulting reveal range.
        enabled.step(serial);
        expect(effective() == whole(150), "the owner reveal range is scaled by the automatic land source");
    }
    must(world.submit({{world.completed_tick(), 1, 100}, {ids.a}, DamagePayload{whole(100000)}}));
    enabled.step(serial);
    expect(!world.unit_state(ids.a), "the land command source can be destroyed");
    expect(effective() == (kind == "combat" ? whole(100000) : whole(100)),
        "retiring the automatic source removes its contribution");
}

void healing_source_contract() {
    const auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto scene = make_scene(field.terrain);
    auto* healer = &scene.content.abilities.profiles.front();
    expect(healer->type_id == member_a, "heal fixture binds the expected carrier");
    SpecialAbilityProfile handler;
    handler.name = "SelfRestore";
    handler.kind = SpecialAbilityKind::force_healing;
    handler.style = SpecialActivationStyle::ground_automatic;
    handler.initially_enabled = true;
    handler.heal_amount = whole(100);
    handler.heal_interval_frames = 10;
    healer->special = {handler};
    auto muted = scene;
    muted.content.land.force_disablers = {{member_b, whole(100)}};
    muted.content.land.force_disable_frames = 3;
    const auto run = [](Scene data) {
        const sim::InlineExecutor serial;
        Driver driver(std::move(data));
        const auto id = find_ids(driver.session).a;
        must(driver.session.submit({{0, 1, 100}, {id}, DamagePayload{whole(250)}}));
        driver.step(serial, 25);
        return driver.session.durability_state(id)->hull;
    };
    expect(run(std::move(scene)) == whole(100000), "land automatic healing uses the authored amount and interval");
    expect(run(std::move(muted)) == whole(99750), "Force suppression prevents a land heal without consuming its deadline");
}

// SND-33, WCC-54: a land step returns each hull loss it delivered, so the low and critical health calls can be made.
void damage_change_contract() {
    const auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    const sim::InlineExecutor serial;
    const auto run = [&](const bool notify) {
        Driver driver(make_scene(field.terrain));
        driver.session.set_damage_notifications(notify);
        const auto id = find_ids(driver.session).a;
        const auto before = driver.session.durability_state(id)->hull;
        must(driver.session.submit({{0, 1, 100}, {id}, DamagePayload{whole(250)}}));
        const auto hit = take(driver.session.step(serial));
        std::vector<DamageChange> rows;
        for (const auto& change : hit.damage_changes) if (change.target.unit == id) rows.push_back(change);
        const auto after = driver.session.durability_state(id)->hull;
        if (notify) {
            expect(rows.size() == 1 && rows.front().target.owner == 1 && rows.front().target.type_id == member_a
                && rows.front().hull_before == before && rows.front().hull_after == after && after < before
                && rows.front().max_hull >= before && !rows.front().source, "a land hit is published with its hull before and after");
            const auto quiet = take(driver.session.step(serial));
            expect(std::none_of(quiet.damage_changes.begin(), quiet.damage_changes.end(),
                [&](const auto& change) { return change.target.unit == id; }), "the next tick does not repeat it");
        } else expect(hit.damage_changes.empty(), "a session without listeners publishes none");
        return hit.state_sha256;
    };
    expect(run(true) == run(false), "the published rows are no part of the state");
}

void garrison_protection(Scene scene, const bool bunker) {
    const sim::InlineExecutor serial;
    constexpr auto duration = 40U;
    auto& ability = scene.content.abilities.profiles.front().abilities.back();
    ability.spawned->invulnerability.duration_frames = duration;
    auto squad = scene.setup.units.back();
    squad.entity_id = 3; squad.owner = 1; squad.position = {whole(210), whole(150), {}};
    scene.setup.units.back().position = {whole(380), whole(150), {}};
    scene.setup.units.push_back(squad);
    units::LandGarrisonData entrant, host;
    entrant.entrant = true; entrant.categories = {"Infantry"}; entrant.value = 1;
    host.host = true; host.categories = entrant.categories; host.slots = 1;
    host.radius = whole(100); host.exit_distance = whole(30);
    scene.content.land.garrisons = {{enemy_company, entrant}};
    if (bunker) {
        UnitState building;
        building.entity_id = 4; building.owner = 1; building.type_id = 31;
        building.position = {whole(240), whole(150), {}};
        scene.setup.units.push_back(building);
        scene.content.land.static_objects.push_back(building.type_id);
        LandOccupation occupation; occupation.object = building.entity_id;
        scene.content.land.occupations.push_back(occupation);
        scene.content.land.garrisons.push_back({building.type_id, host});
    } else scene.content.land.garrisons.insert(scene.content.land.garrisons.begin(), {member_a, host});

    Driver run(std::move(scene));
    const auto team = find_ids(run.session);
    const EntityId carrier = bunker ? 4 : team.a;
    EntityId soldier{};
    for (const auto& member : run.session.land_movement()->members())
        if (run.session.land_movement()->squads()[member.squad].object == squad.entity_id) soldier = member.object;
    run.order({team.container}, {AbilityKind::targeted_invulnerability, AbilityAction::activate, soldier});
    run.step(serial, 3);
    must(run.session.submit({{run.session.completed_tick(), 1, run.sequence++}, {squad.entity_id}, LandGarrisonPayload{carrier, 0}}));
    run.step(serial, 10);
    const auto& state = checkpoint_detail::Access::state_for_testing(run.session);
    const auto spawns = run.session.snapshot()->ability_spawns();
    constexpr auto expiry = 1 + duration;
    expect(state.land->garrison_hiding(soldier) && spawns.size() == 1
        && spawns.front().recipients == std::vector<WeakenRecipient>{{soldier, expiry}},
        "the protected soldier boards before expiry");
    const auto restore = [&] {
        return take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(run.session),
            checkpoint::tactical_identities(run.scene.setup.content_identity), factory(run.scene.content), serial));
    };
    const auto unload = [&](TacticalSession& game) {
        must(game.submit({{game.completed_tick(), 1, run.sequence}, {carrier}, LandUnloadPayload{0, true}}));
    };
    auto early = restore();
    unload(early.session);
    while (early.session.completed_tick() < expiry) take(early.session.step(serial));
    const auto protected_soldier = [&] {
        for (const auto& unit : checkpoint_detail::Access::state_for_testing(early.session).sorted_live())
            if (unit.state.entity_id == soldier) return unit.script_invulnerable;
        throw std::runtime_error("soldier did not unload");
    };
    expect(protected_soldier(), "early exit keeps protection through the last frame");
    take(early.session.step(serial));
    expect(!protected_soldier(), "protection expires on schedule after early exit");

    auto saved = restore();
    for (auto* game : {&run.session, &saved.session}) {
        while (game->completed_tick() <= expiry) take(game->step(serial));
        expect(game->snapshot()->ability_spawns().empty() && !game->unit_state(soldier), "protection expires aboard");
        unload(*game);
        for (int i = 0; i < 30; ++i) take(game->step(serial));
        const auto before = game->durability_state(soldier).value().hull;
        must(game->submit({{game->completed_tick(), 2, 1}, {2}, AttackPayload{squad.entity_id}}));
        for (int i = 0; i < 400; ++i) take(game->step(serial));
        expect(game->durability_state(soldier).value().hull < before, "a soldier whose protection expired aboard takes damage");
    }
    expect(checkpoint_bytes(run.session) == checkpoint_bytes(saved.session), "expiry aboard survives restore identically");
}

// WLAB-72/73, WSH-01..06/09 (legacy #3245): land automatic healing on allies and the negative-amount damage pass on
// enemies, on the shared interval; the team container is never a victim, a neutral source in a skirmish serves no one
// at range (its self heal still runs), and a Force-disabled source neither heals nor damages.
void healing_and_hazard_contract() {
    const auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    struct Pulse { std::uint64_t tick{}; EntityId source{}, target{}; };
    struct Outcome { std::vector<Pulse> pulses; Fixed a, b, enemy; Bytes state; };
    constexpr std::uint32_t interval = 10;
    const auto handler = [](const Fixed amount, const Fixed percent, const Fixed range, const bool single) {
        SpecialAbilityProfile row;
        row.name = "Synthetic_Pulse"; row.kind = SpecialAbilityKind::force_healing;
        row.style = SpecialActivationStyle::ground_automatic; row.initially_enabled = true;
        row.heal_amount = amount; row.heal_percent = percent; row.heal_range = range;
        row.heal_interval_frames = interval; row.single_target_heal = single;
        // An empty filter admits no one (WHE-14): name every fixture type, the team containers included.
        row.filter.applicable_types = {member_a, container_type, enemy_company, enemy_member, member_b};
        std::sort(row.filter.applicable_types.begin(), row.filter.applicable_types.end());
        return row;
    };
    const auto scene_with = [&](const SpecialAbilityProfile& row) {
        auto scene = make_scene(field.terrain);
        scene.content.abilities.passive_damage_type = 0;
        auto* healer = &scene.content.abilities.profiles.front();
        expect(healer->type_id == member_a, "the pulse fixture binds member A");
        healer->special = {row};
        return scene;
    };
    const auto run = [](Scene scene, const sim::PartitionExecutor& executor, const Fixed a_hit, const Fixed b_hit,
        const Fixed enemy_hit, const std::uint64_t ticks) {
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        EntityId enemy{};
        for (const auto& instance : driver.session.snapshot()->instances())
            if (instance.type_id == enemy_member) enemy = instance.entity_id;
        std::uint64_t sequence = 100;
        for (const auto& [id, owner, hit] : {std::tuple{ids.a, PlayerId{1}, a_hit}, std::tuple{ids.b, PlayerId{1}, b_hit},
                 std::tuple{enemy, PlayerId{2}, enemy_hit}})
            if (hit.raw() > 0) must(driver.session.submit({{0, owner, sequence++}, {id}, DamagePayload{hit}}));
        Outcome out;
        for (std::uint64_t tick = 0; tick < ticks; ++tick) {
            const auto stepped = take(driver.session.step(executor));
            for (const auto& event : stepped.snapshot->combat_events())
                if (event.kind == CombatEventKind::heal_pulse) out.pulses.push_back({event.tick, event.shooter, event.target});
        }
        out.a = driver.session.durability_state(ids.a)->hull;
        out.b = driver.session.durability_state(ids.b)->hull;
        out.enemy = driver.session.durability_state(enemy)->hull;
        out.state = driver.session.canonical_state_bytes();
        for (auto& pulse : out.pulses) pulse.target = pulse.target == enemy ? 3 : pulse.target == ids.b ? 2
            : pulse.target == ids.a ? 1 : 100 + pulse.target;
        return out;
    };
    const auto spaced = [](const std::vector<Pulse>& pulses) {
        for (std::size_t i = 1; i < pulses.size(); ++i)
            if (pulses[i].tick != pulses[i - 1].tick && pulses[i].tick - pulses[i - 1].tick != interval) return false;
        return true;
    };
    const sim::InlineExecutor serial;
    const auto full = whole(100000);
    // WLAB-73: a negative amount damages every enemy member in range by the negated amount on each due pulse.
    const auto hazard = scene_with(handler(whole(-30), {}, whole(1200), false));
    const auto hit = run(hazard, serial, {}, {}, {}, 31);
    expect(hit.pulses.size() >= 3 && std::all_of(hit.pulses.begin(), hit.pulses.end(),
               [](const Pulse& p) { return p.target == 3; }) && spaced(hit.pulses),
        "WLAB-73: the hazard pulses only the enemy member, never its team container or an ally, once per interval");
    expect(hit.enemy == whole(100000 - 30 * static_cast<std::int64_t>(hit.pulses.size())) && hit.a == full && hit.b == full,
        "WLAB-73: each pulse removes the negated amount; the source and its allies are untouched");
    // WLAB-73: the enemy outside the range is never damaged.
    const auto short_range = run(scene_with(handler(whole(-30), {}, whole(500), false)), serial, {}, {}, {}, 31);
    expect(short_range.pulses.empty() && short_range.enemy == full, "WLAB-73: an enemy outside Heal_Range takes no pulse");
    // WLAB-73, LR11-31: a neutral source in a skirmish has no defender to stand for, so it damages no one.
    auto neutral_hazard = hazard;
    neutral_hazard.content.combat.pad_neutral_factions = {1};
    const auto neutral_hit = run(neutral_hazard, serial, {}, {}, {}, 31);
    expect(neutral_hit.pulses.empty() && neutral_hit.enemy == full, "WLAB-73: a neutral hazard in a skirmish damages no one");
    // WLAB-08, WSH-06: a Force-disabled source skips the pass.
    auto muted_hazard = hazard;
    muted_hazard.content.land.force_disablers = {{member_b, whole(100)}};
    muted_hazard.content.land.force_disable_frames = 3;
    const auto muted_hit = run(muted_hazard, serial, {}, {}, {}, 31);
    expect(muted_hit.pulses.empty() && muted_hit.enemy == full, "WLAB-73: a Force-disabled hazard damages no one");
    // Deterministic worker equality.
    bool agree = true;
    for (const std::size_t workers : {2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        agree = agree && run(hazard, threads, {}, {}, {}, 31).state == hit.state
            && run(hazard, reverse, {}, {}, {}, 31).state == hit.state;
    }
    expect(agree, "WLAB-73: the hazard battle agrees at 1/2/4/8 workers and with reversed partitions");

    // WLAB-72: a flat amount heals every damaged ally in range; the damaged enemy in range is not an ally.
    const auto heal = scene_with(handler(whole(15), {}, whole(1200), false));
    const auto healed = run(heal, serial, {}, whole(40), whole(40), 31);
    expect(healed.b == full && healed.enemy == whole(100000 - 40) && healed.a == full
        && std::none_of(healed.pulses.begin(), healed.pulses.end(), [](const Pulse& p) { return p.target != 2; }),
        "WLAB-72: the heal reaches the damaged ally only, and stops at full health");
    // WLAB-72, WSH-02/04: a percent heal with Single_Target_Heal picks the lowest fraction and adds max x percent.
    // A quarter is exact in binary fixed point; a fifth of 100000 would fall short of 20000.
    const auto bacta = scene_with(handler({}, Fixed::from_ratio(1, 4).value(), whole(1200), true));
    // Over 16 ticks the first poll may come before the pre-damage lands, so one or two pulses are due.
    const auto lowest = run(bacta, serial, whole(10000), whole(50000), {}, 1 + interval + interval / 2);
    const auto count = static_cast<std::int64_t>(lowest.pulses.size());
    expect(count >= 1 && count <= 2 && std::all_of(lowest.pulses.begin(), lowest.pulses.end(), [](const Pulse& p) { return p.target == 2; })
        && lowest.b == whole(50000 + 25000 * count) && lowest.a == whole(90000),
        "WLAB-72: the single target is the lowest fraction, healed by a quarter of its maximum");
    // WLAB-72, WSH-01: a neutral healer at range heals no one in a skirmish; at range 0 it still heals itself.
    auto neutral_heal = heal;
    neutral_heal.content.combat.pad_neutral_factions = {1};
    const auto neutral_healed = run(neutral_heal, serial, {}, whole(40), {}, 31);
    expect(neutral_healed.pulses.empty() && neutral_healed.b == whole(100000 - 40),
        "WLAB-72: a neutral healer in a skirmish heals no ally at range");
    auto neutral_self = scene_with(handler(whole(15), {}, {}, true));
    neutral_self.content.combat.pad_neutral_factions = {1};
    const auto self_healed = run(neutral_self, serial, whole(40), whole(40), {}, 31);
    expect(self_healed.a == full && self_healed.b == whole(100000 - 40)
        && std::all_of(self_healed.pulses.begin(), self_healed.pulses.end(), [](const Pulse& p) { return p.target == 1; }),
        "WLAB-72: a range-0 healer heals only itself, whatever its owner");
    // Deterministic worker equality for the heal pass.
    agree = true;
    const auto base = run(heal, serial, whole(5000), whole(5000), whole(5000), 31).state;
    for (const std::size_t workers : {2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        agree = agree && run(heal, threads, whole(5000), whole(5000), whole(5000), 31).state == base
            && run(heal, reverse, whole(5000), whole(5000), whole(5000), 31).state == base;
    }
    expect(agree, "WLAB-72: the heal battle agrees at 1/2/4/8 workers and with reversed partitions");
}

void spawned_support_contract(const bool ping) {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto scene = make_scene(field.terrain);
    const auto kind = ping ? AbilityKind::fow_reveal_ping : AbilityKind::targeted_invulnerability;
    constexpr auto recharge = 30U;
    constexpr auto protection_frames = 4U;
    auto& carrier = scene.content.abilities.profiles.front();
    auto ability = row(kind, 0, recharge);
    ability.spawned.emplace().type = 891;
    if (ping) {
        ability.spawned->reveal_range = whole(100);
        scene.content.fog = take(skirmish::land_fog_rules(field.terrain->width(), field.terrain->height(),
            field.terrain->spacing(), whole(20), whole(6)));
    } else {
        auto& buff = ability.spawned->invulnerability;
        buff.on_detonation = true;
        buff.max_targets = 1;
        buff.duration_frames = protection_frames;
        ability.spawned->countdown_frames = 1;
        ability.spawned->reach = whole(100);
    }
    carrier.abilities.push_back(ability);
    scene.content.land.ability_effects = make_land_ability_effects();
    if (!ping) for (const bool bunker : {false, true}) garrison_protection(scene, bunker);
    Driver run(std::move(scene));
    const auto id = find_ids(run.session);
    const sim::InlineExecutor serial;
    const sim::math::Vec3 point{whole(480), whole(480), {}};
    const auto missing_target = run.session.submit({{run.session.completed_tick(), 1, run.sequence++},
        {id.container}, AbilityPayload{kind, AbilityAction::activate}});
    expect(!missing_target, "a targeted support order requires an object or point");
    expect(slot_of(run.session, id.a, kind).ready_tick == 0, "spawned support refuses missing target");
    const auto issued = run.session.completed_tick();
    AbilityPayload target{kind, AbilityAction::activate};
    if (ping) target.position = point;
    else target.target = id.b;
    run.order({id.container}, target);
    run.step(serial);
    expect(slot_of(run.session, id.a, kind).ready_tick == issued + recharge
        && !slot_of(run.session, id.a, kind).active, "a successful spawn starts the authored recharge immediately");
    expect(run.session.snapshot()->ability_spawns().size() == 1, "the landed projectile is published for its effects");
    if (ping) {
        expect(run.session.fog_cells()->revealed(0, point) && !run.session.fog_cells()->revealed(1, point),
            "a newly launched land ping reveals the target point to its owner");
        run.step(serial);
        expect(run.session.snapshot()->ability_spawns().empty(), "a ping with no lifetime expires on its first flight service");
    } else {
        run.step(serial);
        // Raw scripted damage deliberately bypasses the combat invulnerability flag.
        // The shared blast driver records an expiry only when it grants the timed flag.
        const auto protected_target = [&] {
            const auto snapshot = run.session.snapshot();
            const auto deliveries = snapshot->ability_spawns();
            return deliveries.size() == 1 && deliveries.front().detonated
                && deliveries.front().recipients == std::vector<WeakenRecipient>{{id.b, issued + 1 + protection_frames}};
        };
        expect(protected_target(), "a targeted blast grants timed protection to the intended friendly recipient");
        run.step(serial, protection_frames - 1);
        expect(protected_target(), "the protection stays through its last authored frame");
        run.step(serial);
        expect(run.session.snapshot()->ability_spawns().empty(), "the timed protection record is removed at expiry");
    }
}

void land_channel_contract(const bool sight) {
    const auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto scene = make_scene(field.terrain);
    auto& owner = scene.content.abilities.profiles[sight ? 0 : 1];
    const auto kind = sight ? AbilityKind::force_sight : AbilityKind::targeted_repair;
    constexpr auto recharge = 30U;
    auto ability = row(kind, 0, recharge);
    ability.gui_activated_ability_name = "Channel";
    if (sight) {
        *std::find_if(owner.abilities.begin(), owner.abilities.end(),
            [&](const auto& entry) { return entry.kind == kind; }) = ability;
        scene.content.fog = take(skirmish::land_fog_rules(field.terrain->width(), field.terrain->height(),
            field.terrain->spacing(), whole(20), whole(6)));
        scene.content.fog->service_period = 1;
        scene.content.fog->ramp_down_step = 238;
    } else {
        ability.team = true;
        owner.abilities.push_back(ability);
    }
    SpecialAbilityProfile handler;
    handler.name = ability.gui_activated_ability_name;
    handler.kind = sight ? SpecialAbilityKind::force_sight : SpecialAbilityKind::repair;
    handler.style = SpecialActivationStyle::user_input;
    auto& channel = handler.land_channel.emplace();
    channel.windup_frames = 2;
    if (sight) channel.active_frames = 4;
    else {
        channel.team_member = member_a;
        channel.max_range = whole(100);
        handler.filter.applicable_types = {member_b};
    }
    owner.special.push_back(handler);
    scene.content.land.ability_effects = make_land_ability_effects();
    Driver run(std::move(scene));
    const auto id = find_ids(run.session);
    const sim::InlineExecutor serial;
    if (sight) {
        const sim::math::Vec3 far_corner{whole(480), whole(480), {}};
        run.order({id.container}, {kind, AbilityAction::activate});
        run.step(serial, 2);
        expect(!run.session.fog_cells()->revealed(0, far_corner), "Force Sight waits for the opening clip");
        expect(run.session.snapshot()->land_runs().empty(), "WLAB-85: the opening clip has no loop");
        auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(run.session),
            checkpoint::tactical_identities(run.scene.setup.content_identity), factory(run.scene.content), serial));
        run.step(serial);
        take(resumed.session.step(serial));
        expect(run.session.fog_cells()->revealed(0, far_corner) && !run.session.fog_cells()->revealed(1, far_corner),
            "Force Sight shows the whole map only to the owner's grid");
        const auto runs = run.session.snapshot()->land_runs();
        expect(runs.size() == 1 && runs.front().caster == id.a && runs.front().kind == kind
            && runs.front().started + 1 == run.session.completed_tick(), "WLAB-85: the sight's loop runs from the reveal on");
        const auto again = resumed.session.snapshot()->land_runs();
        expect(std::equal(again.begin(), again.end(), runs.begin(), runs.end()), "WLAB-85: a load keeps the running loop");
        expect(resumed.session.canonical_state_bytes() == run.session.canonical_state_bytes(),
            "a checkpoint during the opening clip keeps the Force Sight pulse");
        expect(slot_of(run.session, id.a, kind).ready_tick == recharge + channel.windup_frames,
            "Force Sight starts recharge as the reveal begins");
        run.step(serial, 6);
        expect(!run.session.fog_cells()->revealed(0, far_corner), "the authored reveal period ends and fog regrows");
        expect(run.session.snapshot()->land_runs().empty(), "WLAB-85: the loop ends with the reveal");
    } else {
        must(run.session.submit({{run.session.completed_tick(), 1, run.sequence++}, {id.b}, DamagePayload{whole(120)}}));
        run.step(serial);
        const auto issued = run.session.completed_tick();
        run.order({id.container}, {kind, AbilityAction::activate, id.b});
        run.step(serial, 2);
        expect(run.session.durability_state(id.b)->hull == whole(99880), "repair waits for the team member's animation");
        const auto shown = run.session.snapshot()->land_beams();
        expect(shown.size() == 1 && shown.front().caster == id.a && shown.front().victim == id.b
            && shown.front().kind == AbilityKind::targeted_repair && shown.front().holder == container_type
            && shown.front().started == shown.front().cast && shown.front().finish == shown.front().cast + channel.windup_frames,
            "WLAB-68, WLAB-87: the repair's lightning runs from the order to the end of the clip");
        auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(run.session),
            checkpoint::tactical_identities(run.scene.setup.content_identity), factory(run.scene.content), serial));
        run.step(serial);
        take(resumed.session.step(serial));
        expect(run.session.durability_state(id.b)->hull == whole(100000), "the nested repair fills the specified friendly hull");
        expect(run.session.snapshot()->land_beams().empty(), "WLAB-87: the repair's lightning ends with its clip");
        expect(resumed.session.canonical_state_bytes() == run.session.canonical_state_bytes(),
            "a checkpoint during repair keeps the actor, recipient and application frame");
        expect(slot_of(run.session, id.container, kind).ready_tick == issued + recharge, "repair recharges on the casting team");
    }
}

void vehicle_theft(const std::shared_ptr<const LandTerrain>& terrain, bool reinforced) {
    constexpr TypeId clone = 17;
    auto scene = make_scene(terrain);
    auto& content = scene.content;
    content.land.ability_effects = make_land_ability_effects();
    content.land.vehicle_thieves[member_a] = {{}, whole(1000), whole(1), {enemy_member}};
    content.land.captured_vehicles[enemy_member] = clone;
    content.land.companies.back().company.container_occupation_width = 1;
    content.land.companies.back().members.front().locomotion.occupation_width = 1;
    content.abilities.profiles.front().abilities = {row(AbilityKind::capture_vehicle, 0, 7)};
    content.abilities.profiles.push_back(profile(clone, {row(AbilityKind::eject_vehicle_thief, 0, 3)}));
    auto health = content.durability.profiles[1];
    if (reinforced) content.durability.profiles[1].max_hull = health.max_hull = whole(2500000);
    health.type_id = clone;
    content.durability.profiles.push_back(health);
    auto gun = content.combat.profiles[1];
    gun.type_id = clone;
    content.combat.profiles.push_back(gun);
    const sim::InlineExecutor serial;
    Driver driver(scene);
    const auto ids = find_ids(driver.session);
    EntityId vehicle{};
    for (const auto& unit : driver.session.snapshot()->instances())
        if (unit.type_id == enemy_member) vehicle = unit.entity_id;
    driver.order({ids.container}, {AbilityKind::capture_vehicle, AbilityAction::activate, ids.b});
    driver.step(serial);
    expect(driver.diagnostics == 1 && !slot_of(driver.session, ids.a, AbilityKind::capture_vehicle).active,
        "WLAB-34: refusing an ally leaves the thief ready");
    driver.order({ids.container}, {AbilityKind::capture_vehicle, AbilityAction::activate, vehicle});
    driver.step(serial);
    expect(driver.diagnostics == 1 && driver.session.unit_state(2)->owner == 1
        && driver.session.unit_state(vehicle)->type_id == clone && driver.session.unit_state(vehicle)->owner == 1
        && slot_of(driver.session, ids.a, AbilityKind::capture_vehicle).active
        && slot_of(driver.session, vehicle, AbilityKind::eject_vehicle_thief).ready_tick == 4,
        "WLAB-34: capture switches the vehicle and its command root and starts the eject lockout");
    const auto stolen = cues_of(driver.session, Moment::activated);
    expect(stolen.size() == 1 && stolen.front().object == ids.a && stolen.front().target == vehicle && stolen.front().type == member_a,
        "WLAB-85: only the admitted theft sounds, on the thief");
    const auto saved = checkpoint_bytes(driver.session);
    auto resumed = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(scene.setup.content_identity),
        factory(scene.content), serial));
    expect(checkpoint_bytes(resumed.session) == saved, "WLAB-34: captured vehicle and individual occupant restore exactly");
    check_restored_grid(resumed.session, vehicle);
    auto& restored = resumed.session;
    if (!reinforced) {
        auto rival = scene.setup.units.back();
        rival.entity_id = 3;
        rival.position = {whole(650), whole(550), {}};
        scene.setup.units.push_back(rival);
        content.abilities.profiles.insert(content.abilities.profiles.begin() + 2,
            profile(enemy_member, {row(AbilityKind::tactical_bribe, 0, 7)}));
        content.land.bribes[enemy_member] = {{}, whole(1000)};
        content.land.bribe_prices[enemy_company] = whole(600);
        Driver contested(scene);
        contested.order({1}, {AbilityKind::capture_vehicle, AbilityAction::activate, 2});
        contested.step(serial);
        expect(contested.session.unit_state(2)->owner == 1, "WLAB-34: the thief occupies the contested vehicle");
        must(contested.session.submit({{1, 2, 1}, {3}, AbilityPayload{AbilityKind::tactical_bribe, AbilityAction::activate, 2}}));
        contested.step(serial);
        expect(contested.session.unit_state(2)->owner == 1 && contested.session.ledgers().back().credits == whole(1000),
            "UNVERIFIED: a bribe cannot split an occupied vehicle from its thief or charge the bidder");
        check_control_restore(contested, "UNVERIFIED: bribing an occupied vehicle preserves a loadable checkpoint");

        scene.setup.units[1].owner = 1;
        Driver recaptured(scene);
        // WLAI-24: token numbers repeat between players, so a new owner must not inherit one.
        const auto mark_purchase = [&] {
            auto& state = checkpoint_detail::Access::state_for_testing(recaptured.session);
            state.registry.get<session_detail::Identity>(state.handles.at(2)).purchase_token = 5;
            expect(recaptured.session.unit_state(2)->purchase_token == 5, "WLAI-24: the vehicle carries its buyer's token");
        };
        mark_purchase();
        must(recaptured.session.submit({{0, 2, 1}, {3}, AbilityPayload{AbilityKind::tactical_bribe, AbilityAction::activate, 2}}));
        recaptured.step(serial);
        expect(recaptured.session.unit_state(2)->owner == 2, "WLAB-69: a vacant vehicle can be bribed");
        expect(recaptured.session.unit_state(2)->purchase_token == 0, "WLAI-24: a bribe drops the purchase token");
        mark_purchase();
        recaptured.order({1}, {AbilityKind::capture_vehicle, AbilityAction::activate, 2});
        recaptured.step(serial);
        expect(recaptured.session.unit_state(2)->owner == 1, "WLAB-34: the thief recaptures a bribed vehicle");
        expect(recaptured.session.unit_state(2)->purchase_token == 0, "WLAI-24: a theft drops the purchase token");
        check_control_restore(recaptured, "WLAB-34: capture supersedes the earlier bribe on restore");
    }
    const auto passenger_hull = restored.durability_state(ids.a).value().hull;
    must(restored.submit({{restored.completed_tick(), 1, driver.sequence}, {ids.a}, DamagePayload{passenger_hull}}));
    static_cast<void>(take(restored.step(serial)));
    const auto bytes = checkpoint_bytes(restored);
    auto again = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(scene.setup.content_identity),
        factory(scene.content), serial));
    expect(checkpoint_bytes(again.session) == bytes && restored.durability_state(ids.a).value().hull == passenger_hull,
        "WLAB-34: scripted damage cannot kill a passenger or invalidate the occupied checkpoint");
    driver.order({2}, {AbilityKind::eject_vehicle_thief, AbilityAction::activate});
    driver.step(serial, 2);
    expect(driver.diagnostics == 2 && driver.session.unit_state(vehicle), "WLAB-33: early ejection is refused");
    const auto host_hull = driver.session.durability_state(vehicle).value().hull;
    driver.order({2}, {AbilityKind::eject_vehicle_thief, AbilityAction::activate});
    driver.step(serial);
    if (reinforced) {
        const auto after = driver.session.durability_state(vehicle).value().hull;
        const auto eject = slot_of(driver.session, vehicle, AbilityKind::eject_vehicle_thief);
        driver.step(serial, 4);
        expect(host_hull.raw() - after.raw() == whole(1000000).raw() && driver.session.durability_state(vehicle).value().hull == after
            && !eject.active && eject.ready_tick == 7 && slot_of(driver.session, ids.a, AbilityKind::capture_vehicle).active,
            "WLAB-33: one eject hits a reinforced host once and preserves its occupant across the lockout");
        return;
    }
    const auto capture = slot_of(driver.session, ids.a, AbilityKind::capture_vehicle);
    expect(!driver.session.unit_state(vehicle) && !capture.active && capture.ready_tick == 11,
        "WLAB-33: ejection destroys the host and starts the original thief's recharge");
}

// WLAB-84 (legacy #12462, #12464): a deployment through a land owner change.
void owner_change_state(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    constexpr TypeId clone = 17;
    const AbilityPayload deploy{AbilityKind::deploy, AbilityAction::activate};
    const AbilityPayload pack{AbilityKind::deploy, AbilityAction::deactivate};
    enum class Clone { deploys, other_clip, no_deploy };
    // The independent launcher of deployment_fire (player 1) and a player-2 company whose member bribes and steals.
    const auto launcher_scene = [&](const Clone stolen) {
        auto scene = make_jump_scene(terrain);
        scene.setup.units[1].position = {whole(230), whole(150), {}};
        for (auto& member : scene.content.land.companies.front().company.members) member.create_team = false;
        auto& table = scene.content.abilities.profiles;
        std::erase_if(table[2].abilities, [](const auto& ability) { return ability.kind == AbilityKind::deploy; });
        auto& land = scene.content.land;
        auto& policy = land.fire_deployments[member_a];
        policy.body = {false, true};
        policy.clocks = LandFireDeployment::Clocks{{10, whole(15), 6, 8}, {11, whole(24), 5, 6}, whole(2)};
        auto copy = policy;
        if (stolen == Clone::other_clip) copy.clocks->deploy.held_ticks = 9;
        if (stolen != Clone::no_deploy) land.fire_deployments[clone] = copy;
        land.bribes[enemy_member] = {{}, whole(1000)};
        land.bribe_prices[member_a] = whole(600);
        land.vehicle_thieves[enemy_member] = {{}, whole(1000), whole(1), {member_a}};
        land.captured_vehicles[member_a] = clone;
        table.insert(table.begin() + 2, profile(enemy_member,
            {row(AbilityKind::capture_vehicle, 0, 7), row(AbilityKind::tactical_bribe, 0, 7)}));
        std::vector<AbilityProfile> rows{row(AbilityKind::eject_vehicle_thief, 0, 3)};
        if (stolen != Clone::no_deploy) rows.push_back(row(AbilityKind::deploy, 0, 0));
        table.push_back(profile(clone, std::move(rows)));
        auto health = scene.content.durability.profiles.front();
        health.type_id = clone;
        scene.content.durability.profiles.push_back(health);
        auto gun = scene.content.combat.profiles.front();
        gun.type_id = clone;
        scene.content.combat.profiles.push_back(gun);
        auto footprint = scene.content.combat.footprints.front();
        footprint.type_id = clone;
        scene.content.combat.footprints.push_back(footprint);
        return scene;
    };
    struct Launcher {
        Driver driver;
        EntityId body{}, root{};
        LandMovingMember member() const {
            const auto all = driver.session.land_movement()->members();
            const auto found = std::ranges::find(all, body, &LandMovingMember::object);
            if (found == all.end()) throw std::runtime_error("missing launcher");
            return *found;
        }
        void command(const PlayerId player, CommandPayload payload) {
            must(driver.session.submit({{driver.session.completed_tick(), player, driver.sequence++}, {root}, std::move(payload)}));
        }
        bool moves(const PlayerId player) {
            const auto start = driver.session.unit_state(body)->position;
            command(player, MovePayload{{whole(400), whole(450), {}}});
            const sim::InlineExecutor run;
            driver.step(run, 60);
            return driver.session.unit_state(body)->position != start;
        }
    };
    const auto launcher = [&](Scene scene) {
        Launcher result{Driver(std::move(scene))};
        result.body = find_ids(result.driver.session).a;
        const auto all = result.driver.session.land_movement()->members();
        const auto found = std::ranges::find(all, result.body, &LandMovingMember::object);
        if (found == all.end()) throw std::runtime_error("missing launcher");
        result.root = result.driver.session.land_movement()->squads()[found->squad].object;
        return result;
    };
    const auto take_over = [&](Launcher& run, const AbilityKind kind) {
        must(run.driver.session.submit({{run.driver.session.completed_tick(), 2, run.driver.sequence++}, {2},
            AbilityPayload{kind, AbilityAction::activate, run.body}}));
        run.driver.step(serial);
        expect(run.driver.session.unit_state(run.body)->owner == 2, "setup: the launcher changed owner");
    };
    // #12464: a bribe keeps the switch, the clock and the lock; the order is the switch's stop at the clock's tick.
    for (const int phase : {0, 1, 2}) {
        auto run = launcher(launcher_scene(Clone::deploys));
        run.command(1, deploy);
        run.driver.step(serial, phase == 1 ? 3 : 30);
        if (phase == 2) {
            run.command(1, pack);
            run.driver.step(serial, 2);
        }
        const auto before = run.member();
        take_over(run, AbilityKind::tactical_bribe);
        const auto after = run.member();
        const auto order = run.driver.session.unit_state(run.body)->order;
        expect(after.state == before.state && after.gates.animation_prevents_movement
            && slot_of(run.driver.session, run.body, AbilityKind::deploy).active == (phase != 2)
            && order.kind == OrderKind::stop && run.driver.session.unit_state(run.root)->order == order,
            "WLAB-84: a bribed launcher keeps its deployment for the new owner");
        check_control_restore(run.driver, "WLAB-84: a save right after the bribe of a deploying, deployed or packing launcher loads");
        run.driver.step(serial, 40);
        check_control_restore(run.driver, "WLAB-84: a save after the bribed launcher's clip loads");
        if (phase != 2) {
            run.command(2, pack);
            run.driver.step(serial, 10);
        }
        expect(run.member().state == LandWalkState::stopped && run.moves(2),
            "WLAB-84: the new owner packs the bribed launcher up and moves it");
    }
    // #12462: a theft keeps the deployment when the captured type deploys with the same clip, else the vehicle stands free.
    for (const auto stolen : {Clone::deploys, Clone::other_clip, Clone::no_deploy}) {
        auto run = launcher(launcher_scene(stolen));
        run.command(1, deploy);
        run.driver.step(serial, 30);
        take_over(run, AbilityKind::capture_vehicle);
        const auto member = run.member();
        expect(run.driver.session.unit_state(run.body)->type_id == clone, "setup: the stolen launcher is the captured type");
        if (stolen == Clone::deploys) {
            expect(member.state == LandWalkState::deployed && slot_of(run.driver.session, run.body, AbilityKind::deploy).active,
                "WLAB-84: a captured type with the same clip stays deployed");
        } else {
            expect(member.state == LandWalkState::stopped && !member.gates.animation_prevents_movement
                && member.deployment_frame == Fixed{}, "WLAB-84: a captured type without the clip stands free");
        }
        check_control_restore(run.driver, "WLAB-84: a save right after the theft of a deployed launcher loads");
        if (stolen == Clone::deploys) {
            run.command(2, pack);
            run.driver.step(serial, 10);
            check_control_restore(run.driver, "WLAB-84: a save after the thief packs the launcher up loads");
        }
        expect(run.moves(2), "WLAB-84: the stolen launcher obeys its new owner");
        check_control_restore(run.driver, "WLAB-84: a save of the moving stolen launcher loads");
    }
    {
        auto run = launcher(launcher_scene(Clone::deploys));
        take_over(run, AbilityKind::capture_vehicle);
        expect(run.moves(2), "WLAB-34: a packed stolen launcher still moves");
        check_control_restore(run.driver, "WLAB-34: a save of the packed stolen launcher loads");
    }
}

void land_attacks(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const auto kind : {AbilityKind::force_telekinesis, AbilityKind::force_whirlwind}) {
        const bool hold = kind == AbilityKind::force_telekinesis;
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto ability = row(kind, 0, 20);
        ability.gui_activated_ability_name = "synthetic-attack";
        scene.content.abilities.profiles.front().abilities = {ability};
        auto& attack = scene.content.land.attacks[member_a].emplace_back();
        attack.name = ability.gui_activated_ability_name;
        attack.kind = kind;
        attack.range.activation_max = whole(1200);
        attack.filter.applicable_types = {enemy_member};
        attack.chance = whole(1);
        attack.interval = 2;
        attack.percentage = hold ? Fixed::from_ratio(1, 4).value() : Fixed{};
        attack.amount = whole(5);
        attack.radius = whole(1200);
        attack.travel = 4;
        scene.content.land.telekinesis_targets = {enemy_member};
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        EntityId enemy{};
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) enemy = unit.entity_id;
        if (hold) {
            // Exercise the same physical caster on different frames. Equality refuses the
            // roll, while one raw unit more admits it without changing seed or frame.
            for (const auto frame : {0U, 3U}) {
                CombatRandom roll(driver.scene.setup.seed, frame, ids.a, land_attack_activation_slot);
                const auto draw = roll.uniform(0, static_cast<std::uint32_t>(Fixed::scale - 1));
                expect(draw > 0 && draw + 1 < Fixed::scale, "both activation thresholds are fractional");
                for (const bool admitted : {false, true}) {
                    auto trial = driver.scene;
                    trial.content.land.attacks.at(member_a).front().chance = Fixed::from_raw(draw + (admitted ? 1 : 0));
                    Driver probe(std::move(trial));
                    probe.step(serial, frame);
                    probe.order({ids.container}, {kind, AbilityAction::activate, enemy});
                    probe.step(serial);
                    expect(probe.diagnostics == (admitted ? 0U : 1U)
                        && slot_of(probe.session, ids.a, kind).ready_tick == (admitted ? frame + 20 : 0U),
                        "Telekinesis strictly compares the physical caster roll and recharges only on success");
                }
            }
        } else {
            const auto wave = [&](const sim::PartitionExecutor& executor) {
                auto trial = driver.scene;
                for (EntityId id = 3; id <= 6; ++id) {
                    auto company = trial.setup.units[1];
                    company.entity_id = id;
                    company.position = {whole(100 * id), whole(400), {}};
                    trial.setup.units.push_back(company);
                }
                Driver probe(std::move(trial));
                probe.order({ids.container}, {kind, AbilityAction::activate});
                probe.step(executor, 3);
                const auto mid = checkpoint_bytes(probe.session);
                probe.step(executor, 3);
                std::size_t hit{};
                for (const auto& unit : probe.session.snapshot()->instances())
                    if (unit.type_id == enemy_member && probe.session.durability_state(unit.entity_id)->hull == whole(99995)) ++hit;
                expect(!probe.diagnostics && hit == 5, "Whirlwind hits every enemy squad once across partitions");
                return std::pair{mid, probe.session.canonical_state_bytes()};
            };
            const auto baseline = wave(serial);
            platform::ThreadWorkerAdapter threads(4);
            test_support::ReverseOrderExecutor reverse(4);
            expect(wave(threads) == baseline && wave(reverse) == baseline,
                "Whirlwind preserves its victim list and final state across parallel and reversed partitions");
        }
        const auto cast = [&](EntityId target) {
            driver.order({ids.container}, {kind, AbilityAction::activate, target});
            driver.step(serial);
        };
        if (hold) cast(ids.b);
        else {
            driver.order({2}, {kind, AbilityAction::activate});
            driver.step(serial);
        }
        expect(driver.diagnostics == 1 && !slot_of(driver.session, ids.a, kind).ready_tick,
            "a friendly hold and a wave on an unowned company fail before recharge");
        const auto start = driver.session.completed_tick();
        cast(hold ? enemy : invalid_entity_id);
        expect(driver.diagnostics == 1 && slot_of(driver.session, ids.a, kind).ready_tick == start + 20
            && driver.session.durability_state(enemy)->hull == whole(100000),
            "a named physical holder starts recharge before the first pulse or distant wave hit");
        const auto casts = cues_of(driver.session, Moment::activated);
        const auto lifted = cues_of(driver.session, Moment::lifted);
        expect(casts.size() == 1 && casts.front().object == ids.a && casts.front().kind == kind && lifted.size() == (hold ? 1U : 0U)
            && (!hold || (lifted.front().object == enemy && lifted.front().caster == ids.a && lifted.front().holder == member_a)),
            "WLAB-85: one cue on the caster, and a hold lifts its target");
        const auto bytes = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(bytes,
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        for (int step = 0; step < 4; ++step) {
            driver.step(serial);
            take(resumed.session.step(serial));
        }
        expect(driver.session.durability_state(enemy)->hull == whole(hold ? 49990 : 99995)
            && driver.session.durability_state(ids.b)->hull == whole(100000)
            && checkpoint_bytes(resumed.session) == checkpoint_bytes(driver.session),
            "a restored hold deals two max-health pulses and a restored expanding wave hits once");
        expect(cues_of(driver.session, Moment::damaged).size() == (hold ? 2U : 0U)
            && cues_of(resumed.session, Moment::damaged).size() == (hold ? 2U : 0U)
            && cues_of(resumed.session, Moment::lifted).empty(),
            "WLAB-85: every damage step sounds, and a load does not lift the target again");
        cast(hold ? enemy : invalid_entity_id);
        expect(driver.diagnostics == 2 && last_mentions(driver, "recharg"),
            "recharge blocks a second cast");
    }
}

// WAB-36, WLAB-80: an autofired targeted ability is used on the squad's own attack target.
void autofired_targeted_abilities(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    constexpr auto first = AbilityKind::saber_throw, second = AbilityKind::infection;
    enum class Seat { engine, human };
    const auto make = [&](const Seat seat, const bool supported, const std::int64_t first_reach) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto& unit = scene.content.abilities.profiles.front();
        unit.abilities.clear();
        for (const auto kind : {first, second}) {
            auto ability = row(kind, 0, 20);
            ability.supports_autofire = supported;
            ability.gui_activated_ability_name = kind == first ? "synthetic-first" : "synthetic-second";
            unit.abilities.push_back(ability);
            auto& attack = scene.content.land.attacks[member_a].emplace_back();
            attack.name = ability.gui_activated_ability_name;
            attack.kind = kind;
            attack.range.activation_max = whole(kind == first ? first_reach : 1200);
            attack.filter.applicable_types = {enemy_member};
            attack.chance = whole(1);
            attack.interval = 2;
            attack.amount = whole(5);
            attack.radius = whole(1200);
            attack.travel = 4;
            attack.max_victims = 1;
            attack.speed = whole(20);
        }
        if (seat == Seat::human) scene.content.abilities.humans = {1};
        scene.setup.units[1].position = {whole(300), whole(150), {}};
        return scene;
    };
    const auto ready = [](const Driver& driver, const AbilityKind kind) {
        return slot_of(driver.session, find_ids(driver.session).a, kind).ready_tick;
    };
    const auto attack = [](Driver& driver) {
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {1}, AttackPayload{2}}));
    };
    const auto fires = [&](const sim::PartitionExecutor& executor) {
        Driver driver(make(Seat::engine, true, 1200));
        attack(driver);
        driver.step(executor, 2); // the attack order takes its target on the first tick
        const auto once = ready(driver, first);
        expect(once != 0 && ready(driver, second) == 0,
            "WAB-36: the first authored ability takes the target and ends the unit's pass");
        driver.step(executor, 60);
        expect(ready(driver, first) > once, "WAB-36: autofire uses the ability again after its recharge");
        expect(driver.diagnostics == 0, "WAB-36: an engine switch that is refused is not reported");
        expect(take(parse_replay(take(write_replay(driver.session.record())))).commands.size() == 1,
            "WAB-36: an autofired switch is not a recorded command");
        return driver.session.canonical_state_bytes();
    };
    const auto baseline = fires(serial);
    for (const unsigned workers : {2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(fires(threads) == baseline, "WAB-36: land autofire gives the same battle on any worker count");
    }
    {
        Driver driver(make(Seat::engine, true, 1));
        attack(driver);
        driver.step(serial, 2);
        expect(ready(driver, first) == 0 && ready(driver, second) != 0,
            "WAB-36: an ability whose range refuses the target leaves the pass to the next one");
    }
    {
        Driver driver(make(Seat::engine, false, 1200));
        attack(driver);
        driver.step(serial, 5);
        expect(ready(driver, first) == 0 && ready(driver, second) == 0, "AB-40: only an ability with Supports_Autofire joins");
    }
    Driver driver(make(Seat::human, true, 1200));
    attack(driver);
    driver.step(serial, 5);
    expect(ready(driver, first) == 0 && ready(driver, second) == 0, "AB-40: human units with no autofire defaults wait for the toggle");
    driver.order({1}, {second, AbilityAction::autofire_on});
    driver.step(serial, 2);
    expect(ready(driver, first) == 0 && ready(driver, second) != 0, "AB-40: autofire switched on uses that ability alone");
}

// WLAB-55: the attack form of a drain. Its caster's own gun may not shoot the victim, as on the stock hover craft that has one.
void land_directed_drain(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    auto scene = make_scene(terrain);
    auto& drain = scene.content.land.attacks[member_a].emplace_back();
    drain.kind = AbilityKind::drain_life;
    drain.name = "synthetic-directed-drain";
    drain.radius = whole(1200);
    drain.filter.applicable_types = {enemy_member};
    drain.charge_frames = 2;
    drain.amount = whole(5);
    drain.duration = 4;
    drain.max_victims = 1;
    for (auto& gun : scene.content.combat.profiles) {
        if (gun.type_id == enemy_member) { gun.category_bits = 1; gun.weapons.clear(); }
        for (auto& weapon : gun.weapons) weapon.category_restrictions = 1;
    }
    const auto far_away = scene;
    scene.setup.units[1].position = {whole(250), whole(150), {}};
    const auto target_of = [](const Driver& driver) {
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) return unit.entity_id;
        throw std::runtime_error("missing drain target");
    };
    const auto attack = [](Driver& driver, const EntityId target) {
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {1}, AttackPayload{target}}));
    };
    expect(!scene.content.land.attack(member_a, drain.kind), "a directed drain has no manual handler");
    // One caster alone, as the stock hover craft: its guns reach 300 (and a squad's margin of 10), its drain 340 (and the enemy's hard radius of 2.8).
    const auto solo = [&](const std::int64_t enemy_x) {
        auto alone = far_away;
        auto& company = alone.content.land.companies.front();
        company.company.members.pop_back(); company.members.pop_back();
        company.company.max_squad_size = 1;
        auto& beam = alone.content.land.attacks.at(member_a).front();
        beam.duration = 9000; beam.radius = whole(340);
        alone.setup.units[1].position = {whole(enemy_x), whole(150), {}};
        return alone;
    };
    const auto beams_of = [](const Driver& driver) { return driver.session.snapshot()->land_beams().size(); };
    const auto gap_of = [&](const Driver& driver) {
        return Fixed::from_raw(driver.session.unit_state(target_of(driver))->position.x.raw()
            - driver.session.unit_state(find_ids(driver.session).a)->position.x.raw());
    };
    {
        // The order alone is not the drain's only chance: the caster walks up first.
        Driver walk(solo(700));
        const auto target = target_of(walk);
        attack(walk, 2);
        walk.step(serial);
        expect(walk.session.durability_state(target)->hull == whole(100000) && beams_of(walk) == 0,
            "a drain ordered from beyond its radius does not start there");
        for (int step = 0; step < 900 && beams_of(walk) == 0; ++step) walk.step(serial);
        expect(beams_of(walk) == 1 && walk.session.durability_state(target)->hull == whole(99995)
            && gap_of(walk) > whole(325) && gap_of(walk) <= whole(343),
            "an ordered drain starts at the drain radius, before the attack range is reached");
        walk.step(serial, 60);
        const auto stood = gap_of(walk);
        walk.step(serial, 90);
        expect(beams_of(walk) == 1 && stood > whole(311) && gap_of(walk) == stood, "the caster stays where its drain started");
    }
    const auto walking = [](Driver& driver) {
        const auto& land = *checkpoint_detail::Access::state_for_testing(driver.session).land;
        for (const auto& squad : land.movement.squads())
            if (squad.object == 1) return squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering
                || squad.order == LandMoveOrder::yielded || land.searches.contains(squad.object);
        throw std::runtime_error("missing drain caster");
    };
    const auto move = [](Driver& driver, const std::int64_t x) {
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {1}, MovePayload{{whole(x), whole(150), {}}}}));
    };
    {
        // The kind of the move order outlives the walk. It keeps the caster from draining on the way, not once it stands there.
        auto unarmed = solo(700);
        for (auto& gun : unarmed.content.combat.profiles) gun.weapons.clear();
        Driver mover(std::move(unarmed));
        const auto target = target_of(mover);
        const auto hull = [&] { return mover.session.durability_state(target)->hull; };
        const auto arrives = [&](const std::string& name) {
            bool passed = false, early = false;
            for (int step = 0; step < 900; ++step) {
                mover.step(serial);
                if (!walking(mover)) { if (beams_of(mover) != 0) break; continue; }
                passed = passed || gap_of(mover) < whole(290);
                early = early || beams_of(mover) != 0;
            }
            expect(passed && !early, (name + ": a caster under a plain move starts no drain on its way").c_str());
            expect(beams_of(mover) == 1 && !walking(mover), (name + ": it drains the enemy it finds where it arrives").c_str());
            const auto before = hull();
            mover.step(serial, 60);
            expect(hull().raw() == before.raw() - whole(300).raw() && beams_of(mover) == 1,
                (name + ": the drain keeps running without a new order").c_str());
        };
        move(mover, 500);
        arrives("move");
        move(mover, 430);
        const auto before = hull();
        mover.step(serial);
        expect(beams_of(mover) == 0 && hull() == before, "a move order ends the drain that runs");
        arrives("second move");
    }
    {
        // Only a unit with a turret looks for targets on a plain move. It stops for the drain.
        auto armed = solo(700);
        for (auto& gun : armed.content.combat.profiles) {
            if (gun.type_id != member_a) continue;
            auto& weapon = gun.weapons.front();
            weapon.category_restrictions = 0;
            weapon.object_turret_required = true;
            auto& pivot = weapon.object_turret.emplace();
            pivot.speed = whole(30); pivot.yaw_extent = whole(180); pivot.pitch_extent = whole(90);
            pivot.axes = {sim::math::Vec3{whole(1), {}, {}}, sim::math::Vec3{{}, whole(1), {}}, sim::math::Vec3{{}, {}, whole(1)}};
            weapon.muzzles = {{whole(1), {}, whole(1)}};
        }
        Driver tank(std::move(armed));
        move(tank, 600);
        for (int step = 0; step < 900 && beams_of(tank) == 0; ++step) tank.step(serial);
        tank.step(serial, 120);
        expect(beams_of(tank) == 1 && !walking(tank) && gap_of(tank) > whole(200),
            "a caster with a turret finds a target on its way and stops to drain it");
    }
    {
        // A building has no order and no squad: the target its weapon scan holds is the one it drains.
        constexpr TypeId node = 17;
        auto post = far_away;
        post.content.land.point_objects = {node};
        post.content.land.attacks[node] = post.content.land.attacks.at(member_a);
        auto& beam = post.content.land.attacks.at(node).front();
        beam.duration = 9000; beam.radius = whole(240);
        auto gun = post.content.combat.profiles.front();
        gun.type_id = node; gun.max_attack_distance = whole(240);
        for (auto& weapon : gun.weapons) weapon.category_restrictions = 0;
        post.content.combat.profiles.push_back(gun);
        post.content.combat.footprints.push_back({node, whole(2), whole(2), whole(2)});
        auto health = post.content.durability.profiles.front();
        health.type_id = node;
        post.content.durability.profiles.push_back(health);
        post.setup.units[0].type_id = node;
        post.setup.units[1].position = {whole(600), whole(150), {}};
        Driver station(std::move(post));
        const auto target = target_of(station);
        const auto hull = [&] { return station.session.durability_state(target)->hull; };
        const auto order = [&](const std::int64_t x) {
            must(station.session.submit({{station.session.completed_tick(), 2, station.sequence++}, {2},
                MovePayload{{whole(x), whole(150), {}}}}));
        };
        station.step(serial, 60);
        expect(beams_of(station) == 0 && hull() == whole(100000), "a building does not drain beyond its radius");
        order(320);
        for (int step = 0; step < 900 && beams_of(station) == 0; ++step) station.step(serial);
        const auto beams = station.session.snapshot()->land_beams();
        expect(beams.size() == 1 && beams[0].caster == 1 && beams[0].victim == target && beams[0].directed,
            "a building drains the enemy that comes into its reach");
        const auto before = hull();
        station.step(serial, 60);
        expect(before.raw() - hull().raw() >= whole(300).raw() && beams_of(station) == 1, "a building's drain keeps running");
        auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(station.session),
            checkpoint::tactical_identities(station.scene.setup.content_identity), factory(station.scene.content), serial));
        station.step(serial, 20);
        for (int step = 0; step < 20; ++step) take(resumed.session.step(serial));
        expect(checkpoint_bytes(resumed.session) == checkpoint_bytes(station.session), "a building's drain goes on after a restore");
        order(700);
        station.step(serial, 240);
        const auto after = hull();
        station.step(serial, 30);
        expect(beams_of(station) == 0 && hull() == after, "a victim that leaves the radius ends the building's drain");
    }
    {
        auto found = scene;
        found.content.land.attacks.at(member_a).front().duration = 9000;
        for (auto& gun : found.content.combat.profiles) gun.weapons.clear();
        Driver idle(std::move(found));
        const auto target = target_of(idle);
        idle.step(serial, 90);
        expect(idle.session.durability_state(target)->hull < whole(100000) && idle.session.snapshot()->land_beams().size() == 1,
            "a target the squad found by itself is drained without an order");
    }
    {
        auto retreat = scene;
        auto& beam = retreat.content.land.attacks.at(member_a).front();
        beam.duration = 300;
        beam.radius = whole(140);
        retreat.setup.units[1].position = {whole(230), whole(150), {}};
        Driver chase(std::move(retreat));
        const auto target = target_of(chase);
        attack(chase, 2);
        chase.step(serial, 3);
        expect(chase.session.durability_state(target)->hull == whole(99985), "a close target is drained from the first frame");
        must(chase.session.submit({{3, 2, chase.sequence++}, {2}, MovePayload{{whole(800), whole(150), {}}}}));
        chase.step(serial, 120);
        const auto after = chase.session.durability_state(target)->hull;
        chase.step(serial, 10);
        expect(chase.session.unit_state(target)->position.x > whole(350) && after < whole(99985)
            && chase.session.durability_state(target)->hull == after && chase.session.snapshot()->land_beams().empty(),
            "a directed drain drops a retreating victim before its duration expires");
    }
    {
        auto retarget = scene;
        retarget.content.land.attacks.at(member_a).front().duration = 9000;
        auto other = retarget.setup.units.back();
        other.entity_id = 3;
        other.position = {whole(300), whole(250), {}};
        retarget.setup.units.push_back(other);
        Driver probe(std::move(retarget));
        const auto caster = find_ids(probe.session);
        auto& land = *checkpoint_detail::Access::state_for_testing(probe.session).land;
        const auto victim = [&](EntityId company) {
            for (const auto& member : land.movement.members())
                if (land.movement.squads()[member.squad].object == company) return member.object;
            throw std::runtime_error("missing drain target");
        };
        const auto first = victim(2), second = victim(3);
        const auto hulls = [&](const std::int64_t a, const std::int64_t b) {
            return probe.session.durability_state(first)->hull == whole(a) && probe.session.durability_state(second)->hull == whole(b);
        };
        attack(probe, 2);
        probe.step(serial);
        expect(hulls(99995, 100000), "the first directed drain selects its ordered victim");
        expect(!land.held_by_attack(caster.a), "a directed drain stops its caster without a persistent lock");
        attack(probe, 3);
        probe.step(serial, 2);
        expect(hulls(99995, 100000), "a new target releases the old victim at once and the caster rests");
        probe.step(serial);
        expect(hulls(99995, 99995), "the rested caster drains its new target");
        attack(probe, 3);
        probe.step(serial, 2);
        expect(hulls(99995, 99985), "a repeated order neither ends the drain nor adds a second one");
    }
    const auto fight = [&](const sim::PartitionExecutor& executor, const bool check) {
        Driver driver(scene);
        const auto enemy = target_of(driver);
        const auto caster = find_ids(driver.session).a;
        const auto hull = [&] { return driver.session.durability_state(enemy)->hull; };
        attack(driver, 2);
        driver.step(executor);
        const auto beams = driver.session.snapshot()->land_beams();
        if (check) expect(hull() == whole(99995) && beams.size() == 1 && beams[0].caster == caster && beams[0].victim == enemy
            && beams[0].directed, "the drain hits in its first frame and the snapshot names both ends");
        driver.step(executor, 3);
        if (check) expect(hull() == whole(99980) && driver.session.snapshot()->land_beams().empty(), "the drain ends with its duration");
        driver.step(executor);
        if (check) {
            expect(hull() == whole(99980), "the charging time is a rest after the drain");
            auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(driver.session),
                checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
            Driver twin(scene);
            attack(twin, 2);
            twin.step(serial, 7);
            for (int step = 0; step < 2; ++step) take(resumed.session.step(serial));
            expect(checkpoint_bytes(resumed.session) == checkpoint_bytes(twin.session), "a restored rest ends on the same frame");
        }
        driver.step(executor);
        if (check) expect(hull() == whole(99975), "the rested caster starts again without a new order");
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {1}, StopPayload{}}));
        driver.step(executor, 20);
        if (check) expect(hull() == whole(99975), "ending the attack ends its drain");
        return checkpoint_bytes(driver.session);
    };
    const auto expected = fight(serial, true);
    for (const unsigned workers : {2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(fight(threads, false) == expected, "WLAB-55: a directed drain gives the same battle on any worker count");
    }
}

void land_drain_and_stun(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const auto kind : {AbilityKind::drain_life, AbilityKind::stun, AbilityKind::area_effect_stun}) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto ability = row(kind, 0, 20);
        ability.gui_activated_ability_name = "synthetic-wave";
        scene.content.abilities.profiles.front().abilities = {ability};
        auto& attack = scene.content.land.attacks[member_a].emplace_back();
        attack.name = ability.gui_activated_ability_name;
        attack.kind = kind;
        attack.filter.applicable_types = {enemy_member};
        attack.duration = 4;
        attack.amount = whole(5);
        attack.radius = whole(1200);
        attack.max_victims = 1;
        scene.content.land.stunnable_types = {enemy_member};
        if (kind == AbilityKind::area_effect_stun) {
            for (const auto& [deep, mode] : {std::pair{false, 1u}, std::pair{true, 1u}, std::pair{true, 0u}}) {
                auto trial = scene;
                LandTerrainInput input;
                input.width = 48; input.height = 40; input.spacing = whole(20);
                input.movement_masks = {{"walker", walker}};
                input.heights.resize(48 * 40); input.surfaces.resize(48 * 40); input.passability.assign(48 * 40, clear);
                input.water = LandWaterPlane{deep ? whole(1) : Fixed::from_ratio(1, 2).value(), mode};
                trial.content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(input))));
                trial.content.land.destroy_stunned_over_water = {enemy_member};
                trial.content.land.stunnable_types.clear();
                auto cloak = row(AbilityKind::stealth, 60, 9);
                cloak.gui_activated_ability_name = "Hide";
                auto& profiles = trial.content.abilities.profiles;
                auto& holder = *profiles.insert(profiles.end() - 1, profile(enemy_member, {cloak}));
                auto& handler = holder.special.emplace_back();
                handler.kind = SpecialAbilityKind::stealth;
                handler.style = SpecialActivationStyle::user_input;
                handler.name = cloak.gui_activated_ability_name;
                Driver blast(std::move(trial));
                EntityId victim{};
                for (const auto& unit : blast.session.snapshot()->instances())
                    if (unit.type_id == enemy_member) victim = unit.entity_id;
                must(blast.session.submit({{0, 2, 1}, {2}, AbilityPayload{AbilityKind::stealth, AbilityAction::activate}}));
                blast.step(serial);
                expect(blast.session.ability_state(victim)->stealth_on, "collateral target starts cloaked");
                blast.order({1}, {kind, AbilityAction::activate});
                blast.step(serial);
                const auto state = blast.session.ability_state(victim);
                expect(deep && mode != 0 ? !blast.session.unit_state(victim) : state && !state->stealth_on,
                    "an unstunnable victim loses stealth and sinks only in enabled water deeper than half a unit");
            }
        }
        if (kind == AbilityKind::drain_life) {
            for (const bool heal : {false, true}) {
                auto cast = scene;
                cast.content.land.attacks.at(member_a).front().heal = heal;
                Driver probe(std::move(cast));
                const auto caster = find_ids(probe.session);
                must(probe.session.submit({{0, 1, probe.sequence++}, {caster.a}, DamagePayload{whole(12)}}));
                probe.step(serial);
                probe.order({caster.container}, {kind, AbilityAction::activate});
                probe.step(serial);
                expect(checkpoint_detail::Access::state_for_testing(probe.session).land->held_by_attack(caster.a)
                    && probe.session.durability_state(caster.a)->hull == whole(heal ? 99993 : 99988),
                    "manual Drain locks its caster and heals only when authored");
                probe.step(serial, 4);
                expect(!checkpoint_detail::Access::state_for_testing(probe.session).land->held_by_attack(caster.a)
                    && probe.session.durability_state(caster.a)->hull == whole(heal ? 100000 : 99988),
                    "manual Drain releases the caster and caps healing at full hull");
            }
        } else {
            auto travelling = scene;
            travelling.content.abilities.profiles.front().abilities.front().recharge_frames = 4;
            auto& wave = travelling.content.land.attacks.at(member_a).front();
            wave.travel = 4;
            wave.duration = 8;
            Driver probe(std::move(travelling));
            EntityId victim{};
            for (const auto& unit : probe.session.snapshot()->instances())
                if (unit.type_id == enemy_member) victim = unit.entity_id;
            const auto identities = checkpoint::tactical_identities(probe.scene.setup.content_identity);
            const auto held = [&](TacticalSession& session) {
                return checkpoint_detail::Access::state_for_testing(session).land->held_by_attack(victim);
            };
            probe.order({1}, {kind, AbilityAction::activate});
            probe.step(serial);
            auto flight = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(probe.session), identities,
                factory(probe.scene.content), serial));
            expect(!held(flight.session), "an in-flight wave does not stun a distant victim early");
            probe.step(serial, 3);
            for (int i = 0; i < 3; ++i) take(flight.session.step(serial));
            expect(held(flight.session) && checkpoint_bytes(flight.session) == checkpoint_bytes(probe.session),
                "a restored travelling wave reaches the same victim at the same tick");
            auto hit = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(probe.session), identities,
                factory(probe.scene.content), serial));
            expect(held(hit.session), "a checkpoint after impact preserves the victim lock");
            probe.order({1}, {kind, AbilityAction::activate});
            probe.step(serial, 8);
            for (int i = 0; i < 8; ++i) take(hit.session.step(serial));
            expect(!probe.diagnostics && held(probe.session) && !held(hit.session),
                "a second wave refreshes the lock beyond the original expiry");
            probe.step(serial, 4);
            expect(!held(probe.session), "the refreshed stun expires");
        }
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        EntityId enemy{};
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) enemy = unit.entity_id;
        driver.order({ids.container}, {kind, AbilityAction::activate});
        driver.step(serial);
        expect(!driver.diagnostics && slot_of(driver.session, ids.a, kind).ready_tick == 20,
            "a delegated drain or stun starts the physical slot's timer");
        const auto bytes = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(bytes,
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        driver.order({ids.container}, {kind, AbilityAction::activate});
        driver.step(serial);
        expect(driver.diagnostics == 1 && last_mentions(driver, "recharg"), "no second wave during recharge");
        if (kind != AbilityKind::drain_life) {
            const auto before = driver.session.unit_state(enemy)->position;
            must(driver.session.submit({{driver.session.completed_tick(), 2, driver.sequence++}, {2},
                MovePayload{{whole(900), whole(780), {}}}}));
            driver.step(serial, 2);
            expect(driver.session.unit_state(enemy)->position == before
                && driver.session.durability_state(enemy)->hull == whole(100000),
                "a stunnable victim cannot walk during the wave hold and takes no damage");
            driver.step(serial, 60);
            expect(driver.session.unit_state(enemy)->position != before, "movement resumes after stun expiry");
        } else {
            driver.step(serial, 6);
            expect(driver.session.durability_state(enemy)->hull == whole(99980)
                && driver.session.durability_state(ids.b)->hull == whole(100000),
                "drain damages the hostile victim exactly once per service for the authored duration");
        }
        for (int step = 0; step < 6; ++step) take(resumed.session.step(serial));
        expect(resumed.session.durability_state(enemy)->hull == driver.session.durability_state(enemy)->hull,
            "ongoing area effects retain victim identity and expiry on restore");
    }
}

// WLAB-42: the heading of a Force lightning cast in a company and alone, a load in the middle of it, and its early end.
void land_lightning_facing(const std::shared_ptr<const LandTerrain>& terrain) {
    const auto kind = AbilityKind::force_lightning;
    auto scene = make_scene(terrain);
    scene.content.land.ability_effects = make_land_ability_effects();
    auto ability = row(kind, 0, 20);
    ability.gui_activated_ability_name = "synthetic-lightning";
    scene.content.abilities.profiles.front().abilities = {ability};
    auto& attack = scene.content.land.attacks[member_a].emplace_back();
    attack.name = ability.gui_activated_ability_name;
    attack.kind = kind;
    attack.style = LandAttackStyle::manual;
    attack.range.activation_max = whole(1200);
    attack.filter.applicable_types = {enemy_member};
    attack.interval = 2;
    attack.chance = whole(1);
    attack.max_victims = 1;
    attack.cast_frames = 6;
    attack.bolt_frames = 2;
    auto lone = scene; // the caster is the only body of its squad
    auto& company = lone.content.land.companies.front();
    company.company.members.pop_back();
    company.members.pop_back();
    company.company.max_squad_size = 1;
    const auto body = [](TacticalSession& session, const EntityId id) {
        const auto members = session.land_movement()->members();
        const auto found = std::ranges::find(members, id, &LandMovingMember::object);
        if (found == members.end()) throw std::runtime_error("missing lightning caster");
        return *found;
    };
    const auto held = [](TacticalSession& session, const EntityId id) {
        return checkpoint_detail::Access::state_for_testing(session).land->held_by_attack(id);
    };
    struct Result {
        std::vector<Fixed> facings;
        std::vector<Bytes> bytes;
        std::vector<std::string> hashes;
        bool operator==(const Result&) const = default;
    };
    enum class Case { company, lone, caster_dies };
    const auto cast = [&](const sim::PartitionExecutor& executor, const Case which, const bool check) {
        Driver driver(which == Case::lone ? lone : scene);
        const auto caster = find_ids(driver.session).a;
        EntityId victim{};
        for (const auto& unit : driver.session.snapshot()->instances()) if (unit.type_id == enemy_member) victim = unit.entity_id;
        driver.order({1}, {kind, AbilityAction::activate, victim});
        driver.step(executor);
        Result result;
        const auto faced = body(driver.session, caster).facing;
        const auto note = [&] {
            result.facings.push_back(body(driver.session, caster).facing);
            result.bytes.push_back(checkpoint_bytes(driver.session));
            result.hashes.push_back(driver.session.state_sha256());
        };
        note();
        const auto shown = driver.session.snapshot()->land_beams();
        const std::vector<LandBeamView> rows(shown.begin(), shown.end());
        // The victim stands at (800, 700) and the caster at about (150, 150): a little under an eighth of a turn.
        if (check) expect(!driver.diagnostics && !driver.session.unit_state(victim) && rows.size() == 1 && held(driver.session, caster)
            && faced > Fixed::from_ratio(1, 10).value() && faced < Fixed::from_ratio(3, 20).value(),
            "WLAB-42: the caster faces its victim in the service of the order");
        const auto finish = rows.empty() ? driver.session.completed_tick() : rows.front().finish;
        driver.step(executor, 2);
        note();
        const auto saved = checkpoint_bytes(driver.session);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), executor));
        if (check) {
            const auto again = loaded.session.snapshot()->land_beams();
            expect(!rows.empty() && std::equal(again.begin(), again.end(), rows.begin(), rows.end()),
                "WLAB-42: the first snapshot after a load shows the running cast");
            expect(checkpoint_bytes(loaded.session) == saved && loaded.session.state_sha256() == driver.session.state_sha256(),
                "the snapshot published after the land section changes neither the save nor a hash");
        }
        if (which == Case::caster_dies) {
            must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {caster}, DamagePayload{whole(200000)}}));
            driver.step(executor, 2);
            if (check) expect(!driver.session.unit_state(caster) && !held(driver.session, caster)
                && driver.session.snapshot()->land_beams().empty(), "WLAB-42: the death of the caster ends the cast");
            result.bytes.push_back(checkpoint_bytes(driver.session));
            result.hashes.push_back(driver.session.state_sha256());
            return result;
        }
        while (driver.session.completed_tick() < finish) {
            driver.step(executor);
            static_cast<void>(take(loaded.session.step(executor)));
            note();
        }
        if (check) expect(held(driver.session, caster) && std::ranges::all_of(result.facings, [&](const Fixed at) { return at == faced; }),
            "WLAB-42: the caster keeps its heading for the whole clip, although its victim is dead");
        driver.step(executor, 5);
        for (int step = 0; step < 5; ++step) static_cast<void>(take(loaded.session.step(executor)));
        note();
        if (check) {
            expect(checkpoint_bytes(loaded.session) == checkpoint_bytes(driver.session), "a restored cast ends in the same battle");
            expect(!held(driver.session, caster), "WLAB-42: the cast lets go of its caster when the clip ends");
            // The company still faces where it did. Its member stands in its place and has no reason to turn.
            expect(result.facings.back() == faced, "a caster that stands in its place does not turn back after the clip");
        }
        return result;
    };
    const sim::InlineExecutor serial;
    for (const auto which : {Case::company, Case::lone, Case::caster_dies}) {
        const auto expected = cast(serial, which, true);
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            expect(cast(threads, which, false) == expected, "WLAB-42: a cast gives the same headings, saves and hashes at 1/2/4/8 workers");
            test_support::ReverseOrderExecutor reverse(workers);
            expect(cast(reverse, which, false) == expected, "WLAB-42: a cast gives the same battle with reversed partitions");
        }
    }
}

// WLAB-42: the cast ends with the last body its bolts hold on to, and with the clip when a body outlasts that.
void land_lightning_bodies(const std::shared_ptr<const LandTerrain>& terrain) {
    const auto kind = AbilityKind::force_lightning;
    auto scene = make_scene(terrain);
    scene.content.land.ability_effects = make_land_ability_effects();
    auto ability = row(kind, 0, 20);
    ability.gui_activated_ability_name = "synthetic-lightning";
    scene.content.abilities.profiles.front().abilities = {ability};
    auto& attack = scene.content.land.attacks[member_a].emplace_back();
    attack.name = ability.gui_activated_ability_name;
    attack.kind = kind;
    attack.style = LandAttackStyle::manual;
    attack.range.activation_max = whole(1200);
    attack.filter.applicable_types = {enemy_member, member_b};
    attack.interval = 2;
    attack.chance = whole(1);
    attack.radius = whole(200);
    attack.max_victims = 8;
    attack.cast_frames = 6;
    attack.bolt_frames = 2;
    // A second company of the enemy stands beside the first one. Its two bodies are of other types.
    auto other = scene.setup.units.back();
    ++other.entity_id;
    other.type_id = container_type;
    other.position.x = whole(740);
    auto mixed = scene;
    mixed.content.land.attacks.at(member_a).front().filter.applicable_types = {enemy_member, member_b};
    mixed.setup.units.push_back(other);
    using Bodies = std::map<TypeId, std::uint32_t>;
    struct Case { const Scene& scene; Bodies bodies; std::size_t victims; std::uint64_t length; };
    const std::array cases{
        Case{scene, {}, 1, 6},                                   // no row: the body outlasts the clip
        Case{scene, {{enemy_member, 3}}, 1, 3},                  // the only body leaves during the clip
        Case{scene, {{enemy_member, 0}}, 1, 1},                  // no body at all: the next service
        Case{scene, {{enemy_member, 9}}, 1, 6},                  // the clip never runs longer than it is
        Case{mixed, {{enemy_member, 2}, {member_b, 4}}, 2, 4},   // the last body counts
        Case{mixed, {{enemy_member, 2}}, 2, 6},                  // one body stays
    };
    struct Result {
        std::vector<Bytes> bytes;
        std::vector<std::string> hashes;
        bool operator==(const Result&) const = default;
    };
    const auto cast = [&](const sim::PartitionExecutor& executor, const Case& test, const bool check) {
        auto trial = test.scene;
        trial.content.land.lightning_bodies = test.bodies;
        Driver driver(std::move(trial));
        const auto members = driver.session.land_movement()->members();
        const auto squads = driver.session.land_movement()->squads();
        const auto of = [&](const EntityId root, const std::size_t nth) {
            std::vector<EntityId> found;
            for (const auto& member : members) if (squads[member.squad].object == root) found.push_back(member.object);
            return found.at(nth);
        };
        const auto caster = of(1, 0), victim = of(2, 0);
        const auto held = [&](TacticalSession& session) {
            return checkpoint_detail::Access::state_for_testing(session).land->held_by_attack(caster);
        };
        driver.order({1}, {kind, AbilityAction::activate, victim});
        driver.step(executor);
        const auto shown = driver.session.snapshot()->land_beams();
        const std::vector<LandBeamView> rows(shown.begin(), shown.end());
        if (rows.empty()) throw std::runtime_error("missing lightning cast");
        if (check) expect(rows.size() == test.victims && held(driver.session) && std::ranges::all_of(rows,
                [&](const auto& row) { return row.finish == row.cast + test.length; }),
            "WLAB-42: the cast ends with its last body or its clip, whichever is first");
        auto loaded = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(driver.session),
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), executor));
        Result result;
        const auto note = [&] {
            result.bytes.push_back(checkpoint_bytes(driver.session));
            result.hashes.push_back(driver.session.state_sha256());
        };
        note();
        while (driver.session.completed_tick() < rows.front().finish) {
            if (check) expect(held(driver.session), "WLAB-42: a body on the map still holds the caster");
            driver.step(executor);
            take(loaded.session.step(executor));
            note();
        }
        driver.step(executor);
        take(loaded.session.step(executor));
        note();
        if (check) {
            expect(!held(driver.session) && driver.session.snapshot()->land_beams().empty(),
                "WLAB-42: the caster is free as soon as the last body is gone");
            expect(checkpoint_bytes(loaded.session) == result.bytes.back(), "a restored cast frees its caster in the same tick");
        }
        return result;
    };
    const sim::InlineExecutor serial;
    for (const auto& test : cases) {
        const auto expected = cast(serial, test, true);
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            expect(cast(threads, test, false) == expected, "WLAB-42: an early end is the same at 1/2/4/8 workers");
        }
    }
}

void land_lightning_and_quake(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto kind = AbilityKind::force_lightning;
    for (const bool quake : {false, true}) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto ability = row(kind, 0, 20);
        ability.gui_activated_ability_name = "synthetic-lightning";
        scene.content.abilities.profiles.front().abilities = {ability};
        auto& attack = scene.content.land.attacks[member_a].emplace_back();
        attack.name = ability.gui_activated_ability_name;
        attack.kind = quake ? AbilityKind::none : kind;
        attack.style = quake ? LandAttackStyle::earthquake : LandAttackStyle::manual;
        attack.range.activation_max = whole(1200);
        attack.filter.applicable_types = {enemy_member};
        attack.interval = 2;
        attack.chance = whole(1);
        attack.percentage = Fixed::from_ratio(1, 4).value();
        attack.max_victims = 1;
        scene.content.land.earthquake_targets = {enemy_member};
        if (quake) {
            for (const bool marked : {false, true}) {
                auto rejected = scene;
                if (!marked) rejected.content.land.earthquake_targets.clear();
                else rejected.content.land.attacks.at(member_a).front().range.activation_max = whole(1);
                Driver probe(std::move(rejected));
                EntityId victim{};
                for (const auto& unit : probe.session.snapshot()->instances())
                    if (unit.type_id == enemy_member) victim = unit.entity_id;
                must(probe.session.submit({{0, 1, probe.sequence++}, {1}, AttackPayload{victim}}));
                probe.step(serial, 3);
                expect(probe.session.durability_state(victim)->hull == whole(100000),
                    "Earthquake requires a marked victim already within reach");
            }
        } else {
            {
                // WLAB-42, WLAB-87: the clip holds its caster, and the snapshot names the dead victims until it ends.
                auto cast = scene;
                auto& bolt = cast.content.land.attacks.at(member_a).front();
                bolt.max_victims = 4;
                bolt.radius = whole(125);
                bolt.cast_frames = 6;
                bolt.bolt_frames = 2;
                for (const auto x : {710, 750}) {
                    auto other = cast.setup.units.back();
                    ++other.entity_id;
                    other.position.x = whole(x);
                    cast.setup.units.push_back(other);
                }
                Driver probe(std::move(cast));
                const auto caster = find_ids(probe.session).a;
                std::vector<EntityId> enemies;
                for (const auto& unit : probe.session.snapshot()->instances())
                    if (unit.type_id == enemy_member) enemies.push_back(unit.entity_id);
                // Not the lowest id: the commanded victim leads the rows.
                const auto primary = enemies.at(1);
                const auto held = [&](TacticalSession& session) {
                    return checkpoint_detail::Access::state_for_testing(session).land->held_by_attack(caster);
                };
                expect(probe.session.snapshot()->land_beams().empty(), "no lightning before the order");
                probe.order({1}, {kind, AbilityAction::activate, primary});
                probe.step(serial);
                const auto shown = probe.session.snapshot()->land_beams();
                const std::vector<LandBeamView> rows(shown.begin(), shown.end());
                expect(rows.size() == 3 && rows.front().victim == primary && !probe.session.unit_state(primary),
                    "WLAB-87: a row per victim, the commanded one first, although it is dead");
                std::set<EntityId> struck;
                for (const auto& row : rows) {
                    struck.insert(row.victim);
                    expect(row.caster == caster && row.kind == kind && row.holder == member_a && !row.directed
                        && row.started == row.cast + 2 && row.finish == row.cast + 6,
                        "WLAB-42: the bolts start at the authored frame and the cast ends with its clip");
                }
                expect(struck == std::set<EntityId>(enemies.begin(), enemies.end()), "every victim of the chain has a row");
                expect(held(probe.session), "WLAB-42: the clip locks its caster");
                const auto& members = checkpoint_detail::Access::state_for_testing(probe.session).land->movement.members();
                const auto body = std::find_if(members.begin(), members.end(), [&](const auto& row) { return row.object == caster; });
                // The enemies stand at (710..800, 700) and the caster at about (150, 150): an eighth of a turn.
                expect(body != members.end() && body->facing > Fixed::from_ratio(1, 10).value()
                    && body->facing < Fixed::from_ratio(3, 20).value(), "WLAB-42: the caster faces its target at once");
                auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(probe.session),
                    checkpoint::tactical_identities(probe.scene.setup.content_identity), factory(probe.scene.content), serial));
                const auto again = resumed.session.snapshot()->land_beams();
                expect(held(resumed.session) && std::equal(again.begin(), again.end(), rows.begin(), rows.end()),
                    "a checkpoint during the cast keeps its victims and its clock");
                const auto last = rows.empty() ? 0U : rows.front().finish;
                while (probe.session.completed_tick() < last) {
                    expect(held(probe.session) && probe.session.snapshot()->land_beams().size() == 3, "the cast runs to the end of its clip");
                    probe.step(serial);
                    take(resumed.session.step(serial));
                }
                probe.step(serial);
                take(resumed.session.step(serial));
                expect(!held(probe.session) && probe.session.snapshot()->land_beams().empty(), "the end of the clip frees the caster");
                expect(checkpoint_bytes(resumed.session) == checkpoint_bytes(probe.session), "a restored cast ends in the same tick");
            }
            for (const auto limit : {2U, 4U}) {
                auto chain = scene;
                auto& bolt = chain.content.land.attacks.at(member_a).front();
                bolt.max_victims = limit;
                bolt.radius = whole(125);
                for (const auto x : {400, 710, 750}) {
                    auto other = chain.setup.units.back();
                    ++other.entity_id;
                    other.position.x = whole(x);
                    chain.setup.units.push_back(other);
                }
                Driver probe(std::move(chain));
                const auto& land = *checkpoint_detail::Access::state_for_testing(probe.session).land;
                const auto victim = [&](EntityId company) {
                    for (const auto& member : land.movement.members())
                        if (land.movement.squads()[member.squad].object == company) return member.object;
                    throw std::runtime_error("missing lightning target");
                };
                const auto primary = victim(2), distant = victim(3), first = victim(4), last = victim(5);
                probe.order({1}, {kind, AbilityAction::activate, primary});
                probe.step(serial);
                expect(!probe.session.unit_state(primary) && probe.session.unit_state(distant)
                    && !probe.session.unit_state(first) && !!probe.session.unit_state(last) == (limit == 2),
                    "Lightning gathers around the primary and counts it toward the chain cap");
                expect(probe.deaths.at(primary) == DamageKind::force_lightning && probe.deaths.at(first) == DamageKind::force_lightning,
                    "UA-07: every victim of the chain dies of force lightning");
            }
        }
        auto other = scene.setup.units.back();
        other.entity_id = 3;
        other.position = {whole(450), whole(300), {}};
        if (quake) scene.setup.units.push_back(other);
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        EntityId enemy{};
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) enemy = unit.entity_id;
        if (quake) {
            must(driver.session.submit({{0, 1, driver.sequence++}, {ids.container}, AttackPayload{enemy}}));
            driver.step(serial, 3);
            expect(driver.session.durability_state(enemy)->hull == whole(75000),
                "a special attack against a marked type starts periodic damage without a button");
            const auto shaken = cues_of(driver.session, Moment::lifted);
            expect(shaken.size() == 1 && shaken.front().object == enemy && shaken.front().kind == AbilityKind::none
                && cues_of(driver.session, Moment::damaged).size() == 1 && cues_of(driver.session, Moment::released).empty(),
                "WLAB-85: the attack on a structure gives the start and the damage steps of a hold");
            const auto identities = checkpoint::tactical_identities(driver.scene.setup.content_identity);
            auto restored = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(driver.session),
                identities, factory(driver.scene.content), serial));
            driver.step(serial, 2);
            for (int i = 0; i < 2; ++i) take(restored.session.step(serial));
            expect(checkpoint_bytes(restored.session) == checkpoint_bytes(driver.session)
                && restored.session.durability_state(enemy)->hull == whole(50000),
                "Earthquake restore preserves the channel and next damage tick");
            EntityId next{};
            for (const auto& unit : driver.session.snapshot()->instances())
                if (unit.type_id == enemy_member && unit.entity_id != enemy) next = unit.entity_id;
            const auto direct = [&] {
                must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++},
                    {ids.container}, AttackPayload{next}}));
            };
            direct();
            driver.step(serial, 2);
            direct();
            driver.step(serial);
            expect(driver.session.durability_state(enemy)->hull == whole(50000)
                && driver.session.durability_state(next)->hull == whole(75000),
                "retargeting replaces the old Earthquake and repeating the order keeps its interval");
            const auto freed = cues_of(driver.session, Moment::released);
            expect(freed.size() == 1 && freed.front().object == enemy && cues_of(driver.session, Moment::lifted).size() == 2,
                "WLAB-85: retargeting releases the old structure once, and a repeated order starts nothing again");
            must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++},
                {ids.container}, StopPayload{}}));
            driver.step(serial, 3);
            expect(driver.session.durability_state(next)->hull == whole(75000),
                "stopping ends Earthquake damage");
            const auto ends = cues_of(driver.session, Moment::released);
            expect(ends.size() == 2 && ends.back().object == next, "WLAB-85: stopping releases the structure");
        } else {
            driver.order({ids.container}, {kind, AbilityAction::activate, enemy});
            driver.step(serial);
            expect(!driver.session.unit_state(enemy) && slot_of(driver.session, ids.a, kind).ready_tick == 20,
                "lightning deals current health to its primary victim and starts recharge");
        }
    }
}

void land_melee(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const auto style : {LandAttackStyle::generic, LandAttackStyle::eat, LandAttackStyle::sweep}) {
        auto scene = make_scene(terrain);
        scene.setup.units.back().position.y = whole(150);
        auto& strike = scene.content.land.attacks[member_a].emplace_back();
        strike.style = style;
        strike.name = "synthetic-melee";
        strike.range.activation_max = whole(800);
        strike.filter.applicable_types = {enemy_member};
        strike.chance = whole(1);
        strike.amount = whole(123);
        strike.attach_frame = 1;
        strike.damage_frame = 2;
        strike.arc_max = whole(800);
        strike.arc_width = Fixed::from_ratio(1, 2).value();
        strike.travel = 3;
        strike.heal_amount = whole(9);
        if (style == LandAttackStyle::eat) {
            for (const bool kill_caster : {false, true}) {
                auto bite = scene;
                bite.content.land.attacks.at(member_a).front().damage_frame = 12;
                Driver probe(std::move(bite));
                const auto caster = find_ids(probe.session);
                EntityId victim{};
                for (const auto& unit : probe.session.snapshot()->instances())
                    if (unit.type_id == enemy_member) victim = unit.entity_id;
                const auto held = [&](EntityId id) {
                    return checkpoint_detail::Access::state_for_testing(probe.session).land->held_by_attack(id);
                };
                must(probe.session.submit({{0, 1, probe.sequence++}, {caster.container}, AttackPayload{victim}}));
                probe.step(serial);
                expect(held(caster.a) && !held(victim), "Eat waits for the authored attachment frame");
                probe.step(serial);
                expect(held(victim), "Eat holds the victim from attachment");
                const auto removed = kill_caster ? caster.a : victim;
                must(probe.session.submit({{probe.session.completed_tick(), probe.session.unit_state(removed)->owner, probe.sequence++},
                    {removed}, DamagePayload{whole(100000)}}));
                probe.step(serial, 2);
                expect(!probe.session.unit_state(removed) && !held(kill_caster ? victim : caster.a),
                    "death of either participant releases the other before the damage frame");
                expect(probe.deaths.at(removed) == DamageKind::unspecified, "UA-P1: a scripted kill names no kind");
            }
        }
        for (const auto authored : {DamageKind::unspecified, DamageKind::force_whirlwind, DamageKind::eat}) {
            auto deadly = scene;
            deadly.content.land.attacks.at(member_a).front().amount = whole(100000);
            deadly.content.land.attacks.at(member_a).front().damage_kind = authored;
            Driver probe(std::move(deadly));
            EntityId victim{};
            for (const auto& unit : probe.session.snapshot()->instances())
                if (unit.type_id == enemy_member) victim = unit.entity_id;
            must(probe.session.submit({{0, 1, probe.sequence++}, {find_ids(probe.session).container}, AttackPayload{victim}}));
            probe.step(serial, 8);
            expect(probe.deaths.contains(victim) && probe.deaths.at(victim) == authored,
                "UA-07: a creature attack kills with its authored damage kind");
        }
        if (style == LandAttackStyle::sweep) {
            for (const bool right_to_left : {false, true}) {
                auto sweep = scene;
                auto& arc = sweep.content.land.attacks.at(member_a).front();
                arc.arc_max = whole(500);
                arc.travel = 3;
                arc.arc_step = Fixed::from_raw(arc.arc_width.raw() * 2 / 5);
                arc.reverse_sweep = right_to_left;
                for (auto& footprint : sweep.content.combat.footprints)
                    if (footprint.type_id == enemy_member) footprint.radius = whole(40);
                const auto where = [](int x, int y) { return sim::math::Vec3{whole(150 + x), whole(300 + y), {}}; };
                sweep.setup.units[0].position = where(0, 0);
                sweep.setup.units[1].position = where(650, 0);
                // Right, left, far, ring edge inside and outside, behind the end side and behind the start side.
                const int end_side = right_to_left ? 1 : -1;
                for (const auto& position : {where(230, -100), where(230, 100), where(780, 0), where(502, 135),
                         where(429, 360), where(-85, 235 * end_side), where(-85, -235 * end_side)}) {
                    auto other = sweep.setup.units.back();
                    ++other.entity_id;
                    other.position = position;
                    sweep.setup.units.push_back(other);
                }
                Driver probe(std::move(sweep));
                const auto& land = *checkpoint_detail::Access::state_for_testing(probe.session).land;
                const auto victim = [&](EntityId company) {
                    for (const auto& member : land.movement.members())
                        if (land.movement.squads()[member.squad].object == company) return member.object;
                    throw std::runtime_error("missing sweep target");
                };
                const auto primary = victim(2), right = victim(3), left = victim(4), far = victim(5), inside = victim(6),
                    outside = victim(7), overshoot = victim(8), behind = victim(9);
                const auto hit = [&](EntityId id) { return probe.session.durability_state(id)->hull == whole(99877); };
                must(probe.session.submit({{0, 1, probe.sequence++}, {1}, AttackPayload{primary}}));
                platform::ThreadWorkerAdapter threads(4);
                probe.step(threads, 3);
                expect(hit(right_to_left ? right : left) && !hit(right_to_left ? left : right),
                    "the first sweep slice follows Apply_Damage_Right_To_Left");
                auto restored = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(probe.session),
                    checkpoint::tactical_identities(probe.scene.setup.content_identity), factory(probe.scene.content), serial));
                probe.step(threads, 2);
                for (int i = 0; i < 2; ++i) take(restored.session.step(serial));
                expect(hit(right) && hit(left) && hit(inside) && !hit(outside) && !hit(primary) && !hit(far),
                    "the sweep ring is measured to the victim's soft footprint; one and a half times the radius only bounds the search");
                expect(hit(overshoot) && !hit(behind),
                    "the last slice runs past the far edge of the arc by the rest of its step");
                expect(checkpoint_bytes(probe.session) == checkpoint_bytes(restored.session),
                    "restoring a parallel sweep resumes at the next slice without repeating damage");
            }
        }
        for (int reason = 0; reason < (style == LandAttackStyle::eat ? 2 : 3); ++reason) {
            auto refused = scene;
            auto& attack = refused.content.land.attacks.at(member_a).front();
            if (reason == 0) attack.chance = {};
            if (reason == 1) attack.range.activation_max = whole(1);
            if (reason == 2) refused.setup.units.back().position = {whole(150), whole(700), {}};
            Driver probe(std::move(refused));
            const auto caster = find_ids(probe.session);
            must(probe.session.submit({{0, 1, probe.sequence++}, {caster.container}, AttackPayload{2}}));
            probe.step(serial);
            expect(!checkpoint_detail::Access::state_for_testing(probe.session).land->held_by_attack(caster.a),
                "melee refuses a failed roll, out-of-range target or invalid facing");
        }
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        EntityId enemy{};
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) enemy = unit.entity_id;
        if (style == LandAttackStyle::eat) {
            must(driver.session.submit({{0, 1, driver.sequence++}, {ids.a}, DamagePayload{whole(15)}}));
            driver.step(serial);
        }
        must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.container}, AttackPayload{enemy}}));
        driver.step(serial, 2);
        expect(driver.session.durability_state(enemy)->hull == whole(100000), "no hit before the authored damage frame");
        const auto held = [&](TacticalSession& session, EntityId id) {
            return checkpoint_detail::Access::state_for_testing(session).land->held_by_attack(id);
        };
        auto restored = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(driver.session),
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        expect(held(restored.session, ids.a) && held(restored.session, enemy) == (style == LandAttackStyle::eat),
            "restored melee holds its caster and only an attached Eat victim");
        driver.step(serial, 4);
        for (int i = 0; i < 4; ++i) take(restored.session.step(serial));
        expect(checkpoint_bytes(driver.session) == checkpoint_bytes(restored.session)
            && !held(driver.session, enemy) && !held(driver.session, ids.a),
            "melee completion releases both locks identically after restore");
        if (style == LandAttackStyle::eat)
            expect(driver.session.durability_state(ids.a)->hull == whole(99994), "Eat heals its caster on the damage frame");
        expect(driver.session.durability_state(enemy)->hull == whole(99877),
            "generic, eat and directional sweep each damage the admitted victim once");
    }
}

void land_flame_contracts() {
    // LR11-25, stock Boba Fett and Bossk. One step inside the delay still admits collateral.
    for (const bool boba : {true, false}) {
        LandAttackProfile data;
        data.duration = boba ? 300 : 240;
        data.damage_frame = boba ? 15 : 18;
        data.amount = whole(boba ? 225 : 275);
        data.arc_width = Fixed::from_ratio(1, boba ? 4 : 8).value();
        const sim::math::Vec2 aim{whole(40), {}};
        const auto early = land_flame_spray(data, aim, data.damage_frame);
        const auto late = land_flame_spray(data, aim, data.damage_frame + 1);
        expect(early && late && !early->covers(aim, true) && late->covers(aim, true)
            && early->covers({whole(40), whole(boba ? 60 : 30)}, false)
            && !early->covers({whole(boba ? -10 : 10), whole(30)}, false)
            && early->covers({whole(99), {}}, false) && !early->covers({whole(101), {}}, false)
            && early->amount.raw() == data.amount.raw() / (boba ? 285 : 222),
            "flame uses full arc, midpoint collection, strict primary delay and total over damaging frames");
    }
}

void land_area_attacks(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const auto kind : {AbilityKind::flame_thrower, AbilityKind::berserker}) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto ability = row(kind, 0, 20);
        ability.gui_activated_ability_name = "synthetic-area";
        scene.content.abilities.profiles.front().abilities = {ability};
        auto& attack = scene.content.land.attacks[member_a].emplace_back();
        attack.name = ability.gui_activated_ability_name;
        attack.kind = kind;
        attack.range.activation_max = whole(1200);
        attack.filter.applicable_types = {enemy_member};
        attack.duration = 5;
        attack.damage_frame = 4;
        attack.arc_width = Fixed::from_ratio(1, 4).value();
        attack.amount = whole(30);
        attack.radius = whole(1200);
        const auto multiplier = Fixed::from_ratio(156, 100).value();
        attack.speed = skirmish::land_rush_speed(whole(5), multiplier);
        const auto walk = skirmish::land_rush_speed(whole(1), multiplier);
        scene.content.land.companies.front().members.front().locomotion.maximum_speed = walk;
        expect(std::abs(walk.raw() - Fixed::from_ratio(468, 10).value().raw()) < 31
            && std::abs(attack.speed.raw() - whole(234).raw()) < 151, "Yoda movement uses world units per second");
        if (kind == AbilityKind::flame_thrower) {
            const auto lone_caster = [](auto& setup) {
                auto& company = setup.content.land.companies.front();
                company.members.pop_back();
                company.company.members.pop_back();
                company.company.max_squad_size = 1;
                company.company.members.front().create_team = false;
            };
            // WLAB-61: turning must not consume any of the five spray frames.
            for (const bool model : {false, true}) {
                auto pivot = scene;
                lone_caster(pivot);
                if (model) pivot.content.land.flame_models = {enemy_member};
                for (auto& gun : pivot.content.combat.profiles) gun.weapons.clear();
                pivot.content.land.attacks.at(member_a).front().damage_frame = 0;
                pivot.content.land.companies.front().members.front().locomotion.turn_rate = Fixed::from_ratio(1, 2).value();
                Driver turn(std::move(pivot));
                const auto actor = find_ids(turn.session);
                EntityId victim{};
                for (const auto& unit : turn.session.snapshot()->instances())
                    if (unit.type_id == enemy_member) victim = unit.entity_id;
                const auto before = turn.session.unit_state(actor.a)->rotation;
                turn.order({actor.container}, {kind, AbilityAction::activate, victim});
                turn.step(serial, 2);
                expect(turn.session.unit_state(actor.a)->rotation != before
                    && turn.session.durability_state(victim)->hull == whole(100000),
                    "a slow caster pivots before damaging the primary even without a delay");
                expect(turn.session.snapshot()->land_cues().empty(), "WLAB-85: the flame is silent while its caster turns");
                auto copy = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(turn.session),
                    checkpoint::tactical_identities(turn.scene.setup.content_identity), factory(turn.scene.content), serial));
                platform::ThreadWorkerAdapter parallel(4);
                turn.step(serial, 6);
                const auto spraying = turn.session.unit_state(actor.a)->rotation;
                turn.step(serial, 30);
                expect(spraying != before && turn.session.unit_state(actor.a)->rotation == spraying
                    && !checkpoint_detail::Access::state_for_testing(turn.session).land->held_by_attack(actor.a),
                    "a lone caster keeps its spray heading after release");
                const auto spray = cues_of(turn.session, Moment::activated);
                expect(spray.size() == 1 && spray.front().object == actor.a && spray.front().target == victim && spray.front().kind == kind,
                    "WLAB-85: the flame sounds once, when it starts");
                for (int step = 0; step < 36; ++step) take(copy.session.step(parallel));
                expect(turn.session.durability_state(victim)->hull == whole(model ? 99970 : 100000),
                    "only modeled victims take the full spray after the pivot");
                expect(checkpoint_bytes(copy.session) == checkpoint_bytes(turn.session),
                    "a restored pivot preserves the spray clock");
            }
            scene.content.land.flame_models = {enemy_member};
            for (const bool single : {true, false}) {
                auto fixed = scene;
                if (single) lone_caster(fixed);
                for (auto& gun : fixed.content.combat.profiles) gun.weapons.clear();
                fixed.content.land.attacks.at(member_a).front().damage_frame = 0;
                fixed.content.land.companies.front().members.front().locomotion.turn_rate =
                    single ? Fixed{} : Fixed::from_ratio(1, 2).value();
                Driver stationary(std::move(fixed));
                const auto actor = find_ids(stationary.session);
                EntityId victim{};
                for (const auto& unit : stationary.session.snapshot()->instances())
                    if (unit.type_id == enemy_member) victim = unit.entity_id;
                const auto before = stationary.session.unit_state(actor.a)->rotation;
                stationary.order({actor.container}, {kind, AbilityAction::activate, victim});
                stationary.step(serial, 8);
                expect(stationary.session.unit_state(actor.a)->rotation == before
                    && stationary.session.durability_state(victim)->hull == whole(99970)
                    && !checkpoint_detail::Access::state_for_testing(stationary.session).land->held_by_attack(actor.a),
                    single ? "a caster without a turn rate sprays and releases instead of waiting forever"
                           : "a formation keeps its own heading while a member sprays");
            }
            // WLAB-61: a moving target leaves the cone before the first damaging frame.
            auto retreat = scene;
            retreat.setup.units.back().position = {whole(220), whole(150), {}};
            // The retreat begins within the ordinary guns' range. Isolate spray damage.
            for (auto& gun : retreat.content.combat.profiles) gun.weapons.clear();
            auto& spray = retreat.content.land.attacks[member_a].front();
            spray.range.activation_max = whole(100);
            spray.duration = 300;
            spray.damage_frame = 90;
            spray.amount = whole(210);
            Driver run(std::move(retreat));
            const auto caster = find_ids(run.session);
            EntityId fleeing{};
            for (const auto& unit : run.session.snapshot()->instances())
                if (unit.type_id == enemy_member) fleeing = unit.entity_id;
            run.order({caster.container}, {kind, AbilityAction::activate, fleeing});
            run.step(serial);
            const auto locked = [&](TacticalSession& game) {
                return checkpoint_detail::Access::state_for_testing(game).land->held_by_attack(caster.a);
            };
            expect(locked(run.session), "flame holds its caster while the primary is within 100");
            auto copy = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(run.session),
                checkpoint::tactical_identities(run.scene.setup.content_identity), factory(run.scene.content), serial));
            for (auto* game : {&run.session, &copy.session})
                must(game->submit({{game->completed_tick(), 2, run.sequence}, {2},
                    MovePayload{{whole(700), whole(150), {}}}}));
            platform::ThreadWorkerAdapter parallel(4);
            for (int step = 0; step < 100; ++step) {
                const bool outside = run.session.unit_state(fleeing)->position.x.raw()
                    > run.session.unit_state(caster.a)->position.x.raw() + whole(100).raw();
                run.step(serial);
                take(copy.session.step(parallel));
                if (outside) expect(!locked(run.session) && !locked(copy.session),
                    "flame releases its caster on the first service outside range");
            }
            expect(run.session.unit_state(fleeing)->position.x > whole(260), "the target moved out of range");
            expect(run.session.durability_state(fleeing)->hull == whole(100000)
                && copy.session.durability_state(fleeing)->hull == whole(100000),
                "the escaped primary takes no spray damage on either timeline");
            expect(checkpoint_bytes(copy.session) == checkpoint_bytes(run.session),
                "the retreat is identical after restore");
        }
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        EntityId enemy{};
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) enemy = unit.entity_id;
        driver.order({ids.container}, {kind, AbilityAction::activate, enemy});
        driver.step(serial, 4);
        expect(driver.session.durability_state(enemy)->hull == whole(100000)
            && slot_of(driver.session, ids.a, kind).ready_tick == 20, "area attacks recharge before the first hit");
        auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(driver.session),
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        const auto held = [&](TacticalSession& session) {
            return checkpoint_detail::Access::state_for_testing(session).land->held_by_attack(ids.a);
        };
        const auto speed = [&](TacticalSession& game) {
            const auto& movement = checkpoint_detail::Access::state_for_testing(game).land->movement;
            const auto& body = *std::ranges::find(movement.members(), ids.a, &LandMovingMember::object);
            return std::pair{body.speed_limit(), movement.squads()[body.squad].speed_limit()};
        };
        if (kind == AbilityKind::berserker) {
            const auto caps = speed(driver.session);
            expect(caps.first > walk && caps.first == caps.second && caps == speed(resumed.session),
                "Berserker raises both caps and restores them in flight");
        }
        expect(held(resumed.session) == (kind == AbilityKind::flame_thrower),
            "a restored spray holds its caster while a rushing Berserker can move");
        const auto remaining = kind == AbilityKind::flame_thrower ? 12u : 2u;
        driver.step(serial, remaining);
        platform::ThreadWorkerAdapter threads(4);
        for (unsigned i = 0; i < remaining; ++i) take(resumed.session.step(threads));
        expect(!held(resumed.session) && checkpoint_bytes(resumed.session) == checkpoint_bytes(driver.session),
            "restored area attacks finish on the same tick across worker counts");
        if (kind == AbilityKind::berserker)
            expect(speed(driver.session).first == walk && speed(driver.session).second == walk,
                "rush restores the original movement limits");
        expect(driver.session.durability_state(enemy)->hull == whole(99970),
            "spin and delayed spray use separate damage schedules");
    }
}

// LR11-38..42: ignition, the two damage services, running and the lost target.
void land_burning(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto kind = AbilityKind::flame_thrower;
    auto scene = make_scene(terrain);
    scene.content.land.ability_effects = make_land_ability_effects();
    auto ability = row(kind, 0, 20);
    ability.gui_activated_ability_name = "synthetic-area";
    scene.content.abilities.profiles.front().abilities = {ability};
    auto& attack = scene.content.land.attacks[member_a].emplace_back();
    attack.name = ability.gui_activated_ability_name;
    attack.kind = kind;
    attack.range.activation_max = whole(1200);
    attack.filter.applicable_types = {enemy_member};
    attack.duration = 60;
    attack.arc_width = Fixed::from_ratio(1, 4).value();
    attack.amount = whole(420);
    attack.radius = whole(1200);
    scene.content.land.flame_models = {enemy_member};
    scene.content.land.burning = {{enemy_member, {whole(30), whole(2), false, false, true}}};
    scene.setup.units.back().position = {whole(350), whole(350), {}};
    const auto squad_scene = scene; // the soldiers keep their guns here
    for (auto& gun : scene.content.combat.profiles) if (gun.type_id != enemy_member) gun.weapons.clear();
    auto lethal = scene, rooted = scene;
    Driver driver(std::move(scene));
    auto& session = driver.session;
    const auto ids = find_ids(session);
    EntityId victim{};
    for (const auto& unit : session.snapshot()->instances()) if (unit.type_id == enemy_member) victim = unit.entity_id;
    must(session.submit({{session.completed_tick(), 2, driver.sequence++}, {victim}, DamagePayload{whole(500)}}));
    driver.step(serial, 40);
    expect(session.durability_state(victim)->hull == whole(99500), "the victim starts hurt");
    const auto limit = [&] {
        const auto& movement = checkpoint_detail::Access::state_for_testing(session).land->movement;
        const auto& body = *std::ranges::find(movement.members(), victim, &LandMovingMember::object);
        return std::pair{body.speed_limit(), movement.squads()[body.squad].speed_limit()};
    };
    const auto walk = limit();
    driver.order({ids.container}, {kind, AbilityAction::activate, victim});
    int waited = 0;
    while (session.durability_state(victim)->hull == whole(99500) && ++waited < 60) driver.step(serial);
    expect(session.durability_state(victim)->hull == whole(100000), "ignition restores full health and absorbs the igniting hit");
    const auto place = session.unit_state(victim)->position;
    std::vector<std::int64_t> loss;
    auto hull = session.durability_state(victim)->hull;
    bool fired = false;
    std::optional<checkpoint::TacticalRestore> copy;
    platform::ThreadWorkerAdapter parallel(4);
    for (int frame = 1; frame <= 120; ++frame) {
        const auto output = take(session.step(serial));
        if (copy) take(copy->session.step(parallel));
        for (const auto& event : output.snapshot->combat_events())
            fired = fired || (event.kind == CombatEventKind::weapon_fired && event.shooter == victim);
        const auto now = session.durability_state(victim)->hull;
        loss.push_back((hull.raw() - now.raw()) / Fixed::scale);
        hull = now;
        if (frame == 1) {
            const auto run = limit();
            expect(run.first.raw() == 2 * walk.first.raw() && run.second.raw() == 2 * walk.second.raw(),
                "a burning unit runs at its authored factor");
        }
        if (frame == 17) copy = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
    }
    bool matched = false;
    for (int burn = 1; burn <= 30 && !matched; ++burn) for (int run = 1; run <= 30 && !matched; ++run) {
        matched = true;
        for (int frame = 1; frame <= 120 && matched; ++frame) {
            const std::int64_t expected = (frame >= burn && (frame - burn) % 30 == 0 ? 30 : 0)
                + (frame == run || frame >= run + 30 ? 1 : 0);
            matched = loss[static_cast<std::size_t>(frame) - 1] == expected;
        }
    }
    expect(matched, "burning deals its full rate every 30 frames and 1/30 per frame from the second running service");
    expect(!fired, "a burning unit without permission to target never fires");
    expect(session.unit_state(victim)->position != place, "a burning unit runs");
    expect(checkpoint_bytes(session) == checkpoint_bytes(copy->session), "burning is identical after restore across workers");

    lethal.content.land.burning.begin()->second.damage_per_second = whole(60000);
    Driver fatal(std::move(lethal));
    fatal.step(serial);
    fatal.order({find_ids(fatal.session).container}, {kind, AbilityAction::activate, victim});
    for (int i = 0; i < 160 && fatal.session.unit_state(victim); ++i) fatal.step(serial);
    fatal.step(serial, 2); // the service after the death drops the fire and the spray
    expect(!fatal.session.unit_state(victim)
        && checkpoint_detail::Access::state_for_testing(fatal.session).land->ongoing_effects.empty(),
        "nothing puts the fire out before death, and death ends it");
    expect(fatal.deaths.at(victim) == DamageKind::fire, "UA-07: a unit that burns to death dies of fire");

    // LR11-41: burning team infantry keeps losing health where it stands and no order moves it.
    rooted.content.land.burning.begin()->second.walks = false;
    Driver team(std::move(rooted));
    team.step(serial);
    team.order({find_ids(team.session).container}, {kind, AbilityAction::activate, victim});
    const auto alight = [&] {
        return checkpoint_detail::Access::state_for_testing(team.session).land->standing_burners() == std::vector<EntityId>{victim};
    };
    for (int i = 0; i < 60 && !alight(); ++i) team.step(serial);
    expect(alight(), "team infantry catches fire");
    const auto stood = team.session.unit_state(victim)->position;
    must(team.session.submit({{team.session.completed_tick(), 2, team.sequence++}, {2}, MovePayload{{whole(500), whole(500), {}}}}));
    team.step(serial, 90);
    expect(team.session.unit_state(victim)->position == stood && team.session.durability_state(victim)->hull < whole(100000),
        "burning team infantry stands still until death");

    // LR11-41: ignition takes a soldier out of his team. The rest of the squad walks on and shoots without him, and he
    // does not lead it although his id is the lowest.
    {
        auto pair = squad_scene;
        pair.content.land.burning = {{member_a, {whole(30), whole(2), false, false, false}}};
        pair.setup.units.back().position = {whole(700), whole(150), {}};
        Driver squad(std::move(pair));
        squad.step(serial, 2);
        const auto two = find_ids(squad.session);
        const auto state = [&]() -> auto& { return *checkpoint_detail::Access::state_for_testing(squad.session).land; };
        const auto now = squad.session.completed_tick();
        state().ongoing_effects.emplace_back(session_detail::LandBurning{two.a, now + 5, now + 5, false});
        const auto stood = squad.session.unit_state(two.a)->position, from = squad.session.unit_state(two.b)->position;
        must(squad.session.submit({{now, 1, squad.sequence++}, {two.container}, MovePayload{{whole(450), whole(150), {}}}}));
        bool mate_shot = false, burner_shot = false;
        for (int i = 0; i < 400; ++i) {
            const auto output = take(squad.session.step(serial));
            for (const auto& event : output.snapshot->combat_events()) if (event.kind == CombatEventKind::weapon_fired) {
                mate_shot = mate_shot || event.shooter == two.b;
                burner_shot = burner_shot || event.shooter == two.a;
            }
        }
        const auto walked = squad.session.unit_state(two.b)->position.x.raw() - from.x.raw();
        const auto message = "a burning soldier does not hold his squad back (walked " + std::to_string(walked / Fixed::scale) + ")";
        expect(walked > 250 * Fixed::scale, message.c_str());
        expect(squad.session.unit_state(two.a)->position == stood, "the burning soldier stays where he caught fire");
        expect(mate_shot && !burner_shot, "the squad picks its target from a soldier who still belongs to it");
    }
    // LR11-41: when a squadmate dies, the survivor who burns runs at his own rate at once, not only after a restore.
    {
        auto pair = squad_scene;
        pair.content.land.burning = {{member_a, {whole(30), whole(2), false, false, true}}};
        Driver squad(std::move(pair));
        squad.step(serial, 2);
        const auto two = find_ids(squad.session);
        auto& land = *checkpoint_detail::Access::state_for_testing(squad.session).land;
        const auto pace = [&](TacticalSession& game) {
            const auto& movement = checkpoint_detail::Access::state_for_testing(game).land->movement;
            const auto& body = *std::ranges::find(movement.members(), two.a, &LandMovingMember::object);
            return movement.squads()[body.squad].speed_limit();
        };
        const auto calm = pace(squad.session);
        const auto now = squad.session.completed_tick();
        land.ongoing_effects.emplace_back(session_detail::LandBurning{two.a, now + 5, now + 5, false});
        must(squad.session.submit({{now, 1, squad.sequence++}, {two.container}, MovePayload{{whole(700), whole(150), {}}}}));
        squad.step(serial, 20);
        expect(pace(squad.session) == calm, "a burning soldier does not speed up a squad he shares");
        must(squad.session.submit({{squad.session.completed_tick(), 1, squad.sequence++}, {two.b},
            DamagePayload{squad.session.durability_state(two.b)->hull}}));
        squad.step(serial);
        expect(!squad.session.unit_state(two.b) && pace(squad.session).raw() == 2 * calm.raw(),
            "the survivor's squad takes his running speed on the tick his mate dies");
        auto copy = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(squad.session),
            checkpoint::tactical_identities(squad.scene.setup.content_identity), factory(squad.scene.content), serial));
        platform::ThreadWorkerAdapter workers(4);
        bool same = true;
        for (int i = 0; i < 120 && same; ++i) {
            squad.step(serial);
            take(copy.session.step(workers));
            same = checkpoint_bytes(squad.session) == checkpoint_bytes(copy.session);
        }
        expect(same, "a burning survivor moves the same after a restore");
    }
}

void land_lure(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto kind = AbilityKind::lure;
    for (const bool listed : {true, false}) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto ability = row(kind, 3, 20);
        auto& lure = ability.lure.emplace();
        lure.target_types = {listed ? enemy_member : member_b};
        lure.radius = whole(1200);
        lure.pulse_frames = 2;
        lure.max_pulses = 1;
        scene.content.abilities.profiles.front().abilities = {ability};
        if (listed) {
            auto air = scene;
            auto& company = air.content.land.companies.back();
            company.company.members.front().locomotor = "FLYING_LOCOMOTOR";
            company.company.locomotion.assign(1, {});
            company.company.locomotion.front().loiter_speed = whole(2);
            company.company.locomotion.front().strafe_distance = whole(100);
            Driver flyer(std::move(air));
            flyer.step(serial, 2);
            const auto anchor = flyer.session.unit_state(2)->position;
            flyer.order({1}, {kind, AbilityAction::activate});
            flyer.step(serial, 60);
            expect(flyer.session.unit_state(2)->position == anchor && flyer.session.unit_state(2)->order.target
                == find_ids(flyer.session).a, "LR6-18: Lure redirects the attack without marching the flight anchor");

            Driver lost(scene);
            lost.step(serial, 2);
            const auto caster = find_ids(lost.session).a;
            lost.order({1}, {kind, AbilityAction::activate});
            lost.step(serial, 3);
            const auto& state = *checkpoint_detail::Access::state_for_testing(lost.session).land;
            const auto goal = state.requests.at(2).end;
            expect(goal.x > whole(300), "a lure uses a firing position instead of the holder's centre");
            must(lost.session.submit({{lost.session.completed_tick(), 1, lost.sequence++}, {caster},
                DamagePayload{lost.session.durability_state(caster)->hull}}));
            lost.step(serial, 40);
            expect(!lost.session.unit_state(caster) && state.requests.at(2).end == goal,
                "holder loss does not send the squad on to the empty centre");
        }
        Driver stop(scene);
        must(stop.session.submit({{0, 1, stop.sequence++}, {1}, AttackPayload{2}}));
        stop.step(serial);
        stop.order({1}, {kind, AbilityAction::activate});
        stop.step(serial);
        expect(stop.session.unit_state(1)->order.kind == OrderKind::stop
            && !stop.session.combat_state(find_ids(stop.session).a)->attack_target, "Lure clears the team attack");
        must(stop.session.submit({{2, 1, stop.sequence++}, {1}, MovePayload{{whole(700), whole(300), {}}}}));
        stop.step(serial);
        if (listed) stop.order({1}, {kind, AbilityAction::deactivate});
        stop.step(serial, listed ? 1 : 2);
        expect(stop.session.unit_state(1)->order.kind == OrderKind::stop
            && !slot_of(stop.session, find_ids(stop.session).a, kind).active, "Lure expiry and switch-off stop movement");
        Driver driver(std::move(scene));
        must(driver.session.submit({{0, 1, driver.sequence++}, {1}, MovePayload{{whole(700), whole(300), {}}}}));
        driver.step(serial);
        const auto ids = find_ids(driver.session);
        driver.order({ids.container}, {kind, AbilityAction::activate});
        driver.step(serial);
        expect(driver.session.unit_state(1)->order.kind == OrderKind::stop
            && slot_of(driver.session, ids.a, kind).active && (driver.session.unit_state(2)->order.target == ids.a) == listed,
            "a lure pulse redirects only a listed hostile squad to the physical holder");
        auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(driver.session),
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        driver.step(serial, 3);
        for (int step = 0; step < 3; ++step) take(resumed.session.step(serial));
        expect(checkpoint_bytes(driver.session) == checkpoint_bytes(resumed.session),
            "Lure preserves pulse limits and target orders through expiry on restore");
        expect(slot_of(driver.session, ids.a, kind).ready_tick == 24, "lure recharges from expiration");
        // WLAB-24, WLU-05/07: the attack and its approach survive the last pulse.
        const auto start = driver.session.unit_state(2)->position;
        platform::ThreadWorkerAdapter parallel(4);
        driver.step(serial, 18);
        const auto early = driver.session.unit_state(2)->position;
        expect(listed ? early.x < start.x && early.y < start.y : early == start,
            "a listed squad starts within the first second, before the next ordinary chase scan");
        driver.step(serial, 5);
        for (int step = 0; step < 9; ++step) {
            const auto prior = driver.session.unit_state(2)->position;
            driver.step(serial);
            if (listed) expect(driver.session.unit_state(2)->position.x < prior.x,
                "the first chase recheck does not restart a stationary lurer's path");
        }
        driver.step(serial, 28);
        for (int step = 0; step < 60; ++step) take(resumed.session.step(parallel));
        const auto enemy = *driver.session.unit_state(2);
        expect(listed ? enemy.position.x < start.x && enemy.position.y < start.y
                && enemy.order.kind == OrderKind::attack && enemy.order.target == ids.a
            : enemy.position == start, "only listed squads walk toward the lurer while retaining the attack");
        expect(checkpoint_bytes(driver.session) == checkpoint_bytes(resumed.session),
            "restored Lure approaches agree on one and four workers");
    }
}

// WLAB-82: AotR's land brace, a LURE that lists no type, switches on and gives its own Armor_Type while on: here armor 1
// (x0, no hull loss) against the unit's own (x1). Switching it off restores the unit's armor.
void land_ability_armor(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const bool braced : {false, true}) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto& damage = *scene.content.durability.damage;
        damage.armor_types = 2;
        damage.armor_mods = {whole(1), Fixed{}};
        for (auto& gun : scene.content.combat.profiles)
            if (gun.type_id == enemy_member) gun.weapons.front().shot->damage_type = 0;
        auto brace = row(AbilityKind::lure, 0, 20);
        brace.modifiers.speed = Fixed::from_ratio(1, 4).value();
        brace.armor_type = 1;
        scene.content.abilities.profiles.front().abilities = {brace};
        scene.setup.units[1].position = {whole(330), whole(150), {}};
        Driver driver(std::move(scene));
        driver.step(serial, 2);
        const auto ids = find_ids(driver.session);
        if (braced) driver.order({ids.container}, {AbilityKind::lure, AbilityAction::activate});
        must(driver.session.submit({{driver.session.completed_tick(), 2, driver.sequence++}, {2}, AttackPayload{ids.a}}));
        driver.step(serial, 150);
        const auto start = whole(100000);
        const auto hull = [&] { return driver.session.durability_state(ids.a)->hull; };
        expect(!braced || slot_of(driver.session, ids.a, AbilityKind::lure).active, "WLAB-82: a LURE that lists no type switches on");
        expect(braced ? hull() == start : hull() < start,
            braced ? "WLAB-82: the brace's armor applies to the enemy fire while on" : "WLAB-82: without the brace the fire hurts");
        if (!braced) continue;
        driver.order({ids.container}, {AbilityKind::lure, AbilityAction::deactivate});
        driver.step(serial, 150);
        expect(!slot_of(driver.session, ids.a, AbilityKind::lure).active && hull() < start,
            "WLAB-82: switching the brace off restores the unit's own armor");
    }
}

void lure_transit(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const bool jumping : {true, false}) {
        auto scene = make_flight_scene(terrain, true);
        auto ability = row(AbilityKind::lure, 3, 20);
        auto& lure = ability.lure.emplace();
        lure.target_types = {member_a, member_b};
        lure.radius = whole(2000); lure.pulse_frames = 2; lure.max_pulses = 1;
        auto& profiles = scene.content.abilities.profiles;
        profiles.insert(profiles.end() - 1, profile(enemy_member, {ability}));
        const auto handlers = make_land_ability_effects();
        auto effects = std::make_shared<LandAbilityEffects>(*scene.content.land.ability_effects);
        for (const auto& item : handlers->rows) if (item.first == AbilityKind::lure) effects->rows.push_back(item);
        std::sort(effects->rows.begin(), effects->rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        scene.content.land.ability_effects = effects;
        if (!jumping) {
            auto transport = scene.setup.units.back();
            transport.entity_id = 3; transport.owner = 1; transport.position = {whole(660), whole(150), {}};
            scene.setup.units.push_back(transport);
            units::LandGarrisonData entrant, host;
            entrant.entrant = true; entrant.categories = {"Infantry"}; entrant.value = 1;
            host.host = true; host.categories = entrant.categories; host.slots = 1;
            host.radius = whole(100); host.exit_distance = whole(30);
            scene.content.land.garrisons = {{container_type, entrant}, {enemy_member, host}};
        }
        Driver driver(std::move(scene));
        driver.step(serial, 2);
        const auto crew = find_ids(driver.session);
        auto& state = *checkpoint_detail::Access::state_for_testing(driver.session).land;
        if (jumping) {
            driver.order({crew.container}, AbilityPayload{AbilityKind::jet_pack, AbilityAction::activate, invalid_entity_id,
                0xffffffffU, sim::math::Vec3{whole(600), whole(150), {}}});
            driver.step(serial);
            for (int i = 0; i < 40 && driver.session.land_ability_motion(crew.a)->jump_phase == 1; ++i) driver.step(serial);
            expect(driver.session.land_ability_motion(crew.a)->jump_phase == 2, "the lure catches the jump in flight");
        } else {
            EntityId carrier{};
            for (const auto& member : state.movement.members())
                if (state.movement.squads()[member.squad].object == 3) carrier = member.object;
            must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {crew.container},
                LandGarrisonPayload{carrier, 0}}));
            driver.step(serial, 40);
            expect(state.garrison_entries.contains(crew.container), "the lure interrupts an active boarding route");
        }
        const auto site = driver.session.unit_state(crew.container)->position;
        must(driver.session.submit({{driver.session.completed_tick(), 2, 1}, {2},
            AbilityPayload{AbilityKind::lure, AbilityAction::activate}}));
        driver.step(serial, 20);
        const auto root = driver.session.unit_state(crew.container).value();
        if (jumping) expect(root.position == site && root.order.kind != OrderKind::attack,
            "an airborne squad keeps its original landing site");
        else expect(!state.garrison_entries.contains(crew.container) && root.order.kind == OrderKind::attack,
            "a lure replaces the pending boarding entry and leaves an attack order");
    }
}

void land_throws(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const auto kind : {AbilityKind::saber_throw, AbilityKind::infection}) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto ability = row(kind, 0, 60);
        ability.gui_activated_ability_name = "synthetic-throw";
        scene.content.abilities.profiles.front().abilities = {ability};
        auto& attack = scene.content.land.attacks[member_a].emplace_back();
        attack.name = ability.gui_activated_ability_name;
        attack.kind = kind;
        attack.range.activation_max = whole(1200);
        attack.filter.applicable_types = {enemy_member};
        attack.duration = 30;
        attack.interval = 10;
        attack.damage_frame = 1;
        attack.speed = whole(500);
        attack.amount = whole(10);
        attack.periodic_damage = whole(30);
        attack.radius = whole(20);
        attack.catch_distance = whole(5);
        if (kind == AbilityKind::saber_throw) {
            attack.damage_frame = 5;
            attack.damage_type = 1;
            attack.shield_damage = false;
            auto& rules = *scene.content.durability.damage;
            rules.damage_types = 2;
            rules.armor_mods.push_back(Fixed::from_ratio(1, 2).value());
            auto& health = scene.content.durability.profiles[1];
            health.armor_type = 0;
            health.max_shields = whole(100);
        } else {
            auto nearby = scene;
            auto& spread = nearby.content.land.attacks.at(member_a).front();
            spread.filter.applicable_types = {member_b, enemy_member};
            std::sort(spread.filter.applicable_types.begin(), spread.filter.applicable_types.end());
            spread.interval = 2;
            spread.radius = whole(1200);
            Driver probe(std::move(nearby));
            const auto team = find_ids(probe.session);
            EntityId carrier{};
            for (const auto& unit : probe.session.snapshot()->instances())
                if (unit.type_id == enemy_member) carrier = unit.entity_id;
            auto& effects = checkpoint_detail::Access::state_for_testing(probe.session).land->ongoing_effects;
            using Infection = session_detail::LandInfected;
            const auto observed = [&](EntityId id) {
                for (const auto& effect : effects)
                    if (const auto* item = std::get_if<Infection>(&effect); item && item->victim == id) return *item;
                return Infection{};
            };
            effects.emplace_back(Infection{carrier, member_a, 20, 0, 0});
            effects.emplace_back(Infection{team.a, member_a, 20, 0, 0});
            probe.step(serial, 2);
            expect(observed(team.b).exposure == 1 && !observed(team.b).remaining,
                "two carriers give one shared exposure per frame, even to allies");
            std::erase_if(effects, [](const auto& item) {
                const auto* infection = std::get_if<Infection>(&item);
                return infection && infection->remaining;
            });
            probe.step(serial);
            expect(!observed(team.b).victim, "an interrupted exposure resets");
            effects.emplace_back(Infection{team.a, member_a, 20, 0, 3});
            probe.step(serial);
            auto copy = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(probe.session),
                checkpoint::tactical_identities(probe.scene.setup.content_identity), factory(probe.scene.content), serial));
            probe.step(serial, 2);
            for (int step = 0; step < 2; ++step) take(copy.session.step(serial));
            expect(observed(team.b).remaining == 30 && checkpoint_bytes(copy.session) == checkpoint_bytes(probe.session),
                "consecutive exposure survives restore and spreads to the caster side");
            probe.order({team.container}, {kind, AbilityAction::activate, carrier});
            probe.step(serial, 3);
            expect(observed(carrier).remaining == 30 && observed(team.b).remaining == 27,
                "a direct hit refreshes full duration while exposure cannot refresh active infection");
        }
        if (kind == AbilityKind::infection) {
            auto shelter = scene;
            auto passenger = shelter.setup.units.back();
            passenger.entity_id = 3; passenger.owner = 1; passenger.position = {whole(210), whole(150), {}};
            shelter.setup.units.push_back(passenger);
            units::LandGarrisonData entrant, host;
            entrant.entrant = true; entrant.categories = {"Infantry"}; entrant.value = 1;
            host.host = true; host.categories = entrant.categories; host.slots = 1;
            host.radius = whole(100); host.exit_distance = whole(30);
            shelter.content.land.garrisons = {{member_a, host}, {enemy_company, entrant}};
            Driver board(std::move(shelter));
            board.step(serial, 2);
            const auto team = find_ids(board.session);
            EntityId rider{};
            for (const auto& m : board.session.land_movement()->members())
                if (board.session.land_movement()->squads()[m.squad].object == passenger.entity_id) rider = m.object;
            auto& state = *checkpoint_detail::Access::state_for_testing(board.session).land;
            state.ongoing_effects.emplace_back(session_detail::LandInfected{rider, member_a, 30, 0, 0});
            must(board.session.submit({{board.session.completed_tick(), 1, board.sequence++}, {passenger.entity_id},
                LandGarrisonPayload{team.a, 0}}));
            board.step(serial, 10);
            const auto remaining = [&](TacticalSession& game) {
                for (const auto& effect : checkpoint_detail::Access::state_for_testing(game).land->ongoing_effects)
                    if (const auto* row = std::get_if<session_detail::LandInfected>(&effect); row && row->victim == rider)
                        return row->remaining;
                return 0u;
            };
            const auto paused = remaining(board.session);
            expect(state.garrison_hiding(rider) && paused > 0, "an infected rider boards with time remaining");
            auto saved = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(board.session),
                checkpoint::tactical_identities(board.scene.setup.content_identity), factory(board.scene.content), serial));
            for (auto* game : {&board.session, &saved.session}) {
                for (int i = 0; i < 32; ++i) take(game->step(serial));
                expect(remaining(*game) == paused, "infection pauses in a garrison beyond its normal expiry");
                must(game->submit({{game->completed_tick(), 1, board.sequence}, {team.a}, LandUnloadPayload{0, true}}));
                for (int i = 0; i < 10; ++i) take(game->step(serial));
                expect(game->unit_state(rider) && remaining(*game) < paused && remaining(*game) > 0,
                    "the surviving infection resumes after unloading");
            }
            expect(checkpoint_bytes(board.session) == checkpoint_bytes(saved.session), "garrison pause survives restore");
        } else {
            for (const bool edge : {false, true}) {
                auto trial = scene;
                auto& saber = trial.content.land.attacks.at(member_a).front();
                saber.damage_frame = 0;
                saber.speed = whole(1);
                Driver returning(std::move(trial));
                const auto team = find_ids(returning.session);
                auto point = returning.session.unit_state(team.a)->position;
                point.x = sim::math::add(point.x, whole(3)).value();
                point.z = sim::math::add(point.z, edge ? whole(4) : Fixed::from_ratio(399, 100).value()).value();
                auto& state = *checkpoint_detail::Access::state_for_testing(returning.session).land;
                state.ongoing_effects.emplace_back(session_detail::LandThrow{{team.a, 0, {}}, 2, kind, point, {}, true});
                returning.step(serial);
                expect(state.held_by_attack(team.a) == edge, "the 3D saber catch is strict at the 3-4-5 boundary");
                const auto snapshot = returning.session.snapshot();
                const auto drawn = snapshot->render_projectiles();
                const auto* flight = state.ongoing_effects.empty() ? nullptr
                    : std::get_if<session_detail::LandThrow>(&state.ongoing_effects.front());
                expect(drawn.size() == snapshot->projectiles().size() + (edge ? 1U : 0U)
                    && (!edge || (drawn.back().shooter == team.a && drawn.back().step.x < Fixed{}
                        && flight && drawn.back().position == flight->position)),
                    "the returning blade follows the saved flight and disappears on catch");
            }
        }
        {
            auto trial = scene;
            auto& shot = trial.content.land.attacks.at(member_a).front();
            shot.damage_type = 1; shot.shield_damage = false; shot.amount = whole(16);
            shot.toss_release_frame = 3;
            shot.speed = whole(100);
            auto& rules = *trial.content.durability.damage;
            rules.damage_types = 2; rules.armor_mods = {whole(1), Fixed::from_ratio(1, 2).value()};
            auto& health = trial.content.durability.profiles[1];
            health.armor_type = 0; health.max_shields = whole(100);
            CommandBonusProfile boost, guard;
            boost.type = member_b; boost.bonus.applicable = {member_a};
            boost.bonus.percentages[1] = Fixed::from_ratio(1, 2).value();
            guard.type = enemy_member; guard.battlefield = true; guard.enabled_players = {2};
            guard.bonus.percentages[4] = Fixed::from_ratio(1, 2).value();
            trial.content.economy.command_bonuses = {guard, boost};
            Driver cast(std::move(trial));
            const auto team = find_ids(cast.session);
            EntityId victim{};
            for (const auto& unit : cast.session.snapshot()->instances())
                if (unit.type_id == enemy_member) victim = unit.entity_id;
            cast.order({team.container}, {kind, AbilityAction::activate, victim});
            cast.step(serial, 2);
            auto& state = *checkpoint_detail::Access::state_for_testing(cast.session).land;
            expect(state.held_by_attack(team.a), "caster remains held during throw");
            cast.step(serial, 2);
            expect(state.held_by_attack(team.a) == (kind == AbilityKind::saber_throw),
                "the infection toss releases before a distant projectile arrives");
            for (int i = 0; i < 18 && cast.session.durability_state(victim)->hull == whole(100000); ++i)
                cast.step(serial);
            expect(cast.session.durability_state(victim)->hull == whole(99994)
                && cast.session.durability_state(victim)->shields == whole(100),
                "throw hits use source damage, target defence, armour and shield flags");
        }
        if (kind == AbilityKind::infection) {
            // WLAB-66: the captured schedule. The guns are free at the release. A move order given before or on that
            // tick is dropped; the next tick's order counts. `ask` is the tick of the one move order, 0 for none.
            const auto first_tick = [&](bool toss, int ask) {
                auto trial = scene;
                trial.setup.units.back().position = {whole(380), whole(150), {}};
                trial.content.land.attacks.at(member_a).front().toss_release_frame = 12;
                auto& weapon = trial.content.combat.profiles.front().weapons.front();
                weapon.pulse_count = 200; // one long burst without gaps: a free gun shoots every tick
                weapon.pulse_delay_frames = 0;
                Driver cast(std::move(trial));
                const auto team = find_ids(cast.session);
                EntityId victim{};
                for (const auto& unit : cast.session.snapshot()->instances())
                    if (unit.type_id == enemy_member) victim = unit.entity_id;
                const auto shoots = [&] {
                    const auto output = take(cast.session.step(serial));
                    for (const auto& event : output.snapshot->combat_events())
                        if (event.kind == CombatEventKind::weapon_fired && event.shooter == team.a) return true;
                    return false;
                };
                // The gun already has its target before the throw, so no scan delays the first shot after it.
                bool busy = false;
                for (int i = 0; i < 90 && !busy; ++i) busy = shoots();
                expect(busy, "the caster shoots before it throws");
                if (toss) {
                    cast.order({team.container}, {kind, AbilityAction::activate, victim});
                    expect(!shoots(), "the throw stops the guns at once");
                }
                const auto start = cast.session.unit_state(team.a)->position;
                for (int i = 1; i <= 40; ++i) {
                    if (i == ask)
                        must(cast.session.submit({{cast.session.completed_tick(), 1, cast.sequence++}, {team.container},
                            MovePayload{{whole(300), whole(150), {}}}}));
                    const bool shot = shoots();
                    if (ask ? cast.session.unit_state(team.a)->position != start : shot) return i;
                }
                return 0;
            };
            const int shot = first_tick(true, 0), walk = first_tick(false, 1), step = first_tick(true, 13);
            const auto message = "the toss frees the guns at its release and takes orders one tick later (shot "
                + std::to_string(shot) + ", step " + std::to_string(step) + ", ordinary step " + std::to_string(walk) + ")";
            expect(shot == 12 && walk > 0 && step == 12 + walk, message.c_str());
            const int early = first_tick(true, 5), last = first_tick(true, 12);
            const auto dropped = "a move order during the toss is dropped, not kept (steps " + std::to_string(early)
                + " and " + std::to_string(last) + ")";
            expect(early == 0 && last == 0, dropped.c_str());
        }
        {
            // DG-40, TL-03: a script-protected target takes no throw damage and none from the infection.
            auto trial = scene;
            trial.content.land.attacks.at(member_a).front().damage_frame = 0;
            Driver cast(std::move(trial));
            const auto team = find_ids(cast.session);
            EntityId victim{};
            for (const auto& unit : cast.session.snapshot()->instances())
                if (unit.type_id == enemy_member) victim = unit.entity_id;
            const auto protect = [&](bool on) {
                must(cast.session.submit({{cast.session.completed_tick(), 1, cast.sequence++}, {2}, ScriptInvulnerablePayload{on}}));
            };
            protect(true);
            cast.step(serial);
            cast.order({team.container}, {kind, AbilityAction::activate, victim});
            cast.step(serial, 20);
            expect(cast.session.durability_state(victim)->hull == whole(100000),
                "throws respect script invulnerability on every squad member");
            protect(false);
            cast.step(serial, 50);
            cast.order({team.container}, {kind, AbilityAction::activate, victim});
            cast.step(serial, 20);
            expect(cast.session.durability_state(victim)->hull < whole(100000), "the same throw hurts once protection ends");
        }
        Driver driver(std::move(scene));
        const auto ids = find_ids(driver.session);
        EntityId enemy{};
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) enemy = unit.entity_id;
        driver.order({ids.container}, {kind, AbilityAction::activate, enemy});
        driver.step(serial, 2);
        expect(driver.session.durability_state(enemy)->hull == whole(100000)
            && slot_of(driver.session, ids.a, kind).ready_tick == 60, "throw recharges in flight");
        const auto bytes = checkpoint_bytes(driver.session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(bytes,
            checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
        driver.step(serial, 3);
        expect(driver.session.durability_state(enemy)->hull == whole(kind == AbilityKind::saber_throw ? 100000 : 99988),
            "saber waits for its throw clip and infection applies a source-free fraction each live frame");
        const auto winding = driver.session.snapshot();
        const auto runs = winding->land_runs();
        expect(winding->render_projectiles().size() == winding->projectiles().size()
            && (kind == AbilityKind::infection ? runs.empty() : runs.size() == 1 && runs.front().caster == ids.a
                && runs.front().started == 0 && runs.front().saber && !runs.front().saber->released
                && runs.front().saber->bearing != sim::math::Vec3{}),
            "only the saber caster faces the aim before release, with no free blade yet");
        driver.step(serial);
        const auto released = driver.session.snapshot();
        if (kind == AbilityKind::saber_throw) {
            const auto blades = released->render_projectiles();
            expect(blades.size() == released->projectiles().size() + 1 && blades.back().shooter == ids.a
                && blades.back().profile_key == ProjectileProfileKey{member_a, object_weapon, ProjectileProfileKind::ability}
                && !released->land_runs().empty() && released->land_runs().front().saber
                && blades.back().position == released->land_runs().front().saber->position,
                "the release service draws the member's ability projectile without adding a combat projectile");
        }
        driver.step(serial, 4);
        for (int step = 0; step < 8; ++step) take(resumed.session.step(serial));
        expect(driver.session.durability_state(enemy)->hull == whole(kind == AbilityKind::saber_throw ? 99995 : 99983)
            && checkpoint_bytes(resumed.session) == checkpoint_bytes(driver.session),
            "restored saber applies its armor row through shields, infection damages each frame");
        if (kind == AbilityKind::infection) {
            auto infected = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(driver.session),
                checkpoint::tactical_identities(driver.scene.setup.content_identity), factory(driver.scene.content), serial));
            driver.step(serial, 35);
            for (int step = 0; step < 35; ++step) take(infected.session.step(serial));
            expect(checkpoint_bytes(infected.session) == checkpoint_bytes(driver.session)
                && driver.session.durability_state(enemy)->hull == whole(99961),
                "restored infection deals 29 ticks without a final hit at exhaustion");

            // LR11-26, UA-07: survive the ten-point throw, then die to a periodic tick.
            auto lethal = driver.scene;
            for (auto& health : lethal.content.durability.profiles)
                if (health.type_id == enemy_member) health.max_hull = whole(12);
            Driver fatal(std::move(lethal));
            fatal.order({find_ids(fatal.session).container}, {kind, AbilityAction::activate, enemy});
            fatal.step(serial, 5);
            expect(fatal.deaths.contains(enemy) && fatal.deaths.at(enemy) == DamageKind::infection
                && damage_kind_name(fatal.deaths.at(enemy)) == "Damage_Infection",
                "a lethal infection tick selects the infection death clone");
        }
    }
}

// #11999: exercise a full three-wave drop without requiring mounted data.
void troop_drop_contracts(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    constexpr TypeId troopers = 17;
    auto scene = make_scene(terrain);
    scene.content.land.ability_effects = make_land_ability_effects();
    scene.content.abilities.profiles.front().abilities = {row(AbilityKind::tactical_bribe, 0, 7)};
    auto drop = row(AbilityKind::deploy_troopers, 0, 30);
    auto& payload = drop.land_payload.emplace();
    payload.object = troopers;
    payload.count = 1;
    auto& ropes = payload.ropes.emplace(LandPayloadProfile::Ropes{});
    for (std::size_t n = 0; n < ropes.size(); ++n) {
        const auto x = whole(n == 1 ? -4 : 4);
        const auto y = whole(10 * (static_cast<std::int64_t>(n) - 1));
        ropes[n].first = ropes[n].held = {x, y};
        ropes[n].release = {x, y, whole(21)};
    }
    auto& profiles = scene.content.abilities.profiles;
    profiles.insert(profiles.end() - 1, profile(enemy_member, {drop}));
    auto squad = scene.content.land.companies.back();
    squad.type = troopers;
    squad.company.id = "synthetic-troopers";
    squad.company.max_squad_size = 9;
    squad.company.team_type_authored = true;
    squad.company.team_locomotor = "LAND_TEAM_CONTAINER_LOCOMOTOR";
    const auto trooper = squad.company.members.front(); // assign must not alias its own row
    squad.company.members.assign(9, trooper);
    auto soldier = squad.members.front();
    soldier.type = member_b;
    soldier.hard_x = soldier.hard_y = whole(4);
    squad.members.assign(9, soldier);
    scene.content.land.companies.push_back(squad);
    scene.content.land.bribes[member_a] = {{}, whole(1400)};
    scene.content.land.bribe_prices[enemy_company] = whole(600);
    scene.content.land.bribe_prices[troopers] = whole(600);
    // #12814. The viewer can interpolate toward an already published wave while still
    // presenting the preceding tick, including more than once at high frame rates.
    {
        platform::LiveSession::Options options;
        options.pacing = platform::LiveSession::Pacing::driven;
        options.workers = 2;
        auto live = take(platform::LiveSession::start(scene.setup, scene.content, options));
        must(live->submit({2, {2}, AbilityPayload{AbilityKind::deploy_troopers, AbilityAction::activate}, 0}));
        live->advance_to(190);
        expect(live->wait_for(190, std::chrono::seconds(30)), "live troop drop reaches the third wave");
        live->stop();
        const auto motion = live->land_motion();
        if (!motion || motion->troop_drops.size() != 1) throw std::runtime_error("missing live troop drop");
        std::vector<platform::LiveLandMotion> frames;
        std::vector<EntityId> pending;
        std::set<EntityId> squad_ids;
        for (const auto offset : {LandTroopDrop::first, LandTroopDrop::second, LandTroopDrop::third}) {
            const auto tick = motion->troop_drops.front().started + offset;
            const auto before = live->land_motion_through(tick - 2, tick, frames, &pending);
            expect(before == 2 && frames[1].tick == tick && pending.size() == 3, "only the incoming wave waits");
            const auto incoming = pending;
            expect(live->land_motion_through(tick, tick, frames, &pending) == 0 && pending == incoming,
                "repeating a presented frame still hides the incoming wave");
            const auto first = live->land_motion_through(tick, tick + 1, frames, &pending);
            expect(first == 1 && pending.empty() && frames.front().troop_drops.size() == 1
                && std::ranges::equal(frames.front().troop_drops.front().riders, incoming),
                "the first rope pose shows exactly those riders");
            squad_ids.insert(incoming.begin(), incoming.end());
        }
        expect(squad_ids.size() == 9, "later waves never hide previously landed riders");
    }
    enum class Bribe { carrier, squad, none };
    for (const auto bribe : {Bribe::carrier, Bribe::squad, Bribe::none}) {
        Driver driver(scene);
        EntityId carrier{}, rider{};
        for (const auto& unit : driver.session.snapshot()->instances())
            if (unit.type_id == enemy_member) carrier = unit.entity_id;
        must(driver.session.submit({{driver.session.completed_tick(), 2, driver.sequence++}, {2},
            AbilityPayload{AbilityKind::deploy_troopers, AbilityAction::activate}}));
        driver.step(serial, 130);
        unsigned dropped = 0;
        for (const auto& body : driver.session.snapshot()->instances()) {
            if (body.owner != 2 || body.type_id != member_b) continue;
            rider = body.entity_id;
            ++dropped;
        }
        expect(dropped == 3 && driver.session.land_troop_drops().size() == 1, "#11999: first wave is on the ropes");
        if (!carrier || !rider) continue;
        check_control_restore(driver, "#11999: a save during the drop loads");
        if (bribe == Bribe::none) {
            driver.step(serial, 150);
            const auto origin = driver.session.unit_state(carrier)->position;
            std::set<std::pair<std::int64_t, std::int64_t>> slots;
            for (const auto& unit : driver.session.snapshot()->instances()) {
                if (unit.owner != 2 || unit.type_id != member_b) continue;
                const auto point = driver.session.unit_state(unit.entity_id)->position;
                const auto x = point.x.raw() - origin.x.raw(), y = point.y.raw() - origin.y.raw();
                expect(x >= whole(-13).raw() && x <= whole(13).raw()
                    && y >= whole(31).raw() && y <= whole(57).raw(), "#11999: all ranks gather left of the walker");
                slots.emplace((x + whole(18).raw()) / whole(12).raw(), (y - whole(26).raw()) / whole(12).raw());
            }
            expect(slots.size() == 9, "#11999: the full squad recovers nine distinct slots");
            check_control_restore(driver, "#11999: the assembled squad restores during pack-up");
            continue;
        }
        const auto victim = bribe == Bribe::carrier ? carrier : rider;
        driver.order({1}, {AbilityKind::tactical_bribe, AbilityAction::activate, victim});
        driver.step(serial, 2);
        expect(driver.session.unit_state(victim)->owner == 1, "#11999: bribe changed ownership");
        expect(driver.session.land_troop_drops().empty(), "#11999: breaking the deployment cancels later waves");
        check_control_restore(driver, "#11999: the save loads after either side of the deployment is bribed");
    }
}

// ---- G9 (legacy #3246): how a land cloak ends ---------------------------------------------------------------------------

void bind_cloak(UnitAbilityProfile& holder, const AbilityProfile& cloak) {
    auto& handler = holder.special.emplace_back();
    handler.kind = SpecialAbilityKind::stealth;
    handler.style = SpecialActivationStyle::user_input;
    handler.name = cloak.gui_activated_ability_name;
}

AbilityProfile cloak_row(const AbilityKind kind, const std::uint32_t expiration, const std::uint32_t recharge) {
    auto cloak = row(kind, expiration, recharge);
    cloak.gui_activated_ability_name = "Hide";
    return cloak;
}

// WLAB-31: a switch-off before the time limit fades out in 0.3 s; the expiry keeps the handler's fade.
void cloak_switch_fades(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const auto kind : {AbilityKind::stealth, AbilityKind::force_cloak}) {
        auto scene = make_movement_scene(terrain, Fixed::from_ratio(1, 4).value());
        const auto cloak = cloak_row(kind, 6, 9);
        auto& holder = scene.content.abilities.profiles[2];
        holder.abilities = {cloak};
        bind_cloak(holder, cloak);
        Driver mode(std::move(scene));
        mode.step(serial, 2);
        const auto ids = find_ids(mode.session);
        mode.order({ids.container}, AbilityPayload{kind, AbilityAction::activate});
        mode.step(serial);
        const bool on = mode.session.ability_state(ids.b)->stealth_on && !instance_of(mode.session, ids.b).stun_revealed;
        mode.order({ids.container}, AbilityPayload{kind, AbilityAction::deactivate});
        mode.step(serial);
        expect(on && !mode.session.ability_state(ids.b)->stealth_on && instance_of(mode.session, ids.b).stun_revealed,
            "WLAB-31: a switch-off before the time limit ends the cloak with the 0.3 s fade");
        mode.step(serial);
        expect(!instance_of(mode.session, ids.b).stun_revealed, "WLAB-31: the fade mark lasts one frame");
        mode.step(serial, 12);
        mode.order({ids.container}, AbilityPayload{kind, AbilityAction::activate});
        bool marked = false;
        for (int i = 0; i < 8; ++i) {
            mode.step(serial);
            marked = marked || instance_of(mode.session, ids.b).stun_revealed;
        }
        expect(mode.diagnostics == 0 && !mode.session.ability_state(ids.b)->stealth_on && !marked,
            "WLAB-31: the time limit ends the cloak with the handler's own fade");
    }
}

// WLAB-31, WLAB-58: Force disabling ends an active Force cloak with the handler's fade and leaves the countdown running.
void force_cloak_disabled(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    auto scene = force_scene(terrain, 800);
    const auto cloak = cloak_row(AbilityKind::force_cloak, 240, 9);
    auto& holder = scene.content.abilities.profiles[0];
    holder.abilities = {cloak};
    bind_cloak(holder, cloak);
    scene.content.land.ability_effects = make_land_ability_effects();
    Driver driver(std::move(scene));
    driver.step(serial, 2);
    const auto ids = find_ids(driver.session);
    const auto start = driver.session.completed_tick();
    driver.order({ids.container}, AbilityPayload{AbilityKind::force_cloak, AbilityAction::activate});
    driver.step(serial);
    expect(driver.diagnostics == 0 && driver.session.ability_state(ids.a)->stealth_on
        && !driver.session.land_force_disable_stamp(ids.a).has_value(), "the Force cloak starts outside the carrier's radius");
    must(driver.session.submit({{driver.session.completed_tick(), 2, driver.sequence++}, {2},
        MovePayload{{whole(700), whole(650), {}}}}));
    bool ended = false, marked = false;
    for (int i = 0; i < 200 && !ended; ++i) {
        driver.step(serial);
        ended = !driver.session.ability_state(ids.a)->stealth_on;
        marked = instance_of(driver.session, ids.a).stun_revealed;
    }
    const auto slot = slot_of(driver.session, ids.a, AbilityKind::force_cloak);
    expect(ended && driver.session.land_force_disable_stamp(ids.a).has_value() && slot.active && !marked,
        "WLAB-31: Force disabling ends the Force cloak with its own fade and leaves the slot on");
    while (driver.session.completed_tick() < start + 241) driver.step(serial);
    const auto expired = slot_of(driver.session, ids.a, AbilityKind::force_cloak);
    expect(!expired.active && expired.ready_tick == start + 240 + 9,
        "WLAB-58: the countdown runs on to its end and recharges as after an expiry");
}

// The earthquake scene: member A holds the cloak and an earthquake special attack on the marked enemy type.
Scene quake_scene(const std::shared_ptr<const LandTerrain>& terrain, const AbilityKind kind) {
    auto scene = make_scene(terrain);
    scene.content.land.ability_effects = make_land_ability_effects();
    const auto cloak = cloak_row(kind, 240, 9);
    auto& holder = scene.content.abilities.profiles.front();
    holder.abilities = {cloak};
    bind_cloak(holder, cloak);
    auto& attack = scene.content.land.attacks[member_a].emplace_back();
    attack.name = "synthetic-quake";
    attack.kind = AbilityKind::none;
    attack.style = LandAttackStyle::earthquake;
    attack.range.activation_max = whole(1200);
    attack.filter.applicable_types = {enemy_member};
    attack.interval = 2;
    attack.chance = whole(1);
    attack.percentage = Fixed::from_ratio(1, 1000).value();
    scene.content.land.earthquake_targets = {enemy_member};
    return scene;
}

EntityId enemy_of(const TacticalSession& session) {
    for (const auto& unit : session.snapshot()->instances()) if (unit.type_id == enemy_member) return unit.entity_id;
    return invalid_entity_id;
}

struct QuakeRun { Bytes state; std::vector<std::uint64_t> marks; };

// A cloaked caster starts an earthquake; later an uncloaked caster's earthquake is ended by the cloak's switch-on.
QuakeRun quake_script(const Scene& source, const AbilityKind kind, const sim::PartitionExecutor& executor, const bool check) {
    Driver driver(source);
    driver.step(executor, 2);
    const auto ids = find_ids(driver.session);
    const auto enemy = enemy_of(driver.session);
    QuakeRun run;
    const auto step = [&](const std::uint64_t count) {
        for (std::uint64_t i = 0; i < count; ++i) {
            driver.step(executor);
            if (instance_of(driver.session, ids.a).stun_revealed) run.marks.push_back(driver.session.completed_tick());
        }
    };
    driver.order({ids.container}, AbilityPayload{kind, AbilityAction::activate});
    step(1);
    const bool cloaked = driver.session.ability_state(ids.a)->stealth_on;
    must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.container}, AttackPayload{enemy}}));
    step(1);
    const auto& land = *checkpoint_detail::Access::state_for_testing(driver.session).land;
    const bool quaking = land.held_by_attack(ids.a);
    const auto marks = run.marks.size();
    if (check) {
        expect(cloaked && quaking && !driver.session.ability_state(ids.a)->stealth_on
            && slot_of(driver.session, ids.a, kind).active,
            "WLAB-47: an earthquake start ends the caster's cloak and leaves its countdown running");
        expect(marks == (kind == AbilityKind::force_cloak ? 0U : 1U),
            "WLAB-58: the earthquake ends a Force cloak with its own fade and another cloak with the 0.3 s fade");
    }
    step(250);
    const auto before = driver.session.durability_state(enemy)->hull;
    must(driver.session.submit({{driver.session.completed_tick(), 1, driver.sequence++}, {ids.container}, AttackPayload{enemy}}));
    step(3);
    const bool restarted = land.held_by_attack(ids.a) && driver.session.durability_state(enemy)->hull < before;
    driver.order({ids.container}, AbilityPayload{kind, AbilityAction::activate});
    step(1);
    const auto after = driver.session.durability_state(enemy)->hull;
    step(6);
    if (check) {
        expect(restarted && driver.session.ability_state(ids.a)->stealth_on && !land.held_by_attack(ids.a)
            && driver.session.durability_state(enemy)->hull == after,
            "WLAB-58: the cloak's switch-on ends the caster's earthquake");
    }
    run.state = driver.session.canonical_state_bytes();
    return run;
}

void cloak_and_quake(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const auto kind : {AbilityKind::stealth, AbilityKind::force_cloak}) {
        const auto scene = quake_scene(terrain, kind);
        const auto base = quake_script(scene, kind, serial, true);
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            const auto run = quake_script(scene, kind, threads, false);
            test_support::ReverseOrderExecutor reverse(workers);
            const auto reversed = quake_script(scene, kind, reverse, false);
            expect(run.state == base.state && run.marks == base.marks && reversed.state == base.state
                && reversed.marks == base.marks, "G9: cloak ends and fade marks agree at 1/2/4/8 workers and reversed partitions");
        }
    }
}

// WST-06: an ordinary stun ends a cloak only while it hides the unit, with the 0.3 s fade.
void stun_reveals_hidden_cloak(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    for (const bool hidden : {true, false}) {
        auto scene = make_scene(terrain);
        scene.content.land.ability_effects = make_land_ability_effects();
        auto ability = row(AbilityKind::stun, 0, 20);
        ability.gui_activated_ability_name = "synthetic-wave";
        scene.content.abilities.profiles.front().abilities = {ability};
        auto& attack = scene.content.land.attacks[member_a].emplace_back();
        attack.name = ability.gui_activated_ability_name;
        attack.kind = AbilityKind::stun;
        attack.filter.applicable_types = {enemy_member};
        attack.duration = 4;
        attack.radius = whole(1200);
        scene.content.land.stunnable_types = {enemy_member};
        const auto cloak = cloak_row(AbilityKind::stealth, 240, 9);
        auto& profiles = scene.content.abilities.profiles;
        auto& holder = *profiles.insert(profiles.end() - 1, profile(enemy_member, {cloak}));
        holder.stealth_detection_frames = hidden ? 0U : 1000U;
        bind_cloak(holder, cloak);
        Driver driver(std::move(scene));
        const auto victim = enemy_of(driver.session);
        must(driver.session.submit({{0, 2, 1}, {2}, AbilityPayload{AbilityKind::stealth, AbilityAction::activate}}));
        driver.step(serial, 2);
        const bool on = driver.session.ability_state(victim)->stealth_on;
        driver.order({1}, {AbilityKind::stun, AbilityAction::activate});
        bool marked = false, stunned = false;
        for (int i = 0; i < 4; ++i) {
            driver.step(serial);
            marked = marked || instance_of(driver.session, victim).stun_revealed;
            const auto& land = *checkpoint_detail::Access::state_for_testing(driver.session).land;
            stunned = stunned || land.held_by_attack(victim);
        }
        const auto state = driver.session.ability_state(victim);
        expect(on && stunned && state->stealth_on == !hidden && marked == hidden,
            hidden ? "WST-06: a stun ends a hiding cloak with the 0.3 s fade" : "WST-06: a stun leaves a cloak that does not hide the unit");
    }
}

void contracts() {
    charge_and_stock_contracts();
    vocabulary_and_flags();
    timers();
    gate();
    range();
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    session_contracts(field.terrain);
    payload_contracts(field.terrain);
    thrown_bombs(field.terrain);
    dropped_bomb(field.terrain);
    land_mines(field.terrain);
    vehicle_theft(field.terrain, false);
    land_conversions(field.terrain);
    takeover_bookkeeping(field.terrain);
    land_conversion_decay(field.terrain);
    vehicle_theft(field.terrain, true);
    owner_change_state(field.terrain);
    paid_recharge(field.terrain);
    movement_abilities(field.terrain);
    jump_and_deploy(field.terrain);
    builder_transitions(field.terrain);
    deployment_fire(field.terrain);
    jump_capability(field.terrain);
    jump_flight(field.terrain);
    group_move_during_jump(field.terrain);
    jump_during_boarding(field.terrain);
    cloak_orders(field.terrain);
    weapon_modes_and_swaps(field.terrain);
    hunt_orders(field.terrain);
    mounted_weapon_fire(field.terrain);
    land_attacks(field.terrain);
    autofired_targeted_abilities(field.terrain);
    land_directed_drain(field.terrain);
    land_drain_and_stun(field.terrain);
    land_lightning_facing(field.terrain);
    land_lightning_bodies(field.terrain);
    land_lightning_and_quake(field.terrain);
    land_melee(field.terrain);
    land_flame_contracts();
    land_area_attacks(field.terrain);
    land_burning(field.terrain);
    land_lure(field.terrain);
    land_ability_armor(field.terrain);
    lure_transit(field.terrain);
    land_throws(field.terrain);
    force_disabling(field.terrain);
    base_shields(field.terrain);
    base_shield_power(field.terrain);
    shield_crossings(field.terrain);
    force_disabling_in_flight(field.terrain);
    cloak_switch_fades(field.terrain);
    force_cloak_disabled(field.terrain);
    cloak_and_quake(field.terrain);
    stun_reveals_hidden_cloak(field.terrain);
    determinism(field.terrain);
    autofire_preference(field.terrain);
    no_content(field.terrain);
    space_refuses_land_kinds();
    troop_drop_contracts(field.terrain);
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "healing") { healing_source_contract(); damage_change_contract(); }
        else if (argc == 2 && std::string_view(argv[1]) == "hazard") healing_and_hazard_contract();
        else if (argc == 2 && std::string_view(argv[1]) == "ping") spawned_support_contract(true);
        else if (argc == 2 && std::string_view(argv[1]) == "protection") spawned_support_contract(false);
        else if (argc == 2 && std::string_view(argv[1]) == "sight") land_channel_contract(true);
        else if (argc == 2 && std::string_view(argv[1]) == "repair") land_channel_contract(false);
        else if (argc == 2) command_source_contract(argv[1]);
        else contracts();
        return checks.finish();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
