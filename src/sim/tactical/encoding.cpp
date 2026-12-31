#include "tactical_internal.hpp"

#include "../replay_internal.hpp"
#include "eawr/core/text.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

namespace eawr::sim::tactical {

std::string_view to_string(const OrderKind kind) noexcept {
    switch (kind) {
    case OrderKind::script_create_object: return "script_create_object";
    case OrderKind::script_teleport: return "script_teleport";
    case OrderKind::script_hold_fire: return "script_hold_fire";
    case OrderKind::script_change_owner: return "script_change_owner";
    case OrderKind::script_teleport_position: return "script_teleport_position";
    case OrderKind::script_face_immediate: return "script_face_immediate";
    case OrderKind::script_reset_ability_counter: return "script_reset_ability_counter";
    case OrderKind::script_prevent_opportunity_fire: return "script_prevent_opportunity_fire";
    case OrderKind::attack_detour: return "attack_detour";
    case OrderKind::script_fog_reveal: return "script_fog_reveal";
    case OrderKind::script_poll_creations: return "script_poll_creations";
    case OrderKind::script_debit: return "script_debit";
    case OrderKind::script_force_weather: return "script_force_weather";
    case OrderKind::script_enable_behavior: return "script_enable_behavior";
    case OrderKind::script_hide: return "script_hide";
    case OrderKind::script_hyperspace_in: return "script_hyperspace_in";
    case OrderKind::script_selectable: return "script_selectable";
    case OrderKind::script_prevent_ai: return "script_prevent_ai";
    case OrderKind::script_garrison_spawn: return "script_garrison_spawn";
    case OrderKind::battle_cheat: return "battle_cheat";
    case OrderKind::script_suspend_locomotor: return "script_suspend_locomotor";
    case OrderKind::script_cannot_be_killed: return "script_cannot_be_killed";
    case OrderKind::script_max_speed_override: return "script_max_speed_override";
    case OrderKind::script_capture_disable: return "script_capture_disable";
    case OrderKind::script_targeting_set: return "script_targeting_set";
    case OrderKind::script_cancel_hyperspace: return "script_cancel_hyperspace";
    case OrderKind::script_story: return "script_story";
    case OrderKind::script_recharge: return "script_recharge";
    case OrderKind::script_stance: return "script_stance";
    case OrderKind::battle_control: return "battle_control";
    case OrderKind::script_invulnerable: return "script_invulnerable";
    case OrderKind::script_despawn: return "script_despawn";
    case OrderKind::land_garrison: return "land_garrison";
    case OrderKind::land_unload: return "land_unload";
    case OrderKind::land_strike: return "land_strike";
    case OrderKind::tactical_superweapon: return "tactical_superweapon";
    case OrderKind::gift: return "gift";
    case OrderKind::none:
        return "none";
    case OrderKind::stop:
        return "stop";
    case OrderKind::move:
        return "move";
    case OrderKind::attack:
        return "attack";
    case OrderKind::damage:
        return "damage";
    case OrderKind::face:
        return "face";
    case OrderKind::attack_move:
        return "attack_move";
    case OrderKind::guard:
        return "guard";
    case OrderKind::ability:
        return "ability";
    case OrderKind::buy:
        return "buy";
    case OrderKind::cancel:
        return "cancel";
    case OrderKind::reinforce:
        return "reinforce";
    case OrderKind::pad_build:
        return "pad_build";
    case OrderKind::pad_sell:
        return "pad_sell";
    case OrderKind::credit_grant:
        return "credit_grant";
    case OrderKind::ai_reservation_debit: return "ai_reservation_debit";
    case OrderKind::intentional_quit: return "intentional_quit";
    case OrderKind::area_ability:
        return "area_ability";
    case OrderKind::manual_target:
        return "manual_target";
    case OrderKind::repair_hardpoint: return "repair_hardpoint";
    case OrderKind::retreat: return "retreat";
    case OrderKind::campaign_credit_release: return "campaign_credit_release";
    case OrderKind::special_fire: return "special_fire";
    case OrderKind::beacon: return "beacon";
    case OrderKind::reveal_all:
        return "reveal_all";
    }
    return "unknown";
}

namespace {
struct NamedDamage { DamageKind kind; std::string_view name; };
constexpr NamedDamage damage_kinds[]{{DamageKind::fire, "Damage_Fire"}, {DamageKind::force_lightning, "Damage_Force_Lightning"},
    {DamageKind::force_whirlwind, "Damage_Force_Whirlwind"}, {DamageKind::eat, "Damage_Eat"}, {DamageKind::crush, "Damage_Crush"},
    {DamageKind::infection, "Damage_Infection"}};
} // namespace

std::string_view damage_kind_name(const DamageKind kind) noexcept {
    for (const auto& row : damage_kinds) if (row.kind == kind) return row.name;
    return {};
}

DamageKind damage_kind(const std::string_view name) noexcept {
    const auto text = core::trim_view(name, core::xml_whitespace);
    for (const auto& row : damage_kinds) if (core::iequals(row.name, text)) return row.kind;
    return DamageKind::unspecified;
}

std::string_view to_string(const EventKind kind) noexcept {
    switch (kind) {
    case EventKind::controller_changed: return "controller_changed";
    case EventKind::order_accepted:
        return "order_accepted";
    case EventKind::order_rejected:
        return "order_rejected";
    case EventKind::hardpoint_destroyed:
        return "hardpoint_destroyed";
    case EventKind::unit_destroyed:
        return "unit_destroyed";
    case EventKind::victory:
        return "victory";
    case EventKind::spin_away_started:
        return "spin_away_started";
    case EventKind::spin_away_ended:
        return "spin_away_ended";
    case EventKind::reinforcement_unloaded:
        return "reinforcement_unloaded";
    case EventKind::station_replaced:
        return "station_replaced";
    case EventKind::pad_captured: return "pad_captured";
    case EventKind::pad_construction_started: return "pad_construction_started";
    case EventKind::pad_construction_completed: return "pad_construction_completed";
    case EventKind::player_quit: return "player_quit";
    case EventKind::pad_structure_sold: return "pad_structure_sold";
    case EventKind::ability_cancelled: return "ability_cancelled";
    case EventKind::ability_ready: return "ability_ready";
    case EventKind::special_weapon_fired: return "special_weapon_fired";
    case EventKind::special_weapon_ready: return "special_weapon_ready";
    case EventKind::manual_target_timeout: return "manual_target_timeout";
    case EventKind::tsw_approach_started: return "tsw_approach_started";
    case EventKind::tsw_speech_threshold: return "tsw_speech_threshold";
    case EventKind::tsw_in_range: return "tsw_in_range";
    case EventKind::tsw_power_up_started: return "tsw_power_up_started";
    case EventKind::tsw_attack_started: return "tsw_attack_started";
    case EventKind::tsw_target_destroyed: return "tsw_target_destroyed";
    case EventKind::planet_obliterated: return "planet_obliterated";
    case EventKind::tsw_debris_created: return "tsw_debris_created";
    case EventKind::tsw_sequence_complete: return "tsw_sequence_complete";
    case EventKind::object_owner_changed: return "object_owner_changed";
    case EventKind::ability_finished: return "ability_finished";
    case EventKind::overwhelming_odds: return "overwhelming_odds";
    }
    return "unknown";
}

std::string_view to_string(const RejectReason reason) noexcept {
    switch (reason) {
    case RejectReason::gift_recipient_invalid: return "gift_recipient_invalid";
    case RejectReason::none:
        return "none";
    case RejectReason::unit_not_live:
        return "unit_not_live";
    case RejectReason::unit_not_owned:
        return "unit_not_owned";
    case RejectReason::unit_not_controlled:
        return "unit_not_controlled";
    case RejectReason::target_not_live:
        return "target_not_live";
    case RejectReason::target_not_hostile:
        return "target_not_hostile";
    case RejectReason::not_damageable:
        return "not_damageable";
    case RejectReason::hardpoint_invalid:
        return "hardpoint_invalid";
    case RejectReason::target_is_unit:
        return "target_is_unit";
    case RejectReason::ability_unavailable:
        return "ability_unavailable";
    case RejectReason::cannot_produce:
        return "cannot_produce";
    case RejectReason::queue_full:
        return "queue_full";
    case RejectReason::insufficient_credits:
        return "insufficient_credits";
    case RejectReason::no_queue_entry:
        return "no_queue_entry";
    case RejectReason::not_in_pool:
        return "not_in_pool";
    case RejectReason::no_population_room:
        return "no_population_room";
    case RejectReason::invalid_position:
        return "invalid_position";
    case RejectReason::no_economy:
        return "no_economy";
    case RejectReason::arriving:
        return "arriving";
    case RejectReason::battle_decided:
        return "battle_decided";
    case RejectReason::target_hidden:
        return "target_hidden";
    case RejectReason::beacon_unavailable: return "beacon_unavailable";
    }
    return "unknown";
}

namespace detail {

core::Diagnostic diagnostic(
    const std::string_view code,
    std::string message,
    const std::string_view logical_path,
    const core::Severity severity) {
    return core::Diagnostic{
        .code = std::string(code),
        .severity = severity,
        .message = std::move(message),
        .logical_path = logical_path.empty()
            ? std::optional<std::string>{}
            : std::optional<std::string>{std::string(logical_path)},
        .line = std::nullopt,
        .column = std::nullopt,
        .source_id = std::string("tactical-v1"),
    };
}

std::size_t payload_prefix_size(const std::uint8_t opcode) noexcept {
    switch (opcode) {
    case opcode_script_create_object: return 48; // type, owner, reserved, position, identity
    case opcode_battle_control: return 16; // departing seat, version and bounded roster counts
    case 1:
        return 0;
    case 2:
    case opcode_beacon:
    case opcode_hazard_move:
    case opcode_script_teleport_position:
    case opcode_script_face_immediate:
    case opcode_attack_detour: // OR-29: the detour point
        return 24;
    case opcode_script_teleport_facing: // world point, then the facing quaternion x, y, z, w
        return 56;
    case 3:
        return 8;
    case opcode_damage:
        return 16;
    case 5:
        return 24;
    case 6:
    case 7:
        return 32;
    case 8:
        return 8;
    case opcode_attack_hardpoint:
    case opcode_manual_target:
    case opcode_special_fire:
    case opcode_land_garrison:
    case opcode_land_unload:
    case opcode_script_max_speed_override: // set flag, zero reserved word and the speed
    case opcode_battle_cheat: // kind, value and the object type
        return 16;
    case opcode_gift: // ADR-020: recipient seat and reserved word
    case opcode_tactical_superweapon: // TSW-10: stage and admission
    case opcode_script_invulnerable: // TL-03: enabled flag and zero reserved word
    case opcode_script_despawn: // #7886: the keep-link and flight flags (TL-22)
    case opcode_script_hold_fire: // enabled flag and zero reserved word
    case opcode_script_hide: // flag and zero reserved word
    case opcode_script_hyperspace_in: // frames and zero reserved word
    case opcode_script_selectable: // flag and zero reserved word
    case opcode_script_prevent_ai: // flag and zero reserved word
    case opcode_script_garrison_spawn: // flag and zero reserved word
    case opcode_script_suspend_locomotor: // flag and zero reserved word
    case opcode_script_cannot_be_killed: // flag and zero reserved word
    case opcode_script_capture_disable: // flag and zero reserved word
    case opcode_script_enable_behavior: // behaviour number | state << 8, zero reserved word
    case opcode_script_targeting_set: // set index and zero reserved word
    case opcode_script_cancel_hyperspace: // two zero reserved words
    case opcode_script_story: // action | flag << 8 | placed << 9, then the player; an ability lock and an owner change append more
    case opcode_script_recharge: // ability | authored << 8, then the frames
    case opcode_script_poll_creations: // TL-20: rounds and zero reserved word
    case opcode_script_stance: // the player, then the other player | ally << 31
    case opcode_script_force_weather: // WLEN-13: two zero reserved words
    case opcode_script_reset_ability_counter: // two zero reserved words
    case opcode_script_prevent_opportunity_fire: // flag and zero reserved word
    case opcode_script_teleport: // target unit
    case opcode_script_change_owner: // new owner and zero reserved word
    case 9:  // #530 buy: type
    case opcode_retreat: // action and reserved word
    case opcode_retreat_cinematic:
    case opcode_repair_hardpoint: // WSL-40: slot and zero reserved word
    case opcode_reveal_all: // V-20: player ID and the mode word (0 reveal, 1 restore the fog)
    case opcode_pad_build: // WBP-09: UC type
    case opcode_script_pad_build: // EX-60: UC type
    case opcode_credit_grant: // SAE-07: Q24 credits
    case opcode_campaign_credit_release: // WGA-54: Q24 request, negative means all
    case opcode_ai_reservation_debit: // WAS-25: Q24 credits
    case opcode_script_debit: // WGA-100: Q24 credits
    case opcode_prepaid_buy: // WAS-26: type
    case 10: // #530 cancel: queue, index
        return 8;
    case 11: // #530 reinforce: type, position
    case opcode_area_ability: // ability kind, reserved word, world point
    case opcode_land_strike: // LC-60/LC-64: strike kind, reserved word, world point
        return 32;
    case opcode_reserved_reinforce: // SAE-11: type, position, purchase token
        return 40;
    case opcode_reinforce_facing: // WR-X01: type, position, purchase token, explicit yaw
        return 48;
    case opcode_script_fog_reveal: // V-25: player, mode (0 reveal, 1 undo), handle, x, y, inner and outer radius
        return 48;
    case opcode_move_facing: // MV-40: destination, final yaw, flags (hazard, queued), zero reserved word
        return 40;
    case opcode_cancel_entry: // PU-17: queue, reserved zero, entry identity
        return 16;
    default:
        return 0;
    }
}

std::uint8_t command_opcode(const PlayerCommand& command) noexcept {
    return command.debug ? opcode_debug : payload_opcode(command);
}

std::uint8_t payload_opcode(const PlayerCommand& command) noexcept {
    if (std::holds_alternative<ScriptCreateObjectPayload>(command.payload)) return opcode_script_create_object;
    if (std::holds_alternative<ScriptTeleportPayload>(command.payload)) return opcode_script_teleport;
    if (std::holds_alternative<ScriptHoldFirePayload>(command.payload)) return opcode_script_hold_fire;
    if (const auto* to_point = std::get_if<ScriptTeleportPositionPayload>(&command.payload))
        return to_point->facing ? opcode_script_teleport_facing : opcode_script_teleport_position;
    if (std::holds_alternative<ScriptFaceImmediatePayload>(command.payload)) return opcode_script_face_immediate;
    if (std::holds_alternative<ScriptResetAbilityCounterPayload>(command.payload)) return opcode_script_reset_ability_counter;
    if (std::holds_alternative<ScriptPreventOpportunityFirePayload>(command.payload)) return opcode_script_prevent_opportunity_fire;
    if (std::holds_alternative<AttackDetourPayload>(command.payload)) return opcode_attack_detour;
    if (std::holds_alternative<ScriptFogRevealPayload>(command.payload)) return opcode_script_fog_reveal;
    if (std::holds_alternative<ScriptPollCreationsPayload>(command.payload)) return opcode_script_poll_creations;
    if (std::holds_alternative<ScriptDebitPayload>(command.payload)) return opcode_script_debit;
    if (std::holds_alternative<ScriptForceWeatherPayload>(command.payload)) return opcode_script_force_weather;
    if (std::holds_alternative<ScriptEnableBehaviorPayload>(command.payload)) return opcode_script_enable_behavior;
    if (std::holds_alternative<ScriptHidePayload>(command.payload)) return opcode_script_hide;
    if (std::holds_alternative<ScriptHyperspaceInPayload>(command.payload)) return opcode_script_hyperspace_in;
    if (std::holds_alternative<ScriptSelectablePayload>(command.payload)) return opcode_script_selectable;
    if (std::holds_alternative<ScriptPreventAiPayload>(command.payload)) return opcode_script_prevent_ai;
    if (std::holds_alternative<ScriptGarrisonSpawnPayload>(command.payload)) return opcode_script_garrison_spawn;
    if (std::holds_alternative<BattleCheatPayload>(command.payload)) return opcode_battle_cheat;
    if (std::holds_alternative<ScriptSuspendLocomotorPayload>(command.payload)) return opcode_script_suspend_locomotor;
    if (std::holds_alternative<ScriptCannotBeKilledPayload>(command.payload)) return opcode_script_cannot_be_killed;
    if (std::holds_alternative<ScriptMaxSpeedOverridePayload>(command.payload)) return opcode_script_max_speed_override;
    if (std::holds_alternative<ScriptCaptureDisablePayload>(command.payload)) return opcode_script_capture_disable;
    if (std::holds_alternative<ScriptTargetingSetPayload>(command.payload)) return opcode_script_targeting_set;
    if (std::holds_alternative<ScriptCancelHyperspacePayload>(command.payload)) return opcode_script_cancel_hyperspace;
    if (std::holds_alternative<ScriptStoryPayload>(command.payload)) return opcode_script_story;
    if (std::holds_alternative<ScriptRechargePayload>(command.payload)) return opcode_script_recharge;
    if (std::holds_alternative<ScriptStancePayload>(command.payload)) return opcode_script_stance;
    if (std::holds_alternative<ScriptChangeOwnerPayload>(command.payload)) return opcode_script_change_owner;
    if (std::holds_alternative<TacticalSuperweaponPayload>(command.payload)) return opcode_tactical_superweapon;
    if (std::holds_alternative<LandGarrisonPayload>(command.payload)) return opcode_land_garrison;
    if (std::holds_alternative<LandUnloadPayload>(command.payload)) return opcode_land_unload;
    if (std::holds_alternative<LandStrikePayload>(command.payload)) return opcode_land_strike;
    if (std::holds_alternative<BattleControlPayload>(command.payload)) return opcode_battle_control;
    if (std::holds_alternative<ScriptInvulnerablePayload>(command.payload)) return opcode_script_invulnerable;
    if (std::holds_alternative<ScriptDespawnPayload>(command.payload)) return opcode_script_despawn;
    if (std::holds_alternative<GiftPayload>(command.payload)) return opcode_gift;
    if (std::holds_alternative<RetreatPayload>(command.payload)) return opcode_retreat;
    if (std::holds_alternative<RetreatCinematicPayload>(command.payload)) return opcode_retreat_cinematic;
    if (std::holds_alternative<BeaconPayload>(command.payload)) return opcode_beacon;
    if (std::holds_alternative<AiReservationDebitPayload>(command.payload)) return opcode_ai_reservation_debit;
    if (std::holds_alternative<CampaignCreditReleasePayload>(command.payload)) return opcode_campaign_credit_release;
    if (const auto* buy = std::get_if<BuyPayload>(&command.payload); buy != nullptr && buy->prepaid)
        return opcode_prepaid_buy;
    if (const auto* cancel = std::get_if<CancelPayload>(&command.payload);
        cancel != nullptr && cancel->entry_id != 0) return opcode_cancel_entry;
    if (std::holds_alternative<RepairHardpointPayload>(command.payload)) return opcode_repair_hardpoint;
    if (std::holds_alternative<RevealAllPayload>(command.payload)) return opcode_reveal_all;
    if (const auto* move = std::get_if<MovePayload>(&command.payload);
        move != nullptr && move->final_yaw) return opcode_move_facing;
    if (const auto* move = std::get_if<MovePayload>(&command.payload);
        move != nullptr && move->through_hazards) return opcode_hazard_move;
    if (const auto* reinforce = std::get_if<ReinforcePayload>(&command.payload);
        reinforce != nullptr && reinforce->facing_yaw) return opcode_reinforce_facing;
    if (const auto* reinforce = std::get_if<ReinforcePayload>(&command.payload);
        reinforce != nullptr && reinforce->pool_token != 0) return opcode_reserved_reinforce;
    if (std::holds_alternative<QuitPayload>(command.payload)) return opcode_intentional_quit;
    if (std::holds_alternative<PadSellPayload>(command.payload)) return opcode_pad_sell;
    if (std::holds_alternative<AreaAbilityPayload>(command.payload)) return opcode_area_ability;
    if (std::holds_alternative<ManualTargetPayload>(command.payload)) return opcode_manual_target;
    if (std::holds_alternative<SpecialFirePayload>(command.payload)) return opcode_special_fire;
    if (std::holds_alternative<CreditGrantPayload>(command.payload)) return opcode_credit_grant;
    if (const auto* pad = std::get_if<PadBuildPayload>(&command.payload)) return pad->scripted ? opcode_script_pad_build : opcode_pad_build;
    // #531: an attack on one hardpoint has its own opcode, so attacks on a unit keep opcode 3 and their bytes.
    if (const auto* attack = std::get_if<AttackPayload>(&command.payload);
        attack != nullptr && attack->hardpoint != attack_hull) {
        return opcode_attack_hardpoint;
    }
    return static_cast<std::uint8_t>(order_kind(command.payload));
}

void append_controller_policy(std::vector<std::uint8_t>& bytes, const BattleControllerPolicy& policy,
    const std::uint32_t version) {
    sim::detail::append_u32(bytes, version);
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(policy.seats.size()));
    for (const auto& row : policy.seats) {
        sim::detail::append_u32(bytes, row.seat.value);
        sim::detail::append_u32(bytes, row.player);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(row.kind));
        sim::detail::append_u32(bytes, row.active ? 1U : 0U);
    }
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(policy.factions.size()));
    for (const auto& row : policy.factions) {
        sim::detail::append_u32(bytes, row.player);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(row.mode));
    }
}
void append_controller_unit(std::vector<std::uint8_t>& bytes, const UnitState& unit) {
    sim::detail::append_u64(bytes, unit.entity_id);
    sim::detail::append_u32(bytes, unit.controller_seat.value);
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(unit.control));
}

