// Included inside GalacticLanMatch::State, after the recovery service; everything runs on the simulation thread.
// Hot join C3: a new person takes a seat that a human left (docs/galactic-mp-recovery.md, "A new person on a free seat"). The host
// asks every active player to keep the seat's former person out, hands the seat over with one fresh key per pair, gives the new
// person the entry over its host link, and then is the source of an ordinary return. Between the asking and the handover the room
// decides: until it shows the new person on the seat, the former player's keys and records stay as they are.
using SeatRefusal = net::GalacticSeatRefusal;
using EntryStage = GalacticLanEntryStage;
static constexpr std::uint64_t entry_resend_ms = 3'000;    // an unanswered message is sent again
static constexpr std::uint64_t entry_ask_ms = 10'000;      // the players' answers, counted from the host's yes
static constexpr std::uint64_t entry_turn_ms = 5'000;      // of those: how long a second person waits for the first one's keys
static constexpr std::uint64_t entry_confirm_ms = 30'000;  // the room's decision after the players' yes
static constexpr std::uint64_t entry_connect_ms = 35'000;  // one first link: the transport's own 30 s and some room
static constexpr unsigned entry_connect_tries = 3;
static constexpr std::uint64_t entry_lost_ms = 60'000;     // a host link that stays down after the entry
static constexpr std::uint64_t entry_whole_ms = 1'800'000; // loading and returning, battles not counted
static constexpr std::uint64_t entry_links_ms = 20'000;    // the new person's links to everybody, before the fence
static constexpr std::uint64_t entry_silent_ms = 3'000;    // at the fence: gone from the relay and not a word from it
// What a person on the way in may cost the others, counted by the host: its own client counts too, but that one may be changed. The time the
// match stood still for it, all fences together, is at most four completeness timeouts, as long as one fence may last.
static constexpr unsigned entry_fence_tries = 3, entry_return_tries = 16; // fences that ended without a join; returns, twice what its client makes
static constexpr std::size_t entry_fences_all = 6;                       // such fences of all people within entry_fences_ms; then the next has to wait
static constexpr std::uint64_t entry_fences_ms = 600'000;

// One message to one player until it is answered.
struct SeatMessage {
    net::RejoinNonce key{};
    std::optional<std::uint64_t> sent;
    bool answered{};
    bool both_new{}; // between two people who were on the way in together: see pair_ready
    [[nodiscard]] bool due(const std::uint64_t now) const { return !answered && (!sent || now < *sent || now - *sent >= entry_resend_ms); }
    ~SeatMessage() { net::erase_reconnect_secret(key); }
    SeatMessage() noexcept {} // user-provided, as for RecoveryRollback: the enclosing class is still incomplete here
    SeatMessage(const SeatMessage&) = default;
    SeatMessage& operator=(const SeatMessage&) = default;
};
// Host: the seat's latest handover and who still has to hear of it (a player who was away gets it on the way back).
// `missed`: the players who were away when the new person came in, and whether they have been told since their link opened.
struct SeatHandover { net::GalacticSeatHandover message; std::map<net::PeerIndex, SeatMessage> players; std::map<net::PeerIndex, bool> missed; };
// Host: the setup offer and the base this match holds, on their way to the new person. Any base of the match will do: the new person only
// builds its game and scene from it, and its return replaces the state. So nobody is held and nothing is captured for it.
struct FirstBase {
    FirstBase(net::MessageTransport& raw, const net::PeerIndex peer) : pair(raw, 0, peer) {}
    ~FirstBase() { transfer.detach(pair); }
    FirstBase(const FirstBase&) = delete;
    FirstBase& operator=(const FirstBase&) = delete;
    RecoveryPair pair;
    net::GalacticCheckpointTransfer transfer{true};
};
// Host: one entry. Several can run, each on its own seat with its own epoch; only one at a time is before `loading`, so the relay, the
// players' answers and the first keys always concern one person.
struct SeatEntry {
    GalacticLanNewcomer person;
    std::uint64_t number{}; // of the request, for a cancel
    net::PeerIndex peer{};
    std::uint64_t epoch{}, began{}, stage_began{}, limit_from{}, seen{};
    unsigned tries{};
    EntryStage stage{EntryStage::asking};
    std::optional<std::promise<GalacticLanSeatAnswer>> result;
    std::map<net::PeerIndex, SeatMessage> asked;
    net::GalacticSeatEntry entry;
    SeatMessage delivery;             // of `entry`
    std::unique_ptr<FirstBase> base;  // while it is under way
    bool base_sent{};
    std::optional<std::uint64_t> link_lost;
    bool reached{};                   // its first link was open in this try
    SeatRefusal stop{};               // decided in a message handler, acted on by the next pass
    bool awake{};                     // its own match runs: it has asked for a return
    unsigned fences{}, returns{};     // that ended without a join
    std::uint64_t held_ms{};          // how long the match stood still at those fences
    SeatEntry() noexcept {}
    SeatEntry(SeatEntry&&) = default;
    ~SeatEntry() { erase_keys(); }
    void erase_keys() noexcept { for (auto& row : entry.rows) net::erase_reconnect_secret(row.key); }
    [[nodiscard]] bool handed_over() const { return stage != EntryStage::asking && stage != EntryStage::confirming; }
};
// Host: the newest retained base without a battle in it, for a new person's first base. The match's own base may be a save made during
// a battle, or at its prompt; a copy of that never goes to somebody new while an older one will do.
struct EntryBase { net::GalacticRecoveryAnchor anchor; net::RecoveryDigest digest; std::shared_ptr<const std::vector<std::uint8_t>> bytes; };
struct SeatEntryBegin { GalacticLanNewcomer person; std::promise<GalacticLanSeatAnswer> result; std::uint64_t number{}; std::optional<std::uint64_t> since{}; };
// Every peer: the new person a seat was handed to. Kept after the join; it goes on being that seat's person.
// `finished`: the host's word to a player who was away that this person did come in (it may have left again since).
struct NewPerson { std::uint64_t epoch{}; GalacticLanJoined who; bool joined{}, ended{}, finished{}; galactic::PlayerId player{}; };
struct HeldSeat { net::PeerIndex peer{}; std::uint64_t epoch{}; };

std::optional<SeatEntryBegin> entry_begin_; // guarded by mutex_, as the next four
std::uint64_t entry_requests_{};            // requests so far
std::uint64_t entry_cancelled_{};           // the requests up to this one are cancelled
std::map<std::uint32_t, std::uint64_t> seat_cancelled_; // the same for one seat
bool entries_closed_{};                     // the live session is ending: no request gets in any more
std::map<net::PeerIndex, SeatEntry> entries_; // by the seat they are for
std::deque<std::uint64_t> newcomer_fences_;   // host: when the latest fences for new people ended without a join
std::optional<EntryBase> entry_base_;
std::map<net::PeerIndex, SeatHandover> handed_;
std::uint64_t last_handover_epoch_{net::galactic_pair_epoch};
std::set<std::string> used_identities_; // host: of every entry so far and of the players whose seat was given away
std::map<net::PeerIndex, NewPerson> new_people_;
std::optional<HeldSeat> held_seat_;
std::deque<net::GalacticSeatHandover> handovers_; // received and not applied yet
bool joining_{};                                  // this match is a new person's own, not in the match yet
std::optional<std::uint64_t> own_host_lost_;
bool said_goodbye_{};                             // see leave_before_the_first_pass

