#include "eawr/presentation/audio/land_ability_cues.hpp"
#include "eawr/presentation/audio/land_sfx.hpp"

#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace audio = eawr::presentation::audio;
namespace tactical = eawr::sim::tactical;
using Cue = const audio::SfxEvent*;
using Slots = std::map<std::uint32_t, Cue>;
struct Sounds final {
    Slots fire, detonate, detonate_armor;
    Cue engine_idle{}, engine_moving{}, self_destruct_blast{};
};
int failures{};
void expect(const bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    ++failures;
}

void weapons() {
    audio::SfxEvent body, cannon, impact, splash, armor, block, absorb;
    Sounds sounds{};
    sounds.fire = {{tactical::object_weapon, &body}, {2, &cannon}, {4, &body}};
    sounds.detonate = {{tactical::object_weapon, &impact}, {2, &splash}};
    sounds.detonate_armor = {{2, &armor}, {tactical::object_weapon, nullptr}};
    tactical::CombatEvent event{};
    event.kind = tactical::CombatEventKind::weapon_fired;
    event.weapon = 2;
    event.target_hardpoint = 4;
    expect(audio::land_weapon_sound(sounds, event, false) == &cannon, "fire follows the source slot, even at a hidden target");
    event.weapon = 4;
    expect(audio::land_weapon_sound(sounds, event, true) == &body, "prepared parent fallback on a second mount");
    event.weapon = 1;
    expect(!audio::land_weapon_sound(sounds, event, true), "gap in mount list stays silent");
    event.weapon = tactical::object_weapon;
    expect(audio::land_weapon_sound(sounds, event, true) == &body, "object weapon");
    event.kind = tactical::CombatEventKind::projectile_hit;
    event.outcome = tactical::hit_outcome_armor_reduced;
    expect(audio::land_weapon_sound(sounds, event, true) == &impact, "missing armor cue uses the ordinary impact");
    event.weapon = 2;
    expect(audio::land_weapon_sound(sounds, event, true) == &armor, "armor cue follows the firing mount");
    expect(!audio::land_weapon_sound(sounds, event, false), "no contact through fog");
    event.outcome = tactical::hit_outcome_shield_absorbed;
    expect(audio::land_weapon_sound(sounds, event, true) == &splash, "shield leaves the ordinary cue");
    event.outcome = tactical::hit_outcome_redirected;
    expect(!audio::land_weapon_sound(sounds, event, true), "silent block suppresses detonation");
    expect(audio::land_weapon_sound(sounds, event, true, &block) == &block, "defender's block replaces the impact");
    expect(audio::land_weapon_sound(sounds, event, true, &block, &absorb) == &block, "a block never plays the absorb cue");
    event.outcome = tactical::hit_outcome_redirected | tactical::hit_outcome_absorbed;
    expect(audio::land_weapon_sound(sounds, event, true, &block, &absorb) == &absorb, "WABS-07: a healing absorb plays its own cue");
    expect(!audio::land_weapon_sound(sounds, event, true, &block), "WABS-07: a healing absorb without a cue is silent");
    event.outcome = tactical::hit_outcome_redirected;
    event.absorbed_full = true;
    expect(!audio::land_weapon_sound(sounds, event, true, &block, &absorb), "WABS-07: a full-health absorb is silent");
    event.absorbed_full = false;
    tactical::Projectile shot{};
    shot.id = 18;
    shot.weapon = event.weapon;
    shot.reflected = true;
    shot.profile_key = tactical::ProjectileProfileKey{41, event.weapon, tactical::ProjectileProfileKind::ordinary, 0};
    const std::vector<tactical::Projectile> flights{shot};
    expect(audio::land_launcher_type(event, 35, flights) == 41, "reflected hit retains the original gun");
    event.kind = tactical::CombatEventKind::projectile_expired;
    expect(!audio::land_weapon_sound(sounds, event, true), "expiry cannot double as contact");
    expect(audio::land_launcher_type(event, 35, flights) == 35, "expiry matches by projectile ID");
    event.target = shot.id;
    expect(audio::land_launcher_type(event, 35, flights) == 41, "reflected expiry");
    audio::LandTerminals created;
    const audio::Vec3 at{1.25, 3.5, 0.0};
    created.emplace(71, at);
    created.emplace(71, at);
    expect(!audio::take_land_terminal(created, 72, at)
        && !audio::take_land_terminal(created, 71, {0, 0, 0}), "wrong projectile or pose cannot spend a receipt");
    expect(audio::take_land_terminal(created, 71, at) && audio::take_land_terminal(created, 71, at)
        && !audio::take_land_terminal(created, 71, at), "one terminal per created particle, including coincident shots");
}

