#pragma once
#include "eawr/net/desync_monitor.hpp"
#include "eawr/net/lockstep_session.hpp"
#include "eawr/net/match_chat_hub.hpp"
#include "eawr/net/galactic_join.hpp"
#include "eawr/net/galactic_recovery.hpp"
#include "eawr/net/galactic_clock_policy.hpp"
#include "eawr/net/transport.hpp"
#include "eawr/presentation/ui/net_perf.hpp"

#include <chrono>
#include <functional>
#include <filesystem>
#include <cstdint>
#include <memory>
#include <optional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// GCMP-03 (#4359): the galactic counterpart of the tactical LanMatch driver. It owns the lockstep core of one LAN
// galaxy match (the galaxy adapter, the desync monitor and the LockstepSession over an established transport) and
// plugs into LiveGameSession::Options::step_driver. The setup offer, lobby and viewer screens belong to GCMP-07/08
// (#3768); this driver starts from an already agreed roster, so a 2-peer match can run headless.
namespace eawr::net { class LobbyResult; class DesyncMonitor; class GalacticSessionAdapter; }
namespace eawr::campaign { class GameSession; struct GameTick; }
namespace eawr::platform { class LiveGameStepDriver; }

namespace eawr::presentation::godot_backend {

// connecting: transport or tick-zero agreement not complete. waiting_for_peer: the frontier has waited on a peer longer
// than the notice delay (MP-33: a message, never a pause). running: ticks flow. departed: another human seat left by an
// agreed departure and the match continues. ended: finished, left, lost or desynchronized (see reason).
enum class GalacticLanPhase { connecting, waiting_for_peer, running, departed, ended };
enum class GalacticLanReason { none, completed, local_left, link_lost, stalled, desync, failed, removed };

// Hot join PR A: the dropped player's own return, as the Rejoin entry and its progress screen read it. Presentation only: nothing
// here reaches the simulation, a hash, a save or the wire. `none` outside a rejoin; `waiting` = the player pressed Rejoin and the
// match is reconnecting to the others; the rest follow the recovery service (docs/galactic-mp-recovery.md).
enum class GalacticLanRejoinStage : std::uint8_t { none, waiting, requesting, receiving, restoring, catching_up, syncing };
struct GalacticLanRejoin {
    bool offered{};               // the player lost the connection and may press Rejoin now (base available)
    bool can_continue_alone{};    // the guest of a match that is down to two lost the host: continue_alone() works now
    std::uint32_t holder{};       // who keeps the campaign then (the host is 0)
    bool host_waits{};            // that guest's match still waits too: the online host holds the game for up to galactic_lan_drop_wait
    std::string unavailable;      // why a lost connection offers no Rejoin: two_player | divergent | quarantined | seat_released | no_base (empty: n/a)
    GalacticLanRejoinStage stage{};
    bool retrying{};              // online: an attempt failed for the network; the match keeps trying while the room holds the seat
    std::uint32_t source{};       // transport peer the match asks for the agreed base
    std::uint64_t received_bytes{}, total_bytes{};   // the base transfer
    std::uint64_t restore_step{}, restore_steps{};   // the private restore, when the transfer reports it (0: not reported)
    std::uint64_t base_tick{}, fence_tick{};         // age of the base and the agreed tick the catch-up ends at (0: not known yet)
    std::uint64_t elapsed_ms{};   // since this rejoin began (the Rejoin press or the first automatic attempt)
    std::uint64_t synced_count{}; // rejoins completed in this match, the agreed tick the last one ended at and how long it took
    std::uint64_t synced_tick{}, synced_elapsed_ms{};
};

// #11147: one remote player still in the match, as the disconnect dialog shows them.
struct GalacticLanPeerWait {
    net::PeerIndex peer{};
    bool waited{};             // the shared clock waits for this player
    bool lost{};               // no link to them (in an online room: nobody else reaches them either)
    std::uint64_t silent_ms{}; // since anything was last heard from a waited or lost player (0 for the others)
    std::uint64_t lost_ms{};   // since a lost player's loss was seen
    bool down{};               // this seat has no open link to them (lost, or only this seat's pair is broken)
    bool can_kick{};           // the host may remove this waited or lost player now (remove_player)
    friend bool operator==(const GalacticLanPeerWait&, const GalacticLanPeerWait&) = default;
};
// #11147: the facts of the disconnect dialog. Presentation only: nothing here reaches the simulation, a hash or a save.
struct GalacticLanDisconnect {
    std::uint64_t waited_ms{}; // how long the match has stood still (0: it runs)
    std::vector<GalacticLanPeerWait> peers;    // every remote player still in the match
    std::optional<std::uint64_t> remaining_ms; // until the match goes on without the lost players (online room)
    bool can_keep_open{};                      // keep_seats_open() works now: some player is reached by nobody
    bool keeping_open{};                       // somebody chose it: the players are agreeing
    bool removing{};                           // the host is removing a player: the players are agreeing
};

// Hot join C3: a person outside the match whom the host accepted for a seat that a human left, or for a row of the table that nobody
// has played in yet (open_seat).
struct GalacticLanNewcomer {
    sim::SeatId seat{};
    std::string identity;          // the relay identity of the claim
    std::string name;
    std::uint32_t colour_index{};
    std::string build;             // must be the match's own build
    std::string content;           // net::galactic_content_id of the match, as the claim names it
    sim::galactic::PlayerId player{}; // the faction, for a vacant row only; on a seat that was left it stays zero
};
// `none`: every player agreed and keeps the seat for this person, so the room may give `room_slot` to the new identity now. The
// match hands the seat over when the room shows that identity there; until then nothing has changed for the seat's former player.
struct GalacticLanSeatAnswer { net::GalacticSeatRefusal refusal{}; sim::SeatId seat{}; net::PeerIndex room_slot{}; };
// asking: the players agree. confirming: they keep the seat, the room decides. connecting: the seat is handed over, the new person
// has no keys yet. loading: it builds its game. waiting_battle: it may not come in while a battle runs. returning: the current state is
// on its way. joined and failed stay.
enum class GalacticLanEntryStage : std::uint8_t { none, asking, confirming, connecting, loading, waiting_battle, returning, joined, failed };
struct GalacticLanEntryView {
    GalacticLanEntryStage stage{};
    sim::SeatId seat{};
    std::string name, refusal; // refusal: galactic_seat_refusal_reason of a failed entry
    std::uint64_t elapsed_ms{};
};
struct GalacticLanJoined {
    sim::SeatId seat{}; std::string name; std::uint32_t colour_index{};
    net::PeerIndex peer{};               // the row of the seat table
    sim::galactic::PlayerId player{};    // the faction, when the person came to a row nobody had played in; zero on a seat that was left
};

enum class GalacticLanClockRequest : std::uint8_t { pause, speed };
struct GalacticLanClockRefusal {
    sim::SeatId seat{};
    std::uint64_t completed_tick{};
    GalacticLanClockRequest request{};
};
struct GalacticLanView {
    GalacticLanPhase phase{GalacticLanPhase::connecting};
    GalacticLanReason reason{GalacticLanReason::none};
    std::uint64_t completed_tick{};
    std::vector<net::PeerIndex> waiting_for;   // peers the frontier waits on (phase waiting_for_peer)
    std::vector<sim::SeatId> departed;         // seats with an agreed departure, in agreement order
    // #8889: why they went, for the notice. A seat in neither list left for a reason the match did not record (a rebuilt
    // roster after a recovery) and gets the plain wording. quit = the player left on purpose (SeatLeave); lost = a closed
    // link, a silent peer, a departure that timed out or a lost pair.
    std::vector<sim::SeatId> departed_quit, departed_lost;
    std::string diagnostic_code, message;
    std::vector<GalacticLanClockRefusal> clock_refusals; // Latest refusal per seat and request; UI frames may skip ticks.
    std::optional<net::GalacticRecoveryAnchor> recovery_anchor;
    std::string recovery_refusal;
    GalacticLanRejoin rejoin;
    GalacticLanDisconnect disconnect;
    // #11147: seats whose player the host removed, in the order this peer heard of them; they may not come back.
    std::vector<sim::SeatId> removed_by_host;
    // Hot join C3. The host: the seats a new person can have now, and the entry that runs or was the last. Everybody: the last new
    // person on each seat (newest at the back) and how many joined. The new person: still on the way in, or why that ended.
    std::vector<sim::SeatId> free_seats;
    std::vector<sim::galactic::PlayerId> free_seat_factions; // of each of them
    std::vector<sim::SeatId> vacant_seats; // the host: rows of the table that nobody has played in; a new person takes one with a faction
    // Hot join A3, the host: the factions a human plays now that take one more person beside them, without those a free seat already
    // belongs to; how many such persons the room and the table have a place for; and, while no row is vacant, the slot for open_seat.
    std::vector<sim::galactic::PlayerId> shared_factions;
    // Hot join A4, the host: the factions the computer plays that a new person can take over, on the same places as the shared ones.
    std::vector<sim::galactic::PlayerId> computer_factions;
    std::uint32_t shared_places{};
    std::optional<std::uint32_t> spare_slot;
    GalacticLanEntryView entry;                 // the latest one
    std::vector<GalacticLanEntryView> entries;  // the latest on each seat, in the order the host said yes; several can run
    std::vector<GalacticLanJoined> newcomers;
    std::uint64_t newcomers_joined{};
    bool entering{};
    std::string entry_failed;
    bool may_remove{};     // this peer is the host of an online room of three or more: remove_player works
    bool split{};          // this player continued alone: the campaign is separate from the other player's for good
    bool recovery_ended{}; // The match ended because recovery quarantined this peer (the refusal is why), not a plain quit.
    bool clock_paused{}; // Current agreed player pause, excluding the child-owned strategic hold.
    std::uint64_t clock_change_tick{};
    sim::SeatId clock_actor{};
    std::string clock_action; // Last executed pause/resume/speed event; presentation only.
    // Network diagnostics for the F3 overlay and the 5 s summary line (same shapes as the skirmish LanView); never
    // read by the simulation.
    std::uint32_t net_seat{};
    std::vector<presentation::ui::NetPeerLink> net_peers; // per remote peer: RTT, jitter, loss
    presentation::ui::NetStallSnapshot net_stall;          // lockstep waits, short ones included
    std::uint64_t net_input_delay{}, net_lead_ticks{};
    double net_local_tick_ms{};
    double net_poll_gap_ms{};
    double net_tick_ms{1000.0 / 30.0}; // one session tick at the agreed galaxy or battle speed
};
// #5355: a Q24 speed factor as the players read it ("2x", "0.5x", "1.25x"); presentation only.
[[nodiscard]] inline std::string speed_factor_text(const std::int64_t raw) {
    constexpr std::int64_t scale = std::int64_t{1} << 24;
    if (raw <= 0) return "0x";
    const auto hundredths = (raw * 100 + scale / 2) / scale;
    std::string text = std::to_string(hundredths / 100);
    if (const auto fraction = hundredths % 100; fraction != 0) {
        text += '.';
        text += static_cast<char>('0' + fraction / 10);
        if (fraction % 10 != 0) text += static_cast<char>('0' + fraction % 10);
    }
    return text + "x";
}
// The clock notice's words for an executed speed event (subject 0 strategic, 1 tactical; value the Q24 factor).
[[nodiscard]] inline std::string speed_action_text(const bool tactical, const std::int64_t raw) {
    return std::string("set the ") + (tactical ? "battle" : "galactic") + " speed to " + speed_factor_text(raw);
}
// Gameplay input is accepted while the match is on (a wait is only a message).
[[nodiscard]] inline bool galactic_lan_gameplay_enabled(const GalacticLanView& view) {
    return view.phase == GalacticLanPhase::running || view.phase == GalacticLanPhase::waiting_for_peer
        || view.phase == GalacticLanPhase::departed;
}

// #11147: a peer silent this long counts as dropped even while its link still reads open.
inline constexpr std::uint64_t galactic_lan_silent_ms = 30'000;
// #11147 (owner 12-21): how long the disconnect dialog offers its choice before the match goes on by itself.
inline constexpr std::chrono::seconds galactic_lan_drop_wait{60};

// #11147, #11358: the pair-loss options of an online room, from the hooks the lobby filled in. A galactic match gives
// a missing player up 55 s after the loss, removes the seat when the 60 s window ends (the disconnect dialog's countdown) or at
// once when a player chooses to keep the seat open, and leaves the room's seat for their Rejoin. Skirmish goes on waiting for
// the room, as before.
// While only two are left, from the start or later (#11439), the host alone decides: it waits as long, then plays on, and keeps the campaign.
[[nodiscard]] inline net::MeshIncidentOptions online_room_mesh(net::MeshIncidentOptions mesh, const bool galactic) {
    if (galactic) {
        // The window is the repair grace and the agreement's 10 s decision window; the seat is given up 5 s before its end.
        mesh.repair_grace = galactic_lan_drop_wait - std::chrono::seconds{10};
        mesh.drop_after = galactic_lan_drop_wait - std::chrono::seconds{5};
        mesh.host_decides_pair = true;
    }
    return mesh;
}

// Hot join C3: what a new person needs of the online room. Empty on a LAN: nobody new can join there yet.
struct GalacticLanRoom {
    std::vector<net::PeerIndex> slots; // the room slot of each match peer
    std::uint32_t size{};              // slots of the room
    std::function<std::string(net::PeerIndex)> identity; // of a match peer; empty for a seat without a person
    // Whom the relay itself shows on that seat now. Identities are fresh for every claim, so the new person's name there is the
    // relay's yes to exactly that claim and slot, also when its answer to the host was lost.
    std::function<std::string(net::PeerIndex)> occupant;
    // The pair with row.peer (a match peer) belongs to row.identity from now on, with row.key and row.epoch.
    std::function<core::Result<void>(const net::GalacticSeatHandover& row)> hand_over;
};
// This match is a new person's own: it starts stopped, on `initial_checkpoint`, and gets the current state from the host.
struct GalacticLanEntry {
    std::uint64_t epoch{};
    net::RecoveryDigest lineage{};
    std::vector<sim::SeatId> away; // seats without a player when the entry was written
    sim::galactic::PlayerId player{}; // GalacticSeatRow::player of the own row
};

struct GalacticLanOptions {
    net::GalacticClockPolicy clock_policy{net::GalacticClockPolicy::limited};
    // One entry per transport peer, in peer-index order; may_submit false makes a peer an observer.
    std::vector<net::PeerSeat> seats;
    std::uint64_t input_delay{3};
    // Standalone driver only: production configures the session before lobby setup.
    // Recovery carries the agreed delay; a pending transition refuses a frontier.
    bool adaptive_timing{};
    // Standalone driver only, as above: the room mesh of three or more peers (the lobby configures it in production).
    std::optional<net::MeshIncidentOptions> mesh;
    // Replaces the transport's measured round trip for the host's delay policy (qualification and tests); empty reads
    // MessageTransport::link_stats. Diagnostics and timing only.
    std::function<std::optional<std::uint64_t>(net::PeerIndex)> adaptive_rtt_ms;
    std::uint64_t final_tick_count{sim::galactic::galactic_max_ticks};
    std::uint64_t exchange_every{net::default_hash_exchange_every}; // hash period, completed ticks
    bool deferred_compare{net::default_deferred_compare}; // code-only; tests may pin the barrier path
    std::uint64_t completeness_timeout_ms{30'000};
    std::uint64_t waiting_notice_ms{3000};     // MP-33: show "waiting for <peer>" after this long
    // Immutable PR2 transfer bytes, retained only after all-peer restore agreement.
    // New games capture once inside the pre-handover loading barrier at tick zero.
    std::shared_ptr<const std::vector<std::uint8_t>> initial_checkpoint;
    std::size_t recovery_log_bytes{8U * 1024U * 1024U};
    std::string initial_recovery_refusal;
    std::optional<net::SetupOffer> recovery_offer;
    net::GalacticRecoveryWorker::Restore recovery_restore;
    // I/O-owner callback: provisioned authenticated replacement streams only.
    std::function<core::Result<void>()> repair_recovery_links;
    // Hot join PR E: begin a new repair attempt under the armed credentials (a second drop, a press of Rejoin, a cycle while a
    // link stays down), and read why the room refused the latest reattachment (EAWR-NET number, 0 none). Empty on a LAN.
    std::function<core::Result<void>()> restart_recovery_repair;
    std::function<unsigned()> recovery_repair_refusal;
    // Over the relay: the room has released this peer's seat, so no repair attempt is made on its behalf any more.
    std::function<bool(net::PeerIndex)> recovery_peer_released;
    // Over the relay: the room reports this peer's player attached now.
    std::function<bool(net::PeerIndex)> recovery_peer_attached;
    // #11147: the host of an online room only: the room denies this peer's identity from now on (room_kick). Empty: this
    // peer cannot remove players (a guest, a LAN match). A match of two players offers it to nobody.
    std::function<void(net::PeerIndex)> kick_seat;
    // How long one repair attempt lasts before the next starts, and how long after a loss attempts go on. After that a new
    // stretch starts when the room shows a missing player attached again (#11147: the room holds the seat with no time
    // limit). Milliseconds of the driver's clock.
    std::uint64_t repair_cycle_ms{30'000}, repair_hold_ms{330'000};
    // Qualification only (the rejoin acceptance run): closes every link of this peer at once, as a lost network would.
    std::function<void()> acceptance_drop_links;
    // Quarantine only a failed cutover participant. The new core applies the
    // existing departure agreement to that closed authenticated stream.
    std::function<void(net::PeerIndex)> quarantine_recovery_peer;
    // Hot join (#11147): the transport gets one more peer, `row`, for slot `slot` of the room; afterwards peer_count() is row + 1.
    // Simulation thread, between two pumps. A refusal (that slot is taken, or the room has none) must leave everything as it was: the
    // match then goes on without the row. Empty: the seat table of this match never grows.
    std::function<core::Result<void>(net::PeerIndex row, std::uint32_t slot)> open_seat_row;
    std::optional<GalacticLanRoom> room;
    // Hot join A4, the host: the factions the campaign's own data lets a human play. Only these are offered of those the computer plays.
    std::vector<sim::galactic::PlayerId> playable_factions;
    std::optional<GalacticLanEntry> entry;
    // Standalone driver only (a new person's own match is one): the last word on the session it opens.
    std::function<void(net::SessionOptions&)> configure_session;
    // Tests: a refusal here makes this peer's publication of a return fail (#10108).
    std::function<net::GalacticRecoveryRefusal()> recovery_publication_probe;
    // A buffered transport must send its final hash exchange before the viewer may close it.
    std::function<bool()> final_output_drained;
    // Diagnostic log lines (stall-start/stall-end, link changes); empty disables them. No addresses or payloads.
    std::function<void(std::string_view)> diagnostic_sink;
    // #10791: a step that holds the session at least this long writes a slow-step line (its time, the thread's CPU share and
    // the longest phases) to the diagnostic sink. Zero writes one line for every completed tick.
    std::uint64_t slow_step_ms{1000};
    // How a peer's link is carried (direct or relayed), read from the transport on the simulation thread; empty
    // reports unknown. Diagnostics only.
    std::function<presentation::ui::NetRouteInfo(net::PeerIndex)> link_route;
    // Chat (#9181): name and lobby colour index per transport peer, for the match chat window. Display only; a peer with
    // no entry shows as "Player N".
    std::vector<net::ChatSeatLabel> chat_labels;
};

// Optional loading-barrier capture. Failure disables recovery without failing launch.
void prepare_galactic_recovery_base(GalacticLanOptions&, campaign::GameSession&,
    net::GalacticSessionAdapter*, std::uint64_t initial_tick);

class GalacticLanMatch {
public:
    // `transport` outlives the match and is polled only on the live session's simulation thread.
    GalacticLanMatch(net::MessageTransport& transport, GalacticLanOptions options);
    // Adopt the committed setup core; all borrowed resources are retained by lifetime.
    GalacticLanMatch(net::MessageTransport&, GalacticLanOptions, std::shared_ptr<net::LobbyResult>,
        net::DesyncMonitor&, std::function<void(bool)> cadence, std::shared_ptr<void> lifetime);
    ~GalacticLanMatch();
    GalacticLanMatch(const GalacticLanMatch&) = delete;
    GalacticLanMatch& operator=(const GalacticLanMatch&) = delete;
    // For LiveGameSession::Options::step_driver. The driver shares this match's state, so it stays valid after the
    // match object is destroyed; the transport must still outlive the live session.
    // One driver serves one live session, on its simulation thread. It cannot be reused after that session ends.
    [[nodiscard]] std::shared_ptr<platform::LiveGameStepDriver> driver();
    // Thread-safe snapshot for the UI.
    [[nodiscard]] GalacticLanView view() const;
    // #5355: how many human clock events (pause, resume, speed) the view has recorded. Lock-free, so a per-frame
    // reader takes view() (owner lock and copy) only when this moved.
    [[nodiscard]] std::uint64_t clock_events() const noexcept;
    // #6276: changes to the pause notice inputs (agreed pause, actor and gameplay availability), published under
    // the view mutex. An unchanged revision lets the child HUD keep its cached text without locking or copying.
    [[nodiscard]] std::uint64_t pause_notice_revision() const noexcept;
    [[nodiscard]] sim::SeatId local_seat() const;
    [[nodiscard]] bool is_host() const;
    // The match chat hub (null until the match chat starts), for the window and for tests. Safe from any thread.
    [[nodiscard]] std::shared_ptr<net::MatchChatHub> chat_hub() const;
    // Call before handing the driver to the live thread. Empty paths leave the ordinary path untouched.
    void configure_recovery_restore(net::GalacticRecoveryWorker::Restore); // before live handover only
    // `difficulty` is the agreed room difficulty entry and `difficulty_level` the level it stands for in the campaign
    // ("easy", "normal", "hard", empty when the campaign names none); both go into the receipt (#8071).
    void configure_acceptance(std::filesystem::path directory, std::string campaign, bool stock, std::string difficulty = {},
        std::string difficulty_level = {});

