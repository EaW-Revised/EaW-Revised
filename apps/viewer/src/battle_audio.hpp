#pragma once
#include "eawr/core/flat_id_map.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/audio/land_ability_cues.hpp"
#include "eawr/presentation/live/land_casts.hpp"

#include "eawr/diagnostics/memory_capacity.hpp"

#include "battle_input.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "battle_audio_load_queue.hpp"
#include "battle_audio_trace.hpp"
#include "frame_timer.hpp"
#include "live_session_view.hpp"
#include "load_job.hpp"

#include "eawr/data/xml_fwd.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/presentation/audio/ability_history.hpp"
#include "eawr/presentation/animation/land_locomotion_clips.hpp"
#include "eawr/presentation/audio/animation_sfx.hpp"
#include "eawr/presentation/audio/battle_cues.hpp"
#include "eawr/presentation/audio/sfx.hpp"
#include "eawr/sim/tactical/land_terrain.hpp"
#include "eawr/presentation/audio/land_ambient.hpp"
#include "eawr/presentation/audio/land_notices.hpp"
#include "eawr/presentation/audio/announcements.hpp"
#include "eawr/presentation/audio/galactic.hpp"
#include "eawr/presentation/audio/health_warning.hpp"
#include "eawr/presentation/audio/load_waits.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/presentation/space/tsw.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/retreat_presentation.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#include <godot_cpp/classes/audio_effect_capture.hpp>
#include <godot_cpp/classes/audio_effect_panner.hpp>
#include <godot_cpp/classes/audio_listener3d.hpp>
#include <godot_cpp/classes/audio_stream.hpp>
#include <godot_cpp/classes/audio_stream_player.hpp>
#include <godot_cpp/classes/audio_stream_wav.hpp>
#include <godot_cpp/classes/audio_stream_player3d.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <ostream>
#include <set>
#include <tuple>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

// The live battle's sound (P2-21, #84, docs/behaviour/battle-audio.md): FoC's SFXEvents for the
// shots, hits, deaths and hardpoint deaths the session publishes, the unit responses to the local
// player's selections and orders, and the ambient/battle music. Like the battle effects it only
// reads the published snapshots and event log and never feeds anything back, so the session's
// hashes are the same with or without it. `--eawr-audio off` mutes the output (the logic and its
// report still run); the interactive view has sound by default, a capture run is muted.
class BattleAudio final {
public:
    struct Options final {
        bool muted{};
        // MAT-18: the demo battle admits no sound event, queues no speech and starts no tactical
        // music, so nothing of it reaches the shared buses; no bus is muted, because menu music, clicks and
        // slider previews play on the same SFX and music buses. The refusals are counted
        // (attract_silenced()).
        bool attract_silent{};
        // WGP-206: the battle carries a corruption mission, so the win/lose HUD cue is the faction's corruption pair.
        bool corruption_mission{};
        bool land{};
        std::string land_environment{};
        std::string land_scenario{};
        struct LandLight final { std::string environment, scenario; };
        std::vector<LandLight> land_lights{}; // every light of the map, for a change in the battle; empty: the one above
        std::size_t land_light{};             // which of them the battle starts in
        std::map<std::string, std::vector<audio::Vec3>> land_markers{};
        audio::MixLevels levels{};
        audio::Admission admission{};
        // Hidden diagnostic opt-out for same-binary loading comparisons.
        bool preload{true};
        // With `preload`: unit cues are not read before Begin but when their type comes into play (look-ahead from the
        // field, the build queues and the reinforcements), and the sounds read so are capped at `cache_bytes`.
        bool demand{true};
        // Every seat's faction: the hyperspace arrival of each is the first sound of a battle, so it is read before Begin.
        std::vector<std::string> seat_factions{};
        std::size_t cache_bytes{96U * 1024U * 1024U};
        // #8667: the 3D voice pool (the Tweaks choice); the original has 32 on every path. EAWR_AUDIO_VOICES_3D overrides it.
        std::size_t voices_3d{audio::Voices::voices_3d};
        // #8667: scale 3D events' instance limits by this (opt-in deviation, 1 = the original's limits).
        std::size_t instance_scale{1};
    };
    BattleAudio(godot::Node3D& host, std::shared_ptr<const vfs::Vfs> filesystem, const data::Catalog& catalog, Options options);
    ~BattleAudio();
    BattleAudio(const BattleAudio&) = delete;
    BattleAudio& operator=(const BattleAudio&) = delete;

    // The map light a land battle shows from now on (R-SEL-08); its weather brings its own sounds.
    void change_land_light(std::size_t light);

