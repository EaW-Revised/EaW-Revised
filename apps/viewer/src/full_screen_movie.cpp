#include "full_screen_movie.hpp"

#include "audio_buses.hpp"
#include "bink_child.hpp"
#include "ui/movie_player.hpp"

#include "eawr/presentation/ui/loading_screen.hpp"
#include "eawr/vfs/vfs.hpp"

#include <godot_cpp/classes/audio_server.hpp>
#include <godot_cpp/classes/audio_stream_generator.hpp>
#include <godot_cpp/classes/audio_stream_generator_playback.hpp>
#include <godot_cpp/classes/audio_stream_player.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/video_stream_player.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace {

String text(std::string_view value) { return String::utf8(value.data(), static_cast<int64_t>(value.size())); }

// #9022: a movie's own sound (Bink track 0), on its own bus (the rig meters it). Owner 12-09
// (#10059): the movie is heard at the main (master) volume, so the bus sends into the master-slider
// bus (audio_buses::open_movie_bus, audio::movie_gain). The static debug-build read of 12-01
// (out/pw/9022-movie-audio/volume-query.md) found no slider reaching Bink's driver, so this is the owner's
// observed rule, not a verified retail mixer path (FES-16).
constexpr const char* movie_bus = audio_buses::movie_bus_name;
// FES-16: the decoded sound of one movie, shared by the movie's decoder thread (which adds each frame's samples as
// it decodes and tops the output up) and the main thread (which starts the output with the first picture and stops it).
// Every step holds the mutex, so the output has one writer at a time; close() ends the decoder's part for good.
class MovieSoundFeed final {
public:
    void add(const BinkFrame& frame) {
        std::lock_guard lock(mutex_);
        if (closed_) return;
        (void)movie_audio::append_stereo(frame.pcm, frame.audio_channels, pending_);
        peak_ = std::max(peak_, movie_audio::peak(frame.pcm));
        push_locked();
    }
    void pump() { std::lock_guard lock(mutex_); push_locked(); }
    void start(Ref<AudioStreamGeneratorPlayback> playback) { std::lock_guard lock(mutex_); if (!closed_) { playback_ = playback; push_locked(); } }
    void close() { std::lock_guard lock(mutex_); closed_ = true; playback_.unref(); }
    [[nodiscard]] bool empty() const { std::lock_guard lock(mutex_); return pending_.size() == read_; }
    [[nodiscard]] std::uint64_t pushed() const { std::lock_guard lock(mutex_); return pushed_; }
    [[nodiscard]] std::uint32_t peak() const { std::lock_guard lock(mutex_); return peak_; }
private:
    void push_locked() {
        if (closed_ || playback_.is_null()) return;
        const std::size_t waiting = (pending_.size() - read_) / 2;
        const auto room = static_cast<std::size_t>(std::max<int32_t>(0, playback_->get_frames_available()));
        const std::size_t count = std::min(waiting, room);
        if (count != 0) {
            PackedVector2Array buffer;
            buffer.resize(static_cast<int64_t>(count));
            Vector2* out = buffer.ptrw();
            for (std::size_t i = 0; i < count; ++i, read_ += 2) out[i] = Vector2(pending_[read_], pending_[read_ + 1]);
            (void)playback_->push_buffer(buffer);
            pushed_ += count;
        }
        if (read_ == pending_.size()) { pending_.clear(); read_ = 0; }
        else if (read_ > pending_.size() / 2) { pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(read_)); read_ = 0; }
    }
    mutable std::mutex mutex_;
    Ref<AudioStreamGeneratorPlayback> playback_;
    std::vector<float> pending_;
    std::size_t read_{};
    std::uint64_t pushed_{};
    std::uint32_t peak_{};
    bool closed_{};
};

