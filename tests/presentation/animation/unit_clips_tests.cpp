// Unit clip contracts (#81): the retail clip naming rule, the Death_Clone
// entry a destroyed unit uses, the death clip's timing and its sampled pose. The file names
// below are the FoC death-clone clips the M2 roster uses; no asset is read.

#include "../../support/check.hpp"
#include "eawr/presentation/animation/s_foil.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace clips = eawr::presentation::animation;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAILED: ");
}

void test_table() {
    expect(clips::clip_type_names.size() == 119, "the retail table has 119 types");
    expect(clips::clip_type_names[clips::clip_types::idle] == "IDLE", "type 0 is IDLE");
    expect(clips::clip_type_names[clips::clip_types::space_idle] == "SPACE_IDLE", "type 1 is SPACE_IDLE");
    expect(clips::clip_type_names[clips::clip_types::move] == "MOVE", "type 2 is MOVE");
    expect(clips::clip_type_names[clips::clip_types::attack] == "ATTACK", "type 5 is ATTACK");
    expect(clips::clip_type_names[clips::clip_types::attack_idle] == "ATTACKIDLE", "type 6 is ATTACKIDLE");
    expect(clips::clip_type_names[clips::clip_types::die] == "DIE", "type 7 is DIE");
    expect(clips::clip_type_names[clips::clip_types::deploy] == "DEPLOY", "type 25 is DEPLOY");
    expect(clips::clip_type_names[clips::clip_types::undeploy] == "UNDEPLOY", "type 26 is UNDEPLOY");
    std::set<std::string_view> unique(clips::clip_type_names.begin(), clips::clip_type_names.end());
    expect(unique.size() == clips::clip_type_names.size(), "no two types share a name");
}

void test_model_clip_paths() {
    const std::set<std::string> files{
        "data/art/models/rv_corvette_d_die_00.ala",
        "data/art/models/rv_nebulonb_d_die_00.ala",
        "data/art/models/rv_nebulonb_d_death_00.ala",
        "data/art/models/rv_xwing_deploy_00.ala",
        "data/art/models/rv_xwing_undeploy_00.ala",
        "data/art/models/w_test_idle_00.ala",
        "data/art/models/w_test_idle_01.ala",
        "data/art/models/w_test_idle_03.ala",
        "data/art/models/w_other_move_00.ala",
    };
    const auto exists = [&](const std::string& path) { return files.contains(path); };
    const auto die = clips::model_clip_paths("DATA\\ART\\MODELS\\RV_Corvette_D.ALO", clips::clip_types::die, exists);
    expect(die == std::vector<std::string>{"data/art/models/rv_corvette_d_die_00.ala"},
           "the corvette death clone finds its DIE clip, path lowered and slashes forward");
    const auto nebulon = clips::model_clip_paths("data/art/models/rv_nebulonb_d.alo", clips::clip_types::die, exists);
    expect(nebulon == std::vector<std::string>{"data/art/models/rv_nebulonb_d_die_00.ala"},
           "a _death_ file is no DIE clip");
    expect(clips::model_clip_paths("data/art/models/rv_xwing.alo", clips::clip_types::deploy, exists).size() == 1,
           "the X-wing has one DEPLOY clip");
    expect(clips::model_clip_paths("data/art/models/rv_xwing.alo", clips::clip_types::attack, exists).empty(),
           "the X-wing has no ATTACK clip");
    expect(clips::model_clip_paths("data/art/models/w_test.alo", clips::clip_types::idle, exists).size() == 2,
           "variants stop at the first missing index");
    expect(clips::model_clip_paths("data/art/models/w_test.alo", clips::clip_types::move, exists,
                                   "W_Other.alo").size() == 1,
           "an animation override name replaces the model stem");
    expect(clips::model_clip_paths("data/art/models/w_test.ala", clips::clip_types::idle, exists).empty(),
           "a path that is no model has no clips");
    expect(clips::model_clip_paths("data/art/models/w_test.alo", 119, exists).empty(), "a type past the table");
}

