#pragma once
// Shared by the contracts of the room scope (relay_room_tests.cpp) and of seat claims (relay_claim_tests.cpp): wire helpers, a
// fake sink and clock around RoomService and the real Directory, and the TLS server on loopback.

#include "../support/check.hpp"
#include "../support/result_require.hpp"
#include "eawr/net/network_introduction.hpp"
#include "eawr/net/relay_server.hpp"
#include "relay_directory.hpp"
#include "relay_prefix_budget.hpp"
#include "relay_renewal.hpp"
#include "relay_room.hpp"
#include "relay_tls.hpp"
#include "relay_turn_refresh.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace relay_room_test {
using namespace eawr::net;
using namespace eawr::net::relay;
using namespace std::chrono_literals;
using Time = RoomService::Time;
inline void expect(bool condition, const char* reason) {
    if (!condition) eawr::testing::require(condition, reason);
}
using eawr::testing::result_code_colon::require;
template<class F> void until(F predicate, const char* reason, std::chrono::milliseconds limit = 5s) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error(reason);
        std::this_thread::sleep_for(2ms);
    }
}
inline Kind kind_of(const Bytes& bytes) { expect(bytes.size() >= 2 && bytes[0] == 2, "Frame header"); return static_cast<Kind>(bytes[1]); }
inline unsigned number_of(const Bytes& bytes) {
    expect(bytes.size() == 6 && kind_of(bytes) == Kind::error, "Typed error frame");
    return read_u32(std::span(bytes).subspan(2));
}
inline unsigned closed_reason(const Bytes& bytes) {
    expect(bytes.size() == 6 && kind_of(bytes) == Kind::room_closed, "room_closed frame");
    return read_u32(std::span(bytes).subspan(2));
}

// ---- wire helpers --------------------------------------------------------------------------------------------------------
inline OnlineRoomMetadata info(std::uint32_t capacity) {
    OnlineRoomMetadata value; value.name = "Guest room"; value.host_name = "Host";
    value.build = "build-hash"; value.protocol = "protocol-tag"; value.content = "content-tag";
    value.mod = "mod-tag"; value.mode = "mode-from-data"; value.map = "map-from-data"; value.capacity = capacity; return value;
}
inline Bytes open_principal(const std::string& resume = {}) { auto bytes = message(Kind::directory_open); string(bytes, resume); return bytes; }
inline Bytes publish_request(OnlineRoomMetadata value, std::string password = {}) {
    auto bytes = message(Kind::directory_publish); string(bytes, ""); metadata(bytes, value); string(bytes, password); string(bytes, ""); string(bytes, "");
    return bytes;
}
inline Bytes heartbeat_request(const std::string& room, const std::string& ownership, OnlineRoomMetadata value) {
    auto bytes = message(Kind::directory_heartbeat); string(bytes, room); string(bytes, ownership); metadata(bytes, value); return bytes;
}
inline Bytes join_request(const std::string& room, std::string password, std::string name) {
    auto bytes = message(Kind::directory_join); string(bytes, room); string(bytes, password); string(bytes, name); return bytes;
}
inline Bytes room_open_request(const std::string& room, const std::string& ownership, const std::string& principal, const std::string& identity, std::uint32_t alias = 1) {
    auto bytes = message(Kind::room_open); string(bytes, room); string(bytes, ownership); string(bytes, principal); string(bytes, identity); u32(bytes, alias); return bytes;
}
inline Bytes attach_request(Kind kind, const std::string& first, const std::string& capability, const std::string& identity) {
    auto bytes = message(kind); string(bytes, first); string(bytes, capability); string(bytes, identity); return bytes;
}
inline Bytes signal_request(std::uint32_t destination, const Bytes& blob) {
    auto bytes = message(Kind::room_signal); u32(bytes, destination); bytes.insert(bytes.end(), blob.begin(), blob.end()); return bytes;
}
inline Bytes slot_request(Kind kind, std::uint32_t slot) { auto bytes = message(kind); u32(bytes, slot); return bytes; }
struct Attached { std::uint32_t slot{}; std::string capability, identity, alias; GnsTurnCredentials turn; std::uint32_t remaining{}, hard{}; };
inline Attached attached_of(const Bytes& bytes) {
    expect(kind_of(bytes) == Kind::room_opened || kind_of(bytes) == Kind::room_attached, "Attached frame kind");
    Reader reader{std::span(bytes).subspan(2)}; Attached a;
    a.slot = reader.u32(); a.capability = reader.string(32); a.identity = reader.string(31); a.alias = reader.string(4);
    a.turn.uri = reader.string(512); a.turn.username = reader.string(256); a.turn.password = reader.string(256); a.turn.lifetime = std::chrono::seconds(reader.u32());
    a.remaining = reader.u32(); a.hard = reader.u32();
    expect(reader.done() && code_valid(a.capability), "Attached layout");
    return a;
}
struct RosterView { std::uint32_t revision{}, capacity{}, state{}; std::vector<std::pair<std::uint32_t, std::string>> slots; };
inline RosterView roster_of(const Bytes& bytes) {
    expect(kind_of(bytes) == Kind::room_roster, "Roster frame kind");
    Reader reader{std::span(bytes).subspan(2)}; RosterView r;
    r.revision = reader.u32(); r.capacity = reader.u32(); r.state = reader.u32(); const auto count = reader.u32();
    expect(count == r.capacity && count <= 9, "Roster lists exactly the capacity");
    for (std::uint32_t i = 0; i < count; ++i) { const auto state = reader.u32(); r.slots.emplace_back(state, reader.string(31)); }
    expect(reader.done(), "Roster layout");
    return r;
}
struct Forwarded { std::uint32_t slot{}; std::string identity; Bytes blob; };
inline Bytes got(std::optional<Bytes> value) { expect(value.has_value(), "Expected frame was not sent"); return std::move(*value); }
inline std::optional<Refused> refused_in(const Bytes& bytes) { return parse_refused(Reader{std::span(bytes).subspan(2)}); }
inline std::optional<Expiring> expiring_in(const Bytes& bytes) { return parse_expiring(Reader{std::span(bytes).subspan(2)}); }
inline std::optional<Renewed> renewed_in(const Bytes& bytes) { return parse_renewed(Reader{std::span(bytes).subspan(2)}); }
inline Forwarded forwarded_of(const Bytes& bytes) {
    expect(kind_of(bytes) == Kind::room_forwarded, "Forwarded frame kind");
    Reader reader{std::span(bytes).subspan(2)}; Forwarded f;
    f.slot = reader.u32(); f.identity = reader.string(31); f.blob.assign(reader.bytes.begin(), reader.bytes.end());
    return f;
}

