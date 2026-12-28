#include "eawr/presentation/ui/ability_buttons.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/key_map.hpp"

#include <algorithm>
#include <array>
#include <map>

namespace eawr::presentation::ui {
std::string resolved_ability_icon(const std::string_view type, const std::uint32_t ability,
                                  const data::Catalog* objects, const std::function<bool(std::string_view)>& available) {
    // CBA-04, WLAB-81: authored art wins when it can be drawn.
    auto icon = ability_card_looks(type, ability, objects, nullptr).icon;
    if (icon.empty() || !available || !available(icon)) return std::string(ability_icon(ability));
    return icon;
}
namespace {

// CBA-04: the engine's icon per UnitAbilityType value (FoC debug build); empty where it has none.
constexpr std::array<std::string_view, ability_count> ability_icons{
    "", "i_sa_defend_mode.tga", "i_sa_deploy.tga", "i_sa_interdict.tga", "", "i_sa_barrage_area.tga",
    "i_sa_hunt.tga", "i_sa_spread_out.tga", "", "i_sa_power_to_engines.tga", "i_sa_lure.tga",
    "i_sa_rocket_attack.tga", "", "i_sa_force_crush.tga", "i_sa_force_push.tga", "i_sa_force_lighting.tga",
    "i_sa_flame_thrower.tga", "i_sa_jetpack_jump.tga", "i_sa_capture_vehicles.tga", "i_sa_force_protect.tga",
    "i_sa_hack_turret.tga", "i_sa_repair_vehicle.tga", "i_sa_sticky_bomb.tga", "i_sa_electronic_scramble.tga",
    "i_sa_area_heal.tga", "i_sa_join_me.tga", "", "i_sa_tow_cable_attack.tga", "i_sa_sensor_ping.tga",
    "i_sa_power_to_weapons.tga", "i_sa_tractor_beam.tga", "i_sa_fire_energy_weapon.tga", "i_sa_missile_jammer.tga",
    "i_sa_evasive_maneuvers.tga", "i_sa_lucky_shot.tga", "i_sa_Harmonic_bomb.tga", "i_sa_drop_bomb.tga",
    "i_sa_all_ships_concentrate_fire.tga", "i_sa_deploy_stormtroopers.tga", "i_sa_self_destruct.tga",
    "i_sa_sprint.tga", "i_sa_ion_cannon_shot.tga", "i_sa_weaken_enemy.tga", "i_sa_s_foil_mode.tga",
    "i_sa_cover_me.tga", "i_sa_maximum_firepower.tga", "i_sa_capture_vehicles.tga", "i_sa_weaken_enemy.tga",
    "i_sa_force_cloak.tga", "i_sa_stun.tga", "i_sa_contaminate.tga", "i_sa_berserker.tga", "i_sa_force_sight.tga",
    "i_sa_saber_throw.tga", "i_sa_force_cloak.tga", "i_sa_fire_energy_weapon.tga", "i_sa_laser_defense.tga",
    "i_sa_force_confuse.tga", "i_sa_leech_shields.tga", "i_sa_tactical_bribe.tga", "i_sa_swap_weapons.tga",
    "i_sa_cluster_bomb.tga", "i_sa_full_salvo.tga", "i_sa_sensor_jamming.tga", "i_sa_place_remote_bomb.tga",
    "i_sa_detonate_remote_bomb.tga", "i_sa_infection.tga", "i_sa_proximity_mines.tga", "i_sa_stim_pack.tga",
    "i_sa_drain_life.tga", "i_sa_blast.tga", "i_sa_buzz_droids.tga", "i_sa_shield_flare.tga", "i_sa_summon.tga",
    "i_sa_corrupt_systems.tga", "i_sa_deploy_squad.tga", ""};

// CBA-09: a target first (an object, a position or passable terrain).
constexpr std::array<std::string_view, 33> targeted_abilities{
    "PROXIMITY_MINES", "SUMMON", "RADIOACTIVE_CONTAMINATE",
    "BARRAGE", "TRACTOR_BEAM", "ENERGY_WEAPON", "LUCKY_SHOT", "CONCENTRATE_FIRE", "ION_CANNON_SHOT", "SUPER_LASER",
    "FORCE_TELEKINESIS", "FORCE_LIGHTNING", "FLAME_THROWER", "CAPTURE_VEHICLE", "TARGETED_HACK", "STICKY_BOMB",
    "CABLE_ATTACK", "MAXIMUM_FIREPOWER", "BERSERKER", "SABER_THROW", "LEECH_SHIELDS", "PLACE_REMOTE_BOMB",
    "INFECTION", "JET_PACK", "DISTRACT", "FOW_REVEAL_PING", "WEAKEN_ENEMY", "BUZZ_DROIDS", "CORRUPT_SYSTEMS",
    "TARGETED_INVULNERABILITY", "TARGETED_REPAIR", "TACTICAL_BRIBE", "FIRE_LOBBING_SUPERWEAPON"};

struct Group {
    std::uint32_t ability{};
    std::uint32_t second{ability_none};
    std::size_t first_column{};
    std::size_t last_column{};
    std::vector<std::size_t> units; // card unit indices, card order
};

} // namespace

std::string_view to_string(const AbilityStatus status) noexcept {
    switch (status) {
    case AbilityStatus::ready: return "ready";
    case AbilityStatus::active: return "active";
    case AbilityStatus::recharging: return "recharging";
    case AbilityStatus::disabled: return "disabled";
    }
    return "ready";
}

std::string_view to_string(const AbilityRequest::Kind kind) noexcept {
    switch (kind) {
    case AbilityRequest::Kind::activate: return "activate";
    case AbilityRequest::Kind::deactivate: return "deactivate";
    case AbilityRequest::Kind::autofire_on: return "autofire_on";
    case AbilityRequest::Kind::autofire_off: return "autofire_off";
    }
    return "activate";
}

std::string_view ability_icon(const std::uint32_t ability) noexcept {
    return ability < ability_icons.size() ? ability_icons[ability] : std::string_view{};
}

bool ability_targeted(const std::uint32_t ability) noexcept {
    const std::string_view name = ability_name(ability);
    return !name.empty() && std::find(targeted_abilities.begin(), targeted_abilities.end(), name) != targeted_abilities.end();
}

bool ability_targets_friendly(const std::uint32_t ability) noexcept {
    const auto name = ability_name(ability);
    return name == "TARGETED_INVULNERABILITY" || name == "TARGETED_REPAIR";
}

bool ability_target_admitted(const std::span<const sim::tactical::SpecialAbilityProfile> nested,
    const std::uint32_t ability, const sim::tactical::TypeId victim_type, const std::uint64_t victim_categories) noexcept {
    sim::tactical::SpecialTargetState victim;
    victim.type = victim_type;
    victim.categories = victim_categories;
    return ability_target_admitted(nested, ability, victim);
}

sim::tactical::SpecialTargetState ability_target_state(const sim::tactical::TacticalInstance& victim,
    const sim::tactical::CombatTable* combat, const sim::tactical::MotionTable* motion) noexcept {
    sim::tactical::SpecialTargetState state;
    state.type = victim.type_id;
    state.categories = victim.category_bits;
    state.in_nebula = victim.in_nebula;
    if (victim.durability) {
        state.living = victim.durability->hull.raw() > 0;
        // An unshielded unit publishes no shield value.
        state.shields_up = victim.durability->shield_generator_online && victim.durability->shields
            && victim.durability->shields->raw() > 0;
    }
    if (combat != nullptr)
        if (const auto* profile = combat->find(victim.type_id)) state.projectile_collision = profile->living_projectile_collision;
    if (motion != nullptr) state.ship_locomotor = motion->find(victim.type_id) != nullptr;
    return state;
}

bool ability_target_admitted(const std::span<const sim::tactical::SpecialAbilityProfile> nested,
    const std::uint32_t ability, const sim::tactical::SpecialTargetState& victim) noexcept {
    using Kind = sim::tactical::SpecialAbilityKind;
    Kind expected = Kind::none;
    if (ability_name(ability) == "MAXIMUM_FIREPOWER") expected = Kind::maximum_firepower;
    else switch (sim::tactical::ability_kind(ability_name(ability))) {
    case sim::tactical::AbilityKind::energy_weapon: expected = Kind::energy_weapon; break;
    case sim::tactical::AbilityKind::tractor_beam: expected = Kind::tractor_beam; break;
    case sim::tactical::AbilityKind::leech_shields: expected = Kind::leech_shields; break;
    case sim::tactical::AbilityKind::super_laser: expected = Kind::super_laser; break;
    case sim::tactical::AbilityKind::concentrate_fire: expected = Kind::concentrate_fire; break;
    case sim::tactical::AbilityKind::lucky_shot: expected = Kind::lucky_shot; break;
    case sim::tactical::AbilityKind::ion_cannon_shot: expected = Kind::ion_cannon_shot; break;
    default: return true;
    }
    // The sim picks one handler by the ability's gui name; this admits when any handler of the kind does, so with two
    // same-kind handlers the pointer can show valid where the order is then refused, never the reverse.
    bool any = false;
    for (const auto& handler : nested) {
        if (handler.kind != expected) continue;
        any = true;
        if (sim::tactical::special_target_admitted(handler, victim)) return true;
    }
    return !any;
}

AbilityBar ability_bar(const CardLayout& layout, const std::span<const CardUnit> units, const AbilityState& state,
                       const std::function<std::string_view(const CardUnit&, bool)>& icon) {
    AbilityBar bar;
    // CBA-01: one group per ability, in slot order; its columns are the columns of its cards.
    std::map<std::uint32_t, Group> groups;
    std::vector<std::uint32_t> order;
    for (const UnitCard& card : layout.cards) {
        if (card.ability == ability_none || card.unit >= units.size()) continue;
        auto [found, inserted] = groups.try_emplace(card.ability);
        Group& group = found->second;
        if (inserted) {
            group.ability = card.ability;
            group.first_column = card.slot / 2;
            order.push_back(card.ability);
        }
        group.last_column = card.slot / 2;
    }
    for (const std::uint32_t ability : order) {
        Group& group = groups[ability];
        // The group's units are every card unit of the ability, stacked or not (the engine's lists).
        group.units = layout.by_ability[ability];
        for (const std::size_t index : group.units) {
            if (units[index].second_ability != ability_none) group.second = units[index].second_ability;
        }
    }
    for (const std::uint32_t ability : order) {
        const Group& group = groups[ability];
        const bool two = group.second != ability_none;
        for (const bool second : {false, true}) {
            if (second && !two) break;
            const std::uint32_t shown = second ? group.second : group.ability;
            AbilityButton button;
            button.component = group.first_column + group.last_column + (second ? 1U : 0U);
            button.ability = shown;
            button.second = second;
            button.shifted = two;
            bool hidden = false;
            bool all_disabled = true;
            bool all_autofire = true;
            double recharge = 0.0;
            bool has_dial = false;
            const CardUnit* icon_unit = nullptr;
            bool icon_ready = false;
            for (const std::size_t index : group.units) {
                const CardUnit& unit = units[index];
                const std::uint32_t own = second ? unit.second_ability : unit.ability;
                if (second && own != shown) continue;
                const auto current = state.state(unit.id, shown);
                // CBA-02: a unit without a state for the ability hides the button.
                if (!current) {
                    hidden = true;
                    break;
                }
                if (current->status != AbilityStatus::disabled) all_disabled = false;
                if (!current->autofire) all_autofire = false;
                // CBA-05, CBA-11: a timed ability that is on draws its dial too (the share of its duration left).
                if (current->status == AbilityStatus::recharging || (current->status == AbilityStatus::active && current->recharge < 1.0)) {
                    has_dial = true;
                    recharge = std::max(recharge, current->recharge);
                }
                button.units.push_back(unit.id);
                // CBA-04: use the last visited unit, stopping at the first ready one.
                // Normalize the traversal by entity ID so card order cannot change the art.
                const bool ready = current->status == AbilityStatus::ready;
                if (!icon_unit || (ready && !icon_ready)
                    || (ready && icon_ready && unit.id < icon_unit->id)
                    || (!ready && !icon_ready && unit.id > icon_unit->id)) {
                    icon_unit = &unit;
                    icon_ready = ready;
                }
            }
            if (hidden || button.units.empty()) continue;
            if (icon && icon_unit) button.icon = icon(*icon_unit, second);
            if (button.icon.empty()) button.icon = std::string(ability_icon(shown));
            button.disabled = all_disabled;
            button.autofire = all_autofire;
            // CBA-05: no unit recharging counts as complete.
            button.recharge = has_dial ? std::clamp(recharge, 0.0, 1.0) : 1.0;
            bar.buttons.push_back(std::move(button));
        }
    }
    // CBA-08: the marks on each card, from the card's (first) unit.
    for (const UnitCard& card : layout.cards) {
        if (card.unit >= units.size()) continue;
        const CardUnit& unit = units[card.unit];
        for (const bool second : {false, true}) {
            const std::uint32_t ability = second ? unit.second_ability : unit.ability;
            if (ability == ability_none) continue;
            const auto current = state.state(unit.id, ability);
            if (!current) continue;
            CardAbilityMark mark;
            mark.slot = card.slot;
            mark.second = second;
            // CBA-08: the icon shows while the ability is active or recharging, and on autofire too.
            if (current->status == AbilityStatus::active || current->status == AbilityStatus::recharging || current->autofire) {
                if (icon) mark.icon = icon(unit, second);
                if (mark.icon.empty()) mark.icon = std::string(ability_icon(ability));
            }
            if (current->status == AbilityStatus::recharging || (current->status == AbilityStatus::active && current->recharge < 1.0)) {
                mark.dial = std::clamp(current->recharge, 0.0, 1.0);
            }
            mark.autofire = current->autofire;
            if (mark.icon.empty() && !mark.dial && !mark.autofire) continue;
            bar.marks.push_back(std::move(mark));
        }
    }
    return bar;
}

std::optional<AbilityRequest> ability_click(const AbilityButton& button, const bool right, const AbilityState& state) {
    if (button.units.empty() || button.ability == ability_none) return std::nullopt;
    AbilityRequest request;
    request.ability = button.ability;
    request.units = button.units;
    if (right) {
        // CBA-09: off when every unit is on autofire, else on.
        bool all = true;
        for (const sim::EntityId unit : button.units) {
            const auto current = state.state(unit, button.ability);
            if (current && !current->autofire) all = false;
        }
        request.kind = all ? AbilityRequest::Kind::autofire_off : AbilityRequest::Kind::autofire_on;
        return request;
    }
    bool all_active = true;
    bool any_ready = false;
    for (const sim::EntityId unit : button.units) {
        const auto current = state.state(unit, button.ability);
        if (!current) continue;
        if (current->status != AbilityStatus::active) all_active = false;
        if (current->status == AbilityStatus::ready) any_ready = true;
    }
    if (all_active) {
        request.kind = AbilityRequest::Kind::deactivate;
        return request;
    }
    // Nothing ready (all recharging or disabled): the engine plays its refusal and sends nothing.
    if (!any_ready) return std::nullopt;
    request.kind = AbilityRequest::Kind::activate;
    request.targeted = ability_targeted(button.ability);
    return request;
}

const KeyMapCommand* ability_hotkey_row(const PlayerSettings& settings, const KeyChord& chord) noexcept {
    if (chord.key.empty()) return nullptr;
    // #9031: the key map's CBA-10 rows, in index order (KM-S5: the lowest index wins when two share a chord).
    for (const KeyMapCommand& row : key_map_commands()) {
        if (row.ab10.empty() || !row.has_consumer()) continue;
        if (effective_key(settings, row) != chord) continue;
        if (ability_index(row.ab10) != ability_none) return &row;
    }
    return nullptr;
}

std::optional<std::uint32_t> ability_hotkey(const PlayerSettings& settings, const KeyChord& chord) noexcept {
    if (const KeyMapCommand* row = ability_hotkey_row(settings, chord)) return ability_index(row->ab10);
    return std::nullopt;
}

void ReadyAbilities::set_units(const std::span<const CardUnit> units) {
    known_.clear();
    known_.reserve(units.size());
    for (const CardUnit& unit : units) known_.push_back({unit.id, unit.ability, unit.second_ability});
}

std::optional<UnitAbilityState> ReadyAbilities::state(const sim::EntityId unit, const std::uint32_t ability) const {
    if (ability == ability_none) return std::nullopt;
    for (const Staged& staged : staged_) {
        if (staged.unit == unit && staged.ability == ability) return staged.state;
    }
    for (const Known& known : known_) {
        if (known.unit == unit && (known.first == ability || known.second == ability)) return UnitAbilityState{};
    }
    return std::nullopt;
}

} // namespace eawr::presentation::ui
