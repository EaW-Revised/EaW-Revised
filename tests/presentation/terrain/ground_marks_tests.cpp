#include "eawr/data/xml.hpp"
#include "eawr/presentation/terrain/ground_marks.hpp"
#include "../../support/check.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace eawr;
using namespace eawr::presentation::terrain;

testing::Checker checks;
void expect(const bool condition, const std::string& message) { checks.check(condition, message, std::cerr); }
bool near(const double a, const double b, const double tolerance = 1e-4) { return std::abs(a - b) <= tolerance; }

data::XmlNode field(std::string name, std::string text) {
    data::XmlNode node;
    node.name = std::move(name);
    node.raw_text = std::move(text);
    return node;
}
data::XmlNode entry(std::string element, std::string name, std::vector<data::XmlNode> children) {
    data::XmlNode node;
    node.name = std::move(element);
    data::XmlAttribute attribute;
    attribute.name = "Name";
    attribute.value = std::move(name);
    node.attributes.push_back(std::move(attribute));
    node.children = std::move(children);
    return node;
}
data::XmlNode root(std::string element, std::vector<data::XmlNode> children) {
    data::XmlNode node;
    node.name = std::move(element);
    node.children = std::move(children);
    return node;
}

GroundMarkData sample() {
    GroundMarkData data;
    read_decal_kinds(root("TerrainDecals", {
        entry("Decal", "Scorch", {field("Intensity", "0.4"), field("Scale", "20, 30"), field("UV_Slot", "0,3,   1,3"),
            field("Fadeout_Time", "10"), field("Random_Rotate", "Yes"), field("Random_Size_Offset", "0.2"),
            field("Render_Mode", "diffuse_alpha")}),
        entry("Decal", "Print", {field("Intensity", "0.65"), field("Scale", "25, 25"), field("UV_Slot", "2.7,1.2"),
            field("Fadeout_Time", "0"), field("Render_Mode", "DECAL_BUMP_ALPHA")}),
        entry("Decal", "Faint", {field("Intensity", "0.2"), field("Scale", "50, 50"), field("UV_Slot", "0,0")}),
        entry("Decal", "Blank", {field("Scale", "40")}),
        entry("Decal", "scorch", {field("Intensity", "1")}),
    }), data);
    read_track_kinds(root("DynamicTracks", {
        entry("DynamicTrack", "Tread", {field("width", "5.0f"), field("segment_length", "7"), field("opacity", "1"),
            field("fade_begin_distance", "200.0"), field("fade_end_distance", "280.0"),
            field("fade_distance_per_second", "10.0"), field("Render_Mode", "DECAL_BUMP_ALPHA"),
            field("min_geometry_lod", "0.25"), field("texture_name", "w_tank_track_01.tga")}),
        entry("DynamicTrack", "Soft", {field("segment_length", "10"), field("min_geometry_lod", "0.9")}),
    }), data);
    read_surface_triggers(root("EnumDefinition", {field("SCORCH_TRIGGER", "0"), field("TRACK_TRIGGER", "1"),
        field("PRINT_TRIGGER", "2"), field("SOFT_TRIGGER", "3")}), data);
    read_surface_mark_effects(root("SurfaceEffects", {
        entry("SurfaceFX", "Scorch_Trigger", {
            entry("Surface_Settings", "default", {field("Decal_Name", "Scorch")}),
            entry("Surface_Settings", "water", {field("Decal_Name", "NONE")})}),
        entry("SurfaceFX", "Track_Trigger", {
            entry("Surface_Settings", "default", {field("Dynamic_Track_Name", "Tread"),
                field("Dynamic_Track_Left_Bone", "Tread_L"), field("Dynamic_Track_Right_Bone", "Tread_R")}),
            entry("Surface_Settings", "concrete", {field("Dynamic_Track_Name", "none"),
                field("Dynamic_Track_Left_Bone", "Other_L")})}),
        entry("SurfaceFX", "Print_Trigger", {
            entry("Surface_Settings", "dirt", {field("Decal_Name", "Faint")}),
            entry("Surface_Settings", "default", {field("Decal_Name", "Print")})}),
        entry("SurfaceFX", "Soft_Trigger", {entry("Surface_Settings", "default", {field("Dynamic_Track_Name", "Soft")})}),
        entry("SurfaceFX", "Not_A_Trigger", {entry("Surface_Settings", "default", {field("Decal_Name", "Scorch")})}),
    }), data);
    return data;
}