// FES-16: how far a movie's decoder runs ahead of its picture (about 1 s of 800x600 frames), on top of the sound
// Bink itself puts in the first frame.
constexpr std::size_t read_ahead_frames = 48;
constexpr std::size_t read_ahead_bytes = std::size_t{64} << 20;

class MovieSound final {
public:
    MovieSound(Node& parent, std::string kind, std::string name, const std::uint32_t rate, const std::uint32_t channels,
                      std::shared_ptr<MovieSoundFeed> feed)
        : kind_(std::move(kind)), name_(std::move(name)), rate_(rate), channels_(channels), feed_(std::move(feed)) {
        // The saved levels reach the buses before the startup sequence (viewer_host_ready), so the first
        // frame already plays at the configured master; a run without them uses the default levels.
        (void)audio_buses::open_movie_bus();
        generator_.instantiate();
        generator_->set_mix_rate(static_cast<float>(rate));
        // Room for all the sound decoded ahead: Bink's own lead and the decoder's read-ahead (read_ahead_frames).
        generator_->set_buffer_length(2.0F);
        player_ = memnew(AudioStreamPlayer);
        player_->set_bus(movie_bus);
        player_->set_stream(generator_);
        player_id_ = static_cast<std::int64_t>(player_->get_instance_id());
        parent.add_child(player_);
    }
    ~MovieSound() {
        UtilityFunctions::print("EAWR ", text(kind_), " movie audio: ", text(name_), " rate=", static_cast<int64_t>(rate_),
                                " channels=", static_cast<int64_t>(channels_),
                                " pushed_seconds=", static_cast<double>(feed_->pushed()) / static_cast<double>(rate_),
                                " peak=", static_cast<int64_t>(feed_->peak()), " skips=", static_cast<int64_t>(skips_),
                                " complete=", complete_);
        // The decoder thread stops feeding before the output stops. Skip, end and mode exit all come here: the sound stops
        // with the picture.
        feed_->close();
        if (!UtilityFunctions::is_instance_id_valid(player_id_)) return; // went with the host's tree
        player_->stop();
        player_->queue_free();
    }
    MovieSound(const MovieSound&) = delete;
    MovieSound& operator=(const MovieSound&) = delete;
    // Starts the output with the first picture; from then on the decoder thread keeps it topped up.
    void start() {
        if (playback_.is_valid()) return;
        player_->play();
        playback_ = player_->get_stream_playback();
        if (playback_.is_null()) return;
        // The engine's playback keeps only a plain pointer to its generator, and the sound thread still reads it while
        // it fades the sound out after stop(). Without this reference the generator could be gone by then, and a
        // garbage sample rate there makes the sound thread loop for ever and freezes the game at its next sound.
        playback_->set_meta("generator", generator_);
        capacity_ = static_cast<std::uint64_t>(std::max<int32_t>(0, playback_->get_frames_available()));
        feed_->start(playback_);
    }
    void pump() { if (playback_.is_valid()) feed_->pump(); }
    [[nodiscard]] std::uint64_t queued() const {
        if (playback_.is_null()) return 0;
        const auto room = static_cast<std::uint64_t>(std::max<int32_t>(0, playback_->get_frames_available()));
        return capacity_ > room ? capacity_ - room : 0;
    }
    [[nodiscard]] double seconds() const {
        return movie_audio::audio_seconds(feed_->pushed(), queued(), rate_, AudioServer::get_singleton()->get_output_latency());
    }
    [[nodiscard]] bool drained() const { return feed_->empty() && queued() == 0; }
    // Underruns while the movie was still delivering samples (the tail after it is silence by design).
    void last_frame_shown() { if (playback_.is_valid()) skips_ = playback_->get_skips(); complete_ = true; }
private:
    std::string kind_, name_;
    std::uint32_t rate_{}, channels_{};
    std::shared_ptr<MovieSoundFeed> feed_;
    Ref<AudioStreamGenerator> generator_;
    Ref<AudioStreamGeneratorPlayback> playback_;
    AudioStreamPlayer* player_{};
    std::int64_t player_id_{};
    std::uint64_t capacity_{}, skips_{};
    bool complete_{};
};

