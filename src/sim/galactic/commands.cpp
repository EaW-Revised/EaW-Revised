#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "eawr/sim/galactic/replay.hpp"

#include "../replay_internal.hpp"
#include "encoding.hpp"

#include <algorithm>
#include <map>
#include <span>
#include <set>
#include <type_traits>

namespace eawr::sim::galactic {

namespace {

template <typename... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};
template <typename... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

} // namespace

std::vector<GameCommand> plan_seat_admissions(
    const std::span<const Seat> seats, const std::span<const PlayerId> extra_players, const std::uint64_t tick) {
    std::vector<GameCommand> out;
    std::uint32_t next_seat{}, next_side{};
    for (const auto& seat : seats) {
        next_seat = std::max(next_seat, seat.seat_id.value);
        if (seat.kind == SeatKind::human) next_side = std::max(next_side, seat.human_side_id);
    }
    // Sides the plan itself opens, so a repeated takeover of one faction shares one new side.
    std::map<PlayerId, HumanSideId> opened;
    for (const auto player : extra_players) {
        SeatAdmit admit; admit.player = player;
        const auto human = std::find_if(seats.begin(), seats.end(), [&](const Seat& row) { return row.kind == SeatKind::human && row.player == player; });
        const auto any = std::find_if(seats.begin(), seats.end(), [&](const Seat& row) { return row.player == player; });
        admit.lobby_slot = human != seats.end() ? human->lobby_slot : any != seats.end() ? any->lobby_slot : 0U;
        if (human != seats.end()) admit.human_side = human->human_side_id;
        else {
            auto [at, inserted] = opened.try_emplace(player, HumanSideId{});
            if (inserted) at->second = ++next_side;
            admit.human_side = at->second;
        }
        out.push_back({{tick, SeatId{++next_seat}, 0}, admit});
    }
    return out;
}

CommandLayer layer_of(const CommandPayload& payload) noexcept {
    return std::visit(Overloaded{
                          [](const PauseGalaxy&) { return CommandLayer::session; },
                          [](const ResumeGalaxy&) { return CommandLayer::session; },
                          [](const BattleSummaryAcknowledge&) { return CommandLayer::session; },
                          [](const SeatLeave&) { return CommandLayer::session; },
                          [](const SeatRejoin&) { return CommandLayer::session; },
                          [](const JoinBattleSide&) { return CommandLayer::session; },
                          [](const BattleViewReady&) { return CommandLayer::session; },
                          [](const SaveRequest&) { return CommandLayer::session; },
                          [](const PostLoadFixup&) { return CommandLayer::session; },
                          [](const SeatAdmit&) { return CommandLayer::session; },
                          [](const SetSpeed&) { return CommandLayer::session; },
                          [](const DebugSetPlanetOwner&) { return CommandLayer::session; },
                          [](const DebugSetFleetOrbit&) { return CommandLayer::session; },
                          [](const TacticalLayerCommand&) { return CommandLayer::tactical; },
                          [](const CreateFleet&) { return CommandLayer::galactic; },
                          [](const AddFleetMembers&) { return CommandLayer::galactic; },
                          [](const RemoveFleetMembers&) { return CommandLayer::galactic; },
                          [](const MergeFleets&) { return CommandLayer::galactic; },
                          [](const SetFleetOrbitSlot&) { return CommandLayer::galactic; },
                          [](const SetFleetPathfinder&) { return CommandLayer::galactic; },
                          [](const MoveFleet&) { return CommandLayer::galactic; },
                          [](const RecheckOrbit&) { return CommandLayer::galactic; },
                          [](const LandFleet&) { return CommandLayer::galactic; },
                          [](const LandUnits&) { return CommandLayer::galactic; },
                          [](const SetGroundLayout&) { return CommandLayer::galactic; },
                          [](const BattleChoice&) { return CommandLayer::session; },
                          [](const SetAutoResolve&) { return CommandLayer::session; },
                          [](const PendingBattleRetreat&) { return CommandLayer::session; },
                          [](const AutoResolveWithdraw&) { return CommandLayer::session; },
                          [](const InvasionAccept&) { return CommandLayer::session; },
                          [](const GuiClick&) { return CommandLayer::session; },
                          [](const CorruptionDialogOpened&) { return CommandLayer::session; },
                          [](const DebugConsoleCommand&) { return CommandLayer::session; },
                          [](const StorySpeechDone&) { return CommandLayer::session; },
                          [](const ConflictZoomDone&) { return CommandLayer::session; },
                          [](const StoryBattleSpeechDone&) { return CommandLayer::session; },
                          [](const StoryEscape&) { return CommandLayer::session; },
                          [](const StoryLandMissionBegin&) { return CommandLayer::session; },
                          [](const TrayRefresh&) { return CommandLayer::session; },
                          [](const SeatKick&) { return CommandLayer::session; },
                          [](const StoryMovieDone&) { return CommandLayer::session; },
                          [](const ProductionCommand&) { return CommandLayer::galactic; },
                          [](const SellObject&) { return CommandLayer::galactic; },
                          [](const ObserverCommand&) { return CommandLayer::galactic; },
                          [](const PrepareBlackMarket&) { return CommandLayer::galactic; },
                          [](const BuyBlackMarket&) { return CommandLayer::galactic; },
                          [](const PrepareGalacticAbility&) { return CommandLayer::galactic; },
                          [](const DeployGroundAbility&) { return CommandLayer::galactic; },
                          [](const ExecutePreparedAbility&) { return CommandLayer::galactic; },
                          [](const CancelGalacticAbility&) { return CommandLayer::galactic; },
                          [](const LaunchFromSurface&) { return CommandLayer::galactic; },
                          [](const LaunchFleet&) { return CommandLayer::galactic; },
                          [](const TransferSurface&) { return CommandLayer::galactic; },
                          [](const TransferFleetMembers&) { return CommandLayer::galactic; },

                      },
        payload);
}

