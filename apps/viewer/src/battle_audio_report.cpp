#include "eawr/core/json_text.hpp"
#include "eawr/core/load_profile.hpp"
#include "battle_audio.hpp"
#include "audio_buses.hpp"
#include "audio_output.hpp"

#include "eawr/presentation/audio/voice_gain.hpp"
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
#include <sstream>
#include <utility>

#include "battle_audio_internal.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace battle_audio_detail;

namespace {

[[nodiscard]] std::string json(const std::string_view text) {
    return eawr::core::json_quote_space_controls(text);
}
} // namespace

void BattleAudio::Spread::add(const double value) {
    low = count == 0 ? value : std::min(low, value);
    high = count == 0 ? value : std::max(high, value);
    sum += value;
    ++count;
}

void BattleAudio::update_voice_gain() {
    const double dt = voice_gain_started_ ? std::max(0.0, clock_ - voice_gain_clock_) : 0.0;
    voice_gain_started_ = true;
    voice_gain_clock_ = clock_;
    std::size_t live = 0;
    for (std::size_t voice = 0; voice < voice_states_.size() && voices_.in_3d_pool(voice); ++voice) live += voice_states_[voice].started ? 1U : 0U;
    voice_gain_db_ = audio::voice_gain::smooth_db(voice_gain_db_, audio::voice_gain::target_db(static_cast<double>(live)), dt);
    audio_buses::set_voice_gain_db(voice_gain_db_);
}

void BattleAudio::meter_buses() {
    const godot::AudioServer* server = godot::AudioServer::get_singleton();
    for (BusLevel& bus : buses_) {
        if (bus.index < 0 || bus.index >= server->get_bus_count()) continue;
        if (bus.capture.is_valid()) {
            const std::int32_t available = bus.capture->get_frames_available();
            if (available > 0) {
                const godot::PackedVector2Array frames = bus.capture->get_buffer(available);
                const godot::Vector2* data = frames.ptr();
                for (std::int64_t index = 0; index < frames.size(); ++index) {
                    bus.energy += static_cast<double>(data[index].x) * data[index].x
                                  + static_cast<double>(data[index].y) * data[index].y;
                }
                bus.samples += static_cast<std::uint64_t>(frames.size());
                tally(audio_trace::Count::meter_frames, static_cast<std::uint64_t>(frames.size()));
            }
        }
        const double peak_db = std::max(server->get_bus_peak_volume_left_db(bus.index, 0),
                                        server->get_bus_peak_volume_right_db(bus.index, 0));
        if (peak_db <= -60.0) continue;
        const double peak = std::pow(10.0, peak_db / 20.0);
        ++bus.frames;
        bus.power += peak * peak;
        bus.peak = std::max(bus.peak, peak);
        if (peak_db >= -0.1) ++bus.clipped;
    }
}