    // Reads the SFXEvents, audio.xml, the command rankings, the music events and each unit type's
    // sound events. Never fails the view: what does not resolve is reported.
    // With `queue` the sample loading becomes load steps (one batch of files each, then the closing step), run in
    // order between menu frames; the registry reads still run here. Without it everything runs here at once.
    // `tsw` (TSW-15): the battle's super weapon setup, when it has one; its sounds, speech and music are prepared only then.
    void prepare(const units::UnitTables& tables, const sim::tactical::CombatTable& combat, std::string_view local_faction,
                 std::set<sim::tactical::TypeId> first_types, const EnqueueLoadStep* queue = nullptr,
                 const sim::tactical::TswSetup* tsw = nullptr);
    // prepare() for the battle load with `queue`: the data scan (event registry, music, per-type cues, the catalog
    // resolves behind them) runs on one worker and touches no engine object; a load step polls it and then queues the
    // sample batches as before. The tables, combat table, setup and catalog must outlive the scan (the view's session
    // does; release() and cancel_loading() wait for it). `fail` reports a scan that threw. Same cues, same order.
    void prepare_async(const units::UnitTables& tables, const sim::tactical::CombatTable& combat, std::string_view local_faction,
                       std::set<sim::tactical::TypeId> first_types, const EnqueueLoadStep& queue,
                       const sim::tactical::TswSetup* tsw, std::function<bool(const std::string&)> fail);
    // One presentation frame: the events of the ticks the frame reached, the gestures the player
    // made, the camera it renders and the frame's duration in seconds.
    void frame(const LiveSessionView& live, std::vector<BattleInput::Acknowledgement> acknowledgements,
               std::vector<LiveSessionView::AbilityClick> ability_clicks, const FixedCamera& camera, double delta,
               std::vector<LiveSessionView::ReinforcementFeedback> reinforcement_feedback = {},
               std::vector<BattleEffects::TerminalSound> terminal_sounds = {});
    // N1: frame() in two halves, so the caller can overlap other work with the effects' frame that makes the terminal
    // sounds. frame_before_combat runs everything up to present_reached_audio and returns whether frame_combat is
    // owed (false: the frame ended there: released, recovery silence or no battle frame yet); frame_combat runs the
    // rest with the terminal sounds. The play() order and every counter equal frame()'s. Call the second half of
    // a frame before the next frame's first half, with the same `live`.
    [[nodiscard]] bool frame_before_combat(const LiveSessionView& live, std::vector<BattleInput::Acknowledgement> acknowledgements,
               std::vector<LiveSessionView::AbilityClick> ability_clicks, const FixedCamera& camera, double delta,
               std::vector<LiveSessionView::ReinforcementFeedback> reinforcement_feedback = {});
    void frame_combat(const LiveSessionView& live, std::vector<BattleEffects::TerminalSound> terminal_sounds = {});
    // The script audio calls of this frame, one at a time in the order they were made (OPC-19, OPC-21 to OPC-24).
    void script_audio(const platform::LivePresentationCall& call);
    void add_script_sound_drops(std::uint64_t count) { script_sound_drops_ += count; }
    void release();
    // RP-05: the local player pressed the retreat button and the request was refused.
    void retreat_refused(sim::tactical::RetreatRefusal refusal);
    // WGUI-66: an urgent advisor line's popup opened.
    void advisor_urgent();
    void loading_complete();
    // The preload's file reads run on their own threads from prepare() on (no `queue`): the loading code calls
    // pump_loading() often (it publishes finished buffers on this thread, in the order the files were requested,
    // within a small time budget) and finish_loading() once, before the battle can start (it publishes the rest and
    // ends the preload). Both are no-ops when no preload is running.
    void pump_loading();
    void finish_loading();
    // A load that failed or was refused after prepare(): stops and joins the readers and drops their buffers
    // without publishing them. No-op when no preload is running.
    void cancel_loading();
    [[nodiscard]] bool briefing_queue_empty() const { return speech_queue_.size() == 0; }
    [[nodiscard]] bool contains_speech(std::string_view name) const {
        return speech_queue_.contains([name](const auto& event) { return core::iequals(event.name, name); });
    }
    [[nodiscard]] bool campaign_briefing(std::string_view event_name);
    // WST-121: follow a story battle's speech lines as the galactic audio follows the story's: a changed kill count stops the
    // speech playing or queued here, and a line not seen before joins the end of the speech queue.
    void story_speech(const sim::galactic::story::SpeechQueue& queue);
    // The story lines that finished, could not start or have no speech event since the last call, in queue order.
    [[nodiscard]] std::vector<std::uint64_t> take_finished_story_lines() { return std::exchange(finished_story_lines_, {}); }
    void set_mix_levels(const audio::MixLevels& levels);
    // --eawr-perf-trace (battle_audio_trace.hpp): clears the frame's laps and counters; with `on` false
    // no clock is read and nothing is written. Call once per frame before frame().
    void trace_frames(bool on);
    [[nodiscard]] const std::array<double, audio_trace::lap_count>& trace_laps() const noexcept { return trace_laps_; }
    [[nodiscard]] const std::array<std::uint64_t, audio_trace::count_count>& trace_counts() const noexcept { return trace_counts_; }
    [[nodiscard]] double trace_play_ms() const noexcept { return trace_play_ms_; }
    [[nodiscard]] std::array<std::uint64_t, audio_trace::digest_count> trace_digests() const noexcept {
        return {digests_[0].value(), digests_[1].value(), digests_[2].value()};
    }
    void set_admission(const audio::Admission& admission) { options_.admission = admission; }
    // BCAM-23: local camera focus is presentation state, independent of logical admission.
    void set_cinematic_focus(sim::EntityId source) { cinematic_focus_wanted_ = source; }
    void set_attached_silent(sim::EntityId source, bool silent) {
        if (silent) silent_sources_.insert(source);
        else silent_sources_.erase(source);
    }
    struct RadarWarning final {
        audio::Vec3 position{};
        double age{};
    };
    [[nodiscard]] std::span<const RadarWarning> radar_warnings() const noexcept { return radar_warnings_; }
    // MAT-18: what the attract gate refused (speech, GUI and announcement events, queued speech) and
    // what started on the voice path anyway (queued speech played, a speech-class event allocated).
    // `started` stays 0 while Options::attract_silent holds. The 3D members are the same for the
    // positional events: refused before the queue, and any that started anyway. Event totals cover
    // every SFX category, including non-positional effects; the death subtotal proves that path ran.
    struct AttractSilence final {
        std::uint64_t refused{};
        std::uint64_t queued{};
        std::uint64_t started{};
        std::uint64_t sfx_3d_refused{};
        std::uint64_t sfx_3d_started{};
        std::uint64_t events_refused{};
        std::uint64_t events_admitted{};
        std::uint64_t events_started{};
        std::uint64_t deaths_2d_refused{};
        std::uint64_t sample_loads{};
    };
    [[nodiscard]] AttractSilence attract_silenced() const noexcept {
        return {attract_refused_, speech_queued_, speech_class_starts_, attract_3d_refused_, spatial_starts_,
                attract_events_refused_, events_admitted_, spatial_starts_ + two_d_starts_, attract_2d_deaths_refused_,
                audio_load_rows_.size()};
    }
    // The report's "battle_audio" member, followed by ",\n".
    [[nodiscard]] diagnostics::MemoryCapacity memory_capacity() const;
    void write_report(std::ostream& output) const;

private:
    // MAT-18: SFX, queued speech and music share this admission policy. The front end owns
    // its own audio, so the battle can refuse every category without muting shared buses.
    [[nodiscard]] bool admits_battle_audio() const noexcept { return !options_.attract_silent; }
    void present_outcome_cues(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, const bool recovery_quiet,
                              const bool held_for_begin);
    void update_listener(const LiveSessionView& live, const FixedCamera& camera);
    void remember_visible_units(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle);
    void present_land_ambient(const LiveSessionView& live, double delta);
    void play_weather_loop();
    // One bed per light of the map, never moved: a loop that fades out still reads its own.
    std::vector<audio::LandBed> land_beds_;
    std::size_t land_light_{};
    const audio::SfxEvent* weather_loop_{}; // the loop weather_handle_ plays
    audio::LandSurround land_surround_;
    std::optional<audio::EventQueue::Handle> weather_handle_;
    bool weather_paused_{};
    bool land_bed_started_{};
    struct LandAmbientLoop final {
        const audio::SfxEvent* event{};
        audio::Vec3 point{};
        std::optional<audio::EventQueue::Handle> handle;
        std::uint64_t seen{};
    };
    std::vector<LandAmbientLoop> marker_loops_;
    std::map<sim::EntityId, LandAmbientLoop> land_ambient_loops_;
    std::optional<std::uint64_t> land_ambient_tick_;
    std::uint64_t land_flyby_through_{};
    void present_land_garrison(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, sim::tactical::PlayerId local);
    void present_garrison_ready(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle);
    // AnimationSFXMaps.txt (walker footsteps, hydraulics, vehicle motors): the rows by clip stem, and the cues
    // of the rows that belong to a land model of this battle, by lowercase event name or SurfaceFX trigger.
    audio::AnimationSfxMap animation_sfx_;
    std::map<std::string, const audio::SfxEvent*, std::less<>> animation_cues_;
    // By WLEN-32 surface ID; surface 0 is the `default` row, which unnamed surfaces also use.
    struct SurfaceCues final { std::array<const audio::SfxEvent*, audio::surface_names.size()> by_surface{}; };
    std::map<std::string, SurfaceCues, std::less<>> surface_cues_;
    audio::SurfaceSoundMap surface_sounds_; // SurfaceFX name -> SoundFX_Name per Surface_Settings row, while preparing
    std::uint64_t animation_sounds_played_{};
    std::map<std::string, std::uint64_t> animation_clips_played_; // cues per .ala stem, for the report
    std::size_t land_animation_logged_{}; // animation rows within land_sfx_rows_
    void present_death_clip_sounds(const LiveSessionView& live);
    std::uint64_t death_clip_heard_{}; // the last death clip span played
    std::set<sim::EntityId> death_heard_; // destroyed units the listener saw up to the kill
    void present_transport_sounds(const LiveSessionView& live);
    std::uint64_t transport_clip_heard_{}; // the last landing transport clip span played
    struct TransportStems final { std::string landing, takeoff; };
    std::map<std::string, TransportStems, std::less<>> transport_stems_; // .ala stems by landing transport type
    // SND-19: what each wreck's death clip has started, by the destroyed unit. The wreck is no session object, so its
    // sounds cannot be attached; a cue that replaces its object's sounds stops these.
    std::map<sim::EntityId, std::vector<audio::EventQueue::Handle>> wreck_sounds_;
    std::map<std::string, const audio::SfxEvent*> wreck_start_cues_;
    std::map<std::string, const audio::SfxEvent*> wreck_end_cues_; // UA-17: Death_SFXEvent_End_Die by lowercase wreck type
    std::uint64_t wreck_end_heard_{};
    // The rows one clip span crosses; `ground` is the unit's simulation position, for the footstep surface.
    void present_animation_sounds(sim::EntityId attached, const std::string& clip, audio::AnimationClipSpan span,
                                  const audio::Vec3& at, const sim::tactical::LandTerrain* terrain,
                                  sim::math::Fixed ground_x, sim::math::Fixed ground_y,
                                  sim::EntityId wreck = sim::invalid_entity_id);
    void present_land_music(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, sim::tactical::PlayerId local);
    void present_reached_audio(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, const sim::tactical::PlayerId local);
    // BA-L-03: what a land battle shares with the space pass, per reached tick and per logged event.
    void present_land_reached(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, sim::tactical::PlayerId local);
    void present_land_events(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, sim::tactical::PlayerId local);
    std::optional<std::uint64_t> land_reached_through_;
    [[nodiscard]] std::uint64_t skip_held_ticks(std::uint64_t through, std::uint64_t reach);
    void note_tick_units(const sim::tactical::TacticalSnapshot& snapshot);
    void announce_sightings(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live,
                            std::span<const sim::EntityId> visible, std::uint64_t tick);
    void present_economy_cues(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live, sim::tactical::PlayerId local);
    void retire_pad_loops(const LiveSessionView& live);
    void health_warnings(const platform::LiveTickEvents& record, sim::tactical::PlayerId local);
    void heal_pulse_cue(const sim::tactical::CombatEvent& pulse, const LiveSessionView& live);
    void announce_land_notices(const platform::LiveTickEvents& record, const LiveSessionView& live, sim::tactical::PlayerId local);
    bool present_pad_event(const LiveSessionView& live, const sim::tactical::Event& event, sim::tactical::PlayerId local);
    void present_combat_audio(const LiveSessionView& live, const LiveSessionView::BattleFrame& battle, const sim::tactical::PlayerId local, const std::vector<BattleEffects::TerminalSound>& terminal_sounds);
    void link_type_sounds(const units::UnitTables& tables);
    void expand_initial_audio_types(const units::UnitTables& tables, std::set<sim::tactical::TypeId>& first_types);
    void prepare_event_registry();
    template <typename Event>
    void prepare_music_and_faction_cues(const std::string_view local_faction, Event& event);
    template <typename Event>
    void prepare_tsw_cues(const units::UnitTables& tables, const sim::tactical::TswSetup& tsw,
                          std::string_view local_faction, Event& event);
    void prepare_speech_registry();
    template <typename Event>
    void prepare_unit_cues(const units::UnitTables& tables, const sim::tactical::CombatTable& combat, const std::set<sim::tactical::TypeId>& first_types, const std::map<sim::tactical::TypeId, const audio::SfxEvent*>& spotted, const audio::SfxEvent* generic_spotted, Event& event, bool& binding_unit, bool& first_type);
    // The sound events of one unit type (BA-13 to BA-17, BA-20 to BA-22).
    struct TypeSounds final {
        std::map<std::uint32_t, sim::tactical::TypeId> land_projectiles; // slot -> terminal receipt type
        std::string name;
        std::map<std::uint32_t, const audio::SfxEvent*> fire;          // by weapon slot key
        std::map<std::uint32_t, const audio::SfxEvent*> detonate;      // Projectile_SFXEvent_Detonate
        std::map<std::uint32_t, const audio::SfxEvent*> detonate_armor; // ..._Reduced_By_Armor
        std::map<sim::tactical::TypeId, std::map<std::uint32_t, const audio::SfxEvent*>> lucky_detonate, lucky_detonate_armor;
        std::map<std::uint32_t, const audio::SfxEvent*> ability_detonate;
        std::map<std::uint32_t, const audio::SfxEvent*> ability_detonate_armor;
        std::map<std::uint32_t, const audio::SfxEvent*> barrage_detonate;
        std::map<std::uint32_t, const audio::SfxEvent*> maximum_firepower_detonate;
        std::map<std::uint32_t, const audio::SfxEvent*> barrage_detonate_armor;
        std::map<std::uint32_t, const audio::SfxEvent*> maximum_firepower_detonate_armor;
        std::map<std::uint32_t, const audio::SfxEvent*> charged_detonate;
        std::map<std::uint32_t, const audio::SfxEvent*> charged_detonate_armor;
        const audio::SfxEvent* blast_activate{};
        const audio::SfxEvent* retreat_start{};  // SFXEvent_Retreat_Start (WR-44, RP-02)
        const audio::SfxEvent* retreat_cancel{}; // SFXEvent_Retreat_Cancel (RP-03)
        const audio::SfxEvent* retreat_jump{};   // SFXEvent_Retreat_Engines_Jump (FC-R05)
        const audio::SfxEvent* death{};
        const audio::SfxEvent* unit_lost{};
        std::vector<std::string> death_clones;
        const audio::SfxEvent* spin_death{};
        const audio::SfxEvent* asteroid_damage{};
        audio::HealthWarningCues health_warning;
        const audio::SfxEvent* ambient_moving{};
        double flyby_height{}; // SND-46: world Z adjustment of a flying source
        const audio::SfxEvent* land_loop{};
        const audio::SfxEvent* engine_idle{};
        const audio::SfxEvent* engine_moving{};
        const audio::SfxEvent* turret_loop{}; // SFXEvent_Turret_Rotating_Loop (BA-89)
        const audio::SfxEvent* cinematic_focus{};
        bool cinematic_focus_invalid{};
        const audio::SfxEvent* draw_weapon{};    // WLAN-23 SFXEvent_Draw_Weapon
        const audio::SfxEvent* holster_weapon{}; // WLAN-23 SFXEvent_Holster_Weapon
        const audio::SfxEvent* fleet_move{};
        int ambient_min_delay{150};
        int ambient_max_delay{300};
        const audio::SfxEvent* build_started{};
        const audio::SfxEvent* build_complete{};
        const audio::SfxEvent* special_ready{}; // WSW-34: source preference before faction fallback
        const audio::SfxEvent* build_cancelled{};
        struct SpeechEvent final {
            std::string name;
            std::vector<std::string> files;
            double volume{1.0};
        };
        const SpeechEvent* build_underway_speech{};
        const SpeechEvent* build_completed_speech{};
        const SpeechEvent* build_stopped_speech{};
        bool announce_sighting{};
        bool type_sighted{};
        const audio::SfxEvent* spotted{};
        bool squadron{};
        bool ambient_locomotor{};
        bool ambient_buzz_droids{};
        bool ambient_service{};
        bool base{};
        bool selectable{}; // the type authors the SELECTABLE behaviour: a team container is then itself a selected speaker (BA-24)
        bool community_property{};
        const audio::SfxEvent* sold{};
        std::vector<const audio::SfxEvent*> hardpoint_deaths;           // HardPoints order
        std::vector<sim::math::Vec3> hardpoint_points;
        std::vector<std::string> hardpoint_types;
        std::map<std::string, const audio::SfxEvent*> hardpoint_loss;
        const audio::SfxEvent* all_weapons_lost{};
        const audio::SfxEvent* select{};
        const audio::SfxEvent* move{};
        const audio::SfxEvent* attack{};
        const audio::SfxEvent* group_move{};
        const audio::SfxEvent* group_attack{};
        const audio::SfxEvent* select_ability{}; // SND-77 variants while a non-hero ability is enabled
        const audio::SfxEvent* move_ability{};
        const audio::SfxEvent* attack_ability{};
        const audio::SfxEvent* assist_move{};
        const audio::SfxEvent* assist_attack{};
        const audio::SfxEvent* move_asteroid{};
        const audio::SfxEvent* move_nebula{};
        bool vehicle_thief{};
        const audio::SfxEvent* stop{};
        const audio::SfxEvent* guard{};
        std::map<std::string, const audio::SfxEvent*> attack_hardpoint;
        std::vector<std::string> categories;
        std::optional<int> ranking;
        // The unit's voice lines for switching an ability on and off (BA-52), by kind.
        struct AbilityVoice final {
            const audio::SfxEvent* activated{};
            const audio::SfxEvent* deactivated{};
        };
        std::map<sim::tactical::AbilityKind, AbilityVoice> ability_voices;
        std::map<sim::tactical::AbilityKind, const audio::SfxEvent*> ability_targets;
        std::map<sim::tactical::AbilityKind, const audio::SfxEvent*> ability_loops;
        // WLAB-85: the sounds of the type's own nested handlers. Kind none: its attack on structures.
        struct LandAbility final {
            const audio::SfxEvent* activate{};
            const audio::SfxEvent* target{};
            const audio::SfxEvent* success{};
            const audio::SfxEvent* fail{};
            const audio::SfxEvent* object{};
            std::uint32_t loop_frames{};
        };
        std::map<sim::tactical::AbilityKind, LandAbility> land_abilities;
        std::uint32_t super_laser_fire_delay{};
        const audio::SfxEvent* corrupt_activate{};
        // WLD-12: LASER_DEFENSE's Zap_SFXEvent, started on the Crusader at each shot it shoots down.
        const audio::SfxEvent* point_defence_zap{};
        std::vector<const audio::SfxEvent*> heal_pulses;
        // WSD-11: the countdown's start sound (Selt_Destruct_SFXEvent_Start_Die) of a type with SELF_DESTRUCT.
        const audio::SfxEvent* self_destruct_start{};
        // WLAB-23, WSD-11: the detonation sound of the object a land SELF_DESTRUCT blows up as.
        const audio::SfxEvent* self_destruct_blast{};
        // WRB-12: a Redirect_Blaster handler's SFXEvent_Activate, played where it deflects a shot.
        const audio::SfxEvent* redirect_block{};
        const audio::SfxEvent* absorb{}; // WABS-05: an Absorb_Blaster handler's SFXEvent_Activate, when it healed
        std::vector<units::UnitType::DamageStage> damage_stages; // WBS-06: construction children aside
        std::vector<const audio::SfxEvent*> damage_stage; // Land_Damage_SFX by alternate; null is silent
    };
    // BA-50 faction data; SND-26 owner policy only requests the local seat's on/off cues.
    struct Toggle final {
        const audio::SfxEvent* on{};
        const audio::SfxEvent* off{};
        const audio::SfxEvent* enemy_on{};
        const audio::SfxEvent* enemy_off{};
    };
    // BA-85: countdown-spawned projectiles retain their own detonation cue.
    std::map<sim::tactical::TypeId, const audio::SfxEvent*> projectile_detonations_;
    std::map<sim::tactical::TypeId, const audio::SfxEvent*> terminal_detonations_;
    enum class LoadKind { sfx, speech, music };
    using LoadKey = std::pair<LoadKind, std::string>;
    struct PreparedAudio final {
        // The PCM view may borrow bytes; vector moves preserve its buffer.
        std::vector<std::byte> bytes;
        std::optional<audio::WavPcm> pcm;
        std::string cause;
        std::uint64_t encoded_bytes{}, pcm_bytes{};
        double open_ms{}, decode_ms{};
        std::thread::id reader_thread;
        godot::Ref<godot::AudioStream> track; // a music file made ready by the look-ahead worker (read_ahead)
    };
    [[nodiscard]] static PreparedAudio prepare_audio(const std::shared_ptr<const vfs::Vfs>& filesystem,
                                                    const LoadKey& key);
    static void order_by_disk_position(const vfs::Vfs& filesystem, std::vector<LoadKey>& keys);
    void prepare_audio_chunk(platform::ThreadWorkerAdapter& pool, const std::vector<LoadKey>& ordered, std::size_t at,
                             std::size_t batch_size);
    void enqueue_audio_batches(const std::set<LoadKey>& keys, const EnqueueLoadStep& queue);
    // The preload without `queue`: readers start here and prepare() returns; see pump_loading / finish_loading.
    void start_audio_readers(const std::set<LoadKey>& keys);
    void publish_audio(std::chrono::steady_clock::duration budget, bool wait_for_all);
    void finish_prepare();
    // The data half of prepare(): every cue, registry and the files the preload will read. No engine object.
    [[nodiscard]] std::set<LoadKey> scan(const units::UnitTables& tables, const sim::tactical::CombatTable& combat,
                                         std::string_view local_faction, std::set<sim::tactical::TypeId> first_types,
                                         const sim::tactical::TswSetup* tsw);
    // The engine half: starts the file reads of `scheduled` (as load steps with `queue`).
    void start_preload(const std::set<LoadKey>& scheduled, const EnqueueLoadStep* queue);
    void commit_audio(const LoadKey& key, PreparedAudio prepared, bool runtime);
    [[nodiscard]] bool audio_ready(const LoadKey& key);
    void commit_ready_audio();
    // prepare_audio() for the workers that read during play: a music track also gets its stream there. Making one goes
    // through the whole file (up to 28 ms), which the owner thread cannot spend in a frame.
    [[nodiscard]] static PreparedAudio read_ahead(const std::shared_ptr<const vfs::Vfs>& filesystem, const LoadKey& key);
    // The one file each event of this battle plays next. Only these are held; the players hold what sounds now.
    [[nodiscard]] std::set<std::string> next_music() const;
    void keep_next_music();
    [[nodiscard]] bool demand() const noexcept { return options_.preload && options_.demand; }
    // The unit types of the snapshot, the build queues, the pool and the reserves: each new (type, local) queues its cues.
    void prefetch_audio(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live);
    void prefetch_cue(const audio::SfxEvent* cue);
    void prefetch_faction(const std::string& faction);
    [[nodiscard]] const audio::SfxEvent* arrival_sound(const std::string& faction);
    void trim_sample_cache(const std::string& keep);
    struct Sample final {
        godot::Ref<godot::AudioStream> stream;
        std::string cause;  // why it did not load
        // Looping copy of `stream` for continuous cues, built on the first continuous start and shared by later ones
        // (the data is read-only once built; every player keeps its own playback position).
        mutable godot::Ref<godot::AudioStreamWAV> loop;
        std::size_t bytes{};                 // decoded PCM held
        mutable std::uint64_t used{};        // frame of the last start (least recently used goes first)
    };
    [[nodiscard]] static godot::Ref<godot::AudioStreamWAV> loop_stream(const Sample& sample);
    struct Seen final {
        std::array<double, 3> position{};
        double yaw_degrees{};
        sim::tactical::TypeId type{};
        sim::tactical::PlayerId owner{};
    };

