#include "eawr/presentation/audio/galactic.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>

using namespace eawr::presentation::audio;

int main() {
    const auto f = [](std::int64_t n) { return eawr::sim::math::Fixed::from_raw(n * eawr::sim::math::Fixed::scale); };
    // WGP-55/59: supplied admitted observations, including queued usage. No HUD
    // polling, baseline lifecycle, cue existence or voice admission is inferred.
    for (const auto previous : {0, 1, 5, 6, 8}) for (const auto current : {0, 1, 5, 6, 8})
        for (const auto capacity : {0, 5, 6, 10}) {
            const bool expected = previous > 0 && current > previous && current >= capacity;
            assert(galactic_population_warning(3, 3, true, f(previous), f(current), f(capacity)) == expected);
            assert(!galactic_population_warning(2, 3, true, f(previous), f(current), f(capacity)));
            assert(!galactic_population_warning(3, 3, false, f(previous), f(current), f(capacity)));
            assert(!galactic_population_warning(0, 0, true, f(previous), f(current), f(capacity)));
        }
    auto previous = f(4);
    for (const auto current : {5, 6, 7}) {
        assert(galactic_population_warning(3, 3, true, previous, f(current), f(5)));
        // Caller stores even if a missing/refused cue makes the request silent.
        previous = f(current);
        assert(!galactic_population_warning(3, 3, true, previous, f(current), f(5)));
    }
    using Kind = eawr::sim::galactic::GalacticEventKind;
    eawr::sim::galactic::GalacticEvent event;
    assert(galactic_event_sound(event, 3, {}, {}, false, 3) == GalacticSound::construction_options);
    assert(!galactic_event_sound(event, 2, {}, {}, false, 3));
    assert(!galactic_event_sound(event, 0, {}, {}, false, 3));
    const std::vector<Field> unlock_faction{{"SFXEvent_New_Construction_Options_Available", "custom_unlock"}};
    assert(galactic_sound_event(GalacticSound::construction_options, unlock_faction, {}) == "custom_unlock");
    assert(galactic_sound_event(GalacticSound::construction_options, {}, unlock_faction).empty());
    const std::vector<Field> approach_faction{{"SFXEvent_Enemy_Fleet_Approaching_Planet", "renamed_approach"}};
    assert(galactic_sound_event(GalacticSound::enemy_approaching, approach_faction, {}) == "renamed_approach");
    assert(galactic_sound_event(GalacticSound::enemy_approaching, {}, approach_faction).empty());
    event.kind = Kind::discovery_feedback; event.value = 3;
    assert(galactic_event_sound(event, 3, {}, {}, false) == GalacticSound::planet_revealed);
    assert(!galactic_event_sound(event, 2, {}, {}, false) && !galactic_event_sound(event, 0, {}, {}, false));
    event.kind = Kind::planet_discovered;
    assert(!galactic_event_sound(event, 3, {}, {}, false)); // WGUI-05 coalesced feedback owns sound.
    event.kind = Kind::conflict_pending;
    for (const bool land : {false, true}) {
        const GalacticPendingAlert pending{2, 3, land};
        for (const auto local : {2U, 3U}) {
            const auto cue = galactic_event_sound(event, local, {}, pending, false);
            assert(cue == (land ? GalacticSound::land_battle_pending : GalacticSound::space_battle_pending));
            const std::vector<Field> faction{{std::string(galactic_sound_tag(*cue)), "local_pending"}};
            assert(galactic_sound_event(*cue, faction, {}) == "local_pending");
        }
        assert(!galactic_event_sound(event, 1, {}, pending, false));
    }
    assert(!galactic_event_sound(event, 3, {}, {}, false));
    // WGP-206: the invader alone hears its land invasion begin; a combat without that mark (space, a corruption mission) is silent.
    event.kind = Kind::planet_combat_begin;
    assert(galactic_event_sound(event, 2, {}, {}, false, {}, {}, 2) == GalacticSound::invasion_commencing);
    assert(!galactic_event_sound(event, 3, {}, {}, false, {}, {}, 2) && !galactic_event_sound(event, 0, {}, {}, false, {}, {}, 2));
    assert(!galactic_event_sound(event, 2, {}, {}, false));
    assert(galactic_sound_tag(GalacticSound::invasion_commencing) == "SFXEvent_Land_Invasion_Commencing");
    event.kind = Kind::planet_owner_changed; event.value = 3;
    assert(galactic_event_sound(event, 3, 2, {}, false) == GalacticSound::planet_gained);
    assert(!galactic_event_sound(event, 3, {}, {}, false));
    event.kind = Kind::victory_matured;
    assert(!galactic_event_sound(event, 3, {}, {}, false)); // No sourced campaign loser yet.
    using Notice = eawr::sim::galactic::GalacticFeedbackNotice;
    for (const auto& [kind, expected] : {
        std::pair{Notice::Kind::capture_reward, GalacticSound::capture_bonus},
        std::pair{Notice::Kind::enemy_approaching, GalacticSound::enemy_approaching},
        std::pair{Notice::Kind::planet_corrupted, GalacticSound::planet_corrupted},
        std::pair{Notice::Kind::corruption_removed, GalacticSound::corruption_removed},
        std::pair{Notice::Kind::slice_success, GalacticSound::slice_success},
        std::pair{Notice::Kind::slice_failure, GalacticSound::slice_failure},
        std::pair{Notice::Kind::hack_success, GalacticSound::hack_success},
        std::pair{Notice::Kind::sabotage_success, GalacticSound::sabotage_success}}) {
        const Notice notice{kind, 3, 10};
        assert(galactic_event_sound(event, 3, {}, {}, false, {}, notice) == expected);
        assert(!galactic_event_sound(event, 2, {}, {}, false, {}, notice));
        assert(!galactic_event_sound(event, 0, {}, {}, false, {}, notice));
    }
    // WGP-204: another player's sabotage or hack sounds for the local player, from the acting player's faction; every other
    // notice, and an event without one, keeps the local faction.
    for (const auto kind : {Notice::Kind::sabotage_success, Notice::Kind::hack_success}) {
        Notice notice{kind, 3, 10}; notice.acting_player = 2;
        assert(galactic_event_sound(event, 3, {}, {}, false, {}, notice).has_value());
        assert(galactic_cue_player(notice, 3) == 2);
        notice.acting_player = 3; assert(galactic_cue_player(notice, 3) == 3);
    }
    assert(galactic_cue_player(Notice{Notice::Kind::planet_corrupted, 3, 10}, 3) == 3 && galactic_cue_player({}, 3) == 3);
    // WGP-206: an accepted mission's commencing notice sounds the faction cue only for the local owner and only when the
    // chosen slot authors no commencing speech; the speech/hologram notice itself selects no sound.
    {
        const Notice commencing{Notice::Kind::corruption_commencing_voiced, 3, 10};
        assert(!galactic_event_sound(event, 3, {}, {}, false, {}, commencing));
        assert(galactic_corruption_commencing_sound(commencing, 3, "") == GalacticSound::corruption_commencing);
        assert(galactic_corruption_commencing_sound(commencing, 3, " 	") == GalacticSound::corruption_commencing);
        assert(!galactic_corruption_commencing_sound(commencing, 3, "Corruption_1_Mission_Commencing_Speech"));
        assert(!galactic_corruption_commencing_sound(commencing, 2, ""));
        assert(!galactic_corruption_commencing_sound(commencing, 0, ""));
        assert(!galactic_corruption_commencing_sound(Notice{Notice::Kind::corruption_success_voiced, 3, 10}, 3, ""));
        assert(galactic_sound_tag(GalacticSound::corruption_commencing) == "SFXEvent_Tactical_Corruption_Mission_Commencing");
        // WGM-136: a due hero placement selects no faction sound; the local owner's notice names the scheduled type
        // (whose own SFXEvent_Hero_Respawned the viewer requests), another seat's notice names nothing.
        Notice respawn{Notice::Kind::hero_respawned, 3, 10}; respawn.source_type = 5000;
        assert(!galactic_event_sound(event, 3, {}, {}, false, {}, respawn));
        assert(galactic_hero_respawn_type(respawn, 3) == eawr::sim::galactic::TypeId{5000});
        assert(!galactic_hero_respawn_type(respawn, 2));
        assert(!galactic_hero_respawn_type(respawn, 0));
        assert(!galactic_hero_respawn_type(commencing, 3));
        // WGCH-134 (#12966): the neutralizer's owner (2) hears its ability, the victim's owner (3) the victim's death; nobody else.
        using Ability = eawr::sim::galactic::AbilityKind;
        using Source = GalacticTypeSound::Source;
        Notice hunter{Notice::Kind::advisor_line, 2, 10};
        hunter.advisor = Notice::Advisor::neutralize_attacker; hunter.ability = Ability::hero_neutralization;
        hunter.colour_player = 2; hunter.actor_type = 6000; hunter.target_type = 7000;
        auto victim = hunter; victim.player = 3; victim.advisor = Notice::Advisor::neutralize_victim;
        assert((galactic_type_sound(hunter, 2) == GalacticTypeSound{Source::ability_activation, 6000, Ability::hero_neutralization}));
        assert((galactic_type_sound(victim, 3) == GalacticTypeSound{Source::death, 7000, {}}));
        for (const auto other : {0U, 1U, 3U}) assert(!galactic_type_sound(hunter, other));
        for (const auto other : {0U, 1U, 2U}) assert(!galactic_type_sound(victim, other));
        for (const auto silent : {Notice::Advisor::none, Notice::Advisor::vigilance_failure, Notice::Advisor::vigilance_prevented}) {
            auto refused = hunter; refused.advisor = silent; // a captured generic hero neutralized nobody
            assert(!galactic_type_sound(refused, 2));
        }
        assert(!galactic_type_sound(respawn, 3));
        // WGCH-207 (#13120): a begun siphon asks every human player for the bearer's activation; its private text line asks nobody.
        Notice siphon{Notice::Kind::advisor_line, 2, 10};
        siphon.advisor = Notice::Advisor::siphon_begin; siphon.ability = Ability::credit_siphon;
        siphon.colour_player = 3; siphon.actor_type = 8000;
        for (const auto local : {0U, 1U, 2U, 3U}) assert(!galactic_type_sound(siphon, local)); // so the acting player hears one sound
        // One notice for each human: the acting player 2, the planet's owner 3 and the uninvolved player 1. Player 4 is a computer
        // player's siphon with the same listeners.
        for (const auto acting : {2U, 4U}) for (const auto listener : {1U, 2U, 3U}) {
            Notice begun{Notice::Kind::ability_effect, listener, 10};
            begun.ability = Ability::credit_siphon; begun.actor_type = 8000; begun.acting_player = acting;
            assert((galactic_type_sound(begun, listener) == GalacticTypeSound{Source::ability_activation, 8000, Ability::credit_siphon, acting}));
            for (const auto other : {0U, 1U, 2U, 3U}) if (other != listener) assert(!galactic_type_sound(begun, other));
            assert(!galactic_event_sound(event, listener, {}, {}, false, {}, begun)); // no faction cue beside it
            auto corrupted = begun; corrupted.ability = Ability::corruption; // WGCH-128 (#13229): a direct corruption asks the same way
            assert((galactic_type_sound(corrupted, listener) == GalacticTypeSound{Source::ability_activation, 8000, Ability::corruption, acting}));
            for (const auto other : {0U, 1U, 2U, 3U}) if (other != listener) assert(!galactic_type_sound(corrupted, other));
            for (const auto shown : {Ability::structure_sabotage, Ability::superweapon_hack}) {
                auto effect = begun; effect.ability = shown;
                assert(!galactic_type_sound(effect, listener)); // those carry a map effect only
            }
        }
        // A 2D event has no place, so sight does not matter; a 3D event needs the bearer in the listener's sight.
        assert(galactic_sound_heard(false, false) && galactic_sound_heard(false, true));
        assert(galactic_sound_heard(true, true) && !galactic_sound_heard(true, false));
        assert(!galactic_type_sound(hunter, 2)->bearer_owner && !galactic_type_sound(victim, 3)->bearer_owner); // private: no sight check
        auto removal = siphon; removal.advisor = Notice::Advisor::removal_begin; removal.ability = Ability::remove_corruption;
        assert(!galactic_type_sound(removal, 2)); // WGCH-191: its own event plays the sound, so it must not play twice
        for (const auto local : {2U, 3U}) for (const auto& line : {hunter, victim, siphon})
            assert(!galactic_event_sound(event, local, {}, {}, false, {}, line)); // no faction cue beside it
        // The win/lose pair: the corruption pair replaces the plain land or space cue.
        assert(battle_outcome_hud_tag(true, false, true) == "SFXEvent_HUD_Won_Tactical_Corruption_Mission");
        assert(battle_outcome_hud_tag(false, true, true) == "SFXEvent_HUD_Lost_Tactical_Corruption_Mission");
        assert(battle_outcome_hud_tag(true, false, false) == "SFXEvent_HUD_Won_Space_Battle");
        assert(battle_outcome_hud_tag(false, false, false) == "SFXEvent_HUD_Lost_Space_Battle");
        assert(battle_outcome_hud_tag(true, true, false) == "SFXEvent_HUD_Won_Land_Battle");
        assert(battle_outcome_hud_tag(false, true, false) == "SFXEvent_HUD_Lost_Land_Battle");
        // TSW-W6: an enemy super weapon in the battle replaces the plain and the corruption cues; only a space win asks for
        // the local player's killer.
        for (const bool corruption : {false, true}) for (const bool killer : {false, true}) {
            const OutcomeSuperweapon present{true, killer};
            assert(battle_outcome_hud_tag(true, false, corruption, present)
                == (killer ? "SFXEvent_HUD_Won_Space_Battle_Enemy_TSW_Present" : "Space_Forced_Retreat_Due_To_Superweapon"));
            assert(battle_outcome_hud_tag(false, false, corruption, present) == "SFXEvent_HUD_Lost_Space_Battle_Enemy_TSW_Present");
            assert(battle_outcome_hud_tag(true, true, corruption, present) == "SFXEvent_HUD_Won_Land_Battle_Enemy_TSW_Present");
            assert(battle_outcome_hud_tag(false, true, corruption, present) == "SFXEvent_HUD_Lost_Land_Battle_Enemy_TSW_Present");
            assert(battle_outcome_hud_tag(true, false, corruption, {false, killer}) == battle_outcome_hud_tag(true, false, corruption));
        }
        // The scan: an own or allied super weapon is none, and it stops at the first enemy owner in player order.
        const OutcomePlayer local{true, false, false, true}, armed_local{true, false, true, true};
        const OutcomePlayer ally{false, false, true, true}, enemy{false, true, true, true}, unarmed{false, true, false, true};
        assert(outcome_superweapon({}) == OutcomeSuperweapon{});
        assert((outcome_superweapon(std::array{armed_local, ally, unarmed}) == OutcomeSuperweapon{false, true}));
        assert((outcome_superweapon(std::array{local, unarmed, enemy}) == OutcomeSuperweapon{true, true}));
        assert((outcome_superweapon(std::array{enemy, local}) == OutcomeSuperweapon{true, false}));
    }
    assert(galactic_owner_sound(3, 2, 3, true) == GalacticSound::planet_gained);
    assert(galactic_owner_sound(3, 3, 2, true) == GalacticSound::planet_lost);
    assert(!galactic_owner_sound(3, 1, 2, true));
    assert(!galactic_owner_sound(3, 3, 3, true));
    assert(!galactic_owner_sound(0, 0, 3, true));
    assert(!galactic_owner_sound(3, 3, 2, false)); // nonplayable or unknown new owner
    assert(!galactic_owner_sound(3, 3, 0, true)); // an absent owner cannot pass
    assert(galactic_owner_sound(3, 2, 3, false) == GalacticSound::planet_gained); // exact gain has its separate gate
    event.kind = Kind::planet_owner_changed; event.value = 2;
    assert(galactic_event_sound(event, 3, 3, {}, true) == GalacticSound::planet_lost);
    assert(!galactic_event_sound(event, 3, 3, {}, false));
    assert(!galactic_event_sound(event, 1, 3, {}, true)); // an ally/uninvolved player is not local
    event.value = 0; assert(!galactic_event_sound(event, 3, 3, {}, true));
    const auto loading = parse_music_event("load", std::vector<Field>{{"Files", "load.mp3"},
        {"MSS_Internal_Loop", "yes"}, {"Loop", "yes"}, {"Volume_Percent", "55"}});
    assert(loading.internal_loop && loading.loop && loading.volume == 0.55);
    const MusicEvent ambient{"ambient", {"a.mp3", "b.mp3"}, 0.6, 2, 2, true};
    const MusicEvent win{"win", {"win.mp3"}, 1, 0, 0, false};
    const MusicEvent lose{"lose", {"lose.mp3"}, 1, 0, 0, false};
    // WST-48: a full-screen movie stopped the music. A silent prompt still owns the screen.
    assert(movie_music_return({}) == MovieMusicReturn::resume);
    assert(movie_music_return({.prompt = true}) == MovieMusicReturn::wait);
    assert(movie_music_return({.loading = true}) == MovieMusicReturn::battle);
    assert(movie_music_return({.mounted = true}) == MovieMusicReturn::battle);
    assert(movie_music_return({.prompt_music = true}) == MovieMusicReturn::battle);
    assert(movie_music_return({.prompt = true, .loading = true}) == MovieMusicReturn::battle);
    // Retreat or auto-resolution can end a silent prompt without ever mounting a battle.
    MovieBattleState dialog{.prompt = true};
    assert(movie_music_return(dialog) == MovieMusicReturn::wait);
    dialog.prompt = false;
    assert(movie_music_return(dialog) == MovieMusicReturn::resume);

    GalacticMusicDirector music;
    using Mode = GalacticMusicDirector::Mode;
    assert(!music.ambient(&ambient, false, false, true));
    assert(!music.ambient(nullptr, true));
    assert(music.mode() == Mode::none);
    assert(music.ambient(&ambient, true)->file == "a.mp3");
    assert(!music.ambient(&ambient, true));
    assert(music.track_ended()->file == "b.mp3");
    assert(music.track_ended()->file == "a.mp3");
    assert(!music.start(Mode::battle_pending, &ambient));
    assert(music.mode() == Mode::strategic_ambient);
    for (const auto protected_mode : {Mode::superweapon_attack, Mode::demo_finale, Mode::scripted}) {
        music.external_mode(protected_mode);
        assert(!music.ambient(&ambient, true));
        assert(music.ambient(&ambient, true, false, true));
    }
    music.external_mode(Mode::tactical);
    assert(!music.ambient(&ambient, true, true));
    assert(music.ambient(&ambient, true));
    assert(!music.outcome(true, false, &win, &lose));
    assert(!music.outcome(true, true, nullptr, &lose));
    assert(music.mode() == Mode::strategic_ambient);
    assert(music.outcome(true, true, &win, &lose)->mode == Mode::strategic_win);
    assert(!music.track_ended());
    assert(!music.outcome(true, true, &win, &lose));
    assert(music.outcome(false, true, &win, &lose)->mode == Mode::strategic_lose);
    assert(!music.outcome(false, true, &win, &lose));

    // WGEP-172: each completion plays one file. Both playlists advance and wrap independently.
    const MusicEvent completion{"completion", {"intro.mp3", "finale.mp3"}, 1, 0, 0, false};
    const MusicEvent other_build{"other", {"other.mp3"}, 1, 0, 0, false};
    const MusicEvent script{"script", {"first.mp3", "second.mp3"}, 1, 0, 0, false};
    const auto matches = [](const std::optional<GalacticMusicDirector::Cue>& cue, const MusicEvent& expected,
                            Mode mode, std::string_view file) {
        return cue && cue->event == &expected && cue->mode == mode && cue->file == file;
    };
    constexpr auto build = Mode::constructed_super_unit;
    GalacticMusicDirector construction;
    assert(construction.ambient(&ambient, true));
    assert(matches(construction.start(build, &completion), completion, build, "intro.mp3"));
    assert(matches(construction.track_ended(), ambient, Mode::strategic_ambient, "b.mp3"));
    assert(construction.mode() == Mode::strategic_ambient);
    assert(matches(construction.start(build, &completion), completion, build, "finale.mp3"));
    assert(matches(construction.track_ended(), ambient, Mode::strategic_ambient, "a.mp3"));
    assert(matches(construction.start(build, &completion), completion, build, "intro.mp3"));

    // Resume exactly what was interrupted, even when it was a script.
    GalacticMusicDirector scripted;
    assert(matches(scripted.start(Mode::scripted, &script), script, Mode::scripted, "first.mp3"));
    assert(scripted.start(build, &other_build));
    assert(matches(scripted.track_ended(), script, Mode::scripted, "second.mp3"));
    assert(scripted.mode() == Mode::scripted);
    assert(!scripted.track_ended());

    // #12828: an event whose Loop is No ends after one file; its next start plays the next file, and the index wraps.
    // A missing Loop tag means Yes (#12829), and so does MusicEvent's default: each event here says No itself.
    // `next` is the music that is asked for afterwards; a finished track must not hold it back.
    const MusicEvent alert{"alert", {"one.mp3", "two.mp3", "three.mp3"}, 1, 0, 0, false};
    const MusicEvent single{"single", {"single.mp3"}, 1, 0, 0, false};
    GalacticMusicDirector galaxy;
    std::string_view next = "a.mp3";
    const auto next_ambient = [&](const std::optional<GalacticMusicDirector::Cue>& cue) {
        assert(matches(cue, ambient, Mode::strategic_ambient, next));
        next = next == "a.mp3" ? "b.mp3" : "a.mp3";
    };
    next_ambient(galaxy.ambient(&ambient, true));
    for (const auto file : {"one.mp3", "two.mp3", "three.mp3", "one.mp3"}) {
        assert(matches(galaxy.start(Mode::battle_pending, &alert), alert, Mode::battle_pending, file));
        assert(!galaxy.track_ended() && !galaxy.track_ended());
        next_ambient(galaxy.prompt_closed(&ambient, true).cue);
        next_ambient(galaxy.track_ended()); // the looping playlist goes on by itself
    }
    for (int start = 0; start < 2; ++start) {
        assert(matches(galaxy.start(Mode::battle_summary, &single), single, Mode::battle_summary, "single.mp3"));
        assert(!galaxy.track_ended());
        next_ambient(galaxy.ambient(&ambient, true));
    }
    // A strategic playlist without Loop: one file per start, also when a construction cue interrupts it.
    const MusicEvent map_once{"map_once", {"x.mp3", "y.mp3", "z.mp3"}, 1, 0, 0, false};
    GalacticMusicDirector once;
    assert(once.ambient(&map_once, true)->file == "x.mp3");
    assert(once.start(build, &completion));
    assert(matches(once.track_ended(), map_once, Mode::strategic_ambient, "y.mp3"));
    assert(!once.track_ended());
    once.external_mode(Mode::tactical);
    assert(matches(once.ambient(&map_once, true), map_once, Mode::strategic_ambient, "z.mp3"));
    assert(!once.track_ended());

    // Scripted music: the same, and a finished script leaves no mode (OPC-21), so an unforced request is heard again.
    GalacticMusicDirector story;
    next = "a.mp3";
    next_ambient(story.ambient(&ambient, true));
    for (const auto file : {"one.mp3", "two.mp3", "three.mp3", "one.mp3"}) {
        assert(matches(story.start(Mode::scripted, &alert), alert, Mode::scripted, file));
        assert(!story.ambient(&ambient, true)); // it holds while it plays
        assert(!story.track_ended() && story.mode() == Mode::none);
        next_ambient(story.ambient(&ambient, true));
    }
    assert(story.start(Mode::scripted, &single) && !story.track_ended());
    next_ambient(story.ambient(&ambient, true));
    // With Loop a script goes on and keeps its mode.
    const MusicEvent script_loop{"script_loop", {"l1.mp3", "l2.mp3"}, 1, 0, 0, true};
    assert(story.start(Mode::scripted, &script_loop)->file == "l1.mp3");
    assert(matches(story.track_ended(), script_loop, Mode::scripted, "l2.mp3"));
    assert(matches(story.track_ended(), script_loop, Mode::scripted, "l1.mp3"));
    // An event without files changes nothing.
    const MusicEvent empty{"empty", {}};
    assert(!story.start(Mode::scripted, &empty) && !story.start(Mode::battle_pending, &empty) && story.mode() == Mode::scripted);
    assert(matches(story.track_ended(), script_loop, Mode::scripted, "l2.mp3"));

    // Silence before construction, including after an exhausted script, stays silent afterwards.
    GalacticMusicDirector quiet;
    assert(quiet.start(build, &completion));
    assert(!quiet.track_ended() && quiet.mode() == Mode::none);
    assert(quiet.start(Mode::scripted, &script));
    assert(!quiet.track_ended());
    assert(quiet.start(build, &other_build));
    assert(!quiet.track_ended() && quiet.mode() == Mode::none);

    // A second construction replaces the single remembered event. Resuming the first saves nothing.
    GalacticMusicDirector nested;
    assert(nested.ambient(&ambient, true));
    assert(nested.start(build, &completion));
    assert(nested.start(build, &other_build));
    assert(matches(nested.track_ended(), completion, build, "finale.mp3"));
    assert(!nested.track_ended() && nested.mode() == Mode::none);

    GalacticMusicDirector looping;
    assert(looping.ambient(&ambient, true));
    assert(looping.start(build, &loading));
    assert(matches(looping.track_ended(), loading, build, "load.mp3"));

    for (const auto replacement : {Mode::battle_pending, Mode::strategic_win, Mode::scripted}) {
        GalacticMusicDirector replaced;
        assert(replaced.ambient(&ambient, true));
        assert(replaced.start(build, &completion));
        assert(replaced.start(replacement, &script));
        assert(!replaced.track_ended());
        assert(replaced.start(build, &other_build));
        assert(!replaced.track_ended());
    }

    // WGP-46: missing load music must preserve both the mode and playlist
    // cursor. Pending/load share the same stream without changing its mode.
    GalacticMusicDirector loading_music;
    assert(loading_music.ambient(&ambient, true)->file == "a.mp3");
    auto load = loading_music.battle_load(nullptr);
    assert(!load.stop_music && !load.cue);
    assert(loading_music.mode() == Mode::strategic_ambient);
    assert(loading_music.track_ended()->file == "b.mp3");
    load = loading_music.battle_load(&loading);
    assert(load.stop_music && load.cue && load.cue->mode == Mode::battle_load);
    load = loading_music.battle_load(&loading);
    assert(!load.stop_music && !load.cue);
    loading_music.external_mode(Mode::none);
    assert(loading_music.start(Mode::battle_pending, &loading));
    load = loading_music.battle_load(&loading);
    assert(!load.stop_music && !load.cue && loading_music.mode() == Mode::battle_pending);
    for (const auto mode : {Mode::battle_pending, Mode::battle_load, Mode::scripted}) {
        loading_music.external_mode(mode);
        assert(loading_music.start(mode, &loading));
        load = loading_music.battle_load(nullptr, true, true);
        assert(!load.stop_music && !load.cue && loading_music.mode() == mode);
        load = loading_music.battle_load(&loading, false, true);
        assert(load.stop_music && load.cue && loading_music.mode() == Mode::battle_load);
        load = loading_music.battle_load(&loading, true);
        assert(load.stop_music && !load.cue && loading_music.mode() == Mode::none);
        assert(!loading_music.track_ended());
    }
    loading_music.external_mode(Mode::battle_pending);
    assert(loading_music.start(Mode::battle_pending, &ambient));
    load = loading_music.battle_load(&loading);
    assert(!load.stop_music && load.cue && loading_music.mode() == Mode::battle_load);

    // DEV-43: Retreat at the pending prompt loads no battle and shows no summary. The music state after it must equal the
    // state after a normal end: the strategic playlist is current, in strategic mode, and nothing of the prompt's music is
    // left to queue again.
    const MusicEvent pending{"pending", {"pending.mp3"}, 0.55, 0, 0, true};
    GalacticMusicDirector normal_end;
    assert(normal_end.ambient(&ambient, true)->file == "a.mp3");
    assert(normal_end.start(Mode::battle_pending, &pending));       // the alert
    assert(normal_end.battle_load(&pending).stop_music == false);    // Fight: the same stream carries into the load
    normal_end.external_mode(Mode::tactical);                        // the child battle
    const auto normal_cue = normal_end.ambient(&ambient, true);      // its return
    assert(normal_cue && normal_cue->event == &ambient);
    GalacticMusicDirector retreated;
    assert(retreated.ambient(&ambient, true)->file == "a.mp3");
    assert(retreated.start(Mode::battle_pending, &pending));
    assert(retreated.mode() == Mode::battle_pending);
    const auto released = retreated.prompt_closed(&ambient, true);   // Retreat: the prompt is gone, no battle follows
    assert(!released.stop_music && released.cue && released.cue->event == &ambient);
    assert(released.cue->mode == Mode::strategic_ambient && retreated.mode() == normal_end.mode());
    assert(released.cue->file == normal_cue->file);                  // the same playlist position as the normal end
    assert(!retreated.ambient(&ambient, true));                      // unforced and already playing: no restart
    const auto next_normal = normal_end.track_ended();
    const auto next_retreat = retreated.track_ended();
    assert(next_normal && next_retreat && next_retreat->event == &ambient && next_retreat->file == next_normal->file);
    assert(!retreated.prompt_closed(&ambient, true).cue);            // closed once: a second call changes nothing
    // The prompt's own modes only: ambient, tactical, summary and scripted music are not released.
    for (const auto other : {Mode::strategic_ambient, Mode::tactical, Mode::battle_summary, Mode::scripted,
                             Mode::strategic_win, Mode::strategic_lose, Mode::none}) {
        GalacticMusicDirector unrelated;
        unrelated.external_mode(other);
        const auto result = unrelated.prompt_closed(&ambient, true);
        assert(!result.stop_music && !result.cue && unrelated.mode() == other);
    }
    // A load the player abandoned releases the same way; no strategic sub-mode releases nothing.
    GalacticMusicDirector abandoned;
    assert(abandoned.start(Mode::battle_load, &pending));
    assert(!abandoned.prompt_closed(&ambient, false).cue && abandoned.mode() == Mode::battle_load);
    assert(abandoned.prompt_closed(&ambient, true).cue->mode == Mode::strategic_ambient);
    // No authored strategic event: the prompt's stream must not loop on after the prompt, nor re-queue.
    GalacticMusicDirector silent;
    assert(silent.start(Mode::battle_pending, &pending));
    const auto stopped = silent.prompt_closed(nullptr, true);
    assert(stopped.stop_music && !stopped.cue && silent.mode() == Mode::none && !silent.track_ended());
    // The prompt's own event is the strategic event (a mod): the stream stays, only the mode moves on.
    GalacticMusicDirector shared;
    assert(shared.start(Mode::battle_pending, &ambient));
    const auto kept = shared.prompt_closed(&ambient, true);
    assert(!kept.stop_music && !kept.cue && shared.mode() == Mode::strategic_ambient);

    const std::vector<Field> outcomes{
        {"Music_Event_Strategic_Win", "default_win"},
        {"Music_Event_Strategic_Lose", "default_lose"},
        {"Music_Event_Strategic_Win_Vs_Faction", "Renamed_Opponent, first"},
        {"Music_Event_Strategic_Win_Vs_Faction", "Renamed_Opponent, second"},
        {"Music_Event_Strategic_Lose_Vs_Faction", "Synthetic_Rival,"},
    };
    assert(strategic_result_event(outcomes, true, "renamed_opponent") == "first");
    assert(strategic_result_event(outcomes, true, "unknown") == "default_win");
    assert(strategic_result_event(outcomes, true, "") == "default_win");
    assert(strategic_result_event(outcomes, false, "synthetic_rival").empty());
    assert(strategic_result_event(outcomes, false, "") == "default_lose");
    const std::vector<Field> faction{
        {"SFXEvent_Planet_Gained_Control", "mod_gained"},
        {"SFXEvent_Planet_Lost_Control", "mod_lost"},
        {"SFXEvent_Planet_Revealed", "wrong_table"},
    };
    const std::vector<Field> audio{{"SFXEvent_Planet_Revealed", "mod_revealed"},
        {"SFXEvent_Planet_Capture_Bonus_Reward", "mod_bonus"}};
    assert(galactic_sound_event(GalacticSound::planet_gained, faction, audio) == "mod_gained");
    assert(galactic_sound_event(GalacticSound::planet_lost, faction, audio) == "mod_lost");
    assert(galactic_sound_event(GalacticSound::planet_revealed, faction, audio) == "mod_revealed");
    assert(galactic_sound_event(GalacticSound::capture_bonus, faction, audio) == "mod_bonus");
    assert(galactic_sound_event(GalacticSound::planet_corrupted, faction, audio).empty());
    for (const auto cue : {GalacticSound::planet_gained, GalacticSound::planet_lost,
        GalacticSound::planet_corrupted, GalacticSound::corruption_removed, GalacticSound::enemy_approaching, GalacticSound::planet_revealed,
        GalacticSound::capture_bonus, GalacticSound::population_cap, GalacticSound::credit_cap,
        GalacticSound::mission_added, GalacticSound::construction_options, GalacticSound::starbase_upgraded,
        GalacticSound::enemy_starbase_upgraded, GalacticSound::ally_starbase_upgraded, GalacticSound::blockade,
        GalacticSound::space_battle_pending, GalacticSound::land_battle_pending, GalacticSound::slice_success,
        GalacticSound::slice_failure, GalacticSound::hack_success, GalacticSound::sabotage_success, GalacticSound::invasion_commencing,
        GalacticSound::corruption_commencing}) {
        const std::vector<Field> table{{std::string(galactic_sound_tag(cue)), "authored"}};
        assert(galactic_sound_event(cue, table, table) == "authored");
    }
    // WGEP-96/97, WGP-63: authored speech suppresses the type SFX; nonlocal builders stay silent.
    using Build = GalacticBuildCue;
    const std::vector<Field> spoken{{"Build_Speech_Underway", "speech_go"}, {"Build_Speech_Completed", "speech_done"},
        {"SFXEvent_Build_Started", "sfx_go"}, {"SFXEvent_Build_Complete", "sfx_done"}, {"SFXEvent_Build_Cancelled", "sfx_stop"}};
    auto feedback = galactic_build_feedback(Build::underway, spoken, true);
    assert(feedback.speech == "speech_go" && feedback.sfx.empty());
    feedback = galactic_build_feedback(Build::completed, spoken, true);
    assert(feedback.speech == "speech_done" && feedback.sfx.empty());
    feedback = galactic_build_feedback(Build::stopped, spoken, true);
    assert(feedback.speech.empty() && feedback.sfx == "sfx_stop");
    for (const auto cue : {Build::underway, Build::completed, Build::stopped}) {
        feedback = galactic_build_feedback(cue, spoken, false);
        assert(feedback.speech.empty() && feedback.sfx.empty());
    }
    // WGEP-95: the build countdown's speech requests, by minute, ten-second and second bucket.
    const auto request = [](const float previous, const float remaining) {
        return galactic_build_countdown_request("Count_", previous, remaining);
    };
    assert(request(125.0F, 119.9F) == "Count_2_Minutes" && request(179.0F, 119.9F) == "Count_2_Minutes");
    assert(request(130.0F, 125.0F).empty() && request(61.0F, 60.5F).empty()); // same minute bucket
    assert(request(60.5F, 59.9F) == "Count_60_Seconds");                      // leaving the minutes: the tens bucket changed
    assert(request(35.0F, 29.9F) == "Count_30_Seconds" && request(31.5F, 30.5F).empty());
    assert(request(19.5F, 9.9F) == "Count_10_Seconds");
    assert(request(9.9F, 8.9F) == "Count_9_Seconds" && request(5.9F, 4.9F) == "Count_5_Seconds");
    assert(request(4.9F, 4.5F).empty() && request(4.0F, 4.0F).empty());       // same whole second, or no change
    assert(request(130.0F, 31.0F) == "Count_32_Seconds");                     // a skipped interval makes only the current request
    assert(galactic_build_countdown_request("", 10.0F, 5.0F).empty());       // no prefix, no request
    const std::vector<Field> plain{{"SFXEvent_Build_Complete", "rhd_complete"}};
    feedback = galactic_build_feedback(Build::completed, plain, true);
    assert(feedback.speech.empty() && feedback.sfx == "rhd_complete");
    feedback = galactic_build_feedback(Build::underway, plain, true);
    assert(feedback.speech.empty() && feedback.sfx.empty());
    assert(galactic_build_speech_tag(Build::stopped) == "Build_Speech_Stopped");
    assert(galactic_build_sfx_tag(Build::underway) == "SFXEvent_Build_Started");
    // WGP-181: a loaded transport contributes its actual live passenger,
    // whose XML response participates in ordinary BA-20 ranking.
    namespace gc = eawr::sim::galactic;
    const std::vector<gc::FleetMember> fleet{{10, 100}, {20, 200}};
    gc::MovementSetup movement;
    movement.contents = {{10, {{11, 300}}}, {99, {{12, 400}}}};
    auto members = galactic_fleet_move_members(fleet, &movement);
    assert((members == std::vector<gc::FleetMember>{{10,100},{11,300},{20,200}}));
    const std::vector<Field> transport{{"CategoryMask", "Transport"},
        {"SFXEvent_Fleet_Move", "transport_response"}};
    const std::vector<Field> hero{{"CategoryMask", "LandHero"}, {"Ranking_In_Category", "1"},
        {"SFXEvent_Fleet_Move", "hero_response"}, {"SFXEvent_Move", "hero_move"}};
    const std::vector<Field> ship{{"CategoryMask", "Frigate"}, {"SFXEvent_Move", "ship_move"}};
    const std::vector<std::string> rankings{"Hero", "Frigate", "Transport"};
    const std::vector<Field> masks{{"LandHero", "0x100000000"}, {"SpaceHero", "0x200000000"},
        {"Hero", "0x300000000"}, {"Frigate", "2"}, {"Transport", "4"}};
    const std::map<gc::TypeId, std::vector<Field>> fields{{100,transport},{200,ship},{300,hero}};
    const auto response = [&](const auto& order) {
        std::vector<std::vector<Field>> traits;
        for (const auto& member : galactic_fleet_move_members(order, &movement)) traits.push_back(fields.at(member.type));
        return galactic_fleet_move_event(traits, rankings, masks);
    };
    assert(response(fleet) == "hero_response");
    const std::vector<gc::FleetMember> reversed{{20,200},{10,100}};
    assert(response(reversed) == "hero_response");
    movement.contents.clear(); // No template passenger is invented for an empty transport.
    assert(response(fleet) == "ship_move");
    const std::vector<gc::FleetMember> ordinary{{10,100}};
    assert(response(ordinary) == "transport_response");
    assert(galactic_fleet_move_event({}, rankings, masks).empty());
    assert(galactic_fleet_move_members(fleet, nullptr) == fleet);
    // WGP-181: debug-build captures distinguish an audible hero from a
    // silent passenger whose transport supplies its ordinary move event.
    const std::vector<Field> silent_hero{{"CategoryMask", "LandHero"}, {"Ranking_In_Category", "1"}};
    const std::vector<Field> shuttle{{"CategoryMask", "Transport"},
        {"SFXEvent_Fleet_Move", "Unit_Fleet_Move_Alliance_Shuttle"},
        {"SFXEvent_Move", "Unit_Move_Alliance_Shuttle"}};
    const std::vector<Field> emperor{{"CategoryMask", "LandHero"}, {"Ranking_In_Category", "1"},
        {"SFXEvent_Fleet_Move", "Unit_Fleet_Move_Emperor"}, {"SFXEvent_Move", "emperor_move"}};
    const auto move_event = [&](std::vector<std::vector<Field>> traits) {
        return galactic_fleet_move_event(traits, rankings, masks);
    };
    assert(move_event({silent_hero, shuttle}) == "Unit_Move_Alliance_Shuttle");
    assert(move_event({shuttle, silent_hero}) == "Unit_Move_Alliance_Shuttle");
    assert(move_event({emperor}) == "Unit_Fleet_Move_Emperor");
    assert(move_event({emperor, shuttle, ship}) == "Unit_Fleet_Move_Emperor");
    assert(move_event({ship, shuttle, emperor}) == "Unit_Fleet_Move_Emperor");
    assert(move_event({shuttle}) == "Unit_Fleet_Move_Alliance_Shuttle");
    assert(move_event({silent_hero}).empty());
    assert(move_event({silent_hero, silent_hero}).empty());
    assert(move_event({silent_hero, transport}) == "transport_response"); // Fleet-only fallback.
    assert(move_event({transport, silent_hero}) == "transport_response");
    assert(move_event({silent_hero, ship}) == "ship_move"); // Move-only fallback.
    assert(move_event({ship, silent_hero}) == "ship_move");
    assert(move_event({silent_hero, shuttle, ship}) == "ship_move"); // Rank eligible candidates.
    assert(move_event({ship, shuttle, silent_hero}) == "ship_move");
    auto ordinary_hero = silent_hero;
    ordinary_hero.emplace_back("SFXEvent_Move", "ordinary_hero_move");
    assert(move_event({ordinary_hero, shuttle}) == "ordinary_hero_move");
    assert(move_event({shuttle, ordinary_hero}) == "ordinary_hero_move");
    // The enum file, rather than a fixed Hero alias, controls mod categories.
    const std::vector<std::vector<Field>> mod_members{
        {{"CategoryMask", "customPassenger"}, {"SFXEvent_Fleet_Move", "mod_response"}}};
    const std::vector<std::string> mod_rankings{"customLeader"};
    assert(galactic_fleet_move_event(mod_members, mod_rankings,
        std::vector<Field>{{"customPassenger", "0X8000000000000000"},
                           {"customLeader", "9223372036854775808"}}) == "mod_response");
    assert(galactic_fleet_move_event(mod_members, mod_rankings, {}).empty());
    // Nested flagship/transport contents, with unrelated and repeated identities.
    movement.contents = {{10,{{15,100}}},{15,{{11,300},{10,100}}},{99,{{12,400}}}};
    assert(response(fleet) == "hero_response");
    members = galactic_fleet_move_members(fleet, &movement);
    assert(members.size() == 4 && members[2].type == 300);
    // BA-24 remains on the squadron's leading authored craft, not every live craft.
    gc::MovementType squadron; squadron.type = 100; squadron.squadron = true;
    movement.types.push_back(squadron);
    assert(galactic_fleet_move_members(fleet, &movement) == fleet);
    std::cout << "galactic audio contracts passed\n";
}
