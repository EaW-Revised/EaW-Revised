// OS-07 to OS-10 (docs/behaviour/occlusion-silhouettes.md): what stands between a unit and the camera opens the gate of
// its silhouette, and what does not.
#include "eawr/presentation/ui/occlusion_gate.hpp"
#include "ui_test_support.hpp"

#include <array>
#include <iostream>
#include <memory>
#include <utility>
#include <vector>

namespace {

using namespace eawr;
using test::ui::expect;
namespace ui = presentation::ui;
using Gate = ui::OcclusionGate;

constexpr std::uint32_t side = 101;
constexpr float spacing = 20.0F;
constexpr ui::Vec3f eye{1000.0F, 200.0F, 800.0F}; // south of the unit and above it
constexpr ui::Vec3f unit{1000.0F, 1000.0F, 0.0F};

Gate::Ground flat() { return {side, side, spacing, std::vector<float>(std::size_t{side} * side, 0.0F)}; }

// An upright wall across the view, `half` wide to each side and `height` high, as a model around its own origin.
std::shared_ptr<const ui::PickMesh> wall(const float half, const float height) {
    const ui::Vec3f a{-half, 0.0F, 0.0F}, b{half, 0.0F, 0.0F}, c{half, 0.0F, height}, d{-half, 0.0F, height};
    auto mesh = ui::make_pick_mesh({{a, b, c}, {a, c, d}});
    ui::index_pick_mesh(mesh);
    return std::make_shared<const ui::PickMesh>(std::move(mesh));
}

Gate::Blocker at(std::shared_ptr<const ui::PickMesh> mesh, const float x, const float y, const float scale = 1.0F) {
    return {std::move(mesh), {scale, 0.0F, 0.0F, x, 0.0F, scale, 0.0F, y, 0.0F, 0.0F, scale, 0.0F}};
}

void ground_never_opens() {
    Gate gate;
    gate.set_ground(flat());
    gate.begin_frame(eye);
    expect(!gate.open(unit), "open ground: a unit with parts below the ground shows no silhouette");
    auto hills = flat();
    for (std::uint32_t y = 45; y < 49; ++y) for (std::uint32_t x = 0; x < side; ++x)
        hills.heights[std::size_t{y} * side + x] = 500.0F;
    gate.set_ground(std::move(hills));
    gate.begin_frame(eye);
    expect(!gate.open(unit), "a ridge between the unit and the camera does not open the gate");
}

void models_open() {
    Gate gate;
    gate.set_ground(flat());
    gate.set_scenery({at(wall(60.0F, 200.0F), 1000.0F, 900.0F)});
    expect(gate.scenery_count() == 1, "the prop is kept");
    gate.begin_frame(eye);
    expect(gate.open(unit), "a prop in front of the unit opens the gate");
    expect(!gate.open({1000.0F, 800.0F, 0.0F}), "a unit in front of the prop stays without");
    expect(!gate.open({1300.0F, 1000.0F, 0.0F}), "a unit beside the prop stays without");
    gate.begin_frame({1000.0F, 1800.0F, 800.0F});
    expect(!gate.open(unit), "the answer follows the camera");

    gate.set_scenery({});
    gate.begin_frame(eye);
    gate.add(at(wall(60.0F, 200.0F), 1000.0F, 900.0F));
    expect(gate.open(unit), "a live unit without a silhouette of its own opens the gate");
    gate.begin_frame(eye);
    expect(!gate.open(unit), "last frame's units are forgotten");
}

void reach() {
    // The segment to the camera climbs one unit per unit of ground, so it ends about 181 units south of the vertex.
    Gate gate;
    gate.set_ground(flat());
    gate.set_scenery({at(wall(60.0F, 900.0F), 1000.0F, 830.0F)});
    gate.begin_frame(eye);
    expect(gate.open(unit), "a model within the segment counts");
    gate.set_scenery({at(wall(60.0F, 900.0F), 1000.0F, 770.0F)});
    gate.begin_frame(eye);
    expect(!gate.open(unit), "a model beyond the segment does not");
    gate.set_scenery({at(wall(60.0F, 20.0F), 1000.0F, 900.0F)});
    gate.begin_frame(eye);
    expect(!gate.open(unit), "the segment passes over a low model");
    gate.set_scenery({at(wall(6.0F, 20.0F), 1000.0F, 900.0F, 10.0F)});
    gate.begin_frame(eye);
    expect(gate.open(unit), "the model's scale counts");
}

void neighbours() {
    Gate gate;
    gate.set_ground(flat());
    gate.set_scenery({at(wall(4.0F, 400.0F), 1020.0F, 940.0F)});
    gate.begin_frame({1020.0F, 200.0F, 800.0F});
    expect(gate.open(unit), "one of the four vertices around the nearest one is enough");
    expect(gate.open({1009.0F, 1000.0F, 0.0F}), "the nearest vertex is the rounded one");
    expect(!gate.open({980.0F, 1000.0F, 0.0F}), "two vertices away is not");
}

void answers_are_shared() {
    Gate gate;
    gate.set_ground(flat());
    gate.begin_frame(eye);
    expect(!gate.open(unit) && gate.segments() == 5, "a unit asks for five vertices");
    expect(!gate.open(unit) && !gate.open({1005.0F, 995.0F, 0.0F}) && gate.segments() == 5, "its squad mates ask for no more");
    gate.begin_frame(eye);
    expect(!gate.open(unit) && gate.segments() == 10, "the next frame asks again");
}

void unusable() {
    Gate gate;
    gate.begin_frame(eye);
    expect(!gate.open(unit), "no ground (a space battle): never");
    gate.set_ground({side, side, spacing, {}});
    gate.set_scenery({at(wall(60.0F, 200.0F), 1000.0F, 900.0F)});
    gate.begin_frame(eye);
    expect(!gate.open(unit) && gate.scenery_count() == 0, "a ground without heights is none");
    gate.set_ground(flat());
    gate.set_scenery({at(wall(60.0F, 200.0F), 1000.0F, 900.0F), at(nullptr, 0.0F, 0.0F),
        at(std::make_shared<const ui::PickMesh>(), 0.0F, 0.0F)});
    expect(gate.scenery_count() == 1, "a model without collidable triangles is no blocker");
    expect(!gate.open(unit), "no camera yet: closed");
    gate.begin_frame(eye);
    expect(!gate.open({-5000.0F, 9000.0F, 0.0F}), "a unit off the map uses the border vertices");
}

} // namespace

int main() {
    ground_never_opens();
    models_open();
    reach();
    neighbours();
    answers_are_shared();
    unusable();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " occlusion gate contract(s) failed\n";
        return 1;
    }
    std::cout << "occlusion gate contracts passed\n";
    return 0;
}