    [[nodiscard]] const audio::SfxEvent* event(std::string_view name, const std::string& where);
    [[nodiscard]] const Sample& sample(const std::string& name);
    [[nodiscard]] godot::Ref<godot::AudioStream> music_stream(const std::string& file);
    // A speech or music file through the VFS, WAVE or MP3 by content; a failure is counted in missing_samples_.
    [[nodiscard]] godot::Ref<godot::AudioStream> open_stream(const std::string& path, const std::string& key,
                                                             std::string_view kind);
    // Admits an event; the identifier is independent of later sample allocation (SND-18).
    std::optional<audio::EventQueue::Handle> play(const audio::SfxEvent* sfx, std::optional<audio::Vec3> position, bool hidden, const std::string& reason,
              sim::EntityId loop_child = sim::invalid_entity_id, sim::EntityId attached = sim::invalid_entity_id,
              bool engine_loop = false);
    audio::Start start_sample(const audio::EventQueue::Sample& cue);
    audio::EventQueue::Backend event_backend();
    audio::EventQueue events_;
    struct EventState final {
        std::string reason;
        sim::EntityId attached{};
        sim::EntityId loop_child{};
        bool engine_loop{};
        bool hidden{};
        const audio::SfxEvent* event{};
        double distance_floor{};  // PA-01: linear floor of the distance law, 0 = none
        double volume_multiplier{1.0};
        double attachment_height{};
    };
    std::map<audio::EventQueue::Handle, EventState> event_states_;
    std::set<sim::EntityId> silent_sources_;
    double event_delta_ms_{};
    struct BuildSounds final {
        const audio::SfxEvent* started{};
        const audio::SfxEvent* loop{};
        const audio::SfxEvent* complete{};
        const audio::SfxEvent* captured{};
        const audio::SfxEvent* lost{};
        const audio::SfxEvent* sold{};
    };
    [[nodiscard]] const BuildSounds& build_sounds(const std::string& faction);
    std::map<std::string, BuildSounds> build_sounds_;
    std::array<const audio::SfxEvent*, 4> reinforcement_sounds_{};
    const audio::SfxEvent* advisor_urgent_{};
    const audio::SfxEvent* victory_near_{}; // SND-65
    std::array<const audio::SfxEvent*, static_cast<std::size_t>(audio::CommandCue::count)> command_cues_{};
    std::map<sim::EntityId, audio::EventQueue::Handle> pad_loops_;
    struct AbilityLoop final {
        const audio::SfxEvent* event{};
        std::optional<audio::EventQueue::Handle> handle;
    };
    std::map<sim::EntityId, AbilityLoop> leech_loops_;
    // WLAB-87: SFXEvent_Activate and SFXEvent_Target_Affected of the abilities that draw lightning.
    std::map<live::LandCastKey, std::array<const audio::SfxEvent*, 2>> land_cast_cues_;
    live::LandCastStarts land_cast_starts_;
    void start_land_casts(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live);
    // WLAB-85: audio.xml's three telekinesis events, which the attack on structures shares, and the two times to come down.
    struct LandHoldSounds final {
        const audio::SfxEvent* lift{};
        const audio::SfxEvent* damage{};
        const audio::SfxEvent* slam{};
    };
    LandHoldSounds land_hold_sounds_;
    audio::LandAbilityCues::Transitions land_transitions_;
    audio::LandAbilityCues land_ability_cues_;
    void start_land_abilities(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live);
    // WSD-02/WSD-08: each running countdown's start sound; it stops when the countdown stops (a cancel
    // or the unit's end), as the debug build's disable path does.
    std::map<sim::EntityId, audio::EventQueue::Handle> self_destruct_sounds_;
    std::uint64_t self_destruct_sound_stops_{};
    void respond(const BattleInput::Acknowledgement& acknowledgement, const LiveSessionView& live);
    // BA-50, BA-51: the toggle sound of an ability the snapshot at `tick` shows switched on or off.
    void toggle_abilities(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live);
    // BA-52: the unit voice of a command bar press.
    void voice_ability(const LiveSessionView::AbilityClick& click, const LiveSessionView& live);
    void target_ability(const LiveSessionView::AbilityClick& click, const LiveSessionView& live);
    void spawned_ability(const sim::tactical::TacticalInstance& instance, const sim::tactical::AbilityStatus& status,
                         bool hidden, const LiveSessionView& live);
    void arm_droids(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live);
    [[nodiscard]] const std::map<sim::tactical::AbilityKind, Toggle>& toggles_of(const std::string& faction);
    void cue_music(const audio::MusicDirector::Cue& cue);
    void script_sound(const platform::LivePresentationCall& call); // Play_SFX_Event
    void script_music(const audio::ScriptAudioCall& call);
    void stop_music_streams();
    void stop_script_sfx(const audio::ScriptAudioCall& call);
    // RP-01..RP-04: the faction cues of the space retreat, from the retreat state each snapshot publishes.
    void retreat_cues(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live);
    // FC-R05: the jump sound of each ship that starts its accelerated flight (type cue, else its owner faction's).
    void retreat_jumps(const LiveSessionView& live);
    [[nodiscard]] const ui::RetreatFactionPresentation& retreat_faction(const std::string& faction);
    [[nodiscard]] const TypeSounds* retreat_roster_type(const sim::tactical::TacticalSnapshot& snapshot,
        const sim::tactical::RetreatState& state, bool first_with_start_cue) const;
    std::map<std::string, ui::RetreatFactionPresentation> retreat_factions_;
    sim::tactical::RetreatState retreat_seen_;
    std::uint64_t retreat_cue_tick_{};
    bool retreat_cue_seen_{};
    std::string local_faction_;
    void update_voices(const audio::Vec3& listener, const LiveSessionView& live);
    void update_pause(bool paused, double delta);
    void update_music(double delta);
    void cinematic_focus(const LiveSessionView& live);
    sim::EntityId cinematic_focus_wanted_{};
    sim::EntityId cinematic_focus_source_{};
    std::optional<audio::EventQueue::Handle> cinematic_focus_handle_;
    std::map<sim::tactical::TypeId, const audio::SfxEvent*> gain_control_, lose_control_;
    void engine_loops(const sim::tactical::TacticalSnapshot& snapshot, std::span<const sim::EntityId> visible);
    void present_land_sfx(const LiveSessionView& live, const std::vector<BattleEffects::TerminalSound>& terminals);
    std::optional<std::uint64_t> land_sfx_through_;
    struct LandLoops final {
        const audio::SfxEvent* engine{};
        std::uint64_t tick{};
    };
    std::map<sim::EntityId, LandLoops> land_loops_;
    void stop_engine_loop(sim::EntityId source, const audio::SfxEvent* event);
    // BA-89: an object turret's attached loop runs while its desired angle differs from its current angle.
    void turret_loops(const sim::tactical::TacticalSnapshot& snapshot, std::span<const sim::EntityId> visible,
                      const LiveSessionView* land = nullptr);
    struct TurretLoopState final {
        bool rotating{};
        std::uint64_t seen{};
        std::uint64_t retry_after{}; // a refused start is not asked again before this tick
    };
    static constexpr std::uint64_t turret_retry_ticks_ = 30;
    std::map<sim::EntityId, TurretLoopState> turret_states_;
    std::uint64_t turret_transitions_{};
    bool has_turret_loops_{}; // set when any prepared type authors the cue; spares the per-frame instance scan
    struct EngineState final {
        bool online{};
        bool idle{};
        bool moving{};
        std::uint64_t seen{};
    };
    std::map<sim::EntityId, EngineState> engine_states_;
    double engine_idle_speed_{};
    std::uint64_t engine_visits_{};
    std::uint64_t engine_transitions_{};
    std::uint64_t engine_stops_{};
    std::uint64_t engine_retired_{};
    std::uint64_t engine_peak_{};
    std::uint64_t engine_hidden_updates_{};
    std::uint64_t engine_fade_updates_{};
    std::uint64_t engine_detached_{};
    void damage_stage_cues(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live,
                           std::span<const sim::EntityId> visible);
    std::map<sim::EntityId, std::uint32_t> damage_stage_shown_;
    void ambient_moving(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live,
                        std::span<const sim::EntityId> visible);
    struct AmbientTimer final {
        audio::AmbientService service;
        std::uint64_t seen{};
    };
    struct AmbientMember final {
        sim::EntityId container{};
        sim::EntityId leader{};
    };
    struct AmbientRow final {
        std::uint64_t tick{};
        sim::EntityId unit{};
        bool moving{};
        bool hidden{};
    };
    core::FlatIdMap<AmbientTimer> ambient_timers_;
    bool ambient_begun_{};
    std::vector<sim::tactical::Squadron> ambient_roster_;
    core::FlatIdMap<AmbientMember> ambient_members_;
    audio::Random ambient_random_{0x1501}; // presentation-only delays, independent of voice admission
    std::vector<AmbientRow> ambient_rows_;
    std::uint64_t ambient_visits_{};
    std::uint64_t ambient_initialized_{};
    std::uint64_t ambient_retired_{};
    std::uint64_t ambient_peak_{};
    std::uint64_t ambient_due_{};
    std::uint64_t ambient_stationary_{};
    std::uint64_t ambient_follower_skips_{};
    std::uint64_t ambient_attached_updates_{};
    std::uint64_t ambient_hidden_updates_{};
    std::uint64_t ambient_detached_{};
    using SpeechEvent = TypeSounds::SpeechEvent;
    [[nodiscard]] const SpeechEvent* speech_event(std::string_view name);
    void production_cue(const SpeechEvent* speech, const audio::SfxEvent* fallback, std::string_view reason);
    void update_speech(bool paused);
    void pop_speech(); // the front entry leaves the queue; a story line's id goes back to the story (WST-121)
    // Speech-class diagnostics (MAT-18 gates every class before admission).
    [[nodiscard]] static bool speech_class(const audio::SfxEvent& event) noexcept {
        return event.localized || event.hud_vo || event.unit_response_vo || event.ambient_vo || event.gui;
    }
    std::map<std::string, SpeechEvent> speech_events_;
    // SH-03: regular SFX events, resolved from layer XML and preloaded normally.
    std::array<const audio::SfxEvent*, 2> selection_events_{};
    const audio::SfxEvent* gift_event_{};
    audio::SpeechQueue<SpeechEvent> speech_queue_;
    audio::SpeechStream speech_stream_;
    godot::AudioStreamPlayer* speech_player_{};
    audio::SpeechStream::Handle queued_speech_handle_{};
    double speech_started_at_{};
    bool queued_speech_started_{};
    std::uint64_t speech_queued_{};
    std::uint64_t speech_completed_{};
    std::uint64_t speech_failed_{};
    std::uint64_t speech_overflow_{};
    // WST-121: the story kill count applied, the newest story line queued, the lines to report, and the stand-in for a line
    // this registry cannot play (it keeps its place and then fails to start).
    std::uint64_t story_kills_{}, story_queued_{};
    std::vector<std::uint64_t> finished_story_lines_;
    SpeechEvent missing_story_speech_;
    std::uint64_t attract_refused_{};
    // BLD-17: frames the battle's own sounds were held behind the loading screen's Begin, and whether ambient or music
    // ever began while it still waited (a gate regression; the report carries both).
    std::uint64_t begin_held_frames_{};
    bool began_while_waiting_{};
    std::uint64_t held_latest_tick_{};    // the newest tick the session had completed while the sounds were held
    bool hold_released_{};                // the first frame past the hold has run
    std::uint64_t held_ticks_skipped_{};  // ticks reached during the hold and not replayed at release
    std::uint64_t attract_3d_refused_{};
    std::uint64_t attract_events_refused_{};
    std::uint64_t attract_2d_deaths_refused_{};
    std::uint64_t events_admitted_{};
    std::uint64_t speech_class_starts_{};
    audio::SightingAnnouncements sightings_;
    const audio::SfxEvent* enemy_spotted_{};
    // WST-14: SFX_Stealth_Reveal, a 2D cue when a cloaked unit's detection reveals it; the units
    // whose cloak hid them in the last presented snapshot.
    const audio::SfxEvent* stealth_reveal_{};
    std::set<sim::EntityId> stealth_hidden_;
    audio::SightingService sighting_service_;
    live::UnitFade sighting_fade_;
    std::uint64_t sighting_pruned_at_{};
    std::uint64_t ducked_starts_{};
    std::uint64_t ducked_updates_{};
    bool gui_dialog_{};

