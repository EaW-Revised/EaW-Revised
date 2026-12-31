#include "eawr/net/match_chat_hub.hpp"

#include "eawr/net/lockstep_session.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <limits>
#include <mutex>
#include <utility>

namespace eawr::net {

namespace {
// Local "left the game" lines kept for display; bounded like the service history (our choice, not a retail value).
constexpr std::size_t system_line_limit = 32;
constexpr std::size_t cheat_line_limit = 64;

std::string cause_of(const ChatPostResult result, const MatchChatService& service) {
    switch (result) {
    case ChatPostResult::too_long: return "cause=too-long";
    case ChatPostResult::rate_limited: return "cause=rate-limited";
    case ChatPostResult::not_allowed: return "cause=spectator-allies";
    case ChatPostResult::send_failed: return "cause=transport code=" + service.last_send_error() + " host=" + std::to_string(service.host());
    case ChatPostResult::sent:
    case ChatPostResult::empty: break;
    }
    return {};
}

std::uint64_t ping_wall_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
} // namespace

class MatchChatHub::Impl {
public:
    explicit Impl(Options options)
        : self(options.self), host(options.host), roles(options.roles), seats(std::move(options.seats)),
          service(MatchChatOptions{options.self, options.host, std::move(options.roles), nullptr}),
          ping(MatchPingService::Options{options.self, options.host, {}, nullptr}) {
        departed.assign(std::max(seats.size(), roles.size()), false);
        publish_locked();
    }

    // One monotonic match clock for the rate windows (SK nit a).
    std::uint64_t match_now(std::uint64_t session_now) {
        const auto value = std::max(session_now + offset, total);
        total = value;
        return value;
    }
    // A new session (child battle, recovered core) brings its own clock origin: the match clock continues from where it
    // was, so a restarted clock neither freezes nor reopens a sender's rate window.
    void rebase(std::uint64_t session_now) {
        offset = total > session_now ? total - session_now : 0;
        match_now(session_now);
    }

    core::Result<void> on_receive(std::uint64_t generation_of_session, Received received) {
        const std::lock_guard lock(mutex);
        // A session that was replaced (recovery, child battle) or a hub that was detached takes chat for nobody.
        if (!attached || generation_of_session != generation) return core::Result<void>::success();
        if (received.from < departed.size() && departed[received.from]) { ++extra_refused; dirty = true; publish_locked(); return core::Result<void>::success(); }
        // Chat never ends a match: the service already counts peer-caused refusals and returns success; anything else
        // (a local bug, no transport) is counted here and swallowed.
        service.elect(departed);
        ping.set_host(service.host()); // one orderer for the chat and the pings
        if (!received.frame.empty() && MatchPingService::handles(received.frame.front())) {
            if (!ping.receive(received, ping_wall_ms())) ++extra_refused;
        } else if (!service.receive(received, total)) ++extra_refused;
        dirty = true;
        publish_locked();
        return core::Result<void>::success();
    }

    void publish_locked() {
        auto next = std::make_shared<ChatSnapshot>();
        next->self = self;
        next->self_role = self < roles.size() ? roles[self] : ChatRole::bystander;
        next->seats = seats;
        next->lost_lines = service.lost_lines();
        next->refused_frames = service.refused_requests() + extra_refused;
        next->attached = attached;
        const auto former_of = [&](const ChatMessage& message) -> std::optional<ChatSeatLabel> {
            for (const auto& row : former) // oldest first: the first one that still had the seat after this line said it
                if (row.seat == message.sender && message.sequence <= row.through) return row.label;
            return std::nullopt;
        };
        next->local_only = local_only;
        auto role_of = [&](PeerIndex peer) { return peer < roles.size() ? roles[peer] : ChatRole::bystander; };
        auto system_it = system.begin();
        auto cheat_it = cheats.begin();
        const auto emit_system_before = [&](std::uint64_t sequence) {
            // Departures and cheat announcements interleave by the chat sequence they followed, departures first.
            while (true) {
                const bool depart_due = system_it != system.end() && system_it->after < sequence;
                const bool cheat_due = cheat_it != cheats.end() && cheat_it->after < sequence;
                if (depart_due && (!cheat_due || system_it->after <= cheat_it->after)) {
                    next->lines.push_back({0, system_it->seat, ChatChannel::all, role_of(system_it->seat), true, {}, false, system_it->id, system_it->former});
                    ++system_it;
                } else if (cheat_due) {
                    next->lines.push_back({0, cheat_it->seat, ChatChannel::all, role_of(cheat_it->seat), true, cheat_it->verb, true, cheat_it->id, cheat_it->former});
                    ++cheat_it;
                } else break;
            }
        };
        for (const auto& message : service.log()) {
            emit_system_before(message.sequence);
            if (!service.visible_locally(message)) continue;
            next->lines.push_back({message.sequence, message.sender, message.channel, role_of(message.sender), false, message.text, false, 0, former_of(message)});
        }
        emit_system_before(std::numeric_limits<std::uint64_t>::max());
        next->revision = revision.load(std::memory_order_relaxed) + 1;
        published = std::move(next);
        revision.store(published->revision, std::memory_order_release);
        dirty = false;
    }

