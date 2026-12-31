#include "eawr/net/transfer_pacer.hpp"

#include <algorithm>

namespace eawr::net {
namespace {
constexpr std::uint64_t rtt_window_ms = 30000, stall_ms = 1500, min_interval_ms = 250;
}

TransferPacer::TransferPacer(std::uint32_t start_rate, TransferPacerConfig config)
    : config_(config), rate_(std::clamp(start_rate, config.base_rate, config.max_rate)) {}

const char* TransferPacer::name(PacerAction action) noexcept {
    switch (action) {
    case PacerAction::up: return "up";
    case PacerAction::drain: return "drain";
    case PacerAction::cut: return "cut";
    case PacerAction::stall: return "stall";
    case PacerAction::hold: break;
    }
    return "hold";
}

std::uint64_t TransferPacer::min_rtt_ms() const noexcept { return rtt_min_.empty() ? 0 : rtt_min_.front().second; }

std::uint64_t TransferPacer::window_bytes() const noexcept {
    if (queue_standing_) return config_.min_window_bytes;
    const double wanted = static_cast<double>(rate_) * static_cast<double>(min_rtt_ms()) / 1000.0 * 2.0;
    const auto window = static_cast<std::uint64_t>(wanted);
    return std::clamp(window, config_.min_window_bytes, config_.max_window_bytes);
}

void TransferPacer::on_send(std::uint64_t end_offset, std::uint64_t now_ms) {
    if (!started_) { started_ = true; interval_start_ = now_ms; last_ack_ms_ = now_ms; }
    sent_.emplace_back(end_offset, now_ms);
    sent_end_ = std::max(sent_end_, end_offset);
}

void TransferPacer::on_queue(std::uint64_t queued_bytes, std::uint64_t now_ms) {
    const auto left = sent_end_ - std::min(sent_end_, queued_bytes);
    for (auto chunk = sent_.rbegin(); chunk != sent_.rend() && chunk->first > departed_; ++chunk)
        chunk->second = chunk->first <= left ? std::min(chunk->second, now_ms)
                                             : now_ms + (chunk->first - left) * 1000 / std::max<std::uint32_t>(rate_, 1);
    departed_ = std::max(departed_, left);
}

bool TransferPacer::set_rate(double value, PacerAction action) {
    const auto next = static_cast<std::uint32_t>(std::clamp(value, static_cast<double>(config_.base_rate),
        static_cast<double>(config_.max_rate)));
    const bool changed = next != rate_;
    action_ = changed ? action : PacerAction::hold;
    rate_ = next;
    return changed;
}

bool TransferPacer::on_ack(std::uint64_t acked_offset, std::uint64_t now_ms) {
    if (acked_offset <= acked_) return false;
    interval_acked_ += acked_offset - acked_; acked_ = acked_offset; last_ack_ms_ = now_ms;
    std::uint64_t sent_at = 0; bool sampled = false;
    while (!sent_.empty() && sent_.front().first <= acked_offset) { sent_at = sent_.front().second; sampled = true; sent_.pop_front(); }
    if (sampled && now_ms >= sent_at) {
        const auto rtt = std::max<std::uint64_t>(now_ms - sent_at, 1);
        while (!rtt_min_.empty() && rtt_min_.back().second >= rtt) rtt_min_.pop_back();
        rtt_min_.emplace_back(now_ms, rtt);
        while (rtt_min_.front().first + rtt_window_ms < now_ms) rtt_min_.pop_front();
        srtt_ms_ = srtt_ms_ ? (srtt_ms_ * 7 + rtt) / 8 : rtt;
        interval_rtt_sum_ += rtt; ++interval_rtt_count_;
    }
    const auto length = std::max<std::uint64_t>(min_interval_ms, 2 * min_rtt_ms());
    return now_ms - interval_start_ >= length ? decide(now_ms) : false;
}

bool TransferPacer::decide(std::uint64_t now_ms) {
    // The caller's clock is monotonic (the transfer's pump clock), so the unsigned differences below cannot wrap.
    const auto elapsed = std::max<std::uint64_t>(now_ms - interval_start_, 1);
    const double sample = static_cast<double>(interval_acked_) * 1000.0 / static_cast<double>(elapsed);
    const double rtt = interval_rtt_count_ ? static_cast<double>(interval_rtt_sum_) / static_cast<double>(interval_rtt_count_)
                                           : static_cast<double>(srtt_ms_);
    const double minimum = static_cast<double>(std::max<std::uint64_t>(min_rtt_ms(), 1));
    const double previous = prev_interval_goodput_;
    goodput_ = intervals_ == 0 ? sample : (goodput_ + sample) / 2.0;
    prev_interval_goodput_ = sample;
    interval_start_ = now_ms; interval_acked_ = 0; interval_rtt_sum_ = 0; interval_rtt_count_ = 0;
    ++intervals_;
    if (intervals_ < 2) { action_ = PacerAction::hold; return false; }   // the first interval is the window filling
    queue_standing_ = rtt > 1.5 * minimum;
    const double rate = static_cast<double>(rate_);
    if (rtt > 2.0 * minimum && previous > 0 && sample < 0.9 * previous && sample < 0.9 * rate) {
        slow_start_ = false; return set_rate(0.7 * goodput_, PacerAction::cut);
    }
    if (rtt > 1.5 * minimum && sample < 0.9 * rate) {
        // A deep queue (over 4x the minimum round trip) is drained hard so it empties before the minimum can age into it.
        slow_start_ = false;
        return set_rate(std::min(rate, (rtt > 4.0 * minimum ? 0.5 : 0.9) * goodput_), PacerAction::drain);
    }
    if (sample >= 0.85 * rate && rtt <= 1.5 * minimum)
        return set_rate(slow_start_ ? rate * 1.25 : rate + static_cast<double>(config_.additive_step), PacerAction::up);
    action_ = PacerAction::hold;
    return false;
}

bool TransferPacer::on_tick(std::uint64_t now_ms) {
    if (sent_.empty() || now_ms < last_ack_ms_ + stall_ms) return false;
    last_ack_ms_ = now_ms;   // one reduction per silent period
    slow_start_ = false;
    return set_rate(0.7 * goodput_, PacerAction::stall);
}

namespace {
constexpr std::uint32_t hold_ping_ms = 8, queue_ping_ms = 12;
constexpr double step_queue_ms = 16.0, ping_filter_ms = 300.0;
constexpr std::uint64_t retry_ms = 4000, longer_path_ms = 8000;
}

MatchTransferPacer::MatchTransferPacer(std::uint32_t start_rate, TransferPacerConfig config)
    : config_(config), rate_(std::clamp(start_rate, config.base_rate, config.max_rate)) {}

std::uint64_t MatchTransferPacer::queue_target() const noexcept {
    return static_cast<std::uint64_t>(static_cast<double>(rate_) * 1.5 * (gap_ms_ + 250.0) / 1000.0);
}

bool MatchTransferPacer::set_rate(double value, PacerAction action) {
    const auto next = static_cast<std::uint32_t>(std::clamp(value, static_cast<double>(config_.base_rate), static_cast<double>(config_.max_rate)));
    const bool changed = next != rate_;
    action_ = changed ? action : PacerAction::hold; rate_ = next;
    return changed;
}

bool MatchTransferPacer::observe(const Sample& sample, std::uint64_t now_ms) {
    // The caller's clock is monotonic (the transfer's pump clock), so the unsigned differences below cannot wrap.
    const auto delivered = sample.delivered_bytes;
    if (started_ && now_ms - last_ms_ < 10) return false;   // the same service: only its first reading is from before the refill
    action_ = PacerAction::hold;
    if (started_) {
        const auto gap = now_ms - last_ms_;
        gap_ms_ = std::max(0.75 * gap_ms_ + 0.25 * static_cast<double>(std::min<std::uint64_t>(gap, 1000)), 33.0);
        silent_ms_ = delivered != last_delivered_ || sample.queued_bytes + sample.unacked_bytes == 0 ? 0
            : silent_ms_ + std::min<std::uint64_t>(gap, 250);
    }
    // As after running dry, the first flight needs a round trip and a GNS ACK interval.
    // Starting the delivery clock at send time can turn an empty pipe into a 60% deficit.
    if (!started_) wait_until_ = now_ms + sample.ping_ms + 60;
    started_ = true; last_ms_ = now_ms; last_delivered_ = delivered;
    while (!pings_.empty() && pings_.back().second >= sample.ping_ms) pings_.pop_back();
    pings_.emplace_back(now_ms, sample.ping_ms);
    while (pings_.front().first + rtt_window_ms < now_ms) pings_.pop_front();
    const auto queue = sample.ping_ms - min_ping_ms();

    if (silent_ms_ >= stall_ms) {
        silent_ms_ = 0; measure_from(delivered, now_ms);
        return set_rate(0.5 * static_cast<double>(rate_), PacerAction::stall);
    }
    if (sample.queued_bytes == 0) {   // ran dry: says nothing about the link until a round trip after the next data
        measuring_ = false; wait_until_ = now_ms + sample.ping_ms + 60;
        return false;
    }
    if (!measuring_) {
        if (now_ms >= wait_until_) measure_from(delivered, now_ms);
        return false;
    }
    const auto elapsed = now_ms - mark_ms_;
    if (elapsed < 100 || delivered < mark_bytes_) return false;
    const double arriving = static_cast<double>(delivered - mark_bytes_) * 1000.0 / static_cast<double>(elapsed);
    const double rate = static_cast<double>(rate_);
    if (now_ms < wait_until_) {       // the last cut is still emptying the queue
        measure_from(delivered, now_ms);
        return false;
    }
    // ACKs can bunch even after the first flight. Confirm a moderate deficit over a full
    // filter interval. A large capacity drop or rising ping still needs a fast response.
    // Nothing at all is the silent link's case above, not a measured rate.
    const bool missing = elapsed >= 150 && arriving > 0.0 && arriving < 0.6 * rate
        && (queue >= hold_ping_ms || arriving < 0.4 * rate || elapsed >= 300);
    if (queue >= queue_ping_ms || missing) {
        if (elapsed < 150) return false;
        goodput_ = static_cast<std::uint32_t>(arriving);
        if (!queued_) { queued_ = true; queue_since_ = now_ms; }
        wait_until_ = now_ms + sample.ping_ms + 250 + std::min<std::uint64_t>(2 * queue, 1500);
        measure_from(delivered, now_ms);
        if (queue >= queue_ping_ms && now_ms - queue_since_ > longer_path_ms && arriving > 0.85 * rate) {
            // Everything arrives and the cuts did not bring the ping back: the path itself got longer.
            pings_.clear(); pings_.emplace_back(now_ms, sample.ping_ms); queued_ = false;
            return false;
        }
        const double measured = std::min(arriving, rate);
        limit_ = 0.8 * measured; limited_at_ = now_ms;
        return set_rate((queue < 60 && !missing ? 0.8 : 0.4) * measured, PacerAction::cut);
    }
    queued_ = false;
    const double reaction = ping_filter_ms + sample.ping_ms + gap_ms_;
    if (static_cast<double>(elapsed) < reaction) return false;
    goodput_ = static_cast<std::uint32_t>(arriving);
    measure_from(delivered, now_ms);
    // A TURN path can vary by 8-11 ms even while delivering the whole rate. Stop
    // probing as soon as the ping rises, but don't ratchet the rate down on jitter.
    if (queue >= hold_ping_ms) return false;
    double next = rate * (1.0 + step_queue_ms / reaction);
    if (limit_ > 0.0 && now_ms - limited_at_ < retry_ms) next = std::min(next, limit_);
    return set_rate(next, PacerAction::up);
}

} // namespace eawr::net
