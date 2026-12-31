#pragma once
#include "eawr/net/gns_signalling.hpp"
#include "eawr/net/gns_transport.hpp"
#include "eawr/net/tactical_input.hpp"
#include "eawr/net/match_options.hpp"
#include "eawr/net/port_mapping.hpp"
#include "eawr/net/transport.hpp"
#include "eawr/net/setup.hpp"
#include "eawr/net/galactic_lobby.hpp"
#include "eawr/net/lobby_session.hpp"
#include "eawr/net/online_lobby.hpp"
#include "eawr/net/seat_claim.hpp"
#include "eawr/presentation/ui/lan_lobby.hpp"
#include "eawr/presentation/ui/net_perf.hpp"

#include "eawr/platform/live_session.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/skirmish/setup.hpp"
#include <chrono>
#include <memory>
#include <filesystem> // include-guard: keep
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <limits>
#include <algorithm>
#include <deque>
#include <utility>

namespace eawr::presentation::godot_backend {
inline constexpr std::string_view lobby_connections_waiting = "Waiting for all players to connect";
inline constexpr std::string_view lobby_connections_explanation = "Every pair must connect before Start; My connections shows only your own links.";
enum class LanPhase { idle, connecting, handshake, setup, barrier, running, reconnecting, resyncing, ended };
enum class LanReason { none, version, build, identity, refused, timeout, desync, peer_left, cancelled };
[[nodiscard]] inline std::string_view lan_setup_connection_message(std::string_view code) {
    if (code == "EAWR-NET-0305") return "Connection to another player was lost during game setup.";
    if (code == "EAWR-NET-0306") return "Timed out waiting for all players to finish loading the game.";
    return {};
}
[[nodiscard]] inline std::string lan_load_timeout_message(const std::string& names, bool local) {
    if (names.empty()) return "The battle start was not confirmed in time.";
    if (local) return "Your game did not finish loading in time. Players still loading: " + names + ".";
    return "Timed out waiting for " + names + " to finish loading the battle.";
}
[[nodiscard]] inline bool lan_connection_loss(std::string_view code) {
    return code == net::session_errors::stalled || code == net::session_errors::link_closed || code == net::departure_errors::timeout
        || !lan_setup_connection_message(code).empty();
}
enum class LanRecovery { none, waiting, held, catching_up, proving, rejoin_failed, desync, resyncing, recovered, failed };
// One match seat as the in-match roster shows it (names and lobby choices from the room, link state from the session).
// Read-only presentation data published by the session I/O owner; never read back into the simulation.
struct LanRosterSeat {
    sim::tactical::PlayerId player{};
    std::string name, faction;       // empty when the match was not made from a room lobby
    std::uint32_t colour{}, team{};  // lobby choices; team 0 + empty faction mean "not known here"
    bool local{};
    bool departed{};                 // durable: stays set after the seat left, unlike LanView::departure
    std::optional<double> rtt_ms;    // unknown for the local seat and when the transport has no sample yet
    friend bool operator==(const LanRosterSeat&, const LanRosterSeat&) = default;
};
struct LanView {
    LanPhase phase{LanPhase::idle};
    LanReason reason{LanReason::none};
    bool host{}, connected{}, read_only{}, start_enabled{}, accept_enabled{};
    std::uint16_t port{47624};
    std::uint64_t input_delay{3};
    std::string peer_name{"Opponent"}, message, bundle_path, setup_summary;
    // An identity refusal over the game data: the message also names the launcher's choice for players of other editions.
    bool edition_hint{};
    bool mod_review_pending{};
    std::vector<std::uint8_t> host_mod_description;
    std::string setup_difference; // Full local offer/snapshot summary retained beside a failure replay.
    // Guest: the host's newest mod description (a refresh after the room opened, e.g. its content digests finished) and how many
    // refreshes arrived. Display only; never part of the match.
    std::vector<std::uint8_t> host_mod_refresh;
    std::uint64_t host_mod_refreshes{};
    // Guest: the peers the host reported as finished checking its mods (display only; unknown until the host has said).
    std::vector<net::PeerIndex> mod_review_done_peers;
    bool mod_review_state_known{};
    std::optional<std::uint64_t> desync_tick;
    std::optional<std::uint64_t> peer_confirmed_tick;
    std::optional<bool> victory;
    std::optional<net::DepartureOutcome> departure{};
    std::vector<sim::tactical::PlayerId> human_owners{1, 2};
    std::vector<LanRosterSeat> roster; // one row per match seat in peer order; empty before the setup offer is known
    std::uint32_t connected_seats{1};
    net::PeerIndex seat{};
    sim::tactical::PlayerId player{1};
    net::MappingView mapping;
    // Published by the current I/O owner under the view mutex, never queried by UI.
    std::string invitation_code;
    std::chrono::steady_clock::time_point invitation_expires{};
    bool invitation_consumed{};
    std::string remote_endpoint;
    std::optional<net::LinkStats> link_stats;
    // #4043: per remote seat link quality and the lockstep wait ledger for the F3 overlay's network section. Presentation only.
    std::vector<presentation::ui::NetPeerLink> net_peers;
    presentation::ui::NetStallSnapshot net_stall;
    std::uint64_t net_input_delay{}, net_lead_ticks{};
    double net_local_tick_ms{}, net_poll_gap_ms{};
    double net_tick_ms{1000.0 / 30.0}; // one tick at the agreed battle speed
    net::MatchOptions options{};
    bool clock_paused{};
    std::uint64_t session_tick{}, world_tick{}, pause_change_tick{};
    std::optional<sim::SeatId> pause_actor;
    std::string pause_name;
    std::uint64_t options_tick{};
    // #5355: who last changed the shared speed ("You", a lobby name or "Player N") and the session tick it applied at.
    std::optional<sim::SeatId> options_actor;
    std::string options_name;
    std::uint64_t options_change_tick{};
    bool reconnect_enabled{}, rejoin_enabled{};
    bool credential_provider_available{};
    std::string reconnect_unavailable{"Reconnect requires a confidential credential provider."};
    std::string diagnostic_code;
    bool load_cancelled{}; // Leave the battle and show the room's timeout notice in the lobby.
    net::PeerIndex reconnect_seat{};
    std::uint64_t recovery_epoch{};
    LanRecovery recovery{LanRecovery::none};
    std::optional<std::uint64_t> grace_remaining_ms, catch_up_tick;
    std::uint64_t grace_ms{}, progress_timeout_ms{}, hard_cap_ms{}, resync_timeout_ms{};
    bool diagnostic_available{}, diagnostic_saved{}, diagnostic_saved_automatically{};
    std::string reconnect_warning;
    // Curated, secret-free warnings about the online service session and the match length (EAWR-NET-1730..1738).
    std::string service_notice;
    // Hot join, the new person only: what can be played in the running game. Not empty while choose_faction() is waited for.
    // `seat_offer_taken`: the last choice was taken by somebody else meanwhile.
    std::vector<net::SeatOffer> seat_offers;
    std::string seat_campaign{};
    bool seat_offer_taken{};
    bool newcomer{}; // asks to enter a running game: it has no room, so there is no roster to show
    // Online: the least direct route among this seat's open room pairs (relayed beats direct beats unknown), sampled about once
    // a second. Carries no address.
    net::GnsRoute online_route{net::GnsRoute::unknown};
    // Room mesh (online, three or more seats): "<name> left: their connection to <name> failed." for every seat the single-decider
    // agreement removed, oldest first, bounded to eight lines and a short display lifetime.
    std::string mesh_notice;
    // Curated local pair observations, in stable room-slot order. The setup I/O owner publishes these; the screen never
    // reads a transport or an introduction identity. Vacant slots remain visible until a newcomer fills them.
    std::vector<std::string> online_connections;
    std::uint32_t online_capacity{}, online_connected{};
    std::string diagnostic_save_notice, input_feedback;
    std::uint64_t active_adapter_publications{};
};
// The I/O owner's monotonic clock bounds a departure banner independently of simulation progress. Keeping a notice on
// several consecutive frames makes it readable; expired notices cannot be republished from the incident history.
class LanDepartureNotices final {
public:
    static constexpr std::uint64_t display_ms = 10000;
    void push(std::string message, std::uint64_t now_ms) {
        if (lines_.size() == net::max_match_seats - 1) lines_.pop_front();
        lines_.emplace_back(now_ms, std::move(message));
    }
    std::string text(std::uint64_t now_ms) {
        while (!lines_.empty() && now_ms >= lines_.front().first && now_ms - lines_.front().first >= display_ms) lines_.pop_front();
        std::string result;
        for (const auto& line : lines_) result += (result.empty() ? "" : "\n") + line.second;
        return result;
    }
    void clear() { lines_.clear(); }
private:
    std::deque<std::pair<std::uint64_t, std::string>> lines_;
};
// The player a refused newcomer could not reach, by the transport slot the mesh reports, from the roster it last saw.
[[nodiscard]] inline std::string online_refusal_name(const std::vector<net::LobbySeat>& seats, net::PeerIndex other) {
    for (const auto& seat : seats) if (seat.peer == other && !seat.selection.name.empty()) return seat.selection.name;
    return "another player in this room";
}
// The text a refused newcomer sees. `queued` are the frames still waiting on the host stream when the refusal arrived: the
// host's own closed notice wins, then the roster of an admission snapshot among them, then the roster the newcomer already
// holds. The refusal can overtake the admission snapshot, so the newcomer may have no roster of its own yet.
[[nodiscard]] inline std::string online_refusal_text(const std::vector<net::Received>& queued, std::vector<net::LobbySeat> seats,
        net::PeerIndex other, bool relay_configured) {
    for (const auto& raw : queued) {
        if (raw.from != 0) continue;
        auto decoded = net::decode_lobby_frame(raw.frame);
        if (!decoded) continue;
        // The host removes the newcomer with a closed notice (LobbySession::refuse_unreachable); a rejection carries the same text.
        const net::LobbyNotice* notice{};
        if (const auto* closed = std::get_if<net::LobbyClosed>(&decoded.value())) notice = closed;
        else if (const auto* refused = std::get_if<net::LobbyRejected>(&decoded.value())) notice = refused;
        if (notice && notice->reason == net::LobbyReason::pair_unreachable && !notice->message.empty()) return notice->message;
        if (const auto* snapshot = std::get_if<net::LobbySnapshot>(&decoded.value())) seats = snapshot->seats;
    }
    return net::mesh_newcomer_refusal_text(online_refusal_name(seats, other), relay_configured);
}
// The first frame a joiner reads from the host is a lobby frame (kinds 72..79). Anything else is match traffic (rejoin proofs,
// lockstep input): the host has started, and a newcomer has no seat to take (Galactic multiplayer has no rejoin).
inline constexpr const char* lan_match_running_refusal = "This game is already running; rejoin is not available.";
[[nodiscard]] inline bool lan_host_match_running(std::span<const std::uint8_t> frame) {
    return !frame.empty() && (frame.front() < net::lobby_snapshot_kind || frame.front() > net::lobby_rejected_kind);
}
[[nodiscard]] inline bool lan_gameplay_enabled(const LanView& view) {
    return view.phase == LanPhase::running && (view.recovery == LanRecovery::none
        || view.recovery == LanRecovery::waiting || view.recovery == LanRecovery::recovered);
}
// Pair refusals are already broadcast as one host-sequenced chat line. The host's retained notice must not add a second copy.
[[nodiscard]] inline bool lan_notice_in_chat(const net::LobbyNotice& notice, const std::deque<net::LobbyChat>& chat) {
    if (notice.reason != net::LobbyReason::pair_unreachable) return false;
    const auto suffix = " " + net::lobby_diagnostic(notice.reason, "").code;
    return std::any_of(chat.begin(), chat.end(), [&](const auto& line) { return notice.message == line.text + suffix; });
}
[[nodiscard]] inline bool lan_recovery_audio_suppressed(const LanView& view) {
    if (view.phase == LanPhase::ended) return false;
    return view.recovery == LanRecovery::held || view.recovery == LanRecovery::catching_up
        || view.recovery == LanRecovery::proving || view.recovery == LanRecovery::resyncing || view.recovery == LanRecovery::desync;
}
// Presentation lifetime only: paused/held frames and recovery jumps do not count.
class LanRecoveredNotice final {
public:
    bool advance(const LanView& view, double presented_tick, bool paused) {
        if (view.recovery != LanRecovery::recovered) { last_.reset(); elapsed_ = 0; return false; }
        if (publication_ != view.active_adapter_publications || epoch_ != view.recovery_epoch || incident_ != view.desync_tick) {
            last_.reset(); elapsed_ = 0; publication_ = view.active_adapter_publications; epoch_ = view.recovery_epoch; incident_ = view.desync_tick;
        }
        if (last_ && !paused && lan_gameplay_enabled(view)) elapsed_ += std::max(0.0, presented_tick - *last_);
        last_ = presented_tick;
        return elapsed_ >= 10.0 * sim::tactical::logical_frames_per_second;
    }
private:
    std::optional<double> last_;
    double elapsed_{};
    std::uint64_t publication_{}, epoch_{};
    std::optional<std::uint64_t> incident_;
};
[[nodiscard]] std::string lan_incident_message(const LanView& view);
[[nodiscard]] std::string online_pair_message(const net::GnsPairDiagnostic& pair);
[[nodiscard]] std::string online_mesh_failure_text(std::string_view code);
// Online text for a failed campaign Start. The raw message never reaches the player: a known differing part of the
// two players' setups is named in plain words, anything else gets the generic sentence. Empty for other codes and
// for rooms that are not campaign rooms (skirmish keeps the generic online text).
[[nodiscard]] std::string online_start_failure_text(const core::Diagnostic& diagnostic, LanReason reason, bool galactic);
// The campaign Start diagnostic for a room that left starting/committed: the room notice's own reason and message.
[[nodiscard]] core::Diagnostic galactic_start_aborted(const std::optional<net::LobbyNotice>& notice);
// The detail logged beside a failure code: the message of lobby and setup codes, with paths cut and bounded;
// empty for every other code, whose messages may name players or addresses.
[[nodiscard]] std::string failure_log_detail(const core::Diagnostic& diagnostic);
// The same for a refusal the lobby shows (#7533): longer, and also with the message of content and campaign codes.
[[nodiscard]] std::string lobby_refusal_log_detail(const core::Diagnostic& diagnostic);
// Start failures always reach lobby feedback; only OS entropy failure closes the room.
void handle_online_start_failure(const core::Diagnostic& error,
    const std::function<void(const core::Diagnostic&)>& feedback,
    const std::function<void(const core::Diagnostic&)>& end_room);
// Online notices use curated text only; service diagnostics may contain implementation details.
[[nodiscard]] inline std::string online_lease_notice(const std::optional<net::GnsSessionLease>& lease,
        std::chrono::steady_clock::time_point now, std::string_view failure = {}) {
    using namespace std::chrono;
    if (!failure.empty() || (lease && lease->ends <= now)) {
        const bool maximum = failure == "EAWR-NET-1730" || (failure.empty() && lease && !lease->renewable);
        return std::string("The online service session has ended. A direct connection keeps playing; a relayed connection reaches its separate credential time limit.\n")
            + (maximum ? "EAWR-NET-1730" : "EAWR-NET-1731");
    }
    if (!lease) return {};
    const auto minutes_left = static_cast<long long>(ceil<minutes>(lease->ends - now).count());
    if (!lease->renewable) {
        if (minutes_left > 15) return {};
        return "The online service session reaches its maximum length in " + std::to_string(minutes_left)
            + " min. The relayed connection has a separate credential time limit.\nEAWR-NET-1730";
    }
    if (lease->last_refusal == "EAWR-NET-1733")
        return "Renewing the online service session failed. Retries are limited; the service session ends in "
            + std::to_string(minutes_left) + " min unless renewed. Relay credentials have a separate time limit.\nEAWR-NET-1733";
    if (minutes_left > 2) return {};
    return "The online service session is about to end. Renewal does not extend the relayed connection's credential time limit.\nEAWR-NET-1735";
}
[[nodiscard]] inline bool online_credentials_expired(const std::optional<net::GnsTurnCredentials>& turn,
        std::chrono::steady_clock::time_point paired_at, std::chrono::steady_clock::time_point now) {
    return turn && !turn->uri.empty() && turn->lifetime.count() > 0 && now >= paired_at + turn->lifetime;
}
[[nodiscard]] inline bool online_relay_allocation_ended(LanReason reason, const std::optional<net::GnsTurnCredentials>& turn,
        std::chrono::steady_clock::time_point paired_at, std::chrono::steady_clock::time_point now) {
    return reason == LanReason::peer_left && online_credentials_expired(turn, paired_at, now);
}
[[nodiscard]] inline std::string online_credential_notice(const std::optional<net::GnsTurnCredentials>& turn,
        std::chrono::steady_clock::time_point paired_at, std::chrono::steady_clock::time_point now) {
    using namespace std::chrono;
    if (!turn || turn->uri.empty() || turn->lifetime.count() <= 0) return {};
    const auto end = paired_at + turn->lifetime;
    if (now >= end) return "The relayed connection has reached its credential time limit. A direct connection keeps playing.\nEAWR-NET-1736";
    const auto left = ceil<minutes>(end - now).count();
    if (left > 15) return {};
    return std::string(left <= 2 ? "The relayed connection is about to reach its time limit in " : "The relayed connection reaches its time limit in ")
        + std::to_string(left) + " min. Renewal cannot extend it. A direct connection keeps playing.\nEAWR-NET-1736";
}
[[nodiscard]] inline std::string match_length_notice(std::uint64_t completed_tick, std::uint64_t final_tick) {
    constexpr std::uint64_t warn_ticks = 15ULL * 60ULL * sim::tactical::logical_frames_per_second;
    if (final_tick == 0 || completed_tick >= final_tick || final_tick - completed_tick > warn_ticks) return {};
    constexpr std::uint64_t per_minute = 60ULL * sim::tactical::logical_frames_per_second;
    const auto minutes = (final_tick - completed_tick + per_minute - 1) / per_minute;
    return "This match reaches the maximum match length in " + std::to_string(minutes) + " min and then ends.\nEAWR-NET-1738";
}
[[nodiscard]] inline bool lan_reconnect_disabled_notice(const LanView& view) {
    return (view.phase == LanPhase::setup || view.phase == LanPhase::connecting)
        && view.credential_provider_available && !view.reconnect_enabled;
}
[[nodiscard]] inline std::uint32_t lan_lobby_ping(const std::optional<net::LinkStats>& stats) {
    if (!stats || stats->sample_count == 0) return 0; // Lobby model's unknown sentinel.
    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(stats->smoothed_rtt).count();
    return static_cast<std::uint32_t>(std::clamp<std::int64_t>(milliseconds, 1, std::numeric_limits<std::uint32_t>::max()));
}
inline void apply_lan_lobby_ping(std::vector<presentation::ui::LobbyGame>& games, const LanView& view) {
    if (!view.connected || view.remote_endpoint.empty()) return;
    for (auto& game : games)
        if (game.address == view.remote_endpoint) game.ping_ms = lan_lobby_ping(view.link_stats);
}
// Before admission (or after a terminal failure), leaving must not await a sim tick.
[[nodiscard]] inline bool lan_can_abort(const LanView& view) {
    return view.phase != LanPhase::running || !lan_gameplay_enabled(view);
}
[[nodiscard]] inline bool lan_escape_aborts(const LanView& view) {
    return lan_can_abort(view) && !view.victory.has_value();
}
[[nodiscard]] inline bool live_begin_barrier(bool multiplayer) { return !multiplayer; }
// Driver setup seam for GC multiplayer and future battle-map kinds (BF-6).
// The first kind keeps the existing skirmish options and ABI.
using MatchSetup = skirmish::FixtureOptions;
// LAN staging application options are bounded, canonical, and validated against loaded maps.
[[nodiscard]] core::Result<net::LobbyGame> encode_lan_lobby_game(const MatchSetup&, std::uint64_t input_delay = 3);
[[nodiscard]] core::Result<MatchSetup> decode_lan_lobby_game(const net::LobbySnapshot&, std::uint64_t* input_delay = nullptr);
[[nodiscard]] net::LobbyReason lan_lobby_reason(const core::Diagnostic&);
[[nodiscard]] std::string lan_admission_name(const net::LobbySnapshot&, net::PeerIndex);
using LanLobbyBuilder = std::function<core::Result<sim::tactical::TacticalSetup>(const MatchSetup&)>;
class GalacticLobbyBackend;
struct GalacticLaunch;
// GCMP-07 (#4363): a Galactic Conquest room that reached its Start phase. This is the seam to the galactic lockstep
// driver (GCMP-03): the room holds the frozen revision and the tick-zero barrier is still open; the driver binds the
// desync monitor, accepts the offer on guests and takes the committed result. No tactical setup exists for it.
struct GalacticLobbyStart {
    net::GalacticLobbyOptions options;           // the agreed options of the frozen revision
    std::shared_ptr<net::LobbySession> room;
    std::shared_ptr<GalacticLobbyBackend> backend; // holds the session each peer derived at tick zero
};
struct LanLobbyState {
    net::LobbySnapshot snapshot;
    std::deque<net::LobbyChat> chat;
    std::optional<net::LobbyNotice> notice;
    std::string ready_reason, start_reason;
    bool connections_pending{};
    bool preparing{}, local_ready{}, ready_enabled{}, start_enabled{}, identity_pending{};
    // #6045: a Galactic Conquest campaign is being derived on a worker thread. `start_preparing` is the host's pending Start
    // (the screen offers Cancel and the room is locked); `prepare_status` is the line the player reads, for the host and for
    // a guest preparing its own copy. Empty when nothing is being prepared. It changes once per minute.
    bool start_preparing{};
    std::string prepare_status;
    // This guest has restored the host's saved game: it has nothing to accept and waits for the host's Start.
    bool saved_game_restored{};
    // Campaign rooms: each player's check of the host's mods, in seat order (the host is always done). `known` is false on a guest
    // until the host has reported, so nothing is claimed that is not known.
    // `prompt_open` (host only, #9009): that player's check found a difference and waits for the player's own answer.
    struct ModCheck { net::PeerIndex peer{}; bool done{}; bool prompt_open{}; };
    std::vector<ModCheck> mod_checks;
    bool mod_checks_known{};
};
// Setup calls belong to the Godot main thread. driver() transfers transport ownership
// between polls to the simulation thread; thereafter only view() is read by the UI.
// Replaceable delivery policy; production LAN trusts its admitted plaintext streams.
// Credentials stay outside setup, simulation, replay and presentation data.
using LanCredentialProvider = std::function<core::Result<net::ReconnectTokens>(const net::SetupOffer&)>;
// What the lobby's builder keeps from its own preparation for the battle started from this match. Opaque to the transport,
// which only drops it when the room is left.
class LanBattlePreparation {
public:
    virtual ~LanBattlePreparation() = default;
    virtual void drop() noexcept = 0;
};
class LanMatch {
public:
    virtual ~LanMatch() = default;
    // Set with the lobby's builder, on the same thread.
    void keep_battle_preparation(std::shared_ptr<LanBattlePreparation> value) { battle_preparation_ = std::move(value); }
    [[nodiscard]] const std::shared_ptr<LanBattlePreparation>& battle_preparation() const noexcept { return battle_preparation_; }
private:
    std::shared_ptr<LanBattlePreparation> battle_preparation_;
public:
    // Set before Host/Join; invoked on the current I/O owner, including the live worker.
    virtual void set_diagnostic_logger(std::function<void(std::string_view)>) {}
    // Names from the mounted catalog, used to resolve offered faction IDs.
    virtual void configure_factions(std::vector<std::string>) {}
    // Opt-in for the staging screen. The legacy setup screen keeps its existing path.
    virtual bool lobby_enabled() const { return false; }
    virtual void configure_lobby(std::string, std::uint32_t, std::vector<skirmish::SetupMap>, LanLobbyBuilder) {}
    // #10946: decodes a pending entry of the configured map list before the room reads its teams.
    virtual void configure_map_resolver(std::shared_ptr<skirmish::SetupMapResolver>) {}
    // AB-45: this player's "abilities default to autofire" preference, agreed through its room seat.
    virtual void set_lobby_autofire(bool) {}
    virtual void configure_skirmish_content(std::function<core::Result<core::PreparedContentIdentity>()>) {}
    virtual bool lobby_select(net::LobbySelection) { return false; }
    virtual bool lobby_assign(net::PeerIndex, net::LobbySelection) { return false; }
    virtual bool lobby_game(const MatchSetup&) { return false; }
    virtual bool lobby_ready(bool) { return false; }
    virtual bool lobby_chat(std::string) { return false; }
    virtual bool lobby_kick(net::PeerIndex) { return false; }
    virtual void lobby_leave() {}
    virtual std::optional<LanLobbyState> lobby_state() const { return {}; }
    virtual void accept_mod_review() {}
    // Guest, during its mod review: whether the "Mods differ" prompt is on screen, so the host can say what it waits for (#9009).
    // Call it as often as wanted; only a change is sent.
    virtual void report_mod_prompt(bool /*open*/) {}
    // Host, nonblocking: the mod description changed after the room was opened (its content digests finished). Guests compare it
    // when they can. Returns false when this match cannot send it. Never delays Start or any join.
    virtual bool refresh_host_mod_description(std::vector<std::uint8_t>) { return false; }
    // Host: the room opened before its mod digests were ready, so a refresh is still owed to the guests. While it is owed,
    // Start stays off with a reason, so a match never starts with a mod list the guests have not been given to check. A
    // successful refresh (or an explicit false here) clears it.
    virtual void expect_host_mod_refresh(bool) {}
    // #8914: what the host's digests are doing while that refresh is owed ("N of M mod files checked."); the Start banner shows it.
    // Empty clears it.
    virtual void set_host_mod_refresh_status(std::string) {}
    // GCMP-07 (#4363): Galactic Conquest mode. The host owns the mode, and it holds for the room's lifetime: set_galactic_game
    // right after host() (which discards any earlier room) and before the first pump opens the room in GC mode. The options
    // travel in LobbyGame::options, so every peer reads the same mode from the same revision; a room that never gets it is a
    // skirmish room, byte for byte as before. Every peer calls configure_galactic with its own installed content before
    // host()/join(); a GC room is refused without it.
    virtual void configure_galactic(std::shared_ptr<GalacticLobbyBackend>) {}
    virtual bool set_galactic_game(net::GalacticLobbyOptions) { return false; }
    virtual bool lobby_galactic_game(const net::GalacticLobbyOptions&) { return false; }
    // Host atomically configures campaign rows and saved-faction assignments; existing lobby wire only.
    virtual bool lobby_galactic_checkpoint(const net::GalacticLobbyOptions&, const std::vector<net::SetupSeat>&) { return false; }
    // Whether the live room is in GC mode, and the Start seam once it froze (host after Start, guests when the host started).
    virtual bool galactic_room() const { return false; }
    virtual std::optional<GalacticLobbyStart> galactic_start() const { return {}; }
    // Host: stop waiting for the pending campaign preparation (#6045). The derivation itself cannot be interrupted; it runs
    // on and its result is kept for a Start with unchanged choices.
    virtual void cancel_galactic_start() {}
    // Host, before Start: whether people outside the room may ask to join the campaign once it runs (the host still accepts each one).
    // Host-local, off by default; nobody else is told.
    virtual void set_joining_after_start(bool) {}
    [[nodiscard]] virtual bool joining_after_start() const { return false; }
    [[nodiscard]] virtual bool offers_joining_after_start() const { return false; }
    // Hot join, the new person: the faction to ask the host for, one of view().seat_offers. False when nothing is waited for or it is not one.
    virtual bool choose_faction(std::uint32_t /*faction*/) { return false; }
    // Host, before Start: both routes use the display name. LAN discovery also needs the game and port.
    virtual void set_running_presence(const presentation::ui::LobbyPresence&) {}
    // Available once the local tick-zero barrier and host commitment both complete. Taken once.
    virtual std::shared_ptr<GalacticLaunch> take_galactic_launch() { return {}; }
    // Stable transport seat order; shared entries control the same faction owner.
    // Call before Host/Join. A joining client only selects the advertised count;
    // its authoritative owner comes from the host's validated offer.
    virtual void configure_seats(std::vector<sim::tactical::PlayerId>) {}
    virtual void configure_staging_capacity(bool) {}
    virtual void host(std::uint16_t port) = 0;
    virtual void set_recovery_policy(net::SetupRecoveryPolicy, LanCredentialProvider = {}) {}
    virtual bool rejoin() { return false; }
    // Local sink only. Available after a diagnostic bundle has been captured.
    virtual bool save_diagnostic_details() { return false; }
    virtual void acknowledge_recovery() {}
    virtual void acknowledge_input_feedback() {}
    // This seat's console commands the match or the battle refused since the last call (reason text), for its console.
    virtual std::vector<std::string> take_console_refusals() { return {}; }
    virtual void set_discard_observer(std::function<void(std::uint64_t)>) {}
    // Applies only to the next host() call. Default off; joining never maps a port.
    virtual void set_port_mapping(bool) {}
    // Test seam: shortens the LAN link timeout and the campaign setup timeout (production: 180 s each) so a test can
    // make a slow load outlast both. Set before host() or join().
    virtual void set_timeouts_for_test(std::chrono::milliseconds /*link*/, std::chrono::milliseconds /*setup*/) {}
    // Set before online host(): password rooms must never mint a public alias.
    virtual void set_public_invitation(bool) {}
    virtual void join(std::string endpoint) = 0;
    // Online: the directory admission (reserved slot and member capability) of a room whose signalling scope is open.
    // The room source's directory connection must stay alive until the match attaches. Other matches join by room name.
    virtual void join_admitted(net::OnlineRoomAdmission admission) { join(std::move(admission.room)); }
    virtual void cancel() = 0;
    // Reserve an abort atomically against runtime admission. Release resources only
    // after the driver has been joined; terminal diagnostics survive that release.
    virtual bool request_abort() = 0;
    virtual void complete_abort() = 0;
    virtual void pump_setup(const MatchSetup& selected) = 0;
    virtual void accept() = 0;
    virtual void start(const MatchSetup& selected) = 0;
    virtual std::optional<MatchSetup> take_start() = 0;
    virtual std::optional<MatchSetup> offered_setup() const = 0;
    virtual LanView view() const = 0;
    virtual sim::tactical::PlayerId local_player() const = 0;
    virtual platform::LiveStepDriver driver(const sim::tactical::TacticalSetup& setup) = 0;
    // TP-MP01: clock controls wait for canonical future session-tick admission.
    virtual bool request_speed(std::uint32_t) { return false; }
    virtual bool request_pause(bool) { return false; }
    // Only after the live worker is joined, like TacticalFeed::record().
    virtual core::Result<std::vector<std::uint8_t>> record_pause_replay() const {
        core::Diagnostic error; error.code = "EAWR-NET-1400"; error.message = "No multiplayer session recording.";
        return core::Result<std::vector<std::uint8_t>>::failure(std::move(error));
    }
    virtual void set_submission_observer(std::function<void(std::uint64_t, std::uint64_t)>) {}
    virtual void set_input_epoch_provider(std::function<std::optional<std::uint64_t>()>) {}
    // Acceptance-only event timing; never enters the lockstep wire or replay.
    virtual void note_input(std::uint64_t, std::uint64_t, std::uint64_t) {}
    virtual void note_native_input(std::uint64_t, std::uint64_t) {}
    virtual void note_issue(std::uint64_t, std::uint64_t) {}
};
// Every battle intent (world, ability and economy) passes the same live gate.
class LanCommandSink final : public presentation::ui::CommandSink {
public:
    LanCommandSink(presentation::ui::CommandSink& sink, std::shared_ptr<LanMatch> match,
        std::function<void(const core::Diagnostic&)> feedback = {})
        : sink_(sink), match_(std::move(match)), feedback_(std::move(feedback)) {}
    core::Result<void> issue(const presentation::ui::TacticalIntent& intent) override {
        if (!lan_gameplay_enabled(match_->view())) {
            core::Diagnostic error; error.code = "EAWR-NET-1800";
            error.message = "Gameplay input is unavailable until synchronization completes.";
            if (feedback_) feedback_(error);
            return core::Result<void>::failure(std::move(error));
        }
        // Clear the previous notice before issue: a concurrent drain may publish
        // a new cancellation notice as soon as the scheduler accepts this input.
        match_->acknowledge_input_feedback();
        return sink_.issue(intent);
    }
private:
    presentation::ui::CommandSink& sink_;
    std::shared_ptr<LanMatch> match_;
    std::function<void(const core::Diagnostic&)> feedback_;
};
// Main-thread exit seam, also exercised by the engine-free viewer contracts.
// `stop` ends whichever live source the caller owns: a standalone LiveSession or a borrowed tactical feed.
[[nodiscard]] inline bool try_abort_lan(LanMatch& match, const std::function<void()>& stop) {
    if (!match.request_abort()) return false;
    if (stop) stop();
    match.complete_abort();
    return true;
}
[[nodiscard]] inline bool try_abort_lan(LanMatch& match, platform::LiveSession* session) {
    return try_abort_lan(match, std::function<void()>([session] { if (session) session->stop(); }));
}
[[nodiscard]] std::shared_ptr<LanMatch> make_lan_match(std::filesystem::path diagnostic_root = {}, std::uint64_t input_delay = 3,
    bool smoke_progress = false, std::filesystem::path trace = {});
// After live drivers stop, settle remaining bounded drains before unloading the
// viewer extension. Ordinary match/UI cleanup never waits for these workers.
void shutdown_lan_drains();
// Explicit GPU presentation fixture; never selected by the production Host/Join controls.
[[nodiscard]] std::shared_ptr<LanMatch> make_fake_lan_match(std::string_view state);
[[nodiscard]] std::string lan_message(const LanView& view);
// SHF-04: whether a refusal message names a match identity part made from the game data (anything but the build), the
// part that differs between Steam's files as installed and the disc or GOG files.
[[nodiscard]] bool lan_identity_names_game_data(std::string_view message);
} // namespace eawr::presentation::godot_backend