std::size_t command_body_size(const PlayerCommand& command) noexcept {
    // A targeted ability command (#561) appends its uint64 target.
    const auto* ability = std::get_if<AbilityPayload>(&command.payload);
    const std::size_t target = ability != nullptr ? (ability->position ? 24U : ability->target != invalid_entity_id ? 8U : 0U) : 0U;
    const auto* control = std::get_if<BattleControlPayload>(&command.payload);
    const auto roster = control ? 16U * control->policy.seats.size() + 8U * control->policy.factions.size() : 0U;
    const auto* story = std::get_if<ScriptStoryPayload>(&command.payload);
    const auto factors = story && story->action == StoryCommand::switch_control ? 5U * sizeof(std::int64_t) : 0U;
    return command_common_size + roster + factors
        + payload_prefix_size(payload_opcode(command)) + target
        + unit_list_header_size + 8U * command.units.size()
        + (command.origin != CommandOrigin::ordinary ? 16U : 0U)
        + (std::get_if<MovePayload>(&command.payload) != nullptr
            && std::get<MovePayload>(command.payload).append
            && !std::get<MovePayload>(command.payload).final_yaw ? 8U : 0U);
}

void append_player(std::vector<std::uint8_t>& bytes, const Player& player) {
    sim::detail::append_u32(bytes, player.player_id);
    sim::detail::append_u32(bytes, player.team_id);
    sim::detail::append_u64(bytes, player.faction_id);
    sim::detail::append_u32(bytes, player.flags);
    sim::detail::append_u32(bytes, 0);
}