void entry_trace(const std::string_view what, const SeatRefusal reason, const net::PeerIndex peer, const std::string& detail = {}) {
    if (!diagnostics_.sink || !adapter_) return;
    diagnostics_.seat = transport_.self(); diagnostics_.tick = adapter_->completed_tick();
    diagnostics_.emit(what, net::galactic_seat_refusal_reason(reason), peer, detail);
}
// Over the relay, not on a LAN. A match from the lobby has the room's rules in its session, not in its own options.
[[nodiscard]] bool in_relay_room() const { return session_->recovery_options().mesh.has_value(); }
[[nodiscard]] static bool lists(const std::vector<sim::SeatId>& seats, const sim::SeatId seat) {
    return std::find(seats.begin(), seats.end(), seat) != seats.end();
}
// The seat's last person may not return any more: a quit, a removal, an entry that ended.
[[nodiscard]] bool seat_closed(const net::PeerIndex peer) const { return lists(recovery_quit_seats_, options_.seats[peer].seat); }
[[nodiscard]] bool seat_empty(const net::PeerIndex peer) const { return vacant_seat(peer) || lists(view_.departed, options_.seats[peer].seat); }
[[nodiscard]] bool coming_in(const net::PeerIndex peer) const {
    const auto at = new_people_.find(peer);
    return at != new_people_.end() && !at->second.joined && !at->second.ended;
}
[[nodiscard]] SeatEntry* entry_of(const net::PeerIndex peer) {
    const auto at = entries_.find(peer);
    return at == entries_.end() ? nullptr : &at->second;
}
// The person who has no keys yet. The next one waits for it.
[[nodiscard]] bool entry_opens() const {
    return std::any_of(entries_.begin(), entries_.end(), [](const auto& row) { return !row.second.handed_over() || row.second.stage == EntryStage::connecting; });
}
// Seats are admitted in the order of the table. A person on a vacant row waits while somebody on an earlier one is still on the way in...
[[nodiscard]] bool waits_for_earlier_row(const net::PeerIndex peer) const {
    return vacant_seat(peer) && std::any_of(entries_.begin(), entries_.end(), [&](const auto& row) {
        return options_.seats[row.first].seat < options_.seats[peer].seat && vacant_seat(row.first); });
}
// ...and an earlier row nobody is on is not given away meanwhile. Once a later one plays, it stays empty for good.
[[nodiscard]] bool row_can_be_given(const net::PeerIndex peer) const {
    const auto seat = options_.seats[peer].seat;
    const auto known = adapter_->game().galaxy().seats();
    return vacant_seat(peer) && !entries_.contains(peer)
        && std::all_of(known.begin(), known.end(), [&](const auto& row) { return row.seat_id < seat; })
        && std::none_of(entries_.begin(), entries_.end(), [&](const auto& row) { return seat < options_.seats[row.first].seat && vacant_seat(row.first); });
}
[[nodiscard]] std::vector<sim::SeatId> table_seats() const {
    std::vector<sim::SeatId> seats;
    for (const auto& row : options_.seats) seats.push_back(row.seat);
    return seats;
}
// Whether the simulation has this seat: a person who comes to it rejoins. Otherwise the seat is admitted (WGS-P12).
[[nodiscard]] bool knows_seat(const campaign::GameSession& game, const net::PeerIndex peer) const {
    const auto seats = game.galaxy().seats();
    return std::any_of(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == options_.seats[peer].seat; });
}
// The one command that admits the new person of this row now. Every player builds it from the same seat table and the faction of the
// same handover; a failure means that nobody can be admitted at this tick.
[[nodiscard]] core::Result<net::SeatInput> seat_admission(const campaign::GameSession& game, const net::PeerIndex peer) const {
    using Made = core::Result<net::SeatInput>;
    galactic::PlayerId player{};
    if (peer == transport_.self()) { if (options_.entry) player = options_.entry->player; }
    else if (const auto at = new_people_.find(peer); at != new_people_.end() && !at->second.ended) player = at->second.player;
    auto planned = game.plan_seat_admission(player, options_.seats[peer].seat);
    if (!planned) return Made::failure(planned.error());
    const auto& command = planned.value();
    const sim::SeatCommandKey key{command.key.tick, command.key.seat, command.key.sequence};
    auto bytes = net::encode_galactic_input(key, command.payload);
    if (!bytes) return Made::failure(bytes.error());
    return Made::success(net::SeatInput{key, std::move(bytes).value()});
}
// Whether the campaign has room for one more human on this faction. It looks at the seats only, so a battle does not matter here.
[[nodiscard]] bool faction_open(const net::PeerIndex peer, const galactic::PlayerId player) const {
    const auto& galaxy = adapter_->game().galaxy();
    const std::array players{player};
    const auto command = galactic::plan_seat_admissions(galaxy.seats(), players, adapter_->completed_tick()).front();
    return !galaxy.seat_admission_refusal(options_.seats[peer].seat, std::get<galactic::SeatAdmit>(command.payload));
}
// The factions one more person can come to beside the humans who play them now (hot join A3). A faction with a seat in `free` is not
// among them: that seat is offered instead. The campaign's own rules decide (at most eight human seats, departed ones included).
[[nodiscard]] std::vector<galactic::PlayerId> shared_factions(const std::vector<sim::SeatId>& free) const {
    const auto& galaxy = adapter_->game().galaxy();
    const auto seats = galaxy.seats();
    std::vector<galactic::PlayerId> open;
    for (const auto& seat : seats) {
        if (seat.kind != sim::SeatKind::human || !seat.active || lists(view_.departed, seat.seat_id)
            || std::find(open.begin(), open.end(), seat.player) != open.end()
            || std::any_of(seats.begin(), seats.end(), [&](const auto& other) { return other.player == seat.player && lists(free, other.seat_id); })) continue;
        const std::array players{seat.player};
        const auto command = galactic::plan_seat_admissions(seats, players, adapter_->completed_tick()).front();
        if (!galaxy.seat_admission_refusal(command.key.seat, std::get<galactic::SeatAdmit>(command.payload))) open.push_back(seat.player);
    }
    return open;
}
// The factions the computer plays that a new person can take over (hot join A4): one the campaign lets a human play, that no human
// has a seat on (a seat somebody left is given instead), and that still holds a planet.
[[nodiscard]] std::vector<galactic::PlayerId> computer_factions() const {
    const auto& galaxy = adapter_->game().galaxy();
    if (!galaxy.seat_control()) return {};
    const auto seats = galaxy.seats();
    const auto& controllers = galaxy.seat_control()->control.controllers;
    // Without a tick since the last return there is no snapshot yet; the offer does not blink for that.
    const auto holds_planet = [&](const galactic::PlayerId player) {
        if (!clock_snapshot_) return true;
        const auto planets = clock_snapshot_->planets();
        return std::any_of(planets.begin(), planets.end(), [&](const auto& planet) { return planet.owner == player; });
    };
    std::vector<galactic::PlayerId> open;
    for (const auto player : options_.playable_factions) {
        if (std::none_of(controllers.begin(), controllers.end(), [&](const auto& row) { return row.player == player && row.kind == galactic::FactionControl::ai; })
            || std::any_of(seats.begin(), seats.end(), [&](const auto& seat) { return seat.kind == sim::SeatKind::human && seat.player == player; })
            || !holds_planet(player)) continue;
        const std::array players{player};
        const auto command = galactic::plan_seat_admissions(seats, players, adapter_->completed_tick()).front();
        if (!galaxy.seat_admission_refusal(command.key.seat, std::get<galactic::SeatAdmit>(command.payload))) open.push_back(player);
    }
    return open;
}
// Admission waits for the battle result. An agreed first base can load behind the waiting dialog meanwhile.
[[nodiscard]] bool battle_unsettled() const { return adapter_->game().battle_unsettled(); }
// The target of a return that is a new person's way in. Every player knows it from the handover.
[[nodiscard]] bool new_person_returns(const net::PeerIndex peer) const {
    const auto at = new_people_.find(peer);
    return at != new_people_.end() && !at->second.joined;
}
void retain_entry_base() {
    if (transport_.self() == 0 && options_.room && recovery_log_->checkpoint_bytes() && !battle_unsettled())
        entry_base_ = EntryBase{recovery_log_->checkpoint_anchor(), recovery_log_->checkpoint_digest(), recovery_log_->checkpoint_bytes()};
}
[[nodiscard]] bool return_under_way(const net::PeerIndex peer) const {
    return (recovery_incident_ && recovery_incident_->target == peer) || (recovery_rebase_ && recovery_rebase_->target == peer);
}
[[nodiscard]] bool return_committed(const net::PeerIndex peer) const {
    return recovery_incident_ && recovery_incident_->target == peer
        && (recovery_incident_->commit_seen || recovery_incident_->commit_sent || recovery_incident_->local_published);
}
bool send_seat_frame(const net::PeerIndex peer, core::Result<std::vector<std::uint8_t>> bytes) {
    if (!bytes || transport_.link(peer) != net::LinkState::open) return false;
    const bool sent = static_cast<bool>(transport_.send(peer, bytes.value()));
    net::erase_reconnect_secret(bytes.value()); // a handover and an entry carry keys
    return sent;
}
// Nobody returns to this seat as the person it had, and its pair is retired. An attempt of theirs that is not committed ends here.
void shut_seat(const net::PeerIndex peer) {
    const auto seat = options_.seats[peer].seat;
    if (!lists(recovery_quit_seats_, seat)) recovery_quit_seats_.push_back(seat);
    if (peer == transport_.self()) return;
    if (recovery_rebase_ && recovery_rebase_->target == peer) recovery_rebase_.reset();
    if (return_under_way(peer) && !return_committed(peer)) {
        if (transport_.self() == recovery_incident_->source)
            send_recovery_refusal(peer, recovery_incident_->epoch, RecoveryRefusal::seat_binding);
        release_uncommitted_recovery(RecoveryRefusal::seat_binding);
    }
    if (options_.quarantine_recovery_peer) options_.quarantine_recovery_peer(peer);
}

