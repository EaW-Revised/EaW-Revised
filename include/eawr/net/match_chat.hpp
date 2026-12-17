#pragma once

// In-game match chat service (owner GO 12-02; retail MP-20: chat is an unscheduled, non-sim event).
//
// One service per match, owned ABOVE the session so it survives the galaxy <-> battle handoff (a child battle is a new
// LockstepSession over the same peers; the service keeps its sequence, log and history). It never touches SeatInput,
// SealedBatch, the journal, replays, saves or any hash: its frames are an out-of-sim message kind on the authenticated
// per-peer stream (the kind byte outside the sealed batches, like lobby chat 74/75).
//
// Host-ordered broadcast: a guest sends a request to the host; the host validates it, assigns a match-wide sequence
// number and sends the line to every other peer (players and bystanders). The host's own posts take the same path.
// ALLIES is a channel TAG only: privacy is presentation (owner 12-02), so every peer receives every line and the client
// decides display with visible_to(), using the same alliance source as its HUD (players_allied / ControlRelation).
//
// Wire (little-endian, no version byte; kinds 104..106 follow the lobby range 72..103):
//   104 chat_request  guest -> host : channel:u8, text_len:u16, text
//   105 chat_line     host -> peers : sequence:u64, sender:u32, channel:u8 (bit 7 = history replay), text_len:u16, text
//   106 chat_fetch    peer -> host  : first_missing:u64   (host answers with chat_line frames from its history)
#include "eawr/core/result.hpp"
#include "eawr/net/transport.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::net {

inline constexpr std::uint8_t match_chat_request_kind = 104, match_chat_line_kind = 105, match_chat_fetch_kind = 106;

// Limits. All are OUR choices (retail has none we measured): chosen to bound a chat burst
// (8 MiB / 4096 frames per pair, MM answer 12-02) and stays one readable line.
// Characters match lobby chat and the online client (128, design sec 3); bytes bound UTF-8 on the wire.
inline constexpr std::size_t match_chat_max_characters = 128;
inline constexpr std::size_t match_chat_max_bytes = 4 * match_chat_max_characters;
// Host history = the lines a reconnecting or transitioning peer can still recover. Same bound as the lobby's chat_history.
inline constexpr std::size_t match_chat_history_limit = 128;
// Per sender: 4 messages per 2 s, the staging floor (LobbyLimits::chat_messages_per_window / chat_window_ms).
inline constexpr std::size_t match_chat_messages_per_window = 4;
inline constexpr std::uint64_t match_chat_window_ms = 2'000;

enum class ChatChannel : std::uint8_t { all = 0, allies = 1 };
enum class ChatRole : std::uint8_t { player = 0, bystander = 1 };
enum class ChatPostResult : std::uint8_t { sent, empty, too_long, rate_limited, not_allowed, send_failed };

struct ChatMessage {
    std::uint64_t sequence{};  // match-wide, assigned by the host, starts at 1
    PeerIndex sender{};        // transport peer index == match seat index
    ChatChannel channel{};
    std::string text;
    friend bool operator==(const ChatMessage&, const ChatMessage&) = default;
};

class ChatAllianceSource {
public:
    virtual ~ChatAllianceSource() = default;
    virtual bool allied(PeerIndex sender, PeerIndex viewer) const = 0;
};

struct MatchChatOptions {
    PeerIndex self{};
    PeerIndex host{};
    // Role per peer, indexed by peer; the HOST's table is authoritative (the wire carries no role).
    std::vector<ChatRole> roles;
    // Alliance source: the same query the HUD uses (players_allied in skirmish, ControlRelation in GC). Updated live
    // through set_alliance(); a service without one treats nobody as allied.
    const ChatAllianceSource* allied{};
};

class MatchChatService {
public:
    explicit MatchChatService(MatchChatOptions options);

    // Binds the (new) transport: first match transport, a reconnected one, or the child battle's. The log, sequence and
    // history survive; call request_catch_up() after rebinding a guest.
    void bind(MessageTransport& transport) noexcept { transport_ = &transport; }
    void unbind() noexcept { transport_ = nullptr; }
    void set_alliance(const ChatAllianceSource* allied) noexcept { allied_ = allied; }
    void set_roles(std::vector<ChatRole> roles) { roles_ = std::move(roles); }