// ---- Part A: the state machine with a fake sink --------------------------------------------------------------------------
struct Sink final : RoomSink {
    std::map<std::uint64_t, std::deque<Bytes>> out;
    std::map<std::uint64_t, unsigned> failed;
    std::map<std::uint64_t, Bytes> closed;
    std::set<std::uint64_t> dead;
    std::vector<std::string> revoked, pending, warnings;
    std::map<std::string, std::chrono::seconds> ttl;
    std::vector<std::tuple<std::string, bool, bool>> states;
    std::vector<std::pair<RoomEvent, std::uint32_t>> events; // #3738: what the operator's log hears, with the seat
    std::vector<std::string> alias_pool{"AB12", "CD34", "EF56", "GH78", "JK90", "LM12", "NP34", "QR56", "ST78", "UV90", "WX12", "YZ34"};
    bool refuse_turn{}, manual{};
    Directory* directory{};
    std::set<std::uint64_t> full; // connections whose output queue is full
    bool send(std::uint64_t id, Bytes bytes) override {
        if (dead.contains(id)) return false;
        out[id].push_back(std::move(bytes)); return true;
    }
    bool try_send(std::uint64_t id, Bytes bytes) override {
        if (dead.contains(id) || full.contains(id)) return false;
        out[id].push_back(std::move(bytes)); return true;
    }
    void close(std::uint64_t id, Bytes frame) override { closed[id] = std::move(frame); dead.insert(id); }
    void fail(std::uint64_t id, unsigned reason) override { failed[id] = reason; dead.insert(id); }
    bool request_turn(const std::string& key, std::chrono::seconds lifetime) override {
        if (refuse_turn) return false;
        pending.push_back(key); ttl[key] = lifetime; return true;
    }
    void revoke(const std::string& username) override { revoked.push_back(username); }
    std::optional<std::string> new_alias() override {
        if (alias_pool.empty()) return {};
        auto alias = alias_pool.front(); alias_pool.erase(alias_pool.begin()); return alias;
    }
    void warn(eawr::core::Diagnostic diagnostic) override { warnings.push_back(diagnostic.code); }
    void room_event(const std::string&, RoomEvent event, std::uint32_t slot, unsigned) override { events.emplace_back(event, slot); }
    void directory_state(const std::string& room, bool locked, bool closed_state) override {
        states.emplace_back(room, locked, closed_state);
        if (directory) directory->scope_state(room, locked, closed_state);
    }
    std::optional<Bytes> take(std::uint64_t id, Kind kind) {
        auto& queue = out[id];
        for (auto it = queue.begin(); it != queue.end(); ++it)
            if (kind_of(*it) == kind) { auto frame = std::move(*it); queue.erase(it); return frame; }
        return {};
    }
    std::size_t count(std::uint64_t id, Kind kind) {
        std::size_t total{};
        for (const auto& frame : out[id]) if (kind_of(frame) == kind) ++total;
        return total;
    }
    bool warned(const char* code) const { return std::find(warnings.begin(), warnings.end(), code) != warnings.end(); }
};
struct Host {
    std::uint64_t dir{}, conn{};
    std::string principal, room, ownership, prefix, password;
    std::uint32_t capacity{};
    Attached opened;
    bool beating{true};
};
struct Guest {
    std::uint64_t dir{}, conn{};
    std::string principal, capability, prefix, name;
    std::uint32_t slot{}, seat{};
    unsigned refusal{};
    Attached attached;
};
struct World {
    Directory directory{64, 256};
    PrefixBudgets budgets{256};
    Sink sink;
    std::unique_ptr<RoomService> rooms;
    Time now{};
    std::uint64_t next{};
    std::map<std::uint64_t, std::string> prefix_of;
    std::map<std::string, Host> hosts;
    unsigned prefixes{};
    explicit World(RoomOptions options = {}) {
        options.aliases = true;
        sink.directory = &directory;
        rooms = std::make_unique<RoomService>(options, sink, directory, budgets);
        directory.set_room_scope(rooms.get());
    }
    std::string fresh_prefix() { return "198.51.100." + std::to_string(++prefixes); }
    std::uint64_t add(const std::string& prefix) {
        auto* budget = budgets.admit(prefix, now, 100000, 100000);
        expect(budget != nullptr, "Prefix admitted");
        ++budget->live; // as the server does on accept: a prefix with live connections is never evicted
        const auto id = ++next; prefix_of[id] = prefix; return id;
    }
    Bytes dir(std::uint64_t id, const Bytes& bytes) { return directory.request(id, prefix_of.at(id), bytes, now, budgets); }
    std::string principal_of(std::uint64_t id, const std::string& resume = {}) {
        const auto reply = dir(id, open_principal(resume));
        expect(kind_of(reply) == Kind::directory_opened, "Directory principal opened");
        Reader reader{std::span(reply).subspan(2)}; return reader.string(32);
    }
    // A completed provider call: a distinct credential per request key.
    void settle() {
        for (int round = 0; round < 4 && !sink.manual && !sink.pending.empty(); ++round) {
            auto keys = std::move(sink.pending); sink.pending.clear();
            for (const auto& key : keys) {
                GnsTurnCredentials credentials{"turn:203.0.113.5:3478", "user-" + key, "pass-" + key, sink.ttl.at(key)};
                rooms->turn_done(key, credentials, {}, now);
            }
        }
    }
    void reap() {
        auto dead = std::move(sink.dead); sink.dead.clear();
        for (const auto id : dead) rooms->disconnect(id, now);
    }
    void settle_all() { reap(); settle(); reap(); }
    // Time moves in steps below the directory lease; the hosts' staging screens keep their rooms alive.
    void tick(std::chrono::milliseconds duration, bool poll = true) {
        while (duration.count() > 0) {
            const auto step = std::min(duration, std::chrono::milliseconds(10000));
            now += step; duration -= step;
            for (auto& [room, host] : hosts) {
                if (!host.beating) continue;
                auto value = info(host.capacity);
                const auto reply = dir(host.dir, heartbeat_request(host.room, host.ownership, value));
                (void)reply; // a locked or closed scope answers like any heartbeat; flags are the service's
            }
            directory.expire(now); budgets.refresh(now);
            if (poll) rooms->poll(now);
            settle_all();
        }
    }
    Host& host(std::uint32_t capacity = 4, const std::string& password = {}, std::uint32_t alias = 1, const std::string& identity = "host-id") {
        Host h; h.prefix = fresh_prefix(); h.capacity = capacity; h.password = password;
        h.dir = add(h.prefix); h.principal = principal_of(h.dir);
        const auto published = dir(h.dir, publish_request(info(capacity), password));
        expect(kind_of(published) == Kind::directory_published, "Room published");
        Reader reader{std::span(published).subspan(2)}; h.room = reader.string(32); h.ownership = reader.string(32);
        h.conn = add(h.prefix);
        rooms->request(h.conn, h.prefix, room_open_request(h.room, h.ownership, h.principal, identity, alias), now);
        settle_all();
        if (auto frame = sink.take(h.conn, Kind::room_opened)) h.opened = attached_of(*frame);
        auto& stored = hosts[h.room]; stored = h; return stored;
    }
    Guest guest(const Host& h, const std::string& name, std::string prefix = {}) {
        Guest g; g.name = name; g.prefix = prefix.empty() ? fresh_prefix() : prefix;
        g.dir = add(g.prefix); g.principal = principal_of(g.dir);
        const auto reply = dir(g.dir, join_request(h.room, h.password, name));
        if (kind_of(reply) == Kind::error) { g.refusal = number_of(reply); return g; }
        expect(kind_of(reply) == Kind::directory_admitted, "Admission");
        Reader reader{std::span(reply).subspan(2)}; reader.string(32); g.seat = reader.u32(); reader.string(32);
        g.slot = reader.u32(); g.capability = reader.string(32);
        expect(reader.done() && code_valid(g.capability), "Admission carries slot and member capability");
        return g;
    }
    // Attaches with the directory reservation; the connection id of the member is kept in g.conn.
    bool attach(Guest& g, const Host& h, const std::string& identity) {
        g.conn = add(g.prefix);
        rooms->request(g.conn, g.prefix, attach_request(Kind::room_attach, h.room, g.capability, identity), now);
        settle_all();
        if (auto frame = sink.take(g.conn, Kind::room_attached)) { g.attached = attached_of(*frame); return true; }
        return false;
    }
    Guest member(const Host& h, const std::string& name, const std::string& identity) {
        auto g = guest(h, name); expect(g.refusal == 0, "Reservation granted");
        expect(attach(g, h, identity), "Member attached"); return g;
    }
    std::optional<Attached> alias_attach(const std::string& alias, const std::string& identity, std::uint64_t* conn = nullptr, const std::string& prefix = {}) {
        const auto p = prefix.empty() ? fresh_prefix() : prefix;
        const auto id = add(p); if (conn) *conn = id;
        rooms->request(id, p, attach_request(Kind::room_attach, alias, "", identity), now);
        settle_all();
        if (auto frame = sink.take(id, Kind::room_attached)) return attached_of(*frame);
        return {};
    }
    RosterView roster(std::uint64_t id) {
        auto& queue = sink.out[id];
        for (auto it = queue.rbegin(); it != queue.rend(); ++it) if (kind_of(*it) == Kind::room_roster) return roster_of(*it);
        throw std::runtime_error("No roster was pushed");
    }
    void send(std::uint64_t id, const std::string& prefix, const Bytes& bytes) { rooms->request(id, prefix, bytes, now); }
    unsigned failure_of(std::uint64_t id) { const auto it = sink.failed.find(id); return it == sink.failed.end() ? 0 : it->second; }
    bool dead(std::uint64_t id) const { return sink.failed.contains(id) || sink.closed.contains(id); }
};

