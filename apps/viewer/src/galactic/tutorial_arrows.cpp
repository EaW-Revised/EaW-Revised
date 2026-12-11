#include "galactic_mode_internal.hpp"
#include "tutorial_arrows.hpp"

#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"

#include <godot_cpp/classes/canvas_item_material.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/texture_button.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>

#include <charconv>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace {

using Arrows = TutorialArrowsState;

godot::TextureButton* named_button(const std::map<std::string, godot::TextureButton*>& controls, std::string_view name) {
    for (const auto& [key, button] : controls)
        if (core::iequals(key, name)) return button;
    return nullptr;
}

} // namespace

// WST-124: a story's cursor request for this seat, from the story presentation feed. True when the request is wholly handled
// here; FLASH_GUI also goes on to the button flash.
bool GalacticMode::State::apply_tutorial_cursor(const sim::galactic::story::ConsumerRequest& request) {
    auto& arrows = tutorial_arrows;
    const auto parameter = [&](std::size_t slot) { return slot < request.parameters.size() ? request.parameters[slot] : std::string{}; };
    if (request.reward_name == "FLASH_GUI") {
        // A flashed button gets an arrow too; a flashed picture or text does not.
        if (named_button(command_buttons, parameter(0))) arrows.add({Arrows::Target::button, parameter(0), {}, {}, parameter(1), false});
        return false;
    }
    if (request.reward_name == "FLASH_PLANET_GUI") {
        const auto region = parameter(1);
        Arrows::Arrow arrow{Arrows::Target::planet, parameter(0), Arrows::Region::planet, 0, parameter(3), !parameter(4).empty()};
        if (core::iequals(region, "FLASH_TROOPS")) {
            arrow.region = Arrows::Region::troops;
        } else if (core::iequals(region, "FLASH_FLEET")) {
            // One of the three orbit slots; without a valid slot the original shows nothing.
            const auto slot = parameter(2);
            int value = -1;
            const auto [end, error] = std::from_chars(slot.data(), slot.data() + slot.size(), value);
            if (error != std::errc{} || end != slot.data() + slot.size() || value < 0 || value > 2) return true;
            arrow.region = Arrows::Region::fleet;
            arrow.fleet = static_cast<std::uint8_t>(value);
        } else if (region.size() < 6 || !core::iequals(std::string_view(region).substr(0, 6), "FLASH_")) {
            return true; // not a region keyword: nothing to point at
        }
        // The original brings a flashed planet that is off the screen into view first (the camera keeps its zoom).
        if (galaxy && !tactical && seat_flight().state() == galactic_view::CameraState::overview)
            for (const auto& planet : galaxy->planets) {
                if (!core::iequals(planet.name, arrow.name)) continue;
                const auto point = tutorial_planet_points.find(planet.id);
                const bool shown = point != tutorial_planet_points.end() && point->second.second == planet_label_pass
                    && point->second.first.x >= 0.0F && point->second.first.y >= 0.0F
                    && point->second.first.x < static_cast<float>(camera.width) && point->second.first.y < static_cast<float>(camera.height);
                if (!shown) { seat_flight().position(planet.position); apply_camera(); }
                break;
            }
        arrows.add(std::move(arrow));
        return true;
    }
    if (request.reward_name == "FLASH_PRODUCTION_CHOICE") {
        arrows.add({Arrows::Target::build, parameter(0), {}, {}, parameter(1), false});
        // The build button flashes as well, as a FLASH_GUI flash does.
        for (const auto& [name, choice] : displayed_choices)
            if (core::iequals(choice.type, parameter(0)))
                story_hud.apply(sim::galactic::story::ConsumerRequest{sim::galactic::story::Consumer::gui, "FLASH_GUI", {name}});
        return true;
    }
    if (request.reward_name == "HIDE_TUTORIAL_CURSOR") {
        arrows.remove(parameter(0));
        return true;
    }
    return false;
}