// ---- every player ----

// The seat belongs to the new person from here on: the transport's pair and key, and every record of the former person that would
// keep the new one out. What the others see of the seat (chat, names, the departure notice) changes when the new person is in.
bool adopt_handover(const net::GalacticSeatHandover& row) {
    if (!options_.room || !options_.room->hand_over) return false;
    if (transport_.link(row.peer) == net::LinkState::open && options_.quarantine_recovery_peer) options_.quarantine_recovery_peer(row.peer);
    auto pair = row;
    // A new person hears here of somebody who was on the way in before it. Their pair has the number of the later entry, on both sides.
    if (options_.entry) pair.epoch = std::max(pair.epoch, options_.entry->epoch);
    const auto handed = options_.room->hand_over(pair);
    net::erase_reconnect_secret(pair.key);
    if (!handed) {
        entry_trace("seat-handover-failed", SeatRefusal::unavailable, row.peer, handed.error().code);
        return false;
    }
    std::erase(recovery_quit_seats_, row.seat);
    {
        const std::lock_guard lock(mutex_);
        auto& removed = view_.removed_by_host;
        if (const auto at = std::find(removed.begin(), removed.end(), row.seat); at != removed.end()) {
            if (static_cast<std::size_t>(at - removed.begin()) < retired_) --retired_;
            removed.erase(at);
        }
    }
    kicked_.erase(row.peer); wanted_.erase(row.peer);
    recovery_epochs_[row.peer] = RecoveryEpochs{net::galactic_entry_transfer_epoch(row.epoch)};
    if (recovery_rebased_ && recovery_rebased_->target == row.peer) recovery_rebased_.reset();
    if (row.peer < repair_peer_open_.size()) repair_peer_open_[row.peer] = false;
    if (row.peer < repair_peer_attached_.size()) repair_peer_attached_[row.peer] = false;
    session_->forget_removal(row.peer);
    if (held_seat_ && held_seat_->peer == row.peer) held_seat_.reset();
    new_people_[row.peer] = NewPerson{row.epoch, {row.seat, row.name, row.colour, row.peer, row.player}, false, false, false, row.player};
    entry_trace("seat-handed-over", SeatRefusal::none, row.peer, "epoch=" + std::to_string(row.epoch));
    return true;
}
void end_new_person(const net::PeerIndex peer) {
    if (const auto at = new_people_.find(peer); at != new_people_.end()) at->second.ended = true;
    shut_seat(peer);
}
[[nodiscard]] bool plays_faction(const sim::SeatId seat, const galactic::PlayerId player) const {
    const auto seats = adapter_->game().galaxy().seats();
    return std::any_of(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat && row.player == player; });
}
// The host's messages in order. A handover waits for its tick: a leave or a removal of the former person that this peer has not
// executed yet would otherwise fall on the new one. A stopped match has no such tick to wait for.
void apply_handovers() {
    if (held_seat_ && transport_.link(0) != net::LinkState::open) held_seat_.reset(); // the host is gone: so is its entry
    while (!handovers_.empty()) {
        const auto& row = handovers_.front();
        const auto known = new_people_.find(row.peer);
        const bool repeated = row.take && known != new_people_.end() && known->second.epoch == row.epoch;
        auto refusal = SeatRefusal::none;
        if (!repeated && !failed_) {
            if (adapter_->completed_tick() < row.tick || session_->recovery_rejoin_pending()) return;
            if (!seat_empty(row.peer) || return_under_way(row.peer)
                || (!row.take && !seat_closed(row.peer) && transport_.link(row.peer) == net::LinkState::open)) refusal = SeatRefusal::seat_taken;
            else if (vacant_seat(row.peer) ? row.player == 0 : row.player != 0 && !plays_faction(row.seat, row.player))
                refusal = SeatRefusal::invalid; // a faction belongs to a vacant row, or is the one that person was admitted with meanwhile
        }
        if (!repeated && refusal == SeatRefusal::none) {
            if (!row.take) held_seat_ = HeldSeat{row.peer, row.epoch};
            else if (!adopt_handover(row)) refusal = SeatRefusal::unavailable;
        }
        static_cast<void>(send_seat_frame(0, net::encode_galactic_seat_answer({row.epoch, row.peer, row.take, refusal})));
        net::erase_reconnect_secret(handovers_.front().key);
        handovers_.pop_front();
    }
}
// Why this peer does not serve a return of that seat now. Only the host serves a new person, and only while its entry runs.
[[nodiscard]] std::optional<RecoveryRefusal> new_person_refusal(const net::PeerIndex from) {
    if (held_seat_ && held_seat_->peer == from) return RecoveryRefusal::busy;
    auto* entry = entry_of(from);
    if (entry && !entry->handed_over()) return RecoveryRefusal::busy;
    const auto at = new_people_.find(from);
    if (at == new_people_.end() || at->second.joined) return std::nullopt;
    if (transport_.self() != 0) return RecoveryRefusal::unavailable;
    if (!entry) return RecoveryRefusal::seat_binding;
    if (entry->stage == EntryStage::connecting || entry->base || !entry->base_sent) return RecoveryRefusal::busy; // it has no game to return with yet
    entry->awake = true;
    if (waits_for_earlier_row(from) || misses_a_new_player(from)) return RecoveryRefusal::busy;
    while (!newcomer_fences_.empty() && recovery_now_ - std::min(recovery_now_, newcomer_fences_.front()) >= entry_fences_ms) newcomer_fences_.pop_front();
    if (newcomer_fences_.size() >= entry_fences_all) return RecoveryRefusal::busy; // the players have stood still often enough for now
    if (battle_unsettled()) return RecoveryRefusal::battle_running;
    if (vacant_seat(from) && !seat_admission(adapter_->game(), from)) return RecoveryRefusal::busy; // not at this tick
    return std::nullopt;
}
// A battle that came up after the request: nobody new comes in while it lasts. The source lets the attempt go, before the fence and also
// at its barrier, where nobody has voted yet; the new person asks again and it costs no attempt. True: the attempt has ended.
bool battle_stops_new_person(const RecoveryIncident& incident) {
    if (transport_.self() != incident.source || incident.expected || !new_person_returns(incident.target) || !battle_unsettled()) return false;
    if (recovery_rebase_ && recovery_rebase_->target == incident.target) recovery_rebase_.reset(); // announced, and not taken yet
    stop_live_recovery(RecoveryRefusal::battle_running);
    return true;
}
// The players stand still from the fence to the release. A new person who drops out in that time does not hold them until a deadline: the
// host lets the attempt go as soon as it knows. The relay notices a program that ended at once, the link itself only after a while.
[[nodiscard]] bool new_person_gone(const RecoveryIncident& incident) const {
    if (transport_.self() != incident.source || !incident.barrier || !coming_in(incident.target)) return false;
    if (transport_.link(incident.target) != net::LinkState::open) return true;
    return in_relay_room() && options_.recovery_peer_attached && !options_.recovery_peer_attached(incident.target)
        && recovery_now_ >= incident.progress && recovery_now_ - incident.progress >= entry_silent_ms;
}
// Before the commit nothing has changed for anybody: the players go on, and the entry waits for the link as it does while loading.
bool drop_stops_new_person(const RecoveryIncident& incident) {
    if (incident.commit_seen || incident.commit_sent || incident.publication || incident.local_published || !new_person_gone(incident)) return false;
    entry_trace("newcomer-lost-at-the-fence", SeatRefusal::link_lost, incident.target);
    stop_live_recovery(RecoveryRefusal::unavailable);
    return true;
}
// Host: a return of somebody on the way in is over without a join. A battle, or a match that had something else to do first, is not that
// person's doing, but only the host's own finding says so: a reason that came in a message may be anything. Everything else counts, whoever
// ended it: what matters is how often the players stood still, or took a base for nothing. The fence counts for all people together also
// when the entry is gone already, because the person gave up or the host took its yes back.
void newcomer_return_failed(const RecoveryIncident& incident, const RecoveryRefusal reason) {
    if (transport_.self() != incident.source) return;
    if (!incident.refused_by_message && (reason == RecoveryRefusal::battle_running || (!incident.stands_since && reason == RecoveryRefusal::busy))) return;
    const auto held = incident.stands_since ? recovery_now_ - std::min(recovery_now_, *incident.stands_since) : 0;
    if (incident.stands_since) newcomer_fences_.push_back(recovery_now_); // only a new person's return sets it
    auto* entry = entry_of(incident.target);
    if (!entry) {
        if (incident.stands_since) entry_trace("newcomer-fence-given-up", SeatRefusal::none, incident.target, "held=" + std::to_string(held));
        return;
    }
    ++entry->returns;
    if (incident.stands_since) {
        ++entry->fences; entry->held_ms += held;
        entry_trace("newcomer-fence-failed", SeatRefusal::none, incident.target, "fences=" + std::to_string(entry->fences) + " held=" + std::to_string(entry->held_ms));
    }
    if (entry->stop == SeatRefusal::none && (entry->fences >= entry_fence_tries || entry->returns >= entry_return_tries || entry->held_ms >= entry_hold_ms()))
        entry->stop = SeatRefusal::timed_out;
}
// Host: the new person voted and never took its place, so the players stood still until the release removed it. Its entry is over with the
// commit; the time counts for all people together.
void newcomer_lost_after_commit(const RecoveryIncident& incident) {
    if (transport_.self() != incident.source || !(incident.removed & (1U << incident.target)) || !coming_in(incident.target)) return;
    newcomer_fences_.push_back(recovery_now_);
    entry_trace("newcomer-lost-after-commit", SeatRefusal::link_lost, incident.target,
        "held=" + std::to_string(recovery_now_ - std::min(recovery_now_, incident.committed_at.value_or(recovery_now_))));
}
[[nodiscard]] std::uint64_t entry_hold_ms() const { return 4 * options_.completeness_timeout_ms; }
// The time the match stands still for one person is counted over all its fences. True: it is used up and the attempt has ended.
bool hold_stops_new_person(RecoveryIncident& incident) {
    if (transport_.self() != incident.source || !incident.barrier || !coming_in(incident.target) || adapter_->completed_tick() < *incident.barrier) return false;
    if (!incident.stands_since) incident.stands_since = recovery_now_;
    const auto* entry = entry_of(incident.target);
    if (!entry || incident.commit_seen || incident.commit_sent || incident.publication || incident.local_published
        || entry->held_ms + (recovery_now_ - std::min(recovery_now_, *incident.stands_since)) < entry_hold_ms()) return false;
    stop_live_recovery(RecoveryRefusal::stale_barrier);
    return true;
}
// The same for a source that announces a base or a fence for that seat.
[[nodiscard]] bool new_person_blocks(const net::GalacticRecoveryControl& control) const {
    if (transport_.self() == control.target) return false;
    if ((held_seat_ && held_seat_->peer == control.target) || (entries_.contains(control.target) && !entries_.at(control.target).handed_over())) return true;
    const auto at = new_people_.find(control.target);
    // Nobody comes to a vacant row before this peer has the handover that names the faction.
    if (vacant_seat(control.target) && (at == new_people_.end() || at->second.ended || control.transfer_epoch >> 32U != at->second.epoch)) return true;
    return at != new_people_.end() && !at->second.joined && control.source != 0;
}
[[nodiscard]] std::vector<net::ChatSeatLabel> chat_seat_labels() const {
    std::vector<net::ChatSeatLabel> labels;
    for (net::PeerIndex peer = 0; peer < options_.seats.size(); ++peer)
        labels.push_back(peer < options_.chat_labels.size() && !options_.chat_labels[peer].name.empty()
            ? options_.chat_labels[peer] : net::ChatSeatLabel{"Player " + std::to_string(peer + 1), peer});
    return labels;
}
// The seat is the new person's in everything the players see and save. What the view says about a departure is not touched here.
void take_new_name(const net::PeerIndex peer, NewPerson& person) {
    person.joined = true;
    const auto& who = person.who;
    if (options_.chat_labels.size() < options_.seats.size()) options_.chat_labels = chat_seat_labels();
    options_.chat_labels[peer] = {who.name, who.colour_index};
    if (chat_) chat_->replace_player(peer, options_.chat_labels[peer]);
    const std::lock_guard lock(mutex_);
    std::erase_if(view_.newcomers, [&](const auto& row) { return row.seat == who.seat; });
    view_.newcomers.push_back(who);
}
// A return was released: the seat plays again. A new person's first one is the join.
void seat_plays_again(const net::PeerIndex peer) {
    if (joining_ && peer == transport_.self()) {
        joining_ = false;
        entry_trace("own-entry-joined", SeatRefusal::none, peer);
        const std::lock_guard lock(mutex_);
        view_.entering = false;
    }
    if (chat_) chat_->come_back(peer);
    const auto at = new_people_.find(peer);
    if (at == new_people_.end() || at->second.joined || at->second.ended) return;
    take_new_name(peer, at->second);
    if (const auto handed = handed_.find(peer); handed != handed_.end())
        for (const auto& row : handed->second.players) if (seat_empty(row.first)) handed->second.missed.emplace(row.first, false);
    const auto& who = at->second.who;
    entry_trace("newcomer-joined", SeatRefusal::none, peer);
    const bool mine = entries_.erase(peer) != 0;
    const std::lock_guard lock(mutex_);
    std::erase(view_.departed_quit, who.seat); std::erase(view_.departed_lost, who.seat);
    ++view_.newcomers_joined;
    if (mine) show_entry(who.seat, [](auto& row) { row.stage = EntryStage::joined; row.refusal.clear(); });
}
// A person who came in while this player was away. `departed`: whether nobody plays the seat now, as the match agreed it. Somebody who
// came in and left again keeps the seat's name; the departure this player knows of the seat is then that person's.
void settle_missed_person(const net::PeerIndex peer, const bool departed) {
    const auto at = new_people_.find(peer);
    if (at == new_people_.end() || at->second.joined || at->second.ended) return;
    if (!departed) seat_plays_again(peer);
    else if (at->second.finished) { take_new_name(peer, at->second); entry_trace("newcomer-came-and-left", SeatRefusal::none, peer); }
}
void receive_seat_message(const net::Received& frame) {
    const auto kind = frame.frame.front();
    if (kind == net::gc_seat_answer_kind) {
        const auto answer = net::decode_galactic_seat_answer(frame.frame);
        if (!answer || transport_.self() != 0) { recovery_notice(RecoveryRefusal::malformed); return; }
        receive_seat_answer(frame.from, answer.value());
        return;
    }
    if (kind == net::gc_seat_end_kind) {
        const auto end = net::decode_galactic_seat_end(frame.frame);
        if (!end || end.value().peer >= options_.seats.size()) { recovery_notice(RecoveryRefusal::malformed); return; }
        const auto& row = end.value();
        if (row.reason == SeatRefusal::none) { // only the host says that somebody came in
            if (frame.from != 0 || row.peer == transport_.self()) { recovery_notice(RecoveryRefusal::seat_binding); return; }
            if (const auto at = new_people_.find(row.peer); at != new_people_.end() && at->second.epoch == row.epoch) {
                at->second.finished = true;
                // Normally it comes during this player's return, whose release settles it.
                if (!failed_ && !recovery_incident_) settle_missed_person(row.peer, seat_empty(row.peer));
            }
            return;
        }
        if (transport_.self() == 0) { // the new person gives up
            if (auto* entry = entry_of(frame.from); entry && row.peer == frame.from && row.epoch == entry->epoch) entry->stop = SeatRefusal::entry_refused;
            return;
        }
        if (frame.from != 0) { recovery_notice(RecoveryRefusal::seat_binding); return; }
        if (row.peer == transport_.self()) {
            if (joining_ && options_.entry && row.epoch == options_.entry->epoch) own_entry_stop_ = row.reason;
            return;
        }
        std::erase_if(handovers_, [&](const auto& waiting) { return waiting.peer == row.peer && waiting.epoch <= row.epoch; });
        if (held_seat_ && held_seat_->peer == row.peer && held_seat_->epoch == row.epoch) held_seat_.reset();
        if (const auto at = new_people_.find(row.peer); at != new_people_.end() && at->second.epoch == row.epoch && !at->second.joined
            && !at->second.ended && (!return_committed(row.peer) || recovery_incident_->abort != RecoveryRefusal::none)) end_new_person(row.peer);
        return;
    }
    // The two that carry keys come from the host alone.
    if (frame.from != 0) { recovery_notice(RecoveryRefusal::seat_binding); return; }
    if (kind == net::gc_seat_entry_kind) { // repeated until the host has the answer
        const auto entry = net::decode_galactic_seat_entry(frame.frame);
        if (entry && options_.entry && entry.value().epoch == options_.entry->epoch && entry.value().self == transport_.self())
            static_cast<void>(send_seat_frame(0, net::encode_galactic_seat_answer({entry.value().epoch, transport_.self(), true, SeatRefusal::none})));
        return;
    }
    auto row = net::decode_galactic_seat_handover(frame.frame);
    // Somebody came on a row that the table of this player, who is not in the match, does not have yet. The host names people only on rows
    // that all who play hold, so the row is taken now (seat_row_due); the host repeats this message.
    if (row && (joining_ || failed_) && row.value().peer >= options_.seats.size())
        for (auto& held : seat_rows_) if (held.row.row == row.value().peer && held.row.seat == row.value().seat) {
            held.in_use = true; net::erase_reconnect_secret(row.value().key); return;
        }
    if (!row || row.value().peer >= options_.seats.size() || row.value().peer == transport_.self()
        || row.value().seat != options_.seats[row.value().peer].seat) { recovery_notice(RecoveryRefusal::malformed); return; }
    if (const auto at = new_people_.find(row.value().peer); at != new_people_.end() && row.value().epoch < at->second.epoch) return;
    // The latest word on a seat counts; a repeated message does not queue twice.
    std::erase_if(handovers_, [&](const auto& waiting) { return waiting.peer == row.value().peer && waiting.epoch <= row.value().epoch
        && (row.value().take || !waiting.take); });
    if (handovers_.size() < net::max_match_seats) handovers_.push_back(std::move(row).value());
}

