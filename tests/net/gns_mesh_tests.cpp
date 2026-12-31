// N-peer GNS mesh (slice N2 of docs/net-online-npeer.md). One broker process owns an InProcessGnsRoom and relays the
// room's opaque signals over loopback UDP; every member is its own process with its own GNS identity and a real ICE
// data path. Test-only IPC carries room operations and signals, never game frames.

#include "../support/check.hpp"
#include "../support/result_require.hpp"
#include "eawr/net/gns_transport.hpp"
#include "eawr/net/tactical_adapter.hpp"
#include "eawr/net/desync_monitor.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "../../src/net/platform_socket.hpp"
#include "../../src/net/gns_deferred_signals.hpp"
#include "../../src/net/gns_room_signal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace eawr::net;
using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;
using Clock = std::chrono::steady_clock;

void expect(bool ok, const std::string& reason) {
    if (!ok) eawr::testing::require(ok, reason);
}
void deferred_signal_limits() {
    std::deque<GnsRoomSignal> pending;
    GnsRoomSignal noisy; noisy.from_slot = 1; noisy.from_identity = "noisy"; noisy.bytes = {1};
    for (std::size_t index = 0; index < max_deferred_signals_per_peer; ++index) {
        noisy.bytes = {static_cast<std::uint8_t>(index)};
        expect(retain_deferred_signal(pending, noisy), "A sender can use its own deferred request allowance");
    }
    GnsRoomSignal honest; honest.from_slot = 2; honest.from_identity = "honest"; honest.bytes = {2};
    expect(retain_deferred_signal(pending, honest), "A full sender quota cannot reject another sender's request");
    expect(!retain_deferred_signal(pending, noisy), "Only the overflowing sender is refused its next deferred request");
    expect(pending.back().from_slot == 2, "A refused sender cannot evict an honest pending request");
}
using eawr::testing::result_code_colon::require;