void test_parse_clip_name() {
    const auto die = clips::parse_clip_name("Data\\Art\\Models\\RV_Corvette_D_DIE_00.ALA");
    expect(die.size() == 1 && die[0] == clips::ClipName{"data/art/models/rv_corvette_d.alo", clips::clip_types::die, 0},
           "the corvette death clip belongs to rv_corvette_d.alo");
    const auto turn = clips::parse_clip_name("data/art/models/ev_at-aa_turnr_half_00.ala");
    expect(!turn.empty() && turn[0].model_path == "data/art/models/ev_at-aa.alo" && turn[0].type == 23,
           "TURNR_HALF is read before a shorter type name");
    const auto attack = clips::parse_clip_name("data/art/models/ei_vader_attack_01.ala");
    expect(attack.size() == 1 && attack[0].type == clips::clip_types::attack && attack[0].index == 1,
           "an ATTACK variant keeps its index");
    const auto ambiguous = clips::parse_clip_name("data/art/models/x_attackidle_00.ala");
    expect(ambiguous.size() == 1 && ambiguous[0].type == clips::clip_types::attack_idle,
           "ATTACKIDLE is one type, ATTACK needs its own underscore");
    const auto both = clips::parse_clip_name("data/art/models/x_move_idle_00.ala");
    expect(both.size() == 1 && both[0].model_path == "data/art/models/x_move.alo",
           "MOVE_IDLE is no type; the model is x_move");
    expect(clips::parse_clip_name("data/art/models/nb_basepad_deploy.ala").empty(),
           "a clip without a two-digit index is never loaded");
    expect(clips::parse_clip_name("data/art/models/ub_turretmst50_idle00.ala").empty(),
           "an index without its underscore is never loaded");
    expect(clips::parse_clip_name("data/art/models/x_idle_00.alo").empty(), "a model file is no clip");
    expect(clips::parse_clip_name("data/art/models/_idle_00.ala").empty(), "an empty base is no model");
}

void test_death_clone_type() {
    const std::vector<std::string> corvette{"Damage_Normal, Corellian_Corvette_Death_Clone"};
    expect(clips::death_clone_type(corvette) == "Corellian_Corvette_Death_Clone", "the Damage_Normal entry");
    const std::vector<std::string> several{" Damage_Force_Lightning , A", "damage_misc,B", "Damage_Normal ,\tC "};
    expect(clips::death_clone_type(several) == "C", "Damage_Normal wins, whitespace trimmed");
    const std::vector<std::string> misc{"Damage_Fire, A", "Damage_Misc, B"};
    expect(clips::death_clone_type(misc) == "B", "Damage_Misc is the fallback");
    const std::vector<std::string> none{"Damage_Fire, A", "Damage_Normal", "Damage_Normal, "};
    expect(!clips::death_clone_type(none), "no usable entry");

    // UA-07: a known kind takes its own entry, then Damage_Misc. Damage_Normal never stands in for it.
    const std::vector<std::string> trooper{"Damage_Normal, Fallen", "damage_crush , Flat", "Damage_Fire, Burnt", "Damage_Fire, Second"};
    expect(clips::death_clone_type(trooper, "Damage_Crush") == "Flat" && clips::death_clone_type(trooper, "Damage_Fire") == "Burnt"
        && clips::death_clone_type(trooper) == "Fallen", "the killing blow's own entry wins");
    expect(!clips::death_clone_type(trooper, "Damage_Force_Lightning"), "no entry for the kind and no Damage_Misc");
    expect(clips::death_clone_type(several, "Damage_Crush") == "B", "Damage_Misc stands in for a kind without an entry");

    // UA-07: entries of one damage type are alternatives; the draw picks among them and never leaves the group.
    const std::vector<std::string> walker{"Damage_Normal, Fall_0", "Damage_Misc, Other", "Damage_Normal, Fall_1",
        "damage_normal , Fall_2"};
    expect(clips::death_clone_types(walker) == std::vector<std::string>{"Fall_0", "Fall_1", "Fall_2"},
           "all Damage_Normal entries are alternatives");
    expect(clips::death_clone_type(walker, {}, 0) == "Fall_0" && clips::death_clone_type(walker, {}, 1) == "Fall_1"
        && clips::death_clone_type(walker, {}, 2) == "Fall_2" && clips::death_clone_type(walker, {}, 5) == "Fall_2",
        "the draw reaches every alternative");
    expect(clips::death_clone_type(walker, "Damage_Fire", 7) == "Other", "a single fallback entry needs no draw");
    expect(clips::death_leftover_type(walker, "Walker", false, true, true, false, {}, 1) == "Fall_1",
           "the drawn alternative is what the unit leaves");
    const std::vector<std::string> ship{"Damage_Normal, Quiet", "Damage_Normal, Loud", "Damage_Misc, Debris"};
    expect(clips::wreck_effect_key(ship, "Hull", {}, 0) == "quiet"
        && clips::wreck_effect_key(ship, "Hull", {}, 3) == "loud"
        && clips::wreck_effect_key(ship, "Hull", "Damage_Fire", 3) == "debris"
        && clips::wreck_effect_key(none, "Hull", {}, 3) == "hull",
        "UA-17: explosion and sound use the selected wreck, including a silent one, then the own-type fallback");
    expect(clips::death_clone_types(none).empty(), "no usable entry, no alternative");
    // The walkers list three falls for one kind: the draw picks among those alone.
    const std::vector<std::string> falls{"Damage_Cable_Attack, Tripped", "Damage_Normal, A", "Damage_Normal, B", "Damage_Normal, C"};
    expect(clips::death_clone_type(falls) == "A" && clips::death_clone_type(falls, {}, 1) == "B"
        && clips::death_clone_type(falls, {}, 5) == "C" && clips::death_clone_type(falls, {}, 6) == "A", "the draw picks a fall");
    expect(clips::death_clone_type(falls, "Damage_Cable_Attack", 5) == "Tripped", "one entry leaves nothing to draw");
}

