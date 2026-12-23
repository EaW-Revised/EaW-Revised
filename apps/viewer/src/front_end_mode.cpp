#include "front_end_mode.hpp"
#include "render_profile_viewport.hpp"
#include "letterbox_resize.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/build_label.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/text.hpp"

#include "attract_runner.hpp"
#include "console_gate.hpp"
#include "menu_timeline.hpp"
#include "memory_attribution.hpp"
#include "audio_buses.hpp"
#include "battle_content.hpp"
#include "campaign_setup_screen.hpp"
#include "story_selection_screen.hpp"
#include "profile_store.hpp"
#include "setup_profile_policy.hpp"
#include "camera_input.hpp"
#include "options_screen.hpp"
#include "lan_lobby_screen.hpp"
#include "saved_games.hpp"
#include "settings_store.hpp"
#include "ui/credits_view.hpp"
#include "ui/load_game_view.hpp"
#include "skirmish_setup_mode.hpp"
#include "viewer_path.hpp"
#include "bink_child.hpp"
#include "movie_library.hpp"
#include <godot_cpp/classes/video_stream_player.hpp>
#include "ui/movie_player.hpp"
#include "viewer_mounted_mods.hpp"
#include "viewer_exit_watchdog.hpp"
#include "ui/dialog_builder.hpp"
#include "ui/font_provider.hpp"
#include "ui/kit.hpp"
#include "ui/theme_builder.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/data/ui/dialog_catalog.hpp"
#include "eawr/data/ui/movie.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/audio/sfx.hpp"
#include "eawr/presentation/ui/campaign_setup.hpp"
#include "eawr/presentation/ui/front_end.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/loading_screen.hpp"
#include "eawr/presentation/ui/named_picture.hpp"
#include "eawr/presentation/ui/skirmish_setup.hpp"
#include "eawr/presentation/ui/theme.hpp"