struct Udp {
    socket::Open binding{eawr::net::socket::udp_open("127.0.0.1", 0, false)};
    Udp() { expect(binding.handle != eawr::net::socket::invalid && binding.port != 0, "IPC UDP open"); }
    ~Udp() { eawr::net::socket::close(binding.handle); }
    bool send(std::uint16_t port, std::span<const std::uint8_t> bytes) const {
        return eawr::net::socket::udp_send(binding.handle, eawr::net::socket::ipv4_loopback, port, bytes);
    }
    std::optional<Bytes> poll() const {
        std::array<std::uint8_t, 64000> bytes{};
        const auto read = eawr::net::socket::udp_receive(binding.handle, bytes);
        if (read.status == eawr::net::socket::Status::pending) return {};
        expect(read.status == eawr::net::socket::Status::ready && read.from == eawr::net::socket::ipv4_loopback, "IPC receive");
        return Bytes(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(read.count));
    }
};
void put_text(Bytes& bytes, const std::string& value) {
    expect(value.size() < 128, "IPC string capacity"); bytes.push_back(static_cast<std::uint8_t>(value.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
}
std::string take_text(std::span<const std::uint8_t>& bytes) {
    expect(!bytes.empty() && bytes.front() < 128, "IPC string prefix");
    const auto size = bytes.front(); bytes = bytes.subspan(1); expect(bytes.size() >= size, "IPC string length");
    std::string value(reinterpret_cast<const char*>(bytes.data()), size); bytes = bytes.subspan(size); return value;
}
void put_u16(Bytes& bytes, std::uint16_t value) { bytes.push_back(static_cast<std::uint8_t>(value)); bytes.push_back(static_cast<std::uint8_t>(value >> 8)); }
std::uint16_t take_u16(std::span<const std::uint8_t>& bytes) {
    expect(bytes.size() >= 2, "IPC u16"); const auto value = static_cast<std::uint16_t>(bytes[0] | (bytes[1] << 8)); bytes = bytes.subspan(2); return value;
}
void put_u64(Bytes& bytes, std::uint64_t value) { for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8))); }
std::uint64_t take_u64(std::span<const std::uint8_t>& bytes) {
    expect(bytes.size() >= 8, "IPC u64"); std::uint64_t value{};
    for (unsigned i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(bytes[i]) << (i * 8);
    bytes = bytes.subspan(8); return value;
}

// IPC tags. child -> broker: attach, signal, room operation, barrier arrival, done. broker -> child: attach result,
// roster, forwarded signal, barrier release.
enum Tag : std::uint8_t { tag_attach = 0, tag_signal = 1, tag_operation = 2, tag_arrive = 3, tag_done = 4, tag_approve = 5,
    tag_attached = 10, tag_roster = 11, tag_forwarded = 12, tag_released = 13, tag_repaired = 14 };
enum Operation : std::uint8_t { op_leave = 0, op_release = 1, op_kick = 2, op_lock = 3, op_repair = 4, op_first_failure = 5, op_stale_probe = 6, op_probe_release = 7, op_drop = 8 };

void broker(std::size_t participants, std::size_t children, const std::string& drop_from, const std::string& drop_to, bool first_attempt_only) {
    Udp udp;
    InProcessGnsRoom room(static_cast<std::uint32_t>(participants));
    std::array<std::shared_ptr<GnsRoomEndpoint>, max_match_seats> endpoints;
    std::array<std::uint16_t, max_match_seats> ports{};
    std::array<std::string, max_match_seats> identities, approved;
    std::map<unsigned, std::set<PeerIndex>> arrivals;
    std::set<unsigned> released_stages;
    std::size_t finished = 0, forwarded_blobs = 0, dropped_blobs = 0;
    std::uint64_t last_revision = ~0ULL;
    std::set<PeerIndex> first_failures;
    bool unblocked = false, probe_injected = false, probe_released = false;
    std::optional<Bytes> original_request;
    std::deque<std::pair<PeerIndex, Bytes>> replacement_signals;
    auto next_push = Clock::now();
    std::cout << udp.binding.port << '\n' << std::flush;
    const auto deadline = Clock::now() + 150s;
    const auto filtered = [&](PeerIndex a, PeerIndex b) {
        return (!first_attempt_only || !probe_released) && !drop_from.empty() && ((identities[a] == drop_from && identities[b] == drop_to)
            || (identities[a] == drop_to && identities[b] == drop_from));
    };
    const auto push_roster = [&] {
        // The room is the source of truth; any attached endpoint can read it.
        for (PeerIndex slot = 0; slot < max_match_seats; ++slot) {
            if (!endpoints[slot]) continue;
            const auto view = endpoints[slot]->roster();
            Bytes wire{tag_roster}; put_u64(wire, view.revision); wire.push_back(static_cast<std::uint8_t>(view.capacity));
            wire.push_back(static_cast<std::uint8_t>(view.state));
            for (PeerIndex p = 0; p < view.capacity; ++p) {
                wire.push_back(static_cast<std::uint8_t>(view.slots[p].state)); put_text(wire, view.slots[p].identity);
            }
            for (PeerIndex p = 0; p < max_match_seats; ++p) if (ports[p]) udp.send(ports[p], wire);
            last_revision = view.revision;
            return;
        }
    };
    while (finished < children) {
        expect(Clock::now() < deadline, "Mesh broker deadline");
        while (auto packet = udp.poll()) {
            expect(packet->size() >= 2, "IPC envelope");
            const auto tag = (*packet)[0];
            const PeerIndex slot = (*packet)[1];
            expect(slot < max_match_seats, "IPC slot");
            std::span<const std::uint8_t> rest = std::span<const std::uint8_t>(*packet).subspan(2);
            if (tag == tag_attach) {
                const auto identity = take_text(rest); const auto port = take_u16(rest);
                // A joiner (not named peer*) waits for the host's yes: without it, it would take a seat that is empty before Start.
                const bool joiner = !identity.starts_with("peer");
                auto result = !joiner ? room.attach(slot, identity) : approved[slot] == identity ? room.hand_over(slot, identity)
                    : decltype(room.attach(slot, identity))::failure({});
                // A newcomer that repeats its request before the first answer arrived already has the seat.
                const bool repeated = !result && approved[slot] == identity && identities[slot] == identity && ports[slot] == port;
                Bytes reply{tag_attached, static_cast<std::uint8_t>(result || repeated ? 1 : 0)};
                if (result) { endpoints[slot] = std::move(result).value(); ports[slot] = port; identities[slot] = identity; }
                udp.send(port, reply);
                push_roster();
            } else if (tag == tag_approve) { // the host's yes to a claim: the seat goes to this identity once it attaches
                expect(slot == 0 && !rest.empty() && rest[0] < max_match_seats, "IPC approval");
                const PeerIndex target = rest[0]; rest = rest.subspan(1); approved[target] = take_text(rest);
            } else if (tag == tag_signal) {
                expect(rest.size() >= 2, "IPC signal");
                const PeerIndex to = rest[0]; rest = rest.subspan(1);
                if (!endpoints[slot] || to >= max_match_seats) continue;
                if (filtered(slot, to)) {
                    if (first_attempt_only) {
                        if (slot == 2 && to == 1 && !original_request) original_request = Bytes(rest.begin(), rest.end());
                        const auto candidate = decode_room_signal(rest);
                        const auto original = original_request ? decode_room_signal(*original_request) : std::nullopt;
                        if (unblocked && candidate && original && candidate->grant != original->grant) {
                            expect(replacement_signals.size() < 64, "Bounded replacement signalling hold");
                            replacement_signals.emplace_back(slot, Bytes(rest.begin(), rest.end()));
                        }
                    }
                    ++dropped_blobs; continue;
                }
                static_cast<void>(endpoints[slot]->send(to, rest));
            } else if (tag == tag_operation) {
                expect(rest.size() == 2 && endpoints[slot], "IPC operation");
                const auto op = rest[0]; const PeerIndex arg = rest[1];
                if (op == op_release) static_cast<void>(endpoints[slot]->release(arg));
                else if (op == op_kick) static_cast<void>(endpoints[slot]->kick(arg));
                else if (op == op_lock && arg != 0) static_cast<void>(endpoints[slot]->lock_roster(arg, endpoints[slot]->roster().revision));
                else if (op == op_lock) static_cast<void>(endpoints[slot]->lock());
                else if (op == op_leave) static_cast<void>(endpoints[slot]->leave());
                else if (op == op_drop) static_cast<void>(room.disconnect(slot));
                else if (op == op_first_failure) {
                    expect(first_attempt_only && filtered(slot, arg), "Only the blackholed pair reports its first failure");
                    first_failures.insert(slot);
                    if (first_failures.size() == 2) unblocked = true;
                } else if (op == op_stale_probe) {
                    expect(first_attempt_only && unblocked && slot == 1 && arg == 2 && original_request && !probe_injected,
                        "Superseded request replay follows the first failures and a new acceptor grant");
                    require(endpoints[2]->send(1, *original_request)); probe_injected = true;
                } else if (op == op_probe_release) {
                    expect(first_attempt_only && probe_injected && slot == 1 && arg == 2 && !probe_released,
                        "Current signals wait until the acceptor proves stale-request rejection");
                    probe_released = true;
                    for (const auto& [sender, bytes] : replacement_signals)
                        require(endpoints[sender]->send(sender == 1 ? 2U : 1U, bytes));
                    replacement_signals.clear();
                } else if (op == op_repair) {
                    const auto result = endpoints[slot]->repair_attachment(arg);
                    udp.send(ports[slot], Bytes{tag_repaired, static_cast<std::uint8_t>(arg), static_cast<std::uint8_t>(result && result.value())});
                }
                push_roster();
            } else if (tag == tag_arrive) {
                expect(rest.size() == 2, "IPC barrier");
                const unsigned stage = rest[0], need = rest[1];
                arrivals[stage].insert(slot);
                if (arrivals[stage].size() >= need && !released_stages.contains(stage)) {
                    released_stages.insert(stage);
                    for (const auto arrived : arrivals[stage]) udp.send(ports[arrived], Bytes{tag_released, static_cast<std::uint8_t>(stage)});
                }
            } else if (tag == tag_done) ++finished;
            else expect(false, "Unknown mesh IPC tag");
        }
        for (PeerIndex slot = 0; slot < max_match_seats; ++slot) {
            if (!endpoints[slot]) continue;
            for (unsigned i = 0; i < 64; ++i) {
                auto next = endpoints[slot]->poll();
                if (!next || !next.value()) break;
                const auto& item = *next.value();
                Bytes wire{tag_forwarded, static_cast<std::uint8_t>(item.from_slot)}; put_text(wire, item.from_identity);
                wire.insert(wire.end(), item.bytes.begin(), item.bytes.end());
                udp.send(ports[slot], wire); ++forwarded_blobs;
            }
        }
        if (Clock::now() >= next_push) { push_roster(); next_push = Clock::now() + 40ms; }
        std::this_thread::sleep_for(1ms);
    }
    static_cast<void>(last_revision);
    if (first_attempt_only) expect(unblocked && probe_injected && probe_released && dropped_blobs > 0, "First ICE attempt was blackholed at both ends before retry");
    std::cout << "Mesh broker forwarded " << forwarded_blobs << " signals, dropped " << dropped_blobs << '\n';
}

// A member's GnsRoomEndpoint over the broker. send runs on GNS threads; everything is under one mutex and no GNS call
// is ever made while holding it.
class ProxyRoom final : public GnsRoomEndpoint {
public:
    ProxyRoom(PeerIndex slot, std::string identity, std::uint16_t broker_port, std::chrono::seconds patience = 20s)
        : slot_(slot), identity_(std::move(identity)), broker_(broker_port) {
        const auto deadline = Clock::now() + patience;
        while (true) {
            Bytes wire{tag_attach, static_cast<std::uint8_t>(slot_)}; put_text(wire, identity_); put_u16(wire, udp_.binding.port);
            expect(udp_.send(broker_, wire), "IPC attach");
            const auto retry = Clock::now() + 200ms;
            while (Clock::now() < retry) {
                std::lock_guard guard(mutex_);
                drain();
                if (attach_result_) {
                    if (*attach_result_) return;
                    attach_result_.reset(); break;
                }
                std::this_thread::sleep_for(1ms);
            }
            expect(Clock::now() < deadline, "Room attach was refused for " + identity_);
        }
    }
    PeerIndex local_slot() const override { return slot_; }
    GnsRoomRoster roster() const override {
        std::lock_guard guard(mutex_); drain(); auto value = roster_;
        if (changed_roster_identity_) value.slots[1].identity += "-replacement";
        return value;
    }
    void change_roster_identity(bool changed) { std::lock_guard guard(mutex_); changed_roster_identity_ = changed; }
    eawr::core::Result<void> send(PeerIndex to, std::span<const std::uint8_t> blob) override {
        std::lock_guard guard(mutex_);
        if (outage_) return failure("EAWR-NET-1528", "Room connection is down");
        Bytes wire{tag_signal, static_cast<std::uint8_t>(slot_), static_cast<std::uint8_t>(to)};
        wire.insert(wire.end(), blob.begin(), blob.end());
        if (wire.size() > 60000 || !udp_.send(broker_, wire)) return failure("EAWR-NET-1761", "IPC signal send failed");
        last_signals_[to].assign(blob.begin(), blob.end());
        first_signals_.try_emplace(to, blob.begin(), blob.end());
        return eawr::core::Result<void>::success();
    }
    // Repeat a real opaque signal for the existing native connection. This
    // proves adapter dispatch and link stability; the SDK can discard the
    // already-consumed message IDs. It does not prove fresh ICE route updates
    // or WAN loss recovery. The loopback injection sends once, without retries.
    void repeat_signal(PeerIndex to) {
        Bytes signal;
        { std::lock_guard guard(mutex_); signal = last_signals_.at(to); }
        require(send(to, signal));
    }
    void repeat_first_signal(PeerIndex to) {
        Bytes first, latest;
        { std::lock_guard guard(mutex_); first = first_signals_.at(to); latest = last_signals_.at(to); }
        const auto old = decode_room_signal(first), current = decode_room_signal(latest);
        expect(old && current && old->grant != current->grant,
            "Replay is a captured native request from the superseded grant");
        require(send(to, first));
    }
    eawr::core::Result<std::optional<GnsRoomSignal>> poll() override {
        std::lock_guard guard(mutex_);
        drain();
        if (inbox_.empty()) return eawr::core::Result<std::optional<GnsRoomSignal>>::success({});
        auto value = std::move(inbox_.front()); inbox_.pop_front();
        return eawr::core::Result<std::optional<GnsRoomSignal>>::success(std::move(value));
    }
    std::optional<GnsTurnCredentials> turn_credentials() const override { std::lock_guard guard(mutex_); ++credential_reads_; return {}; }
    unsigned credential_reads() const { std::lock_guard guard(mutex_); return credential_reads_; }
    GnsRoomLease lease() const override { return {Clock::now() + 24h}; }
    eawr::core::Result<void> status() const override { return eawr::core::Result<void>::success(); }
    eawr::core::Result<void> leave() override { return operate(op_leave, 0); }
    eawr::core::Result<void> release(PeerIndex slot) override { return operate(op_release, slot); }
    eawr::core::Result<void> kick(PeerIndex slot) override { return operate(op_kick, slot); }
    eawr::core::Result<void> lock() override { return operate(op_lock, 0); }
    eawr::core::Result<bool> lock_roster(std::uint32_t active, std::uint64_t) override {
        if (roster().state == GnsRoomState::locked) return eawr::core::Result<bool>::success(true);
        require(operate(op_lock, active)); return eawr::core::Result<bool>::success(false);
    }
    // Host: accept a claim. The service moves the seat when that identity attaches.
    void approve(PeerIndex seat, const std::string& identity) {
        std::lock_guard guard(mutex_);
        Bytes wire{tag_approve, static_cast<std::uint8_t>(slot_), static_cast<std::uint8_t>(seat)}; put_text(wire, identity);
        expect(udp_.send(broker_, wire), "IPC approval");
    }
    void drop() { require(operate(op_drop, 0)); } // the service loses this member and holds its seat
    // This member's connection to the service is gone: no signals, no rosters, no reattachment.
    void outage(bool down) { std::lock_guard guard(mutex_); outage_ = down; }
    void first_failure(PeerIndex peer) { require(operate(op_first_failure, peer)); }
    void stale_probe() { require(operate(op_stale_probe, 2)); }
    void release_probe() { require(operate(op_probe_release, 2)); }
    bool refuse_repair{};
    // The code the room answers a refused reattachment with: 1791 by default; 1773 is what the relay says once its hold of a
    // lost seat has run out (the capability is cleared) and 1772 when the room is gone.
    std::string refuse_code{"EAWR-NET-1791"};
    std::chrono::milliseconds refresh_delay{};
    bool repair_requested() const { std::lock_guard guard(mutex_); return requested_epoch_ != 0; }
    eawr::core::Result<bool> repair_attachment(std::uint64_t epoch) override {
        std::lock_guard guard(mutex_); drain();
        if (outage_) return eawr::core::Result<bool>::success(false);
        if (refuse_repair) {
            eawr::core::Diagnostic diagnostic; diagnostic.code = refuse_code;
            diagnostic.message = "Alias Reattach refused by deployed server";
            return eawr::core::Result<bool>::failure(std::move(diagnostic));
        }
        if (repaired_epoch_ == epoch && Clock::now() >= refresh_ready_) return eawr::core::Result<bool>::success(true);
        if (requested_epoch_ != epoch) {
            requested_epoch_ = epoch; refresh_ready_ = Clock::now() + refresh_delay;
            udp_.send(broker_, Bytes{tag_operation, static_cast<std::uint8_t>(slot_), op_repair, static_cast<std::uint8_t>(epoch)});
        }
        return eawr::core::Result<bool>::success(false);
    }
    // Barrier: report arrival and keep the caller's pump running until the broker releases every participant.
    void arrive_at(unsigned stage, unsigned need) {
        std::lock_guard guard(mutex_);
        expect(udp_.send(broker_, Bytes{tag_arrive, static_cast<std::uint8_t>(slot_), static_cast<std::uint8_t>(stage), static_cast<std::uint8_t>(need)}), "IPC barrier");
    }
    bool barrier_released(unsigned stage) const { std::lock_guard guard(mutex_); drain(); return released_.contains(stage); }
    void finish() const {
        std::lock_guard guard(mutex_);
        udp_.send(broker_, Bytes{tag_done, static_cast<std::uint8_t>(slot_)});
    }
private:
    static eawr::core::Result<void> failure(const char* code, const char* message) {
        eawr::core::Diagnostic diagnostic; diagnostic.code = code; diagnostic.message = message;
        return eawr::core::Result<void>::failure(std::move(diagnostic));
    }
    eawr::core::Result<void> operate(Operation op, PeerIndex arg) {
        std::lock_guard guard(mutex_);
        if (!udp_.send(broker_, Bytes{tag_operation, static_cast<std::uint8_t>(slot_), op, static_cast<std::uint8_t>(arg)}))
            return failure("EAWR-NET-1761", "IPC operation send failed");
        return eawr::core::Result<void>::success();
    }
    void drain() const {
        while (auto packet = udp_.poll()) {
            std::span<const std::uint8_t> rest(*packet);
            expect(!rest.empty(), "IPC empty");
            const auto tag = rest.front(); rest = rest.subspan(1);
            if (outage_ && (tag == tag_roster || tag == tag_forwarded)) continue;
            if (tag == tag_repaired) { if (rest.size() == 2 && rest[1]) repaired_epoch_ = rest[0]; }
            else if (tag == tag_attached) { attach_result_ = rest.front() != 0; }
            else if (tag == tag_released) released_.insert(rest.front());
            else if (tag == tag_roster) {
                GnsRoomRoster value; value.revision = take_u64(rest);
                value.capacity = rest[0]; value.state = static_cast<GnsRoomState>(rest[1]); rest = rest.subspan(2);
                for (PeerIndex p = 0; p < value.capacity; ++p) {
                    value.slots[p].state = static_cast<GnsRoomSlotState>(rest[0]); rest = rest.subspan(1);
                    value.slots[p].identity = take_text(rest);
                }
                if (value.revision >= roster_.revision) roster_ = std::move(value);
            } else if (tag == tag_forwarded) {
                GnsRoomSignal item; item.from_slot = rest[0]; rest = rest.subspan(1);
                item.from_identity = take_text(rest); item.bytes.assign(rest.begin(), rest.end());
                if (inbox_.size() < 256) inbox_.push_back(std::move(item));
            } else expect(false, "Unknown mesh IPC reply");
        }
    }
    PeerIndex slot_;
    std::string identity_;
    std::uint16_t broker_;
    mutable std::mutex mutex_;
    mutable Udp udp_;
    mutable unsigned credential_reads_{};
    mutable GnsRoomRoster roster_;
    bool changed_roster_identity_{}, outage_{};
    mutable std::deque<GnsRoomSignal> inbox_;
    std::map<PeerIndex, Bytes> last_signals_, first_signals_;
    mutable std::optional<bool> attach_result_;
    mutable std::set<unsigned> released_;
    mutable std::uint64_t requested_epoch_{}, repaired_epoch_{};
    mutable Clock::time_point refresh_ready_{};
};

// Deterministic content so a frame proves its source, destination, position and bytes.
Bytes pattern(PeerIndex from, PeerIndex to, unsigned index, std::size_t size) {
    Bytes bytes(size);
    for (std::size_t i = 0; i < size; ++i)
        bytes[i] = static_cast<std::uint8_t>(from * 31U + to * 17U + index * 7U + i * 13U + (i >> 8));
    return bytes;
}
constexpr std::size_t big_frame = 1024 * 1024;
std::size_t small_size(unsigned index) { return index == 0 ? 0 : index * 23U; }

struct Options {
    PeerIndex slot{};
    unsigned seats{};
    std::string identity, build{"mesh-test-build"};
    std::uint16_t broker{};
    std::string scenario{"mesh"};
    unsigned participants{};
    // Assertions on what this member must observe.
    int want_left_code{-1};
    int want_refused_seat{-1}, want_refused_other{-1};
    int want_vacated{-1};
    bool pair_timeout_short{};
    unsigned grace{}; // seconds; 0 keeps the default repair and entry limit
};

class Member {
public:
    explicit Member(Options options) : options_(std::move(options)) {
        const bool joining = options_.scenario.starts_with("handover") && !options_.identity.starts_with("peer");
        room_ = std::make_shared<ProxyRoom>(options_.slot, options_.identity, options_.broker, joining ? 120s : 20s);
        GnsOptions& config = config_;
        config.build_identity = options_.build; config.peers = options_.seats;
        config.keepalive = 100ms; config.timeout = 8s;
        config.pair_timeout = options_.pair_timeout_short ? 5s : options_.scenario == "repair_lower" ? 20s : 25s;
        if (options_.grace) config.repair_grace = std::chrono::seconds(options_.grace);
        if (options_.scenario.starts_with("handover"))
            log_generation_ = GnsTransport::set_log_sink([slot = options_.slot](std::string_view line) {
                if (line.find("event=gns-stats") == std::string_view::npos && line.find("event=gns-quality") == std::string_view::npos)
                    std::cout << "TRACE slot=" << slot << ' ' << line << std::endl;
            });
        if (joining) return; // enter() makes the transport
        if (options_.scenario == "lobby_retry" && options_.slot == 1) {
            log_generation_ = GnsTransport::set_log_sink([this](std::string_view line) {
                if (line.find("ignored superseded room signal") == std::string_view::npos) return;
                ++stale_rejections_;
                if (transport_ && !transport_->room_locked() && transport_->link(2) == LinkState::connecting
                    && transport_->edge_identity(2) == 0) rejected_while_connecting_ = true;
            });
        }
        if (options_.scenario == "bulk" && options_.slot == 0)
            log_generation_ = GnsTransport::set_log_sink([this](std::string_view line) {
                if (line.find("cannot queue any more messages") != std::string_view::npos) ++send_buffer_full_;
            });
        transport_ = require(options_.slot == 0 ? GnsTransport::host_room(room_, config) : GnsTransport::join_room(room_, config));
        expect(transport_->mesh() && transport_->self() == options_.slot && transport_->peer_count() == options_.seats, "Mesh shape");
    }
    ~Member() { GnsTransport::clear_log_sink(log_generation_); }
    // The newcomer's transport, made once the service has moved the seat. Called again it is a restarted client: a new attempt.
    void enter() {
        transport_.reset(); events_.clear();
        const auto deadline = Clock::now() + 20s;
        while (room_->roster().state != GnsRoomState::locked || room_->roster().slots[options_.slot].identity != options_.identity) {
            expect(Clock::now() < deadline, "The newcomer sees its seat"); std::this_thread::sleep_for(1ms);
        }
        const auto joined = GnsTransport::join_room(room_, config_);
        expect(!joined && joined.error().code == "EAWR-NET-1760", "A locked room is not joined like an open one");
        transport_ = require(GnsTransport::enter_room(room_, config_));
    }
    Bytes next_from(PeerIndex peer, const char* what) {
        until([&] { return !received_[peer].empty(); }, 60s, what);
        auto frame = std::move(received_[peer].front()); received_[peer].erase(received_[peer].begin()); return frame;
    }
    // Pump the mesh once; returns whether anything useful happened. Frames are filed by sender.
    void pump() {
        if (!transport_) { std::this_thread::sleep_for(1ms); return; }
        while (auto frame = transport_->poll()) received_[frame->from].push_back(std::move(frame->frame));
        while (auto event = transport_->take_event()) {
            events_.push_back(*event);
            if (options_.scenario == "lobby_retry" && event->kind == GnsMeshEventKind::pair_failed && event->code == 1762
                && first_failures_.insert(event->seat).second) {
                first_failure_credentials_ = room_->credential_reads();
                room_->first_failure(event->seat);
            }
            std::cout << "EVENT slot=" << options_.slot << " kind=" << static_cast<unsigned>(event->kind) << " seat=" << event->seat
                << " other=" << event->other << " code=" << event->code << std::endl;
        }
        if (options_.scenario == "lobby_retry" && options_.slot == 1 && first_failures_.contains(2)) {
            if (!stale_probe_requested_ && transport_->link(2) == LinkState::connecting
                && transport_->pair(2).phase == GnsPairPhase::absent) {
                expect(transport_->edge_identity(2) == 0 && !transport_->room_locked(), "Replay runs while N+1 is still connecting");
                stale_probe_requested_ = true; probe_requested_at_ = Clock::now(); room_->stale_probe();
            }
            if (stale_probe_requested_ && !stale_probe_released_) {
                expect(rejected_while_connecting_ || Clock::now() < probe_requested_at_ + 2s,
                    "Superseded signal was not rejected while replacement was connecting");
                if (rejected_while_connecting_) {
                    std::cout << "STALE-REQUEST rejected while replacement connecting, generation=0" << std::endl;
                    stale_probe_released_ = true; room_->release_probe();
                }
            }
        }
        flush_sends();
        std::this_thread::sleep_for(1ms);
    }
    bool seen(GnsMeshEventKind kind, int seat = -1, int other = -1, int code = -1) const {
        return std::any_of(events_.begin(), events_.end(), [&](const GnsMeshEvent& e) {
            return e.kind == kind && (seat < 0 || static_cast<int>(e.seat) == seat)
                && (other < 0 || static_cast<int>(e.other) == other) && (code < 0 || static_cast<int>(e.code) == code);
        });
    }
    template<class F> void until(F predicate, std::chrono::seconds timeout, const char* what) {
        const auto deadline = Clock::now() + timeout;
        while (!predicate()) {
            expect(Clock::now() < deadline, std::string("Mesh deadline: ") + what + " (slot " + std::to_string(options_.slot) + ")");
            pump();
        }
    }
    void barrier(unsigned stage, unsigned need) {
        room_->arrive_at(stage, need);
        until([&] { return room_->barrier_released(stage); }, 60s, "barrier");
    }
    void queue_to(PeerIndex to, Bytes frame) { pending_[to].push_back(std::move(frame)); }
    void flush_sends() {
        for (auto& [to, frames] : pending_) {
            while (!frames.empty()) {
                const auto sent = transport_->send(to, frames.front());
                if (!sent) {
                    // Backpressure is retryable; anything else is a failed pair.
                    expect(sent.error().code == "EAWR-NET-1505", "Mesh send failed: " + sent.error().code + " " + sent.error().message);
                    break;
                }
                frames.pop_front();
            }
        }
    }
    bool sends_flushed() const {
        return std::all_of(pending_.begin(), pending_.end(), [](const auto& entry) { return entry.second.empty(); });
    }

    // Wait for the whole mesh. The host Locks the room once the formation reports it complete.
    void form(std::chrono::seconds timeout) {
        until([&] {
            if (options_.slot == 0 && transport_->mesh_complete() && !locked_) {
                if (options_.scenario != "lobby_retry") require(transport_->lock_room());
                locked_ = true;
            }
            if (options_.slot == 0) return locked_;
            return transport_->mesh_complete();
        }, timeout, "complete mesh");
        expect(transport_->mesh_complete((1U << options_.seats) - 1U), "the explicit agreed roster verifies every real native pair");
        if (options_.seats > 2) expect(!transport_->mesh_complete(3), "a connected but unadmitted extra member prevents Start");
        room_->change_roster_identity(true);
        expect(!transport_->mesh_complete((1U << options_.seats) - 1U), "a same-index replacement cannot reuse the previous native pair's readiness");
        room_->change_roster_identity(false);
        for (PeerIndex p = 0; p < options_.seats; ++p) if (p != options_.slot)
            expect(transport_->link(p) == LinkState::open, "Every pair is open once the mesh is complete");
    }
    // Every seat in `peers` sends small frames to every other one, plus a 1 MiB frame around the ring.
    void exchange(const std::vector<PeerIndex>& peers, unsigned round) {
        for (const auto to : peers) {
            if (to == options_.slot) continue;
            for (unsigned i = 0; i < 10; ++i) queue_to(to, pattern(options_.slot, to, round * 100 + i, small_size(i)));
            if (round == 0 && ring_next(peers) == to) queue_to(to, pattern(options_.slot, to, 99, big_frame));
            queue_to(to, Bytes{0xEE, static_cast<std::uint8_t>(round)});
        }
        until([&] {
            if (!sends_flushed()) return false;
            for (const auto from : peers) {
                if (from == options_.slot) continue;
                const auto& got = received_[from];
                if (got.empty() || got.back() != Bytes{0xEE, static_cast<std::uint8_t>(round)}) return false;
            }
            return true;
        }, 90s, "frame exchange");
        for (const auto from : peers) {
            if (from == options_.slot) continue;
            auto& got = received_[from];
            const bool big = round == 0 && ring_next(peers, from) == options_.slot;
            expect(got.size() == 10U + (big ? 1U : 0U) + 1U, "Frame count from seat " + std::to_string(from));
            std::size_t at = 0;
            for (unsigned i = 0; i < 10; ++i, ++at)
                expect(got[at] == pattern(from, options_.slot, round * 100 + i, small_size(i)), "Ordered whole frame " + std::to_string(i) + " from seat " + std::to_string(from));
            if (big) expect(got[at++] == pattern(from, options_.slot, 99, big_frame), "1 MiB ordered tail from seat " + std::to_string(from));
            expect(got[at] == Bytes{0xEE, static_cast<std::uint8_t>(round)}, "Round marker");
            got.clear();
        }
    }
    // #10108: more than the pair's 2 MB native send buffer, queued in one burst. The transport keeps what the buffer refuses and
    // sends it later: every frame arrives, in order, and the link stays open.
    void bulk() {
        constexpr unsigned frames = 56;
        constexpr std::size_t size = 64 * 1024;
        if (options_.slot == 0) {
            for (unsigned i = 0; i < frames; ++i) require(transport_->send(1, pattern(0, 1, i, size)));
        } else {
            until([&] { return received_[0].size() >= frames; }, 90s, "bulk delivery");
            expect(received_[0].size() == frames, "Bulk frame count");
            for (unsigned i = 0; i < frames; ++i) expect(received_[0][i] == pattern(0, 1, i, size), "Ordered bulk frame " + std::to_string(i));
        }
        barrier(30, 2);
        expect(transport_->link(options_.slot == 0 ? 1U : 0U) == LinkState::open, "The bulk pair stays open");
        if (options_.slot == 0) expect(send_buffer_full_ != 0, "The burst filled the native send buffer");
        barrier(31, 2);
    }
    PeerIndex ring_next(const std::vector<PeerIndex>& peers, PeerIndex of = ~0U) const {
        if (of == ~0U) of = options_.slot;
        const auto it = std::find(peers.begin(), peers.end(), of);
        return it == peers.end() || std::next(it) == peers.end() ? peers.front() : *std::next(it);
    }
    void report() const {
        for (PeerIndex p = 0; p < options_.seats; ++p) {
            if (p == options_.slot) continue;
            const auto counts = transport_->signal_counts(p);
            std::cout << "SIGNALS slot=" << options_.slot << " remote=" << p << " sent_blobs=" << counts.sent_blobs
                << " sent_bytes=" << counts.sent_bytes << " received_blobs=" << counts.received_blobs
                << " received_bytes=" << counts.received_bytes << '\n';
        }
    }
    void leave_gracefully() {
        transport_->close();
        until([&] { return transport_->closed(); }, 20s, "graceful close");
    }
    GnsTransport& transport() { return *transport_; }
    ProxyRoom& room() { return *room_; }
    bool credentials_reread_after_failure() const {
        return first_failure_credentials_ && room_->credential_reads() > *first_failure_credentials_;
    }
    bool rejected_while_connecting() const { return rejected_while_connecting_; }
    std::size_t stale_rejections() const { return stale_rejections_; }
    const Options& options() const { return options_; }
    const std::vector<GnsMeshEvent>& events() const { return events_; }
private:
    Options options_;
    GnsOptions config_;
    std::shared_ptr<ProxyRoom> room_;
    std::unique_ptr<GnsTransport> transport_;
    std::map<PeerIndex, std::vector<Bytes>> received_;
    std::map<PeerIndex, std::deque<Bytes>> pending_;
    std::vector<GnsMeshEvent> events_;
    std::set<PeerIndex> first_failures_;
    std::optional<unsigned> first_failure_credentials_;
    std::uint64_t log_generation_{};
    std::size_t stale_rejections_{};
    std::atomic<std::size_t> send_buffer_full_{}; // #10108 bulk: GNS refused a send for the buffer's sake
    bool rejected_while_connecting_{}, stale_probe_requested_{}, stale_probe_released_{};
    Clock::time_point probe_requested_at_{};
    bool locked_{};
};

// The same agreed row on every seat: K(self, p) is K(p, self).
TcpRejoinAuth pair_credentials(unsigned seats, PeerIndex self) {
    TcpRejoinAuth auth; auth.epoch = 1; auth.match_identity.fill(17);
    for (PeerIndex p = 0; p < seats; ++p) {
        RejoinNonce key{};
        if (p != self) key.fill(static_cast<std::uint8_t>(1 + std::min(p, self) * 9 + std::max(p, self)));
        auth.seat_tokens.push_back(key);
    }
    return auth;
}
// Real simulation outside the GNS I/O code. Four child processes use different
// worker counts; the launcher compares final hashes as well as each result.
void repair_battle(Member& member, bool refuse_refresh, bool wrong_key = false, bool returning = false) {
    const auto& config = member.options();
    const bool maintenance = config.scenario == "maintenance";
    namespace tactical = eawr::sim::tactical;
    const std::size_t workers = std::size_t{1} << (config.slot % 4);
    eawr::platform::ThreadWorkerAdapter executor(workers);
    tactical::TacticalSetup initial;
    initial.seed = 1790; initial.departure_policy.emplace();
    std::vector<tactical::SeatBinding> roster;
    for (unsigned p = 0; p < config.seats; ++p) {
        const auto id = p + 1;
        initial.players.push_back({id, id, id, tactical::player_flag_commandable});
        initial.departure_policy->humans.push_back(id);
        roster.push_back({eawr::sim::SeatId{id}, id, true, false});
        tactical::UnitState unit; unit.entity_id = id; unit.type_id = 1; unit.owner = id;
        unit.rotation = eawr::sim::math::identity_quat(); initial.units.push_back(unit);
    }
    auto auth = pair_credentials(config.seats, config.slot);
    if (wrong_key && config.slot == 1) auth.seat_tokens[0][0] ^= 1;
    const bool late_arm = config.scenario == "repair_late_arm";
    const bool lower_first = config.scenario == "repair_lower";
    // #4021: the pair (4,5) goes silent, is repaired, and 36 s later the pair (1,5) goes silent. Every seat arms its
    // repair at each incident's own epoch, as the viewer does. The refused variant makes seat 5 unable to take a fresh
    // attachment the second time: only that seat may leave, with the typed departure, and the match goes on.
    // repair_twice_late: seat 1, the acceptor of the second pair, arms the second incident 3 s after seat 5 has dialled
    // with the new epoch's material, so its first request meets the previous epoch's (the order is not up to the arms).
    // repair_gave_up: seat 1 gives up on the pair (1,2) before its dial arrives; the late request must not revive it.
    const bool twice_refused = config.scenario == "repair_twice_refused";
    const bool twice_late = config.scenario == "repair_twice_late";
    // Hot join PR E (G4). repair_attempt_twice: the same two drops as repair_twice, but the match keeps ONE epoch (the pair proof
    // needs both ends to hold the same one) and every seat begins a new repair attempt for each drop, as a galactic match over the
    // relay does: a second drop in the same match meets a fresh room attachment, not the first drop's used-up stretch.
    // repair_hold_expired: the relay no longer holds the returner's seat, so its reattachment is refused with 1773; the returner
    // can tell why and the others carry on without it.
    const bool attempts = config.scenario == "repair_attempt_twice";
    const bool hold_expired = config.scenario == "repair_hold_expired";
    const bool gave_up = config.scenario == "repair_gave_up";
    const bool twice = config.scenario == "repair_twice" || twice_refused || twice_late || attempts;
    const bool incident_arming = late_arm || lower_first || twice || gave_up;
    const PeerIndex first = twice ? 4U : (late_arm || gave_up) ? 1U : 0U, second = twice ? 5U : (late_arm || gave_up) ? 2U : 1U;
    const std::uint64_t final_ticks = twice ? 1500 : 90;
    constexpr std::uint64_t second_cut_tick = 20 + 36 * 30;
    bool armed = false, cut_again = false;
    std::uint64_t armed_epoch = 0;
    if (!incident_arming && !maintenance) { require(member.transport().repair_closed_links(auth)); armed = true; }
    if (lower_first && config.slot == 1) member.room().refresh_delay = 8s;
    member.room().refuse_repair = refuse_refresh;
    if (hold_expired) member.room().refuse_code = "EAWR-NET-1773";
    SessionOptions options; options.final_tick_count = final_ticks; options.completeness_timeout_ms = 60'000;
    MeshIncidentOptions mesh; mesh.repair_grace = 30s;
    mesh.relay_failed = [&](PeerIndex p) { return member.transport().pair(p).relay_failed; };
    options.mesh = mesh;
    DesyncOptions monitor_options; monitor_options.exchange_every = 10;
    DesyncMonitor monitor(member.transport(), monitor_options);
    auto session = require(TacticalLockstepSession::create(initial, {}, member.transport(), executor, roster, options, &monitor));
    const auto deadline = Clock::now() + (twice ? 240s : 100s);
    // The repair trace and the incident transitions go to the output, so a failure shows which incident went wrong.
    struct SinkGuard { ~SinkGuard() { GnsTransport::set_log_sink({}); } } sink_guard;
    const auto trace_slot = config.slot;
    GnsTransport::set_log_sink([trace_slot](std::string_view line) { std::cout << "TRACE slot=" << trace_slot << ' ' << line << std::endl; });
    bool trace_running = false;
    const auto trace_started = Clock::now();
    bool cut = false, guest_command_accepted = false, armed_attempt = false; std::string failure;
    unsigned attempt_count = 0;
    std::optional<Clock::time_point> incident_seen, second_incident_seen;
    bool gave_up_done = false;
    const auto arm_delay = late_arm && config.slot == first ? 3s : lower_first && config.slot == second ? 12s : 0s;
    while (session.simulation().completed_tick() < final_ticks || !monitor.agreed_end()) {
        expect(Clock::now() < deadline, "Repair battle deadline");
        const auto now = Clock::now();
        const auto tick = session.simulation().completed_tick();
        if (twice && session.mesh_running() != trace_running) {
            trace_running = session.mesh_running();
            std::cout << "MESH slot=" << config.slot << " t=" << std::chrono::duration_cast<std::chrono::milliseconds>(now - trace_started).count()
                << "ms tick=" << tick << " running=" << trace_running << " incident=" << session.mesh_incident_id()
                << " departures=" << session.departure_outcomes().size() << std::endl;
        }
        if (!cut && tick >= 20) {
            cut = true;
            if (maintenance) {
                for (PeerIndex peer = 0; peer < config.seats; ++peer)
                    if (peer != config.slot) member.room().repeat_signal(peer);
                if (config.slot == 1) {
                    const auto key = require(session.submit({{2}, tactical::StopPayload{}}));
                    expect(key.tick == 23, "The legal guest command keeps its agreed future input tick");
                }
            } else {
                // Exercise both closure directions; the other endpoint may still read open.
                const PeerIndex cutting = lower_first ? first : second;
                if (config.slot == cutting) {
                    if (returning) require(member.transport().restart_links(auth));
                    else require(member.transport().interrupt_peer(lower_first ? second : first));
                }
            }
        }
        if (twice && cut && !cut_again && tick >= second_cut_tick) {
            cut_again = true;
            if (config.slot == 1) require(member.transport().interrupt_peer(5));
            if (twice_refused && config.slot == 5) member.room().refuse_repair = true;
        }
        if (twice && session.mesh_running() && armed_epoch != session.mesh_incident_id()) {
            const bool delayed = twice_late && config.slot == 1 && armed_epoch != 0;
            if (delayed && !second_incident_seen) second_incident_seen = now;
            if (!delayed || now - *second_incident_seen >= 3s) {
                armed_epoch = session.mesh_incident_id();
                if (attempts && armed_attempt) {
                    // The credentials (and so the epoch) stay: a new attempt is a fresh stretch and a fresh room attachment.
                    require(member.transport().begin_repair_attempt());
                    ++attempt_count;
                } else {
                    auth.epoch = attempts ? 1 : armed_epoch;
                    require(member.transport().repair_closed_links(auth));
                    armed_attempt = true;
                }
            }
        }
        if (maintenance && !armed && tick >= 40) {
            require(member.transport().repair_closed_links(auth)); armed = true;
            for (PeerIndex peer = 0; peer < config.seats; ++peer)
                if (peer != config.slot) member.room().repeat_signal(peer);
        }
        const auto stamp = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
        const auto pumped = session.pump(stamp);
        if (!pumped) {
            failure = pumped.error().code;
            std::cerr << "PUMP slot=" << config.slot << " code=" << failure << " detail=" << pumped.error().message << std::endl;
            break;
        }
        if (maintenance) {
            const auto snapshot = session.simulation().snapshot();
            guest_command_accepted = guest_command_accepted || std::any_of(snapshot->events().begin(), snapshot->events().end(),
                [](const auto& event) { return event.kind == tactical::EventKind::order_accepted && event.player == 2 && event.tick == 23; });
        }
        if (incident_arming && session.mesh_running() && !armed) {
            if (!incident_seen) incident_seen = Clock::now();
            if (Clock::now() - *incident_seen >= arm_delay) {
                auth.epoch = attempts ? 1 : session.mesh_incident_id();
                require(member.transport().repair_closed_links(auth)); armed = true;
            }
        }
        if (gave_up && config.slot == 1 && armed) {
            // After the arm (which starts the epoch with no pair given up): the session gives up on the pair, then the
            // dialer's request arrives.
            if (!gave_up_done) {
                gave_up_done = true;
                member.transport().fail_repair(2, 1794);
            }
            expect(member.transport().pair(2).phase != GnsPairPhase::open, "A pair given up on is not revived by a late request");
        }
        std::this_thread::sleep_for(1ms);
    }
    if (gave_up) {
        // Seat 1 gave up on the pair: either end of it may be the one the agreed departure removes, nobody else may fail.
        if (config.slot == 1 || config.slot == 2) {
            if (!failure.empty()) expect(failure == mesh_errors::left, "A seat of the abandoned pair leaves with the typed departure");
        } else {
            expect(failure.empty(), "Repair survivor did not fail: " + failure);
            expect(!session.departure_outcomes().empty(), "The abandoned pair ends with an agreed departure");
        }
        if (failure.empty()) {
            std::cout << "BATTLE refresh_refused=0 slot=" << config.slot << " workers=" << workers
                << " hash=" << session.simulation().state_sha256() << std::endl;
        }
        member.barrier(9, config.participants);
        return;
    }
    const bool failure_expected = refuse_refresh || wrong_key || twice_refused;
    if (attempts) expect(attempt_count >= 1, "The second drop began a new repair attempt of the armed epoch");
    if (failure_expected && config.slot == (twice_refused ? 5U : 1U)) {
        expect(failure == mesh_errors::left, "Unrepairable alias gets the agreed typed departure");
        if (refuse_refresh) expect(member.transport().repair_refusal() == (hold_expired ? 1773U : 1791U),
            "The returner can tell why the room refused its reattachment");
    } else {
        expect(failure.empty(), "Repair survivor did not fail: " + failure);
        if (failure_expected) expect(session.departure_outcomes().size() == 1, "Failed fresh pairing selects exactly one agreed departure");
        else {
            expect(session.departure_outcomes().empty(), "Successful repair removes nobody");
            for (PeerIndex peer = 0; peer < config.seats; ++peer) {
                if (peer == config.slot) continue;
                const bool repaired = !maintenance && (returning ? (peer == 1 || config.slot == 1)
                    : ((config.slot == first && peer == second) || (config.slot == second && peer == first)
                        || (twice && ((config.slot == 1 && peer == 5) || (config.slot == 5 && peer == 1)))));
                expect(member.transport().edge_identity(peer) == (repaired ? 2U : 1U), "Only the proved replacement increments its pair generation");
            }
            for (const auto& event : member.events()) expect(event.code != 1793, "Asymmetric repair never exhausts its grace");
            if (maintenance) {
                expect(guest_command_accepted, "Both peers execute the guest's legal command at its agreed tick");
                expect(!member.room().repair_requested(), "Live signalling never refreshes a repair attachment");
            }
        }
        std::cout << "BATTLE refresh_refused=" << refuse_refresh << " slot=" << config.slot << " workers=" << workers
            << " hash=" << session.simulation().state_sha256() << std::endl;
    }
    member.barrier(9, config.participants);
}

// ---- hot join C1: a new person takes a seat of the started match ----
// The test frames stand in for the match's own messages (PR C3): 0xC1 carries the host's handover to a member, 0xC2 the keys to
// the newcomer. Neither is part of the transport.
struct Joiner { std::string identity; std::uint64_t epoch; std::uint8_t salt; };
Bytes handover_frame(const GnsSeatHandover& handover) {
    Bytes frame{0xC1, static_cast<std::uint8_t>(handover.seat)}; put_u64(frame, handover.epoch);
    frame.insert(frame.end(), handover.pair_key.begin(), handover.pair_key.end()); put_text(frame, handover.identity);
    return frame;
}
GnsSeatHandover read_handover(const Bytes& frame) {
    expect(frame.size() > 42 && frame[0] == 0xC1, "Handover frame");
    GnsSeatHandover value; value.seat = frame[1];
    std::span<const std::uint8_t> rest = std::span<const std::uint8_t>(frame).subspan(2);
    value.epoch = take_u64(rest); std::copy_n(rest.begin(), 32, value.pair_key.begin()); rest = rest.subspan(32);
    value.identity = take_text(rest); return value;
}
// The host makes the newcomer's keys: one per pair.
RejoinNonce joiner_key(const Joiner& joiner, PeerIndex peer) {
    RejoinNonce key{}; key.fill(static_cast<std::uint8_t>(joiner.salt + peer)); return key;
}
// What the host tells the newcomer: the match's epoch, the epoch of its pairs, the match, a key per pair, and who the host has on
// each seat (empty: nobody).
Bytes entry_frame(const TcpRejoinAuth& match, const Joiner& joiner, PeerIndex seat, const std::vector<std::string>& names) {
    Bytes frame{0xC2}; put_u64(frame, match.epoch); put_u64(frame, joiner.epoch);
    frame.insert(frame.end(), match.match_identity.begin(), match.match_identity.end());
    for (PeerIndex p = 0; p < names.size(); ++p) {
        const auto key = p == seat ? RejoinNonce{} : joiner_key(joiner, p); frame.insert(frame.end(), key.begin(), key.end());
        put_text(frame, names[p]);
    }
    return frame;
}
struct Entry { TcpRejoinAuth keys; std::uint64_t pair_epoch{}; std::vector<std::string> names; };
Entry read_entry(const Bytes& frame) {
    expect(frame.size() > 49 && frame[0] == 0xC2, "Key frame");
    std::span<const std::uint8_t> rest = std::span<const std::uint8_t>(frame).subspan(1);
    Entry entry; entry.keys.epoch = take_u64(rest); entry.pair_epoch = take_u64(rest);
    std::copy_n(rest.begin(), 32, entry.keys.match_identity.begin()); rest = rest.subspan(32);
    while (!rest.empty()) {
        expect(rest.size() > 32, "Key frame seat");
        RejoinNonce key{}; std::copy_n(rest.begin(), 32, key.begin()); rest = rest.subspan(32);
        entry.keys.seat_tokens.push_back(key); entry.names.push_back(take_text(rest));
    }
    return entry;
}
void handover_battle(Member& member) {
    const auto& config = member.options();
    const auto& scenario = config.scenario;
    const PeerIndex self = config.slot;
    const auto is = [&](const char* name) { return scenario == std::string("handover_") + name; };
    const bool vacant = is("vacant");               // the seat was empty at Start
    const PeerIndex seat = vacant ? 3U : 2U;
    const bool newcomer = config.identity.starts_with("new") || config.identity == "mallory";
    const bool stranger = is("other_identity"), silent = is("silent"), late = is("late"), twice = is("keyless_twice");
    const bool host_gone = is("host_gone"); // the relay loses the host just after the newcomer came in
    const bool no_entry = stranger || silent || late || host_gone;
    const bool relay_first = is("relay_first") || silent;
    const Joiner first{"new-a", 7, 100}, second{"new-b", 9, 150};
    std::vector<PeerIndex> originals, everyone;
    for (PeerIndex p = 0; p < config.seats; ++p) { everyone.push_back(p); if (p != seat) originals.push_back(p); }

    if (newcomer) {
        const Joiner& me = config.identity == second.identity ? second : first;
        if (late) member.barrier(45, 2); // dial only after the host's acceptance ran out: the transport is made on first use
        member.enter();
        auto& entered = member.transport();
        expect(entered.room_locked() && entered.self() == seat, "The newcomer enters a locked room");
        if (host_gone) { // not one poll before the relay shows the host as away
            member.room().arrive_at(45, 2);
            const auto deadline = Clock::now() + 30s;
            while (member.room().roster().slots[0].state == GnsRoomSlotState::attached) {
                expect(Clock::now() < deadline, "The relay loses the host"); std::this_thread::sleep_for(1ms);
            }
        }
        if (no_entry) {
            member.until([&] { return member.seen(GnsMeshEventKind::pair_failed, 0); }, 40s, "refused entry ends");
            expect(member.seen(GnsMeshEventKind::pair_failed, 0, -1, 1793), "An entry the host did not announce ends at the time limit");
            for (const auto p : originals) expect(entered.link(p) != LinkState::open && entered.edge_identity(p) == 0, "Nobody lets the newcomer in");
            member.barrier(44, 4); return;
        }
        member.until([&] { return entered.link(0) == LinkState::open; }, 30s, "the newcomer's host link");
        for (const auto p : originals) if (p != 0) expect(entered.link(p) != LinkState::open, "Without keys only the host link opens");
        if (twice) {
            member.barrier(46, 2);
            member.enter(); // the same person, a new keyless attempt
            auto& again = member.transport();
            member.until([&] { return again.link(0) == LinkState::open || member.seen(GnsMeshEventKind::pair_failed, 0); }, 40s, "second keyless attempt");
            member.until([&] { return again.link(0) != LinkState::open; }, 40s, "second keyless attempt ends");
            member.barrier(44, 4); return;
        }
        auto [keys, pair_epoch, names] = read_entry(member.next_from(0, "keys from the host"));
        if (is("bad_key")) keys.seat_tokens[1][0] ^= 1;
        expect(!entered.repair_closed_links(keys), "A newcomer arms its keys through enter_match only");
        expect(!entered.enter_match(keys, keys.epoch, names), "The newcomer's pairs need an epoch of their own");
        auto wrong = names; wrong.pop_back();
        expect(!entered.enter_match(keys, pair_epoch, wrong), "The host names every seat");
        wrong = names; wrong[0] = "another-host";
        expect(!entered.enter_match(keys, pair_epoch, wrong), "The host's list names the host this link leads to");
        wrong = names; wrong[seat] = "somebody-else";
        expect(!entered.enter_match(keys, pair_epoch, wrong), "The host's list names this newcomer on its own seat");
        wrong = names; wrong[1] = names[seat];
        expect(!entered.enter_match(keys, pair_epoch, wrong), "Nobody has two seats");
        require(entered.enter_match(keys, pair_epoch, names)); require(entered.enter_match(keys, pair_epoch, names));
        expect(!entered.enter_match(keys, pair_epoch + 1, names), "A newcomer enters once");
        wrong = names; wrong[1] = "somebody-else";
        expect(!entered.enter_match(keys, pair_epoch, wrong), "The host's list does not change afterwards");
        expect(entered.link(0) == LinkState::open && entered.edge_identity(0) == 1, "Arming the keys keeps the host link");
        if (is("bad_key")) {
            member.until([&] { return member.seen(GnsMeshEventKind::pair_failed, 1) && entered.link(3) == LinkState::open; }, 50s, "only the pair with the wrong key fails");
            member.barrier(43, 4);
            member.exchange({0, 2, 3}, 1);
            expect(entered.edge_identity(1) == 0, "A wrong key never opens a pair");
            member.barrier(44, 4); return;
        }
        member.until([&] { return std::all_of(originals.begin(), originals.end(), [&](PeerIndex p) { return entered.link(p) == LinkState::open; }); },
            60s, "the newcomer reaches everybody");
        member.barrier(43 + (me.epoch == second.epoch ? 20 : 0), 4);
        member.exchange(everyone, 1);
        if (is("again") && me.epoch == first.epoch) { // this person leaves again
            member.barrier(47, 4); entered.cancel(); require(member.room().leave()); return;
        }
        // The next epoch of the match and a lost pair afterwards: both ends go on with the new key.
        keys.epoch = 2; require(entered.repair_closed_links(keys));
        member.barrier(48, 4);
        require(entered.interrupt_peer(0));
        member.until([&] { return entered.edge_identity(0) == 2; }, 40s, "the newcomer's host link is repaired with its key");
        member.barrier(49, 4);
        member.exchange(everyone, 2);
        member.barrier(44, 4);
        return;
    }

    // ---- the players of the original roster ----
    auto& transport = member.transport();
    const auto others_untouched = [&](std::uint64_t repaired_pair = 1) {
        expect(!transport.diagnostic(), "A seat handover never ends the match for a member");
        for (const auto p : originals) if (p != self) {
            const bool repaired = repaired_pair != 1 && self != 0 && p != 0;
            expect(transport.link(p) == LinkState::open && transport.edge_identity(p) == (repaired ? repaired_pair : 1U),
                "Every other pair keeps its link through a handover");
        }
    };
    const auto close_link = [&](PeerIndex p) { member.until([&] { return transport.link(p) != LinkState::open; }, 30s, "link closes"); };
    auto auth = pair_credentials(config.seats, self);
    const unsigned starters = vacant ? 3 : 4;
    if (vacant) {
        constexpr std::uint32_t active = 0b0111;
        bool locked = false;
        member.until([&] {
            if (self == 0 && !locked && transport.mesh_complete(active)) locked = require(transport.lock_roster(active));
            return transport.room_locked() && (transport.connected_seats() & active) == active;
        }, 90s, "partial roster locks");
    } else { member.form(90s); member.until([&] { return transport.room_locked(); }, 20s, "room lock"); }
    member.barrier(40, starters);
    if (!vacant && self == seat) { // drops out (the service holds the seat) or leaves for good
        transport.cancel();
        if (relay_first) member.room().drop(); else require(member.room().leave());
        return;
    }
    if (!vacant) close_link(seat);
    require(transport.repair_closed_links(auth));
    require(transport.close_peer(seat)); // the agreed departure
    member.barrier(41, 3);

    const auto admit = [&](const Joiner& joiner) {
        const bool cut_off = is("away") && self == 3;
        if (is("away")) {
            // Seat 3 loses everything, relay included, just before the handover and comes back after it.
            if (cut_off) { member.room().outage(true); for (const auto p : originals) if (p != self) require(transport.interrupt_peer(p)); }
            else close_link(3);
        }
        if (is("pair_down") && self == 3) require(transport.interrupt_peer(1));
        const std::string moved = stranger ? "mallory" : joiner.identity;
        const auto shown = [&] { return member.room().roster().slots[seat].identity == moved; };
        if (relay_first) {
            if (self == 0) member.room().approve(seat, moved);
            member.until(shown, 40s, "the relay moves the seat first");
            const auto wait = Clock::now() + 1500ms;
            member.until([&] {
                expect(!transport.diagnostic(), "An unannounced identity on one seat never ends the match (main: EAWR-NET-1790)");
                expect(transport.link(seat) != LinkState::open && !transport.seat_attached(seat), "An unannounced player gets no link");
                expect(transport.roster_identity(seat) == moved && transport.seat_identity(seat) != moved, "The relay's word and the host's are told apart");
                expect(transport.seat_kept(seat) && !transport.seat_released(seat), "A set-aside seat still reads as held: the relay alone changes no roster");
                return Clock::now() >= wait;
            }, 10s, "unannounced seat");
        }
        if (silent) return;
        GnsSeatHandover handover;
        if (self == 0) {
            for (const auto p : originals) {
                if (p == 0 || (is("away") && p == 3)) continue;
                member.queue_to(p, handover_frame({seat, joiner.identity, joiner_key(joiner, p), joiner.epoch}));
            }
            handover = {seat, joiner.identity, joiner_key(joiner, 0), joiner.epoch};
        } else if (!cut_off) handover = read_handover(member.next_from(0, "handover from the host"));
        if (!cut_off) {
            auto stale = handover; stale.epoch = 1;
            expect(!transport.hand_over_seat(stale), "A handover needs a newer epoch");
            auto open_seat = handover; open_seat.seat = self == 0 ? 1U : 0U;
            expect(!transport.hand_over_seat(open_seat), "Neither a seat in use nor the host's seat is handed over");
            auto known = handover; known.identity = "peer" + std::to_string(self);
            expect(!transport.hand_over_seat(known), "Somebody in the room cannot take a second seat");
            auto old_key = handover; old_key.pair_key = auth.seat_tokens[seat];
            expect(!transport.hand_over_seat(old_key), "The former player's key is not reused");
            require(transport.hand_over_seat(handover)); require(transport.hand_over_seat(handover));
            auto changed = handover; changed.identity = "somebody-else";
            expect(!transport.hand_over_seat(changed), "A handover does not change within its epoch");
            expect(transport.link(seat) != LinkState::open, "A handover alone opens nothing");
            expect(!transport.repair_closed_links([&] { auto row = auth; row.epoch = 2; return row; }()), "The former player's key is dead in later epochs");
            auth.seat_tokens[seat] = handover.pair_key;
        }
        if (!relay_first) {
            if (!is("away")) member.barrier(joiner.epoch == second.epoch ? 62 : 42, 3);
            if (self == 0) member.room().approve(seat, moved);
        }
        if (late) {
            if (self == 0) {
                member.until([&] { return member.seen(GnsMeshEventKind::pair_failed, static_cast<int>(seat), -1, 1793); }, 30s, "the host's acceptance runs out");
                member.barrier(45, 2);
            }
            return;
        }
        if (stranger) return;
        if (host_gone) {
            if (self == 0) { member.barrier(45, 2); member.room().drop(); } // the relay loses the host; its links to the players stay
            return;
        }
        if (self == 0) {
            member.until([&] { return transport.link(seat) == LinkState::open; }, 45s, "the newcomer's first link");
            if (twice) return;
            std::vector<std::string> names;
            for (PeerIndex p = 0; p < config.seats; ++p) names.push_back(p == seat ? joiner.identity : "peer" + std::to_string(p));
            member.queue_to(seat, entry_frame(auth, joiner, seat, names));
        }
        if (is("away")) {
            if (self == 1) member.until([&] { return transport.link(seat) == LinkState::open; }, 45s, "the newcomer joins while seat 3 is away");
            if (cut_off) {
                const auto back = Clock::now() + 6s;
                member.until([&] { return Clock::now() >= back; }, 10s, "outage");
                member.room().outage(false);
                member.until(shown, 20s, "the returner sees the new player");
                expect(!transport.diagnostic(), "A returner meets a seat that changed hands and stays in the match");
                handover = read_handover(member.next_from(0, "handover after the return"));
                require(transport.hand_over_seat(handover)); auth.seat_tokens[seat] = handover.pair_key;
            } else {
                member.until([&] { return transport.link(3) == LinkState::open; }, 45s, "seat 3 returns");
                if (self == 0) member.queue_to(3, handover_frame({seat, joiner.identity, joiner_key(joiner, 3), joiner.epoch}));
            }
        }
        if (!twice && !(is("bad_key") && self == 1))
            member.until([&] { return transport.link(seat) == LinkState::open; }, 60s, "the new player's pair");
    };
    admit(first);

    if (no_entry || twice) {
        if (twice && self == 0) {
            const auto edge = transport.edge_identity(seat);
            member.barrier(46, 2);
            member.until([&] { return transport.link(seat) != LinkState::open; }, 30s, "the first keyless link ends");
            expect(edge == 2, "The first keyless link was one edge");
        }
        member.room().arrive_at(44, 4);
        member.until([&] {
            expect(transport.link(seat) != LinkState::open, twice ? "A second keyless attempt never opens" : "A refused newcomer never gets a link");
            expect(!silent || !transport.seat_released(seat), "A set-aside seat is never reported released");
            return member.room().barrier_released(44);
        }, 90s, "the refused newcomer gives up");
        others_untouched();
        if (silent) expect(!transport.seat_kept(seat), "A set-aside seat ends as unknown after the time limit");
        if (stranger && self == 0)
            member.until([&] { return member.seen(GnsMeshEventKind::pair_failed, static_cast<int>(seat), -1, 1793); }, 30s, "the acceptance runs out");
        member.exchange(originals, 1);
        member.barrier(50, 3);
        return;
    }
    member.until([&] { return std::all_of(originals.begin(), originals.end(), [&](PeerIndex p) { return p == self || transport.link(p) == LinkState::open; }); },
        45s, "the other pairs are open");
    if (is("bad_key")) {
        if (self == 1) member.until([&] { return member.seen(GnsMeshEventKind::pair_failed, static_cast<int>(seat)); }, 50s, "the pair with the wrong key fails");
        member.barrier(43, 4);
        member.exchange(self == 1 ? originals : everyone, 1);
        others_untouched();
        if (self == 1) expect(transport.link(seat) == LinkState::closed, "The failed pair is closed, nobody else is affected");
        member.barrier(44, 4); return;
    }
    member.barrier(43, 4);
    member.exchange(everyone, 1);
    if (is("again")) {
        member.barrier(47, 4); close_link(seat);
        require(transport.close_peer(seat)); member.barrier(61, 3);
        admit(second);
        member.barrier(63, 4); member.exchange(everyone, 1);
    }
    const std::uint64_t joined_edge = (vacant ? 1U : 2U) + (is("again") ? 1U : 0U);
    expect(transport.edge_identity(seat) == joined_edge, "The new player's link is a new edge");
    if (is("away")) {
        for (const auto p : originals) if (p != self)
            expect(transport.edge_identity(p) == (p == 3 || self == 3 ? 2U : 1U), "Only the returner's pairs were replaced");
    } else others_untouched(is("pair_down") ? 2 : 1);
    auth.epoch = 2; require(transport.repair_closed_links(auth));
    member.barrier(48, 4);
    if (self == 0) member.until([&] { return transport.edge_identity(seat) == joined_edge + 1; }, 40s, "the newcomer's link is repaired with the new key");
    member.barrier(49, 4);
    member.exchange(everyone, 2);
    expect(!transport.diagnostic(), "The match goes on");
    member.barrier(44, 4);
}

// Only the host's word puts a person on a seat. The relay shows a stranger on seat `other`, which the host never announced:
// after the newcomer came in (empty_*) or before it (early_*). In early_taken that seat still belongs to a player who dropped
// out. Nobody dials the stranger, nobody reads the seat as occupied by it, and it costs nobody a failed pair.
void unannounced_seat(Member& member) {
    const auto& config = member.options();
    const auto& scenario = config.scenario;
    const PeerIndex self = config.slot;
    const bool early = scenario.starts_with("handover_early"), taken = scenario == "handover_early_taken";
    const bool low = !scenario.ends_with("_high"); // the stranger sits below the newcomer: the newcomer is the dialler
    const bool both = scenario == "handover_empty_both"; // the stranger's own list leaves the newcomer out: both were on the way in
    const PeerIndex seat = low ? 3U : 2U, other = low ? 2U : 3U;
    const Joiner first{"new-a", 7, 100}, second{"stranger", 9, 150};
    std::vector<std::string> names{"peer0", "peer1", "", ""};
    names[seat] = first.identity;
    if (taken) names[other] = "peer2";
    const auto come_in = [&](const std::vector<PeerIndex>& reach) {
        member.enter();
        auto& entered = member.transport();
        member.until([&] { return entered.link(0) == LinkState::open; }, 30s, "the newcomer's host link");
        const auto entry = read_entry(member.next_from(0, "keys from the host"));
        require(entered.enter_match(entry.keys, entry.pair_epoch, entry.names));
        member.until([&] { return std::all_of(reach.begin(), reach.end(), [&](PeerIndex p) { return entered.link(p) == LinkState::open; }); },
            60s, "the newcomer reaches everybody the host named");
    };
    const auto together = [&] { member.barrier(46, 4); member.exchange({0, 1, 2, 3}, 1); member.barrier(47, 4); };

    if (config.identity == second.identity) {
        member.room().arrive_at(44, 4);
        std::map<PeerIndex, unsigned> signals; unsigned total = 0;
        const auto deadline = Clock::now() + 130s;
        while (!member.room().barrier_released(44)) {
            expect(Clock::now() < deadline, "The stranger waits for the others");
            const auto next = member.room().poll();
            if (next && next.value()) { ++signals[next.value()->from_slot]; ++total; } else std::this_thread::sleep_for(1ms);
        }
        for (const auto& [from, count] : signals) std::cout << "STRANGER got " << count << " signals from seat " << from << std::endl;
        expect(total == 0, "An unannounced player receives no signal, so nobody's network address");
        if (early) return;
        member.barrier(45, 4); // now the host announces it
        if (!both) { come_in({0, 1, seat}); together(); return; }
        come_in({0, 1});
        const auto handover = read_handover(member.next_from(0, "handover from the host"));
        auto older = handover; --older.epoch;
        expect(!member.transport().hand_over_seat(older), "An older number than the newcomer's own is refused");
        require(member.transport().hand_over_seat(handover)); // with the number of its own entry
        auto again = handover; again.pair_key[0] ^= 1;
        expect(!member.transport().hand_over_seat(again), "That number is used once");
        member.until([&] { return member.transport().link(seat) == LinkState::open; }, 60s, "two newcomers reach each other");
        together(); return;
    }
    const auto watch = [&] {
        auto& transport = member.transport();
        member.until([&] { return member.room().roster().slots[other].identity == second.identity; }, 40s, "the relay shows the stranger");
        const bool kept_first = transport.seat_kept(other);
        bool attached = false, released = false, kept = false;
        const auto end = Clock::now() + 15s; // longer than the pair limit: a false failure would show
        member.until([&] {
            attached = attached || transport.seat_attached(other); released = released || transport.seat_released(other);
            kept = transport.seat_kept(other);
            return Clock::now() >= end;
        }, 25s, "watch the unannounced seat");
        const auto sent = transport.signal_counts(other).sent_blobs;
        const bool reported = member.seen(GnsMeshEventKind::pair_failed, static_cast<int>(other));
        std::cout << "UNANNOUNCED slot=" << self << " sent_blobs=" << sent << " pair_failed=" << reported << " attached=" << attached
            << " released=" << released << " kept=" << kept_first << kept << std::endl;
        for (PeerIndex p = 0; p < config.seats; ++p) if (p != self && p != other)
            expect(transport.link(p) == LinkState::open, "The other pairs stay open");
        expect(transport.link(other) != LinkState::open && !transport.diagnostic(), "The stranger gets no link and ends no match");
        member.barrier(44, 4);
        // The original players had a link to the player who dropped out; their signals and lost pair are his.
        if (!taken || self == seat) {
            expect(sent == 0, "An unannounced player is not dialled");
            expect(!reported, "An unannounced player is no failed pair");
        }
        expect(!attached && !released, "The relay alone neither fills nor releases a seat");
        expect(kept_first == taken && !kept, "An empty seat stays empty; a dropped player's seat reads as held, then as unknown");
    };
    if (config.identity == first.identity) {
        come_in({0, 1});
        member.barrier(43, 3); watch();
        if (early) return;
        require(member.transport().hand_over_seat(read_handover(member.next_from(0, "handover from the host"))));
        member.barrier(45, 4);
        member.until([&] { return member.transport().link(other) == LinkState::open; }, 60s, "two newcomers reach each other");
        together(); return;
    }

    auto& transport = member.transport();
    const std::uint32_t active = taken ? 0b0111 : 0b0011;
    bool locked = false;
    member.until([&] {
        if (self == 0 && !locked && transport.mesh_complete(active)) locked = require(transport.lock_roster(active));
        return transport.room_locked() && (transport.connected_seats() & active) == active;
    }, 90s, "partial roster locks");
    if (taken) {
        member.barrier(40, 3);
        if (self == other) { transport.cancel(); member.room().drop(); return; }
        member.until([&] { return transport.link(other) != LinkState::open
            && member.room().roster().slots[other].state != GnsRoomSlotState::attached; }, 30s, "a player drops out");
    }
    const auto auth = pair_credentials(config.seats, self);
    require(transport.repair_closed_links(auth));
    member.barrier(41, 2);
    const auto show = [&] { // the relay moves the seat; no handover message goes out
        if (self == 0) member.room().approve(other, second.identity);
        member.until([&] { return member.room().roster().slots[other].identity == second.identity; }, 40s, "the relay shows the stranger");
    };
    const auto announce = [&](const Joiner& joiner, PeerIndex to, const std::vector<PeerIndex>& members) {
        if (self != 0) { require(transport.hand_over_seat(read_handover(member.next_from(0, "handover from the host")))); return; }
        for (const auto p : members) member.queue_to(p, handover_frame({to, joiner.identity, joiner_key(joiner, p), joiner.epoch}));
        require(transport.hand_over_seat({to, joiner.identity, joiner_key(joiner, 0), joiner.epoch}));
    };
    const auto let_in = [&](const Joiner& joiner, PeerIndex to) {
        member.until([&] { return transport.link(to) == LinkState::open; }, 60s, "the new player's pair");
        if (self == 0) member.queue_to(to, entry_frame(auth, joiner, to, names));
    };
    if (early) show();
    announce(first, seat, {1});
    member.barrier(42, 2);
    if (self == 0) member.room().approve(seat, first.identity);
    let_in(first, seat);
    member.barrier(43, 3);
    if (!early) show();
    watch();
    if (early) return;
    // The host's word may come later than the relay's: the seat that was set aside is then an ordinary handover.
    names[other] = second.identity;
    if (both) names[seat].clear();
    const Joiner pair{second.identity, second.epoch, 200};
    announce(second, other, both ? std::vector<PeerIndex>{1} : std::vector<PeerIndex>{1, seat});
    if (both && self == 0) member.queue_to(seat, handover_frame({other, pair.identity, joiner_key(pair, seat), pair.epoch}));
    member.barrier(45, 4);
    let_in(second, other);
    if (both && self == 0) member.queue_to(other, handover_frame({seat, first.identity, joiner_key(pair, seat), pair.epoch}));
    together();
}

int run_member(Options options) {
    Member member(options);
    if (options.scenario.starts_with("handover_empty") || options.scenario.starts_with("handover_early")) {
        unannounced_seat(member); member.room().finish();
        std::cout << "slot " << options.slot << ' ' << options.identity << " unannounced seat passed\n";
        return 0;
    }
    if (options.scenario.starts_with("handover")) {
        handover_battle(member); member.room().finish();
        std::cout << "slot " << options.slot << ' ' << options.identity << " handover passed\n";
        return 0;
    }
    const auto everyone = [&] {
        std::vector<PeerIndex> all;
        for (PeerIndex p = 0; p < options.seats; ++p) all.push_back(p);
        return all;
    }();
    if (options.scenario == "refused") {
        // The first occupant of a slot the host refuses: join ends terminally, with the reason.
        // Signal counts are per pair and never go down, also across the host's regrant that replaces the pair's link.
        std::array<GnsSignalCounts, max_match_seats> high{};
        member.until([&] {
            for (PeerIndex p = 0; p < options.seats; ++p) {
                if (p == options.slot) continue;
                const auto now = member.transport().signal_counts(p);
                expect(now.sent_blobs >= high[p].sent_blobs && now.sent_bytes >= high[p].sent_bytes
                    && now.received_blobs >= high[p].received_blobs && now.received_bytes >= high[p].received_bytes,
                    "Signal counts never decrease across a regrant");
                high[p] = now;
            }
            return member.seen(GnsMeshEventKind::left_room);
        }, 60s, "refusal");
        expect(member.seen(GnsMeshEventKind::left_room, -1, options.want_refused_other, options.want_left_code), "Refusal carries its typed reason");
        expect(member.transport().diagnostic() && member.transport().diagnostic()->code == "EAWR-NET-" + std::to_string(options.want_left_code),
            "Refused join keeps its diagnostic");
        for (PeerIndex p = 0; p < options.seats; ++p) expect(p == options.slot || member.transport().link(p) != LinkState::open, "A refused member has no open pair");
        expect(!member.transport().mesh_complete(), "A refused member is not part of a complete mesh");
        expect(!member.transport().send(0, {}), "A refused member cannot send application frames");
        member.report();
        member.room().finish();
        std::cout << "slot " << options.slot << " refused as expected\n";
        return 0;
    }
    member.form(90s);
    if (options.want_refused_seat >= 0)
        expect(member.seen(GnsMeshEventKind::seat_refused, options.want_refused_seat, options.want_refused_other, 1762), "Host reports the refused newcomer");
    if (options.want_vacated >= 0)
        expect(member.seen(GnsMeshEventKind::seat_vacated, options.want_vacated), "Members hear about the vacated seat");
    if (options.scenario == "lobby_retry") {
        expect(!member.transport().diagnostic() && !member.seen(GnsMeshEventKind::seat_refused)
            && !member.seen(GnsMeshEventKind::left_room), "First ICE failure keeps the room and every seat alive");
        if (options.slot == 0) expect(member.seen(GnsMeshEventKind::pair_failed, 2, 1, 0), "Host regrants the failed newcomer pair");
        else expect(member.seen(GnsMeshEventKind::pair_failed, options.slot == 1 ? 2 : 1, -1, 1762), "Both endpoints saw the initial ICE failure");
        for (PeerIndex p = 0; p < options.seats; ++p) if (p != options.slot)
            expect(member.transport().edge_identity(p) == 1, "Healthy pairs keep their original generation");
        if (options.slot != 0) expect(member.credentials_reread_after_failure(), "A replacement rereads the latest room-issued credentials");
        expect(!member.room().repair_requested(), "Lobby retry never reattaches or arms battle repair");
        member.barrier(24, options.participants);
        expect(!member.transport().room_locked(), "Stale-attempt rejection precedes Start");
        if (options.slot == 1) expect(member.rejected_while_connecting(), "Attempt N was rejected before N+1 could connect");
        if (options.slot == 0) require(member.transport().lock_room());
        member.barrier(25, options.participants);
        const auto before = member.stale_rejections();
        if (options.slot == 2) member.room().repeat_first_signal(1);
        if (options.slot == 1) member.until([&] { return member.stale_rejections() > before; }, 5s, "locked stale-request rejection");
        member.barrier(26, options.participants);
        for (PeerIndex p = 0; p < options.seats; ++p) if (p != options.slot)
            expect(member.transport().link(p) == LinkState::open && member.transport().edge_identity(p) == 1,
                "Stale requests preserve every proved native pair before and after Lock");
    }
    if (options.want_refused_seat >= 0) {
        const auto retries = std::count_if(member.events().begin(), member.events().end(), [](const auto& e) {
            return e.kind == GnsMeshEventKind::pair_failed && e.seat == 2 && e.other == 1 && e.code == 0;
        });
        expect(retries == 2, "Permanent newcomer blackhole exhausts exactly two regrants before named refusal");
    }
    expect(member.transport().connected_seats() == (1U << options.seats) - 1U, "Every seat is connected");
    if (options.scenario == "maintenance") {
        require(member.transport().commit_room());
        member.barrier(20, options.participants);
        std::vector<std::uint64_t> received(options.seats);
        for (const auto peer : everyone) if (peer != options.slot)
            received[peer] = member.transport().signal_counts(peer).received_blobs;
        member.barrier(21, options.participants);
        for (const auto peer : everyone) if (peer != options.slot) member.room().repeat_signal(peer);
        member.until([&] {
            for (const auto peer : everyone) if (peer != options.slot) {
                if (member.transport().signal_counts(peer).received_blobs <= received[peer]) return false;
                expect(member.transport().queue_progress(peer).deferred_signals == 0,
                    "A live connection's signal never waits for a repair epoch");
                expect(member.transport().edge_identity(peer) == 1 && member.transport().link(peer) == LinkState::open,
                    "Live signalling preserves the authenticated native connection");
            }
            return true;
        }, 5s, "post-commit live signalling");
        member.barrier(22, options.participants);
        member.exchange(everyone, 0);
        member.barrier(23, options.participants);
        repair_battle(member, false);
        member.report(); member.room().finish();
        std::cout << "slot " << options.slot << " post-commit live signalling passed\n";
        return 0;
    }
    if (options.scenario == "bulk") {
        member.bulk();
        member.room().finish();
        std::cout << "slot " << options.slot << " bulk passed\n";
        return 0;
    }
    // Pair link stats and diagnostics are observable per pair.
    for (PeerIndex p = 0; p < options.seats; ++p) if (p != options.slot)
        expect(member.transport().pair(p).phase == GnsPairPhase::open, "Pair diagnostic reports open");
    member.exchange(everyone, 0);
    member.report();
    member.barrier(1, options.participants);
    if (options.scenario == "repair" || options.scenario == "repair_refused" || options.scenario == "repair_bad_key" || options.scenario == "repair_return" || options.scenario == "repair_late_arm" || options.scenario == "repair_lower"
        || options.scenario == "repair_twice" || options.scenario == "repair_twice_refused" || options.scenario == "repair_twice_late"
        || options.scenario == "repair_gave_up" || options.scenario == "repair_attempt_twice" || options.scenario == "repair_hold_expired") {
        repair_battle(member, options.scenario == "repair_refused" || options.scenario == "repair_hold_expired", options.scenario == "repair_bad_key",
            options.scenario == "repair_return");
        member.room().finish(); return 0;
    }
    if (options.slot == 0) {
        // The host leaves after Lock; the pairs among the survivors keep delivering.
        member.leave_gracefully();
        member.room().finish();
        std::cout << "slot 0 host left after Lock\n";
        return 0;
    }
    member.until([&] { return member.transport().link(0) == LinkState::closed; }, 30s, "host pair closes");
    for (PeerIndex p = 1; p < options.seats; ++p) if (p != options.slot)
        expect(member.transport().link(p) == LinkState::open, "Survivor pairs stay open after the host leaves");
    std::vector<PeerIndex> survivors(everyone.begin() + 1, everyone.end());
    member.exchange(survivors, 1);
    member.barrier(2, options.participants - 1);
    member.room().finish();
    std::cout << "slot " << options.slot << " ok\n";
    return 0;
}

Options parse(int argc, char** argv) {
    // member <slot> <seats> <identity> <broker port> <scenario> <participants> [key=value ...]
    expect(argc >= 8, "member arguments");
    Options options;
    options.slot = static_cast<PeerIndex>(std::stoul(argv[2])); options.seats = static_cast<unsigned>(std::stoul(argv[3]));
    options.identity = argv[4]; options.broker = static_cast<std::uint16_t>(std::stoul(argv[5]));
    options.scenario = argv[6]; options.participants = static_cast<unsigned>(std::stoul(argv[7]));
    for (int i = 8; i < argc; ++i) {
        const std::string item = argv[i];
        const auto eq = item.find('=');
        expect(eq != std::string::npos, "member option " + item);
        const auto key = item.substr(0, eq), value = item.substr(eq + 1);
        if (key == "build") options.build = value;
        else if (key == "left") options.want_left_code = std::stoi(value);
        else if (key == "refused_seat") options.want_refused_seat = std::stoi(value);
        else if (key == "refused_other") options.want_refused_other = std::stoi(value);
        else if (key == "vacated") options.want_vacated = std::stoi(value);
        else if (key == "grace") options.grace = static_cast<unsigned>(std::stoul(value));
        else if (key == "short") options.pair_timeout_short = value == "1";
        else expect(false, "member option " + key);
    }
    return options;
}
}

int main(int argc, char** argv) {
    try {
        deferred_signal_limits();
        if (!GnsTransport::available()) {
            std::cout << "GNS disabled: mesh contracts skipped\n"; return 77;
        }
        expect(argc >= 2, "mode");
        const std::string mode = argv[1];
        if (mode == "broker") {
            // broker <participants> <children> [drop identity A] [drop identity B]
            expect(argc >= 4, "broker arguments");
            broker(std::stoul(argv[2]), std::stoul(argv[3]), argc > 5 ? argv[4] : "", argc > 5 ? argv[5] : "", argc > 6 && std::string(argv[6]) == "first");
            return 0;
        }
        if (mode == "member") return run_member(parse(argc, argv));
        expect(false, "Unknown mesh test mode");
    } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; return 1; }
    return 1;
}
