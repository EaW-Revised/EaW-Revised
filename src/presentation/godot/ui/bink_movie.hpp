#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <vector>
#include <span>
#include <cstddef>
#include <atomic>
#include <chrono>
#include <deque>

namespace eawr::presentation::godot_backend {

struct BinkFrame {
    std::uint32_t width{}, height{}, rate_numerator{}, rate_denominator{};
    std::vector<std::uint8_t> rgba;
    std::shared_ptr<void> presentation_data;
    std::uint32_t selected_frame{}, total_frames{}, trace_first[3]{}, trace_last{};
    // #9022: this frame's audio (track 0), interleaved 16-bit samples; empty without audio or
    // when the movie has none for this frame (Bink front-loads the first frame).
    std::vector<std::int16_t> pcm;
    std::uint32_t audio_rate{}, audio_channels{};
    // The movie has an audio track the decoder could not open with the header's format.
    bool audio_unavailable{};
};

struct BinkMetadata {
    std::uint32_t width{}, height{}, frames{}, rate_numerator{}, rate_denominator{};
    // #9022: the audio track count and track 0's header description (Bink 1: per-track decoded
    // size bound, then rate and flags; flag 0x4000 = 16-bit, 0x2000 = stereo).
    std::uint32_t audio_tracks{}, audio_max{}, audio_rate{}, audio_channels{}, audio_bits{};
};
// Structural admission only: the compressed data can still be damaged. The player's Bink DLL decodes it in a child process,
// the movie decoder library (HMV-03, HMV-04) on the movie's own thread.
[[nodiscard]] bool admit_bink(std::span<const std::byte> bytes, std::uint64_t memory_budget,
                              BinkMetadata& metadata);

// #9022: whether track 0 is a format the viewer plays (16-bit, mono or stereo, 8-192 kHz).
[[nodiscard]] bool bink_audio_playable(const BinkMetadata& metadata);
// The parent's audio slot for track 0: the larger of the header's per-frame bound and one second
// of samples, plus slack for the decoder's own bound; 0 when track 0 is absent or not playable.
[[nodiscard]] std::uint32_t bink_audio_slot(const BinkMetadata& metadata);

// #9022: Godot-free pieces of startup-movie audio playback, unit-tested on their own.
namespace movie_audio {
// A late audio clock never holds the picture back by more than this (seconds): a stalled or
// missing audio device, or a decoder slower than real time, still plays the movie through.
// Our presentation choice, not a retail value.
inline constexpr double wall_grace = 0.25;
// Appends interleaved 16-bit samples (1 or 2 channels) as stereo float pairs (L, R) to `out`;
// mono is duplicated. Returns the number of stereo frames appended (0 for other channel counts).
std::size_t append_stereo(std::span<const std::int16_t> samples, std::uint32_t channels, std::vector<float>& out);
// Seconds of audio heard: frames handed to the output minus those still queued there, minus
// the output latency; never negative.
[[nodiscard]] double audio_seconds(std::uint64_t pushed, std::uint64_t queued, std::uint32_t rate, double latency);
// The movie clock: the audio clock when the movie has audio, but never more than wall_grace
// behind the wall clock; the wall clock alone otherwise.
[[nodiscard]] double clock(bool has_audio, double audio, double wall);
// How many frames are due at `seconds` (frame k starts at k * den / num), capped at `total`.
[[nodiscard]] std::uint32_t due_frames(double seconds, std::uint32_t numerator, std::uint32_t denominator,
                                       std::uint32_t total);
// The movie has run its length: the last frame was shown for its full period.
[[nodiscard]] bool finished(double seconds, std::uint32_t numerator, std::uint32_t denominator, std::uint32_t total);
// The largest absolute sample (0..32768).
[[nodiscard]] std::uint32_t peak(std::span<const std::int16_t> samples);
} // namespace movie_audio

// The backend and its source are owned and called only by the worker thread.
class BinkDecoder {
public:
    virtual ~BinkDecoder() = default;
    [[nodiscard]] virtual bool next(BinkFrame& frame) = 0;
};

using BinkSourceFactory = std::function<std::unique_ptr<BinkDecoder>(std::vector<std::byte>,
    std::shared_ptr<std::atomic_bool>)>;

class BinkWorker final {
public:
    using Factory = std::function<std::unique_ptr<BinkDecoder>(std::shared_ptr<std::atomic_bool>)>;
    using PrepareFrame = std::function<void(BinkFrame&)>;
    // FES-16, the startup movies: the worker decodes on its own, without request(), until `frames` frames or `bytes` of
    // pictures wait to be taken (at least one), and stops after the movie's last frame. `decoded` runs on the worker for
    // each frame as it is decoded; `idle` runs on it after each frame and at least every `idle_period` while it waits.
    // Neither may call back into the worker. The sound is fed from there, so a busy main thread cannot starve it.
    struct ReadAhead {
        std::size_t frames{1}, bytes{};
        std::function<void(const BinkFrame&)> decoded;
        std::function<void()> idle;
        std::chrono::milliseconds idle_period{10};
    };
    explicit BinkWorker(Factory factory, PrepareFrame prepare_frame = {});
    BinkWorker(Factory factory, ReadAhead read_ahead);
    ~BinkWorker();
    BinkWorker(const BinkWorker&) = delete;
    BinkWorker& operator=(const BinkWorker&) = delete;
    // Coalesces requests; at most one completed frame is retained. Does nothing in read-ahead mode.
    void request();
    // The oldest decoded frame, if any.
    [[nodiscard]] bool take(BinkFrame& frame);
    [[nodiscard]] bool failed() const;
private:
    struct State;
    static void run(std::shared_ptr<State> state, Factory factory, PrepareFrame prepare_frame);
    static void run_ahead(std::shared_ptr<State> state, Factory factory);
    std::shared_ptr<State> state_;
    std::thread thread_;
};

} // namespace eawr::presentation::godot_backend
