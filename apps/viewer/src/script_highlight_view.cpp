#include "script_highlight_view.hpp"

#include "family_textures.hpp"
#include "idle_clips.hpp"
#include "live_session_view.hpp"
#include "space_populate_internal.hpp"

#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/scene/idle_tags.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <set>
#include <utility>
#include <variant>

namespace eawr::presentation::godot_backend {
namespace {

// The battle clock the presented tick counts (the idle clips run on it, so a paused battle holds them).
constexpr std::uint32_t battle_ticks_per_second = 30;
// Renderer entities of one marker: one per surface of its effect's model.
constexpr std::uint64_t surfaces_per_marker = 64;

[[nodiscard]] sim::math::Fixed fixed(const double value) {
    return sim::math::Fixed::from_raw(static_cast<std::int64_t>(std::llround(value * static_cast<double>(sim::math::Fixed::scale))));
}

[[nodiscard]] double real(const sim::math::Fixed value) {
    return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
}

} // namespace

ScriptHighlightView::ScriptHighlightView(godot::Node3D& host) : host_(&host) {
    effects_[0].name = "Object_Highlight";
    effects_[1].name = "Object_Highlight_Small";
}

ScriptHighlightView::~ScriptHighlightView() = default;

void ScriptHighlightView::prepare(const vfs::Vfs& filesystem, const data::Catalog& catalog,
                                  const std::shared_ptr<GodotShaderCache>& shaders) {
    unresolved_.clear();
    renderer_ = std::make_unique<GodotRenderer>(*host_, shaders, false);
    for (auto& effect : effects_) prepare_effect(filesystem, catalog, effect);
}

void ScriptHighlightView::prepare_effect(const vfs::Vfs& filesystem, const data::Catalog& catalog, Effect& effect) {
    effect.surfaces.clear();
    const auto object = catalog.resolve(effect.name, data::Category::game_object);
    if (!object) { unresolved_.push_back(effect.name + ": " + core::format_diagnostic(object.error())); return; }
    const auto text = [&](const std::string_view tag) -> std::string {
        const auto* value = object.value().value(tag);
        return value == nullptr ? std::string{} : value->value.raw_text;
    };
    // The model a space battle shows, then the land and generic ones (the viewer's fallback order).
    std::string model_name = text("Space_Model_Name");
    if (model_name.empty()) model_name = text("Land_Model_Name");
    if (model_name.empty()) model_name = text("Model_Name");
    if (model_name.empty()) { unresolved_.push_back(effect.name + ": no model"); return; }
    if (const auto scale = text("Scale_Factor"); !scale.empty()) {
        char* end = nullptr;
        const double value = std::strtod(scale.c_str(), &end);
        if (end != scale.c_str() && std::isfinite(value) && value > 0.0) effect.scale = value;
    }
    effect.playback = declared_idle(scene::idle_tags(object.value(), assets::MapKind::space)).playback;

    const std::string path = assets::resolve_model(filesystem, model_name, "script highlight");
    if (path.empty()) { unresolved_.push_back(effect.name + ": model " + model_name); return; }
    auto loaded = assets::load_model(filesystem, path);
    if (!loaded) { unresolved_.push_back(effect.name + ": " + core::format_diagnostic(loaded.error())); return; }
    const auto& model = loaded.value();
    std::optional<assets::Animation> clip;
    const auto clip_path = path.substr(0, path.find_last_of('.')) + "_idle_00.ala";
    if (filesystem.stat(clip_path)) {
        if (auto animation = assets::load_animation(filesystem, clip_path)) clip = std::move(animation).value();
        else unresolved_.push_back(effect.name + " idle clip: " + core::format_diagnostic(animation.error()));
    }
    const scene::AssetAccess effect_access{
        .exists = [&filesystem](const std::string_view file) { return static_cast<bool>(filesystem.stat(file)); },
        .model = {}, .sha256 = {}, .particle_system = {}};
    for (const auto& mesh : model.meshes) for (const auto& submesh : mesh.submeshes) {
        if (!mesh.visible || scene::is_shadow_volume_shader(submesh.shader)) continue;
        if (effect.surfaces.size() == surfaces_per_marker) { unresolved_.push_back(effect.name + ": too many surfaces"); break; }
        const bool effect_missing = scene::missing_material_effect(effect_access, submesh.shader);
        const auto* selector = scene::material_selector(submesh.shader, effect_missing);
        if (!selector) { unresolved_.push_back(effect.name + " shader: " + submesh.shader); continue; }
        MaterialDescription material;
        material.program = std::string(selector->program);
        material.technique = std::string(selector->technique);
        material.pass_name = std::string(selector->pass);
        material.pass = selector->transparent ? RenderPass::transparent : RenderPass::opaque;
        std::string texture;
        if (!effect_missing) for (const auto& parameter : submesh.parameters) {
            material.bindings.push_back({parameter.name, parameter.value});
            if (parameter.name == "BaseTexture" && std::holds_alternative<std::string>(parameter.value))
                texture = std::get<std::string>(parameter.value);
        }
        std::optional<assets::Texture> texels;
        if (effect_missing) texels = family_placeholder_texture(legacy::TexturePlaceholder::black);
        if (!effect_missing) {
            const auto file = assets::resolve_texture(filesystem, texture, "script highlight");
            if (!file.empty()) if (auto value = assets::load_texture(filesystem, file)) texels = std::move(value).value();
        }
        if (!texels) { unresolved_.push_back(effect.name + " texture: " + texture); continue; }
        auto geometry = model;
        geometry.meshes = {mesh};
        geometry.meshes.front().submeshes = {submesh};
        Surface surface;
        surface.asset = static_cast<sim::AssetId>(effects_[0].surfaces.size() + effects_[1].surfaces.size() + 1);
        if (clip) {
            auto player = animation::Player::create(geometry, &*clip);
            if (!player) { unresolved_.push_back(effect.name + " idle clip: " + core::format_diagnostic(player.error())); continue; }
            surface.player = std::move(player).value();
            surface.pose.bones.resize(surface.player->bone_count());
            effect.frames = surface.player->playable_frames();
        }
        if (auto uploaded = renderer_->upload(surface.asset, geometry, *texels, material); !uploaded) {
            unresolved_.push_back(effect.name + ": " + core::format_diagnostic(uploaded.error()));
            continue;
        }
        renderer_->set_casts_shadows(surface.asset, false);
        effect.surfaces.push_back(std::move(surface));
    }
}

void ScriptHighlightView::follow_lighting(const GodotRenderer& renderer) {
    if (renderer_ && renderer.lighting()) renderer_->set_lighting(*renderer.lighting());
}

void ScriptHighlightView::draw(const LiveSessionView& live, const std::optional<camera::TacticalFrame>& camera) {
    const double presented = live.presented_tick();
    const auto& alive = live.alive_units();
    markers_.update(presented, [&alive](const std::uint64_t object) {
        return std::binary_search(alive.begin(), alive.end(), static_cast<sim::EntityId>(object));
    });
    // A marker's idle clip starts on the frame that first shows it.
    const auto now = static_cast<std::uint64_t>(std::max(0.0, std::floor(presented)));
    std::set<std::uint64_t> current;
    for (const auto& [object, entry] : markers_.objects())
        for (const auto& marker : entry.markers) {
            current.insert(marker.serial);
            born_.try_emplace(marker.serial, now);
        }
    std::erase_if(born_, [&current](const auto& entry) { return !current.contains(entry.first); });
    drawn_ = 0;
    if (!renderer_) return;
    if (camera) {
        renderer_->set_camera({camera->width, camera->height, camera->vertical_fov_degrees, camera->near_plane, camera->far_plane,
            camera->eye, camera->target, camera->up});
    }
    struct Pose final { sim::EntityId entity; Effect* effect; std::size_t surface; std::uint64_t serial; };
    std::vector<sim::RenderInstance> instances;
    std::vector<Pose> poses;
    for (const auto& [object, entry] : markers_.objects()) {
        // Not drawn this frame (fogged or hidden): its markers are not either.
        const auto unit = live.unit_frame(static_cast<sim::EntityId>(object));
        if (!unit) continue;
        for (const auto& marker : entry.markers) {
            Effect& effect = effects_[marker.small ? 1 : 0];
            if (effect.surfaces.empty()) continue;
            // The object's own facing at the effect's scale; the height runs along the object's up axis (the third column).
            auto source = scene::placement_transform(fixed(unit->position[0]), fixed(unit->position[1]), fixed(unit->position[2]),
                fixed(unit->yaw_degrees), fixed(unit->pitch_degrees), fixed(unit->roll_degrees), fixed(effect.scale));
            if (!source) continue;
            auto matrix = source.value();
            for (std::size_t row = 0; row < 3; ++row)
                matrix.rows[row][3] = fixed(real(matrix.rows[row][3]) + real(matrix.rows[row][2]) * marker.height);
            const auto transform = source_to_render(matrix);
            for (std::size_t index = 0; index < effect.surfaces.size(); ++index) {
                const auto entity = static_cast<sim::EntityId>(marker.serial * surfaces_per_marker + index);
                instances.push_back({entity, effect.surfaces[index].asset, transform});
                if (effect.surfaces[index].player) poses.push_back({entity, &effect, index, marker.serial});
            }
            ++drawn_;
        }
    }
    max_drawn_ = std::max(max_drawn_, drawn_);
    renderer_->submit(std::make_shared<const sim::RenderSnapshot>(now, std::move(instances)));
    for (const auto& pose : poses) {
        auto& surface = pose.effect->surfaces[pose.surface];
        const auto born = born_.find(pose.serial);
        const std::uint64_t age = born == born_.end() || now < born->second ? 0 : now - born->second;
        const auto start = animation::idle_start_frame(pose.effect->name + "#" + std::to_string(pose.serial), pose.effect->frames);
        if (!animation::sample_idle(*surface.player, pose.effect->playback, start, age, battle_ticks_per_second, surface.pose)) continue;
        static_cast<void>(renderer_->set_skin_pose(pose.entity, surface.asset, surface.pose.bones));
    }
}

void ScriptHighlightView::write_report(std::ostream& output) const {
    std::size_t markers = 0;
    for (const auto& [object, entry] : markers_.objects()) markers += entry.markers.size();
    output << "  \"script_highlights\": {\"objects\": " << markers_.objects().size() << ", \"markers\": " << markers
           << ", \"drawn\": " << drawn_ << ", \"max_drawn\": " << max_drawn_ << ", \"surfaces\": ["
           << effects_[0].surfaces.size() << ", " << effects_[1].surfaces.size() << "], \"unresolved\": [";
    for (std::size_t index = 0; index < unresolved_.size(); ++index)
        output << (index == 0 ? "" : ", ") << core::json_quote_space_controls(unresolved_[index]);
    output << "]},\n";
}

} // namespace eawr::presentation::godot_backend
