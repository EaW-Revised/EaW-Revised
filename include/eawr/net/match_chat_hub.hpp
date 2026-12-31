#pragma once

// The wiring side of the match chat service (#9181, wiring conditions of the #9182 reviews).
//
// MatchChatHub OWNS what the bare MatchChatService only borrows:
//   - the service itself, for the whole match (it survives the galaxy <-> battle handoff and a recovered session);
//   - the alliance source, as a VALUE (ChatAllianceTable, a seat x seat matrix the driver refreshes from the live
//     players_allied / ControlRelation at every handoff and alliance change), so no pointer into a dying game
//     session can outlive its owner (GC, MM);
//   - the role table (bystanders from the stay-out source, one table per match, every peer builds it from the same
//     setup data) and the departed seats (SK: no chat from a departed seat, the way sealed input from one is ignored);
//   - one monotonic match clock for the rate window (SK nit a: a battle clock restarting at 0 must not freeze a sender);
//   - the periodic request_catch_up() retry (MM), including in a quiet room.
// It chains into the session's message handler instead of replacing it (SK: setup.cpp already owns one).
//
// Threads. attach / detach / pump / set_* / depart run on the simulation thread (the thread that pumps the session and
// polls the transport). submit / snapshot / revision / take_notices are for the presentation thread. One mutex guards
// the service and the queues; the presentation side only ever sees an immutable published snapshot.
//
// Out of sim by construction: nothing here touches SeatInput, SealedBatch, the journal, replays, saves or any hash, and
// nothing here writes a file: chat is not logged (owner 12-02: no chat in logs or replays).

#include "eawr/net/match_chat.hpp"
#include "eawr/net/match_ping.hpp"
#include "eawr/net/transport.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eawr::net {

class LockstepSession;

// A seat x seat "allied" matrix. Symmetric, reflexive, default false between different seats; a seat outside the table
// is allied to nobody (so a neutral or unknown seat never reads as an ally, SK 3).
class ChatAllianceTable final : public ChatAllianceSource {
public:
    ChatAllianceTable() = default;
    explicit ChatAllianceTable(std::size_t seats) : seats_(seats), allied_(seats * seats, false) {}
    void set(PeerIndex a, PeerIndex b, bool allied) {
        if (a >= seats_ || b >= seats_) return;
        allied_[static_cast<std::size_t>(a) * seats_ + b] = allied;
        allied_[static_cast<std::size_t>(b) * seats_ + a] = allied;
    }
    [[nodiscard]] bool allied(PeerIndex sender, PeerIndex viewer) const override {
        if (sender == viewer) return true;
        if (sender >= seats_ || viewer >= seats_) return false;
        return allied_[static_cast<std::size_t>(sender) * seats_ + viewer];
    }
    [[nodiscard]] std::size_t seats() const noexcept { return seats_; }
    friend bool operator==(const ChatAllianceTable& a, const ChatAllianceTable& b) { return a.seats_ == b.seats_ && a.allied_ == b.allied_; }
private:
    std::size_t seats_{};
    std::vector<bool> allied_;
};

// Display data of one seat, supplied by the driver from the admitted roster. Never sent on the wire.
struct ChatSeatLabel {
    std::string name;
    // The lobby slot's colour INDEX (retail MP_Color_* in gameconstants.xml order, WGUI-151): the window maps it to the
    // colour its data gives, so no RGB is copied into the net layer.
    std::uint32_t colour_index{};
    friend bool operator==(const ChatSeatLabel&, const ChatSeatLabel&) = default;
};

// One displayable line, already filtered for the local viewer.
struct ChatLine {
    std::uint64_t sequence{};   // 0 for a local system line
    PeerIndex sender{};
    ChatChannel channel{};
    ChatRole sender_role{ChatRole::player};
    bool system{};              // "<name> has left the game": built locally from the agreed departure, never networked
    std::string text;           // empty for a departure line (the UI words it); the cheat's verb for a cheat line
    // DC-7 #8374: "<name> used <cheat>", built locally from the executed, replay-recorded debug command; never networked.
    // `announcement` is its identity (the battle's debug-command ordinal + 1), so a window shows each one once. A departure line
    // counts its own: a seat that somebody else took can be left a second time.
    bool cheat{};
    std::uint64_t announcement{};
    // Hot join: who this line is from, when somebody else plays the seat now. Empty: the seat's label in `seats`.
    std::optional<ChatSeatLabel> former{};
    friend bool operator==(const ChatLine&, const ChatLine&) = default;
};

struct ChatSnapshot {
    std::uint64_t revision{};
    PeerIndex self{};
    ChatRole self_role{ChatRole::player};
    std::vector<ChatSeatLabel> seats;
    std::vector<ChatLine> lines;      // oldest first, what the local viewer may see, bounded
    std::uint64_t lost_lines{};       // lines the host history no longer held
    std::uint64_t refused_frames{};   // frames refused (malformed, departed seat, over rate): informational
    bool attached{};
    bool local_only{};                // a replay watcher's window: nothing can be posted, neither a line nor a ping
};

