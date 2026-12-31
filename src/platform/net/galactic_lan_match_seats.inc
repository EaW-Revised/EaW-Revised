// Included inside GalacticLanMatch::State; simulation thread only, except where mutex_ is named.
// Hot join (#11147): the seat table of a running match grows by one row, for a player who takes no seat a human left. The row is agreed
// apart from the join: a join that fails leaves it empty, and the next newcomer uses it. Nothing here touches the simulation: it learns
// of the seat when the newcomer's return is committed (seat_admission).
//
// The host names the row and a tick that nobody can have completed without a batch it sends later. Every player takes the row at that
// tick, so at a recovery fence everybody has the same table. Whoever holds a row tells each player it has a link to until that player
// has answered, so the row also reaches somebody when the host is gone, or who was away. A row that arrives late gives the same table.
//
// Whose word counts: the host names rows, nobody else, and tells only those it named or has in its table. Between players who play, others
// are heard only once the host is out, on the terms of row_vouched. A player on its way back keeps the word of who serves it apart
// (served_rows_): such a row enters its table only with a committed return. Everything else is dropped and changes nothing here.
struct SeatRow {
    net::GalacticTableRow row;
    bool taken{};          // in the table of this match
    bool in_use{};         // a player who is not in the match: the host named somebody on this row, so everybody who plays has it
    net::MeshSeats told{}; // the players known to hold it
    std::array<std::optional<std::uint64_t>, net::max_match_seats> asked_ms{};
};
struct SeatRowRequest {
    std::uint32_t slot{};
    std::promise<std::optional<net::PeerIndex>> result;
};
static constexpr std::uint64_t seat_row_retry_ms = 1'000;
static constexpr std::uint64_t seat_row_margin = 64; // ticks a row from another player may lie ahead, beside the input delay
std::vector<SeatRow> seat_rows_; // in the order of the table
std::optional<SeatRowRequest> seat_row_press_; // guarded by mutex_
std::optional<SeatRowRequest> seat_row_opening_;
net::MeshSeats seat_rows_refused_{}; // whose bad rows the log names already
// What the player who serves this one's return said about rows this one does not hold, and who else said the same. It belongs to that one
// attempt: a wrong row is gone with it. Nobody gets an answer to it, so they go on telling it, also in the next attempt.
struct ServedRows { std::uint64_t attempt{}; std::vector<SeatRow> rows; };
ServedRows served_rows_;