// UA-13: a destroyed unit with no usable entry leaves its own type behind.
void test_death_leftover_type() {
    const std::vector<std::string> listed{"Damage_Normal, Wreck"};
    const std::vector<std::string> none;
    expect(clips::death_leftover_type(listed, "Station", false, true, true, false) == "Wreck", "the listed clone wins");
    expect(clips::death_leftover_type(none, "Station", false, false, true, false) == "Station",
           "no entry and no Remove_Upon_Death: the station stays as its own type");
    const std::vector<std::string> burnt{"Damage_Normal, Wreck", "Damage_Fire, Ash"};
    expect(clips::death_leftover_type(burnt, "Trooper", true, true, true, false, "Damage_Fire") == "Ash"
        && clips::death_leftover_type(burnt, "Trooper", true, true, true, false, "Damage_Crush") == "Trooper"
        && clips::death_leftover_type(burnt, "Trooper", true, true, true, false) == "Wreck",
        "UA-07: the kind's entry, else the unit's own type");
    expect(!clips::death_leftover_type(none, "Fighter", false, true, true, false), "Remove_Upon_Death leaves nothing");
    expect(!clips::death_leftover_type(none, "Squadron", false, false, false, false), "a type without a model leaves nothing");
    expect(clips::death_leftover_type(none, "Trooper", true, true, false, false) == "Trooper", "infantry fall as themselves");
    expect(!clips::death_leftover_type(none, "Battle_Station", false, false, true, true),
           "a tactical super weapon leaves nothing");
}