class MatchChatHub {
public:
    struct Options {
        PeerIndex self{};
        PeerIndex host{};
        std::vector<ChatRole> roles;        // per peer, the match setup's table
        std::vector<ChatSeatLabel> seats;   // per peer
    };
    // Our choices, not retail values: how often a guest asks the host for anything it missed, and how many local
    // posts may wait for the next simulation-thread pump.
    static constexpr std::uint64_t catch_up_interval_ms = 5'000;
    static constexpr std::size_t outbox_limit = 16;
    static constexpr std::size_t notice_limit = 8;

    explicit MatchChatHub(Options options);
    ~MatchChatHub();
    MatchChatHub(const MatchChatHub&) = delete;
    MatchChatHub& operator=(const MatchChatHub&) = delete;

    // --- simulation thread -------------------------------------------------------------------------------------
    // Binds the service to this session's transport and chains its handler in front of the session's own. Call again
    // for the child battle's / the recovered session; call detach() before the old transport or session dies.
    // `now_ms` is the session's pump clock; the hub keeps its own monotonic match clock across the handoff.
    void attach(LockstepSession& session, MessageTransport& transport, std::uint64_t now_ms);
    // On the session's own transport: the peer indices of the chat are the session's seats, whatever the stream below is.
    void attach(LockstepSession& session, std::uint64_t now_ms);
    void detach();
    // DC-7 #8374: a replay watcher's window. No transport and no session: the hub only shows the local lines (the per-cheat
    // announcements); nothing can be posted (submit() refuses) and nothing is sent.
    void attach_local();
    // Without a session (the picture harness and tests): binds only the transport. Frames then arrive through
    // receive_frame(), as the chained handler would deliver them. A driver never uses these two.
    void attach(MessageTransport& transport, std::uint64_t now_ms);
    void receive_frame(Received received);
    // Drains the posts the presentation queued, retries the catch-up, republishes the snapshot if anything changed.
    void pump(std::uint64_t now_ms);
    // The alliance of THIS moment; call at every handoff and on every alliance change.
    void set_alliance(ChatAllianceTable table);
    void set_roles(std::vector<ChatRole> roles);
    void set_seat_labels(std::vector<ChatSeatLabel> seats);
    // #9382: the admitted roster for presentation-only ping messages.
    void set_ping_roster(std::vector<MatchPingService::Seat> seats);
    // An agreed departure: later chat requests from the seat are refused and the window shows one "left the game" line.
    void depart(PeerIndex seat);
    // The seat is played again (its player returned, or a new person took it): its chat requests are accepted from now on.
    void come_back(PeerIndex seat);
    // Hot join: another person plays the seat from now on. What the former one said and did here keeps their name and colour.
    void replace_player(PeerIndex seat, ChatSeatLabel label);
    // DC-7 #8374: one local "<seat> used <verb>" line for an executed cheat. `id` is the battle's debug-command ordinal + 1:
    // announcing the same id twice (a recovered session replays its record) keeps one line. Local only, never re-sent.
    void announce_cheat(PeerIndex seat, std::uint64_t id, std::string verb);

    // --- presentation thread ----------------------------------------------------------------------------------
    // Queues a line for the next pump. False when the queue is full (the caller shows the refused notice).
    [[nodiscard]] bool submit(std::string text, ChatChannel channel);
    // Queues a ping for the next pump. False when the queue is full or the hub is a replay watcher's.
    [[nodiscard]] bool submit_ping(MatchPingPayload payload);
    // The newest ping of every sender the local viewer may see; its display time is the caller's to check.
    [[nodiscard]] std::vector<MatchPingReceived> ping_snapshot() const;
    [[nodiscard]] std::shared_ptr<const ChatSnapshot> snapshot() const;
    // Changes whenever the published snapshot does; lock-free so a per-frame reader locks only when it moved.
    [[nodiscard]] std::uint64_t revision() const noexcept;
    // Results of the local posts the service did not send (empty, too long, rate limited, not allowed, send failed).
    [[nodiscard]] std::vector<ChatPostResult> take_notices();
    // #10655: one "cause=..." entry for every line that did not leave, for the log. Never the text of a message.
    [[nodiscard]] std::vector<std::string> take_refusals();
    // #10655: the seat that orders the chat now, for logs and tests.
    [[nodiscard]] PeerIndex orderer() const;

    class Impl;
private:
    std::shared_ptr<Impl> impl_;
};

// The one hub a window can show: the running match's. A driver publishes its hub when the match starts and retires it
// when the match ends (retire only clears it if it is still the published one). Presentation reads current() per frame.
class ActiveMatchChat {
public:
    static void publish(std::shared_ptr<MatchChatHub> hub);
    static void retire(const MatchChatHub* hub);
    [[nodiscard]] static std::shared_ptr<MatchChatHub> current();
};

} // namespace eawr::net