void readers() {
    const auto data = sample();
    const auto* scorch = data.decal("scorch");
    expect(scorch && near(scorch->intensity, 0.4) && near(scorch->width, 20) && near(scorch->height, 30),
           "LGM-03: Intensity and Scale are read; the first of two same-named decals stays");
    expect(scorch && scorch->uv_slots.size() == 2 && near(scorch->uv_slots[1][0], 1) && near(scorch->uv_slots[1][1], 3),
           "LGM-03: UV_Slot reads column, row pairs");
    expect(scorch && scorch->random_rotate && scorch->render_mode == 7, "LGM-03: Random_Rotate and Render_Mode");
    expect(scorch && scorch->size_variation == 0.0F, "LGM-03: Random_Size_Offset 0.2 reads as no: no size variation");
    const auto* blank = data.decal("BLANK");
    expect(blank && near(blank->width, 40) && near(blank->height, 100) && blank->uv_slots.empty()
               && near(blank->intensity, 1) && near(blank->fadeout_seconds, 10) && blank->render_mode == 0
               && blank->slot_scale == 1 && !blank->permanent,
           "LGM-03: one Scale number sets the width; the defaults stay");
    expect(!data.notes.empty(), "LGM-02: the second same-named decal and the entry without a trigger are noted");

    GroundMarkData yes;
    read_decal_kinds(root("TerrainDecals", {entry("Decal", "Y", {field("Random_Size_Offset", "Yes"),
        field("UV_Slot", "1,2,3"), field("UV_Slot", "4,5"), field("Intensity", "TBD"),
        entry("Nested", "", {field("Fadeout_Time", "3")})})}), yes);
    const auto* y = yes.decal("y");
    expect(y && y->size_variation > 0.0F && y->size_variation < 1e-40F, "LGM-03: yes gives the smallest positive variation");
    expect(y && y->uv_slots.size() == 2 && near(y->uv_slots[1][0], 4), "LGM-03: UV_Slot appends; a lone last number drops");
    expect(y && near(y->intensity, 1), "LGM-02: TBD changes nothing");
    expect(y && near(y->fadeout_seconds, 3), "LGM-02: a nested field is read as the entry's own");

    const auto* tread = data.track("TREAD");
    expect(tread && near(tread->half_width, 5) && near(tread->segment_length, 7) && tread->render_mode == 12
               && near(tread->min_geometry_lod, 0.25) && tread->texture == "W_TANK_TRACK_01.TGA",
           "LGM-04: track fields read, 5.0f as 5");
    const auto* soft = data.track("soft");
    expect(soft && near(soft->half_width, 20) && near(soft->opacity, 1) && soft->render_mode == 2
               && near(soft->fade_begin_distance, 40) && near(soft->fade_end_distance, 80)
               && near(soft->fade_distance_per_second, 20),
           "LGM-04: track defaults");
    const auto noted = [&](const std::string& text) {
        for (const auto& note : data.notes)
            if (note.find(text) != std::string::npos) return true;
        return false;
    };
    expect(noted("DynamicTrack SOFT: no fade_begin_distance") && !noted("DynamicTrack TREAD: no")
               && !noted("DynamicTrack SOFT: no segment_length"),
           "LGM-04: a missing fade field is noted, an authored one not");

    const auto* effect = data.effect("scorch_trigger");
    expect(effect && effect->surfaces[2].decal == "SCORCH" && effect->surfaces[4].decal.empty()
               && effect->surfaces[mark_surface_hidden].decal.empty() && effect->surfaces[16].decal == "SCORCH",
           "LGM-05: DEFAULT sets every surface but 17; water says NONE");
    const auto* track = data.effect("TRACK_TRIGGER");
    expect(track && track->surfaces[5].track.empty() && track->surfaces[5].left_bone == "OTHER_L"
               && track->surfaces[0].left_bone == "TREAD_L" && track->surfaces[1].track == "TREAD",
           "LGM-05: a surface block overrides its own surface only");
    const auto* print = data.effect("Print_Trigger");
    expect(print && print->surfaces[2].decal == "PRINT", "LGM-05: a later DEFAULT block overwrites an earlier surface block");
    expect(!data.effect("Not_A_Trigger") && !data.effect("Unknown"), "LGM-02: no trigger, no entry");

    GroundMarkData replaced = data;
    read_surface_mark_effects(root("SurfaceEffects", {entry("SurfaceFX", "SCORCH_TRIGGER", {
        entry("Surface_Settings", "space", {field("Decal_Name", "Print")})})}), replaced);
    const auto* later = replaced.effect("scorch_trigger");
    expect(later && later->surfaces[2].decal.empty() && later->surfaces[0].decal.empty(),
           "LGM-02/05: a later entry replaces the earlier; SPACE is no surface");

    GroundMarkData constants;
    expect(constants.decal_slot_count == 16, "LGM-07: Master_Decal_Slot_Count defaults to 16");
    read_decal_slot_count(root("GameConstants", {field("Other", "3")}), constants);
    expect(constants.decal_slot_count == 16 && constants.notes.size() == 1, "LGM-07: a missing slot count is noted");
    constants.notes.clear();
    read_decal_slot_count(root("GameConstants", {field("Master_Decal_Slot_Count", "64")}), constants);
    expect(constants.decal_slot_count == 64, "LGM-07: Master_Decal_Slot_Count is read");
}

