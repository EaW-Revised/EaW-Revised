#include "eawr/core/load_profile.hpp"
#include "battle_audio.hpp"

#include <godot_cpp/classes/os.hpp>
#include "audio_output.hpp"
#include "audio_buses.hpp"

#include "eawr/presentation/space/space.hpp"
#include "eawr/skirmish/start.hpp"

#include <godot_cpp/classes/audio_effect_hard_limiter.hpp>
#include <godot_cpp/classes/audio_server.hpp>
#include <godot_cpp/classes/audio_stream_mp3.hpp>
#include <godot_cpp/classes/audio_stream_wav.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "battle_audio_internal.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace battle_audio_detail;


BattleAudio::BattleAudio(godot::Node3D& host, std::shared_ptr<const vfs::Vfs> filesystem, const data::Catalog& catalog,
                         const Options options)
    : host_(&host), filesystem_(std::move(filesystem)), catalog_(&catalog), options_(options) {
    // #443: Godot's 3D players hear only through a Camera3D of their world, and the renderer draws
    // with a bare camera of its own, so the listener lives in a never-drawn viewport on the same
    // world with a camera that makes it a listener (without one every 3D sound mixed to silence).
    listener_viewport_ = memnew(godot::SubViewport);
    listener_viewport_->set_size(godot::Vector2i(2, 2));
    listener_viewport_->set_update_mode(godot::SubViewport::UPDATE_DISABLED);
    listener_viewport_->set_as_audio_listener_3d(true);
    listener_camera_ = memnew(godot::Camera3D);
    listener_viewport_->add_child(listener_camera_);
    listener_ = memnew(godot::AudioListener3D);
    listener_viewport_->add_child(listener_);
    host_->add_child(listener_viewport_);
    // BA-45: FoC's volume sliders at their defaults, 0.75 each, a channel's level its slider times
    // the master's. Localized WAVs, other WAVs and music play on their own buses (SND-60)
    // at the channel slider into a mix bus at the master slider, which feeds Master; the report
    // meters each (a muted Master still meters the buses that feed it).
    godot::AudioServer* server = godot::AudioServer::get_singleton();
    // The layout is the front end's too (audio_buses.hpp): one set of buses per run.
    std::array<godot::Ref<godot::AudioEffectCapture>, audio_buses::count> captures;
    const auto indices = audio_buses::open(&captures);
    for (std::size_t index = 0; index < buses_.size(); ++index) {
        buses_[index].name = audio_buses::names[index];
        buses_[index].index = indices[index];
        buses_[index].capture = captures[index];
    }
    set_mix_levels(options_.levels);
    // Diagnostic knob for the pool-size curve (#8667): EAWR_AUDIO_VOICES_3D sets the 3D voice count (default: retail's 32).
    {
        std::size_t pool = std::clamp<std::size_t>(options_.voices_3d, 1, 1024);
        const godot::String text = godot::OS::get_singleton()->get_environment("EAWR_AUDIO_VOICES_3D");
        if (text.is_valid_int()) pool = static_cast<std::size_t>(std::clamp<std::int64_t>(text.to_int(), 1, 1024));
        voices_ = audio::Voices(pool);
        std::size_t scale = std::max<std::size_t>(1, options_.instance_scale);
        const godot::String scale_text = godot::OS::get_singleton()->get_environment("EAWR_AUDIO_INSTANCE_SCALE");
        if (scale_text.is_valid_int()) scale = static_cast<std::size_t>(std::clamp<std::int64_t>(scale_text.to_int(), 1, 64));
        voices_.set_instance_scale(scale);
        voice_states_.assign(voices_.total(), VoiceState{});
    }
    for (std::size_t index = 0; index < voices_.pool_3d(); ++index) players_3d_.push_back(make_player_3d());
    // #8667: spare players for soft cuts; a stolen voice's player lingers silent while its replacement starts on a spare.
    for (std::size_t index = 0; index < soft_cut_spares; ++index) spare_3d_.push_back(make_player_3d());
    for (std::size_t index = 0; index < audio::Voices::voices_2d; ++index) {
        auto* player = memnew(godot::AudioStreamPlayer);
        const godot::String name = godot::String("EAWR_Pan_") + godot::String::num_int64(static_cast<std::int64_t>(index));
        auto& bus = pan_buses_[index];
        bus = server->get_bus_index(name);
        if (bus < 0) {
            bus = server->get_bus_count();
            server->add_bus();
            server->set_bus_name(bus, name);
        }
        while (server->get_bus_effect_count(bus) > 0) server->remove_bus_effect(bus, 0);
        panners_[index].instantiate();
        server->add_bus_effect(bus, panners_[index]);
        server->set_bus_send(bus, buses_[1].name);
        player->set_bus(name);
        host_->add_child(player);
        players_2d_.push_back(player);
    }
    for (MusicTrack& track : music_tracks_) {
        track.player = memnew(godot::AudioStreamPlayer);
        track.player->set_bus(buses_[2].name);
        host_->add_child(track.player);
    }
    speech_player_ = memnew(godot::AudioStreamPlayer);
    speech_player_->set_bus(buses_[1].name);
    host_->add_child(speech_player_);
    // The viewer has no other sound: muting the master bus mutes the battle.
    options_.muted = options_.muted || audio_output_muted();
    // The demo battle shares the front end's output and mutes no bus: all its events are refused at
    // the source (MAT-18). A battle muted by --eawr-audio off or a capture run mutes Master.
    if (options_.land) previous_master_mute_ = server->is_bus_mute(0);
    if (!options_.attract_silent) server->set_bus_mute(0, options_.muted);
}