#include <godot_cpp/classes/audio_server.hpp>
#include <godot_cpp/classes/audio_stream_generator.hpp>
#include <godot_cpp/classes/audio_stream_generator_playback.hpp>
#include <godot_cpp/classes/audio_stream_mp3.hpp>
#include <godot_cpp/classes/base_button.hpp>
#include <godot_cpp/classes/audio_stream_player.hpp>
#include <godot_cpp/classes/audio_stream_wav.hpp>
#include <godot_cpp/classes/canvas_item.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/item_list.hpp>
#include <godot_cpp/classes/v_scroll_bar.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <fstream>
#include <map>
#include <set>
#include <string_view>
#include <utility>

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace model = presentation::ui;
namespace {

#if defined(EAWR_VIEWER_DEBUG_BUILD) && EAWR_VIEWER_DEBUG_BUILD
constexpr model::FrontEndBuild front_end_build{true};
#else
constexpr model::FrontEndBuild front_end_build{};
#endif

String text(std::string_view value) { return String::utf8(value.data(), static_cast<int64_t>(value.size())); }
std::string utf8(const String& value) { return value.utf8().get_data(); }

std::string lower(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (const char c : value) out.push_back(c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return out;
}

bool same(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const char x, const char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}

std::string trim(std::string_view value) {
    return core::trim(value, core::xml_whitespace);
}

// FES-09: the events the dialogs' buttons play are the data's own: the registry names them, and a
// mod's override of the event changes the sound.
constexpr std::string_view hover_event = "GUI_Common_Dialog_Button_Hilight";
constexpr std::string_view press_event = "GUI_Common_Dialog_Button_Press";
// FES-03: every menu starts this music event when it opens.
constexpr std::string_view menu_music_event = "Main_Menu_Music_Event";

// The menus' sound: the main-menu music event (looping) and the dialog buttons' one-shots, read from
// the SFX and music event files of the loaded data. Presentation only.
class MenuAudio final {
public:
    MenuAudio(Node3D& host, const vfs::Vfs& filesystem, const data::Catalog& catalog) : filesystem_(&filesystem) {
        std::vector<const data::Definition*> definitions;
        for (const data::Definition& definition : catalog.definitions()) {
            if (definition.category == data::Category::sfx && definition.active) definitions.push_back(&definition);
        }
        std::stable_sort(definitions.begin(), definitions.end(), [](const data::Definition* a, const data::Definition* b) {
            return std::pair(a->registry_order, a->definition_order) < std::pair(b->registry_order, b->definition_order);
        });
        for (const data::Definition* definition : definitions) {
            std::vector<audio::Field> fields;
            for (const data::XmlNode& item : definition->root.children) fields.emplace_back(item.name, trim(item.raw_text));
            registry_.add(definition->id, fields, problems_);
        }
        if (auto document = data::load_document(filesystem, "data/xml/musicevents.xml")) {
            for (const data::XmlNode& node : document.value().root.children) {
                if (!same(node.name, "MusicEvent")) continue;
                std::string name;
                for (const data::XmlAttribute& attribute : node.attributes) {
                    if (same(attribute.name, "Name")) name = trim(attribute.value);
                }
                if (!same(name, menu_music_event)) continue;
                std::vector<audio::Field> fields;
                for (const data::XmlNode& item : node.children) fields.emplace_back(item.name, trim(item.raw_text));
                music_ = audio::parse_music_event(name, fields);
                have_music_ = true;
            }
        } else {
            problems_.push_back("data/xml/musicevents.xml: " + core::format_diagnostic(document.error()));
        }
        if (!have_music_ || music_.files.empty()) problems_.push_back(std::string(menu_music_event) + " names no playable file");
        // #3165: the run's shared buses (audio_buses.hpp), so the options sliders reach the menu's
        // sound. They exist from the viewer's start; a run without them gets them here at the
        // saved levels (FoC's 0.75 otherwise).
        if (!audio_buses::exist()) {
            const model::PlayerSettings* saved = ActiveSettings::get();
            audio_buses::ensure(saved != nullptr ? mix_levels(saved->audio) : audio::MixLevels{});
        }
        music_player_ = memnew(AudioStreamPlayer);
        music_player_->set_bus(audio_buses::names[audio_buses::music]);
        host.add_child(music_player_);
        for (auto& player : one_shots_) {
            player = memnew(AudioStreamPlayer);
            player->set_bus(audio_buses::names[audio_buses::sfx]);
            host.add_child(player);
        }
    }

    void set_music(const bool on) {
        if (on == music_on_) return;
        music_on_ = on;
        if (!on) {
            music_player_->stop();
            return;
        }
        start_music();
    }

    // FES-03: an event request on open starts a silent player, including an ended non-looping
    // mod track. A playing event keeps its track and phase; ordinary updates do not replay it.
    void start_music() {
        if (music_player_->is_playing()) return;
        if (!have_music_ || music_.files.empty()) return;
        if (!music_player_->get_stream().is_valid()) {
            const std::string file = lower(music_.files.front());
            if (auto bytes = filesystem_->open(audio::music_sample_path(file))) {
                PackedByteArray data;
                data.resize(static_cast<std::int64_t>(bytes.value().size()));
                std::memcpy(data.ptrw(), bytes.value().data(), bytes.value().size());
                Ref<AudioStreamMP3> stream;
                stream.instantiate();
                stream->set_data(data);
                stream->set_loop(music_.loop);
                if (stream->get_length() > 0.0) music_player_->set_stream(stream);
                else problems_.push_back("music " + file + ": undecodable");
            } else {
                problems_.push_back("music " + file + ": " + core::format_diagnostic(bytes.error()));
            }
        }
        // The event's own volume; the music and mix buses carry the sliders.
        music_player_->set_volume_db(static_cast<float>(UtilityFunctions::linear_to_db(music_.volume)));
        if (music_player_->get_stream().is_valid()) music_player_->play();
    }

    void play(const std::string_view event_name) {
        ++plays_;
        last_played_ = event_name;
        const audio::SfxEvent* event = registry_.find(event_name);
        if (event == nullptr) {
            problems_.push_back("sfx event " + std::string(event_name) + " is not in the data");
            return;
        }
        if (event->samples.empty()) return;
        const std::string& file = event->samples[next_sample_++ % event->samples.size()];
        Ref<AudioStreamWAV> stream = sample(file);
        if (!stream.is_valid()) return;
        auto* player = one_shots_[next_player_++ % one_shots_.size()];
        player->set_stream(stream);
        // Localized samples are speech, the rest effects: each plays on its slider's bus (#3165).
        player->set_bus(audio_buses::names[event->localized ? audio_buses::voice : audio_buses::sfx]);
        const double gain = event->min_volume / 100.0;
        player->set_volume_db(static_cast<float>(UtilityFunctions::linear_to_db(gain)));
        player->play();
    }

    [[nodiscard]] double music_position() const { return music_player_->get_playback_position(); }
    [[nodiscard]] bool music_playing() const { return music_player_->is_playing(); }
    [[nodiscard]] std::string music_bus() const { return utf8(String(music_player_->get_bus())); }
    [[nodiscard]] std::string music_file() const { return music_.files.empty() ? std::string{} : music_.files.front(); }
    [[nodiscard]] const std::vector<std::string>& problems() const { return problems_; }
    // How many one-shot events were asked for so far and the last one; the campaign walk checks what Start played.
    [[nodiscard]] std::size_t plays() const { return plays_; }
    [[nodiscard]] const std::string& last_played() const { return last_played_; }

private:
    Ref<AudioStreamWAV> sample(const std::string& name) {
        const auto found = samples_.find(name);
        if (found != samples_.end()) return found->second;
        Ref<AudioStreamWAV> stream;
        if (auto bytes = audio::open_sfx_sample(*filesystem_, name)) {
            std::string error;
            if (const auto pcm = audio::parse_wav(bytes.value(), error)) {
                PackedByteArray data;
                data.resize(static_cast<std::int64_t>(pcm->data.size()));
                std::memcpy(data.ptrw(), pcm->data.data(), pcm->data.size());
                stream.instantiate();
                stream->set_format(AudioStreamWAV::FORMAT_16_BITS);
                stream->set_mix_rate(static_cast<std::int32_t>(pcm->sample_rate));
                stream->set_stereo(pcm->channels == 2);
                stream->set_data(data);
            } else {
                problems_.push_back("sfx " + name + ": " + error);
            }
        } else {
            problems_.push_back("sfx " + name + ": " + core::format_diagnostic(bytes.error()));
        }
        samples_.emplace(name, stream);
        return stream;
    }

    const vfs::Vfs* filesystem_;
    std::size_t plays_{};
    std::string last_played_;
    audio::SfxRegistry registry_;
    audio::MusicEvent music_;
    bool have_music_{};
    bool music_on_{};
    AudioStreamPlayer* music_player_{};
    std::array<AudioStreamPlayer*, 4> one_shots_{};
    std::size_t next_player_{}, next_sample_{};
    std::map<std::string, Ref<AudioStreamWAV>> samples_;
    std::vector<std::string> problems_;
};

// #9022: a startup movie's own sound (Bink track 0), on its own bus (the rig meters it). Owner 12-09
// (#10059): the movie is heard at the main (master) volume, so the bus sends into the master-slider
// bus (audio_buses::open_movie_bus, audio::movie_gain). The static debug-build read of 12-01
// (out/pw/9022-movie-audio/volume-query.md) found no slider reaching Bink's driver, so this is the owner's
// observed rule, not a verified retail mixer path (FES-16).
constexpr const char* startup_movie_bus = audio_buses::movie_bus_name;
// FES-16: the decoded sound of one startup movie, shared by the movie's decoder thread (which adds each frame's samples as
// it decodes and tops the output up) and the main thread (which starts the output with the first picture and stops it).
// Every step holds the mutex, so the output has one writer at a time; close() ends the decoder's part for good.
class StartupSoundFeed final {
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

// FES-16: how far a startup movie's decoder runs ahead of its picture (about 1 s of 800x600 frames), on top of the sound
// Bink itself puts in the first frame.
constexpr std::size_t startup_read_ahead_frames = 48;
constexpr std::size_t startup_read_ahead_bytes = std::size_t{64} << 20;

class StartupMovieAudio final {
public:
    StartupMovieAudio(Node& parent, std::string name, const std::uint32_t rate, const std::uint32_t channels,
                      std::shared_ptr<StartupSoundFeed> feed)
        : name_(std::move(name)), rate_(rate), channels_(channels), feed_(std::move(feed)) {
        // The saved levels reach the buses before the startup sequence (viewer_host_ready), so the first
        // frame already plays at the configured master; a run without them uses the default levels.
        (void)audio_buses::open_movie_bus();
        generator_.instantiate();
        generator_->set_mix_rate(static_cast<float>(rate));
        // Room for all the sound decoded ahead: Bink's own lead and the decoder's read-ahead (startup_read_ahead).
        generator_->set_buffer_length(2.0F);
        player_ = memnew(AudioStreamPlayer);
        player_->set_bus(startup_movie_bus);
        player_->set_stream(generator_);
        parent.add_child(player_);
    }
    ~StartupMovieAudio() {
        UtilityFunctions::print("EAWR startup movie audio: ", text(name_), " rate=", static_cast<int64_t>(rate_),
                                " channels=", static_cast<int64_t>(channels_),
                                " pushed_seconds=", static_cast<double>(feed_->pushed()) / static_cast<double>(rate_),
                                " peak=", static_cast<int64_t>(feed_->peak()), " skips=", static_cast<int64_t>(skips_),
                                " complete=", complete_);
        // The decoder thread stops feeding before the output stops. Skip, end and mode exit all come here: the sound stops
        // with the picture.
        feed_->close();
        player_->stop();
        player_->queue_free();
    }
    StartupMovieAudio(const StartupMovieAudio&) = delete;
    StartupMovieAudio& operator=(const StartupMovieAudio&) = delete;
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
    std::string name_;
    std::uint32_t rate_{}, channels_{};
    std::shared_ptr<StartupSoundFeed> feed_;
    Ref<AudioStreamGenerator> generator_;
    Ref<AudioStreamGeneratorPlayback> playback_;
    AudioStreamPlayer* player_{};
    std::uint64_t capacity_{}, skips_{};
    bool complete_{};
};

void click(Vector2 position) {
    for (bool pressed : {true, false}) {
        Ref<InputEventMouseButton> event;
        event.instantiate();
        event->set_position(position);
        event->set_global_position(position);
        event->set_button_index(MOUSE_BUTTON_LEFT);
        event->set_pressed(pressed);
        Input::get_singleton()->parse_input_event(event);
    }
}

// FES-04: a menu dialog's gadget as the shell holds it.
struct Entry final {
    std::string id;
    Control* control{};
    BaseButton* button{};
    model::GadgetRule rule;
    bool hovered{};
};

struct Menu final {
    model::FrontEndScreen screen{};
    Control* frame{};
    std::vector<Entry> entries;
    ItemList* hint{};
    bool from_data{};
};

// A button of the project-authored fallback menu (FES-10 and the malformed-dialog case below).
struct FallbackButton final {
    const char* id;
    const char* caption_key;
};
struct FallbackMenu final {
    const char* title_key;
    std::vector<FallbackButton> buttons;
};

const FallbackMenu& fallback_menu(const model::FrontEndScreen screen) {
    static const FallbackMenu main_menu{"TEXT_MAIN_MENU", {
        {"IDC_MAIN_MENU_SINGLE_PLAYER_GAMES", "TEXT_BUTTON_SINGLE_PLAYER_GAMES"},
        {"IDC_MAIN_MENU_MULTIPLAYER", "TEXT_BUTTON_MULTIPLAYER"},
        {"IDC_LOAD_GAME_MAIN", "TEXT_BUTTON_LOAD_GAME"},
        {"IDC_OPTIONS", "TEXT_BUTTON_OPTIONS"},
        {"IDC_MAIN_MENU_EXIT2", "TEXT_BUTTON_EXIT_GAME"},
        {"IDC_MAIN_MENU_TUTORIAL", "TEXT_BUTTON_TUTORIAL"}}};
    static const FallbackMenu single_player{"TEXT_SINGLE_PLAYER_GAMES_MENU_TITLE", {
        {"IDC_NEW_CAMPAIGN_BUTTON", "TEXT_BUTTON_NEW_CAMPAIGN"},
        {"IDC_CUSTOM_CAMPAIGN_BUTTON", "TEXT_BUTTON_CUSTOM_CAMPAIGN"},
        {"IDC_SKIRMISH_GAMES_BUTTON", "TEXT_BUTTON_SKIRMISH"},
#if defined(EAWR_VIEWER_DEBUG_BUILD) && EAWR_VIEWER_DEBUG_BUILD
        {"IDC_DEBUG_LOAD_SKIRMISH_MAP_BUTTON", "TEXT_BUTTON_DEBUG_LOAD_SKIRMISH_MAP"},
#endif
        {"IDC_BACK_BUTTON_MAIN", "TEXT_BUTTON_BACK"}}};
    static const FallbackMenu multiplayer{"TEXT_MULTIPLAYER", {
        {"IDC_MULTIPLAYER_INTERNET_BUTTON", "TEXT_BUTTON_MULTIPLAYER_INTERNET"},
        {"IDC_MULTIPLAYER_LAN_BUTTON", "TEXT_BUTTON_MULTIPLAYER_LAN"},
        {"IDC_MAIN_OPTIONS_NETWORK", "TEXT_BUTTON_INTERNET_OPTIONS"},
        {"IDC_OK_MAIN", "TEXT_BUTTON_BACK"}}};
    switch (screen) {
    case model::FrontEndScreen::single_player: return single_player;
    case model::FrontEndScreen::multiplayer: return multiplayer;
    default: return main_menu;
    }
}

constexpr float canvas_width = 1280.0F;
constexpr float canvas_height = 720.0F;

// #9453: a box or dialog the front end raises is authored for the shell's 1280 by 720 canvas, where it sits in the
// middle. Its frame takes the menus' uniform letterbox scale and stays centred in the window, every frame it is open
// (the box and the load screen call this hook each frame). The modal backdrop behind the frame covers the window.
// A plain function (no captures): a box that outlives the front end calls nothing that was freed.
void fit_front_end_frame(Control& frame) {
    Viewport* viewport = frame.get_viewport();
    if (viewport == nullptr) return;
    // #9946: the frame is scaled by its transform, like the menus' root; its text is rasterised at the scale it is
    // drawn at (as the root does), not at the 1280 by 720 canvas size and stretched blurry. Set once, before the
    // first fit, so a window drag's text hold (which saves and restores the mode) sees the enabled mode.
    constexpr const char* oversampled = "eawr_frame_oversampled";
    if (!frame.has_meta(oversampled)) {
        frame.set_meta(oversampled, true);
        frame.set_oversampling_with_scale(CanvasItem::OVERSAMPLING_WITH_SCALE_ENABLED);
    }
    static_cast<void>(fit_letterbox_canvas_during_resize(frame, viewport->get_visible_rect().size,
                                                         Vector2(canvas_width, canvas_height)));
}

constexpr double fade_up_seconds = 2.0;

std::size_t menu_index(const model::FrontEndScreen screen) {
    switch (screen) {
    case model::FrontEndScreen::single_player: return 1;
    case model::FrontEndScreen::multiplayer: return 2;
    default: return 0;
    }
}

constexpr std::array<model::FrontEndScreen, 3> menu_screens{model::FrontEndScreen::main_menu,
    model::FrontEndScreen::single_player, model::FrontEndScreen::multiplayer};

bool is_menu(const model::FrontEndScreen screen) { return !model::dialog_name(screen).empty(); }

// Screens drawn over the menu backdrop by the shell itself (the menus, the campaign staging screen) or
// by a screen the shell opens on top of it (settings, load game): the demo battle and the menu music
// stay up behind them.
bool over_backdrop(const model::FrontEndScreen screen) {
    return is_menu(screen) || screen == model::FrontEndScreen::options || screen == model::FrontEndScreen::network_options || screen == model::FrontEndScreen::load_game
        || screen == model::FrontEndScreen::campaign_setup || screen == model::FrontEndScreen::tutorial_picker
        || screen == model::FrontEndScreen::story_selection || screen == model::FrontEndScreen::credits;
}

} // namespace

struct FrontEndMode::State final {
    explicit State(Options value) : options(std::move(value)) {}

    Options options;
    Node3D* host{};
    SkirmishSetupMode* setup{};
    SkirmishSetupMode::UiResources resources;
    std::string failure;
    CanvasLayer* layer{};
    ColorRect* backdrop{};
    TextureRect* overlay{};
    Control* root{};
    ColorRect* fade{};
    data::ui::StartupMovieSequence startup_sequence;
    CanvasLayer* startup_layer{};
    ColorRect* startup_black{};
    TextureRect* startup_picture{};
    Ref<ImageTexture> startup_texture;
    std::unique_ptr<BinkWorker> startup_worker;
    std::unique_ptr<StartupMovieAudio> startup_audio;
    std::shared_ptr<StartupSoundFeed> startup_feed;
    BinkFrame startup_held;
    std::uint32_t startup_frames{}, startup_total{}, startup_taken{}, startup_numerator{}, startup_denominator{};
    double startup_elapsed{};
    bool startup_has_held{}, startup_audio_noted{};
    bool startup_active{};
    // One log line per decoded startup movie: its longest main-thread frame and the longest step of the menu battle's
    // load behind it (FES-16: a frame longer than the sound decoded ahead leaves a gap).
    std::string startup_stats_name;
    std::uint64_t startup_last_usec{}, startup_longest_usec{};
    double startup_longest_preload{};
    // FES-16: skips a decoded movie that never shows a picture; when it started, for the first-picture log line.
    data::ui::StartupMovieWait startup_wait;
    std::uint64_t startup_opened_usec{};
    // When no decoder plays the movie (HMV-03), the movie cache's converted entry plays instead, silently.
    VideoStreamPlayer* startup_cached{};
    [[nodiscard]] bool startup_play_cached(std::string_view name);
    void startup_next();
    void startup_process(double delta);
    void startup_finish();
    std::optional<data::ui::TextDatabase> text_database;
    std::optional<data::ui::TextLookup> text_lookup;
    std::array<Menu, 3> menus;
    model::FrontEndNav nav;
    std::optional<model::FrontEndScreen> shown;
    // The settings screen (#2927): a node that leaves the tree itself when the player closes it.
    EawrOptionsScreen* options_screen{};
    // Godot frees the open screen with the host's children before this object is destroyed, so the
    // pointer is only trusted while the instance id is still valid.
    int64_t options_id{};
    bool options_open{};
    bool options_prewarm_done{};
    bool options_prewarm_failed{};
    EawrLoadGameScreen* load_screen{};
    int64_t load_id{};
    // FES-08: the credits screen the crest button opens (freed by the engine when it closes).
    EawrCreditsScreen* credits_screen{};
    int64_t credits_id{};
    bool campaign_started{};
    bool campaign_launching{}; // the delegated mode owns its report during synchronous startup
    // MNU-34: the custom-campaign staging screen, built from the loaded data; null when its data or
    // dialog could not be read (the single-player menu's entry is then off with the reason).
    std::unique_ptr<CampaignSetupScreen> campaign_screen;
    std::string campaign_problem;
    // FES-15: the tutorial-set picker, the same screen over the tutorial dialog; null when its data or dialog could not be read.
    std::unique_ptr<CampaignSetupScreen> tutorial_screen;
    std::string tutorial_problem;
    // WGP-72, MNU-33: the story campaign selection; null when its dialog could not be read (New Campaign is then off).
    std::unique_ptr<StorySelectionScreen> story_screen;
    std::string story_problem;
    // WGP-72: New Campaign's once-per-profile question whether to play a tutorial first. The profile is read and written
    // whole when the question is asked; scripted test runs use the file they name, or none.
    ProfileStore profile_store;
    bool profile_live{true};
    model::PlayerProfile scratch_profile; // the profile of a scripted run that names no file
    [[nodiscard]] model::PlayerProfile read_profile() const;
    void write_profile(const model::PlayerProfile& profile);
    EawrMessageBox* question_box{};
    int64_t question_id{};
    static inline std::optional<int64_t> question_answer; // the box's result signal lands here
    static void on_question_answer(const int64_t result) { question_answer = result; }
    void ask_tutorial_question();
    std::optional<int> poll_question();
    std::optional<int> poll_story();
    void build_story_screen();
    std::optional<int> run_story_test();
    // Reasons shown as tooltips of entries the shell turns off at run time; the rules hold views.
    std::deque<std::string> reasons;
    // A one-button notice box over the screen (a refused campaign or saved game start).
    EawrMessageBox* notice_box{};
    int64_t notice_id{};
    EawrMessageBox* quit_box{};
    int64_t quit_id{};
    // The quit box's answer (set by its result callback) and a held Escape that must not count as a new press.
    // quit_answer_none until the box answers, then the box's result.
    static constexpr int64_t quit_answer_none = -1;
    std::shared_ptr<int64_t> quit_answer;
    bool escape_swallow{};

    // Drops a screen the engine has already freed.
    [[nodiscard]] EawrOptionsScreen* live_options() {
        if (options_screen != nullptr && !UtilityFunctions::is_instance_id_valid(options_id)) options_screen = nullptr;
        return options_screen;
    }
    // The demo battle behind the menus (MAT-01, MAT-14). Its nodes are children of the host and go
    // with it; the runner checks their instance ids before it frees them.
    std::unique_ptr<AttractRunner> attract;
    // One start attempt per stretch of screens: attract off, or no map, is not retried every frame.
    bool attract_tried{};
    bool attract_started{};
    std::string attract_failure;
    bool front_end_ready{};
    // Godot stops child audio players as the tree exits, before the host's predelete report.
    bool music_playing{};
    std::string exit_reason;
    bool report_written{};
    bool report_ok{true};
    std::unique_ptr<MenuAudio> audio;
    bool escape_was_down{true};
    std::uint32_t frames{};
    std::uint32_t menu_test_frames{};
    std::uint32_t soak_frames{};
    std::uint64_t soak_start_usec{};
    double soak_start_cpu_ms{};
    std::uint64_t fade_started_ms{};
    bool fading{};
    std::vector<std::string> notes;
    // The battle round trip's script: the frame (of this screen's own frames) the battle started
    // after, and how many frames the shell has had since the battle handed the screen back.
    bool battle_started{};
    bool battle_left_setup{};
    // A game was left for the main menu (return_to_main_menu): the scripted runs have nothing more to walk.
    bool returned_to_menu{};
    std::uint32_t frames_after_battle{};

    bool build();
    void release_for_campaign();
    bool prepare_options(bool finish, bool data_only = false);
    void build_campaign_screen();
    void refresh_single_player();
    void refresh_main_menu();
    void build_tutorial_screen();
    std::filesystem::path save_directory() const;
    std::string restore_saved(const model::SavedGameRequest& request);
    void begin_campaign();
    void start_campaign(const model::CampaignStartRequest& request, const std::string& notice_title = "TEXT_BUTTON_CUSTOM_CAMPAIGN");
    // What every box and dialog this screen raises is built with: the catalogue, theme and text, and the frame fit.
    [[nodiscard]] MessageBoxContext box_context();
    void show_notice(const char* caption_key, const std::string& reason, const std::string& scrollable = {});
    [[nodiscard]] bool notice_open() const;
    // #8284: Escape on the main menu asks TEXT_QUIT_SURE (Yes / No) before quitting.
    void ask_quit();
    [[nodiscard]] bool quit_confirm_open() const;
    std::optional<int> poll_quit_confirm();
    std::optional<int> poll_campaign();
    std::optional<int> poll_tutorial();
    std::optional<int> run_campaign_test();
    std::size_t campaign_start_plays{}; // the menu audio's play count just before Start's press sound
    void report_start_sounds();
    std::optional<int> run_credits_test();
    std::uint8_t credits_stage{};
    std::optional<int> run_tutorial_test();
    void build_menu(model::FrontEndScreen screen);
    void build_fallback(Menu& menu, model::FrontEndScreen screen);
    void apply_rule(Entry& entry, std::string_view dialog);
    void load_overlay();
    void layout();
    void show_screen();
    std::optional<int> poll_menu(Menu& menu);
    std::optional<int> step(model::Step result);
    void update_hint(Menu& menu, const Entry& entry);
    std::optional<int> run_test();
    std::optional<int> run_lan_soak();
    std::optional<int> run_battle_test();
    [[nodiscard]] bool attract_wanted() const;
    bool start_attract();
    void preload_attract();
    void sync_attract();
    [[nodiscard]] bool backdrop_covered() const;
    void stop_attract(const char* reason);
    void log_attract(const char* label);
    void log_behind(const char* label) const;
    void log_menu(const char* label, const Menu& menu) const;
    void log_text_scale(const char* label, const Control* control, std::string_view id) const;
    void capture(const char* label) const;
    Entry* find_entry(Menu& menu, std::string_view id);
    [[nodiscard]] std::string caption(std::string_view key);
    [[nodiscard]] bool write_report() const;
};

void FrontEndMode::State::startup_finish() {
    startup_audio.reset();
    if (startup_feed) { startup_feed->close(); startup_feed.reset(); }
    startup_worker.reset();
    startup_cached = nullptr; // freed with the startup layer
    startup_active = false;
    if (startup_layer) { startup_layer->queue_free(); startup_layer = nullptr; }
    startup_black = nullptr; startup_picture = nullptr;
    fade_started_ms = Time::get_singleton()->get_ticks_msec();
    show_screen();
}

// A startup movie's converted entry in the player's movie cache (EAWR_MOVIE_CACHE, else user://hud-movies; the HUD movies'
// cache and converter, docs/ui/hud-movies.md), played under the startup layer. The cache keeps no sound.
bool FrontEndMode::State::startup_play_cached(const std::string_view name) {
    auto movie = data::ui::resolve_hud_movie(*resources.filesystem, name);
    if (!movie) return false;
    String cache = OS::get_singleton()->get_environment("EAWR_MOVIE_CACHE");
    if (cache.is_empty()) cache = "user://hud-movies";
    auto player = attach_hud_movie(*startup_black, movie.value(), cache, Rect2(Vector2(), startup_black->get_size()), false);
    if (!player) return false;
    startup_cached = player.value();
    return true;
}

void FrontEndMode::State::startup_next() {
    if (!startup_stats_name.empty())
        UtilityFunctions::print("EAWR startup movie frames: ", text(startup_stats_name), " shown=", static_cast<int64_t>(startup_frames),
                                " longest_frame_ms=", static_cast<int64_t>(startup_longest_usec / 1000),
                                " longest_battle_load_ms=", static_cast<int64_t>(startup_longest_preload * 1000.0));
    startup_stats_name.clear(); startup_longest_usec = 0; startup_longest_preload = 0;
    if (startup_cached) { startup_cached->queue_free(); startup_cached = nullptr; }
    startup_audio.reset();
    if (startup_feed) { startup_feed->close(); startup_feed.reset(); }
    startup_worker.reset(); startup_texture.unref(); startup_frames = 0; startup_total = 0; startup_taken = 0;
    startup_numerator = 0; startup_denominator = 0; startup_elapsed = 0;
    startup_held = {}; startup_has_held = false; startup_audio_noted = false;
    if (startup_picture) startup_picture->set_texture({});
    while (!startup_sequence.current().empty()) {
        const auto name = startup_sequence.current();
        auto definition = data::ui::resolve_startup_movie(*resources.filesystem, name);
        if (!definition) {
            UtilityFunctions::printerr("EAWR startup movie: ", text(core::format_diagnostic(definition.error())));
            startup_sequence.advance(); continue;
        }
        if (definition.value().file.empty()) { startup_sequence.advance(); continue; }
        auto source = resources.filesystem->open(definition.value().file);
        if (!source || data::ui::movie_format(source.value()) != data::ui::MovieFormat::bink1) {
            UtilityFunctions::printerr("EAWR startup movie unavailable: ", text(name));
            startup_sequence.advance(); continue;
        }
        startup_sequence.set_cannot_skip(definition.value().cannot_skip);
        auto decoder = hud_bink_factory(options.game_root);
        if (!decoder) {
            if (startup_play_cached(name)) return;
            UtilityFunctions::printerr("EAWR startup movie unavailable without a movie decoder or a movie cache entry: ", text(name));
            startup_sequence.advance(); continue;
        }
        // The decoder thread feeds the sound itself, so a busy main thread (the menu battle loads behind the movies)
        // cannot starve it; the picture follows the sound as before.
        startup_feed = std::make_shared<StartupSoundFeed>();
        BinkWorker::ReadAhead ahead;
        ahead.frames = startup_read_ahead_frames;
        ahead.bytes = startup_read_ahead_bytes;
        ahead.decoded = [feed = startup_feed](const BinkFrame& frame) { feed->add(frame); };
        ahead.idle = [feed = startup_feed] { feed->pump(); };
        startup_worker = std::make_unique<BinkWorker>([decoder = std::move(decoder), bytes = std::move(source).value()](std::shared_ptr<std::atomic_bool> cancelled) mutable {
            return decoder(std::move(bytes), std::move(cancelled));
        }, std::move(ahead));
        startup_stats_name = std::string(name);
        startup_wait.reset();
        startup_opened_usec = Time::get_singleton()->get_ticks_usec();
        return;
    }
    startup_finish();
}

void FrontEndMode::State::startup_process(const double delta) {
    const Vector2 size = host->get_viewport()->get_visible_rect().size;
    startup_black->set_size(size);
    if (startup_cached) {
        const Ref<Texture2D> picture = startup_cached->get_video_texture();
        if (picture.is_valid() && picture->get_width() > 0 && picture->get_height() > 0) {
            const auto rect = model::fit_content({static_cast<std::uint32_t>(std::max(0.0F, size.x)), static_cast<std::uint32_t>(std::max(0.0F, size.y))},
                {static_cast<std::uint32_t>(picture->get_width()), static_cast<std::uint32_t>(picture->get_height())});
            startup_cached->set_position(Vector2(static_cast<float>(rect.x), static_cast<float>(rect.y)));
            startup_cached->set_size(Vector2(static_cast<float>(rect.width), static_cast<float>(rect.height)));
        }
        if (!startup_cached->is_playing()) { startup_sequence.advance(); startup_next(); }
        return;
    }
    if (startup_texture.is_valid()) {
        const auto rect = model::fit_content({static_cast<std::uint32_t>(std::max(0.0F, size.x)), static_cast<std::uint32_t>(std::max(0.0F, size.y))},
            {static_cast<std::uint32_t>(startup_texture->get_width()), static_cast<std::uint32_t>(startup_texture->get_height())});
        startup_picture->set_position(Vector2(static_cast<float>(rect.x), static_cast<float>(rect.y)));
        startup_picture->set_size(Vector2(static_cast<float>(rect.width), static_cast<float>(rect.height)));
    }
    // #9022, FES-16: one decoded frame waits here while the worker decodes ahead on its own and queues each frame's sound
    // as soon as it is decoded (Bink front-loads part of a second into the first frame); the picture follows the audio
    // clock.
    if (!startup_has_held) {
        BinkFrame frame;
        if (startup_worker->take(frame)) {
            if (frame.audio_unavailable && !startup_audio_noted) {
                UtilityFunctions::printerr("EAWR startup movie audio unavailable: ", text(startup_sequence.current()));
                startup_audio_noted = true;
            }
            if (frame.audio_rate != 0 && !startup_audio)
                startup_audio = std::make_unique<StartupMovieAudio>(*startup_layer, std::string(startup_sequence.current()),
                                                                    frame.audio_rate, frame.audio_channels, startup_feed);
            startup_total = frame.total_frames;
            startup_numerator = frame.rate_numerator; startup_denominator = frame.rate_denominator;
            startup_held = std::move(frame); startup_has_held = true;
            ++startup_taken;
        } else if (startup_worker->failed()) {
            if (startup_taken == 0 && startup_play_cached(startup_sequence.current())) { startup_worker.reset(); return; }
            UtilityFunctions::printerr("EAWR startup movie could not be decoded: ", text(startup_sequence.current()));
            startup_sequence.advance(); startup_next();
            return;
        }
    }
    if (startup_frames != 0) startup_elapsed += delta;
    if (startup_audio && startup_frames != 0) startup_audio->pump();
    const double clock = movie_audio::clock(startup_audio != nullptr, startup_audio ? startup_audio->seconds() : 0.0,
                                            startup_elapsed);
    // After a stall of the main thread the picture goes straight to the frame that is due; the frames in between were heard.
    if (startup_has_held && startup_frames != 0) {
        const auto due = movie_audio::due_frames(clock, startup_numerator, startup_denominator, startup_total);
        BinkFrame next;
        while (due > startup_frames + 1 && startup_worker->take(next)) { startup_held = std::move(next); ++startup_frames; ++startup_taken; }
    }
    if (startup_has_held && (startup_frames == 0
            || movie_audio::due_frames(clock, startup_numerator, startup_denominator, startup_total) > startup_frames)) {
        const BinkFrame& frame = startup_held;
        PackedByteArray pixels; pixels.resize(static_cast<int64_t>(frame.rgba.size()));
        std::memcpy(pixels.ptrw(), frame.rgba.data(), frame.rgba.size());
        auto image = Image::create_from_data(static_cast<int32_t>(frame.width), static_cast<int32_t>(frame.height), false, Image::FORMAT_RGBA8, pixels);
        if (startup_texture.is_null()) { startup_texture = ImageTexture::create_from_image(image); startup_picture->set_texture(startup_texture); }
        else startup_texture->update(image);
        startup_held = {}; startup_has_held = false;
        // The sound starts with the first picture.
        if (++startup_frames == 1) {
            if (startup_audio) startup_audio->start();
            UtilityFunctions::print("EAWR startup movie first picture: ", text(startup_sequence.current()), " after_ms=",
                static_cast<int64_t>((Time::get_singleton()->get_ticks_usec() - startup_opened_usec) / 1000));
        }
        if (startup_frames == startup_total && startup_audio) startup_audio->last_frame_shown();
    }
    // FES-16: a decoder that delivers nothing and reports nothing must not hold the menu; handled as a failed decode.
    if (startup_wait.overdue(delta, startup_frames != 0)) {
        UtilityFunctions::printerr("EAWR startup movie showed no picture in time and is skipped: ",
                                   text(startup_sequence.current()));
        if (startup_play_cached(startup_sequence.current())) { startup_worker.reset(); return; }
        startup_sequence.advance(); startup_next();
        return;
    }
    if (startup_total != 0 && startup_frames == startup_total
        && movie_audio::finished(clock, startup_numerator, startup_denominator, startup_total)
        && (!startup_audio || startup_audio->drained()
            // the sound's tail plays out, but a stalled output never holds the menu back
            || movie_audio::finished(startup_elapsed - movie_audio::wall_grace, startup_numerator, startup_denominator, startup_total))) {
        startup_sequence.advance(); startup_next();
    }
}

bool FrontEndMode::State::write_report() const {
    if (options.report_path.empty()) return true;
    std::error_code error;
    const auto parent = options.report_path.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, error);
    std::ofstream output;
    if (!error) output.open(options.report_path, std::ios::binary | std::ios::trunc);
    if (!output) {
        UtilityFunctions::printerr("EAWR front end report output could not be opened");
        return false;
    }
    const auto json = eawr::viewer::camera_input::json_string_literal;
    const std::string& report_failure = failure.empty() ? attract_failure : failure;
    output << std::boolalpha
        << "{\n  \"schema_version\": 1,\n  \"status\": " << json(report_failure.empty() ? "ok" : "failed")
        << ",\n  \"failure\": " << json(report_failure)
        << ",\n  \"render_profile\": " << render_profile_report()
        << ",\n  \"front_end_ready\": " << front_end_ready
        << ",\n  \"current_screen\": " << json(model::to_string(nav.current()))
        << ",\n  \"attract_started\": " << attract_started
        << ",\n  \"attract_failed\": " << !attract_failure.empty()
        << ",\n  \"attract_failure\": " << json(attract_failure)
        << ",\n  \"music_playing\": " << music_playing
        << ",\n  \"frames\": " << frames
        << ",\n  \"exit_reason\": " << json(!failure.empty() ? "startup_failed" :
            !exit_reason.empty() ? exit_reason : "engine_shutdown")
        << ",\n  \"problems\": [";
    bool comma = false;
    const auto problem = [&](const std::string& value) {
        if (comma) output << ", ";
        output << json(value);
        comma = true;
    };
    for (const auto& note : notes) problem(note);
    if (audio) for (const auto& note : audio->problems()) problem(note);
    if (!attract_failure.empty()) problem(attract_failure);
    if (!failure.empty()) problem(failure);
    output << "]\n}\n";
    output.close();
    if (!output) {
        UtilityFunctions::printerr("EAWR front end report output could not be written");
        return false;
    }
    return true;
}

std::string FrontEndMode::State::caption(const std::string_view key) {
    return text_lookup ? data::ui::to_utf8(text_lookup->text(key)) : std::string(key);
}

// MAT-14: the menus, the settings screen and the staging screens keep the attract running; a start
// asked for on the staging screen ends it before the battle begins (MAT-13), and a staging screen
// the battle has hidden does not have it.
bool FrontEndMode::State::attract_wanted() const {
    if (!options.attract || campaign_started) return false;
    const auto screen = nav.current();
    // MNU-07 (owner 12-01): credits hold the loaded battle without running or drawing it.
    if (over_backdrop(screen)) return true;
    return setup != nullptr && setup->visible() && !setup->start_pending();
}

// MAT-22: the lobby screens, and the staging screen while its LAN connection is selected, draw an opaque
// backing over the battle.
bool FrontEndMode::State::backdrop_covered() const {
    const auto screen = nav.current();
    if (model::covers_backdrop(screen)) return true;
    if (screen == model::FrontEndScreen::credits) return true;
    return screen == model::FrontEndScreen::skirmish_setup && setup != nullptr && setup->visible() && setup->lan_selected();
}

void FrontEndMode::State::stop_attract(const char* reason) {
    const core::gc_load::Scope teardown("gc.attract_stop");
    if (attract && attract->running()) UtilityFunctions::print("EAWR front end attract stopped: ", reason);
    if (attract) attract->stop();
    attract_tried = false;
    if (backdrop != nullptr) backdrop->set_color(Color(0.0F, 0.0F, 0.0F));
    if (setup != nullptr) setup->scene_behind(false);
}

// Makes the runner and starts the battle once (attract_tried); true when a runner exists.
bool FrontEndMode::State::start_attract() {
    if (!attract) {
        AttractRunner::Options runner = AttractRunner::from_command_line();
        runner.game_root = options.game_root;
        runner.mod_root = options.mod_root;
        runner.profile = options.profile;
        runner.content = setup->content();
        runner.shaders = setup->shaders();
        // Only the front end's own flags apply; the standalone run's script and report do not.
        runner.report_path.clear();
        runner.capture_path.clear();
        runner.frames = 0;
        runner.steps.clear();
        attract = std::make_unique<AttractRunner>(std::move(runner));
    }
    if (!attract_tried) {
        attract_tried = true;
        MenuTimeline::mark("attract_start_begin");
        if (attract->start(*host)) {
            attract_started = true;
            UtilityFunctions::print("EAWR front end attract started");
        }
        else if (!attract->failure().empty())
            UtilityFunctions::printerr("EAWR front end attract: ", text(attract->failure()));
        MenuTimeline::mark("attract_start_end");
        MenuTimeline::report("attract_start_end");
    }
    return attract != nullptr;
}

// The menu's battle loads behind the startup movies, so the menu opens on it instead of on the black backdrop while it loads.
// It only loads there; it runs, draws and sounds from the menu's first frame on, through sync_attract.
void FrontEndMode::State::preload_attract() {
    if (!attract_wanted() || !start_attract()) return;
    attract->preload();
}

void FrontEndMode::State::sync_attract() {
    if (!attract_wanted()) {
        if (attract && (attract->running() || attract_tried))
            stop_attract(setup != nullptr && setup->start_pending() ? "game start" : "battle");
        return;
    }
    start_attract();
    // MAT-22: a screen with an opaque backing hides the battle, so it is held (not run, not drawn). #9087: so does a
    // window drag; the battle resumes where it stopped once the drag settles.
    attract->set_held(attract_held(backdrop_covered(), root_resize_settling()));
    if (attract->running()) {
        const bool focused = DisplayServer::get_singleton()->window_is_focused();
        // The menu is always a dialog for the attract: its keys are not the attract's (MAT-07).
        const bool main_menu = nav.current() == model::FrontEndScreen::main_menu;
        attract->set_front_end(true, main_menu);
        attract->process(host->get_process_delta_time(), true, main_menu, focused);
        // MAT-14: the selector keeps the battle visible; the LAN and Internet lobby/chat
        // screens supply their own opaque backing. Every menu return clears the shell backing.
        const model::FrontEndScreen screen = nav.current();
        backdrop->set_color(Color(0.0F, 0.0F, 0.0F, attract->held() ? 1.0F : 1.0F - attract->reveal_fraction()));
        setup->scene_behind(attract->visible() && screen != model::FrontEndScreen::lan_setup
            && screen != model::FrontEndScreen::online_setup && screen != model::FrontEndScreen::credits);
    }
    if (!attract->failure().empty()) attract_failure = attract->failure();
}

void FrontEndMode::State::log_attract(const char* label) {
    if (!attract || !attract->running()) {
        UtilityFunctions::print("EAWR front end attract ", label, ": running false");
        return;
    }
    const auto status = attract->status();
    UtilityFunctions::print("EAWR front end attract ", label, ": running true; units ", static_cast<int64_t>(status.units),
                            "; hud ", status.hud, "; input ", status.battle_input, "; camera_updates ",
                            static_cast<int64_t>(status.camera_updates), "; eye ", status.camera_eye[0], " ",
                            status.camera_eye[1], " ", status.camera_eye[2], "; first_eye ", status.camera_first_eye[0], " ",
                            status.camera_first_eye[1], " ", status.camera_first_eye[2]);
}

// MAT-14: what the staging screen's backing lets through, read from the rendered frame with the
// dialog's own controls hidden. Sampled on a grid; "differing" counts pixels off the flat backing.
void FrontEndMode::State::log_behind(const char* label) const {
    const auto image = host->get_viewport()->get_texture()->get_image();
    if (image.is_null()) {
        UtilityFunctions::print("EAWR front end behind ", label, ": unreadable");
        return;
    }
    const Color flat(0.018F, 0.027F, 0.055F);
    std::set<std::uint32_t> distinct;
    std::int64_t sampled = 0;
    std::int64_t differing = 0;
    for (int32_t y = 0; y < image->get_height(); y += 8) {
        for (int32_t x = 0; x < image->get_width(); x += 8) {
            const Color pixel = image->get_pixel(x, y);
            ++sampled;
            const float gap = std::max({std::abs(pixel.r - flat.r), std::abs(pixel.g - flat.g), std::abs(pixel.b - flat.b)});
            if (gap * 255.0F > 6.0F) ++differing;
            distinct.insert(pixel.to_rgba32() >> 2U);
        }
    }
    const bool scene = backdrop->is_visible() ? backdrop->get_color().a == 0.0F : setup->scene_visible();
    UtilityFunctions::print("EAWR front end behind ", label, ": scene ", scene, "; sampled ", sampled,
                            "; differing ", differing, "; distinct ", static_cast<int64_t>(distinct.size()));
}

bool FrontEndMode::State::build() {
    layer = memnew(CanvasLayer);
    layer->set_layer(9);
    host->add_child(layer);
    backdrop = memnew(ColorRect);
    backdrop->set_color(Color(0.0F, 0.0F, 0.0F));
    backdrop->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    layer->add_child(backdrop);
    overlay = memnew(TextureRect);
    overlay->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
    overlay->set_stretch_mode(TextureRect::STRETCH_SCALE);
    overlay->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    backdrop->add_child(overlay);
    root = memnew(Control);
    root->set_size(Vector2(canvas_width, canvas_height));
    root->set_theme(resources.theme);
    // The menus are laid out on a fixed canvas and scaled to the window by this node's transform; the
    // text is rasterised at the scale it is drawn at, not at the canvas size and stretched (#3176).
    root->set_oversampling_with_scale(CanvasItem::OVERSAMPLING_WITH_SCALE_ENABLED);
    backdrop->add_child(root);
    // The build line: the kit label and short commit of this build, in the upper-left corner of every menu. The
    // lower-left corner is the menus' own: a mod's dialog places its text there (outside the dialog's left edge).
    auto* build_line = memnew(EawrUiLabel);
    build_line->set_role("L_Text");
    build_line->set_text(text(core::build_label(core::build_identity())));
    build_line->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    build_line->set_position(Vector2(12.0F, 8.0F));
    build_line->set_size(Vector2(400.0F, 20.0F));
    root->add_child(build_line);
    fade = memnew(ColorRect);
    fade->set_color(Color(0.0F, 0.0F, 0.0F, 0.0F));
    fade->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    layer->add_child(fade);

    load_overlay();
    for (const auto screen : menu_screens) build_menu(screen);
    if (menus[0].frame == nullptr) {
        failure = "the front end built no main menu";
        return false;
    }
    return true;
}

// FES-09: the backdrop is the overlay texture the game constants name for the language, drawn over
// the screen (in the centred 16:9 box of the window, see layout()); the demo battle behind it is the AttractRunner's (sync_attract), and the
// backdrop turns transparent while it runs.
void FrontEndMode::State::load_overlay() {
    if (!resources.game_constants) {
        notes.push_back("game constants unavailable; no menu overlay");
        return;
    }
    std::string name;
    for (const data::XmlNode& node : resources.game_constants->children) {
        if (!same(node.name, "Localized_Menu_Overlay")) continue;
        const auto comma = node.raw_text.find(',');
        if (comma == std::string::npos) continue;
        if (same(trim(node.raw_text.substr(0, comma)), options.language)) name = trim(node.raw_text.substr(comma + 1));
    }
    if (name.empty()) {
        notes.push_back("game constants name no menu overlay for " + options.language);
        return;
    }
    // The overlay name goes through the shared asset-name rule: as authored, then its stem with the sibling
    // extensions, so a name that ships as another image file still loads. A miss is reported once as
    // EAWR-ASSET-NAME-0001.
    const model::NamedPicture picture = model::load_named_picture(*resources.filesystem, name, "main menu overlay");
    if (!picture.texture) {
        notes.push_back("menu overlay " + name + (picture.logical_path.empty() ? " is not in the data" : ": " + picture.problem));
        return;
    }
    std::string problem;
    Ref<Image> image = texture_image(*picture.texture, problem);
    if (image.is_valid()) {
        overlay->set_texture(ImageTexture::create_from_image(image));
        return;
    }
    notes.push_back("menu overlay " + name + ": " + problem);
}

void FrontEndMode::State::build_menu(const model::FrontEndScreen screen) {
    Menu& menu = menus[menu_index(screen)];
    menu.screen = screen;
    const std::string dialog_name(model::dialog_name(screen));
    const data::ui::Dialog* found = resources.dialogs->script.find(dialog_name);
    if (found == nullptr) {
        // A mod's malformed dialog is rejected on its own (EAWR-UI-0201) and the rest parse. The
        // menu cannot be left without its buttons, so a project-authored column stands in for it.
        notes.push_back(dialog_name + " is not in the catalogue (rejected or removed by the data); "
                        "using the project-authored fallback menu");
        build_fallback(menu, screen);
        return;
    }
    BuiltDialog built = build_dialog(*found, *resources.theme_model, text_lookup ? &*text_lookup : nullptr,
                                     model::Placement::upper_right);
    root->add_child(built.frame);
    built.frame->hide();
    menu.frame = built.frame;
    menu.from_data = true;
    for (const BuiltGadget& gadget : built.gadgets) {
        if (gadget.control == nullptr) continue;
        Entry entry;
        entry.id = gadget.id;
        entry.control = gadget.control;
        entry.button = Object::cast_to<BaseButton>(gadget.control);
        const model::GadgetFacts facts{gadget.kind == "button"};
        entry.rule = model::gadget_rule(screen, gadget.id, facts, front_end_build);
        if (entry.rule.kind == model::GadgetKind::hint) {
            menu.hint = Object::cast_to<ItemList>(gadget.control);
        }
        menu.entries.push_back(std::move(entry));
    }
    for (Entry& entry : menu.entries) apply_rule(entry, dialog_name);
}

void FrontEndMode::State::build_fallback(Menu& menu, const model::FrontEndScreen screen) {
    const FallbackMenu& spec = fallback_menu(screen);
    constexpr float width = 300.0F;
    constexpr float step_y = 36.0F;
    auto* frame = memnew(EawrUiFrame);
    const float height = 56.0F + step_y * static_cast<float>(spec.buttons.size());
    frame->set_size(Vector2(width, height));
    frame->set_position(Vector2(canvas_width - width, 260.0F));
    frame->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    frame->hide();
    root->add_child(frame);
    menu.frame = frame;
    auto* title = memnew(EawrUiLabel);
    title->set_role("L_Text");
    title->set_text(text(caption(spec.title_key)));
    title->set_alignment(HORIZONTAL_ALIGNMENT_CENTER);
    title->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    title->set_position(Vector2(20, 14));
    title->set_size(Vector2(width - 40, 20));
    frame->add_child(title);
    float y = 46.0F;
    for (const FallbackButton& spec_button : spec.buttons) {
        auto* button = memnew(EawrUiButton);
        button->set_text(text(caption(spec_button.caption_key)));
        button->set_toggle_mode(true);
        button->set_position(Vector2(32, y));
        button->set_size(Vector2(width - 64, 24));
        frame->add_child(button);
        y += step_y;
        Entry entry;
        entry.id = spec_button.id;
        entry.control = button;
        entry.button = button;
        entry.rule = model::gadget_rule(screen, entry.id, {true}, front_end_build);
        menu.entries.push_back(std::move(entry));
    }
    for (Entry& entry : menu.entries) apply_rule(entry, std::string(model::dialog_name(screen)));
}

void FrontEndMode::State::apply_rule(Entry& entry, const std::string_view dialog) {
    switch (entry.rule.kind) {
    case model::GadgetKind::hidden:
        entry.control->hide();
        break;
    case model::GadgetKind::disabled:
        // FES-05: the retail button stays, disabled; the reason goes in the tooltip and the log.
        if (entry.button != nullptr) entry.button->set_disabled(true);
        entry.control->set_tooltip_text(text(entry.rule.reason));
        UtilityFunctions::print("EAWR front end: ", text(dialog), " ", text(entry.id), " disabled: ", text(entry.rule.reason));
        break;
    case model::GadgetKind::hint:
        entry.control->hide();
        // #10811 (FES-18): the list only shows text. The original hands a press to every gadget under the pointer, so a
        // hint list laid over buttons (a mod's layout) takes nothing from them.
        entry.control->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        if (auto* list = Object::cast_to<ItemList>(entry.control))
            list->get_v_scroll_bar()->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        break;
    default:
        break;
    }
    if (entry.button != nullptr && entry.rule.kind != model::GadgetKind::disabled) {
        entry.button->set_toggle_mode(true);
        entry.button->set_focus_mode(Control::FOCUS_NONE);
    }
}

void FrontEndMode::State::layout() {
    const Vector2 size = host->get_viewport()->get_visible_rect().size;
    backdrop->set_size(size);
    // FES-09 deviation (UI-L6, legacy #9844): the overlay keeps its authored 16:9 look in the largest centred 16:9 box
    // of the window, the backdrop (black or the demo battle) shows around it; at 16:9 the box is the whole
    // window, so that output is unchanged. It follows the window every frame, like the menus' letterbox fit.
    const model::PixelRect box = model::fit_16x9({static_cast<std::uint32_t>(std::max(0.0F, size.x)),
                                                  static_cast<std::uint32_t>(std::max(0.0F, size.y))});
    overlay->set_position(Vector2(static_cast<float>(box.x), static_cast<float>(box.y)));
    overlay->set_size(Vector2(static_cast<float>(box.width), static_cast<float>(box.height)));
    fade->set_size(size);
    static_cast<void>(fit_letterbox_canvas_during_resize(*root, size, Vector2(canvas_width, canvas_height)));
}

void FrontEndMode::State::show_screen() {
    const model::FrontEndScreen screen = nav.current();
    if (shown && *shown == screen) return;
    const bool was_setup = shown && !over_backdrop(*shown);
    // MNU-34: the campaign staging screen closes when the shell leaves it (Back or Start).
    if (shown && *shown == model::FrontEndScreen::campaign_setup && campaign_screen) {
        campaign_screen->close();
        if (options.campaign_previewed) options.campaign_previewed(std::nullopt);
    }
    if (shown && *shown == model::FrontEndScreen::tutorial_picker && tutorial_screen) {
        tutorial_screen->close();
        if (options.campaign_previewed) options.campaign_previewed(std::nullopt);
    }
    if (shown && *shown == model::FrontEndScreen::story_selection && story_screen) story_screen->close();
    shown = screen;
    UtilityFunctions::print("EAWR front end screen: ", text(model::to_string(screen)));
    for (Menu& menu : menus) {
        if (menu.frame != nullptr) menu.frame->set_visible(menu.screen == screen);
    }
    backdrop->set_visible(over_backdrop(screen));
    // FES-03, WGP-40: request the event on open, preserving an already playing track.
    if (audio && (is_menu(screen) || screen == model::FrontEndScreen::campaign_setup
                  || screen == model::FrontEndScreen::tutorial_picker || screen == model::FrontEndScreen::story_selection))
        audio->start_music(); // MNU-33: the story selection keeps the main-menu music

    if (was_setup) setup->leave();
    switch (screen) {
    case model::FrontEndScreen::skirmish_setup:
        setup->enter(false);
        break;
    case model::FrontEndScreen::lan_setup:
        setup->enter(true);
        break;
    case model::FrontEndScreen::online_setup:
        setup->enter_online(ActiveSettings::get() ? ActiveSettings::get()->network : SettingsStore{options.settings_file}.load().settings.network);
        break;
    case model::FrontEndScreen::single_player:
        refresh_single_player();
        break;
    case model::FrontEndScreen::tutorial_picker:
        if (tutorial_screen) tutorial_screen->open();
        else static_cast<void>(nav.back());
        break;
    case model::FrontEndScreen::campaign_setup:
        if (campaign_screen) campaign_screen->open();
        else static_cast<void>(nav.back());
        break;
    case model::FrontEndScreen::story_selection:
        if (story_screen) story_screen->open();
        else static_cast<void>(nav.back());
        break;
    case model::FrontEndScreen::load_game: {
        LoadGameContext context;
        context.boxes = box_context();
        context.store = ViewerPath{utf8(OS::get_singleton()->get_user_data_dir())}.native() / "replays";
        context.saves = std::make_shared<viewer::ProgressiveDirectorySavedGameStore>(save_directory());
        context.launcher = [this](const model::SavedGameRequest& request) { return restore_saved(request); };
        // #9023: the same mods block the multiplayer dialog shows, read once off the UI thread.
        context.save_details = [block = std::make_shared<viewer::SavedGameModBlock>(save_directory())](std::string_view name) {
            return block->text(name, mounted_mod_description().value_or(mods::ModDescription{}), installed_mod_name);
        };
        context.review_ready = [] { return mounted_mods_ready(); };
        context.review_wait_lease = [] { return mods::ContentDigests::screen_wait_lease(); };
        context.review_progress = [] {
            const auto progress = mounted_mods_progress();
            return progress.files_total == 0 ? std::string("reading mod folders")
                : std::to_string(progress.files_done) + " of " + std::to_string(progress.files_total) + " mod files hashed";
        };
        context.review_save = [](const model::SavedGameRequest& request) {
            const auto mounted = mounted_mod_description().value_or(mods::ModDescription{});
            return std::async(std::launch::async, [request, mounted] {
                return viewer::saved_game_mod_prompt(request, mounted, installed_mod_name);
            });
        };
        load_screen = memnew(EawrLoadGameScreen);
        load_id = static_cast<int64_t>(load_screen->get_instance_id());
        if (!load_screen->open(*host, context)) {
            UtilityFunctions::printerr("EAWR front end load screen: ", text(load_screen->failure()));
            memdelete(load_screen);
            load_screen = nullptr;
            static_cast<void>(nav.back());
        }
        break;
    }
    case model::FrontEndScreen::credits: {
        // FES-08, MNU-07: the credits roll over the menus' place; its end or a skip pops back to the menu that
        // opened it. The front end keeps no movie cache: without a movie decoder the roll plays over the plain backdrop.
        CreditsContext context;
        context.filesystem = resources.filesystem;
        context.fonts = resources.fonts;
        context.language = options.language;
        context.viewport_size = host->get_viewport()->get_visible_rect().size;
        context.movie_decoder = hud_bink_factory(options.game_root);
        context.decoder_notice = MovieLibrary::installed() != nullptr;
        credits_screen = memnew(EawrCreditsScreen);
        credits_id = static_cast<int64_t>(credits_screen->get_instance_id());
        if (!credits_screen->show(*host, context)) {
            UtilityFunctions::printerr("EAWR front end credits: ", text(credits_screen->failure()));
            memdelete(credits_screen);
            credits_screen = nullptr;
            static_cast<void>(nav.back());
        }
        break;
    }
    case model::FrontEndScreen::network_options:
    case model::FrontEndScreen::options: {
        options_prewarm_failed = false;
        static const bool timing = OS::get_singleton()->has_environment("EAWR_OPTIONS_TIMING");
        if (!options_prewarm_done && timing)
            UtilityFunctions::print("EAWR options timing fallback");
        if (!prepare_options(true)) {
            static_cast<void>(nav.back());
            break;
        }
        options_screen->show(*host, screen == model::FrontEndScreen::network_options ? EawrOptionsScreen::Page::network : EawrOptionsScreen::Page::hub);
        options_open = true;
        break;
    }
    default:
        break;
    }
}

std::filesystem::path FrontEndMode::State::save_directory() const {
    return options.save_directory.empty()
        ? ViewerPath{utf8(OS::get_singleton()->get_user_data_dir())}.native() / "saves" : options.save_directory;
}

// #8590: the shell and the setup screen stay alive behind a campaign, hidden. What they hold only for drawing the menu
// (the CPU copy of the UI atlas page, one in the setup screen and one in the settings screen's prewarm) is released
// before the campaign builds; the first screen that needs it afterwards reads it again from the data.
void FrontEndMode::State::release_for_campaign() {
    MemoryAttribution::load_detail("menu.release.before", 0, 0);
    std::uint64_t bytes = setup != nullptr ? setup->release_for_campaign() : 0;
    // A settings screen the player has open is in use; the prewarmed one is idle.
    if (live_options() != nullptr) bytes += options_screen->release_images();
    MemoryAttribution::load_detail("menu.release.after", 0, 0);
    UtilityFunctions::print("EAWR front end released menu images: ", static_cast<int64_t>(bytes), " bytes");
}

// The demo battle ends and the menus leave the frame once a campaign owns it.
void FrontEndMode::State::begin_campaign() {
    campaign_started = true;
    backdrop->hide();
    overlay->hide();
    fade->hide();
    if (audio) audio->set_music(false);
}

// MNU-39: Load hands a saved game to the host's launcher; an empty answer accepts it.
std::string FrontEndMode::State::restore_saved(const model::SavedGameRequest& request) {
    stop_attract("saved game restore");
    release_for_campaign();
    campaign_launching = true;
    const std::string refusal = options.saved_game_launcher
        ? options.saved_game_launcher(request) : "The saved game launcher is unavailable.";
    campaign_launching = false;
    if (refusal.empty()) begin_campaign();
    else UtilityFunctions::print("EAWR front end saved game restore refused: ", text(refusal));
    return refusal;
}

// MNU-34, WGP-29: the demo battle stops, then the host starts the chosen campaign.
void FrontEndMode::State::start_campaign(const model::CampaignStartRequest& request, const std::string& notice_title) {
    core::gc_load::trace.begin("sp_start", true);
    core::gc_load::detail = OS::get_singleton()->get_cmdline_user_args().has("--eawr-load-detail");
    stop_attract("campaign start");
    release_for_campaign();
    campaign_launching = true;
    const std::string refusal = options.campaign_launcher
        ? options.campaign_launcher(request) : "The campaign launcher is unavailable.";
    campaign_launching = false;
    if (refusal.empty()) {
        begin_campaign();
        if (!options.campaign_test.empty()) report_start_sounds();
        UtilityFunctions::print("EAWR front end campaign started: ", text(request.campaign), "; faction ",
                                text(request.faction), "; difficulty ", text(request.difficulty));
        return;
    }
    UtilityFunctions::print("EAWR front end campaign refused: ", text(refusal));
    core::gc_load::trace.cancel();
    show_notice(notice_title.c_str(), refusal);
}

// WGP-205, test walks only: the front end hands over to the campaign right after Start, so the sounds Start asked for are
// reported here. Retail's Galactic Conquest Start plays only the button press, no faction start cue.
void FrontEndMode::State::report_start_sounds() {
    if (!audio) return;
    UtilityFunctions::print("EAWR front end start sounds: ", static_cast<int64_t>(audio->plays() - campaign_start_plays),
                            " last ", text(audio->last_played()));
}

MessageBoxContext FrontEndMode::State::box_context() {
    MessageBoxContext boxes{resources.dialogs, resources.theme_model, text_lookup ? &*text_lookup : nullptr,
                            resources.theme, host->get_viewport()->get_visible_rect().size};
    boxes.fit_frame = fit_front_end_frame;
    return boxes;
}

bool FrontEndMode::State::notice_open() const {
    return notice_box != nullptr && UtilityFunctions::is_instance_id_valid(notice_id);
}

void FrontEndMode::State::show_notice(const char* caption_key, const std::string& reason, const std::string& scrollable) {
    if (notice_open()) {
        UtilityFunctions::printerr("EAWR front end notice dropped (another is open): ", text(reason));
        return;
    }
    const MessageBoxContext boxes = box_context();
    model::MessageBoxRequest request;
    request.caption = caption_key;
    request.lines[0] = reason;
    request.literal_lines[0] = true;
    request.buttons = {model::BoxButton{"TEXT_BUTTON_OK", 0, true}};
    notice_box = memnew(EawrMessageBox);
    if (!notice_box->open(*host, boxes, request)) {
        UtilityFunctions::printerr("EAWR front end notice: ", text(notice_box->failure()));
        memdelete(notice_box);
        notice_box = nullptr;
        return;
    }
    // A long failure text wraps in the box's text area (the setup screen's refusal box does the same).
    if (!scrollable.empty()) notice_box->set_scrollable_text(scrollable);
    notice_id = static_cast<int64_t>(notice_box->get_instance_id());
}

bool FrontEndMode::State::quit_confirm_open() const {
    return quit_answer != nullptr;
}

// #8284 (owner request, a deliberate deviation from the original, which quits at once: MNU-08): the same box
// the in-game menu's Quit Game raises (MNU-42, WGS-165): TEXT_QUIT_SURE, Yes quits, No or Esc keeps the menu.
void FrontEndMode::State::ask_quit() {
    if (quit_confirm_open() || notice_open()) return;
    const MessageBoxContext boxes = box_context();
    model::MessageBoxRequest request;
    request.kind = model::BoxKind::quit_confirm;
    request.caption = "TEXT_QUIT_SURE";
    request.buttons = {model::BoxButton{"TEXT_BUTTON_YES", 1, false}, model::BoxButton{"TEXT_BUTTON_NO", 0, true}};
    quit_box = memnew(EawrMessageBox);
    if (!quit_box->open(*host, boxes, request)) {
        UtilityFunctions::printerr("EAWR front end quit confirmation: ", text(quit_box->failure()));
        memdelete(quit_box);
        quit_box = nullptr;
        return;
    }
    quit_id = static_cast<int64_t>(quit_box->get_instance_id());
    quit_answer = std::make_shared<int64_t>(quit_answer_none);
    quit_box->set_result_sink(quit_answer);
    UtilityFunctions::print("EAWR front end quit confirmation opened");
}

// The box answers from its own input phase and frees itself at the end of that frame; the answer reaches this
// state through the box's result callback, so it is never missed whichever side of the box's input this frame's
// process falls on. A box that vanished unanswered counts as No. The Escape that closed the box (or any Escape
// still held when it closed) is not a new press on the menu under it.
std::optional<int> FrontEndMode::State::poll_quit_confirm() {
    if (!quit_answer) return std::nullopt;
    const bool answered = *quit_answer != quit_answer_none;
    const bool vanished = !answered && !UtilityFunctions::is_instance_id_valid(quit_id);
    if (!answered && !vanished) return std::nullopt;
    const bool yes = answered && *quit_answer == 1;
    quit_answer.reset();
    quit_box = nullptr;
    escape_swallow = true;
    UtilityFunctions::print(yes ? "EAWR front end quit confirmed" : "EAWR front end quit cancelled");
    if (yes) return step(model::Step::quit);
    return std::nullopt;
}

// MNU-34: the data's campaigns, read once the menus exist. A failure keeps the entry off with the
// reason, and the rest of the menus work.
void FrontEndMode::State::build_campaign_screen() {
    auto screen = std::make_unique<CampaignSetupScreen>();
    CampaignSetupScreen::Resources inputs;
    inputs.filesystem = resources.filesystem;
    inputs.catalog = resources.catalog;
    inputs.dialogs = resources.dialogs;
    inputs.theme_model = resources.theme_model;
    inputs.text = text_lookup ? &*text_lookup : nullptr;
    // WGP-190: the host applies accepted technology options. CGS-26: it carries the chosen level into the AI players.
    const model::CampaignHostSupport support{true, true};
    if (!screen->build(*root, inputs, support)) {
        campaign_problem = screen->failure();
        notes.push_back("campaign staging: " + campaign_problem);
        return;
    }
    campaign_screen = std::move(screen);
}

void FrontEndMode::State::build_tutorial_screen() {
    auto screen = std::make_unique<CampaignSetupScreen>();
    CampaignSetupScreen::Resources inputs;
    inputs.filesystem = resources.filesystem;
    inputs.catalog = resources.catalog;
    inputs.dialogs = resources.dialogs;
    inputs.theme_model = resources.theme_model;
    inputs.text = text_lookup ? &*text_lookup : nullptr;
    // A tutorial set starts at the authored normal difficulty with no custom options.
    if (!screen->build(*root, inputs, model::CampaignHostSupport{}, model::CampaignListKind::tutorial)) {
        tutorial_problem = screen->failure();
        notes.push_back("tutorial picker: " + tutorial_problem);
        return;
    }
    tutorial_screen = std::move(screen);
}

// WGP-72, MNU-33: the story campaign selection over its own dialog. The campaign it starts is looked up in the campaign data
// the staging screen read; without that data or the entry, Start does nothing.
void FrontEndMode::State::build_story_screen() {
    auto screen = std::make_unique<StorySelectionScreen>();
    StorySelectionScreen::Resources inputs;
    inputs.dialogs = resources.dialogs;
    inputs.theme_model = resources.theme_model;
    inputs.text = text_lookup ? &*text_lookup : nullptr;
    std::optional<std::string> faction;
    if (const auto* data = campaign_screen ? campaign_screen->galactic_data() : nullptr)
        if (const auto* campaign = data->campaign(model::primary_story_campaign)) faction = campaign->starting_active_player;
    if (!faction) notes.push_back("story campaign selection: the campaign data has no " + std::string(model::primary_story_campaign));
    if (!screen->build(*root, inputs, std::move(faction))) {
        story_problem = screen->failure();
        notes.push_back("story campaign selection: " + story_problem);
        return;
    }
    story_screen = std::move(screen);
}

// WGP-72: the first New Campaign press of a profile asks whether to play a tutorial; the profile remembers that it asked
// before the question shows, so the question comes once whatever the answer.
model::PlayerProfile FrontEndMode::State::read_profile() const {
    return profile_live ? profile_store.load().profile : scratch_profile;
}

void FrontEndMode::State::write_profile(const model::PlayerProfile& profile) {
    if (!profile_live) { scratch_profile = profile; return; }
    std::string error;
    if (!profile_store.save(profile, error)) UtilityFunctions::printerr(text("EAWR front end profile not saved: " + error));
}

void FrontEndMode::State::ask_tutorial_question() {
    auto profile = read_profile();
    model::mark_tutorial_played(profile, model::tutorial_suggested_entry);
    write_profile(profile);
    const MessageBoxContext boxes = box_context(); // #9453: the frame follows the window while the question is open
    model::MessageBoxRequest request;
    request.lines[0] = "TEXT_SUGGEST_TUTORIAL";
    request.buttons = {model::BoxButton{"TEXT_BUTTON_YES", 1, false}, model::BoxButton{"TEXT_BUTTON_NO", 3, false}};
    question_answer.reset();
    question_box = memnew(EawrMessageBox);
    if (!question_box->open(*host, boxes, request)) {
        UtilityFunctions::printerr("EAWR front end tutorial question: ", text(question_box->failure()));
        memdelete(question_box);
        question_box = nullptr;
        nav.open(model::FrontEndScreen::story_selection); // the question is an offer: without it, No is the way on
        return;
    }
    question_id = static_cast<int64_t>(question_box->get_instance_id());
    question_box->connect("result_chosen", callable_mp_static(&State::on_question_answer));
    UtilityFunctions::print("EAWR front end tutorial question asked");
}

// WGP-72: Yes opens the tutorial picker, No the story campaign selection; both open over the single-player menu.
std::optional<int> FrontEndMode::State::poll_question() {
    if (question_box != nullptr && !UtilityFunctions::is_instance_id_valid(question_id)) question_box = nullptr;
    if (!question_answer) return std::nullopt;
    const auto answer = *question_answer;
    question_answer.reset();
    UtilityFunctions::print("EAWR front end tutorial question answered: ", answer == 1 ? "yes" : "no");
    nav.open(answer == 1 && tutorial_screen ? model::FrontEndScreen::tutorial_picker : model::FrontEndScreen::story_selection);
    return std::nullopt;
}

std::optional<int> FrontEndMode::State::poll_story() {
    if (!story_screen) return std::nullopt;
    switch (story_screen->poll()) {
    case StorySelectionScreen::Action::back:
        if (audio) audio->play(press_event);
        static_cast<void>(nav.back());
        break;
    case StorySelectionScreen::Action::start:
        if (audio) audio->play(press_event);
        if (const auto request = story_screen->take_start()) start_campaign(*request, "TEXT_BUTTON_NEW_CAMPAIGN");
        break;
    case StorySelectionScreen::Action::none: break;
    }
    return std::nullopt;
}

// FES-15: the tutorial picker over the tutorial dialog, then the main menu's tutorial gadget follows what it lists.
void FrontEndMode::State::refresh_main_menu() {
    Menu& menu = menus[menu_index(model::FrontEndScreen::main_menu)];
    Entry* entry = find_entry(menu, "IDC_MAIN_MENU_TUTORIAL");
    if (entry == nullptr || entry->button == nullptr || entry->rule.kind != model::GadgetKind::open) return;
    const std::string reason = model::tutorial_entry_disabled_reason(tutorial_screen ? tutorial_screen->listed_rows() : 0,
                                                                     tutorial_problem);
    entry->button->set_disabled(!reason.empty());
    entry->control->set_tooltip_text(text(reason));
    if (!reason.empty()) UtilityFunctions::print("EAWR front end: ", text(entry->id), " disabled: ", text(reason));
}

// FES-13: Custom Campaign is off while the data lists no campaign.
void FrontEndMode::State::refresh_single_player() {
    Menu& menu = menus[menu_index(model::FrontEndScreen::single_player)];
    const auto disable = [&](Entry& entry, const std::string& reason) {
        if (entry.button == nullptr || entry.rule.kind == model::GadgetKind::hidden) return;
        entry.button->set_disabled(!reason.empty());
        entry.control->set_tooltip_text(text(reason));
        if (!reason.empty()) UtilityFunctions::print("EAWR front end: ", text(entry.id), " disabled: ", text(reason));
    };
    if (Entry* custom = find_entry(menu, "IDC_CUSTOM_CAMPAIGN_BUTTON"); custom != nullptr) {
        disable(*custom, model::campaign_entry_disabled_reason(campaign_screen ? campaign_screen->listed_rows() : 0,
                                                               campaign_problem));
    }
    // WGP-72: New Campaign is off only when its selection dialog could not be built.
    if (Entry* story = find_entry(menu, "IDC_NEW_CAMPAIGN_BUTTON"); story != nullptr && story->rule.kind == model::GadgetKind::open)
        disable(*story, story_screen ? std::string{} : "The story campaign selection could not be built: " + story_problem);
}

std::optional<int> FrontEndMode::State::poll_campaign() {
    if (!campaign_screen) return std::nullopt;
    switch (campaign_screen->poll()) {
    case CampaignSetupScreen::Action::back:
        if (audio) audio->play(press_event);
        static_cast<void>(nav.back());
        break;
    case CampaignSetupScreen::Action::start:
        campaign_start_plays = audio ? audio->plays() : 0;
        if (audio) audio->play(press_event); // WGP-205: the press only; retail GC Start plays no faction start cue
        if (const auto request = campaign_screen->take_start()) start_campaign(*request);
        break;
    case CampaignSetupScreen::Action::none:
        if (options.campaign_previewed) options.campaign_previewed(campaign_screen->selected_request());
        break;
    }
    return std::nullopt;
}

std::optional<int> FrontEndMode::State::poll_tutorial() {
    if (!tutorial_screen) return std::nullopt;
    switch (tutorial_screen->poll()) {
    case CampaignSetupScreen::Action::back:
        if (audio) audio->play(press_event);
        static_cast<void>(nav.back());
        break;
    case CampaignSetupScreen::Action::start:
        if (audio) audio->play(press_event);
        if (const auto request = tutorial_screen->take_start())
            start_campaign(*request, tutorial_screen->title_key().empty() ? std::string("TEXT_BUTTON_CUSTOM_CAMPAIGN")
                                                                          : tutorial_screen->title_key());
        break;
    case CampaignSetupScreen::Action::none:
        // Win 9: this list is prepared ahead like the staging screen's; a mod's conquest entries live here (TR).
        if (options.campaign_previewed) options.campaign_previewed(tutorial_screen->selected_request());
        break;
    }
    return std::nullopt;
}

void FrontEndMode::State::update_hint(Menu& menu, const Entry& entry) {
    if (menu.hint == nullptr) return;
    // FES-06: the hint list shows the Hint_ caption of the gadget under the pointer, or a blank line.
    std::string hint = " ";
    if (text_database) {
        if (const auto* found = text_database->find(model::hint_key(entry.id))) hint = data::ui::to_utf8(found->value);
    }
    menu.hint->clear();
    const double width = menu.hint->get_size().x / 7.0;
    for (const std::string& line : model::loading_wrap_lines(
             hint, std::max(8.0, width), [](const std::string_view value) { return static_cast<double>(value.size()); })) {
        menu.hint->add_item(text(line), Ref<Texture2D>(), false);
    }
    menu.hint->show();
}

std::optional<int> FrontEndMode::State::step(const model::Step result) {
    if (result == model::Step::quit) {
        exit_reason = "clean_quit";
        // #10067: the quit is decided; stopping the attract can already wait on a load that reads a busy disk.
        start_exit_watchdog();
        // MAT-13: Exit or Escape on the main menu stops the attract before the viewer ends.
        stop_attract("exit");
        UtilityFunctions::print("EAWR front end quit");
        return 0;
    }
    return std::nullopt;
}

std::optional<int> FrontEndMode::State::poll_menu(Menu& menu) {
    std::optional<model::GadgetRule> pressed;
    for (Entry& entry : menu.entries) {
        if (entry.button == nullptr || !entry.control->is_visible() || entry.rule.kind == model::GadgetKind::hidden) continue;
        const bool hovered = entry.button->is_hovered();
        if (hovered && !entry.hovered && !entry.button->is_disabled()) {
            if (audio) audio->play(hover_event);
            update_hint(menu, entry);
        }
        entry.hovered = hovered;
        if (!entry.button->is_pressed()) continue;
        entry.button->set_pressed_no_signal(false);
        if (entry.button->is_disabled() || pressed) continue;
        if (audio) audio->play(press_event);
        pressed = entry.rule;
    }
    if (pressed) {
        // WGP-72: New Campaign first asks, once per profile, whether to play a tutorial.
        if (pressed->kind == model::GadgetKind::open && pressed->target == model::FrontEndScreen::story_selection
            && !read_profile().tutorial_seen()) {
            ask_tutorial_question();
            return std::nullopt;
        }
        if (const auto result = step(model::press(nav, *pressed)); result) return result;
    }
    return std::nullopt;
}

Entry* FrontEndMode::State::find_entry(Menu& menu, const std::string_view id) {
    for (Entry& entry : menu.entries) {
        if (entry.id == id) return &entry;
    }
    return nullptr;
}

void FrontEndMode::State::log_menu(const char* label, const Menu& menu) const {
    std::string line;
    for (const Entry& entry : menu.entries) {
        if (entry.button == nullptr) continue;
        const bool visible = entry.control->is_visible();
        line += " " + entry.id + "=" + (!visible ? "hidden" : entry.button->is_disabled() ? "disabled" : "enabled");
    }
    UtilityFunctions::print("EAWR front end menu ", label, ":", text(line));
}

// The GPU contract's text-sharpness probe: where one caption's control landed on the screen and at
// what scale the menu is drawn, so a test can crop the capture around it (#3176).
void FrontEndMode::State::log_text_scale(const char* label, const Control* control, const std::string_view id) const {
    if (control == nullptr) return;
    const Vector2 size = host->get_viewport()->get_visible_rect().size;
    const Rect2 rect = control->get_global_rect();
    UtilityFunctions::print("EAWR front end text scale: ", label, "; viewport ", static_cast<int64_t>(std::lround(size.x)),
                            "x", static_cast<int64_t>(std::lround(size.y)), "; scale ", root->get_scale().x, "; ",
                            text(id), " rect ", static_cast<int64_t>(std::lround(rect.position.x)), " ",
                            static_cast<int64_t>(std::lround(rect.position.y)), " ",
                            static_cast<int64_t>(std::lround(rect.size.x)), " ",
                            static_cast<int64_t>(std::lround(rect.size.y)));
}

void FrontEndMode::State::capture(const char* label) const {
    if (options.capture_path.empty()) return;
    std::error_code error;
    std::filesystem::create_directories(options.capture_path.parent_path(), error);
    const auto path = options.capture_path.parent_path()
        / ViewerPath{ViewerPath::utf8(options.capture_path.stem()) + "." + label + ".png"}.native();
    auto image = host->get_viewport()->get_texture()->get_image();
    if (error || image.is_null() || image->save_png(text(ViewerPath::utf8(path))) != OK)
        UtilityFunctions::printerr("EAWR front end capture failed: ", text(ViewerPath::utf8(path)));
}

// The GPU contract: real pointer events on the controls, the same handlers a player reaches.
// #7870 A/B: main menu -> Multiplayer -> LAN, then `lan_soak_frames` frames on the LAN setup, reporting the
// wall time and the process CPU time per frame (all threads). Run with and without `--eawr-attract-hold off`.
std::optional<int> FrontEndMode::State::run_lan_soak() {
    using S = model::FrontEndScreen;
    const auto press_gadget = [&](S screen, const char* id) {
        Menu& menu = menus[menu_index(screen)];
        if (Entry* entry = find_entry(menu, id); entry != nullptr && entry->button != nullptr)
            click(entry->button->get_global_rect().get_center());
    };
    if (menu_test_frames == 8) press_gadget(S::main_menu, "IDC_MAIN_MENU_MULTIPLAYER");
    if (menu_test_frames == 16) press_gadget(S::multiplayer, "IDC_MULTIPLAYER_LAN_BUTTON");
    if (menu_test_frames < 40) return std::nullopt;
    const std::uint64_t now = Time::get_singleton()->get_ticks_usec();
    if (soak_frames == 0) {
        soak_start_usec = now;
        soak_start_cpu_ms = MenuTimeline::process_cpu_ms();
        UtilityFunctions::print("EAWR front end lan soak begin: screen ", text(model::to_string(nav.current())),
                                "; held ", attract != nullptr && attract->held());
    }
    if (++soak_frames < options.lan_soak_frames) return std::nullopt;
    const double wall_ms = static_cast<double>(now - soak_start_usec) / 1000.0;
    const double cpu_ms = MenuTimeline::process_cpu_ms() - soak_start_cpu_ms;
    const int64_t camera_updates = attract && attract->running() ? static_cast<int64_t>(attract->status().camera_updates) : -1;
    UtilityFunctions::print("EAWR front end lan soak: screen ", text(model::to_string(nav.current())), "; held ",
                            attract != nullptr && attract->held(), "; frames ", static_cast<int64_t>(soak_frames), "; wall_ms ", wall_ms,
                            "; avg_frame_ms ", wall_ms / soak_frames, "; cpu_ms ", cpu_ms, "; cpu_ms_per_frame ", cpu_ms / soak_frames,
                            "; camera_updates ", camera_updates);
    exit_reason = "test_complete";
    return 0;
}

std::optional<int> FrontEndMode::State::run_test() {
    if (options.battle_round_trip) return run_battle_test();
    if (options.campaign_test == "tutorial") return run_tutorial_test();
    if (options.campaign_test == "story") return run_story_test();
    if (!options.campaign_test.empty()) return run_campaign_test();
    if (options.credits_test) return run_credits_test();
    // This walk proves the live art behind the menus. Its scripted gestures
    // begin after reveal; the campaign/battle routes above can leave mid-load.
    if (attract && attract->running() && (!attract->visible() || attract->reveal_fraction() < 1.0F))
        return std::nullopt;
    ++menu_test_frames;
    if (options.lan_soak_frames > 0) return run_lan_soak();
    const auto press_gadget = [&](model::FrontEndScreen screen, const char* id) {
        Menu& menu = menus[menu_index(screen)];
        if (Entry* entry = find_entry(menu, id); entry != nullptr && entry->button != nullptr)
            click(entry->button->get_global_rect().get_center());
        else UtilityFunctions::printerr("EAWR front end test: no gadget ", id);
    };
    using S = model::FrontEndScreen;
    if (options.online_routes_test) {
        switch (menu_test_frames) {
        case 8: press_gadget(S::main_menu, "IDC_MAIN_MENU_MULTIPLAYER"); break;
        case 16: log_menu("multiplayer", menus[2]); press_gadget(S::multiplayer, "IDC_MULTIPLAYER_INTERNET_BUTTON"); break;
        case 24:
            log_attract("online_setup");
            log_behind("online_setup");
            if (auto* lobby = setup->online_lobby()) {
                UtilityFunctions::print("EAWR online service lobby source: ", text(lobby->snapshot().source));
                const auto shot = lobby->snapshot();
                UtilityFunctions::print("EAWR online profile: ", text(shot.name), "; colour ", static_cast<int64_t>(shot.colour));
                capture("online_service_lobby");
                if (options.online_profile_edit_test) {
                    static_cast<void>(lobby->run_action("name:Commander"));
                    static_cast<void>(lobby->run_action("colour:3"));
                }
            }
            break;
        case 26:
            if (options.online_profile_edit_test) capture("online_profile_edited");
            else if (auto* lobby = setup->online_lobby()) static_cast<void>(lobby->run_action("cancel"));
            break;
        case 27: if (options.online_profile_edit_test) if (auto* lobby = setup->online_lobby()) static_cast<void>(lobby->run_action("cancel")); break;
        case 28:
            capture("online_cancel");
            root->hide(); overlay->hide();
            break;
        case 30:
            log_attract("online_cancel"); log_behind("online_cancel");
            root->show(); overlay->show();
            break;
        case 32: press_gadget(S::main_menu, "IDC_MAIN_MENU_MULTIPLAYER"); break;
        case 34: press_gadget(S::multiplayer, "IDC_MAIN_OPTIONS_NETWORK"); break;
        case 42:
            if (live_options()) UtilityFunctions::print("EAWR online service network page: ", EawrOptionsScreen::page_name(options_screen->page()));
            capture("online_service_network"); break;
        case 44: if (live_options()) static_cast<void>(options_screen->press("IDC_BACK")); break;
        case 52: press_gadget(S::multiplayer, "IDC_OK_MAIN"); break;
        case 60: press_gadget(S::main_menu, "IDC_OPTIONS"); break;
        case 68: if (live_options()) static_cast<void>(options_screen->press("IDC_MAIN_OPTIONS_NETWORK")); break;
        case 76:
            if (live_options()) UtilityFunctions::print("EAWR online service options page: ", EawrOptionsScreen::page_name(options_screen->page()));
            break;
        case 78: if (live_options()) static_cast<void>(options_screen->press("IDC_BACK")); break;
        case 82: if (live_options()) static_cast<void>(options_screen->press("IDC_OK_MAIN")); break;
        case 90: press_gadget(S::main_menu, "IDC_MAIN_MENU_EXIT2"); break;
        default: break;
        }
        return std::nullopt;
    }
    switch (menu_test_frames) {
    case 8:
        log_menu("main_menu", menus[0]);
        for (const Entry& entry : menus[0].entries) {
            if (entry.button == nullptr || !entry.control->is_visible_in_tree() || entry.button->is_disabled()) continue;
            log_text_scale("main_menu", entry.button, entry.id);
            break;
        }
        capture("main_menu");
        break;
    case 9: log_attract("main_menu"); break;
    case 10: press_gadget(S::main_menu, "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"); break;
    case 16: log_menu("single_player", menus[1]); log_attract("single_player"); capture("single_player"); break;
    case 18: press_gadget(S::single_player, "IDC_SKIRMISH_GAMES_BUTTON"); break;
    case 30:
        UtilityFunctions::print("EAWR front end setup: visible ", setup->visible(), "; lan ", setup->lan_selected());
        log_text_scale("skirmish_setup", setup->start_button(), "start");
        capture("skirmish_setup");
        log_attract("skirmish_setup");
        if (options.start_battle) {
            // The Start button, as a click on it would press it; process() ends the run once the
            // attract has stopped for it.
            if (auto* start = setup->start_button()) click(start->get_global_rect().get_center());
        }
        break;
    case 31:
        // #3168: the frame behind the staging's controls shows the battle (read at the next frame).
        if (!options.start_battle) setup->set_content_visible(false);
        break;
    case 32:
        if (!options.start_battle) {
            log_behind("skirmish_setup");
            setup->set_content_visible(true);
        }
        break;
    case 34:
        if (auto* back = setup->back_button()) click(back->get_global_rect().get_center());
        break;
    case 40: UtilityFunctions::print("EAWR front end back: ", text(model::to_string(nav.current()))); break;
    case 42: press_gadget(S::single_player, "IDC_BACK_BUTTON_MAIN"); break;
    case 48: UtilityFunctions::print("EAWR front end back: ", text(model::to_string(nav.current()))); break;
    case 50: press_gadget(S::main_menu, "IDC_MAIN_MENU_MULTIPLAYER"); break;
    case 53:
        capture("multiplayer");
        root->hide(); overlay->hide();
        break;
    case 55:
        log_behind("multiplayer"); log_attract("multiplayer");
        root->show(); overlay->show();
        break;
    case 56: log_menu("multiplayer", menus[2]); press_gadget(S::multiplayer, "IDC_MULTIPLAYER_LAN_BUTTON"); break;
    case 70:
        UtilityFunctions::print("EAWR front end setup: visible ", setup->visible(), "; lan ", setup->lan_selected());
        log_text_scale("lan_setup", setup->lan_host_button(), "lan_host");
        capture("lan_setup");
        log_attract("lan_setup");
        setup->set_content_visible(false);
        break;
    case 71:
        // The LAN connection is a multiplayer menu: its backing hides the battle.
        log_behind("lan_setup");
        setup->set_content_visible(true);
        break;
    case 74:
        if (auto* back = setup->back_button()) click(back->get_global_rect().get_center());
        break;
    case 77:
        capture("lan_cancel");
        root->hide(); overlay->hide();
        break;
    case 79:
        log_behind("lan_cancel"); log_attract("lan_cancel");
        root->show(); overlay->show();
        break;
    case 80: press_gadget(S::main_menu, "IDC_MAIN_MENU_MULTIPLAYER"); break;
    case 84: press_gadget(S::multiplayer, "IDC_OK_MAIN"); break;
    case 85:
        capture("selector_back");
        root->hide(); overlay->hide();
        break;
    case 86:
        log_behind("selector_back"); log_attract("selector_back");
        root->show(); overlay->show();
        UtilityFunctions::print("EAWR front end back: ", text(model::to_string(nav.current())));
        break;
    case 88: press_gadget(S::main_menu, "IDC_OPTIONS"); break;
    case 96:
        log_attract("options");
        UtilityFunctions::print("EAWR front end screen check: ", text(model::to_string(nav.current())));
        capture("options");
        if (options.quit_with_options_open) {
            // The shutdown repro: quit while the hub is still a child of the host.
            UtilityFunctions::print("EAWR front end quit with the settings screen open");
            return 0;
        }
        // The hub's own Back button, as a click on it would press it.
        if (live_options() == nullptr || !options_screen->press("IDC_OK_MAIN"))
            UtilityFunctions::printerr("EAWR front end test: the settings hub has no Back button");
        break;
    case 104: UtilityFunctions::print("EAWR front end back: ", text(model::to_string(nav.current()))); break;
    case 106: press_gadget(S::main_menu, "IDC_LOAD_GAME_MAIN"); break;
    case 114:
        if (auto* cancel = load_screen ? load_screen->gadget("IDC_LOAD_CANCEL_BUTTON") : nullptr)
            click(cancel->get_global_rect().get_center());
        else UtilityFunctions::printerr("EAWR front end test: no Load Game Cancel button");
        break;
    case 122: press_gadget(S::main_menu, "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"); break;
    case 130:
        // Mods may omit the custom-campaign entry; stock must exercise its open/Back path.
        if (Entry* entry = find_entry(menus[1], "IDC_CUSTOM_CAMPAIGN_BUTTON");
            entry != nullptr && entry->button != nullptr && !entry->button->is_disabled())
            press_gadget(S::single_player, "IDC_CUSTOM_CAMPAIGN_BUTTON");
        break;
    case 138:
        if (nav.current() == S::campaign_setup) {
            if (auto* cancel = campaign_screen ? campaign_screen->gadget("IDC_CANCEL_BUTTON") : nullptr)
                click(cancel->get_global_rect().get_center());
            else UtilityFunctions::printerr("EAWR front end test: no campaign Back button");
        }
        break;
    case 146: press_gadget(S::single_player, "IDC_BACK_BUTTON_MAIN"); break;
    case 154: press_gadget(S::main_menu, "IDC_MAIN_MENU_EXIT2"); break;
    default: break;
    }
    return std::nullopt;
}

// FES-08: the crest button of the main and the single-player menu opens the credits screen; a click on it skips
// the roll and the shell is back on the menu that opened it. Then the run quits from the main menu.
std::optional<int> FrontEndMode::State::run_credits_test() {
    using S = model::FrontEndScreen;
    const auto press_gadget = [&](model::FrontEndScreen screen, const char* id) {
        Menu& menu = menus[menu_index(screen)];
        if (Entry* entry = find_entry(menu, id); entry != nullptr && entry->button != nullptr)
            click(entry->button->get_global_rect().get_center());
        else UtilityFunctions::printerr("EAWR front end test: no gadget ", id);
    };
    const auto roll_then_skip = [&](const char* label) {
        if (nav.current() != S::credits || credits_screen == nullptr || credits_screen->elapsed() < 3.0) return false;
        UtilityFunctions::print("EAWR front end credits ", label, ": lines ", static_cast<int64_t>(credits_screen->line_count()),
                                "; rolling ", credits_screen->rolling(), "; moved ", credits_screen->scroll_moved(),
                                "; movie ", credits_screen->movie_playing());
        capture(label);
        click(host->get_viewport()->get_visible_rect().size * 0.5F);
        return true;
    };
    switch (credits_stage) {
    case 0:
        if (frames < 8) break;
        log_menu("main_menu", menus[0]);
        press_gadget(S::main_menu, "IDC_MENU_CREDITS");
        credits_stage = 1;
        break;
    case 1:
        if (roll_then_skip("credits_main_menu")) credits_stage = 2;
        break;
    case 2:
        if (nav.current() != S::main_menu) break;
        press_gadget(S::main_menu, "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES");
        credits_stage = 3;
        break;
    case 3:
        if (nav.current() != S::single_player) break;
        log_menu("single_player", menus[1]);
        // A mod's single-player dialog may carry no credits gadget (Thrawn's Revenge): the walk then goes straight back.
        if (find_entry(menus[1], "IDC_MENU_CREDITS") == nullptr) {
            UtilityFunctions::print("EAWR front end credits credits_single_player: no gadget on this menu");
            credits_stage = 5;
            break;
        }
        press_gadget(S::single_player, "IDC_MENU_CREDITS");
        credits_stage = 4;
        break;
    case 4:
        if (roll_then_skip("credits_single_player")) credits_stage = 5;
        break;
    case 5:
        if (nav.current() != S::single_player) break;
        press_gadget(S::single_player, "IDC_BACK_BUTTON_MAIN");
        credits_stage = 6;
        break;
    case 6:
        if (nav.current() != S::main_menu) break;
        press_gadget(S::main_menu, "IDC_MAIN_MENU_EXIT2");
        credits_stage = 7;
        break;
    default: break;
    }
    return std::nullopt;
}

// MNU-34: the single-player menu to the campaign staging screen, a campaign row, Start. The campaign
// itself is the galactic mode's; this only watches the way in.
std::optional<int> FrontEndMode::State::run_campaign_test() {
    using S = model::FrontEndScreen;
    if (returned_to_menu) return std::nullopt; // the campaign was left from its menu; the driver ends the run
    const auto press_gadget = [&](model::FrontEndScreen screen, const char* id) {
        Menu& menu = menus[menu_index(screen)];
        if (Entry* entry = find_entry(menu, id); entry != nullptr && entry->button != nullptr)
            click(entry->button->get_global_rect().get_center());
        else UtilityFunctions::printerr("EAWR front end test: no gadget ", id);
    };
    const auto press_control = [&](const char* id) {
        if (auto* button = Object::cast_to<BaseButton>(campaign_screen ? campaign_screen->gadget(id) : nullptr))
            click(button->get_global_rect().get_center());
        else UtilityFunctions::printerr("EAWR front end test: no campaign gadget ", id);
    };
    const auto summary = [&](const char* label) {
        UtilityFunctions::print("EAWR front end campaign ", label, ": ",
                                text(campaign_screen ? campaign_screen->summary() : std::string("unavailable")));
    };
    const bool tech_five_test = options.campaign_test.starts_with("tech5:");
    const bool tech_test = tech_five_test || options.campaign_test.starts_with("tech:");
    const bool campaign_test = options.campaign_test.starts_with("campaign:");
    const bool named_campaign_test = tech_test || campaign_test;
    const model::CampaignFacts* target{};
    if (named_campaign_test && campaign_screen && campaign_screen->model()) {
        const auto wanted = std::string_view(options.campaign_test).substr(campaign_test ? 9 : (tech_five_test ? 6 : 5));
        for (const auto& entry : campaign_screen->model()->campaigns()) if (entry.name == wanted) target = &entry;
        if (!target) return 2;
    }
    const auto tech_plus = [&]() {
        if (auto* slider = campaign_screen ? campaign_screen->gadget("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER") : nullptr) {
            const auto rect = slider->get_global_rect();
            click(rect.position + Vector2(rect.size.x - 4.0F, rect.size.y * 0.5F));
        }
    };
    switch (frames) {
    case 8: press_gadget(S::main_menu, "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"); break;
    case 16:
        log_menu("single_player", menus[1]);
        capture("single_player");
        press_gadget(S::single_player, "IDC_CUSTOM_CAMPAIGN_BUTTON");
        break;
    case 24: {
        UtilityFunctions::print("EAWR front end screen check: ", text(model::to_string(nav.current())));
        summary("opened");
        capture("campaign_setup");
        // The first listed row, as a click on it would pick it.
        auto* list = Object::cast_to<ItemList>(campaign_screen ? campaign_screen->gadget("IDC_STAGING_MAP_LIST") : nullptr);
        if (list != nullptr && list->get_item_count() > 0) {
            int32_t choice{};
            if (target) {
                const auto* facts = campaign_screen->model();
                bool found{};
                for (std::size_t i = 0; i < facts->rows().size(); ++i)
                    if (facts->campaigns()[facts->rows()[i].campaign].campaign_set == target->campaign_set) {
                        choice = static_cast<int32_t>(i); found = true;
                    }
                if (!found) return 2;
                list->select(choice); list->ensure_current_is_visible();
            }
            const Rect2 item = list->get_item_rect(choice, true);
            click(list->get_global_position() + item.get_center());
        } else {
            UtilityFunctions::printerr("EAWR front end test: the campaign list has no row");
        }
        break;
    }
    case 28:
        if (named_campaign_test) {
            if (auto* combo = Object::cast_to<OptionButton>(campaign_screen->gadget("IDC_FACTION_COMBO"))) {
                const auto& choices = campaign_screen->model()->factions();
                bool found{};
                for (std::size_t i = 0; i < choices.size(); ++i)
                    if (target && choices[i].name == target->faction) {
                        combo->select(static_cast<int32_t>(i)); found = true;
                    }
                if (!found) return 2;
            }
        }
        break;
    case 32:
        summary("selected");
        capture("campaign_selected");
        press_control(tech_test ? "IDC_SELECT_OPTIONS" : "IDC_PLAY_BUTTON");
        break;
    case 34:
        if (tech_test) {
            if (auto* slider = campaign_screen->gadget("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER")) {
                const auto rect = slider->get_global_rect();
                click(rect.position + Vector2(rect.size.x - 4.0F, rect.size.y * 0.5F));
            }
        }
        break;
    case 36:
        if (tech_test) {
            // The prior frame's ordinary screen poll commits the endpoint gesture.
            UtilityFunctions::print("EAWR campaign unchanged technology edit: ",
                campaign_screen->model()->tech_options().custom ? 1 : 0);
            tech_plus();
        }
        break;
    case 40:
        if (tech_test) { tech_plus(); break; }
        // The campaign did not start (a refusal opened a notice, or Start stayed off).
        if (!campaign_started) {
            UtilityFunctions::print("EAWR front end campaign not started");
            return campaign_test ? 2 : 0;
        }
        break;
    case 44:
        if (tech_test) {
            const auto values = campaign_screen->model()->tech_options();
            UtilityFunctions::print("EAWR campaign technology options: start=", values.starting,
                " max=", values.maximum, " custom=", values.custom ? 1 : 0);
            capture("campaign_technology");
        }
        break;
    case 42:
        // The right-end button increments one level per click: the third
        // starting-slider gesture takes the stock authored display 2 to 5.
        if (tech_five_test) tech_plus();
        break;
    case 48:
        if (tech_test) press_control("IDC_BUTTON_ACCEPT");
        break;
    case 52:
        if (tech_test) press_control("IDC_PLAY_BUTTON");
        break;
    case 64:
        if (named_campaign_test && !campaign_started) return 2;
        break;
    default: break;
    }
    return std::nullopt;
}

// FES-15 walk: main menu -> the tutorial gadget -> the picker -> its first row -> Start. A refused start opens a
// notice, a started one reaches the campaign launcher; both are logged and captured.
std::optional<int> FrontEndMode::State::run_tutorial_test() {
    using S = model::FrontEndScreen;
    if (returned_to_menu) return std::nullopt;
    const auto press_picker = [&](const char* id) {
        if (auto* button = Object::cast_to<BaseButton>(tutorial_screen ? tutorial_screen->gadget(id) : nullptr))
            click(button->get_global_rect().get_center());
        else UtilityFunctions::printerr("EAWR front end test: no tutorial gadget ", id);
    };
    switch (frames) {
    case 8: {
        Menu& menu = menus[menu_index(S::main_menu)];
        log_menu("main_menu", menu);
        capture("tutorial_main_menu");
        if (Entry* entry = find_entry(menu, "IDC_MAIN_MENU_TUTORIAL"); entry != nullptr && entry->button != nullptr && !entry->button->is_disabled())
            click(entry->button->get_global_rect().get_center());
        else { UtilityFunctions::printerr("EAWR front end test: the tutorial gadget is off"); return 2; }
        break;
    }
    case 24: {
        UtilityFunctions::print("EAWR front end screen check: ", text(model::to_string(nav.current())));
        if (nav.current() != S::tutorial_picker || !tutorial_screen) return 2;
        UtilityFunctions::print("EAWR front end tutorial picker: ", text(tutorial_screen->summary()));
        capture("tutorial_picker");
        auto* list = Object::cast_to<ItemList>(tutorial_screen->gadget("IDC_STAGING_MAP_LIST"));
        if (list == nullptr || list->get_item_count() == 0) return 2;
        click(list->get_global_position() + list->get_item_rect(0, true).get_center());
        break;
    }
    case 32:
        UtilityFunctions::print("EAWR front end tutorial selected: ", text(tutorial_screen->summary()));
        press_picker("IDC_PLAY_BUTTON");
        break;
    case 64:
        if (!campaign_started) {
            UtilityFunctions::print("EAWR front end tutorial not started");
            capture("tutorial_refused");
            return 2;
        }
        break;
    default: break;
    }
    return std::nullopt;
}

// WGP-72, MNU-33: New Campaign asks about the tutorial (No), the selection opens; Back, New Campaign again opens it with no
// second question; Hard and Start begin the primary story campaign.
std::optional<int> FrontEndMode::State::run_story_test() {
    using S = model::FrontEndScreen;
    if (returned_to_menu) return std::nullopt;
    const auto press_menu = [&](S screen, const char* id) {
        Menu& menu = menus[menu_index(screen)];
        if (Entry* entry = find_entry(menu, id); entry != nullptr && entry->button != nullptr && !entry->button->is_disabled()) {
            click(entry->button->get_global_rect().get_center());
            return true;
        }
        UtilityFunctions::printerr("EAWR front end test: ", id, " is missing or off");
        return false;
    };
    const auto press_story = [&](const char* id) {
        if (auto* button = Object::cast_to<BaseButton>(story_screen ? story_screen->gadget(id) : nullptr)) {
            click(button->get_global_rect().get_center());
            return true;
        }
        UtilityFunctions::printerr("EAWR front end test: no story selection gadget ", id);
        return false;
    };
    const auto check = [&](const S wanted) {
        UtilityFunctions::print("EAWR front end screen check: ", text(model::to_string(nav.current())));
        return nav.current() == wanted;
    };
    switch (frames) {
    case 8: if (!press_menu(S::main_menu, "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES")) return 2; break;
    case 16: if (!press_menu(S::single_player, "IDC_NEW_CAMPAIGN_BUTTON")) return 2; break;
    case 24: {
        if (question_box == nullptr) { UtilityFunctions::printerr("EAWR front end test: no tutorial question"); return 2; }
        capture("story_tutorial_question");
        const auto& planned = question_box->plan().buttons;
        const auto no = std::find_if(planned.begin(), planned.end(), [](const auto& button) { return button.result == 3; });
        Control* button = no == planned.end() ? nullptr : question_box->button(no->control);
        if (button == nullptr) return 2;
        click(button->get_global_rect().get_center());
        break;
    }
    case 32:
        if (!check(S::story_selection) || !story_screen) return 2;
        UtilityFunctions::print("EAWR front end story selection: ", text(story_screen->summary()));
        capture("story_selection");
        if (!press_story("IDC_CANCEL_BUTTON")) return 2;
        break;
    case 40:
        if (!check(S::single_player) || !press_menu(S::single_player, "IDC_NEW_CAMPAIGN_BUTTON")) return 2;
        break;
    case 48:
        if (question_box != nullptr || !check(S::story_selection)) return 2; // asked once per profile
        if (!press_story("IDC_RADIO_HARD")) return 2;
        break;
    case 56:
        UtilityFunctions::print("EAWR front end story selection: ", text(story_screen->summary()));
        if (story_screen->difficulty() != model::CampaignDifficulty::hard || !press_story("IDC_MAIN_CAMPAIGN_START")) return 2;
        break;
    case 96:
        if (!campaign_started) {
            UtilityFunctions::print("EAWR front end story campaign not started");
            capture("story_refused");
            return 2;
        }
        break;
    default: break;
    }
    return std::nullopt;
}

// MNU-45: skirmish setup -> battle -> the end dialog's Continue -> the setup screen again -> Back to
// the main menu -> quit. The battle itself is driven by the live-session flags of the same command
// line (a station damage order, the Begin and Continue gestures); this only watches the way back.
std::optional<int> FrontEndMode::State::run_battle_test() {
    const auto press_gadget = [&](model::FrontEndScreen screen, const char* id) {
        Menu& menu = menus[menu_index(screen)];
        if (Entry* entry = find_entry(menu, id); entry != nullptr && entry->button != nullptr)
            click(entry->button->get_global_rect().get_center());
        else UtilityFunctions::printerr("EAWR front end test: no gadget ", id);
    };
    using S = model::FrontEndScreen;
    if (!battle_started) {
        if (options.load_battle_test) {
            switch (frames) {
            case 8: press_gadget(S::main_menu, "IDC_LOAD_GAME_MAIN"); break;
            case 24:
                if (auto* list = load_screen ? Object::cast_to<ItemList>(load_screen->gadget("IDC_SAVE_GAME_LIST")) : nullptr;
                    list && list->get_item_count() > 0)
                    click(list->get_global_position() + list->get_item_rect(0).get_center());
                else return 2;
                break;
            case 36:
                if (auto* button = load_screen ? load_screen->gadget("IDC_LOAD_GAME_BUTTON") : nullptr) {
                    click(button->get_global_rect().get_center());
                    battle_started = true;
                } else return 2;
                break;
            default: break;
            }
            return std::nullopt;
        }
        switch (frames) {
        case 8: press_gadget(S::main_menu, "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"); break;
        case 16: press_gadget(S::single_player, "IDC_SKIRMISH_GAMES_BUTTON"); break;
        case 40:
            if (auto* start = setup->start_button(); start != nullptr && !start->is_disabled()) {
                UtilityFunctions::print("EAWR front end battle: starting from ", text(model::to_string(nav.current())));
                battle_started = true;
                click(start->get_global_rect().get_center());
            } else {
                UtilityFunctions::printerr("EAWR front end test: the setup screen has no enabled Start button");
                return 2;
            }
            break;
        default: break;
        }
        return std::nullopt;
    }
    // The shell is also processed while the battle loads behind the hidden setup screen; count
    // only the frames since the setup screen came back.
    if (frames_after_battle == 0 && !setup->visible() && !returned_to_menu) {
        battle_left_setup = true;
        return std::nullopt;
    }
    if (!battle_left_setup) return std::nullopt;
    ++frames_after_battle;
    switch (frames_after_battle) {
    case 6:
        UtilityFunctions::print("EAWR front end battle returned: ", text(model::to_string(nav.current())),
                                "; setup visible ", setup->visible());
        capture("after_battle");
        break;
    case 20:
        UtilityFunctions::print("EAWR front end battle music: ",
                                audio && audio->music_playing() ? "playing " : "silent ", text(audio ? audio->music_file() : std::string{}));
        // A battle left through the in-game menu's Quit Game came back to the main menu: no setup screen to leave.
        if (auto* back = setup->back_button(); back != nullptr && setup->visible()) click(back->get_global_rect().get_center());
        break;
    case 30: UtilityFunctions::print("EAWR front end back: ", text(model::to_string(nav.current()))); break;
    case 32:
        if (nav.current() == S::single_player) press_gadget(S::single_player, "IDC_BACK_BUTTON_MAIN");
        break;
    case 40: press_gadget(S::main_menu, "IDC_MAIN_MENU_EXIT2"); break;
    default: break;
    }
    return std::nullopt;
}

FrontEndMode::Options FrontEndMode::from_command_line(const std::filesystem::path& capture_path,
                                                      const std::filesystem::path& game_root,
                                                      const std::filesystem::path& mod_root,
                                                      const std::string& profile) {
    Options options;
    options.capture_path = capture_path;
    options.game_root = game_root;
    options.mod_root = mod_root;
    options.profile = profile;
    const PackedStringArray arguments = OS::get_singleton()->get_cmdline_user_args();
    for (int64_t i = 0; i < arguments.size(); ++i) {
        const std::string argument = utf8(arguments[i]);
        if (argument == "--eawr-report" && i + 1 < arguments.size())
            options.report_path = ViewerPath{utf8(arguments[i + 1])}.native();
        if ((argument == "--eawr-save-dir" || argument == "--eawr-galactic-save-dir") && i + 1 < arguments.size())
            options.save_directory = ViewerPath{utf8(arguments[i + 1])}.native();
        if (argument == data::ui::skip_intros_argument) options.skip_intros = true;
        if (argument == "--eawr-front-end-test") options.test = true;
        if (argument == "--eawr-front-end-test-online") { options.test = true; options.online_routes_test = true; }
        if (argument == "--eawr-front-end-test-online-profile-edit") { options.test = true; options.online_routes_test = true; options.online_profile_edit_test = true; }
        if (argument == "--eawr-settings-file" && i + 1 < arguments.size()) options.settings_file = ViewerPath{utf8(arguments[i + 1])}.native();
        if (argument == "--eawr-front-end-test-quit-open") { options.test = true; options.quit_with_options_open = true; }
        if (argument == "--eawr-front-end-test-battle") { options.test = true; options.battle_round_trip = true; }
        if (argument == "--eawr-front-end-test-load-battle") { options.test = true; options.battle_round_trip = true; options.load_battle_test = true; }
        if (argument == "--eawr-front-end-test-start") { options.test = true; options.start_battle = true; }
        if (argument == "--eawr-front-end-test-credits") { options.test = true; options.credits_test = true; }
        if (argument == "--eawr-front-end-test-campaign" && i + 1 < arguments.size()) {
            options.test = true;
            options.campaign_test = utf8(arguments[i + 1]);
        }
        if (argument == "--eawr-front-end-test-lan-soak" && i + 1 < arguments.size()) {
            options.test = true;
            options.lan_soak_frames = static_cast<std::uint32_t>(std::max(0, std::atoi(utf8(arguments[i + 1]).c_str())));
        }
        if (argument == "--eawr-attract" && i + 1 < arguments.size() && utf8(arguments[i + 1]) == "off") options.attract = false;
        if (argument == "--eawr-audio" && i + 1 < arguments.size() && utf8(arguments[i + 1]) == "off") options.audio = false;
        // The player profile file the setup screen also reads (WGP-72's tutorial question writes it).
        if (argument == "--eawr-setup-profile" && i + 1 < arguments.size()) options.profile_file = ViewerPath{utf8(arguments[i + 1])}.native();
    }
    return options;
}

FrontEndMode::FrontEndMode(Options options) : state_(std::make_unique<State>(std::move(options))) {}
FrontEndMode::~FrontEndMode() {
    // The attract's battle is a child of the host; stop() checks the instance ids before it frees.
    if (state_ && state_->attract) state_->attract->stop();
    // A closed settings screen is out of the tree and nobody else frees it.
    // An open one is a child of the host, which frees it; a screen the engine already freed is skipped.
    if (state_ && state_->live_options() != nullptr && state_->options_screen->get_parent() == nullptr)
        memdelete(state_->options_screen);
}
const std::string& FrontEndMode::failure() const { return state_->failure; }

bool FrontEndMode::close() {
    State& state = *state_;
    if (state.campaign_started || state.campaign_launching) return true;
    if (!state.report_written) {
        state.report_ok = state.write_report();
        state.report_written = true;
    }
    return state.report_ok;
}

bool FrontEndMode::State::prepare_options(const bool finish, const bool data_only) {
    if (!live_options()) {
        options_prewarm_done = false;
        options_screen = memnew(EawrOptionsScreen);
        options_id = static_cast<int64_t>(options_screen->get_instance_id());
        EawrOptionsScreen::Options screen_options;
        if (const auto content = setup->content()) screen_options.filesystem = content->filesystem;
        screen_options.game_root = options.game_root;
        screen_options.mod_root = options.mod_root;
        screen_options.context = EawrOptionsScreen::Context::main_menu;
        screen_options.settings_file = options.settings_file;
        screen_options.apply_window = !options.test && options.capture_path.empty();
        options_screen->begin_build(std::move(screen_options));
    }
    if (!options_screen->built()) {
        auto progress = options_screen->advance_build();
        while (finish && progress == EawrOptionsScreen::BuildProgress::pending) progress = options_screen->advance_build();
        if (progress == EawrOptionsScreen::BuildProgress::failed) {
            UtilityFunctions::printerr("EAWR front end: the settings screen could not be built: ", text(options_screen->failure()));
            memdelete(options_screen);
            options_screen = nullptr;
            options_prewarm_failed = true;
            return false;
        }
        if (!finish) return false;
    }
    if (data_only) return true;
    if (!options_prewarm_done) {
        if (!options_screen->prewarm_theme(*host, finish)) return false;
        options_prewarm_done = true;
    }
    return true;
}

bool FrontEndMode::ready(Node3D& host, SkirmishSetupMode& setup) {
    State& state = *state_;
    state.host = &host;
    state.setup = &setup;
    state.resources = setup.ui_resources();
    // Test and capture runs leave the player's own profile alone unless they name a file, as the setup screen does.
    if (!state.options.profile_file.empty()) state.profile_store = ProfileStore{state.options.profile_file};
    state.profile_live = setup_uses_player_profile(!state.options.profile_file.empty(), true, !state.options.report_path.empty(),
                                                   !state.options.capture_path.empty(), state.options.test);
    if (state.resources.filesystem == nullptr || state.resources.dialogs == nullptr
        || state.resources.theme_model == nullptr || !state.resources.theme.is_valid() || state.resources.catalog == nullptr) {
        state.failure = "the front end needs the setup screen's data load";
        return false;
    }
    if (auto loaded = data::ui::load_language_text_database(*state.resources.filesystem, state.options.language)) {
        state.text_database.emplace(std::move(loaded.value()));
        state.text_lookup.emplace(*state.text_database);
    } else {
        state.notes.push_back("text database: " + core::format_diagnostic(loaded.error()) + "; captions show their keys");
    }
    MenuTimeline::mark("fe_text_database");
    if (!state.build()) return false;
    MenuTimeline::mark("fe_built");
    state.build_campaign_screen();
    state.build_tutorial_screen();
    state.build_story_screen();
    state.refresh_main_menu();
    MenuTimeline::mark("fe_campaign_screen");
    static_cast<void>(state.prepare_options(true, true));
    if (state.live_options()) static_cast<void>(state.options_screen->prewarm_theme(host, false, true));
    setup.enable_back(state.caption("TEXT_BUTTON_BACK"));
    if (state.options.audio) {
        state.audio = std::make_unique<MenuAudio>(host, *state.resources.filesystem, *state.resources.catalog);
    }
    MenuTimeline::mark("fe_audio");
    for (const std::string& note : state.notes) UtilityFunctions::print("EAWR front end note: ", text(note));
    if (state.audio) {
        for (const std::string& problem : state.audio->problems())
            UtilityFunctions::print("EAWR front end audio note: ", text(problem));
    }
    // FES-09: the first showing fades up from black over two seconds (not in a scripted run).
    if (!state.options.test) {
        state.fading = true;
        state.fade_started_ms = Time::get_singleton()->get_ticks_msec();
        state.fade->set_color(Color(0.0F, 0.0F, 0.0F, 1.0F));
    }
    state.layout();
    state.startup_sequence = data::ui::StartupMovieSequence{state.options.skip_intros};
    if (!state.options.test && state.options.capture_path.empty() && !state.startup_sequence.current().empty()) {
        state.startup_active = true;
        state.startup_layer = memnew(CanvasLayer);
        state.startup_layer->set_layer(100);
        host.add_child(state.startup_layer);
        state.startup_black = memnew(ColorRect);
        state.startup_black->set_color(Color(0, 0, 0));
        state.startup_black->set_mouse_filter(Control::MOUSE_FILTER_STOP);
        state.startup_layer->add_child(state.startup_black);
        state.startup_picture = memnew(TextureRect);
        state.startup_picture->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
        state.startup_picture->set_stretch_mode(TextureRect::STRETCH_SCALE);
        state.startup_picture->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        state.startup_black->add_child(state.startup_picture);
        state.startup_black->set_size(host.get_viewport()->get_visible_rect().size);
        state.startup_next();
    } else state.show_screen();
    state.front_end_ready = true;
    state.music_playing = state.audio && state.audio->music_playing();
    UtilityFunctions::print("EAWR front end ready");
    return true;
}

void FrontEndMode::input(const Ref<InputEvent>& event) {
    State& state = *state_;
    if (state.startup_active) {
        const auto* key = Object::cast_to<InputEventKey>(event.ptr());
        if (key && key->is_pressed() && !key->is_echo()) {
            const auto input = key->get_keycode() == KEY_ESCAPE ? data::ui::StartupMovieInput::escape
                : key->get_keycode() == KEY_SPACE ? data::ui::StartupMovieInput::space
                : data::ui::StartupMovieInput::other_key;
            if (state.startup_sequence.skip(input)) state.startup_next();
        }
        state.host->get_viewport()->set_input_as_handled();
        return;
    }
    if (state.attract && state.attract->running()) state.attract->input(event);
}

bool FrontEndMode::startup_playing() const { return state_->startup_active; }

void FrontEndMode::window_activated() {
    State& state = *state_;
    if (state.attract && state.attract->running()) state.attract->window_activated();
}

// The host's multiplayer campaign launch skips start_campaign(), and the host stops calling process() once the
// campaign runs, so sync_attract would never stop the demo battle behind the campaign's own battles (#4561).
void FrontEndMode::release_menu_images() { state_->release_for_campaign(); }

void FrontEndMode::campaign_started_by_host() {
    state_->stop_attract("campaign start");
    state_->release_for_campaign();
    state_->begin_campaign();
}

void FrontEndMode::return_to_main_menu() {
    State& state = *state_;
    state.campaign_started = false;
    state.campaign_launching = false;
    state.returned_to_menu = true;
    // begin_campaign() hid the shell's art; show_screen() draws the menu on the next frame and
    // closes whatever screen started the game (the setup screen, the campaign staging screen).
    if (state.overlay != nullptr) state.overlay->show();
    state.nav.reset();
    // A shell that never left the main menu still redraws it: the art was hidden for the game.
    if (state.shown && *state.shown == model::FrontEndScreen::main_menu) state.shown.reset();
    // The Escape that closed the in-game menu is not a press on the main menu (which quits).
    state.escape_was_down = true;
    UtilityFunctions::print("EAWR front end returned to the main menu");
}

void FrontEndMode::show_load_failure(const std::string& reason) {
    state_->show_notice("TEXT_BUTTON_LOAD_GAME", reason);
}

// #6611, #6880: a battle that stopped with an error (a refused save, a load that failed after it started) leaves the
// player on the main menu with the failure's headline, code and first line, as the setup screen's box does.
std::string FrontEndMode::launch_campaign(const presentation::ui::CampaignStartRequest& request) {
    auto& options = state_->options;
    return options.campaign_launcher ? options.campaign_launcher(request) : "The campaign launcher is unavailable.";
}

void FrontEndMode::show_refusal(const std::string& reason, const std::string_view headline) {
    const auto refusal = model::setup_start_refusal(reason, headline);
    UtilityFunctions::printerr(String::utf8(("EAWR front end battle refused: " + refusal.first_line).c_str()));
    state_->show_notice("TEXT_BUTTON_LOAD_GAME", refusal.lines[0],
                        refusal.lines[0] + "\n" + refusal.lines[1] + "\n" + refusal.lines[2]);
}

bool FrontEndMode::owns_frame() const {
    return over_backdrop(state_->nav.current());
}

std::optional<int> FrontEndMode::process() {
    State& state = *state_;
    if (state.startup_active) {
        // The longest frame by the wall clock (the engine caps the frame time it reports).
        const auto preload_start = Time::get_singleton()->get_ticks_usec();
        if (state.startup_frames != 0 && state.startup_last_usec != 0)
            state.startup_longest_usec = std::max(state.startup_longest_usec, preload_start - state.startup_last_usec);
        state.startup_last_usec = preload_start;
        state.preload_attract();
        state.startup_longest_preload = std::max(state.startup_longest_preload,
            static_cast<double>(Time::get_singleton()->get_ticks_usec() - preload_start) / 1e6);
        state.startup_process(state.host->get_process_delta_time());
        return std::nullopt;
    }
    if (state.quit_confirm_open()) {
        if (const auto result = state.poll_quit_confirm(); result) return result;
    }
    MenuTimeline::frame(state.attract != nullptr && state.attract->visible());
    state.layout();
    if (state.fading) {
        const double elapsed = (Time::get_singleton()->get_ticks_msec() - state.fade_started_ms) / 1000.0;
        const double alpha = std::clamp(1.0 - elapsed / fade_up_seconds, 0.0, 1.0);
        state.fade->set_color(Color(0.0F, 0.0F, 0.0F, static_cast<float>(alpha)));
        if (alpha <= 0.0) { state.fading = false; state.fade->hide(); }
    }
    ++state.frames;
    // Escape is read every frame, so a key that closed the settings screen is not a new press on the
    // main menu (which quits).
    const bool escape = console_escape_down(Input::get_singleton()->is_physical_key_pressed(KEY_ESCAPE));
    bool escape_edge = escape && !state.escape_was_down;
    state.escape_was_down = escape;
    if (state.escape_swallow) {
        if (!escape) state.escape_swallow = false;
        else escape_edge = false;
    }
    const auto screen_at_start = state.nav.current();
    if (state.load_screen != nullptr && !UtilityFunctions::is_instance_id_valid(state.load_id)) {
        state.load_screen = nullptr;
        if (!state.campaign_started && state.nav.current() == model::FrontEndScreen::load_game)
            static_cast<void>(state.nav.back());
    }
    if (state.credits_screen != nullptr && !UtilityFunctions::is_instance_id_valid(state.credits_id)) {
        // The roll ended or was skipped: back to the menu that opened it.
        state.credits_screen = nullptr;
        if (state.nav.current() == model::FrontEndScreen::credits) static_cast<void>(state.nav.back());
    }
    if (state.options_open && state.nav.current() == model::FrontEndScreen::network_options && state.live_options()
        && state.options_screen->page() == EawrOptionsScreen::Page::hub) static_cast<void>(state.options_screen->press("IDC_OK_MAIN"));
    if (state.options_open && (state.live_options() == nullptr || !state.options_screen->shown())) {
        // The settings screen closed itself (its hub's Back, or Esc on the hub).
        state.options_open = false;
        if (state.nav.current() == model::FrontEndScreen::options || state.nav.current() == model::FrontEndScreen::network_options) static_cast<void>(state.nav.back());
    }
    // Back from the setup screen (its Back button or Escape).
    const auto screen = state.nav.current();
    if ((screen == model::FrontEndScreen::skirmish_setup || screen == model::FrontEndScreen::lan_setup || screen == model::FrontEndScreen::online_setup)
        && state.setup->visible() && state.setup->take_back()) {
        // MAT-14: lobby Cancel returns directly to main; single-player staging returns to its menu.
        if (screen == model::FrontEndScreen::lan_setup || screen == model::FrontEndScreen::online_setup)
            state.nav.reset();
        else static_cast<void>(state.nav.back());
    }
    state.show_screen();
    if (state.frames > 1 && state.nav.current() == model::FrontEndScreen::main_menu
        && !state.options_prewarm_done && !state.options_prewarm_failed) static_cast<void>(state.prepare_options(false));
    state.sync_attract();
    if (MenuTimeline::active() && state.frames >= 600
        && (!state.attract || !state.attract->running() || state.attract->visible()))
        MenuTimeline::end("menu_and_attract_ready");
    if (state.options.test && state.options.start_battle && state.setup->start_pending()) {
        UtilityFunctions::print("EAWR front end start pressed: attract running ",
                                state.attract != nullptr && state.attract->running());
        state.exit_reason = "test_complete";
        return 0;
    }
    if (state.audio) {
        const auto current = state.nav.current();
        state.audio->set_music(is_menu(current) || current == model::FrontEndScreen::options
            || current == model::FrontEndScreen::load_game || current == model::FrontEndScreen::campaign_setup
            || current == model::FrontEndScreen::tutorial_picker || current == model::FrontEndScreen::story_selection
            || state.setup->visible());
        state.music_playing = state.audio->music_playing();
    }
    if (state.options.test) {
        // FES-03: sample before each scripted gesture, after the normal playback update.
        // Sample every loading/return frame: the shell pauses while a battle owns the frame.
        if (state.audio && (state.options.battle_round_trip || state.frames % 8 == 0))
            UtilityFunctions::print("EAWR front end music phase: ", text(model::to_string(state.nav.current())),
                                    "; playing ", state.audio->music_playing(), "; position ", state.audio->music_position());
        if (state.frames == 4 && state.audio) {
            UtilityFunctions::print("EAWR front end music: ", state.audio->music_playing() ? "playing " : "silent ",
                                    text(state.audio->music_file()));
            // #3165: the bus the music plays on and the levels of the shared layout, in dB.
            AudioServer* server = AudioServer::get_singleton();
            const auto level = [server](const audio_buses::Bus bus) {
                const int32_t index = server != nullptr ? server->get_bus_index(audio_buses::names[bus]) : -1;
                return index < 0 ? std::string("missing")
                                 : std::to_string(static_cast<double>(server->get_bus_volume_db(index)));
            };
            UtilityFunctions::print("EAWR front end buses: music_bus=", text(state.audio->music_bus()),
                                    " sfx_db=", text(level(audio_buses::sfx)), " voice_db=", text(level(audio_buses::voice)),
                                    " music_db=", text(level(audio_buses::music)), " mix_db=", text(level(audio_buses::mix)));
        }
        if (const auto result = state.run_test()) {
            if (state.exit_reason.empty()) state.exit_reason = "test_complete";
            return result;
        }
    }
    const auto current = state.nav.current();
    if (current != screen_at_start) escape_edge = false;
    // A notice box (a refused start) is modal: the screen under it waits.
    if (state.notice_open()) return std::nullopt;
    // The quit confirmation is modal too: the menu under it waits for Yes or No.
    if (state.quit_confirm_open()) return std::nullopt;
    // WGP-72: so is New Campaign's tutorial question; its answer opens the next screen.
    if (state.question_box != nullptr || State::question_answer) {
        const bool answered = State::question_answer.has_value();
        if (const auto result = state.poll_question(); result) return result;
        if (answered || state.question_box != nullptr) return std::nullopt; // the screen it opened shows next frame
    }
    if (current == model::FrontEndScreen::story_selection) {
        // MNU-33: Escape is Back, as on the menus it came from.
        if (escape_edge) {
            if (const auto result = state.step(model::escape(state.nav)); result) return result;
            return std::nullopt;
        }
        return state.poll_story();
    }
    if (current == model::FrontEndScreen::campaign_setup) {
        // MNU-34: Escape is Cancel, as on the menus it came from.
        if (escape_edge) {
            if (state.campaign_screen && state.campaign_screen->cancel_options()) return std::nullopt;
            if (const auto result = state.step(model::escape(state.nav)); result) return result;
            return std::nullopt;
        }
        return state.poll_campaign();
    }
    if (current == model::FrontEndScreen::tutorial_picker) {
        // FES-15: Escape is Cancel, as on the menus it came from.
        if (escape_edge) {
            if (const auto result = state.step(model::escape(state.nav)); result) return result;
            return std::nullopt;
        }
        return state.poll_tutorial();
    }
    if (!is_menu(current)) return std::nullopt;
    // FES-03: Escape is Back on the sub-menus; on the main menu it asks first (FES-18).
    if (escape_edge) {
        if (current == model::FrontEndScreen::main_menu) { state.ask_quit(); return std::nullopt; }
        if (const auto result = state.step(model::escape(state.nav)); result) return result;
        return std::nullopt;
    }
    return state.poll_menu(state.menus[menu_index(current)]);
}

} // namespace eawr::presentation::godot_backend