MarkPlacement at(const float x, const float y, const std::int32_t surface = 2) {
    MarkPlacement placement;
    placement.position = {x, y, 0.0F};
    placement.surface = surface;
    return placement;
}

void decals() {
    const auto data = sample();
    const auto& scorch = *data.effect("SCORCH_TRIGGER");
    {
        GroundMarks marks;
        expect(!marks.play(data, scorch, at(0, 0), {false, false, 2}), "LGM-06: off screen lays nothing");
        expect(!marks.play(data, scorch, at(0, 0), {true, true, 2}), "LGM-06: a fogged point lays nothing");
        expect(!marks.play(data, scorch, at(0, 0), {true, false, 0}), "LGM-06: graphics detail 0 lays nothing");
        expect(!marks.play(data, scorch, at(0, 0, 4), {}), "LGM-06: the water block says NONE");
        expect(marks.decals().empty(), "LGM-06: no decal yet");
        expect(marks.play(data, scorch, at(0, 0), {}), "LGM-06: on screen on dirt lays the decal");
        expect(marks.play(data, scorch, at(1, 1), {}), "LGM-07: one covering decal does not stop a second");
        expect(!marks.play(data, scorch, at(2, 0), {}), "LGM-07: two covering decals stop a third");
        expect(marks.play(data, scorch, at(40, 0), {}), "LGM-07: away from both, a third is laid");
        expect(marks.decals().size() == 3, "LGM-07: three decals");
        const GroundDecal* first = marks.decals().empty() ? nullptr : &marks.decals().front();
        expect(first && first->kind == "SCORCH" && near(first->width, 20) && near(first->height, 30)
                   && first->slot_row == 3 && (first->slot_column == 0 || first->slot_column == 1) && first->slot_count == 16,
               "LGM-07: the decal keeps the kind's size and one of its slots");
        expect(first && first->angle >= -6.2831855F && first->angle <= 6.2831855F,
               "LGM-07: a random rotation within [-2pi, 2pi]");
        expect(first && near(first->opacity(0.0), 0.4) && near(first->opacity(5.0), 0.2) && first->expired(10.5)
                   && !first->expired(10.0) && first->opacity(10.5) == 0.0F,
               "LGM-08: opacity falls linearly over the fade-out time, then the decal expires");
        marks.advance(5.0);
        expect(near(marks.clock(), 1.0), "LGM-09: one render step adds at most 1 s");
        for (int step = 0; step < 9; ++step) marks.advance(1.0);
        expect(marks.decals().size() == 3, "LGM-08: at 10 s nothing has expired yet");
        marks.advance(0.5);
        expect(marks.decals().empty(), "LGM-08: expired decals are dropped");
        expect(marks.play(data, scorch, at(0, 0), {}), "LGM-08: an expired decal covers nothing");
    }
    {
        GroundMarks marks;
        const auto& faint = *data.decal("FAINT");
        expect(marks.place_decal(data, faint, at(0, 0)) && marks.place_decal(data, faint, at(0, 0))
                   && marks.place_decal(data, faint, at(0, 0)),
               "LGM-07: decals fainter than 0.3 never cover");
        expect(!marks.place_decal(data, *data.decal("BLANK"), at(0, 0)), "LGM-07: no UV_Slot, no decal");
        auto high = at(100, 100);
        high.position[2] = 26.6F;
        expect(!marks.place_decal(data, faint, high), "LGM-07: more than 0.53 x the larger size above the ground");
        high.position[2] = 26.4F;
        high.ground_height = 0.0F;
        expect(marks.place_decal(data, faint, high) && near(marks.decals().back().center[2], 0.0),
               "LGM-07: within the bound the decal lies on the ground");
        auto facing = at(300, 0);
        facing.x_axis = {0.0F, -2.0F, 0.0F};
        const auto& print = *data.decal("PRINT");
        expect(marks.place_decal(data, print, facing) && near(marks.decals().back().angle, -1.5707963),
               "LGM-07: without Random_Rotate the angle is the X axis heading");
        const GroundDecal* printed = marks.decals().empty() ? nullptr : &marks.decals().back();
        expect(printed && printed->slot_column == 2 && printed->slot_row == 1 && printed->render_mode == 12,
               "LGM-07: slot column and row truncate toward zero");
        expect(printed && near(printed->opacity(1000.0), 0.65) && !printed->expired(1000.0),
               "LGM-08: a fade-out time of 0 never fades");
        expect(printed && printed->contains(1000.0, 300.0F + 12.0F, 0.0F)
                   && !printed->contains(1000.0, 300.0F + 13.0F, 0.0F),
               "LGM-07: the rectangle covers half its size each way");
    }
    {
        GroundMarks one(7), two(7);
        for (int index = 0; index < 4; ++index) {
            static_cast<void>(one.play(data, scorch, at(static_cast<float>(index) * 50.0F, 0), {}));
            static_cast<void>(two.play(data, scorch, at(static_cast<float>(index) * 50.0F, 0), {}));
        }
        bool same = one.decals().size() == two.decals().size();
        for (std::size_t index = 0; same && index < one.decals().size(); ++index)
            same = one.decals()[index].angle == two.decals()[index].angle
                && one.decals()[index].slot_column == two.decals()[index].slot_column;
        expect(same, "LGM-16: one seed, the same marks");
    }
}

