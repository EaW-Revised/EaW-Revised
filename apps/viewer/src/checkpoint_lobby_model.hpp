#pragma once

#include "eawr/net/galactic_checkpoint_transfer.hpp"
#include "eawr/net/galactic_lobby.hpp"
#include "eawr/net/lobby_session.hpp"
#include "eawr/mods/save_description.hpp"
#include "eawr/mods/display_names.hpp"
#include "eawr/sim/galactic/mp_roster.hpp"

#include <type_traits>
#include <atomic>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <future>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace eawr::viewer {
struct NoLobbyModNames {
    std::string operator()(const std::string&) const { return {}; }
};
template<class Lookup = NoLobbyModNames>
inline std::string lobby_mod_name(const mods::DescriptionEntry& entry, const Lookup& installed = {}) {
    if (!entry.key.empty()) if (auto name = installed(entry.key); !name.empty()) {
        // "Name [id]" for a named Workshop mod (#8854); the id alone when only the id is known.
        const auto id = entry.key.starts_with("workshop:") ? entry.key.substr(9) : std::string{};
        return id.empty() || name == id ? name : name + " [" + id + "]";
    }
    if (auto name = mods::clean_display_name(entry.name); !name.empty()) return name;
    if (entry.key.starts_with("workshop:")) return entry.key.substr(9);
    return entry.key.empty() ? "Unknown mod" : entry.key;
}
template<class Lookup = NoLobbyModNames>
inline std::string mod_mismatch_message(const mods::ModDescription& host, const mods::ModDescription& local,
                                        const Lookup& installed = {}) {
    if (!mods::description_needs_confirmation(host, local)) return {};
    std::string result = "Your mods differ from the host's. Both players need the same mods and load order.";
    for (auto finding : mods::compare_descriptions(host, local)) {
        finding.mod.name = lobby_mod_name(finding.mod, installed);
        using Kind = mods::FindingKind;
        if (finding.kind == Kind::missing || finding.kind == Kind::extra || finding.kind == Kind::content_changed)
            result += "\n" + mods::describe_finding(finding);
        if (finding.kind == Kind::version_changed) {
            const auto& name = finding.mod.name.empty() ? finding.mod.key : finding.mod.name;
            result += "\n" + name + ": host version " + mods::version_text(finding.saved_detail)
                + ", your version " + mods::version_text(finding.current_detail) + ".";
        }
        if (finding.kind == Kind::reordered) {
            const auto names = [&](const mods::ModDescription& description) {
                std::string line;
                for (const auto& entry : description.entries) {
                    if (!line.empty()) line += ", ";
                    line += lobby_mod_name(entry, installed);
                }
                return line;
            };
            result += "\nHost order: " + names(host) + "\nYour order: " + names(local);
        }
    }
    return result;
}
// #6468: why the host's settled mod list cannot go to the guests, or an empty string when it can. Each reason is its own
// text: a missing encoding, a list over the room limit and text the room codec refuses are different problems for the host.
inline std::string host_mod_list_unsendable_reason(const std::optional<std::vector<std::uint8_t>>& encoded) {
    if (!encoded) return "The mod list could not be prepared for the other players, so they cannot check it against theirs.";
    if (encoded->size() > net::max_lobby_mod_description_bytes)
        return "The mod list is too large to send to the other players (" + std::to_string(encoded->size()) + " bytes, the limit is "
            + std::to_string(net::max_lobby_mod_description_bytes) + "), so they cannot check it against theirs.";
    if (!net::valid_lobby_mod_description(*encoded))
        return "The mod list has text the lobby cannot carry (for example hidden direction marks in a mod name), so the other players "
               "cannot check it against theirs.";
    return {};
}
// #6468: a refused refresh is retried with a growing pause and given up after a few tries, so it never loops per frame.
struct HostModRefreshRetry {
    static constexpr unsigned max_attempts = 8;
    unsigned attempts{};
    std::chrono::steady_clock::time_point next{};
    [[nodiscard]] bool ready(const std::chrono::steady_clock::time_point now) const { return now >= next; }
    // Records one refusal. True once the cap is reached and the caller must stop retrying and say so.
    bool refused(const std::chrono::steady_clock::time_point now) {
        ++attempts;
        next = now + std::chrono::milliseconds(100U << std::min(attempts, 5U));
        return attempts >= max_attempts;
    }
};
// #8914: the host's Start waits for its mod digests. What the room says while it waits, and when the wait is given up: the bound
// counts from the LAST progress (files or bytes hashed went up), never from the start, so a big mod that keeps hashing is never cut off,
// not even inside one very large file (#8961).
struct HostModDigestWait {
    static constexpr std::chrono::seconds stall_notice{30};
    static constexpr std::chrono::seconds no_progress_bound{120};
    struct Step { std::string status; bool give_up{}; std::string give_up_reason; };
    bool started{};
    std::uint64_t last_done{}, last_bytes{};
    std::chrono::steady_clock::time_point last_progress{};
    Step step(const std::chrono::steady_clock::time_point now, const std::uint64_t files_done, const std::uint64_t files_total,
              const std::uint64_t bytes_done) {
        if (!started || files_done != last_done || bytes_done != last_bytes) {
            started = true; last_done = files_done; last_bytes = bytes_done; last_progress = now;
        }
        const auto stalled = std::chrono::duration_cast<std::chrono::seconds>(now - last_progress);
        Step out;
        out.status = files_total == 0 ? std::string("Looking for the host's mod files.")
            : std::to_string(files_done) + " of " + std::to_string(files_total) + " mod files checked.";
        if (stalled >= stall_notice) out.status += " No progress for " + std::to_string(stalled.count()) + " s.";
        if (stalled >= no_progress_bound) {
            out.give_up = true;
            out.give_up_reason = "The host's mod files could not be fully checked (" + (files_total == 0
                ? std::string("not started") : std::to_string(files_done) + " of " + std::to_string(files_total) + " files")
                + ", no progress for " + std::to_string(stalled.count()) + " s), so the other players could not check the host's mods "
                "against theirs. Start is allowed anyway.";
        }
        return out;
    }
};
// #9009: what this player's review of the host's mods waits for. The log gets one line when that changes, none per frame.
enum class ModReviewWait { none, host_message, hashing, prompt_answer, other_box };
struct ModReviewState {
    bool joining{};      // a guest that has not received the room from the host yet
    bool to_compare{};   // a host list is here and not judged yet (before the join, or its refresh after it)
    bool hashing{};      // that comparison needs this player's digests, and they are not ready
    bool prompt_open{};  // this review's own question is on screen
    bool box_open{};     // any message box is on screen; the review does nothing until it is closed
};
[[nodiscard]] inline ModReviewWait mod_review_wait(const ModReviewState& state) {
    if (state.prompt_open) return ModReviewWait::prompt_answer;
    if (state.to_compare && state.box_open) return ModReviewWait::other_box;
    if (state.to_compare && state.hashing) return ModReviewWait::hashing;
    return state.joining ? ModReviewWait::host_message : ModReviewWait::none;
}
class ModReviewWaitLog {
public:
    [[nodiscard]] std::optional<std::string> step(const ModReviewWait wait) {
        if (wait == last_) return std::nullopt;
        last_ = wait;
        switch (wait) {
        case ModReviewWait::host_message: return "mod review waits for: the host's message with its mod list";
        case ModReviewWait::hashing: return "mod review waits for: this player's mod files, still being hashed";
        case ModReviewWait::prompt_answer: return "mod review waits for: this player's answer to the mod prompt";
        case ModReviewWait::other_box: return "mod review waits for: another message box to be closed";
        case ModReviewWait::none: break;
        }
        return "mod review no longer waits";
    }
private:
    ModReviewWait last_{ModReviewWait::none};
};
inline bool mod_comparison_incomplete(const mods::ModDescription& host, const mods::ModDescription& local) {
    const auto findings = mods::compare_descriptions(host, local);
    return std::any_of(findings.begin(), findings.end(), [](const auto& finding) {
        return finding.kind == mods::FindingKind::incomplete || finding.kind == mods::FindingKind::unknown_identity
            || finding.kind == mods::FindingKind::checksum_unavailable;
    });
}
// Work owns its inputs and never calls the viewer; abandoning the future does not join it.
template<class Work> auto checkpoint_work(Work work) {
    using Value = decltype(work());
    std::packaged_task<Value()> task(std::move(work));
    auto result = task.get_future();
    std::thread(std::move(task)).detach();
    return result;
}
enum class CheckpointRestoreState { idle, pending, ready, stale, room_changed, failed };
template<class Value, class Room> class CheckpointRestoreJob {
public:
    using Clock = std::chrono::steady_clock;
    struct Poll { CheckpointRestoreState state; std::optional<Value> value; };
    [[nodiscard]] bool active() const { return work_.valid(); }
    // `same` decides whether the room at the end is still the room the work was built for (#7878). The default is full
    // equality; the lobby passes the restore's own notion (players, seats, game settings), so a revision, a readiness flag or
    // the host's display-only mod description moving during a long restore is not a room change.
    using Same = bool (*)(const Room&, const Room&);
    // The restore of a saved campaign is a black box without progress ticks, so the job never gives up on it: a heavy-mod chain takes
    // minutes, and a result abandoned at a deadline left the lobby refusing a restore that then finished (#7858). It only remembers
    // when it started, so the lobby can show the elapsed time.
    template<class Work> bool submit(std::uint64_t request, Room room, Clock::time_point started, Work work, Same same = nullptr) {
        if (active() || finishing()) return false;
        request_ = request; room_ = std::move(room); started_ = started; same_ = std::move(same);
        // The worker gets a cancel flag when it takes one (a work that takes `const std::atomic<bool>&` checks it between its phases),
        // and `running` tells the lobby a cancelled worker is still finishing (#7858).
        auto flag = std::make_shared<std::atomic<bool>>(false);
        auto running = std::make_shared<std::atomic<bool>>(true);
        cancel_flag_ = flag; running_ = running; finishing_.reset();
        work_ = checkpoint_work([work = std::move(work), flag, running]() mutable {
            struct Ends { std::shared_ptr<std::atomic<bool>> running; ~Ends() { running->store(false, std::memory_order_release); } } ends{running};
            if constexpr (std::is_invocable_v<Work&, const std::atomic<bool>&>) return work(*flag);
            else return work();
        });
        return true;
    }
    // The room the last submitted work was built for; what a room_changed result is compared against.
    [[nodiscard]] const Room* submitted_room() const { return room_ ? &*room_ : nullptr; }
    Poll poll(std::uint64_t request, const Room* room, Clock::time_point /*now: nothing expires any more*/) {
        if (!active()) return {CheckpointRestoreState::idle, {}};
        const bool current = request == request_;
        if (work_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {CheckpointRestoreState::pending, {}};
        try {
            auto value = work_.get();
            if (!current || !room || !matches(*room)) {
                (void)checkpoint_work([discard = std::move(value)] { static_cast<void>(discard); });
                return {current ? CheckpointRestoreState::room_changed : CheckpointRestoreState::stale, {}};
            }
            return {CheckpointRestoreState::ready, std::move(value)};
        } catch (...) {
            return {current && room && matches(*room) ? CheckpointRestoreState::failed : CheckpointRestoreState::stale, {}};
        }
    }
    [[nodiscard]] Clock::time_point started() const { return started_; }
    // The host's Cancel restore: the lobby stops waiting and the worker is told to stop at its next phase boundary. Its result is dropped
    // unread (a future from checkpoint_work never joins). No new restore starts until the cancelled worker has really ended
    // (`finishing()`), so two heavy restores never run side by side (#7858).
    void cancel() {
        if (active() && cancel_flag_) { cancel_flag_->store(true, std::memory_order_release); finishing_ = running_; }
        work_ = {}; room_.reset();
    }
    [[nodiscard]] bool finishing() const { return finishing_ && finishing_->load(std::memory_order_acquire); }
private:
    [[nodiscard]] bool matches(const Room& room) const { return same_ ? same_(*room_, room) : *room_ == room; }
    std::future<Value> work_;
    std::optional<Room> room_;
    Same same_{};
    Clock::time_point started_{};
    std::shared_ptr<std::atomic<bool>> cancel_flag_, running_, finishing_;
    std::uint64_t request_{};
};
// A restore that has run this long is called slow, never failed (#7858): the lobby keeps waiting for the result.
inline constexpr std::chrono::minutes checkpoint_restore_slow_after{5};
// The lobby's line while a restore runs, on the host (preparing the save, then waiting for the guests) and on a guest: a busy
// state with the elapsed time, never a refusal.
// The line while a cancelled restore is still ending: no new restore starts beside it (#7858).
inline std::string checkpoint_finishing_text() { return "Finishing the cancelled restore..."; }
// #8912: the transfer's refusals are codes ("checkpoint transfer: restore_heartbeat_lost"); the lobby shows a sentence for the ones the
// simultaneous restore adds, and every other refusal as it always was.
inline std::string checkpoint_refusal_text(const std::string& message) {
    struct Row { const char* code; const char* text; };
    static constexpr Row rows[] = {
        {"restore_heartbeat_lost", "A player stopped answering while restoring the saved game. Apply the saved seats to try again."},
        {"host_disconnected", "The host left while the saved game was restoring."},
        {"restored_offer_differs_from_early_offer", "The saved game did not restore the same way the other players were told. Apply the saved seats to try again."},
        {"restore_deadline", "Restoring the saved game took over an hour and was stopped. Apply the saved seats to try again."},
    };
    for (const auto& row : rows)
        if (message.find(row.code) != std::string::npos) return row.text;
    return message;
}
// #8912: with `steps` set the line also says where the restore is ("Restoring: step 3 of 4"); the step of the slowest player when waiting.
inline std::string checkpoint_restoring_text(const std::chrono::steady_clock::duration elapsed, const bool others = false,
                                             const std::uint32_t step = 0, const std::uint32_t steps = 0) {
    const auto seconds = std::max<long long>(0, std::chrono::duration_cast<std::chrono::seconds>(elapsed).count());
    const auto clock = std::to_string(seconds / 60) + ":" + (seconds % 60 < 10 ? "0" : "") + std::to_string(seconds % 60);
    const std::string subject = others ? "the other players to restore the saved game" : "the saved game to restore";
    const std::string where = steps ? "Restoring: step " + std::to_string(std::clamp<std::uint32_t>(step, 1, steps)) + " of "
        + std::to_string(steps) : std::string{};
    if (elapsed >= checkpoint_restore_slow_after)
        return "Still waiting for " + subject + " (" + clock + " so far)." + (where.empty() ? std::string{} : " " + where + ".")
            + " A large modded campaign can take a while.";
    if (!where.empty()) return where + (others ? " (" + clock + ", waiting for the other players)" : " (" + clock + ")");
    return "Restoring saved game... please wait (" + clock + (others ? ", waiting for the other players)" : ")");
}
// #8911: the panel row is one line cut at the screen edge. A refusal of the saved computer-player (galactic AI) state is the
// technical chain "native restore failed: ... (the rollback then failed too: ...)"; the player gets one plain sentence and the
// log keeps the full text. Every other refusal keeps its own message.
inline std::string checkpoint_panel_text(const core::Diagnostic& error) {
    if (error.code.rfind("EAWR-GCAI-", 0) == 0 || error.message.rfind("native restore failed", 0) == 0)
        return "The saved game's computer-player state could not be restored. The reason is in the game log.";
    return error.message;
}
// What the lobby panel shows for a refused restore: the plain computer-player sentence (#8911) first, then the sentences for the
// transfer's codes (#8912); every other refusal keeps its message.
inline std::string checkpoint_failure_text(const core::Diagnostic& error) { return checkpoint_refusal_text(checkpoint_panel_text(error)); }
// The saved-game listing reads and checks every save on a worker; the lobby gives up on it after this long (#5512).
inline constexpr std::chrono::seconds checkpoint_listing_limit{30};
inline bool checkpoint_listing_expired(std::chrono::steady_clock::time_point started, std::chrono::steady_clock::time_point now,
                                       std::chrono::milliseconds limit = checkpoint_listing_limit) {
    return now - started >= limit;
}
inline std::string checkpoint_staging_title(const std::string& title, const std::string& status) {
    return status.empty() ? title : status;
}
struct CheckpointLobbyModel {
    bool can_assign{}, can_accept{};
    std::string progress, refusal;
    std::vector<std::string> rows;
};
inline std::vector<sim::galactic::Seat> checkpoint_humans(const sim::galactic::MpRoster& roster) {
    std::vector<sim::galactic::Seat> result;
    for (const auto& seat : roster.seats)
        if (seat.kind == sim::SeatKind::human && seat.active) result.push_back(seat);
    return result;
}
// #8890: the active saved human seats no binding names: nobody in the room plays them, so the AI takes them over at the load.
inline std::vector<sim::galactic::Seat> checkpoint_vacant_seats(const sim::galactic::MpRoster& roster, const std::vector<net::SetupSeat>& bindings) {
    std::vector<sim::galactic::Seat> result;
    for (const auto& seat : checkpoint_humans(roster))
        if (std::none_of(bindings.begin(), bindings.end(), [&](const auto& binding) { return binding.seat == seat.seat_id; })) result.push_back(seat);
    return result;
}
// #7876: the departed human seats of the save (a player dropped before it was saved). They are not required, but a joining player may
// take one back: it is re-seated when the game loads.
inline std::vector<sim::galactic::Seat> checkpoint_departed(const sim::galactic::MpRoster& roster) {
    std::vector<sim::galactic::Seat> result;
    for (const auto& seat : roster.seats)
        if (seat.kind == sim::SeatKind::human && !seat.active) result.push_back(seat);
    return result;
}
// The room options that applying a saved game sets (the lobby screen's Apply Saved Seats and the GC acceptance mode's reload both
// call this, so the two cannot drift): the save's own campaign settings (`roster`, the original roster) over the room's current ones,
// and one faction row per saved player. `humans` are the active saved human seats (checkpoint_humans of the roster with the save's
// current seat table). A row is human when a player holds an active saved human seat of that faction (`assigned` names the saved seats the room's
// players were given), or a player takes back a departed saved seat of it or joins it (`joined`); a saved human seat nobody holds is
// no human row, so the computer plays its faction from the load (#8890).
inline net::GalacticLobbyOptions checkpoint_room_options(net::GalacticLobbyOptions options, const sim::galactic::MpRoster& roster,
    const std::vector<sim::galactic::Seat>& humans, const std::uint64_t seed, const std::set<sim::SeatId>& assigned,
    const std::set<sim::galactic::PlayerId>& joined) {
    options.campaign = roster.campaign; options.difficulty = roster.difficulty; options.seed = seed;
    options.custom = roster.custom; options.credits = roster.credits; options.starting_tech = roster.starting_tech;
    options.maximum_tech = roster.maximum_tech; options.allow_heroes = roster.allow_heroes; options.rows.clear();
    // #6156: the save's own battle-vote timeout (zero: a save that recorded none keeps the room's value).
    if (roster.vote_timeout_seconds) options.vote_timeout = roster.vote_timeout_seconds;
    options.cheats_permitted = roster.cheats_permitted; // DC-7 #8374: a resumed room shows the save's cheats flag
    options.pending_retreat = roster.pending_retreat; // DEV-43: and the save's retreat rule
    options.untagged_story_events = roster.untagged_story_events; // WST-D1
    options.space_fleet_grouping = roster.space_fleet_grouping;
    options.auto_resolve = roster.auto_resolve_always ? net::galactic_lobby_auto_resolve_always : net::galactic_lobby_default_auto_resolve; // WAR-01
    options.auto_resolve_selection = roster.auto_resolve_selection; // #3148
    for (const auto& player : roster.players) {
        net::GalacticLobbyRow row{}; row.player = player.player; row.faction_id = player.faction_id;
        row.flags = player.flags; row.faction = player.faction; row.dropout = player.dropout;
        row.human = std::any_of(humans.begin(), humans.end(), [&](const auto& seat) { return seat.player == player.player && assigned.contains(seat.seat_id); })
            || joined.contains(player.player);
        options.rows.push_back(std::move(row));
    }
    return options;
}
// #7869: a faction a human can join in a loaded save, instead of holding a saved seat. `shared` is a faction that has humans in
// the save (the newcomer plays beside them, as in a new campaign); the others are AI factions a human takes over. `playable` is the
// campaign's own rule for which factions a player may take; the caller (the screen) reads it from the loaded campaign. It is
// offered however many human sides the save has (DEV-54): only the human seat cap limits the sides, as in a new campaign.
template<class Playable>
inline std::vector<sim::galactic::MpRosterPlayer> checkpoint_join_choices(const sim::galactic::MpRoster& roster, const Playable& playable) {
    std::set<sim::galactic::PlayerId> held;
    for (const auto& seat : roster.seats) if (seat.kind == sim::SeatKind::human) held.insert(seat.player);
    std::vector<sim::galactic::MpRosterPlayer> result;
    for (const auto& player : roster.players)
        if (player.active && (held.contains(player.player) || playable(player))) result.push_back(player);
    return result;
}
// #6121: the host's saved-seat assignment, one entry per seat now in the room (peer index = position in the room's roster).
// It is rebuilt whenever the room's seat count changes: the first version was built once when the save was read, so a guest who
// joined afterwards had no entry (its combo showed the first saved seat, selecting a seat did nothing, Apply always refused).
// An existing assignment is kept while its saved seat is still a human seat of the save and no earlier peer holds it; every other
// peer gets the first saved human seat nobody holds, in saved order, so each human has a distinct saved seat, whatever the
// factions (three or more humans on one faction included). A peer beyond the save's humans joins the save (#7869): saved seat 0
// and the faction it joins, by default the faction of the first saved human (a shared seat); the host picks another in its combo.
// A join the host already chose stays with its peer, unless a saved seat has become free (a saved player left the room): a peer
// takes a free saved seat before it joins, so a leaving player never makes Apply say a saved human is missing.
// #6178: `current` is indexed by place in the room as it was (`previous_peers`, the lobby peer at each place), and the result by place
// in the room as it is (`room_peers`). A kept assignment follows its PEER, so when a middle guest leaves, the guest behind keeps its
// own saved seat instead of inheriting the one at the place it moved into.
// #9796: the save's own record of who held each saved seat (SavedSeatNames, from the save's seating record) seats a returning player on
// their old seat: a peer that holds no kept assignment and whose lobby name (`room_names`, by place in `room_peers`) equals a saved
// seat's name takes that seat first, whatever its place in the room; every other peer takes the first free saved seat as before.
using SavedSeatNames = std::vector<std::pair<sim::SeatId, std::string>>;
inline std::vector<net::SetupSeat> reconcile_checkpoint_bindings(const sim::galactic::MpRoster& roster,
    const std::vector<net::SetupSeat>& current, const std::vector<net::PeerIndex>& previous_peers,
    const std::vector<net::PeerIndex>& room_peers, const std::vector<std::string>& room_names = {},
    const SavedSeatNames& saved_names = {}) {
    const auto humans = checkpoint_humans(roster);
    // The active saved humans first, then the departed ones (#7876): a peer takes a free active seat before a departed one.
    auto mappable = humans;
    for (const auto& seat : checkpoint_departed(roster)) mappable.push_back(seat);
    const std::size_t room_seats = room_peers.size();
    std::vector<net::SetupSeat> result(room_seats);
    std::vector<bool> taken(mappable.size(), false);
    const auto hold = [&](const net::SetupSeat& binding) {
        for (std::size_t j = 0; j < mappable.size(); ++j)
            if (mappable[j].seat_id == binding.seat && mappable[j].player == binding.player && !taken[j]) { taken[j] = true; return true; }
        return false;
    };
    const auto listed = [&](sim::galactic::PlayerId player) {
        return std::any_of(roster.seats.begin(), roster.seats.end(), [&](const auto& seat) { return seat.player == player; });
    };
    std::vector<bool> kept(room_seats, false);
    for (std::size_t peer = 0; peer < room_seats; ++peer) {
        result[peer].peer = static_cast<net::PeerIndex>(peer);
        const auto before = std::find(previous_peers.begin(), previous_peers.end(), room_peers[peer]);
        const auto place = static_cast<std::size_t>(before - previous_peers.begin());
        if (before != previous_peers.end() && place < current.size() && hold(current[place])) {
            result[peer].seat = current[place].seat; result[peer].player = current[place].player; kept[peer] = true;
        }
    }
    // A returning player first: the saved seat that carries the player's name, if nobody holds it yet (active seats before departed ones).
    for (std::size_t peer = 0; peer < room_seats && peer < room_names.size(); ++peer) {
        if (kept[peer] || room_names[peer].empty()) continue;
        for (std::size_t j = 0; j < mappable.size(); ++j) {
            if (taken[j]) continue;
            const auto named = std::find_if(saved_names.begin(), saved_names.end(), [&](const auto& row) {
                return row.first == mappable[j].seat_id && row.second == room_names[peer]; });
            if (named == saved_names.end()) continue;
            taken[j] = true; result[peer].seat = mappable[j].seat_id; result[peer].player = mappable[j].player; kept[peer] = true;
            break;
        }
    }
    const sim::galactic::PlayerId join_default = humans.empty() ? sim::galactic::PlayerId{} : humans.front().player;
    for (std::size_t peer = 0; peer < room_seats; ++peer) {
        if (kept[peer]) continue;
        bool seated = false;
        for (std::size_t j = 0; j < mappable.size() && !seated; ++j)
            if (!taken[j]) { taken[j] = true; result[peer].seat = mappable[j].seat_id; result[peer].player = mappable[j].player; seated = true; }
        if (seated) continue;
        // No saved seat is free: the peer joins. A faction it joined before stays; otherwise the default.
        const auto before = std::find(previous_peers.begin(), previous_peers.end(), room_peers[peer]);
        const auto place = static_cast<std::size_t>(before - previous_peers.begin());
        const bool was_join = before != previous_peers.end() && place < current.size() && current[place].seat.value == 0
            && current[place].player != 0 && listed(current[place].player);
        result[peer].player = was_join ? current[place].player : join_default;
    }
    return result;
}
// #9796: a seat assignment that does not fit the save never refuses the load. Whatever the host (or a changed room) left behind (a saved
// seat two players hold, a seat that is not a saved human seat, a faction the save cannot take a joiner on, a missing or surplus
// entry) is fitted again: every valid entry stays with its peer, every other peer takes the first saved seat nobody holds (active seats
// before departed ones) and, when none is free, joins the first saved human's faction. `joins` are the factions a human may join
// (checkpoint_join_choices). Deterministic; a fitting assignment comes back unchanged.
inline std::vector<net::SetupSeat> normalize_checkpoint_bindings(const sim::galactic::MpRoster& roster,
    const std::vector<net::SetupSeat>& requested, const std::size_t room_seats,
    const std::vector<sim::galactic::MpRosterPlayer>& joins) {
    const auto humans = checkpoint_humans(roster);
    auto mappable = humans;
    for (const auto& seat : checkpoint_departed(roster)) mappable.push_back(seat);
    std::vector<net::SetupSeat> result(room_seats);
    std::vector<bool> taken(mappable.size(), false), fits(room_seats, false);
    for (std::size_t peer = 0; peer < room_seats; ++peer) {
        result[peer].peer = static_cast<net::PeerIndex>(peer);
        if (peer >= requested.size()) continue;
        const auto& ask = requested[peer];
        if (ask.seat.value == 0) {
            if (std::any_of(joins.begin(), joins.end(), [&](const auto& join) { return join.player == ask.player; })) {
                result[peer].player = ask.player; fits[peer] = true;
            }
            continue;
        }
        for (std::size_t j = 0; j < mappable.size(); ++j)
            if (!taken[j] && mappable[j].seat_id == ask.seat && mappable[j].player == ask.player) {
                taken[j] = true; result[peer].seat = ask.seat; result[peer].player = ask.player; fits[peer] = true; break;
            }
    }
    const sim::galactic::PlayerId join_default = !humans.empty() ? humans.front().player
        : !joins.empty() ? joins.front().player : !roster.players.empty() ? roster.players.front().player : sim::galactic::PlayerId{};
    for (std::size_t peer = 0; peer < room_seats; ++peer) {
        if (fits[peer]) continue;
        const auto free = std::find(taken.begin(), taken.end(), false);
        if (free != taken.end()) {
            const auto j = static_cast<std::size_t>(free - taken.begin());
            *free = true; result[peer].seat = mappable[j].seat_id; result[peer].player = mappable[j].player;
        } else { result[peer].seat = sim::SeatId{}; result[peer].player = join_default; }
    }
    return result;
}
// The room as places 0..n-1 (what the first version, and a room whose peers never change, assumed).
inline std::vector<net::SetupSeat> reconcile_checkpoint_bindings(const sim::galactic::MpRoster& roster,
    const std::vector<net::SetupSeat>& current, const std::size_t room_seats) {
    std::vector<net::PeerIndex> before(current.size()), now(room_seats);
    for (std::size_t i = 0; i < before.size(); ++i) before[i] = static_cast<net::PeerIndex>(i);
    for (std::size_t i = 0; i < now.size(); ++i) now[i] = static_cast<net::PeerIndex>(i);
    return reconcile_checkpoint_bindings(roster, current, before, now);
}
// #6128: when a restored save keeps the lobby's Start (host) and Accept (guest) buttons off (a guest's Accept has nothing to do once
// its save is restored, the host counts it as ready: LobbyHooks::acceptance_settled). Only the host ever sees `agreed`: it is
// set when the host has collected every guest's restore acknowledgement, and no message carries it back. A guest is done when its own
// restore is `restored`; waiting for `agreed` on a guest kept Accept off for ever ("Waiting for restore agreement"), so no saved
// co-op game could start.
inline bool checkpoint_start_blocked(const bool host, const bool pending, const bool refused, const bool has_checkpoint,
    const net::SaveTransferView& transfer) {
    return pending || refused || (has_checkpoint && !(host ? transfer.agreed : transfer.restored));
}
// #8952: a refused saved-game restore must be obvious and plain. The diagnostic code picks one reason and one next step (string table
// keys, English defaults in the built-in text table: a mod or translation overrides each); an unknown code gets the generic pair.
// The code itself is only the small text. `message` of the diagnostic stays in the viewer log, never in the player's sentence.
struct CheckpointRefusalKeys {
    std::string_view reason;
    std::string_view next;
};
[[nodiscard]] inline CheckpointRefusalKeys checkpoint_refusal_keys(const std::string_view code) noexcept {
    if (code == "EAWR-CKP-0101" || code == "EAWR-CKP-0105" || code == "EAWR-CKP-0108" || code == "EAWR-CKP-0111")
        return {"TEXT_EAWR_CKP_REFUSED_DAMAGED", "TEXT_EAWR_CKP_REFUSED_NEXT_REPORT"};
    if (code == "EAWR-CKP-0102") return {"TEXT_EAWR_CKP_REFUSED_VERSION", "TEXT_EAWR_CKP_REFUSED_NEXT_SAME_BUILD"};
    if (code == "EAWR-CKP-0103") return {"TEXT_EAWR_CKP_REFUSED_OTHER_BUILD", "TEXT_EAWR_CKP_REFUSED_NEXT_SAME_BUILD"};
    if (code == "EAWR-CKP-0104") return {"TEXT_EAWR_CKP_REFUSED_TOO_LARGE", "TEXT_EAWR_CKP_REFUSED_NEXT_PICK"};
    if (code == "EAWR-CKP-0106" || code == "EAWR-CKP-0107")
        return {"TEXT_EAWR_CKP_REFUSED_UNKNOWN_PART", "TEXT_EAWR_CKP_REFUSED_NEXT_SAME_BUILD"};
    if (code == "EAWR-CKP-0109") return {"TEXT_EAWR_CKP_REFUSED_MISMATCH", "TEXT_EAWR_CKP_REFUSED_NEXT_REPORT"};
    if (code == "EAWR-CKP-0112") return {"TEXT_EAWR_CKP_REFUSED_OLD_BATTLES", "TEXT_EAWR_CKP_REFUSED_NEXT_OLD_BATTLES"};
    if (code == "EAWR-SIM-0501") return {"TEXT_EAWR_CKP_REFUSED_SETUP", "TEXT_EAWR_CKP_REFUSED_NEXT_MODS"};
    return {"TEXT_EAWR_CKP_REFUSED_FAILED", "TEXT_EAWR_CKP_REFUSED_NEXT_REPORT"};   // EAWR-CKP-0110 and anything unknown
}
// The sentences of one refusal, each looked up through `text` (key -> UTF-8 text, the screen's string-table lookup).
struct CheckpointRefusalText {
    std::string headline;   // "The saved game was not restored."
    std::string reason;     // what failed, in plain words
    std::string next;       // what the player can do
    std::string code;       // the small text; empty when the refusal carries none
    std::string wait;       // one short line for the lobby header and the wait line (a long sentence overlaps the staging controls)
    [[nodiscard]] std::string sentence() const { return reason + " " + next; }
    // The chat lines: one short line each (the chat area cuts a long line at its edge): the headline, the reason, what to do, the code last.
    [[nodiscard]] std::vector<std::string> chat_lines(const std::string& code_label) const {
        std::vector<std::string> lines{headline, reason, next};
        if (!code.empty()) lines.push_back(code_label + " " + code);
        return lines;
    }
};
template <class Text>
[[nodiscard]] CheckpointRefusalText checkpoint_refusal_text(const std::string_view code, Text&& text) {
    const auto keys = checkpoint_refusal_keys(code);
    CheckpointRefusalText out;
    out.headline = text(std::string_view("TEXT_EAWR_CKP_REFUSED_HEADLINE"));
    out.reason = text(keys.reason);
    out.next = text(keys.next);
    out.wait = text(std::string_view("TEXT_EAWR_CKP_REFUSED_WAIT"));
    out.code = std::string(code);
    return out;
}
// The one refusal that is the host's own choice (the Cancel restore button, or a changed seat), not a failure to explain.
[[nodiscard]] inline bool checkpoint_refusal_is_cancel(const std::string_view message) noexcept {
    return message == "checkpoint transfer: selection_cleared";
}
// #8950: whether a refusal the transfer holds ends the host's own restore that still runs: nobody can use its result any more. Only a
// refusal of the selection being restored counts (`restoring_epoch`), so one left from an earlier attempt never stops a new restore.
// A lost link or a changed room is not one: the room drops that seat, and the restore's end then fits the seats again (#7878).
[[nodiscard]] inline bool checkpoint_refusal_ends_host_restore(const bool restoring, const std::uint64_t restoring_epoch,
                                                               const net::SaveTransferView& transfer) {
    if (!restoring || !transfer.refusal || transfer.epoch != restoring_epoch || checkpoint_refusal_is_cancel(transfer.refusal->message)) return false;
    static constexpr std::string_view room_causes[] = {"peer_disconnected", "room_changed_during_restore", "manifest_send_failed", "chunk_send_failed"};
    return std::none_of(std::begin(room_causes), std::end(room_causes), [&](const std::string_view cause) {
        return transfer.refusal->message == "checkpoint transfer: " + std::string(cause); });
}
// #9795: the transfer's idle refusal names the silent guests by peer number ("idle_progress_deadline: peers 1, 3 sent no progress
// for 30 s"); the lobby adds the name each of them goes by in the room ("peer 1 (Marcus)"). Any other message comes back unchanged.
[[nodiscard]] inline std::string checkpoint_name_silent_peers(const std::string& message,
                                                              const std::vector<std::pair<std::uint32_t, std::string>>& names) {
    constexpr std::string_view head = "idle_progress_deadline: peer";
    constexpr std::string_view tail = " sent no progress";
    const auto at = message.find(head);
    if (at == std::string::npos) return message;
    auto begin = at + head.size();
    if (begin < message.size() && message[begin] == 's') ++begin;
    const auto end = message.find(tail, begin);
    if (end == std::string::npos) return message;
    std::string list, digits;
    const auto flush = [&] {
        if (digits.empty()) return;
        list += digits;
        // The text comes from a guest: a number that does not fit (or is not one) keeps its plain text, it never throws.
        std::uint32_t peer = 0;
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), peer);
        if (parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size())
            for (const auto& [index, name] : names) if (index == peer && !name.empty()) { list += " (" + name + ")"; break; }
        digits.clear();
    };
    for (auto i = begin; i < end; ++i) {
        if (message[i] >= '0' && message[i] <= '9') { digits += message[i]; continue; }
        flush();
        if (message[i] == ',') list += ", ";
    }
    flush();
    if (list.empty()) return message;  // no peer number in the text: keep it as it came
    return message.substr(0, begin) + " " + list + message.substr(end);
}
// #9795: what the lobby says for a refusal the transfer itself holds (a silent guest, a lost link, a cancelled restore): never empty.
// Empty for no refusal and for the host's own cancel. The host used to read only its own restore problem, so a refusal that came
// from the transfer reached the popup and the log as "EAWR-NET-SAVE-REFUSED: " with nothing after the colon.
[[nodiscard]] inline std::string checkpoint_transfer_problem(const std::optional<core::Diagnostic>& refusal,
                                                             const std::vector<std::pair<std::uint32_t, std::string>>& names = {}) {
    if (!refusal || checkpoint_refusal_is_cancel(refusal->message)) return {};
    auto text = checkpoint_refusal_text(checkpoint_name_silent_peers(refusal->message, names));
    if (text.empty()) text = "The saved game transfer was refused and no reason was reported" + (refusal->code.empty() ? std::string{} : " (" + refusal->code + ")") + ".";
    return text;
}
struct IdentityFactionName {
    std::string operator()(const std::string& faction) const { return faction; }
};
inline std::string checkpoint_transfer_megabytes(std::uint64_t bytes) {
    // Decimal MB, rounded to one decimal without overflowing the byte count.
    const auto tenths = bytes / 100000 + (bytes % 100000 >= 50000 ? 1 : 0);
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}
// #14110: the room's auto-resolve rules as read-only lines, for a joiner and for a loaded save: the rules, and with Modern whether the
// battle difficulty counts. `caption` words the text keys, which are those of the Tweaks page.
template<class Caption>
inline std::vector<std::string> auto_resolve_rule_lines(const sim::galactic::AutoResolveSelection& rules, const Caption& caption) {
    const bool modern = rules.solver == sim::galactic::AutoResolveSolverId::modern;
    std::vector<std::string> lines{caption("TEXT_AR_RULE") + ": " + caption(modern ? "TEXT_AR_MODERN" : "TEXT_AR_ORIGINAL")};
    if (modern) lines.push_back(caption("TEXT_AR_DIFFICULTY") + ": " + (rules.difficulty_modifiers ? "On" : "Off"));
    return lines;
}
template<class FactionName = IdentityFactionName, class Caption = IdentityFactionName>
inline CheckpointLobbyModel checkpoint_lobby_model(bool host, bool staging,
    const sim::galactic::MpRoster& roster, std::uint64_t tick,
    const std::vector<net::SetupSeat>& bindings, const std::vector<net::PeerIndex>& peers,
    net::PeerIndex local, const net::SaveTransferView& transfer,
    const std::string& description, const std::string& date, const std::string& problem,
    const FactionName& faction_name = {}, const std::string& status = {}, const Caption& caption = {}) {
    // The model has no catalog: the screen passes the display-name lookup in (#6086). Without one the identity stays.
    CheckpointLobbyModel result;
    result.can_assign = host && staging;
    // Only the host has something to press: a guest never accepts a saved game.
    result.can_accept = staging && host && transfer.agreed && problem.empty() && status.empty() && !transfer.refusal;
    // #7858: never "Transfer: 0 / 0 bytes". The host shows only the restore state (its own restore is the status line); a guest shows
    // real byte progress while the file arrives and nothing once it is all here (its restore is then the status line).
    result.progress = transfer.agreed ? "Save restored by every player"
        : transfer.restored ? (host ? "Waiting for every player to restore the save" : "Save restored; waiting for the host to start")
        : !host && transfer.total > 0 && transfer.received < transfer.total
            ? "Transfer: " + checkpoint_transfer_megabytes(transfer.received) + " / "
                + (transfer.total < 50000 ? std::string("0.1") : checkpoint_transfer_megabytes(transfer.total)) + " MB"
            : std::string{};
    result.refusal = !problem.empty() ? problem : transfer.refusal ? transfer.refusal->message : std::string{};
    // #7858: a restore in progress is a state of its own, the first row so a long seat list never scrolls it away; only a real
    // refusal reads "Refused".
    if (!status.empty()) result.rows.push_back(status);
    result.rows.push_back("Description: " + (description.empty() ? std::string("unavailable") : description));
    result.rows.push_back("Date: " + (date.empty() ? std::string("unavailable") : date));
    result.rows.push_back("Campaign: " + roster.campaign);
    result.rows.push_back("Saved tick: " + std::to_string(tick));
    // #8890: fewer players than saved humans is allowed: each saved human seat nobody holds is played by the computer from the load.
    const auto vacant = checkpoint_vacant_seats(roster, bindings);
    const auto saved_humans = checkpoint_humans(roster).size();
    if (vacant.empty()) result.rows.push_back("Required humans: " + std::to_string(saved_humans));
    else {
        // The faction the computer plays, the way the seat list below names it (not the raw saved seat id).
        // One short row for the count and one per vacant seat, so the list does not cut the faction off.
        result.rows.push_back("Humans present: " + std::to_string(saved_humans - vacant.size()) + " of " + std::to_string(saved_humans));
        for (const auto& seat : vacant) {
            const auto row = std::find_if(roster.players.begin(), roster.players.end(), [&](const auto& value) { return value.player == seat.player; });
            result.rows.push_back("AI plays " + (row == roster.players.end() ? std::string("unknown faction") : faction_name(row->faction))
                + " (seat " + std::to_string(seat.seat_id.value) + ")");
        }
    }
    for (const auto& seat : roster.seats) {
        const auto player = std::find_if(roster.players.begin(), roster.players.end(),
            [&](const auto& row) { return row.player == seat.player; });
        std::string line = "Seat " + std::to_string(seat.seat_id.value) + " - "
            + (player == roster.players.end() ? std::string("unknown faction")
                : faction_name(player->faction))
            + (seat.kind == sim::SeatKind::human ? " (human" : " (AI/script")
            + (seat.active ? ")" : ", inactive)");
        for (std::size_t i = 0; i < bindings.size() && i < peers.size(); ++i)
            if (bindings[i].seat == seat.seat_id && peers[i] == local) line += " - your assigned seat";
        result.rows.push_back(std::move(line));
    }
    // #7869: the players joining the save are the peers whose binding has no saved seat; each names the faction it plays.
    for (std::size_t i = 0; i < bindings.size() && i < peers.size(); ++i) {
        const auto departed_seat = std::find_if(roster.seats.begin(), roster.seats.end(), [&](const auto& seat) {
            return seat.seat_id == bindings[i].seat && seat.kind == sim::SeatKind::human && !seat.active; });
        if (departed_seat != roster.seats.end()) {
            const auto owner = std::find_if(roster.players.begin(), roster.players.end(),
                [&](const auto& row) { return row.player == departed_seat->player; });
            result.rows.push_back(std::string(peers[i] == local ? "You take back seat " : "A new player takes back seat ")
                + std::to_string(departed_seat->seat_id.value) + (owner == roster.players.end() ? std::string{} : " - " + faction_name(owner->faction))
                + " (its player left before the save)");
            continue;
        }
        if (bindings[i].seat.value != 0 || bindings[i].player == 0) continue;
        const auto player = std::find_if(roster.players.begin(), roster.players.end(),
            [&](const auto& row) { return row.player == bindings[i].player; });
        const auto held = std::any_of(roster.seats.begin(), roster.seats.end(), [&](const auto& seat) {
            return seat.kind == sim::SeatKind::human && seat.player == bindings[i].player; });
        result.rows.push_back(std::string(peers[i] == local ? "You join " : "A new player joins ")
            + (player == roster.players.end() ? std::string("a faction") : faction_name(player->faction))
            + (held ? " (shared with the saved players)" : " (the AI hands over this faction)"));
    }
    result.rows.push_back("Difficulty: " + roster.difficulty);
    if (roster.vote_timeout_seconds) result.rows.push_back("Battle vote timeout: " + std::to_string(roster.vote_timeout_seconds) + " s");
    for (auto& line : auto_resolve_rule_lines(roster.auto_resolve_selection, caption)) result.rows.push_back(std::move(line));
    if (roster.custom) {
        result.rows.push_back("Credits: " + std::to_string(roster.credits));
        result.rows.push_back("Technology: " + std::to_string(roster.starting_tech) + " / " + std::to_string(roster.maximum_tech));
        result.rows.push_back(roster.allow_heroes ? "Heroes: On" : "Heroes: Off");
    }
    if (!result.progress.empty()) result.rows.push_back(result.progress);
    // A cancelled restore is the host's choice (the Cancel restore button), not a refusal of anything the guest did.
    if (result.refusal == "checkpoint transfer: selection_cleared") result.rows.push_back("The host cancelled the restore or changed a seat. Wait for it to apply the saved seats again.");
    else if (!result.refusal.empty()) result.rows.push_back("Refused: " + result.refusal);
    return result;
}
} // namespace eawr::viewer
