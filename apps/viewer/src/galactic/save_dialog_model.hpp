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
// #8807: a multiplayer save needs every other player to answer a barrier. When one does not, the click gives up after this
// long instead of holding the dialog and the quit for ever.
inline constexpr std::int64_t multiplayer_save_patience_ms = 15000;
[[nodiscard]] constexpr bool multiplayer_save_expired(bool multiplayer, std::int64_t waited_ms) {
    return multiplayer && waited_ms >= multiplayer_save_patience_ms;
}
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