std::uint16_t opcode_of(const CommandPayload& payload) noexcept {
    return std::visit(Overloaded{
                          [](const PauseGalaxy&) { return session_opcodes::pause; },
                          [](const ResumeGalaxy&) { return session_opcodes::resume; },
                          [](const BattleSummaryAcknowledge&) { return session_opcodes::dialog_acknowledge; },
                          [](const SeatLeave&) { return session_opcodes::seat_leave; },
                          [](const SeatRejoin&) { return session_opcodes::seat_rejoin; },
                          [](const JoinBattleSide&) { return session_opcodes::battle_join_side; },
                          [](const BattleViewReady&) { return session_opcodes::battle_view_ready; },
                          [](const SaveRequest&) { return session_opcodes::save_request; },
                          [](const PostLoadFixup&) { return session_opcodes::post_load_fixup; },
                          [](const SeatAdmit&) { return session_opcodes::seat_admit; },
                          [](const SetSpeed& command) {
                              return command.tactical ? session_opcodes::set_tactical_speed : session_opcodes::set_strategic_speed;
                          },
                          [](const DebugSetPlanetOwner&) { return session_opcodes::debug_set_planet_owner; },
                          [](const DebugSetFleetOrbit&) { return session_opcodes::debug_set_fleet_orbit; },
                          [](const TacticalLayerCommand& command) {
                              return static_cast<std::uint16_t>(command.opcode | (command.paused ? tactical_paused_flag : 0U));
                          },
                          [](const CreateFleet&) { return galactic_opcodes::create_fleet; },
                          [](const AddFleetMembers&) { return galactic_opcodes::add_members; },
                          [](const RemoveFleetMembers&) { return galactic_opcodes::remove_members; },
                          [](const MergeFleets&) { return galactic_opcodes::merge_fleets; },
                          [](const SetFleetOrbitSlot&) { return galactic_opcodes::set_orbit_slot; },
                          [](const SetFleetPathfinder&) { return galactic_opcodes::set_pathfinder; },
                          [](const MoveFleet&) { return galactic_opcodes::move_fleet; },
                          [](const RecheckOrbit&) { return galactic_opcodes::recheck_orbit; },
                          [](const LandFleet&) { return galactic_opcodes::land_transports; },
                          [](const LandUnits&) { return galactic_opcodes::land_units; },
                          [](const SetGroundLayout&) { return galactic_opcodes::set_ground_layout; },
                          [](const BattleChoice&) { return session_opcodes::battle_choice; },
                          [](const SetAutoResolve&) { return session_opcodes::set_auto_resolve; },
                          [](const PendingBattleRetreat&) { return session_opcodes::pending_battle_retreat; },
                          [](const AutoResolveWithdraw&) { return session_opcodes::auto_resolve_withdraw; },
                          [](const InvasionAccept&) { return session_opcodes::invasion_accept; },
                          [](const GuiClick&) { return session_opcodes::gui_click; },
                          [](const CorruptionDialogOpened&) { return session_opcodes::corruption_dialog_opened; },
                          [](const DebugConsoleCommand&) { return session_opcodes::debug_console; },
                          [](const StorySpeechDone&) { return session_opcodes::story_speech_done; },
                          [](const ConflictZoomDone&) { return session_opcodes::conflict_zoom_done; },
                          [](const StoryBattleSpeechDone&) { return session_opcodes::story_battle_speech_done; },
                          [](const StoryEscape&) { return session_opcodes::story_escape; },
                          [](const StoryLandMissionBegin&) { return session_opcodes::story_land_mission_begin; },
                          [](const TrayRefresh&) { return session_opcodes::tray_refresh; },
                          [](const SeatKick&) { return session_opcodes::seat_kick; },
                          [](const StoryMovieDone&) { return session_opcodes::story_movie_done; },
                          [](const ProductionCommand&) { return galactic_opcodes::production; },
                          [](const SellObject&) { return galactic_opcodes::sell_object; },
                          [](const ObserverCommand&) { return galactic_opcodes::observer_intelligence; },
                          [](const PrepareBlackMarket&) { return galactic_opcodes::black_market_prepare; },
                          [](const BuyBlackMarket&) { return galactic_opcodes::black_market_buy; },
                          [](const PrepareGalacticAbility&) { return galactic_opcodes::special_prepare; },
                          [](const DeployGroundAbility&) { return galactic_opcodes::ground_deploy; },
                          [](const ExecutePreparedAbility&) { return galactic_opcodes::special_execute; },
                          [](const CancelGalacticAbility&) { return galactic_opcodes::special_cancel; },
                          [](const LaunchFromSurface&) { return galactic_opcodes::launch_from_surface; },
                          [](const LaunchFleet&) { return galactic_opcodes::launch_fleet; },
                          [](const TransferSurface&) { return galactic_opcodes::transfer_surface; },
                          [](const TransferFleetMembers&) { return galactic_opcodes::transfer_fleet_members; },

                      },
        payload);
}

