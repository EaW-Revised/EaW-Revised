#include "galactic_support.hpp"
#include "galactic/station_hover.hpp"

#include <array>
#include <map>
#include <string>
#include <vector>

namespace view = eawr::viewer::galactic;
namespace ui = eawr::presentation::ui;
namespace assets = eawr::assets;
using galactic_test::expect;

namespace {
void card_names() {
    const ui::SideNames sides{"Rebel", "Empire", "Underworld"};
    expect(view::station_card_type("Empire", sides, 3) == "Empire_Star_Base_3", "GHUD-S101: owner side and level name the type");
    expect(view::station_card_type("REBEL", sides, 1) == "Rebel_Star_Base_1", "side names compare without case");
    expect(view::station_card_type("Underworld", sides, 5) == "Underworld_Star_Base_5", "the corrupt side");
    expect(view::station_card_type("Pirates", sides, 1) == "Pirate_Asteroid_Base"
        && view::station_card_type("Hutts", sides, 2) == "Pirate_Asteroid_Base", "every other owner shows the pirate base");
    expect(view::station_card_type("Empire", sides, 0).empty()
        && view::station_card_type("", sides, 1).empty(), "no station, no owner: no card");
    expect(view::station_card_type("Empire", sides, 7) == "Empire_Star_Base_7", "a mod chain longer than five names its level (#10319)");
}

// Which type's card the drawn station opens. Type 9 is the drawn station in every case.
void card_choice() {
    const ui::SideNames sides{"Rebel", "Empire", "Underworld"};
    using Types = std::map<eawr::sim::galactic::TypeId, std::string>;
    const auto card = [&](const Types& types, const char* owner, const std::int64_t level) {
        return view::station_card(types, view::station_card_type(owner, sides, level), 9);
    };
    const Types stock{{3, "EMPIRE_Star_Base_3"}, {5, "Pirate_Asteroid_Base"}, {9, "Republic_Star_Base_3"}};
    expect(card(stock, "Empire", 3) == 3, "GHUD-S101: the named type wins over the drawn one");
    expect(card(stock, "Republic", 3) == 5, "GHUD-S101: another owner keeps the pirate base's card where that type is loaded");
    const Types mod{{3, "Empire_Star_Base_3"}, {9, "Republic_Star_Base_3"}};
    expect(card(mod, "Republic", 3) == 9, "DEV-57: without a pirate base type the card describes the drawn station");
    expect(card(mod, "Empire", 2) == 9, "DEV-57: a level the mod gives no type of that name does too");
    expect(card({{3, "Empire_Star_Base_3"}}, "Republic", 3) == 0 && view::station_card(mod, {}, 0) == 0,
        "no loaded type, no drawn station: no card");
}

// A unit square in the model's XZ plane (facing -Y), on one bone that lifts it by 2 along Z.
assets::Model square(const bool collidable, const bool bone_visible) {
    assets::Model model;
    assets::Bone bone; bone.visible = bone_visible; bone.parent = -1;
    model.bones.push_back(bone);
    assets::Mesh mesh; mesh.collidable = collidable; mesh.bone = 0;
    assets::Submesh part;
    for (const auto& [x, z] : std::array<std::pair<float, float>, 4>{{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}}) {
        assets::Vertex vertex; vertex.position = {x, 0.0F, z};
        part.vertices.push_back(vertex);
    }
    part.indices = {0, 1, 2, 0, 2, 3};
    mesh.submeshes.push_back(std::move(part));
    model.meshes.push_back(std::move(mesh));
    return model;
}

void picking() {
    const std::array<std::array<float, 16>, 1> bones{{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 2, 1}}};
    const auto mesh = view::station_pick_mesh(square(true, true), bones);
    expect(mesh.triangles.size() == 2 && mesh.low[2] == 1.0F && mesh.high[2] == 3.0F, "the bone places the collision mesh");
    expect(view::station_pick_mesh(square(false, true), bones).triangles.empty()
        && view::station_pick_mesh(square(true, false), bones).triangles.empty(),
        "a render-only mesh and a mesh under a hidden bone take no part");
    // The station stands at (10, 0, 0); the ray runs along +Y towards it.
    const ui::PickRay ray{{10.0F, -20.0F, 2.0F}, {0.0F, 1.0F, 0.0F}};
    const ui::Vec3f at{10.0F, 0.0F, 0.0F};
    expect(view::station_under_ray(ray, mesh, at, 0.0F, {}, 0.0F), "the ray meets the station");
    expect(!view::station_under_ray({{12.0F, -20.0F, 2.0F}, ray.direction}, mesh, at, 0.0F, {}, 0.0F), "beside it there is nothing");
    // A quarter turn about +Z puts the square edge-on to the ray and in the face of a ray along +X.
    const float quarter = 1.5707963F;
    expect(!view::station_under_ray({{10.5F, -20.0F, 2.0F}, ray.direction}, mesh, at, quarter, {}, 0.0F)
        && view::station_under_ray({{-10.0F, 0.5F, 2.0F}, {1.0F, 0.0F, 0.0F}}, mesh, at, quarter, {}, 0.0F),
        "the pick volume turns with the station");
    expect(view::station_under_ray(ray, mesh, at, 0.0F, {10.0F, 8.0F, 2.0F}, 4.0F), "a planet behind the station does not hide it");
    expect(!view::station_under_ray(ray, mesh, at, 0.0F, {10.0F, -8.0F, 2.0F}, 4.0F), "a planet in front hides it");
    expect(!view::station_under_ray(ray, {}, at, 0.0F, {}, 0.0F), "a model without a collision mesh is never picked");
}
}

int main() {
    card_names();
    card_choice();
    picking();
    return galactic_test::failures ? 1 : 0;
}