    // A transport owner supplies its authenticated dense peer index. The query
    // runs at the simulation boundary; UI callers never borrow the live owner.
    [[nodiscard]] std::future<core::Result<net::GalacticRecoveryPackage>> recovery_package(
        net::PeerIndex authenticated_peer, net::GalacticRecoveryRequest);

    // Requests a private replacement from an authenticated match peer. Completion
    // names refusal or publication; no transport or owner crosses to the caller.
    [[nodiscard]] std::future<net::GalacticRecoveryRefusal> request_recovery(net::PeerIndex source);

    // Hot join PR A: the Rejoin entry of a player whose connection was lost. It re-arms the automatic attempts, reconnects to
    // the other players and asks the lowest connected one for the agreed base; completion is the refusal or the publication, as
    // request_recovery. In a match of two only the guest can return: the host keeps the campaign. Thread-safe.
    [[nodiscard]] std::future<net::GalacticRecoveryRefusal> request_rejoin();
    // "Continue alone" of the guest of a match of two whose host is gone (view().rejoin.can_continue_alone): a return under way
    // is dropped, the match goes on from the tick it stopped at with the host's faction under its configured fallback, and the
    // campaign is split from the host's for good. Thread-safe; nothing for any other player.
    void continue_alone();
    // #11147: "Keep the seat open" on the disconnect dialog. Every player the online room has lost (nobody left reaches them,
    // view().disconnect) is given up at once and their seats stay free; the others agree on it and go on. A player somebody
    // still reaches keeps the seat. Thread-safe; nothing without a lost player.
    void keep_seats_open();
    // #11147: the host removes the player of `seat` (Kick on the disconnect dialog, Remove on a free seat). A player still
    // seated is given up by the agreement first, also while others reach them; then the removal is one agreed command,
    // the relay denies that identity and the seat stays free. Thread-safe; nothing on a peer that may not remove
    // (view().may_remove), for its own seat, or when the others would be no majority.
    void remove_player(sim::SeatId seat);
    // Hot join (#11147), the host: one more row in the seat table, for a newcomer who takes no seat a human left. `slot` is the room's
    // own index of that player. The result is the new peer index once everybody who plays holds the row. Nothing (nullopt) for any other
    // peer, a full table, while an earlier row still has no player (the newcomer takes that one), for a slot the room cannot give, or
    // when the match ends first.
    [[nodiscard]] std::future<std::optional<net::PeerIndex>> open_seat(std::uint32_t slot);
    // Hot join C3, the host of an online room: a new person takes the seat `person.seat` (view().free_seats, or vacant_seats). The answer comes
    // once every active player has agreed; then the room may give the seat away, and when it did the entry runs by itself
    // (view().entries). A room that says no: cancel_newcomer(seat), and the seat's own player can still return. Several people can be on the
    // way in, each on its own seat; the next one's turn comes when the one before has its keys (at most 5 s, then `busy`). Thread-safe.
    [[nodiscard]] std::future<GalacticLanSeatAnswer> accept_newcomer(GalacticLanNewcomer person);
    // Ends the entries that run, unless the players have already committed to them, and a request that still waits; with a seat, only
    // what is for that seat. A request made after this call is a new one. Thread-safe.
    void cancel_newcomer();
    void cancel_newcomer(sim::SeatId seat);
    // Qualification only: close this peer's links on the next owner pass; `hold_repair` also stops the automatic reconnection
    // until acceptance_release_repair(), so the Rejoin entry is what brings the player back.
    void acceptance_drop_links(bool hold_repair);
    void acceptance_release_repair();