std::vector<std::uint8_t> encode_payload(const CommandPayload& payload) {
    std::vector<std::uint8_t> bytes;
    const auto members = [&](const auto& command, const EntityId subject) {
        detail::put_u64(bytes, subject);
        detail::put_u32(bytes, static_cast<std::uint32_t>(command.members.size()));
        for (const auto id : command.members) detail::put_u64(bytes, id);
    };
    std::visit(Overloaded{
                   [](const PauseGalaxy&) {},
                   [&](const TransferFleetMembers& c) {
                       detail::put_u32(bytes, static_cast<std::uint32_t>(c.members.size()));
                       for (const auto& row : c.members) { detail::put_u64(bytes, row.fleet); detail::put_u64(bytes, row.member); }
                       detail::put_u64(bytes, c.target); detail::put_u8(bytes, c.slot);
                   },
                   [&](const ObserverCommand& command) { detail::encode_observer_command(bytes, command); },
                   [&](const PrepareBlackMarket& c) { detail::put_u64(bytes, c.buyer); detail::put_u64(bytes, c.planet); },
                   [&](const BuyBlackMarket& c) { detail::put_u64(bytes, c.buyer); detail::put_u32(bytes, c.index); },
                   [&](const DeployGroundAbility& c) { detail::put_u64(bytes, c.actor); detail::put_u64(bytes, c.planet); },
                   [&](const PrepareGalacticAbility& c) {
                       detail::put_u64(bytes, c.actor); detail::put_u64(bytes, c.planet); detail::put_u8(bytes, static_cast<std::uint8_t>(c.kind));
                   },
                   [&](const ExecutePreparedAbility& c) { detail::encode_prepared_ability(bytes, c.prepared); },
                   [&](const CancelGalacticAbility& c) { detail::put_u64(bytes, c.actor); detail::put_u64(bytes, c.preparation); },
                   [](const ResumeGalaxy&) {},
                   [&](const BattleSummaryAcknowledge& command) { detail::put_u64(bytes, command.conflict); },
                   [&](const BattleChoice& command) { detail::put_u64(bytes, command.conflict); detail::put_u8(bytes, command.tactical ? 1 : 0); },
                   [&](const SetAutoResolve& command) {
                       const auto& rule = command.selection;
                       bytes.push_back(static_cast<std::uint8_t>(rule.solver));
                       detail::put_u32(bytes, rule.version);
                       detail::put_u64(bytes, rule.fingerprint);
                       bytes.push_back(rule.difficulty_modifiers ? 1 : 0);
                   },
                   [&](const PendingBattleRetreat& command) { detail::put_u64(bytes, command.conflict); },
                   [&](const AutoResolveWithdraw& command) { detail::put_u64(bytes, command.conflict); },
                   [&](const InvasionAccept& command) { detail::put_u64(bytes, command.conflict); },
                   [&](const CorruptionDialogOpened& command) { detail::put_u64(bytes, command.planet); },
                   [&](const DebugConsoleCommand& command) {
                       detail::put_u16(bytes, command.verb);
                       detail::put_u8(bytes, command.version);
                       bytes.insert(bytes.end(), command.args.begin(), command.args.end());
                   },
                   [&](const StorySpeechDone& command) { detail::put_u64(bytes, command.line); },
                   [&](const ConflictZoomDone& command) { detail::put_u64(bytes, command.conflict); },
                   [&](const StoryBattleSpeechDone& command) { detail::put_u64(bytes, command.conflict); detail::put_u64(bytes, command.line); },
                   [&](const StoryEscape& command) { detail::put_u64(bytes, command.conflict); },
                   [&](const StoryLandMissionBegin& command) { detail::put_u64(bytes, command.request); },
                   [](const TrayRefresh&) {},
                   [&](const SeatKick& command) { detail::put_u32(bytes, command.seat.value); },
                   [&](const StoryMovieDone& command) { detail::put_u64(bytes, command.movie); },
                   [&](const GuiClick& command) {
                       if (command.component.empty() || command.component.size() > max_gui_component_name) return;
                       for (const unsigned char c : command.component) if (c <= 0x20 || c >= 0x7F) return;
                       detail::put_u8(bytes, static_cast<std::uint8_t>(command.component.size()));
                       for (const char c : command.component) detail::put_u8(bytes, static_cast<std::uint8_t>(c));
                   },
                   [](const SeatLeave&) {},
                   [](const SeatRejoin&) {},
                   [&](const JoinBattleSide& command) {
                       detail::put_u64(bytes, command.conflict);
                       detail::put_u8(bytes, static_cast<std::uint8_t>(command.side));
                   },
                   [&](const BattleViewReady& command) { detail::put_u64(bytes, command.conflict); },
                   [&](const CreateFleet& command) { members(command, command.planet); detail::put_u8(bytes, command.slot); },
                   [&](const AddFleetMembers& command) { members(command, command.fleet); },
                   [&](const RemoveFleetMembers& command) { members(command, command.fleet); },
                   [&](const MergeFleets& command) { detail::put_u64(bytes, command.source); detail::put_u64(bytes, command.target); },
                   [&](const SetFleetPathfinder& command) { detail::put_u64(bytes, command.fleet); detail::put_u64(bytes, command.member); },
                   [&](const SetFleetOrbitSlot& command) { detail::put_u64(bytes, command.fleet); detail::put_u8(bytes, command.slot); },
                   [&](const LandFleet& command) { detail::put_u64(bytes, command.fleet); detail::put_u64(bytes, command.planet); },
                   [&](const LandUnits& command) {
                       detail::put_u64(bytes, command.planet); detail::put_u32(bytes, static_cast<std::uint32_t>(command.units.size()));
                       for (const auto id : command.units) detail::put_u64(bytes, id);
                   },
                   [&](const SetGroundLayout& command) {
                       detail::put_u64(bytes, command.planet); detail::put_u32(bytes, static_cast<std::uint32_t>(command.entries.size()));
                       for (const auto& row : command.entries) {
                           detail::put_u64(bytes, row.object); detail::put_u8(bytes, row.marker ? 1 : 0);
                           if (row.marker) detail::put_u32(bytes, *row.marker);
                       }
                   },
                   [&](const LaunchFromSurface& command) {
                       detail::put_u32(bytes, static_cast<std::uint32_t>(command.units.size()));
                       for (const auto id : command.units) detail::put_u64(bytes, id);
                       detail::put_u64(bytes, command.target); detail::put_u8(bytes, command.slot);
                   },
                   [&](const SellObject& command) {
                       detail::put_u64(bytes, command.planet); detail::put_u64(bytes, command.object);
                   },
                   [&](const LaunchFleet& command) {
                       detail::put_u32(bytes, static_cast<std::uint32_t>(command.units.size()));
                       for (const auto id : command.units) detail::put_u64(bytes, id);
                       detail::put_u32(bytes, static_cast<std::uint32_t>(command.path.size()));
                       for (const auto id : command.path) detail::put_u64(bytes, id);
                       detail::put_u8(bytes, command.destination_slot ? 1 : 0);
                       if (command.destination_slot) detail::put_u8(bytes, *command.destination_slot);
                       detail::put_u64(bytes, command.destination_actor);
                   },
                   [&](const TransferSurface& command) {
                       detail::put_u32(bytes, static_cast<std::uint32_t>(command.units.size()));
                       for (const auto id : command.units) detail::put_u64(bytes, id);
                       detail::put_u32(bytes, static_cast<std::uint32_t>(command.path.size()));
                       for (const auto id : command.path) detail::put_u64(bytes, id);
                   },
                   [&](const ProductionCommand& command) {
                       detail::put_u64(bytes, command.planet); detail::put_u64(bytes, command.type);
                       detail::put_u8(bytes, static_cast<std::uint8_t>(command.action));
                       detail::put_u8(bytes, static_cast<std::uint8_t>(command.domain));
                       detail::put_u32(bytes, command.index);
                       if (command.target_build_id) {
                           detail::put_u8(bytes, 1); // optional cancel-identity version
                           detail::put_u64(bytes, *command.target_build_id);
                       }
                   },
                   [&](const RecheckOrbit& command) { detail::put_u64(bytes, command.target); },
                   [&](const MoveFleet& command) {
                       detail::put_u64(bytes, command.fleet); detail::put_u32(bytes, static_cast<std::uint32_t>(command.path.size()));
                       for (const auto id : command.path) detail::put_u64(bytes, id);
                       detail::put_u8(bytes, command.destination_slot ? 1 : 0);
                       if (command.destination_slot) detail::put_u8(bytes, *command.destination_slot);
                       detail::put_u8(bytes, command.raid ? 1 : 0);
                       detail::put_u64(bytes, command.destination_actor);
                       // WGM-218: a canonical optional tail, present only for a straight order.
                       if (command.straight) detail::put_u8(bytes, 1);
                   },
                   [&](const SaveRequest& command) {
                       detail::put_i64(bytes, command.slot);
                       detail::put_u8(bytes, command.quick ? 1 : 0);
                       detail::put_u8(bytes, command.autosave ? 1 : 0);
                       detail::put_u8(bytes, command.prebattle ? 1 : 0);
                   },
                   [&](const PostLoadFixup& command) {
                       detail::put_u32(bytes, command.pause_depth);
                       detail::put_u8(bytes, command.resume ? 1 : 0);
                       detail::put_u8(bytes, command.pending_battle ? 1 : 0);
                       // Bit 0 the autosave, bit 1 the fog: a load that leaves the fog alone keeps its bytes.
                       detail::put_u8(bytes, static_cast<std::uint8_t>((command.autosave ? 1U : 0U) | (command.fog_on ? 2U : 0U)));
                   },
                   [&](const SeatAdmit& command) {
                       detail::put_u32(bytes, command.player);
                       detail::put_u32(bytes, command.lobby_slot);
                       detail::put_u32(bytes, command.human_side);
                   },
                   [&](const SetSpeed& command) { detail::put_i64(bytes, command.factor.raw()); },
                   [&](const DebugSetPlanetOwner& command) {
                       detail::put_u64(bytes, command.planet);
                       detail::put_u32(bytes, command.owner);
                   },
                   [&](const DebugSetFleetOrbit& command) {
                       detail::put_u64(bytes, command.fleet);
                       detail::put_u64(bytes, command.planet);
                   },
                   [&](const TacticalLayerCommand& command) {
                       detail::put_u64(bytes, command.conflict);
                       detail::put_bytes(bytes, command.body);
                   },
               },
        payload);
    return bytes;
}