// The largest rectangle with the picture's proportions in the middle of the window.
Rect2 fitted(const Vector2 window, const std::int64_t width, const std::int64_t height) {
    const auto rect = presentation::ui::fit_content(
        {static_cast<std::uint32_t>(std::max(0.0F, window.x)), static_cast<std::uint32_t>(std::max(0.0F, window.y))},
        {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)});
    return {Vector2(static_cast<float>(rect.x), static_cast<float>(rect.y)),
        Vector2(static_cast<float>(rect.width), static_cast<float>(rect.height))};
}

} // namespace

struct FullScreenMovie::State final {
    std::string kind, name;
    const vfs::Vfs* filesystem{};
    CanvasLayer* layer{};
    std::int64_t layer_id{};
    ColorRect* black{};
    TextureRect* picture{};
    Ref<ImageTexture> texture;
    std::unique_ptr<BinkWorker> worker;
    // Why this film's decoder did not open. Its worker writes it before it reports the failure, and nothing writes it after that.
    std::shared_ptr<std::string> why;
    std::unique_ptr<MovieSound> sound;
    std::shared_ptr<MovieSoundFeed> feed;
    BinkFrame held;
    std::uint32_t frames{}, total{}, taken{}, numerator{}, denominator{};
    double elapsed{};
    bool has_held{}, sound_noted{};
    // FES-16: skips a decoded movie that never shows a picture; when it started, for the first-picture log line.
    data::ui::StartupMovieWait wait;
    std::uint64_t opened_usec{};
    // When no decoder plays the movie (HMV-03), the movie cache's converted entry plays instead, silently.
    VideoStreamPlayer* cached{};
    std::unique_ptr<TextCrawl> crawl;

    void complain(const std::string_view problem) const {
        UtilityFunctions::printerr("EAWR ", text(kind), " movie ", text(problem), ": ", text(name));
    }
    // The movie's converted entry in the player's movie cache (EAWR_MOVIE_CACHE, else user://hud-movies; the HUD movies' cache
    // and converter, docs/ui/hud-movies.md). The cache keeps no sound.
    bool play_cached() {
        auto movie = data::ui::resolve_hud_movie(*filesystem, name);
        if (!movie) return false;
        String cache = OS::get_singleton()->get_environment("EAWR_MOVIE_CACHE");
        if (cache.is_empty()) cache = "user://hud-movies";
        auto player = attach_hud_movie(*black, movie.value(), cache, Rect2(Vector2(), black->get_size()), false);
        if (!player) return false;
        cached = player.value();
        crawl.reset(); // it runs with the decoder's pictures
        return true;
    }
    // TCR-01: a crawl that cannot be drawn never stops the movie.
    void open_crawl(const data::ui::MovieDefinition& movie, const MovieTexts& texts) {
        if (movie.text_crawl.empty()) return;
        crawl = std::make_unique<TextCrawl>(*picture, *filesystem, movie, texts);
        if (crawl->problem().empty()) return;
        UtilityFunctions::printerr("EAWR ", text(kind), " movie without its text crawl: ", text(name), ": ", text(crawl->problem()));
        crawl.reset();
    }
};

FullScreenMovie::FullScreenMovie(Node& host, std::string kind, const int layer) : state_(std::make_unique<State>()) {
    auto& state = *state_;
    state.kind = std::move(kind);
    state.layer = memnew(CanvasLayer);
    state.layer->set_layer(layer);
    state.layer_id = static_cast<std::int64_t>(state.layer->get_instance_id());
    host.add_child(state.layer);
    state.black = memnew(ColorRect);
    state.black->set_color(Color(0, 0, 0));
    state.black->set_mouse_filter(Control::MOUSE_FILTER_STOP);
    state.layer->add_child(state.black);
    state.picture = memnew(TextureRect);
    state.picture->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
    state.picture->set_stretch_mode(TextureRect::STRETCH_SCALE);
    state.picture->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    state.black->add_child(state.picture);
    state.black->set_size(host.get_viewport()->get_visible_rect().size);
}

