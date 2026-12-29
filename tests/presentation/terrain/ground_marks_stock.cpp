#include "eawr/data/xml.hpp"
#include "eawr/presentation/terrain/ground_marks.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../support/check.hpp"
#include "../../support/env.hpp"

#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace eawr;
template<class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
bool near(const double a, const double b) { return std::abs(a - b) <= 1e-4; }
} // namespace

// LGM-C1..C5 on the installed FoC data.
int main() {
    using namespace presentation::terrain;
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) return 77;
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto tables = load_ground_marks(filesystem);
    testing::Checker checks;
    for (const auto& note : tables.notes) std::cerr << "note: " << note << '\n';

    checks.check(tables.decals.size() == 19 && tables.tracks.size() == 11, "19 decal kinds and 11 track kinds", std::cerr);
    checks.check(tables.decal_slot_count == 16, "Master_Decal_Slot_Count keeps 16", std::cerr);
    const auto* tiny = tables.decal("EXPLOSION_SCORCH_TINY");
    checks.check(tiny && near(tiny->width, 10) && near(tiny->height, 10) && near(tiny->intensity, 0.33)
                     && near(tiny->fadeout_seconds, 10) && tiny->random_rotate && tiny->uv_slots.size() == 2
                     && tiny->render_mode == 7 && tiny->size_variation == 0.0F,
                 "EXPLOSION_SCORCH_TINY", std::cerr);
    const auto* bump = tables.track("Track_Bump");
    checks.check(bump && near(bump->half_width, 5) && near(bump->segment_length, 7) && bump->render_mode == 12
                     && near(bump->fade_begin_distance, 200) && near(bump->fade_end_distance, 280),
                 "Track_Bump", std::cerr);
    const auto* footprint = tables.track("Footprint_Bump");
    checks.check(footprint && near(footprint->min_geometry_lod, 0.9) && near(footprint->half_width, 3),
                 "Footprint_Bump, the infantry footprints", std::cerr);

    // The particle a projectile leaves on dirt names the tiny scorch mark.
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    const auto particle = loaded.catalog.resolve("Projectile_Dirt_Collide", data::Category::game_object);
    checks.check(static_cast<bool>(particle), "Projectile_Dirt_Collide resolves", std::cerr);
    const auto trigger = particle ? scorch_mark_trigger(particle.value()) : std::nullopt;
    checks.check(trigger == "EXPLOSION_SCORCH_MARK_TINY", "Projectile_Dirt_Collide leaves the tiny scorch mark", std::cerr);
    const auto* scorch = trigger ? tables.effect(*trigger) : nullptr;
    checks.check(scorch != nullptr, "the scorch trigger has its SurfaceFX entry", std::cerr);
    if (!scorch || !tiny || !bump) return 1;

    // LGM-C1, C2, C3.
    GroundMarks marks;
    MarkPlacement at;
    at.surface = 2;
    checks.check(marks.play(tables, *scorch, at, {}) && marks.decals().size() == 1
                     && near(marks.decals()[0].opacity(0.0), 0.33) && near(marks.decals()[0].opacity(5.0), 0.165),
                 "LGM-C1: the tiny scorch mark on dirt", std::cerr);
    at.surface = 4;
    checks.check(!marks.play(tables, *scorch, at, {}), "LGM-C2: nothing on water", std::cerr);
    at.surface = 2;
    checks.check(marks.play(tables, *scorch, at, {}) && !marks.play(tables, *scorch, at, {}) && marks.decals().size() == 2,
                 "LGM-C3: two marks on one spot, not three", std::cerr);
    for (int step = 0; step < 11; ++step) marks.advance(1.0);
    checks.check(marks.decals().empty(), "LGM-C1: gone after 10 s of terrain clock", std::cerr);
    // LGM-02: the stock water block sits inside the default block and still names the water surface only.
    const auto* medium = tables.effect("EXPLOSION_SCORCH_MARK_MEDIUM");
    checks.check(medium && medium->surfaces[2].decal == "EXPLOSION_SCORCH_MED" && medium->surfaces[4].decal.empty(),
                 "the stock medium scorch mark: its decal on dirt, none on water", std::cerr);

    // LGM-C4, C5: a tank with Generic_Track.
    const auto* tread = tables.effect("GENERIC_TRACK");
    checks.check(tread && tread->surfaces[0].left_bone == "TREAD_L" && tread->surfaces[0].right_bone == "TREAD_R"
                     && tread->surfaces[2].track == "TRACK_BUMP" && tread->surfaces[5].track.empty(),
                 "Generic_Track: Tread_L, Tread_R, Track_Bump, none on concrete", std::cerr);
    if (!tread) return checks.finish();
    UnitTrackState state;
    UnitMarkFrame frame;
    frame.surface = 2;
    const auto clear = [](const std::array<float, 3>&) { return false; };
    for (int step = 0; step <= 20; ++step) {
        const float x = static_cast<float>(step) * 5.0F;
        frame.position = {x, 0.0F, 0.0F};
        frame.bones = std::array<std::array<float, 3>, 2>{{{x, 6.0F, 0.0F}, {x, -6.0F, 0.0F}}};
        marks.update_unit(tables, *tread, state, frame, clear);
    }
    const auto* left = state.left ? marks.track(*state.left) : nullptr;
    checks.check(left && state.right && left->kind == "TRACK_BUMP" && left->points.size() >= 14,
                 "LGM-C4: two Track_Bump tracks over 100 units", std::cerr);
    frame.surface = 5;
    marks.update_unit(tables, *tread, state, frame, clear);
    checks.check(!state.left && !state.right && marks.tracks().size() == 2 && marks.tracks()[0].released,
                 "LGM-C5: onto concrete the tracks are released", std::cerr);
    return checks.finish();
}
