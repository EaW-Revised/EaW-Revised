#pragma once

#include "eawr/core/text.hpp"
#include "eawr/data/xml_fwd.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/presentation/audio/announcements.hpp"
#include "eawr/presentation/audio/galactic.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <godot_cpp/classes/audio_stream_player.hpp>
#include <godot_cpp/classes/audio_effect_panner.hpp>
#include <godot_cpp/classes/audio_stream_player3d.hpp>
#include <godot_cpp/classes/audio_listener3d.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <map>
#include <memory>
#include <ostream>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eawr::diagnostics { class GcMemory; }

namespace eawr::presentation::godot_backend {

// The same engine-free audio loaders/voice queue/fades as tactical audio.
// Callers deliver session notifications; this object never inspects a session.
class GalacticAudio final {
public:
    GalacticAudio(godot::Node3D& host, const vfs::Vfs& filesystem,
        const data::Catalog& catalog, std::string_view local_faction, bool muted);
    ~GalacticAudio();
    void ambient(bool forced = false);
    void battle_pending(bool land);
    // `cue_faction`: the faction whose own cue plays (WGP-204, galactic_cue_player); empty: the local faction's.
    void consume(const platform::LiveGalacticEvent&, std::uint32_t local_player, std::string_view cue_faction = {});
    void battle_load();
    void tactical();
    // WGP-107: the campaign end's first movie continuation stops active music and speech; no strategic music follows.
    void campaign_end_stop();
    // OPC-22: a script stops the music at once and no mode holds; speech goes on.
    void stop_music();
    void battle_summary(std::uint64_t conflict, bool visible, bool won);
    // DEV-43: true while the prompt's own battle-pending / battle-load music is the current music mode.
    [[nodiscard]] bool prompt_music() const noexcept {
        return director_.mode() == audio::GalacticMusicDirector::Mode::battle_pending
            || director_.mode() == audio::GalacticMusicDirector::Mode::battle_load;
    }
    // DEV-43: the pending prompt is gone and no battle or result stands behind it (Retreat at the prompt).
    void battle_prompt_closed();
    void sound(audio::GalacticSound cue, std::optional<audio::Vec3> position = std::nullopt);
    // WGEP-96/97: one type's production feedback; `type` is its object type name.
    void build(audio::GalacticBuildCue cue, std::string_view type, bool local_builder);
    // WGEP-95: a build front's remaining seconds changed from `previous` to `remaining`: the type's countdown speech request
    // (only a type with Build_Countdown_Timer and a Build_Speech_Countdowns prefix; stock authors no active countdown speech).
    void build_countdown(std::string_view type, float previous, float remaining);
    // WGEP-172: a finished build's authored Build_Music_Completed, whoever the builder is.
    void build_completed_music(std::string_view type);
    // WGCH-09/128: a direct corruption's authored success speech event, queued behind any speech in progress.
    // An empty name queues nothing; a name no speech event defines is a recorded problem.
    void corruption_success_speech(std::string_view event);
    // SND-69: a speech event of this name is queued or playing (an external hologram lasts that long).
    [[nodiscard]] bool contains_speech(std::string_view name) const {
        return speech_queue_.contains([name](const auto& event) { return core::iequals(event.name, name); });
    }
    // WST-108..110: follow the story's speech lines. A changed kill count stops every speech playing or queued here (story lines
    // and announcements alike, as the original's kill does); a line not seen before joins the end of the queue.
    void story_speech(const sim::galactic::story::SpeechQueue& queue);
    // WST-137: a mission page's DIALOG line. Every speech playing or queued stops, then this one starts.
    void page_speech(std::string_view event);
    // Stops every speech playing or queued. A stopped story line counts as finished (WST-109).
    void stop_speech();
    // How many speech events have run out or failed to start; one that was stopped does not count.
    [[nodiscard]] std::uint64_t speeches_ended() const noexcept { return speeches_ended_; }
    // The story lines that finished, could not start or have no speech event here since the last call, in queue order.
    [[nodiscard]] std::vector<std::uint64_t> take_finished_story_lines() { return std::exchange(finished_story_lines_, {}); }
    // An authored GUI SFX event by name (command-bar Click_SFX / Mouse_Over_SFX).
    void ui_sound(std::string_view name) { play_event(name); }
    // `bearer_seen`: whether the listener sees the unit that plays it; only a 3D event asks (WGCH-207).
    void ability_sound(std::string_view name, audio::Vec3 position, bool bearer_seen = true);
    void negative_feedback();
    void advisor_urgent();
    void advisor_message();
    // WGP-182: presenter seams; the caller owns rebuild/reveal admission,
    // including GFC-40 tutorial/cinematic suppression. Live publication: #2042.
    void objectives_rebuilt(const data::ui::CommandBarComponent& icon, bool announce) {
        if (announce) ui_sound(icon.text(data::ui::Field::click_sfx));
    }
    void teletype_revealed(const data::ui::CommandBarComponent& text) {
        ui_sound(text.text(data::ui::Field::mouse_over_sfx));
    }
    // WGP-181: an accepted local fleet move; member_types are the fleet's member type names.
    void fleet_move(std::span<const std::string> member_types);
    // WGM-136: the scheduled type's respawn cue, requested after a due hero is placed for the local owner.
    void hero_respawned(std::string_view scheduled_type);
    void outcome(bool exact_local_winner, bool participants_present,
        std::string_view winner_faction, std::string_view loser_faction);
    // `speech_paused`: a mission page's or a story's own pause holds the galaxy but neither the speech nor the command-bar movie (WST-109/137).
    void service(double delta, const FixedCamera& camera, bool paused, bool speech_paused);
    void write_report(std::ostream& output) const;
    void memory_inventory(diagnostics::GcMemory& memory) const;
private:
    const audio::MusicEvent* music(std::string_view name) const;
    void play(const std::optional<audio::GalacticMusicDirector::Cue>& cue);
    godot::Ref<godot::AudioStream> stream(std::string_view file, bool music_file);
    void play_event(std::string_view name);
    const std::vector<audio::Field>& type_fields(std::string_view type);
    void update_speech(bool paused);
    void pop_speech();
    void silence_speech(); // stops the line that plays and forgets the queued ones
    void record_start(std::string_view kind, std::string_view event,
        const godot::StringName& bus_name, float stream_db, double gain);
    const vfs::Vfs& filesystem_;
    const data::Catalog& catalog_;
    // SND-44/48: the speech registry, FIFO and its one stream, as in tactical audio.
    struct SpeechEvent {
        std::string name;
        std::vector<std::string> files;
        double volume{1.0};
    };
    std::map<std::string, SpeechEvent> speech_events_;
    audio::SpeechQueue<SpeechEvent> speech_queue_;
    audio::SpeechStream speech_stream_;
    godot::AudioStreamPlayer* speech_player_{};
    audio::SpeechStream::Handle speech_handle_{};
    bool speech_started_{};
    double speech_started_at_{};
    // WST-108..110: the story kill count already applied, the newest story line queued here, the lines to report finished,
    // and the stand-in for a story line this table cannot play (it keeps its place and then fails to start).
    std::uint64_t story_kills_{}, story_queued_{};
    std::vector<std::uint64_t> finished_story_lines_;
    std::uint64_t speeches_ended_{};
    SpeechEvent missing_speech_;
    std::map<std::string, std::vector<audio::Field>> type_fields_;
    std::vector<std::string> speech_log_;
    audio::SfxRegistry registry_;
    std::vector<audio::MusicEvent> music_events_;
    std::vector<audio::Field> faction_fields_, audio_fields_, category_masks_;
    std::vector<std::string> rankings_; // GameConstants Unit_Command_Rankings_By_Category
    audio::GalacticMusicDirector director_;
    audio::EventQueue events_;
    audio::Voices voices_;
    audio::Random random_;
    struct Voice {
        godot::AudioStreamPlayer* player{};
        double started_at{};
        audio::EventQueue::Handle handle{};
        double gain{};
    };
    std::array<Voice, audio::Voices::voices_2d> players_;
    std::array<godot::Ref<godot::AudioEffectPanner>, audio::Voices::voices_2d> panners_;
    struct SpatialVoice {
        godot::AudioStreamPlayer3D* player{};
        double started_at{};
        audio::EventQueue::Handle handle{};
        double gain{}, saturation{};
        audio::Vec3 position{};
    };
    std::array<SpatialVoice, audio::Voices::voices_3d> spatial_players_;
    std::optional<audio::Space3D> space_;
    audio::Vec3 listener_position_{};
    godot::SubViewport* listener_viewport_{};
    godot::Camera3D* listener_camera_{};
    godot::AudioListener3D* listener_{};
    struct Track {
        godot::AudioStreamPlayer* player{};
        audio::MusicFade fade;
        double volume{};
        bool active{};
    };
    std::array<Track, 2> tracks_;
    std::size_t current_{};
    double clock_{};
    bool muted_{};
    bool strategic_{true};
    std::uint64_t summary_conflict_{};
    std::map<std::string, godot::Ref<godot::AudioStream>> streams_;
    std::vector<std::string> problems_, music_log_;
    struct MusicStart {
        std::string bus, send;
        float stream_db{}, music_db{}, master_db{};
        double event_volume{}, fade{};
    };
    std::vector<MusicStart> music_starts_;
    struct SampleStart {
        std::string kind, event, bus, category, send;
        float stream_db{}, category_db{}, master_db{};
        double gain{};
    };
    std::vector<SampleStart> sample_starts_;
    std::map<std::string, std::uint64_t> sounds_;
    std::map<std::string, std::uint64_t> played_sounds_;
    std::map<std::string, std::uint64_t> playback_failures_;
};
} // namespace eawr::presentation::godot_backend