// ---- the host ----

[[nodiscard]] bool may_take_people() const {
    return transport_.self() == 0 && options_.room && options_.room->hand_over && options_.room->identity && options_.room->occupant
        && options_.room->slots.size() == options_.seats.size() && options_.recovery_offer && options_.recovery_restore
        && !failed_ && !recovery_split_ && !recovery_quarantined_ && recovery_log_ && recovery_log_->checkpoint_anchor().epoch;
}
// Why the seat cannot be given to somebody now. `reachable_counts`: a former player who is in reach again keeps it. Not once the
// room was asked: it alone knows which of the two came first.
[[nodiscard]] SeatRefusal seat_refusal(const net::PeerIndex peer, const bool reachable_counts = true) const {
    if (peer == 0 || peer >= options_.seats.size() || !options_.seats[peer].may_submit) return SeatRefusal::invalid;
    if (!seat_empty(peer) || return_under_way(peer)) return SeatRefusal::seat_taken;
    if (reachable_counts && !seat_closed(peer) && transport_.link(peer) == net::LinkState::open) return SeatRefusal::seat_taken; // it may press Rejoin
    if ((kicked_.contains(peer) || wanted_.contains(peer)) && !lists(view_.removed_by_host, options_.seats[peer].seat)) return SeatRefusal::busy;
    return SeatRefusal::none;
}
[[nodiscard]] SeatRefusal person_refusal(const GalacticLanNewcomer& person, const net::PeerIndex peer) const {
    if (!net::galactic_seat_identity_valid(person.identity) || !net::galactic_seat_name_valid(person.name)) return SeatRefusal::invalid;
    if (person.build != options_.recovery_offer->identity.build) return SeatRefusal::wrong_build;
    if (person.content.empty() || person.content != net::galactic_content_id(options_.recovery_offer->identity.content)) return SeatRefusal::wrong_content;
    // Every claim comes with a fresh identity, also a second try of the same person: keys and signals of an ended entry, or of a player
    // whose seat was given away, can then never pass for the new one.
    if (used_identities_.contains(person.identity)) return SeatRefusal::invalid;
    if (vacant_seat(peer) ? !person.player || !faction_open(peer, person.player) : person.player != 0) return SeatRefusal::invalid;
    if (vacant_seat(peer) && !row_can_be_given(peer)) return SeatRefusal::busy;
    for (net::PeerIndex other = 0; other < options_.seats.size(); ++other)
        if (other != peer && options_.room->identity(other) == person.identity) return SeatRefusal::invalid;
    // The seat's own player comes back with Rejoin, or as a new person under a new identity.
    if (options_.room->identity(peer) == person.identity) return SeatRefusal::seat_taken;
    return SeatRefusal::none;
}
[[nodiscard]] bool request_cancelled(const std::uint64_t number, const sim::SeatId seat) const {
    const std::lock_guard lock(mutex_);
    const auto at = seat_cancelled_.find(seat.value);
    return number <= entry_cancelled_ || (at != seat_cancelled_.end() && number <= at->second);
}
// The entry's row in the view, and `entry` while it is the latest one. The caller holds mutex_.
template <class Change> void show_entry(const sim::SeatId seat, Change change) {
    for (auto& row : view_.entries) if (row.seat == seat) change(row);
    if (view_.entry.seat == seat) change(view_.entry);
}
void begin_entry(SeatEntryBegin begin, const std::uint64_t now) {
    const auto peer = peer_of(begin.person.seat);
    auto refusal = request_cancelled(begin.number, begin.person.seat) ? SeatRefusal::cancelled : !may_take_people() ? SeatRefusal::unavailable : !peer ? SeatRefusal::invalid
        : entries_.contains(*peer) ? SeatRefusal::busy : seat_refusal(*peer);
    if (refusal == SeatRefusal::none) refusal = person_refusal(begin.person, *peer);
    if (refusal == SeatRefusal::none && last_handover_epoch_ >= net::max_handover_epoch) refusal = SeatRefusal::unavailable;
    if (refusal != SeatRefusal::none) {
        entry_trace("entry-refused", refusal, peer.value_or(net::PeerIndex{}));
        begin.result.set_value({refusal, begin.person.seat, 0});
        return;
    }
    used_identities_.insert(begin.person.identity);
    auto& entry = entries_[*peer];
    entry.person = std::move(begin.person); entry.number = begin.number; entry.peer = *peer; entry.epoch = ++last_handover_epoch_;
    entry.began = entry.seen = now; entry.stage_began = begin.since.value_or(now); entry.result = std::move(begin.result);
    entry_trace("entry-asks", SeatRefusal::none, entry.peer, "epoch=" + std::to_string(entry.epoch));
    const std::lock_guard lock(mutex_);
    view_.entry = {EntryStage::asking, entry.person.seat, entry.person.name, {}, 0};
    std::erase_if(view_.entries, [&](const auto& row) { return row.seat == entry.person.seat; });
    view_.entries.push_back(view_.entry);
}
[[nodiscard]] net::GalacticSeatHandover handover_of(const SeatEntry& entry, const bool take) const {
    return {entry.epoch, adapter_->completed_tick(), entry.peer, entry.person.seat, take, entry.person.identity, entry.person.name,
        entry.person.colour_index, {}, entry.person.player};
}
// Hands the seat over: fresh keys for every pair of the new person, this peer first (a refusal here has changed nothing elsewhere).
bool take_seat(SeatEntry& entry, const std::uint64_t now) {
    SeatHandover handover{handover_of(entry, true), {}, {}};
    net::GalacticSeatEntry packet;
    packet.epoch = entry.epoch; packet.self = entry.peer; packet.room_slots = options_.room->size; packet.lineage = lineage_;
    packet.input_delay = session_->input_delay();
    const auto offer = net::encode_setup_offer(*options_.recovery_offer);
    if (!offer) return false;
    packet.match_identity = core::sha256(offer.value());
    const auto labels = chat_seat_labels();
    const auto known = adapter_->game().galaxy().seats();
    for (net::PeerIndex peer = 0; peer < options_.seats.size(); ++peer) {
        net::GalacticSeatRow row;
        row.slot = options_.room->slots[peer]; row.seat = options_.seats[peer].seat;
        row.name = labels[peer].name; row.colour = labels[peer].colour_index;
        row.away = peer != 0 && seat_empty(peer);
        if (const auto at = std::find_if(known.begin(), known.end(), [&](const auto& seat) { return seat.seat_id == row.seat; }); at != known.end()) row.player = at->player;
        else if (peer == entry.peer) row.player = entry.person.player;
        if (peer == entry.peer) { row.identity = entry.person.identity; row.name = entry.person.name; row.colour = entry.person.colour_index; }
        // Somebody else on the way in is not named: it may not hear of this person for minutes, and a first link waits for 30 s only.
        else if (!entries_.contains(peer) && !vacant_seat(peer) && (!row.away || !seat_closed(peer))) row.identity = options_.room->identity(peer);
        if (!row.identity.empty() && peer != entry.peer) {
            auto key = net::make_rejoin_nonce();
            if (!key) return false;
            row.key = key.value();
            net::erase_reconnect_secret(key.value());
            if (peer != 0) handover.players[peer].key = row.key;
        }
        packet.rows.push_back(std::move(row));
    }
    std::vector<std::pair<net::PeerIndex, SeatMessage>> earlier; // the others on the way in, and the key of the pair with each
    for (const auto& [peer, other] : entries_) {
        if (peer == entry.peer || !other.handed_over() || !handed_.contains(peer)) continue;
        auto key = net::make_rejoin_nonce();
        if (!key) return false;
        SeatMessage message;
        message.key = key.value(); message.both_new = true;
        net::erase_reconnect_secret(key.value());
        earlier.emplace_back(peer, message);
    }
    auto encoded = net::encode_galactic_seat_entry(packet);
    if (!encoded) return false;
    net::erase_reconnect_secret(encoded.value()); // only checked here: nothing is handed over for an entry that could not be sent
    if (auto former = options_.room->identity(entry.peer); !former.empty()) used_identities_.insert(std::move(former));
    auto own = handover.message;
    own.key = packet.rows.front().key;
    if (!adopt_handover(own)) return false;
    net::erase_reconnect_secret(own.key);
    for (auto& [peer, row] : handed_) { static_cast<void>(peer); row.players.erase(entry.peer); row.missed.erase(entry.peer); } // that seat's former person needs nothing more
    for (const auto& [peer, message] : earlier) { handover.players[peer] = message; handed_.at(peer).players[entry.peer] = message; }
    handed_.insert_or_assign(entry.peer, std::move(handover));
    entry.entry = std::move(packet); entry.delivery = {}; entry.link_lost.reset(); entry.reached = false;
    entry.stage = EntryStage::connecting; entry.stage_began = now; ++entry.tries;
    return true;
}
// Two people who were on the way in together hear of each other once both can act on it, because their first link has 30 s from then on.
// The earlier one comes first: its table may still have to get the other's row.
[[nodiscard]] bool pair_ready(const net::PeerIndex seat, const net::PeerIndex to) const {
    for (const auto peer : {seat, to}) {
        const auto at = entries_.find(peer);
        if (transport_.link(peer) != net::LinkState::open || (at != entries_.end() && !at->second.awake)) return false;
    }
    const auto about = handed_.find(seat), other = handed_.find(to);
    if (about == handed_.end() || other == handed_.end() || other->second.message.epoch < about->second.message.epoch) return true;
    const auto first = other->second.players.find(seat);
    return first == other->second.players.end() || first->second.answered;
}
// Whether this new person, or somebody who plays by now and was on the way in with it, has not confirmed the other yet. Its return needs both.
[[nodiscard]] bool misses_a_new_player(const net::PeerIndex from) const {
    const auto open = [&](const net::PeerIndex seat, const net::PeerIndex to) {
        const auto at = handed_.find(seat);
        if (at == handed_.end()) return false;
        const auto message = at->second.players.find(to);
        return message != at->second.players.end() && message->second.both_new && !message->second.answered;
    };
    for (net::PeerIndex peer = 1; peer < options_.seats.size(); ++peer)
        if (peer != from && !seat_empty(peer) && (open(from, peer) || open(peer, from))) return true;
    return false;
}
void deliver_handovers(const std::uint64_t now) {
    for (auto& [seat, row] : handed_) {
        for (auto& [peer, told] : row.missed) { // after that player's own answer, so the handover is known there
            if (transport_.link(peer) != net::LinkState::open) told = false;
            else if (const auto player = row.players.find(peer); !told && player != row.players.end() && player->second.answered)
                told = send_seat_frame(peer, net::encode_galactic_seat_end({row.message.epoch, seat, SeatRefusal::none}));
        }
        for (auto& [peer, message] : row.players) {
            if (transport_.link(peer) != net::LinkState::open) { message.sent.reset(); continue; }
            if (!message.due(now) || seat_closed(peer) || (message.both_new && !pair_ready(seat, peer))) continue;
            auto frame = row.message; frame.key = message.key;
            if (send_seat_frame(peer, net::encode_galactic_seat_handover(frame))) message.sent = now;
            net::erase_reconnect_secret(frame.key);
        }
    }
}
void receive_seat_answer(const net::PeerIndex from, const net::GalacticSeatAnswer& answer) {
    auto* entry = entry_of(answer.peer);
    const bool running = entry && entry->epoch == answer.epoch;
    if (from == answer.peer) { // the new person, about its entry
        if (!running || !entry->handed_over()) return;
        if (answer.refusal != SeatRefusal::none) entry->stop = SeatRefusal::entry_refused;
        else entry->delivery.answered = true;
        return;
    }
    if (!answer.take) {
        if (!running || entry->stage != EntryStage::asking || !entry->asked.contains(from)) return;
        entry->asked[from].answered = true;
        if (answer.refusal != SeatRefusal::none) entry->stop = answer.refusal;
        return;
    }
    const auto at = handed_.find(answer.peer);
    if (at == handed_.end() || at->second.message.epoch != answer.epoch) return;
    if (const auto player = at->second.players.find(from); player != at->second.players.end()) {
        player->second.answered = true;
        net::erase_reconnect_secret(player->second.key);
    }
    if (answer.refusal == SeatRefusal::none) return;
    entry_trace("seat-handover-refused", answer.refusal, from);
    if (running) entry->stop = answer.refusal;
}
// The entry is over without a new player. Before the handover nothing had changed; after it the seat is free for the next person.
void end_entry(const net::PeerIndex ended, const SeatRefusal reason) {
    auto node = entries_.extract(ended);
    auto& entry = node.mapped();
    const bool taken = entry.handed_over();
    entry_trace("entry-ends", reason, entry.peer, "epoch=" + std::to_string(entry.epoch));
    for (net::PeerIndex peer = 1; peer < transport_.peer_count(); ++peer)
        if (peer != entry.peer || taken) static_cast<void>(send_seat_frame(peer, net::encode_galactic_seat_end({entry.epoch, entry.peer, reason})));
    if (taken) {
        handed_.erase(entry.peer); end_new_person(entry.peer);
        for (auto& [peer, row] : handed_) { static_cast<void>(peer); row.players.erase(entry.peer); }
    }
    if (entry.result) entry.result->set_value({reason, entry.person.seat, 0});
    const std::lock_guard lock(mutex_);
    show_entry(entry.person.seat, [&](auto& row) { row.stage = EntryStage::failed; row.refusal = std::string(net::galactic_seat_refusal_reason(reason)); });
}
// The room does not keep the seat for this person any more: they left the room, or never came to it after the host's yes. While the
// host has no roster (its own name is missing there) this says nothing.
[[nodiscard]] bool room_gave_up(const SeatEntry& entry) const {
    if (options_.recovery_peer_released && options_.recovery_peer_released(entry.peer)) return true;
    return !options_.room->occupant(0).empty() && options_.room->occupant(entry.peer) != entry.person.identity;
}
bool send_first_base(SeatEntry& entry, const std::uint64_t now) {
    // Without a base from outside a battle (the match began with a save made in one) the match's own has to do: nothing is played on it.
    const auto held = entry_base_ ? *entry_base_
        : EntryBase{recovery_log_->checkpoint_anchor(), recovery_log_->checkpoint_digest(), recovery_log_->checkpoint_bytes()};
    const auto& [anchor, digest, bytes] = held;
    if (!bytes) return false;
    net::SaveManifest manifest;
    manifest.epoch = net::galactic_entry_transfer_epoch(entry.epoch); manifest.byte_length = bytes->size();
    manifest.peers = {0, 1}; manifest.offer = *options_.recovery_offer;
    net::RecoveryTransferIdentity identity;
    identity.initial_tick = anchor.completed_tick; identity.source = local_seat(); identity.target = entry.person.seat;
    identity.proof = {digest, anchor.state, lineage_, entry.entry.match_identity};
    manifest.recovery = identity;
    entry.base = std::make_unique<FirstBase>(transport_, entry.peer);
    entry.base->transfer.allow_seats(table_seats());
    entry.base->transfer.set_trace([this, peer = entry.peer](const std::string_view event, const std::string& detail) {
        if (diagnostics_.sink) diagnostics_.emit("first-base", event, peer, detail);
    });
    entry_trace("entry-base", SeatRefusal::none, entry.peer, "tick=" + std::to_string(anchor.completed_tick) + " bytes=" + std::to_string(bytes->size()));
    entry.base->transfer.require_acceptance(); // nothing of the game leaves before the new person's client took the offer
    return static_cast<bool>(entry.base->transfer.select(entry.base->pair, std::move(manifest), bytes,
        [](const auto&, auto) { return core::Result<void>::success(); }, now));
}
// A transfer frame of the new person while its first base is under way. The transfers of its return come after it.
bool receive_first_base(const net::Received& frame) {
    auto* entry = entry_of(frame.from);
    if (!entry || !entry->base) return false;
    net::Received dense = frame; dense.from = 1;
    if (!entry->base->transfer.receive_recovery(entry->base->pair, dense,
            [](const net::SaveManifest&, const std::shared_ptr<const std::vector<std::uint8_t>>&) { return core::Result<bool>::success(false); }, recovery_now_))
        entry->stop = SeatRefusal::entry_refused; // it refused the offer, or what it answers is wrong
    return true;
}
void run_entry(SeatEntry& entry, const std::uint64_t now) {
    const auto end_entry = [&](const SeatRefusal reason) { this->end_entry(entry.peer, reason); }; // `entry` is gone after it
    const auto passed = now > entry.seen ? now - entry.seen : 0;
    entry.seen = now;
    if (return_committed(entry.peer)) return; // the players agreed on it: it finishes by itself
    if (entry.stop != SeatRefusal::none) return end_entry(entry.stop);
    if (!may_take_people()) return end_entry(SeatRefusal::unavailable);
    if (entry.stage == EntryStage::asking) {
        if (const auto refusal = seat_refusal(entry.peer); refusal != SeatRefusal::none) return end_entry(refusal);
        bool agreed = true;
        for (net::PeerIndex peer = 1; peer < options_.seats.size(); ++peer) {
            if (peer == entry.peer || seat_empty(peer)) continue;
            auto& row = entry.asked[peer];
            if (row.due(now) && send_seat_frame(peer, net::encode_galactic_seat_handover(handover_of(entry, false)))) row.sent = now;
            agreed = agreed && row.answered;
        }
        if (!agreed) { if (now - entry.stage_began >= entry_ask_ms) end_entry(SeatRefusal::no_answer); return; }
        entry.stage = EntryStage::confirming; entry.stage_began = now;
        entry_trace("entry-agreed", SeatRefusal::none, entry.peer, "epoch=" + std::to_string(entry.epoch));
        entry.result->set_value({SeatRefusal::none, entry.person.seat, options_.room->slots[entry.peer]});
        entry.result.reset();
        return;
    }
    if (entry.stage == EntryStage::confirming) {
        if (const auto refusal = seat_refusal(entry.peer, false); refusal != SeatRefusal::none) return end_entry(refusal);
        if (options_.room->occupant(entry.peer) == entry.person.identity) {
            if (!take_seat(entry, now)) return end_entry(SeatRefusal::unavailable);
            deliver_handovers(now);
        } else if (now - entry.stage_began >= entry_confirm_ms) end_entry(SeatRefusal::no_answer);
        return;
    }
    if (lists(view_.removed_by_host, entry.person.seat)) return end_entry(SeatRefusal::cancelled); // the host removed the new person
    const bool open = transport_.link(entry.peer) == net::LinkState::open;
    if (!open && room_gave_up(entry)) return end_entry(entry.stage == EntryStage::connecting ? SeatRefusal::no_link : SeatRefusal::link_lost);
    if (entry.stage == EntryStage::connecting) {
        // On a LAN the first link is the connection the person asked on. There is no second one to wait for.
        if (open) entry.reached = true;
        else if (entry.reached && !in_relay_room()) return end_entry(SeatRefusal::link_lost);
        if (entry.delivery.answered) {
            entry.erase_keys(); entry.stage = EntryStage::loading; entry.stage_began = entry.limit_from = now;
            return;
        }
        if (!open) entry.delivery.sent.reset();
        else if (entry.delivery.due(now) && send_seat_frame(entry.peer, net::encode_galactic_seat_entry(entry.entry))) entry.delivery.sent = now;
        if (now - entry.stage_began < entry_connect_ms) return;
        // The first link needs no key and is spent once it started: the next try hands the seat over again.
        if (entry.tries >= entry_connect_tries || last_handover_epoch_ >= net::max_handover_epoch) return end_entry(open ? SeatRefusal::no_answer : SeatRefusal::no_link);
        entry.epoch = ++last_handover_epoch_;
        if (!take_seat(entry, now)) return end_entry(SeatRefusal::unavailable);
        deliver_handovers(now);
        return;
    }
    const bool battle = battle_unsettled();
    // The first base only builds the stopped galaxy. The live return (new_person_refusal) still waits for the battle.
    if (!entry.base_sent && open) {
        if (!send_first_base(entry, now)) return end_entry(SeatRefusal::unavailable);
        entry.base_sent = true;
    }
    if (entry.base) {
        const bool moving = static_cast<bool>(entry.base->transfer.pump(entry.base->pair, now));
        if (entry.base->transfer.view().agreed) entry.base.reset();
        else if (!moving) return end_entry(open ? SeatRefusal::entry_refused : SeatRefusal::link_lost);
    }
    if (return_under_way(entry.peer)) entry.stage = EntryStage::returning;
    else if (battle) { entry.stage = EntryStage::waiting_battle; entry.limit_from += passed; }
    else {
        entry.stage = EntryStage::loading;
        if (entry.awake && waits_for_earlier_row(entry.peer)) entry.limit_from += passed; // the wait for somebody else is not its own time
    }
    if (open) entry.link_lost.reset();
    else if (!entry.link_lost) entry.link_lost = now;
    else if (now - *entry.link_lost >= entry_lost_ms) return end_entry(SeatRefusal::link_lost);
    if (now > entry.limit_from && now - entry.limit_from >= entry_whole_ms) end_entry(SeatRefusal::timed_out);
}

