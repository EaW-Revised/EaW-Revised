#pragma once

// Presentation-only ping frames on the match transport (kinds 108..109; the match chat has 104..106 and the lobby's mod prompt 107; docs/net-match-chat.md).
// No colour, text, wall clock or sim state is sent.
// The transport supplies the sender for requests; only the host may emit an ordered notification.
#include "eawr/net/match_chat.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace eawr::net {

inline constexpr std::uint8_t match_ping_request_kind = 108;
inline constexpr std::uint8_t match_ping_ordered_kind = 109;
// Per sender, checked where a ping is sent and again by the peer that orders them: the chat's limit.
inline constexpr std::size_t match_pings_per_window = match_chat_messages_per_window;
inline constexpr std::uint64_t match_ping_window_ms = match_chat_window_ms;
enum class MatchPingTarget : std::uint8_t { planet = 0, hyperlane = 1, fleet = 2, battle_attribution = 3, battle_spectator = 4 };

struct MatchPingPayload {
    MatchPingTarget target{};
    std::uint64_t object{};
    std::array<float, 3> point{};
    friend bool operator==(const MatchPingPayload&, const MatchPingPayload&) = default;
};
struct MatchPingOrdered {
    std::uint64_t sequence{};
    std::uint32_t seat{};
    MatchPingPayload payload;
    friend bool operator==(const MatchPingOrdered&, const MatchPingOrdered&) = default;
};
struct MatchPingReceived {
    MatchPingOrdered message;
    std::uint64_t received_ms{}; // local monotonic clock; never serialized
    std::uint32_t player{}, seat_id{}; // admitted roster, never trusted from the sender
    bool spectator{};
};

namespace ping_wire_detail {
inline void put(std::vector<std::uint8_t>& out, std::uint64_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) out.push_back(static_cast<std::uint8_t>(value >> (i * 8U)));
}
[[nodiscard]] inline std::uint64_t get(std::span<const std::uint8_t> in, std::size_t offset, unsigned count) {
    std::uint64_t value{};
    for (unsigned i = 0; i < count; ++i) value |= static_cast<std::uint64_t>(in[offset + i]) << (i * 8U);
    return value;
}
inline void put_payload(std::vector<std::uint8_t>& out, const MatchPingPayload& value) {
    put(out, static_cast<std::uint8_t>(value.target), 1);
    put(out, value.object, 8);
    for (const auto coordinate : value.point) put(out, std::bit_cast<std::uint32_t>(coordinate), 4);
}
inline constexpr std::size_t payload_bytes = 21;
[[nodiscard]] inline std::optional<MatchPingPayload> payload(std::span<const std::uint8_t> frame, std::size_t offset) {
    if (frame.size() != offset + payload_bytes || frame[offset] > static_cast<std::uint8_t>(MatchPingTarget::battle_spectator))
        return std::nullopt;
    MatchPingPayload value;
    value.target = static_cast<MatchPingTarget>(frame[offset]);
    value.object = get(frame, offset + 1, 8);
    for (std::size_t i = 0; i < value.point.size(); ++i) {
        value.point[i] = std::bit_cast<float>(static_cast<std::uint32_t>(get(frame, offset + 9 + 4 * i, 4)));
        if (!std::isfinite(value.point[i])) return std::nullopt;
    }
    if ((value.target == MatchPingTarget::planet || value.target == MatchPingTarget::fleet) && !value.object)
        return std::nullopt;
    return value;
}
} // namespace ping_wire_detail