void append_unit_record(std::vector<std::uint8_t>& bytes, const UnitState& unit) {
    sim::detail::append_u64(bytes, unit.entity_id);
    sim::detail::append_u64(bytes, unit.type_id);
    sim::detail::append_u32(bytes, unit.owner);
    sim::detail::append_u32(bytes, 0);
    sim::detail::append_i64(bytes, unit.position.x.raw());
    sim::detail::append_i64(bytes, unit.position.y.raw());
    sim::detail::append_i64(bytes, unit.position.z.raw());
    sim::detail::append_i64(bytes, unit.rotation.x.raw());
    sim::detail::append_i64(bytes, unit.rotation.y.raw());
    sim::detail::append_i64(bytes, unit.rotation.z.raw());
    sim::detail::append_i64(bytes, unit.rotation.w.raw());
}

void append_order(std::vector<std::uint8_t>& bytes, const Order& order) {
    sim::detail::append_u64(bytes, order.issued_tick);
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(order.kind));
    // #531: the reserved word holds the ordered hardpoint's index plus one, zero for none.
    sim::detail::append_u32(bytes, order.hardpoint == attack_hull ? 0U : order.hardpoint + 1U);
    sim::detail::append_i64(bytes, order.destination.x.raw());
    sim::detail::append_i64(bytes, order.destination.y.raw());
    sim::detail::append_i64(bytes, order.destination.z.raw());
    sim::detail::append_u64(bytes, order.target);
}

