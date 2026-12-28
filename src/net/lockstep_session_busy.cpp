// #10791: a peer inside a long simulation step stays audible. The pump thread is blocked in the step and uses no
// transport there, so a helper thread sends for it and the other peers keep waiting instead of ending the match.
#include "lockstep_session_internal.hpp"

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>
#include "eawr/core/stop_thread.hpp"

namespace eawr::net {
using namespace lockstep_detail;

namespace lockstep_detail {
class BusyNotifier final {
public:
    explicit BusyNotifier(const std::chrono::milliseconds interval)
        : interval_(interval), thread_([this](const eawr::core::stop_token stop) { run(stop); }) {}

    void begin(MessageTransport& transport, std::vector<PeerIndex> peers, Bytes frame) {
        const std::lock_guard lock(mutex_);
        transport_ = &transport;
        peers_ = std::move(peers);
        frame_ = std::move(frame);
        next_ = std::chrono::steady_clock::now() + interval_;
    }
    // Returns only once the helper is out of the transport: it sends with the mutex held.
    void end() noexcept {
        const std::lock_guard lock(mutex_);
        transport_ = nullptr;
    }

private:
    void run(const eawr::core::stop_token stop) {
        std::unique_lock lock(mutex_);
        while (!stop.stop_requested()) {
            const auto now = std::chrono::steady_clock::now();
            if (transport_ && now >= next_) {
                // A peer that cannot be reached is the owner's to find at its next pump.
                for (const auto peer : peers_) static_cast<void>(transport_->send_busy(peer, frame_));
                next_ = now + interval_;
            }
            // begin and end only set state, so a short step costs no wake-up: an idle helper looks again after one interval.
            const auto until = transport_ ? next_ : now + interval_;
            eawr::core::sleep_until(lock, stop, until);
        }
    }

    const std::chrono::milliseconds interval_;
    std::mutex mutex_;
    MessageTransport* transport_{};
    std::vector<PeerIndex> peers_;
    Bytes frame_;
    std::chrono::steady_clock::time_point next_{};
    eawr::core::jthread thread_; // last: it stops before anything it reads goes away
};
} // namespace lockstep_detail

std::shared_ptr<void> LockstepSession::busy_span(const std::uint64_t tick) {
    if (!options_.busy_notice_ms) return {};
    std::vector<PeerIndex> peers;
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer)
        if (peer != self_ && !departed_[peer] && transport_->link(peer) == LinkState::open) peers.push_back(peer);
    if (peers.empty()) return {};
    if (!busy_) busy_ = std::make_shared<BusyNotifier>(std::chrono::milliseconds(options_.busy_notice_ms));
    Bytes frame{busy_notice_kind};
    append(frame, tick, 8);
    busy_->begin(*transport_, std::move(peers), std::move(frame));
    return std::shared_ptr<void>(busy_.get(), [](BusyNotifier* notifier) { notifier->end(); });
}

std::uint64_t LockstepSession::wait_start(std::uint64_t since_ms, const std::span<const PeerIndex> voters) const noexcept {
    since_ms = std::max(since_ms, resumed_ms_); // #4263: what this peer slept through is nobody else's silence
    const auto now = last_now_.value_or(0);
    if (voters.empty() || now - since_ms >= options_.busy_wait_cap_ms) return since_ms;
    auto start = now;
    for (const auto peer : voters) start = std::min(start, std::max(since_ms, busy_heard_[peer]));
    return start;
}

PeerIndex LockstepSession::quietest(const std::span<const PeerIndex> voters) const noexcept {
    return *std::min_element(voters.begin(), voters.end(),
        [this](const auto left, const auto right) { return busy_heard_[left] < busy_heard_[right]; });
}

} // namespace eawr::net
