#pragma once

#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>

namespace eawr::presentation::godot_backend::battle_trial {

// Only the private scene and its instances belong to a trial. The actual
// indexed mesh, material and configured sun are borrowed for this one step.
struct Input final {
    godot::RID mesh, material, sun;
    int bones{};
    bool group{}, casts{}, shadows{};
    int samples{-1}, screen_aa{-1};
};
struct Result final {
    std::int64_t visible{}, shadow{};
    const char* incomplete{};
};

inline Result draw(godot::RenderingServer& server, const godot::Viewport& target, const Input& input) {
    using namespace godot;
    struct Private final {
        RenderingServer& server;
        RID scenario, camera, viewport, light, multi, skeleton, instance;
        ~Private() {
            for (const RID& rid : {instance, skeleton, multi, light, viewport, camera, scenario})
                if (rid.is_valid()) server.free_rid(rid);
        }
    } own{server, {}, {}, {}, {}, {}, {}, {}};
    own.scenario = server.scenario_create();
    own.camera = server.camera_create();
    own.viewport = server.viewport_create();
    if (!own.viewport.is_valid() || !own.camera.is_valid() || !own.scenario.is_valid()) return {0, 0, "viewport"};
    server.camera_set_orthogonal(own.camera, 4.0F, 0.01F, 10.0F);
    server.viewport_set_size(own.viewport, 16, 16);
    server.viewport_set_scenario(own.viewport, own.scenario);
    server.viewport_attach_camera(own.viewport, own.camera);
    // The engine selects 3D colour and depth formats for the active rendering
    // method. Match the effective sample count after the viewport budget clamp.
    const int samples = input.samples < 0 ? static_cast<int>(target.get_msaa_3d()) : input.samples;
    const int screen = input.screen_aa < 0 ? static_cast<int>(target.get_screen_space_aa()) : input.screen_aa;
    server.viewport_set_msaa_3d(own.viewport, static_cast<decltype(RenderingServer::VIEWPORT_MSAA_DISABLED)>(samples));
    server.viewport_set_screen_space_aa(own.viewport,
        static_cast<decltype(RenderingServer::VIEWPORT_SCREEN_SPACE_AA_DISABLED)>(screen));
    if (input.sun.is_valid()) {
        own.light = server.instance_create2(input.sun, own.scenario);
        if (!own.light.is_valid()) return {0, 0, "sun instance"};
    }
    if (input.group) {
        own.multi = server.multimesh_create();
        if (!own.multi.is_valid()) return {0, 0, "group"};
        server.multimesh_allocate_data(own.multi, 2, RenderingServer::MULTIMESH_TRANSFORM_3D, false, false);
        server.multimesh_set_mesh(own.multi, input.mesh);
        for (int slot = 0; slot < 2; ++slot) {
            Transform3D place;
            place.origin.x = slot == 0 ? -0.25F : 0.25F;
            server.multimesh_instance_set_transform(own.multi, slot, place);
        }
    }
    own.instance = server.instance_create2(input.group ? own.multi : input.mesh, own.scenario);
    if (!own.instance.is_valid()) return {0, 0, "mesh instance"};
    if (input.bones > 0) {
        own.skeleton = server.skeleton_create();
        if (!own.skeleton.is_valid()) return {0, 0, "skeleton"};
        server.skeleton_allocate_data(own.skeleton, input.bones, false);
        for (int i = 0; i < input.bones; ++i) server.skeleton_bone_set_transform(own.skeleton, i, Transform3D());
        server.instance_attach_skeleton(own.instance, own.skeleton);
    }
    server.instance_geometry_set_material_override(own.instance, input.material);
    if (input.group) server.instance_geometry_set_shader_parameter(own.instance, StringName("eawr_from_model"), true);
    if (!input.casts) server.instance_geometry_set_cast_shadows_setting(own.instance, RenderingServer::SHADOW_CASTING_SETTING_OFF);
    // The mesh can be far from its model origin. Only the private instance's
    // cull bounds matter here. A pipeline is needed even for clipped triangles.
    server.instance_set_custom_aabb(own.instance, AABB(Vector3(-1, -1, -3), Vector3(2, 2, 2)));
    server.viewport_set_update_mode(own.viewport, RenderingServer::VIEWPORT_UPDATE_ALWAYS);
    server.viewport_set_active(own.viewport, true);
    server.force_sync();
    server.force_draw(false, 0.0);
    server.force_sync();
    Result result;
    result.visible = server.viewport_get_render_info(own.viewport, RenderingServer::VIEWPORT_RENDER_INFO_TYPE_VISIBLE,
        RenderingServer::VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME);
    result.shadow = server.viewport_get_render_info(own.viewport, RenderingServer::VIEWPORT_RENDER_INFO_TYPE_SHADOW,
        RenderingServer::VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME);
    server.viewport_set_active(own.viewport, false);
    if (!result.visible) result.incomplete = "visible draw";
    else if (input.casts && input.shadows && !result.shadow) result.incomplete = "shadow draw";
    return result;
}

} // namespace eawr::presentation::godot_backend::battle_trial
