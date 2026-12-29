#pragma once

#include "session_types.hpp"
#include "tactical_internal.hpp"
#include <tuple>

namespace eawr::sim::tactical::session_detail {

// Ordered fragments preserve the session's original member lifetime order.
struct SessionStoreCommands {
    std::uint64_t completed_tick{};
    EntityId next_id{};
    std::uint64_t rng_state{};
    std::map<CommandKey, PlayerCommand> pending;
    std::map<PlayerId, std::pair<std::uint64_t, std::uint64_t>> last_submitted;
    std::vector<PlayerCommand> executed;
    // DC-7 #8374: the debug commands the committing tick applied (no order_rejected event for them), by key. A cache beside
    // `executed`, never state: not hashed, not saved, and empty for the past commands of a restored session.
    std::set<CommandKey> debug_applied;
    // #10201: the reinforcement call-ins that run in a paused frame (before the next tick, with the world unchanged).
    // `paused_frame_ran` are the keys that already ran, each also in `executed`; `paused_frame_due` are queued commands (in
    // `pending`) a replay or a restored log marked for the paused frame, which the next step or run_paused_frame() runs. Both are
    // part of the recording (the replay's PAUS extension), never hashed.
    std::set<CommandKey> paused_frame_ran;
    std::set<CommandKey> paused_frame_due;
    // Set when a paused-frame call-in was recorded since the last tick; the tick that runs next puts that tick's executed commands
    // back into key order.
    bool paused_frame_tick_open{};
    // SAE-10 (#11456): the ticks with a reinforcement search, those of a loaded recording included. Part of the recording,
    // never hashed.
    std::vector<SearchedTick> searched_ticks;
    [[nodiscard]] const SearchedTick* searched_tick(const std::uint64_t tick) const noexcept {
        const auto found = std::lower_bound(searched_ticks.begin(), searched_ticks.end(), tick,
            [](const SearchedTick& entry, const std::uint64_t value) { return entry.tick < value; });
        return found != searched_ticks.end() && found->tick == tick ? &*found : nullptr;
    }
    // Keeps the result of the debug commands the tick `tick` recorded last: applied unless the tick's events refused them.
    void note_debug_results(const std::uint64_t tick, const std::vector<Event>& tick_events) {
        for (auto command = executed.rbegin(); command != executed.rend() && command->key.tick == tick; ++command) {
            if (!command->debug) continue;
            const bool refused = std::any_of(tick_events.begin(), tick_events.end(), [&](const Event& event) {
                return event.kind == EventKind::order_rejected && event.player == command->key.player_id && event.sequence == command->key.sequence;
            });
            if (!refused) debug_applied.insert(command->key);
        }
    }
    // DC-4 #8372: the debug-command tally over `executed`, extended lazily from the last scanned index (a cache, not state).
    mutable std::size_t debug_scanned{};
    mutable DebugUse debug_use{};
    // The debug tally (DC-4 #8372), read off `executed`; extends the cache by the commands executed since the last call.
    [[nodiscard]] DebugUse scan_debug_use() const noexcept {
        if (debug_scanned > executed.size()) { debug_scanned = 0; debug_use = {}; } // a buy was erased from the record
        for (; debug_scanned < executed.size(); ++debug_scanned) {
            const auto& command = executed[debug_scanned];
            if (!command.debug) continue;
            if (debug_use.count == 0) debug_use.first_tick = command.key.tick;
            debug_use.last_tick = command.key.tick;
            debug_use.last_opcode = detail::payload_opcode(command);
            if (const auto* cheat = std::get_if<BattleCheatPayload>(&command.payload)) {
                const auto next = [&](const bool current) { return cheat->value == battle_cheat_flip ? !current : cheat->value != 0U; };
                if (cheat->kind == BattleCheatKind::objects_damaged) debug_use.objects_off = !next(!debug_use.objects_off);
                else if (cheat->kind == BattleCheatKind::cease_fire) debug_use.cease_fire = next(debug_use.cease_fire);
                else if (cheat->kind == BattleCheatKind::instant_recharge || cheat->kind == BattleCheatKind::instant_build) {
                    // A switch of the issuing player only.
                    auto& on = cheat->kind == BattleCheatKind::instant_recharge ? debug_use.instant_recharge : debug_use.instant_build;
                    const auto at = std::lower_bound(on.begin(), on.end(), command.key.player_id);
                    const bool held = at != on.end() && *at == command.key.player_id;
                    if (const bool wanted = next(held); wanted && !held) on.insert(at, command.key.player_id);
                    else if (!wanted && held) on.erase(at);
                }
            }
            ++debug_use.count;
        }
        return debug_use;
    }
    // #12483: how many orders each issuer (a controller seat, else the player) has in `executed` and `pending`. A cache, never
    // state: read only once the session holds half its order limit, and counted again when the records changed under it.
    struct OrderTally {
        bool counted{};
        std::uint64_t tick{};
        std::size_t settled{}, executed{}, pending{}; // `settled`: the executed orders of past ticks, already in `past`
        std::map<std::uint64_t, std::uint64_t> past, now;
    };
    OrderTally order_tally;
    std::uint64_t order_bound{max_commands};
    explicit SessionStoreCommands(const TacticalSetup& source) : rng_state(source.seed) {}
};

struct SessionStoreObjectTurn {
    // #3644 object turn: the provider (not state), the re-entrancy guard held while it runs, the replayed
    // uses that wait for their tick's seam, and the uses already applied (the replay's object_turns).
    std::shared_ptr<ObjectTurnService> object_turn;
    bool object_turn_running{};
    std::map<std::tuple<std::uint64_t, EntityId, std::uint64_t>, ObjectTurnRecord> object_turn_pending;
    std::vector<ObjectTurnRecord> object_turns_executed;
    std::vector<ObjectTurnRow> object_turn_rows; // scratch, valid for the provider call only
    std::vector<ObjectTurnWallet> object_turn_wallets; // SOS-T1: retained scratch, not canonical state
};

} // namespace eawr::sim::tactical::session_detail