[[nodiscard]] inline std::vector<std::uint8_t> match_ping_request(const MatchPingPayload& value) {
    std::vector<std::uint8_t> frame{match_ping_request_kind};
    ping_wire_detail::put_payload(frame, value);
    return frame;
}
[[nodiscard]] inline std::optional<MatchPingPayload> parse_match_ping_request(std::span<const std::uint8_t> frame) {
    if (frame.empty() || frame.front() != match_ping_request_kind) return std::nullopt;
    return ping_wire_detail::payload(frame, 1);
}
[[nodiscard]] inline std::vector<std::uint8_t> match_ping_notification(const MatchPingOrdered& value) {
    std::vector<std::uint8_t> frame{match_ping_ordered_kind};
    ping_wire_detail::put(frame, value.sequence, 8);
    ping_wire_detail::put(frame, value.seat, 4);
    ping_wire_detail::put_payload(frame, value.payload);
    return frame;
}
[[nodiscard]] inline std::optional<MatchPingOrdered> parse_match_ping_notification(std::span<const std::uint8_t> frame) {
    if (frame.size() != 13 + ping_wire_detail::payload_bytes || frame.front() != match_ping_ordered_kind) return std::nullopt;
    const auto value = ping_wire_detail::payload(frame, 13);
    if (!value) return std::nullopt;
    const auto sequence = ping_wire_detail::get(frame, 1, 8);
    if (!sequence) return std::nullopt;
    return MatchPingOrdered{sequence, static_cast<std::uint32_t>(ping_wire_detail::get(frame, 9, 4)), *value};
}

// Used on the same thread that owns the match transport; a presenter consumes a copy under the hub's lock.
// Roster identities and the alliance relation come from the current admitted match, never from a request.
class MatchPingService {
public:
    struct Seat {
        std::uint32_t player{};
        bool spectator{};
        bool active{true};
        std::uint32_t seat_id{};
    };
    struct Options {
        PeerIndex self{}, host{};
        std::vector<Seat> seats;
        const ChatAllianceSource* alliances{};
    };
    explicit MatchPingService(Options options) : options_(std::move(options)) {}

    void bind(MessageTransport& transport) noexcept { transport_ = &transport; }
    void unbind() noexcept { transport_ = nullptr; }
    // #10655: the pings follow the peer that orders the chat. The new one numbers on from the last ping it saw, which can be
    // behind the old one's, so the others take its numbering from its first notification.
    void set_host(PeerIndex host) noexcept {
        if (host == options_.host) return;
        options_.host = host;
        if (options_.self != host) last_sequence_ = 0;
    }
    void set_alliances(const ChatAllianceSource* alliances) {
        options_.alliances = alliances;
        std::erase_if(latest_, [&](const auto& entry) { return !visible(entry.message.seat, options_.self); });
    }
    void set_seats(std::vector<Seat> seats) {
        std::erase_if(latest_, [&](const auto& entry) {
            const auto i = entry.message.seat;
            return i >= seats.size() || i >= options_.seats.size() || options_.seats[i].player != seats[i].player
                || options_.seats[i].spectator != seats[i].spectator || options_.seats[i].seat_id != seats[i].seat_id
                || !seats[i].active;
        });
        options_.seats = std::move(seats);
        std::erase_if(latest_, [&](const auto& entry) { return !visible(entry.message.seat, options_.self); });
    }
    void depart(PeerIndex seat) {
        if (seat >= options_.seats.size()) return;
        auto seats = options_.seats;
        seats[seat].active = false;
        set_seats(std::move(seats));
    }
    [[nodiscard]] static bool handles(std::uint8_t kind) noexcept {
        return kind == match_ping_request_kind || kind == match_ping_ordered_kind;
    }

    // The host orders admitted requests and never trusts a transmitted seat or player.
    [[nodiscard]] bool post(const MatchPingPayload& payload, std::uint64_t now_ms) {
        const auto frame = match_ping_request(payload);
        if (!parse_match_ping_request(frame) || !valid_seat(options_.self)) return false;
        if (options_.self == options_.host) return publish(options_.self, payload, now_ms);
        return transport_ && budget(options_.self, now_ms) && static_cast<bool>(transport_->send(options_.host, frame));
    }