FullScreenMovie::~FullScreenMovie() {
    auto& state = *state_;
    // The host's tree may already be gone, and this layer with it.
    const bool alive = UtilityFunctions::is_instance_id_valid(state.layer_id);
    if (!alive) { state.cached = nullptr; state.picture = nullptr; if (state.crawl) state.crawl->tree_gone(); }
    close();
    if (alive) state.layer->queue_free();
}

void FullScreenMovie::close() {
    auto& state = *state_;
    if (state.cached) { state.cached->queue_free(); state.cached = nullptr; }
    state.crawl.reset();
    state.sound.reset();
    if (state.feed) { state.feed->close(); state.feed.reset(); }
    state.worker.reset();
    state.why.reset(); // a worker that is still ending keeps its own
    state.texture.unref();
    state.frames = state.total = state.taken = state.numerator = state.denominator = 0;
    state.elapsed = 0;
    state.held = {};
    state.has_held = state.sound_noted = false;
    if (state.picture) state.picture->set_texture({});
}

std::uint32_t FullScreenMovie::frames() const { return state_->frames; }
bool FullScreenMovie::decoding() const { return state_->worker != nullptr; }

bool FullScreenMovie::open(const vfs::Vfs& filesystem, const data::ui::MovieDefinition& movie, BinkSourceFactory decoder,
    const MovieTexts& texts) {
    close();
    auto& state = *state_;
    state.name = movie.name;
    state.filesystem = &filesystem;
    auto source = filesystem.open(movie.file);
    if (!source || data::ui::movie_format(source.value()) != data::ui::MovieFormat::bink1) {
        state.complain("unavailable");
        return false;
    }
    if (!decoder) {
        if (state.play_cached()) return true;
        state.complain("unavailable without a movie decoder or a movie cache entry");
        return false;
    }
    // The decoder thread feeds the sound itself, so a busy main thread (the menu battle loads behind the startup movies)
    // cannot starve it; the picture follows the sound.
    state.feed = std::make_shared<MovieSoundFeed>();
    BinkWorker::ReadAhead ahead;
    ahead.frames = read_ahead_frames;
    ahead.bytes = read_ahead_bytes;
    ahead.decoded = [feed = state.feed](const BinkFrame& frame) { feed->add(frame); };
    ahead.idle = [feed = state.feed] { feed->pump(); };
    state.why = std::make_shared<std::string>();
    state.worker = std::make_unique<BinkWorker>([decoder = std::move(decoder), bytes = std::move(source).value(), why = state.why](std::shared_ptr<std::atomic_bool> cancelled) mutable {
        auto opened = decoder(std::move(bytes), std::move(cancelled));
        if (!opened) *why = take_bink_child_problem();
        return opened;
    }, std::move(ahead));
    state.open_crawl(movie, texts);
    state.wait.reset();
    state.opened_usec = Time::get_singleton()->get_ticks_usec();
    return true;
}

