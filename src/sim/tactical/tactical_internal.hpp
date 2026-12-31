#pragma once

#include "eawr/core/diagnostic.hpp"
#include "eawr/core/result.hpp"
#include "eawr/sim/tactical/economy.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::sim::tactical { struct TacticalSetup; }

namespace eawr::sim::tactical::detail {

// Validate and apply only the departing faction's effective roster. Other sides
// are independent even when their outer boundaries share a child tick.
[[nodiscard]] core::Result<void> apply_battle_control_policy(TacticalSetup& setup, const PlayerCommand& command);

inline constexpr std::size_t player_record_size = 24;
inline constexpr std::size_t unit_record_size = 80;
inline constexpr std::size_t order_record_size = 48;
inline constexpr std::size_t command_common_size = 24;
inline constexpr std::size_t unit_list_header_size = 8;
inline constexpr std::size_t event_record_size = 32;
inline constexpr std::size_t instance_record_size = 144;
inline constexpr std::size_t snapshot_player_record_size = 8;

// An attack on one hardpoint of its target (#531). Opcodes 9 to 11 belong to #556/#574 (see the
// replay opcode registry).
inline constexpr std::uint8_t opcode_damage = 4; // scripted damage (#72), OrderKind::damage
inline constexpr std::uint8_t opcode_attack_hardpoint = 12;
// Event hardpoint byte: indices below this are one byte; this value is followed by the u32 index.
inline constexpr std::uint32_t event_hardpoint_escape = 0xFF;
// The highest command opcode the parser accepts. Whichever of #591 and #556/#574 lands second
// changes only this line; an opcode in the range that no branch handles fails as unsupported.
inline constexpr std::uint8_t opcode_pad_build = 13; // coordinator-reserved, WBP-09/10
inline constexpr std::uint8_t opcode_credit_grant = 14; // coordinator-reserved, SAE-07
inline constexpr std::uint8_t opcode_pad_sell = 15; // coordinator-reserved, WBP-30
inline constexpr std::uint8_t opcode_intentional_quit = 16; // coordinator-reserved, WBF-43/48
inline constexpr std::uint8_t opcode_area_ability = 17; // coordinator-reserved, WAD-38
inline constexpr std::uint8_t opcode_manual_target = 18; // coordinator-reserved, WAD-39
inline constexpr std::uint8_t opcode_reserved_reinforce = 19; // coordinator-reserved, SAE-11
inline constexpr std::uint8_t opcode_hazard_move = 20; // coordinator-reserved, WHZ-08a
inline constexpr std::uint8_t opcode_reveal_all = 21; // coordinator-reserved, V-20
inline constexpr std::uint8_t opcode_cancel_entry = 22; // coordinator-reserved, PU-17/63, WPR-31
inline constexpr std::uint8_t opcode_ai_reservation_debit = 23; // coordinator-reserved, WAS-25
inline constexpr std::uint8_t opcode_prepaid_buy = 24; // coordinator-reserved, WAS-26
inline constexpr std::uint8_t opcode_repair_hardpoint = 25; // coordinator-reserved: WSL-40
inline constexpr std::uint8_t opcode_campaign_credit_release = 29; // WGA-54
inline constexpr std::uint8_t opcode_reinforce_facing = 26; // coordinator-reserved: WR-X01
inline constexpr std::uint8_t opcode_special_fire = 27; // coordinator-reserved: WSW-16/20
inline constexpr std::uint8_t opcode_retreat = 28; // WR-43..47
inline constexpr std::uint8_t opcode_retreat_cinematic = 30; // WR-50..53 recorded playback
inline constexpr std::uint8_t opcode_beacon = 31; // coordinator-reserved, HCB-12
inline constexpr std::uint8_t opcode_gift = 32; // ADR-020: coordinator-reserved controller transfer.
inline constexpr std::uint8_t opcode_battle_control = 33; // ADR-020: coordinator-reserved engine transition.
inline constexpr std::uint8_t opcode_script_invulnerable = 34; // TL-03: Lua Make_Invulnerable, engine only.
inline constexpr std::uint8_t opcode_land_garrison = 35;
inline constexpr std::uint8_t opcode_land_unload = 36;
inline constexpr std::uint8_t opcode_tactical_superweapon = 37; // TSW-10: the Death Star switch, one listed unit
inline constexpr std::uint8_t opcode_script_despawn = 40; // #7886: Lua Object.Despawn, engine only.
inline constexpr std::uint8_t opcode_move_facing = 38; // MV-40: a move that carries a final facing, flags in the payload
inline constexpr std::uint8_t opcode_script_create_object = 39; // SSU-03, coordinator-reserved
inline constexpr std::uint8_t opcode_script_teleport = 41; // Lua Teleport_And_Face: target unit
inline constexpr std::uint8_t opcode_script_hold_fire = 42; // Lua Prevent_All_Fire: enabled flag and zero reserved word
inline constexpr std::uint8_t opcode_script_change_owner = 43; // Lua Change_Owner: new owner and zero reserved word
inline constexpr std::uint8_t opcode_script_teleport_position = 44; // Lua Teleport(position): world point
inline constexpr std::uint8_t opcode_script_hide = 45; // Lua Hide: flag and zero reserved word
inline constexpr std::uint8_t opcode_script_cancel_hyperspace = 46; // Lua Cancel_Hyperspace: two zero reserved words
inline constexpr std::uint8_t opcode_script_hyperspace_in = 47; // Lua Cinematic_Hyperspace_In: frames and zero reserved word
inline constexpr std::uint8_t opcode_script_selectable = 48; // Lua Set_Selectable: flag and zero reserved word
inline constexpr std::uint8_t opcode_script_suspend_locomotor = 49; // flag and zero reserved word
inline constexpr std::uint8_t opcode_script_prevent_ai = 50; // Lua Prevent_AI_Usage: flag and zero reserved word
inline constexpr std::uint8_t opcode_script_cannot_be_killed = 51; // Lua Set_Cannot_Be_Killed: flag and zero reserved word
inline constexpr std::uint8_t opcode_script_max_speed_override = 52; // Lua Override_Max_Speed: set flag, zero reserved word, speed
inline constexpr std::uint8_t opcode_script_capture_disable = 53; // Lua Disable_Capture: flag and zero reserved word
inline constexpr std::uint8_t opcode_script_targeting_set = 54; // Lua Set_Targeting_Priorities: set index and zero reserved word
inline constexpr std::uint8_t opcode_debug = 55; // DC-4 #8372: allow-listed engine-only payload under the debug permission (51-54 are Lua batch A)
inline constexpr std::uint8_t opcode_script_garrison_spawn = 56; // Lua Set_Garrison_Spawn: flag and zero reserved word (51-54 are Lua batch A)
static_assert(opcode_debug == command_opcode_debug, "the campaign layer reads the debug opcode from types.hpp");
inline constexpr std::uint8_t opcode_battle_cheat = 57; // debug console battle verbs: kind, value and type (debug wrapper only)
inline constexpr std::uint8_t opcode_script_story = 58; // WST-45: action | flag << 8 | placed << 9, then the player and what the action adds
inline constexpr std::uint8_t opcode_script_recharge = 59; // TL-23: ability | authored << 8, then the frames
inline constexpr std::uint8_t opcode_script_stance = 60; // TL-24: the player, then the other player | ally << 31
inline constexpr std::uint8_t opcode_script_face_immediate = 61; // Lua Face_Immediate: target point
inline constexpr std::uint8_t opcode_script_reset_ability_counter = 62; // Lua Reset_Ability_Counter
inline constexpr std::uint8_t opcode_script_prevent_opportunity_fire = 63; // Lua Prevent_Opportunity_Fire: flag and zero reserved word
inline constexpr std::uint8_t opcode_attack_detour = 66; // OR-29/WTA-28: the AI's attack positioning detour: point
inline constexpr std::uint8_t opcode_script_fog_reveal = 67; // V-25 Lua FogOfWar.Reveal / Undo_Reveal: player, mode, handle, circle
inline constexpr std::uint8_t opcode_script_teleport_facing = 68; // Lua Teleport_And_Face onto a map marker: world point, facing
inline constexpr std::uint8_t opcode_script_poll_creations = 69; // TL-20: a script's poll of its waiting creations: the rounds, then a zero word
inline constexpr std::uint8_t opcode_script_debit = 70; // WGA-100 (#10169): a script's debit: Q24 credits
inline constexpr std::uint8_t opcode_script_force_weather = 71; // WLEN-13 Lua Force_Weather: two zero reserved words
inline constexpr std::uint8_t opcode_script_enable_behavior = 72; // TL-29 Lua Enable_Behavior: behaviour number | state << 8, zero reserved word
inline constexpr std::uint8_t opcode_script_pad_build = 73; // EX-60 Lua GameObject.Build on a pad no AI owns: UC type, no charge
inline constexpr std::uint8_t opcode_land_strike = 74; // LC-60/LC-64: strike kind, zero reserved word, world point
inline constexpr std::uint8_t max_command_opcode = opcode_land_strike;

[[nodiscard]] core::Diagnostic diagnostic(
    std::string_view code,
    std::string message,
    std::string_view logical_path = {},
    core::Severity severity = core::Severity::error);

// Payload bytes that follow the unit list header, by opcode (0 for an unknown opcode).
[[nodiscard]] std::size_t payload_prefix_size(std::uint8_t opcode) noexcept;
// The opcode a command is written with: its order kind, or opcode_attack_hardpoint for an attack on one hardpoint (#531).
[[nodiscard]] std::uint8_t command_opcode(const PlayerCommand& command) noexcept;
// The opcode of the payload alone: a debug command (opcode 55) wraps it and names it in the flags byte.
[[nodiscard]] std::uint8_t payload_opcode(const PlayerCommand& command) noexcept;
// The opcodes a debug command may wrap (see debug_allowed_payload).
[[nodiscard]] constexpr bool debug_inner_opcode(const std::uint8_t opcode) noexcept {
    return opcode == opcode_damage || opcode == opcode_credit_grant || opcode == opcode_reveal_all || opcode == opcode_script_invulnerable
        || opcode == opcode_script_create_object || opcode == opcode_script_despawn || opcode == opcode_script_teleport
        || opcode == opcode_script_change_owner || opcode == opcode_script_teleport_position || opcode == opcode_script_teleport_facing
        || opcode == opcode_script_face_immediate || opcode == opcode_battle_cheat;
}
[[nodiscard]] std::size_t command_body_size(const PlayerCommand& command) noexcept;

void append_player(std::vector<std::uint8_t>& bytes, const Player& player);
void append_controller_policy(std::vector<std::uint8_t>& bytes, const BattleControllerPolicy& policy,
    std::uint32_t version = 4);
void append_controller_unit(std::vector<std::uint8_t>& bytes, const UnitState& unit);
void append_unit_record(std::vector<std::uint8_t>& bytes, const UnitState& unit);
void append_order(std::vector<std::uint8_t>& bytes, const Order& order);
void append_command(std::vector<std::uint8_t>& bytes, const PlayerCommand& command);
void append_event(std::vector<std::uint8_t>& bytes, const Event& event);

// Checks that do not depend on session state: issuer declared and allowed this order, unit list
// size and order, attack target nonzero. `land_domain` is whether the battle is a land battle: the land-only ability kinds
// (the vocabulary appended after the 32 space kinds) are refused everywhere else. A background player (declared, not
// commandable) issues its script and AI orders (TL-27), though never a seat or debug command.
[[nodiscard]] core::Result<void> validate_command_shape(
    const PlayerCommand& command,
    const std::vector<Player>& players,
    std::string_view context,
    std::string_view logical_path,
    bool land_domain = false,
    bool shared_sides = false);

} // namespace eawr::sim::tactical::detail