// ---- Part B: the same service behind the TLS server ------------------------------------------------------------------------
inline std::atomic<std::int64_t> millis{};
inline RelayServer::Clock::time_point now_fake() { return RelayServer::Clock::time_point{} + std::chrono::milliseconds(millis.load()); }
struct Fixture {
    std::unique_ptr<RelayServer> server;
    NetworkIntroductionOptions client;
    std::atomic<std::size_t> rooms{};
    std::jthread worker;
    Fixture(RelayServerOptions options, const std::string& certificate, const std::string& key, std::shared_ptr<TurnRefresh> refresh = nullptr) {
        millis = 0;
        options.port = 0; options.listen_address = "127.0.0.1"; options.certificate_file = certificate; options.key_file = key;
        server = require(RelayServer::listen(std::move(options), now_fake, nullptr, std::move(refresh)));
        client.address = "127.0.0.1"; client.port = server->port(); client.certificate_name = "localhost";
        client.ca_file = certificate; client.timeout = 3s;
        worker = std::jthread([this](std::stop_token stop) {
            while (!stop.stop_requested()) { server->poll(); rooms = server->rooms(); std::this_thread::sleep_for(1ms); }
        });
    }
    ~Fixture() { worker.request_stop(); worker.join(); }
};
inline RelayServerOptions server_options(bool relay = true) {
    RelayServerOptions o; o.room_aliases = true;
    if (relay) { o.turn_uri = "turn:127.0.0.1:3478"; o.turn_secret = std::string(32, 's'); }
    return o;
}
inline std::size_t attached_count(const GnsRoomRoster& roster) {
    return static_cast<std::size_t>(std::count_if(roster.slots.begin(), roster.slots.end(), [](const GnsRoomSlot& s) { return s.state == GnsRoomSlotState::attached; }));
}
inline GnsRoomSignal wait_signal(NetworkGnsRoom& room) {
    std::optional<GnsRoomSignal> got;
    until([&] { got = require(room.poll()); return got.has_value(); }, "A signal arrives");
    return std::move(*got);
}
} // namespace relay_room_test
