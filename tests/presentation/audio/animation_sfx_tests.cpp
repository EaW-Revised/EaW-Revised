#include "eawr/presentation/audio/animation_sfx.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
namespace audio = eawr::presentation::audio;
int failures{};
void expect(const bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    ++failures;
}

// Rows copied from the stock FoC AnimationSFXMaps.txt (walker clips).
constexpr const char* stock =
    "SOUND\tev_at-at_move_00\t3145\tUnit_Anim_AT_AT_Walk_Hydraulics\n"
    "SURFACE\tev_at-at_move_00\t7946\tAT_AT_FOOTPRINT\tP_FootPuff_L02\n"
    "SOUND\tev_at-at_move_00\t8146\tUnit_Anim_AT_AT_Walk_Hydraulics\n"
    "SURFACE\tev_at-at_move_00\t2911\tAT_AT_FOOTPRINT\tP_Footpuff_R01\n"
    "\n"
    "SOUND\tev_at-st_idle_01\t69\tVehicle_Anim_Motor\n"
    "SOUND\tev_at-st_idle_01\t6519\tVehicle_Anim_Motor\n"
    "SOUND\tai_rancor_pound_attack_00 2000\tRancor_Damage_Vehicle_SFX\n"
    "BOGUS\tev_at-st_move_00\t1\tNope\n"
    "SOUND\tev_at-st_move_00\tabc\tNope\n";

std::vector<std::string> crossed(const audio::AnimationSfxMap& map, const char* clip, const audio::AnimationClipSpan span) {
    std::vector<std::string> names;
    const auto found = map.find(clip);
    if (found == map.end()) return names;
    audio::animation_sfx_crossed(found->second, span, 1024,
        [&](const audio::AnimationSfxRow& row) { names.push_back((row.surface ? "surface:" : "sound:") + row.name); });
    return names;
}

constexpr std::int64_t frame(const double frames) { return static_cast<std::int64_t>(frames * 1024.0); }

void parsing() {
    std::size_t skipped{};
    const auto map = audio::parse_animation_sfx_maps(stock, &skipped);
    expect(skipped == 2, "an unknown kind and a malformed time are skipped, blank lines are not counted");
    expect(map.size() == 3, "rows group by lowercase clip stem");
    const auto& odd = map.at("ai_rancor_pound_attack_00");
    expect(odd.size() == 1 && odd[0].time == 2000 && odd[0].key == "rancor_damage_vehicle_sfx",
        "a space before the time is a separator, as the stock row needs");
    const auto& rows = map.at("ev_at-at_move_00");
    expect(rows.size() == 4 && rows[0].time == 2911 && rows[0].surface && rows[0].bone == "P_Footpuff_R01",
        "rows are ordered by time and keep the SURFACE bone");
    expect(rows[1].time == 3145 && !rows[1].surface && rows[1].name == "Unit_Anim_AT_AT_Walk_Hydraulics", "sound row");
}

void crossing() {
    const auto map = audio::parse_animation_sfx_maps(stock);
    // 2911 is 29.11 frames; a walker advancing from frame 29 to 30 plants its foot.
    expect(crossed(map, "ev_at-at_move_00", {frame(29.0), frame(30.0)}) == std::vector<std::string>{"surface:AT_AT_FOOTPRINT"},
        "the footstep fires on the tick that passes its time");
    expect(crossed(map, "ev_at-at_move_00", {frame(30.0), frame(31.0)}).empty(), "and only once");
    expect(crossed(map, "ev_at-at_move_00", {frame(31.0), frame(32.0)}) == std::vector<std::string>{"sound:Unit_Anim_AT_AT_Walk_Hydraulics"},
        "hydraulics at 31.45");
    // Exactly on the boundary: (from, to] fires at `to`, not at `from`.
    constexpr std::int64_t hydraulics = 3145 * 1024 / 100;
    expect(crossed(map, "ev_at-at_move_00", {frame(31.0), hydraulics}).size() == 1, "boundary included at the end");
    expect(crossed(map, "ev_at-at_move_00", {hydraulics, hydraulics + 40}).empty(), "boundary excluded at the start");
    // A loop of 161 frames re-enters at zero: both ends of the seam are seen, in playback order.
    const auto wrapped = crossed(map, "ev_at-at_move_00", {frame(80.0), frame(30.0)});
    expect(wrapped == (std::vector<std::string>{"sound:Unit_Anim_AT_AT_Walk_Hydraulics", "surface:AT_AT_FOOTPRINT"}),
        "a wrapped span covers the tail of the clip, then its head up to the new position");
    expect(crossed(map, "ev_at-at_move_00", {frame(79.5), frame(160.0)}).size() == 1, "row at 81.46 inside the tail");
    // A clip started at its first frame fires a row at time zero; a restart point mid-clip does not.
    const auto zero = audio::parse_animation_sfx_maps("SOUND\tx_move_00\t0\tStart\n");
    expect(crossed(zero, "x_move_00", {-1, 0}).size() == 1, "time zero fires on a clip's first sample");
    expect(crossed(zero, "x_move_00", {0, 10}).empty(), "but not again");
}