std::optional<CommandPayload> decode_payload(
    const CommandLayer layer, const std::uint16_t opcode, const std::vector<std::uint8_t>& bytes) {
    sim::detail::Reader reader(std::span<const std::uint8_t>(bytes.data(), bytes.size()));
    switch (layer) {
    case CommandLayer::session:
        if (opcode == session_opcodes::set_auto_resolve) {
            SetAutoResolve command;
            auto& rule = command.selection;
            std::uint8_t solver{}, difficulty{};
            if (!reader.read_u8(solver) || solver > static_cast<std::uint8_t>(AutoResolveSolverId::modern)
                || !reader.read_u32(rule.version) || !reader.read_u64(rule.fingerprint)
                || !reader.read_u8(difficulty) || difficulty > 1 || reader.remaining()) return std::nullopt;
            rule.solver = static_cast<AutoResolveSolverId>(solver);
            rule.difficulty_modifiers = difficulty != 0;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::pending_battle_retreat) {
            PendingBattleRetreat command;
            if (!reader.read_u64(command.conflict) || !command.conflict || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::dialog_acknowledge) {
            BattleSummaryAcknowledge command;
            if (!reader.read_u64(command.conflict) || !command.conflict || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::auto_resolve_withdraw) {
            AutoResolveWithdraw command;
            if (!reader.read_u64(command.conflict) || !command.conflict || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::invasion_accept) {
            InvasionAccept command;
            if (!reader.read_u64(command.conflict) || !command.conflict || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::debug_console) {
            DebugConsoleCommand command;
            if (!reader.read_u16(command.verb) || !reader.read_u8(command.version) || command.verb == 0
                || reader.remaining() > debug_console_max_args) return std::nullopt;
            command.args.assign(bytes.end() - static_cast<std::ptrdiff_t>(reader.remaining()), bytes.end());
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::corruption_dialog_opened) {
            CorruptionDialogOpened command;
            if (!reader.read_u64(command.planet) || !command.planet || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::story_speech_done) {
            StorySpeechDone command;
            if (!reader.read_u64(command.line) || !command.line || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::story_movie_done) {
            StoryMovieDone command;
            if (!reader.read_u64(command.movie) || !command.movie || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::conflict_zoom_done) {
            ConflictZoomDone command;
            if (!reader.read_u64(command.conflict) || !command.conflict || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::story_battle_speech_done) {
            StoryBattleSpeechDone command;
            if (!reader.read_u64(command.conflict) || !command.conflict || !reader.read_u64(command.line) || !command.line
                || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::story_escape) {
            StoryEscape command;
            if (!reader.read_u64(command.conflict) || !command.conflict || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::story_land_mission_begin) {
            StoryLandMissionBegin command;
            if (!reader.read_u64(command.request) || !command.request || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::seat_kick) {
            SeatKick command;
            if (!reader.read_u32(command.seat.value) || command.seat.value == 0 || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::tray_refresh) {
            if (reader.remaining()) return std::nullopt;
            return CommandPayload{TrayRefresh{}};
        }
        if (opcode == session_opcodes::gui_click) {
            GuiClick command; std::uint8_t length{};
            if (!reader.read_u8(length) || length == 0 || length > max_gui_component_name || reader.remaining() != length) return std::nullopt;
            for (std::uint8_t i = 0; i < length; ++i) {
                std::uint8_t c{};
                if (!reader.read_u8(c) || c <= 0x20 || c >= 0x7F) return std::nullopt; // names are printable ASCII without spaces
                command.component.push_back(static_cast<char>(c));
            }
            return CommandPayload{std::move(command)};
        }
        if (opcode == session_opcodes::battle_choice) {
            BattleChoice command; std::uint8_t choice{};
            if (!reader.read_u64(command.conflict) || !command.conflict || !reader.read_u8(choice) || choice > 1 || reader.remaining()) return std::nullopt;
            command.tactical = choice != 0; return CommandPayload{command};
        }
        if (opcode == session_opcodes::seat_leave || opcode == session_opcodes::seat_rejoin) {
            if (!bytes.empty()) return std::nullopt;
            return opcode == session_opcodes::seat_leave ? CommandPayload{SeatLeave{}} : CommandPayload{SeatRejoin{}};
        }
        if (opcode == session_opcodes::battle_join_side) {
            JoinBattleSide command; std::uint8_t side{};
            if (!reader.read_u64(command.conflict) || command.conflict == 0 || !reader.read_u8(side)
                || side < 1 || side > static_cast<std::uint8_t>(BattleJoinSide::spectate) || reader.remaining()) return std::nullopt;
            command.side = static_cast<BattleJoinSide>(side); return CommandPayload{command};
        }
        if (opcode == session_opcodes::battle_view_ready) {
            BattleViewReady command;
            if (!reader.read_u64(command.conflict) || command.conflict == 0 || reader.remaining()) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::save_request) {
            SaveRequest command; std::uint8_t quick{}, autosave{}, prebattle{};
            if (!reader.read_i64(command.slot) || !reader.read_u8(quick) || !reader.read_u8(autosave)
                || !reader.read_u8(prebattle) || reader.remaining() != 0 || quick > 1 || autosave > 1
                || prebattle > 1 || (quick && autosave) || (prebattle && !autosave)) return std::nullopt;
            command.quick = quick != 0; command.autosave = autosave != 0; command.prebattle = prebattle != 0;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::post_load_fixup) {
            PostLoadFixup command; std::uint8_t resume{}, pending{}, flags{};
            if (!reader.read_u32(command.pause_depth) || !reader.read_u8(resume) || !reader.read_u8(pending)
                || !reader.read_u8(flags) || reader.remaining() != 0 || resume > 1 || pending > 1 || flags > 3
                || command.pause_depth > 1 || (resume && command.pause_depth != 0)) return std::nullopt;
            command.resume = resume != 0; command.pending_battle = pending != 0;
            command.autosave = (flags & 1U) != 0; command.fog_on = (flags & 2U) != 0;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::seat_admit) {
            SeatAdmit command;
            if (!reader.read_u32(command.player) || !reader.read_u32(command.lobby_slot) || !reader.read_u32(command.human_side)
                || reader.remaining() != 0 || command.player == 0 || command.human_side == 0) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::pause || opcode == session_opcodes::resume) {
            if (!bytes.empty()) return std::nullopt;
            return opcode == session_opcodes::pause ? CommandPayload{PauseGalaxy{}} : CommandPayload{ResumeGalaxy{}};
        }
        if (opcode == session_opcodes::set_strategic_speed || opcode == session_opcodes::set_tactical_speed) {
            std::int64_t raw{};
            if (!reader.read_i64(raw) || reader.remaining() != 0 || raw <= 0 || raw > max_speed_factor_raw) return std::nullopt;
            return CommandPayload{SetSpeed{opcode == session_opcodes::set_tactical_speed, math::Fixed::from_raw(raw)}};
        }
        if (opcode == session_opcodes::debug_set_planet_owner) {
            DebugSetPlanetOwner command;
            if (!reader.read_u64(command.planet) || !reader.read_u32(command.owner) || reader.remaining() != 0) return std::nullopt;
            return CommandPayload{command};
        }
        if (opcode == session_opcodes::debug_set_fleet_orbit) {
            DebugSetFleetOrbit command;
            if (!reader.read_u64(command.fleet) || !reader.read_u64(command.planet) || reader.remaining() != 0) return std::nullopt;
            return CommandPayload{command};
        }
        return std::nullopt; // reserved or unknown: no session command is implemented there yet
    case CommandLayer::galactic:
        if (opcode == galactic_opcodes::transfer_fleet_members) {
            std::uint32_t count{};
            constexpr std::size_t tail = 9;
            if (!reader.read_u32(count) || !count || count > (galactic_replay_max_payload - 4 - tail) / 16
                || std::size_t{count} * 16 + tail != reader.remaining()) return std::nullopt;
            std::vector<FleetMemberRef> refs;
            std::set<EntityId> seen;
            for (std::uint32_t i = 0; i < count; ++i) {
                FleetMemberRef row;
                if (!reader.read_u64(row.fleet) || !row.fleet || !reader.read_u64(row.member) || !row.member
                    || !seen.insert(row.member).second) return std::nullopt;
                refs.push_back(row);
            }
            TransferFleetMembers c; c.members = std::move(refs);
            if (!reader.read_u64(c.target) || !reader.read_u8(c.slot) || c.slot > 2 || (c.target && c.slot)
                || reader.remaining()) return std::nullopt;
            return c;
        }
        if (opcode == galactic_opcodes::ground_deploy) {
            DeployGroundAbility c;
            if (!reader.read_u64(c.actor) || !c.actor || !reader.read_u64(c.planet) || !c.planet || reader.remaining()) return {};
            return c;
        }
        if (opcode == galactic_opcodes::special_prepare) {
            PrepareGalacticAbility c; std::uint8_t kind{};
            if (!reader.read_u64(c.actor) || !c.actor || !reader.read_u64(c.planet) || !c.planet
                || !reader.read_u8(kind) || kind < 1 || kind > 7 || reader.remaining()) return {};
            c.kind = static_cast<AbilityKind>(kind); return c;
        }
        if (opcode == galactic_opcodes::special_execute) {
            auto p = detail::decode_prepared_ability(bytes);
            if (!p) { return {}; }
            return ExecutePreparedAbility{*p};
        }
        if (opcode == galactic_opcodes::special_cancel) {
            CancelGalacticAbility c;
            if (!reader.read_u64(c.actor) || !c.actor || !reader.read_u64(c.preparation) || !c.preparation || reader.remaining()) return {};
            return c;
        }
        if (opcode == galactic_opcodes::black_market_prepare) {
            PrepareBlackMarket c;
            if (!reader.read_u64(c.buyer) || !c.buyer || !reader.read_u64(c.planet) || !c.planet || reader.remaining()) return std::nullopt;
            return c;
        }
        if (opcode == galactic_opcodes::black_market_buy) {
            BuyBlackMarket c;
            if (!reader.read_u64(c.buyer) || !c.buyer || !reader.read_u32(c.index) || reader.remaining()) return std::nullopt;
            return c;
        }
        if (opcode == galactic_opcodes::observer_intelligence) {
            auto command = detail::decode_observer_command(bytes);
            if (!command) return std::nullopt;
            return *command;
        }
        {
        if (opcode == galactic_opcodes::sell_object) {
            SellObject c;
            if (!reader.read_u64(c.planet) || !c.planet || !reader.read_u64(c.object) || !c.object || reader.remaining()) return std::nullopt;
            return CommandPayload{c};
        }
        if (opcode == galactic_opcodes::production) {
            ProductionCommand c; std::uint8_t action{}, domain{};
            if (!reader.read_u64(c.planet) || c.planet == 0 || !reader.read_u64(c.type)
                || !reader.read_u8(action) || action > 3 || !reader.read_u8(domain) || domain > 1
                || !reader.read_u32(c.index)
                || (action != 3 && c.type == 0) || (action == 3 && c.type != 0)
                || (action != 1 && c.index != 0)) return std::nullopt;
            if (reader.remaining() != 0) {
                std::uint8_t version{}; EntityId build{};
                if (action != 1 || !reader.read_u8(version) || version != 1
                    || !reader.read_u64(build) || build == 0 || reader.remaining() != 0) return std::nullopt;
                c.target_build_id = build;
            }
            c.action = static_cast<ProductionAction>(action); c.domain = static_cast<ProductionDomain>(domain);
            return CommandPayload{c};
        }
        const auto members = [&](auto& command, EntityId& subject) {
            std::uint32_t count{};
            if (!reader.read_u64(subject) || subject == 0 || !reader.read_u32(count) || count == 0
                || count > (galactic_replay_max_payload - 13) / 8 || std::size_t{count} * 8 > reader.remaining()) return false;
            std::set<EntityId> seen;
            for (std::uint32_t i = 0; i < count; ++i) {
                EntityId id{};
                if (!reader.read_u64(id) || id == 0 || !seen.insert(id).second) return false;
                command.members.push_back(id);
            }
            return true;
        };
        if (opcode == galactic_opcodes::land_units) {
            LandUnits c; std::uint32_t count{};
            if (bytes.size() > galactic_replay_max_payload || !reader.read_u64(c.planet) || !c.planet
                || !reader.read_u32(count) || !count || count > galactic_max_objects || count != reader.remaining() / 8
                || reader.remaining() % 8) return std::nullopt;
            std::set<EntityId> seen;
            for (std::uint32_t i = 0; i < count; ++i) {
                EntityId id{};
                if (!reader.read_u64(id) || !id || !seen.insert(id).second) return std::nullopt;
                c.units.push_back(id);
            }
            return CommandPayload{std::move(c)};
        }
        if (opcode == galactic_opcodes::set_ground_layout) {
            SetGroundLayout c; std::uint32_t count{};
            if (bytes.size() > galactic_replay_max_payload || !reader.read_u64(c.planet) || !c.planet
                || !reader.read_u32(count) || !count || count > galactic_max_objects || count > reader.remaining() / 9) return std::nullopt;
            std::set<EntityId> seen;
            for (std::uint32_t i = 0; i < count; ++i) {
                GroundLayoutChange row; std::uint8_t present{};
                if (!reader.read_u64(row.object) || !row.object || !seen.insert(row.object).second
                    || !reader.read_u8(present) || present > 1) return std::nullopt;
                if (present) { std::uint32_t marker{}; if (!reader.read_u32(marker)) return std::nullopt; row.marker = marker; }
                c.entries.push_back(row);
            }
            if (reader.remaining()) return std::nullopt;
            return CommandPayload{std::move(c)};
        }
        if (opcode == galactic_opcodes::land_transports) {
            LandFleet c;
            if (!reader.read_u64(c.fleet) || !reader.read_u64(c.planet) || c.fleet == 0 || c.planet == 0 || reader.remaining()) return std::nullopt;
            return CommandPayload{c};
        }
        if (opcode == galactic_opcodes::launch_from_surface) {
            // u32 count, count * u64 unit, u64 target, u8 slot (13 fixed bytes besides the units).
            LaunchFromSurface c; std::uint32_t count{};
            if (!reader.read_u32(count) || count == 0 || count > (galactic_replay_max_payload - 13) / 8
                || std::size_t{count} * 8 + 9 != reader.remaining()) return std::nullopt;
            std::set<EntityId> seen;
            for (std::uint32_t i = 0; i < count; ++i) {
                EntityId id{};
                if (!reader.read_u64(id) || id == 0 || !seen.insert(id).second) return std::nullopt;
                c.units.push_back(id);
            }
            if (!reader.read_u64(c.target) || !reader.read_u8(c.slot) || c.slot > 2 || (c.target && c.slot)
                || reader.remaining()) return std::nullopt;
            return CommandPayload{std::move(c)};
        }
        if (opcode == galactic_opcodes::launch_fleet) {
            if (bytes.size() > galactic_replay_max_payload) return std::nullopt;
            LaunchFleet c; std::uint32_t count{}; std::uint8_t present{};
            if (!reader.read_u32(count) || count == 0 || std::size_t{count} > reader.remaining() / 8) return std::nullopt;
            std::set<EntityId> units;
            for (std::uint32_t i = 0; i < count; ++i) {
                EntityId id{};
                if (!reader.read_u64(id) || !id || !units.insert(id).second) return std::nullopt;
                c.units.push_back(id);
            }
            if (!reader.read_u32(count) || count < 2 || count > 4096 || std::size_t{count} > reader.remaining() / 8) return std::nullopt;
            std::set<PlanetId> planets;
            for (std::uint32_t i = 0; i < count; ++i) {
                PlanetId id{};
                if (!reader.read_u64(id) || !id || !planets.insert(id).second) return std::nullopt;
                c.path.push_back(id);
            }
            if (!reader.read_u8(present) || present > 1) return std::nullopt;
            if (present) {
                std::uint8_t slot{};
                if (!reader.read_u8(slot) || slot > 2) return std::nullopt;
                c.destination_slot = slot;
            }
            if (!reader.read_u64(c.destination_actor) || reader.remaining()) return std::nullopt;
            return CommandPayload{std::move(c)};
        }
        if (opcode == galactic_opcodes::transfer_surface) {
            if (bytes.size() > galactic_replay_max_payload) return std::nullopt;
            TransferSurface c; std::uint32_t count{};
            if (!reader.read_u32(count) || !count || count > galactic_max_objects
                || std::size_t{count} > reader.remaining() / 8) return std::nullopt;
            std::set<EntityId> units;
            for (std::uint32_t i = 0; i < count; ++i) {
                EntityId id{};
                if (!reader.read_u64(id) || !id || !units.insert(id).second) return std::nullopt;
                c.units.push_back(id);
            }
            if (!reader.read_u32(count) || count < 2 || count > 4096
                || std::size_t{count} > reader.remaining() / 8) return std::nullopt;
            std::set<PlanetId> planets;
            for (std::uint32_t i = 0; i < count; ++i) {
                PlanetId id{};
                if (!reader.read_u64(id) || !id || !planets.insert(id).second) return std::nullopt;
                c.path.push_back(id);
            }
            if (reader.remaining()) return std::nullopt;
            return CommandPayload{std::move(c)};
        }
        if (opcode == galactic_opcodes::recheck_orbit) {
            RecheckOrbit c;
            if (!reader.read_u64(c.target) || !c.target || reader.remaining()) return std::nullopt;
            return CommandPayload{c};
        }
        if (opcode == galactic_opcodes::move_fleet) {
            MoveFleet c; std::uint32_t count{}; std::uint8_t present{};
            if (!reader.read_u64(c.fleet) || c.fleet == 0 || !reader.read_u32(count) || count < 1 || count > 4096
                || std::size_t{count} * 8 > reader.remaining()) return std::nullopt;
            std::set<PlanetId> seen;
            for (std::uint32_t i = 0; i < count; ++i) {
                PlanetId id{}; if (!reader.read_u64(id) || id == 0) return std::nullopt;
                // WGM-99 permits the orbital retreat fallback [source, source].
                if (!seen.insert(id).second && !(count == 2 && i == 1 && id == c.path.front())) return std::nullopt;
                c.path.push_back(id);
            }
            if (!reader.read_u8(present) || present > 1) return std::nullopt;
            if (present) { std::uint8_t slot{}; if (!reader.read_u8(slot) || slot > 2) return std::nullopt; c.destination_slot = slot; }
            std::uint8_t raid{};
            if (!reader.read_u8(raid) || raid > 1 || !reader.read_u64(c.destination_actor)) return std::nullopt;
            c.raid = raid != 0;
            if (reader.remaining()) {
                std::uint8_t straight{};
                if (!reader.read_u8(straight) || straight != 1 || count != 2 || reader.remaining()) return std::nullopt;
                c.straight = true;
            }
            return CommandPayload{std::move(c)};
        }
        if (opcode == galactic_opcodes::create_fleet) {
            CreateFleet c;
            if (!members(c, c.planet) || !reader.read_u8(c.slot) || c.slot > 2 || reader.remaining()) return std::nullopt;
            return CommandPayload{std::move(c)};
        }
        if (opcode == galactic_opcodes::add_members) {
            AddFleetMembers c;
            if (!members(c, c.fleet) || reader.remaining()) return std::nullopt;
            return CommandPayload{std::move(c)};
        }
        if (opcode == galactic_opcodes::remove_members) {
            RemoveFleetMembers c;
            if (!members(c, c.fleet) || reader.remaining()) return std::nullopt;
            return CommandPayload{std::move(c)};
        }
        if (opcode == galactic_opcodes::merge_fleets) {
            MergeFleets c;
            if (!reader.read_u64(c.source) || !reader.read_u64(c.target) || c.source == 0 || c.target == 0 || reader.remaining()) return std::nullopt;
            return CommandPayload{c};
        }
        if (opcode == galactic_opcodes::set_pathfinder) {
            SetFleetPathfinder c;
            if (!reader.read_u64(c.fleet) || !c.fleet || !reader.read_u64(c.member) || reader.remaining()) return std::nullopt;
            return CommandPayload{c};
        }
        if (opcode == galactic_opcodes::set_orbit_slot) {
            SetFleetOrbitSlot c;
            if (!reader.read_u64(c.fleet) || c.fleet == 0 || !reader.read_u8(c.slot) || c.slot > 2 || reader.remaining()) return std::nullopt;
            return CommandPayload{c};
        }
        return std::nullopt;
    }
    case CommandLayer::tactical: {
        if ((opcode & 0xffU) == 0 || opcode > (0xffU | tactical_paused_flag)) return std::nullopt;
        TacticalLayerCommand command;
        command.opcode = static_cast<std::uint8_t>(opcode & 0xffU);
        command.paused = (opcode & tactical_paused_flag) != 0;
        if (!reader.read_u64(command.conflict)) return std::nullopt;
        command.body.assign(bytes.begin() + 8, bytes.end());
        return CommandPayload{command};
    }
    }
    return std::nullopt;
}

} // namespace eawr::sim::galactic
