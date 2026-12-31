#pragma once

#include "eawr/net/galactic_recovery.hpp"
#include "eawr/net/tcp_transport.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Hot join C3: the match's messages for a new person on a seat that a human left (docs/galactic-mp-recovery.md, "A new person on a
// free seat"). They travel on the authenticated pair streams of a running match and are no simulation input: no command, save,
// replay or hash sees them. Only seat 0 (the host) sends 112, 114 and 115; peer indices are the match's dense ones.
namespace eawr::net {

inline constexpr std::uint8_t gc_seat_handover_kind = 112, gc_seat_answer_kind = 113, gc_seat_entry_kind = 114, gc_seat_end_kind = 115;
[[nodiscard]] constexpr bool galactic_join_kind(const std::uint8_t kind) noexcept { return kind >= gc_seat_handover_kind && kind <= gc_seat_end_kind; }
// What the recovery handler of a galactic session receives: the checkpoint transfer, a return, a new person, a new row of the table.
[[nodiscard]] constexpr bool galactic_recovery_kind(const std::uint8_t kind) noexcept {
    return (kind >= 90 && kind <= gc_recovery_refusal_kind) || galactic_join_kind(kind) || kind == gc_table_row_kind;
}
// The epoch every pair of a started galactic match is armed with. A handover's epoch is always above it.
inline constexpr std::uint64_t galactic_pair_epoch = 1;
// The return attempts of a new person count from here, above every number an earlier person of that seat can have used.
[[nodiscard]] constexpr std::uint64_t galactic_entry_transfer_epoch(const std::uint64_t handover_epoch) noexcept { return handover_epoch << 32U; }
inline constexpr std::uint64_t max_handover_epoch = 0x7fffffff;

enum class GalacticSeatRefusal : std::uint8_t {
    none,
    unavailable,   // this match cannot take a new person (a LAN match, a split or ended one, not the host)
    invalid,       // no such human seat, an unusable name or identity, or an identity this match has seen before
    wrong_build,   // the new person runs another build
    wrong_content, // the new person has other game or mod data loaded
    seat_taken,    // somebody plays the seat, or its player is back or on the way back
    busy,          // another new person is on the way in, or the host is removing that seat's player
    no_answer,     // a player or the room did not answer in time
    no_link,       // the new person never reached the host
    link_lost,     // the new person's connection to the host was lost before the entry was complete
    timed_out,     // the whole entry took too long
    cancelled,     // the host cancelled it or removed the new person
    entry_refused, // the new person's own game refused (content, keys, load) or gave up
    count
};
[[nodiscard]] std::string_view galactic_seat_refusal_reason(GalacticSeatRefusal) noexcept;

// Host to every other player. `ask` first: nothing changes, the player only keeps the seat's former person out until `take` or an
// end. `take` hands the seat over and carries this player's key for its pair with the new person.
struct GalacticSeatHandover {
    std::uint64_t epoch{};   // rises over the whole match, for every seat
    std::uint64_t tick{};    // the host's completed tick: what the match did to the seat up to here comes first
    PeerIndex peer{};
    sim::SeatId seat{};
    bool take{};
    std::string identity, name;
    std::uint32_t colour{};
    RejoinNonce key{};       // zero for `ask`
    sim::galactic::PlayerId player{}; // the faction, for a row nobody has played in yet; zero: the seat keeps the one it has
};
// The player's answer to `ask` and `take`; the new person's answer to the entry.
struct GalacticSeatAnswer { std::uint64_t epoch{}; PeerIndex peer{}; bool take{}; GalacticSeatRefusal refusal{}; };
// The entry is over without a new player: the seat is free again and its last keys are dead. The new person sends it to give up.
// Reason `none`, from the host to a player who was away then: that entry was completed, whatever became of the seat since.
struct GalacticSeatEnd { std::uint64_t epoch{}; PeerIndex peer{}; GalacticSeatRefusal reason{GalacticSeatRefusal::cancelled}; };

// Host to the new person, once its host link is open: who plays, and the keys. One row per dense peer.
struct GalacticSeatRow {
    PeerIndex slot{};         // the seat's place in the online room
    sim::SeatId seat{};
    std::string identity;     // empty: nobody (the player left for good)
    std::string name;
    std::uint32_t colour{};
    bool away{};              // no player in the match now (left, or a lost player who may return)
    RejoinNonce key{};        // the new person's key for this pair; zero for itself and for an empty identity
    sim::galactic::PlayerId player{}; // the seat's faction; zero for a row of the table that nobody has played in
};
struct GalacticSeatEntry {
    std::uint64_t epoch{};
    PeerIndex self{};         // the new person's dense peer index
    std::uint32_t room_slots{};
    RecoveryDigest match_identity{}, lineage{};
    std::uint64_t input_delay{};
    std::vector<GalacticSeatRow> rows;
};
// What GnsTransport::enter_match takes, by room slot. Places nobody holds get a random filler key.
struct GalacticEntryKeys { TcpRejoinAuth auth; std::uint64_t pair_epoch{}; std::vector<std::string> identities; };
[[nodiscard]] core::Result<GalacticEntryKeys> galactic_entry_keys(const GalacticSeatEntry&);

// Little-endian. Handover: kind, epoch:u64, tick:u64, peer:u8, seat:u32, take:u8, identity, name (u8 length each), colour:u32, key:32,
// player:u32.
// Answer: kind, epoch:u64, peer:u8, take:u8, refusal:u8. End: kind, epoch:u64, peer:u8, reason:u8.
// Entry: kind, epoch:u64, self:u8, slots:u8, match:32, lineage:32, delay:u64, count:u8, then slot:u8, seat:u32, away:u8, identity,
// name, colour:u32, key:32, player:u32 per row. Decoding refuses trailing bytes, unknown values and every row the match could not use.
[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_galactic_seat_handover(const GalacticSeatHandover&);
[[nodiscard]] core::Result<GalacticSeatHandover> decode_galactic_seat_handover(std::span<const std::uint8_t>);
[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_galactic_seat_answer(const GalacticSeatAnswer&);
[[nodiscard]] core::Result<GalacticSeatAnswer> decode_galactic_seat_answer(std::span<const std::uint8_t>);
[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_galactic_seat_end(const GalacticSeatEnd&);
[[nodiscard]] core::Result<GalacticSeatEnd> decode_galactic_seat_end(std::span<const std::uint8_t>);
[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_galactic_seat_entry(const GalacticSeatEntry&);
[[nodiscard]] core::Result<GalacticSeatEntry> decode_galactic_seat_entry(std::span<const std::uint8_t>);
// One pair of a match as a transport of two: the source is 0, the receiver 1. The checkpoint transfer runs on it, for a return and
// for a new person's first base. The stream below outlives it.
class GalacticPairStream final : public MessageTransport {
public:
    GalacticPairStream(MessageTransport& raw, PeerIndex source, PeerIndex target) : raw_(raw), source_(source), target_(target) {}
    core::Result<void> send(PeerIndex to, std::span<const std::uint8_t> bytes) override { return raw_.send(native(to), bytes); }
    std::optional<Received> poll() override { return {}; } // the owner polls `raw` and hands the frames over
    LinkState link(PeerIndex peer) const override { return raw_.link(native(peer)); }
    // #11178: the transfer's pacer measures and limits the pair's real link.
    std::optional<LinkStats> link_stats(PeerIndex peer) const override { return raw_.link_stats(native(peer)); }
    SendRateReport set_send_rate_limits(PeerIndex peer, std::uint32_t min_bps, std::uint32_t max_bps) override {
        return raw_.set_send_rate_limits(native(peer), min_bps, max_bps);
    }
    PeerIndex self() const override { return raw_.self() == source_ ? 0U : 1U; }
    std::uint32_t peer_count() const override { return 2; }
private:
    [[nodiscard]] PeerIndex native(PeerIndex peer) const { return peer == 0 ? source_ : target_; }
    MessageTransport& raw_;
    PeerIndex source_{}, target_{};
};
// The new person before it has a match: receives the setup offer and a base from the host, over the open host link, once it confirmed
// its entry. `stream` is the match's dense stream and outlives this. Caller's thread; `now` is one rising millisecond clock.
class GalacticFirstBase {
public:
    // Looks at the offer before the base is accepted: a refusal (other content, another build) ends the entry with its reason.
    using AcceptOffer = GalacticCheckpointTransfer::AcceptOffer;
    struct Base {
        SetupOffer offer;
        std::shared_ptr<const std::vector<std::uint8_t>> bytes; // the checkpoint: GalacticLanOptions::initial_checkpoint
        std::uint64_t tick{};      // the completed tick it was taken at
        RecoveryDigest state{};    // the state hash there; the loaded game must have it
    };
    GalacticFirstBase(MessageTransport& stream, const GalacticSeatEntry& entry, AcceptOffer accept);
    ~GalacticFirstBase();
    GalacticFirstBase(const GalacticFirstBase&) = delete;
    GalacticFirstBase& operator=(const GalacticFirstBase&) = delete;
    [[nodiscard]] static bool handles(std::span<const std::uint8_t> frame) noexcept { return GalacticCheckpointTransfer::handles(frame); }
    // A frame of the host that `handles` names; every other frame is the caller's. A failure is final.
    [[nodiscard]] core::Result<void> receive(const Received& frame, std::uint64_t now);
    [[nodiscard]] core::Result<void> pump(std::uint64_t now);
    [[nodiscard]] SaveTransferView view() const { return transfer_.view(); } // bytes received, for a progress bar
    [[nodiscard]] const std::optional<Base>& base() const noexcept { return base_; } // set once everything arrived and was checked
private:
    GalacticPairStream pair_;
    sim::SeatId host_seat_{}, own_seat_{};
    RecoveryDigest match_{};
    std::uint64_t epoch_{};
    AcceptOffer accept_;
    GalacticCheckpointTransfer transfer_{true};
    std::optional<Base> base_;
};
// What a claim names as its content: the digest over every loaded data file, in hex. It is the one part of a match's identity that somebody
// outside knows without the campaign, so the host can refuse another mod set before anything else happens. It is what the new person
// says, not a proof; the look at the whole offer (AcceptOffer) stays. The other side is campaign::mp_content_id. Empty: none in the identity.
inline constexpr std::string_view galactic_content_domain = "gc-ai-data"; // equal to campaign::mp_domains::ai_data
[[nodiscard]] std::string galactic_content_id(const sim::MatchIdentity&);
// The names the match accepts: a relay identity (printable, no spaces) and a display name of at most 64 bytes without control bytes.
[[nodiscard]] bool galactic_seat_identity_valid(std::string_view) noexcept;
[[nodiscard]] bool galactic_seat_name_valid(std::string_view) noexcept;

} // namespace eawr::net
