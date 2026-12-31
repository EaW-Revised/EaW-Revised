#pragma once

#include "battle_dialog_model.hpp"
#include "eawr/platform/live_game_session.hpp"

#include <algorithm>
#include <string_view>

// #8802: what the local seat can do on a pending battle prompt, read from the published frame only. The prompt view, the
// click trace and the tests share these projections, so the sentence a player sees, the reason the trace logs and the
// state the buttons take cannot drift apart. Nothing here reaches the simulation.
namespace eawr::viewer::galactic {

// `voter`: a fighting seat on a side of its own. `co_op_teammate`: a fighting seat that shares its side with another
// active human seat (the side's first choice is its vote, a later one is refused). `read_only`: a human seat whose
// player is not in this fight. `none`: no active human seat at all (an observer, an AI or script seat, no pending fight).
enum class BattleLocalRole : std::uint8_t { none, voter, read_only, co_op_teammate };
[[nodiscard]] constexpr std::string_view battle_role_name(BattleLocalRole role) noexcept {
    switch (role) {
    case BattleLocalRole::none: return "none";
    case BattleLocalRole::voter: return "voter";
    case BattleLocalRole::read_only: return "read-only";
    case BattleLocalRole::co_op_teammate: return "co-op-teammate";
    }
    return "none";
}

struct BattlePromptState {
    BattleLocalRole role{BattleLocalRole::none};
    bool begin_shown{}, begin_enabled{}, auto_shown{}, auto_enabled{};
    BattleClickRefusal begin_refusal{BattleClickRefusal::unavailable}, auto_refusal{BattleClickRefusal::unavailable};
};

[[nodiscard]] inline BattleLocalRole battle_local_role(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
    sim::galactic::PlayerId local) {
    if (!frame.pending_conflict || local == 0) return BattleLocalRole::none;
    const auto& entry = frame.pending_conflict->conflict;
    std::size_t teammates{};
    if (frame.latest) {
        const auto seats = frame.latest->seats();
        const auto mine = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat; });
        if (mine == seats.end() || !mine->active || mine->kind != sim::galactic::SeatKind::human) return BattleLocalRole::none;
        teammates = static_cast<std::size_t>(std::count_if(seats.begin(), seats.end(), [&](const auto& row) {
            return row.active && row.kind == sim::galactic::SeatKind::human && row.player == local;
        }));
    }
    if (local != entry.invader && local != entry.defender) return BattleLocalRole::read_only;
    return teammates > 1 ? BattleLocalRole::co_op_teammate : BattleLocalRole::voter;
}

// The multiplayer deadline has run out (the session then counts every unvoted side as Begin). Never in a co-op vote.
[[nodiscard]] inline bool battle_vote_timed_out(const campaign::PendingConflictView& pending, sim::galactic::PlayerId local) noexcept {
    return pending.vote_started && pending.alert && pending.alert->local == local && !pending.alert->untimed
        && pending.alert->elapsed_wall_ms > pending.alert->timeout_ms;
}

[[nodiscard]] inline BattlePromptState battle_prompt_state(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
    sim::galactic::PlayerId local) {
    BattlePromptState state;
    state.role = battle_local_role(frame, seat, local);
    if (!frame.pending_conflict) return state;
    const auto& pending = *frame.pending_conflict;
    const auto id = pending.conflict.id;
    const bool alert_local = pending.alert && pending.alert->local == local;
    const bool forced = pending.arbitration.forced_tactical || (alert_local && pending.alert->single_button);
    const bool fighter = state.role == BattleLocalRole::voter || state.role == BattleLocalRole::co_op_teammate;
    const bool shown = fighter && (!alert_local || pending.alert->visible);
    state.begin_shown = shown && !pending.land.active; // #14112: a land prompt has no Begin
    state.auto_shown = shown && !forced;
    state.begin_enabled = state.begin_shown && pending.choice_ready && frame.tactical_available
        && platform::battle_choice_order(frame, seat, id, true).has_value();
    state.auto_enabled = state.auto_shown && pending.choice_ready && platform::battle_choice_order(frame, seat, id, false).has_value();
    const auto vote = std::find_if(pending.votes.begin(), pending.votes.end(), [&](const auto& row) { return row.first == local; });
    const auto reason = [&](bool begin) {
        if (!fighter) return BattleClickRefusal::read_only;
        if (!pending.choice_ready) return BattleClickRefusal::not_ready;
        if (!begin && forced) return BattleClickRefusal::forced_tactical;
        if (battle_vote_timed_out(pending, local)) return BattleClickRefusal::timeout_passed;
        if (vote != pending.votes.end())
            return vote->second ? BattleClickRefusal::side_voted_begin : BattleClickRefusal::side_voted_auto;
        const bool accepted = platform::battle_choice_order(frame, seat, id, begin).has_value() && (!begin || frame.tactical_available);
        return accepted ? BattleClickRefusal::none : BattleClickRefusal::unavailable;
    };
    state.begin_refusal = reason(true);
    state.auto_refusal = reason(false);
    return state;
}

// The reason a press of Begin (`begin`) or Auto-Resolve would not count, `none` when it dispatches.
[[nodiscard]] inline BattleClickRefusal battle_click_refusal(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
    sim::galactic::PlayerId local, bool begin) {
    const auto state = battle_prompt_state(frame, seat, local);
    return begin ? state.begin_refusal : state.auto_refusal;
}

} // namespace eawr::viewer::galactic