void GalacticMode::State::service_tutorial_arrows() {
    auto& arrows = tutorial_arrows;
    if (!hud) return;
    if (tactical) arrows.leave_galaxy();
    if (!arrows.layer) {
        arrows.layer = memnew(Control); hud->add_child(arrows.layer);
        arrows.layer->set_name("tutorial_arrows");
        arrows.layer->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        arrows.layer->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
        arrows.layer->set_z_index(9);
        Ref<CanvasItemMaterial> material; material.instantiate();
        material->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
        arrows.layer->set_material(material);
    }
    RenderingServer* rendering = RenderingServer::get_singleton();
    const RID item = arrows.layer->get_canvas_item();
    rendering->canvas_item_clear(item);
    if (arrows.arrows.empty() || tactical || !galaxy || !filesystem || !command_bar || !hud->is_visible_in_tree()) return;
    if (!arrows.loaded && !arrows.load_failed) {
        // The arrow model and its idle clip, which sits beside the resolved model.
        const std::string path = assets::resolve_model(*filesystem, "i_tutorial_arrow.alo", "tutorial arrow");
        if (!path.empty()) if (auto model = assets::load_model(*filesystem, path)) {
            arrows.model = std::move(model).value();
            const auto animation = assets::load_animation(*filesystem, path.substr(0, path.find_last_of('.')) + "_idle_00.ala");
            auto player = presentation::animation::Player::create(*arrows.model, animation ? &animation.value() : nullptr);
            if (player) arrows.player = std::move(player).value();
        }
        if (arrows.player) {
            const auto bind = data::ui::shell_anchors(*arrows.model);
            for (const auto& anchor : bind.shell.anchors())
                if (!anchor.base_texture.empty()) { arrows.texture = command_texture(anchor.base_texture); break; }
        }
        arrows.loaded = arrows.player.has_value() && arrows.texture.is_valid();
        arrows.load_failed = !arrows.loaded;
    }
    if (!arrows.loaded) return;
    const auto now = Time::get_singleton()->get_ticks_msec();
    if (!arrows.started_msec) arrows.started_msec = now;
    const auto pose = arrows.player->sample_tick(now - arrows.started_msec, 1000);
    if (!pose) return;
    std::vector<data::ui::ShellTransform> transforms;
    transforms.reserve(pose.value().bones.size());
    for (const auto& bone : pose.value().bones) transforms.push_back(bone.model_asset);
    const auto shell = data::ui::shell_anchors(*arrows.model, transforms).shell;
    std::vector<const data::ui::ShellTriangle*> triangles;
    for (const auto& anchor : shell.anchors()) {
        if (!anchor.visible || presentation::ui::shell_blend(anchor.shader) != presentation::ui::ShellBlend::additive) continue;
        for (const auto& triangle : anchor.triangles) triangles.push_back(&triangle);
    }
    PackedVector2Array points, uvs;
    PackedColorArray colours;
    PackedInt32Array indices;
    // The arrow is a model in the HUD camera's space: it takes the command bar's shell scale wherever it points.
    const auto scale = static_cast<float>(command_bar->placement().scale);
    const auto origin = arrows.layer->get_global_position();
    const auto draw = [&](const Vector2 centre) {
        for (const auto* triangle : triangles)
            for (const auto& vertex : triangle->vertices) {
                indices.push_back(static_cast<int32_t>(points.size()));
                points.push_back(centre - origin + Vector2(vertex.position.x * scale, -vertex.position.y * scale));
                uvs.push_back(Vector2(vertex.uv.x, vertex.uv.y));
                colours.push_back(Color(1, 1, 1, 1));
            }
    };
    const auto shown_centre = [](const godot::Control* control) -> std::optional<Vector2> {
        if (!control || !control->is_visible_in_tree()) return std::nullopt;
        return control->get_global_rect().get_center();
    };
    for (const auto& arrow : arrows.arrows) {
        switch (arrow.target) {
        case Arrows::Target::button:
            if (const auto at = shown_centre(named_button(command_buttons, arrow.name))) draw(*at);
            else if (const auto stack = shown_centre(queued_slot_stand_in(arrow.name))) draw(*stack);
            break;
        case Arrows::Target::build:
            for (const auto& [name, choice] : displayed_choices) {
                if (!core::iequals(choice.type, arrow.name)) continue;
                if (const auto at = shown_centre(named_button(command_buttons, name))) { draw(*at); break; }
            }
            break;
        case Arrows::Target::planet:
            for (const auto& planet : galaxy->planets) {
                if (!core::iequals(planet.name, arrow.name)) continue;
                // The planet's control while it shows, else the planet's own point while the planet is on screen.
                std::optional<Vector2> at;
                if (arrow.region != Arrows::Region::planet) {
                    const auto slot = arrow.region == Arrows::Region::troops ? std::uint8_t{3} : arrow.fleet;
                    if (const auto badge = fleet_badges.find({planet.id, slot}); badge != fleet_badges.end())
                        at = shown_centre(badge->second.button);
                }
                const auto point = tutorial_planet_points.find(planet.id);
                if (!at && point != tutorial_planet_points.end() && point->second.second == planet_label_pass)
                    at = point->second.first;
                if (at) draw(*at);
                break;
            }
            break;
        }
    }
    if (!indices.is_empty())
        rendering->canvas_item_add_triangle_array(item, indices, points, colours, uvs, PackedInt32Array(), PackedFloat32Array(),
            arrows.texture->get_rid());
}

} // namespace eawr::presentation::godot_backend