void track_points() {
    const auto data = sample();
    GroundMarks marks;
    const auto& effect = *data.effect("SOFT_TRIGGER");
    UnitTrackState state;
    const auto clear = [](const std::array<float, 3>&) { return false; };
    UnitMarkFrame frame;
    frame.surface = 2;
    for (int step = 0; step <= 4; ++step) {
        frame.position = {static_cast<float>(step) * 4.0F, 0.0F, 0.0F};
        marks.update_unit(data, effect, state, frame, clear);
    }
    const auto* track = state.left ? marks.track(*state.left) : nullptr;
    expect(track && track->kind == "SOFT", "LGM-11: the first frame starts a track");
    expect(track && track->points.size() == 3 && near(track->points[1][0], 10) && near(track->points[2][0], 16),
           "LGM-12: points every segment length, the short last segment replaced");
    expect(track && near(track->distance, 16) && near(track->distances[1], 10), "LGM-12: distances along the line");
    expect(track && track->point_opacity(2) == 0.0F && near(track->point_opacity(0), 1.0), "LGM-13: the newest point is 0");

    GroundTrack fading;
    fading.segment_length = 10.0F;
    fading.opacity = 0.5F;
    fading.fade_begin_distance = 40.0F;
    fading.fade_end_distance = 80.0F;
    fading.fade_distance_per_second = 20.0F;
    for (int step = 0; step <= 10; ++step) fading.add_point({static_cast<float>(step) * 10.0F, 0.0F, 0.0F});
    expect(fading.points.size() == 12 && near(fading.points[10][0], 100) && near(fading.points[11][0], 100)
               && near(fading.distance, 100),
           "LGM-12: 10-unit steps; the inserted point on the new point leaves the new point twice");
    // Every step here lands on its new point, so each point from the third on once lay over a zero-length segment.
    expect(fading.mitred.size() == 12 && fading.mitred[1] == 0 && fading.mitred[2] == 1 && fading.mitred[10] == 1
               && fading.point_opacity(6) == 0.0F,
           "LGM-17: a point laid out over a zero-length segment keeps the corner mark and its quads start at 0");
    GroundTrack smooth = fading;
    std::fill(smooth.mitred.begin(), smooth.mitred.end(), std::uint8_t{0});
    expect(near(smooth.point_opacity(6), 0.5) && near(smooth.point_opacity(5), 0.5 * (1.0 - 0.15625))
               && near(smooth.point_opacity(3), 0.5 * 0.15625) && near(smooth.point_opacity(2), 0.0),
           "LGM-13: smoothstep between the fade distances");
    fading.add_point({130.0F, 0.0F, 0.0F});
    expect(fading.points.size() == 15 && near(fading.points[11][0], 110) && near(fading.points[12][0], 120)
               && near(fading.points[13][0], 130) && near(fading.distance, 130),
           "LGM-12: the zero-length last segment goes; a long step is cut into segments");
}