void append_command(std::vector<std::uint8_t>& bytes, const PlayerCommand& command) {
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(command_body_size(command)));
    sim::detail::append_u64(bytes, command.key.tick);
    sim::detail::append_u32(bytes, command.key.player_id);
    sim::detail::append_u64(bytes, command.key.sequence);
    bytes.push_back(command_opcode(command));
    // DC-4 #8372: a debug command (opcode 55) names its inner payload's opcode in the flags byte.
    bytes.push_back(command.debug ? payload_opcode(command) : std::uint8_t{0});
    sim::detail::append_u16(bytes, 0);
    if (const auto* tsw = std::get_if<TacticalSuperweaponPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(tsw->stage));
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(tsw->admission));
    } else if (const auto* garrison = std::get_if<LandGarrisonPayload>(&command.payload)) {
        sim::detail::append_u64(bytes, garrison->host);
        sim::detail::append_u32(bytes, garrison->bone);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* unload = std::get_if<LandUnloadPayload>(&command.payload)) {
        sim::detail::append_u64(bytes, unload->occupant);
        sim::detail::append_u32(bytes, unload->all ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* strike = std::get_if<LandStrikePayload>(&command.payload)) {
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(strike->kind));
        sim::detail::append_u32(bytes, 0);
        sim::detail::append_i64(bytes, strike->target.x.raw());
        sim::detail::append_i64(bytes, strike->target.y.raw());
        sim::detail::append_i64(bytes, strike->target.z.raw());
    } else if (const auto* control = std::get_if<BattleControlPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, control->departed.value);
        append_controller_policy(bytes, control->policy, 4);
    } else if (const auto* invulnerable = std::get_if<ScriptInvulnerablePayload>(&command.payload)) {
        sim::detail::append_u32(bytes, invulnerable->enabled ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* despawn = std::get_if<ScriptDespawnPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, despawn->keep_link ? 1U : 0U);
        sim::detail::append_u32(bytes, despawn->flight ? 1U : 0U);
    } else if (const auto* teleport = std::get_if<ScriptTeleportPayload>(&command.payload)) {
        sim::detail::append_u64(bytes, teleport->target);
    } else if (const auto* change = std::get_if<ScriptChangeOwnerPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, change->owner);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* hold = std::get_if<ScriptHoldFirePayload>(&command.payload)) {
        sim::detail::append_u32(bytes, hold->enabled ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* suspend = std::get_if<ScriptSuspendLocomotorPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, suspend->enabled ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* override_speed = std::get_if<ScriptMaxSpeedOverridePayload>(&command.payload)) {
        sim::detail::append_u32(bytes, override_speed->set ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
        sim::detail::append_i64(bytes, override_speed->speed.raw());
    } else if (const auto* behavior = std::get_if<ScriptEnableBehaviorPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, behavior->behavior | (behavior->enabled ? 256U : 0U));
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* capture_disable = std::get_if<ScriptCaptureDisablePayload>(&command.payload)) {
        sim::detail::append_u32(bytes, capture_disable->disable ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* targeting = std::get_if<ScriptTargetingSetPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, targeting->set);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* unkillable = std::get_if<ScriptCannotBeKilledPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, unkillable->enabled ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* to_point = std::get_if<ScriptTeleportPositionPayload>(&command.payload)) {
        sim::detail::append_i64(bytes, to_point->position.x.raw());
        sim::detail::append_i64(bytes, to_point->position.y.raw());
        sim::detail::append_i64(bytes, to_point->position.z.raw());
        if (to_point->facing) {
            sim::detail::append_i64(bytes, to_point->facing->x.raw());
            sim::detail::append_i64(bytes, to_point->facing->y.raw());
            sim::detail::append_i64(bytes, to_point->facing->z.raw());
            sim::detail::append_i64(bytes, to_point->facing->w.raw());
        }
    } else if (const auto* facing = std::get_if<ScriptFaceImmediatePayload>(&command.payload)) {
        sim::detail::append_i64(bytes, facing->position.x.raw());
        sim::detail::append_i64(bytes, facing->position.y.raw());
        sim::detail::append_i64(bytes, facing->position.z.raw());
    } else if (const auto* hide = std::get_if<ScriptHidePayload>(&command.payload)) {
        sim::detail::append_u32(bytes, hide->hidden ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* hyperspace = std::get_if<ScriptHyperspaceInPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, hyperspace->frames);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* selectable = std::get_if<ScriptSelectablePayload>(&command.payload)) {
        sim::detail::append_u32(bytes, selectable->selectable ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* prevent = std::get_if<ScriptPreventAiPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, prevent->excluded ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* garrison = std::get_if<ScriptGarrisonSpawnPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, garrison->enabled ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* cheat = std::get_if<BattleCheatPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(cheat->kind));
        sim::detail::append_u32(bytes, cheat->value);
        sim::detail::append_u64(bytes, cheat->type);
    } else if (std::holds_alternative<ScriptCancelHyperspacePayload>(command.payload)
               || std::holds_alternative<ScriptForceWeatherPayload>(command.payload)
               || std::holds_alternative<ScriptResetAbilityCounterPayload>(command.payload)) {
        sim::detail::append_u32(bytes, 0);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* polled = std::get_if<ScriptPollCreationsPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, polled->rounds);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* opportunity = std::get_if<ScriptPreventOpportunityFirePayload>(&command.payload)) {
        sim::detail::append_u32(bytes, opportunity->prevent ? 1U : 0U);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* detour = std::get_if<AttackDetourPayload>(&command.payload)) {
        sim::detail::append_i64(bytes, detour->point.x.raw());
        sim::detail::append_i64(bytes, detour->point.y.raw());
        sim::detail::append_i64(bytes, detour->point.z.raw());
    } else if (const auto* story = std::get_if<ScriptStoryPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(story->action) | (story->flag ? 0x100U : 0U)
            | (story->placed ? 0x200U : 0U));
        sim::detail::append_u32(bytes, story->player);
        if (story->action == StoryCommand::ability_lock) {
            sim::detail::append_u64(bytes, story->type);
            sim::detail::append_u32(bytes, static_cast<std::uint32_t>(story->ability.size()));
            for (const char value : story->ability) bytes.push_back(static_cast<std::uint8_t>(value));
        } else if (story->action == StoryCommand::change_owner) {
            sim::detail::append_u64(bytes, story->type);
            sim::detail::append_u32(bytes, story->count);
        } else if (story->action == StoryCommand::switch_control) {
            const auto& d = story->difficulty;
            for (const auto value : {d.hull, d.shields, d.damage, d.credits, d.build_time})
                sim::detail::append_i64(bytes, value.raw());
        }
    } else if (const auto* recharge = std::get_if<ScriptRechargePayload>(&command.payload)) {
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(recharge->ability) | (recharge->authored ? 0x100U : 0U));
        sim::detail::append_u32(bytes, recharge->frames);
    } else if (const auto* stance = std::get_if<ScriptStancePayload>(&command.payload)) {
        sim::detail::append_u32(bytes, stance->player);
        sim::detail::append_u32(bytes, stance->other | (stance->ally ? 0x80000000U : 0U));
    } else if (const auto* gift = std::get_if<GiftPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, gift->recipient.value);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* beacon = std::get_if<BeaconPayload>(&command.payload)) {
        sim::detail::append_i64(bytes, beacon->position.x.raw());
        sim::detail::append_i64(bytes, beacon->position.y.raw());
        sim::detail::append_i64(bytes, beacon->position.z.raw());
    } else if (const auto* repair = std::get_if<RepairHardpointPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, repair->hardpoint);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* reveal = std::get_if<RevealAllPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, reveal->player);
        sim::detail::append_u32(bytes, reveal->restore ? 1U : 0U);
    } else if (const auto* local = std::get_if<ScriptFogRevealPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, local->player);
        sim::detail::append_u32(bytes, local->undo ? 1U : 0U);
        sim::detail::append_u64(bytes, local->handle);
        sim::detail::append_i64(bytes, local->x.raw());
        sim::detail::append_i64(bytes, local->y.raw());
        sim::detail::append_i64(bytes, local->inner.raw());
        sim::detail::append_i64(bytes, local->outer.raw());
    } else if (const auto* cinematic = std::get_if<RetreatCinematicPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, cinematic->playing ? 1U : 0U);
        sim::detail::append_u32(bytes, cinematic->frame);
    } else if (const auto* retreat = std::get_if<RetreatPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(retreat->action));
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* special = std::get_if<SpecialFirePayload>(&command.payload)) {
        sim::detail::append_u64(bytes, special->target);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(special->admission));
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* manual = std::get_if<ManualTargetPayload>(&command.payload)) {
        sim::detail::append_u64(bytes, manual->target);
        sim::detail::append_u32(bytes, manual->hardpoint);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* area = std::get_if<AreaAbilityPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(area->ability));
        sim::detail::append_u32(bytes, 0);
        sim::detail::append_i64(bytes, area->point.x.raw());
        sim::detail::append_i64(bytes, area->point.y.raw());
        sim::detail::append_i64(bytes, area->point.z.raw());
    } else if (const auto* move = std::get_if<MovePayload>(&command.payload)) {
        sim::detail::append_i64(bytes, move->destination.x.raw());
        sim::detail::append_i64(bytes, move->destination.y.raw());
        sim::detail::append_i64(bytes, move->destination.z.raw());
        if (move->final_yaw) {
            // MV-40: opcode 38 carries the hazard and queued bits in its own flag word, never the HCB-57 tail.
            sim::detail::append_i64(bytes, move->final_yaw->raw());
            sim::detail::append_u32(bytes, (move->through_hazards ? 1U : 0U) | (move->append ? 2U : 0U));
            sim::detail::append_u32(bytes, 0);
        }
    } else if (const auto* attack = std::get_if<AttackPayload>(&command.payload)) {
        sim::detail::append_u64(bytes, attack->target);
        if (attack->hardpoint != attack_hull) {
            sim::detail::append_u32(bytes, attack->hardpoint);
            sim::detail::append_u32(bytes, 0);
        }
    } else if (const auto* damage = std::get_if<DamagePayload>(&command.payload)) {
        sim::detail::append_i64(bytes, damage->amount.raw());
        sim::detail::append_u32(bytes, damage->hardpoint);
        sim::detail::append_u32(bytes, 0);
    } else if (const auto* face = std::get_if<FacePayload>(&command.payload)) {
        sim::detail::append_i64(bytes, face->target.x.raw());
        sim::detail::append_i64(bytes, face->target.y.raw());
        sim::detail::append_i64(bytes, face->target.z.raw());
    } else if (const auto* attack_move = std::get_if<AttackMovePayload>(&command.payload)) {
        sim::detail::append_i64(bytes, attack_move->destination.x.raw());
        sim::detail::append_i64(bytes, attack_move->destination.y.raw());
        sim::detail::append_i64(bytes, attack_move->destination.z.raw());
        sim::detail::append_u64(bytes, attack_move->target);
    } else if (const auto* guard = std::get_if<GuardPayload>(&command.payload)) {
        sim::detail::append_i64(bytes, guard->destination.x.raw());
        sim::detail::append_i64(bytes, guard->destination.y.raw());
        sim::detail::append_i64(bytes, guard->destination.z.raw());
        sim::detail::append_u64(bytes, guard->target);
    } else if (const auto* ability = std::get_if<AbilityPayload>(&command.payload)) {
        // #561: a targeted ability sets the first reserved field to 1 and carries its target
        // hardpoint and target; any other ability command encodes exactly as before.
        const bool targeted = ability->target != invalid_entity_id;
        bytes.push_back(static_cast<std::uint8_t>(ability->ability));
        bytes.push_back(static_cast<std::uint8_t>(ability->action));
        sim::detail::append_u16(bytes, ability->position ? 2U : targeted ? 1U : 0U);
        sim::detail::append_u32(bytes, targeted ? ability->target_hardpoint : 0U);
        if (targeted) sim::detail::append_u64(bytes, ability->target);
        if (ability->position) {
            sim::detail::append_i64(bytes, ability->position->x.raw());
            sim::detail::append_i64(bytes, ability->position->y.raw());
            sim::detail::append_i64(bytes, ability->position->z.raw());
        }
    } else if (const auto* created = std::get_if<ScriptCreateObjectPayload>(&command.payload)) {
        sim::detail::append_u64(bytes, created->type);
        sim::detail::append_u32(bytes, created->owner);
        sim::detail::append_u32(bytes, created->reinforcement);
        sim::detail::append_i64(bytes, created->position.x.raw());
        sim::detail::append_i64(bytes, created->position.y.raw());
        sim::detail::append_i64(bytes, created->position.z.raw());
        sim::detail::append_u64(bytes, created->identity);
    } else if (const auto* buy = std::get_if<BuyPayload>(&command.payload)) {
        sim::detail::append_u64(bytes, buy->type);
    } else if (const auto* release = std::get_if<CampaignCreditReleasePayload>(&command.payload)) {
        sim::detail::append_i64(bytes, release->request.raw());
    } else if (const auto* grant = std::get_if<CreditGrantPayload>(&command.payload)) {
        sim::detail::append_i64(bytes, grant->amount.raw());
    } else if (const auto* debit = std::get_if<AiReservationDebitPayload>(&command.payload)) {
        sim::detail::append_i64(bytes, debit->amount.raw());
    } else if (const auto* script_debit = std::get_if<ScriptDebitPayload>(&command.payload)) {
        sim::detail::append_i64(bytes, script_debit->amount.raw());
    } else if (const auto* pad = std::get_if<PadBuildPayload>(&command.payload)) {
        sim::detail::append_u64(bytes, pad->type);
    } else if (const auto* cancel = std::get_if<CancelPayload>(&command.payload)) {
        sim::detail::append_u32(bytes, cancel->queue);
        sim::detail::append_u32(bytes, cancel->index);
        if (cancel->entry_id != 0) sim::detail::append_u64(bytes, cancel->entry_id);
    } else if (const auto* reinforce = std::get_if<ReinforcePayload>(&command.payload)) {
        sim::detail::append_u64(bytes, reinforce->type);
        sim::detail::append_i64(bytes, reinforce->position.x.raw());
        sim::detail::append_i64(bytes, reinforce->position.y.raw());
        sim::detail::append_i64(bytes, reinforce->position.z.raw());
        if (reinforce->pool_token != 0 || reinforce->facing_yaw) sim::detail::append_u64(bytes, reinforce->pool_token);
        if (reinforce->facing_yaw) sim::detail::append_i64(bytes, reinforce->facing_yaw->raw());
    }
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(command.units.size()));
    sim::detail::append_u32(bytes, 0);
    for (const auto unit : command.units) {
        sim::detail::append_u64(bytes, unit);
    }
    if (const auto* move = std::get_if<MovePayload>(&command.payload); move != nullptr && move->append && !move->final_yaw) {
        sim::detail::append_u32(bytes, 1); // HCB-57 tail version
        sim::detail::append_u32(bytes, 1); // append; no other flags in version 1
    }
    if (command.origin != CommandOrigin::ordinary) {
        sim::detail::append_u32(bytes, 0x4c525443U); // CTRL: optional provenance tail
        sim::detail::append_u32(bytes, 1);
        sim::detail::append_u32(bytes, command.issuing_seat.value);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(command.origin));
    }
}