    mutable std::mutex mutex;
    PeerIndex self{}, host{};
    std::vector<ChatRole> roles;
    std::vector<ChatSeatLabel> seats;
    MatchChatService service;
    MatchPingService ping;
    std::shared_ptr<const ChatAllianceTable> alliance; // owned here: the service only borrows the raw pointer
    std::vector<bool> departed;
    struct SystemLine { std::uint64_t after{}; PeerIndex seat{}; std::uint64_t id{}; std::optional<ChatSeatLabel> former{}; };
    std::deque<SystemLine> system;
    struct CheatLine { std::uint64_t after{}; PeerIndex seat{}; std::uint64_t id{}; std::string verb; std::optional<ChatSeatLabel> former{}; };
    std::deque<CheatLine> cheats;
    struct FormerPlayer { PeerIndex seat{}; std::uint64_t through{}; ChatSeatLabel label; }; // `through`: the last line the seat could have said as them
    std::deque<FormerPlayer> former;
    std::uint64_t departures{};
    std::deque<std::pair<std::string, ChatChannel>> outbox;
    std::deque<MatchPingPayload> ping_outbox;
    std::vector<ChatPostResult> notices;
    std::vector<std::string> refusals;
    void refused(std::string cause) { if (!cause.empty() && refusals.size() < outbox_limit) refusals.push_back(std::move(cause)); }
    std::uint64_t extra_refused{};
    bool attached{};
    bool local_only{}; // a replay watcher's window: shows the local lines, posts nothing
    std::uint64_t generation{};
    std::uint64_t offset{}, total{}, last_catch_up{};
    bool dirty{true};
    std::shared_ptr<const ChatSnapshot> published;
    std::atomic<std::uint64_t> revision{0};
};

MatchChatHub::MatchChatHub(Options options) : impl_(std::make_shared<Impl>(std::move(options))) {}
MatchChatHub::~MatchChatHub() { detach(); }

std::uint64_t MatchChatHub::revision() const noexcept { return impl_->revision.load(std::memory_order_acquire); }

void MatchChatHub::attach(MessageTransport& transport, const std::uint64_t now_ms) {
    const std::lock_guard lock(impl_->mutex);
    impl_->rebase(now_ms);
    impl_->service.bind(transport);
    impl_->ping.bind(transport);
    impl_->attached = true;
    ++impl_->generation;
    impl_->last_catch_up = impl_->total;
    impl_->dirty = true;
    impl_->publish_locked();
}

void MatchChatHub::attach_local() {
    const std::lock_guard lock(impl_->mutex);
    impl_->attached = true;
    impl_->local_only = true;
    ++impl_->generation;
    impl_->dirty = true;
    impl_->publish_locked();
}

void MatchChatHub::receive_frame(Received received) {
    std::uint64_t generation{};
    { const std::lock_guard lock(impl_->mutex); generation = impl_->generation; }
    static_cast<void>(impl_->on_receive(generation, std::move(received)));
}

void MatchChatHub::attach(LockstepSession& session, MessageTransport& transport, const std::uint64_t now_ms) {
    std::uint64_t generation{};
    {
        const std::lock_guard lock(impl_->mutex);
        impl_->rebase(now_ms);
        impl_->service.bind(transport);
        impl_->ping.bind(transport);
        impl_->attached = true;
        generation = ++impl_->generation;
        // A guest asks for everything it missed while it had no session (the handoff, a recovery).
        if (!impl_->service.is_host() && !impl_->service.request_catch_up()) ++impl_->extra_refused;
        impl_->last_catch_up = impl_->total;
        impl_->dirty = true;
        impl_->publish_locked();
    }
    session.chain_message_handler([](std::uint8_t kind) { return MatchChatService::handles(kind) || MatchPingService::handles(kind); },
        [impl = impl_, generation](Received received) { return impl->on_receive(generation, std::move(received)); });
}

void MatchChatHub::attach(LockstepSession& session, const std::uint64_t now_ms) { attach(session, session.transport(), now_ms); }

void MatchChatHub::detach() {
    const std::lock_guard lock(impl_->mutex);
    if (!impl_->attached) return;
    impl_->service.unbind();
    impl_->ping.unbind();
    impl_->attached = false;
    ++impl_->generation; // the chained handler on the old session now drops chat
    impl_->dirty = true;
    impl_->publish_locked();
}

void MatchChatHub::pump(const std::uint64_t now_ms) {
    const std::lock_guard lock(impl_->mutex);
    const auto now = impl_->match_now(now_ms);
    if (impl_->attached) {
        const auto orderer = impl_->service.host();
        impl_->service.elect(impl_->departed); // no-op without a transport (a local-only hub)
        impl_->dirty = impl_->dirty || impl_->service.host() != orderer; // it may have published kept lines
        impl_->ping.set_host(impl_->service.host());
        while (!impl_->ping_outbox.empty()) {
            auto payload = std::move(impl_->ping_outbox.front());
            impl_->ping_outbox.pop_front();
            if (!impl_->ping.post(payload, ping_wall_ms())) ++impl_->extra_refused;
        }
        while (!impl_->outbox.empty()) {
            auto [text, channel] = std::move(impl_->outbox.front());
            impl_->outbox.pop_front();
            const auto result = impl_->service.post(text, channel, now);
            if (result != ChatPostResult::sent) {
                if (impl_->notices.size() < notice_limit) impl_->notices.push_back(result);
                impl_->refused(cause_of(result, impl_->service));
            }
            impl_->dirty = true;
        }
        if (!impl_->service.is_host() && now - std::min(now, impl_->last_catch_up) >= catch_up_interval_ms) {
            if (!impl_->service.request_catch_up()) ++impl_->extra_refused;
            impl_->last_catch_up = now;
        }
    }
    if (impl_->dirty) impl_->publish_locked();
}

void MatchChatHub::set_alliance(ChatAllianceTable table) {
    const std::lock_guard lock(impl_->mutex);
    if (impl_->alliance && *impl_->alliance == table) return;
    auto next = std::make_shared<const ChatAllianceTable>(std::move(table));
    impl_->service.set_alliance(next.get());
    impl_->ping.set_alliances(next.get());
    impl_->alliance = std::move(next);
    impl_->dirty = true;
    impl_->publish_locked();
}

void MatchChatHub::set_roles(std::vector<ChatRole> roles) {
    const std::lock_guard lock(impl_->mutex);
    if (impl_->roles == roles) return; // the galactic driver offers the table every completed tick
    impl_->roles = roles;
    impl_->service.set_roles(std::move(roles));
    if (impl_->departed.size() < impl_->roles.size()) impl_->departed.resize(impl_->roles.size(), false);
    impl_->dirty = true;
    impl_->publish_locked();
}

void MatchChatHub::set_seat_labels(std::vector<ChatSeatLabel> seats) {
    const std::lock_guard lock(impl_->mutex);
    if (impl_->seats == seats) return;
    impl_->seats = std::move(seats);
    impl_->dirty = true;
    impl_->publish_locked();
}

void MatchChatHub::come_back(const PeerIndex seat) {
    const std::lock_guard lock(impl_->mutex);
    if (seat < impl_->departed.size()) impl_->departed[seat] = false;
}

void MatchChatHub::replace_player(const PeerIndex seat, ChatSeatLabel label) {
    const std::lock_guard lock(impl_->mutex);
    if (impl_->seats.size() <= seat) impl_->seats.resize(static_cast<std::size_t>(seat) + 1);
    auto& now = impl_->seats[seat];
    const auto seen = impl_->service.next_expected_sequence();
    for (auto& line : impl_->system) if (line.seat == seat && !line.former) line.former = now;
    for (auto& line : impl_->cheats) if (line.seat == seat && !line.former) line.former = now;
    impl_->former.push_back({seat, seen > 0 ? seen - 1 : 0, std::move(now)});
    while (impl_->former.size() > system_line_limit) impl_->former.pop_front();
    now = std::move(label);
    impl_->dirty = true;
    impl_->publish_locked();
}

void MatchChatHub::set_ping_roster(std::vector<MatchPingService::Seat> seats) {
    const std::lock_guard lock(impl_->mutex);
    for (std::size_t i = 0; i < seats.size() && i < impl_->departed.size(); ++i)
        if (impl_->departed[i]) seats[i].active = false;
    impl_->ping.set_seats(std::move(seats));
}

void MatchChatHub::depart(const PeerIndex seat) {
    const std::lock_guard lock(impl_->mutex);
    if (seat == impl_->self) return;
    if (impl_->departed.size() <= seat) impl_->departed.resize(static_cast<std::size_t>(seat) + 1, false);
    if (impl_->departed[seat]) return;
    impl_->departed[seat] = true;
    impl_->ping.depart(seat);
    const auto seen = impl_->service.next_expected_sequence();
    impl_->system.push_back({seen > 0 ? seen - 1 : 0, seat, ++impl_->departures, std::nullopt});
    while (impl_->system.size() > system_line_limit) impl_->system.pop_front();
    impl_->dirty = true;
    impl_->publish_locked();
}

void MatchChatHub::announce_cheat(const PeerIndex seat, const std::uint64_t id, std::string verb) {
    const std::lock_guard lock(impl_->mutex);
    for (const auto& line : impl_->cheats) if (line.id == id) return; // already announced: keep one line
    const auto seen = impl_->service.next_expected_sequence();
    impl_->cheats.push_back({seen > 0 ? seen - 1 : 0, seat, id, std::move(verb), std::nullopt});
    while (impl_->cheats.size() > cheat_line_limit) impl_->cheats.pop_front();
    impl_->dirty = true;
    impl_->publish_locked();
}

bool MatchChatHub::submit(std::string text, const ChatChannel channel) {
    const std::lock_guard lock(impl_->mutex);
    if (impl_->local_only) { impl_->refused("cause=local-only"); return false; }
    if (impl_->outbox.size() >= outbox_limit) {
        impl_->refused("cause=queue-full queued=" + std::to_string(impl_->outbox.size()) + " attached=" + (impl_->attached ? "1" : "0"));
        return false;
    }
    impl_->outbox.emplace_back(std::move(text), channel);
    return true;
}

bool MatchChatHub::submit_ping(MatchPingPayload payload) {
    const std::lock_guard lock(impl_->mutex);
    if (impl_->local_only || impl_->ping_outbox.size() >= outbox_limit) return false;
    impl_->ping_outbox.push_back(std::move(payload));
    return true;
}

std::vector<MatchPingReceived> MatchChatHub::ping_snapshot() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->ping.latest();
}

std::shared_ptr<const ChatSnapshot> MatchChatHub::snapshot() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->published;
}

PeerIndex MatchChatHub::orderer() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->service.host();
}

std::vector<std::string> MatchChatHub::take_refusals() {
    const std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->refusals, {});
}

std::vector<ChatPostResult> MatchChatHub::take_notices() {
    const std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->notices, {});
}

namespace {
std::mutex active_mutex;
std::shared_ptr<MatchChatHub> active_hub;
} // namespace

void ActiveMatchChat::publish(std::shared_ptr<MatchChatHub> hub) {
    const std::lock_guard lock(active_mutex);
    active_hub = std::move(hub);
}
void ActiveMatchChat::retire(const MatchChatHub* hub) {
    const std::lock_guard lock(active_mutex);
    if (active_hub.get() == hub) active_hub.reset();
}
std::shared_ptr<MatchChatHub> ActiveMatchChat::current() {
    const std::lock_guard lock(active_mutex);
    return active_hub;
}

} // namespace eawr::net