    // #10655: who orders the chat now: the match's host, and while that peer is gone or its link is not open, the lowest seat
    // that can still reach the others. `departed` marks the seats that left. A peer that takes over numbers on from the last
    // line it saw; the others take the new numbering from its first line, also when that is behind the old one.
    void elect(const std::vector<bool>& departed);
    [[nodiscard]] PeerIndex host() const noexcept { return host_; }
    // The transport's diagnostic code of the last send that failed ("" before any).
    [[nodiscard]] const std::string& last_send_error() const noexcept { return send_error_; }

    // Local send. Over-limit is dropped with the returned notice reason and never disconnects anyone.
    ChatPostResult post(std::string_view text, ChatChannel channel, std::uint64_t now_ms);

    // True for the three chat kinds; the match drivers call receive() from their message handler for these.
    [[nodiscard]] static bool handles(std::uint8_t kind) noexcept {
        return kind >= match_chat_request_kind && kind <= match_chat_fetch_kind;
    }
    // Peer-caused refusals and failed automatic fetches are counted and never end the match.
    [[nodiscard]] core::Result<void> receive(const Received& received, std::uint64_t now_ms);

    // Guest: ask the host for every line after the last one seen (after a reconnect or a session handoff). No-op on the host.
    [[nodiscard]] core::Result<void> request_catch_up();

    // Lines this peer has seen, oldest first, bounded to match_chat_history_limit.
    [[nodiscard]] const std::deque<ChatMessage>& log() const noexcept { return log_; }
    // Display filter. ALL: everyone. ALLIES: the sender and players allied to the sender; never a bystander
    // (bystanders cannot send ALLIES, and the host rejects it).
    [[nodiscard]] bool visible_to(const ChatMessage& message, PeerIndex viewer) const;
    [[nodiscard]] bool visible_locally(const ChatMessage& message) const { return visible_to(message, self_); }

    [[nodiscard]] std::uint64_t next_expected_sequence() const noexcept { return next_; }
    // Lines this peer could not recover (older than the host history); informational, for a presentation notice.
    [[nodiscard]] std::uint64_t lost_lines() const noexcept { return lost_; }
    // Count refused frames and failed automatic fetches; no peer is dropped.
    [[nodiscard]] std::uint64_t refused_requests() const noexcept { return refused_; }
    [[nodiscard]] bool is_host() const noexcept { return self_ == host_; }

private:
    [[nodiscard]] ChatRole role_of(PeerIndex peer) const noexcept;
    [[nodiscard]] bool budget(PeerIndex peer, std::uint64_t now_ms);
    [[nodiscard]] core::Result<void> send_to(PeerIndex peer, const std::vector<std::uint8_t>& frame);
    // Host: stamp, retain, record locally and broadcast.
    [[nodiscard]] ChatPostResult publish(PeerIndex sender, ChatChannel channel, std::string text);
    void remember(ChatMessage message);

    MessageTransport* transport_{};
    PeerIndex self_{}, host_{}, home_{}; // host_: who orders now; home_: the match's host
    std::vector<ChatRole> roles_;
    const ChatAllianceSource* allied_{};
    std::deque<ChatMessage> log_;      // lines this peer saw; on the host also the retained history
    std::uint64_t sequence_{};         // host: last assigned
    std::uint64_t next_{1};            // guest: next sequence to accept
    std::uint64_t fetch_trigger_{};    // guest: highest live sequence that already caused a fetch
    std::uint64_t lost_{}, refused_{};
    bool new_numbering_{}; // guest: the host changed and its first line has not arrived
    std::string send_error_;
    // #10655: peers notice a lost host at different moments. A guest keeps the lines it asked for until it sees them, and asks
    // the next orderer again; a peer that is asked before it has taken over keeps the request until it does.
    struct Request { PeerIndex sender{}; ChatChannel channel{}; std::string text; };
    std::deque<Request> unconfirmed_, early_;
    void confirm(const ChatMessage& message);
    [[nodiscard]] core::Result<void> send_request(ChatChannel channel, std::string_view text);
    std::vector<std::deque<std::uint64_t>> times_, fetch_times_; // per peer, recent accepted times (ms)
};

} // namespace eawr::net
