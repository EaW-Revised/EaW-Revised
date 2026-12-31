#pragma once
#include "relay_directory_codec.hpp"
#include "relay_prefix_budget.hpp"
#include "relay_secret.hpp"
#include <deque>
#include <map>
#include <optional>
#include <functional>

namespace eawr::net::relay {
class RoomService;
struct PasswordHashInput { std::string password, salt; };
struct PasswordHashOutput { std::string salt; core::Result<std::string> value; };
// One server owner orders admission and commits the seat before replying. Tests
// use the same state machine with a fake clock; no wall-time races or sockets.
class Directory {
public:
    using Time = RelayServer::Clock::time_point;
    explicit Directory(std::size_t max_rooms, std::size_t max_connections)
        : max_rooms_(max_rooms), max_principals_(max_connections * 4) {}
    struct BridgeHooks {
        std::function<bool(const std::string&, const std::string&, bool, bool)> valid;
        std::function<void(const std::string&)> bind;
        std::function<bool(const std::string&)> admit;
        std::function<void(const std::string&)> revoke;
    };
    void set_bridge_hooks(BridgeHooks hooks) { bridge_ = std::move(hooks); }
    // N-peer room scope (slice N3): the room service shares the admission commit and the room's lobby state.
    void set_room_scope(RoomService* scope) { scope_ = scope; }
    struct ScopeInfo { std::uint32_t capacity{}; bool passworded{}, bridged{}; PasswordRecord password; };
    // Host-only: the room must belong to this principal and ownership capability and not be closed or started.
    std::optional<ScopeInfo> scope_info(const std::string& room, const std::string& credential, const std::string& principal);
    void scope_state(const std::string& room, bool locked, bool closed);
    // The room's public text, as every browser sees it before Start; empty once the row is gone.
    std::optional<OnlineRoomMetadata> listing(const std::string& room) const;
    // Spends one password check of this prefix and of the whole service; false: over the limit.
    bool hash_allowed(const std::string& prefix, Time);
    Bytes request(std::uint64_t client, const std::string& prefix, const Bytes&, Time, PrefixBudgets&,
        std::optional<PasswordHashInput>* pending = nullptr, const PasswordHashOutput* completed = nullptr);
    void invalidate_bridge(const std::string& invitation);
    void close_bridge(const std::string& invitation);
    void disconnect(std::uint64_t client, Time);
    void expire(Time);
    bool operator_remove(const std::string& room, std::uint32_t seat);
    std::size_t rooms() const { return rooms_.size(); }
    std::size_t principals() const { return principals_.size(); }
private:
    struct Principal {
        Time touched{}, queried{}, chatted{};
        std::size_t connections{};
        bool has_queried{}, has_chatted{};
        std::string hosted;
    };
    struct Member { std::uint32_t seat{}; std::string name, principal; bool muted{}; };
    struct Room {
        OnlineRoomRow row;
        std::string ownership, principal, prefix;
        PasswordRecord password;
        std::string bridge_invitation, bridge_ownership;
        bool bridge_bound{}, bridge_consumed{}, scope_locked{}, scope_closed{};
        Time expires{};
        Budget passwords;
        std::uint32_t sequence{}, next_seat{2};
        std::map<std::uint64_t, Member> members;
        std::deque<OnlineChatLine> chat;
    };
    std::size_t max_rooms_, max_principals_;
    BridgeHooks bridge_;
    RoomService* scope_{};
    Budget hashes_;
    PrefixBudgets* budgets_{};
    std::map<std::string, Room> rooms_;
    std::map<std::string, Principal> principals_;
    std::map<std::uint64_t, std::string> clients_;
    void erase_room(std::map<std::string, Room>::iterator);
    void leave(std::uint64_t);
    Room* member_room(std::uint64_t);
    void restate_scoped_occupancy(Room&); // the row of a scoped room is the seat table, clamped to [1, capacity]
    Room* owned(const std::string&, const std::string&, const std::string&);
};
// PBKDF2-HMAC-SHA256, 120,000 iterations, 128-bit random salt, 256-bit result.
// Hashes and plaintext are never encoded in a response.
core::Result<std::string> password_hash(std::string_view password, std::string_view salt);
} // namespace eawr::net::relay
