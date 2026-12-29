#include "land_deploy_zone_view.hpp"

#include "camera_input.hpp"
#include "ground_sheet_mesh.hpp"
#include "ui/theme_builder.hpp"
#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/ui/world_ui.hpp"
#include "eawr/vfs/vfs.hpp"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/world3d.hpp>

#include <algorithm>
#include <sstream>

namespace eawr::presentation::godot_backend {
namespace {

using godot::BaseMaterial3D;
using godot::Ref;
using godot::RenderingServer;

constexpr float lift = 0.1F; // LDZ-02: above the ground, world units
constexpr int draw_priority = -4; // LDZ-02: part of the ground, so before the occlusion silhouettes (-3, -2) and every other overlay
constexpr double radius_limit = 1.0e6;

Ref<godot::ImageTexture> load_art(const vfs::Vfs& filesystem, const std::string& name, std::string& failure) {
    const std::string path = assets::resolve_texture(filesystem, assets::dds_first_name(name), "deploy zone");
    if (path.empty()) { failure = "texture " + name + " not found"; return {}; }
    const auto loaded = assets::load_texture(filesystem, path);
    if (!loaded) { failure = path + ": " + core::format_diagnostic(loaded.error()); return {}; }
    const auto image = texture_image(loaded.value(), failure);
    if (image.is_null()) { failure = path + ": " + failure; return {}; }
    return godot::ImageTexture::create_from_image(image);
}

} // namespace

LandDeployZoneView::LandDeployZoneView(godot::Node3D& host) {
    if (host.get_world_3d().is_valid()) scenario_ = host.get_world_3d()->get_scenario();
}

LandDeployZoneView::~LandDeployZoneView() { release(); }

void LandDeployZoneView::prepare(const vfs::Vfs& filesystem, const data::Catalog& catalog,
    const std::span<const std::pair<sim::tactical::TypeId, std::string>> types) {
    materials_.clear();
    art_.clear();
    unresolved_.clear();
    std::map<std::string, Ref<godot::StandardMaterial3D>> shared; // several point types name one material
    for (const auto& [type, name] : types) {
        const auto object = catalog.resolve(name, data::Category::game_object);
        const data::EffectiveValue* value = object ? object.value().value("Reinforcement_Region_Blob_Name") : nullptr;
        const std::string blob = value ? core::trim(value->value.raw_text) : std::string{};
        if (blob.empty()) { unresolved_.push_back(name + ": no Reinforcement_Region_Blob_Name"); continue; }
        const auto texture = ui::selection_blob_texture(filesystem, blob, "Texture_Name");
        if (!texture) { unresolved_.push_back(name + ": material " + blob + " names no texture"); continue; }
        if (const auto known = shared.find(blob); known != shared.end()) {
            materials_[type] = known->second;
            art_[name] = *texture;
            continue;
        }
        std::string failure;
        const auto art = load_art(filesystem, *texture, failure);
        if (art.is_null()) { unresolved_.push_back(name + ": " + failure); continue; }
        Ref<godot::StandardMaterial3D> material;
        material.instantiate();
        material->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
        material->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
        // LDZ-03: the material's own blend; a material that names none multiplies.
        const std::string mode = ui::selection_blob_texture(filesystem, blob, "Render_Mode").value_or("MODULATE");
        if (core::iequals(mode, "MODULATE")) material->set_blend_mode(BaseMaterial3D::BLEND_MODE_MUL);
        else if (core::iequals(mode, "ADDITIVE")) material->set_blend_mode(BaseMaterial3D::BLEND_MODE_ADD);
        material->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
        material->set_flag(BaseMaterial3D::FLAG_DISABLE_FOG, true);
        material->set_flag(BaseMaterial3D::FLAG_USE_TEXTURE_REPEAT, false);
        material->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, art);
        material->set_render_priority(draw_priority);
        shared.emplace(blob, material);
        materials_[type] = material;
        art_[name] = *texture;
    }
}

void LandDeployZoneView::clear_meshes() {
    auto* rendering = RenderingServer::get_singleton();
    if (rendering != nullptr) {
        for (const Drawn& drawn : drawn_) {
            if (drawn.instance.is_valid()) rendering->free_rid(drawn.instance);
            if (drawn.mesh.is_valid()) rendering->free_rid(drawn.mesh);
        }
    }
    drawn_.clear();
}

void LandDeployZoneView::frame(const std::span<const Ring> rings, const sim::tactical::LandTerrain& terrain) {
    if (rings.size() == rings_.size() && std::equal(rings.begin(), rings.end(), rings_.begin())) return;
    clear_meshes();
    auto* rendering = RenderingServer::get_singleton();
    // A list that cannot be drawn yet is not remembered, so the next frame tries again.
    if (rendering == nullptr || !scenario_.is_valid()) { rings_.clear(); return; }
    rings_.assign(rings.begin(), rings.end());
    for (const Ring& ring : rings_) {
        const auto material = materials_.find(ring.type);
        if (material == materials_.end() || !(ring.radius > 0.0) || ring.radius > radius_limit) continue;
        Drawn drawn;
        drawn.mesh = rendering->mesh_create();
        if (!set_ground_sheet(*rendering, drawn.mesh, terrain, {static_cast<float>(ring.x), static_cast<float>(ring.y)},
                static_cast<float>(2.0 * ring.radius), lift)) {
            rendering->free_rid(drawn.mesh);
            continue;
        }
        rendering->mesh_surface_set_material(drawn.mesh, 0, material->second->get_rid());
        drawn.instance = rendering->instance_create2(drawn.mesh, scenario_);
        rendering->instance_geometry_set_cast_shadows_setting(drawn.instance, RenderingServer::SHADOW_CASTING_SETTING_OFF);
        drawn_.push_back(drawn);
    }
    most_drawn_ = std::max(most_drawn_, drawn_.size());
}

std::string LandDeployZoneView::report() const {
    std::ostringstream output;
    const auto text = [](const std::string& value) { return eawr::viewer::camera_input::json_string_literal(value); };
    output << "{\"most_drawn\":" << most_drawn_ << ",\"art\":{";
    bool first = true;
    for (const auto& [type, texture] : art_) {
        output << (first ? "" : ",") << text(type) << ':' << text(texture);
        first = false;
    }
    output << "},\"unresolved\":[";
    for (std::size_t n = 0; n < unresolved_.size(); ++n) output << (n ? "," : "") << text(unresolved_[n]);
    output << "]}";
    return output.str();
}

void LandDeployZoneView::release() {
    clear_meshes();
    rings_.clear();
    materials_.clear();
}

} // namespace eawr::presentation::godot_backend