    godot::Node3D* host_;
    // Own the mounted input through release and member teardown.
    std::shared_ptr<const vfs::Vfs> filesystem_;
    const data::Catalog* catalog_;
    std::map<sim::tactical::TypeId, const audio::SfxEvent*> beacon_sounds_;
    std::map<sim::tactical::PlayerId, std::uint64_t> beacon_heard_;
    std::map<std::uint32_t, std::uint64_t> spectator_beacon_heard_;
    std::map<std::string, const audio::SfxEvent*> spectator_beacon_sounds_;
    Options options_;
    bool previous_master_mute_{};
    bool listener_current_{};
    std::string music_environment_;
    audio::SfxRegistry registry_;
    audio::Space3D space_;
    audio::ProjectAudioRules project_audio_;  // PA-01: project-side deviations (project-audio.xml)
    std::optional<double> health_low_threshold_, health_critical_threshold_;
    bool spatial_audio_available_{};
    std::uint64_t spatial_starts_{};
    std::uint64_t two_d_starts_{};
    audio::Voices voices_;
    audio::Random random_{0x84};
    std::vector<std::string> rankings_;
    std::map<sim::tactical::TypeId, TypeSounds> types_;
    // Only the build lines, of the land companies that no unit row carries.
    std::map<sim::tactical::TypeId, TypeSounds> company_production_;
    [[nodiscard]] const TypeSounds* production_sounds(sim::tactical::TypeId type) const;
    // LDU-04: by winner type, then loser type.
    std::map<std::pair<sim::tactical::TypeId, sim::tactical::TypeId>, const SpeechEvent*> duel_win_speech_;
    // The per-instance passes (ambient, engine, sighting) look a type up for every unit every reached tick:
    // a flat cache of types_ (node addresses are stable), refilled whenever types_ gains rows.
    struct TypeSlot final { TypeSounds* sounds{}; };
    core::FlatIdMap<TypeSlot> type_cache_;
    std::size_t type_cache_rows_{};
    [[nodiscard]] TypeSounds* type_of(const sim::tactical::TypeId type) {
        if (type_cache_rows_ != types_.size()) { type_cache_.clear(); type_cache_rows_ = types_.size(); }
        if (const auto* cached = type_cache_.find(type)) return cached->second.sounds;
        const auto found = types_.find(type);
        TypeSounds* sounds = found == types_.end() ? nullptr : &found->second;
        type_cache_[type].sounds = sounds;
        return sounds;
    }
    // WSW-33/34: own-ready, own-fire, enemy-ready, enemy-fire; blanks retain their indices.
    std::array<std::vector<const audio::SfxEvent*>, 4> special_speech_;
    std::map<std::string, Sample> samples_;
    std::set<std::string> preloaded_samples_;
    bool samples_prepared_{};
    std::uint64_t synchronous_runtime_loads_{};
    const std::thread::id audio_owner_thread_{std::this_thread::get_id()};
    std::unique_ptr<BattleAudioLoadQueue<LoadKey, PreparedAudio>> audio_loader_;
    // Look-ahead reads run on a worker of their own, so a sound that is due never waits behind one.
    std::unique_ptr<BattleAudioLoadQueue<LoadKey, PreparedAudio>> audio_prefetcher_;
    std::map<LoadKey, std::pair<std::uint64_t, double>> pending_audio_;
    std::map<std::string, godot::Ref<godot::AudioStream>> speech_streams_;
    std::set<std::string> preload_speech_events_;
    std::set<const audio::MusicEvent*> battle_music_; // every music event this battle can play
    bool music_moved_{};                              // a track started: the next files are others now
    // Demand loading. Each type's unit cues (collected by scan) and the types whose sounds it brings with it.
    std::map<sim::tactical::TypeId, std::vector<const audio::SfxEvent*>> type_cues_;
    std::map<sim::tactical::TypeId, std::vector<sim::tactical::TypeId>> type_related_;
    std::vector<const audio::SfxEvent*>* collect_{}; // the type scan() is binding
    std::set<std::pair<sim::tactical::TypeId, bool>> prefetched_types_;
    std::deque<std::string> prefetch_files_;
    std::set<std::string> prefetched_factions_, prefetched_names_;
    std::vector<std::string>* prefetch_front_{}; // set: a cue's files go to that list, put at the head of the queue in order
    std::vector<std::string> front_first_, front_rest_;
    struct MissRow final { std::string file; double delay_ms; bool prefetched; };
    std::vector<MissRow> miss_rows_;
    std::uint64_t prefetch_tick_{std::numeric_limits<std::uint64_t>::max()};
    std::map<LoadKey, std::chrono::steady_clock::time_point> miss_since_;
    std::vector<double> miss_delays_ms_; // a sound that was due before its file was in: how late it became ready
    std::size_t sample_bytes_{}, sample_bytes_peak_{};
    std::uint64_t prefetch_requests_{}, sample_evictions_{}, runtime_sample_loads_{};
    Sample pending_sample_;
    struct AudioLoadRow final {
        LoadKey key;
        std::uint64_t requested_frame{}, committed_frame{};
        double requested_tick{}, committed_tick{};
        bool runtime{};
        std::uint64_t encoded_bytes{}, pcm_bytes{};
        double open_ms{}, decode_ms{}, commit_ms{};
        std::string cause;
        std::string reader_thread;
        bool reader_on_main{};
    };
    std::vector<AudioLoadRow> audio_load_rows_;
    double audio_prepare_wall_ms_{};
    // Main-thread time spent publishing the preload's buffers and waiting for its readers (async preload only).
    double audio_publish_ms_{}, audio_blocked_ms_{};
    struct AsyncPrepare;
    std::shared_ptr<AsyncPrepare> async_prepare_;
    std::uint64_t audio_worker_count_{}, deferred_audio_requests_{}, audio_queue_retries_{}, script_sound_drops_{};