BattleAudio::~BattleAudio() { release(); }

void BattleAudio::set_mix_levels(const audio::MixLevels& levels) {
    options_.levels = levels;
    (void)audio_buses::set_levels(levels);
}

void BattleAudio::release() {
    if (released_) return;
    released_ = true;
    if (scan_job_.valid()) scan_job_.wait(); // a preparation scan still running writes this object
    // The worker owns its VFS and private resources; join before player/node teardown.
    audio_loader_.reset();
    audio_prefetcher_.reset();
    async_prepare_.reset(); // an unfinished preload: stops and joins its readers
    pending_audio_.clear();
    pending_music_.reset();
    const auto backend = event_backend();
    for (const auto& [handle, state] : event_states_) {
        (void)state;
        events_.stop(handle, backend);
    }
    event_states_.clear();
    (void)events_.service(0.0, false, {}, random_, registry_, backend);
    for (std::size_t voice = 0; voice < voice_states_.size(); ++voice) {
        voices_.finished(voice);
        end_voice(voice);
    }
    speech_stream_.finished(false);
    while (speech_queue_.front()) speech_queue_.pop();
    for (godot::AudioStreamPlayer3D* player : players_3d_) {
        player->stop();
        player->queue_free();
    }
    for (godot::AudioStreamPlayer3D* player : spare_3d_) {
        player->stop();
        player->queue_free();
    }
    for (const SoftCut& cut : releasing_) {
        cut.player->stop();
        cut.player->queue_free();
    }
    spare_3d_.clear();
    releasing_.clear();
    for (godot::AudioStreamPlayer* player : players_2d_) {
        player->stop();
        player->queue_free();
    }
    for (MusicTrack& track : music_tracks_) {
        track.player->stop();
        track.player->queue_free();
    }
    speech_player_->stop();
    speech_player_->queue_free();
    listener_viewport_->queue_free();
    if (options_.land && !options_.attract_silent) {
        if (auto* server = godot::AudioServer::get_singleton())
            server->set_bus_mute(0, previous_master_mute_ || audio_output_muted());
        audio_buses::set_voice_gain_db(0.0);
    }
    players_3d_.clear();
    players_2d_.clear();
}

godot::AudioStreamPlayer3D* BattleAudio::make_player_3d() {
    auto* player = memnew(godot::AudioStreamPlayer3D);
    // BA-11: the falloff is FoC's, applied as the player's volume; Godot only pans.
    player->set_attenuation_model(godot::AudioStreamPlayer3D::ATTENUATION_DISABLED);
    player->set_max_distance(0.0F);
    player->set_attenuation_filter_cutoff_hz(20500.0F);
    player->set_attenuation_filter_db(0.0F);
    player->set_doppler_tracking(godot::AudioStreamPlayer3D::DOPPLER_TRACKING_DISABLED);
    player->set_bus(buses_[0].name);
    host_->add_child(player);
    return player;
}

} // namespace eawr::presentation::godot_backend