void test_death_frame() {
    // The corvette death clip: rv_corvette_d_die_00 at 30 fps; 90 playable frames here.
    const clips::DeathPlayback held{.blend_ticks = 15, .persistence_ticks = std::nullopt, .fade_ticks = 8};
    const auto start = clips::death_frame(held, 90, 30, 0, 30);
    expect(start && start->position == clips::ClipPosition{0, 30} && start->blend_from == 1.0F && start->shown,
           "the clip starts at frame 0 blending in");
    const auto half = clips::death_frame(held, 90, 30, 15, 30);
    expect(half && half->position.position == 15U * 30U && half->blend_from == 0.0F, "the blend ends at 0.5 s");
    const auto quarter = clips::death_frame(held, 90, 30, 3, 30);
    expect(quarter && quarter->blend_from > 0.79F && quarter->blend_from < 0.81F, "the blend weight falls linearly");
    const auto end = clips::death_frame(held, 90, 30, 90, 30);
    const auto later = clips::death_frame(held, 90, 30, 100000, 30);
    expect(end && later && end->position.position == 90U * 30U && later->position == end->position,
           "the clip holds its last frame");
    expect(later && later->shown, "without a persistence duration the clone stays");
    // A 5 fps clip on a 30 Hz clock ends on the first tick at or past its end.
    const auto slow = clips::death_frame(held, 7, 5, 41, 30);
    const auto slow_end = clips::death_frame(held, 7, 5, 42, 30);
    expect(slow && slow->position.position == 41U * 5U && slow_end && slow_end->position.position == 7U * 30U,
           "a slow clip reaches its end exactly");
    // The M2 stations: Death_Persistence_Duration 34 s, the default 0.25 s fade.
    const clips::DeathPlayback station{.blend_ticks = 15, .persistence_ticks = 34U * 30U, .fade_ticks = 8};
    const auto shown = clips::death_frame(station, 90, 30, 90 + 34 * 30 + 7, 30);
    const auto gone = clips::death_frame(station, 90, 30, 90 + 34 * 30 + 8, 30);
    expect(shown && shown->shown && gone && !gone->shown, "the clone is gone once its fade has run out");
    expect(clips::death_end_tick(station, 90, 30, 30) == 90U + 34U * 30U + 8U && !clips::death_end_tick(held, 90, 30, 30),
           "the tick it is gone from, and none for a clone that stays");
    // UA-17: the AT-AT's first fall (280 playable frames) with 15 s and no fade.
    const clips::DeathPlayback walker{.blend_ticks = 15, .persistence_ticks = 450U, .fade_ticks = 0};
    const auto lying = clips::death_frame(walker, 280, 30, 729, 30);
    const auto blown = clips::death_frame(walker, 280, 30, 730, 30);
    expect(lying && lying->shown && blown && !blown->shown && clips::death_end_tick(walker, 280, 30, 30) == 730U,
           "a wreck with an end explosion leaves without a fade");
    expect(!clips::death_frame(held, 90, 0, 0, 30) && !clips::death_frame(held, 90, 30, 0, 0), "zero rates");
    const clips::DeathPlayback huge{.blend_ticks = 0, .persistence_ticks = ~std::uint64_t{0}, .fade_ticks = 1};
    expect(!clips::death_frame(huge, 90, 30, 0, 30), "a persistence past 64 bits");
    expect(clips::seconds_to_ticks(0.5, 30) == 15U && clips::seconds_to_ticks(0.25, 30) == 8U
               && clips::seconds_to_ticks(34.0, 30) == 1020U,
           "seconds round to the nearest tick");
    // TC-05: the binary32 product decides near a tie, up or down.
    expect(clips::seconds_to_ticks(1.05, 30) == 31U && clips::seconds_to_ticks(2.05, 30) == 62U
               && clips::seconds_to_ticks(8.15, 30) == 244U && clips::seconds_to_ticks(8.45, 30) == 254U,
           "TC-05: seconds round in binary32");
    expect(!clips::seconds_to_ticks(-1.0, 30) && !clips::seconds_to_ticks(1.0e300, 30), "negative or huge seconds");
    // A clone whose clip did not start: its persistence runs from its appearance (#363 review 2).
    const clips::DeathPlayback posed{.blend_ticks = 15, .persistence_ticks = 60U, .fade_ticks = 8};
    const auto still = clips::death_frame(posed, 0, 30, 67, 30);
    const auto faded = clips::death_frame(posed, 0, 30, 68, 30);
    expect(still && still->shown && still->position.position == 0U && faded && !faded->shown,
           "a posed clone fades after its persistence from the frame it appeared");
    const auto kept = clips::death_frame(held, 0, 30, 100000, 30);
    expect(kept && kept->shown, "a posed clone without a persistence duration stays");
}

void test_death_start() {
    // #363 review 2: Specific_Death_Anim_Type names the clip type; Remove_Upon_Death alone removes
    // a clone whose clip does not start (death handling).
    expect(clips::clip_type_index("DIE") == clips::clip_types::die && clips::clip_type_index(" die\t") == clips::clip_types::die,
           "DIE, case and blanks ignored");
    expect(clips::clip_type_index("Crushed") && clips::clip_type_names[*clips::clip_type_index("Crushed")] == "CRUSHED",
           "another death type");
    expect(!clips::clip_type_index("NOT_A_TYPE") && !clips::clip_type_index(""), "a name not in the table");
    expect(clips::death_clip_variant(3, std::nullopt, 7) == 1U, "no declared index: the draw modulo the variants");
    expect(clips::death_clip_variant(3, 2U, 7) == 2U, "the declared Specific_Death_Anim_Index");
    expect(!clips::death_clip_variant(3, 3U, 7), "a declared index past the last variant does not start");
    expect(!clips::death_clip_variant(0, std::nullopt, 7) && !clips::death_clip_variant(0, 0U, 7), "no clip of the type");
    expect(clips::death_start(true, true) == clips::DeathStart::clip
               && clips::death_start(true, false) == clips::DeathStart::clip,
           "a started clip plays whatever Remove_Upon_Death says");
    expect(clips::death_start(false, true) == clips::DeathStart::removed, "no clip with Remove_Upon_Death: removed");
    expect(clips::death_start(false, false) == clips::DeathStart::pose, "no clip without Remove_Upon_Death: kept posed");
}