void unit_tracks() {
    const auto data = sample();
    const auto& effect = *data.effect("TRACK_TRIGGER");
    const auto clear = [](const std::array<float, 3>&) { return false; };
    GroundMarks marks;
    UnitTrackState state;
    UnitMarkFrame frame;
    frame.surface = 2;
    const auto bones = [&](const float x) {
        frame.position = {x, 0.0F, 0.0F};
        frame.bones = std::array<std::array<float, 3>, 2>{{{x, 3.0F, 0.5F}, {x, -3.0F, 0.5F}}};
    };
    for (int step = 0; step < 15; ++step) {
        bones(static_cast<float>(step) * 7.0F);
        marks.update_unit(data, effect, state, frame, clear);
    }
    const auto* left = state.left ? marks.track(*state.left) : nullptr;
    const auto* right = state.right ? marks.track(*state.right) : nullptr;
    expect(left && right && marks.tracks().size() == 2, "LGM-10: two bones, two tracks");
    expect(left && !left->points.empty() && near(left->points.back()[1], 3) && near(left->points.back()[2], 0.5)
               && right && !right->points.empty() && near(right->points.back()[1], -3),
           "LGM-10: the tracks follow the bones");
    expect(left && left->points.size() == 16, "LGM-12: one point every 7 units, the newest twice");

    frame.surface = 5;
    bones(105.0F);
    marks.update_unit(data, effect, state, frame, clear);
    expect(!state.left && !state.right && marks.tracks().size() == 2 && marks.tracks()[0].released
               && marks.tracks()[1].released,
           "LGM-11: onto concrete (NONE) both tracks are released and none starts");
    frame.surface = 2;
    bones(112.0F);
    marks.update_unit(data, effect, state, frame, clear);
    expect(state.left && state.right && marks.tracks().size() == 4, "LGM-11: back on dirt, new tracks start");

    bones(119.0F);
    marks.update_unit(data, effect, state, frame, [](const std::array<float, 3>&) { return true; });
    expect(!state.left && !state.right, "LGM-11: a fogged point releases the track and starts none");

    frame.bones.reset();
    frame.position = {0.0F, 0.0F, 30.0F};
    frame.ground_height = 0.0F;
    frame.cull_half_height = 10.0F;
    marks.update_unit(data, effect, state, frame, clear);
    const GroundTrack* air = state.left ? marks.track(*state.left) : nullptr;
    expect(air && !state.right && air->kind == "TREAD" && !air->points.empty() && near(air->points.back()[2], 0.0),
           "LGM-10: without bones one track on the ground; off the ground the DEFAULT track");
    const auto before_restart = marks.tracks().size();
    const auto first_air = state.left;
    frame.surface = 5;
    marks.update_unit(data, effect, state, frame, clear);
    const GroundTrack* concrete = state.left ? marks.track(*state.left) : nullptr;
    expect(concrete && concrete->kind == "TREAD", "LGM-10: off the ground concrete still uses DEFAULT");
    const GroundTrack* old_air = first_air ? marks.track(*first_air) : nullptr;
    expect(state.left && first_air && *state.left != *first_air && old_air && old_air->released
               && marks.tracks().size() == before_restart + 1,
           "LGM-11: off the ground over dirt or concrete the track restarts every frame");

    UnitTrackState hidden;
    frame.position = {0.0F, 0.0F, 0.0F};
    frame.model_hidden = true;
    frame.surface = 2;
    marks.update_unit(data, effect, hidden, frame, clear);
    expect(!hidden.left && hidden.previous_surface == mark_surface_hidden, "LGM-10: a hidden model uses surface 17: no track");
    frame.model_hidden = false;
    frame.graphics_detail = 0;
    UnitTrackState off;
    marks.update_unit(data, effect, off, frame, clear);
    expect(!off.left && off.previous_surface == 2, "LGM-10: graphics detail 0 lays no track");
    frame.graphics_detail = 2;
    frame.environment_detail = 0.5F;
    UnitTrackState soft;
    marks.update_unit(data, *data.effect("SOFT_TRIGGER"), soft, frame, clear);
    expect(!soft.left, "LGM-11: below min_geometry_lod no track starts");

    marks.release_unit(state);
    expect(!state.left && !marks.tracks().empty() && marks.tracks().back().released, "LGM-10: a unit's tracks are released when its effect ends");
    const auto count = marks.tracks().size();
    for (int step = 0; step < 40; ++step) marks.advance(1.0);
    expect(marks.tracks().size() < count, "LGM-13/14: faded released tracks are dropped");
    bool all_released_gone = true;
    for (const auto& track : marks.tracks()) all_released_gone = all_released_gone && !track.released;
    expect(all_released_gone, "LGM-14: only tracks still held remain");
}

} // namespace

int main() {
    readers();
    decals();
    track_points();
    unit_tracks();
    return checks.finish();
}