// A row of this table that nobody has played in yet: no player to wait for, to repair a link to or to name as gone.
[[nodiscard]] bool vacant_seat(const net::PeerIndex peer) const {
    // A new person's own match begins with such a row in its table: its entry says that nobody is there.
    if (!(options_.entry && lists(options_.entry->away, options_.seats[peer].seat))
        && std::none_of(seat_rows_.begin(), seat_rows_.end(), [&](const auto& held) { return held.taken && held.row.row == peer; })) return false;
    const auto seats = adapter_->game().galaxy().seats();
    return std::none_of(seats.begin(), seats.end(), [&](const auto& seat) { return seat.seat_id == options_.seats[peer].seat; });
}
// The host's removals need a room that can deny a player, and three players with a seat, here or away; a vacant row is none.
[[nodiscard]] bool may_remove_players() const {
    if (!options_.kick_seat || transport_.self() != 0) return false;
    std::size_t players{};
    for (net::PeerIndex peer = 0; peer < options_.seats.size(); ++peer) if (!vacant_seat(peer)) ++players;
    return players >= 3;
}
void tell_seat_row(const net::GalacticTableRow& row, const net::PeerIndex peer, const bool answer) {
    if (transport_.link(peer) == net::LinkState::open) static_cast<void>(transport_.send(peer, net::encode_galactic_table_row({row, answer})));
}
// This player's own match is over, or it is on its way back: its table follows the package it returns with.
[[nodiscard]] bool own_match_stopped() const {
    return failed_ || (recovery_incident_ && recovery_incident_->target == transport_.self());
}
[[nodiscard]] bool serves_my_return(const net::PeerIndex peer) const {
    return recovery_incident_ && recovery_incident_->target == transport_.self() && recovery_incident_->source == peer;
}
// Somebody else who is in the match now.
[[nodiscard]] bool plays_beside_me(const net::PeerIndex peer) const {
    return peer != transport_.self() && !vacant_seat(peer)
        && std::find(view_.departed.begin(), view_.departed.end(), options_.seats[peer].seat) == view_.departed.end();
}
// The running return of this player, or 0. From its vote on the table is the one that was voted on.
[[nodiscard]] std::uint64_t own_return() const {
    return recovery_incident_ && recovery_incident_->target == transport_.self() ? recovery_incident_->epoch : 0;
}
[[nodiscard]] bool own_return_voted() const {
    return own_return() && (recovery_incident_->voted || recovery_incident_->commit_seen || recovery_incident_->local_published || recovery_incident_->publication);
}
// Whether a row this peer does not hold may come from `from`. A sender who is not heard gets no answer and tells it again.
[[nodiscard]] bool hears_row_from(const net::PeerIndex from) const {
    if (own_match_stopped()) return from == 0; // see hear_served_row for the others
    if (from == 0) return !out_of_match(0);
    return transport_.self() != 0 && out_of_match(0) && !out_of_match(from);
}
// Whether the row may enter the table of a player who plays: on the host's word, or, once the host is out of the match, when everybody
// who plays holds the same row.
[[nodiscard]] bool row_vouched(const SeatRow& held) const {
    if (held.told & net::mesh_seat(0)) return true;
    if (transport_.self() == 0 || !out_of_match(0)) return false;
    for (net::PeerIndex peer = 1; peer < options_.seats.size(); ++peer) if (plays_beside_me(peer) && !(held.told & net::mesh_seat(peer))) return false;
    return true;
}
// The row `row` that is known and not in the table yet.
[[nodiscard]] const net::GalacticTableRow* waiting_row(const net::PeerIndex row) const {
    if (own_return() && served_rows_.attempt == own_return()) for (const auto& served : served_rows_.rows) if (served.row.row == row) return &served.row;
    for (const auto& held : seat_rows_) if (!held.taken && held.row.row == row) return &held.row;
    return nullptr;
}
// The seat id the host gives row `row`: one more than every seat of the campaign and of the table before it.
[[nodiscard]] std::optional<sim::SeatId> seat_of_new_row(const net::PeerIndex row) const {
    std::uint32_t highest{};
    for (const auto& seat : adapter_->game().galaxy().seats()) highest = std::max(highest, seat.seat_id.value);
    for (const auto& seat : options_.seats) highest = std::max(highest, seat.seat.value);
    for (auto before = static_cast<net::PeerIndex>(options_.seats.size()); before < row; ++before)
        if (const auto* waiting = waiting_row(before)) highest = std::max(highest, waiting->seat.value);
    if (highest == std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
    return sim::SeatId{highest + 1};
}
// Whether the row is one the host could have named: the seat it would give, and a slot of the room that no other row has.
[[nodiscard]] bool row_fits(const net::GalacticTableRow& row, const net::PeerIndex from) const {
    if (row.row >= net::max_match_seats || row.slot >= net::max_match_seats || seat_of_new_row(row.row) != row.seat
        || (options_.room && lists_slot(options_.room->slots, row.slot))) return false;
    for (auto before = static_cast<net::PeerIndex>(options_.seats.size()); before < row.row; ++before)
        if (const auto* waiting = waiting_row(before); waiting && waiting->slot == row.slot) return false;
    // A returner looks at `since` when it knows the game it returns to (agreed_row).
    return from == 0 || own_match_stopped() || row.since <= adapter_->completed_tick() + seat_row_margin + session_->input_delay();
}
[[nodiscard]] static bool lists_slot(const std::vector<net::PeerIndex>& slots, const std::uint32_t slot) {
    return std::find(slots.begin(), slots.end(), slot) != slots.end();
}
// The row is dropped and its sender gets no answer. The match goes on as if it had not been sent.
void refuse_seat_row(const net::PeerIndex from) {
    if (seat_rows_refused_ & net::mesh_seat(from)) return;
    seat_rows_refused_ = static_cast<net::MeshSeats>(seat_rows_refused_ | net::mesh_seat(from));
    recovery_trace("seat-row-refused", RecoveryRefusal::seat_binding, from, __builtin_LINE());
}
// A row from another player than the host, for a player on its way back who does not hold it.
void hear_served_row(const net::GalacticTableRow& row, const net::PeerIndex from) {
    if (!own_return()) return;
    if (served_rows_.attempt != own_return()) served_rows_ = {own_return(), {}};
    auto& rows = served_rows_.rows;
    if (const auto known = std::find_if(rows.begin(), rows.end(), [&](const auto& served) { return served.row == row; }); known != rows.end()) {
        known->told = static_cast<net::MeshSeats>(known->told | net::mesh_seat(from));
        return;
    }
    if (!serves_my_return(from) || own_return_voted() || !options_.open_seat_row || recovery_split_ || row.row < options_.seats.size()) return;
    if (!row_fits(row, from)) return refuse_seat_row(from);
    for (auto before = static_cast<net::PeerIndex>(options_.seats.size()); before < row.row; ++before) if (!waiting_row(before)) return; // told again
    std::erase_if(rows, [&](const auto& served) { return served.row.row >= row.row; });
    rows.push_back({row, false, false, net::mesh_seat(from), {}});
}
// The row of this return's package that this player's table does not have, once it may count on it: from the host itself, or from everybody
// who takes part in the return. It is a row nobody plays on (for one that somebody plays on see in_use), and it was in the table at the
// tick the package ends with, so a tick far ahead never gets in.
[[nodiscard]] const SeatRow* agreed_row(const RecoveryIncident& incident, const net::PeerIndex row) const {
    const auto& package = *incident.package;
    const auto& peers = package.session_frontier->peers;
    if (row >= package.seats.size() || row >= peers.size() || !peers[row].departed) return nullptr;
    const auto counts = [&](const SeatRow& held) {
        if (held.taken || held.row.row != row || held.row.seat != package.seats[row].seat || !package.seats[row].may_submit
            || held.row.since > package.frontier.completed_tick) return false;
        if (transport_.self() != 0 && (held.told & net::mesh_seat(0))) return true;
        if (!(held.told & net::mesh_seat(incident.source))) return false;
        for (net::PeerIndex peer = 0; peer < peers.size(); ++peer)
            if (peer != transport_.self() && !peers[peer].departed && !(held.told & net::mesh_seat(peer))) return false;
        return true;
    };
    if (served_rows_.attempt == incident.epoch) for (const auto& served : served_rows_.rows) if (counts(served)) return &served;
    for (const auto& held : seat_rows_) if (counts(held)) return &held;
    return nullptr;
}
// Whether this player can have the table of the return it is in. Nothing is taken for that before the commit.
[[nodiscard]] bool return_table_agreed(const RecoveryIncident& incident) const {
    if (!incident.package || !incident.package->session_frontier || incident.package->seats.size() < options_.seats.size()) return false;
    for (auto row = static_cast<net::PeerIndex>(options_.seats.size()); row < incident.package->seats.size(); ++row) if (!agreed_row(incident, row)) return false;
    return true;
}
// The return is committed: everybody voted on this table. False when the transport or the session cannot take it.
[[nodiscard]] bool take_return_rows(const RecoveryIncident& incident) {
    while (options_.seats.size() < incident.package->seats.size()) {
        const auto* agreed = agreed_row(incident, static_cast<net::PeerIndex>(options_.seats.size()));
        if (!agreed) return false;
        const SeatRow next = *agreed;
        auto at = std::find_if(seat_rows_.begin(), seat_rows_.end(), [](const auto& held) { return !held.taken; });
        if (at != seat_rows_.end() && at->row == next.row) at->told = static_cast<net::MeshSeats>(at->told | next.told);
        else {
            if (at != seat_rows_.end() && seat_row_opening_) { seat_row_opening_->result.set_value(std::nullopt); seat_row_opening_.reset(); }
            std::erase_if(seat_rows_, [](const auto& held) { return !held.taken; }); // the match has another row in that place
            seat_rows_.push_back(next); at = std::prev(seat_rows_.end());
        }
        const auto taken = take_seat_row(*at);
        const bool done = taken && taken.value();
        recovery_trace("seat-row-returned", done ? RecoveryRefusal::none : RecoveryRefusal::seat_binding, next.row.row, __builtin_LINE());
        if (!done) return false;
    }
    return true;
}
void receive_seat_row(const net::Received& frame) {
    const auto decoded = net::decode_galactic_table_row(frame.frame);
    if (!decoded) { recovery_notice(RecoveryRefusal::malformed); return; }
    const auto& row = decoded.value().row;
    const auto from = frame.from;
    const bool heard = hears_row_from(from);
    auto held = std::find_if(seat_rows_.begin(), seat_rows_.end(), [&](const auto& other) { return other.row.row == row.row; });
    if (held == seat_rows_.end() || held->row != row) {
        if (decoded.value().answer) return; // about a row this peer named: it brings none
        if (own_match_stopped() && from != 0) return hear_served_row(row, from);
        if (!heard || own_return_voted()) return;
        if (row.row < options_.seats.size()) {
            // A new person's own match began with this row in its table. No other row that is in the table can be named anew.
            if (held != seat_rows_.end() || !options_.entry || options_.seats[row.row].seat != row.seat
                || (options_.room && options_.room->slots.at(row.row) != row.slot)) return refuse_seat_row(from);
            seat_rows_.push_back({row, true, false, {}, {}});
        } else {
            // Only the next row can be new; a later one is told again once this peer has the ones before it.
            const auto waiting = std::count_if(seat_rows_.begin(), seat_rows_.end(), [](const auto& other) { return !other.taken; });
            if (held == seat_rows_.end() && row.row != options_.seats.size() + static_cast<std::size_t>(waiting)) return;
            if (!options_.open_seat_row || recovery_split_) return;
            // Until a row is in the table, the word of the host stands above what is held.
            if ((held != seat_rows_.end() && from != 0) || !row_fits(row, from)) return refuse_seat_row(from);
            seat_rows_.erase(held, seat_rows_.end()); // the ones after it are not in the table either, and are told again
            seat_rows_.push_back({row, false, false, {}, {}});
        }
        held = std::prev(seat_rows_.end());
    } else if (from == 0 && !heard && !held->taken) return; // a host who is out of the match names nothing any more
    held->told = static_cast<net::MeshSeats>(held->told | net::mesh_seat(from));
    if (!decoded.value().answer) tell_seat_row(row, from, true);
}
// The host: whether the table can get one more row now. Not while the next newcomer can have a vacant one; somebody on the way in has theirs.
[[nodiscard]] bool may_open_row() const {
    return transport_.self() == 0 && options_.open_seat_row && !failed_ && !recovery_split_ && !recovery_quarantined_
        && options_.seats.size() < galactic::galactic_max_human_seats
        && std::all_of(seat_rows_.begin(), seat_rows_.end(), [&](const auto& held) { return held.taken && !row_can_be_given(held.row.row); });
}
// The slots of the room that no row of the table has, lowest first.
[[nodiscard]] std::vector<std::uint32_t> spare_room_slots() const {
    std::vector<std::uint32_t> spare;
    if (options_.room) for (std::uint32_t slot = 1; slot < options_.room->size; ++slot)
        if (std::find(options_.room->slots.begin(), options_.room->slots.end(), slot) == options_.room->slots.end()) spare.push_back(slot);
    return spare;
}
// The host: names the next row for this slot of the room.
[[nodiscard]] bool announce_seat_row(const std::uint32_t slot) {
    if (!may_open_row() || slot >= net::max_match_seats) return false;
    const auto row = static_cast<net::PeerIndex>(options_.seats.size());
    const auto seat = seat_of_new_row(row);
    // The batch of the tick before `since` is sent after this row on every stream of the host.
    const auto since = std::max(session_->next_seal(), adapter_->completed_tick()) + 8;
    if (!seat || since >= options_.final_tick_count) return false;
    seat_rows_.push_back({{row, slot, *seat, since}, false, false, net::mesh_seat(0), {}});
    recovery_trace("seat-row-announced", RecoveryRefusal::none, seat_rows_.back().row.row, __builtin_LINE());
    return true;
}
// Whether this peer's table may grow now.
[[nodiscard]] bool seat_row_due(const SeatRow& next) {
    const auto& row = next.row;
    // Somebody whose own match is over, or a new person before the match it comes in with is agreed. A row the host named somebody on is
    // taken at once: the return needs the link to that person, and everybody who plays holds the row. Any other row comes with the table
    // of a committed return (take_return_rows): an attempt that fails leaves the table as it was.
    if (own_match_stopped()) return !own_return_voted() && (next.told & net::mesh_seat(0))
        && std::any_of(seat_rows_.begin(), seat_rows_.end(), [&](const auto& held) { return held.in_use && held.row.row >= row.row; });
    if (!row_vouched(next)) return false;
    if (adapter_->completed_tick() < row.since || recovery_rollback_) return false;
    if (!recovery_incident_) return true;
    auto& incident = *recovery_incident_;
    // At the fence everybody still has the old table; it grows when that return is over.
    if (incident.voted || incident.commit_seen || incident.commit_sent || incident.local_published || incident.publication
        || (incident.barrier && adapter_->completed_tick() >= *incident.barrier)) return false;
    // A return this peer serves was started on the smaller table: it is asked for again.
    if (incident.source == transport_.self() && incident.package) stop_live_recovery(RecoveryRefusal::busy);
    return true;
}
// False when the table cannot take the row or the room has no such slot free: nothing has changed then, and the match goes on without it.
core::Result<bool> take_seat_row(SeatRow& held) {
    const auto& row = held.row;
    const std::lock_guard lock(mutex_); // the UI thread reads the table's size
    const net::PeerSeat seat{row.seat, true};
    // All of it before the transport grows: from there on there is no way back.
    if (row.row != options_.seats.size() || transport_.peer_count() != row.row || options_.seats.size() >= galactic::galactic_max_human_seats
        || !session_->may_add_vacant_seat(seat) || !options_.open_seat_row(row.row, row.slot)) return core::Result<bool>::success(false);
    if (auto grown = session_->add_vacant_seat(seat, row.since); !grown) return core::Result<bool>::failure(grown.error());
    options_.seats.push_back(seat);
    if (options_.room) options_.room->slots.push_back(row.slot);
    if (recovery_log_) recovery_log_->add_seat(seat);
    held.taken = true;
    return core::Result<bool>::success(true);
}
core::Result<void> service_seat_rows(const std::uint64_t now) {
    if (recovery_quarantined_ || recovery_split_) return core::Result<void>::success();
    // The host is in the match: what others said while it was not, and nobody could take, is void. It tells every row of its own.
    if (!own_match_stopped() && !out_of_match(0)) std::erase_if(seat_rows_, [](const auto& held) { return !held.taken && !(held.told & net::mesh_seat(0)); });
    {
        const std::lock_guard lock(mutex_);
        if (seat_row_press_) {
            if (seat_row_opening_) seat_row_press_->result.set_value(std::nullopt);
            else seat_row_opening_ = std::move(*seat_row_press_);
            seat_row_press_.reset();
            if (seat_row_opening_ && !announce_seat_row(seat_row_opening_->slot)) { seat_row_opening_->result.set_value(std::nullopt); seat_row_opening_.reset(); }
        }
    }
    for (auto held = seat_rows_.begin(); held != seat_rows_.end(); ++held) {
        if (held->taken) continue;
        if (!seat_row_due(*held)) break;
        const auto taken = take_seat_row(*held);
        if (!taken) return core::Result<void>::failure(taken.error());
        recovery_trace("seat-row-taken", taken.value() ? RecoveryRefusal::none : RecoveryRefusal::seat_binding, held->row.row, __builtin_LINE());
        if (taken.value()) continue;
        seat_rows_.erase(held, seat_rows_.end());
        if (seat_row_opening_) { seat_row_opening_->result.set_value(std::nullopt); seat_row_opening_.reset(); }
        break;
    }
    for (auto& held : seat_rows_) for (net::PeerIndex peer = 0; peer < options_.seats.size(); ++peer) {
        if (peer == transport_.self() || (held.told & net::mesh_seat(peer)) || transport_.link(peer) != net::LinkState::open
            || (held.asked_ms[peer] && now < *held.asked_ms[peer] + seat_row_retry_ms)) continue;
        held.asked_ms[peer] = now;
        tell_seat_row(held.row, peer, false);
    }
    // The return this player is in was served from a table without a row this player took meanwhile: ask again, before any vote.
    if (recovery_incident_ && recovery_incident_->target == transport_.self() && recovery_incident_->package && !recovery_incident_->voted
        && recovery_incident_->package->seats.size() < options_.seats.size()) stop_live_recovery(RecoveryRefusal::busy);
    // The row is open once everybody who plays holds it.
    if (seat_row_opening_ && !seat_rows_.empty() && seat_rows_.back().taken) {
        const auto& held = seat_rows_.back();
        for (net::PeerIndex peer = 0; peer < held.row.row; ++peer)
            if (plays_beside_me(peer) && !(held.told & net::mesh_seat(peer))) return core::Result<void>::success();
        seat_row_opening_->result.set_value(held.row.row); seat_row_opening_.reset();
    }
    return core::Result<void>::success();
}
