#pragma once

#include "eawr/presentation/audio/sfx.hpp"
#include "eawr/sim/galactic/events.hpp"

namespace eawr::presentation::audio {

// WGP-27 owns the mapping. The services owning movement/economy/corruption
// decide when these semantic notifications are emitted for the local player.
enum class GalacticSound {
    planet_gained, planet_lost, planet_corrupted, corruption_removed, enemy_approaching,
    planet_revealed, capture_bonus, population_cap, credit_cap, mission_added,
    construction_options, starbase_upgraded, enemy_starbase_upgraded,
    ally_starbase_upgraded, blockade, space_battle_pending, land_battle_pending,
    slice_success, slice_failure, hack_success, sabotage_success, // WGP-204
    invasion_commencing, // WGP-206: the local player's land invasion begins
    corruption_commencing, // WGP-206: the accepted mission's commencing cue when its slot authors no commencing speech
};
[[nodiscard]] std::string_view galactic_sound_tag(GalacticSound cue) noexcept;
[[nodiscard]] bool galactic_sound_uses_audio_table(GalacticSound cue) noexcept;
// WGP-206: the faction's SFXEvent_Tactical_Corruption_Mission_Commencing, for the local acting owner of an accepted
// corruption mission, only when the chosen slot authors no commencing speech event (`speech_event` is that slot's text).
[[nodiscard]] std::optional<GalacticSound> galactic_corruption_commencing_sound(
    const sim::galactic::GalacticFeedbackNotice&, std::uint32_t local_player, std::string_view speech_event) noexcept;
// WGM-136: the scheduled hero type whose own SFXEvent_Hero_Respawned the local owner's due placement requests; empty
// for another seat's placement (MP peers publish every human's notice), any other notice, or no local player.
[[nodiscard]] std::optional<sim::galactic::TypeId> galactic_hero_respawn_type(
    const sim::galactic::GalacticFeedbackNotice&, std::uint32_t local_player) noexcept;
// WGCH-128/134/207: a sound that an object type authors itself, which a feedback notice asks the local player's machine to play:
// the activation sound of the type's own ability `ability`, or the type's death sound. Each notice is addressed to one player;
// the caller resolves the type's authored event, and a type without one is silent.
struct GalacticTypeSound {
    enum class Source { ability_activation, death };
    Source source{};
    sim::galactic::TypeId type{};
    sim::galactic::AbilityKind ability{}; // ability_activation only
    // Not 0: an activation every human player may hear, begun by a unit of this player. A 3D event then plays only for a
    // listener who sees that unit at the planet (galactic_sound_heard); the owner is no exception. 0: a private sound.
    sim::galactic::PlayerId bearer_owner{};
    friend constexpr bool operator==(const GalacticTypeSound&, const GalacticTypeSound&) noexcept = default;
};
// A carried-out neutralization: its acting owner hears the neutralizer's activation sound, the neutralized hero's owner that
// hero's death sound. A begun siphon or direct corruption: every human player is asked for the bearer's activation sound
// (WGCH-128/207); a siphon's private text line asks for none. A begun corruption removal is not here: its own event plays that sound (WGCH-191).
[[nodiscard]] std::optional<GalacticTypeSound> galactic_type_sound(
    const sim::galactic::GalacticFeedbackNotice&, std::uint32_t local_player) noexcept;
// A 2D event has no place, so everyone asked hears it; a 3D event needs its bearer in the listener's sight.
[[nodiscard]] constexpr bool galactic_sound_heard(const bool is_3d, const bool bearer_seen) noexcept { return !is_3d || bearer_seen; }
// WGP-206: the faction HUD tag of a battle's win/lose cue. A corruption mission takes its own pair instead of the plain
// space or land cue. TSW-W6: an enemy's tactical super weapon in the battle comes before both; a space win against one
// needs a live super weapon killer of the local player, otherwise it is the forced retreat cue.
struct OutcomeSuperweapon {
    bool enemy_present{}, local_killer{};
    friend constexpr bool operator==(const OutcomeSuperweapon&, const OutcomeSuperweapon&) noexcept = default;
};
[[nodiscard]] std::string_view battle_outcome_hud_tag(bool won, bool land, bool corruption_mission,
    OutcomeSuperweapon superweapon = {}) noexcept;
// TSW-W6: what the battle-end scan finds. One row per player in player order; the scan stops at the first enemy with a
// super weapon, so a local player listed after that enemy never counts its killer.
struct OutcomePlayer {
    bool local{}, enemy{};
    bool superweapon{}; // owns an object with the tactical super weapon behaviour
    bool killer{};      // owns a live object whose type has Is_Super_Weapon_Killer
};
[[nodiscard]] OutcomeSuperweapon outcome_superweapon(std::span<const OutcomePlayer> players) noexcept;
// WGP-55/59: an admitted local strategic observation. Caller owns the previous
// usage baseline and must store current even when the returned request is silent.
// Current includes queued production; baseline initialization/reset/load is a named seam.
[[nodiscard]] bool galactic_population_warning(std::uint32_t serviced_player,
    std::uint32_t local_player, bool strategic, sim::math::Fixed previous,
    sim::math::Fixed current, sim::math::Fixed capacity) noexcept;
[[nodiscard]] std::string galactic_sound_event(GalacticSound cue,
    std::span<const Field> faction, std::span<const Field> audio);
// WGP-204: whose faction authors the cue of a feedback notice: the acting player of a sabotage or a super weapon hack, whoever
// hears it, otherwise the local player.
[[nodiscard]] std::uint32_t galactic_cue_player(
    const std::optional<sim::galactic::GalacticFeedbackNotice>& feedback, std::uint32_t local_player) noexcept;
[[nodiscard]] std::optional<GalacticSound> galactic_owner_sound(std::uint32_t local_player,
    std::uint32_t previous_owner, std::uint32_t new_owner, bool new_owner_playable) noexcept;

// WGP-26: copied from the conflict owner before the publication can outlive it.
struct GalacticPendingAlert {
    std::uint32_t invader{}, defender{};
    bool land{};
};
[[nodiscard]] std::optional<GalacticSound> galactic_event_sound(
    const sim::galactic::GalacticEvent&, std::uint32_t local_player,
    std::optional<std::uint32_t> previous_owner,
    std::optional<GalacticPendingAlert> pending, bool new_owner_playable,
    std::optional<std::uint32_t> construction_options_player = {},
    std::optional<sim::galactic::GalacticFeedbackNotice> feedback = {},
    std::optional<std::uint32_t> land_invader = {}) noexcept;

// WGEP-96/97, WGP-63: strategic production feedback of one object type. An
// authored speech event wins; otherwise the type's strategic SFX names the cue.
enum class GalacticBuildCue { underway, completed, stopped };
struct GalacticBuildFeedback {
    std::string speech; // a SpeechEvent name
    std::string sfx;    // an SFXEvent name, used only without speech
};
[[nodiscard]] std::string_view galactic_build_speech_tag(GalacticBuildCue cue) noexcept;
[[nodiscard]] std::string_view galactic_build_sfx_tag(GalacticBuildCue cue) noexcept;
// `type` holds the type's effective fields. The recipient is the local builder only (#3075 observer
// rule); an empty result is silent.
[[nodiscard]] GalacticBuildFeedback galactic_build_feedback(GalacticBuildCue cue,
    std::span<const Field> type, bool local_builder);

// WGEP-95: the speech request a build countdown makes when an entry's remaining seconds change from `previous` to
// `remaining` (the caller checks that the type enables the countdown timer; an empty `prefix` makes no request). A minute
// bucket (`remaining` >= 60) requests prefix + (int(remaining)/60 + 1) + "_Minutes" when the bucket changed; from 10 to
// below 60 a changed tens bucket requests prefix + (int(remaining) + 1) + "_Seconds"; below 10 a changed whole second
// does. A skipped interval makes only the current sample's request. Empty means no request.
[[nodiscard]] std::string galactic_build_countdown_request(std::string_view prefix, float previous, float remaining);

// WGP-181: rank live transported/flagship contents along with fleet members.
// Squadron responses still belong to their leading authored craft (BA-24).
[[nodiscard]] std::vector<sim::galactic::FleetMember> galactic_fleet_move_members(
    std::span<const sim::galactic::FleetMember> members,
    const sim::galactic::MovementSetup* movement);
// Effective response fields, in member order, after squadron craft resolution.
// Category masks come from the effective dynamic enum, including composite aliases.
[[nodiscard]] std::string galactic_fleet_move_event(
    std::span<const std::vector<Field>> members, std::span<const std::string> rankings,
    std::span<const Field> category_masks);

// WGP-25: source-order opposing-faction entries, including an authored blank.
[[nodiscard]] std::string strategic_result_event(std::span<const Field> fields,
    bool won, std::string_view opposing_faction);

// WST-48: a movie can silence the prompt itself, leaving no prompt track to release on retreat.
struct MovieBattleState {
    bool prompt{};
    bool loading{};
    bool mounted{};
    bool prompt_music{};
};
enum class MovieMusicReturn { resume, wait, battle };
[[nodiscard]] constexpr MovieMusicReturn movie_music_return(MovieBattleState state) noexcept {
    if (state.loading || state.mounted || state.prompt_music) return MovieMusicReturn::battle;
    return state.prompt ? MovieMusicReturn::wait : MovieMusicReturn::resume;
}

// Presentation modes are not simulation/replay numbers.
class GalacticMusicDirector final {
public:
    enum class Mode { none, strategic_ambient, strategic_win, strategic_lose,
        tactical, superweapon_attack, demo_finale, scripted, battle_pending, battle_load, battle_summary,
        constructed_super_unit }; // WGEP-172: a finished build's authored Build_Music_Completed, interrupting
    struct Cue {
        const MusicEvent* event{};
        std::string file;
        Mode mode{Mode::none};
    };
    // WGP-24: forced bypasses the mode/demo guard, never the strategic sub-mode.
    [[nodiscard]] std::optional<Cue> ambient(const MusicEvent* event,
        bool strategic_submode, bool demo_attract = false, bool forced = false);
    // WGP-25: caller supplies exact player-ID equality, not alliance membership.
    [[nodiscard]] std::optional<Cue> outcome(bool exact_local_winner,
        bool participants_and_local_present, const MusicEvent* win, const MusicEvent* lose);
    [[nodiscard]] std::optional<Cue> start(Mode mode, const MusicEvent* event);
    struct Loading {
        bool stop_music{};
        std::optional<Cue> cue;
    };
    // WGP-46: no authored event leaves existing music untouched. Low-memory
    // activation stops music; tutorial activation clears even pending music.
    [[nodiscard]] Loading battle_load(const MusicEvent* event,
        bool low_memory = false, bool tutorial = false);
    struct Release {
        bool stop_music{};
        std::optional<Cue> cue;
    };
    // DEV-43: the pending prompt closed with no battle load and no result summary behind it (Retreat at the prompt). Its
    // battle-pending or battle-load music ends the way a closed summary's does (WGP-185): unforced strategic ambient music.
    // With no authored strategic playlist the prompt's own stream is stopped instead of looping on. Any other mode (ambient,
    // tactical, summary, win/lose, scripted) is not the prompt's music and is left alone.
    [[nodiscard]] Release prompt_closed(const MusicEvent* ambient_event, bool strategic_submode);
    // The playing track ended: the event's next file when it loops. Without a loop an event ends after one file, and its next
    // start plays the next file (SND-53); only a construction event then resumes what it interrupted (WGEP-172).
    [[nodiscard]] std::optional<Cue> track_ended();
    void external_mode(Mode mode) noexcept { mode_ = mode; current_ = nullptr; interrupted_ = {}; }
    [[nodiscard]] Mode mode() const noexcept { return mode_; }
private:
    struct Interrupted {
        const MusicEvent* event{};
        Mode mode{Mode::none};
    };
    Interrupted interrupted_;
    Mode mode_{Mode::none};
    const MusicEvent* current_{};
    std::map<const MusicEvent*, std::size_t> next_file_;
};

} // namespace eawr::presentation::audio