void test_clone_attached_art() {
    // UA-12, the BFC / Remake Star Destroyer clone: the clone type lists a dummy-art hardpoint whose
    // Model_To_Attach (a whole hull) hangs on the bone `Decal_Attach_04`; the DIE clip hides that bone
    // at its last frame and the art must go with it, or the hull stays on the map.
    std::vector<clips::BonePose> pose(3);
    pose[0].visible = true;   // root
    pose[1].visible = true;   // a piece bone
    pose[2].visible = true;   // the attach bone, before the clip hides it
    constexpr std::uint32_t attach_bone = 2U;
    expect(clips::attached_art_shown(attach_bone, pose), "a clone's art shows while its bone is visible");
    pose[2].visible = false;  // the DIE clip's last frame
    expect(!clips::attached_art_shown(attach_bone, pose),
           "a clone's art leaves with its bone: no hull is left on the map");
    pose[1].visible = false;
    pose[2].visible = true;
    expect(clips::attached_art_shown(attach_bone, pose), "another bone hidden does not hide the art");
    pose[2].visible = false;
    expect(!clips::attached_art_shown(attach_bone, pose),
           "an intact mount is hidden when its bone is hidden");
    expect(clips::attached_art_shown(std::nullopt, pose), "art without an attach bone shows");
    expect(clips::attached_art_shown(7U, pose), "a bone the pose does not hold shows");
    expect(clips::attached_art_shown(attach_bone, std::span<const clips::BonePose>{}),
           "a clone not yet sampled shows its art");
}

