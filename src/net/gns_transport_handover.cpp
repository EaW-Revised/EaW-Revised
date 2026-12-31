#include "gns_transport_mesh.hpp"

#include <algorithm>
#include <utility>

// Hot join C1: a new person takes a seat of a locked room (docs/gns-transport.md, "Seat handover").
namespace eawr::net {
using namespace gns_detail;

#if EAWR_HAS_GNS
namespace {
core::Result<void> refuse(std::string message) { return core::Result<void>::failure(error(1790, std::move(message))); }
bool printable_identity(const std::string& identity) {
    return !identity.empty() && identity.size() <= gns_identity_max_bytes
        && std::all_of(identity.begin(), identity.end(), [](unsigned char byte) { return byte >= 33 && byte <= 126; });
}
}

std::uint64_t GnsTransport::Mesh::proof_epoch(PeerIndex remote) const {
    return std::max(repair_auth ? repair_auth->epoch : 0, slot[remote].pair_epoch);
}

// The relay's view of one seat after Lock. Only the host's message changes who sits there. An identity nobody announced sets
// this seat aside: no dial, its signals are dropped (pump_room compares identities), an open link stays as it is. The match
// must not read a departure into it, so the seat never turns into `left` here: it stays held for the grace, then unknown. A
// seat without an occupant stays as it was: a stranger there is as unannounced as one on a player's seat.
void GnsTransport::Mesh::sync_locked_slot(PeerIndex seat, const GnsRoomSlot& now) {
    if (entered && seat != 0 && slot[0].pair_epoch == 0) return; // a newcomer knows nobody but the host before enter_match
    auto& s = slot[seat];
    const bool same = now.identity.empty() || now.identity == s.identity;
    if (s.announced) {
        if (now.identity != s.identity) { s.state = GnsRoomSlotState::reserved; return; } // the relay has not moved it yet
        s.announced = false;
    }
    if (same) { s.aside_since.reset(); s.state = now.state; return; }
    const auto time = Clock::now();
    if (!s.aside_since) {
        s.aside_since = time;
        if (s.state == GnsRoomSlotState::attached) s.state = GnsRoomSlotState::held;
        note(static_cast<int>(seat), "seat set aside: the room shows an identity the host has not announced");
    }
    if (s.state == GnsRoomSlotState::held && time - *s.aside_since >= options.repair_grace) {
        s.state = GnsRoomSlotState::reserved;
        note(static_cast<int>(seat), "seat set aside for good: no announcement from the host");
    }
}

core::Result<void> GnsTransport::Mesh::hand_over(GnsSeatHandover handover) {
    const PeerIndex seat = handover.seat;
    if (!locked || closing || failure || !repair_auth) return refuse("No running match to hand a seat over in");
    if (seat == 0 || seat >= peers || seat == self || !printable_identity(handover.identity))
        return refuse("Invalid seat handover");
    auto& s = slot[seat];
    if (s.pair_epoch != 0 && handover.epoch == s.pair_epoch && handover.identity == s.identity
        && handover.pair_key == repair_auth->seat_tokens[seat]) return core::Result<void>::success();
    // A newcomer's place that nobody was named for has proved nothing with the newcomer's own epoch yet: somebody who was still on the
    // way in when it entered is paired with that number (galactic-mp-recovery.md, "Two people on the way in").
    const bool unused = entered && s.identity.empty() && handover.epoch == s.pair_epoch;
    if (handover.epoch <= proof_epoch(seat) && !unused) return refuse("The seat handover is not newer than the seat's last one");
    if (link(seat) == LinkState::open) return refuse("The seat is still in use");
    for (PeerIndex p = 0; p < peers; ++p)
        if (p != seat && slot[p].identity == handover.identity) return refuse("The new player is already in the room");
    // An original player returns by repair, with the seat's own key. A newcomer may be handed its seat again (its first link failed).
    if (s.pair_epoch == 0 && s.identity == handover.identity) return refuse("This player already owns the seat");
    auto tokens = repair_auth->seat_tokens;
    if (tokens[seat] == handover.pair_key) return refuse("A seat handover needs a fresh key");
    tokens[seat] = handover.pair_key;
    if (!valid_reconnect_tokens(tokens, self, peers)) return refuse("Invalid seat handover key");
    drop_link(seat);
    std::erase_if(repair_signals, [&](const auto& pending) { return pending.from_slot == seat; });
    repair_auth->seat_tokens = std::move(tokens);
    // Everything that belonged to the former occupant goes; the link generation goes on, so a new link is always a new edge.
    Slot fresh;
    fresh.identity = std::move(handover.identity); fresh.state = GnsRoomSlotState::reserved;
    fresh.admitted = s.admitted; fresh.epoch = s.epoch; fresh.generation = s.generation;
    fresh.pair_epoch = handover.epoch; fresh.announced = true;
    fresh.entering = true; fresh.keyless = host(); fresh.entry_deadline = Clock::now() + options.repair_grace;
    s = std::move(fresh);
    erase_reconnect_secret(handover.pair_key);
    note(static_cast<int>(seat), "seat handed over, pair epoch " + std::to_string(s.pair_epoch));
    return core::Result<void>::success();
}

core::Result<void> GnsTransport::Mesh::enter(TcpRejoinAuth keys, std::uint64_t epoch, std::vector<std::string> identities) {
    if (!entered || closing || failure || link(0) != LinkState::open) return refuse("Only a newcomer with an open host link enters a match");
    if (epoch <= keys.epoch) return refuse("Invalid epoch for a newcomer's pairs");
    if (identities.size() != peers || identities[0] != slot[0].identity || identities[self] != slot[self].identity)
        return refuse("The host's player list does not fit this room");
    for (PeerIndex p = 0; p < peers; ++p) {
        if (identities[p].empty()) continue;
        if (!printable_identity(identities[p]) || std::find(identities.begin(), identities.begin() + p, identities[p]) != identities.begin() + p)
            return refuse("Invalid player list from the host");
    }
    if (repair_auth) return std::equal(identities.begin(), identities.end(), slot.begin(), [](const auto& name, const Slot& s) { return name == s.identity; })
        && keys.epoch == repair_auth->epoch && keys.match_identity == repair_auth->match_identity
        && keys.seat_tokens == repair_auth->seat_tokens && slot[0].pair_epoch == epoch
        ? core::Result<void>::success() : refuse("This newcomer already entered with other keys");
    if (keys.epoch == 0 || !valid_reconnect_tokens(keys.seat_tokens, self, peers)
        || std::all_of(keys.match_identity.begin(), keys.match_identity.end(), [](auto byte) { return byte == 0; }))
        return refuse("Invalid keys for a newcomer");
    const auto serial = std::max(attachment_serial + 1, keys.epoch);
    repair_auth = std::move(keys);
    rearm(serial, false);
    for (PeerIndex p = 0; p < peers; ++p) {
        if (p == self) continue;
        auto& s = slot[p];
        s.pair_epoch = epoch;
        if (p == 0) continue;
        // The host's word, not the relay's. The next roster shows whether that person is there (sync_locked_slot); a seat that is
        // away gets its time when the roster shows it attached (entry_tick). Nobody is dialled on a seat the host left empty.
        s.identity = std::move(identities[p]);
        s.state = s.identity.empty() ? GnsRoomSlotState::vacant : GnsRoomSlotState::held;
        s.entering = !s.identity.empty() && !s.excluded;
    }
    note(-1, "entered the match, pair epoch " + std::to_string(epoch));
    return core::Result<void>::success();
}

void GnsTransport::Mesh::entry_tick() {
    const auto now = Clock::now();
    for (PeerIndex p = 0; p < peers; ++p) {
        auto& s = slot[p];
        if (p == self || !s.entering) continue;
        if (s.gave_up || s.excluded) { s.entering = s.keyless = false; continue; }
        if (link(p) == LinkState::open) continue; // the next harvest publishes it
        const bool here = s.state == GnsRoomSlotState::attached;
        // The host counts from its acceptance, the newcomer's host link from enter_room; every other pair from the moment both
        // ends are in the room.
        if (here && !s.entry_seen) {
            s.entry_seen = true;
            if (!host()) s.entry_deadline = now + options.repair_grace;
        }
        if (s.entry_deadline && now >= *s.entry_deadline) { entry_give_up(p, 1793); continue; }
        if (!here || p > self || links[p] || (!s.keyless && !repair_auth) || (s.repair_retry_after && now < *s.repair_retry_after)) continue;
        note(static_cast<int>(p), s.keyless ? "newcomer dials the host" : "first dial of a newcomer's pair");
        ++s.repair_dials; s.repair_retry_after.reset();
        dial(p);
        s.keyless = false;
        if (!links[p]) entry_give_up(p, 1506);
    }
}

void GnsTransport::Mesh::entry_opened(PeerIndex remote) {
    auto& s = slot[remote];
    if (!s.entering) return;
    s.entering = s.keyless = s.gave_up = s.repair_attempted = false;
    s.repair_dials = 0; s.repair_retry_after.reset(); s.entry_deadline.reset();
}

void GnsTransport::Mesh::entry_lost(PeerIndex remote, unsigned code) {
    auto& s = slot[remote];
    // The keyless link has one attempt, and a build, frame or roster mismatch does not mend itself.
    const bool final = host() || !repair_auth || (code >= 1502 && code <= 1504) || code == gns_error_slot_mismatch;
    if (final) { entry_give_up(remote, code); return; }
    if (remote > self) return; // the other end dials again
    s.repair_retry_after = Clock::now() + gns_repair_redial_pause * (1U << std::min(s.repair_dials - 1U, 3U));
}

void GnsTransport::Mesh::entry_give_up(PeerIndex remote, unsigned code) {
    auto& s = slot[remote];
    note(static_cast<int>(remote), "newcomer's pair gave up: EAWR-NET-" + std::to_string(code));
    drop_link(remote);
    s.entering = s.keyless = false; s.gave_up = s.repair_attempted = true; s.entry_deadline.reset();
    if (std::exchange(s.reported, true)) return; // the attempt itself already said why
    s.diag = diagnostic(GnsPairPhase::failed, code, turn.has_value(), true);
    emit(GnsMeshEventKind::pair_failed, remote, 0, code, turn.has_value());
}
#endif

core::Result<void> GnsTransport::hand_over_seat(GnsSeatHandover handover) {
#if EAWR_HAS_GNS
    if (!mesh_) return core::Result<void>::failure(error(1790, "Only a room mesh hands a seat over"));
    return mesh_->hand_over(std::move(handover));
#else
    static_cast<void>(handover); return core::Result<void>::failure(error(1500, "This build has GNS disabled"));
#endif
}

core::Result<void> GnsTransport::enter_match(TcpRejoinAuth keys, std::uint64_t pair_epoch, std::vector<std::string> identities) {
#if EAWR_HAS_GNS
    if (!mesh_) return core::Result<void>::failure(error(1790, "Only a room mesh is entered"));
    return mesh_->enter(std::move(keys), pair_epoch, std::move(identities));
#else
    static_cast<void>(keys); static_cast<void>(pair_epoch); static_cast<void>(identities); return core::Result<void>::failure(error(1500, "This build has GNS disabled"));
#endif
}
} // namespace eawr::net