void append_event(std::vector<std::uint8_t>& bytes, const Event& event) {
    sim::detail::append_u64(bytes, event.tick);
    sim::detail::append_u32(bytes, event.player);
    bytes.push_back(static_cast<std::uint8_t>(event.kind));
    bytes.push_back(static_cast<std::uint8_t>(event.order));
    bytes.push_back(static_cast<std::uint8_t>(event.reason));
    // Escape encoding (a clean u32 replaces it at the next format bump): indices below 255 stay one byte so
    // stock event bytes and digests are unchanged; 0xFF is followed by the u32 index.
    if (event.hardpoint < event_hardpoint_escape) {
        bytes.push_back(static_cast<std::uint8_t>(event.hardpoint));
    } else {
        bytes.push_back(static_cast<std::uint8_t>(event_hardpoint_escape));
        sim::detail::append_u32(bytes, event.hardpoint);
    }
    sim::detail::append_u64(bytes, event.sequence);
    sim::detail::append_u64(bytes, event.unit);
    if (event.kind == EventKind::special_weapon_fired) sim::detail::append_u32(bytes, event.special_pulse);
    if (event.kind == EventKind::controller_changed) {
        sim::detail::append_u32(bytes, event.previous_controller.value);
        sim::detail::append_u32(bytes, event.controller.value);
    }
}

