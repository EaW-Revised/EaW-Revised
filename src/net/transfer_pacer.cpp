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
    if (rtt > 2.0 * minimum && previous > 0 && sample < 0.9 * previous) {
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

} // namespace eawr::net
