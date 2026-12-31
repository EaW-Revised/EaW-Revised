#include "ability_loop_audio.hpp"
#include "eawr/presentation/ui/land_garrison_sounds.hpp"
#include "eawr/core/load_profile.hpp"
#include "battle_audio.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/core/text.hpp"
#include "audio_output.hpp"

#include "eawr/presentation/space/debris.hpp"
#include "eawr/presentation/space/space.hpp"
#include "eawr/presentation/audio/land_response.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/data/tag_trace.hpp"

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
#include <bit>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "battle_audio_internal.hpp"
#include "eawr/presentation/audio/audio_degradation.hpp"
#include "eawr/presentation/audio/hardpoint_loss.hpp"
#include "eawr/presentation/audio/unit_loss.hpp"
#include "eawr/presentation/audio/last_seen_walk.hpp"
#include "eawr/presentation/audio/land_sfx.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/presentation/audio/gift_notifications.hpp"
#include "eawr/presentation/ui/pads.hpp"

namespace eawr::presentation::godot_backend {
void BattleAudio::loading_complete() {
    // WBF-10: resolved through the ordinary SFX event/voice path, including mute policy.
    if (!released_) play(event("GUI_Text_Hint_SFX", "local Begin"), std::nullopt, false, "loading_complete");
}
bool BattleAudio::campaign_briefing(const std::string_view event_name) {
    if (released_) return false;
    if (!admits_battle_audio()) { ++attract_refused_; return false; } // MAT-18
    const auto* speech = speech_event(event_name);
    if (!speech) return false;
    if (!speech_queue_.push(speech, "campaign_briefing")) { ++speech_overflow_; return false; }
    ++speech_queued_;
    return true;
}
using namespace godot;
namespace tactical = sim::tactical;
using namespace battle_audio_detail;

namespace battle_audio_detail {

[[nodiscard]] float decibels(const double linear) {
    return linear <= 1.0e-4 ? -80.0F : static_cast<float>(20.0 * std::log10(linear));
}
} // namespace battle_audio_detail

namespace {

// The report keeps this many music and response rows.
constexpr std::size_t log_limit = 256;
// How long a voice asked to play counts as playing before its player reports it (a few physics steps).
constexpr double start_grace_seconds = 0.1;
// BA-51: a timed ability whose last read had at most this many frames left ended by itself.
constexpr std::uint32_t natural_end_frames = 2;

[[nodiscard]] audio::LandResponseRoster land_roster(const LiveSessionView& live) {
    return {live.squadron_of(), live.squadron_members(), live.sensor_visible_units(), live.local_player()};
}

[[nodiscard]] sim::EntityId land_leader(const LiveSessionView& live, const sim::EntityId root,
                                        const std::set<sim::EntityId>& silent) {
    return land_roster(live).leader(root,
        [&](const auto id) { return live.snapshot_index().instance(id); },
        [&](const auto& unit) { return live.can_control(unit); },
        [&](const auto id) { return silent.contains(id) || live.script_sound_silent(id, false); });
}

[[nodiscard]] std::vector<sim::EntityId> land_speakers(const LiveSessionView& live,
        const std::span<const sim::EntityId> selected, const std::set<sim::EntityId>& silent) {
    return land_roster(live).speakers(selected, [&](const auto id) { return land_leader(live, id, silent); });
}

[[nodiscard]] double to_double(const sim::math::Fixed value) {
    return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
}

[[nodiscard]] audio::Vec3 vec(const sim::math::Vec3& value) {
    return {to_double(value.x), to_double(value.y), to_double(value.z)};
}

// Source (Z up) to Godot (Y up): (x, z, -y), the inverse of space::source_from_render.
[[nodiscard]] godot::Vector3 render(const audio::Vec3& source) {
    return {static_cast<float>(source[0]), static_cast<float>(source[2]), static_cast<float>(-source[1])};
}
} // namespace

void BattleAudio::script_audio(const platform::LivePresentationCall& call) {
    if (released_) return;
    if (script_audio_log_.size() < log_limit) {
        std::string row = std::to_string(call.tick) + " " + call.name;
        for (const auto& word : call.arguments) row += " " + word;
        script_audio_log_.push_back(std::move(row));
    }
    if (call.name == "Play_SFX_Event") { script_sound(call); return; }
    const auto parsed = audio::parse_script_audio_call(call.name, call.arguments);
    if (!parsed || script_switches_.apply(*parsed)) return;
    using Kind = audio::ScriptAudioCall::Kind;
    switch (parsed->kind) {
    case Kind::stop_sfx: stop_script_sfx(*parsed); break;
    case Kind::play_music:
    case Kind::stop_all_music:
    case Kind::resume_music: script_music(*parsed); break;
    case Kind::stop_all_speech:
        // The stream playing is cut; speech queued behind it still follows.
        speech_player_->stop();
        speech_stream_.finished(false);
        break;
    case Kind::allow_enemy_sighted: sightings_.set_enemy_seen(!parsed->flag); break;
    case Kind::weather_audio_pause: weather_paused_ = parsed->flag; break; // OPC-25
    case Kind::master_volume_restore:
    default: break;
    }
}

void BattleAudio::script_music(const audio::ScriptAudioCall& call) {
    // The demo battle has no music, and the result summary's track (WBF-47) stays once it started.
    if (!music_ || !admits_battle_audio() || summary_event_) return;
    // The battle's opening music is the load's (BA-43): a script that picks the music first replaces it. A call that
    // changes nothing (an unknown event, or one without files) leaves the opening to start (OPC-21).
    const auto take_over = [this] {
        music_begun_ = true;
        music_tick_ = fired_through_;
    };
    using Kind = audio::ScriptAudioCall::Kind;
    if (call.kind == Kind::play_music) {
        const auto event = std::find_if(music_events_.begin(), music_events_.end(),
            [&](const auto& entry) { return same(entry.name, call.event); });
        if (event == music_events_.end()) {
            if (missing_events_.insert("music: " + call.event).second) audio::record_undefined_event(call.event, "music");
            return;
        }
        if (const auto cue = music_->script(&*event)) {
            take_over();
            cue_music(*cue);
        }
        return;
    }
    take_over();
    if (call.kind == Kind::stop_all_music) {
        music_->stop();
        stop_music_streams();
    } else if (const auto cue = music_->resume(random_)) {
        cue_music(*cue);
    }
}

void BattleAudio::stop_music_streams() {
    pending_music_.reset();
    for (MusicTrack& track : music_tracks_) {
        if (track.player->get_stream().is_valid() && music_stream_log_.size() < log_limit) {
            music_stream_log_.push_back(std::to_string(clock_) + " close " + track.file);
        }
        track.player->stop();
        track.player->set_stream({});
        track.playing = false;
    }
}

void BattleAudio::stop_script_sfx(const audio::ScriptAudioCall& call) {
    const audio::SfxEvent* sfx = registry_.find(call.event);
    if (!sfx) return;
    std::vector<audio::EventQueue::Handle> handles;
    for (const auto& [handle, state] : event_states_) {
        if (state.event == sfx && state.attached == call.object) handles.push_back(handle);
    }
    const auto backend = event_backend();
    for (const auto handle : handles) events_.stop(handle, backend, call.fade_seconds);
}

void BattleAudio::script_sound(const platform::LivePresentationCall& call) {
    if (call.arguments.size() < 5 || call.arguments.size() > 6) return;
    const auto parse = [](const std::string& text, auto& value) {
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size();
    };
    std::int64_t x{}, y{}, z{};
    sim::EntityId entity{};
    if (!parse(call.arguments[1], x) || !parse(call.arguments[2], y) || !parse(call.arguments[3], z)
        || !parse(call.arguments[4], entity)) return;
    double volume = 1.0;
    if (call.arguments.size() == 6) {
        std::uint64_t bits{};
        if (!parse(call.arguments[5], bits)) return;
        volume = std::bit_cast<double>(bits);
        if (!std::isfinite(volume)) return;
        volume = std::max(0.0, volume);
    }
    const audio::Vec3 position{to_double(sim::math::Fixed::from_raw(x)), to_double(sim::math::Fixed::from_raw(y)),
        to_double(sim::math::Fixed::from_raw(z))};
    if (const auto handle = play(registry_.find(call.arguments[0]), position, false, "script_sfx", sim::invalid_entity_id, entity))
        event_states_.at(*handle).volume_multiplier = volume;
}

std::optional<audio::EventQueue::Handle> BattleAudio::play(const audio::SfxEvent* sfx,
    const std::optional<audio::Vec3> position, const bool hidden, const std::string& reason,
    const sim::EntityId loop_child, const sim::EntityId attached, const bool engine_loop) {
    if (!sfx || released_) return std::nullopt;
    FrameTimer play_timer(trace_ ? &trace_play_ms_ : nullptr, true);
    tally(audio_trace::Count::play_calls);
    // MAT-18: every battle event is silent, including non-positional effects and stings.
    // Gate before admission, rather than muting buses shared with the front end's music and UI.
    if (!admits_battle_audio()) {
        ++attract_events_refused_;
        if (speech_class(*sfx)) ++attract_refused_;
        if (sfx->is_3d) ++attract_3d_refused_;
        if (!sfx->is_3d && reason == "death") ++attract_2d_deaths_refused_;
        return std::nullopt;
    }
    // OPC-24: a class a script switched off takes no new sound.
    if (!script_switches_.allows(*sfx)) { ++script_refused_; return std::nullopt; }
    static thread_local std::string request_key;
    request_key.clear();
    request_key.reserve(reason.size() + 1U + sfx->name.size());
    request_key.append(reason);
    request_key.push_back(':');
    request_key.append(sfx->name);
    if (const auto existing = requested_.find(request_key); existing != requested_.end()) ++existing->second;
    else requested_.emplace(request_key, 1U);
    auto& allocation = allocations_[reason];
    ++allocation.requested;
    auto& pressure = pressure_event(*sfx);
    ++pressure.requested;
    ++pressure_second().requested;
    // SND-19: replacement detaches before any gate and cannot be undone by refusal.
    if (attached != sim::invalid_entity_id && sfx->kills_previous_object_sfx) events_.detach(attached, event_backend());
    auto admission = options_.admission;
    admission.speech_stream = speech_stream_.active();
    // BA-10: missing spatial settings preserve sound through the existing 2D admission path.
    auto playback_position = spatial_audio_available_ ? position : std::nullopt;
    // SND-46. Both sides of the distance comparison at the instance limit
    // use the attached object's adjusted height, including the first sample.
    double attachment_height = 0.0;
    if (options_.land && playback_position && attached && reason == "ambient_moving") {
        const auto source = entity_types_.find(attached);
        if (source != entity_types_.end()) {
            if (const auto* sounds = type_of(source->second)) attachment_height = sounds->flyby_height;
        }
        (*playback_position)[2] += attachment_height;
    }
    const auto accepted = events_.admit({{sfx, playback_position, attached ? false : hidden, false, false, clock_},
                                       attached, loop_child != sim::invalid_entity_id || reason == "ability_leech_loop"}, random_, admission);
    if (trace_) {
        audio_trace::Digest& log = digest(audio_trace::Stream::play);
        log.add_text(reason);
        log.add_text(sfx->name);
        log.add_u64(playback_position ? 1U : 0U);
        if (playback_position) for (const double axis : *playback_position) log.add_f64(axis);
        log.add_u64(hidden ? 1U : 0U);
        log.add_u64(attached);
        log.add_u64(loop_child);
        log.add_u64(engine_loop ? 1U : 0U);
        log.add_u64(static_cast<std::uint64_t>(accepted.result));
        log.add_u64(accepted.handle.value_or(0U));
    }
    static thread_local std::string result_key;
    result_key.assign(audio::to_string(accepted.result));
    if (accepted.handle) {
        ++allocation.admitted; ++events_admitted_; tally(audio_trace::Count::play_admitted);
        ++pressure.admitted;
        ++pressure_second().admitted;
    } else {
        ++allocation.refused;
        if (const auto existing = pressure.admission_refused.find(result_key); existing != pressure.admission_refused.end())
            ++existing->second;
        else pressure.admission_refused.emplace(result_key, 1U);
        if (accepted.result == audio::Start::Result::instance_limit) {
            ++pressure.refused_instance_limit;
            ++pressure_second().refused_instance_limit;
        }
    }
    auto& reason_results = results_[reason];
    if (const auto existing = reason_results.find(result_key); existing != reason_results.end()) ++existing->second;
    else reason_results.emplace(result_key, 1U);
    if (accepted.handle) {
        // PA-01: the project data marks the events that carry the distance-gain floor; no call site names one.
        event_states_[*accepted.handle] = {reason, attached, loop_child, engine_loop, hidden, sfx,
            project_audio_.floor_for(sfx->name), 1.0, attachment_height};
        if (loop_child != sim::invalid_entity_id) pad_loops_[loop_child] = *accepted.handle;
    }
    return accepted.handle;
}

audio::EventQueue::Backend BattleAudio::event_backend() {
    return {
        [this](const audio::EventQueue::Sample& cue) { return start_sample(cue); },
        [this](const std::size_t voice) {
            lap(audio_trace::Lap::v_service);
            tally(audio_trace::Count::playing_probes);
            const auto& state = voice_states_[voice];
            const bool playing = state.started && (state.paused || clock_ - state.started_at <= start_grace_seconds
                || (voices_.in_3d_pool(voice) ? players_3d_[voice]->is_playing()
                    : players_2d_[voice - voices_.pool_3d()]->is_playing()));
            lap(audio_trace::Lap::v_playing);
            return playing;
        },
        [this](const std::size_t voice) {
            if (trace_) {
                audio_trace::Digest& log = digest(audio_trace::Stream::stop);
                log.add_u64(voice);
                log.add_u64(voice_states_[voice].event_handle);
                log.add_u64(0U);
            }
            note_pressure_cut(voice, false);
            if (voices_.in_3d_pool(voice)) players_3d_[voice]->stop();
            else players_2d_[voice - voices_.pool_3d()]->stop();
            voices_.finished(voice);
            end_voice(voice);
        },
        [this](const std::size_t voice) {
            if (trace_) {
                audio_trace::Digest& log = digest(audio_trace::Stream::stop);
                log.add_u64(voice);
                log.add_u64(voice_states_[voice].event_handle);
                log.add_u64(1U);
            }
            voices_.set_fading(voice);
        },
        [this](const audio::EventQueue::Sample& cue) { return audio_ready({LoadKind::sfx, cue.values.sample}); }
    };
}

godot::Ref<godot::AudioStreamWAV> BattleAudio::loop_stream(const Sample& sample) {
    if (sample.loop.is_valid()) return sample.loop;
    godot::Ref<godot::AudioStreamWAV> loop = sample.stream->duplicate();
    if (loop.is_valid()) {
        loop->set_loop_mode(godot::AudioStreamWAV::LOOP_FORWARD);
        loop->set_loop_begin(0);
        loop->set_loop_end(static_cast<std::int32_t>(loop->get_data().size() / (loop->is_stereo() ? 4 : 2)));
        sample.loop = loop;
    }
    return loop;
}

audio::Start BattleAudio::start_sample(const audio::EventQueue::Sample& cue) {
    lap(audio_trace::Lap::v_service);
    const auto& metadata = event_states_.at(cue.handle);
    const auto* sfx = cue.request.voice.event;
    const auto position = cue.request.voice.position;
    const auto& reason = metadata.reason;
    const auto attached = metadata.attached;
    const bool engine_loop = metadata.engine_loop;
    const bool hidden = metadata.hidden;
    const audio::Vec3 listener = listener_position_;
    auto& allocation = allocations_[reason];
    auto request = cue.request.voice;
    if (!spatial_audio_available_) request.position.reset();
    request.started_at = clock_;
    ++allocation.samples_requested;
    auto start = voices_.allocate(request, listener, cue.values);
    start.volume *= metadata.volume_multiplier;
    if (trace_) {
        audio_trace::Digest& log = digest(audio_trace::Stream::voice);
        log.add_u64(cue.handle);
        log.add_u64(static_cast<std::uint64_t>(start.result));
        if (start.result == audio::Start::Result::playing) {
            log.add_u64(start.voice);
            log.add_text(start.sample);
            log.add_f64(start.pitch);
            log.add_f64(start.volume);
            log.add_f64(start.pan);
            log.add_u64(start.stopped ? *start.stopped + 1U : 0U);
        }
    }
    if (start.result != audio::Start::Result::playing) {
        ++allocation.samples_failed;
        ++results_[reason]["allocation_" + std::string(audio::to_string(start.result))];
        if (start.result == audio::Start::Result::no_voice) {
            ++pressure_event(*sfx).refused_no_voice;
            ++pressure_second().refused_no_voice;
            tally(audio_trace::Count::voices_refused);
        } else if (start.result == audio::Start::Result::instance_limit) {
            ++pressure_event(*sfx).refused_instance_limit;
            ++pressure_second().refused_instance_limit;
            tally(audio_trace::Count::voices_refused);
        }
        lap(audio_trace::Lap::v_start);
        return start;
    }
    ++allocation.allocated;
    if (speech_class(*sfx)) ++speech_class_starts_;
    if (voices_.in_3d_pool(start.voice)) ++spatial_starts_;
    else ++two_d_starts_;
    if (start.stopped) {
        ++stolen_;
        ++allocation.stolen;
        note_pressure_cut(*start.stopped, true, sfx);
        ++pressure_event(*sfx).stole;
        ++pressure_second().stolen;
        tally(audio_trace::Count::voices_stolen);
        if (voices_.in_3d_pool(*start.stopped)) cut_stolen_3d(*start.stopped);
        else players_2d_[*start.stopped - voices_.pool_3d()]->stop();
        end_voice(*start.stopped);
    }
    const Sample& loaded = sample(start.sample);
    if (!loaded.stream.is_valid()) {
        // Listed under missing_samples; the voice is free again at once.
        ++results_[reason]["sample_missing"];
        voices_.finished(start.voice);
        start.result = audio::Start::Result::no_samples;
        lap(audio_trace::Lap::v_start);
        return start;
    }
    ++played_samples_[start.sample];
    ++allocation.audible;
    const double gain = (voices_.in_3d_pool(start.voice) || (!spatial_audio_available_ && sfx->is_3d))
        && attached && hidden ? 0.0
        : audio::speech_sfx_gain(start.volume, speech_stream_.active(), gui_dialog_);
    if (gain < start.volume) ++ducked_starts_;
    // Footsteps outnumber every other land cue by far: they have their own bound, so they cannot crowd the log.
    const bool animation = reason.starts_with("land_animation_");
    if (reason.starts_with("land_")
        && (animation ? land_animation_logged_ : land_sfx_rows_.size() - land_animation_logged_) < log_limit) {
        if (animation) ++land_animation_logged_;
        land_sfx_rows_.push_back({reason, sfx->name, start.sample, presented_tick_, gain, start.pitch, position, attached, sfx->localized});
    }
    if ((reason == "script_sfx" || reason == "authored_chain" || reason.starts_with("ability_") || reason.starts_with("battle_") || reason.starts_with("economy_") || reason.starts_with("tsw_")
         || reason == "hyperspace_arrival" || reason == "departure_jump" || reason == "response_attack_hardpoint" || reason == "lifetime_detonation"
         || reason == "health_warning" || reason == "response_stop" || reason == "response_guard" || reason == "ambient_moving" || reason.starts_with("ambient_land") || reason.starts_with("weather_land") || reason == "base_under_attack"
         || reason.starts_with("selection_") || reason.starts_with("reinforcement_") || reason.starts_with("engine_") || reason.starts_with("sighting_") || reason.starts_with("command_") || reason.starts_with("response_") || reason == "negative_feedback") && start_rows_.size() < log_limit) {
        start_rows_.push_back({reason, sfx->name, start.sample, presented_tick_, gain, start.pitch, position, attached, sfx->localized});
    }
    VoiceState& state = voice_states_[start.voice];
    state = {start.volume, position.value_or(audio::Vec3{}), true, frames_, clock_, attached, gain};
    state.distance_floor = metadata.distance_floor;
    state.ambient = reason == "ambient_moving" || engine_loop;
    state.engine_loop = engine_loop;
    state.fade_started = clock_;
    const bool fade_loop = engine_loop || reason == "weather_land_loop" || reason == "ambient_land_loop";
    state.fade_seconds = fade_loop && cue.stage == audio::EventQueue::Stage::main ? sfx->loop_fade_in_seconds : 0.0;
    state.event_handle = cue.handle;
    state.event = sfx;
    // A continuous cue loops until stopped; a one-shot lasts its sample's length at its pitch.
    state.duration = cue.continuous || sfx->play_count == -1 ? 0.0
        : loaded.stream->get_length() / std::max(0.05, start.pitch);
    ++pressure_event(*sfx).started;
    {
        auto& second = pressure_second();
        ++second.started;
        std::uint64_t live_3d = 0, live_2d = 0;
        for (std::size_t index = 0; index < voice_states_.size(); ++index) {
            if (!voice_states_[index].started && index != start.voice) continue;
            if (voices_.in_3d_pool(index)) ++live_3d;
            else ++live_2d;
        }
        second.peak_3d = std::max(second.peak_3d, live_3d);
        second.peak_2d = std::max(second.peak_2d, live_2d);
    }
    state.paused = (paused_ && audio::pauses_with_game(*sfx, voices_.in_3d_pool(start.voice)))
        || (weather_paused_ && weather_loop_ && sfx == weather_loop_);
    lap(audio_trace::Lap::v_start);
    if (cue.continuous) tally(audio_trace::Count::continuous_starts);
    if (voices_.in_3d_pool(start.voice)) {
        godot::AudioStreamPlayer3D* player = players_3d_[start.voice];
        player->set_bus(buses_[sfx->localized ? 1 : 0].name);
        player->set_stream(loaded.stream);
        lap(audio_trace::Lap::v_start_godot);
        if (cue.continuous) {
            // WBP-20: a loop copy of the sample (built once per sample, apart from the one-shot stream).
            const godot::Ref<godot::AudioStreamWAV> loop = loop_stream(loaded);
            if (loop.is_valid()) player->set_stream(loop);
        }
        lap(audio_trace::Lap::v_start_loop);
        player->set_position(render(state.position));
        player->set_pitch_scale(static_cast<float>(start.pitch));
        const double distance = std::sqrt(std::pow(state.position[0] - listener[0], 2.0)
                                          + std::pow(state.position[1] - listener[1], 2.0)
                                          + std::pow(state.position[2] - listener[2], 2.0));
        const float gain_db = decibels((state.fade_seconds > 0.0 ? 0.0 : gain)
            * audio::falloff_gain(distance, sfx->saturation_distance, space_, metadata.distance_floor));
        start_distance_[reason].add(distance);
        start_gain_db_[reason].add(gain_db);
        player->set_volume_db(gain_db);
        player->play();
        player->set_stream_paused(state.paused);
    } else {
        godot::AudioStreamPlayer* player = players_2d_[start.voice - voices_.pool_3d()];
        const auto slot = start.voice - voices_.pool_3d();
        panners_[slot]->set_pan(static_cast<float>(start.pan * 2.0 - 1.0));
        godot::AudioServer::get_singleton()->set_bus_send(pan_buses_[slot], buses_[sfx->localized ? 1 : 0].name);
        player->set_stream(loaded.stream);
        lap(audio_trace::Lap::v_start_godot);
        if (cue.continuous) {
            const godot::Ref<godot::AudioStreamWAV> loop = loop_stream(loaded);
            if (loop.is_valid()) player->set_stream(loop);
        }
        lap(audio_trace::Lap::v_start_loop);
        player->set_pitch_scale(static_cast<float>(start.pitch));
        player->set_volume_db(decibels(state.fade_seconds > 0.0 ? 0.0 : gain));
        player->play();
        player->set_stream_paused(state.paused);
    }
    lap(audio_trace::Lap::v_start_godot);
    max_voices_ = std::max<std::uint64_t>(max_voices_, voices_.playing_count());
    return start;
}

const BattleAudio::BuildSounds& BattleAudio::build_sounds(const std::string& faction) {
    if (const auto found = build_sounds_.find(faction); found != build_sounds_.end()) return found->second;
    BuildSounds sounds;
    if (auto object = catalog_->resolve(faction, data::Category::faction)) {
        sounds.started = event(tag(object.value(), "SFXEvent_Tactical_Object_Building_Started"), faction);
        sounds.loop = event(tag(object.value(), "SFXEvent_Tactical_Object_Building_Loop"), faction);
        sounds.complete = event(tag(object.value(), "SFXEvent_Tactical_Object_Building_Complete"), faction);
        sounds.captured = event(tag(object.value(), "SFXEvent_HUD_Build_Pad_Captured"), faction);
        sounds.lost = event(tag(object.value(), "SFXEvent_HUD_Build_Pad_Lost"), faction);
        sounds.sold = event(tag(object.value(), "SFXEvent_Tactical_Object_Sold"), faction);
    }
    return build_sounds_.emplace(faction, sounds).first->second;
}

void BattleAudio::update_pause(const bool paused, const double delta) {
    const bool changed = paused_ != paused;
    if (changed) ++pause_transitions_;
    paused_ = paused;
    for (std::size_t voice = 0; voice < voice_states_.size(); ++voice) {
        auto& state = voice_states_[voice];
        const auto* sfx = voices_.playing(voice);
        if (!state.started || !sfx) continue;
        const bool spatial = voices_.in_3d_pool(voice);
        const bool hold = (paused && audio::pauses_with_game(*sfx, spatial))
            || (weather_paused_ && weather_loop_ && sfx == weather_loop_);
        double position{};
        // #8667: a voice that neither is nor becomes held needs no Godot call (the position only feeds the pause report).
        if (hold || state.paused) {
            tally(audio_trace::Count::pause_godot, 2U);
            if (spatial) {
                auto* player = players_3d_[voice];
                player->set_stream_paused(hold);
                position = player->get_playback_position();
            } else {
                auto* player = players_2d_[voice - voices_.pool_3d()];
                player->set_stream_paused(hold);
                position = player->get_playback_position();
            }
        }
        if (hold) {
            if (state.paused) pause_position_drift_ = std::max(pause_position_drift_, std::abs(position - state.paused_position));
            else if (spatial) ++pause_3d_;
            else ++pause_2d_loops_;
            state.paused_position = position;
            ++paused_voice_frames_;
            // Preserve fade progress and the backend-start grace across a long pause.
            state.started_at += std::max(0.0, delta);
            state.fade_started += std::max(0.0, delta);
        }
        if (trace_) {
            audio_trace::Digest& log = digest(audio_trace::Stream::voice);
            log.add_u64(voice);
            log.add_u64(hold ? 1U : 0U);
        }
        state.paused = hold;
    }
    speech_player_->set_stream_paused(paused);
    if (paused && speech_stream_.active()) {
        const double position = speech_player_->get_playback_position();
        if (changed) ++pause_speech_;
        else pause_position_drift_ = std::max(pause_position_drift_, std::abs(position - speech_paused_position_));
        speech_paused_position_ = position;
        speech_started_at_ += std::max(0.0, delta);
        ++paused_speech_frames_;
    }
}

void BattleAudio::release_soft_cuts() {
    std::erase_if(releasing_, [this](const SoftCut& cut) {
        if (clock_ < cut.release_at) return false;
        cut.player->stop();
        spare_3d_.push_back(cut.player);
        return true;
    });
}

// A stolen voice that has been playing is not stopped mid-sample: its player is muted (Godot ramps the volume over one mix
// buffer) and kept for soft_cut_seconds, and the voice gets a spare player for the new sound. A voice that started in this
// very frame never sounded, and without a spare the cut is the retail hard stop.
void BattleAudio::cut_stolen_3d(const std::size_t voice) {
    godot::AudioStreamPlayer3D* const victim = players_3d_[voice];
    const VoiceState& state = voice_states_[voice];
    if (!state.started || state.frame == frames_ || state.paused) {
        victim->stop();
        ++hard_cuts_;
        return;
    }
    if (spare_3d_.empty()) {
        ++soft_cut_exhausted_;
        victim->stop();
        ++hard_cuts_;
        return;
    }
    victim->set_volume_db(-80.0F);
    releasing_.push_back({victim, clock_ + soft_cut_seconds});
    players_3d_[voice] = spare_3d_.back();
    spare_3d_.pop_back();
    ++soft_cuts_;
}

void BattleAudio::update_voices(const audio::Vec3& listener, const LiveSessionView& live) {
    release_soft_cuts();
    const auto backend = event_backend();
    const auto latest = live.battle_frame().latest;
    // SND-19: a chain's source is independent of the primary's attachment. Check the
    // current snapshot before natural completion can release a removed source's assist.
    events_.cancel_missing_chains([&](const std::uint64_t source) {
        if (!latest || !space::find_instance(*latest, source)) return false;
        if (!options_.land) return true;
        // A pending assist belongs to the original body. Losing control, sight
        // or that speaker cancels it, even if another member could now answer.
        return land_leader(live, land_roster(live).root(source), silent_sources_) == source;
    });
    std::uint64_t local_bit = 0;
    if (latest) {
        const auto players = latest->players();
        for (std::size_t index = 0; index < players.size(); ++index) {
            if (players[index].player_id == live.local_player()) local_bit = std::uint64_t{1} << index;
        }
    }
    lap(audio_trace::Lap::v_chains);
    // SND-11/18: refresh queued attachments too; deletion cannot leave a delayed event behind.
    for (auto& [handle, state] : event_states_) {
        if (!events_.active(handle)) continue;
        if (state.loop_child != sim::invalid_entity_id && !live.snapshot_index().instance(state.loop_child)) {
            events_.stop(handle, backend);
            continue;
        }
        if (weather_handle_ == handle && spatial_audio_available_) events_.set_position(handle, listener);
        if (state.attached == sim::invalid_entity_id) continue;
        const auto* instance = latest ? space::find_instance(*latest, state.attached) : nullptr;
        const auto unit = live.unit_frame(state.attached);
        const bool dead_copy = state.reason == "spin_death";
        if (!instance && !(dead_copy && unit)) {
            events_.detach(state.attached, backend);
            if (state.engine_loop) ++engine_detached_;
            ++ambient_detached_;
            continue;
        }
        // WST-13: a cloaked enemy's engine or ambient loop is silent for a player who cannot detect it.
        const bool fogged = instance && ((instance->visible_to & local_bit) == 0U
            || (instance->stealth_invisible && latest->relations().hostile(live.local_player(), instance->owner)));
        const bool model_hidden = (!unit && !fogged && !(instance && instance->script_hidden)) || (instance && instance->arrival_hidden());
        // TL-14: Hide(true) also silences the object's attached sound, as the original's attached-sound flag does.
        const bool script_silent = live.script_sound_silent(state.attached, instance && instance->script_hidden);
        // BA-L-01: cancel the whole attachment, including delayed and fading
        // samples, before service can move a sound to a hidden land pose.
        if (live.options().land && state.engine_loop && (!unit || script_silent
            || silent_sources_.contains(state.attached) || !audio::land_sound_visible(instance, local_bit))) {
            events_.detach(state.attached, backend);
            land_loops_.erase(state.attached);
            turret_states_.erase(state.attached);
            ++engine_detached_;
            continue;
        }
        state.hidden = audio::attached_gain(silent_sources_.contains(state.attached) || script_silent, model_hidden,
                                             fogged, options_.admission.story_cinematic) == 0.0;
        if (state.reason == "ambient_land_loop" && (state.hidden || fogged || !unit || !instance
            || instance->stealth_invisible || instance->script_hidden || instance->arrival_hidden()
            || silent_sources_.contains(state.attached) || script_silent)) {
            events_.stop(handle, backend);
            land_ambient_loops_.erase(state.attached);
            continue;
        }
        // BA-10 presentation policy: attached updates must preserve degraded 2D admission.
        if (!spatial_audio_available_) continue;
        if (unit || instance) {
            auto position = unit ? unit->position : audio::Vec3{to_double(instance->fixed_transform.rows[0][3]),
                to_double(instance->fixed_transform.rows[1][3]), to_double(instance->fixed_transform.rows[2][3])};
            position[2] += state.attachment_height;
            events_.set_position(handle, position);
        }
    }
    lap(audio_trace::Lap::v_events);
    for (std::size_t voice = 0; voice < voice_states_.size(); ++voice) {
        VoiceState& state = voice_states_[voice];
        if (!state.started) continue;
        if (state.paused) continue; // SND-13: retain the slot, chain and fade while playback is held.
        const bool three_d = voices_.in_3d_pool(voice);
        // SND-61: ordinary ongoing 2D and attached 3D gain writes are capped;
        // fixed-position spatial voices retain the gain chosen at their start.
        const double gain = audio::speech_sfx_gain(state.volume, speech_stream_.active(), gui_dialog_);
        if (!three_d) {
            if (gain < state.volume) ++ducked_updates_;
            const auto metadata = event_states_.find(state.event_handle);
            const auto* sfx = voices_.playing(voice);
            // BA-13: degrading distance attenuation must not expose a hidden attached source.
            const bool hidden = !spatial_audio_available_ && sfx && sfx->is_3d
                && state.attached != sim::invalid_entity_id && metadata != event_states_.end() && metadata->second.hidden;
            const double fade_in = state.fade_seconds > 0.0
                ? std::clamp((clock_ - state.fade_started) / state.fade_seconds, 0.0, 1.0) : 1.0;
            const float level = decibels((hidden ? 0.0 : gain) * fade_in * events_.fade(state.event_handle));
            if (trace_) {
                audio_trace::Digest& log = digest(audio_trace::Stream::voice);
                log.add_u64(voice);
                log.add_f64(static_cast<double>(level));
            }
            if (level != state.last_level) {
                players_2d_[voice - voices_.pool_3d()]->set_volume_db(level);
                state.last_level = level;
                tally(audio_trace::Count::voice_godot);
            }
            continue;
        }
        const auto metadata = event_states_.find(state.event_handle);
        const bool hidden = metadata != event_states_.end() && metadata->second.hidden && state.attached != sim::invalid_entity_id;
        if (state.attached != sim::invalid_entity_id) {
            ++ambient_attached_updates_;
            if (hidden) ++ambient_hidden_updates_;
            if (hidden && state.engine_loop) ++engine_hidden_updates_;
        }
        if (weather_handle_ == state.event_handle && state.position != listener) {
            state.position = listener;
            voices_.set_position(voice, listener);
            players_3d_[voice]->set_position(render(listener));
        }
        // SP-03: the spinning sound follows the same interpolated pose as the dead copy.
        // A missing pose keeps the last position until SP-08 stops the attached sound.
        if (state.attached != sim::invalid_entity_id) {
            if (const auto unit = live.unit_frame(state.attached)) {
                auto position = unit->position;
                if (metadata != event_states_.end()) position[2] += metadata->second.attachment_height;
                if (state.position != position) ++attached_moves_;
                state.position = position;
                if (trace_) {
                    audio_trace::Digest& log = digest(audio_trace::Stream::voice);
                    log.add_u64(voice);
                    for (const double axis : state.position) log.add_f64(axis);
                }
                if (state.position != state.last_position) {
                    players_3d_[voice]->set_position(render(state.position));
                    state.last_position = state.position;
                    tally(audio_trace::Count::voice_godot);
                }
                voices_.set_position(voice, state.position);
            }
        }
        const audio::SfxEvent* sfx = voices_.playing(voice);
        if (sfx == nullptr) continue;
        const double distance = std::sqrt(std::pow(state.position[0] - listener[0], 2.0)
                                          + std::pow(state.position[1] - listener[1], 2.0)
                                          + std::pow(state.position[2] - listener[2], 2.0));
        double fade = 1.0;
        if (state.engine_loop || state.fade_seconds > 0.0) {
            const double progress = state.fade_seconds > 0.0
                ? std::clamp((clock_ - state.fade_started) / state.fade_seconds, 0.0, 1.0) : 1.0;
            fade = progress;
            if (state.engine_loop && progress < 1.0) ++engine_fade_updates_;
        }
        const double current_gain = hidden ? 0.0
            : state.attached == sim::invalid_entity_id ? state.positional_gain : gain;
        if (state.attached != sim::invalid_entity_id && gain < state.volume) ++ducked_updates_;
        const float level = decibels(current_gain * fade * events_.fade(state.event_handle) * audio::falloff_gain(distance, sfx->saturation_distance, space_, state.distance_floor));
        if (trace_) {
            audio_trace::Digest& log = digest(audio_trace::Stream::voice);
            log.add_u64(voice);
            log.add_f64(static_cast<double>(level));
        }
        if (level != state.last_level) {
            players_3d_[voice]->set_volume_db(level);
            state.last_level = level;
            tally(audio_trace::Count::voice_godot);
        }
    }
    lap(audio_trace::Lap::v_voices);
    const auto chains = events_.service(event_delta_ms_, paused_, listener, random_, registry_, backend);
    std::erase_if(event_states_, [this](const auto& row) { return !events_.active(row.first); });
    for (const auto& chain : chains) {
        play(chain.event, std::nullopt, false,
            chain.runtime ? (chain.attack ? "response_assist_attack" : "response_assist_move") : "authored_chain",
            sim::invalid_entity_id, chain.attachment);
    }
    lap(audio_trace::Lap::v_service);
}

void BattleAudio::stop_engine_loop(const sim::EntityId source, const audio::SfxEvent* event) {
    if (!event) return;
    const auto backend = event_backend();
    for (const auto& [handle, state] : event_states_) {
        if (!state.engine_loop || state.attached != source || state.event != event || !events_.active(handle)) continue;
        events_.stop(handle, backend, event->loop_fade_out_seconds);
        ++engine_stops_;
    }
}

void BattleAudio::cinematic_focus(const LiveSessionView& live) {
    const auto& snapshot = *live.battle_frame().latest;
    const auto alive = [&](const sim::EntityId source) {
        return std::binary_search(live.alive_units().begin(), live.alive_units().end(), source);
    };
    const auto wanted = alive(cinematic_focus_wanted_) ? cinematic_focus_wanted_ : sim::invalid_entity_id;
    if (wanted == cinematic_focus_source_) return;
    // BCAM-23: stop the old focus immediately, including a queued event; ordinary engine loops continue.
    if (cinematic_focus_handle_) events_.stop(*cinematic_focus_handle_, event_backend(), 0.0);
    cinematic_focus_handle_.reset();
    const auto transition = [&](const sim::EntityId source, const bool entering) {
        const auto* instance = space::find_instance(snapshot, source);
        if (!instance || !alive(source)) return;
        const auto* sounds = type_of(instance->type_id);
        if (!sounds || sounds->cinematic_focus_invalid || silent_sources_.contains(source)) return;
        // WLAN-25: a holstered weapon's blocked loops make the focus transition do nothing.
        if (live.land_engine_loops_blocked(source)) return;
        const auto point = audio::Vec3{to_double(instance->fixed_transform.rows[0][3]),
            to_double(instance->fixed_transform.rows[1][3]), to_double(instance->fixed_transform.rows[2][3])};
        const auto& visible = live.sensor_visible_units();
        const bool hidden = !std::binary_search(visible.begin(), visible.end(), source)
            || instance->arrival_hidden();
        if (entering) cinematic_focus_handle_ = play(sounds->cinematic_focus, point, hidden, "engine_cinematic_focus",
            sim::invalid_entity_id, source);
        // Both focus transitions request the type's ordinary ambient-moving event, even without a focus loop.
        play(sounds->ambient_moving, point, hidden, "ambient_moving", sim::invalid_entity_id, source);
    };
    transition(cinematic_focus_source_, false);
    cinematic_focus_source_ = wanted;
    transition(cinematic_focus_source_, true);
}

void BattleAudio::engine_loops(const tactical::TacticalSnapshot& snapshot, const std::span<const sim::EntityId> visible) {
    const auto now = snapshot.completed_tick();
    const auto stamp = now + 1;
    struct TypeSoundSlot {
        sim::tactical::TypeId id{};
        const TypeSounds* sounds{};
        bool valid{};
    };
    std::array<TypeSoundSlot, 128> sound_cache{};
    const auto cached_type_of = [&](const sim::tactical::TypeId id) -> const TypeSounds* {
        auto& slot = sound_cache[static_cast<std::size_t>((id ^ (id >> 7)) & 127U)];
        if (slot.valid && slot.id == id) return slot.sounds;
        slot.id = id;
        slot.sounds = type_of(id);
        slot.valid = true;
        return slot.sounds;
    };
    auto vis_it = visible.begin();
    for (const auto& instance : snapshot.instances()) {
        ++engine_visits_;
        const TypeSounds* const type = cached_type_of(instance.type_id);
        if (type == nullptr || type->squadron || !instance.locomotor_speed_per_frame
            || (!type->engine_idle && !type->engine_moving)) continue;
        auto& state = engine_states_[instance.entity_id];
        state.seen = stamp;
        const auto& sounds = *type;
        const bool online = !instance.durability || instance.durability->engines_online;
        while (vis_it != visible.end() && *vis_it < instance.entity_id) ++vis_it;
        const bool hidden = (vis_it == visible.end() || *vis_it != instance.entity_id)
            || instance.arrival_hidden();
        const auto point = audio::Vec3{to_double(instance.fixed_transform.rows[0][3]),
            to_double(instance.fixed_transform.rows[1][3]), to_double(instance.fixed_transform.rows[2][3])};
        const auto set = [&](bool& active, const bool enabled, const audio::SfxEvent* sound, const char* reason) {
            if (active == enabled) return;
            active = enabled; // SND-45: refusal/missing authoring does not restore the transition.
            ++engine_transitions_;
            if (enabled) play(sound, point, hidden, reason, sim::invalid_entity_id, instance.entity_id, true);
            else stop_engine_loop(instance.entity_id, sound);
        };
        if (!online) {
            set(state.moving, false, sounds.engine_moving, "engine_moving");
            set(state.idle, false, sounds.engine_idle, "engine_idle");
        } else {
            if (!state.online) set(state.idle, true, sounds.engine_idle, "engine_idle");
            // SND-67: ordinary stopped service updates zero speed too. Hyperspace uses a separate service.
            if (now > 0 && !instance.arrival) {
                const bool moving = to_double(*instance.locomotor_speed_per_frame) >= engine_idle_speed_ * 1.1;
                set(state.moving, moving, sounds.engine_moving, "engine_moving");
                set(state.idle, !moving, sounds.engine_idle, "engine_idle");
            }
        }
        state.online = online;
    }
    for (auto state = engine_states_.begin(); state != engine_states_.end();) {
        if (state->second.seen == stamp) { ++state; continue; }
        // SND-11: update_voices immediately detaches removed objects; retire their presentation state.
        state = engine_states_.erase(state);
        ++engine_retired_;
    }
    engine_peak_ = std::max<std::uint64_t>(engine_peak_, engine_states_.size());
}

void BattleAudio::turret_loops(const tactical::TacticalSnapshot& snapshot, const std::span<const sim::EntityId> visible,
                               const LiveSessionView* land) {
    // BA-89: the object turret's service compares its desired and current angles every frame; a difference starts the
    // type's attached loop once and equality stops it once. Presentation only: nothing here feeds simulation.
    if (!has_turret_loops_) return;
    const auto stamp = snapshot.completed_tick() + 1;
    const auto bit = land ? audio::land_listener_bit(snapshot, land->local_player()) : 0;
    for (const auto& instance : snapshot.instances()) {
        const TypeSounds* const type = type_of(instance.type_id);
        if (type == nullptr || !type->turret_loop) continue;
        if (land && (!audio::land_sound_visible(&instance, bit) || !land->unit_frame(instance.entity_id)
            || silent_sources_.contains(instance.entity_id) || land->script_sound_silent(instance.entity_id, false))) continue;
        // A turret component dropped while its ship lives is a stop, not a skipped frame.
        if (!instance.object_turret && turret_states_.find(instance.entity_id) == turret_states_.end()) continue;
        auto& state = turret_states_[instance.entity_id];
        state.seen = stamp;
        const auto* const turret = instance.object_turret ? &*instance.object_turret : nullptr;
        const bool rotating = turret != nullptr && (turret->yaw != turret->desired_yaw || turret->pitch != turret->desired_pitch);
        if (rotating == state.rotating) continue;
        if (rotating && stamp < state.retry_after) continue;
        state.rotating = rotating;
        ++turret_transitions_;
        if (!rotating) {
            stop_engine_loop(instance.entity_id, type->turret_loop);
            continue;
        }
        const bool hidden = !std::binary_search(visible.begin(), visible.end(), instance.entity_id)
            || instance.arrival_hidden();
        const auto point = audio::Vec3{to_double(instance.fixed_transform.rows[0][3]),
            to_double(instance.fixed_transform.rows[1][3]), to_double(instance.fixed_transform.rows[2][3])};
        // A refused start (hidden, instance limit, probability) creates no entry and takes no voice, but silencing the whole
        // rotation for it is wrong: clear the flag and ask again after a short pause rather than every frame.
        if (!play(type->turret_loop, point, hidden, land ? "land_turret" : "turret_rotating",
                  sim::invalid_entity_id, instance.entity_id, true)) {
            state.rotating = false;
            state.retry_after = stamp + turret_retry_ticks_;
            --turret_transitions_;
        }
    }
    for (auto state = turret_states_.begin(); state != turret_states_.end();) {
        if (state->second.seen == stamp) { ++state; continue; }
        state = turret_states_.erase(state); // removed objects are detached by update_voices (SND-11)
    }
}

void BattleAudio::ambient_moving(const tactical::TacticalSnapshot& snapshot, const LiveSessionView& live,
                               const std::span<const sim::EntityId> visible) {
    damage_stage_cues(snapshot, live, visible);
    // SND-46, FC-50: each object is serviced every 30 logical frames; the free generator never feeds simulation.
    const auto stamp = snapshot.completed_tick();
    const auto now = stamp == 0 ? 0 : stamp - 1;
    const auto roster = snapshot.squadrons();
    bool refresh_members = !std::equal(roster.begin(), roster.end(), ambient_roster_.begin(), ambient_roster_.end());
    if (!refresh_members) {
        for (const auto& squadron : roster) {
            if (squadron.members.empty()) continue;
            if (!space::find_instance(snapshot, squadron.container)) continue;
            const auto* cached = ambient_members_.find(squadron.members.front());
            if (cached == nullptr || !space::find_instance(snapshot, cached->second.leader)) {
                refresh_members = true;
                break;
            }
        }
    }
    if (refresh_members) {
        ambient_roster_.assign(roster.begin(), roster.end());
        ambient_members_.clear();
        for (const auto& squadron : roster) {
            if (squadron.members.empty()) continue;
            // BA-24/SND-46: the retained roster includes dead craft; resolve its first live member.
            sim::EntityId leader = sim::invalid_entity_id;
            for (const auto member : squadron.members) {
                if (space::find_instance(snapshot, member)) { leader = member; break; }
            }
            for (const auto member : squadron.members) {
                if (!ambient_members_.contains(member)) ambient_members_[member] = AmbientMember{squadron.container, leader};
            }
        }
    }
    std::size_t touched = 0; // timers this pass kept alive; every ambient instance has exactly one
    for (const auto& instance : snapshot.instances()) {
        ++ambient_visits_;
        const TypeSounds* const type = type_of(instance.type_id);
        if (type == nullptr || type->squadron || !type->ambient_moving) continue;
        const auto& sounds = *type;
        AmbientTimer* timer = nullptr;
        if (auto* found = ambient_timers_.find(instance.entity_id)) timer = &found->second;
        else {
            const auto delay = ambient_random_.between(sounds.ambient_min_delay, sounds.ambient_max_delay);
            const auto phase = ambient_random_.between(0, static_cast<int>(audio::AmbientService::period_frames) - 1);
            timer = &(ambient_timers_[instance.entity_id] = AmbientTimer{audio::AmbientService::begin(now, phase, delay), stamp});
            ++ambient_initialized_;
        }
        ++touched;
        timer->seen = stamp;
        if (!timer->service.serviced(now)) continue;
        const auto* member = ambient_members_.find(instance.entity_id);
        if (member != nullptr && member->second.leader != instance.entity_id) {
            ++ambient_follower_skips_;
            continue;
        }
        if (!timer->service.cue_due(now)) continue;
        ++ambient_due_;
        const auto* path = member == nullptr ? &instance
            : space::find_instance(snapshot, member->second.container);
        const bool moving = audio::ambient_movement_eligible(sounds.ambient_locomotor,
            path && path->has_movement_path, sounds.ambient_buzz_droids, sounds.ambient_service);
        const bool hidden = !std::binary_search(visible.begin(), visible.end(), instance.entity_id);
        if (ambient_rows_.size() < log_limit) ambient_rows_.push_back({now, instance.entity_id, moving, hidden});
        if (moving) {
            const auto pose = live.unit_frame(instance.entity_id);
            const audio::Vec3 position = pose ? pose->position : audio::Vec3{
                to_double(instance.fixed_transform.rows[0][3]), to_double(instance.fixed_transform.rows[1][3]),
                to_double(instance.fixed_transform.rows[2][3])};
            play(sounds.ambient_moving, position, hidden, "ambient_moving", sim::invalid_entity_id, instance.entity_id);
        } else ++ambient_stationary_;
        // Reschedule even a stationary, hidden, missing-sample or voice-refused request.
        timer->service.cue = now + static_cast<std::uint64_t>(ambient_random_.between(
            sounds.ambient_min_delay, sounds.ambient_max_delay));
    }
    // Only a timer whose unit left the snapshot is stale; when every timer was touched there is none to look for.
    if (touched != ambient_timers_.size()) {
        ambient_retired_ += ambient_timers_.erase_if([stamp](const std::uint64_t, const AmbientTimer& timer) { return timer.seen != stamp; });
    }
    ambient_peak_ = std::max<std::uint64_t>(ambient_peak_, ambient_timers_.size());
}

// WBS-06: a change of the shown damage stage, by damage or by repair, starts that alternate's sound on the object.
void BattleAudio::damage_stage_cues(const tactical::TacticalSnapshot& snapshot, const LiveSessionView& live,
                                    const std::span<const sim::EntityId> visible) {
    for (const auto& instance : snapshot.instances()) {
        const TypeSounds* const type = type_of(instance.type_id);
        if (type == nullptr || type->damage_stages.empty() || !instance.durability
            || instance.durability->max_hull.raw() <= 0) continue;
        // WBS-03: a stage the model has no part for is no change, so it is silent too.
        const auto stage = presentation::ui::admitted_alternate(presentation::ui::damage_alternate(type->damage_stages,
            static_cast<double>(instance.durability->hull.raw()) / static_cast<double>(instance.durability->max_hull.raw())),
            live.damage_stage_highest(instance.type_id));
        if (!stage) continue;
        const auto [shown, first] = damage_stage_shown_.try_emplace(instance.entity_id, *stage);
        if (first || shown->second == *stage) continue;
        shown->second = *stage;
        if (*stage >= type->damage_stage.size() || type->damage_stage[*stage] == nullptr) continue;
        const bool hidden = !std::binary_search(visible.begin(), visible.end(), instance.entity_id);
        const auto pose = live.unit_frame(instance.entity_id);
        const audio::Vec3 position = pose ? pose->position : audio::Vec3{
            to_double(instance.fixed_transform.rows[0][3]), to_double(instance.fixed_transform.rows[1][3]),
            to_double(instance.fixed_transform.rows[2][3])};
        play(type->damage_stage[*stage], position, hidden, "damage_stage", sim::invalid_entity_id, instance.entity_id);
    }
}

void BattleAudio::production_cue(const SpeechEvent* speech, const audio::SfxEvent* fallback,
                                 const std::string_view reason) {
    if (!speech) {
        play(fallback, std::nullopt, false, std::string(reason));
        return;
    }
    if (!admits_battle_audio()) { ++attract_refused_; return; } // MAT-18
    // SND-35/38: an authored speech event wins even if its MP3 fails to open.
    if (speech_queue_.push(speech, reason)) ++speech_queued_;
    else ++speech_overflow_;
}

void BattleAudio::story_speech(const sim::galactic::story::SpeechQueue& queue) {
    if (queue.kills != story_kills_) { // WST-74: the kill stops the stream and empties the queue; the story already heard of it
        story_kills_ = queue.kills;
        speech_queue_.clear();
        speech_player_->stop();
        speech_stream_.finished(false);
        queued_speech_started_ = false;
    }
    story_queued_ = audio::offer_story_lines(speech_queue_, queue.lines, story_queued_, "story",
        [this](const auto& line) { const auto* event = speech_event(line.name); return event != nullptr ? event : &missing_story_speech_; },
        [this](const auto&, const auto*) { ++speech_queued_; });
}

void BattleAudio::pop_speech() {
    if (const auto* front = speech_queue_.front(); front && front->story_line) finished_story_lines_.push_back(front->story_line);
    speech_queue_.pop();
}

void BattleAudio::update_speech(const bool paused) {
    speech_player_->set_stream_paused(paused);
    if (paused) return;
    // SND-48: cleanup follows SFX service; paused streams retain their handle.
    if (speech_stream_.active() && !speech_player_->is_playing()
        && clock_ - speech_started_at_ > start_grace_seconds) speech_stream_.finished(false);
    const auto* front = speech_queue_.front();
    if (!front) return;
    if (queued_speech_started_) {
        if (speech_stream_.contains(queued_speech_handle_)) return;
        ++speech_completed_;
        pop_speech();
        queued_speech_started_ = false;
        return;
    }
    const SpeechEvent& speech = *front->event;
    // A first-seen speech event keeps its FIFO position while its files load.
    // No RNG is drawn, stream admitted, or prior voice stopped while waiting.
    if (!audio::front_speech_ready(speech_queue_, [this](const auto& file) { return audio_ready({LoadKind::speech, file}); })) return;
    // SND-44/48: normal priority, centered pan and zero fade; FIFO service
    // attempts one front per frame, with no priority ordering or cooldown.
    if (!speech_stream_.admit(3)) {
        ++speech_failed_;
        pop_speech();
        return;
    }
    speech_player_->stop();
    if (speech.files.empty()) {
        ++speech_failed_;
        pop_speech();
        return;
    }
    const auto index = static_cast<std::size_t>(random_.between(0, static_cast<int>(speech.files.size()) - 1));
    const auto stream = speech_streams_.at(speech.files[index]);
    if (!stream.is_valid()) {
        ++speech_failed_;
        pop_speech();
        return;
    }
    speech_player_->set_stream(stream);
    speech_player_->set_volume_db(decibels(speech.volume));
    speech_player_->set_pitch_scale(1.0F);
    speech_player_->play();
    speech_stream_.opened();
    queued_speech_handle_ = speech_stream_.handle();
    queued_speech_started_ = true;
    speech_started_at_ = clock_;
    ++speech_class_starts_;
    if (start_rows_.size() < log_limit) {
        start_rows_.push_back({"speech_" + std::string(front->reason), speech.name, speech.files[index], presented_tick_, speech.volume, 1.0, {}});
    }
}

void BattleAudio::cue_music(const audio::MusicDirector::Cue& cue) {
    // MAT-18: also covers direct summary stings and their subsequent files/loops.
    if (!admits_battle_audio()) return;
    // A file still loading keeps the director's selected cue waiting; never reroll.
    if (!pending_music_.admit(cue, audio_ready({LoadKind::music, cue.file}))) return;
    const godot::Ref<godot::AudioStream> stream = music_stream(cue.file);
    battle_music_.insert(cue.event); // a script can name any event
    music_moved_ = true;
    const char* mode = cue.mode == audio::MusicDirector::Mode::battle ? "battle"
        : cue.mode == audio::MusicDirector::Mode::victory ? "victory"
        : cue.mode == audio::MusicDirector::Mode::defeat ? "defeat"
        : cue.mode == audio::MusicDirector::Mode::superweapon ? "superweapon"
        : cue.mode == audio::MusicDirector::Mode::script ? "script"
        : cue.mode == audio::MusicDirector::Mode::none && summary_event_ ? "summary" : "ambient";
    if (music_log_.size() < log_limit) {
        music_log_.push_back(std::to_string(music_tick_) + " " + mode + " " + cue.event->name + " " + cue.file);
    }
    const auto record = [this](const std::string& message) {
        if (music_stream_log_.size() < log_limit) music_stream_log_.push_back(std::to_string(clock_) + " " + message);
    };
    // SND-72: retire before publishing the ready replacement. A failed
    // replacement cannot revive the old active stream.
    MusicTrack& previous = music_tracks_[music_current_];
    if (previous.player->get_stream().is_valid()) {
        MusicTrack& older = music_tracks_[1 - music_current_];
        if (older.player->get_stream().is_valid()) {
            record("close " + older.file);
            older.player->stop();
            older.player->set_stream({});
            older.playing = false;
        }
        record("retire " + previous.file + " level=" + std::to_string(previous.fade.level)
            + " seconds=" + std::to_string(cue.event->fade_out_previous_seconds));
        previous.fade.retire(cue.event->fade_out_previous_seconds);
        previous.playing = true; // an allocated, naturally ended stream still retires
        previous.player->set_volume_db(decibels(previous.volume * previous.fade.level));
        music_current_ = 1 - music_current_;
    }
    MusicTrack& next = music_tracks_[music_current_];
    if (!stream.is_valid()) {
        record("open_failed " + cue.file);
        return;
    }
    next.volume = cue.event->volume;
    next.fade.begin(cue.event->fade_in_seconds);
    next.file = cue.file;
    next.playing = true;
    next.player->set_stream(stream);
    next.player->set_volume_db(decibels(next.volume * next.fade.level));
    next.player->play();
    record("start " + cue.file);
}

void BattleAudio::update_music(const double delta) {
    // Respect the frame's recovery-silence gate before starting deferred music.
    if (const auto cue = pending_music_.take([this](const auto& waiting) { return music_streams_.contains(waiting.file); }))
        cue_music(*cue);
    for (std::size_t index = 0; index < music_tracks_.size(); ++index) {
        MusicTrack& track = music_tracks_[index];
        if (!track.playing) continue;
        const double previous_level = track.fade.level;
        track.fade.advance(delta);
        track.player->set_volume_db(decibels(track.volume * track.fade.level));
        // SND-72: retain the silent ending stream until replacement or teardown.
        if (previous_level > 0.0 && track.fade.ending && track.fade.level == 0.0 && music_stream_log_.size() < log_limit) {
            music_stream_log_.push_back(std::to_string(clock_) + " silent " + track.file);
        }
        if (index == music_current_ && !pending_music_.waiting() && !track.fade.ending && !track.player->is_playing()) {
            track.playing = false;
            if (summary_event_) {
                if (summary_event_->loop) { // SND-53: without Loop it ends after one file
                    const auto file = summary_event_->files[summary_next_file_++ % summary_event_->files.size()];
                    cue_music({summary_event_, file, audio::MusicDirector::Mode::none});
                }
            } else if (music_) {
                if (const auto cue = music_->track_ended(random_)) cue_music(*cue);
            }
        }
    }
    keep_next_music();
}

void BattleAudio::respond(const BattleInput::Acknowledgement& acknowledgement, const LiveSessionView& live) {
    // HCB-47: the accepted switch press plays the object's own event.
    if (acknowledgement.tsw_press) {
        if (const auto press = tsw_press_events_.find(*acknowledgement.tsw_press);
            press != tsw_press_events_.end() && press->second != nullptr)
            play(press->second, std::nullopt, false, "tsw_switch_press");
        return;
    }
    const int selection_action = acknowledgement.kind == BattleInput::Acknowledgement::Kind::select_all ? 0
        : acknowledgement.kind == BattleInput::Acknowledgement::Kind::select_screen ? 1 : -1;
    if (selection_action >= 0) {
        const auto index = static_cast<std::size_t>(selection_action);
        if (const auto* event = selection_events_[index]) {
            play(event, std::nullopt, false, index == 0 ? "selection_all" : "selection_screen");
            return;
        }
    }
    if (acknowledgement.cue != audio::CommandCue::none) {
        constexpr std::array<const char*, static_cast<std::size_t>(audio::CommandCue::count)> reasons{
            "", "command_attack", "command_attack_move", "command_guard", "command_move", "command_stop", "negative_feedback", "command_waypoint",
            "hardpoint_repair"};
        const auto index = static_cast<std::size_t>(acknowledgement.cue);
        if (index < command_cues_.size()) play(command_cues_[index], std::nullopt, false, reasons[index]);
        return;
    }
    // BA-L-02: filter before ranking, counting the group or drawing an assist.
    // The undrawn command wrapper alone cannot authorize a unit response.
    std::vector<sim::EntityId> bodies;
    std::span<const sim::EntityId> units = acknowledgement.units;
    if (options_.land) {
        if (acknowledgement.kind == BattleInput::Acknowledgement::Kind::attack
            && !land_roster(live).seen(live.snapshot_index().instance(acknowledgement.target))) return;
        bodies = land_speakers(live, units, silent_sources_);
        units = bodies;
    }
    // BA-20: the highest ranking selected unit speaks for the selection. A squadron's team
    // container has no response sounds or ranking fields of its own (BA-24): FoC resolves it to
    // its leading live craft, in roster order, for both the ranking category and the sound played
    // (debug build). A craft that has since died is skipped: it stays in roster order (BA-24 does
    // not track FoC's own leader reassignment), but `live_entities_` excludes it once it leaves the
    // tactical snapshot, ahead of the destruction event that would otherwise age it out of
    // `last_seen_` a tick or more later.
    const auto sounds_of = [&](const sim::EntityId entity) -> const TypeSounds* {
        const auto seen = last_seen_.find(entity);
        if (seen == last_seen_.end() || seen->second.owner != live.local_player() || !live_entity(entity)) return nullptr;
        sim::tactical::TypeId type_id = seen->second.type;
        const auto members = live.squadron_members().find(entity);
        if (members != live.squadron_members().end()) {
            for (const sim::EntityId craft : members->second) {
                if (!live_entity(craft)) continue;
                const auto craft_type = entity_types_.find(craft);
                if (craft_type != entity_types_.end()) {
                    type_id = craft_type->second;
                    break;
                }
            }
        }
        const auto type = types_.find(type_id);
        return type == types_.end() ? nullptr : &type->second;
    };
    const TypeSounds* selected = nullptr;
    sim::EntityId chosen = sim::invalid_entity_id;
    int best_category = -1, best_ranking = -1;
    for (const auto entity : units) {
        const auto* sounds = sounds_of(entity);
        if (!sounds) continue;
        int category = -1;
        for (std::size_t index = 0; index < rankings_.size() && category < 0; ++index) {
            for (const auto& name : sounds->categories) if (same(name, rankings_[index])) {
                category = static_cast<int>(index);
                break;
            }
        }
        if (category < 0) continue;
        const int ranking = sounds->ranking.value_or(25);
        // BA-20 retains the category threshold after a lower-ranking takeover.
        if (best_category == -1 || category < best_category) {
            best_category = category;
            best_ranking = ranking;
            selected = sounds;
            chosen = entity;
        } else if (best_ranking == -1 || ranking < best_ranking) {
            best_ranking = ranking;
            selected = sounds;
            chosen = entity;
        }
    }
    if (!selected) return;
    const TypeSounds& speaker = *selected;
    // BA-24: the type's select, move and single-attack getters take the leading craft's cue first and fall back to the cue
    // of the type they were called on, the team container's. Only a container that authors SELECTABLE is a selected object
    // (an ordinary squadron entry is not), so only then is that fallback reachable.
    const TypeSounds* container = nullptr;
    const auto container_id = options_.land ? land_roster(live).root(chosen) : chosen;
    if (const auto seen = last_seen_.find(container_id); seen != last_seen_.end()) {
        if (const auto type = types_.find(seen->second.type);
            type != types_.end() && &type->second != &speaker && type->second.selectable) {
            container = &type->second;
        }
    }
    const bool group = units.size() > 1;
    // SND-77: the speaking unit has any ability switched on.
    bool ability_enabled = false;
    if (const auto latest = live.battle_frame().latest) {
        if (const auto* speaker_instance = space::find_instance(*latest, chosen)) {
            for (const tactical::AbilityStatus& status : speaker_instance->abilities) ability_enabled = ability_enabled || status.active;
        }
    }
    const audio::SfxEvent* line = nullptr;
    const char* kind = "select";
    switch (acknowledgement.kind) {
    case BattleInput::Acknowledgement::Kind::select_all:
    case BattleInput::Acknowledgement::Kind::select_screen:
    case BattleInput::Acknowledgement::Kind::select:
        line = audio::ability_variant(ability_enabled, speaker.select_ability, speaker.select);
        if (!line && container) line = container->select;
        break;
    case BattleInput::Acknowledgement::Kind::move:
        {
        bool asteroid = false, nebula = false;
        const auto* motion = live.motion();
        const auto snapshot = live.battle_frame().latest;
        if (!options_.land && acknowledgement.destination && motion && snapshot) {
            const auto point = vec(*acknowledgement.destination);
            for (const auto& instance : snapshot->instances()) {
                const auto* footprint = motion->footprint(instance.type_id);
                if (!footprint || footprint->layer != tactical::SpaceLayer::static_object
                    || !footprint->obstacle || (!footprint->asteroid_field && !footprint->nebula)) continue;
                const auto& transform = instance.fixed_transform.rows;
                const double centre_x = to_double(transform[0][3]);
                const double centre_y = to_double(transform[1][3]);
                const double angle = std::atan2(to_double(transform[1][0]), to_double(transform[0][0]));
                const double ox = to_double(footprint->obstacle_offset.x);
                const double oy = to_double(footprint->obstacle_offset.y);
                const double dx = point[0] - centre_x - ox * std::cos(angle) + oy * std::sin(angle);
                const double dy = point[1] - centre_y - ox * std::sin(angle) - oy * std::cos(angle);
                const double radius = to_double(footprint->radius);
                if (dx * dx + dy * dy <= radius * radius) {
                    asteroid = asteroid || footprint->asteroid_field;
                    nebula = nebula || footprint->nebula;
                }
            }
        }
        line = audio::move_response(asteroid, nebula, group, speaker.move_asteroid,
                                   speaker.move_nebula, speaker.group_move,
                                   audio::ability_variant(ability_enabled, speaker.move_ability, speaker.move));
        if (!line && container) line = container->move;
        kind = "move";
        if (line && line == speaker.move_asteroid && asteroid) kind = "move_asteroid";
        else if (line && line == speaker.move_nebula && !asteroid && nebula) kind = "move_nebula";
        }
        break;
    case BattleInput::Acknowledgement::Kind::attack:
        line = group && speaker.group_attack != nullptr ? speaker.group_attack
            : audio::ability_variant(ability_enabled, speaker.attack_ability, speaker.attack);
        if (!line && container) line = container->attack;
        kind = "attack";
        if (const auto target = entity_types_.find(acknowledgement.target); target != entity_types_.end()) {
            const auto type = types_.find(target->second);
            if (type != types_.end() && acknowledgement.hardpoint < type->second.hardpoint_types.size()) {
                const auto cue = speaker.attack_hardpoint.find(type->second.hardpoint_types[acknowledgement.hardpoint]);
                if (cue != speaker.attack_hardpoint.end() && cue->second != nullptr) {
                    line = cue->second;
                    kind = "attack_hardpoint";
                }
            }
        }
        break;
    case BattleInput::Acknowledgement::Kind::stop:
        line = speaker.stop;
        kind = "stop";
        break;
    case BattleInput::Acknowledgement::Kind::guard:
        line = speaker.guard;
        kind = "guard";
        break;
    }
    if (response_log_.size() < log_limit) {
        response_log_.push_back(std::string(kind) + " " + speaker.name + " " + (line ? line->name : std::string("<none>")));
    }
    const auto voice = play(line, std::nullopt, false, std::string("response_") + kind);
    const bool attack = acknowledgement.kind == BattleInput::Acknowledgement::Kind::attack;
    const bool move = acknowledgement.kind == BattleInput::Acknowledgement::Kind::move;
    if (!voice || !line || line->is_3d || !group || (!move && !attack)) return;
    // SND-22: the random-object helper excludes the primary, with 51 bounded retries;
    // eligibility of the one resulting other object is tested once, without reselection.
    sim::EntityId other = chosen;
    for (int attempt = 0; attempt < 51 && other == chosen; ++attempt) {
        const int index = random_.between(0, static_cast<int>(units.size() - 1));
        other = units[static_cast<std::size_t>(index)];
    }
    // SND-22 reads the random selected object's own type, without the BA-24 speaker proxy.
    const auto candidate = last_seen_.find(other);
    const auto primary = last_seen_.find(chosen);
    if (candidate == last_seen_.end() || primary == last_seen_.end()
        || candidate->second.owner != live.local_player() || !live_entity(other)) return;
    const auto assist = types_.find(candidate->second.type);
    if (assist == types_.end() || !audio::assist_eligible(other == chosen,
        candidate->second.type == primary->second.type, assist->second.vehicle_thief)) return;
    const auto* cue = attack ? assist->second.assist_attack : assist->second.assist_move;
    if (cue && !cue->is_3d) events_.chain(*voice, cue, attack, other);
}

const std::map<tactical::AbilityKind, BattleAudio::Toggle>& BattleAudio::toggles_of(const std::string& faction) {
    const auto found = toggles_.find(faction);
    if (found != toggles_.end()) return found->second;
    std::map<tactical::AbilityKind, Toggle> table;
    // FACTIONS.XML lists one "<ability>, <event>" entry per ability, the tag repeated; the effective
    // object merges the repeats to one value, so the faction's own definition is read (as the music is).
    if (const data::Definition* definition = catalog_->find(faction, data::Category::faction)) {
        for (const data::XmlNode& item : definition->root.children) {
            const audio::SfxEvent* Toggle::*slot = same(item.name, "SFXEvent_GUI_Toggle_Non_Hero_Ability_On") ? &Toggle::on
                : same(item.name, "SFXEvent_GUI_Toggle_Non_Hero_Ability_Off") ? &Toggle::off
                : same(item.name, "SFXEvent_GUI_Enemy_Toggle_Non_Hero_Ability_On") ? &Toggle::enemy_on
                : same(item.name, "SFXEvent_GUI_Enemy_Toggle_Non_Hero_Ability_Off") ? &Toggle::enemy_off : nullptr;
            if (slot == nullptr) continue;
            const std::string text = trim(item.raw_text);
            const std::size_t comma = text.find(',');
            const tactical::AbilityKind kind = options_.land
                ? tactical::land_ability_kind(trim(text.substr(0, comma))) : tactical::ability_kind(trim(text.substr(0, comma)));
            if (kind == tactical::AbilityKind::none || comma == std::string::npos) continue;
            table[kind].*slot = event(text.substr(comma + 1), "faction " + faction);
        }
    } else {
        problems_.push_back("faction '" + faction + "' is not in the XML catalog");
    }
    return toggles_.emplace(faction, std::move(table)).first->second;
}

audio::OutcomeSuperweapon BattleAudio::outcome_superweapon(const tactical::TacticalSnapshot& snapshot,
                                                          const tactical::PlayerId local) const {
    const auto weapons = snapshot.tsw_views();
    if (weapons.empty()) return {};
    std::vector<audio::OutcomePlayer> players;
    for (const auto& player : snapshot.players()) {
        audio::OutcomePlayer row;
        row.local = player.player_id == local;
        row.enemy = !row.local && snapshot.relations().hostile(local, player.player_id);
        row.superweapon = std::any_of(weapons.begin(), weapons.end(), [&](const auto& weapon) { return weapon.owner == player.player_id; });
        row.killer = row.local && std::any_of(snapshot.instances().begin(), snapshot.instances().end(), [&](const auto& unit) {
            return unit.owner == local && tsw_killer_types_.contains(unit.type_id);
        });
        players.push_back(row);
    }
    return audio::outcome_superweapon(players);
}

void BattleAudio::toggle_abilities(const tactical::TacticalSnapshot& snapshot, const LiveSessionView& live) {
    const tactical::PlayerId local = live.local_player();
    ability_history_.begin_tick();
    std::set<std::tuple<tactical::PlayerId, tactical::AbilityKind, bool>> switched;
    // The previous tick's memory of each ability, found by a forward cursor over the ascending instances
    // (audio::AbilityHistory, equal to the std::map it replaced).
    for (const tactical::TacticalInstance& instance : snapshot.instances()) {
        ability_history_.begin_instance(instance.entity_id);
        for (const tactical::AbilityStatus& status : instance.abilities) {
            tally(audio_trace::Count::ability_rows);
            if (status.active) tally(audio_trace::Count::ability_active);
            const audio::AbilityMemory* before = ability_history_.before(status.kind);
            const bool timed = status.active && status.total_frames > 0U;
            ability_history_.record(instance.entity_id, status.kind,
                {status.active, timed, status.active ? status.remaining_frames : 0U, status.started_tick, status.position.has_value()});
            const bool first_corrupt_cast = status.kind == tactical::AbilityKind::corrupt_systems && status.position
                && before != nullptr && !before->positioned;
            if (first_corrupt_cast || (before != nullptr && status.started_tick != 0 && status.started_tick != before->started)) {
                if (status.kind == tactical::AbilityKind::harmonic_bomb || status.kind == tactical::AbilityKind::weaken_enemy
                    || status.kind == tactical::AbilityKind::buzz_droids || status.kind == tactical::AbilityKind::self_destruct
                    || status.kind == tactical::AbilityKind::corrupt_systems || status.kind == tactical::AbilityKind::blast
                    || status.kind == tactical::AbilityKind::cluster_bomb || status.kind == tactical::AbilityKind::fow_reveal_ping
                    || status.kind == tactical::AbilityKind::lucky_shot) {
                    lap(audio_trace::Lap::t_toggle_main);
                    const auto visible = snapshot.visible_entities(local);
                    spawned_ability(instance, status, !std::binary_search(visible.begin(), visible.end(), instance.entity_id), live);
                    tally(audio_trace::Count::ability_spawned);
                    lap(audio_trace::Lap::t_toggle_spawn);
                }
            }
            if (!ability_memory_started_ || before == nullptr || before->active == status.active) continue;
            // BA-51: a timed ability that ran out ends without a sound (its last read is 0 frames left); a
            // switch-off (or a lost engine or shield) plays the off sound, and so does an untimed one's end.
            if (!status.active && before->timed && before->remaining <= natural_end_frames) {
                tally(audio_trace::Count::ability_expired);
                if (ability_log_.size() < log_limit) {
                    ability_log_.push_back(std::string("expired ") + std::string(tactical::to_string(status.kind)));
                }
                continue;
            }
            // SND-26 owner policy, #8822 row 6: GUI ability feedback belongs to the seat that controls the unit.
            if (!live.hears_unit_feedback(instance)) continue;
            switched.emplace(instance.owner, status.kind, status.active);
            tally(audio_trace::Count::ability_switched);
        }
    }
    ability_history_.end_tick();
    ability_memory_started_ = true;
    lap(audio_trace::Lap::t_toggle_main);
    // WSD-08: the countdown's start sound stops with the countdown (the disable path's 1 s argument is
    // taken as the fade-out; unverified).
    for (auto sound = self_destruct_sounds_.begin(); sound != self_destruct_sounds_.end();) {
        bool counting = false;
        if (const auto* instance = space::find_instance(snapshot, sound->first)) {
            for (const auto& status : instance->abilities) {
                counting = counting || (status.kind == tactical::AbilityKind::self_destruct && status.active);
            }
        }
        if (counting) { ++sound; continue; }
        events_.stop(sound->second, event_backend(), 1.0);
        ++self_destruct_sound_stops_;
        sound = self_destruct_sounds_.erase(sound);
    }
    // BA-87/WLS-05: the same event is attached at both beam endpoints.
    std::map<sim::EntityId, const audio::SfxEvent*> leeching;
    for (const auto& instance : snapshot.instances()) {
        for (const auto& status : instance.abilities) {
            if (!status.active || !ability_loop_audio::supported(status.kind)) continue;
            const auto type = types_.find(instance.type_id);
            if (type == types_.end()) break;
            if (!ability_loop_audio::playing(status, snapshot.completed_tick(), type->second.super_laser_fire_delay)) continue;
            const auto cue = type->second.ability_loops.find(status.kind);
            if (cue == type->second.ability_loops.end() || !cue->second || cue->second->play_count != -1) continue;
            tally(audio_trace::Count::leech_active);
            leeching[instance.entity_id] = cue->second;
            leeching[status.target] = cue->second;
        }
    }
    // WLAB-85: Force sight and the spray are no switched-on slots, so their loops follow the snapshot's running rows.
    if (options_.land) for (const auto& run : snapshot.land_runs()) {
        const auto type = types_.find(run.holder);
        if (type == types_.end()) continue;
        if (run.kind == tactical::AbilityKind::radioactive_contaminate) {
            const auto spray = type->second.land_abilities.find(run.kind);
            if (spray == type->second.land_abilities.end()
                || snapshot.completed_tick() > run.started + spray->second.loop_frames) continue;
        }
        const auto cue = type->second.ability_loops.find(run.kind);
        if (cue == type->second.ability_loops.end() || !cue->second || cue->second->play_count != -1
            || !audio::land_sound_visible(space::find_instance(snapshot, run.caster), audio::land_listener_bit(snapshot, local))
            || silent_sources_.contains(run.caster) || live.script_sound_silent(run.caster, false)) continue;
        leeching[run.caster] = cue->second;
    }
    ability_loop_audio::reconcile(leech_loops_, leeching,
        [&](const sim::EntityId id, const audio::SfxEvent* cue) -> std::optional<AbilityLoop> {
            const auto frame = live.unit_frame(id);
            if (!frame) return std::nullopt;
            return AbilityLoop{cue, play(cue, frame->position, false, "ability_leech_loop", sim::invalid_entity_id, id, true)};
        },
        [&](const AbilityLoop& active) {
            if (active.handle) events_.stop(*active.handle, event_backend(), active.event->loop_fade_out_seconds);
        });
    lap(audio_trace::Lap::t_toggle_leech);
    if (!options_.land) arm_droids(snapshot, live);
    // BA-50: one sound per switch, whatever the number of units it carried (a squadron's craft, a group).
    for (const auto& [owner, kind, on] : switched) {
        std::string faction = live.player_faction(owner);
        if (faction.empty() && owner == local) faction = live.local_faction();
        if (faction.empty()) continue;
        const auto& table = toggles_of(faction);
        const auto toggle = table.find(kind);
        if (toggle == table.end()) continue;
        const audio::SfxEvent* plain = on ? toggle->second.on : toggle->second.off;
        if (plain == nullptr) continue;
        const audio::SfxEvent* sfx = plain;
        if (ability_log_.size() < log_limit) {
            ability_log_.push_back(std::string("toggle ") + faction + " " + std::string(tactical::to_string(kind))
                                   + (on ? " on " : " off ") + (sfx ? sfx->name : std::string("<none>")));
        }
        play(sfx, std::nullopt, false, "ability_toggle");
    }
    lap(audio_trace::Lap::t_toggle_rest);
}

void BattleAudio::target_ability(const LiveSessionView::AbilityClick& click, const LiveSessionView& live) {
    // BA-53: source-object attachment; confirming a target is separate from arming the button.
    // The owner test is enough here and in voice_ability: a click lists only units this seat controls, whose owner is the
    // battle player it plays for. Speech that starts from the snapshot asks hears_unit_feedback instead.
    if (!click.activate || !click.targeted || click.units.empty()) return;
    // BA-L-02: the Barrage card names a command root. Its physical
    // launcher carries the target acknowledgement and its attachment.
    const auto card = click.units.front();
    const auto source = options_.land && click.ability == tactical::AbilityKind::barrage
        ? land_leader(live, land_roster(live).root(card), silent_sources_) : card;
    const auto seen = last_seen_.find(source);
    if (seen == last_seen_.end() || seen->second.owner != live.local_player()) return;
    const auto type = types_.find(seen->second.type);
    if (type == types_.end()) return;
    const auto cue = type->second.ability_targets.find(click.ability);
    if (cue == type->second.ability_targets.end()) return;
    play(cue->second, seen->second.position, false, "ability_target", sim::invalid_entity_id, source);
}

void BattleAudio::spawned_ability(const tactical::TacticalInstance& instance, const tactical::AbilityStatus& status,
                                const bool hidden, const LiveSessionView& live) {
    // BA-54: only the successful spawn route owns this effect (including script/AI starts).
    if (status.kind != tactical::AbilityKind::harmonic_bomb && status.kind != tactical::AbilityKind::weaken_enemy
        && status.kind != tactical::AbilityKind::buzz_droids && status.kind != tactical::AbilityKind::self_destruct
        && status.kind != tactical::AbilityKind::lucky_shot
        && status.kind != tactical::AbilityKind::corrupt_systems && status.kind != tactical::AbilityKind::blast
        && status.kind != tactical::AbilityKind::cluster_bomb && status.kind != tactical::AbilityKind::fow_reveal_ping) return;
    const audio::SfxEvent* found = nullptr;
    if (const auto type = types_.find(instance.type_id); type != types_.end()) {
        // WSD-11: the countdown's start sound is the unit's own cue; corruption uses its named handler.
        if (status.kind == tactical::AbilityKind::self_destruct) {
            found = type->second.self_destruct_start;
        } else if (status.kind == tactical::AbilityKind::corrupt_systems) {
            found = type->second.corrupt_activate;
        } else if (status.kind == tactical::AbilityKind::blast) {
            found = type->second.blast_activate;
        } else {
            const auto cue = type->second.ability_targets.find(status.kind);
            if (cue != type->second.ability_targets.end()) found = cue->second;
        }
    }
    // WAB-75: a team ability's container authors no target cue; its live craft's type does.
    if (found == nullptr) {
        if (const auto members = live.squadron_members().find(instance.entity_id); members != live.squadron_members().end()) {
            for (const sim::EntityId craft : members->second) {
                const auto craft_type = entity_types_.find(craft);
                if (craft_type == entity_types_.end()) continue;
                const auto type = types_.find(craft_type->second);
                if (type == types_.end()) continue;
                const auto cue = type->second.ability_targets.find(status.kind);
                if (cue != type->second.ability_targets.end() && cue->second != nullptr) { found = cue->second; break; }
            }
        }
    }
    if (found == nullptr) return;
    // BA-54 owner policy: XML speech categories follow this viewer's seat; world effects remain audible.
    const bool speech = found->localized || found->unit_response_vo || found->hud_vo || found->ambient_vo;
    if ((found->gui || speech) && !live.hears_unit_feedback(instance)) return;
    // BA-54: the GUI acknowledgement may already have started the same event.
    for (std::size_t voice = 0; voice < voice_states_.size(); ++voice) {
        if (voices_.playing(voice) == found) return;
    }
    const auto& rows = instance.fixed_transform.rows;
    const audio::Vec3 point{to_double(rows[0][3]), to_double(rows[1][3]), to_double(rows[2][3])};
    const auto started = play(found, point, hidden, "ability_spawn", sim::invalid_entity_id, instance.entity_id);
    if (started && status.kind == tactical::AbilityKind::self_destruct) self_destruct_sounds_[instance.entity_id] = *started;
}

// WLAB-87: a cast sounds once, on its caster, in the frame its bolts appear, and with the target's own sound on its first
// victim. The end of the cast cuts neither. Like every land sound it needs an object the listener sees; one that comes into
// sight later has already sounded. A victim that died of the cast sounds where its death clone lies.
void BattleAudio::start_land_casts(const tactical::TacticalSnapshot& snapshot, const LiveSessionView& live) {
    const auto bit = audio::land_listener_bit(snapshot, live.local_player());
    land_cast_starts_.visit(snapshot.land_beams(), snapshot.completed_tick(), [&](const tactical::LandBeamView& cast) {
        const auto cues = land_cast_cues_.find({cast.holder, live::land_cast_form(cast)});
        if (cues == land_cast_cues_.end()) return;
        const bool drain = cast.kind == tactical::AbilityKind::drain_life;
        const auto sound = [&](const audio::SfxEvent* cue, const sim::EntityId entity, const std::string& reason) {
            if (!cue) return;
            const auto* body = space::find_instance(snapshot, entity);
            if (!body) {
                if (const auto at = live.clone_point(entity)) play(cue, *at, false, reason);
                return;
            }
            const auto frame = live.unit_frame(entity);
            if (!audio::land_sound_visible(body, bit) || silent_sources_.contains(entity)
                || live.script_sound_silent(entity, false) || !frame) return;
            play(cue, frame->position, false, reason, sim::invalid_entity_id, entity);
        };
        sound(cues->second[0], cast.caster, drain ? "land_drain" : "land_cast");
        sound(cues->second[1], cast.victim, "land_cast_target");
    });
}

void BattleAudio::start_land_abilities(const tactical::TacticalSnapshot& snapshot, const LiveSessionView& live) {
    using Sound = audio::LandAbilityCues::Sound;
    const auto bit = audio::land_listener_bit(snapshot, live.local_player());
    const auto start = [&](const audio::SfxEvent* cue, const sim::EntityId entity, const tactical::LandAbilityCue& from, const char* reason) {
        const bool named = entity != sim::invalid_entity_id;
        if (!cue || (named && (silent_sources_.contains(entity) || live.script_sound_silent(entity, false)))) return false;
        const auto* body = named ? space::find_instance(snapshot, entity) : nullptr;
        // The contamination is no session object, a target can die of the step it is heard by, and the thief is already
        // inside the vehicle: these sound where they were.
        if (!body || (from.kind == tactical::AbilityKind::capture_vehicle && body->script_hidden)) {
            if (entity != from.object || (from.visible_to & bit) == 0U) return false;
            play(cue, vec(from.position), false, reason);
            return true;
        }
        const auto frame = live.unit_frame(entity);
        if (!audio::land_sound_visible(body, bit) || !frame) return false;
        play(cue, frame->position, false, reason, sim::invalid_entity_id, entity);
        return true;
    };
    land_ability_cues_.visit(snapshot, land_transitions_, [&](const Sound sound, const tactical::LandAbilityCue& cue) {
        switch (sound) {
        case Sound::lift: static_cast<void>(start(land_hold_sounds_.lift, cue.object, cue, "land_hold_lift")); return;
        case Sound::damage: static_cast<void>(start(land_hold_sounds_.damage, cue.object, cue, "land_hold_damage")); return;
        case Sound::slam:
            // The stock slam ends the lift's endless loop. An unheard one must do so too, or the loop returns with the target.
            if (!start(land_hold_sounds_.slam, cue.object, cue, "land_hold_slam") && land_hold_sounds_.slam
                && land_hold_sounds_.slam->kills_previous_object_sfx) events_.detach(cue.object, event_backend());
            return;
        default: break;
        }
        const auto type = types_.find(cue.holder);
        if (type == types_.end()) return;
        const auto row = type->second.land_abilities.find(cue.kind);
        if (row == type->second.land_abilities.end()) return;
        if (sound == Sound::activate && cue.target != sim::invalid_entity_id)
            static_cast<void>(start(row->second.target, cue.target, cue, "land_ability_target"));
        static_cast<void>(start(sound == Sound::activate ? row->second.activate : sound == Sound::succeed ? row->second.success
            : sound == Sound::refuse ? row->second.fail : row->second.object, cue.object, cue, "land_ability"));
    });
}

void BattleAudio::arm_droids(const tactical::TacticalSnapshot& snapshot, const LiveSessionView& live) {
    if (droid_arming_.empty()) return;
    const auto tick = snapshot.completed_tick();
    const bool joined = !std::exchange(droids_followed_, true);
    std::map<sim::EntityId, std::pair<std::uint64_t, bool>> seen;
    for (const tactical::TacticalInstance& instance : snapshot.instances()) {
        const auto arming = droid_arming_.find(instance.type_id);
        if (arming == droid_arming_.end()) continue;
        const auto before = droid_seen_.find(instance.entity_id);
        auto row = before != droid_seen_.end() ? before->second : std::make_pair(tick, joined);
        // WAB-75: the droids' own cue starts once, at their arming frame, for their owner only.
        if (!row.second && tick >= row.first + arming->second.frames) {
            row.second = true;
            const bool heard = arming->second.mine
                ? audio::land_sound_visible(&instance, audio::land_listener_bit(snapshot, live.local_player()))
                    && !silent_sources_.contains(instance.entity_id)
                : live.hears_unit_feedback(instance);
            if (heard && arming->second.cue != nullptr) {
                const auto& rows = instance.fixed_transform.rows;
                play(arming->second.cue, audio::Vec3{to_double(rows[0][3]), to_double(rows[1][3]), to_double(rows[2][3])},
                    false, "ability_droids_armed", sim::invalid_entity_id, instance.entity_id);
            }
        }
        seen.emplace(instance.entity_id, row);
    }
    droid_seen_ = std::move(seen);
}

void BattleAudio::voice_ability(const LiveSessionView::AbilityClick& click, const LiveSessionView& live) {
    // BA-52: the first pressed unit that has the ability speaks (a squadron as its leading live craft, BA-24).
    for (const sim::EntityId entity : click.units) {
        const auto seen = last_seen_.find(entity);
        if (seen == last_seen_.end() || seen->second.owner != live.local_player()) continue;
        tactical::TypeId type_id = seen->second.type;
        const auto members = live.squadron_members().find(entity);
        if (members != live.squadron_members().end()) {
            for (const sim::EntityId craft : members->second) {
                if (!live_entity(craft)) continue;
                const auto craft_type = entity_types_.find(craft);
                if (craft_type != entity_types_.end()) {
                    type_id = craft_type->second;
                    break;
                }
            }
        }
        const auto type = types_.find(type_id);
        if (type == types_.end()) continue;
        const auto voice = type->second.ability_voices.find(click.ability);
        if (voice == type->second.ability_voices.end()) continue;
        const audio::SfxEvent* line = click.activate ? voice->second.activated : voice->second.deactivated;
        if (ability_log_.size() < log_limit) {
            ability_log_.push_back(std::string("voice ") + type->second.name + " " + std::string(tactical::to_string(click.ability))
                                   + (click.activate ? " on " : " off ") + (line ? line->name : std::string("<none>")));
        }
        play(line, std::nullopt, false, "ability_voice");
        return;
    }
}

void BattleAudio::advisor_urgent() {
    if (!released_ && advisor_urgent_) play(advisor_urgent_, std::nullopt, false, "advisor_urgent");
}

void BattleAudio::retreat_refused(const tactical::RetreatRefusal refusal) {
    // RP-05: the local faction's reason cue, else its generic not-allowed cue.
    const auto name = ui::retreat_refusal_cue(refusal, retreat_faction(local_faction_));
    play(event(name, "retreat refused"), std::nullopt, false, "retreat_not_allowed");
}

const ui::RetreatFactionPresentation& BattleAudio::retreat_faction(const std::string& faction) {
    const auto cached = retreat_factions_.find(faction);
    if (cached != retreat_factions_.end()) return cached->second;
    return retreat_factions_.emplace(faction, battle_audio_detail::read_retreat_faction(*catalog_, faction)).first->second;
}

const BattleAudio::TypeSounds* BattleAudio::retreat_roster_type(const tactical::TacticalSnapshot& snapshot,
    const tactical::RetreatState& state, const bool first_with_start_cue) const {
    // RP-02: the start cue is the first roster member with one; RP-03: the cancel cue is the first member only.
    const auto instances = snapshot.instances();
    for (const auto id : state.actors) {
        const auto found = std::lower_bound(instances.begin(), instances.end(), id,
            [](const tactical::TacticalInstance& instance, const sim::EntityId entity) { return instance.entity_id < entity; });
        const auto type = found != instances.end() && found->entity_id == id ? types_.find(found->type_id) : types_.end();
        if (!first_with_start_cue) return type == types_.end() ? nullptr : &type->second;
        if (type != types_.end() && type->second.retreat_start) return &type->second;
    }
    return nullptr;
}

void BattleAudio::retreat_jumps(const LiveSessionView& live) {
    // FC-R05: from frame 30 a departing member can emit its jump sound, the type's `SFXEvent_Retreat_Engines_Jump`
    // before the faction's `SFXEvent_Exit_Into_Hyperspace`, heard where the ship is.
    for (const auto& jump : live.take_retreat_jumps()) {
        const auto type = types_.find(jump.type);
        const audio::SfxEvent* cue = type != types_.end() ? type->second.retreat_jump : nullptr;
        if (cue == nullptr) cue = event(retreat_faction(live.player_faction(jump.owner)).exit_hyperspace, "retreat jump");
        play(cue, audio::Vec3{jump.position[0], jump.position[1], jump.position[2]}, false, "retreat_jump");
    }
}

void BattleAudio::retreat_cues(const tactical::TacticalSnapshot& snapshot, const LiveSessionView& live) {
    const auto views = snapshot.retreat_views();
    if (views.empty()) return;
    if (retreat_cue_seen_ && snapshot.completed_tick() <= retreat_cue_tick_) return;
    retreat_cue_seen_ = true;
    retreat_cue_tick_ = snapshot.completed_tick();
    const auto& state = views.front().state;
    const auto previous = std::move(retreat_seen_);
    retreat_seen_ = state;
    using tactical::RetreatPhase;
    const sim::tactical::PlayerId local = live.local_player();
    // RP-01: an accepted player retreat start; the forced retreat has its own path and no cue.
    if (previous.phase == RetreatPhase::idle && state.phase == RetreatPhase::countdown && !state.forced) {
        const bool own = state.player == local;
        const bool enemy = !own && snapshot.relations().hostile(local, state.player);
        const auto* typed = own ? retreat_roster_type(snapshot, state, true) : nullptr;
        const auto name = ui::retreat_start_cue(own, enemy, retreat_faction(live.player_faction(local)),
            typed ? typed->retreat_start->name : std::string_view{});
        play(event(name, "retreat start"), std::nullopt, false, own ? "retreat_begin" : "retreat_enemy_begin");
    }
    // RP-03: a countdown that ended without escaping.
    if (previous.phase == RetreatPhase::countdown && state.phase == RetreatPhase::idle && !previous.forced) {
        const bool own = previous.player == local;
        const auto* typed = own ? retreat_roster_type(snapshot, previous, false) : nullptr;
        const auto name = ui::retreat_cancel_cue(own, retreat_faction(live.player_faction(previous.player)),
            typed && typed->retreat_cancel ? typed->retreat_cancel->name : std::string_view{});
        play(event(name, "retreat cancel"), std::nullopt, false, "retreat_cancel");
    }
}

void BattleAudio::present_outcome_cues(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, const bool recovery_quiet,
                                       const bool held_for_begin) {
    // HCB-12c: presentation consumes allied placement snapshots, including
    // intermediate reached ticks; fog bypass never admits an enemy cue.
    const auto beacon_cues = [&](const auto& snapshot) {
        if (!snapshot) return;
        for (const auto& beacon : snapshot->visible_beacons(live.local_player())) {
            const auto heard = beacon_heard_.find(beacon.player);
            if (heard != beacon_heard_.end() && heard->second >= beacon.sequence) continue;
            beacon_heard_[beacon.player] = beacon.sequence;
            auto sound = beacon_sounds_.find(beacon.type);
            if (sound == beacon_sounds_.end()) {
                const auto object = catalog_->resolve(live.beacon_type(beacon.type), data::Category::game_object);
                const auto* field = object ? object.value().value("SFXEvent_Beacon_Placed") : nullptr;
                const audio::SfxEvent* placed{};
                if (field) {
                    data::tag_trace::used(field->value);
                    placed = event(trim(field->value.raw_text), "beacon placement");
                }
                sound = beacon_sounds_.emplace(beacon.type, placed).first;
            }
            play(sound->second, std::nullopt, false, "beacon_placed");
        }
    };
    // BLD-17: a beacon or a retreat countdown already in the first snapshot (a loaded save) sounds from the first frame,
    // with no tick transition; it waits for Begin like every other battle sound. Nothing is marked heard meanwhile.
    if (!recovery_quiet && !held_for_begin) {
        for (const auto& reached : battle.reached) beacon_cues(live.snapshot_at(reached.tick));
        beacon_cues(battle.latest);
        for (const auto& ping : live.spectator_pings()) {
            const auto heard = spectator_beacon_heard_.find(ping.seat);
            if (heard != spectator_beacon_heard_.end() && heard->second == ping.sequence) continue; // a new chat orderer may number behind the old one
            spectator_beacon_heard_[ping.seat] = ping.sequence;
            auto sound = spectator_beacon_sounds_.find(ping.beacon_type);
            if (sound == spectator_beacon_sounds_.end()) {
                const auto object = catalog_->resolve(ping.beacon_type, data::Category::game_object);
                const auto* field = object ? object.value().value("SFXEvent_Beacon_Placed") : nullptr;
                const audio::SfxEvent* placed{};
                if (field) {
                    data::tag_trace::used(field->value);
                    placed = event(trim(field->value.raw_text), "spectator beacon placement");
                }
                sound = spectator_beacon_sounds_.emplace(ping.beacon_type, placed).first;
            }
            play(sound->second, std::nullopt, false, "spectator_beacon_placed");
        }
        for (const auto& reached : battle.reached)
            if (const auto snapshot = live.snapshot_at(reached.tick)) retreat_cues(*snapshot, live);
        if (battle.latest) retreat_cues(*battle.latest, live);
        retreat_jumps(live);
    }
    // BLD-17: a battle can end behind the screen (an agreed-pacing child keeps simulating). Its result and summary cues wait
    // too: nothing is marked shown, so both play in the first frame after Begin.
    if (held_for_begin) return;
    if (!outcome_shown_ && live.battle_end()) {
        outcome_shown_ = true;
        const bool won = live.battle_end()->result == ui::BattleResult::victory;
        const bool hostile = !battle.latest || !battle.latest->outcome()
            || battle.latest->relations().hostile(live.local_player(), battle.latest->outcome()->winner);
        // WBF-38: allied winner gets win HUD audio; neutral observers get no result HUD audio.
        const auto superweapon = battle.latest ? outcome_superweapon(*battle.latest, live.local_player()) : audio::OutcomeSuperweapon{};
        const auto* cue = superweapon.enemy_present ? tsw_outcome_events_[!won ? 2 : superweapon.local_killer ? 0 : 1]
                                                    : outcome_events_[won ? 0 : 1];
        if (won || hostile) play(cue, std::nullopt, false, won ? "battle_victory" : "battle_defeat");
        if (music_ && battle.latest && battle.latest->outcome()) {
            const auto& outcome = *battle.latest->outcome();
            const bool exact_winner = outcome.winner == live.local_player();
            const auto loser = owners_.find(outcome.deciding_unit);
            // SND-54: the music equality test is distinct from the HUD's allied-win test.
            if (!exact_winner || loser != owners_.end()) {
                const std::string opposing = live.player_faction(exact_winner ? loser->second : outcome.winner);
                const std::string name = audio::tactical_music_event(tactical_music_fields_, exact_winner, opposing);
                const auto event = std::find_if(music_events_.begin(), music_events_.end(),
                    [&](const auto& entry) { return same(entry.name, name); });
                if (event != music_events_.end()) {
                    music_tick_ = outcome.decided_tick;
                    if (const auto cue = music_->result(exact_winner, &*event)) cue_music(*cue);
                }
            }
        }
    }
    if (!summary_shown_ && live.battle_end() && live.battle_end()->ended_frame) {
        summary_shown_ = true;
        summary_event_ = summary_events_[live.battle_end()->result == ui::BattleResult::victory ? 0 : 1];
        // WBF-47: an unresolved pointer does not start an invented cue or stop the current track.
        if (summary_event_) {
            summary_next_file_ = 1;
            cue_music({summary_event_, summary_event_->files.front(), audio::MusicDirector::Mode::none});
        }
    }
}

void BattleAudio::update_listener(const LiveSessionView& live, const FixedCamera& camera) {
    // BA-12: use the current tactical mode's authored listener pullback.
    const assets::Vec3f eye = space::source_from_render(camera.eye);
    const assets::Vec3f target = space::source_from_render(camera.target);
    const audio::Listener listener = audio::listener_for_camera(
        {eye.x, eye.y, eye.z}, {target.x - eye.x, target.y - eye.y, target.z - eye.z}, space_);
    // The camera would otherwise be the listener; the node joins the tree with the host.
    if (listener_->is_inside_tree() && !listener_->is_current()) listener_->make_current();
    if (options_.land && listener_->is_inside_tree()) {
        if (!listener_camera_->is_current()) listener_camera_->make_current();
        listener_current_ = listener_->is_current() && listener_camera_->is_current();
    }
    const godot::Vector3 at = render(listener.position);
    const godot::Vector3 ahead = render(listener.ahead);
    // The players stand in the host's space; the listener's viewport is no 3D node, so its pose is
    // the host's transform of the listener's.
    const godot::Transform3D pose = godot::Transform3D().looking_at(ahead, godot::Vector3(0.0F, 1.0F, 0.0F)).translated(at);
    const godot::Transform3D placed = host_->is_inside_tree() ? host_->get_global_transform() * pose : pose;
    listener_->set_transform(placed);
    listener_camera_->set_transform(placed);
    char text[128];
    std::snprintf(text, sizeof(text), "%.1f,%.1f,%.1f", listener.position[0], listener.position[1], listener.position[2]);
    listener_text_ = text;
    listener_position_ = listener.position;
    lap(audio_trace::Lap::listener);
    update_voices(listener.position, live);
}

void BattleAudio::remember_visible_units(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle) {
    // Where each unit the player sees stands (the last visible frame of one that left).
    if (metadata_snapshot_ != battle.latest) {
        if (battle.previous) {
            for (const tactical::TacticalInstance& instance : battle.previous->instances()) {
                entity_types_[instance.entity_id] = instance.type_id;
            }
        }
        live_entities_.clear();
        for (const tactical::TacticalInstance& instance : battle.latest->instances()) {
            live_entities_.push_back(instance.entity_id);
            owners_[instance.entity_id] = instance.owner;
            entity_types_[instance.entity_id] = instance.type_id;
        }
        // live_entity() is a binary search: the snapshot orders its instances, but the answer must not depend on it.
        if (!std::is_sorted(live_entities_.begin(), live_entities_.end())) std::sort(live_entities_.begin(), live_entities_.end());
        metadata_snapshot_ = battle.latest;
    }
    // Positions still interpolate every frame; destruction events need the last visible pose. One forward cursor
    // over the live view's ascending poses replaces a keyed lookup and copy per instance (audio::walk_last_seen).
    lap(audio_trace::Lap::r_meta);
    audio::walk_last_seen(battle.latest->instances(), live.unit_frames(), last_seen_,
        [](const tactical::TacticalInstance& instance, const BattleEffects::UnitFrame& unit) {
            return Seen{unit.position, unit.yaw_degrees, instance.type_id, instance.owner};
        });
    lap(audio_trace::Lap::r_units);
    // SP-03/SP-08: keep the visible dead copy's metadata and final pose until its end event.
    for (const tactical::SpinningCraft& craft : battle.latest->spinning()) {
        if (const auto unit = live.unit_frame(craft.entity_id)) {
            last_seen_[craft.entity_id] = {unit->position, unit->yaw_degrees, craft.type_id, craft.owner};
        } else {
            last_seen_.erase(craft.entity_id);
        }
    }
}

void BattleAudio::play_weather_loop() {
    weather_handle_.reset();
    weather_loop_ = nullptr;
    if (land_beds_.empty() || !land_beds_[land_light_].loop) return;
    weather_loop_ = &*land_beds_[land_light_].loop;
    weather_handle_ = play(weather_loop_, listener_position_, false, "weather_land_loop");
}

// WLEN-06/28: the sounds follow the current light's weather. The same loop goes on; another one fades out and the new one
// starts.
void BattleAudio::change_land_light(const std::size_t light) {
    if (light >= land_beds_.size() || light == land_light_) return;
    land_light_ = light;
    land_surround_.remaining.reset();
    if (!land_bed_started_) return;
    const auto& loop = land_beds_[light].loop;
    if (weather_loop_ && loop && loop->name == weather_loop_->name) return;
    if (weather_handle_) events_.stop(*weather_handle_, event_backend(), weather_loop_->loop_fade_out_seconds);
    play_weather_loop();
}

// BA-LA-01/02. A map bed belongs to the battle, independently of music and combat receipts.
void BattleAudio::present_land_ambient(const LiveSessionView& live, const double delta) {
    if (live.phase() != LiveSessionView::Phase::running) {
        if (!land_bed_started_) return;
        const auto backend = event_backend();
        const auto retire = [&](const LandAmbientLoop& loop) {
            if (loop.handle) events_.stop(*loop.handle, backend, loop.event->loop_fade_out_seconds);
        };
        for (const auto& loop : marker_loops_) retire(loop);
        for (const auto& pair : land_ambient_loops_) retire(pair.second);
        land_ambient_loops_.clear();
        if (weather_handle_) events_.stop(*weather_handle_, backend, weather_loop_->loop_fade_out_seconds);
        weather_paused_ = false;
        land_bed_started_ = false;
        return;
    }
    if (paused_) return;
    if (!land_bed_started_) {
        land_bed_started_ = true;
        for (auto& marker : marker_loops_)
            marker.handle = play(marker.event, marker.point, false, "ambient_land_loop");
        play_weather_loop();
    }
    if (!weather_paused_ && !land_beds_.empty()) {
        const auto& bed = land_beds_[land_light_];
        if (const auto point = land_surround_.advance(bed, listener_position_, delta))
            play(bed.intermittent, *point, false, "weather_land_intermittent");
    }

    const auto& snapshot = *live.battle_frame().latest;
    if (land_ambient_tick_ == snapshot.completed_tick()) return;
    land_ambient_tick_ = snapshot.completed_tick();
    std::uint64_t bit = 1, local_bit = 0;
    for (const auto& player : snapshot.players()) {
        if (player.player_id == live.local_player()) local_bit = bit;
        bit <<= 1;
    }
    for (const auto& body : snapshot.instances()) {
        const auto id = body.entity_id;
        const auto* sounds = type_of(body.type_id);
        if (!sounds || !sounds->land_loop || sounds->squadron) continue;
        if (!(body.visible_to & local_bit) || body.stealth_invisible || body.script_hidden || body.arrival_hidden()
            || silent_sources_.contains(id) || live.script_sound_silent(id, false)) continue;
        const auto pose = live.unit_frame(id);
        if (!pose) continue;
        auto& loop = land_ambient_loops_[id];
        loop.seen = snapshot.completed_tick();
        if (loop.event == sounds->land_loop) continue;
        if (loop.handle) events_.stop(*loop.handle, event_backend());
        loop.event = sounds->land_loop;
        loop.handle = play(loop.event, pose->position, false, "ambient_land_loop", sim::invalid_entity_id, id);
    }
    std::erase_if(land_ambient_loops_, [&](const auto& pair) {
        if (pair.second.seen == snapshot.completed_tick()) return false;
        if (pair.second.handle) events_.stop(*pair.second.handle, event_backend());
        return true;
    });
}

void BattleAudio::present_land_music(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle,
                                     const tactical::PlayerId local) {
    if (!music_ || outcome_shown_ || summary_event_) return;
    const auto latest = battle.latest->completed_tick();
    const auto reach = std::min(latest, static_cast<std::uint64_t>(std::max(0.0, std::floor(battle.presented_tick))));
    if (!music_begun_) {
        if (live.phase() == LiveSessionView::Phase::loading || live.phase() == LiveSessionView::Phase::ready)
            began_while_waiting_ = true;
        music_begun_ = true;
        music_tick_ = fired_through_;
        if (const auto cue = music_->begin(random_)) cue_music(*cue);
    }
    // LC-69, SND-51. Tick the peace counter once per logical tick. The same
    // receipts as the land attack clips include shots that hit in their launch tick.
    while (fired_through_ < reach) {
        const auto tick = ++fired_through_;
        const auto snapshot = tick == latest ? battle.latest
            : battle.previous && tick == battle.previous->completed_tick() ? battle.previous : live.snapshot_at(tick);
        const auto involved = [&](const sim::EntityId id) {
            const auto* unit = space::find_instance(*snapshot, id);
            if (!unit) return false;
            if (unit->owner == local) return true;
            const auto type = types_.find(unit->type_id);
            return live.is_ally_of_local(unit->owner) && type != types_.end() && type->second.community_property;
        };
        const bool attack = snapshot && std::any_of(snapshot->combat_events().begin(), snapshot->combat_events().end(),
            [&](const auto& shot) {
                return shot.kind == tactical::CombatEventKind::weapon_fired && (involved(shot.shooter) || involved(shot.target));
            });
        if (attack) ++attacks_;
        music_tick_ = tick;
        if (const auto cue = music_->tick(attack, random_)) cue_music(*cue);
    }
}

void BattleAudio::present_land_garrison(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle,
                                        const tactical::PlayerId local) {
    const auto tick = std::min(battle.latest->completed_tick(),
        static_cast<std::uint64_t>(std::max(0.0, std::floor(battle.presented_tick))));
    if (garrison_tick_ == tick) return;
    const auto snapshot = tick == battle.latest->completed_tick() ? battle.latest
        : battle.previous && tick == battle.previous->completed_tick() ? battle.previous : live.snapshot_at(tick);
    if (!snapshot) return;
    const bool first = !garrison_tick_; // squads inside at the start made no entry
    garrison_tick_ = tick;
    if (garrison_inside_.empty() && snapshot->land_passengers().empty()) return;
    // LC-109: only the squad's owner hears it: at the host going in, at the squad coming out.
    for (const auto& change : ui::garrison_changes(garrison_inside_, snapshot->land_passengers())) {
        if (first || change.owner != local) continue;
        const auto* at = space::find_instance(*snapshot, change.entered ? change.host : change.entrant);
        const auto* cue = change.entered ? garrisoned_ : vacated_;
        if (!at || !cue) continue;
        const audio::Vec3 point{to_double(at->fixed_transform.rows[0][3]),
            to_double(at->fixed_transform.rows[1][3]), to_double(at->fixed_transform.rows[2][3])};
        play(cue, point, false, change.entered ? "garrison_entered" : "garrison_vacated");
    }
}

void BattleAudio::present_garrison_ready(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle) {
    // WSL-29: heard when the countdown ends, before a station launches the first replacement. The timer is the local
    // player's own; another player's countdown never reaches this.
    const auto* timer = live.local_garrison_timer();
    if (garrison_ready_.service(battle.latest->completed_tick(), timer ? timer->due_frame : std::nullopt) && reinforcements_ready_)
        play(reinforcements_ready_, std::nullopt, false, "reinforcement_ready");
}

// BLD-17: the ticks a held session completed before Begin are not replayed; returns the tick the first pass starts after.
std::uint64_t BattleAudio::skip_held_ticks(const std::uint64_t through, const std::uint64_t reach) {
    if (hold_released_) return through;
    hold_released_ = true;
    // Only ticks the session had already completed while held: a tick that runs after Begin sounds normally.
    const std::uint64_t skip_to = std::min(held_latest_tick_, reach > 0 ? reach - 1 : 0);
    if (begin_held_frames_ == 0 || skip_to <= through) return through;
    held_ticks_skipped_ += skip_to - through;
    return skip_to;
}

// The identities of one reached tick's units, and the cloaks a detection opened in it.
void BattleAudio::note_tick_units(const tactical::TacticalSnapshot& snapshot) {
    for (const tactical::TacticalInstance& instance : snapshot.instances()) {
        entity_types_[instance.entity_id] = instance.type_id;
        owners_[instance.entity_id] = instance.owner;
        // WST-14: a cloak that hid its unit and no longer does while still on is a detection.
        if (instance.stealth_invisible) stealth_hidden_.insert(instance.entity_id);
        else if (!stealth_hidden_.empty() && stealth_hidden_.erase(instance.entity_id) != 0 && instance.stealth_on && stealth_reveal_)
            play(stealth_reveal_, std::nullopt, false, "stealth_reveal");
    }
}

void BattleAudio::announce_sightings(const tactical::TacticalSnapshot& snapshot, const LiveSessionView& live,
                                     const std::span<const sim::EntityId> visible, const std::uint64_t tick) {
    // SND-42/64, SND-E54, WSU-03: use logical snapshot visibility, never the
    // model fade, ghost or camera/radar visibility. Each object runs its own fog
    // service: every 30 logical frames when settled, every frame while its fade
    // differs from its target. The fade here only paces the service; it draws nothing.
    std::vector<sim::EntityId> alive;
    alive.reserve(snapshot.instances().size());
    for (const auto& instance : snapshot.instances()) alive.push_back(instance.entity_id);
    std::sort(alive.begin(), alive.end());
    sighting_fade_.advance(visible, alive, 1.0);
    if (tick >= sighting_pruned_at_ + 300) {
        sighting_pruned_at_ = tick;
        sighting_service_.retain([&](std::uint64_t id) { return std::binary_search(alive.begin(), alive.end(), id); });
    }
    lap(audio_trace::Lap::t_fade);
    // Instances, `visible` and the fade entries all ascend by entity: walk them together.
    std::size_t visible_at = 0, fade_at = 0;
    for (const auto& instance : snapshot.instances()) {
        // LC-01: a land company's command root is no body; its members are the ones seen.
        if (options_.land && live.squadron_members().contains(instance.entity_id)) continue;
        if (visible_at > visible.size() || (visible_at > 0 && visible[visible_at - 1] >= instance.entity_id)) {
            visible_at = static_cast<std::size_t>(std::lower_bound(visible.begin(), visible.end(), instance.entity_id) - visible.begin());
        }
        while (visible_at < visible.size() && visible[visible_at] < instance.entity_id) ++visible_at;
        const bool seen = visible_at < visible.size() && visible[visible_at] == instance.entity_id;
        const bool tracked = !instance.arrival_hidden();
        if (!tracked) continue;
        if (!sighting_service_.tick(instance.entity_id, seen, sighting_fade_.opacity_walk(instance.entity_id, fade_at).value_or(0.0F))) continue;
        if (!seen) continue;
        TypeSounds* const type = type_of(instance.type_id);
        if (type == nullptr || type->squadron) continue;
        bool busy = false;
        for (std::size_t voice = voices_.pool_3d(); voice < voice_states_.size(); ++voice) {
            busy = busy || voices_.playing(voice) != nullptr;
        }
        // The retained setup distinguishes battle parties from map owners.
        const bool participant = live.battle_participant(instance.owner);
        auto& sounds = *type;
        const auto cue = sightings_.observe(sounds.type_sighted, sounds.announce_sighting, busy,
            sounds.spotted != nullptr, participant && !live.is_ally_of_local(instance.owner));
        if (cue == audio::SightingAnnouncements::Cue::type) play(sounds.spotted, std::nullopt, false, "sighting_type");
        else if (cue == audio::SightingAnnouncements::Cue::enemy) play(enemy_spotted_, std::nullopt, false, "sighting_enemy");
    }
}

// A land company is bought by the name of its company object, which has no body and so no unit row of its own.
const BattleAudio::TypeSounds* BattleAudio::production_sounds(const tactical::TypeId type) const {
    if (const auto company = company_production_.find(type); company != company_production_.end()) return &company->second;
    const auto unit = types_.find(type);
    return unit == types_.end() ? nullptr : &unit->second;
}

void BattleAudio::present_economy_cues(const tactical::TacticalSnapshot& snapshot, const LiveSessionView& live, const tactical::PlayerId local) {
    // WPR-22/30/31: sparse snapshot notifications retain accepted type identity;
    // no queue-length inference, so duplicate buys and same-tick cancels remain distinct.
    const auto cues = snapshot.economy_cues();
    while (economy_cues_delivered_ < cues.size()) {
        const auto& cue = cues[economy_cues_delivered_++];
        if (cue.kind == tactical::BattleEconomyCue::Kind::arrival) {
            // WR-37: per-object spatial start for human and AI craft/ships; containers are silent.
            const auto type = types_.find(cue.type);
            if (type == types_.end() || type->second.squadron) continue;
            const std::string faction = live.player_faction(cue.owner);
            const audio::SfxEvent* sound = arrival_sound(faction);
            const auto players = snapshot.players();
            const auto player = std::find_if(players.begin(), players.end(), [local](const auto& entry) { return entry.player_id == local; });
            const bool hidden = player == players.end() || (cue.visible_to & (std::uint64_t{1} << static_cast<unsigned>(player - players.begin()))) == 0U;
            play(sound, vec(cue.position), hidden, "hyperspace_arrival");
            continue;
        }
        if (cue.kind == tactical::BattleEconomyCue::Kind::departure_jump) {
            // TL-22: the jump of a script's departure, the type's `SFXEvent_Retreat_Engines_Jump` before its owner
            // faction's `SFXEvent_Exit_Into_Hyperspace`, where the unit started its flight.
            const auto type = types_.find(cue.type);
            const audio::SfxEvent* sound = type != types_.end() ? type->second.retreat_jump : nullptr;
            if (sound == nullptr) sound = event(retreat_faction(live.player_faction(cue.owner)).exit_hyperspace, "departure jump");
            const auto players = snapshot.players();
            const auto player = std::find_if(players.begin(), players.end(), [local](const auto& entry) { return entry.player_id == local; });
            const bool hidden = player == players.end() || (cue.visible_to & (std::uint64_t{1} << static_cast<unsigned>(player - players.begin()))) == 0U;
            play(sound, vec(cue.position), hidden, "departure_jump");
            continue;
        }
        if (cue.owner != local) continue;
        if (cue.kind == tactical::BattleEconomyCue::Kind::unit_cap) {
            const auto faction = catalog_->resolve(live.local_faction(), data::Category::faction);
            if (faction) play(event(tag(faction.value(), "SFXEvent_Tactical_Unit_Cap_Reached"), live.local_faction()),
                std::nullopt, false, "economy_unit_cap");
            continue;
        }
        const auto* type = production_sounds(cue.type);
        if (!type) continue;
        const bool started = cue.kind == tactical::BattleEconomyCue::Kind::started;
        production_cue(started ? type->build_underway_speech : type->build_stopped_speech,
            started ? type->build_started : type->build_cancelled,
            started ? "economy_build_started" : "economy_build_cancelled");
    }
    const auto productions = snapshot.productions();
    while (productions_delivered_ < productions.size()) {
        const auto& production = productions[productions_delivered_++];
        if (production.owner != local) continue;
        // Build pads have their own local/spatial completion path below.
        const bool queued = std::any_of(live.economy().menus.begin(), live.economy().menus.end(), [&](const auto& menu) {
            return menu.find(production.type) != nullptr;
        });
        const auto* type = production_sounds(production.type);
        if (queued && type) production_cue(type->build_completed_speech, type->build_complete, "economy_build_complete");
    }
    for (const auto& economy : snapshot.economy()) {
        if (economy.player != local) continue;
        const bool full = live.population_full(economy, snapshot);
        if (full && !population_full_) {
            const auto faction = catalog_->resolve(live.local_faction(), data::Category::faction);
            if (faction) play(event(tag(faction.value(), "SFXEvent_Tactical_Pop_Cap_Reached"), live.local_faction()),
                std::nullopt, false, "economy_population_cap");
        }
        population_full_ = full;
    }
}

void BattleAudio::present_reached_audio(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, const sim::tactical::PlayerId local) {
    // The ticks this frame reaches: an event of tick t sounds once the frame presents t - 1 (as
    // the battle effects fire), up to the newest completed tick.
    const std::uint64_t latest = battle.latest->completed_tick();
    const auto reach = audio::battle_audio_reach(latest, battle.presented_tick);
    // BLD-17: a session whose pacing is agreed (a multiplayer battle child) keeps simulating behind the loading screen,
    // so the ticks reached while the sounds were held would all replay in the release frame (sightings, shots, economy
    // and arrival cues in one burst). The held one-shot ticks are skipped; the newest one is processed normally, so the
    // loops and the music start at the current snapshot. A solo battle holds at tick 0 and skips nothing.
    fired_through_ = skip_held_ticks(fired_through_, reach);
    // Tripwire only: it covers these two begin points, not the outcome cues or the music service's pending path.
    const bool waiting = live.phase() == LiveSessionView::Phase::loading || live.phase() == LiveSessionView::Phase::ready;
    if (!ambient_begun_) {
        if (waiting) began_while_waiting_ = true;
        auto initial = live.snapshot_at(0);
        if (!initial) initial = battle.previous ? battle.previous : battle.latest;
        const auto visible = initial->visible_entities(local);
        ambient_moving(*initial, live, visible);
        engine_loops(*initial, visible);
        turret_loops(*initial, visible);
        ambient_begun_ = true;
    }
    if (!music_begun_ && music_) {
        if (waiting) began_while_waiting_ = true;
        music_begun_ = true;
        music_tick_ = fired_through_;
        if (const auto cue = music_->begin(random_)) cue_music(*cue);
    }
    // BA-13, BA-14 (shots) and BA-42 (the attack notification): a projectile ID not seen before is
    // a shot fired that tick. IDs are in creation order.
    lap(audio_trace::Lap::t_init);
    for (std::uint64_t tick = fired_through_ + 1; tick <= reach; ++tick) {
        tally(audio_trace::Count::reached_ticks);
        // SND-40: logical service precedes this frame's attack notifications.
        if (base_warning_countdown_ > 0) --base_warning_countdown_;
        // The bounded journal retains notification-time metadata across snapshot eviction.
        const auto record = std::lower_bound(battle.reached.begin(), battle.reached.end(), tick,
            [](const auto& entry, const std::uint64_t value) { return entry.tick < value; });
        if (record != battle.reached.end() && record->tick == tick) {
            if (live.controller_policy_enabled()) {
                const auto gifts = audio::gift_notifications(record->events, live.local_controller_seat());
                for (std::size_t gift = 0; gift < gifts; ++gift)
                    play(gift_event_, std::nullopt, false, "gift");
            }
            for (const auto& notification : record->base_attacks) {
                if (base_warning_countdown_ != 0 || notification.attacker == notification.owner
                    || live.is_ally_of_local(notification.attacker) == live.is_ally_of_local(notification.owner)) continue;
                const auto type = types_.find(notification.type);
                if (type == types_.end() || !type->second.base
                    || (notification.owner != local && !(type->second.community_property && live.is_ally_of_local(notification.owner)))) continue;
                base_warning_countdown_ = base_warning_delay_frames_;
                if (base_under_attack_) {
                    play(base_under_attack_, std::nullopt, false, "base_under_attack");
                    radar_warnings_.push_back({vec(notification.position), 0.0});
                }
                if (base_warning_rows_.size() < log_limit) base_warning_rows_.push_back({tick, notification.target, base_under_attack_ != nullptr});
            }
        }
        std::shared_ptr<const tactical::TacticalSnapshot> snapshot = live.snapshot_at(tick);
        if (!snapshot && tick == latest) snapshot = battle.latest;
        bool attack = false;
        lap(audio_trace::Lap::t_base);
        if (snapshot) {
            const std::vector<sim::EntityId> visible = snapshot->visible_entities(local);
            tally(audio_trace::Count::unit_visits, snapshot->instances().size());
            lap(audio_trace::Lap::t_visible);
            note_tick_units(*snapshot);
            lap(audio_trace::Lap::t_meta);
            announce_sightings(*snapshot, live, visible, tick);
            lap(audio_trace::Lap::t_sight);
            // A lagging historical tick can overwrite metadata from the newest snapshot.
            // Restore the newest metadata next frame even if its snapshot pointer holds.
            if (snapshot != battle.latest) metadata_snapshot_.reset();
            toggle_abilities(*snapshot, live);
            ambient_moving(*snapshot, live, visible);
            lap(audio_trace::Lap::t_ambient);
            engine_loops(*snapshot, visible);
            turret_loops(*snapshot, visible);
            lap(audio_trace::Lap::t_engine);
            present_economy_cues(*snapshot, live, local);
            lap(audio_trace::Lap::t_econ);
            const auto spawns = snapshot->ability_spawns();
            for (const tactical::Projectile& projectile : snapshot->projectiles()) {
                const auto due = projectiles_seen_.observe(projectile, snapshot->completed_tick());
                if (!due.shot && !due.fire) continue;
                const auto involved = [&](const tactical::PlayerId owner, const sim::EntityId entity) {
                    if (owner == local) return true;
                    if (!live.is_ally_of_local(owner)) return false;
                    const auto identity = entity_types_.find(entity);
                    const auto type = identity == entity_types_.end() ? types_.end() : types_.find(identity->second);
                    return type != types_.end() && type->second.community_property;
                };
                // SND-51: either local-owned side or allied community property; no fog/camera test.
                // Only the first involved shot changes this tick's music. Fire cues still run for every new shot.
                if (due.shot && !attack) {
                    const auto target_owner = owners_.find(projectile.target);
                    attack = involved(projectile.owner, projectile.shooter)
                        || (target_owner != owners_.end() && involved(target_owner->second, projectile.target));
                }
                // WPJ-07: the cue of a delayed projectile is stored until the projectile appears.
                if (!due.fire) continue;
                // BA-86: a Harmonic Bomb payload is not a weapon shot. Its own
                // activation/target cues are delivered through the ability route.
                // Other ability payloads keep their fire cue until sourced.
                if (!spawns.empty()) {
                    const auto spawn = std::lower_bound(spawns.begin(), spawns.end(), projectile.id,
                        [](const auto& entry, const std::uint64_t id) { return entry.id < id; });
                    if (spawn != spawns.end() && spawn->id == projectile.id
                        && spawn->kind == tactical::AbilityKind::harmonic_bomb) continue;
                }
                const auto* shooter = space::find_instance(*snapshot, projectile.shooter);
                if (shooter == nullptr) continue;
                // WSW-22/33: planetary wrappers have their own pulse receipts, even without a projectile.
                if (shooter->planetary_weapon) continue;
                const auto* type = type_of(shooter->type_id);
                if (type == nullptr) continue;
                const auto fire = type->fire.find(projectile.weapon);
                if (fire == type->fire.end()) continue;
                const bool hidden = !std::binary_search(visible.begin(), visible.end(), projectile.shooter);
                play(fire->second, vec(projectile.position), hidden, "fire");
            }
            // Projectiles leave the snapshots when they land; IDs below the oldest in flight are done.
            if (!snapshot->projectiles().empty()) {
                const std::uint64_t oldest = snapshot->projectiles().front().id;
                projectiles_seen_.retire_before(oldest);
            }
            lap(audio_trace::Lap::t_proj);
        }
        if (attack) ++attacks_;
        music_tick_ = tick;
        if (music_ && !summary_event_) {
            if (const auto cue = music_->tick(attack, random_)) cue_music(*cue);
        }
        lap(audio_trace::Lap::t_music);
    }
    fired_through_ = std::max(fired_through_, reach);
}

// The per-tick part a land battle shares with the space pass above (BA-L-03). Shots, engines, music and ambience have
// their own land passes.
void BattleAudio::present_land_reached(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, const tactical::PlayerId local) {
    const std::uint64_t latest = battle.latest->completed_tick();
    const auto reach = audio::battle_audio_reach(latest, battle.presented_tick);
    if (!land_reached_through_) {
        std::uint64_t opening = skip_held_ticks(0, reach);
        // Snapshots carry the whole purchase history. What a loaded save or a held start brings along was heard before.
        auto known = live.snapshot_at(opening);
        if (!known) {
            const auto history = live.history_copy();
            known = history.empty() ? battle.latest : history.back();
        }
        opening = std::max(opening, known->completed_tick());
        economy_cues_delivered_ = known->economy_cues().size();
        productions_delivered_ = known->productions().size();
        land_reached_through_ = opening;
    }
    while (*land_reached_through_ < reach) {
        const std::uint64_t tick = ++*land_reached_through_;
        auto snapshot = live.snapshot_at(tick);
        if (!snapshot && tick == latest) snapshot = battle.latest;
        if (!snapshot) continue;
        const std::vector<sim::EntityId> visible = snapshot->visible_entities(local);
        note_tick_units(*snapshot);
        announce_sightings(*snapshot, live, visible, tick);
        if (snapshot != battle.latest) metadata_snapshot_.reset(); // as in the space pass: an older tick wrote the metadata
        toggle_abilities(*snapshot, live);
        present_economy_cues(*snapshot, live, local);
    }
}

bool BattleAudio::present_tsw_event(const LiveSessionView& live, const platform::LiveTickEvents& record, const tactical::Event& event) {
    // TSW-15: the super weapon's sounds, speech and music. `event.player` is the object's owner; the speech phrase is
    // the own one when that owner is not an enemy of the local player, the enemy one otherwise.
    const auto speak = [&](const space::TswSpeech line, const char* reason) {
        const bool own = live.is_ally_of_local(event.player);
        const auto* speech = tsw_speech_[(own ? 0U : space::tsw_speech_count) + static_cast<std::size_t>(line)];
        if (speech != nullptr) production_cue(speech, nullptr, reason);
    };
    const auto source_type = [&]() -> std::optional<tactical::TypeId> {
        const auto snapshot = live.snapshot_at(record.tick);
        const auto* source = snapshot ? space::find_instance(*snapshot, event.unit) : nullptr;
        return source ? std::optional<tactical::TypeId>(source->type_id) : std::nullopt;
    };
    switch (event.kind) {
    case tactical::EventKind::tsw_approach_started:
        speak(space::TswSpeech::moving_into_range, "tsw_speech_approach");
        return true;
    case tactical::EventKind::tsw_speech_threshold:
        if (const auto line = space::tsw_speech_for_threshold(static_cast<std::uint32_t>(event.sequence))) {
            speak(*line, "tsw_speech_threshold");
        }
        return true;
    case tactical::EventKind::tsw_in_range:
        speak(space::TswSpeech::moved_into_range, "tsw_speech_in_range");
        return true;
    case tactical::EventKind::tsw_power_up_started: {
        // S4: the activation voice and power-up sound, plain events, and the activation music in its own mode.
        const auto type = source_type();
        const auto cues = type ? tsw_cues_.find(*type) : tsw_cues_.end();
        if (cues == tsw_cues_.end()) return true;
        play(cues->second.voice, std::nullopt, false, "tsw_activate_voice");
        play(cues->second.power_up, std::nullopt, false, "tsw_power_up");
        if (music_ && !summary_event_) {
            if (const auto cue = music_->superweapon(cues->second.activation, tsw_battle_music_)) cue_music(*cue);
        }
        return true;
    }
    case tactical::EventKind::tsw_attack_started: {
        // S6: the object's own SFXEvent_Fire at its position. It is read from the object itself, not from the weapon
        // map: the stock super weapon has no projectile, so the weapon map holds no fire entry for it.
        const auto snapshot = live.snapshot_at(record.tick);
        const auto* source = snapshot ? space::find_instance(*snapshot, event.unit) : nullptr;
        if (source == nullptr) return true;
        if (const auto cues = tsw_cues_.find(source->type_id); cues != tsw_cues_.end() && cues->second.fire != nullptr) {
            play(cues->second.fire, vec(sim::math::Vec3{source->fixed_transform.rows[0][3], source->fixed_transform.rows[1][3],
                source->fixed_transform.rows[2][3]}), false, "tsw_fire");
        }
        return true;
    }
    case tactical::EventKind::tsw_target_destroyed: {
        // S8: the prop's death sound as a plain event (TSW-W4: not positional).
        if (event.sequence == 0 || event.sequence > tsw_target_types_.size()) return true;
        if (const auto death = tsw_target_death_.find(tsw_target_types_[event.sequence - 1U]); death != tsw_target_death_.end()) {
            play(death->second, std::nullopt, false, "tsw_target_death");
        }
        return true;
    }
    default: return false;
    }
}

void BattleAudio::present_land_sfx(const LiveSessionView& live, const std::vector<BattleEffects::TerminalSound>& terminals) {
    const auto& frame = live.battle_frame();
    const auto& latest = *frame.latest;
    const auto now = latest.completed_tick();
    auto delivered = land_sfx_through_.value_or(0);
    // Clip playback samples the presented tick, often one behind the latest snapshot.
    const auto previous_delivery = land_flyby_through_;
    const auto once = [&](const audio::SfxEvent* sound, const audio::Vec3& at, const char* reason) {
        if (sound && sound->play_count != -1) play(sound, at, false, reason);
    };
    // Presentation can reach a timed ending while the completed snapshot stays the same.
    const auto wreck_ends = [&] {
        for (const WreckEnd& end : live.wreck_ends_after(wreck_end_heard_)) {
            wreck_end_heard_ = end.sequence;
            const auto cue = wreck_end_cues_.find(audio::detail::animation_sfx_lower(end.type));
            if (cue != wreck_end_cues_.end())
                once(cue->second, audio::Vec3{end.position[0], end.position[1], end.position[2]}, "land_wreck_end");
        }
    };
    if (!audio::advance_land_sfx(land_sfx_through_, now, live.time().paused())) {
        if (live.time().paused()) land_flyby_through_ = now;
        else wreck_ends();
        return;
    }
    land_flyby_through_ = static_cast<std::uint64_t>(std::max(0.0, frame.presented_tick));
    const auto local = live.local_player();
    const auto bit = audio::land_listener_bit(latest, local);
    const auto snapshot = [&](const std::uint64_t tick) {
        if (tick == now) return frame.latest;
        if (frame.previous && frame.previous->completed_tick() == tick) return frame.previous;
        return live.snapshot_at(tick);
    };
    const auto silent = [&](const sim::EntityId id) {
        return silent_sources_.contains(id) || live.script_sound_silent(id, false);
    };
    // WPJ-35/37: retain multiplicity, but consume each successfully created
    // terminal only once. The effects receipt stores a float particle pose.
    audio::LandTerminals created;
    for (const auto& terminal : terminals) {
        if (terminal.bomb) { // BA-85: a bomb sounds as its own object's death.
            if (const auto cue = projectile_detonations_.find(*terminal.bomb); cue != projectile_detonations_.end())
                once(cue->second, terminal.position, "land_bomb");
            continue;
        }
        const auto type = battle::type_id(terminal.projectile);
        // WLAB-70: no gun fired a dead mine's blast, so its projectile names the sound.
        if (terminal.death_payload) {
            if (const auto cue = terminal_detonations_.find(type); cue != terminal_detonations_.end())
                once(cue->second, terminal.position, "death_projectile_detonation");
        } else created.emplace(type, terminal.position);
    }
    // BA-L-01: LiveEventLog omits ordinary shots and can omit the entire
    // firing tick. Read combat once from each completed snapshot, including
    // override shots that also appear in the sparse log.
    if (now > delivered + 1 && !snapshot(delivered)) {
        // A restored battle can start far into the match. Only a retained
        // pair of snapshots can authorize a cue, so skip the missing prefix.
        const auto history = live.history_copy();
        if (!history.empty()) delivered = std::clamp(history.back()->completed_tick(), delivered, now - 1);
    }
    auto reached = frame.reached.begin();
    while (delivered < now) {
        const auto tick = ++delivered;
        while (reached != frame.reached.end() && reached->tick < tick) ++reached;
        const bool logged = reached != frame.reached.end() && reached->tick == tick;
        const auto after = snapshot(tick);
        if (!after || (!logged && after->combat_events().empty())) continue;
        const auto before = snapshot(tick - 1);
        if (!before) continue; // Lost history cannot authorize a hidden source.
        const auto body = [&](const sim::EntityId id) -> const tactical::TacticalInstance* {
            if (silent(id)) return nullptr;
            const auto* current = space::find_instance(*after, id);
            const bool died = !current && logged && std::any_of(reached->events.begin(), reached->events.end(),
                [id](const auto& event) { return event.unit == id && event.kind == tactical::EventKind::unit_destroyed; });
            return audio::land_sound_body(died ? space::find_instance(*before, id) : nullptr, current, bit, died);
        };
        const auto flights = before->projectiles();
        const bool reflected = std::any_of(flights.begin(), flights.end(), [](const auto& shot) { return shot.reflected; });
        for (const auto& event : after->combat_events()) {
            const bool fire = event.kind == tactical::CombatEventKind::weapon_fired;
            if (!fire && event.kind != tactical::CombatEventKind::projectile_hit
                && event.kind != tactical::CombatEventKind::projectile_expired) continue;
            // BA-07/14: a shot needs a visible firer. A hit is heard on its visible recipient and a
            // terminal on its created effect; a fogged or already-dead shooter only names the gun.
            const auto* shooter = body(event.shooter);
            std::optional<tactical::TypeId> gun;
            if (shooter) gun = shooter->type_id;
            if (!gun && !fire && !silent(event.shooter)) {
                const auto* hidden = space::find_instance(*after, event.shooter);
                if (!hidden) hidden = space::find_instance(*before, event.shooter);
                if (hidden) gun = hidden->type_id;
                for (const auto& shot : flights)
                    if (!gun && shot.shooter == event.shooter && shot.weapon == event.weapon && shot.profile_key)
                        gun = shot.profile_key->type;
            }
            if (!gun) continue;
            const auto* sounds = type_of(reflected && !fire ? audio::land_launcher_type(event, *gun, flights) : *gun);
            if (!sounds) continue;
            if (event.kind == tactical::CombatEventKind::projectile_expired) {
                const auto projectile = sounds->land_projectiles.find(event.weapon);
                if (projectile == sounds->land_projectiles.end()) continue;
                const auto point = vec(event.aim);
                if (!audio::take_land_terminal(created, projectile->second, point)) continue;
                once(audio::land_slot_sound(sounds->detonate, event.weapon), point, "land_terminal");
                continue;
            }
            const auto* target = fire ? nullptr : body(event.target);
            if (!shooter && !target) continue; // An unseen shooter's hit needs its visible recipient.
            const bool redirected = target && (event.outcome & tactical::hit_outcome_redirected);
            const auto* defender = redirected ? type_of(target->type_id) : nullptr;
            const auto* cue = audio::land_weapon_sound(*sounds, event, target != nullptr,
                defender ? defender->redirect_block : nullptr, defender ? defender->absorb : nullptr);
            once(cue, vec(fire ? event.origin : event.aim), fire ? "land_fire" : redirected ? "land_block" : "land_hit");
        }
        if (!logged) continue;
        for (const auto& event : reached->events) {
            const bool died = event.kind == tactical::EventKind::unit_destroyed;
            if (!died && event.kind != tactical::EventKind::hardpoint_destroyed) continue;
            if (died) {
                last_seen_.erase(event.unit);
                // Death clip rows follow the listener's view of the body before the kill (BA-16's gate).
                if (body(event.unit)) death_heard_.insert(event.unit);
            }
            if (live.squadron_members().contains(event.unit)) continue;
            const auto* unit = body(event.unit);
            if (!unit) continue;
            const auto* sounds = type_of(unit->type_id);
            if (!sounds) continue; // Company command roots have no physical death cue.
            const auto& rows = unit->fixed_transform.rows;
            audio::Vec3 point{to_double(rows[0][3]), to_double(rows[1][3]), to_double(rows[2][3])};
            if (died) {
                // WLAB-23, WSD-11: the blast object comes before the body's own death.
                once(audio::land_self_destruct_sound(*sounds, *unit), point, "land_self_destruct");
                once(sounds->death, point, "land_death");
            } else if (event.hardpoint < sounds->hardpoint_deaths.size()) {
                const auto offset = vec(sounds->hardpoint_points[event.hardpoint]);
                for (std::size_t i = 0; i < point.size(); ++i)
                    for (std::size_t j = 0; j < offset.size(); ++j) point[i] += to_double(rows[i][j]) * offset[j];
                once(sounds->hardpoint_deaths[event.hardpoint], point, "land_hardpoint");
            }
        }
        audio::present_unit_losses(reached->unit_losses, local, types_,
            [this](const audio::SfxEvent* cue, auto, bool, const char*) {
                if (cue->play_count != -1) play(cue, std::nullopt, false, "land_unit_lost");
            });
    }

    arm_droids(latest, live);
    // Sample only the current pose for continuous sounds. Crossing several
    // ticks in a frame must not start obsolete loops for a now-hidden unit.
    const auto previous = now ? snapshot(now - 1) : nullptr;
    for (const auto& unit : latest.instances()) {
        if (!audio::land_sound_visible(&unit, bit)) continue;
        const auto* sounds = type_of(unit.type_id);
        if (!sounds) continue;
        const auto id = unit.entity_id;
        // AnimationSFXMaps.txt rows the member's clip passed since the last delivery (footsteps, hydraulics).
        if (!animation_sfx_.empty()) {
            const auto spans = live.land_clip_spans_after(id, previous_delivery);
            if (!spans.empty() && !silent(id)) {
                const auto at = live.unit_frame(id);
                if (at) {
                    const auto& rows = unit.fixed_transform.rows;
                    const auto terrain = live.land_terrain();
                    for (const auto& item : spans)
                        present_animation_sounds(id, *item.clip, item.span, at->position, terrain.get(), rows[0][3], rows[1][3]);
                }
            }
        }
        // WLAN-23: the draw and holster sounds of the motion ticks since the last delivery, on the unit.
        for (const auto& cue : live.land_holster_cues_after(id, previous_delivery)) {
            const bool draw = cue.kind == animation::HolsterCue::Kind::draw;
            if (const auto pose = live.unit_frame(id); pose && !silent(id))
                play(draw ? sounds->draw_weapon : sounds->holster_weapon, pose->position, false,
                    draw ? "land_draw_weapon" : "land_holster_weapon", sim::invalid_entity_id, id);
            if (cue.stop_engine_loops && cinematic_focus_source_ == id && cinematic_focus_handle_) {
                events_.stop(*cinematic_focus_handle_, event_backend(),
                    sounds->cinematic_focus ? sounds->cinematic_focus->loop_fade_out_seconds : 0.0);
                cinematic_focus_handle_.reset();
            }
        }
        // Locomotor starts are independent of the ambient service's random deadline.
        const auto flybys = sounds->ambient_moving && !cinematic_focus_wanted_
            ? live.land_flybys_after(id, previous_delivery) : 0;
        if (!flybys && !sounds->engine_idle && !sounds->engine_moving) continue;
        const auto pose = live.unit_frame(id);
        if (!pose || silent(id)) continue;
        for (std::size_t i = 0; i < flybys; ++i)
            play(sounds->ambient_moving, pose->position, false, "ambient_moving", sim::invalid_entity_id, id);
        if (!sounds->engine_idle && !sounds->engine_moving) continue;
        ++engine_visits_;
        auto& state = land_loops_[id];
        state.tick = now;
        // LDA-06. A deployed stride leaves the engine idle, including the last displacement on arrival.
        const auto* prior = previous && !live.land_deployed_gait(id) ? space::find_instance(*previous, id) : nullptr;
        // WLAN-25: a blocked unit plays neither loop; the switch stops the one it had with its own fade.
        const auto* engine = live.land_engine_loops_blocked(id) ? nullptr : audio::land_engine_sound(*sounds, prior, unit);
        const auto stop = [&](const auto* cue) { stop_engine_loop(id, cue); };
        const auto start = [&](const auto* cue) {
            const char* reason = cue == sounds->engine_moving ? "land_engine_moving" : "land_engine_idle";
            play(cue, pose->position, false, reason, sim::invalid_entity_id, id, true);
        };
        if (state.engine != engine) ++engine_transitions_;
        audio::switch_land_loop(state.engine, engine, stop, start);
    }
    // update_voices detaches hidden or removed sources before queue service.
    engine_retired_ += std::erase_if(land_loops_, [now](const auto& item) { return item.second.tick != now; });
    engine_peak_ = std::max<std::uint64_t>(engine_peak_, land_loops_.size());
    turret_loops(latest, live.snapshot_index().visible(), &live);
    start_land_casts(latest, live);
    start_land_abilities(latest, live);
    if (!animation_sfx_.empty()) {
        present_death_clip_sounds(live);
        present_transport_sounds(live);
    }
    wreck_ends();
    // advance_land_sfx already gates this periodic service to one pass per new snapshot.
    ambient_moving(latest, live, live.snapshot_index().visible());
}

void BattleAudio::present_animation_sounds(const sim::EntityId attached, const std::string& clip,
                                           const audio::AnimationClipSpan span, const audio::Vec3& at,
                                           const sim::tactical::LandTerrain* terrain, const sim::math::Fixed ground_x,
                                           const sim::math::Fixed ground_y, const sim::EntityId wreck) {
    const auto rows = animation_sfx_.find(clip);
    if (rows == animation_sfx_.end()) return;
    std::optional<std::size_t> surface; // looked up once, and only when a footstep is crossed
    audio::animation_sfx_crossed(rows->second, span, presentation::animation::land_clip_subdivisions, [&](const audio::AnimationSfxRow& row) {
        const audio::SfxEvent* cue = nullptr;
        if (row.surface) {
            const auto found = surface_cues_.find(row.key);
            if (found == surface_cues_.end()) return;
            if (!surface) {
                const auto material = terrain ? terrain->surface_at(ground_x, ground_y) : std::nullopt;
                surface = material && *material >= 0 && static_cast<std::size_t>(*material) < audio::surface_names.size()
                    ? static_cast<std::size_t>(*material) : 0U;
            }
            cue = found->second.by_surface[*surface];
        } else {
            const auto found = animation_cues_.find(row.key);
            if (found != animation_cues_.end()) cue = found->second;
        }
        if (!cue || cue->play_count == -1) return;
        ++animation_sounds_played_;
        ++animation_clips_played_[clip];
        if (wreck != sim::invalid_entity_id && cue->kills_previous_object_sfx) {
            if (const auto earlier = wreck_sounds_.find(wreck); earlier != wreck_sounds_.end()) {
                const auto backend = event_backend();
                for (const auto handle : earlier->second) events_.stop(handle, backend);
                wreck_sounds_.erase(earlier);
            }
        }
        const auto started = play(cue, at, false, row.surface ? "land_animation_surface" : "land_animation_sound",
            sim::invalid_entity_id, attached);
        if (started && wreck != sim::invalid_entity_id) wreck_sounds_[wreck].push_back(*started);
    });
}

void BattleAudio::present_death_clip_sounds(const LiveSessionView& live) {
    std::erase_if(wreck_sounds_, [this](auto& row) {
        std::erase_if(row.second, [this](const auto handle) { return !events_.active(handle); });
        return row.second.empty();
    });
    for (const auto& item : live.death_clip_spans_after(death_clip_heard_)) {
        death_clip_heard_ = item.sequence;
        // Only a death the listener could have seen is heard; the clone may draw through a reveal.
        if (!death_heard_.contains(item.unit)) continue;
        // The body is gone from the session, so the sound stays where the clone stands.
        const audio::Vec3 at = vec(item.position);
        present_animation_sounds(sim::invalid_entity_id, *item.clip, item.span, at, live.land_terrain().get(),
            item.position.x, item.position.y, item.unit);
    }
}

void BattleAudio::present_transport_sounds(const LiveSessionView& live) {
    for (const auto& item : live.transport_clip_spans_after(transport_clip_heard_)) {
        transport_clip_heard_ = item.sequence;
        const auto& clip = item.clip;
        const auto stems = transport_stems_.find(clip.transport->type);
        if (stems == transport_stems_.end()) continue;
        present_animation_sounds(sim::invalid_entity_id, clip.takeoff ? stems->second.takeoff : stems->second.landing, clip.span,
            vec(clip.position), live.land_terrain().get(), clip.position.x, clip.position.y);
    }
}

void BattleAudio::retire_pad_loops(const LiveSessionView& live) {
    // WBP-20: loop ownership includes the voice's start frame, so a stolen voice is never stopped.
    for (auto loop = pad_loops_.begin(); loop != pad_loops_.end();) {
        if (live.snapshot_index().instance(loop->first)) { ++loop; continue; }
        events_.stop(loop->second, event_backend());
        loop = pad_loops_.erase(loop);
    }
}

void BattleAudio::health_warnings(const platform::LiveTickEvents& record, const tactical::PlayerId local) {
    // SND-33 / WCC-54: one immutable delivery at a time, independent of fog,
    // snapshot-history eviction and later source/target destruction.
    if (health_low_threshold_ && health_critical_threshold_) for (const auto& change : record.damage_changes) {
        const auto target = types_.find(change.target.type_id);
        const auto source = change.source ? types_.find(change.source->type_id) : types_.end();
        const audio::HealthWarningCues empty;
        const double maximum = to_double(change.max_hull);
        if (maximum <= 0.0) continue;
        play(audio::health_warning_cue(to_double(change.hull_before) / maximum,
            to_double(change.hull_after) / maximum, *health_low_threshold_, *health_critical_threshold_,
            change.target.owner == local, change.source && change.source->owner == local,
            target == types_.end() ? empty : target->second.health_warning,
            source == types_.end() ? empty : source->second.health_warning),
            std::nullopt, false, "health_warning");
    }
}

// WSH-08: the authored pulse sound on each healed (or, with a negative amount, hurt) unit.
void BattleAudio::heal_pulse_cue(const tactical::CombatEvent& pulse, const LiveSessionView& live) {
    const auto source = last_seen_.find(pulse.shooter);
    const auto type = source == last_seen_.end() ? types_.end() : types_.find(source->second.type);
    const auto recipient = last_seen_.find(pulse.target);
    if (type == types_.end() || recipient == last_seen_.end()) return;
    const audio::SfxEvent* cue = pulse.weapon < type->second.heal_pulses.size() ? type->second.heal_pulses[pulse.weapon] : nullptr;
    if (options_.land) {
        const auto bit = audio::land_listener_bit(*live.battle_frame().latest, live.local_player());
        if (!audio::land_sound_visible(live.snapshot_index().instance(pulse.target), bit)
            || silent_sources_.contains(pulse.target) || live.script_sound_silent(pulse.target, false)) return;
        // The slot counts the handlers the land battle runs, which leave out some of the authored ones.
        const auto* handler = live.land_special_handler(source->second.type, pulse.weapon);
        cue = handler ? event(handler->heal_sfx, type->second.name) : nullptr;
    }
    play(cue, recipient->second.position, false, "heal_pulse", sim::invalid_entity_id, pulse.target);
}

// BA-L-04: flat lines of the local faction, one request per notice.
void BattleAudio::announce_land_notices(const platform::LiveTickEvents& record, const LiveSessionView& live, const tactical::PlayerId local) {
    const auto reinforcement_point = [&](const tactical::TypeId type) {
        const auto object = catalog_->resolve(live.unit_type_name(type), data::Category::game_object);
        if (!object) return false;
        for (const std::string_view key : {"Behavior", "LandBehavior"}) {
            const auto behaviors = audio::split_list(tag(object.value(), key));
            if (std::any_of(behaviors.begin(), behaviors.end(), [](const auto& name) { return same(name, "REINFORCEMENT_POINT"); })) return true;
        }
        return false;
    };
    for (const auto& notice : record.land_notices) {
        const bool contested = notice.kind == tactical::LandNotice::Kind::point_contested;
        const bool own = notice.player == local;
        play(audio::land_notice_cue(notice, land_notice_cues_, own, live.is_ally_of_local(notice.player),
                contested && own && reinforcement_point(notice.type)),
            std::nullopt, false, contested ? "point_contested" : "domination_countdown");
    }
}

// The capture, construction and sale sounds of pads and map structures; false for any other event.
bool BattleAudio::present_pad_event(const LiveSessionView& live, const tactical::Event& event, const tactical::PlayerId local) {
    if (event.kind == tactical::EventKind::pad_structure_sold) {
        const auto seen = last_seen_.find(event.unit);
        if (seen != last_seen_.end()) {
            if (const auto type = types_.find(seen->second.type); type != types_.end() && event.player == local) {
                play(type->second.sold, std::nullopt, false, "pad_sold");
            }
            play(build_sounds(live.player_faction(event.player)).sold, seen->second.position, false, "pad_spatial_sold");
            last_seen_.erase_slot(seen);
        }
        return true;
    }
    if (event.kind == tactical::EventKind::pad_captured) {
        // WHZ-48: local faction, exact captured type, old-owner loss precedence; non-positional cue.
        const auto type = entity_types_.find(event.unit);
        const audio::SfxEvent* named = nullptr;
        const bool lost = live.is_ally_of_local(static_cast<tactical::PlayerId>(event.sequence));
        if (lost || live.is_ally_of_local(event.player)) {
            const auto& cues = lost ? lose_control_ : gain_control_;
            if (type != entity_types_.end()) {
                const auto cue = cues.find(type->second);
                if (cue != cues.end()) {
                    named = cue->second;
                    play(named, std::nullopt, false, lost ? "control_friendly_lost" : "control_friendly_gained");
                }
            }
        }
        const auto& sounds = build_sounds(live.player_faction(local));
        if (options_.land) {
            // BA-L-03: reinforcement points, factories and bunkers have their own line. The build pad line is for build
            // pads, and it is not asked for twice when the type's line is the same event.
            const auto* point = type == entity_types_.end() ? nullptr : live.economy().pads.point(type->second);
            const bool pad = point != nullptr && point->build_pad;
            if (!pad || (named != nullptr && (named == sounds.captured || named == sounds.lost))) return true;
        }
        if (live.is_ally_of_local(event.player)) {
            play(sounds.captured, std::nullopt, false, "pad_captured");
        } else if (live.is_ally_of_local(static_cast<tactical::PlayerId>(event.sequence))) {
            // WBP-01: the event carries the previous owner; the reached
            // snapshot already contains the new owner.
            play(sounds.lost, std::nullopt, false, "pad_lost");
        }
        return true;
    }
    if (event.kind == tactical::EventKind::pad_construction_started || event.kind == tactical::EventKind::pad_construction_completed) {
        const bool starting = event.kind == tactical::EventKind::pad_construction_started;
        const auto child_id = entity_types_.find(starting ? event.unit : event.sequence);
        const auto child = child_id == entity_types_.end() ? types_.end() : types_.find(child_id->second);
        const auto* cue = child == types_.end() ? nullptr
            : starting ? child->second.build_started : child->second.build_complete;
        // WBP-20: local completion reads only the replaced construction
        // child's tactical/generic cue, resolved during audio preparation.
        const auto* builder = live.economy().player(event.player);
        // EX-60: a script start carries no local cue.
        if (event.player == local && builder && !builder->ai && !(starting && event.sequence != 0)) {
            play(cue, std::nullopt, false,
                starting ? "pad_build_started" : "pad_build_complete");
        }
        const auto seen = last_seen_.find(event.unit);
        if (seen != last_seen_.end()) {
            const auto& sounds = build_sounds(live.player_faction(event.player));
            play(starting ? sounds.started : sounds.complete, seen->second.position, false,
                starting ? "pad_spatial_started" : "pad_spatial_complete");
            if (starting && live.snapshot_index().instance(event.unit)) {
                play(sounds.loop, seen->second.position, false, "pad_construction_loop", event.unit);
            }
        }
        return true;
    }
    return false;
}

// The event part a land battle shares with the space pass (BA-L-03). It runs before present_land_sfx, which forgets the
// dead units these cues look up.
void BattleAudio::present_land_events(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, const tactical::PlayerId local) {
    retire_pad_loops(live);
    for (const platform::LiveTickEvents& record : battle.reached) {
        health_warnings(record, local);
        for (const tactical::CombatEvent& event : record.combat_events)
            if (event.kind == tactical::CombatEventKind::heal_pulse) heal_pulse_cue(event, live);
        // The original asks for the hold's first line before the captured point's own line.
        announce_land_notices(record, live, local);
        for (const tactical::Event& event : record.events) static_cast<void>(present_pad_event(live, event, local));
        // LDU-04: the winner's authored line, for every listener.
        for (const tactical::LandDuelWin& win : record.duel_wins)
            if (const auto line = duel_win_speech_.find({win.winner_type, win.loser_type}); line != duel_win_speech_.end())
                production_cue(line->second, nullptr, "duel_win");
    }
}

void BattleAudio::present_combat_audio(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, const sim::tactical::PlayerId local, const std::vector<BattleEffects::TerminalSound>& terminal_sounds) {
    // BA-15 (hits), BA-16 (deaths) and BA-17 (hardpoint deaths) from the event log.
    retire_pad_loops(live);
    // WPJ-35/37/40: only successful lifetime-effect receipts enter ordinary detonation audio.
    for (const auto& terminal : terminal_sounds) {
        const auto cue = terminal_detonations_.find(battle::type_id(terminal.projectile));
        if (cue != terminal_detonations_.end()) {
            play(cue->second, audio::Vec3{terminal.position[0], terminal.position[1], terminal.position[2]},
                false, terminal.death_payload ? "death_projectile_detonation" : "lifetime_detonation");
        }
    }
    for (const platform::LiveTickEvents& record : battle.reached) {
        health_warnings(record, local);
        // BA-85: one request at the countdown transition, independent of the
        // number of units hit by its blast and the presentation frame's step.
        const auto before_spawn = record.tick > 0 ? live.snapshot_at(record.tick - 1) : nullptr;
        std::erase_if(seen_deaths_, [&](const auto& death) { return death.second + 8 < record.tick; });
        if (before_spawn) for (const auto& spawn : before_spawn->ability_spawns()) {
            if (spawn.kind == tactical::AbilityKind::cluster_bomb || spawn.kind == tactical::AbilityKind::fow_reveal_ping) continue;
            if (spawn.detonated || spawn.due + 1 != record.tick) continue;
            // WSD-11: a self-destruct's source has left the world; the blast sounds if it was seen dying.
            if (spawn.kind == tactical::AbilityKind::self_destruct ? !seen_deaths_.contains(spawn.source)
                                                                    : !last_seen_.contains(spawn.source)) continue;
            if (const auto cue = projectile_detonations_.find(spawn.type); cue != projectile_detonations_.end()) {
                play(cue->second, vec(spawn.position), false, "projectile_detonation");
            }
            // WSD-11: the blast object authors only a detonation sound (`Projectile_SFXEvent_Detonate`), no death sound.
            if (spawn.kind == tactical::AbilityKind::self_destruct) {
                if (const auto cue = terminal_detonations_.find(spawn.type); cue != terminal_detonations_.end()) {
                    play(cue->second, vec(spawn.position), false, "projectile_detonation");
                }
            }
        }
        for (const tactical::CombatEvent& event : record.combat_events) {
            if (event.kind == tactical::CombatEventKind::heal_pulse) {
                heal_pulse_cue(event, live);
                continue;
            }
            if (event.kind == tactical::CombatEventKind::point_defence_zap) {
                // WLD-12: the zap sound starts on the Crusader (attached to it), heard where it is seen.
                const auto seen = last_seen_.find(event.shooter);
                const auto type = seen == last_seen_.end() ? types_.end() : types_.find(seen->second.type);
                if (type != types_.end() && type->second.point_defence_zap != nullptr) {
                    play(type->second.point_defence_zap, seen->second.position, false, "point_defence_zap",
                        sim::invalid_entity_id, event.shooter);
                }
                continue;
            }
            if (event.kind != tactical::CombatEventKind::projectile_hit) continue;
            // Heard when the local player sees the target, as the impact effect is drawn.
            if (!last_seen_.contains(event.target)) continue;
            if ((event.outcome & tactical::hit_outcome_redirected) != 0U) {
                // WRB-12, WABS-07: the deflecting unit's block or absorb sound, in place of any detonation sound.
                const auto seen = last_seen_.find(event.target);
                const auto type = types_.find(seen->second.type);
                const bool absorbed = (event.outcome & tactical::hit_outcome_absorbed) != 0U;
                const auto* sound = type == types_.end() ? nullptr
                    : audio::deflection_sound(event, type->second.redirect_block, type->second.absorb);
                if (sound != nullptr) {
                    play(sound, seen->second.position, false, absorbed ? "absorb" : "redirect_block",
                        sim::invalid_entity_id, event.target);
                }
                continue;
            }
            const auto shooter = entity_types_.find(event.shooter);
            tactical::TypeId shooter_type = shooter == entity_types_.end() ? tactical::TypeId{} : shooter->second;
            std::uint32_t weapon_slot = event.weapon;
            tactical::TypeId holder_type{};
            tactical::ProjectileProfileKind kind = tactical::ProjectileProfileKind::ordinary;
            if (const auto before = live.snapshot_at(event.tick)) {
                if (const auto hit = live::hit_projectile(before->projectiles(), event)) {
                    for (const auto& projectile : before->projectiles()) {
                        // WRB-08: hit audio follows the original projectile, including ability and barrage overrides.
                        if (projectile.id == *hit && projectile.profile_key) {
                            shooter_type = projectile.profile_key->type;
                            weapon_slot = projectile.profile_key->weapon;
                            kind = projectile.profile_key->kind;
                            holder_type = projectile.profile_key->holder;
                            break;
                        }
                        // WCB-01: spawned real bombs retain their own object terminal cue.
                        if (projectile.id == *hit) {
                            for (const auto& spawn : before->ability_spawns()) {
                                if (spawn.id == *hit && spawn.kind == tactical::AbilityKind::cluster_bomb) {
                                    shooter_type = spawn.type;
                                    weapon_slot = tactical::object_weapon;
                                    break;
                                }
                            }
                            break;
                        }
                    }
                }
            }
            const auto type = types_.find(shooter_type);
            if (type == types_.end()) {
                ++results_["hit"]["unknown_shooter"];
                continue;
            }
            const auto* sound = audio::detonation_sound(type->second, kind, holder_type, weapon_slot,
                (event.outcome & tactical::hit_outcome_armor_reduced) != 0U);
            play(sound, vec(event.aim), false, "hit");
        }
        for (const tactical::AsteroidImpact& impact : record.asteroid_impacts) {
            const auto seen = last_seen_.find(impact.target);
            if (seen == last_seen_.end()) continue;
            if (const auto type = types_.find(seen->second.type); type != types_.end()) {
                play(type->second.asteroid_damage, audio::Vec3{seen->second.position[0], seen->second.position[1], seen->second.position[2]}, false, "asteroid");
            }
        }
        for (const auto& loss : record.hardpoint_losses) {
            const auto type = types_.find(loss.type);
            if (type == types_.end()) continue;
            const auto& sounds = type->second;
            play(audio::hardpoint_loss_cue(loss.owner == local, loss.weapon, loss.weapons_remaining,
                loss.hardpoint, loss.standing, sounds.hardpoint_types, sounds.hardpoint_loss,
                sounds.all_weapons_lost), std::nullopt, false, "hardpoint_lost");
        }
        for (const tactical::Event& event : record.events) {
            if (present_tsw_event(live, record, event)) continue;
            if (event.kind == tactical::EventKind::overwhelming_odds) {
                // SND-65: only the player concerned hears it, never an ally, the enemy or a spectator.
                if (event.player == local && !live.view_only() && victory_near_)
                    play(victory_near_, std::nullopt, false, "victory_near");
                continue;
            }
            if (event.kind == tactical::EventKind::special_weapon_fired || event.kind == tactical::EventKind::special_weapon_ready) {
                const auto snapshot = live.snapshot_at(record.tick);
                const auto* source = snapshot ? space::find_instance(*snapshot, event.unit) : nullptr;
                if (!source) continue;
                const auto type = types_.find(source->type_id);
                const bool ready = event.kind == tactical::EventKind::special_weapon_ready;
                const bool friendly = live.is_ally_of_local(event.player);
                if (!ready && type != types_.end()) {
                    const auto fire = type->second.fire.find(tactical::object_weapon);
                    if (fire != type->second.fire.end()) play(fire->second,
                        vec(sim::math::Vec3{source->fixed_transform.rows[0][3], source->fixed_transform.rows[1][3], source->fixed_transform.rows[2][3]}),
                        false, "special_weapon_pulse");
                }
                if (!ready && event.special_pulse != 0) continue;
                const auto& indexed = special_speech_[(friendly ? 0U : 2U) + (ready ? 0U : 1U)];
                const auto action = source->planetary_weapon ? source->planetary_weapon->target_action : 0U;
                const audio::SfxEvent* cue = action < indexed.size() ? indexed[static_cast<std::size_t>(action)] : nullptr;
                if (ready && friendly && type != types_.end() && type->second.special_ready) cue = type->second.special_ready;
                play(cue, std::nullopt, false, ready ? "special_weapon_ready" : "special_weapon_firing");
                continue;
            }
            if (event.kind == tactical::EventKind::station_replaced) {
                // WPR-52 / EUS-25: relationship to local selects the line;
                // the upgraded station owner's faction supplies it. Neutral is silent.
                if (!live.battle_participant(event.player)) continue;
                const std::string owner_faction = live.player_faction(event.player);
                const auto faction = catalog_->resolve(owner_faction, data::Category::faction);
                if (faction) {
                    const auto field = event.player == live.local_player() ? "SFXEvent_Starbase_Upgraded"
                        : live.is_ally_of_local(event.player) ? "SFXEvent_Starbase_Ally_Upgraded" : "SFXEvent_Starbase_Enemy_Upgraded";
                    play(this->event(tag(faction.value(), field), owner_faction), std::nullopt, false, "station_upgraded");
                }
                continue;
            }
            if (present_pad_event(live, event, local)) continue;
            if (event.kind == tactical::EventKind::spin_away_started) continue;
            if (event.kind != tactical::EventKind::unit_destroyed && event.kind != tactical::EventKind::hardpoint_destroyed
                && event.kind != tactical::EventKind::spin_away_ended) {
                continue;
            }
            if (event.kind == tactical::EventKind::spin_away_ended) {
                // SP-08/BA-16: remove attached sound even after the copy leaves the visible cache.
                events_.detach(event.unit, event_backend());
            }
            const auto seen = last_seen_.find(event.unit);
            if (seen == last_seen_.end()) continue;
            const auto type = types_.find(seen->second.type);
            if (type == types_.end()) continue;
            const auto wreck_sound = [&]() -> const audio::SfxEvent* {
                const auto& sounds = type->second;
                if (sounds.death_clones.empty()) return sounds.death;
                const auto key = animation::wreck_effect_key(sounds.death_clones, sounds.name,
                    tactical::damage_kind_name(event.damage_kind), live.death_clone_draw(event.unit, record.tick));
                if (key == core::to_lower(sounds.name)) return sounds.death;
                const auto cue = wreck_start_cues_.find(key);
                return cue == wreck_start_cues_.end() ? nullptr : cue->second;
            };
            const auto hardpoint_death = [&](const std::uint32_t hardpoint, const char* reason) {
                if (hardpoint >= type->second.hardpoint_deaths.size()) return;
                const double yaw = seen->second.yaw_degrees * 3.14159265358979323846 / 180.0;
                const audio::Vec3 local_point = vec(type->second.hardpoint_points[hardpoint]);
                const audio::Vec3 world{
                    seen->second.position[0] + std::cos(yaw) * local_point[0] - std::sin(yaw) * local_point[1],
                    seen->second.position[1] + std::sin(yaw) * local_point[0] + std::cos(yaw) * local_point[1],
                    seen->second.position[2] + local_point[2]};
                play(type->second.hardpoint_deaths[hardpoint], world, false, reason);
            };
            if (event.kind == tactical::EventKind::unit_destroyed) {
                // WCC-71 (BP-37): the kill destroys the hardpoints still standing first; each
                // plays its own death sound (BA-17). One already destroyed explodes again silently.
                const auto before = record.tick > 0 ? live.snapshot_at(record.tick - 1) : nullptr;
                for (const space::SelfDestructHardpoint& hardpoint :
                     space::self_destruct_hardpoints(before.get(), event.unit, record.events)) {
                    if (hardpoint.standing) hardpoint_death(hardpoint.hardpoint, "hardpoint_self_destruct");
                }
                // SP-03: a spin replaces the ordinary death cue; SP-08 plays that at the end.
                const bool spins = std::any_of(record.events.begin(), record.events.end(), [&event](const auto& other) {
                    return other.kind == tactical::EventKind::spin_away_started && other.unit == event.unit;
                });
                if (spins) {
                    play(audio::unit_death_sound(type->second, spins), seen->second.position, false, "spin_death",
                         sim::invalid_entity_id, event.unit);
                    continue;
                }
                play(wreck_sound(), seen->second.position, false, "death");
                seen_deaths_[event.unit] = record.tick;
                last_seen_.erase_slot(seen);
                continue;
            }
            if (event.kind == tactical::EventKind::spin_away_ended) {
                play(wreck_sound(), seen->second.position, false, "death");
                last_seen_.erase_slot(seen);
                continue;
            }
            hardpoint_death(event.hardpoint, "hardpoint");
        }
        audio::present_unit_losses(record.unit_losses, local, types_,
            [this](const audio::SfxEvent* cue, const std::optional<audio::Vec3> position,
                   const bool hidden, const char* reason) { play(cue, position, hidden, reason); });
    }
    for (const WreckEnd& end : live.wreck_ends_after(wreck_end_heard_)) {
        wreck_end_heard_ = end.sequence;
        const auto cue = wreck_end_cues_.find(core::to_lower(end.type));
        if (cue != wreck_end_cues_.end())
            play(cue->second, audio::Vec3{end.position[0], end.position[1], end.position[2]}, false, "wreck_end");
    }
}

void BattleAudio::frame(const LiveSessionView& live, std::vector<BattleInput::Acknowledgement> acknowledgements,
                        std::vector<LiveSessionView::AbilityClick> ability_clicks, const FixedCamera& camera, const double delta,
                        std::vector<LiveSessionView::ReinforcementFeedback> reinforcement_feedback,
                        std::vector<BattleEffects::TerminalSound> terminal_sounds) {
    if (!frame_before_combat(live, std::move(acknowledgements), std::move(ability_clicks), camera, delta,
            std::move(reinforcement_feedback))) return;
    frame_combat(live, std::move(terminal_sounds));
}

// N1: everything of frame() up to and including present_reached_audio; none of it reads the effects' terminal sounds.
bool BattleAudio::frame_before_combat(const LiveSessionView& live, std::vector<BattleInput::Acknowledgement> acknowledgements,
                        std::vector<LiveSessionView::AbilityClick> ability_clicks, const FixedCamera& camera, const double delta,
                        std::vector<LiveSessionView::ReinforcementFeedback> reinforcement_feedback) {
    if (released_) return false;
    lap_.restart();
    struct TraceTail final {
        BattleAudio& audio;
        std::uint64_t starts;
        const sim::tactical::TacticalSnapshot* latest;
        bool armed{true}; // the combat half takes the trace tail over when it is owed
        ~TraceTail() { if (armed) audio.trace_tail(starts, latest); }
    } tail{*this, spatial_starts_ + two_d_starts_, live.battle_frame().latest.get()};
    const bool recovery_quiet = live.multiplayer() && lan_recovery_audio_suppressed(live.lan_view());
    ++frames_;
    presented_tick_ = live.battle_frame().presented_tick;
    commit_ready_audio(); // Ready buffers only; no file I/O or worker wait.
    if (live.battle_frame().latest) prefetch_audio(*live.battle_frame().latest, live);
    gui_dialog_ = live.time().paused(); // the viewer's pause banner is its modal dialog
    event_delta_ms_ = std::max(0.0, delta) * 1000.0;
    clock_ += delta;
    lap(audio_trace::Lap::head);
    if (!recovery_quiet) update_pause(live.time().paused(), delta);
    lap(audio_trace::Lap::pause);
    for (auto& warning : radar_warnings_) warning.age += std::max(0.0, delta);
    std::erase_if(radar_warnings_, [](const auto& warning) { return warning.age >= 4.0; });
    const LiveSessionView::BattleFrame& battle = live.battle_frame();
    const bool held_for_begin = live.phase() == LiveSessionView::Phase::loading || live.phase() == LiveSessionView::Phase::ready;
    present_outcome_cues(live, battle, recovery_quiet, held_for_begin);
    lap(audio_trace::Lap::outcome);
    if (recovery_quiet) return false; // Only the outcome and summary cues above bypass recovery silence.
    presented_tick_ = battle.presented_tick;
    update_listener(live, camera);
    if (options_.land && held_for_begin) reinforcement_feedback.clear();
    for (const auto& cue : reinforcement_feedback) {
        const auto index = static_cast<std::size_t>(cue.kind);
        const audio::SfxEvent* sound = reinforcement_sounds_[index];
        if (cue.kind == LiveSessionView::ReinforcementFeedback::Kind::enroute) {
            const auto type = types_.find(cue.type);
            if (type != types_.end() && type->second.fleet_move) sound = type->second.fleet_move;
        }
        constexpr std::array reasons{"reinforcement_pane", "reinforcement_placement", "reinforcement_enroute", "reinforcement_cancelled"};
        play(sound, std::nullopt, false, reasons[index]);
    }
    update_music(delta);
    lap(audio_trace::Lap::music);
    update_voice_gain();
    meter_buses();
    lap(audio_trace::Lap::meter);
    // BLD-17: retail runs no logical frame before Begin, and everything the battle sounds (music, ambient and engine
    // loops, unit voices, the speech queue) is requested from one. The listener and voice service above stay on so the
    // loading-complete hint (BLD-11) still sounds; nothing of the battle starts until the click.
    // The acknowledgements and ability clicks of these frames are dropped with it (no unit answers before Begin); the
    // terminal sounds are not, the effects keep them for the combat half.
    if (held_for_begin) {
        ++begin_held_frames_;
        if (battle.latest) held_latest_tick_ = std::max(held_latest_tick_, battle.latest->completed_tick());
        return false;
    }
    if (!battle.latest) { update_speech(live.time().paused()); lap(audio_trace::Lap::speech); return false; }
    const tactical::PlayerId local = live.local_player();

    remember_visible_units(live, battle);
    if (options_.land) present_land_ambient(live, delta);
    lap(audio_trace::Lap::remember);
    // BA-53/54: the confirmation precedes spawn playback, so the active-event guard avoids doubling it.
    for (const auto& click : ability_clicks) target_ability(click, live);
    lap(audio_trace::Lap::ability_click);
    cinematic_focus(live);
    if (options_.land) {
        present_land_reached(live, battle, local);
        present_land_garrison(live, battle, local);
        present_land_music(live, battle, local);
    } else present_reached_audio(live, battle, local);
    present_garrison_ready(live, battle);
    split_acknowledgements_ = std::move(acknowledgements);
    split_ability_clicks_ = std::move(ability_clicks);
    split_trace_starts_ = tail.starts;
    split_trace_latest_ = tail.latest;
    tail.armed = false;
    return true;
}

// N1: the rest of frame(): the combat sounds with the effects' terminal sounds, the unit responses, the ability voices, speech.
void BattleAudio::frame_combat(const LiveSessionView& live, std::vector<BattleEffects::TerminalSound> terminal_sounds) {
    struct TraceTail final {
        BattleAudio& audio;
        std::uint64_t starts;
        const sim::tactical::TacticalSnapshot* latest;
        ~TraceTail() { audio.trace_tail(starts, latest); }
    } tail{*this, split_trace_starts_, split_trace_latest_};
    const auto acknowledgements = std::move(split_acknowledgements_);
    auto ability_clicks = std::move(split_ability_clicks_);
    split_acknowledgements_.clear();
    split_ability_clicks_.clear();
    // The first half ended in the frame's own time; the laps of this half start now.
    lap_.restart();
    const LiveSessionView::BattleFrame& battle = live.battle_frame();
    const tactical::PlayerId local = live.local_player();
    if (options_.land) {
        present_land_events(live, battle, local);
        present_land_sfx(live, terminal_sounds);
    } else present_combat_audio(live, battle, local, terminal_sounds);
    lap(audio_trace::Lap::combat);
    // BA-20 to BA-22: the unit responses to this frame's gestures.
    for (const BattleInput::Acknowledgement& acknowledgement : acknowledgements) respond(acknowledgement, live);
    lap(audio_trace::Lap::respond);
    // BA-52: the unit voices of this frame's ability presses.
    for (auto& click : ability_clicks) {
        if (options_.land) click.units = land_speakers(live, click.units, silent_sources_);
        voice_ability(click, live);
    }
    update_speech(live.time().paused());
    lap(audio_trace::Lap::speech);
}

void BattleAudio::trace_frames(const bool on) {
    trace_ = on;
    trace_laps_.fill(0.0);
    trace_counts_.fill(0U);
    trace_play_ms_ = 0.0;
    lap_ = SumLapTimer(on ? trace_laps_.data() : nullptr);
}

void BattleAudio::trace_tail(const std::uint64_t starts_before, const sim::tactical::TacticalSnapshot* latest) {
    if (!trace_) return;
    const auto at = [this](const audio_trace::Count which) -> std::uint64_t& { return trace_counts_[static_cast<std::size_t>(which)]; };
    at(audio_trace::Count::voices_started) = spatial_starts_ + two_d_starts_ - starts_before;
    at(audio_trace::Count::voices_live) = static_cast<std::uint64_t>(std::count_if(voice_states_.begin(), voice_states_.end(),
        [](const VoiceState& state) { return state.started; }));
    at(audio_trace::Count::last_seen_size) = last_seen_.size();
    at(audio_trace::Count::entity_types_size) = entity_types_.size();
    at(audio_trace::Count::owners_size) = owners_.size();
    at(audio_trace::Count::ambient_timers) = ambient_timers_.size();
    at(audio_trace::Count::engine_states) = engine_states_.size();
    at(audio_trace::Count::snapshot_units) = latest ? latest->instances().size() : 0U;
}

BattleAudio::PressureSecond& BattleAudio::pressure_second() {
    const auto second = static_cast<std::uint64_t>(std::max(0.0, clock_));
    constexpr std::size_t row_limit = 36000; // ten hours; later seconds fold into the last row
    while (pressure_seconds_.size() <= second && pressure_seconds_.size() < row_limit) {
        pressure_seconds_.push_back({});
        pressure_seconds_.back().second = pressure_seconds_.size() - 1;
    }
    return pressure_seconds_.back();
}

BattleAudio::PressureEvent& BattleAudio::pressure_event(const audio::SfxEvent& event) {
    auto& row = pressure_events_[event.name];
    row.priority = event.priority;
    return row;
}

// A voice that stops while its one-shot sample still has time left was cut: stolen by a newer sound, or stopped by a
// rule (the object died, a chain ended). Loops end by design and are not counted.
void BattleAudio::note_pressure_cut(const std::size_t voice, const bool stolen, const audio::SfxEvent* const by) {
    const VoiceState& state = voice_states_[voice];
    if (!state.started || !state.event || state.duration <= 0.0) return;
    const double remaining = state.duration - (clock_ - state.started_at);
    if (remaining <= 0.1) return;
    auto& row = pressure_event(*state.event);
    row.cut_remaining_seconds += remaining;
    const double age = clock_ - state.started_at;
    ++row.cut_age[age < 0.05 ? 0 : age < 0.2 ? 1 : age < 0.5 ? 2 : 3];
    if (stolen && by == state.event) ++row.replaced_same_event;
    auto& second = pressure_second();
    ++second.cut_early;
    if (stolen) ++row.stolen_from;
    else { ++row.stopped_early; ++second.stopped_early; }
}

void BattleAudio::end_voice(const std::size_t voice) {
    VoiceState& state = voice_states_[voice];
    if (state.started) {
        const std::uint64_t lived = frames_ - state.frame;
        ++lifetimes_[lived < 2 ? "0-1" : lived < 4 ? "2-3" : lived < 10 ? "4-9" : lived < 30 ? "10-29" : "30+"];
    }
    state = {};
}

} // namespace eawr::presentation::godot_backend