bool FullScreenMovie::service(const double delta) {
    auto& state = *state_;
    const Vector2 size = state.black->get_viewport()->get_visible_rect().size;
    state.black->set_size(size);
    if (state.cached) {
        const Ref<Texture2D> shown = state.cached->get_video_texture();
        if (shown.is_valid() && shown->get_width() > 0 && shown->get_height() > 0) {
            const auto rect = fitted(size, shown->get_width(), shown->get_height());
            state.cached->set_position(rect.position);
            state.cached->set_size(rect.size);
        }
        return state.cached->is_playing();
    }
    if (!state.worker) return false;
    if (state.texture.is_valid()) {
        const auto rect = fitted(size, state.texture->get_width(), state.texture->get_height());
        state.picture->set_position(rect.position);
        state.picture->set_size(rect.size);
    }
    // #9022, FES-16: one decoded frame waits here while the worker decodes ahead on its own and queues each frame's sound
    // as soon as it is decoded (Bink front-loads part of a second into the first frame); the picture follows the audio
    // clock.
    if (!state.has_held) {
        BinkFrame frame;
        if (state.worker->take(frame)) {
            if (frame.audio_unavailable && !std::exchange(state.sound_noted, true)) state.complain("audio unavailable");
            if (frame.audio_rate != 0 && !state.sound)
                state.sound = std::make_unique<MovieSound>(*state.layer, state.kind, state.name, frame.audio_rate, frame.audio_channels, state.feed);
            state.total = frame.total_frames;
            state.numerator = frame.rate_numerator; state.denominator = frame.rate_denominator;
            state.held = std::move(frame); state.has_held = true;
            ++state.taken;
        } else if (state.worker->failed()) {
            if (state.taken == 0 && state.play_cached()) { state.worker.reset(); return true; }
            const auto& why = *state.why;
            state.complain(why.empty() ? std::string("could not be decoded") : "could not be decoded (" + why + ")");
            return false;
        }
    }
    if (state.frames != 0) state.elapsed += delta;
    if (state.sound && state.frames != 0) state.sound->pump();
    const double clock = movie_audio::clock(state.sound != nullptr, state.sound ? state.sound->seconds() : 0.0, state.elapsed);
    const auto due = [&] { return movie_audio::due_frames(clock, state.numerator, state.denominator, state.total); };
    // After a stall of the main thread the picture goes straight to the frame that is due; the frames in between were heard.
    if (state.has_held && state.frames != 0) {
        BinkFrame next;
        while (due() > state.frames + 1 && state.worker->take(next)) { state.held = std::move(next); ++state.frames; ++state.taken; }
    }
    if (state.has_held && (state.frames == 0 || due() > state.frames)) {
        const BinkFrame& frame = state.held;
        PackedByteArray pixels; pixels.resize(static_cast<int64_t>(frame.rgba.size()));
        std::memcpy(pixels.ptrw(), frame.rgba.data(), frame.rgba.size());
        auto image = Image::create_from_data(static_cast<int32_t>(frame.width), static_cast<int32_t>(frame.height), false, Image::FORMAT_RGBA8, pixels);
        if (state.texture.is_null()) { state.texture = ImageTexture::create_from_image(image); state.picture->set_texture(state.texture); }
        else state.texture->update(image);
        state.held = {}; state.has_held = false;
        // The sound starts with the first picture.
        if (++state.frames == 1) {
            if (state.sound) state.sound->start();
            UtilityFunctions::print("EAWR ", text(state.kind), " movie first picture: ", text(state.name), " after_ms=",
                static_cast<int64_t>((Time::get_singleton()->get_ticks_usec() - state.opened_usec) / 1000));
        }
        if (state.frames == state.total && state.sound) state.sound->last_frame_shown();
    }
    if (state.crawl && state.frames != 0) state.crawl->show(state.frames, state.texture);
    // FES-16: a decoder that delivers nothing and reports nothing must not hold the game; handled as a failed decode.
    if (state.wait.overdue(delta, state.frames != 0)) {
        state.complain("showed no picture in time and is skipped");
        if (state.play_cached()) { state.worker.reset(); return true; }
        return false;
    }
    return !(state.total != 0 && state.frames == state.total
        && movie_audio::finished(clock, state.numerator, state.denominator, state.total)
        && (!state.sound || state.sound->drained()
            // the sound's tail plays out, but a stalled output never holds the game back
            || movie_audio::finished(state.elapsed - movie_audio::wall_grace, state.numerator, state.denominator, state.total)));
}

} // namespace eawr::presentation::godot_backend