// One bone moving along x from 0 to 10 over one playable frame at 1 fps; its
// bind pose sits at the origin.
std::optional<clips::Player> synthetic_death_player() {
    eawr::assets::Bone root;
    root.name = "root";
    root.parent = -1;
    root.visible = true;
    root.relative_transform = {1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    eawr::assets::Model model;
    // UA-14: bone 0 takes no track; the clip drives bone 1.
    model.bones = {root, root};
    model.bones[1].name = "moving";
    model.bones[1].parent = 0;
    eawr::assets::AnimationTrack track;
    track.bone_index = 1;
    track.bone_name = "moving";
    track.translation_interpolation = eawr::assets::Interpolation::linear;
    track.scale_interpolation = eawr::assets::Interpolation::linear;
    track.rotation_interpolation = eawr::assets::Interpolation::spherical;
    track.samples = {
        {{0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, {0.0F, 0.0F, 0.0F, 1.0F}, true},
        {{10.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}, {0.0F, 0.0F, 0.0F, 1.0F}, true},
    };
    eawr::assets::Animation animation;
    animation.source.logical_path = "synthetic_die_00.ala";
    animation.stored_frame_count = 2;
    animation.playable_frame_count = 1;
    animation.frames_per_second = 1.0F;
    animation.duration_seconds = 1.0F;
    animation.tracks.push_back(track);
    auto player = clips::Player::create(model, &animation);
    if (!player) return std::nullopt;
    return std::move(player.value());
}

void test_sample_death_frame() {
    const auto player = synthetic_death_player();
    expect(player.has_value(), "the synthetic death clip binds");
    if (!player) return;
    const auto x_at = [&](const clips::DeathFrame& frame) -> std::optional<float> {
        const auto pose = clips::sample_death_frame(*player, frame);
        if (!pose) return std::nullopt;
        return pose.value().bones[1].model_asset[12];
    };
    const auto near = [](const std::optional<float> value, const float expected) {
        return value && std::abs(*value - expected) < 0.0001F;
    };
    expect(near(x_at({clips::ClipPosition{15, 30}, 0.0F}), 5.0F), "no blend: the clip position alone");
    expect(near(x_at({clips::ClipPosition{15, 30}, 0.5F}), 2.5F), "half blended in from the bind pose");
    expect(near(x_at({clips::ClipPosition{30, 30}, 1.0F}), 0.0F), "fully blended: the bind pose");
    expect(!clips::sample_death_frame(*player, {clips::ClipPosition{1, 0}, 0.5F}), "zero subdivisions fail");

    // Interrupt a live transition at x=8. Blending from bind would submit x=0 on the first frame.
    const auto source = synthetic_death_player();
    expect(source && player->blend_compatible(*source), "same skeleton for live and death clips");
    if (!source) return;
    const auto live = source->sample_blend(30, *source, 18, 30, 0.5F);
    expect(live && near(live.value().bones[1].skin_asset[12], 8.0F), "interrupted live pose");
    if (!live) return;
    clips::Pose output;
    const auto transition = [&](const std::uint64_t position, const float weight, const float x) {
        return player->sample_transition(position, 30, live.value().bones, weight, output)
            && near(output.bones[1].model_asset[12], x) && near(output.bones[1].skin_asset[12], x)
            && player->sampled(output);
    };
    expect(transition(0, 1.0F, 8.0F), "first frame preserves the submitted stance");
    expect(transition(6, 0.5F, 5.0F), "mid-blend combines the stance with the advancing death clip");
    expect(transition(12, 0.0F, 4.0F), "the authored clip takes over at the blend boundary");
    expect(!player->sample_transition(31, 30, live.value().bones, 1.0F, output), "invalid death sample still fails");
}

// UA-06: the S-foil clips' rate, the held last frame and the mirrored start of a switch.
void test_s_foils() {
    constexpr double tick_rate = 30.0;
    const clips::SFoilClip deploy{31, 30.0};
    const clips::SFoilClip undeploy{31, 30.0};
    const auto frame = [&](const clips::SFoil& foil, const double tick) { return clips::s_foil_frame(foil, deploy, tick, tick_rate); };

    const clips::SFoil parked{};
    const auto folding = clips::s_foil_switched(parked, deploy, true, 100.0, tick_rate, 1.0);
    expect(folding.on && folding.started && !folding.alternate && folding.start_frame == 0, "the first switch starts DEPLOY at frame 0");
    expect(frame(folding, 100.0) == 0.0 && frame(folding, 110.5) == 10.5 && frame(folding, 130.0) == 30.0, "rate 1 plays the clip's own rate");
    expect(frame(folding, 500.0) == 30.0, "the clip holds its last playable frame");
    expect(frame(folding, 90.0) == 0.0, "a tick before the switch shows the start frame");

    const auto twice = clips::s_foil_switched(parked, deploy, true, 100.0, tick_rate, 2.0);
    expect(frame(twice, 110.0) == 20.0 && frame(twice, 115.0) == 30.0, "Deployment_Anim_Rate 2 plays the clip in half the time");
    const auto stopped = clips::s_foil_switched(parked, deploy, true, 100.0, tick_rate, -1.0);
    expect(frame(stopped, 200.0) == 0.0, "a rate below zero holds the start frame");

    // Switched off after 10 of 31 frames: 20 frames remain after the shown one, so UNDEPLOY starts at 20.
    const auto opening = clips::s_foil_switched(folding, deploy, false, 110.0, tick_rate, 1.0);
    expect(!opening.on && opening.started && opening.alternate && opening.start_frame == 20, "a switch mirrors the remaining frames");
    expect(clips::s_foil_frame(opening, undeploy, 115.0, tick_rate) == 25.0, "the mirrored clip runs on from its start frame");
    expect(clips::s_foil_switched(twice, deploy, false, 110.0, tick_rate, 2.0).start_frame == 10, "the mirror follows the running clip's rate");
    expect(clips::s_foil_switched(folding, deploy, false, 400.0, tick_rate, 1.0).start_frame == 0, "a finished clip mirrors to frame 0");
}

} // namespace

int main() {
    test_table();
    test_model_clip_paths();
    test_parse_clip_name();
    test_death_clone_type();
    test_death_leftover_type();
    test_death_frame();
    test_death_start();
    test_clone_attached_art();
    test_sample_death_frame();
    test_s_foils();
    if (failures != 0) {
        std::cerr << failures << " unit clip contract(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "unit clip contracts passed\n";
    return EXIT_SUCCESS;
}
