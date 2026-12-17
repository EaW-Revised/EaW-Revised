#include "eawr/net/match_chat.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <utility>

namespace eawr::net {
namespace {
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint8_t replay_flag = 0x80;
constexpr std::size_t line_header = 1 + 8 + 4 + 1 + 2;

core::Result<void> refuse(std::string_view code, std::string message) {
    core::Diagnostic diagnostic; diagnostic.code = code; diagnostic.message = std::move(message);
    return core::Result<void>::failure(std::move(diagnostic));
}
constexpr std::string_view unbound_code = "EAWR-NET-1802";

void put16(Bytes& out, std::uint16_t v) { out.push_back(static_cast<std::uint8_t>(v)); out.push_back(static_cast<std::uint8_t>(v >> 8U)); }
void put32(Bytes& out, std::uint32_t v) { for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8U * i))); }
void put64(Bytes& out, std::uint64_t v) { for (unsigned i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8U * i))); }
std::uint64_t get(const std::uint8_t* at, unsigned bytes) {
    std::uint64_t v{};
    for (unsigned i = 0; i < bytes; ++i) v |= static_cast<std::uint64_t>(at[i]) << (8U * i);
    return v;
}

// Strict UTF-8 (no overlongs, surrogates or code points above U+10FFFF). Returns the code point count.
std::optional<std::size_t> utf8_characters(std::string_view text) {
    std::size_t count{};
    for (std::size_t i = 0; i < text.size(); ++count) {
        const auto lead = static_cast<std::uint8_t>(text[i]);
        std::size_t extra{};
        std::uint32_t cp{};
        if (lead < 0x80) { cp = lead; }
        else if (lead >= 0xC2 && lead <= 0xDF) { extra = 1; cp = lead & 0x1FU; }
        else if (lead >= 0xE0 && lead <= 0xEF) { extra = 2; cp = lead & 0x0FU; }
        else if (lead >= 0xF0 && lead <= 0xF4) { extra = 3; cp = lead & 0x07U; }
        else return std::nullopt;
        if (i + extra >= text.size()) return std::nullopt;
        for (std::size_t k = 1; k <= extra; ++k) {
            const auto next = static_cast<std::uint8_t>(text[i + k]);
            if ((next & 0xC0U) != 0x80U) return std::nullopt;
            cp = (cp << 6U) | (next & 0x3FU);
        }
        if ((extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return std::nullopt;
        i += extra + 1;
    }
    return count;
}
// The one canonical form: no control characters, no leading/trailing spaces, valid UTF-8. nullopt = invalid bytes.
std::optional<std::string> canonical(std::string_view text) {
    if (!utf8_characters(text)) return std::nullopt;
    std::string out;
    for (const char c : text) {
        const auto byte = static_cast<std::uint8_t>(c);
        if (byte < 0x20 || byte == 0x7F) continue;
        out.push_back(c);
    }
    const auto first = out.find_first_not_of(' ');
    if (first == std::string::npos) return std::string{};
    return out.substr(first, out.find_last_not_of(' ') - first + 1);
}
bool within_limits(const std::string& text) {
    const auto characters = utf8_characters(text);
    return characters && *characters <= match_chat_max_characters && text.size() <= match_chat_max_bytes;
}
} // namespace

MatchChatService::MatchChatService(MatchChatOptions options)
    : self_(options.self), host_(options.host), home_(options.host), roles_(std::move(options.roles)), allied_(std::move(options.allied)) {}

ChatRole MatchChatService::role_of(PeerIndex peer) const noexcept {
    return peer < roles_.size() ? roles_[peer] : ChatRole::bystander;
}

bool MatchChatService::visible_to(const ChatMessage& message, PeerIndex viewer) const {
    if (message.channel == ChatChannel::all) return true;
    if (message.sender == viewer) return true;
    if (role_of(message.sender) == ChatRole::bystander || role_of(viewer) == ChatRole::bystander) return false;
    return allied_ && allied_->allied(message.sender, viewer);
}

bool MatchChatService::budget(PeerIndex peer, std::uint64_t now_ms) {
    if (times_.size() <= peer) times_.resize(peer + 1);
    auto& recent = times_[peer];
    while (!recent.empty() && now_ms - std::min(now_ms, recent.front()) >= match_chat_window_ms) recent.pop_front();
    if (recent.size() >= match_chat_messages_per_window) return false;
    recent.push_back(now_ms);
    return true;
}

core::Result<void> MatchChatService::send_to(PeerIndex peer, const Bytes& frame) {
    auto sent = transport_ ? transport_->send(peer, frame) : refuse(unbound_code, "match chat has no transport");
    if (!sent) send_error_ = sent.error().code;
    return sent;
}

void MatchChatService::elect(const std::vector<bool>& departed) {
    if (!transport_) return;
    const auto peers = transport_->peer_count();
    const auto here = [&](const PeerIndex peer) { return peer < peers && !(peer < departed.size() && departed[peer]); };
    const auto open = [&](const PeerIndex peer) { return peer != self_ && here(peer) && transport_->link(peer) == LinkState::open; };
    bool others{}, reaches{};
    for (PeerIndex peer = 0; peer < peers; ++peer) {
        others = others || (peer != self_ && here(peer));
        reaches = reaches || open(peer);
    }
    // This peer only takes over while somebody would get its lines, or nobody else is left to.
    const auto serves = [&](const PeerIndex peer) { return peer == self_ ? reaches || !others : open(peer); };
    PeerIndex next = home_;
    if (!serves(next))
        for (PeerIndex peer = 0; peer < peers; ++peer)
            if (here(peer) && serves(peer)) { next = peer; break; }
    if (next == host_) return;
    host_ = next;
    fetch_trigger_ = 0;
    new_numbering_ = !is_host();
    if (!is_host()) {
        for (const auto& request : unconfirmed_) static_cast<void>(send_request(request.channel, request.text));
        return;
    }
    sequence_ = next_ - 1;
    for (auto* requests : {&early_, &unconfirmed_}) {
        for (auto& request : *requests)
            if (here(request.sender)) static_cast<void>(publish(request.sender, request.channel, std::move(request.text)));
        requests->clear();
    }
}

void MatchChatService::remember(ChatMessage message) {
    log_.push_back(std::move(message));
    while (log_.size() > match_chat_history_limit) log_.pop_front();
}

namespace {
Bytes line_frame(const ChatMessage& message, bool replay) {
    Bytes frame{match_chat_line_kind};
    put64(frame, message.sequence);
    put32(frame, message.sender);
    frame.push_back(static_cast<std::uint8_t>(static_cast<std::uint8_t>(message.channel) | (replay ? replay_flag : 0)));
    put16(frame, static_cast<std::uint16_t>(message.text.size()));
    frame.insert(frame.end(), message.text.begin(), message.text.end());
    return frame;
}
} // namespace

ChatPostResult MatchChatService::publish(PeerIndex sender, ChatChannel channel, std::string text) {
    if (sequence_ == std::numeric_limits<std::uint64_t>::max()) return ChatPostResult::send_failed;
    ChatMessage message{++sequence_, sender, channel, std::move(text)};
    next_ = message.sequence + 1;
    remember(message);
    if (transport_) {
        const auto frame = line_frame(message, false);
        const auto peers = transport_->peer_count();
        // A full or closed pair drops this line for that peer only; the peer recovers it from the history by fetch.
        for (PeerIndex peer = 0; peer < peers; ++peer)
            if (peer != self_) static_cast<void>(transport_->send(peer, frame));
    }
    return ChatPostResult::sent;
}

ChatPostResult MatchChatService::post(std::string_view text, ChatChannel channel, std::uint64_t now_ms) {
    const auto clean = canonical(text);
    if (!clean || clean->empty()) return ChatPostResult::empty;
    if (!within_limits(*clean)) return ChatPostResult::too_long;
    if (channel == ChatChannel::allies && role_of(self_) == ChatRole::bystander) return ChatPostResult::not_allowed;
    if (!budget(self_, now_ms)) return ChatPostResult::rate_limited;
    if (is_host()) return publish(self_, channel, *clean);
    if (!send_request(channel, *clean)) return ChatPostResult::send_failed;
    unconfirmed_.push_back({self_, channel, *clean});
    while (unconfirmed_.size() > match_chat_messages_per_window) unconfirmed_.pop_front();
    return ChatPostResult::sent;
}

core::Result<void> MatchChatService::send_request(const ChatChannel channel, const std::string_view text) {
    Bytes frame{match_chat_request_kind, static_cast<std::uint8_t>(channel)};
    put16(frame, static_cast<std::uint16_t>(text.size()));
    frame.insert(frame.end(), text.begin(), text.end());
    return send_to(host_, frame);
}

void MatchChatService::confirm(const ChatMessage& message) {
    const auto same = [&](const Request& request) {
        return request.sender == message.sender && request.channel == message.channel && request.text == message.text;
    };
    for (auto* requests : {&unconfirmed_, &early_})
        if (const auto found = std::find_if(requests->begin(), requests->end(), same); found != requests->end()) requests->erase(found);
}

core::Result<void> MatchChatService::request_catch_up() {
    if (is_host()) return core::Result<void>::success();
    Bytes frame{match_chat_fetch_kind};
    put64(frame, next_);
    return send_to(host_, frame);
}

core::Result<void> MatchChatService::receive(const Received& received, std::uint64_t now_ms) {
    const auto reject = [this]() { ++refused_; return core::Result<void>::success(); };
    const auto& frame = received.frame;
    if (frame.empty() || !handles(frame.front())) return reject();
    const auto kind = frame.front();
    if (kind == match_chat_request_kind) {
        if (frame.size() < 4) return reject();
        const auto channel = frame[1];
        const auto length = static_cast<std::size_t>(get(&frame[2], 2));
        if (channel > static_cast<std::uint8_t>(ChatChannel::allies) || frame.size() != 4 + length)
            return reject();
        std::string text(reinterpret_cast<const char*>(frame.data() + 4), length);
        const auto clean = canonical(text);
        if (!clean || *clean != text || clean->empty() || !within_limits(*clean)) { return reject(); }
        const auto sender = received.from;
        if (sender >= (transport_ ? transport_->peer_count() : roles_.size()) || sender == self_) return reject();
        const auto chosen = static_cast<ChatChannel>(channel);
        if (!is_host()) {
            // Refused, but kept: the sender may have seen the host leave before this peer did.
            early_.push_back({sender, chosen, *clean});
            while (early_.size() > match_chat_messages_per_window) early_.pop_front();
            return reject();
        }
        // Bystanders speak to ALL only: ALLIES from one is refused (and never relayed).
        if (chosen == ChatChannel::allies && role_of(sender) == ChatRole::bystander) { ++refused_; return core::Result<void>::success(); }
        if (!budget(sender, now_ms)) { ++refused_; return core::Result<void>::success(); }
        static_cast<void>(publish(sender, chosen, *clean));
        return core::Result<void>::success();
    }
    if (kind == match_chat_fetch_kind) {
        if (!is_host()) return reject();
        if (frame.size() != 9) return reject();
        const auto from = get(&frame[1], 8);
        if (received.from == self_ || received.from >= (transport_ ? transport_->peer_count() : roles_.size())) return reject();
        if (fetch_times_.size() <= received.from) fetch_times_.resize(received.from + 1);
        auto& recent = fetch_times_[received.from];
        while (!recent.empty() && now_ms - std::min(now_ms, recent.front()) >= match_chat_window_ms) recent.pop_front();
        if (recent.size() >= match_chat_messages_per_window) { ++refused_; return core::Result<void>::success(); }
        recent.push_back(now_ms);
        for (const auto& line : log_)
            if (line.sequence >= from) static_cast<void>(send_to(received.from, line_frame(line, true)));
        return core::Result<void>::success();
    }
    // chat line
    if (received.from != host_ || is_host()) return reject();
    if (frame.size() < line_header) return reject();
    const auto length = static_cast<std::size_t>(get(&frame[14], 2));
    const auto channel_byte = frame[13];
    const bool replay = (channel_byte & replay_flag) != 0;
    if ((channel_byte & static_cast<std::uint8_t>(~replay_flag)) > static_cast<std::uint8_t>(ChatChannel::allies)
        || frame.size() != line_header + length)
        return reject();
    ChatMessage message{get(&frame[1], 8), static_cast<PeerIndex>(get(&frame[9], 4)),
        static_cast<ChatChannel>(channel_byte & static_cast<std::uint8_t>(~replay_flag)),
        std::string(reinterpret_cast<const char*>(frame.data() + line_header), length)};
    const auto clean = canonical(message.text);
    if (message.sequence == 0 || !clean || *clean != message.text || !within_limits(message.text))
        return reject();
    if (std::exchange(new_numbering_, false) && message.sequence < next_) next_ = message.sequence;
    if (message.sequence < next_) return core::Result<void>::success();
    if (message.sequence > next_) {
        if (replay) {
            lost_ += message.sequence - next_; // the host history starts after the gap
            next_ = message.sequence;
        } else {
            if (message.sequence > fetch_trigger_) {
                if (request_catch_up()) fetch_trigger_ = message.sequence;
                else ++refused_;
                return core::Result<void>::success();
            }
            return core::Result<void>::success();
        }
    }
    confirm(message);
    remember(std::move(message));
    ++next_;
    return core::Result<void>::success();
}

} // namespace eawr::net
