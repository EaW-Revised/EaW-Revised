#pragma once
#include <cstdint>
#include <string_view>

namespace eawr::viewer::galactic {
// WGS-152: actual published facts, not an Is_Story_Campaign proxy. Optional
// presentation/tutorial providers remain a named seam in the live adapter.
struct SaveMenuAdmission {
    bool cinematic{}, letterbox{}, pending_battle{}, tutorial{};
    bool multiplayer_skirmish{}, multiplayer_campaign{}, tactical{};
};
struct SaveMenuEnabled { bool open{}, save{}, load{}; };
[[nodiscard]] constexpr SaveMenuEnabled save_menu_enabled(SaveMenuAdmission facts) {
    // WGS-P01: a pending battle never prevents recovery through Save/Load.
    const bool both = facts.cinematic || facts.letterbox
        || facts.tutorial || facts.multiplayer_skirmish;
    return {!facts.cinematic, !both && !(facts.multiplayer_campaign && facts.tactical),
        !both && !facts.multiplayer_campaign};
}
// #8807: a multiplayer save needs every other player to answer a barrier. When nothing comes of it the click gives up instead of
// holding the dialog and the quit for ever. #8954: the limit counts time without progress, not time since the click: a big save
// takes longer to capture than any fixed limit, and a healthy match can stand still for 55 s and then go on. Progress is a tick
// the match completed or an open save barrier (the match bounds that one itself). The cap ends a wait that progresses for ever.
inline constexpr std::int64_t multiplayer_save_patience_ms = 60'000;
inline constexpr std::int64_t multiplayer_save_cap_ms = 600'000;
// A player known to be missing ends the wait at once: nobody can agree the save, and the Saving window covers the disconnect
// dialog and its choice. The second keeps a save whose barrier closed this moment: its result follows within the same step.
inline constexpr std::int64_t multiplayer_save_missing_ms = 1'000;
class MultiplayerSaveWait {
public:
    constexpr void start(const std::int64_t now_ms, const std::uint64_t completed_tick) {
        started_ms_ = progress_ms_ = now_ms; tick_ = completed_tick;
    }
    // Once per frame while the save is in flight; true when it should be given up.
    [[nodiscard]] constexpr bool expired(const bool multiplayer, const std::int64_t now_ms, const std::uint64_t completed_tick,
        const bool barrier_open, const bool player_missing) {
        if (!multiplayer) return false;
        if (barrier_open || completed_tick != tick_) { progress_ms_ = now_ms; tick_ = completed_tick; }
        return now_ms - progress_ms_ >= (player_missing ? multiplayer_save_missing_ms : multiplayer_save_patience_ms)
            || now_ms - started_ms_ >= multiplayer_save_cap_ms;
    }
private:
    std::int64_t started_ms_{}, progress_ms_{};
    std::uint64_t tick_{};
};
// WGS-143/165: leaving a multiplayer match writes no autosave (it would need a barrier with every other peer, and a
// stalled one never answers). A network match counts, not only the co-op preview.
[[nodiscard]] constexpr bool quit_writes_autosave(bool coop_preview, bool network_match, bool tactical) {
    return !coop_preview && !network_match && !tactical;
}
// #8889: a deliberate leave of a running network match sends SeatLeave first, so the other players see "left the game" at
// once and not a lost connection after a timeout. Not before the match has started (connecting) and not after it ended
// (nothing is sent any more); the single-player game has no one to tell.
enum class LeaveMatchPhase { none, connecting, active, ended };
[[nodiscard]] constexpr bool leave_signal_due(bool network_match, LeaveMatchPhase phase) {
    return network_match && phase == LeaveMatchPhase::active;
}
// How long closing waits for that SeatLeave to be sent. A hard bound: nothing the room is waiting for may hold a leave.
inline constexpr std::int64_t leave_signal_bound_ms = 750;
[[nodiscard]] constexpr bool leave_signal_expired(std::int64_t waited_ms) { return waited_ms >= leave_signal_bound_ms; }
// The leave itself: submit once, then sleep in short steps until the leave was sent or the bound passed. Nothing happens when no
// leave is due. The caller hands in the session and the clock, so the order and the bound are tested without a match (#8972).
template <class Submit, class Settled, class NowMs, class SleepMs>
constexpr void signal_leave(bool network_match, LeaveMatchPhase phase, Submit&& submit, Settled&& settled, NowMs&& now_ms,
    SleepMs&& sleep_ms) {
    if (!leave_signal_due(network_match, phase)) return;
    submit();
    const std::int64_t began = now_ms();
    while (!settled() && !leave_signal_expired(now_ms() - began)) sleep_ms(std::int64_t{5});
}
[[nodiscard]] constexpr bool reserved_save_name(std::string_view name) {
    return name == "[AutoSave]" || name == "[QuickSave]";
}
// WGS-156 local calendar key; equal keys intentionally have no name tie-break.
[[nodiscard]] constexpr std::int64_t save_list_key(std::string_view description,
    int year, int month, int day, int hour, int minute, int second) {
    if (description == "[AutoSave]") return 0;
    if (description == "[QuickSave]") return 1;
    return 2147483647LL - ((static_cast<std::int64_t>(year) - 2000) * 31536000
        + month * 2678400LL + day * 86400LL + hour * 3600LL + minute * 60LL + second);
}
[[nodiscard]] constexpr bool selected_save_overwrite(std::string_view edited,
    std::string_view selected_description) {
    return !edited.empty() && !selected_description.empty() && edited == selected_description;
}
} // namespace eawr::viewer::galactic