core::Result<void> validate_command_shape(
    const PlayerCommand& command,
    const std::vector<Player>& players,
    const std::string_view context,
    const std::string_view logical_path,
    const bool land_domain,
    const bool shared_sides) {
    const auto issuer = std::find_if(players.begin(), players.end(),
        [&command](const Player& player) { return player.player_id == command.key.player_id; });
    if (issuer == players.end()) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_issuer,
            std::string(context) + ": issuer is not a declared player", logical_path));
    }
    // TL-27: a background player (Neutral's map ships, a story battle's third side) orders its own objects, as a script or its
    // AI does; it has no seat and is no contender, so it neither leaves, retreats, hands over control, gives credits nor uses the battle console.
    // On land only a commandable (lobby) player has an account, so a land script reward names one; in space any player with an account is paid.
    const bool background_order = command.origin != CommandOrigin::seat && !command.debug
        && !std::holds_alternative<QuitPayload>(command.payload) && !std::holds_alternative<RetreatPayload>(command.payload)
        && !std::holds_alternative<RetreatCinematicPayload>(command.payload)
        && !std::holds_alternative<BattleControlPayload>(command.payload) && !std::holds_alternative<GiftPayload>(command.payload)
        && !std::holds_alternative<BattleCheatPayload>(command.payload)
        && !(land_domain && std::holds_alternative<CreditGrantPayload>(command.payload));
    if (!issuer->commandable() && !background_order) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_issuer,
            std::string(context) + ": issuer is not a commandable player", logical_path));
    }
    if (command.units.size() > max_units_per_command) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::resource_limit,
            std::string(context) + ": unit list exceeds the per-command limit", logical_path));
    }
    if (command.debug && !debug_allowed_payload(command.payload))
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": a debug command carries only an allow-listed engine payload", logical_path));
    if (const auto* cheat = std::get_if<BattleCheatPayload>(&command.payload)) {
        const auto kind = static_cast<std::uint32_t>(cheat->kind);
        const bool toggle = battle_switch(command.payload);
        const bool decides = cheat->kind == BattleCheatKind::victory || cheat->kind == BattleCheatKind::end_battle;
        const bool grants = cheat->kind == BattleCheatKind::grant_credits;
        const bool heals = battle_heal(command.payload);
        const auto commandable = [&](const std::uint32_t id) {
            return std::any_of(players.begin(), players.end(), [&](const Player& player) { return player.player_id == id && player.commandable(); });
        };
        // A grant names a commandable player and a signed Q24 amount that is not zero and stays within the cap either way.
        const auto granted = static_cast<std::int64_t>(cheat->type);
        constexpr std::int64_t grant_limit = battle_cheat_credit_cap * math::Fixed::scale;
        const bool shaped = kind < battle_cheat_kind_count && command.debug && command.units.empty() != heals
            && (!land_domain || grants || toggle || heals || cheat->kind == BattleCheatKind::end_battle
                || (cheat->kind == BattleCheatKind::complete && commandable(cheat->value)))
            && (cheat->kind == BattleCheatKind::complete ? cheat->type == 0 && std::any_of(players.begin(), players.end(), [&](const Player& player) {
                      return player.player_id == cheat->value; })
                : toggle ? cheat->value <= battle_cheat_flip && cheat->type == 0
                : cheat->kind == BattleCheatKind::movement ? movement_change({}, {}, *cheat).has_value()
                : heals ? cheat->value == 0 && cheat->type == 0
                : decides ? cheat->type == 0 && commandable(cheat->value)
                : grants ? commandable(cheat->value) && granted != 0 && granted >= -grant_limit && granted <= grant_limit
                : cheat->value == 0 && cheat->type != 0);
        if (!shaped)
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": invalid battle console command (debug only, units for heal alone; land accepts damage, ceasefire, recharge, instantbuild, heal, endbattle, complete or a credit grant for a commandable player)", logical_path));
    }
    if (const auto* created = std::get_if<ScriptCreateObjectPayload>(&command.payload);
        // WGS-P11: only a script's space creation in a battle with shared sides may list one unit, the object whose script made it.
        created && (command.units.size() > 1 || (!command.units.empty() && (command.debug || land_domain || !shared_sides)) || created->type == 0
            || (created->identity & script_creation_namespace) == 0
            || created->identity == script_creation_namespace
            // #9969: a typed console creation in a controllers battle is a seat's own command; only a script's creation is engine-origin.
            || (!command.debug && (command.origin == CommandOrigin::seat || command.issuing_seat.value != 0))
            || (land_domain && (!command.debug || created->reinforcement != 0 || command.key.sequence >= console_spawn_sequence_limit
                || created->identity != console_spawn_reference(command.key.sequence)))
            || std::none_of(players.begin(), players.end(), [&](const Player& player) {
                return player.player_id == created->owner && (!land_domain || player.commandable());
            })))
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": invalid direct script creation", logical_path));
    // TL-20: engine-only, and every listed ID is a creation's base reference (the list rules below refuse a repeated one).
    if (const auto* polled = std::get_if<ScriptPollCreationsPayload>(&command.payload);
        polled && (polled->rounds == 0 || polled->rounds > max_script_poll_rounds || land_domain || command.debug || command.origin == CommandOrigin::seat || command.issuing_seat.value != 0
            || std::any_of(command.units.begin(), command.units.end(), [](const EntityId id) {
                   return (id & script_creation_namespace) == 0 || id == script_creation_namespace
                       || (id & (script_reference_member_limit - 1)) != 0;
               })))
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": invalid script creation poll", logical_path));
    if (const auto* scripted = std::get_if<PadBuildPayload>(&command.payload);
        scripted && scripted->scripted && (command.debug || command.origin == CommandOrigin::seat || command.issuing_seat.value != 0))
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": only a script starts an unpaid pad build", logical_path));
    if (const auto* tsw = std::get_if<TacticalSuperweaponPayload>(&command.payload);
        tsw && (command.units.size() != 1 || (tsw->stage != TswStage::start_approach && tsw->stage != TswStage::start_power_up)
            || (tsw->admission != TswAdmission::player && tsw->admission != TswAdmission::ai_object)))
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": the super weapon switch requires one unit, a known stage and a known admission", logical_path));
    if (const auto* garrison = std::get_if<LandGarrisonPayload>(&command.payload);
        garrison && garrison->host == invalid_entity_id)
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": garrison requires a host", logical_path));
    if (const auto* unload = std::get_if<LandUnloadPayload>(&command.payload);
        unload && (command.units.size() != 1 || unload->all != (unload->occupant == invalid_entity_id)))
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": unload requires one host and either one occupant or all", logical_path));
    if (const auto* control = std::get_if<BattleControlPayload>(&command.payload)) {
        if (command.origin != CommandOrigin::engine || command.issuing_seat.value != 0
            || control->departed.value == 0 || !command.units.empty()
            || control->policy.seats.empty() || control->policy.seats.size() > max_controller_seats
            || control->policy.factions.size() != 1)
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": invalid engine battle-control boundary", logical_path));
        return core::Result<void>::success();
    }
    if (const auto* gift = std::get_if<GiftPayload>(&command.payload); gift && gift->recipient.value == 0)
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": gift requires a recipient seat", logical_path));
    if (const auto* repair = std::get_if<RepairHardpointPayload>(&command.payload);
        repair != nullptr && (command.units.size() != 1 || repair->hardpoint >= max_hardpoints_per_type)) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": repair requires one station and a hardpoint below the per-type bound", logical_path));
    }
    // #530: a buy lists exactly its station; a cancel or reinforce lists no unit.
    if ((std::holds_alternative<BuyPayload>(command.payload) || std::holds_alternative<PadBuildPayload>(command.payload)
            || std::holds_alternative<PadSellPayload>(command.payload))
        && command.units.size() != 1) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": a buy lists exactly one station", logical_path));
    }
    if ((std::holds_alternative<CancelPayload>(command.payload)
            || std::holds_alternative<ReinforcePayload>(command.payload) || std::holds_alternative<CreditGrantPayload>(command.payload)
            || std::holds_alternative<AiReservationDebitPayload>(command.payload) || std::holds_alternative<ScriptDebitPayload>(command.payload)
            || std::holds_alternative<CampaignCreditReleasePayload>(command.payload)
            || std::holds_alternative<QuitPayload>(command.payload) || std::holds_alternative<RetreatPayload>(command.payload)
            || std::holds_alternative<RetreatCinematicPayload>(command.payload) || std::holds_alternative<RevealAllPayload>(command.payload) || std::holds_alternative<BeaconPayload>(command.payload)
            || std::holds_alternative<ScriptStoryPayload>(command.payload)
            || std::holds_alternative<ScriptStancePayload>(command.payload)
            || std::holds_alternative<ScriptForceWeatherPayload>(command.payload)
            || std::holds_alternative<ScriptFogRevealPayload>(command.payload)
            || std::holds_alternative<LandStrikePayload>(command.payload))
        && !command.units.empty()) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": a cancel or reinforce lists no unit", logical_path));
    }
    if (command.units.empty() && !economy_command(command.payload) && !std::holds_alternative<QuitPayload>(command.payload)
        && !std::holds_alternative<RevealAllPayload>(command.payload) && !std::holds_alternative<BattleCheatPayload>(command.payload) && !std::holds_alternative<RetreatPayload>(command.payload)
        && !std::holds_alternative<RetreatCinematicPayload>(command.payload) && !std::holds_alternative<BeaconPayload>(command.payload)
        && !std::holds_alternative<ScriptStoryPayload>(command.payload) && !std::holds_alternative<ScriptStancePayload>(command.payload)
        && !std::holds_alternative<ScriptFogRevealPayload>(command.payload)
        && !std::holds_alternative<ScriptForceWeatherPayload>(command.payload)
        && !std::holds_alternative<ScriptPollCreationsPayload>(command.payload)
        && !std::holds_alternative<LandStrikePayload>(command.payload)) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": unit list is empty", logical_path));
    }
    if (const auto* recharge = std::get_if<ScriptRechargePayload>(&command.payload);
        recharge && (recharge->ability == AbilityKind::none || to_string(recharge->ability) == "NONE"
            || (recharge->authored && recharge->frames != 0)))
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": invalid ability recharge", logical_path));
    if (const auto* stance = std::get_if<ScriptStancePayload>(&command.payload);
        stance && (stance->player == stance->other || stance->other >= 0x80000000U
            || std::none_of(players.begin(), players.end(), [&](const Player& player) { return player.player_id == stance->player; })
            || std::none_of(players.begin(), players.end(), [&](const Player& player) { return player.player_id == stance->other; })))
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": invalid stance change", logical_path));
    if (const auto* story = std::get_if<ScriptStoryPayload>(&command.payload);
        story && (story->action < StoryCommand::victory_wait || story->action > StoryCommand::switch_control
            || (story->action == StoryCommand::ability_lock
                ? story->type == 0 || story->ability.empty() || story->ability.size() > 256
                : (story->type != 0) != (story->action == StoryCommand::change_owner) || !story->ability.empty())
            || (story->count != 0) != (story->action == StoryCommand::change_owner)
            || (story->action == StoryCommand::change_owner && story->flag)
            || ((story->action == StoryCommand::victory || story->action == StoryCommand::retreat
                    || story->action == StoryCommand::ability_lock || story->action == StoryCommand::reinforcements
                    || story->action == StoryCommand::switch_control)
                && std::none_of(players.begin(), players.end(), [&](const Player& player) { return player.player_id == story->player; }))
            || ((story->action == StoryCommand::victory_wait || story->action == StoryCommand::victory_release
                || story->action == StoryCommand::resume_arrival) && (story->player != 0 || story->flag))
            || (story->action == StoryCommand::fog && story->player != 0)))
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": invalid story battle command", logical_path));
    if (const auto* story = std::get_if<ScriptStoryPayload>(&command.payload)) {
        const auto& d = story->difficulty;
        constexpr auto combat = max_damage_multiplier * math::Fixed::scale;
        if ((story->action != StoryCommand::switch_control || !story->flag) && d != StoryDifficulty{})
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": difficulty multipliers require an AI control switch", logical_path));
        if (d.hull.raw() < 1 || d.hull.raw() > combat || d.shields.raw() < 0 || d.shields.raw() > combat
            || d.damage.raw() < 0 || d.damage.raw() > combat || d.credits.raw() < 0 || d.credits.raw() > d.economy_limit
            || d.build_time.raw() < 1 || d.build_time.raw() > d.economy_limit)
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": control switch multiplier out of range", logical_path));
    }
    if (const auto* cancel = std::get_if<CancelPayload>(&command.payload);
        cancel != nullptr && (cancel->queue >= build_queue_count || (cancel->entry_id != 0 && cancel->index != 0))) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": cancel names no build queue", logical_path));
    }
    if (const auto* reveal = std::get_if<RevealAllPayload>(&command.payload);
        reveal != nullptr && std::none_of(players.begin(), players.end(),
            [&](const Player& player) { return player.player_id == reveal->player; })) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": reveal recipient is not a declared player", logical_path));
    }
    // V-25: a reveal names a declared player, a nonzero handle and nonnegative radii; an undo names only its handle.
    if (const auto* local = std::get_if<ScriptFogRevealPayload>(&command.payload); local != nullptr
        && (local->handle == 0
            || (local->undo ? local->player != 0 || local->x.raw() != 0 || local->y.raw() != 0 || local->inner.raw() != 0
                    || local->outer.raw() != 0
                : local->inner.raw() < 0 || local->outer.raw() < 0
                    || std::none_of(players.begin(), players.end(), [&](const Player& player) { return player.player_id == local->player; })))) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": invalid script fog reveal", logical_path));
    }
    if (const auto* to_point = std::get_if<ScriptTeleportPositionPayload>(&command.payload); to_point && to_point->facing
        && to_point->facing->x.raw() == 0 && to_point->facing->y.raw() == 0 && to_point->facing->z.raw() == 0
        && to_point->facing->w.raw() == 0)
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": a teleport facing is a zero rotation", logical_path));
    if (const auto* retreat = std::get_if<RetreatPayload>(&command.payload); retreat &&
        (retreat->action < RetreatAction::start || retreat->action > RetreatAction::auto_resolve))
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command, "unknown retreat action", logical_path));
    if (const auto* cinematic = std::get_if<RetreatCinematicPayload>(&command.payload); cinematic && cinematic->frame != 0)
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            "retreat cinematic frame is reserved and must be zero", logical_path));
    for (std::size_t index = 0; index < command.units.size(); ++index) {
        if (command.units[index] == invalid_entity_id
            || (index != 0 && command.units[index] <= command.units[index - 1])) {
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": unit IDs must be nonzero and strictly increasing at index "
                    + std::to_string(index),
                logical_path));
        }
    }
    if (const auto* attack = std::get_if<AttackPayload>(&command.payload);
        attack != nullptr && attack->target == invalid_entity_id) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": attack target is entity ID zero", logical_path));
    }
    if (const auto* manual = std::get_if<ManualTargetPayload>(&command.payload);
        manual != nullptr && (manual->target == invalid_entity_id || manual->hardpoint >= max_hardpoints_per_type)) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": manual target requires a nonzero entity and hardpoint below the per-type bound", logical_path));
    }
    if (const auto* special = std::get_if<SpecialFirePayload>(&command.payload);
        special != nullptr && (command.units.size() != 1 || special->target == invalid_entity_id
            || static_cast<std::uint32_t>(special->admission) > static_cast<std::uint32_t>(SpecialFireAdmission::ai_taskforce))) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": special fire requires one source, a nonzero target and a known admission", logical_path));
    }
    if (const auto* reinforce = std::get_if<ReinforcePayload>(&command.payload);
        reinforce != nullptr && reinforce->facing_yaw
        && (reinforce->facing_yaw->raw() < 0 || reinforce->facing_yaw->raw() >= 360 * math::Fixed::scale)) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": reinforcement facing must be in [0, 360) degrees", logical_path));
    }
    if (const auto* move = std::get_if<MovePayload>(&command.payload); move != nullptr && move->final_yaw) {
        if (move->final_yaw->raw() < 0 || move->final_yaw->raw() >= 360 * math::Fixed::scale) {
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": move final facing must be in [0, 360) degrees", logical_path));
        }
        if (land_domain) {
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": land move does not support a final facing", logical_path));
        }
    }
    if (const auto* damage = std::get_if<DamagePayload>(&command.payload);
        damage != nullptr && damage->amount.raw() < 0) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": damage amount is negative", logical_path));
    }
    if (const auto* grant = std::get_if<CreditGrantPayload>(&command.payload);
        grant != nullptr) {
        if (grant->amount.raw() <= 0)
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": credit grant must be positive", logical_path));
        if (land_domain && grant->amount.raw() > battle_cheat_credit_cap * math::Fixed::scale)
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": land credit grant exceeds the console limit", logical_path));
    }
    if (const auto* debit = std::get_if<AiReservationDebitPayload>(&command.payload);
        debit != nullptr && debit->amount.raw() <= 0) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": reservation debit must be positive", logical_path));
    }
    if (const auto* behavior = std::get_if<ScriptEnableBehaviorPayload>(&command.payload);
        behavior != nullptr && behavior->behavior != script_behavior_reveal) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": script behaviour has no switch", logical_path));
    }
    if (const auto* debit = std::get_if<ScriptDebitPayload>(&command.payload);
        debit != nullptr && debit->amount.raw() <= 0) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": script debit must be positive", logical_path));
    }
    if (const auto* ability = std::get_if<AbilityPayload>(&command.payload)) {
        const auto kind = static_cast<std::uint8_t>(ability->ability);
        const auto action = static_cast<std::uint8_t>(ability->action);
        // A space battle names only the 32 space kinds, the two spawned-object kinds of #10843 (TARGETED_INVULNERABILITY,
        // AREA_EFFECT_HEAL) and SPREAD_OUT (#10844): the other land-only values are as unknown there as they were before
        // the land vocabulary existed.
        const bool space_kind = kind <= static_cast<std::uint8_t>(AbilityKind::lucky_shot)
            || space_spawned_object_kind(ability->ability) || ability->ability == AbilityKind::spread_out;
        if (kind == 0 || to_string(ability->ability) == "NONE" || action == 0
            || (!land_domain && !space_kind)
            || action > static_cast<std::uint8_t>(AbilityAction::autofire_off)) {
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": unknown ability or ability action", logical_path));
        }
        // WLAB-77: a land-only kind (the appended vocabulary) switches on at an object or at a point, exactly when the
        // command bar asks for a target first (CBA-09), never with both; the space kinds below keep their own rules.
        if (kind > static_cast<std::uint8_t>(AbilityKind::lucky_shot)) {
            const bool aimed = ability_kind_flags(ability->ability).targeted && ability->action == AbilityAction::activate;
            const bool at_object = ability->target != invalid_entity_id;
            if (aimed != (at_object || ability->position.has_value()) || (at_object && ability->position.has_value())
                || (!at_object && ability->target_hardpoint != 0xffffffffU)) {
                return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                    std::string(context) + ": a land ability carries an object or a point exactly when it is targeted", logical_path));
            }
            if (ability->position) {
                constexpr auto limit = std::int64_t{1} << 42; // the same Q24 command coordinate bound
                for (const auto value : {ability->position->x, ability->position->y, ability->position->z})
                    if (value.raw() < -limit || value.raw() > limit)
                        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                            std::string(context) + ": ability position outside the command coordinate bound", logical_path));
            }
        } else {
            // AB-61, WHE-26/27, WLS-01: targeted activation always carries an object.
            const bool aims = (ability->ability == AbilityKind::ion_cannon_shot
                || ability->ability == AbilityKind::concentrate_fire || ability->ability == AbilityKind::energy_weapon
                || ability->ability == AbilityKind::tractor_beam || ability->ability == AbilityKind::leech_shields
                || ability->ability == AbilityKind::super_laser || ability->ability == AbilityKind::lucky_shot)
                && ability->action == AbilityAction::activate;
            if (aims != (ability->target != invalid_entity_id)
                || (ability->target == invalid_entity_id && ability->target_hardpoint != 0xffffffffU)) {
                return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                    std::string(context) + ": an ability target is required exactly when a targeted ability switches on",
                    logical_path));
            }
            // WHE-61, WAB-70: WEAKEN_ENEMY and BUZZ_DROIDS switch on at a point.
            const bool positioned = (ability->ability == AbilityKind::weaken_enemy || ability->ability == AbilityKind::buzz_droids
                || ability->ability == AbilityKind::fow_reveal_ping
                || ability->ability == AbilityKind::corrupt_systems)
                && ability->action == AbilityAction::activate;
            if (positioned != ability->position.has_value())
                return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                    std::string(context) + ": a position is required exactly for area-status and buzz-droid activation", logical_path));
            if (ability->position) {
                constexpr auto limit = std::int64_t{1} << 42; // existing Q24 command coordinate bound
                for (const auto value : {ability->position->x, ability->position->y, ability->position->z})
                    if (value.raw() < -limit || value.raw() > limit)
                        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                            std::string(context) + ": ability position outside the command coordinate bound", logical_path));
            }
        }
    }
    if (const auto* area = std::get_if<AreaAbilityPayload>(&command.payload);
        area != nullptr && area->ability != AbilityKind::barrage) {
        return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
            std::string(context) + ": area ability requires BARRAGE", logical_path));
    }
    if (const auto* strike = std::get_if<LandStrikePayload>(&command.payload)) {
        constexpr auto limit = std::int64_t{1} << 42;
        if (!land_domain || command.debug
            || (strike->kind != LandStrikeKind::bombing_run && strike->kind != LandStrikeKind::bombardment))
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                std::string(context) + ": a land strike needs a land battle and a known strike kind", logical_path));
        for (const auto value : {strike->target.x, strike->target.y, strike->target.z})
            if (value.raw() < -limit || value.raw() > limit)
                return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                    std::string(context) + ": strike point outside the command coordinate bound", logical_path));
    }
    if (const auto* beacon = std::get_if<BeaconPayload>(&command.payload)) {
        constexpr auto limit = std::int64_t{1} << 42;
        for (const auto value : {beacon->position.x, beacon->position.y, beacon->position.z})
            if (value.raw() < -limit || value.raw() > limit)
                return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_command,
                    std::string(context) + ": beacon position outside the command coordinate bound", logical_path));
    }
    return core::Result<void>::success();
}

} // namespace detail
} // namespace eawr::sim::tactical
