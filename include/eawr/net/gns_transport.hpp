#pragma once

#include "eawr/net/gns_room.hpp"
#include "eawr/net/gns_signalling.hpp"
#include "eawr/net/tcp_transport.hpp"

#include <cstddef>
#include <functional>
#include <string_view>

namespace eawr::net {
// Path of the established GNS connection: kind of ICE route in use. `unknown` until
// the first sample, and whenever the SDK text names neither a relay nor a direct kind.
enum class GnsRoute { unknown, direct, relayed };
// Which relay provider carries a relayed pair: the TURN server that accepted this process's allocation, matched against the
// credentials the service issued (own = the operator's coturn, cloudflare = Cloudflare). none = not relayed; unknown = relayed
// but the server could not be matched (no allocation line seen yet, a fake service, a mixed pair).
enum class GnsRelayProvider : std::uint8_t { none, own, cloudflare, unknown };
// Receives one already formatted diagnostic line ("EAWR net event=gns ..."): UTC time, this seat, the peer when the line
// belongs to one pair, and the text. Addresses are replaced by "<addr>"; no credentials or payloads.
using GnsLogSink = std::function<void(std::string_view)>;
// GNS hello layout revision (the TCP/LAN protocol stays at 1). 2 added the sender's roster slot and the roster size to the
// hello (N-peer slice N2); 3 binds mesh signalling and failure reports to their grant secret;
// 4 adds ordered delivery ordinals and an unreliable redundant path below the envelope codec.
// Within the current delivery framing, the decoder checks magic and version
// before the revision-specific hello tail and gives typed EAWR-NET-1502.
inline constexpr std::uint32_t gns_protocol_version = 4;
struct GnsOptions : TcpOptions {
    GnsOptions() { protocol_version = gns_protocol_version; }
    // Qualification/deployment policy: require TURN instead of direct ICE.
    bool turn_only{};
    // Room mesh: the longest one pair may take from its first signal to a verified pair (ICE and any TURN allocation included).
    std::chrono::milliseconds pair_timeout{20000};
    // Full in-battle incident repair budget, including a late-noticing endpoint,
    // fresh credentials and its pair handshake. Match the agreed mesh grace.
    std::chrono::milliseconds repair_grace{30000};
    // Comma-separated numeric "stun:host:port" URIs for server-reflexive candidates (P2P_STUN_ServerList). GNS makes none
    // without them, because it reads only the relayed address from a TURN allocation. coturn answers STUN on its TURN
    // port, so the introduction service can hand out the same host (docs/gns-transport.md, "STUN").
    std::string stun_servers;
    // A Connected link with reliable bytes in flight and neither validated reliable inbound messages nor a shrinking
    // total reliable send window for this long ends with EAWR-NET-1507. This is link liveness, not proof of individual
    // ACKs: new sends can replace acknowledged bytes between samples. Native GNS ACKs still drain a busy/loading
    // peer's window at lockstep volumes; a dead relay path does not. Keep below the lockstep completeness timeout.
    std::chrono::milliseconds ack_silence_timeout{15000};
};

// The room's reasons for refusing a reattachment that end a rejoin (relay service codes, EAWR-NET-<n>): the seat is no longer held
// (the relay keeps a lost seat for a limited time), or the room itself is gone.
inline constexpr unsigned gns_repair_seat_refused = 1773, gns_repair_room_gone = 1772;
inline constexpr unsigned gns_repair_seat_removed = 1776; // the host removed this player (room_kick)
// Only these end a seat's hold. A reattachment that failed for the network (still offline: 1519) is simply tried again.
[[nodiscard]] constexpr bool gns_repair_ends_seat(unsigned refusal) noexcept {
    return refusal == gns_repair_seat_refused || refusal == gns_repair_room_gone || refusal == gns_repair_seat_removed;
}
// Room mesh observation. Causes and whether a relay candidate was offered; never addresses.
enum class GnsPairPhase : std::uint8_t { absent, signalling, handshaking, open, failed, lost, closed,
    refreshing, repairing, authenticating };
struct GnsPairDiagnostic {
    GnsPairPhase phase{GnsPairPhase::absent};
    unsigned code{}; // EAWR-NET-<code>: 1762 unreachable, 1766 roster mismatch, 1767 pair secret, 1768 timeout, 1769 lost, 1771 no grant
    bool relay_offered{};
    // The pair failed or was lost and nothing is left to try: GNS runs direct and relay candidates together, so a closed
    // link has exhausted any relay that was offered, and with none offered the direct failure is the whole evidence.
    // This is what N4 puts in MeshLinkReport::relay_failed (docs/gns-transport.md, "Without TURN").
    bool relay_failed{};
    // Route of this pair's own connection while it is open (sampled by poll; unknown otherwise).
    GnsRoute route{GnsRoute::unknown};
    GnsRelayProvider relay_provider{GnsRelayProvider::none};
    // A relayed pair whose receive loss has stayed at or above 15% for 20 s (cleared below 5% for 10 s). Observation only.
    bool route_lossy{};
};
// Introduction signals carried for one pair (ICE exchange cost), counted at the adapter.
struct GnsSignalCounts {
    std::uint64_t sent_blobs{}, sent_bytes{}, received_blobs{}, received_bytes{};
};
// I/O-owner snapshot. Native counters cover the reliable lane, including controls;
// they do not provide an acknowledgement for each application frame.
struct GnsQueueProgress {
    std::size_t outbound_frames{}, outbound_bytes{}, inbound_frames{}, inbound_bytes{}, deferred_signals{};
    bool native_valid{}, reliable_drained{};
    int native_state{}, ping_ms{}, pending_reliable{}, unacked_reliable{}, pending_unreliable{};
};
enum class GnsMeshEventKind : std::uint8_t {
    pair_open,     // seat = remote
    pair_failed,   // seat = remote that never opened; at the host: the pair (seat, other) or a newcomer that never reached it
    pair_lost,     // an open pair closed
    seat_refused,  // host: newcomer `seat` was refused because it could not reach `other`; its slot was released
    seat_vacated,  // a seat left the room before Start
    left_room      // this transport can no longer take part (code says why); seat = this seat, other = the unreachable seat
};
// A new person on a seat of the started match (hot join C1, docs/gns-transport.md "Seat handover"). The match passes this
// on after the host's own authenticated message; a changed relay roster alone never moves a seat.
struct GnsSeatHandover {
    PeerIndex seat{};
    std::string identity;    // the identity the host accepted
    RejoinNonce pair_key{};  // this member's key for its pair with the new occupant
    std::uint64_t epoch{};   // proof epoch of the new occupant's pairs alone. The host's numbers rise over the whole match,
                             // above the armed epoch and every earlier handover of any seat.
};
struct GnsMeshEvent {
    GnsMeshEventKind kind{};
    PeerIndex seat{}, other{};
    unsigned code{};
    bool relay_offered{};
};

// GNS adapter with TcpTransport's message/lifecycle contract: two peers directly or through a paired introduction, or
// an N-peer room mesh (host_room/join_room). All
// transports in a process share one standalone GNS runtime and must be owned
// by the same I/O thread. poll drives callbacks, control traffic and bounded
// message I/O. GNS itself owns its UDP/background threads. Destruction aborts;
// an orderly close requires pumping both sides until closed().
class GnsTransport final : public MessageTransport {
public:
    static bool available();
    // Process-wide diagnostics (#4021): GNS warnings and the ICE/TURN lines (allocation and permission replies with their
    // error codes, nonce repeats, refresh timeouts), plus the reason every link stops (EAWR-NET-1507 included). Quiet in
    // a healthy match: a few lines per TURN refresh, never one per packet. Lines are queued from any thread and `poll`
    // hands them to the sink on the I/O owner's thread, so the sink needs no locking. An empty sink turns it off.
    // The sink is process-wide. Installing one returns its generation (0 for an empty sink); clear_log_sink(generation) removes
    // it only while it is still the installed one, so a match that was replaced or finished cannot silence its successor.
    static std::uint64_t set_log_sink(GnsLogSink sink);
    static void clear_log_sink(std::uint64_t generation);
    // One line of the same log from any thread (event is the "event=" word, for example "turn"); a no-op without a sink or without GNS.
    static void log_event(std::string_view event, std::string_view text);
    static core::Result<std::unique_ptr<GnsTransport>> host(std::string address = "0.0.0.0",
        std::uint16_t port = TcpOptions::default_port, GnsOptions options = {});
    static core::Result<std::unique_ptr<GnsTransport>> connect(std::string address,
        std::uint16_t port = TcpOptions::default_port, GnsOptions options = {});
    // Custom signalling uses the rendezvous's generic identities. There is one
    // GNS identity per process; changing it while another adapter is alive is
    // rejected. A rendezvous must be paired before either factory is called.
    static core::Result<std::unique_ptr<GnsTransport>> host_introduced(
        std::shared_ptr<GnsSignallingEndpoint> endpoint, GnsOptions options = {});
    static core::Result<std::unique_ptr<GnsTransport>> connect_introduced(
        std::shared_ptr<GnsSignallingEndpoint> endpoint, GnsOptions options = {});
    // N-peer room mesh (docs/net-online-npeer.md, section 3). options.peers is the agreed roster size and must equal the
    // room's capacity; the endpoint's slot is this transport's PeerIndex (the host is slot 0). One pair link per remote
    // slot; the host introduces pairs and the mesh completes incrementally as members attach. Same ownership and
    // threading rules as the two-peer factories.
    static core::Result<std::unique_ptr<GnsTransport>> host_room(
        std::shared_ptr<GnsRoomEndpoint> room, GnsOptions options = {});
    static core::Result<std::unique_ptr<GnsTransport>> join_room(
        std::shared_ptr<GnsRoomEndpoint> room, GnsOptions options = {});
    // The newcomer's side of a handover: joins a room that is already locked, on the seat the relay gave this identity. It
    // dials the host once, without a pair proof (it has no key yet); every other pair waits for enter_match. Without a host link
    // after GnsOptions::repair_grace it ends with pair_failed (1793), also when the relay no longer shows the host.
    static core::Result<std::unique_ptr<GnsTransport>> enter_room(
        std::shared_ptr<GnsRoomEndpoint> room, GnsOptions options = {});
    ~GnsTransport() override;
    core::Result<void> send(PeerIndex to, std::span<const std::uint8_t> frame) override;
    core::Result<void> send_busy(PeerIndex to, std::span<const std::uint8_t> frame) override;
    std::optional<Received> poll() override;
    LinkState link(PeerIndex peer) const override;
    PeerIndex self() const override;
    std::uint32_t peer_count() const override;
    std::uint16_t port() const;
    [[nodiscard]] GnsQueueProgress queue_progress(PeerIndex peer) const;
    [[nodiscard]] std::size_t queued_received(PeerIndex peer) const override { return queue_progress(peer).inbound_frames; }
    const std::optional<core::Diagnostic>& diagnostic() const;
    // Cached native ping observations, sampled by poll at a one-second cadence.
    // Unknown until the first valid estimate; query on the owning I/O thread.
    std::optional<LinkStats> link_stats(PeerIndex peer) const override;
    SendRateReport set_send_rate_floor(PeerIndex peer, std::uint32_t floor) override;
    SendRateReport set_send_rate_limits(PeerIndex peer, std::uint32_t min_bps, std::uint32_t max_bps) override;
    std::uint64_t edge_identity(PeerIndex peer) const override;
    void fail_repair(PeerIndex peer, unsigned code) override;
    std::optional<std::chrono::microseconds> connection_rtt(PeerIndex peer) const;
    // Room mesh only (empty/false for the two-peer factories).
    bool mesh() const;
    GnsPairDiagnostic pair(PeerIndex remote) const;
    GnsSignalCounts signal_counts(PeerIndex remote) const;
    std::optional<GnsMeshEvent> take_event();
    // Seats (bit n = seat n) known to be fully connected: the host's formation view, a member's own open pairs.
    std::uint32_t connected_seats() const;
    // Host: every seat of the agreed roster is present and every pair is verified. Member: all of its own pairs are open.
    bool mesh_complete() const;
    bool mesh_complete(std::uint32_t active_seats) const;
    // Cached native lock view; reads no socket and is false when GNS is disabled.
    bool room_locked() const;
    // Host only: Lock the room (Start). Refused with EAWR-NET-1764 while the mesh is incomplete.
    core::Result<void> lock_room();
    core::Result<bool> lock_roster(std::uint32_t active_seats);
    // I/O owner: apply the validated lobby commitment before battle handoff.
    // The host's GNS commitment may beat the service's TLS Lock roster push.
    core::Result<void> commit_room();
    // Arm authenticated in-battle repair, as TCP repair_closed_links. Call on
    // the I/O owner with the agreed incident/held-seat epoch and pair keys.
    // poll then repairs closed pairs once per epoch; a failed attempt is final
    // evidence for the existing mesh decision, never a transport-wide failure.
    core::Result<void> repair_closed_links(TcpRejoinAuth auth);
    // A new repair attempt under the credentials already armed (same epoch, which both ends of a pair must share): the
    // pairs may be dialled again, the room is reattached with fresh relay credentials and the repair grace starts over.
    // For a caller that repairs the same loss again (a second drop, a press of Rejoin) after an epoch has used up its grace.
    core::Result<void> begin_repair_attempt();
    // Why the room refused the latest reattachment, as the number of its EAWR-NET code (1773: the room no longer holds this
    // seat; 1772: the room is gone); 0 while none was refused.
    [[nodiscard]] unsigned repair_refusal() const;
    // The room's own view of a seat of the started match: true while the relay still holds a lost seat for its return (its hold
    // runs a fixed time after the seat's attachment ends), false for an attached seat, one the relay released, and without a room.
    [[nodiscard]] bool seat_kept(PeerIndex peer) const;     // not released: held for its return, or attached again
    [[nodiscard]] bool seat_released(PeerIndex peer) const; // the room reports it left: nothing is held any more
    [[nodiscard]] bool seat_attached(PeerIndex peer) const; // the room reports its player attached now
    // The identity a seat of the room belongs to: the room's own word before Lock, the host's afterwards (hand_over_seat,
    // enter_match). Empty for a seat without a person and without a room.
    [[nodiscard]] std::string seat_identity(PeerIndex peer) const;
    // The identity the relay's latest roster shows on a seat, also when the host has not announced it. Its word on who holds the
    // seat, never by itself a reason to move one.
    [[nodiscard]] std::string roster_identity(PeerIndex peer) const;
    // The relay room's ID where this member knows it (GnsRoom::room_id); empty otherwise. Confidential. A code joiner is
    // given it here (GnsRoom::learn_room_id), and erase_reconnect_credentials forgets it.
    [[nodiscard]] std::string room_id() const;
    void learn_room_id(std::string_view id);
    // Retire one seat after a confirmed departure. Later ordinary repair epochs
    // keep it retired; this does not end the room or its other pairs.
    core::Result<void> close_peer(PeerIndex peer);
    // The room host's Kick after Start: the service denies that seat's identity and marks it left (I/O owner).
    core::Result<void> kick_seat(PeerIndex peer);
    core::Result<void> restart_links(TcpRejoinAuth auth);
    // Existing members, on the host's message: the locked seat belongs to a new identity, with a fresh key and epoch for this
    // one pair. All other pairs keep their link, key and epoch. Refused (1790) while the old occupant's link is open, for the
    // host's seat, an identity already in the room, a used key or an epoch that is not newer. Repeating the same handover is
    // harmless. The seat may come before or after the relay's roster shows the new identity. The pair must open within
    // GnsOptions::repair_grace; otherwise it ends with pair_failed (1793) and nobody else is affected.
    core::Result<void> hand_over_seat(GnsSeatHandover handover);
    // The newcomer, with the keys it received over its open host link: arms the pair proofs and connects to the other seats.
    // `keys.epoch` is the match's armed epoch, `pair_epoch` the epoch of the handover. `identities` is the host's list of who
    // plays, one entry per seat with this newcomer on its own; empty for a seat without a person (empty, AI, left for good).
    // Only a seat where the relay shows the same identity is dialled. A later newcomer comes through hand_over_seat.
    core::Result<void> enter_match(TcpRejoinAuth keys, std::uint64_t pair_epoch, std::vector<std::string> identities);
    // Abort one native stream without retiring the seat (I/O recovery owner and
    // fault-injection tests). The armed repair epoch controls any replacement.
    core::Result<void> interrupt_peer(PeerIndex peer);
    void erase_reconnect_credentials() noexcept;
    void close();
    bool closed() const;
    void cancel();
private:
    struct Impl;
    struct Mesh;
    explicit GnsTransport(std::unique_ptr<Impl> impl);
    explicit GnsTransport(std::unique_ptr<Mesh> mesh);
    static core::Result<std::unique_ptr<GnsTransport>> create(bool hosting, std::string address,
        std::uint16_t port, GnsOptions options, std::shared_ptr<GnsSignallingEndpoint> endpoint);
    static core::Result<std::unique_ptr<GnsTransport>> create_room(bool hosting,
        std::shared_ptr<GnsRoomEndpoint> room, GnsOptions options, bool entering = false);
    std::unique_ptr<Impl> impl_;
    std::unique_ptr<Mesh> mesh_;
};
} // namespace eawr::net
