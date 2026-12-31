#include "relay_claim.hpp"
#include "relay_directory.hpp"
#include "relay_room.hpp"
#include "relay_tls.hpp"

#include <utility>

// Hot join: a new person takes a seat of a started match (relay_claim.hpp). Part of RoomService, on its one owner thread.
namespace eawr::net::relay {
namespace {
using State = GnsRoomSlotState;
Bytes refusal(unsigned reason) { return claim_numbers_message(Kind::claim_result, {reason}); }
}

// Start: the room's public text is kept for the list of running games, because the directory row may expire from here on.
void RoomService::start_match(Room& room) {
    room.state = GnsRoomState::locked; ++totals_.matches;
    sink_.room_event(room.id, RoomEvent::started, 0, 0);
    sink_.directory_state(room.id, true, false);
    if (auto listing = directory_.listing(room.id)) room.listing = std::move(*listing);
}

// ---- Host side --------------------------------------------------------------------------------------------------------
void RoomService::allow_claims(std::uint64_t connection, Room& room, std::uint32_t self, Reader& reader) {
    if (reader.u32() != claim_version) {
        // A game of another version. Closing its connection would cost the room, again and again: the match takes nobody instead.
        if (self != 0) { sink_.fail(connection, room_capability); return; }
        room.claims_on = false; room.free_seats = 0; room.offers = {};
        end_claim(room, claim_not_taking);
        sink_.send(connection, claim_numbers_message(Kind::claim_allowed, {0, 0})); return;
    }
    const auto on = reader.u32(), seats = reader.u32();
    auto offers = parse_offers(reader);
    if (!offers || !reader.done() || on > 1 || seats >= room.capacity) { sink_.fail(connection, 1521); return; }
    if (self != 0) { sink_.fail(connection, room_capability); return; }
    room.claims_on = on == 1; room.free_seats = seats; room.offers = std::move(*offers);
    if (!room.claims_on) end_claim(room, claim_not_taking);
    sink_.send(connection, claim_numbers_message(Kind::claim_allowed, {on, seats}));
}
void RoomService::answer_claim(std::uint64_t connection, Room& room, std::uint32_t self, Reader& reader, Time now) {
    const auto number = reader.u32(), yes = reader.u32(), seat = reader.u32(), reason = reader.u32();
    if (!reader.done() || yes > 1 || (yes == 1 && (seat == 0 || seat >= room.capacity))) { sink_.fail(connection, 1521); return; }
    if (self != 0) { sink_.fail(connection, room_capability); return; }
    // The claim ended while the answer was on its way: nothing changes, and the host hears so.
    if (!room.claim || room.claim->number != number) {
        sink_.try_send(connection, claim_numbers_message(Kind::claim_closed, {number, claim_gone, 0})); return;
    }
    if (yes == 0) {
        // Only the faction was gone: the newcomer may choose another one at once. Everything else is a no, and that address waits.
        if (reason == claim_seat_taken) { end_claim(room, reason); return; }
        pause_prefix(room, room.claim->prefix, now);
        end_claim(room, reason >= claim_other_build && reason <= claim_not_now ? reason : claim_refused); return;
    }
    if (const auto refused = hand_over(room, seat, now)) end_claim(room, refused);
}
// The only place where a seat of a started match changes its owner. Zero: done, both sides told.
unsigned RoomService::hand_over(Room& room, std::uint32_t seat, Time now) {
    const auto claim = *room.claim;
    const auto& old = room.slots[seat];
    if (old.attaching || (old.state != State::vacant && old.state != State::left && old.state != State::held)) return claim_seat_taken;
    // Both may have changed since the claim came in.
    if (room.denied_identities.contains(claim.identity)) return room_denied;
    if (duplicate_identity(room, room_slots, claim.identity)) return room_unavailable;
    auto capability = random_code();
    if (!capability) return 1529;
    free_slot(room, seat); // the former player's capability and credentials end here
    auto& slot = room.slots[seat];
    slot.state = State::held; slot.identity = claim.identity; slot.capability = capability.value(); slot.prefix = claim.prefix;
    slot.deadline = now + options_.hold_timeout;
    slot.handed_over = true; slot.grant_ends = now + options_.reservation_timeout;
    claimants_.erase(claim.connection); room.claim.reset();
    announce(room); // everybody knows the new identity before anything can come from it
    sink_.close(claim.connection, claim_granted_message(room.id, seat, slot.capability));
    sink_.try_send(room.slots[0].connection, claim_numbers_message(Kind::claim_closed, {claim.number, 0, seat}));
    return 0;
}

// ---- Newcomer side ----------------------------------------------------------------------------------------------------
void RoomService::claim(std::uint64_t connection, const std::string& prefix, const Bytes& bytes, Time now,
        std::optional<PasswordHashInput>* pending, const PasswordHashOutput* completed) {
    const auto refuse = [&](unsigned reason) { sink_.close(connection, refusal(reason)); };
    const auto request = bytes.size() <= claim_frame_max && bytes.size() >= 2 && bytes[0] == 2
        ? parse_claim_seat(Reader{std::span(bytes).subspan(2)}) : std::nullopt;
    if (!request || bound_.contains(connection) || claimants_.contains(connection)) { sink_.fail(connection, 1521); return; }
    const bool alias_form = alias_valid(request->room);
    if (!budgets_.guess_allowed(prefix, now, options_.failed_guesses, alias_form)) { refuse(alias_form ? 1532 : 1547); return; }
    auto id = request->room;
    if (alias_form) {
        const auto alias = aliases_.find(id);
        if (alias == aliases_.end()) { budgets_.failed_guess(prefix, now, true); refuse(1523); return; }
        id = alias->second;
    }
    const auto found = rooms_.find(id);
    if (found == rooms_.end()) { budgets_.failed_guess(prefix, now, false); refuse(room_unknown); return; }
    auto& room = found->second;
    if (room.state != GnsRoomState::locked || !room.claims_on) {
        if (alias_form) budgets_.failed_guess(prefix, now, true); // as for an attach to a started room
        refuse(claim_not_taking); return;
    }
    if (!host_attached(room)) { refuse(claim_host_away); return; }
    if (room.free_seats == 0) { refuse(1545); return; }
    const bool looks = request->faction == 0; // asks nobody, so somebody else's open claim is not in its way
    room.claims_seen.refresh(now);
    if (!looks && (room.claim || room.claims_seen.operations >= claims_per_room_per_minute)) { refuse(claim_busy); return; }
    if (std::count_if(claimants_.begin(), claimants_.end(), [&](const auto& entry) { return entry.second.second == prefix; })
        >= static_cast<std::ptrdiff_t>(claims_per_prefix)) { refuse(1527); return; }
    if (std::any_of(room.refused_prefixes.begin(), room.refused_prefixes.end(), [&](const auto& entry) {
        return entry.first == prefix && now < entry.second; })) { refuse(1547); return; }
    if (room.passworded) {
        if (request->password.empty()) { budgets_.failed_guess(prefix, now, false); refuse(1546); return; }
        if (!completed) {
            room.claim_passwords.refresh(now);
            if (room.claim_passwords.operations >= claim_passwords_per_room || !directory_.hash_allowed(prefix, now)) { refuse(1547); return; }
            ++room.claim_passwords.operations;
            if (pending) { *pending = PasswordHashInput{request->password, room.password.salt}; return; }
        }
        const auto hashed = completed ? completed->value : password_hash(request->password, room.password.salt);
        if (!hashed || (completed && completed->salt != room.password.salt)) { refuse(1550); return; }
        if (!secret_equal(hashed.value(), room.password.hash)) { budgets_.failed_guess(prefix, now, false); refuse(1546); return; }
    }
    if (room.denied_identities.contains(request->identity)) { refuse(room_denied); return; }
    if (duplicate_identity(room, room_slots, request->identity)) { refuse(room_unavailable); return; }
    // Not on the host's list, or not that way any more: the host is not asked, and it does not count as one of the room's claims. It tells the
    // asker as much as a look, so both share the prefix's own limit.
    if (looks || !offers_that(room.offers.rows, request->faction, request->kind)) {
        if (!budgets_.look_allowed(prefix, now, claim_looks_per_minute)) refuse(1547);
        else if (looks) sink_.close(connection, claim_offers_message(room.offers));
        else refuse(claim_seat_taken);
        return;
    }
    const auto number = ++room.claim_sequence;
    // A host too slow to take the notice loses the claim, never its connection.
    if (!sink_.try_send(room.slots[0].connection, claim_notice_message(number, *request))) { refuse(claim_host_away); return; }
    ++room.claims_seen.operations;
    room.claim = Claim{number, connection, request->identity, prefix, now + options_.claim_answer_time};
    claimants_[connection] = {id, prefix};
    sink_.send(connection, claim_numbers_message(Kind::claim_parked, {static_cast<std::uint32_t>(options_.claim_answer_time.count())}));
}
void RoomService::end_claim(Room& room, unsigned reason, bool tell_newcomer) {
    if (!room.claim) return;
    const auto claim = *std::exchange(room.claim, std::nullopt);
    claimants_.erase(claim.connection);
    if (tell_newcomer) sink_.close(claim.connection, refusal(reason));
    if (host_attached(room)) sink_.try_send(room.slots[0].connection, claim_numbers_message(Kind::claim_closed, {claim.number, reason, 0}));
}
void RoomService::pause_prefix(Room& room, const std::string& prefix, Time now) {
    if (room.refused_prefixes.size() >= claim_refused_prefixes) room.refused_prefixes.pop_front();
    room.refused_prefixes.emplace_back(prefix, now + claim_refused_pause);
}
void RoomService::poll_claims(Room& room, Time now) {
    while (!room.refused_prefixes.empty() && now >= room.refused_prefixes.front().second) room.refused_prefixes.pop_front();
    if (!room.claim || now < room.claim->ends) return;
    pause_prefix(room, room.claim->prefix, now);
    end_claim(room, claim_unanswered);
}

// ---- List of running games --------------------------------------------------------------------------------------------
Bytes RoomService::running_page(const std::string& after, std::uint32_t limit) const {
    std::vector<const Room*> rows; std::string next;
    for (auto it = rooms_.upper_bound(after); it != rooms_.end(); ++it) {
        const auto& room = it->second;
        if (room.state != GnsRoomState::locked || !room.claims_on || room.free_seats == 0 || !host_attached(room)
            || room.listing.name.empty()) continue;
        if (rows.size() == limit) { next = rows.back()->id; break; }
        rows.push_back(&room);
    }
    auto reply = message(Kind::running_page); u32(reply, running_list_version); string(reply, next); u32(reply, static_cast<std::uint32_t>(rows.size()));
    for (const auto* room : rows) {
        auto text = room->listing;
        text.occupancy = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::count_if(room->slots.begin(), room->slots.end(),
            [](const Slot& slot) { return slot.state == State::attached; })));
        text.map = room->offers.campaign;
        text.build = room->offers.build;
        text.content = room->offers.content;
        text.host_name = running_host_name; // the row names nobody
        string(reply, room->id); metadata(reply, text); u32(reply, room->passworded ? 1 : 0); u32(reply, room->free_seats);
    }
    return reply;
}
} // namespace eawr::net::relay