void visibility_and_time() {
    const tactical::TacticalSnapshot snapshot(3, {{3, 1, false, false}, {9, 2, false, false}}, {}, {});
    const auto bit = audio::land_listener_bit(snapshot, 9);
    expect(bit == 2 && !audio::land_listener_bit(snapshot, 5), "use observer row and fail closed for absent player");
    tactical::TacticalInstance visible{};
    visible.visible_to = bit;
    auto hidden = visible;
    hidden.visible_to = 1;
    expect(audio::land_sound_body(&visible, nullptr, bit, true) == &visible, "lethal impact and death use prior pose");
    expect(!audio::land_sound_body(&hidden, nullptr, bit, true), "unseen death");
    expect(!audio::land_sound_body(&visible, nullptr, bit, false), "removal alone cannot authorize an old pose");
    expect(!audio::land_sound_body(&visible, &hidden, bit, false), "no last sighting after entering fog");
    expect(audio::land_sound_body(&hidden, &visible, bit, false) == &visible, "reappearance");
    visible.script_hidden = true;
    expect(!audio::land_sound_visible(&visible, bit), "hidden by script");
    visible.script_hidden = false;
    visible.stealth_invisible = true;
    expect(!audio::land_sound_visible(&visible, bit), "stealth");
    std::optional<std::uint64_t> cursor;
    expect(audio::advance_land_sfx(cursor, 0, false) && !audio::advance_land_sfx(cursor, 0, false), "begin once");
    expect(audio::advance_land_sfx(cursor, 4, false) && !audio::advance_land_sfx(cursor, 3, false), "no backward duplicate");
    expect(!audio::advance_land_sfx(cursor, 5, true) && !audio::advance_land_sfx(cursor, 5, false)
        && audio::advance_land_sfx(cursor, 6, false), "pause consumes the delivery without catch-up");
}

void movement() {
    audio::SfxEvent idle, moving;
    Sounds sounds{};
    sounds.engine_idle = &idle;
    sounds.engine_moving = &moving;
    tactical::TacticalInstance before{}, after{};
    after.fixed_transform.rows[2][3] = eawr::sim::math::Fixed::from_raw(17);
    expect(audio::land_engine_sound(sounds, &before, after) == &idle, "terrain height alone is not travel");
    after.fixed_transform.rows[0][3] = eawr::sim::math::Fixed::from_raw(1);
    expect(audio::land_engine_sound(sounds, nullptr, after) == &idle, "first placement");
    expect(audio::land_engine_sound(sounds, &before, after) == &moving, "actual body displacement");
    after.durability.emplace().engines_online = false;
    expect(!audio::land_engine_sound(sounds, &before, after), "disabled engine");
    Cue active{};
    std::vector<Cue> starts, stops;
    for (const Cue cue : std::vector<Cue>{&idle, &idle, &moving, &moving, nullptr, nullptr, &moving})
        audio::switch_land_loop(active, cue, [&](Cue old) { stops.push_back(old); }, [&](Cue next) { starts.push_back(next); });
    expect(starts == std::vector<Cue>{&idle, &moving, &moving} && stops == std::vector<Cue>{&idle, &moving},
        "loops change once, retire and resume");
}

