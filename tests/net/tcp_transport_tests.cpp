#include "../support/check.hpp"
#include "eawr/net/tcp_transport.hpp"
#include "eawr/net/lan_directory.hpp"
#include "eawr/net/seat_claim.hpp"
#include "../../src/net/platform_socket.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace eawr::net;
using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;
using Clock = std::chrono::steady_clock;
void require(bool value, const char* message) {
    if (!value) eawr::testing::require(value, message);
}
// The limit only ends a hang. Both ends are pumped on this thread, so a loaded host stretches every wait; what a case
// checks about time is in its own assertions.
template<class F> void until(F predicate, std::chrono::milliseconds timeout = 30'000ms) {
    const auto deadline = Clock::now() + timeout;
    while (!predicate()) {
        require(Clock::now() < deadline, "Timed out waiting for transport");
        std::this_thread::sleep_for(1ms);
    }
}
TcpOptions options() {
    TcpOptions result;
    result.build_identity = "tcp-test-build";
    result.keepalive = 20ms; // the idle timeout stays the shipped 10 s: a link is judged before it is read, so a pause of this
    return result;           // thread as long as the timeout closes a healthy link
}
// For the cases about the idle timeout itself.
TcpOptions short_timeout() { auto result = options(); result.timeout = 1000ms; return result; }
// Called once per round. Says whether this thread itself was held for `limit` between two rounds: a link that closes after
// that shows a busy host and nothing about the transport, so the case starts again.
struct HeldUp {
    std::chrono::milliseconds limit;
    Clock::time_point last = Clock::now();
    bool seen = false;
    bool operator()() {
        const auto now = Clock::now();
        seen = seen || now - last >= limit; last = now;
        return seen;
    }
};
constexpr unsigned timing_attempts = 10;
struct Pair {
    std::unique_ptr<TcpTransport> host, client;
    Pair(TcpOptions a = options(), TcpOptions b = options()) {
        auto listener = TcpTransport::host("127.0.0.1", 0, std::move(a));
        require(static_cast<bool>(listener), "Create host"); host = std::move(listener).value();
        require(host->port() != 0, "Ephemeral port assigned");
        auto connector = TcpTransport::connect("127.0.0.1", host->port(), std::move(b));
        require(static_cast<bool>(connector), "Create client"); client = std::move(connector).value();
    }
    void open() {
        until([&] { (void)host->poll(); (void)client->poll(); return host->link(1) == LinkState::open && client->link(0) == LinkState::open; });
        require(host->self() == 0 && client->self() == 1 && host->peer_count() == 2, "Host assigns peer indices");
    }
};
void frames() {
    Pair pair; pair.open();
    std::vector<Bytes> expected{{}, {0}, {1}, {6}, {255}, Bytes(1024 * 1024, 173)};
    for (unsigned i = 0; i < 1000; ++i) expected.push_back({static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(i >> 8)});
    for (const auto& bytes : expected) require(static_cast<bool>(pair.host->send(1, bytes)), "Queue host frame");
    require(pair.host->has_pending_output(), "Queued application output prevents ownership handover");
    (void)pair.host->poll();
    require(pair.host->has_pending_output(), "One bounded poll cannot flush a megabyte queue");
    std::size_t received = 0;
    until([&] {
        require(!pair.host->poll(), "No application data returned to sender");
        while (auto frame = pair.client->poll()) {
            require(frame->from == 0 && received < expected.size() && frame->frame == expected[received], "Whole ordered host frame");
            ++received;
        }
        return received == expected.size() && !pair.host->has_pending_output();
    });
}
void roundtrip() {
    Pair pair; pair.open();
    const std::vector<Bytes> expected{{}, {0, 1, 2, 255}, Bytes(1024 * 1024, 91)};
    for (const auto& bytes : expected) {
        require(static_cast<bool>(pair.host->send(1, bytes)), "Send host message");
        std::optional<Received> remote;
        until([&] { (void)pair.host->poll(); remote = pair.client->poll(); return remote.has_value(); });
        require(remote->frame == bytes && remote->from == 0, "Client receives complete message");
        require(static_cast<bool>(pair.client->send(0, remote->frame)), "Send client echo");
        std::optional<Received> echoed;
        until([&] { (void)pair.client->poll(); echoed = pair.host->poll(); return echoed.has_value(); });
        require(echoed->frame == bytes && echoed->from == 1, "Host receives complete echo");
    }
    require(!pair.host->send(1, Bytes(1024 * 1024 + 1)), "Reject oversized send");
    require(pair.host->link(1) == LinkState::open, "Rejected send does not damage link");
    require(!pair.host->send(0, {}), "Reject self destination");
}
void link_measurement() {
    Pair pair;
    require(!pair.host->link_stats(1) && !pair.client->link_stats(0), "RTT unknown before open");
    pair.open();
    until([&] {
        require(!pair.host->poll() && !pair.client->poll(), "Probes never leak as application frames");
        const auto a = pair.host->link_stats(1), b = pair.client->link_stats(0);
        return a && b && a->sample_count >= 2 && b->sample_count >= 2;
    });
    require(!pair.host->link_stats(0) && !pair.host->link_stats(2), "Self and invalid links have unknown RTT");
    const auto before = *pair.host->link_stats(1);
    std::this_thread::sleep_for(25ms);
    (void)pair.host->poll(); // Sends a probe while the remote application is stalled.
    std::this_thread::sleep_for(60ms);
    until([&] {
        (void)pair.client->poll(); (void)pair.host->poll();
        return pair.host->link_stats(1)->sample_count > before.sample_count;
    });
    const auto after = *pair.host->link_stats(1);
    require(after.last_rtt >= 60ms && after.smoothed_rtt > before.smoothed_rtt && after.jitter > before.jitter,
        "Delayed pong raises measured RTT and jitter");
    const auto target = after.sample_count + 2;
    until([&] {
        require(static_cast<bool>(pair.host->send(1, Bytes{7, 8})), "Busy stream write");
        require(!pair.host->poll(), "Busy stream control stays local");
        while (auto frame = pair.client->poll()) require(frame->frame == Bytes({7, 8}), "Application control-like bytes preserved");
        return pair.host->link_stats(1)->sample_count >= target;
    });
    pair.host->close();
    require(!pair.host->link_stats(1), "Closed links no longer publish stale stats");
}
void mismatch(bool build) {
    auto remote = options();
    if (build) remote.build_identity += "-different"; else ++remote.protocol_version;
    Pair pair(options(), remote);
    until([&] { (void)pair.host->poll(); (void)pair.client->poll(); return pair.host->diagnostic().has_value() && pair.client->link(0) == LinkState::closed; });
    const auto code = build ? "EAWR-NET-0202" : "EAWR-NET-0201";
    require(pair.host->diagnostic() && pair.host->diagnostic()->code == code, "Host has typed mismatch reason");
    require(pair.client->diagnostic() && pair.client->diagnostic()->code == code, "Client has typed mismatch reason");
    require(!pair.client->diagnostic()->message.empty(), "Viewer has readable reason");
}
void probe_under_backpressure() {
    auto config = options(); config.queue_frames = 1;
    config.queue_bytes = static_cast<std::size_t>(config.max_frame_size) + 5;
    Pair pair(config, options()); pair.open();
    std::this_thread::sleep_for(25ms);
    require(!pair.client->poll(), "Client emits a transport-local probe");
    const Bytes expected(config.max_frame_size, 37);
    require(static_cast<bool>(pair.host->send(1, expected)), "Fill application send capacity");
    require(!pair.host->poll() && !pair.host->diagnostic() && pair.host->link(1) == LinkState::open,
        "Pending application frame leaves reserved capacity for the pong");
    bool received = false;
    until([&] {
        (void)pair.host->poll();
        if (auto frame = pair.client->poll()) {
            require(!received && frame->frame == expected, "Congested stream preserves its application frame");
            received = true;
        }
        return received && pair.client->link_stats(0).has_value();
    });
    auto tiny = options(); tiny.max_frame_size = 0; tiny.queue_bytes = 5; tiny.queue_frames = 1;
    Pair empty_frames(tiny, tiny); empty_frames.open();
    until([&] {
        require(!empty_frames.host->poll() && !empty_frames.client->poll(), "Tiny application limit still supports control frames");
        return empty_frames.host->link_stats(1).has_value() && empty_frames.client->link_stats(0).has_value();
    });
}
void crossing_probe_close() {
    for (const bool host_closes : {false, true}) {
        Pair pair; pair.open();
        auto& closer = host_closes ? pair.host : pair.client;
        auto& remote = host_closes ? pair.client : pair.host;
        std::this_thread::sleep_for(25ms);
        require(!remote->poll(), "Remote emits a probe before local close");
        closer->close();
        until([&] {
            require(!pair.host->poll() && !pair.client->poll(), "Crossing controls remain transport-local");
            return pair.host->closed() && pair.client->closed();
        });
        require(!pair.host->diagnostic() && !pair.client->diagnostic(), "A crossing probe cannot turn clean close into refusal");
    }
}
void lifecycle() {
    for (unsigned attempt = 1;; ++attempt) {
        Pair pair(short_timeout(), short_timeout()); pair.open();
        const auto idle_until = Clock::now() + 2200ms;
        HeldUp held{500ms}; bool open = true;
        until([&] {
            require(!pair.host->poll() && !pair.client->poll(), "Keepalive is transport-local");
            const bool excused = held() && attempt < timing_attempts;
            open = pair.host->link(1) == LinkState::open && pair.client->link(0) == LinkState::open;
            require(open || excused, "Keepalive retains idle link beyond timeout");
            return !open || Clock::now() >= idle_until;
        });
        if (!open) continue;
        pair.client->close();
        until([&] { (void)pair.client->poll(); (void)pair.host->poll(); return pair.host->link(1) == LinkState::closed; });
        require(!pair.host->diagnostic(), "Clean close is not a connection error");
        break;
    }
    Pair killed; killed.open(); killed.client.reset();
    until([&] { (void)killed.host->poll(); return killed.host->link(1) == LinkState::closed; });
    Pair stalled(short_timeout(), short_timeout()); stalled.open();
    // Stop pumping the client, modelling a hung peer that leaves TCP established.
    until([&] { (void)stalled.host->poll(); return stalled.host->link(1) == LinkState::closed; }, 9000ms); // sooner than the shipped 10 s
    require(stalled.host->diagnostic() && stalled.host->diagnostic()->code == "EAWR-NET-0207", "Idle peer produces timeout diagnostic");
    Pair ordered; ordered.open();
    require(static_cast<bool>(ordered.client->send(0, { })), "Queue empty before clean close");
    require(static_cast<bool>(ordered.client->send(0, Bytes(1024 * 1024, 7))), "Queue large before clean close");
    ordered.client->close();
    std::vector<Bytes> delivered;
    until([&] {
        (void)ordered.client->poll();
        if (auto frame = ordered.host->poll()) delivered.push_back(std::move(frame->frame));
        return ordered.host->link(1) == LinkState::closed;
    });
    while (auto frame = ordered.host->poll()) delivered.push_back(std::move(frame->frame));
    require(delivered == std::vector<Bytes>{{}, Bytes(1024 * 1024, 7)}, "Close arrives after every accepted message");
    require(!ordered.host->diagnostic(), "Ordered close is clean");
}
void backpressure() {
    auto config = options(); config.max_frame_size = 64; config.queue_bytes = 128; config.queue_frames = 2;
    Pair pair(config, config); pair.open();
    require(static_cast<bool>(pair.host->send(1, Bytes(64, 3))), "First frame fits queue");
    const auto refused = pair.host->send(1, Bytes(64, 4));
    require(!refused && refused.error().code == "EAWR-NET-0205", "Bounded send queue reports backpressure");
    std::optional<Received> frame;
    until([&] { (void)pair.host->poll(); frame = pair.client->poll(); return frame.has_value(); });
    require(static_cast<bool>(pair.host->send(1, Bytes(64, 4))), "Can retry after pumping");
}
void receive_capacity() {
    auto config = options(); config.max_frame_size = 16; config.queue_bytes = 128; config.queue_frames = 2;
    auto sender = config; sender.queue_frames = 16;
    Pair pair(sender, config); pair.open();
    // Queue a burst while leaving the receiver unpumped, exceeding its frame quota
    // with empty application messages which would bypass a byte-only queue quota.
    for (unsigned i = 0; i < 8; ++i) {
        require(static_cast<bool>(pair.host->send(1, {})), "Queue empty capacity probe");
    }
    (void)pair.host->poll();
    std::this_thread::sleep_for(30ms);
    until([&] { (void)pair.client->poll(); return pair.client->link(0) == LinkState::closed; });
    require(pair.client->diagnostic() && pair.client->diagnostic()->code == "EAWR-NET-0205", "Empty messages cannot overflow receive capacity");
    until([&] { (void)pair.host->poll(); return pair.host->link(1) == LinkState::closed; });
    require(pair.host->diagnostic() && pair.host->diagnostic()->code == "EAWR-NET-0205", "Receive-capacity refusal reaches sender");
    Pair closing(sender, config); closing.open();
    for (unsigned i = 0; i < 8; ++i)
        require(static_cast<bool>(closing.host->send(1, {})), "Queue closing capacity probe");
    (void)closing.host->poll(); std::this_thread::sleep_for(30ms);
    closing.client->close();
    (void)closing.client->poll();
    require(closing.client->diagnostic() && closing.client->diagnostic()->code == "EAWR-NET-0205",
        "Receive quota remains a typed error during graceful shutdown");
    until([&] { (void)closing.client->poll(); (void)closing.host->poll(); return closing.host->diagnostic().has_value() && closing.host->link(1) == LinkState::closed; });
    require(closing.host->diagnostic() && closing.host->diagnostic()->code == "EAWR-NET-0205",
        "Peer receives typed refusal after the close request");
}
void unread_close() {
    Pair pair; pair.open();
    for (unsigned i = 0; i < 100; ++i)
        require(static_cast<bool>(pair.host->send(1, Bytes(32, static_cast<std::uint8_t>(i)))), "Queue unread close traffic");
    (void)pair.host->poll(); std::this_thread::sleep_for(30ms);
    pair.client->close();
    until([&] { (void)pair.client->poll(); (void)pair.host->poll(); return pair.host->link(1) == LinkState::closed; });
    for (unsigned i = 0; i < 10; ++i) { (void)pair.client->poll(); (void)pair.host->poll(); }
    require(!pair.host->diagnostic() && !pair.client->diagnostic(), "Unread incoming traffic does not reset clean close");
}
void host_lifecycle() {
    auto brief = options(); brief.timeout = 100ms; brief.handshake_timeout = 200ms;
    auto waiting = TcpTransport::host("127.0.0.1", 0, brief);
    require(static_cast<bool>(waiting), "Waiting listener");
    const auto wait_until = Clock::now() + 350ms;
    until([&] { (void)waiting.value()->poll(); return Clock::now() >= wait_until; });
    require(waiting.value()->link(1) == LinkState::connecting && !waiting.value()->diagnostic(), "Listen phase is not timed out");
    const auto config = options(); // the attempts below are not about time
    auto result = TcpTransport::host("127.0.0.1", 0, config);
    require(static_cast<bool>(result), "Persistent listener"); auto host = std::move(result).value();
    auto wrong = config; wrong.build_identity += "-wrong";
    auto bad_result = TcpTransport::connect("127.0.0.1", host->port(), wrong);
    require(static_cast<bool>(bad_result), "Wrong-build connector"); auto bad = std::move(bad_result).value();
    until([&] { (void)host->poll(); (void)bad->poll(); return host->diagnostic() && host->link(1) == LinkState::connecting && bad->link(0) == LinkState::closed; });
    require(host->diagnostic()->code == "EAWR-NET-0202" && bad->diagnostic() && bad->diagnostic()->code == "EAWR-NET-0202", "Typed refusal reaches both sides before retry");
    const auto dropped = socket::connect("127.0.0.1", host->port());
    require(dropped != socket::invalid, "Dropped connector");
    until([&] { (void)host->poll(); return socket::connected(dropped) == socket::Status::ready && !host->diagnostic(); });
    socket::close(dropped);
    until([&] { (void)host->poll(); return host->link(1) == LinkState::connecting && host->diagnostic() && host->diagnostic()->code == "EAWR-NET-0206"; });
    auto good_result = TcpTransport::connect("127.0.0.1", host->port(), config);
    require(static_cast<bool>(good_result), "Matching connector after rejected/dropped attempts"); auto good = std::move(good_result).value();
    until([&] { (void)host->poll(); (void)good->poll(); return host->link(1) == LinkState::open && good->link(0) == LinkState::open; });
    require(!host->diagnostic(), "Successful retry clears attempt diagnostic");
    auto pending_result = TcpTransport::host("127.0.0.1", 0, config);
    require(static_cast<bool>(pending_result), "Cancellable listener"); auto pending = std::move(pending_result).value();
    const auto closed_port = pending->port(); pending->cancel();
    require(pending->link(1) == LinkState::closed, "Cancel closes pending listener");
    auto refused = TcpTransport::connect("127.0.0.1", closed_port, options());
    if (!refused) require(refused.error().code == "EAWR-NET-0206", "Refused connect has typed factory error");
    else {
        auto connector = std::move(refused).value();
        until([&] { (void)connector->poll(); return connector->link(0) == LinkState::closed; });
        require(connector->diagnostic() && connector->diagnostic()->code == "EAWR-NET-0209", "Refused connect has typed asynchronous error");
    }
}
void close_failed_join() {
    const auto config = options();
    auto listener = TcpTransport::host("127.0.0.1", 0, config);
    require(static_cast<bool>(listener), "Failed-join close host"); auto host = std::move(listener).value();
    const auto raw = socket::connect("127.0.0.1", host->port());
    require(raw != socket::invalid, "Failed-join raw connector");
    struct Guard { socket::Handle handle; ~Guard() { socket::close(handle); } } guard{raw};
    until([&] { (void)host->poll(); return socket::connected(raw) == socket::Status::ready; });
    // A raw joiner deliberately withholds EOF, making the failed-join drain stable.
    Bytes hello{1, 'E', 'A', 'W', 'R'};
    const auto append = [](Bytes& bytes, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    };
    append(hello, config.protocol_version);
    const auto wrong = config.build_identity + "-wrong";
    append(hello, static_cast<std::uint32_t>(wrong.size())); hello.insert(hello.end(), wrong.begin(), wrong.end());
    append(hello, config.max_frame_size); hello.push_back(1);
    Bytes wire; append(wire, static_cast<std::uint32_t>(hello.size())); wire.insert(wire.end(), hello.begin(), hello.end());
    std::size_t sent = 0;
    until([&] { const auto io = socket::write(raw, std::span<const std::uint8_t>(wire).subspan(sent)); sent += io.count; return sent == wire.size(); });
    until([&] { (void)host->poll(); return host->diagnostic().has_value(); });
    require(host->link(1) == LinkState::closed && host->diagnostic()->code == "EAWR-NET-0202", "Rejected host is draining");
    host->close();
    require(socket::shutdown_write(raw), "Release failed-join EOF after host close");
    Bytes drain(4096);
    until([&] { (void)host->poll(); return socket::read(raw, drain).status == socket::Status::closed; });
    for (unsigned i = 0; i < 20; ++i) {
        (void)host->poll();
        std::this_thread::sleep_for(1ms);
    }
    require(host->link(1) == LinkState::closed, "Close during failed join prevents listening again");
}
void fixed_port_rehost() {
#ifndef _WIN32
    auto selected = TcpTransport::host("127.0.0.1", 0, options());
    require(static_cast<bool>(selected), "Select available fixed port");
    const auto port = selected.value()->port(); selected.value().reset();
    auto listener = TcpTransport::host("127.0.0.1", port, options());
    require(static_cast<bool>(listener), "Host on fixed port"); auto host = std::move(listener).value();
    auto connector = TcpTransport::connect("127.0.0.1", port, options());
    require(static_cast<bool>(connector), "Connect to fixed port"); auto client = std::move(connector).value();
    until([&] { (void)host->poll(); (void)client->poll(); return host->link(1) == LinkState::open && client->link(0) == LinkState::open; });
    client->close();
    until([&] { (void)client->poll(); (void)host->poll(); return host->link(1) == LinkState::closed && client->link(0) == LinkState::closed; });
    for (unsigned i = 0; i < 20; ++i) {
        (void)host->poll(); (void)client->poll(); std::this_thread::sleep_for(1ms);
    }
    host.reset(); client.reset();
    auto replacement = TcpTransport::host("127.0.0.1", port, options());
    require(static_cast<bool>(replacement) && replacement.value()->port() == port, "Immediately re-host same fixed port after clean close");
#endif
}
void slow_frame() {
    auto config = options(); config.max_frame_size = 2 * 1024 * 1024; config.queue_bytes = 4 * 1024 * 1024;
    config.timeout = 500ms;
    const Bytes expected(config.max_frame_size, 99);
    for (unsigned attempt = 1;; ++attempt) {
        Pair pair(config, config); pair.open();
        require(static_cast<bool>(pair.host->send(1, expected)), "Queue slow large frame");
        const auto start = Clock::now(); std::optional<Received> frame;
        HeldUp held{config.timeout / 2}; bool open = true;
        until([&] {
            (void)pair.host->poll(); frame = pair.client->poll();
            const bool excused = held() && attempt < timing_attempts;
            open = pair.host->link(1) == LinkState::open && pair.client->link(0) == LinkState::open;
            require(open || excused, "Partial bytes count as liveness");
            if (open && !frame) std::this_thread::sleep_for(100ms);
            return !open || frame.has_value();
        });
        if (!open) continue;
        require(Clock::now() - start > config.timeout && frame->frame == expected, "Slow whole frame arrives beyond idle timeout");
        return;
    }
}
void invalid_options() {
    require(!TcpTransport::host("127.0.0.1", 0), "Build identity is required");
    auto config = options(); config.timeout = config.keepalive;
    require(!TcpTransport::host("127.0.0.1", 0, config), "Timeout must exceed keepalive");
    config = options(); config.max_frame_size = 16 * 1024 * 1024 + 1;
    require(!TcpTransport::host("127.0.0.1", 0, config), "Frame allocation ceiling enforced");
    require(!TcpTransport::connect("", 10, options()), "Empty host rejected");
}
void join_endpoints() {
    for (const auto& [text, host, port] : std::vector<std::tuple<std::string, std::string, unsigned>>{
        {"localhost", "localhost", TcpOptions::default_port}, {"localhost:42", "localhost", 42},
        {"127.0.0.1:65535", "127.0.0.1", 65535}, {"[::1]", "::1", TcpOptions::default_port},
        {"[::1]:42", "::1", 42}, {"::1", "::1", TcpOptions::default_port}}) {
        const auto parsed = parse_join_endpoint(text);
        require(parsed && parsed.value().host == host && parsed.value().port == port, "Join endpoint parsed");
    }
    for (const auto* text : {"", ":42", "host:", "host:0", "host:65536", "host:-1", "host:42x", "[::1", "[::1]x", "[::1]:", "[host]", "host name", "host]"}) {
        const auto parsed = parse_join_endpoint(text);
        require(!parsed && parsed.error().code == "EAWR-NET-0211", "Malformed endpoint rejected with useful diagnostic");
    }
}
void resolved_loopback() {
    const auto exchange = [](const std::string& bind, const std::string& destination, bool optional) {
        auto listener = TcpTransport::host(bind, 0, options());
        if (!listener && optional) { std::cout << "IPv6 unavailable: skipping IPv6 loopback\n"; return; }
        require(static_cast<bool>(listener), "Resolved loopback listener"); auto host = std::move(listener).value();
        auto opened = TcpTransport::connect(destination, host->port(), options());
        require(static_cast<bool>(opened), "Asynchronous resolved connector"); auto client = std::move(opened).value();
        require(!client->closed(), "Pending resolution is not closed");
        until([&] { (void)host->poll(); (void)client->poll(); return host->link(1) == LinkState::open && client->link(0) == LinkState::open; });
        const Bytes expected{1, 2, 3}; require(static_cast<bool>(client->send(0, expected)), "Resolved loopback send");
        std::optional<Received> received;
        until([&] { (void)client->poll(); received = host->poll(); return received.has_value(); });
        require(received->frame == expected, "Resolved loopback payload");
    };
    exchange("127.0.0.1", "localhost", false); // Exercises IPv6-first refusal then IPv4 fallback where available.
    const auto candidates = socket::resolve("localhost", 1);
    const auto ipv4 = socket::resolve("127.0.0.1", 1);
    if (!candidates.empty() && !ipv4.empty()) {
        const auto first_family = candidates.front().family;
        const bool other_family = std::any_of(candidates.begin(), candidates.end(),
            [&](const auto& value) { return value.family != first_family; });
        if (other_family) {
            // Bind only the family behind the first candidate, forcing the first attempt to fail.
            exchange(first_family == ipv4.front().family ? "::1" : "127.0.0.1", "localhost", true);
        } else std::cout << "Single-family localhost: skipping ordered family fallback\n";
    }
    exchange("::1", "::1", true);
    exchange("0.0.0.0", "127.0.0.1", false);
    if (TcpTransport::host("::1", 0, options())) exchange("0.0.0.0", "::1", false);
    auto pending = TcpTransport::connect("localhost", 1, options());
    require(static_cast<bool>(pending), "Cancellable DNS request"); pending.value()->cancel();
    (void)pending.value()->poll();
    require(pending.value()->closed() && pending.value()->link(0) == LinkState::closed, "Cancel cannot revive resolved connection");
}
struct RawPeer {
    std::unique_ptr<TcpTransport> host;
    socket::Handle stream{socket::invalid};
    Bytes received;
    std::vector<Bytes> envelopes;
    static void word(Bytes& bytes, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
    static void envelope(Bytes& wire, const Bytes& body) {
        word(wire, static_cast<std::uint32_t>(body.size())); wire.insert(wire.end(), body.begin(), body.end());
    }
    explicit RawPeer(TcpOptions config = options()) {
        auto opened = TcpTransport::host("127.0.0.1", 0, config);
        require(static_cast<bool>(opened), "Raw peer host"); host = std::move(opened).value();
        stream = socket::connect("127.0.0.1", host->port());
        require(stream != socket::invalid, "Raw peer connector");
        until([&] { (void)host->poll(); return socket::connected(stream) == socket::Status::ready; });
        Bytes hello{1, 'E', 'A', 'W', 'R'}; word(hello, config.protocol_version);
        word(hello, static_cast<std::uint32_t>(config.build_identity.size()));
        hello.insert(hello.end(), config.build_identity.begin(), config.build_identity.end());
        word(hello, config.max_frame_size); hello.push_back(1);
        Bytes wire; envelope(wire, hello); envelope(wire, {2, 1, 0, 0, 0}); write(wire);
        until([&] { (void)host->poll(); return host->link(1) == LinkState::open; });
        require(!host->diagnostic(), "Raw peer handshake opens cleanly");
    }
    ~RawPeer() { socket::close(stream); }
    void write(const Bytes& wire) {
        std::size_t sent = 0;
        until([&] { const auto result = socket::write(stream, std::span<const std::uint8_t>(wire).subspan(sent));
            require(result.status == socket::Status::ready || result.status == socket::Status::pending, "Raw peer write");
            sent += result.count; return sent == wire.size(); });
    }
    void read() {
        std::array<std::uint8_t, 4096> bytes{};
        const auto result = socket::read(stream, bytes);
        received.insert(received.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(result.count));
        while (received.size() >= 4) {
            std::uint32_t length{};
            for (unsigned i = 0; i < 4; ++i) length |= static_cast<std::uint32_t>(received[i]) << (8 * i);
            if (received.size() - 4 < length) break;
            envelopes.emplace_back(received.begin() + 4, received.begin() + 4 + length);
            received.erase(received.begin(), received.begin() + 4 + length);
        }
    }
};
void open_probe_refusals() {
    for (const std::uint8_t kind : {std::uint8_t{0}, std::uint8_t{255}}) {
        RawPeer peer; Bytes wire; RawPeer::envelope(wire, {kind}); peer.write(wire);
        until([&] { require(!peer.host->poll(), "Unknown open-state control is not application data"); return peer.host->diagnostic().has_value(); });
        require(peer.host->diagnostic()->code == "EAWR-NET-0203" && peer.host->link(1) == LinkState::closed,
            "Unknown open-state kind fails closed");
    }
    for (const std::uint8_t kind : {std::uint8_t{7}, std::uint8_t{8}}) {
        for (const unsigned size : {3U, 5U}) {
            RawPeer peer; Bytes body{kind}; body.resize(1 + size, 0);
            Bytes wire; RawPeer::envelope(wire, body); peer.write(wire);
            until([&] { require(!peer.host->poll(), "Malformed controls never reach application"); return peer.host->diagnostic().has_value(); });
            require(peer.host->diagnostic()->code == "EAWR-NET-0800", "Malformed open-state probe has reserved refusal");
        }
    }
    for (const bool byte_bound : {false, true}) {
        auto config = options(); config.queue_frames = byte_bound ? 4096U : 1U;
        config.max_frame_size = byte_bound ? 0U : 64U; config.queue_bytes = byte_bound ? 5U : 69U;
        config.keepalive = 1000ms; config.timeout = 5s;
        RawPeer flood(config); Bytes wire;
        for (unsigned i = 0; i < 64; ++i) RawPeer::envelope(wire, {7, 1, 0, 0, 0});
        flood.write(wire);
        until([&] {
            require(!flood.host->poll(), "Flood controls never reach application"); flood.read();
            return std::any_of(flood.envelopes.begin(), flood.envelopes.end(), [](const auto& body) { return body.front() == 3; });
        });
        require(flood.host->diagnostic() && flood.host->diagnostic()->code == "EAWR-NET-0801", "Ping flood has bounded-capacity refusal");
        require(std::count_if(flood.envelopes.begin(), flood.envelopes.end(), [](const auto& body) { return body.front() == 8; }) == (byte_bound ? 2 : 3),
            "Flood emits only bounded pong frames before refusal");
    }
}
void stale_probe_echoes() {
    RawPeer peer; Bytes unsolicited;
    RawPeer::envelope(unsolicited, {8, 0, 0, 0, 0}); RawPeer::envelope(unsolicited, {6, 41}); peer.write(unsolicited);
    until([&] { auto marker = peer.host->poll(); return marker && marker->frame == Bytes{41}; });
    require(!peer.host->link_stats(1), "Processed unsolicited pong cannot manufacture a sample");
    std::optional<Bytes> ping;
    until([&] {
        require(!peer.host->poll(), "Probe is transport-local"); peer.read();
        for (const auto& body : peer.envelopes) if (body.front() == 7) ping = body;
        return ping.has_value();
    });
    Bytes pong = *ping; pong.front() = 8;
    Bytes echo; RawPeer::envelope(echo, pong); peer.write(echo);
    until([&] { require(!peer.host->poll(), "Pong is transport-local"); return peer.host->link_stats(1).has_value(); });
    const auto measured = *peer.host->link_stats(1);
    RawPeer::envelope(echo, {6, 42}); peer.write(echo);
    until([&] { auto marker = peer.host->poll(); return marker && marker->frame == Bytes{42}; });
    require(peer.host->link_stats(1)->sample_count == measured.sample_count
        && peer.host->link_stats(1)->last_rtt == measured.last_rtt, "Stale duplicate echo cannot change measured stats");
}
void resolution_errors() {
    auto invalid = TcpTransport::connect(":::invalid", 1, options());
    require(static_cast<bool>(invalid), "Resolution failure is asynchronous");
    until([&] { (void)invalid.value()->poll(); return invalid.value()->closed(); });
    require(invalid.value()->diagnostic() && invalid.value()->diagnostic()->code == "EAWR-NET-0208", "Malformed literal has resolution failure code");
    auto config = options(); config.handshake_timeout = 1ms;
    auto delayed = TcpTransport::connect("localhost", 1, config);
    require(static_cast<bool>(delayed), "Resolution deadline connector");
    std::this_thread::sleep_for(5ms); // Deadline checked before collecting even an already-completed mailbox.
    (void)delayed.value()->poll();
    require(delayed.value()->closed() && delayed.value()->diagnostic()->code == "EAWR-NET-0210", "Uncollected DNS request reaches the resolution deadline");
    // Documentation-only destination: both immediate routing refusal and a blackholed SYN
    // must produce the candidate-exhaustion diagnostic, rather than a handshake timeout.
    config = options(); config.handshake_timeout = 500ms;
    auto unreachable = TcpTransport::connect("203.0.113.7", 47624, config);
    require(static_cast<bool>(unreachable), "Connect deadline connector");
    until([&] { (void)unreachable.value()->poll(); return unreachable.value()->closed(); });
    require(unreachable.value()->diagnostic() && unreachable.value()->diagnostic()->code == "EAWR-NET-0209", "Connect deadline retains address-attempt diagnostic");
}
void text_contracts() {
    const std::string replacement = "\xEF\xBF\xBD";
    const std::vector<std::pair<std::string, std::string>> cases{
        {"a\xE2\x82", "a" + replacement}, {"\xC0\xAF", replacement + replacement},
        {"a\x80z", "a" + replacement + "z"}, {"\xED\xA0\x80", replacement + replacement + replacement},
        {std::string("a\0b", 3), "a" + replacement + "b"},
        {"J\xC3\xBCrgen \xF0\x9F\x9A\x80", "J\xC3\xBCrgen \xF0\x9F\x9A\x80"},
        {std::string(1023, 'a') + "\x80", std::string(1023, 'a')},
    };
    const auto word = [](Bytes& bytes, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    };
    const auto text = [&](Bytes& bytes, const std::string& value) {
        word(bytes, static_cast<std::uint32_t>(value.size())); bytes.insert(bytes.end(), value.begin(), value.end());
    };
    for (const auto& [raw_text, clean] : cases) {
        auto local = options(); local.build_identity = raw_text;
        auto remote = options(); remote.build_identity = clean;
        Pair pair(local, remote); pair.open(); // Encoder and local comparison use the same rule.
        for (const bool hello : {false, true}) {
            auto config = options(); config.build_identity = clean;
            auto listener = TcpTransport::host("127.0.0.1", 0, config);
            require(static_cast<bool>(listener), "Text contract listener"); auto host = std::move(listener).value();
            const auto raw = socket::connect("127.0.0.1", host->port());
            require(raw != socket::invalid, "Text contract raw connector");
            struct Guard { socket::Handle handle; ~Guard() { socket::close(handle); } } guard{raw};
            until([&] { (void)host->poll(); return socket::connected(raw) == socket::Status::ready; });
            Bytes body;
            if (hello) {
                body = {1, 'E', 'A', 'W', 'R'}; word(body, config.protocol_version);
                text(body, raw_text); word(body, config.max_frame_size); body.push_back(1);
            } else { body = {3}; text(body, "EAWR-NET-0202"); text(body, raw_text); }
            Bytes wire; word(wire, static_cast<std::uint32_t>(body.size())); wire.insert(wire.end(), body.begin(), body.end());
            if (hello) { word(wire, 5); wire.insert(wire.end(), {2, 1, 0, 0, 0}); }
            std::size_t sent = 0;
            until([&] {
                (void)host->poll(); const auto io = socket::write(raw, std::span<const std::uint8_t>(wire).subspan(sent));
                sent += io.count; return sent == wire.size();
            });
            until([&] { (void)host->poll(); return hello ? host->link(1) == LinkState::open : host->diagnostic().has_value(); });
            if (hello) require(!host->diagnostic(), "Raw hello UTF-8 is repaired before comparison");
            else require(host->diagnostic()->message == clean, "Raw refusal UTF-8 is repaired before display");
        }
    }
}
void prefix(Bytes bytes, std::uint32_t length) {
    auto listener = TcpTransport::host("127.0.0.1", 0, options());
    require(static_cast<bool>(listener), "Raw test host"); auto host = std::move(listener).value();
    const auto raw = socket::connect("127.0.0.1", host->port());
    require(raw != socket::invalid, "Raw test client");
    struct Guard { socket::Handle handle; ~Guard() { socket::close(handle); } } guard{raw};
    until([&] { (void)host->poll(); return socket::connected(raw) == socket::Status::ready; });
    Bytes wire;
    for (unsigned i = 0; i < 4; ++i) wire.push_back(static_cast<std::uint8_t>(length >> (8 * i)));
    wire.insert(wire.end(), bytes.begin(), bytes.end());
    // One-byte writes force partial-prefix/body intake through the real socket adapter.
    for (const auto byte : wire) {
        until([&] { return socket::write(raw, std::span<const std::uint8_t>(&byte, 1)).status == socket::Status::ready; });
        (void)host->poll();
    }
    until([&] { (void)host->poll(); return host->link(1) == LinkState::closed; });
    const auto code = bytes.empty() ? "EAWR-NET-0204" : (bytes[0] == 7 || bytes[0] == 8) ? "EAWR-NET-0800" : "EAWR-NET-0203";
    require(host->diagnostic() && host->diagnostic()->code == code, "Malformed wire is typed refusal");
}
void authenticated_repair() {
    for (const auto injected : {std::uint8_t{58}, std::uint8_t{48}}) {
        const auto config = options();
        Pair pair(config, config); pair.open();
        pair.client->cancel();
        until([&] { (void)pair.host->poll(); return pair.host->link(1) == LinkState::closed; });
        require(!pair.host->repair_closed_links() && pair.host->link(1) == LinkState::closed,
            "repair with no provider cannot admit a replacement stream");
        eawr::net::TcpRejoinAuth auth; auth.match_identity.fill(42); auth.epoch = 1;
        auth.seat_tokens.resize(2); auth.seat_tokens[0].fill(77); auth.seat_tokens[1].fill(77);
        require(static_cast<bool>(pair.host->repair_closed_links(auth)), "begin authenticated host repair");
        auto stranger_result = TcpTransport::connect("127.0.0.1", pair.host->port(), config);
        require(static_cast<bool>(stranger_result), "stranger connects before the rightful seat");
        auto stranger = std::move(stranger_result).value();
        until([&] {
            require(!pair.host->poll(), "quarantine forwards no unproved application traffic"); (void)stranger->poll();
            return stranger->link(0) == LinkState::open;
        });
        require(pair.host->link(1) != LinkState::open && pair.host->listening(), "stranger cannot occupy the logical seat or close its listener");
        require(static_cast<bool>(stranger->send(0, Bytes{injected})), "stranger injects recovery/departure control");
        until([&] {
            require(!pair.host->poll(), "stranger control cannot reach lockstep"); (void)stranger->poll();
            return stranger->link(0) == LinkState::closed;
        });
        require(pair.host->listening(), "refused stranger preserves rightful admission");
        auto wrong = auth; wrong.seat_tokens.at(0).fill(22); wrong.seat_tokens.at(1).fill(22);
        require(static_cast<bool>(pair.client->repair_closed_links(wrong)), "wrong credential starts a quarantined attempt");
        until([&] {
            require(!pair.host->poll(), "wrong credential forwards no application traffic"); (void)pair.client->poll();
            return pair.client->link(0) == LinkState::closed;
        });
        require(pair.host->link(1) != LinkState::open && pair.host->listening(), "wrong credential cannot close rightful admission");
        require(static_cast<bool>(pair.client->repair_closed_links(auth)), "rightful client repairs with confidential credentials");
        until([&] {
            require(!pair.host->poll() && !pair.client->poll(), "authentication frames stay below the application layer");
            return pair.host->link(1) == LinkState::open && pair.client->link(0) == LinkState::open;
        });
        require(!pair.host->listening(), "proved direct repair closes its listener");
        const Bytes bytes{8, 9}; require(static_cast<bool>(pair.client->send(0, bytes)), "proved seat resumes application traffic");
        until([&] {
            (void)pair.client->poll();
            auto frame = pair.host->poll();
            if (!frame) return false;
            require(frame->from == 1 && frame->frame == bytes, "repaired sender identity is unchanged");
            return true;
        });
    }
}
void close_unproved_repair() {
    auto config = options(); config.handshake_timeout = 1000ms;
    Pair pair(config, config); pair.open();
    pair.client->cancel();
    until([&] { (void)pair.host->poll(); return pair.host->link(1) == LinkState::closed; });
    TcpRejoinAuth auth; auth.match_identity.fill(42); auth.epoch = 1;
    auth.seat_tokens.resize(2); auth.seat_tokens[0].fill(77); auth.seat_tokens[1].fill(77);
    require(static_cast<bool>(pair.host->repair_closed_links(auth)), "begin repair before explicit close");
    auto stranger_result = TcpTransport::connect("127.0.0.1", pair.host->port(), config);
    require(static_cast<bool>(stranger_result), "connect unproved close fixture");
    auto stranger = std::move(stranger_result).value();
    until([&] {
        require(!pair.host->poll(), "unproved close fixture forwards no application frames");
        const auto challenge = stranger->poll();
        return challenge && !challenge->frame.empty() && challenge->frame.front() == rejoin_hello_kind;
    });
    require(pair.host->listening() && pair.host->link(1) != LinkState::open,
        "credential challenge proves physical open while logical admission is held");
    until([&] {
        require(!pair.host->poll(), "pre-proof probes remain below the application layer");
        (void)stranger->poll();
        require(!pair.host->link_stats(1), "quarantined stranger cannot supply public RTT samples");
        return stranger->link_stats(0).has_value();
    });
    for (unsigned round = 0; round < 10; ++round) {
        (void)pair.host->poll(); (void)stranger->poll();
        require(pair.host->link(1) == LinkState::connecting && !pair.host->link_stats(1),
            "crossing pre-proof probes never expose stranger-driven RTT");
        std::this_thread::sleep_for(1ms);
    }
    pair.host->close();
    require(pair.host->closed() && !pair.host->listening(), "explicit close retires unproved stream and listener");
    until([&] { (void)pair.host->poll(); (void)stranger->poll(); return stranger->closed(); });
    auto later_result = TcpTransport::connect("127.0.0.1", pair.host->port(), config);
    require(static_cast<bool>(later_result), "later connector has an asynchronous refusal");
    auto later = std::move(later_result).value();
    until([&] { (void)pair.host->poll(); (void)later->poll(); return later->closed(); });
    require(pair.host->closed() && !pair.host->listening() && pair.host->link(1) == LinkState::closed,
        "explicit close never retries or accepts a later connector");
}
void repair_retry() {
    Pair pair; pair.open(); const auto port = pair.host->port();
    pair.host->cancel(); pair.client->cancel();
    const auto occupied = socket::listen("127.0.0.1", port);
    require(occupied.handle != socket::invalid, "occupy the vacated repair port");
    eawr::net::TcpRejoinAuth auth; auth.match_identity.fill(42); auth.epoch = 1;
    auth.seat_tokens.resize(2); auth.seat_tokens[0].fill(77); auth.seat_tokens[1].fill(77);
    require(!pair.host->repair_closed_links(auth), "transient bind failure remains a retryable repair result");
    require(pair.host->self() == 0 && pair.host->link(1) == LinkState::closed, "failed repair retains the stable transport owner");
    socket::close(occupied.handle);
    require(static_cast<bool>(pair.host->repair_closed_links(auth)) && static_cast<bool>(pair.client->repair_closed_links(auth)),
        "repair retries after the transient bind failure");
    pair.open();
}

void staging_capacity_roster() {
    auto config = options(); config.peers = 9; config.staging_capacity = true;
    auto hosted = TcpTransport::host("127.0.0.1", 0, config);
    require(bool(hosted), "Create capacity-based staging host"); auto host = std::move(hosted).value();
    auto first = config; first.seat = 2;
    auto second = config; second.seat = 6;
    auto a = TcpTransport::connect("127.0.0.1", host->port(), first);
    auto b = TcpTransport::connect("127.0.0.1", host->port(), second);
    require(bool(a) && bool(b), "Create sparse staging guests");
    auto left = std::move(a).value(); auto right = std::move(b).value();
    const auto pump = [&] { (void)host->poll(); (void)left->poll(); (void)right->poll(); };
    until([&] { pump(); return host->link(2) == LinkState::open && host->link(6) == LinkState::open
        && left->link(0) == LinkState::open && right->link(0) == LinkState::open; });
    require(left->self() == 2 && right->self() == 6 && !host->staging_mesh_ready(), "Vacant capacity does not block assigned host links");
    require(bool(left->send(0, Bytes{42})), "Staging guest sends before full mesh");
    std::optional<Received> frame;
    until([&] { (void)left->poll(); (void)right->poll(); frame = host->poll(); return frame.has_value(); });
    require(frame->from == 2 && frame->frame == Bytes{42}, "Verified staging stream carries exact identity");
    auto raced = host->lock_staging_roster(5U);
    require(!raced && raced.error().code == "EAWR-NET-1774" && !host->staging_mesh_ready(), "Unadmitted attachment prevents roster freeze");
    auto frozen = host->lock_staging_roster(69U);
    require(bool(frozen) && !frozen.value(), "Start freezes only three sparse admitted peers");
    require(bool(right->send(0, Bytes{91})), "Queue an application frame behind the frozen native barrier");
    (void)right->poll();
    require(!host->poll() && !host->staging_mesh_ready(), "Frozen application input cannot reach setup before every guest pair opens");
    until([&] { pump(); return host->staging_mesh_ready() && left->staging_mesh_ready() && right->staging_mesh_ready(); });
    require(host->lock_staging_roster(69U).value(), "Native mesh confirms the frozen roster");
    require(left->link(6) == LinkState::open && right->link(2) == LinkState::open && left->link(1) == LinkState::closed,
        "Only active guest pairs open without compacting sparse native indices");
    require(bool(right->send(2, Bytes{87})), "Frozen guest-to-guest path sends");
    until([&] { (void)host->poll(); (void)right->poll(); frame = left->poll(); return frame.has_value(); });
    require(frame->from == 6 && frame->frame == Bytes{87}, "Frozen guest pair preserves its sparse identity");
    auto late_config = options(); late_config.staging_capacity = true;
    auto late_result = TcpTransport::connect("127.0.0.1", host->port(), late_config);
    require(bool(late_result), "Dial the retained late-join refusal listener"); auto late = std::move(late_result).value();
    until([&] { pump(); (void)late->poll(); return late->diagnostic().has_value(); });
    require(late->diagnostic()->code == "EAWR-NET-1305" && !host->diagnostic(), "Late join is named and cannot alter the running roster");
}
// A bare socket that completes the hello of a joining player and stops there: verified by the host, not yet seated. With `read` false
// the host has not looked at its sockets since: the hello waits there unread.
socket::Handle hello_only(TcpTransport& host, const TcpOptions& config, const bool read = true) {
    const auto raw = socket::connect("127.0.0.1", host.port());
    require(raw != socket::invalid, "Queue a connection racing Start");
    until([&] { return socket::connected(raw) == socket::Status::ready; });
    const auto word = [](Bytes& bytes, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    };
    Bytes hello{static_cast<std::uint8_t>(TcpMessage::hello), 'E', 'A', 'W', 'R'};
    word(hello, config.protocol_version);
    word(hello, static_cast<std::uint32_t>(config.build_identity.size()));
    hello.insert(hello.end(), config.build_identity.begin(), config.build_identity.end());
    word(hello, config.max_frame_size); hello.push_back(1); // the joining role
    word(hello, 2); word(hello, 1); // lobby bootstrap: own capacity, staging mode
    Bytes wire; word(wire, static_cast<std::uint32_t>(hello.size())); wire.insert(wire.end(), hello.begin(), hello.end());
    std::size_t written{};
    until([&] { written += socket::write(raw, std::span(wire).subspan(written)).count; if (read) (void)host.poll(); return written == wire.size(); });
    if (!read) return raw;
    // The host sends its accept only after it verified this hello.
    Bytes received;
    until([&] {
        (void)host.poll();
        std::array<std::uint8_t, 256> part{};
        const auto got = socket::read(raw, part); received.insert(received.end(), part.begin(), part.begin() + static_cast<std::ptrdiff_t>(got.count));
        for (std::size_t at = 0; at + 5 <= received.size();) {
            const auto size = static_cast<std::size_t>(received[at]) | static_cast<std::size_t>(received[at + 1]) << 8U;
            if (received[at + 4] == static_cast<std::uint8_t>(TcpMessage::accept)) return true;
            at += 4 + size;
        }
        return false;
    });
    return raw;
}
void staging_refill_and_join_race() {
    auto config = options(); config.peers = 9; config.staging_capacity = true;
    auto guest = options(); guest.staging_capacity = true;
    Pair pair(config, guest);
    until([&] { (void)pair.host->poll(); (void)pair.client->poll(); return pair.host->link(1) == LinkState::open && pair.client->link(0) == LinkState::open; });
    const auto old_identity = pair.host->edge_identity(1);
    pair.client->cancel();
    until([&] { (void)pair.host->poll(); return pair.host->link(1) == LinkState::closed; });
    require(!pair.host->diagnostic(), "A staging departure does not fail the host room");
    require(bool(pair.host->close_peer(1)), "Lobby releases the departed native identity after removing its human row");
    (void)pair.host->poll();
    auto replacement = TcpTransport::connect("127.0.0.1", pair.host->port(), guest);
    require(bool(replacement), "Dial an available staging row"); auto refill = std::move(replacement).value();
    until([&] { (void)pair.host->poll(); (void)refill->poll(); return pair.host->link(1) == LinkState::open && refill->link(0) == LinkState::open; });
    require(refill->self() == 1 && pair.host->edge_identity(1) != old_identity, "Refill reuses the released index with a fresh verified identity");
    const auto raw = hello_only(*pair.host, guest);
    auto raced = pair.host->lock_staging_roster(3U);
    require(!raced && raced.error().code == "EAWR-NET-1774", "An in-flight admission prevents Start without freezing the room");
    socket::close(raw); (void)pair.host->poll();
    const auto unread = hello_only(*pair.host, guest, false);
    raced = pair.host->lock_staging_roster(3U);
    require(!raced && raced.error().code == "EAWR-NET-1774", "A hello that arrived since the last poll holds Start too");
    socket::close(unread); (void)pair.host->poll();
    auto joining = TcpTransport::connect("127.0.0.1", pair.host->port(), guest);
    require(bool(joining), "Retry the aborted join"); auto next = std::move(joining).value();
    until([&] { (void)pair.host->poll(); (void)refill->poll(); (void)next->poll(); return pair.host->link(2) == LinkState::open && next->link(0) == LinkState::open; });
    // #4545: a connection that never said hello (a port scan, a stale client) does not hold Start.
    struct Stray { socket::Handle handle; ~Stray() { socket::close(handle); } } stray{socket::connect("127.0.0.1", pair.host->port())};
    require(stray.handle != socket::invalid, "Open a silent connection");
    until([&] { return socket::connected(stray.handle) == socket::Status::ready; });
    auto frozen = pair.host->lock_staging_roster(7U);
    require(bool(frozen), "The fresh admitted revision can freeze after the join race, past a silent connection");
    until([&] { (void)pair.host->poll(); (void)refill->poll(); (void)next->poll(); return pair.host->staging_mesh_ready() && refill->staging_mesh_ready() && next->staging_mesh_ready(); });
}
// #3568: without the OS random generator the host hands out no pair secrets and the room ends by name.
void pair_secret_source_failure() {
    auto config = options(); config.peers = 9; config.staging_capacity = true;
    config.pair_secret_source = [] {
        eawr::core::Diagnostic failed; failed.code = "EAWR-TEST-RANDOM"; failed.message = "injected";
        return eawr::core::Result<RejoinNonce>::failure(std::move(failed));
    };
    auto hosted = TcpTransport::host("127.0.0.1", 0, config);
    require(bool(hosted), "Create the host without a random source"); auto host = std::move(hosted).value();
    auto guest = options(); guest.staging_capacity = true;
    auto a = TcpTransport::connect("127.0.0.1", host->port(), guest), b = TcpTransport::connect("127.0.0.1", host->port(), guest);
    require(bool(a) && bool(b), "Create two guests"); auto left = std::move(a).value(); auto right = std::move(b).value();
    const auto pump = [&] { (void)host->poll(); (void)left->poll(); (void)right->poll(); };
    until([&] { pump(); return host->link(1) == LinkState::open && host->link(2) == LinkState::open; });
    const auto frozen = host->lock_staging_roster(7U);
    require(!frozen && frozen.error().code == "EAWR-NET-1308", "Start is refused by name when no pair secret can be made");
    require(host->diagnostic() && host->diagnostic()->code == "EAWR-NET-1308" && !host->staging_mesh_ready(), "The host transport has failed");
    until([&] { pump(); return left->diagnostic().has_value() && right->diagnostic().has_value(); });
    require(!left->staging_mesh_ready() && !right->staging_mesh_ready(), "No guest received a roster with a missing secret");
}
void staging_freeze_departure_and_bootstrap() {
    auto config = options(); config.peers = 9; config.staging_capacity = true;
    auto guest = options(); guest.staging_capacity = true;
    Pair pair(config, guest);
    until([&] { (void)pair.host->poll(); (void)pair.client->poll(); return pair.host->link(1) == LinkState::open && pair.client->link(0) == LinkState::open; });
    require(pair.client->peer_count() == 9, "Direct join learns host capacity rather than browser vacancy count");
    auto frozen = pair.host->lock_staging_roster(3U);
    require(bool(frozen) && !frozen.value(), "Freeze precedes guest readiness");
    pair.client->cancel();
    until([&] { (void)pair.host->poll(); return pair.host->diagnostic().has_value(); });
    require(pair.host->diagnostic()->code == "EAWR-NET-1301" && !pair.host->staging_mesh_ready(),
        "Guest departure between freeze and mesh-open fails by name without commitment");
    auto legacy = options(); legacy.lobby_bootstrap = true;
    Pair campaign(legacy, guest); campaign.open();
    require(!campaign.host->staging_capacity() && !campaign.client->staging_capacity(), "Verified campaign hello preserves legacy two-seat transport");
    auto mismatch = options(); mismatch.lobby_bootstrap = true;
    Pair old(options(), mismatch);
    until([&] { (void)old.host->poll(); (void)old.client->poll(); return old.host->diagnostic().has_value() || old.client->diagnostic().has_value(); });
    require((old.host->diagnostic() && old.host->diagnostic()->code == "EAWR-NET-1306")
        || (old.client->diagnostic() && old.client->diagnostic()->code == "EAWR-NET-1306"), "Incompatible lobby bootstrap receives a typed refusal");
}

// A staged room keeps native slot numbers: a vacant seat is a hole in the frozen mask, never compacted away.
TcpRejoinAuth staged_repair_auth(PeerIndex self, std::uint32_t slots) {
    TcpRejoinAuth auth; auth.match_identity.fill(42); auth.epoch = 1;
    auth.seat_tokens.resize(slots);
    for (PeerIndex remote = 0; remote < slots; ++remote) if (remote != self)
        auth.seat_tokens[remote].fill(static_cast<std::uint8_t>(1U + std::min(self, remote) * slots + std::max(self, remote)));
    return auth;
}
struct StagedRoom {
    std::vector<std::unique_ptr<TcpTransport>> peers; // index = native slot; null = vacant
    StagedRoom(std::uint32_t capacity, std::initializer_list<PeerIndex> guests) {
        auto config = options(); config.peers = capacity; config.staging_capacity = true;
        auto hosted = TcpTransport::host("127.0.0.1", 0, config);
        require(bool(hosted), "Create staged room host");
        peers.resize(capacity); peers[0] = std::move(hosted).value();
        for (const auto seat : guests) {
            auto guest = options(); guest.peers = capacity; guest.staging_capacity = true; guest.seat = seat;
            auto joined = TcpTransport::connect("127.0.0.1", peers[0]->port(), guest);
            require(bool(joined), "Create staged room guest"); peers[seat] = std::move(joined).value();
        }
    }
    void pump() { for (auto& peer : peers) if (peer) (void)peer->poll(); }
    std::uint32_t present() const { std::uint32_t mask{}; for (PeerIndex i = 0; i < peers.size(); ++i) if (peers[i]) mask |= 1U << i; return mask; }
    void attach() {
        until([&] {
            pump();
            for (PeerIndex i = 1; i < peers.size(); ++i)
                if (peers[i] && (peers[0]->link(i) != LinkState::open || peers[i]->link(0) != LinkState::open)) return false;
            return true;
        });
    }
    // Start with the humans present: freeze exactly the attached slots and wait for the native mesh to open.
    void start() {
        auto frozen = peers[0]->lock_staging_roster(present());
        require(bool(frozen), "Freeze the present roster");
        until([&] { pump(); return std::all_of(peers.begin(), peers.end(), [](const auto& peer) { return !peer || peer->staging_mesh_ready(); }); });
        require(peers[0]->lock_staging_roster(present()).value(), "Native mesh confirms the frozen roster");
    }
    void send_all_pairs(std::uint8_t tag) {
        std::size_t expected{};
        for (PeerIndex from = 0; from < peers.size(); ++from) if (peers[from])
            for (PeerIndex to = 0; to < peers.size(); ++to) if (peers[to] && to != from) {
                require(bool(peers[from]->send(to, Bytes{tag, static_cast<std::uint8_t>(from), static_cast<std::uint8_t>(to)})), "Queue pair frame");
                ++expected;
            }
        std::size_t received{};
        until([&] {
            for (PeerIndex to = 0; to < peers.size(); ++to) if (peers[to]) {
                while (auto frame = peers[to]->poll()) {
                    require(frame->frame == Bytes{tag, static_cast<std::uint8_t>(frame->from), static_cast<std::uint8_t>(to)},
                        "Pair frame keeps its sparse native identity");
                    ++received;
                }
            }
            return received >= expected;
        });
        require(received == expected, "Every present pair delivers exactly once");
    }
    // Close each listed edge from its first end, then arm confidential repair on every present peer and wait for the mesh.
    void drop_and_repair(std::initializer_list<std::pair<PeerIndex, PeerIndex>> edges) {
        for (const auto& [a, b] : edges) require(bool(peers[a]->close_peer(b)), "Close an established edge");
        until([&] {
            pump();
            for (const auto& [a, b] : edges) if (peers[a]->link(b) == LinkState::open || peers[b]->link(a) == LinkState::open) return false;
            return true;
        });
        for (PeerIndex i = 0; i < peers.size(); ++i) if (peers[i]) {
            const auto armed = peers[i]->repair_closed_links(staged_repair_auth(i, static_cast<std::uint32_t>(peers.size())));
            require(bool(armed), "Repair skips vacant slots instead of dialling an empty endpoint");
        }
        until([&] {
            pump();
            for (PeerIndex i = 0; i < peers.size(); ++i) if (peers[i])
                for (PeerIndex j = 0; j < peers.size(); ++j) if (peers[j] && j != i && peers[i]->link(j) != LinkState::open) return false;
            return true;
        });
    }
};

void staged_mesh_repair_with_gap() {
    // Capacity 4, slot 2 vacant (a faction row nobody claimed): host, guest 1, guest 3.
    StagedRoom room(4, {1, 3}); room.attach();
    require(room.peers[0]->roster_mask() == 0U && room.peers[1]->roster_mask() == 0U, "No roster mask before the freeze");
    room.start();
    for (const auto& peer : room.peers) if (peer) require(peer->roster_mask() == 11U, "Every present peer reports the same frozen mask with its gap");
    room.send_all_pairs(1);
    // A host edge and the guest-to-guest edge drop. Guest 3 sits above the gap: the old repair dialled slot 2's empty endpoint
    // and refused the whole repair.
    room.drop_and_repair({{0, 1}, {1, 3}});
    room.send_all_pairs(2);
    require(room.peers[0]->link(2) == LinkState::closed && room.peers[3]->link(2) == LinkState::closed, "The vacant slot stays closed after repair");
    require(!room.peers[0]->diagnostic() && !room.peers[1]->diagnostic() && !room.peers[3]->diagnostic(), "Repair raises no failure");
    // A second loss after the first repair completed.
    room.drop_and_repair({{0, 3}});
    room.send_all_pairs(3);
    require(room.peers[0]->listening(), "A staging host keeps its refusal listener through repair");
    auto late_config = options(); late_config.staging_capacity = true;
    auto late_result = TcpTransport::connect("127.0.0.1", room.peers[0]->port(), late_config);
    require(bool(late_result), "Dial the host after repair"); auto late = std::move(late_result).value();
    until([&] { room.pump(); (void)late->poll(); return late->diagnostic().has_value(); });
    require(late->diagnostic()->code == "EAWR-NET-1305" && !room.peers[0]->diagnostic(), "A late join after repair still gets the started-room refusal");
}

void staged_two_human_room_repair() {
    // A two-human campaign room (capacity 2, or 3 with one vacant row) uses the mesh path, not the legacy two-seat edge.
    for (const auto capacity : {2U, 3U}) {
        StagedRoom room(capacity, {1}); room.attach();
        require(room.peers[1]->peer_count() == capacity, "The guest learns the host's staged capacity");
        room.start();
        require(room.peers[0]->roster_mask() == 3U && room.peers[1]->roster_mask() == 3U, "Two present slots are frozen");
        room.send_all_pairs(1);
        room.drop_and_repair({{0, 1}});
        room.send_all_pairs(2);
        // The guest side loses the edge and rejoins from scratch (restart_links), the host repairs.
        require(bool(room.peers[1]->close_peer(0)), "The guest side closes its edge");
        until([&] { room.pump(); return room.peers[0]->link(1) != LinkState::open && room.peers[1]->link(0) != LinkState::open; });
        require(bool(room.peers[1]->restart_links(staged_repair_auth(1, capacity))) && bool(room.peers[0]->repair_closed_links(staged_repair_auth(0, capacity))),
            "restart_links rejoins on the staged mesh");
        until([&] { room.pump(); return room.peers[0]->link(1) == LinkState::open && room.peers[1]->link(0) == LinkState::open; });
        room.send_all_pairs(3);
        require(!room.peers[0]->diagnostic() && !room.peers[1]->diagnostic(), "Reconnect leaves both ends healthy");
    }
}

void staged_start_join_gate_and_departure_before_start() {
    StagedRoom room(3, {1, 2}); room.attach();
    // Guest 1 leaves before Start; the lobby releases its identity.
    room.peers[1]->cancel();
    until([&] { room.pump(); return room.peers[0]->link(1) == LinkState::closed; });
    require(!room.peers[0]->diagnostic(), "A departure before Start does not fail the host");
    require(bool(room.peers[0]->close_peer(1)), "Lobby releases the departed native identity");
    room.peers[1].reset(); (void)room.peers[0]->poll();
    // Start begins: new attachments are refused with a retryable named code and cannot race the freeze.
    room.peers[0]->hold_staging_joins(true);
    auto guest = options(); guest.staging_capacity = true;
    auto held_result = TcpTransport::connect("127.0.0.1", room.peers[0]->port(), guest);
    require(bool(held_result), "Dial during a Start in progress"); auto held = std::move(held_result).value();
    until([&] { room.pump(); (void)held->poll(); return held->diagnostic().has_value(); });
    require(held->diagnostic()->code == "EAWR-NET-1307" && !room.peers[0]->diagnostic(), "A join during Start gets the retryable refusal and the room is unharmed");
    require(room.peers[0]->link(1) == LinkState::closed, "The refused newcomer did not take the vacant slot");
    auto raced = room.peers[0]->lock_staging_roster(7U);
    require(!raced && raced.error().code == "EAWR-NET-1774", "A mask naming an absent slot is refused without freezing");
    require(room.peers[0]->roster_mask() == 0U, "A refused freeze leaves no mask");
    // The host cancels Start: the hold lifts and the room takes the player again at the lowest free slot.
    room.peers[0]->hold_staging_joins(false);
    auto again_result = TcpTransport::connect("127.0.0.1", room.peers[0]->port(), guest);
    require(bool(again_result), "Join again after the cancelled Start"); room.peers[1] = std::move(again_result).value();
    until([&] { room.pump(); return room.peers[0]->link(1) == LinkState::open && room.peers[1]->link(0) == LinkState::open; });
    require(room.peers[1]->self() == 1, "The newcomer takes the released slot");
    room.start();
    require(room.peers[0]->roster_mask() == 7U, "The re-formed room freezes all three");
    room.peers[0]->hold_staging_joins(true);
    auto late_result = TcpTransport::connect("127.0.0.1", room.peers[0]->port(), guest);
    require(bool(late_result), "Dial after the freeze"); auto late = std::move(late_result).value();
    until([&] { room.pump(); (void)late->poll(); return late->diagnostic().has_value(); });
    require(late->diagnostic()->code == "EAWR-NET-1305", "The started-room refusal outranks the Start gate");
}

void staged_gap_freeze_after_departure_before_start() {
    // Capacity 3: guests 1 and 2 attach, guest 1 leaves, Start freezes {0, 2}: the gap is slot 1.
    StagedRoom room(3, {1, 2}); room.attach();
    room.peers[1]->cancel();
    until([&] { room.pump(); return room.peers[0]->link(1) == LinkState::closed; });
    require(bool(room.peers[0]->close_peer(1)), "Lobby releases the departed native identity");
    room.peers[1].reset(); (void)room.peers[0]->poll();
    room.start();
    require(room.peers[0]->roster_mask() == 5U && room.peers[2]->roster_mask() == 5U, "The re-frozen roster has the departed slot as its gap");
    room.send_all_pairs(1);
    room.drop_and_repair({{0, 2}});
    room.send_all_pairs(2);
}

// ---- Hot join on a LAN: a seat of a started room (tcp_transport_claims.inc) ----
const std::vector<SeatOffer> claim_offers{{1, "REBEL", SeatOfferKind::free_seat}, {2, "EMPIRE", SeatOfferKind::beside_players}, {3, "UNDERWORLD", SeatOfferKind::computer}};
const SeatOfferList claim_list{"Outer Rim", "tcp-test-build", "files-1", claim_offers};
struct ClaimRoom : StagedRoom {
    std::vector<std::unique_ptr<TcpTransport>> people;
    ClaimRoom() : StagedRoom(4, {1, 2, 3}) {
        attach(); start();
        for (PeerIndex i = 0; i < 4; ++i) require(bool(peers[i]->repair_closed_links(staged_repair_auth(i, 4))), "Arm the match's keys");
    }
    void all() { pump(); for (auto& person : people) if (person) static_cast<void>(person->poll()); }
    TcpTransport& ask(const std::string& identity, const std::uint32_t faction = 1, std::optional<SeatOfferKind> kind = {}) {
        if (!kind) kind = faction >= 1 && faction <= claim_offers.size() ? claim_offers[faction - 1].kind : SeatOfferKind{};
        auto config = options(); config.keepalive = 20ms;
        auto opened = TcpTransport::claim_seat("127.0.0.1", peers[0]->port(), config, {identity, "Nova", "files-1", faction, *kind});
        require(bool(opened), "Dial the started host"); people.push_back(std::move(opened).value());
        return *people.back();
    }
    std::string refused(TcpTransport& person) { until([&] { all(); return person.diagnostic().has_value(); }); return person.diagnostic()->code; }
    SeatClaimNotice notice() {
        std::optional<SeatClaimNotice> heard; until([&] { all(); heard = peers[0]->next_claim(); return heard.has_value(); }); return *heard;
    }
    SeatClaimClosed closed() {
        std::optional<SeatClaimClosed> heard; until([&] { all(); heard = peers[0]->next_claim_closed(); return heard.has_value(); }); return *heard;
    }
    void lose(PeerIndex seat) { peers[seat].reset(); until([&] { all(); return std::all_of(peers.begin(), peers.end(), [&](const auto& peer) { return !peer || peer->link(seat) != LinkState::open; }); }); }
};
RejoinNonce claim_key(std::uint8_t tag) { RejoinNonce key{}; key.fill(tag); return key; }
void claimed_seat_of_a_started_room() {
    ClaimRoom room; auto& host = *room.peers[0];
    require(room.refused(room.ask("nova-0")) == "EAWR-NET-1820", "Nobody comes in before the host opens the door");
    host.allow_claims(true, 0, claim_list); require(room.refused(room.ask("nova-0")) == "EAWR-NET-1545", "Nor without a free seat");
    room.lose(2); host.allow_claims(true, 1, claim_list);
    require(room.refused(room.ask("lan-1")) == "EAWR-NET-1774", "An identity of the room is refused");
    auto& nova = room.ask("nova-1");
    const auto asked = room.notice();
    require(asked.identity == "nova-1" && asked.name == "Nova" && asked.content == "files-1" && asked.build == "tcp-test-build", "The host hears who asks");
    until([&] { room.all(); return nova.seat_parked(); });
    require(!nova.seat_granted() && room.refused(room.ask("orion-1")) == "EAWR-NET-1821", "One person at a time");
    host.accept_claim(asked.number, 1); auto end = room.closed();
    require(end.number == asked.number && end.reason == "EAWR-NET-1825" && room.refused(nova) == "EAWR-NET-1825", "A seat somebody plays is never given away");
    auto& orion = room.ask("orion-2");
    const auto next = room.notice(); host.accept_claim(next.number, 2); end = room.closed();
    require(end.reason.empty() && end.seat == 2 && host.roster_identity(2) == "orion-2" && host.seat_identity(2) == "lan-2" && host.link(2) != LinkState::open,
        "The room shows the new person; the pair is still the former one's until the match hands it over");
    until([&] { room.all(); return orion.seat_granted() && room.peers[1]->roster_identity(2) == "orion-2" && room.peers[3]->roster_identity(2) == "orion-2"; });
    require(orion.self() == 2 && orion.peer_count() == 4 && orion.link(0) == LinkState::open && orion.link(1) == LinkState::closed, "Only the host's link is open at first");
    require(!room.peers[1]->hand_over_seat({2, "somebody", claim_key(21), 5}) && !room.peers[1]->hand_over_seat({2, "orion-2", claim_key(21), 0}), "Another person or an old number is no handover");
    // The match's part: fresh keys for the seat's three pairs, one epoch.
    for (const PeerIndex peer : {0U, 1U, 3U}) {
        require(bool(room.peers[peer]->hand_over_seat({2, "orion-2", claim_key(static_cast<std::uint8_t>(20 + peer)), 5})), "Hand the seat over");
        auto auth = staged_repair_auth(peer, 4); auth.seat_tokens[2] = claim_key(static_cast<std::uint8_t>(20 + peer));
        require(bool(room.peers[peer]->repair_closed_links(auth)), "The other players open their pair");
    }
    require(host.link(2) == LinkState::open && bool(host.send(2, Bytes{109})), "The host's stream is there at once");
    std::optional<Received> first; until([&] { room.pump(); first = orion.poll(); return first.has_value(); });
    require(first->from == 0 && first->frame == Bytes{109}, "The entry travels on it");
    auto keys = staged_repair_auth(2, 4);
    for (const PeerIndex peer : {0U, 1U, 3U}) keys.seat_tokens[peer] = claim_key(static_cast<std::uint8_t>(20 + peer));
    require(!orion.enter_match(keys, 5, {"lan-0", "lan-1", "somebody", "lan-3"}), "A list without this person is refused");
    require(bool(orion.enter_match(keys, 5, {"lan-0", "lan-1", "orion-2", "lan-3"})), "Enter");
    const auto met = [&] {
        room.all();
        for (const PeerIndex peer : {0U, 1U, 3U}) if (orion.link(peer) != LinkState::open || room.peers[peer]->link(2) != LinkState::open) {
            static_cast<void>(orion.repair_closed_links()); static_cast<void>(room.peers[peer]->repair_closed_links()); return false; }
        return true;
    };
    until(met);
    require(bool(orion.send(3, Bytes{7})) && bool(room.peers[1]->send(2, Bytes{8})), "Both ways");
    std::optional<Received> there, here;
    until([&] { static_cast<void>(host.poll()); if (!there) there = room.peers[3]->poll(); static_cast<void>(room.peers[1]->poll()); if (!here) here = orion.poll(); return there && here; });
    require(there->from == 2 && there->frame == Bytes{7} && here->from == 1 && here->frame == Bytes{8}, "Every pair knows the seat");
    require(bool(orion.close_peer(0)) && bool(orion.close_peer(3)), "The new person loses two links"); until([&] { room.all(); return host.link(2) != LinkState::open && room.peers[3]->link(2) != LinkState::open; });
    until(met);
    require(host.link(1) == LinkState::open && room.peers[1]->link(3) == LinkState::open, "The other pairs never noticed");
}
// The host said yes and the person is gone before the match handed the seat over: nothing of its former player has changed, who returns.
void grant_that_nobody_uses() {
    ClaimRoom room; auto& host = *room.peers[0]; auto& former = *room.peers[2];
    for (const PeerIndex peer : {0U, 1U, 3U}) require(bool(former.close_peer(peer)), "The seat's player drops out");
    until([&] { room.all(); return host.link(2) != LinkState::open && room.peers[1]->link(2) != LinkState::open && room.peers[3]->link(2) != LinkState::open; });
    host.allow_claims(true, 1, claim_list);
    auto& nova = room.ask("nova-1"); const auto asked = room.notice(); host.accept_claim(asked.number, 2);
    require(room.closed().seat == 2, "The seat is given");
    until([&] { room.all(); return nova.seat_granted() && room.peers[1]->roster_identity(2) == "nova-1" && room.peers[3]->roster_identity(2) == "nova-1"; });
    room.people.clear();
    for (unsigned pass = 0; pass < 100; ++pass) { room.all(); std::this_thread::sleep_for(2ms); }
    require(!host.hand_over_seat({2, "nova-1", claim_key(20), 5}), "Nobody is there to hand it over to");
    require(host.roster_identity(2) == "lan-2" && host.seat_identity(2) == "lan-2", "The room shows the former player again");
    until([&] {
        room.all();
        bool met = true;
        for (const PeerIndex peer : {0U, 1U, 3U}) if (former.link(peer) != LinkState::open || room.peers[peer]->link(2) != LinkState::open) {
            static_cast<void>(former.repair_closed_links()); static_cast<void>(room.peers[peer]->repair_closed_links()); met = false; }
        return met;
    });
    require(host.link(1) == LinkState::open && room.peers[1]->link(3) == LinkState::open, "The other pairs never noticed");
}
// Two people come in together: neither was named to the other, and their pair is made once both can take it.
void two_people_claim_seats() {
    ClaimRoom room; auto& host = *room.peers[0];
    room.lose(2); room.lose(3); host.allow_claims(true, 2, claim_list);
    const auto come = [&](const std::string& identity, const PeerIndex seat, const std::uint64_t epoch, const std::uint8_t tag) -> TcpTransport& {
        auto& person = room.ask(identity);
        host.accept_claim(room.notice().number, seat); require(room.closed().reason.empty(), "Both get a seat");
        until([&] { room.all(); return person.seat_granted() && room.peers[1]->roster_identity(seat) == identity; });
        for (const PeerIndex peer : {0U, 1U}) require(bool(room.peers[peer]->hand_over_seat({seat, identity, claim_key(static_cast<std::uint8_t>(tag + peer)), epoch})), "Hand the seat over");
        return person;
    };
    const auto enter = [&](TcpTransport& person, const PeerIndex seat, const std::uint64_t epoch, const std::uint8_t tag, std::vector<std::string> names) {
        auto keys = staged_repair_auth(seat, 4);
        for (const PeerIndex peer : {0U, 1U}) keys.seat_tokens[peer] = claim_key(static_cast<std::uint8_t>(tag + peer));
        require(bool(person.enter_match(keys, epoch, std::move(names))), "Enter");
    };
    auto& nova = come("nova-1", 2, 5, 40);
    enter(nova, 2, 5, 40, {"lan-0", "lan-1", "nova-1", ""});
    auto& orion = come("orion-1", 3, 6, 50);
    until([&] { room.all(); return nova.roster_identity(3) == "orion-1" && orion.roster_identity(2) == "nova-1"; }); // the room's word, before its entry
    enter(orion, 3, 6, 50, {"lan-0", "lan-1", "", "orion-1"});
    require(orion.link(2) != LinkState::open && nova.link(3) != LinkState::open, "They are not connected before the host's word");
    require(!orion.hand_over_seat({2, "nova-1", claim_key(60), 5}), "An older number than its own is refused");
    require(bool(nova.hand_over_seat({3, "orion-1", claim_key(60), 6})) && bool(orion.hand_over_seat({2, "nova-1", claim_key(60), 6})), "The later one's number on both sides");
    require(!orion.hand_over_seat({2, "somebody", claim_key(61), 6}), "The number is used once");
    until([&] {
        room.all();
        for (auto* person : {&nova, &orion}) static_cast<void>(person->repair_closed_links());
        return nova.link(3) == LinkState::open && orion.link(2) == LinkState::open;
    });
    require(bool(nova.send(3, Bytes{9})), "Send"); std::optional<Received> heard;
    until([&] { static_cast<void>(nova.poll()); heard = orion.poll(); return heard && heard->from == 2; });
    require(heard->frame == Bytes{9}, "The two hear each other");
}
// Two seats are given away and the first person never comes to the handover. Taking that seat back leaves the second one as it is, also for the
// two players who were away meanwhile: they hear where its new person is, with the secret of their own pair. One of them is the player whose
// seat was given back.
void unused_grant_leaves_a_later_one() {
    ClaimRoom room; auto& host = *room.peers[0]; auto& other = *room.peers[1]; auto& former = *room.peers[2];
    for (auto* person : {&other, &former}) for (PeerIndex peer = 0; peer < 4; ++peer) static_cast<void>(person->close_peer(peer));
    room.lose(3);
    until([&] { room.all(); return host.link(1) != LinkState::open && host.link(2) != LinkState::open; });
    host.allow_claims(true, 2, claim_list);
    static_cast<void>(room.ask("nova-1")); host.accept_claim(room.notice().number, 2); require(room.closed().seat == 2, "The first seat is given");
    auto& orion = room.ask("orion-1"); host.accept_claim(room.notice().number, 3); require(room.closed().seat == 3, "The second one too");
    until([&] { room.all(); return room.people[0]->seat_granted() && orion.seat_granted(); });
    room.people.front().reset();
    for (unsigned pass = 0; pass < 100; ++pass) { room.all(); std::this_thread::sleep_for(2ms); }
    require(!host.hand_over_seat({2, "nova-1", claim_key(40), 5}), "The first person is gone: the seat is given back");
    require(host.roster_identity(2) == "lan-2" && host.roster_identity(3) == "orion-1", "Only the first seat is as it was");
    require(bool(host.hand_over_seat({3, "orion-1", claim_key(50), 6})), "The second one is handed over");
    const auto come_back = [&](const auto& done) {
        until([&] { room.all(); if (done()) return true; for (const PeerIndex peer : {0U, 1U, 2U}) static_cast<void>(room.peers[peer]->repair_closed_links()); return false; });
    };
    come_back([&] { return other.roster_identity(3) == "orion-1" && former.roster_identity(3) == "orion-1"; });
    auto keys = staged_repair_auth(3, 4);
    for (const PeerIndex peer : {0U, 1U, 2U}) keys.seat_tokens[peer] = claim_key(static_cast<std::uint8_t>(50 + peer));
    for (const PeerIndex peer : {1U, 2U}) require(bool(room.peers[peer]->hand_over_seat({3, "orion-1", claim_key(static_cast<std::uint8_t>(50 + peer)), 6})), "Those who were away take the seat's new person");
    require(bool(orion.enter_match(keys, 6, {"lan-0", "lan-1", "lan-2", "orion-1"})), "Enter");
    come_back([&] {
        static_cast<void>(orion.repair_closed_links());
        return orion.link(0) == LinkState::open && orion.link(1) == LinkState::open && orion.link(2) == LinkState::open && other.link(3) == LinkState::open && former.link(3) == LinkState::open;
    });
}
// The person chooses the faction: it reads the host's list first, and may choose again when somebody else was faster.
void claim_names_a_faction() {
    ClaimRoom room; auto& host = *room.peers[0]; room.lose(3); host.allow_claims(true, 3, claim_list);
    const auto look = [&](const std::string& identity) {
        auto& person = room.ask(identity, 0); until([&] { room.all(); return person.seat_offers().has_value(); });
        const auto offers = *person.seat_offers(); require(!person.seat_parked() && !person.seat_granted(), "A look is no request"); room.people.pop_back(); return offers;
    };
    SeatOfferList largest{std::string(128, 'C'), std::string(128, 'B'), std::string(128, 'D'), {}};
    for (std::uint32_t id = 1; id <= max_seat_offers; ++id) largest.rows.push_back({id, std::string(seat_offer_name_max, 'F'), {}});
    host.allow_claims(true, 3, largest);
    require(look("full-list") == largest, "Even a full modded faction list fits in the bounded LAN reply");
    host.allow_claims(true, 3, claim_list);
    require(look("nova-1") == claim_list && !host.next_claim(), "What the host offers, and the host is not asked");
    require(room.refused(room.ask("nova-2", 9)) == "EAWR-NET-1825" && !host.next_claim(), "A faction that is not on offer never reaches the host");
    require(room.refused(room.ask("nova-7", 3, SeatOfferKind::beside_players)) == "EAWR-NET-1825" && !host.next_claim(), "Nor does one that was on offer in another way");
    auto& nova = room.ask("nova-3", 3); const auto asked = room.notice(); require(asked.faction == 3 && asked.kind == SeatOfferKind::computer, "The host hears which faction, and how it was on offer");
    until([&] { room.all(); return nova.seat_parked(); });
    require(look("orion-1") == claim_list, "Somebody else may look while one is asking");
    auto fewer = claim_list; fewer.rows.pop_back(); host.allow_claims(true, 2, fewer); host.refuse_claim(asked.number, SeatClaimRefusal::faction_taken);
    require(room.closed().reason == "EAWR-NET-1825" && room.refused(nova) == "EAWR-NET-1825", "The faction is gone");
    require(look("nova-4").rows.size() == 2, "The new list, without a wait");
    static_cast<void>(room.ask("nova-5", 2)); const auto again = room.notice(); require(again.faction == 2, "And another choice");
    host.refuse_claim(again.number, SeatClaimRefusal::refused); static_cast<void>(room.closed());
    require(room.refused(room.ask("nova-6", 0)) == "EAWR-NET-1547", "After the host's own no a look waits too");
    require(room.peers[0]->link(1) == LinkState::open && room.peers[1]->link(2) == LinkState::open, "None of it touches the match");
}
// Whoever only looks asks nobody: the address has a limit of its own, as at the relay.
void looks_at_a_started_room_have_a_limit() {
    ClaimRoom room; auto& host = *room.peers[0]; room.lose(3); host.allow_claims(true, 3, claim_list);
    for (int i = 0; i < 9; ++i) {
        auto& person = room.ask("nova-" + std::to_string(i), 0); until([&] { room.all(); return person.seat_offers().has_value(); }); room.people.pop_back();
    }
    require(room.refused(room.ask("nova-9", 9)) == "EAWR-NET-1825", "What is not on offer counts too"); room.people.clear();
    require(room.refused(room.ask("nova-10", 0)) == "EAWR-NET-1547" && room.refused(room.ask("nova-11", 9)) == "EAWR-NET-1547" && !host.next_claim(), "Then the address waits");
    static_cast<void>(room.ask("nova-12")); require(room.notice().identity == "nova-12", "But it may still ask the host");
}
void claims_that_end() {
    ClaimRoom room; auto& host = *room.peers[0]; room.lose(3); host.allow_claims(true, 1, claim_list);
    auto& nova = room.ask("nova-1"); const auto first = room.notice();
    host.refuse_claim(first.number, SeatClaimRefusal::other_content);
    require(room.closed().reason == "EAWR-NET-1827" && room.refused(nova) == "EAWR-NET-1827", "The host's no names its reason");
    require(room.refused(room.ask("nova-2")) == "EAWR-NET-1547", "Its address waits a minute");
    host.accept_claim(first.number, 3); require(room.closed().reason == "EAWR-NET-1829" && host.roster_identity(3) == "lan-3", "A late answer changes nothing");
    ClaimRoom other; other.lose(3); other.peers[0]->allow_claims(true, 1, claim_list);
    static_cast<void>(other.ask("nova-3")); const auto second = other.notice(); other.people.clear();
    const auto end = other.closed();
    require(end.number == second.number && end.reason == "EAWR-NET-1829", "The host hears that the person left");
    require(other.refused(other.ask("nova-4")) == "EAWR-NET-1547", "Who withdraws waits too");
    ClaimRoom shut; shut.lose(3); shut.peers[0]->allow_claims(true, 1, claim_list);
    auto& late = shut.ask("nova-5"); static_cast<void>(shut.notice()); shut.peers[0]->allow_claims(false, 0, claim_list);
    require(shut.refused(late) == "EAWR-NET-1820" && shut.closed().reason == "EAWR-NET-1820", "Closing the door ends the open request");
    require(shut.peers[0]->link(1) == LinkState::open && shut.peers[1]->link(2) == LinkState::open, "None of it touches the match");
}
}
int main() {
    try {
        staging_capacity_roster(); pair_secret_source_failure(); staging_refill_and_join_race(); staging_freeze_departure_and_bootstrap();
        staged_mesh_repair_with_gap(); staged_two_human_room_repair(); staged_start_join_gate_and_departure_before_start(); staged_gap_freeze_after_departure_before_start();
        claimed_seat_of_a_started_room(); grant_that_nobody_uses(); two_people_claim_seats(); unused_grant_leaves_a_later_one(); claim_names_a_faction(); looks_at_a_started_room_have_a_limit(); claims_that_end();
        authenticated_repair(); close_unproved_repair(); repair_retry();
        join_endpoints(); resolved_loopback(); resolution_errors(); text_contracts(); open_probe_refusals(); stale_probe_echoes(); frames(); roundtrip(); link_measurement(); probe_under_backpressure(); crossing_probe_close(); mismatch(false); mismatch(true); lifecycle(); backpressure(); receive_capacity();
        unread_close(); host_lifecycle(); close_failed_join(); fixed_port_rehost(); slow_frame(); invalid_options();
        prefix({}, 1024 * 1024 + 2); prefix({}, 0); prefix({255}, 1); prefix({1, 'E'}, 2);
        prefix({7}, 1); prefix({8, 0, 0, 0, 0}, 5);
        std::cout << "TCP transport contracts passed\n"; return 0;
    } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; return 1; }
}