    // Engine-only publication after collecting one matching proof from every
    // active survivor and the authenticated returning seat. The package binds
    // sealed future input as well as state; a mismatch refuses the candidate.
    [[nodiscard]] std::future<net::GalacticRecoveryRefusal> publish_recovery(
        net::GalacticRecoveryPackage, net::GalacticRecoveryWorker::Result,
        std::vector<net::GalacticRecoveryProof>, std::optional<net::SeatInput> rejoin = {});

    class State;
private:
    std::shared_ptr<State> state_;
};

// Chat wiring (the match chat window): pure functions of agreed data, so every peer builds the same tables and tests can
// drive them without a match. A seat that stays out of (or only watches) a battle is a bystander; in a battle the battle
// relation alone decides, in the galaxy the galaxy relation does, and neutral or unknown players ally with nobody.
[[nodiscard]] bool chat_stays_out(const campaign::GameTick& tick, sim::SeatId seat) noexcept;
[[nodiscard]] std::vector<net::ChatRole> galactic_chat_roles(const std::vector<net::PeerSeat>& seats, const campaign::GameTick* tick);
[[nodiscard]] net::ChatAllianceTable galactic_chat_alliance(const std::vector<net::PeerSeat>& peers, const campaign::GameTick& tick);

} // namespace eawr::presentation::godot_backend
