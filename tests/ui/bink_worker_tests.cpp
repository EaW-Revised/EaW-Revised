#include "../../src/presentation/godot/ui/bink_movie.hpp"
#include "../../src/presentation/godot/ui/bink_protocol.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <functional>
#include <thread>

using namespace eawr::presentation::godot_backend;
namespace {
struct State {
    std::atomic<int> count{};
    std::atomic<bool> destroyed{};
    std::thread::id owner;
    std::mutex mutex;
    std::condition_variable changed;
    bool release_second{};
};
class Fake final : public BinkDecoder {
public:
    explicit Fake(std::shared_ptr<State> state) : state_(std::move(state)) { state_->owner = std::this_thread::get_id(); }
    ~Fake() override { if (state_->owner == std::this_thread::get_id()) {
        { std::lock_guard lock(state_->mutex); state_->destroyed = true; }
        state_->changed.notify_one();
    } }
    bool next(BinkFrame& frame) override {
        if (state_->owner != std::this_thread::get_id()) return false;
        const auto n = ++state_->count;
        if (n == 2) {
            std::unique_lock lock(state_->mutex);
            state_->changed.notify_one();
            state_->changed.wait(lock, [&] { return state_->release_second; });
        }
        frame = {1, 1, 30, 1, {static_cast<std::uint8_t>(n), 2, 3, 4}, {}, 0, 0, {}, 0, {}, 0, 0, false};
        return true;
    }
private:
    std::shared_ptr<State> state_;
};
// FES-16: a movie of `total` frames of 4 picture bytes and 2 sound samples each; counts its decodes.
struct AheadState {
    std::atomic<int> decodes{}, decoded_calls{}, idle_calls{}, off_thread{};
    std::thread::id main;
};
class AheadFake final : public BinkDecoder {
public:
    AheadFake(std::shared_ptr<AheadState> state, std::uint32_t total) : state_(std::move(state)), total_(total) {}
    bool next(BinkFrame& frame) override {
        const auto n = static_cast<std::uint32_t>(++state_->decodes);
        if (n > total_) return false;
        frame.width = 1; frame.height = 1; frame.rate_numerator = 30; frame.rate_denominator = 1;
        frame.rgba = {static_cast<std::uint8_t>(n), 0, 0, 0};
        frame.total_frames = total_;
        frame.pcm = {static_cast<std::int16_t>(n), static_cast<std::int16_t>(-static_cast<int>(n))};
        frame.audio_rate = 48000; frame.audio_channels = 2;
        return true;
    }
private:
    std::shared_ptr<AheadState> state_;
    std::uint32_t total_;
};
bool settle(const std::function<bool()>& done) {
    for (int i = 0; i < 2000; ++i) { if (done()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    return false;
}
BinkWorker::ReadAhead ahead_options(const std::shared_ptr<AheadState>& state, std::size_t frames, std::size_t bytes) {
    BinkWorker::ReadAhead ahead;
    ahead.frames = frames; ahead.bytes = bytes;
    ahead.decoded = [state](const BinkFrame&) { ++state->decoded_calls; if (std::this_thread::get_id() != state->main) ++state->off_thread; };
    ahead.idle = [state] { ++state->idle_calls; };
    ahead.idle_period = std::chrono::milliseconds(2);
    return ahead;
}
int read_ahead_contracts() {
    {
        // Decodes on its own up to the frame limit, feeds each frame from its own thread, and keeps topping up while it waits.
        const auto state = std::make_shared<AheadState>(); state->main = std::this_thread::get_id();
        BinkWorker worker([state](std::shared_ptr<std::atomic_bool>) { return std::make_unique<AheadFake>(state, 5); },
                          ahead_options(state, 3, 1024));
        if (!settle([&] { return state->decodes == 3 && state->idle_calls > 3; })) return 1;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (state->decodes != 3 || state->decoded_calls != 3 || state->off_thread != 3) return 2;
        worker.request(); // nothing to coalesce in this mode
        BinkFrame frame;
        if (!worker.take(frame) || frame.rgba[0] != 1 || frame.pcm.size() != 2) return 3;
        if (!settle([&] { return state->decodes == 4; })) return 4;
        // Taken in order, and never past the movie's last frame.
        for (std::uint8_t want = 2; want <= 5; ++want)
            if (!settle([&] { return worker.take(frame); }) || frame.rgba[0] != want) return 5;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (state->decodes != 5 || worker.failed() || worker.take(frame)) return 6;
        const int idle = state->idle_calls;
        if (!settle([&] { return state->idle_calls > idle + 3; })) return 7; // the sound is still topped up after the end
    }
    {
        // The picture-byte limit: 4 bytes a frame and 6 allowed leave two waiting (one always may).
        const auto state = std::make_shared<AheadState>(); state->main = std::this_thread::get_id();
        BinkWorker worker([state](std::shared_ptr<std::atomic_bool>) { return std::make_unique<AheadFake>(state, 10); },
                          ahead_options(state, 48, 6));
        if (!settle([&] { return state->decodes == 2; })) return 8;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (state->decodes != 2) return 9;
    }
    return 0;
}
bool wait_frame(BinkWorker& worker, BinkFrame& frame) {
    for (int i = 0; i < 2000; ++i) {
        if (worker.take(frame)) return true;
        if (worker.failed()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}
}
int main() {
    std::vector<std::byte> movie(56);
    movie[0] = std::byte{'B'}; movie[1] = std::byte{'I'}; movie[2] = std::byte{'K'}; movie[3] = std::byte{'i'};
    const auto put = [&](std::size_t offset, std::uint32_t value) {
        for (std::size_t i = 0; i < 4; ++i) movie[offset + i] = static_cast<std::byte>((value >> (8U * i)) & 0xffU);
    };
    put(4, 48); put(8, 1); put(12, 4); put(16, 1); put(20, 2); put(24, 3);
    put(28, 30); put(32, 1); put(44, 53); put(48, 56);
    BinkMetadata metadata;
    if (!admit_bink(movie, 1024, metadata) || metadata.width != 2 || metadata.frames != 1) return EXIT_FAILURE;
    if (admit_bink(std::span(movie).first(55), 1024, metadata)) return EXIT_FAILURE;
    put(44, 44);
    if (admit_bink(movie, 1024, metadata)) return EXIT_FAILURE;
    put(44, 53); put(40, 1);
    if (admit_bink(movie, 1024, metadata)) return EXIT_FAILURE;
    put(40, 0);
    // One audio-track descriptor moves the frame table; the video-only helper still admits it.
    movie.resize(68); put(4, 60); put(40, 1); put(56, 65); put(60, 68);
    if (!admit_bink(movie, 1024, metadata)) return EXIT_FAILURE;
    // #9022: track 0's header description (Bink 1: bound, then u16 rate and u16 flags, then id).
    if (metadata.audio_tracks != 1 || bink_audio_playable(metadata) || bink_audio_slot(metadata) != 0) return EXIT_FAILURE;
    put(44, 145920); put(48, 48000U | (0x7000U << 16U)); put(52, 0);
    if (!admit_bink(movie, 1024, metadata) || metadata.audio_max != 145920 || metadata.audio_rate != 48000
        || metadata.audio_channels != 2 || metadata.audio_bits != 16 || !bink_audio_playable(metadata)) return EXIT_FAILURE;
    // The larger of the bound and one second (192000 bytes at 48 kHz stereo), plus 64 KiB of slack.
    if (bink_audio_slot(metadata) != 192000U + 65536U) return EXIT_FAILURE;
    put(48, 44100U | (0x5000U << 16U)); // 16-bit mono
    if (!admit_bink(movie, 1024, metadata) || metadata.audio_channels != 1 || metadata.audio_bits != 16
        || bink_audio_slot(metadata) != ((145920U + 65536U + 15U) & ~15U)) return EXIT_FAILURE;
    put(48, 44100U | (0x3000U << 16U)); // 8-bit stereo: the picture still plays, silently
    if (!admit_bink(movie, 1024, metadata) || metadata.audio_bits != 8 || bink_audio_playable(metadata)) return EXIT_FAILURE;
    put(48, 0U | (0x7000U << 16U)); // no rate
    if (!admit_bink(movie, 1024, metadata) || bink_audio_playable(metadata)) return EXIT_FAILURE;
    put(48, 4000U | (0x7000U << 16U));
    if (!admit_bink(movie, 1024, metadata) || bink_audio_playable(metadata)) return EXIT_FAILURE;
    put(44, 53); put(48, 56);
    // The audio slot starts 64-byte aligned after the header, source and frame (the DLL's
    // decoder faults on a destination that is not 16-byte aligned).
    for (const auto& [source, output] : std::vector<std::pair<std::uint64_t, std::uint64_t>>{
             {1593988, 1920000}, {3653152, 1920000}, {0, 0}, {1, 24}, {64, 64}}) {
        const auto offset = bink_audio_offset(source, output);
        if (offset % 64 != 0 || offset < sizeof(BinkExchange) + source + output
            || offset >= sizeof(BinkExchange) + source + output + 64) return EXIT_FAILURE;
    }
    {
        namespace ma = movie_audio;
        std::vector<float> out;
        const std::vector<std::int16_t> stereo{-32768, 16384, 0, 32767};
        if (ma::append_stereo(stereo, 2, out) != 2 || out.size() != 4 || out[0] != -1.0F || out[1] != 0.5F
            || out[2] != 0.0F || out[3] != 32767.0F / 32768.0F) return EXIT_FAILURE;
        const std::vector<std::int16_t> mono{8192, -8192, 5};
        if (ma::append_stereo(mono, 1, out) != 3 || out.size() != 10 || out[4] != 0.25F || out[5] != 0.25F
            || out[6] != -0.25F || out[7] != -0.25F) return EXIT_FAILURE;
        if (ma::append_stereo(stereo, 3, out) != 0 || out.size() != 10) return EXIT_FAILURE;
        if (ma::append_stereo(std::vector<std::int16_t>{1, 2, 3}, 2, out) != 1) return EXIT_FAILURE; // odd tail dropped
        if (ma::peak(stereo) != 32768 || ma::peak(mono) != 8192 || ma::peak({}) != 0) return EXIT_FAILURE;
        // Heard = pushed - still queued, minus the output latency, never negative.
        if (ma::audio_seconds(44100, 0, 44100, 0.0) != 1.0 || ma::audio_seconds(88200, 44100, 44100, 0.5) != 0.5
            || ma::audio_seconds(100, 200, 44100, 0.0) != 0.0 || ma::audio_seconds(441, 0, 44100, 0.5) != 0.0
            || ma::audio_seconds(1, 0, 0, 0.0) != 0.0) return EXIT_FAILURE;
        // Audio leads; a late audio clock lags the wall by at most the grace; no audio = wall.
        if (ma::clock(true, 2.0, 1.0) != 2.0 || ma::clock(true, 0.0, 1.0) != 1.0 - ma::wall_grace
            || ma::clock(true, 0.9, 1.0) != 0.9 || ma::clock(false, 5.0, 1.0) != 1.0) return EXIT_FAILURE;
        // 29.97 (30000/1001): frame k starts at k * 1001 / 30000 s.
        if (ma::due_frames(0.0, 30000, 1001, 273) != 1 || ma::due_frames(1001.0 / 30000.0 - 1e-6, 30000, 1001, 273) != 1
            || ma::due_frames(1001.0 / 30000.0, 30000, 1001, 273) != 2 || ma::due_frames(1.0, 30000, 1001, 273) != 30
            || ma::due_frames(100.0, 30000, 1001, 273) != 273 || ma::due_frames(-1.0, 30000, 1001, 273) != 1
            || ma::due_frames(0.5, 30, 1, 10) != 10) return EXIT_FAILURE;
        // LucasArts: 225 frames at 10000000/333667 = 7.5075 s.
        if (ma::finished(7.5, 10000000, 333667, 225) || !ma::finished(225.0 * 333667.0 / 10000000.0, 10000000, 333667, 225)
            || !ma::finished(0.0, 0, 1, 5)) return EXIT_FAILURE;
    }
    movie.resize(56); put(4, 48); put(40, 0); put(44, 53); put(48, 56);
    if (admit_bink(movie, 57, metadata)) return EXIT_FAILURE;
    const auto bad_word = [&](std::size_t offset, std::uint32_t value) {
        const auto original = movie;
        put(offset, value);
        const bool rejected = !admit_bink(movie, 1024, metadata);
        movie = original;
        return rejected;
    };
    // Contract matrix: invalid declared length, counts, packet bounds, geometry,
    // time base, audio profile and first/terminal positions.
    for (const auto& [offset, value] : std::vector<std::pair<std::size_t, std::uint32_t>>{
             {4, 0xffffffffU}, {4, 47}, {4, 49}, {8, 0}, {8, 2}, {12, 0}, {12, 1},
             {12, 57}, {16, 0}, {16, 1'000'001}, {20, 0}, {20, 32768}, {24, 0},
             {24, 32768}, {28, 0}, {32, 0}, {40, 1}, {44, 44}, {44, 60},
             {48, 0}, {48, 52}, {48, 60}}) {
        if (!bad_word(offset, value)) return EXIT_FAILURE;
    }
    put(20, 0xfffffffeU); // Verified signed-width normalization.
    if (!admit_bink(movie, 1024, metadata) || metadata.width != 2) return EXIT_FAILURE;
    put(20, 2);
    put(16, 2); // The native bound may exceed the actual frame count.
    if (!admit_bink(movie, 1024, metadata)) return EXIT_FAILURE;
    put(16, 1);
    // Exercise each truncation boundary independently, including a cut table,
    // a cut first packet, and the final byte. The declared length stays intact.
    for (const std::size_t length : {0U, 3U, 4U, 8U, 43U, 44U, 48U, 51U, 52U, 53U, 55U})
        if (admit_bink(std::span(movie).first(length), 1024, metadata)) return EXIT_FAILURE;
    put(20, 32767);
    if (!admit_bink(movie, 1'000'000, metadata)) return EXIT_FAILURE;
    put(20, 2); put(24, 32767);
    if (!admit_bink(movie, 1'000'000, metadata)) return EXIT_FAILURE;
    put(24, 3);
    // Payload changes retain structural validity; the helper is the safety boundary.
    for (const auto value : {std::byte{0}, std::byte{255}, std::byte{0xa5}}) {
        movie[52] = value;
        if (!admit_bink(movie, 1024, metadata)) return EXIT_FAILURE;
    }
    // A two-frame file checks adjacent starts independently of the terminal.
    movie.resize(68);
    put(4, 60); put(8, 2); put(12, 8); put(16, 2); put(44, 57); put(48, 60); put(52, 68);
    if (!admit_bink(movie, 1024, metadata)) return EXIT_FAILURE;
    for (const auto value : {56U, 52U, 72U}) if (!bad_word(48, value)) return EXIT_FAILURE;
    if (!bad_word(52, 0) || !bad_word(52, 72)) return EXIT_FAILURE;
    const auto state = std::make_shared<State>();
    {
        BinkWorker worker([state](std::shared_ptr<std::atomic_bool>) { return std::make_unique<Fake>(state); });
        BinkFrame first;
        if (!wait_frame(worker, first) || first.rgba != std::vector<std::uint8_t>{1, 2, 3, 4}) return EXIT_FAILURE;
        // Snapshot only: this does not prove absence of delayed run-ahead.
        if (state->count != 1) return EXIT_FAILURE;
        worker.request();
        {
            std::unique_lock lock(state->mutex);
            if (!state->changed.wait_for(lock, std::chrono::seconds(2), [&] { return state->count == 2; })) return EXIT_FAILURE;
            state->release_second = true;
        }
        state->changed.notify_one();
        BinkFrame second;
        if (!wait_frame(worker, second) || second.rgba[0] != 2) return EXIT_FAILURE;
    }
    {
        std::unique_lock lock(state->mutex);
        if (!state->changed.wait_for(lock, std::chrono::seconds(2), [&] { return state->destroyed.load(); })) return EXIT_FAILURE;
    }
    if (state->owner == std::this_thread::get_id()) return EXIT_FAILURE;
    {
        BinkWorker worker([](std::shared_ptr<std::atomic_bool>) { return std::unique_ptr<BinkDecoder>{}; });
        BinkFrame ignored;
        if (wait_frame(worker, ignored) || !worker.failed()) return EXIT_FAILURE;
    }
    if (const int failed = read_ahead_contracts(); failed != 0) {
        std::cerr << "read-ahead contract " << failed << " failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "bink worker contracts passed\n";
    return EXIT_SUCCESS;
}