    std::vector<audio::MusicEvent> music_events_;
    std::vector<audio::Field> tactical_music_fields_;
    std::array<const audio::MusicEvent*, 2> summary_events_{}; // WBF-47: resolved win, lose
    const audio::MusicEvent* summary_event_{};
    std::size_t summary_next_file_{};
    bool summary_shown_{};
    std::array<const audio::SfxEvent*, 2> outcome_events_{}; // local faction's space win, lose
    bool outcome_shown_{};
    std::unique_ptr<audio::MusicDirector> music_;
    audio::ScriptSoundSwitches script_switches_;
    std::vector<std::string> script_audio_log_; // the script calls applied: "tick name words"
    std::uint64_t script_refused_{};            // sounds a switched-off class refused
    audio::PendingMusic<audio::MusicDirector::Cue> pending_music_;
    godot::SubViewport* listener_viewport_{};
    godot::Camera3D* listener_camera_{};
    godot::AudioListener3D* listener_{};
    std::vector<godot::AudioStreamPlayer3D*> players_3d_;
    // #8667 soft cut (project deviation DEV-AUDIO-SOFTCUT): a stolen 3D voice's player is muted and kept for a few
    // milliseconds (Godot ramps the volume change over one mix buffer) instead of being stopped mid-sample, and the
    // new sound starts on a spare player. Out of spares, the cut is the retail hard stop.
    static constexpr std::size_t soft_cut_spares = 24;
    static constexpr double soft_cut_seconds = 0.03;
    struct SoftCut final {
        godot::AudioStreamPlayer3D* player{};
        double release_at{};
    };
    std::vector<godot::AudioStreamPlayer3D*> spare_3d_;
    std::vector<SoftCut> releasing_;
    std::uint64_t soft_cuts_{}, hard_cuts_{}, soft_cut_exhausted_{};
    godot::AudioStreamPlayer3D* make_player_3d();
    void release_soft_cuts();
    // Returns the player a new sound starts on for the 3D voice `voice` after its sound was stolen.
    void cut_stolen_3d(std::size_t voice);
    std::vector<godot::AudioStreamPlayer*> players_2d_;
    std::array<godot::Ref<godot::AudioEffectPanner>, audio::Voices::voices_2d> panners_;
    std::array<std::int32_t, audio::Voices::voices_2d> pan_buses_{};
    // The playing voices' base volume (event volume) and position, for the per-frame falloff.
    struct VoiceState final {
        double volume{};
        audio::Vec3 position{};
        bool started{};
        std::uint64_t frame{};  // the frame it started (the report's lifetimes)
        double started_at{};    // the clock when it started
        sim::EntityId attached{sim::invalid_entity_id}; // SP-03: a spinning dead copy
        double positional_gain{};
        bool ambient{}; // SND-11: live-object attachment, separate from spin-away's dead copy
        bool engine_loop{};
        double fade_started{};
        double fade_seconds{};
        bool paused{};
        double paused_position{};
        audio::EventQueue::Handle event_handle{};
        double distance_floor{};  // PA-01
        const audio::SfxEvent* event{}; // #8667: what plays here, for the pressure report
        double duration{};              // #8667: the sample's length at its pitch in seconds; 0 for a loop
        float last_level{std::numeric_limits<float>::quiet_NaN()}; // #8667: the volume last written to the player (NaN: none yet)
        audio::Vec3 last_position{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0}; // the position last written (3D)
    };
    double clock_{};  // seconds of frames presented
    bool paused_{};
    std::uint64_t pause_transitions_{};
    std::uint64_t paused_voice_frames_{};
    std::uint64_t paused_speech_frames_{};
    std::uint64_t pause_3d_{};
    std::uint64_t pause_2d_loops_{};
    std::uint64_t pause_speech_{};
    double pause_position_drift_{};
    double speech_paused_position_{};
    std::vector<VoiceState> voice_states_; // one per voice, sized by the 3D pool in the constructor
    std::uint64_t attached_moves_{};
    // Two music players crossfade (Fade_In_Seconds, Fade_Out_Previous_Seconds).
    struct MusicTrack final {
        godot::AudioStreamPlayer* player{};
        double volume{};       // the event's Volume_Percent
        audio::MusicFade fade;
        std::string file;
        bool playing{};
    };
    std::array<MusicTrack, 2> music_tracks_{};
    std::size_t music_current_{};
    std::map<std::string, godot::Ref<godot::AudioStream>> music_streams_;
    std::uint64_t music_tick_{};
    bool music_begun_{};
    // Where each unit stood the last frame the local player saw it (explosions of units that left).
    // A dead unit's entry stays here until its destruction event reaches the report (BA-16 needs its
    // last position), so `respond()` checks `live_entities_`, not this map, for liveness.
    core::FlatIdMap<Seen> last_seen_;
    // WSD-11: the tick each unit the local player saw die was destroyed (its blast sounds when it was seen).
    std::map<sim::EntityId, std::uint64_t> seen_deaths_;
    // Every entity this tick's snapshot still carries (BA-24): a squadron's dead craft leave this
    // set the tick they leave the instances, ahead of last_seen_'s own, event-driven pruning.
    std::vector<sim::EntityId> live_entities_; // ascending, like the snapshot's instances
    [[nodiscard]] bool live_entity(const sim::EntityId entity) const {
        return std::binary_search(live_entities_.begin(), live_entities_.end(), entity);
    }
    std::shared_ptr<const sim::tactical::TacticalSnapshot> metadata_snapshot_;
    core::FlatIdMap<sim::tactical::PlayerId> owners_;
    // The type of every unit the session has held (a hit's shooter may have died).
    core::FlatIdMap<sim::tactical::TypeId> entity_types_;
    audio::Vec3 listener_position_{};
    audio::ProjectileFireCues projectiles_seen_;
    // The abilities each unit showed active in the last snapshot read. A timed one is remembered as such
    // once it has read frames left, with its latest count: the snapshot of its last active tick reads
    // zero, like an untimed ability, so BA-51 tells a natural end from a switch-off by this history.
    audio::AbilityHistory ability_history_;
    // WAB-75: a buzz-droid object type's own arming cue (Activate_SFX) and arming delay in frames,
    // and each live droid's first presented tick, so the cue starts once at its arming frame.
    struct DroidArming final {
        const audio::SfxEvent* cue{};
        std::uint64_t frames{};
        bool mine{}; // WLAB-70: heard by whoever sees it, not by its owner alone
    };
    std::map<sim::tactical::TypeId, DroidArming> droid_arming_;
    std::map<sim::EntityId, std::pair<std::uint64_t, bool>> droid_seen_;
    bool droids_followed_{}; // what already stood at the first snapshot (a loaded battle) stays silent
    bool ability_memory_started_{};
    std::map<std::string, std::map<sim::tactical::AbilityKind, Toggle>> toggles_;
    std::vector<std::string> ability_log_;
    // Every 2D start of the ability sounds with the tick it was presented at, for a clip's sound track
    // (#559: tools/rig/mux_clip_audio.py mixes the samples at these ticks).
    struct StartRow final {
        std::string reason;
        std::string event;
        std::string sample;
        double tick{};
        double volume{};
        double pitch{};
        std::optional<audio::Vec3> position;
        sim::EntityId attached{};
        bool localized{};
    };
    std::vector<StartRow> start_rows_;
    std::vector<StartRow> land_sfx_rows_;
    double presented_tick_{};
    std::uint64_t fired_through_{};
    std::size_t economy_cues_delivered_{};
    std::size_t productions_delivered_{};
    bool population_full_{};
    // WSL-29: the local faction's cue when its free-garrison countdown runs out.
    const audio::SfxEvent* reinforcements_ready_{};
    ui::GarrisonReadyCue garrison_ready_;
    // LC-109: the local faction's garrison and vacated sounds, and the occupants last heard.
    const audio::SfxEvent* garrisoned_{};
    const audio::SfxEvent* vacated_{};
    audio::LandNoticeCues land_notice_cues_; // BA-L-04
    std::map<sim::EntityId, std::pair<sim::EntityId, sim::tactical::PlayerId>> garrison_inside_;
    std::optional<std::uint64_t> garrison_tick_;
    std::map<std::string, const audio::SfxEvent*> arrival_sounds_;
    // HCB-47: TSW_SFXEvent_GUI_Bttton_Press by object type, played when the switch's request is accepted.
    std::map<sim::tactical::TypeId, const audio::SfxEvent*> tsw_press_events_;
    // TSW-15: the super weapon's sounds by object type (the power-up voice and sound, the activation music), the
    // local faction's six speech lines in both phrasings (the own phrase for a super weapon whose owner is not an
    // enemy of the local player, the enemy phrase otherwise), its super weapon battle music, and each target prop
    // type's death sound.
    struct TswCues final {
        const audio::SfxEvent* voice{};
        const audio::SfxEvent* power_up{};
        const audio::SfxEvent* fire{}; // the object's own SFXEvent_Fire (the stock object has no weapon, so no fire map entry)
        const audio::MusicEvent* activation{};
    };
    std::map<sim::tactical::TypeId, TswCues> tsw_cues_;
    std::array<const SpeechEvent*, 2 * space::tsw_speech_count> tsw_speech_{}; // [(own ? 0 : 1) * 6 + line]
    const audio::MusicEvent* tsw_battle_music_{};
    // TSW-W6: the local faction's result cues against an enemy super weapon, and the types that count as its killer.
    std::array<const audio::SfxEvent*, 3> tsw_outcome_events_{}; // won with a live killer, won without, lost
    std::set<sim::tactical::TypeId> tsw_killer_types_;
    [[nodiscard]] audio::OutcomeSuperweapon outcome_superweapon(const sim::tactical::TacticalSnapshot& snapshot,
                                                                sim::tactical::PlayerId local) const;
    std::vector<sim::tactical::TypeId> tsw_target_types_; // by the setup's 1-based target index minus one
    std::map<sim::tactical::TypeId, const audio::SfxEvent*> tsw_target_death_;
    // The super weapon events of one reached tick; true when the event was one.
    bool present_tsw_event(const LiveSessionView& live, const platform::LiveTickEvents& record, const sim::tactical::Event& event);
    bool released_{};
    // Report.
    std::uint64_t frames_{};
    std::map<std::string, std::uint64_t> requested_;                  // reason:event -> starts asked
    std::map<std::string, std::map<std::string, std::uint64_t>> results_; // reason -> result -> count
    struct Allocation final {
        std::uint64_t requested{}, admitted{}, allocated{}, refused{}, stolen{}, audible{};
        std::uint64_t samples_requested{}, samples_failed{};
    };
    std::map<std::string, Allocation> allocations_;
    std::map<std::string, std::uint64_t> played_samples_;
    std::map<std::string, std::string> missing_samples_;               // sample -> cause
    std::set<std::string> missing_events_;                             // "where: event"
    std::uint64_t max_voices_{};
    std::uint64_t stolen_{};
    std::uint64_t attacks_{};
    const audio::SfxEvent* base_under_attack_{};
    std::uint64_t base_warning_delay_frames_{};
    std::uint64_t base_warning_countdown_{};
    struct BaseWarningRow final { std::uint64_t tick{}; sim::EntityId target{}; bool radar{}; };
    std::vector<BaseWarningRow> base_warning_rows_;
    std::vector<RadarWarning> radar_warnings_;
    std::vector<std::string> music_log_;
    std::vector<std::string> music_stream_log_;
    std::vector<std::string> response_log_;
    std::vector<std::string> problems_;
    std::string listener_text_;
    // Loudness (#443): each start's distance and gain by reason, how many frames the voices lived,
    // and the SFX, voice and music buses' levels as the mixer metered them each frame.
    struct Spread final {
        std::uint64_t count{};
        double sum{};
        double low{};
        double high{};
        void add(double value);
    };
    std::map<std::string, Spread> start_distance_;
    std::map<std::string, Spread> start_gain_db_;
    std::map<std::string, std::uint64_t> lifetimes_;
    struct BusLevel final {
        const char* name{};
        std::int32_t index{-1};
        std::uint64_t frames{};        // frames with sound on the bus (peak above -60 dBFS)
        double power{};                // the sum of those frames' squared peaks
        double peak{};                 // the loudest peak (linear)
        std::uint64_t clipped{};       // frames whose peak reached full scale
        godot::Ref<godot::AudioEffectCapture> capture;  // the bus's signal before its own slider
        std::uint64_t samples{};       // stereo frames captured
        double energy{};               // their summed squares (both channels)
    };
    std::array<BusLevel, 4> buses_{};  // sfx (3D), voice (2D), music, and their mix
    void end_voice(std::size_t voice);
    // #8667 voice pressure: how often the 48-voice pool refuses or cuts a sound, per second of battle and per event.
    // Presentation diagnostics only: nothing here changes which sound plays.
    struct PressureSecond final {
        std::uint64_t second{}, requested{}, admitted{}, started{}, stolen{}, refused_no_voice{}, refused_instance_limit{},
            cut_early{}, stopped_early{}, peak_3d{}, peak_2d{};
    };
    struct PressureEvent final {
        int priority{};
        std::uint64_t requested{}, admitted{}, started{}, refused_no_voice{}, refused_instance_limit{}, stole{}, stolen_from{},
            stopped_early{};
        double cut_remaining_seconds{};  // summed over the cuts (stolen or stopped) with the sample still running
        std::uint64_t replaced_same_event{}; // of stolen_from: a newer instance of the same event took the voice (the BA-05 instance limit)
        std::array<std::uint64_t, 4> cut_age{}; // cuts by how long the voice had played: < 50 ms, < 200 ms, < 500 ms, longer
        std::map<std::string, std::uint64_t> admission_refused; // result name -> count at the queue gate
    };
    std::vector<PressureSecond> pressure_seconds_;
    std::map<std::string, PressureEvent> pressure_events_;
    PressureSecond& pressure_second();
    PressureEvent& pressure_event(const audio::SfxEvent& event);
    void note_pressure_cut(std::size_t voice, bool stolen, const audio::SfxEvent* by = nullptr);
    void meter_buses();
    void update_voice_gain(); // BA-94: the SFX bus's gain follows the 3D voices in use
    double voice_gain_db_{};
    double voice_gain_clock_{};
    bool voice_gain_started_{};
    // --eawr-perf-trace state: laps partition frame() in call order (SumLapTimer, null slots when off).
    bool trace_{};
    std::array<double, audio_trace::lap_count> trace_laps_{};
    std::array<std::uint64_t, audio_trace::count_count> trace_counts_{};
    double trace_play_ms_{};
    std::array<audio_trace::Digest, audio_trace::digest_count> digests_{};
    SumLapTimer lap_{nullptr};
    // The first half's hand-over to frame_combat (N1).
    std::vector<BattleInput::Acknowledgement> split_acknowledgements_;
    std::vector<LiveSessionView::AbilityClick> split_ability_clicks_;
    std::uint64_t split_trace_starts_{};
    const sim::tactical::TacticalSnapshot* split_trace_latest_{};
    [[nodiscard]] audio_trace::Digest& digest(const audio_trace::Stream which) { return digests_[static_cast<std::size_t>(which)]; }
    void lap(const audio_trace::Lap which) { lap_.mark(static_cast<std::size_t>(which)); }
    void tally(const audio_trace::Count which, const std::uint64_t amount = 1U) {
        if (trace_) trace_counts_[static_cast<std::size_t>(which)] += amount;
    }
    void trace_tail(std::uint64_t starts_before, const sim::tactical::TacticalSnapshot* latest);
    // The project audio rules file, globalised on the main thread (the scan runs on a worker).
    std::string project_audio_config_;
    // Declared last: destroyed first, so a scan still running is joined before any member it writes is gone.
    std::future<std::set<LoadKey>> scan_job_;
};

} // namespace eawr::presentation::godot_backend