void ownership() {
    expect(audio::animation_clip_of_model("ev_at-at_move_00", "ev_at-at"), "walker clip belongs to its model");
    expect(!audio::animation_clip_of_model("ev_at-at_move_00", "ev_at"), "a shorter model name does not own another's clips");
    expect(!audio::animation_clip_of_model("ev_at-at", "ev_at-at"), "stem must continue after the underscore");
}

void surfaces() {
    audio::SurfaceSounds sounds;
    sounds.by_surface = {{"default", "Dirt"}, {"grass", "Grass"}, {"snow", "Snow"}, {"concrete", "Concrete"},
        {"water", "Water"}, {"mud", ""}};
    const auto name = [&](const std::int32_t surface) {
        const auto* found = audio::surface_sound_name(sounds, surface);
        return found ? *found : std::string{};
    };
    // WLEN-32 numbers, as LandTerrain::surface_at reports them.
    expect(name(1) == "Grass" && name(3) == "Snow" && name(4) == "Water" && name(5) == "Concrete",
        "each terrain surface uses its own row");
    expect(name(0) == "Dirt" && name(2) == "Dirt" && name(8) == "Dirt" && name(-1) == "Dirt" && name(99) == "Dirt",
        "default, unauthored, unknown and custom surfaces use the default row");
    expect(name(6).empty(), "an authored NONE is silence, not the default row");
    sounds.by_surface.clear();
    expect(!audio::surface_sound_name(sounds, 0), "no sound authored");
}

void deployment() {
    // A deploy clip's rows: from its first sample on, and nothing once the pose holds.
    const auto map = audio::parse_animation_sfx_maps("SOUND\tev_spmat_deploy_00\t100\tUnit_SPMAT_Deploy_Start\n");
    const auto first = audio::animation_clip_span(false, 0, 2 * 1024, true);
    expect(first && crossed(map, "ev_spmat_deploy_00", *first).size() == 1, "the first deploy sample plays the rows passed");
    expect(!audio::animation_clip_span(true, 2 * 1024, 2 * 1024, true), "a held deployed pose passes nothing");
    const auto step = audio::animation_clip_span(true, 0, 512, true);
    expect(step && step->from == 0 && step->to == 512, "a running clip passes what it advanced");
    const auto restarted = audio::animation_clip_span(true, 900, 100, false);
    expect(restarted && restarted->from == -1, "a clip that does not loop and moves back was restarted");
}
// The viewer plays only idle_00 today. A walker playing idle_01 (101 frames, looping) gets its motor from these rows.
void idle_motor() {
    const auto map = audio::parse_animation_sfx_maps("SOUND\tev_at-st_idle_01\t69\tVehicle_Anim_Motor\n"
                                                     "SOUND\tev_at-st_idle_01\t6519\tVehicle_Anim_Motor\n");
    constexpr std::int64_t clip = 100 * 1024;
    std::int64_t before = 0;
    std::size_t played = 0;
    bool continues = false;
    // Two loops at one frame per tick.
    for (std::int64_t tick = 0; tick <= 200; ++tick) {
        const std::int64_t now = (tick * 1024) % clip;
        if (const auto span = audio::animation_clip_span(continues, before, now, true))
            played += crossed(map, "ev_at-st_idle_01", *span).size();
        before = now;
        continues = true;
    }
    expect(played == 4, "both motor rows play once in each idle_01 loop");
}
} // namespace

int main() {
    parsing();
    crossing();
    ownership();
    surfaces();
    deployment();
    idle_motor();
    return failures == 0 ? 0 : 1;
}