// ---- the new person ----

std::optional<SeatRefusal> own_entry_stop_; // the host's word that the entry is over

// The match of a new person starts as the stopped game of a player who lost the connection, on the base it was given, and asks the
// host for the current state by itself.
void begin_own_entry(const std::uint64_t now) {
    joining_ = true;
    recovery_log_.emplace(options_.recovery_log_bytes);
    lineage_ = options_.entry->lineage;
    if (options_.initial_checkpoint) retain_recovery_checkpoint(options_.initial_checkpoint, BaseOrigin::load);
    options_.initial_checkpoint.reset();
    failed_ = make_diagnostic(net::reconnect_errors::unavailable, "This player has not joined the match yet.");
    session_->await_recovery(*failed_);
    recovery_listening_ = rejoin_wanted_ = true;
    recovery_request_epoch_ = net::galactic_entry_transfer_epoch(options_.entry->epoch);
    rejoin_started_ms_ = now;
    const std::lock_guard lock(mutex_);
    view_.entering = true; view_.phase = GalacticLanPhase::connecting; view_.departed = options_.entry->away;
    for (net::PeerIndex peer = 0; peer < options_.seats.size(); ++peer) if (vacant_seat(peer)) std::erase(view_.departed, options_.seats[peer].seat);
}
void give_up_own_entry(const SeatRefusal reason) {
    joining_ = false; recovery_listening_ = false; rejoin_wanted_ = false;
    if (recovery_incident_) stop_live_recovery(RecoveryRefusal::cancelled);
    static_cast<void>(send_seat_frame(0, net::encode_galactic_seat_end({options_.entry->epoch, transport_.self(), reason})));
    entry_trace("own-entry-ends", reason, transport_.self());
    const std::lock_guard lock(mutex_);
    view_.entering = false; view_.entry_failed = std::string(net::galactic_seat_refusal_reason(reason));
    view_.phase = GalacticLanPhase::ended; view_.reason = GalacticLanReason::failed;
    view_.message = "You could not join this game.";
}
void service_own_entry(const std::uint64_t now) {
    if (!joining_) return;
    if (transport_.link(0) == net::LinkState::open) own_host_lost_.reset();
    else if (!own_host_lost_) own_host_lost_ = now;
    if (recovery_incident_ && (recovery_incident_->voted || recovery_incident_->publication || recovery_incident_->local_published)) return;
    if (own_entry_stop_) give_up_own_entry(*own_entry_stop_);
    else if (recovery_quarantined_ || recovery_split_) give_up_own_entry(SeatRefusal::entry_refused);
    else if (own_host_lost_ && now - *own_host_lost_ >= entry_lost_ms) give_up_own_entry(SeatRefusal::link_lost);
    else if (!rejoin_wanted_ && !recovery_incident_ && !rejoin_waiting_) give_up_own_entry(SeatRefusal::entry_refused); // every attempt was used
}
// The votes of a new person need its links to everybody. So do those of a player who was away while somebody new came in: their pair
// opens for the first time. Nobody is fenced before that; the match plays on. True while this returner waits (or just gave up).
// The same wait is for the rows of the table that this returner does not have: everybody tells it (agreed_row).
bool waits_for_new_links(RecoveryIncident& incident, const std::uint64_t now) {
    if (!incident.package || !incident.package->session_frontier) return false;
    const auto& peers = incident.package->session_frontier->peers;
    bool ready = return_table_agreed(incident);
    if (joining_ || !new_people_.empty() || !seat_rows_.empty() || !ready)
        for (net::PeerIndex peer = 0; peer < peers.size(); ++peer)
            if (peer != transport_.self() && !peers[peer].departed && (peer >= transport_.peer_count() || transport_.link(peer) != net::LinkState::open)) ready = false;
    if (ready) return false;
    if (!incident.links_wait) incident.links_wait = now;
    if (now - *incident.links_wait >= entry_links_ms) stop_live_recovery(RecoveryRefusal::unavailable);
    else incident.progress = now;
    return true;
}