void BattleAudio::write_report(std::ostream& output) const {
    const auto counts = [&output](const char* name, const std::map<std::string, std::uint64_t>& values) {
        output << ", \"" << name << "\": {";
        bool first = true;
        for (const auto& [key, count] : values) {
            output << (first ? "" : ", ") << json(key) << ": " << count;
            first = false;
        }
        output << "}";
    };
    const auto strings = [&output](const char* name, const auto& values) {
        output << ", \"" << name << "\": [";
        bool first = true;
        for (const auto& value : values) {
            output << (first ? "" : ", ") << json(value);
            first = false;
        }
        output << "]";
    };
    output << "  \"battle_audio\": {\"muted\": " << (options_.muted ? "true" : "false") << ", \"frames\": " << frames_
           << ", \"sfx_events\": " << registry_.size();
    if (options_.land) {
        output << ", \"listener_current\": " << (listener_current_ ? "true" : "false")
               << ", \"music_environment\": " << json(music_environment_);
    }
    output << (options_.land ? ", \"land_3d\": " : ", \"space_3d\": ") << "{\"saturation_factor\": "
           << space_.saturation_factor << ", \"rolloff_factor\": " << space_.rolloff_factor << ", \"listener_z\": "
           << space_.listener_z << ", \"available\": " << (spatial_audio_available_ ? "true" : "false")
           << ", \"spatial_starts\": " << spatial_starts_ << ", \"two_d_starts\": " << two_d_starts_
           << ", \"max_distance\": " << space_.max_distance << "}, \"listener\": "
           << json(listener_text_) << ", \"voices_3d\": " << voices_.pool_3d() << ", \"max_voices\": " << max_voices_
           << ", \"stolen\": " << stolen_ << ", \"attacks\": " << attacks_
           << ", \"attached_moves\": " << attached_moves_;
    output << ", \"lifecycle\": {\"retained\": " << events_.size()
           << ", \"completed_loops\": " << events_.completed_loops() << "}";
    output << ", \"pause\": {\"active\": " << (paused_ ? "true" : "false")
           << ", \"transitions\": " << pause_transitions_ << ", \"voice_frames\": " << paused_voice_frames_
           << ", \"spatial\": " << pause_3d_ << ", \"loops_2d\": " << pause_2d_loops_
           << ", \"speech\": " << pause_speech_ << ", \"speech_frames\": " << paused_speech_frames_
           << ", \"position_drift\": " << pause_position_drift_ << "}";
    output << ", \"allocations\": {";
    bool allocation_first = true;
    for (const auto& [reason, row] : allocations_) {
        output << (allocation_first ? "" : ", ") << json(reason) << ": {\"requested\": " << row.requested
               << ", \"admitted\": " << row.admitted << ", \"allocated\": " << row.allocated
               << ", \"refused\": " << row.refused << ", \"stolen\": " << row.stolen
               << ", \"samples_requested\": " << row.samples_requested << ", \"samples_failed\": " << row.samples_failed
               << ", \"audible\": " << row.audible << "}";
        allocation_first = false;
    }
    output << "}";
    // #8667: the voice pool's pressure, one row per second of battle and one per sound event.
    output << ", \"voice_pressure\": {\"pool_3d\": " << voices_.pool_3d() << ", \"pool_2d\": " << audio::Voices::voices_2d
           << ", \"soft_cuts\": " << soft_cuts_ << ", \"hard_cuts\": " << hard_cuts_ << ", \"soft_cut_exhausted\": " << soft_cut_exhausted_
           << ", \"soft_cut_seconds\": " << soft_cut_seconds
           << ", \"seconds\": [";
    for (std::size_t index = 0; index < pressure_seconds_.size(); ++index) {
        const auto& row = pressure_seconds_[index];
        output << (index ? ", " : "") << "[" << row.second << ", " << row.requested << ", " << row.admitted << ", " << row.started
               << ", " << row.stolen << ", " << row.refused_no_voice << ", " << row.refused_instance_limit << ", " << row.cut_early
               << ", " << row.stopped_early << ", " << row.peak_3d << ", " << row.peak_2d << "]";
    }
    output << "], \"seconds_columns\": [\"second\", \"requested\", \"admitted\", \"started\", \"stolen\", \"refused_no_voice\", "
           << "\"refused_instance_limit\", \"cut_early\", \"stopped_early\", \"peak_3d\", \"peak_2d\"], \"events\": {";
    bool pressure_first = true;
    for (const auto& [name, row] : pressure_events_) {
        output << (pressure_first ? "" : ", ") << json(name) << ": {\"priority\": " << row.priority << ", \"requested\": " << row.requested
               << ", \"admitted\": " << row.admitted << ", \"started\": " << row.started
               << ", \"refused_no_voice\": " << row.refused_no_voice << ", \"refused_instance_limit\": " << row.refused_instance_limit
               << ", \"stole\": " << row.stole << ", \"stolen_from\": " << row.stolen_from << ", \"stopped_early\": " << row.stopped_early
               << ", \"cut_remaining_seconds\": " << row.cut_remaining_seconds << ", \"replaced_same_event\": " << row.replaced_same_event
               << ", \"cut_age\": [" << row.cut_age[0] << ", " << row.cut_age[1] << ", " << row.cut_age[2] << ", " << row.cut_age[3]
               << "], \"admission_refused\": {";
        bool refused_first = true;
        for (const auto& [result, count] : row.admission_refused) {
            output << (refused_first ? "" : ", ") << json(result) << ": " << count;
            refused_first = false;
        }
        output << "}}";
        pressure_first = false;
    }
    output << "}}";
    std::uint64_t cinematic_focus_active = 0;
    for (const auto& [handle, state] : event_states_)
        if (state.reason == "engine_cinematic_focus" && events_.active(handle)) ++cinematic_focus_active;
    output << ", \"engines\": {\"idle_speed\": " << engine_idle_speed_
           << ", \"visits\": " << engine_visits_ << ", \"sources\": " << engine_states_.size() + land_loops_.size()
           << ", \"peak_sources\": " << engine_peak_ << ", \"transitions\": " << engine_transitions_
           << ", \"stops\": " << engine_stops_ << ", \"retired\": " << engine_retired_
           << ", \"hidden_updates\": " << engine_hidden_updates_ << ", \"fade_updates\": " << engine_fade_updates_
           << ", \"cinematic_focus_active\": " << cinematic_focus_active
           << ", \"detached\": " << engine_detached_
           << ", \"turret_sources\": " << turret_states_.size() << ", \"turret_transitions\": " << turret_transitions_ << "}";
    output << ", \"animation_sounds\": {\"rows\": " << animation_sfx_.size() << ", \"cues\": " << animation_cues_.size()
           << ", \"surface_cues\": " << surface_cues_.size() << ", \"played\": " << animation_sounds_played_ << ", \"clips\": {";
    for (auto item = animation_clips_played_.begin(); item != animation_clips_played_.end(); ++item)
        output << (item == animation_clips_played_.begin() ? "" : ", ") << json(item->first) << ": " << item->second;
    output << "}}";
    output << ", \"self_destruct_sound_stops\": " << self_destruct_sound_stops_;
    output << ", \"ambient\": {\"visits\": " << ambient_visits_
           << ", \"initialized\": " << ambient_initialized_ << ", \"retired\": " << ambient_retired_
           << ", \"timers\": " << ambient_timers_.size() << ", \"peak_timers\": " << ambient_peak_
           << ", \"due\": " << ambient_due_ << ", \"stationary\": " << ambient_stationary_
           << ", \"follower_skips\": " << ambient_follower_skips_
           << ", \"attached_updates\": " << ambient_attached_updates_
           << ", \"hidden_updates\": " << ambient_hidden_updates_ << ", \"detached\": " << ambient_detached_
           << ", \"rows\": [";
    bool ambient_first = true;
    for (const auto& row : ambient_rows_) {
        if (options_.land && row.hidden) continue;
        output << (ambient_first ? "" : ", ") << "{\"tick\": " << row.tick << ", \"unit\": " << row.unit
               << ", \"moving\": " << (row.moving ? "true" : "false")
               << ", \"hidden\": " << (row.hidden ? "true" : "false") << "}";
        ambient_first = false;
    }
    output << "]}";
    output << ", \"announcements\": {\"standalone_intro\": false, \"skirmish_hero_respawn\": false"
           << ", \"enemy_sighted\": " << (sightings_.enemy_seen() ? "true" : "false")
           << ", \"speech_queued\": " << speech_queued_ << ", \"speech_pending\": " << speech_queue_.size()
           << ", \"speech_completed\": " << speech_completed_ << ", \"speech_failed\": " << speech_failed_
           << ", \"speech_overflow\": " << speech_overflow_ << ", \"speech_active\": " << (speech_stream_.active() ? "true" : "false")
           << ", \"ducked_starts\": " << ducked_starts_ << ", \"ducked_updates\": " << ducked_updates_
           << ", \"attract_silent\": " << (options_.attract_silent ? "true" : "false")
           << ", \"attract_refused\": " << attract_refused_
           << ", \"begin_held_frames\": " << begin_held_frames_
           << ", \"began_while_waiting\": " << (began_while_waiting_ ? "true" : "false")
           << ", \"held_ticks_skipped\": " << held_ticks_skipped_
           << ", \"voice_starts\": " << speech_class_starts_ << "}";
    counts("requested", requested_);
    output << ", \"base_warning\": {\"delay_frames\": " << base_warning_delay_frames_
           << ", \"countdown\": " << base_warning_countdown_ << ", \"radar_active\": " << radar_warnings_.size() << ", \"rows\": [";
    for (std::size_t index = 0; index < base_warning_rows_.size(); ++index) {
        const auto& row = base_warning_rows_[index];
        output << (index ? ", " : "") << "{\"tick\": " << row.tick << ", \"target\": " << row.target
               << ", \"radar\": " << (row.radar ? "true" : "false") << "}";
    }
    output << "]}";
    output << ", \"results\": {";
    bool first = true;
    for (const auto& [reason, values] : results_) {
        output << (first ? "" : ", ") << json(reason) << ": {";
        bool inner = true;
        for (const auto& [result, count] : values) {
            output << (inner ? "" : ", ") << json(result) << ": " << count;
            inner = false;
        }
        output << "}";
        first = false;
    }
    output << "}";
    counts("played_samples", played_samples_);
    output << ", \"samples_loaded_during_play\": " << runtime_sample_loads_
           << ",\n    \"preloaded_samples\": [";
    std::size_t preloaded_index = 0;
    for (const auto& name : preloaded_samples_) output << (preloaded_index++ ? ", " : "") << json(name);
    output << "]";
    output << ", \"script_sound_queue_drops\": " << script_sound_drops_;
    output << ", \"synchronous_runtime_loads\": " << synchronous_runtime_loads_;
    std::vector<double> publish_ms, runtime_publish_ms;
    for (const auto& row : audio_load_rows_) {
        publish_ms.push_back(row.commit_ms);
        if (row.runtime) runtime_publish_ms.push_back(row.commit_ms);
    }
    std::sort(publish_ms.begin(), publish_ms.end());
    std::sort(runtime_publish_ms.begin(), runtime_publish_ms.end());
    const auto median = [](const std::vector<double>& values) {
        if (values.empty()) return 0.0;
        const auto middle = values.size() / 2;
        return values.size() % 2 ? values[middle] : (values[middle - 1] + values[middle]) / 2.0;
    };
    const auto quantile = [](std::vector<double> values, const double at) {
        if (values.empty()) return 0.0;
        std::sort(values.begin(), values.end());
        return values[static_cast<std::size_t>(at * static_cast<double>(values.size() - 1))];
    };
    output << ", \"audio_preparation\": {\"preload_enabled\": " << (options_.preload ? "true" : "false")
           << ", \"wall_ms\": " << audio_prepare_wall_ms_
           << ", \"workers\": " << audio_worker_count_
           << ", \"main_publish_ms\": " << audio_publish_ms_
           << ", \"main_blocked_ms\": " << audio_blocked_ms_
           << ", \"deferred_runtime_requests\": " << deferred_audio_requests_
           << ", \"queue_retries\": " << audio_queue_retries_
           << ", \"pending\": " << pending_audio_.size()
           << ", \"demand\": " << (demand() ? "true" : "false")
           << ", \"prefetch_requests\": " << prefetch_requests_
           << ", \"misses\": " << miss_delays_ms_.size() + miss_since_.size()
           << ", \"miss_delay_p50_ms\": " << quantile(miss_delays_ms_, 0.5)
           << ", \"miss_delay_p95_ms\": " << quantile(miss_delays_ms_, 0.95)
           << ", \"miss_delay_max_ms\": " << quantile(miss_delays_ms_, 1.0)
           << ", \"miss_files\": [" << [&] {
                  std::ostringstream list;
                  for (std::size_t at = 0; at < miss_rows_.size(); ++at)
                      list << (at ? ", " : "") << "{\"file\": " << core::json_quote(miss_rows_[at].file) << ", \"delay_ms\": "
                           << miss_rows_[at].delay_ms << ", \"asked_ahead\": " << (miss_rows_[at].prefetched ? "true" : "false") << "}";
                  return list.str();
              }() << "]"
           << ", \"runtime_pcm_bytes\": " << sample_bytes_
           << ", \"runtime_pcm_bytes_peak\": " << sample_bytes_peak_
           << ", \"evictions\": " << sample_evictions_
           << ", \"publish_p50_ms\": " << median(publish_ms)
           << ", \"publish_max_ms\": " << (publish_ms.empty() ? 0.0 : publish_ms.back())
           << ", \"runtime_publish_p50_ms\": " << median(runtime_publish_ms)
           << ", \"runtime_publish_max_ms\": " << (runtime_publish_ms.empty() ? 0.0 : runtime_publish_ms.back())
           << ", \"timing_policy\": \"open/WAV decode are worker elapsed times that may overlap; commit includes main resource creation and MP3 metadata; PCM bytes apply to WAV only; runtime publication is one file per frame, or half a millisecond of them with demand loading\"}"
           << ", \"audio_loads\": [";
    bool first_load = true;
    for (const auto& row : audio_load_rows_) {
        const auto* kind = row.key.first == LoadKind::sfx ? "sfx" : row.key.first == LoadKind::speech ? "speech" : "music";
        output << (first_load ? "" : ", ") << "{\"kind\": " << json(kind) << ", \"file\": " << json(row.key.second)
               << ", \"runtime\": " << (row.runtime ? "true" : "false")
               << ", \"first_touch\": true, \"reader_thread\": " << json(row.reader_thread)
               << ", \"reader_on_main\": " << (row.reader_on_main ? "true" : "false")
               << ", \"requested_frame\": " << row.requested_frame << ", \"committed_frame\": " << row.committed_frame
               << ", \"requested_tick\": " << row.requested_tick << ", \"committed_tick\": " << row.committed_tick
               << ", \"encoded_bytes\": " << row.encoded_bytes << ", \"pcm_bytes\": " << row.pcm_bytes
               << ", \"open_ms\": " << row.open_ms << ", \"decode_ms\": " << row.decode_ms
               << ", \"commit_ms\": " << row.commit_ms << ", \"cause\": " << json(row.cause) << "}";
        first_load = false;
    }
    output << "]";

    // #1708: totals per cause, so a mod run shows at a glance how many sounds never played.
    {
        const auto totals = audio::sample_diagnostics(samples_, missing_samples_,
            [](const Sample& sample) { return sample.stream.is_valid(); });
        output << ", \"sample_diagnostics\": {\"sfx_requested\": " << totals.sfx_requested
               << ", \"sfx_resolved\": " << totals.sfx_resolved
               << ", \"files_missing_total\": " << totals.files_missing_total
               << ", \"files_undecodable_total\": " << totals.files_undecodable_total
               << ", \"files_missing\": {";
        bool first_cause = true;
        for (const auto& [cause, count] : totals.files_missing) {
            output << (first_cause ? "" : ", ") << json(cause) << ": " << count;
            first_cause = false;
        }
        output << "}, \"files_undecodable\": {";
        first_cause = true;
        for (const auto& [cause, count] : totals.files_undecodable) {
            output << (first_cause ? "" : ", ") << json(cause) << ": " << count;
            first_cause = false;
        }
        output << "}}";
    }
    output << ", \"missing_samples\": {";
    first = true;
    for (const auto& [name, cause] : missing_samples_) {
        output << (first ? "" : ", ") << json(name) << ": " << json(cause);
        first = false;
    }
    output << "}";
    strings("missing_events", missing_events_);
    output << ", \"types\": {";
    first = true;
    for (const auto& [id, sounds] : types_) {
        static_cast<void>(id);
        const auto name = [](const audio::SfxEvent* sfx) { return json(sfx ? sfx->name : std::string{}); };
        output << (first ? "" : ", ") << json(sounds.name) << ": {\"death\": " << name(sounds.death)
               << ", \"spin_death\": " << name(sounds.spin_death)
               << ", \"ambient_moving\": " << name(sounds.ambient_moving)
               << ", \"engine_idle\": " << name(sounds.engine_idle)
               << ", \"engine_moving\": " << name(sounds.engine_moving)
               << ", \"fleet_move\": " << name(sounds.fleet_move)
               << ", \"ambient_min_delay_frames\": " << sounds.ambient_min_delay
               << ", \"ambient_max_delay_frames\": " << sounds.ambient_max_delay
               << ", \"select\": " << name(sounds.select) << ", \"move\": " << name(sounds.move)
               << ", \"attack\": " << name(sounds.attack) << ", \"fire\": {";
        bool inner = true;
        for (const auto& [slot, sfx] : sounds.fire) {
            output << (inner ? "" : ", ") << json(std::to_string(slot)) << ": " << name(sfx);
            inner = false;
        }
        output << "}, \"detonate\": {";
        inner = true;
        for (const auto& [slot, sfx] : sounds.detonate) {
            output << (inner ? "" : ", ") << json(std::to_string(slot)) << ": " << name(sfx);
            inner = false;
        }
        output << "}, \"hardpoint_deaths\": [";
        inner = true;
        for (const audio::SfxEvent* sfx : sounds.hardpoint_deaths) {
            output << (inner ? "" : ", ") << name(sfx);
            inner = false;
        }
        output << "], \"ability_voices\": {";
        inner = true;
        for (const auto& [kind, voice] : sounds.ability_voices) {
            output << (inner ? "" : ", ") << json(tactical::to_string(kind)) << ": [" << name(voice.activated) << ", "
                   << name(voice.deactivated) << "]";
            inner = false;
        }
        output << "}, \"ability_targets\": {";
        inner = true;
        for (const auto& [kind, cue] : sounds.ability_targets) {
            output << (inner ? "" : ", ") << json(tactical::to_string(kind)) << ": " << name(cue);
            inner = false;
        }
        output << "}}";
        first = false;
    }
    output << "}";
    output << ", \"music_mode\": "
           << json(!music_ ? "none" : music_->mode() == audio::MusicDirector::Mode::battle ? "battle"
                   : music_->mode() == audio::MusicDirector::Mode::ambient ? "ambient"
                   : music_->mode() == audio::MusicDirector::Mode::victory ? "victory"
                   : music_->mode() == audio::MusicDirector::Mode::defeat ? "defeat"
                   : music_->mode() == audio::MusicDirector::Mode::superweapon ? "superweapon"
                   : music_->mode() == audio::MusicDirector::Mode::script ? "script" : "none");
    strings("music", music_log_);
    strings("music_streams", music_stream_log_);
    strings("script_audio", script_audio_log_);
    output << ", \"script_sounds_refused\": " << script_refused_;
    strings("responses", response_log_);
    strings("abilities", ability_log_);
    const auto starts = [&output](const char* name, const bool announcements, const std::vector<StartRow>& rows) {
        output << ", \"" << name << "\": [";
        bool first_row = true;
        for (const StartRow& row : rows) {
            const bool announcement = row.reason.starts_with("sighting_") || row.reason.starts_with("speech_");
            if (announcement != announcements) continue;
            output << (first_row ? "" : ", ") << "{\"reason\": " << json(row.reason) << ", \"event\": " << json(row.event)
                   << ", \"sample\": " << json(row.sample) << ", \"tick\": " << row.tick << ", \"volume\": " << row.volume
                   << ", \"pitch\": " << row.pitch << ", \"attached\": " << row.attached
                   << ", \"localized\": " << (row.localized ? "true" : "false")
                   << ", \"bus\": " << json(row.reason.starts_with("speech_") || row.localized ? "EAWR_Voice" : "EAWR_SFX")
                   << ", \"position\": ";
            if (row.position) output << "[" << (*row.position)[0] << ", " << (*row.position)[1] << ", " << (*row.position)[2] << "]";
            else output << "null";
            output << "}";
            first_row = false;
        }
        output << "]";
    };
    starts("ability_starts", false, start_rows_);
    starts("announcement_starts", true, start_rows_);
    if (land_sfx_through_) starts("land_sfx_starts", false, land_sfx_rows_);
    strings("problems", problems_);
    const auto spreads = [&output](const char* name, const std::map<std::string, Spread>& values) {
        output << ", \"" << name << "\": {";
        bool comma = false;
        for (const auto& [key, spread] : values) {
            output << (comma ? ", " : "") << json(key) << ": {\"count\": " << spread.count << ", \"min\": " << spread.low
                   << ", \"mean\": " << (spread.count == 0 ? 0.0 : spread.sum / static_cast<double>(spread.count))
                   << ", \"max\": " << spread.high << "}";
            comma = true;
        }
        output << "}";
    };
    spreads("start_distance", start_distance_);
    spreads("start_gain_db", start_gain_db_);
    counts("voice_lifetimes_frames", lifetimes_);
    // #443: each bus's RMS over the whole run (its signal before its own slider; the mix's after
    // the channel sliders), and over the frames it carried sound the RMS of the per-frame peaks and
    // the loudest peak, in dBFS.
    output << ", \"levels\": {";
    first = true;
    for (const BusLevel& bus : buses_) {
        const double mean = bus.frames == 0 ? 0.0 : bus.power / static_cast<double>(bus.frames);
        const double rms = bus.samples == 0 ? 0.0 : std::sqrt(bus.energy / (2.0 * static_cast<double>(bus.samples)));
        output << (first ? "" : ", ") << json(bus.name) << ": {\"rms_db\": " << (rms <= 0.0 ? -120.0 : 20.0 * std::log10(rms))
               << ", \"frames\": " << bus.frames << ", \"peak_rms_db\": "
               << (bus.frames == 0 ? -120.0 : 10.0 * std::log10(mean)) << ", \"max_peak_db\": "
               << (bus.peak <= 0.0 ? -120.0 : 20.0 * std::log10(bus.peak)) << ", \"clipped_frames\": " << bus.clipped << "}";
        first = false;
    }
    output << "}";
    output << "},\n";
}

} // namespace eawr::presentation::godot_backend