// WLAB-85: each ability cue sounds once, and a released target slams when it is down again.
void ability_cues() {
    using Row = tactical::LandAbilityCue;
    using Moment = Row::Moment;
    using Kind = tactical::AbilityKind;
    using Sound = audio::LandAbilityCues::Sound;
    using Heard = std::vector<std::pair<Sound, std::uint64_t>>;
    expect(audio::land_transition_services(0.75) == 23 && audio::land_transition_services(2.0) == 60
        && audio::land_transition_services(0.0) == 0 && audio::land_transition_services(-1.0) == 0, "authored seconds round up to services");

    std::vector<tactical::TacticalInstance> bodies(2);
    bodies[0].entity_id = 7;
    bodies[1].entity_id = 9;
    const audio::LandAbilityCues::Transitions down{10, 20};
    std::vector<Row> rows;
    const auto add = [&](const std::uint64_t tick, const Moment moment, const Kind kind, const std::uint64_t object) {
        Row row;
        row.tick = tick;
        row.moment = moment;
        row.kind = kind;
        row.object = object;
        rows.push_back(row);
    };
    audio::LandAbilityCues reader;
    const auto read = [&](const std::uint64_t completed) {
        Heard heard;
        reader.visit(completed, rows, bodies, down, [&](const Sound sound, const Row& cue) { heard.emplace_back(sound, cue.object); });
        return heard;
    };
    add(4, Moment::activated, Kind::stun, 7);
    expect(read(5).empty(), "a reader that starts late replays nothing");
    add(5, Moment::activated, Kind::force_telekinesis, 7);
    add(5, Moment::lifted, Kind::force_telekinesis, 9);
    expect(read(6) == Heard{{Sound::activate, 7}, {Sound::lift, 9}}, "a cue sounds on the first snapshot that has it");
    expect(read(6).empty() && read(7).empty(), "a listed cue does not sound again");
    add(8, Moment::damaged, Kind::force_telekinesis, 9);
    add(20, Moment::succeeded, Kind::tactical_bribe, 7);
    add(21, Moment::refused, Kind::tactical_bribe, 7);
    add(22, Moment::contaminated, Kind::radioactive_contaminate, 0);
    add(23, Moment::summoned, Kind::summon, 9);
    expect(read(30) == Heard{{Sound::damage, 9}, {Sound::succeed, 7}, {Sound::refuse, 7}, {Sound::contaminate, 0}, {Sound::summon, 9}},
        "a stalled frame misses no cue");

    add(30, Moment::released, Kind::force_telekinesis, 9);
    add(30, Moment::released, Kind::none, 7);
    expect(read(40).empty(), "a released target is still coming down");
    expect(read(41) == Heard{{Sound::slam, 9}}, "a held target slams one telekinesis time after its release");
    expect(read(50).empty() && read(51) == Heard{{Sound::slam, 7}} && read(52).empty(), "a shaken structure uses its own time");

    add(60, Moment::released, Kind::force_telekinesis, 9);
    add(65, Moment::lifted, Kind::force_telekinesis, 9);
    expect(read(66).empty() && read(90).empty(), "a target taken again on its way down neither slams nor starts a second loop");
    add(90, Moment::released, Kind::force_telekinesis, 9);
    add(100, Moment::lifted, Kind::force_telekinesis, 9);
    expect(read(101) == Heard{{Sound::slam, 9}, {Sound::lift, 9}}, "a target that is down slams before it is taken again");
    add(110, Moment::released, Kind::force_telekinesis, 9);
    bodies.pop_back();
    expect(read(130).empty(), "a target that is gone does not slam");
}

void self_destruct() {
    struct Payload final { std::uint32_t object{}; };
    struct Ability final { std::string type, spawned_object; std::optional<Payload> land_payload; };
    struct Type final { std::vector<Ability> abilities; };
    const auto object = [](std::vector<Ability> abilities) { return std::string(audio::land_self_destruct_object(Type{std::move(abilities)})); };
    expect(object({{"SPRINT", "Other", Payload{3}}, {"SELF_DESTRUCT", "Blast", Payload{7}}}) == "Blast", "the self-destruct names its own object");
    expect(object({{"SPRINT", "Other", Payload{3}}}).empty() && object({{"SELF_DESTRUCT", "Steam", {}}}).empty()
        && object({{"SELF_DESTRUCT", "Steam", Payload{}}}).empty(), "an ability without a blast has no blast object");

    audio::SfxEvent blast;
    Sounds sounds{};
    sounds.self_destruct_blast = &blast;
    tactical::TacticalInstance body{};
    expect(!audio::land_self_destruct_sound(sounds, body), "a body without the ability");
    tactical::AbilityStatus sprint{}, countdown{};
    sprint.kind = tactical::AbilityKind::sprint;
    sprint.active = true;
    sprint.total_frames = 60;
    countdown.kind = tactical::AbilityKind::self_destruct;
    body.abilities = {sprint, countdown};
    expect(!audio::land_self_destruct_sound(sounds, body), "a countdown that never started");
    body.abilities[1].active = true;
    body.abilities[1].total_frames = 60;
    body.abilities[1].remaining_frames = 1;
    expect(!audio::land_self_destruct_sound(sounds, body), "a shot during the countdown is no blast");
    body.abilities[1].remaining_frames = 0;
    expect(audio::land_self_destruct_sound(sounds, body) == &blast, "the tick that ends the countdown is the blast");
    sounds.self_destruct_blast = nullptr;
    expect(!audio::land_self_destruct_sound(sounds, body), "a silent blast object");
}
} // namespace

int main() {
    weapons();
    visibility_and_time();
    movement();
    ability_cues();
    self_destruct();
    return failures ? 1 : 0;
}