// Once per owner pass, before the recovery service: a removal, a cancel or the new person's own end that is already known here comes
// before the last vote. The recovery service then finds no return to commit. A stop that comes after the commit changes nothing here;
// a removal is then made like that of any player.
void service_entry_stop() {
    for (const auto peer : entry_peers()) {
        auto& entry = entries_.at(peer);
        if (request_cancelled(entry.number, entry.person.seat)) entry.stop = SeatRefusal::cancelled;
        if (entry.stop != SeatRefusal::none && !return_committed(peer)) end_entry(peer, entry.stop);
    }
}
[[nodiscard]] std::vector<net::PeerIndex> entry_peers() const {
    std::vector<net::PeerIndex> peers;
    for (const auto& row : entries_) peers.push_back(row.first);
    return peers;
}
// The request that is next. It waits for a person whose keys are still on the way, but not longer than the relay leaves for the
// players' answers.
[[nodiscard]] std::optional<SeatEntryBegin> next_request(const std::uint64_t now) {
    const bool waits = entry_opens();
    const std::lock_guard lock(mutex_);
    std::optional<SeatEntryBegin> next;
    if (!entry_begin_) return next;
    if (!entry_begin_->since) entry_begin_->since = now;
    if (!waits) next.swap(entry_begin_);
    else if (now - std::min(now, *entry_begin_->since) >= entry_turn_ms) {
        entry_begin_->result.set_value({SeatRefusal::busy, entry_begin_->person.seat, 0});
        entry_begin_.reset();
    }
    return next;
}
// Once per owner pass, after the recovery service.
void service_seats(const std::uint64_t now) {
    std::optional<SeatEntryBegin> begin;
    // A committed return that the new core has not applied yet decides about its seat first.
    if (!session_->recovery_rejoin_pending()) begin = next_request(now);
    if (transport_.self() != 0) apply_handovers();
    else deliver_handovers(now);
    if (begin) begin_entry(std::move(*begin), now);
    for (const auto peer : entry_peers()) run_entry(entries_.at(peer), now);
    service_own_entry(now);
    // What is offered does not blink while somebody's return is applied: a person who asks at that moment would be sent away.
    if (session_->recovery_rejoin_pending()) { show_running_entries(now); return; }
    std::vector<sim::SeatId> free, vacant;
    std::vector<galactic::PlayerId> free_factions;
    if (may_take_people())
        for (net::PeerIndex peer = 1; peer < options_.seats.size(); ++peer)
            if (!entries_.contains(peer) && seat_refusal(peer) == SeatRefusal::none && (!vacant_seat(peer) || row_can_be_given(peer)))
                (vacant_seat(peer) ? vacant : free).push_back(options_.seats[peer].seat);
    const auto known = adapter_->game().galaxy().seats();
    for (const auto seat : free) {
        const auto at = std::find_if(known.begin(), known.end(), [&](const auto& row) { return row.seat_id == seat; });
        free_factions.push_back(at == known.end() ? galactic::PlayerId{} : at->player);
    }
    // One more person beside those who play, or in place of the computer: on the vacant row, or on a row the host opens for a slot the
    // room has left.
    std::vector<galactic::PlayerId> shared, computer;
    std::uint32_t places{};
    std::optional<std::uint32_t> spare_slot;
    if (!seat_row_opening_ && may_take_people()) {
        const auto spare = spare_room_slots();
        if (vacant.empty() && !spare.empty() && may_open_row()) spare_slot = spare.front();
        if (!vacant.empty() || spare_slot) { shared = shared_factions(free); computer = computer_factions(); }
        if (!shared.empty() || !computer.empty()) places = static_cast<std::uint32_t>(vacant.size()
            + std::min(spare.size(), galactic::galactic_max_human_seats - std::min(options_.seats.size(), galactic::galactic_max_human_seats)));
    }
    show_running_entries(now);
    const std::lock_guard lock(mutex_);
    view_.free_seats = std::move(free); view_.free_seat_factions = std::move(free_factions); view_.vacant_seats = std::move(vacant);
    view_.shared_factions = std::move(shared); view_.computer_factions = std::move(computer); view_.shared_places = places; view_.spare_slot = spare_slot;
}
void show_running_entries(const std::uint64_t now) {
    const std::lock_guard lock(mutex_);
    for (const auto& running : entries_) {
        const auto& entry = running.second;
        show_entry(entry.person.seat, [&](auto& row) { row.stage = entry.stage; row.elapsed_ms = now - std::min(now, entry.began); });
    }
}
// A new person who leaves while the scene still loads: the match never made a pass, and the host would keep the seat for the lost link.
void leave_before_the_first_pass() {
    if (!options_.entry || session_ || said_goodbye_) return;
    said_goodbye_ = true;
    // Sent without a look at the link: until the first pass another thread still reads this stream.
    if (const auto end = net::encode_galactic_seat_end({options_.entry->epoch, transport_.self(), SeatRefusal::entry_refused}))
        static_cast<void>(transport_.send(0, end.value()));
}
// The live session is over: nobody waits for an answer any more, and a new person who was on the way in says so.
void close_seats() {
    { // first: a request that comes from now on is answered at once and cannot be left behind here
        const std::lock_guard lock(mutex_);
        entries_closed_ = true;
        if (entry_begin_) { entry_begin_->result.set_value({SeatRefusal::unavailable, entry_begin_->person.seat, 0}); entry_begin_.reset(); }
    }
    if (joining_) give_up_own_entry(SeatRefusal::entry_refused);
    leave_before_the_first_pass();
    said_goodbye_ = true; // the match may be destroyed long after its session
    if (session_ && adapter_) for (const auto peer : entry_peers()) end_entry(peer, SeatRefusal::unavailable);
    for (auto& [peer, entry] : entries_) { static_cast<void>(peer); if (entry.result) entry.result->set_value({SeatRefusal::unavailable, entry.person.seat, 0}); }
    entries_.clear();
}