    // A bad frame is dropped, never disconnects the match, and returns false to the caller for diagnostics.
    [[nodiscard]] bool receive(const Received& received, std::uint64_t now_ms) {
        const auto& frame = received.frame;
        if (frame.empty() || !valid_seat(received.from)) return false;
        if (frame.front() == match_ping_request_kind) {
            if (options_.self != options_.host || received.from == options_.self) return false;
            const auto payload = parse_match_ping_request(frame);
            return payload && publish(received.from, *payload, now_ms);
        }
        if (frame.front() != match_ping_ordered_kind || options_.self == options_.host || received.from != options_.host)
            return false;
        const auto message = parse_match_ping_notification(frame);
        if (!message || !valid_seat(message->seat) || message->sequence <= last_sequence_
            || (message->payload.target == MatchPingTarget::battle_spectator && !options_.seats[message->seat].spectator)
            || !visible(message->seat, options_.self)) return false;
        last_sequence_ = message->sequence;
        remember(*message, now_ms);
        return true;
    }
    [[nodiscard]] const std::vector<MatchPingReceived>& latest() const noexcept { return latest_; }

private:
    [[nodiscard]] bool valid_seat(PeerIndex seat) const noexcept {
        return seat < options_.seats.size() && options_.seats[seat].active
            && (options_.seats[seat].spectator || options_.seats[seat].player != 0);
    }
    [[nodiscard]] bool same_slot(PeerIndex a, PeerIndex b) const noexcept {
        const auto& x = options_.seats[a]; const auto& y = options_.seats[b];
        return x.spectator || y.spectator ? a == b : x.player == y.player;
    }
    [[nodiscard]] bool visible(PeerIndex sender, PeerIndex viewer) const noexcept {
        if (!valid_seat(sender) || !valid_seat(viewer)) return false;
        const auto& a = options_.seats[sender]; const auto& b = options_.seats[viewer];
        if (a.spectator || b.spectator) return a.spectator && b.spectator;
        return sender == viewer || same_slot(sender, viewer)
            || (options_.alliances && options_.alliances->allied(sender, viewer));
    }
    // A modified client can send as fast as it likes; what is over the limit is dropped and not relayed.
    [[nodiscard]] bool budget(PeerIndex sender, std::uint64_t now_ms) {
        if (times_.size() <= sender) times_.resize(static_cast<std::size_t>(sender) + 1);
        auto& recent = times_[sender];
        while (!recent.empty() && now_ms - std::min(now_ms, recent.front()) >= match_ping_window_ms) recent.pop_front();
        if (recent.size() >= match_pings_per_window) return false;
        recent.push_back(now_ms);
        return true;
    }
    [[nodiscard]] bool publish(PeerIndex sender, const MatchPingPayload& payload, std::uint64_t now_ms) {
        if (!valid_seat(sender) || last_sequence_ == UINT64_MAX) return false;
        if (payload.target == MatchPingTarget::battle_spectator && !options_.seats[sender].spectator) return false;
        if (!budget(sender, now_ms)) return false;
        MatchPingOrdered message{++last_sequence_, sender, payload};
        if (visible(sender, options_.self)) remember(message, now_ms);
        if (transport_) {
            const auto frame = match_ping_notification(message);
            for (PeerIndex peer = 0; peer < options_.seats.size(); ++peer)
                if (peer != options_.self && visible(sender, peer)) static_cast<void>(transport_->send(peer, frame));
        }
        return true;
    }
    void remember(const MatchPingOrdered& message, std::uint64_t now_ms) {
        std::erase_if(latest_, [&](const auto& previous) { return same_slot(previous.message.seat, message.seat); });
        const auto& seat = options_.seats[message.seat];
        latest_.push_back({message, now_ms, seat.player, seat.seat_id, seat.spectator}); // one per admitted player or spectator seat
    }

    Options options_;
    MessageTransport* transport_{};
    std::vector<MatchPingReceived> latest_;
    std::vector<std::deque<std::uint64_t>> times_; // per seat, recent accepted times (ms)
    std::uint64_t last_sequence_{};
};
} // namespace eawr::net
