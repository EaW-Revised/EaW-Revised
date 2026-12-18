#include "bink_movie.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <utility>

namespace eawr::presentation::godot_backend {
bool admit_bink(const std::span<const std::byte> bytes, const std::uint64_t memory_budget,
                BinkMetadata& metadata) {
    metadata = {};
    if (bytes.size() < 44 || bytes[0] != std::byte{'B'} || bytes[1] != std::byte{'I'}
        || bytes[2] != std::byte{'K'} || bytes[3] != std::byte{'i'}) return false;
    const auto word = [&](const std::size_t offset) {
        std::uint32_t value{};
        for (std::size_t i = 0; i < 4; ++i)
            value |= std::to_integer<std::uint32_t>(bytes[offset + i]) << (8U * i);
        return value;
    };
    const auto count = word(8), max_packet = word(12), bound = word(16);
    const auto raw_width = word(20), height = word(24), numerator = word(28), denominator = word(32);
    const std::int64_t signed_width = raw_width <= 0x7fffffffU
        ? static_cast<std::int64_t>(raw_width) : static_cast<std::int64_t>(raw_width) - 0x100000000LL;
    const auto width = signed_width < 0 ? -signed_width : signed_width;
    if (static_cast<std::uint64_t>(word(4)) + 8 != bytes.size() || count == 0 || count > bound
        || bound > 1'000'000 || max_packet == 0 || max_packet > bytes.size()
        || width == 0 || width > 32767 || height == 0 || height > 32767
        || numerator == 0 || denominator == 0 || word(40) > 256) return false;
    const auto image_bytes = static_cast<std::uint64_t>(width) * 4 * height;
    if (image_bytes > memory_budget || bytes.size() > memory_budget - image_bytes) return false;
    const std::uint64_t table_start = 44ULL + 12ULL * word(40);
    const std::uint64_t table_end = table_start + 4ULL * (static_cast<std::uint64_t>(count) + 1ULL);
    if (table_end > bytes.size()) return false;
    auto previous = static_cast<std::uint64_t>(word(table_start) & ~1U);
    if (previous < table_end) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto next = static_cast<std::uint64_t>(word(table_start + 4ULL * (static_cast<std::uint64_t>(i) + 1)) & ~1U);
        if (next <= previous || next > bytes.size() || next - previous > max_packet) return false;
        previous = next;
    }
    if (previous != bytes.size()) return false;
    metadata = {static_cast<std::uint32_t>(width), height, count, numerator, denominator};
    // Bink 1 track table (12 bytes per track, inside the admitted range above): every track's
    // decoded-size bound, then every track's u16 rate and u16 flags, then every track's id.
    metadata.audio_tracks = word(40);
    if (metadata.audio_tracks != 0) {
        const auto rate_flags = word(44ULL + 4ULL * metadata.audio_tracks);
        const auto flags = rate_flags >> 16U;
        metadata.audio_max = word(44);
        metadata.audio_rate = rate_flags & 0xffffU;
        metadata.audio_channels = (flags & 0x2000U) != 0 ? 2U : 1U;
        metadata.audio_bits = (flags & 0x4000U) != 0 ? 16U : 8U;
    }
    return true;
}
bool bink_audio_playable(const BinkMetadata& metadata) {
    return metadata.audio_tracks != 0 && metadata.audio_bits == 16
        && (metadata.audio_channels == 1 || metadata.audio_channels == 2)
        && metadata.audio_rate >= 8000 && metadata.audio_rate <= 192000;
}
std::uint32_t bink_audio_slot(const BinkMetadata& metadata) {
    if (!bink_audio_playable(metadata)) return 0;
    const std::uint64_t second = static_cast<std::uint64_t>(metadata.audio_rate) * metadata.audio_channels * 2U;
    const std::uint64_t slot = std::max<std::uint64_t>(metadata.audio_max, second) + 65536U;
    // Bounded by the 192 kHz stereo second plus slack, or by a header value we then refuse.
    if (slot > 16U * 1024U * 1024U) return 0;
    return static_cast<std::uint32_t>((slot + 15U) & ~std::uint64_t{15});
}
namespace movie_audio {
std::size_t append_stereo(const std::span<const std::int16_t> samples, const std::uint32_t channels,
                          std::vector<float>& out) {
    if (channels != 1 && channels != 2) return 0;
    const std::size_t frames = samples.size() / channels;
    out.reserve(out.size() + frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
        const float left = static_cast<float>(samples[i * channels]) / 32768.0F;
        const float right = channels == 2 ? static_cast<float>(samples[i * channels + 1]) / 32768.0F : left;
        out.push_back(left);
        out.push_back(right);
    }
    return frames;
}
double audio_seconds(const std::uint64_t pushed, const std::uint64_t queued, const std::uint32_t rate,
                     const double latency) {
    if (rate == 0 || queued >= pushed) return 0.0;
    return std::max(0.0, static_cast<double>(pushed - queued) / rate - latency);
}
double clock(const bool has_audio, const double audio, const double wall) {
    return has_audio ? std::max(audio, wall - wall_grace) : wall;
}
std::uint32_t due_frames(const double seconds, const std::uint32_t numerator, const std::uint32_t denominator,
                         const std::uint32_t total) {
    if (numerator == 0 || denominator == 0 || !(seconds >= 0.0)) return std::min<std::uint32_t>(1U, total);
    // Frame k starts at k * den / num; frames 0..floor(seconds * num / den) are due.
    const double started = std::floor(seconds * numerator / denominator + 1e-9) + 1.0;
    return started >= static_cast<double>(total) ? total : static_cast<std::uint32_t>(started);
}
bool finished(const double seconds, const std::uint32_t numerator, const std::uint32_t denominator,
              const std::uint32_t total) {
    if (numerator == 0 || denominator == 0) return true;
    return seconds + 1e-9 >= static_cast<double>(total) * denominator / numerator;
}
std::uint32_t peak(const std::span<const std::int16_t> samples) {
    std::uint32_t result = 0;
    for (const std::int16_t sample : samples)
        result = std::max<std::uint32_t>(result, static_cast<std::uint32_t>(std::abs(static_cast<std::int32_t>(sample))));
    return result;
}
} // namespace movie_audio
namespace {
// Joins retired workers away from gameplay; never join under the DLL loader lock.
class BinkReaper {
public:
    BinkReaper() : thread_([this] { run(); }) {}
    void retire(std::thread thread) {
        try {
            { std::lock_guard lock(mutex_); threads_.push_back(std::move(thread)); }
            wake_.notify_one();
        } catch (...) {
            // Allocation failure must not destroy a joinable thread.
            if (thread.joinable()) thread.detach();
        }
    }
private:
    void run() {
        for (;;) {
            std::thread retired;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [this] { return !threads_.empty(); });
                retired = std::move(threads_.front());
                threads_.pop_front();
            }
            if (retired.joinable()) retired.join();
        }
    }
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::thread> threads_;
    std::thread thread_;
};
BinkReaper& reaper() { static auto* instance = new BinkReaper; return *instance; }
} // namespace
struct BinkWorker::State {
    mutable std::mutex mutex;
    std::condition_variable wake;
    BinkFrame ready;
    bool pending{true}, decoding{}, has_frame{}, failed{}, stopping{};
    // Read-ahead mode only.
    bool ahead{};
    ReadAhead read_ahead;
    std::deque<BinkFrame> queue;
    std::size_t queued_bytes{};
    std::shared_ptr<std::atomic_bool> cancelled{std::make_shared<std::atomic_bool>(false)};
};
BinkWorker::BinkWorker(Factory factory, PrepareFrame prepare_frame) : state_(std::make_shared<State>()) {
    // Start the reaper at construction, never during gameplay teardown.
    (void)reaper();
    thread_ = std::thread([state = state_, factory = std::move(factory), prepare_frame = std::move(prepare_frame)]() mutable {
        run(std::move(state), std::move(factory), std::move(prepare_frame));
    });
}
BinkWorker::BinkWorker(Factory factory, ReadAhead read_ahead) : state_(std::make_shared<State>()) {
    (void)reaper();
    state_->ahead = true;
    state_->read_ahead = std::move(read_ahead);
    thread_ = std::thread([state = state_, factory = std::move(factory)]() mutable { run_ahead(std::move(state), std::move(factory)); });
}
BinkWorker::~BinkWorker() {
    {
        std::lock_guard lock(state_->mutex);
        state_->stopping = true;
        *state_->cancelled = true;
    }
    state_->wake.notify_one();
    // Cancellation wakes the owned worker; the reaper performs the join.
    if (thread_.joinable()) reaper().retire(std::move(thread_));
}
void BinkWorker::request() {
    {
        std::lock_guard lock(state_->mutex);
        if (state_->ahead || state_->failed || state_->stopping || state_->pending || state_->decoding || state_->has_frame) return;
        state_->pending = true;
    }
    state_->wake.notify_one();
}
bool BinkWorker::take(BinkFrame& frame) {
    std::unique_lock lock(state_->mutex);
    if (state_->ahead) {
        if (state_->queue.empty()) return false;
        frame = std::move(state_->queue.front());
        state_->queue.pop_front();
        state_->queued_bytes -= std::min(state_->queued_bytes, frame.rgba.size());
        lock.unlock();
        state_->wake.notify_one();
        return true;
    }
    if (!state_->has_frame) return false;
    frame = std::move(state_->ready);
    state_->has_frame = false;
    return true;
}
bool BinkWorker::failed() const {
    std::lock_guard lock(state_->mutex);
    return state_->failed;
}
void BinkWorker::run_ahead(std::shared_ptr<State> state, Factory factory) {
    const ReadAhead& ahead = state->read_ahead; // set before the thread starts, never changed
    try {
        auto decoder = factory(state->cancelled);
        if (!decoder) {
            std::lock_guard lock(state->mutex);
            state->failed = true;
            return;
        }
        std::uint32_t decoded = 0, total = 0;
        const auto room = [&] {
            return (total == 0 || decoded < total) && state->queue.size() < std::max<std::size_t>(1, ahead.frames)
                && (state->queue.empty() || state->queued_bytes < ahead.bytes);
        };
        for (;;) {
            bool decode = false;
            {
                std::unique_lock lock(state->mutex);
                state->wake.wait_for(lock, ahead.idle_period, [&] { return state->stopping || room(); });
                if (state->stopping) return;
                decode = room();
            }
            if (ahead.idle) ahead.idle();
            if (!decode) continue;
            BinkFrame frame;
            if (!decoder->next(frame)) {
                std::lock_guard lock(state->mutex);
                state->failed = true;
                return;
            }
            ++decoded;
            total = frame.total_frames;
            if (ahead.decoded) ahead.decoded(frame);
            {
                std::lock_guard lock(state->mutex);
                if (state->stopping) return;
                state->queued_bytes += frame.rgba.size();
                state->queue.push_back(std::move(frame));
            }
        }
    } catch (...) {
        std::lock_guard lock(state->mutex);
        state->failed = true;
    }
}
void BinkWorker::run(std::shared_ptr<State> state, Factory factory, PrepareFrame prepare_frame) {
    try {
        auto decoder = factory(state->cancelled);
        if (!decoder) {
            std::lock_guard lock(state->mutex);
            state->failed = true;
            return;
        }
        for (;;) {
            {
                std::unique_lock lock(state->mutex);
                state->wake.wait(lock, [&] { return state->pending || state->stopping; });
                if (state->stopping) return;
                state->pending = false;
                state->decoding = true;
            }
            BinkFrame frame;
            if (!decoder->next(frame)) {
                std::lock_guard lock(state->mutex);
                state->failed = true;
                return;
            }
            if (prepare_frame) prepare_frame(frame);
            {
                std::lock_guard lock(state->mutex);
                if (state->stopping) return;
                state->decoding = false;
                state->ready = std::move(frame);
                state->has_frame = true;
            }
        }
    } catch (...) {
        std::lock_guard lock(state->mutex);
        state->failed = true;
    }
}
} // namespace eawr::presentation::godot_backend
