#include "renderer_internal.hpp"
#include "sort_box.hpp"
#include "bone_placement.hpp"
#include "eawr/presentation/lighting/light_axis.hpp"
#include "eawr/presentation/skin_pose.hpp"
#include "eawr/core/json_text.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <new>
#include <set>

#include <godot_cpp/templates/hashfuncs.hpp>
#include <godot_cpp/variant/callable_custom.hpp>

namespace eawr::presentation::godot_backend {

bool GodotRenderer::set_proxy_budget(PresentationBudget* budget) {
    if (!impl_->proxy_.charges.empty()) return false;
    impl_->proxy_.budget = budget ? budget : &impl_->proxy_.fallback;
    return true;
}

ResourceBudgetSnapshot GodotRenderer::proxy_budget() const {
    return impl_->proxy_.budget->snapshot(ResourceKind::gpu_proxy);
}

std::optional<std::uint64_t> GodotRenderer::model_copy_bytes(
    const std::span<const sim::AssetId> assets) const {
    if (assets.empty()) return std::nullopt;
    std::uint64_t bytes{};
    const auto add = [&](const std::uint64_t count) {
        if (count > std::numeric_limits<std::uint64_t>::max() - bytes) return false;
        bytes += count;
        return true;
    };
    for (const auto asset : assets) {
        const auto resource = impl_->resources_.find(asset);
        if (resource == impl_->resources_.end()) return std::nullopt;
        if (!add(sizeof(Impl::Instance))) return std::nullopt;
        const auto bones = resource->second.skinned ? resource->second.bone_count : 0;
        if (bones > std::numeric_limits<std::uint64_t>::max() / sizeof(Transform3D)
            || !add(bones * sizeof(Transform3D))) return std::nullopt;
        // Charging each piece's full mesh is conservative when pieces share it.
        bool known_mesh = false;
        for (const auto& item : resource->second.gpu_items) {
            known_mesh = known_mesh || item.category == detail::GpuCategory::mesh;
            if ((item.category == detail::GpuCategory::mesh || !detail::texture_sharing())
                && !add(item.bytes)) return std::nullopt;
        }
        if (!known_mesh) return std::nullopt;
    }
    return bytes;
}

GodotRenderer::ProxyResult GodotRenderer::reserve_proxy_instances(
    const std::span<const ProxyInstance> requested, const std::function<bool()>& allocation_gate) {
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering || !impl_->scenario_.is_valid())
        return {ProxyOutcome::allocation_failed, 0, "renderer_unavailable"};
    std::size_t bytes = 0;
    std::vector<std::size_t> charges;
    std::set<sim::EntityId> unique;
    try {
        charges.reserve(requested.size());
        for (const auto& proxy : requested) {
            const auto resource = impl_->resources_.find(proxy.asset);
            if (resource == impl_->resources_.end() || !resource->second.mesh.is_valid()
                || impl_->instances_.contains(proxy.entity) || impl_->proxy_.charges.contains(proxy.entity)
                || !unique.insert(proxy.entity).second)
                return {ProxyOutcome::invalid_recipe, bytes, "proxy_recipe_unavailable"};
            // Account retained instance payload and skeleton transform storage.
            // Driver/RID overhead is unknown until the GPU provider supplies it;
            // probe_available remains false, never a fabricated VRAM estimate.
            const auto bones = resource->second.skinned ? resource->second.bone_count : 0;
            constexpr auto maximum = std::numeric_limits<std::size_t>::max();
            if (bones > (maximum - sizeof(Impl::Instance)) / sizeof(Transform3D))
                return {ProxyOutcome::allocation_failed, bytes, "proxy_size_overflow"};
            const auto charge = sizeof(Impl::Instance) + bones * sizeof(Transform3D);
            if (charge > maximum - bytes) return {ProxyOutcome::allocation_failed, bytes, "proxy_size_overflow"};
            bytes += charge;
            charges.push_back(charge);
        }
    } catch (const std::bad_alloc&) {
        return {ProxyOutcome::allocation_failed, bytes, "proxy_plan_allocation"};
    }
    const auto reservation = impl_->proxy_.budget->reserve(ResourceKind::gpu_proxy, bytes);
    if (reservation != ReservationOutcome::reserved)
        return {reservation == ReservationOutcome::budget_pressure ? ProxyOutcome::refused_budget
            : ProxyOutcome::allocation_failed, bytes, reservation == ReservationOutcome::budget_pressure
            ? "budget_pressure" : "proxy_size_overflow"};
    std::size_t created = 0;
    const auto rollback = [&] {
        for (std::size_t index = 0; index < created; ++index) {
            const auto entity = requested[index].entity;
            impl_->proxy_.charges.erase(entity);
            impl_->forget_instance_pose(entity);
        }
        impl_->proxy_.budget->release(ResourceKind::gpu_proxy, bytes);
    };
    try {
        // Grow geometrically: an exact reserve rehashes every existing entry on each growth.
        const auto grow = [&](auto& table, detail::SubmissionPresence* presence = nullptr) {
            const auto wanted = table.size() + requested.size();
            if (static_cast<double>(wanted) > static_cast<double>(table.bucket_count()) * table.max_load_factor()) {
                if (presence) presence->invalidate(); // reserve can reorder even on a later rollback
                table.reserve(std::max(wanted, table.size() * 2));
            }
        };
        grow(impl_->instances_, &impl_->presence_);
        grow(impl_->proxy_.charges);
        for (std::size_t index = 0; index < requested.size(); ++index) {
            if (allocation_gate && !allocation_gate()) {
                rollback();
                return {ProxyOutcome::allocation_failed, bytes, "proxy_instance_allocation"};
            }
            const auto& proxy = requested[index];
            // Publish an empty owner first: every later failing allocation has
            // an RAII-visible RID slot for rollback.
            const auto buckets = impl_->instances_.bucket_count();
            const auto current = impl_->instances_.try_emplace(proxy.entity).first;
            impl_->presence_.inserted(impl_->instances_, current, buckets);
            auto& instance = current->second;
            ++created;
            instance.asset_id = proxy.asset;
            instance.reserved_proxy = true;
            instance.rid = rendering->instance_create();
            if (!instance.rid.is_valid()) {
                rollback();
                return {ProxyOutcome::allocation_failed, bytes, "proxy_instance_allocation"};
            }
            const auto& resource = impl_->resources_.at(proxy.asset);
            impl_->note_billboard_candidate(proxy.entity, proxy.asset);
            rendering->instance_set_base(instance.rid, resource.mesh);
            impl_->note_bounds(instance, resource);
            rendering->instance_set_scenario(instance.rid, impl_->scenario_);
            rendering->instance_set_visible(instance.rid, false);
            instance.visible = false;
            instance.applied_visible = false;
            instance.created_casts = !impl_->non_casting_.contains(proxy.asset);
            if (!instance.created_casts || !render_categories::engine_casts(true))
                rendering->instance_geometry_set_cast_shadows_setting(instance.rid, RenderingServer::SHADOW_CASTING_SETTING_OFF);
            if (render_categories::enabled) instance.category_surfaces = resource.surface_count;
            impl_->copy_instance_pose(proxy.source, proxy.entity, 1.0F);
            if (render_categories::enabled) {
                const auto role = impl_->category_roles_.find(proxy.entity);
                instance.category_role = role == impl_->category_roles_.end()
                    ? render_categories::Role::unknown : role->second;
                instance.category_casts = !impl_->non_casting_.contains(proxy.asset);
            }
            const auto pending = impl_->skin_poses_.find(proxy.entity);
            // A rigid projectile copy uses the same object x bone transform as
            // its source. Keep charging full skeleton storage above so admission
            // and growth decisions stay identical even at the budget boundary.
            const auto* pose = pending == impl_->skin_poses_.end() ? nullptr : &pending->second;
            // Keep skinned bounds and face culling for animated, mirrored, collapsed
            // and otherwise posed geometry. Allow bind/inverse-bind roundoff without
            // snapping it away: bind_instance_skin still consumes the original palette.
            const bool rigid = proxy.fixed_projectile_pose && impl_->skeleton_free_piece(proxy.asset, resource)
                && (!pose || (pose->asset_id == proxy.asset && pose->active_palette().size() == resource.bone_count
                    && transform_from(pose->active_palette()[static_cast<std::size_t>(resource.rigid_bone)])
                        .is_equal_approx(Transform3D())));
            impl_->bind_instance_skin(*rendering, instance, resource, pose, nullptr, rigid);
            if (resource.skinned && resource.bone_count && !instance.skeleton.is_valid()
                && !(rigid && instance.rigid_bone == resource.rigid_bone)) {
                rollback();
                return {ProxyOutcome::allocation_failed, bytes, "proxy_skeleton_allocation"};
            }
            impl_->proxy_.charges.emplace(proxy.entity, charges[index]);
        }
    } catch (const std::bad_alloc&) {
        rollback();
        return {ProxyOutcome::allocation_failed, bytes, "proxy_instance_allocation"};
    }
    return {ProxyOutcome::reserved, bytes, {}};
}

GodotRenderer::Impl::SharedIdleSkeleton::~SharedIdleSkeleton() {
    if (auto* rendering = RenderingServer::get_singleton(); rendering && rid.is_valid()) rendering->free_rid(rid);
}

void GodotRenderer::Impl::prepare_shared_idle_surface(const std::uint64_t group,
    const sim::EntityId entity, const sim::AssetId asset) {
    const auto* const instance = instance_lookup_.find(instances_, entity);
    if (instance == nullptr) {
        if (skin_batch_active_ && group) idle_misses_.record(entity, instances_.size());
        return;
    }
    if (instance->second.asset_id != asset || !instance->second.skeleton.is_valid()) return;
    const auto* const resource = skin_resource_lookup_.find(resources_, asset);
    if (resource == nullptr || !resource->second.billboard_modes.empty()) return;
    // Preparation can include a later failed bind; that only enlarges the union.
    auto& plan = shared_idle_plan_slot(group);
    const auto& used = resource->second.skin_used_bones;
    if (plan.surfaces == 0) plan.used.assign(used.size(), 0);
    if (plan.used.size() != used.size()) return;
    ++plan.surfaces;
    for (std::size_t i = 0; i < used.size(); ++i) plan.used[i] |= used[i];
}

bool GodotRenderer::Impl::skeleton_free_piece(const sim::AssetId asset, const Resource& resource) const {
    return resource.skinned && resource.rigid_bone >= 0 && resource.bone_count > 0
        && static_cast<std::size_t>(resource.rigid_bone) < resource.bone_count && resource.billboard_modes.empty()
        && (!batch_translated_asset(asset) || translated_takes_bone(asset));
}

void GodotRenderer::Impl::give_skeleton(RenderingServer& rendering, Instance& instance, const std::vector<animation::Matrix>& palette) {
    instance.skeleton = rendering.skeleton_create();
    rendering.skeleton_allocate_data(instance.skeleton, static_cast<std::int32_t>(palette.size()), false);
    for (std::size_t bone = 0; bone < palette.size(); ++bone)
        rendering.skeleton_bone_set_transform(instance.skeleton, static_cast<std::int32_t>(bone), transform_from(palette[bone]));
    rendering.instance_attach_skeleton(instance.rid, instance.skeleton);
    instance.rigid_bone = -1;
    instance.bone_transform = Transform3D();
    instance.light_turn.reset();
    // A group writes the place of a member that leaves it, and a posed piece leaves in this submit.
    if (!instance.batch_group) send_place(rendering, instance);
}

void GodotRenderer::Impl::release_instance_skeleton(RenderingServer* rendering, Instance& instance) {
    if (instance.shared_idle_skeleton) instance.shared_idle_skeleton.reset();
    else if (rendering && instance.skeleton.is_valid()) rendering->free_rid(instance.skeleton);
    instance.skeleton = {};
}

void GodotRenderer::Impl::retire_replaced_skeleton(RenderingServer& rendering, Instance& instance) {
    // The replacement may attach none (an unskinned or rigid asset), so the instance must let go before the free.
    rendering.instance_attach_skeleton(instance.rid, RID());
    release_instance_skeleton(&rendering, instance);
}

bool GodotRenderer::Impl::detach_shared_idle(RenderingServer& rendering, Instance& instance) {
    if (!instance.shared_idle_skeleton) return true;
    auto& group = *instance.shared_idle_skeleton;
    // The batch also owns a reference while other surfaces can still join it.
    if (instance.shared_idle_skeleton.use_count() == 1) {
        group.rid = {};
        instance.shared_idle_skeleton.reset();
        return true;
    }
    // A sibling can have advanced this skeleton since our last bind. Copy the
    // group's actual writes, not our retained pose or a synchronous server read.
    // Bones outside every usage union start at rest until first written.
    const RID replacement = rendering.skeleton_create();
    if (!replacement.is_valid()) return false;
    rendering.skeleton_allocate_data(replacement, static_cast<std::int32_t>(group.palette.size()), false);
    for (std::size_t bone = 0; bone < group.palette.size(); ++bone)
        rendering.skeleton_bone_set_transform(replacement, static_cast<std::int32_t>(bone),
            group.valid_bones[bone] ? transform_from(group.palette[bone]) : Transform3D());
    rendering.instance_attach_skeleton(instance.rid, replacement);
    instance.shared_idle_skeleton.reset();
    instance.skeleton = replacement;
    return true;
}

void GodotRenderer::Impl::copy_instance_pose(const sim::EntityId source, const sim::EntityId target,
                                            const float light_factor) {
    if (source == target) return;
    if (render_categories::enabled) {
        const auto role = category_roles_.find(source);
        if (role != category_roles_.end()) category_roles_.insert_or_assign(target, role->second);
    }
    const auto pose = skin_poses_.find(source);
    if (pose == skin_poses_.end()) clear_skin_pose(target);
    else {
        PendingPose saved = pose->second;
        saved.idle_group = 0;  // a copy is not an upload of the source's placement
        const auto instance = instances_.find(target);
        auto* rendering = RenderingServer::get_singleton();
        const bool bind = instance != instances_.end() && instance->second.asset_id == saved.asset_id && rendering;
        if (bind && !detach_shared_idle(*rendering, instance->second)) return;
        if (const auto old = skin_poses_.find(target); old != skin_poses_.end())
            note_idle_unposed(old->second, IdleDisturbance::copied);
        skin_poses_[target] = saved;
        if (instance != instances_.end()) note_idle_unbound(instance->second, IdleDisturbance::copied);
        if (bind) {
            static_cast<void>(apply_skin_pose(*rendering, instance->second, saved, {}, nullptr,
                render_categories::enabled ? &skin_census_ : nullptr, 1));
            if (const auto resource = resources_.find(saved.asset_id); translation_ && resource != resources_.end())
                follow_pose(target, resource->second);
        }
    }
    const auto light = light_scales_.find(source);
    auto rgb = light == light_scales_.end() ? std::array<float, 3>{1, 1, 1} : light->second;
    for (auto& channel : rgb) channel *= light_factor;
    set_light_scale(target, rgb);
    // FW-30: mutable capture colour is independent of the mesh upload.
    const auto color = colorizations_.find(source);
    if (color != colorizations_.end()) set_unit_colorization(target, color->second);
    else {
        colorizations_.erase(target);
        const auto instance = instances_.find(target);
        if (instance != instances_.end()) {
            if (auto* rendering = RenderingServer::get_singleton()) {
                rendering->instance_geometry_set_shader_parameter(instance->second.rid,
                    StringName("eawr_unit_colorization"), Vector4(0, 0, 0, -1.0F));
            }
        }
    }
    set_unit_opacity(target, 1.0F);
    set_mirrored(target, mirrored_entities_.contains(source));
    // The copied pose or a cleared colour can change the batching key without passing a marking setter.
    batch_mark(target);
}

void GodotRenderer::Impl::forget_instance_pose(const sim::EntityId entity_id) {
    if (render_categories::ablation != "off") diagnostic_owners_.erase(entity_id);
    if (render_categories::enabled) category_roles_.erase(entity_id);
    // Retirement is explicit, unlike absence from a submitted snapshot. Drop the
    // instance and skeleton now, including when another entity retains its mesh.
    const auto instance = instances_.find(entity_id);
    if (instance != instances_.end()) static_cast<void>(remove_instance(RenderingServer::get_singleton(), instance));
    if (const auto pose = skin_poses_.find(entity_id); pose != skin_poses_.end())
        note_idle_unposed(pose->second, IdleDisturbance::removed);
    skin_poses_.erase(entity_id);
    light_scales_.erase(entity_id);
    tread_offsets_.erase(entity_id);
    colorizations_.erase(entity_id);
    clear_occlusion_silhouette(entity_id);
    holograms_.erase(entity_id);
    opacities_.erase(entity_id);
    fading_objects_.forget(entity_id);
    distance_fades_.erase(entity_id);
    sort_places_.erase(entity_id);
    object_spheres_.erase(entity_id);
    mirrored_entities_.erase(entity_id);
}

void GodotRenderer::Impl::set_render_category(const sim::EntityId entity_id, const render_categories::Role role) {
    if (!render_categories::enabled) return;
    category_roles_.insert_or_assign(entity_id, role);
    const auto instance = instances_.find(entity_id);
    if (instance != instances_.end()) {
        instance->second.category_role = role;
        if (auto* rendering = RenderingServer::get_singleton())
            apply_visibility(*rendering, instance->second, instance->second.visible);
    }
}

void GodotRenderer::set_render_category(const sim::EntityId entity_id, const render_categories::Role role) {
    impl_->set_render_category(entity_id, role);
}

void GodotRenderer::set_diagnostic_owner(const sim::EntityId entity_id, const std::uint64_t unit,
                                       const std::string_view model, const render_categories::HullPart part,
                                       const std::string_view object, const std::string_view layer,
                                       const std::string_view categories, const std::string_view xml_type,
                                       const std::string_view kind) {
    if (render_categories::ablation != "off")
        impl_->diagnostic_owners_.insert_or_assign(entity_id, Impl::DiagnosticOwner{
            unit, std::string(model), part, std::string(object), std::string(layer),
            std::string(categories), std::string(xml_type), std::string(kind)});
}

void GodotRenderer::write_churn_census(std::ostream& output) const {
    impl_->write_churn_census(output);
}

void GodotRenderer::Impl::write_churn_census(std::ostream& output) const {
    if (!render_categories::enabled) { output << "{\"enabled\":false}"; return; }
    // Report phase only: no census map is built while preparing/submitting a frame.
    render_churn::Census census;
    for (const auto& [entity, instance] : instances_) {
        if (!instance.visible) continue;
        const auto found = resources_.find(instance.asset_id);
        if (found == resources_.end()) continue;
        const auto& resource = found->second;
        const auto colour = colorizations_.find(entity);
        const auto light = light_scales_.find(entity);
        const auto opacity = opacities_.find(entity);
        const auto fog = fog_consumers_.find(instance.asset_id);
        const RID material = fog != fog_consumers_.end() && fog->second.material.is_valid()
            ? fog->second.material : resource.material;
        const auto rgb = colour == colorizations_.end() ? std::array{1.0F, 1.0F, 1.0F} : colour->second;
        const auto scale = light == light_scales_.end() ? std::array{1.0F, 1.0F, 1.0F} : light->second;
        const float alpha = opacity == opacities_.end() ? 1.0F : opacity->second;
        render_churn::CohortKey key{instance.asset_id, static_cast<std::uint64_t>(material.get_id()),
            fog == fog_consumers_.end() ? 0 : fog->second.id, static_cast<std::uint32_t>(resource.pass),
            resource.priority.value_or(0), resource.skinned, !resource.billboard_modes.empty(),
            alpha >= 1.0F && !non_casting_.contains(instance.asset_id),
            {render_churn::bits(rgb[0]), render_churn::bits(rgb[1]), render_churn::bits(rgb[2]),
             render_churn::bits(alpha), render_churn::bits(scale[0]), render_churn::bits(scale[1]), render_churn::bits(scale[2])}};
        census.add(key);
    }
    output << "{\"enabled\":true,\"phase\":\"report\",\"active_instances\":" << census.active
        << ",\"rigid_instances\":" << census.rigid << ",\"excluded_skin\":" << census.excluded_skin
        << ",\"excluded_billboard\":" << census.excluded_billboard << ",\"excluded_any\":" << census.excluded_any
        << ",\"lifetime_rid_events\":";
    render_churn::write_json(output, render_churn::total);
    output << ",\"cohorts\":[";
    bool first = true;
    for (const auto& [key, count] : census.cohorts) {
        output << (first ? "" : ",") << "{\"asset\":" << key.asset << ",\"material\":" << key.material
            << ",\"pass\":" << key.pass << ",\"priority\":" << key.priority << ",\"fog\":" << key.fog
            << ",\"skin\":" << key.skinned << ",\"billboard\":" << key.billboard << ",\"casts\":" << key.casts
            << ",\"rigid\":" << key.rigid() << ",\"count\":" << count << ",\"colour_opacity_light_bits\":[";
        for (std::size_t i = 0; i < key.colour_opacity_light.size(); ++i)
            output << (i ? "," : "") << key.colour_opacity_light[i];
        output << "]}"; first = false;
    }
    output << "]";
    if (render_categories::ablation == "hull-census") {
        output << ",\"hull_census\":{\"scope\":\"retained at capture; not GPU submissions\",\"camera\":";
        const auto camera = distance_band::cameras().find(scenario_.get_id());
        if (camera == distance_band::cameras().end()) output << "null";
        else {
            const auto& c = camera->second;
            const auto vector = [&output](const auto& v) {
                output << '[' << v[0] << ',' << v[1] << ',' << v[2] << ']';
            };
            output << "{\"eye\":"; vector(c.eye);
            output << ",\"target\":"; vector(c.target);
            output << ",\"up\":"; vector(c.up);
            output << ",\"fov\":" << c.vertical_fov_degrees << ",\"near\":" << c.near_plane
                << ",\"far\":" << c.far_plane << ",\"width\":" << c.width << ",\"height\":" << c.height << '}';
        }
        output << ",\"pieces\":[";
        bool first_piece = true;
        // Report-only allocation and formatting, including requested-hidden resources.
        for (const auto& [entity, instance] : instances_) {
            const auto resource = resources_.find(instance.asset_id);
            if (resource == resources_.end()) continue;
            const auto& r = resource->second;
            const auto owner = diagnostic_owners_.find(entity);
            const auto fog = fog_consumers_.find(instance.asset_id);
            const auto material = fog != fog_consumers_.end() && fog->second.material.is_valid() ? fog->second.material : r.material;
            const auto shader = fog != fog_consumers_.end() && fog->second.shader.is_valid() ? fog->second.shader : r.shader;
            const auto role = static_cast<std::size_t>(instance.category_role);
            output << (first_piece ? "" : ",") << "{\"entity\":" << entity << ",\"asset\":" << instance.asset_id
                << ",\"mesh_rid\":" << r.mesh.get_id() << ",\"material\":" << material.get_id()
                << ",\"shader\":" << shader.get_id() << ",\"role\":"
                << core::json_quote(render_categories::names[role < render_categories::role_count ? role : 0])
                << ",\"unit\":" << (owner == diagnostic_owners_.end() ? 0 : owner->second.unit);
            if (owner != diagnostic_owners_.end()) {
                const auto& o = owner->second;
                output << ",\"model\":" << core::json_quote(o.model) << ",\"object\":" << core::json_quote(o.object)
                    << ",\"layer\":" << core::json_quote(o.layer) << ",\"categories\":" << core::json_quote(o.categories)
                    << ",\"xml_type\":" << core::json_quote(o.xml_type) << ",\"kind\":" << core::json_quote(o.kind)
                    << ",\"hull_part\":" << static_cast<unsigned>(o.part);
            }
            if (r.recipe) {
                const auto& recipe = r.recipe->model;
                const auto* retained = recipe.retained();
                const auto& source = retained ? retained->source : recipe.source();
                output << ",\"source_model\":" << core::json_quote(source.logical_path);
                if (recipe.surface()) output << ",\"source_mesh\":" << recipe.surface()->mesh
                    << ",\"source_submesh\":" << recipe.surface()->submesh;
            }
            output << ",\"program\":" << core::json_quote(r.description.program_text())
                << ",\"technique\":" << core::json_quote(r.description.technique)
                << ",\"pass_name\":" << core::json_quote(r.description.pass_name)
                << ",\"pass\":" << static_cast<unsigned>(r.pass)
                << ",\"model_meshes\":" << r.diagnostic_model_meshes << ",\"model_submeshes\":" << r.diagnostic_model_submeshes
                << ",\"skin\":" << r.skinned << ",\"billboard\":" << !r.billboard_modes.empty()
                << ",\"requested_visible\":" << instance.visible << ",\"applied_visible\":" << instance.applied_visible
                << ",\"casts\":" << instance.category_casts << ",\"surfaces\":" << instance.category_surfaces
                << ",\"triangles\":" << r.category_triangles << ",\"mesh_names\":[";
            for (std::size_t i = 0; i < r.diagnostic_surface_names.size(); ++i)
                output << (i ? "," : "") << core::json_quote(r.diagnostic_surface_names[i]);
            output << "],\"world_bounds\":";
            const auto bounds = diagnostic_world_bounds_.find(entity);
            if (bounds != diagnostic_world_bounds_.end() && bounds->second
                && bounds->second->position.is_finite() && bounds->second->size.is_finite()) {
                const auto& b = *bounds->second;
                output << '[' << b.position.x << ',' << b.position.y << ',' << b.position.z << ','
                    << b.size.x << ',' << b.size.y << ',' << b.size.z << ']';
            }
            else output << "null";
            output << '}';
            first_piece = false;
        }
        output << "]}";
    }
    output << '}';
}

std::vector<std::uint8_t> GodotRenderer::Impl::skin_geometry_bones(const sim::AssetId asset_id) const {
    const auto resource = resources_.find(asset_id);
    if (resource == resources_.end() || !resource->second.skinned
        || !resource->second.hidden_geometry_collapses
        || resource->second.description.route == MaterialRoute::modern_spatial
        || legacy::reads_wind(resource->second.description)) return {};
    return resource->second.skin_used_bones;
}

std::span<const std::uint8_t> GodotRenderer::Impl::skin_geometry_bones_view(const sim::AssetId asset_id) const {
    const auto resource = resources_.find(asset_id);
    if (resource == resources_.end() || !resource->second.skinned
        || !resource->second.hidden_geometry_collapses
        || resource->second.description.route == MaterialRoute::modern_spatial
        || legacy::reads_wind(resource->second.description)) return {};
    return resource->second.skin_used_bones;
}

[[nodiscard]] core::Result<void> GodotRenderer::Impl::set_skin_pose(
    const sim::EntityId entity_id,
    const sim::AssetId asset_id,
    const std::span<const animation::BonePose> bones) {
    const auto resource = resources_.find(asset_id);
    if (resource == resources_.end()) {
        return failure(diagnostic_codes::missing_asset,
            "cannot bind a skin pose to missing renderer asset " + std::to_string(asset_id));
    }
    if (!resource->second.skinned || bones.size() != resource->second.bone_count) {
        return failure(diagnostic_codes::invalid_skin_pose,
            "skin pose bone count does not match the uploaded skinned asset");
    }
    const auto convert = [](const animation::Matrix& matrix) { return transform_from(matrix); };
    std::shared_ptr<const SkinPosePalette<Transform3D>> prepared;
    if (skin_batch_active_) {
        prepared = skin_batch_.prepare(bones, convert, skin_profile_ ? &skin_work_ : nullptr);
        if (!prepared) return failure(diagnostic_codes::invalid_skin_pose,
            "skin pose contains a non-finite palette matrix");
    } else if (!retain_skin_pose(skin_poses_, skin_intern_, entity_id, asset_id, bones, convert, prepared, &skin_changes_)) {
        return failure(diagnostic_codes::invalid_skin_pose, "skin pose contains a non-finite palette matrix");
    }
    return bind_skin_pose(entity_id, asset_id, resource->second, std::move(prepared));
}

core::Result<void> GodotRenderer::Impl::bind_skin_pose(const sim::EntityId entity_id,
    const sim::AssetId asset_id, const Resource& resource, std::shared_ptr<const SkinPosePalette<Transform3D>> prepared,
    const std::uint64_t shared_idle_group) {
    // No instance (culled or batched hull: nearly all of them in a big battle): the pose is only retained, for the
    // instance a later submit builds from it. Nothing is diffed or applied, so skip the rest of the bind.
    // A billboard surface never takes it: its refresh rewrites the skeleton, so it is bound (and reported) the long way.
    const bool simple = prepared && !render_categories::fighter_experiment() && resource.billboard_modes.empty();
    const bool live_rigid = simple && !shared_idle_group && !skin_batch_active_ && !skin_profile_
        && !render_categories::enabled && resource.rigid_bone >= 0;
    auto* const entry = live_rigid ? instance_lookup_.find(instances_, entity_id) : nullptr;
    if (simple && ((shared_idle_group && skin_batch_active_ && idle_misses_.consume(entity_id, instances_.size()))
            || (live_rigid ? !entry : !instances_.contains(entity_id)))) {
        if (skin_profile_) ++skin_work_.bindings;
        if (render_categories::enabled) ++skin_census_.no_instance_binds;
        auto& pending = skin_poses_[entity_id];
        pending.asset_id = asset_id;
        pending.prepared = std::move(prepared);
        if (pending.idle_group != shared_idle_group) {
            note_idle_unposed(pending, IdleDisturbance::other_bind);
            pending.idle_group = shared_idle_group;
        }
        return core::Result<void>::success();
    }
    // upload_mesh assigns rigid_bone only when every surface uses that one bone.
    // Keep the full prepared pose for copies, attachments and replacement, but compare
    // just the matrix that survives filter_skin_palette_changes for this instance.
    if (entry && entry->second.asset_id == asset_id && entry->second.rigid_bone == resource.rigid_bone
        && !entry->second.skeleton.is_valid() && !entry->second.shared_idle_skeleton) {
        const auto bone = static_cast<std::size_t>(resource.rigid_bone);
        auto* const rendering = RenderingServer::get_singleton();
        if (rendering && resource.skin_used_bones.size() == prepared->palette.size()
            && bone < resource.skin_used_bones.size() && resource.skin_used_bones[bone]) {
            auto& instance = entry->second;
            auto& pending = skin_poses_[entity_id];
            const auto& previous = pending.active_palette();
            using Bits = std::array<std::uint32_t, 16>;
            const bool changed = pending.asset_id != asset_id || previous.size() != prepared->palette.size()
                || std::bit_cast<Bits>(previous[bone]) != std::bit_cast<Bits>(prepared->palette[bone]);
            pending.asset_id = asset_id;
            pending.prepared = std::move(prepared);
            const bool applied = !changed || apply_skin_pose(*rendering, instance, pending);
            if (applied && changed && hull_batching::enabled) batch_mark(entity_id);
            note_idle_unbound(instance, IdleDisturbance::other_bind);
            note_idle_unposed(pending, IdleDisturbance::other_bind);
            if (!applied) return failure(diagnostic_codes::invalid_skin_pose, "Godot skeleton palette binding failed");
            if (changed && translation_) follow_pose(entity_id, resource);
            return core::Result<void>::success();
        }
    }
    bool idle_tracked = false;
    auto result = bind_skin_pose_body(entity_id, asset_id, resource, std::move(prepared), shared_idle_group, idle_tracked);
    if (!idle_tracked) track_idle_binding(entity_id, asset_id, resource, shared_idle_group, static_cast<bool>(result));
    if (result && translation_ && resource.rigid_bone >= 0) follow_pose(entity_id, resource);
    return result;
}

void GodotRenderer::Impl::track_idle_binding(const sim::EntityId entity_id, const sim::AssetId asset_id,
    const Resource& resource, const std::uint64_t shared_idle_group, const bool bound) {
    // An entity holds its placement's palette when its retained pose is that palette and, if it has an
    // instance, the instance's skeleton shows it. An entity without an instance is the common case (culled or
    // batched hulls): the retained pose is what a later instance will be built from.
    const auto found = instances_.find(entity_id);
    const auto pending = skin_poses_.find(entity_id);
    Instance* instance = found == instances_.end() ? nullptr : &found->second;
    PendingPose* pose = pending == skin_poses_.end() ? nullptr : &pending->second;
    if (!shared_idle_group) {
        if (instance) note_idle_unbound(*instance, IdleDisturbance::other_bind);
        if (pose) note_idle_unposed(*pose, IdleDisturbance::other_bind);
        return;
    }
    const bool pose_kept = bound && pose && pose->asset_id == asset_id;
    const bool skeleton_shows = resource.billboard_modes.empty() && (!instance || instance->asset_id == asset_id);
    if (pose_kept && skeleton_shows) {
        // Billboard skeletons are rewritten by their refresh, so they never count as holding the idle palette.
        if (pose->idle_group != shared_idle_group) note_idle_unposed(*pose, IdleDisturbance::other_bind);
        pose->idle_group = shared_idle_group;
        if (instance) {
            if (instance->idle_group != shared_idle_group) note_idle_unbound(*instance, IdleDisturbance::other_bind);
            instance->idle_group = shared_idle_group;
        }
        return;
    }
    const auto reason = !bound ? IdleDisturbance::bind_failed
        : instance && instance->asset_id != asset_id ? IdleDisturbance::asset_mismatch
        : IdleDisturbance::billboard;
    if (pose && pose->idle_group != shared_idle_group) note_idle_unposed(*pose, reason);
    else if (pose) pose->idle_group = 0;
    if (instance && instance->idle_group != shared_idle_group) note_idle_unbound(*instance, reason);
    else if (instance) instance->idle_group = 0;
    note_idle_missed(shared_idle_group, reason);
}

core::Result<void> GodotRenderer::Impl::bind_skin_pose_body(const sim::EntityId entity_id,
    const sim::AssetId asset_id, const Resource& resource, std::shared_ptr<const SkinPosePalette<Transform3D>> prepared,
    const std::uint64_t shared_idle_group, bool& idle_tracked) {
    const auto owner = render_categories::fighter_experiment() ? diagnostic_owners_.find(entity_id) : diagnostic_owners_.end();
    const bool fighter = owner != diagnostic_owners_.end() && render_categories::authored_fighter(owner->second.categories);
    if (fighter) render_categories::begin_fighter_frame(static_cast<std::uint64_t>(Engine::get_singleton()->get_process_frames()));
    SkinPoseTimer fighter_binding(fighter ? &render_categories::fighter_work.binding_cpu_ms : nullptr);
    if (fighter) ++render_categories::fighter_work.bindings;
    SkinPoseTimer binding(skin_profile_ ? &skin_work_.binding_ms : nullptr);
    if (skin_profile_) ++skin_work_.bindings;
    const auto* const plan = shared_idle_group ? find_shared_idle_plan(shared_idle_group) : nullptr;
    auto* const existing = instance_lookup_.find(instances_, entity_id);
    auto* shared_rendering = RenderingServer::get_singleton();
    // Hull batching composes with sharing: pieces it takes (bind pose) are hidden and drawn from a
    // multimesh, every other multi-surface idle piece keeps the shared skeleton.
    const bool shared_request = skin_batch_active_
        && shared_idle_group && prepared && plan != nullptr && plan->surfaces > 1
        && resource.billboard_modes.empty() && plan->used.size() == prepared->palette.size()
        && resource.skin_used_bones.size() == plan->used.size()
        && existing != nullptr && existing->second.asset_id == asset_id
        && existing->second.skeleton.is_valid() && shared_rendering;
    if (shared_request) {
        auto& pending = skin_poses_[entity_id];
        auto shared = shared_idle_batch_.find(prepared.get());
        const bool first = shared == shared_idle_batch_.end();
        // Batching keys on the retained palette, so ask whether this surface's used bones moved
        // before the shared palette replaces it (the same test the unshared path applies below).
        bool pose_moved = false;
        const bool reuse_diff = !first && hull_batching::enabled && pending.asset_id == asset_id
            && shared->second.prev_prepared != nullptr && pending.prepared.get() == shared->second.prev_prepared;
        if (hull_batching::enabled) {
            if (reuse_diff) {
                const auto& diff = shared->second.diff;
                const auto& used = resource.skin_used_bones;
                const std::size_t n = std::min(diff.size(), used.size());
                for (std::size_t bone = 0; bone < n; ++bone) {
                    if (diff[bone] && used[bone]) { pose_moved = true; break; }
                }
            } else {
                skin_palette_changes(pending.active_palette(), prepared->palette, skin_changes_, pending.asset_id != asset_id);
                const auto& used = resource.skin_used_bones;
                const std::size_t n = std::min(skin_changes_.size(), used.size());
                for (std::size_t bone = 0; bone < n; ++bone) {
                    if (skin_changes_[bone] && used[bone]) { pose_moved = true; break; }
                }
            }
        }
        if (first && existing->second.shared_idle_skeleton
            && existing->second.shared_idle_skeleton->group != shared_idle_group
            && !detach_shared_idle(*shared_rendering, existing->second))
            return failure(diagnostic_codes::invalid_skin_pose, "could not detach shared idle skeleton");
        const auto previous_asset = std::exchange(pending.asset_id, asset_id);
        auto previous_prepared = std::exchange(pending.prepared, prepared);
        if (first) {
            if (!existing->second.shared_idle_skeleton) {
                auto group = std::make_shared<SharedIdleSkeleton>();
                group->rid = existing->second.skeleton;
                group->group = shared_idle_group;
                existing->second.shared_idle_skeleton = std::move(group);
            }
            SharedIdleBatchEntry batch_entry;
            batch_entry.skeleton = existing->second.shared_idle_skeleton;
            if (hull_batching::enabled && previous_asset == asset_id && previous_prepared) {
                batch_entry.prev_prepared = previous_prepared.get();
                batch_entry.diff = skin_changes_;
            }
            shared = shared_idle_batch_.emplace(prepared.get(), std::move(batch_entry)).first;
            auto& group = *shared->second.skeleton;
            skin_palette_changes(group.palette, prepared->palette, skin_changes_, false);
            if (group.valid_bones.size() != skin_changes_.size()) group.valid_bones.assign(skin_changes_.size(), 0);
            if (group.palette.size() != prepared->palette.size()) group.palette.resize(prepared->palette.size());
            for (std::size_t bone = 0; bone < skin_changes_.size(); ++bone) {
                skin_changes_[bone] = plan->used[bone] && (skin_changes_[bone] || !group.valid_bones[bone]);
            }
            if (!apply_skin_pose(*shared_rendering, existing->second, pending, skin_changes_, skin_profile_ ? &skin_work_ : nullptr,
                    render_categories::enabled ? &skin_census_ : nullptr, 0)) {
                // The batch map must not point at a group whose palette was not written.
                shared_idle_batch_.erase(shared);
                // Nor may the retained pose claim a palette that was never shown.
                pending.asset_id = previous_asset;
                pending.prepared = std::move(previous_prepared);
                return failure(diagnostic_codes::invalid_skin_pose, "shared idle skeleton binding failed");
            }
            for (std::size_t bone = 0; bone < group.palette.size(); ++bone) {
                if (plan->used[bone]) {
                    group.palette[bone] = prepared->palette[bone];
                    group.valid_bones[bone] = 1;
                }
            }
        } else if (existing->second.shared_idle_skeleton != shared->second.skeleton) {
            shared_rendering->instance_attach_skeleton(existing->second.rid, shared->second.skeleton->rid);
            release_instance_skeleton(shared_rendering, existing->second);
            existing->second.shared_idle_skeleton = shared->second.skeleton;
            existing->second.skeleton = shared->second.skeleton->rid;
        }
        if (pose_moved) batch_mark(entity_id);
        // Inline track_idle_binding using already-fetched pointers (avoids two hash/tree lookups per surface).
        if (pending.idle_group != shared_idle_group) note_idle_unposed(pending, IdleDisturbance::other_bind);
        pending.idle_group = shared_idle_group;
        if (existing->second.idle_group != shared_idle_group) note_idle_unbound(existing->second, IdleDisturbance::other_bind);
        existing->second.idle_group = shared_idle_group;
        idle_tracked = true;
        return core::Result<void>::success();
    }
    bool detached = false;
    if (!shared_request) {
        if (existing != nullptr && existing->second.shared_idle_skeleton) {
            if (auto* rendering = RenderingServer::get_singleton()) {
                if (!detach_shared_idle(*rendering, existing->second))
                    return failure(diagnostic_codes::invalid_skin_pose, "could not detach shared idle skeleton");
                detached = true;
            }
        }
    }
    if (prepared) {
        auto& pending = skin_poses_[entity_id];
        skin_palette_changes(pending.active_palette(), prepared->palette, skin_changes_, pending.asset_id != asset_id);
        pending.asset_id = asset_id;
        pending.prepared = std::move(prepared);
    }
    // A shared skeleton can have advanced since this instance last retained
    // a pose. Restore every used bone after detaching before diffing resumes.
    if (detached) std::fill(skin_changes_.begin(), skin_changes_.end(), 1);
    const PendingPose& pose = skin_poses_.at(entity_id);
    const auto instance = instances_.find(entity_id);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (instance != instances_.end() && instance->second.asset_id == asset_id && rendering) {
        if (resource.billboard_modes.empty()
            && !filter_skin_palette_changes(skin_changes_, resource.skin_used_bones)) {
            return failure(diagnostic_codes::invalid_skin_pose, "skin palette usage does not match the skeleton");
        }
        // A billboard refresh may have replaced the base palette: restore it
        // completely before that refresh. Ordinary skeletons retain unchanged
        // bones, so only byte-different palette matrices cross the engine API.
        const auto changes = resource.billboard_modes.empty()
            ? std::span<const std::uint8_t>(skin_changes_) : std::span<const std::uint8_t>{};
        if (!apply_skin_pose(*rendering, instance->second, pose, changes, skin_profile_ ? &skin_work_ : nullptr,
                render_categories::enabled ? &skin_census_ : nullptr, shared_idle_group ? 0 : 1)) {
            return failure(diagnostic_codes::invalid_skin_pose,
                "Godot skeleton palette binding failed");
        }
        if (!resource.billboard_modes.empty()) {
            refresh_billboards(*rendering, entity_id, instance->second, resource);
        }
        // Only a changed palette can change whether the piece still draws in its bind pose.
        if (hull_batching::enabled && std::any_of(skin_changes_.begin(), skin_changes_.end(),
                [](const std::uint8_t changed) { return changed != 0; })) batch_mark(entity_id);
    }
    return core::Result<void>::success();
}

void GodotRenderer::Impl::set_tread_offset(const sim::EntityId entity_id, const std::array<float, 2>& offset) {
    const auto [entry, inserted] = tread_offsets_.try_emplace(entity_id, offset);
    if (!inserted && entry->second == offset) return;
    entry->second = offset;
    if (inserted) batch_mark(entity_id);
    if (const auto instance = instances_.find(entity_id); instance != instances_.end()) {
        if (auto* rendering = RenderingServer::get_singleton())
            rendering->instance_geometry_set_shader_parameter(instance->second.rid,
                StringName("eawr_tread_offset"), Vector2(offset[0], offset[1]));
    }
}

void GodotRenderer::Impl::set_light_scale(const sim::EntityId entity_id, const std::array<float, 3>& rgb) {
    const bool unit = rgb == std::array<float, 3>{1.0F, 1.0F, 1.0F};
    if (unit && light_scales_.empty()) return;
    const auto current = light_scales_.find(entity_id);
    if (unit ? current == light_scales_.end() : current != light_scales_.end() && current->second == rgb) return;
    if (unit) light_scales_.erase(current);
    else light_scales_[entity_id] = rgb;
    const auto instance = instances_.find(entity_id);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (instance != instances_.end() && rendering) apply_light_scale(*rendering, entity_id, instance->second);
    batch_mark(entity_id);
}

void GodotRenderer::Impl::apply_light_scale(
    RenderingServer& rendering, const sim::EntityId entity_id, const Instance& instance) const {
    const auto scale = light_scales_.find(entity_id);
    const std::array<float, 3> rgb = scale == light_scales_.end() ? std::array<float, 3>{1.0F, 1.0F, 1.0F} : scale->second;
    rendering.instance_geometry_set_shader_parameter(
        instance.rid, StringName("eawr_unit_light_scale"), Vector3(rgb[0], rgb[1], rgb[2]));
}

void GodotRenderer::Impl::set_beacon_style(const sim::EntityId entity_id, const std::array<float, 3>& rgb) {
    const auto old = beacon_colours_.find(entity_id);
    if (old != beacon_colours_.end() && old->second == rgb) return;
    beacon_colours_.insert_or_assign(entity_id, rgb);
    const auto instance = instances_.find(entity_id);
    if (instance != instances_.end()) {
        if (auto* rendering = RenderingServer::get_singleton()) apply_beacon_style(*rendering, entity_id, instance->second);
    }
}

void GodotRenderer::Impl::apply_beacon_style(RenderingServer& rendering, const sim::EntityId entity_id,
                                             Instance& instance) {
    const auto found = beacon_colours_.find(entity_id);
    if (found == beacon_colours_.end()) return;
    if (!beacon_fill_material_.is_valid()) {
        beacon_fill_shader_ = rendering.shader_create();
        rendering.shader_set_code(beacon_fill_shader_,
            "shader_type spatial; render_mode unshaded, cull_disabled, depth_draw_never; "
            "instance uniform vec4 beacon_colour : source_color = vec4(1.0); "
            "void fragment() { ALBEDO = beacon_colour.rgb; ALPHA = 1.0; }");
        beacon_fill_material_ = rendering.material_create();
        rendering.material_set_shader(beacon_fill_material_, beacon_fill_shader_);
        beacon_outline_shader_ = rendering.shader_create();
        rendering.shader_set_code(beacon_outline_shader_,
            "shader_type spatial; render_mode unshaded, cull_front, depth_draw_never; "
            "instance uniform vec4 beacon_colour : source_color = vec4(1.0); "
            "instance uniform vec3 beacon_outline_pivot = vec3(0.0); "
            "const float beacon_outline_pixels = 2.0; "
            "const float beacon_outline_projection_epsilon = 0.00001; "
            "const float beacon_outline_uniform_epsilon = 0.00001; "
            "void vertex() { "
            "vec4 clip = PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(VERTEX, 1.0); "
            "vec4 centre = PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(beacon_outline_pivot, 1.0); "
            "if (clip.w > beacon_outline_projection_epsilon && centre.w > beacon_outline_projection_epsilon) { "
            "vec2 radial = (clip.xy / clip.w - centre.xy / centre.w) * VIEWPORT_SIZE; "
            "float radial_length = length(radial); "
            "if (radial_length > beacon_outline_projection_epsilon) "
            "clip.xy += radial / radial_length * (2.0 * beacon_outline_pixels / VIEWPORT_SIZE) * clip.w; "
            "} POSITION = clip; } "
            "void fragment() { ALBEDO = vec3(1.0) - beacon_colour.rgb * beacon_outline_uniform_epsilon; ALPHA = 1.0; }");
        beacon_outline_material_ = rendering.material_create();
        rendering.material_set_shader(beacon_outline_material_, beacon_outline_shader_);
        // Transparent passes sort by priority and do not write depth: the fill covers the shell's interior.
        constexpr int beacon_outline_priority = -1;
        rendering.material_set_render_priority(beacon_outline_material_, beacon_outline_priority);
        rendering.material_set_next_pass(beacon_outline_material_, beacon_fill_material_);
    }
    // This instance has a per-instance shader and parameter, so it cannot share a batched material.
    instance.translated_parameters = true;
    batch_mark(entity_id);
    rendering.instance_geometry_set_material_override(instance.rid, beacon_outline_material_);
    const auto& rgb = found->second;
    rendering.instance_geometry_set_shader_parameter(instance.rid, StringName("beacon_colour"),
        Vector4(rgb[0], rgb[1], rgb[2], 1.0F));
    Vector3 pivot;
    const auto resource = resources_.find(instance.asset_id);
    if (resource != resources_.end() && resource->second.batch_bounds)
        pivot = resource->second.batch_bounds->get_center();
    rendering.instance_geometry_set_shader_parameter(instance.rid, StringName("beacon_outline_pivot"), pivot);
}

// OS-R2. Two chained transparent passes on every surface of the unit (the engine's material overlay):
//  mark - depth-tested, writes nothing visible; where the unit's own fragment is the nearest surface it marks the
//         stencil. The position is nudged a hair toward the camera so the equal-depth fragment of the opaque pass
//         passes the test whatever the other shader's rounding.
//  draw - no depth test, where the stencil is not marked: those are the fragments something else covers. It marks
//         what it draws, so an overlap of the unit's own surfaces blends the colour once.
// Both passes sort by priority, so every unit's mark pass runs before any silhouette is drawn. Units that carry a
// silhouette therefore do not hide one another (the retail model marks them non-occluding, OS-07). That holds also while
// a unit's own silhouette is held back (OS-08): it then keeps the mark pass alone, or the silhouette of a unit behind it
// would be drawn over it.
namespace {
constexpr const char* silhouette_mark_code =
    "shader_type spatial; render_mode unshaded, depth_draw_never, cull_back, blend_mix; "
    "stencil_mode write, compare_always, 64; "
    "void vertex() { vec4 clip = PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(VERTEX, 1.0); "
    "clip.z *= 1.00002; POSITION = clip; } "
    "void fragment() { ALBEDO = vec3(0.0); ALPHA = 0.0; }";
constexpr const char* silhouette_draw_code =
    "shader_type spatial; render_mode unshaded, depth_test_disabled, depth_draw_never, cull_back, blend_mix; "
    "stencil_mode read, write, compare_not_equal, 64; "
    "uniform vec4 eawr_silhouette_colour : source_color = vec4(1.0); "
    "void fragment() { ALBEDO = eawr_silhouette_colour.rgb; ALPHA = CAMERA_VISIBLE_LAYERS == 262144u ? 0.0 : eawr_silhouette_colour.a; }";
static_assert(water_view::mirror_layer == 262144U); // no silhouettes in the mirror picture (LWD-16)
// A translated solid effect that blends keeps the priority of the solid phase (S-42); every other blended surface is see-through.
template <class Resource> [[nodiscard]] bool draws_among_solids(const Resource& resource) noexcept {
    return resource.pass == RenderPass::opaque || resource.pass == RenderPass::alpha_tested
        || resource.priority == blended_solid_priority || resource.priority == soft_solid_priority;
}
[[nodiscard]] std::uint32_t pack_silhouette(const std::array<std::uint8_t, 3>& rgb, const std::uint8_t alpha) noexcept {
    return (static_cast<std::uint32_t>(rgb[0]) << 24U) | (static_cast<std::uint32_t>(rgb[1]) << 16U)
        | (static_cast<std::uint32_t>(rgb[2]) << 8U) | alpha;
}
} // namespace

void GodotRenderer::Impl::set_occlusion_silhouette(const sim::EntityId entity_id, const std::array<std::uint8_t, 3>& rgb,
                                                   const std::uint8_t alpha) {
    const std::uint32_t key = pack_silhouette(rgb, alpha);
    RenderingServer* rendering = RenderingServer::get_singleton();
    const auto current = silhouettes_.find(entity_id);
    if (current != silhouettes_.end() && current->second == key) {
        show_occlusion_silhouette(entity_id, true);
        return;
    }
    silhouettes_held_.erase(entity_id);
    if (current != silhouettes_.end()) release_silhouette_material(rendering, current->second);
    silhouettes_.insert_or_assign(entity_id, key);
    auto material = silhouette_materials_.find(key);
    if (material == silhouette_materials_.end()) {
        SilhouetteMaterial created;
        if (rendering) {
            if (!silhouette_mark_shader_.is_valid()) {
                silhouette_mark_shader_ = rendering->shader_create();
                rendering->shader_set_code(silhouette_mark_shader_, silhouette_mark_code);
                silhouette_draw_shader_ = rendering->shader_create();
                rendering->shader_set_code(silhouette_draw_shader_, silhouette_draw_code);
                silhouette_held_material_ = rendering->material_create();
                rendering->material_set_shader(silhouette_held_material_, silhouette_mark_shader_);
                rendering->material_set_render_priority(silhouette_held_material_, silhouette_mark_priority);
            }
            created.mark = rendering->material_create();
            created.draw = rendering->material_create();
            rendering->material_set_shader(created.mark, silhouette_mark_shader_);
            rendering->material_set_shader(created.draw, silhouette_draw_shader_);
            rendering->material_set_render_priority(created.mark, silhouette_mark_priority);
            rendering->material_set_render_priority(created.draw, silhouette_draw_priority);
            rendering->material_set_param(created.draw, StringName("eawr_silhouette_colour"),
                Color(static_cast<float>(rgb[0]) / 255.0F, static_cast<float>(rgb[1]) / 255.0F,
                      static_cast<float>(rgb[2]) / 255.0F, static_cast<float>(alpha) / 255.0F));
            rendering->material_set_next_pass(created.mark, created.draw);
        }
        material = silhouette_materials_.emplace(key, created).first;
    }
    ++material->second.users;
    const auto instance = instances_.find(entity_id);
    if (instance != instances_.end() && rendering) apply_occlusion_silhouette(*rendering, entity_id, instance->second);
    batch_mark(entity_id);
}

void GodotRenderer::Impl::clear_occlusion_silhouette(const sim::EntityId entity_id) {
    const auto current = silhouettes_.find(entity_id);
    if (current == silhouettes_.end()) return;
    const std::uint32_t key = current->second;
    silhouettes_.erase(current);
    silhouettes_held_.erase(entity_id);
    RenderingServer* rendering = RenderingServer::get_singleton();
    const auto instance = instances_.find(entity_id);
    if (instance != instances_.end() && rendering)
        rendering->instance_geometry_set_material_overlay(instance->second.rid, RID());
    release_silhouette_material(rendering, key);
    batch_mark(entity_id);
}

void GodotRenderer::Impl::show_occlusion_silhouette(const sim::EntityId entity_id, const bool shown) {
    if (!silhouettes_.contains(entity_id)) return;
    if (!(shown ? silhouettes_held_.erase(entity_id) != 0 : silhouettes_held_.insert(entity_id).second)) return;
    RenderingServer* rendering = RenderingServer::get_singleton();
    const auto instance = instances_.find(entity_id);
    if (instance != instances_.end() && rendering) apply_occlusion_silhouette(*rendering, entity_id, instance->second);
}

void GodotRenderer::Impl::release_silhouette_material(RenderingServer* rendering, const std::uint32_t key) {
    const auto material = silhouette_materials_.find(key);
    if (material == silhouette_materials_.end()) return;
    if (--material->second.users > 0) return;
    if (rendering) {
        if (material->second.mark.is_valid()) rendering->free_rid(material->second.mark);
        if (material->second.draw.is_valid()) rendering->free_rid(material->second.draw);
    }
    silhouette_materials_.erase(material);
}

void GodotRenderer::Impl::apply_occlusion_silhouette(
    RenderingServer& rendering, const sim::EntityId entity_id, const Instance& instance) const {
    const auto entry = silhouettes_.find(entity_id);
    if (entry == silhouettes_.end()) return;
    // OS-09: only a surface among the solid objects (S-42) takes one. A shield bubble or a glow has none.
    const auto resource = resources_.find(instance.asset_id);
    const auto material = silhouette_materials_.find(entry->second);
    RID overlay;
    if (resource != resources_.end() && draws_among_solids(resource->second) && material != silhouette_materials_.end())
        overlay = silhouettes_held_.contains(entity_id) ? silhouette_held_material_ : material->second.mark;
    rendering.instance_geometry_set_material_overlay(instance.rid, overlay);
}

void GodotRenderer::Impl::set_unit_colorization(const sim::EntityId entity_id, const std::array<float, 3>& rgb) {
    const auto current = colorizations_.find(entity_id);
    if (current != colorizations_.end() && current->second == rgb) return;
    colorizations_.insert_or_assign(entity_id, rgb);
    const auto instance = instances_.find(entity_id);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (instance != instances_.end() && rendering) apply_unit_colorization(*rendering, entity_id, instance->second);
    batch_mark(entity_id);
}

void GodotRenderer::Impl::clear_unit_colorization(const sim::EntityId entity_id) {
    if (colorizations_.erase(entity_id) == 0) return;
    const auto instance = instances_.find(entity_id);
    if (instance != instances_.end()) {
        if (auto* rendering = RenderingServer::get_singleton())
            rendering->instance_geometry_set_shader_parameter(instance->second.rid,
                StringName("eawr_unit_colorization"), Vector4(0, 0, 0, -1.0F));
    }
    batch_mark(entity_id);
}

void GodotRenderer::Impl::set_unit_hologram(const sim::EntityId entity_id, const std::array<float, 3>& rgb, const float fill) {
    const Hologram value{rgb, fill};
    const auto current = holograms_.find(entity_id);
    if (current != holograms_.end() && current->second == value) return;
    holograms_.insert_or_assign(entity_id, value);
    const auto instance = instances_.find(entity_id);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (instance != instances_.end() && rendering) apply_unit_hologram(*rendering, entity_id, instance->second);
}

void GodotRenderer::Impl::clear_unit_hologram(const sim::EntityId entity_id) {
    if (holograms_.erase(entity_id) == 0) return;
    const auto instance = instances_.find(entity_id);
    if (instance == instances_.end()) return;
    if (auto* rendering = RenderingServer::get_singleton()) {
        rendering->instance_geometry_set_shader_parameter(instance->second.rid, StringName("eawr_unit_hologram"), Vector4(0, 0, 0, -1.0F));
        rendering->instance_geometry_set_shader_parameter(instance->second.rid, StringName("eawr_unit_hologram_fill"), -1.0F);
    }
}

void GodotRenderer::Impl::apply_unit_hologram(
    RenderingServer& rendering, const sim::EntityId entity_id, const Instance& instance) const {
    const auto hologram = holograms_.find(entity_id);
    if (hologram == holograms_.end()) return;
    const auto& rgb = hologram->second.rgb;
    rendering.instance_geometry_set_shader_parameter(
        instance.rid, StringName("eawr_unit_hologram"), Vector4(rgb[0], rgb[1], rgb[2], 1.0F));
    rendering.instance_geometry_set_shader_parameter(
        instance.rid, StringName("eawr_unit_hologram_fill"), hologram->second.fill);
}

void GodotRenderer::Impl::apply_unit_colorization(
    RenderingServer& rendering, const sim::EntityId entity_id, const Instance& instance) const {
    const auto colour = colorizations_.find(entity_id);
    if (colour == colorizations_.end()) return;
    const auto& rgb = colour->second;
    rendering.instance_geometry_set_shader_parameter(
        instance.rid, StringName("eawr_unit_colorization"), Vector4(rgb[0], rgb[1], rgb[2], 1.0F));
}

// #535: the fog fade's alpha (space-fog-presentation.md FW-16 to FW-19).
// Geometry transparency supplies alpha to opaque/shield shaders; explicit-alpha
// mesh adapters use the same instance parameter instead of overriding the fade.
// Environment transparents draw first (FW-19), so the backdrop cannot paint over a fading hull.
void GodotRenderer::Impl::set_unit_opacity(const sim::EntityId entity_id, const float alpha) {
    const bool opaque = alpha >= 1.0F;
    const auto current = opacities_.find(entity_id);
    if (opaque ? current == opacities_.end() : current != opacities_.end() && current->second == alpha) return;
    if (opaque) opacities_.erase(current);
    else opacities_[entity_id] = alpha;
    const auto instance = instances_.find(entity_id);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (instance != instances_.end() && rendering) apply_unit_opacity(*rendering, entity_id, instance->second);
    if (alpha > 0.0F && !opaque) fading_part_returned(entity_id);
    batch_mark(entity_id);
}

void GodotRenderer::Impl::set_object_opacity(const std::span<const sim::EntityId> parts, const float alpha) {
    if (parts.empty()) return;
    for (const auto entity : parts) set_unit_opacity(entity, alpha);
    fading_objects_.set(parts, alpha);
    follow_fading_objects();
}

void GodotRenderer::Impl::order_fading_objects() {
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering) return;
    const auto numbers = [](const Vector3& value) { return std::array<float, 3>{static_cast<float>(value.x), static_cast<float>(value.y), static_cast<float>(value.z)}; };
    const auto eye = numbers(view_transform_.origin);
    fading_objects_.order<Instance*>(
        [&](const sim::EntityId entity) -> std::optional<detail::FadingObjects::Drawn<Instance*>> {
            const auto found = instances_.find(entity);
            if (found == instances_.end() || !found->second.visible || found->second.opacity <= 0.0F || found->second.opacity >= 1.0F) return {};
            const auto resource = resources_.find(found->second.asset_id);
            const bool solid = resource != resources_.end()
                && (resource->second.second || resource->second.description.pass != RenderPass::transparent);
            return {{detail::fade_part_depth(eye, numbers(world_transform(found->second).origin)), solid, &found->second}};
        },
        [&](Instance* const part, const std::optional<float> offset) {
            if (offset == part->fade_offset) return;
            part->fade_offset = offset;
            rendering->instance_set_pivot_data(part->rid, offset.value_or(part->sort_offset), !offset);
        });
    follow_fading_objects();
}

void GodotRenderer::Impl::fading_part_returned(const sim::EntityId entity) {
    fading_objects_.returned(entity);
    follow_fading_objects();
}

void GodotRenderer::Impl::order_fading_thunk(const std::int64_t address) { reinterpret_cast<Impl*>(address)->order_fading_objects(); }

void GodotRenderer::Impl::follow_fading_objects() {
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering || following_fades_ == !fading_objects_.idle()) return;
    // Godot compares the base callable when connecting and disconnecting, ignoring bind() arguments.
    // Galaxy and battle renderers can fade at the same time. Give each its own signal identity.
    class FadeOrder final : public CallableCustom {
    public:
        explicit FadeOrder(Impl* owner) : address_(reinterpret_cast<std::int64_t>(owner)) {}
        ObjectID get_object() const override { return {}; }
        bool is_valid() const override { return true; } // Impl disconnects before destroying its resources.
        String get_as_text() const override { return "GodotRenderer::order_fading_objects"; }
        std::uint32_t hash() const override { return hash_one_uint64(static_cast<std::uint64_t>(address_)); }
        CompareEqualFunc get_compare_equal_func() const override {
            return [](const CallableCustom* a, const CallableCustom* b) {
                return static_cast<const FadeOrder*>(a)->address_ == static_cast<const FadeOrder*>(b)->address_;
            };
        }
        CompareLessFunc get_compare_less_func() const override {
            return [](const CallableCustom* a, const CallableCustom* b) {
                return static_cast<const FadeOrder*>(a)->address_ < static_cast<const FadeOrder*>(b)->address_;
            };
        }
        int get_argument_count(bool& valid) const override { valid = true; return 0; }
        void call(const Variant**, int count, Variant&, GDExtensionCallError& error) const override {
            error = {};
            if (count != 0) { error.error = GDEXTENSION_CALL_ERROR_TOO_MANY_ARGUMENTS; return; }
            Impl::order_fading_thunk(address_);
        }
    private:
        std::int64_t address_;
    };
    const Callable order(memnew(FadeOrder(this)));
    if (following_fades_) {
        rendering->disconnect("frame_pre_draw", order);
        following_fades_ = false;
    } else {
        following_fades_ = rendering->connect("frame_pre_draw", order) == godot::OK;
    }
}

// What the engine draws before or after all other see-through objects is not one of them, such as the grass of S-42.
bool GodotRenderer::Impl::sorted_by_distance(const Resource& resource) const noexcept {
    return resource.description.pass == RenderPass::transparent
        && resource.priority.value_or(render_pass_priority(RenderPass::transparent)) == render_pass_priority(RenderPass::transparent);
}

void GodotRenderer::Impl::set_sort_place(const sim::EntityId entity_id, const std::array<float, 3>& middle, const std::uint32_t number) {
    sort_places_.insert_or_assign(entity_id, std::pair{Vector3(middle[0], middle[1], middle[2]), static_cast<float>(number) * sort_box::step});
    const auto instance = instances_.find(entity_id);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (instance == instances_.end() || !rendering) return;
    const auto resource = resources_.find(instance->second.asset_id);
    if (resource == resources_.end()) return;
    note_sort_place(*rendering, entity_id, instance->second, resource->second);
    send_place(*rendering, instance->second);
}

// The box itself goes with the place of the object (send_engine_box).
void GodotRenderer::Impl::note_sort_place(
    RenderingServer& rendering, const sim::EntityId entity_id, Instance& instance, const Resource& resource) const {
    const auto place = sort_places_.find(entity_id);
    const bool sorted = place != sort_places_.end() && sorted_by_distance(resource);
    const float offset = sorted ? place->second.second : 0.0F;
    instance.sort_middle = sorted ? std::optional(place->second.first) : std::nullopt;
    if (offset == instance.sort_offset) return;
    instance.sort_offset = offset;
    if (!instance.fade_offset) rendering.instance_set_pivot_data(instance.rid, offset, true);
}

void GodotRenderer::Impl::set_distance_fade(const sim::EntityId entity_id, const float fade) {
    const bool unit = fade >= 1.0F;
    const auto current = distance_fades_.find(entity_id);
    if (unit ? current == distance_fades_.end() : current != distance_fades_.end() && current->second == fade) return;
    if (unit) distance_fades_.erase(current);
    else distance_fades_[entity_id] = fade;
    const auto instance = instances_.find(entity_id);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (instance != instances_.end() && rendering) apply_distance_fade(*rendering, entity_id, instance->second);
    if (translation_ && instance != instances_.end() && batch_translated_asset(instance->second.asset_id)) batch_mark(entity_id);
}

GodotRenderer::UploadedInstanceParameters GodotRenderer::Impl::uploaded_instance_parameters(const sim::EntityId entity_id) const {
    UploadedInstanceParameters result;
    const auto instance = instances_.find(entity_id);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (instance == instances_.end() || !rendering) return result;
    result.instance = true;
    const Vector3 light = rendering->instance_geometry_get_shader_parameter(instance->second.rid, StringName("eawr_unit_light_scale"));
    result.light_scale = {light.x, light.y, light.z};
    result.distance_fade = static_cast<float>(
        double(rendering->instance_geometry_get_shader_parameter(instance->second.rid, StringName("eawr_distance_fade"))));
    result.opacity = static_cast<float>(
        double(rendering->instance_geometry_get_shader_parameter(instance->second.rid, StringName("eawr_unit_opacity"))));
    return result;
}

void GodotRenderer::Impl::apply_distance_fade(
    RenderingServer& rendering, const sim::EntityId entity_id, const Instance& instance) const {
    const auto fade = distance_fades_.find(entity_id);
    rendering.instance_geometry_set_shader_parameter(instance.rid, StringName("eawr_distance_fade"),
        std::clamp(fade == distance_fades_.end() ? 1.0F : fade->second, 0.0F, 1.0F));
}

void GodotRenderer::Impl::apply_unit_opacity(
    RenderingServer& rendering, const sim::EntityId entity_id, Instance& instance) const {
    const auto opacity = opacities_.find(entity_id);
    const float alpha = opacity == opacities_.end() ? 1.0F : opacity->second;
    const float clamped = std::clamp(alpha, 0.0F, 1.0F);
    // SAC-33: a translated effect takes the fade as its light scale's alpha and does with it what its file says. The engine's own
    // transparency on top would count it twice.
    const bool translated = batch_translated_asset(instance.asset_id);
    const auto resource = resources_.find(instance.asset_id);
    const bool solid = translated || (resource != resources_.end() && legacy::keeps_strength(resource->second.description));
    instance.opacity = clamped;
    instance.faded_out = clamped <= 0.0F || (clamped < 1.0F && instance.shadow_only);
    if (clamped >= 1.0F && instance.fade_offset) {
        rendering.instance_set_pivot_data(instance.rid, instance.sort_offset, true);
        instance.fade_offset.reset();
    }
    apply_visibility(rendering, instance, instance.visible);
    rendering.instance_geometry_set_transparency(instance.rid, solid ? 0.0F : 1.0F - clamped);
    rendering.instance_geometry_set_shader_parameter(instance.rid, StringName("eawr_unit_opacity"), clamped);
    // Geometry transparency does not attenuate a shadow. Suppress the opaque
    // silhouette while fading, then restore this asset's original policy.
    rendering.instance_geometry_set_cast_shadows_setting(instance.rid, shadow_setting(instance.asset_id,
        clamped >= 1.0F && instance.created_casts && render_categories::engine_casts(true)));
    if (render_categories::enabled) {
        instance.category_casts = clamped >= 1.0F && instance.created_casts;
        // Opacity can override the policy last sent by the opt-in traversal.
        instance.diagnostic_cast_rid = {};
    }
}

core::Result<void> GodotRenderer::Impl::set_material_priority(const sim::AssetId asset_id, const std::int32_t priority) {
    const auto resource = resources_.find(asset_id);
    if (resource == resources_.end()) return failure(diagnostic_codes::missing_asset, "cannot order a missing renderer asset");
    if (priority < -128 || priority > 127) return failure(diagnostic_codes::invalid_material, "material priority exceeds the renderer range");
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering) return failure(diagnostic_codes::backend_unavailable, "RenderingServer is unavailable");
    if (!separate_hull(*rendering, asset_id, resource->second))
        return failure(diagnostic_codes::upload_failed, "could not copy the translated material pair");
    resource->second.priority = priority;
    rendering->material_set_render_priority(resource->second.material, priority);
    const auto consumer = fog_consumers_.find(asset_id);
    if (consumer != fog_consumers_.end() && consumer->second.material.is_valid())
        rendering->material_set_render_priority(consumer->second.material, priority);
    return core::Result<void>::success();
}

void GodotRenderer::Impl::clear_skin_pose(const sim::EntityId entity_id) {
    const auto pose = skin_poses_.find(entity_id);
    if (pose == skin_poses_.end()) return;
    const auto instance = instances_.find(entity_id);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (instance != instances_.end() && rendering && !detach_shared_idle(*rendering, instance->second)) return;
    note_idle_unposed(pose->second, IdleDisturbance::cleared);
    skin_poses_.erase(pose);
    batch_mark(entity_id);
    // A live instance returns to the rest palette it had before any pose,
    // exactly as bind_instance_skin leaves an unposed skeleton.
    if (instance != instances_.end()) note_idle_unbound(instance->second, IdleDisturbance::cleared);
    if (instance != instances_.end() && rendering && instance->second.rigid_bone >= 0) {
        // Skeleton-free piece: the bone returns to rest and the instance to its object transform.
        instance->second.bone_transform = instance->second.light_turn.value_or(Transform3D());
        if (!instance->second.batch_group) send_place(*rendering, instance->second);
        else batch_write_transform(entity_id, instance->second);
        if (const auto rested = resources_.find(instance->second.asset_id); translation_ && rested != resources_.end())
            follow_pose(entity_id, rested->second);
        return;
    }
    if (instance == instances_.end() || !rendering || !instance->second.skeleton.is_valid()) return;
    const auto resource = resources_.find(instance->second.asset_id);
    if (resource == resources_.end()) return;
    const Transform3D identity;
    for (std::size_t index = 0; index < resource->second.bone_count; ++index) {
        rendering->skeleton_bone_set_transform(instance->second.skeleton,
            static_cast<std::int32_t>(index), identity);
    }
    if (!resource->second.billboard_modes.empty()) {
        refresh_billboards(*rendering, entity_id, instance->second, resource->second);
    }
}

void GodotRenderer::Impl::set_billboard_light(const sim::AssetId asset_id, const std::array<float, 3>& toward_light) {
    const auto found = resources_.find(asset_id);
    const Vector3 direction(toward_light[0], toward_light[1], toward_light[2]);
    if (found != resources_.end() && direction.is_finite() && direction.length_squared() > 0.0F) {
        found->second.billboard_light = direction.normalized();
        ++billboard_generation_; // #888: the next submit turns the billboards again
    }
}

core::Result<void> GodotRenderer::Impl::set_material_scalar(const sim::AssetId asset_id, const std::string_view binding,
                                                            const float value) {
    const auto resource = resources_.find(asset_id);
    if (resource == resources_.end()) {
        return failure(diagnostic_codes::missing_asset,
            "cannot set a material value on missing renderer asset " + std::to_string(asset_id));
    }
    std::vector<MaterialBinding>& bindings = resource->second.description.bindings;
    const auto bound = std::find_if(bindings.begin(), bindings.end(),
        [&](const MaterialBinding& item) { return item.name == binding; });
    if (bound == bindings.end() || !std::holds_alternative<float>(bound->value) || !std::isfinite(value)) {
        return failure(diagnostic_codes::invalid_material, "material value " + std::string(binding)
            + " is not a finite value for a scalar binding of renderer asset " + std::to_string(asset_id));
    }
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering) return failure(diagnostic_codes::backend_unavailable, "RenderingServer is unavailable");
    // The stored description configures a later fog variant, so it follows.
    if (!separate_hull(*rendering, asset_id, resource->second))
        return failure(diagnostic_codes::upload_failed, "could not copy the translated material pair");
    bound->value = value;
    const StringName name(bound->name.c_str());
    rendering->material_set_param(resource->second.material, name, value);
    const auto consumer = fog_consumers_.find(asset_id);
    if (consumer != fog_consumers_.end() && consumer->second.material.is_valid()
        && consumer->second.material != resource->second.material) {
        rendering->material_set_param(consumer->second.material, name, value);
    }
    return core::Result<void>::success();
}

core::Result<void> GodotRenderer::Impl::set_material_vector3(const sim::AssetId asset_id, const std::string_view binding,
                                                            const std::array<float, 3>& value) {
    const auto resource = resources_.find(asset_id);
    if (resource == resources_.end()) return failure(diagnostic_codes::missing_asset,
        "cannot set a material value on missing renderer asset " + std::to_string(asset_id));
    auto& bindings = resource->second.description.bindings;
    const auto bound = std::find_if(bindings.begin(), bindings.end(),
        [&](const MaterialBinding& item) { return item.name == binding; });
    if (bound == bindings.end() || !std::holds_alternative<assets::Vec3f>(bound->value)
        || !std::all_of(value.begin(), value.end(), [](const float component) { return std::isfinite(component); })) {
        return failure(diagnostic_codes::invalid_material, "material value " + std::string(binding)
            + " is not a finite value for a vector3 binding of renderer asset " + std::to_string(asset_id));
    }
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering) return failure(diagnostic_codes::backend_unavailable, "RenderingServer is unavailable");
    if (!separate_hull(*rendering, asset_id, resource->second))
        return failure(diagnostic_codes::upload_failed, "could not copy the translated material pair");
    bound->value = assets::Vec3f{value[0], value[1], value[2]};
    const StringName name(bound->name.c_str());
    const Vector3 vector(value[0], value[1], value[2]);
    rendering->material_set_param(resource->second.material, name, vector);
    const auto consumer = fog_consumers_.find(asset_id);
    if (consumer != fog_consumers_.end() && consumer->second.material.is_valid()
        && consumer->second.material != resource->second.material)
        rendering->material_set_param(consumer->second.material, name, vector);
    return core::Result<void>::success();
}

[[nodiscard]] std::vector<GodotRenderer::SkinBindingEvidence> GodotRenderer::Impl::skin_bindings() const {
    std::vector<GodotRenderer::SkinBindingEvidence> result;
    for (const auto& [entity_id, instance] : instances_) {
        if (!instance.skeleton.is_valid() && instance.rigid_bone < 0) continue;
        const auto pose = skin_poses_.find(entity_id);
        if (pose == skin_poses_.end() || pose->second.asset_id != instance.asset_id) continue;
        result.push_back({entity_id, instance.asset_id, pose->second.active_palette().size()});
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        return left.entity_id < right.entity_id;
    });
    return result;
}

[[nodiscard]] GodotRenderer::LifecycleCounts GodotRenderer::Impl::lifecycle_counts() const noexcept {
    GodotRenderer::LifecycleCounts counts{
        .assets = resources_.size(),
        .instances = instances_.size(),
        .skin_poses = skin_poses_.size(),
        .missing_asset_waits = missing_waits_.size(),
    };
    for (const auto& [entity, instance] : instances_) {
        static_cast<void>(entity);
        if (instance.skeleton.is_valid()) ++counts.skeletons;
        else if (instance.rigid_bone >= 0) ++counts.skeleton_free;
    }
    return counts;
}

[[nodiscard]] std::vector<GodotRenderer::InstanceEvidence> GodotRenderer::Impl::instance_evidence() const {
    std::vector<GodotRenderer::InstanceEvidence> result;
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering) return result;
    const Transform3D identity;
    for (const auto& [entity_id, instance] : instances_) {
        GodotRenderer::InstanceEvidence evidence{.entity_id = entity_id, .asset_id = instance.asset_id};
        evidence.visible = instance.visible;
        evidence.mesh_surfaces = rendering->mesh_get_surface_count(resources_.at(instance.asset_id).mesh);
        if (instance.rigid_bone >= 0) {
            // A skeleton-free piece reads back as a skeleton of its model's bones with one posed bone.
            evidence.skeleton_bones = static_cast<std::int64_t>(resources_.at(instance.asset_id).bone_count);
            evidence.skeleton_posed = !instance.bone_transform.is_equal_approx(identity);
        } else if (instance.skeleton.is_valid()) {
            evidence.skeleton_bones = rendering->skeleton_get_bone_count(instance.skeleton);
            for (std::int64_t bone = 0; bone < evidence.skeleton_bones; ++bone) {
                const Transform3D transform = rendering->skeleton_bone_get_transform(
                    instance.skeleton, static_cast<std::int32_t>(bone));
                evidence.skeleton_posed = evidence.skeleton_posed || !transform.is_equal_approx(identity);
            }
        }
        result.push_back(evidence);
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        return left.entity_id < right.entity_id;
    });
    return result;
}

std::optional<std::array<float, 12>> GodotRenderer::Impl::bone_evidence(
    const sim::EntityId entity, const std::int32_t bone) const {
    RenderingServer* rendering = RenderingServer::get_singleton();
    const auto instance = instances_.find(entity);
    if (!rendering || instance == instances_.end()) return std::nullopt;
    Transform3D transform;
    if (instance->second.rigid_bone >= 0) {
        if (bone < 0 || static_cast<std::size_t>(bone) >= resources_.at(instance->second.asset_id).bone_count)
            return std::nullopt;
        if (bone == instance->second.rigid_bone) transform = instance->second.bone_transform;
    } else {
        if (!instance->second.skeleton.is_valid() || bone < 0
            || bone >= rendering->skeleton_get_bone_count(instance->second.skeleton)) return std::nullopt;
        transform = rendering->skeleton_bone_get_transform(instance->second.skeleton, bone);
    }
    const auto x = transform.basis.get_column(0);
    const auto y = transform.basis.get_column(1);
    const auto z = transform.basis.get_column(2);
    return std::array<float, 12>{static_cast<float>(x.x), static_cast<float>(x.y), static_cast<float>(x.z),
        static_cast<float>(y.x), static_cast<float>(y.y), static_cast<float>(y.z),
        static_cast<float>(z.x), static_cast<float>(z.y), static_cast<float>(z.z),
        static_cast<float>(transform.origin.x), static_cast<float>(transform.origin.y), static_cast<float>(transform.origin.z)};
}

void GodotRenderer::Impl::set_instance_visible(const sim::EntityId entity, const bool visible) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    const auto instance = instances_.find(entity);
    if (!rendering || instance == instances_.end() || instance->second.visible == visible) return;
    if (visible && instance->second.reserved_proxy) presence_.activate(instance->second.placement);
    request_visibility(*rendering, entity, instance->second, visible);
    batch_mark(entity);
}

void GodotRenderer::Impl::update_diagnostic_impostors(RenderingServer& rendering) {
    // Both control and treatment do the same opt-in bounds/quad bookkeeping.
    // Pose sampling, simulation, emitters and projectiles continue unchanged.
    struct UnitBounds final { std::optional<AABB> bounds; bool complete{true}, hull{}; };
    std::map<std::uint64_t, UnitBounds> units;
    diagnostic_impostor_units_.clear();
    for (const auto& [entity, instance] : instances_) {
        if (!instance.visible) continue;
        const auto owner = diagnostic_owners_.find(entity);
        if (owner == diagnostic_owners_.end() || !render_categories::authored_fighter(owner->second.categories)) continue;
        auto& unit = units[owner->second.unit];
        unit.hull = unit.hull || instance.category_role == render_categories::Role::hull;
        const auto resource = resources_.find(instance.asset_id);
        auto bounds = resource == resources_.end() ? std::optional<AABB>{} : resource->second.diagnostic_bounds;
        if (bounds && resource->second.skinned) {
            const auto pose = skin_poses_.find(entity);
            if (pose != skin_poses_.end()) {
                std::optional<AABB> posed;
                const auto& palette = pose->second.active_palette();
                if (pose->second.asset_id == instance.asset_id && palette.size() == resource->second.bone_count) {
                    for (std::size_t bone = 0; bone < palette.size(); ++bone) {
                        if (bone >= resource->second.skin_used_bones.size() || !resource->second.skin_used_bones[bone]) continue;
                        const auto moved = transform_from(palette[bone]).xform(*bounds);
                        posed = posed ? posed->merge(moved) : moved;
                    }
                }
                bounds = posed; // An inconsistent explicit pose keeps the geometry.
            } else if ((!instance.skeleton.is_valid() && instance.rigid_bone < 0) || resource->second.bone_count == 0
                       || !resource->second.billboard_modes.empty()) {
                bounds.reset();
            }
            // With no explicit pose, bind_instance_skin initializes every bone
            // to identity. The bind bounds are known for that ordinary case;
            // missing skeletons and camera-facing bone changes stay conservative.
        }
        if (bounds) bounds = instance.object_transform.xform(*bounds);
        unit.complete = unit.complete && bounds.has_value();
        if (bounds) unit.bounds = unit.bounds ? unit.bounds->merge(*bounds) : bounds;
    }
    const auto camera = distance_band::cameras().find(scenario_.get_id());
    if (camera != distance_band::cameras().end()) {
        for (const auto& [unit, bounds] : units) {
            if (bounds.hull && bounds.complete && bounds.bounds && render_categories::fighter_impostor_small(
                    distance_band::coverage(*bounds.bounds, Transform3D(), camera->second), camera->second.height))
                diagnostic_impostor_units_.insert(unit);
        }
    }
    diagnostic_groups_.fighter_impostor_candidates = diagnostic_impostor_units_.size();
    if (!diagnostic_impostor_units_.empty() && !diagnostic_quad_mesh_.is_valid()) {
        diagnostic_quad_shader_ = rendering.shader_create();
        rendering.shader_set_code(diagnostic_quad_shader_,
            "shader_type spatial; render_mode unshaded, cull_disabled; void fragment() { ALBEDO = vec3(0.7); }");
        diagnostic_quad_material_ = rendering.material_create();
        rendering.material_set_shader(diagnostic_quad_material_, diagnostic_quad_shader_);
        diagnostic_quad_mesh_ = rendering.mesh_create();
        PackedVector3Array vertices;
        vertices.push_back(Vector3(-0.5F, -0.5F, 0)); vertices.push_back(Vector3(0.5F, -0.5F, 0));
        vertices.push_back(Vector3(0.5F, 0.5F, 0)); vertices.push_back(Vector3(-0.5F, 0.5F, 0));
        PackedInt32Array indices;
        for (const auto index : {0, 1, 2, 0, 2, 3}) indices.push_back(index);
        Array arrays;
        arrays.resize(RenderingServer::ARRAY_MAX);
        arrays[RenderingServer::ARRAY_VERTEX] = vertices;
        arrays[RenderingServer::ARRAY_INDEX] = indices;
        rendering.mesh_add_surface_from_arrays(diagnostic_quad_mesh_, RenderingServer::PRIMITIVE_TRIANGLES, arrays);
        rendering.mesh_surface_set_material(diagnostic_quad_mesh_, 0, diagnostic_quad_material_);
    }
    for (const auto unit : diagnostic_impostor_units_) {
        auto& quad = diagnostic_quads_[unit];
        if (!quad.rid.is_valid()) {
            quad.rid = rendering.instance_create();
            rendering.instance_set_base(quad.rid, diagnostic_quad_mesh_);
            rendering.instance_set_scenario(quad.rid, scenario_);
            rendering.instance_set_visible(quad.rid, false);
            rendering.instance_geometry_set_cast_shadows_setting(quad.rid, RenderingServer::SHADOW_CASTING_SETTING_OFF);
        }
        // Camera-facing conservative square, not an appearance or occupancy estimate.
        const auto& bounds = *units.at(unit).bounds;
        Transform3D transform;
        transform.basis = view_transform_.basis.scaled(Vector3(1, 1, 1) * bounds.size.length());
        transform.origin = bounds.get_center();
        if (transform != quad.transform) {
            rendering.instance_set_transform(quad.rid, transform);
            quad.transform = transform;
        }
    }
    for (auto current = diagnostic_quads_.begin(); current != diagnostic_quads_.end();) {
        auto& quad = current->second;
        const bool visible = render_categories::ablation == "fighter-impostor-008"
            && diagnostic_impostor_units_.contains(current->first);
        if (visible != quad.visible) {
            rendering.instance_set_visible(quad.rid, visible);
            quad.visible = visible;
        }
        if (visible) ++diagnostic_groups_.fighter_impostor_quads;
        if (!units.contains(current->first)) {
            rendering.free_rid(quad.rid);
            current = diagnostic_quads_.erase(current);
        } else ++current;
    }
}

void GodotRenderer::Impl::update_diagnostic_instances(RenderingServer& rendering) {
    // This entire traversal is opt-in. It observes retained producer state, not
    // engine frustum/occlusion visibility or final shadow-pass submissions.
    if (render_categories::ablation == "off") return;
    if (render_categories::fighter_experiment()) {
        diagnostic_groups_ = {};
        if (render_categories::fighter_impostor_experiment()) update_diagnostic_impostors(rendering);
        std::set<std::uint64_t> units;
        for (auto& [entity, instance] : instances_) {
            const auto opacity = opacities_.find(entity);
            instance.category_casts = !non_casting_.contains(instance.asset_id)
                && (opacity == opacities_.end() || opacity->second >= 1.0F);
            const auto owner = diagnostic_owners_.find(entity);
            const bool fighter = owner != diagnostic_owners_.end()
                && render_categories::authored_fighter(owner->second.categories);
            if (fighter && instance.visible) {
                units.insert(owner->second.unit);
                if (instance.category_role == render_categories::Role::hull) diagnostic_groups_.fighter_hull_surfaces += instance.category_surfaces;
                if (instance.category_role == render_categories::Role::hardpoint) diagnostic_groups_.fighter_attachment_surfaces += instance.category_surfaces;
                if (instance.category_role == render_categories::Role::effect) diagnostic_groups_.fighter_effect_surfaces += instance.category_surfaces;
                if (instance.category_casts) diagnostic_groups_.fighter_requested_casters += instance.category_surfaces;
            }
            instance.part_hidden = render_categories::fighter_hidden(fighter, instance.category_role);
            if (render_categories::ablation == "fighter-impostor-008" && fighter)
                instance.part_hidden = diagnostic_impostor_units_.contains(owner->second.unit);
            apply_visibility(rendering, instance, instance.visible);
            apply_diagnostic_casting(rendering, instance,
                shadow_setting(instance.asset_id, instance.category_casts && !instance.part_hidden && render_categories::engine_casts(true)));
        }
        diagnostic_groups_.fighter_units = units.size();
        return;
    }
    struct Unit final {
        std::vector<std::pair<std::string, sim::EntityId>> pieces;
        std::uint64_t surfaces{};
        bool hull{}, compatible{true};
        std::optional<AABB> world_bounds;
        bool complete_bounds{true};
    };
    std::map<std::uint64_t, Unit> units;
    std::map<sim::EntityId, std::optional<AABB>> world_bounds;
    struct RestPoseGroup final { std::uint64_t members{}, surfaces{}; bool casts{}; };
    std::map<std::string, RestPoseGroup> rest_pose_groups;
    diagnostic_groups_ = {};
    if (render_categories::ablation == "hull-census") diagnostic_world_bounds_.clear();
    for (auto& [entity, instance] : instances_) {
        const auto resource = resources_.find(instance.asset_id);
        if (resource == resources_.end()) continue;
        const auto& asset = resource->second;
        const auto opacity = opacities_.find(entity);
        instance.category_casts = !non_casting_.contains(instance.asset_id)
            && (opacity == opacities_.end() || opacity->second >= 1.0F);
        auto bounds = asset.diagnostic_bounds;
        const auto pose = skin_poses_.find(entity);
        if (bounds && asset.skinned && pose != skin_poses_.end()) {
            // Any used bone may move any point of the bind bounds. Unioning
            // these boxes overestimates size rather than hiding uncertain art.
            std::optional<AABB> posed;
            const auto& palette = pose->second.active_palette();
            for (std::size_t bone = 0; bone < palette.size(); ++bone) {
                if (bone >= asset.skin_used_bones.size() || !asset.skin_used_bones[bone]) continue;
                const auto moved = transform_from(palette[bone]).xform(*bounds);
                posed = posed ? posed->merge(moved) : moved;
            }
            bounds = posed;
        }
        if (bounds) bounds = instance.object_transform.xform(*bounds);
        if (render_categories::ablation == "hull-census") diagnostic_world_bounds_.emplace(entity, bounds);
        world_bounds.emplace(entity, bounds);
        instance.group_hidden = false;
        if (instance.visible) {
            auto& tally = diagnostic_groups_;
            ++tally.t1_visible_pieces;
            tally.t1_visible_surfaces += instance.category_surfaces;
            bool rest = true;
            if (pose != skin_poses_.end() && asset.skinned && pose->second.asset_id == instance.asset_id
                && pose->second.active_palette().size() == asset.bone_count) {
                // Only bones that influence vertices decide whether the bind-pose mesh is exact.
                const auto& palette = pose->second.active_palette();
                for (std::size_t bone = 0; rest && bone < palette.size(); ++bone)
                    rest = bone >= asset.skin_used_bones.size() || !asset.skin_used_bones[bone]
                        || transform_from(palette[bone]).is_equal_approx(Transform3D());
            }
            if (asset.pass != RenderPass::opaque) ++tally.t1_excluded_pass;
            else if (!asset.billboard_modes.empty()) ++tally.t1_excluded_billboard;
            else if (!rest) ++tally.t1_excluded_pose;
            else {
                // Exact state bytes, as the unit ledger below; transform is the only per-member datum.
                std::string key;
                const auto add = [&key](const auto& value) {
                    key.append(reinterpret_cast<const char*>(&value), sizeof(value));
                };
                add(instance.asset_id);
                add(instance.category_casts);
                for (const auto* values : {&colorizations_, &light_scales_}) {
                    const auto found = values->find(entity);
                    add(found != values->end());
                    if (found != values->end()) add(found->second);
                }
                const auto alpha = opacities_.find(entity);
                add(alpha != opacities_.end());
                if (alpha != opacities_.end()) add(alpha->second);
                auto& group = rest_pose_groups[key];
                ++group.members;
                group.surfaces = instance.category_surfaces;
                group.casts = instance.category_casts;
                ++tally.t1_eligible_pieces;
            }
        }
        const auto owner = diagnostic_owners_.find(entity);
        if (owner == diagnostic_owners_.end()) continue;
        auto& unit = units[owner->second.unit];
        unit.complete_bounds = unit.complete_bounds && bounds.has_value();
        if (bounds) unit.world_bounds = unit.world_bounds ? unit.world_bounds->merge(*bounds) : *bounds;
        unit.hull = unit.hull || (instance.visible && instance.category_role == render_categories::Role::hull);
        unit.compatible = unit.compatible && asset.billboard_modes.empty();
        // Length-prefixed, exact state bytes avoid hash collisions and delimiter
        // aliases. Asset identity includes model surface, materials and shaders.
        std::string key;
        const auto append = [&key](const auto& value) {
            key.append(reinterpret_cast<const char*>(&value), sizeof(value));
        };
        append(owner->second.model.size());
        key += owner->second.model;
        append(instance.asset_id);
        append(instance.visible);
        append(instance.category_casts);
        append(instance.category_role);
        append(owner->second.part);
        const auto append_override = [&](const auto& values) {
            const auto found = values.find(entity);
            const bool present = found != values.end();
            append(present);
            if (present) append(found->second);
        };
        append_override(opacities_);
        append_override(distance_fades_);
        append_override(colorizations_);
        append_override(light_scales_);
        const std::size_t bones = pose == skin_poses_.end() ? 0 : pose->second.active_palette().size();
        append(bones);
        if (pose != skin_poses_.end()) for (const auto& matrix : pose->second.active_palette()) append(matrix);
        unit.pieces.emplace_back(std::move(key), entity);
        if (instance.visible) unit.surfaces += instance.category_surfaces;
    }
    for (const auto& [key, group] : rest_pose_groups) {
        static_cast<void>(key);
        ++diagnostic_groups_.t1_groups;
        diagnostic_groups_.t1_collapsed_surfaces += (group.members - 1) * group.surfaces;
        if (group.casts) diagnostic_groups_.t1_collapsed_shadow_surfaces += (group.members - 1) * group.surfaces;
    }
    std::map<std::string, std::uint64_t> representatives;
    std::map<std::uint64_t, std::uint64_t> sizes;
    for (auto& [id, unit] : units) {
        if (!unit.hull || !unit.compatible) continue;
        ++diagnostic_groups_.eligible_units;
        std::sort(unit.pieces.begin(), unit.pieces.end());
        const auto anchor_piece = std::find_if(unit.pieces.begin(), unit.pieces.end(), [&](const auto& piece) {
            return instances_.at(piece.second).category_role == render_categories::Role::hull;
        });
        if (anchor_piece == unit.pieces.end()) continue;
        const auto anchor = world_transform(instances_.at(anchor_piece->second));
        if (!anchor.is_finite() || std::abs(anchor.basis.determinant()) < 1e-8F) continue;
        const auto inverse = anchor.affine_inverse();
        std::string signature;
        for (const auto& [key, entity] : unit.pieces) {
            const auto size = key.size();
            signature.append(reinterpret_cast<const char*>(&size), sizeof(size));
            signature += key;
            // The engine transform, so a skeleton-free piece's posed bone is part of the signature.
            const auto transform = world_transform(instances_.at(entity));
            const auto local = transform == anchor ? Transform3D() : inverse * transform;
            // Local attachment/turret placements are state; only the common
            // world transform of a whole unit may vary within a group.
            for (int column = 0; column < 4; ++column) {
                const auto value = column < 3 ? local.basis.get_column(column) : local.origin;
                for (int axis = 0; axis < 3; ++axis) {
                    const double scalar = value[axis];
                    signature.append(reinterpret_cast<const char*>(&scalar), sizeof(scalar));
                }
            }
        }
        const auto [found, first] = representatives.emplace(std::move(signature), id);
        const auto representative = found->second;
        ++sizes[representative];
        if (first) continue;
        diagnostic_groups_.potential_colour_saving += unit.surfaces;
        if (render_categories::ablation == "groups") {
            ++diagnostic_groups_.group_hidden_units;
            for (const auto& [key, entity] : unit.pieces) {
                static_cast<void>(key);
                instances_.at(entity).group_hidden = true;
            }
        }
    }
    for (const auto& [id, count] : sizes) {
        static_cast<void>(id);
        if (count < 2) continue;
        ++diagnostic_groups_.compatible_groups;
        diagnostic_groups_.grouped_units += count;
    }
    for (auto& [entity, instance] : instances_) {
        const auto owner = diagnostic_owners_.find(entity);
        const auto part = owner == diagnostic_owners_.end() ? render_categories::HullPart::unclassified : owner->second.part;
        const bool hull = instance.category_role == render_categories::Role::hull;
        instance.part_hidden = hull && ((render_categories::ablation == "integrated-turret" && part == render_categories::HullPart::turret)
            || (render_categories::ablation == "other-hull" && part == render_categories::HullPart::body));
        const bool hardpoint_band = render_categories::ablation.starts_with("hardpoint-band-")
            && (instance.category_role == render_categories::Role::hardpoint || (hull && part == render_categories::HullPart::turret));
        const bool shadow_band = render_categories::ablation.starts_with("shadows-band-");
        auto bounds = world_bounds.contains(entity) ? world_bounds.at(entity) : std::optional<AABB>{};
        // Distance bands apply to the composed owning unit's diameter, not a
        // tiny surface on a nearby capital ship. Missing ownership stays visible.
        if (owner != diagnostic_owners_.end()) {
            const auto& unit = units.at(owner->second.unit);
            bounds = unit.complete_bounds ? unit.world_bounds : std::optional<AABB>{};
        } else if (hardpoint_band) bounds.reset();
        instance.band_hidden = (hardpoint_band || shadow_band) && bounds && render_categories::band_hidden(
            distance_band::coverage(*bounds, Transform3D(), scenario_.get_id()), instance.band_hidden);
        apply_visibility(rendering, instance, instance.visible);
        if (render_categories::ablation.starts_with("shadows-band-"))
            rendering.instance_geometry_set_cast_shadows_setting(instance.rid,
                shadow_setting(instance.asset_id, render_categories::engine_casts(true) && instance.category_casts && !instance.band_hidden));
    }
}

void GodotRenderer::Impl::submit(std::shared_ptr<const sim::RenderSnapshot> snapshot) {
    using SubmitClock = std::chrono::steady_clock;
    submit_timings_ = {};
    const auto elapsed = [](const SubmitClock::time_point start) {
        return std::chrono::duration<double, std::milli>(SubmitClock::now() - start).count();
    };
    if (!snapshot) {
        submission_evidence_.clear();
        order_.invalidate();
        return;
    }
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || !scenario_.is_valid()) {
        submission_evidence_.clear();
        order_.invalidate();
        return;
    }
    // GM-04: once frames are drawn the device's counter is live; a battle that loaded over
    // budget steps its textures down here (measured every few frames, see the budget).
    enforce_texture_budget(*rendering);
    if (!preparing_.empty()) service_second_materials(*rendering);
    // #888: only what changed reaches Godot. The pass order is kept while the
    // snapshot's (entity, asset) sequence and the uploads are unchanged, and a
    // piece is sent only when its fixed transform differs from the one it last
    // sent; the fixed-to-float bridge (adapt_snapshot's conversion) runs for
    // those pieces only.
    const std::span<const sim::RenderInstance> instances = snapshot->instances();
    if (residency_.active()) reconcile_residency(*rendering, instances);
    const auto submit_fog = [&] {
        const auto start = measure_submit_ ? SubmitClock::now() : SubmitClock::time_point{};
        // Keep the immutable set for a team switch without a new snapshot.
        fog_->grids = snapshot->fog_grids();
        fog_->submitted_tick = snapshot->completed_tick();
        apply_fog();
        if (measure_submit_) submit_timings_.fog_ms = elapsed(start);
    };
    // SAC-29. A rejected grid can leave the previous texture bound. Let
    // the cache decide first, then evaluate the translated UV registers.
    const bool early_fog = fog_ && translation_;
    if (early_fog) submit_fog();
    ++work_.submits;
    work_.pieces += instances.size();
    // This is the project-owned submission dependency. It combines with
    // material priority below; Godot remains responsible for the final
    // depth and blend ordering within each class.
    const auto planning_start = measure_submit_ ? SubmitClock::now() : SubmitClock::time_point{};
    const bool reordered = order_.plan(instances, upload_generation_,
        [this](const sim::AssetId asset) -> detail::SubmissionBinding<Resource> {
            const auto found = resources_.find(asset);
            if (found == resources_.end()) return {};
            Resource& resource = found->second;
            return {resource.mesh.is_valid() ? &resource : nullptr, resource.pass};
        }, work_);
    if (measure_submit_) submit_timings_.planning_ms = elapsed(planning_start);
    const std::span<const detail::PlannedPiece> pieces = order_.pieces();
    if (reordered) {
        submission_evidence_.clear();
        submission_evidence_.reserve(pieces.size());
        for (std::size_t index = 0; index < pieces.size(); ++index) {
            if (!pieces[index].uploaded) continue;
            if (!order_.drawable(pieces[index])) continue;
            const sim::RenderInstance& source = instances[pieces[index].source];
            submission_evidence_.push_back({source.entity_id, source.asset_id, pieces[index].pass});
        }
    }
    // A billboard turns with its piece, its pose (set_skin_pose), the camera
    // (set_camera turns every one) and the light; the submit handles the
    // piece and a new light.
    const bool billboard_light_changed = billboard_generation_ != billboard_applied_generation_;
    billboard_applied_generation_ = billboard_generation_;
    const bool light_axis_changed = std::exchange(light_axis_stale_, false);
    presence_.begin(++submit_serial_);
    missing_waits_.begin();
    stream_drawn_.clear();
    const auto category_frame = render_categories::enabled
        ? static_cast<std::uint64_t>(Engine::get_singleton()->get_process_frames()) : 0;
    const auto instances_start = measure_submit_ ? SubmitClock::now() : SubmitClock::time_point{};
    constexpr double fixed_inverse_scale = 1.0 / static_cast<double>(sim::math::Fixed::scale);
    for (std::size_t index = 0; index < pieces.size(); ++index) {
        const sim::RenderInstance& source = instances[pieces[index].source];
        Resource* const resource = order_.drawable(pieces[index]);
        auto* instance = instance_lookup_.find(instances_, source.entity_id);
        const std::optional<sim::AssetId> current_asset = instance == nullptr
            ? std::nullopt
            : std::optional<sim::AssetId>(instance->second.asset_id);
        const std::optional<sim::AssetId> requested_asset = resource == nullptr
            ? std::nullopt
            : std::optional<sim::AssetId>(source.asset_id);
        const detail::InstanceTransition transition =
            detail::reconcile_instance(current_asset, requested_asset);
        if (resource == nullptr) {
            if (missing_waits_.wait(source.entity_id, source.asset_id)) {
                fail(diagnostic_codes::missing_asset,
                    "snapshot references unloaded renderer asset "
                        + std::to_string(source.asset_id));
            }
            if (transition == detail::InstanceTransition::remove) {
                presence_.remove(instance->second.placement);
                static_cast<void>(remove_instance(rendering, instances_.find(source.entity_id)));
            }
            continue;
        }
        if (transition == detail::InstanceTransition::create) {
            const RID rid = rendering->instance_create();
            rendering->instance_set_base(rid, resource->mesh);
            rendering->instance_set_scenario(rid, scenario_);
            if (const auto setting = shadow_setting(source.asset_id, !non_casting_.contains(source.asset_id) && render_categories::engine_casts(true));
                setting != RenderingServer::SHADOW_CASTING_SETTING_ON)
                rendering->instance_geometry_set_cast_shadows_setting(rid, setting);
            const auto buckets = instances_.bucket_count();
            const auto created = instances_.emplace(
                source.entity_id, Instance{.asset_id = source.asset_id, .rid = rid,
                    .skeleton = {}, .shared_idle_skeleton = {}, .object_transform = {}, .placement = {}, .diagnostic_cast_rid = {}}).first;
            presence_.inserted(instances_, created, buckets);
            instance = instance_lookup_.remember(created);
            note_billboard_candidate(source.entity_id, source.asset_id);
            instance->second.created_casts = !non_casting_.contains(source.asset_id);
            instance->second.shadow_only = shadow_only_.contains(source.asset_id);
            if (const auto whole = object_spheres_.find(source.entity_id); whole != object_spheres_.end()) instance->second.object_sphere = whole->second;
            if (instance->second.shadow_only) apply_visibility(*rendering, instance->second, instance->second.visible);
            join_mirror(*rendering, source.entity_id, instance->second);
            note_bounds(instance->second, *resource);
            note_sort_place(*rendering, source.entity_id, instance->second, *resource);
            if (render_categories::enabled) {
                const auto role = category_roles_.find(source.entity_id);
                instance->second.category_role = role == category_roles_.end() ? render_categories::Role::unknown : role->second;
            }
            const auto pending = skin_poses_.find(source.entity_id);
            bind_instance_skin(*rendering, instance->second, *resource,
                pending == skin_poses_.end() ? nullptr : &pending->second, render_categories::enabled ? &skin_census_ : nullptr,
                skeleton_free_piece(source.asset_id, *resource));
            if (light_scales_.contains(source.entity_id)) {
                apply_light_scale(*rendering, source.entity_id, instance->second);
            }
            if (const auto track = tread_offsets_.find(source.entity_id); track != tread_offsets_.end())
                rendering->instance_geometry_set_shader_parameter(instance->second.rid,
                    StringName("eawr_tread_offset"), Vector2(track->second[0], track->second[1]));
            if (opacities_.contains(source.entity_id)) {
                apply_unit_opacity(*rendering, source.entity_id, instance->second);
                fading_part_returned(source.entity_id);
            }
            if (distance_fades_.contains(source.entity_id)) apply_distance_fade(*rendering, source.entity_id, instance->second);
            apply_unit_colorization(*rendering, source.entity_id, instance->second);
            apply_beacon_style(*rendering, source.entity_id, instance->second);
            apply_occlusion_silhouette(*rendering, source.entity_id, instance->second);
            apply_unit_hologram(*rendering, source.entity_id, instance->second);
            batch_mark(source.entity_id);
        } else if (transition == detail::InstanceTransition::replace) {
            note_idle_unbound(instance->second, IdleDisturbance::replaced);
            if (instance->second.skeleton.is_valid()) {
                render_churn::record(render_churn::owner(instance->second.category_role, true), render_churn::Event::freed);
                retire_replaced_skeleton(*rendering, instance->second);
            }
            rendering->instance_set_base(instance->second.rid, resource->mesh);
            instance->second.asset_id = source.asset_id;
            instance->second.translated_values.reset();
            instance->second.translated_groupable = false;
            if (instance->second.translation_failed) {
                instance->second.translation_failed = false;
                apply_visibility(*rendering, instance->second, instance->second.visible);
            }
            if (instance->second.second_material.is_valid()) { // of the asset it had
                rendering->instance_geometry_set_material_override(instance->second.rid, RID());
                instance->second.second_material = RID();
            }
            apply_occlusion_silhouette(*rendering, source.entity_id, instance->second); // OS-09 for the asset it has now
            // Our own and a translated effect take the fade in different ways.
            if (instance->second.opacity < 1.0F) apply_unit_opacity(*rendering, source.entity_id, instance->second);
            instance->second.rigid_bone = -1;
            note_billboard_candidate(source.entity_id, source.asset_id);
            instance->second.bone_transform = Transform3D();
            note_bounds(instance->second, *resource);
            note_sort_place(*rendering, source.entity_id, instance->second, *resource);
            const auto pending = skin_poses_.find(source.entity_id);
            // A replacement no longer has the reservation's projectile recipe.
            bind_instance_skin(*rendering, instance->second, *resource,
                pending == skin_poses_.end() ? nullptr : &pending->second, render_categories::enabled ? &skin_census_ : nullptr,
                !instance->second.reserved_proxy && skeleton_free_piece(source.asset_id, *resource));
            batch_mark(source.entity_id);
        }
        presence_.retain(instance->second.placement);
        if (resource->stream_pending) stream_drawn_.push_back(instance);
        if (instance->second.reserved_proxy && !instance->second.visible) {
            request_visibility(*rendering, source.entity_id, instance->second, true);
            batch_mark(source.entity_id);
        }
        const bool rebound = transition != detail::InstanceTransition::retain;
        if (!rebound) {
            render_churn::record(render_churn::owner(instance->second.category_role), render_churn::Event::retained);
            if (instance->second.skeleton.is_valid())
                render_churn::record(render_churn::owner(instance->second.category_role, true), render_churn::Event::retained);
        }
        const bool moved = detail::place_piece(instance->second.placement, rebound, source.fixed_transform);
        if (moved) {
            const auto& r = source.fixed_transform.rows;
            const auto f = [](const sim::math::Fixed v) noexcept {
                return static_cast<float>(static_cast<double>(v.raw()) * fixed_inverse_scale);
            };
            instance->second.object_transform = Transform3D(
                Basis(
                    Vector3(f(r[0][0]), f(r[1][0]), f(r[2][0])),
                    Vector3(f(r[0][1]), f(r[1][1]), f(r[2][1])),
                    Vector3(f(r[0][2]), f(r[1][2]), f(r[2][2]))),
                Vector3(f(r[0][3]), f(r[1][3]), f(r[2][3])));
            if (resource->light_axis) static_cast<void>(turn_to_light(source.entity_id, instance->second, *resource));
            // A batched piece's hidden instance is resynced when it leaves its group.
            if (instance->second.batch_group) batch_write_transform(source.entity_id, instance->second);
            else if (fine_submit_) {
                const auto transform_start = SubmitClock::now();
                send_place(*rendering, instance->second);
                submit_timings_.transform_calls_ms += elapsed(transform_start);
            } else send_place(*rendering, instance->second);
            ++work_.transforms_sent;
        } else if (resource->light_axis && (light_axis_changed || instance->second.light_due)
            && turn_to_light(source.entity_id, instance->second, *resource)) {
            if (instance->second.batch_group) batch_write_transform(source.entity_id, instance->second);
            else send_place(*rendering, instance->second);
            ++work_.transforms_sent;
        }
        if (!resource->billboard_modes.empty() && (moved || billboard_light_changed)) {
            refresh_billboards(*rendering, source.entity_id, instance->second, *resource);
            ++work_.billboard_refreshes;
        }
        if (render_categories::enabled) {
            apply_visibility(*rendering, instance->second, instance->second.visible);
            instance->second.category_submit_frame = category_frame;
            // Surfaces are immutable for this upload; query only on create/replacement.
            if (transition != detail::InstanceTransition::retain) {
                instance->second.category_surfaces = resource->surface_count;
                const auto role = category_roles_.find(source.entity_id);
                instance->second.category_role = role == category_roles_.end() ? render_categories::Role::unknown : role->second;
                const auto opacity = opacities_.find(source.entity_id);
                instance->second.category_casts = !non_casting_.contains(source.asset_id)
                    && (opacity == opacities_.end() || opacity->second >= 1.0F);
            }
        }
        if (translation_) update_translation(*rendering, source.entity_id, instance->second, *resource, moved);
    }
    if (measure_submit_) submit_timings_.instances_ms = elapsed(instances_start);
    const auto tail_start = measure_submit_ ? SubmitClock::now() : SubmitClock::time_point{};
    if (translation_) translated_frame_ = Engine::get_singleton()->get_process_frames();
    missing_waits_.end();
    // Every live instance this snapshot carried is stamped; only when some
    // were not does the scan for the ones that left run.
    const bool indexed = presence_.indexed();
    presence_.sweep(instances_, [&](const InstanceMap::iterator current) {
        if (current->second.reserved_proxy) {
            if (current->second.visible) {
                request_visibility(*rendering, current->first, current->second, false);
                // A batched proxy draws through its group slot: leave the group in this submit's batch update.
                batch_mark(current->first);
            }
            return std::next(current);
        }
        return remove_instance(rendering, current);
    }, work_);
    if (measure_submit_) {
        submit_timings_.sweep_ms = elapsed(tail_start);
        submit_timings_.index_rebuilt = !indexed && presence_.indexed();
    }
    const auto batch_start = measure_submit_ ? SubmitClock::now() : SubmitClock::time_point{};
    if (hull_batching::enabled) batch_update(*rendering);
    stream_service(*rendering, snapshot->completed_tick());
    if (measure_submit_) submit_timings_.batch_ms = elapsed(batch_start);
    if (render_categories::ablation != "off") update_diagnostic_instances(*rendering);
    if (fog_ && !early_fog) submit_fog();
    if (pipeline_trace_) trace_submitted_materials(snapshot->completed_tick());
    if (measure_submit_) submit_timings_.tail_ms = elapsed(tail_start) + (early_fog ? submit_timings_.fog_ms : 0.0);
    // The shared_ptr dies here. The backend never stores a mutable simulation
    // object or a snapshot beyond this submission boundary.
}

// Frees the entity's instance and skeleton RIDs. Its pose stays: a caller
// may pose an entity once and resubmit it after an absence (map mode's
// terrain-only comparison phase does), so absence cannot end a pose.
// Poses end with their asset (release), with clear_skin_pose, or are
// replaced by set_skin_pose.
GodotRenderer::Impl::InstanceMap::iterator GodotRenderer::Impl::remove_instance(RenderingServer* rendering, const InstanceMap::iterator instance) {
    batch_forget(rendering, instance->first, instance->second);
    // No report: the retained pose still is the placement's palette and a later instance is built from it. A pose
    // that goes with the instance (forget_instance_pose, asset removal) reports itself.
    instance->second.idle_group = 0;
    // All retirement paths (including residency eviction and asset unload)
    // end their proxy reservation at this single removal point.
    if (const auto charge = proxy_.charges.find(instance->first); charge != proxy_.charges.end()) {
        proxy_.budget->release(ResourceKind::gpu_proxy, charge->second);
        proxy_.charges.erase(charge);
    }
    if (rendering && instance->second.rid.is_valid()) {
        render_churn::record(render_churn::owner(instance->second.category_role), render_churn::Event::freed);
        rendering->free_rid(instance->second.rid);
    }
    if (rendering && instance->second.skeleton.is_valid()) {
        render_churn::record(render_churn::owner(instance->second.category_role, true), render_churn::Event::freed);
        release_instance_skeleton(rendering, instance->second);
    }
    // An erase followed by an insertion could preserve size while replacing a missed ID.
    idle_misses_.clear();
    presence_.erase(instance->second.placement);
    parked_.forget(instance->second);
    forget_caster(instance->second);
    return instance_lookup_.erase(instances_, instance);
}

[[nodiscard]] bool GodotRenderer::Impl::apply_skin_pose(
    RenderingServer& rendering, Instance& instance, const PendingPose& pose,
    const std::span<const std::uint8_t> changes, SkinPoseWork* work, SkinWriteCensus* census, const std::size_t path) {
    SkinPoseTimer upload(work ? &work->upload_ms : nullptr);
    if (instance.rigid_bone >= 0) {
        // Skeleton-free piece: its one bone moves the instance. A bone that did not change writes nothing.
        const auto& palette = pose.active_palette();
        const auto bone = static_cast<std::size_t>(instance.rigid_bone);
        if (bone >= palette.size() || (!changes.empty() && changes.size() != palette.size())) return false;
        const bool changed = changes.empty() || changes[bone] != 0;
        Transform3D transform = changed ? transform_from(palette[bone]) : instance.bone_transform;
        if (changed && instance.light_turn) transform = transform * *instance.light_turn;
        const bool write = changed && !(transform == instance.bone_transform);
        if (census) {
            ++census->rigid_binds[path];
            if (write) ++census->rigid_writes[path];
        }
        // SAC-38 holds for a bone that turns and shifts. One that scales, mirrors or hides its piece poses the vertices again.
        if (write && !detail::turns_and_shifts(palette[bone]) && batch_translated_asset(instance.asset_id)) {
            give_skeleton(rendering, instance, palette);
            return instance.skeleton.is_valid();
        }
        if (write) {
            instance.bone_transform = transform;
            // A batched member's engine instance is hidden and its slot holds object x bone; leaving the group resyncs the
            // engine transform.
            if (instance.batch_group) batch_write_transform(0, instance);
            else send_place(rendering, instance);
        }
        return true;
    }
    if (!instance.skeleton.is_valid()) return false;
    const auto& palette = pose.active_palette();
    if (!changes.empty() && changes.size() != palette.size()) return false;
    bool uploaded = false;
    for (std::size_t index = 0; index < palette.size(); ++index) {
        if (!changes.empty() && changes[index] == 0) continue;
        if (work && !uploaded) ++work->palette_uploads;
        uploaded = true;
        if (work) ++work->bone_uploads;
        if (census) ++census->bone_writes[path];
        const auto transform = transform_from(palette[index]);
        rendering.skeleton_bone_set_transform(instance.skeleton,
            static_cast<std::int32_t>(index), transform);
    }
    if (census) {
        ++census->binds[path];
        if (uploaded) ++census->dirty_skeletons[path];
        else ++census->zero_binds[path];
    }
    return true;
}

// T-10. The turn is worked out for the pose the piece has now and written as a matrix in front of the palette, so a later pose
// only multiplies it and the piece stays in its group. A pose that collapses the bone leaves the turn due for a later submit.
// True when the place of the piece changed.
bool GodotRenderer::Impl::turn_to_light(const sim::EntityId entity, Instance& instance, const Resource& resource) {
    instance.light_due = false;
    if (!lighting_ || instance.rigid_bone < 0 || resource.rigid_rest.basis.determinant() == 0.0F) return false;
    const auto found = skin_poses_.find(entity);
    const auto bone = static_cast<std::size_t>(instance.rigid_bone);
    const bool posed = found != skin_poses_.end() && found->second.asset_id == instance.asset_id
        && found->second.active_palette().size() == resource.bone_count;
    const Transform3D palette = posed ? transform_from(found->second.active_palette()[bone]) : Transform3D();
    const Basis world = instance.object_transform.basis * palette.basis * resource.rigid_rest.basis;
    lighting::BoneAxes axes{};
    for (std::size_t index = 0; index < axes.size(); ++index) {
        const Vector3 axis = world.get_column(static_cast<int>(index));
        axes[index] = {static_cast<float>(axis.x), static_cast<float>(axis.y), static_cast<float>(axis.z)};
    }
    instance.light_due = !lighting::axes_usable(axes);
    const auto turn = lighting::turn_to_light(axes, lighting_->toward_light);
    if (!turn) return false;
    const auto column = [&turn](const std::size_t index) { return Vector3((*turn)[index][0], (*turn)[index][1], (*turn)[index][2]); };
    instance.light_turn = resource.rigid_rest * Transform3D(Basis(column(0), column(1), column(2)), Vector3())
        * resource.rigid_rest.affine_inverse();
    ++light_turns_;
    const Transform3D turned = palette * *instance.light_turn;
    if (turned == instance.bone_transform) return false;
    instance.bone_transform = turned;
    return true;
}

GodotRenderer::LightAxisStats GodotRenderer::Impl::light_axis_stats() const {
    GodotRenderer::LightAxisStats stats{.turns = light_turns_};
    for (const auto& [entity, instance] : instances_) {
        const auto resource = resources_.find(instance.asset_id);
        if (resource == resources_.end() || !resource->second.light_axis) continue;
        ++stats.pieces;
        if (instance.light_turn && instance.rigid_bone >= 0) ++stats.turned; // one with a skeleton has no turn
        if (instance.batch_group) ++stats.grouped;
    }
    return stats;
}

void GodotRenderer::Impl::refresh_billboards(RenderingServer& rendering, const sim::EntityId entity,
                        const Instance& instance, const Resource& resource) {
    if (!instance.skeleton.is_valid() || resource.billboard_modes.empty()) return;
    const float determinant = instance.object_transform.basis.determinant();
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-8F) return;
    const auto pending = skin_poses_.find(entity);
    const PendingPose* pose = pending != skin_poses_.end() && pending->second.asset_id == instance.asset_id
        ? &pending->second : nullptr;
    billboard_pose_.reset(pose ? pose->active_models() : resource.bind_models,
        pose ? std::span<const animation::Matrix>(pose->active_palette()) : std::span<const animation::Matrix>{},
        Transform3D(), [](const animation::Matrix& matrix) { return transform_from(matrix); });
    auto& models = billboard_pose_.models;
    auto& palettes = billboard_pose_.palettes;
    const Basis object_inverse = instance.object_transform.basis.inverse();
    const Vector3 eye = instance.object_transform.affine_inverse().xform(view_transform_.origin);
    const Vector3 view_up = object_inverse.xform(view_transform_.basis.get_column(1)).normalized();
    const Vector3 view_back = object_inverse.xform(view_transform_.basis.get_column(2)).normalized();
    for (std::size_t bone = 0; bone < resource.bone_count; ++bone) {
        const std::uint32_t mode = resource.billboard_modes[bone] & 15U;
        // A light-axis bone is turned by turn_to_light, for a piece without a skeleton whose meshes all hang on it. No known model mixes such a bone
        // with these modes; one that did would keep its authored pose, as wind-axis bones do.
        if (mode == 0 || mode == 4 || mode == 5 || mode > 7) continue;
        const Transform3D& current = models[bone];
        const std::int32_t parent = resource.bone_parents[bone];
        const Vector3 pivot = mode == 6
            ? (parent >= 0 ? models[static_cast<std::size_t>(parent)].origin : Vector3())
            : current.origin;
        const Vector3 toward = (eye - pivot).normalized();
        Vector3 up = view_up;
        Vector3 back = (mode == 2 || mode == 3 || mode == 6) ? toward : view_back;
        if (mode == 3) {
            // Z-axis modes retain the authored source Z axis (render Y).
            up = current.basis.get_column(1).normalized();
            back = (back - up * back.dot(up)).normalized();
        }
        Vector3 right = up.cross(back).normalized();
        if (!right.is_finite() || right.length_squared() < 1e-8F
            || !back.is_finite() || back.length_squared() < 1e-8F) continue;
        up = back.cross(right).normalized();
        Vector3 scale{current.basis.get_column(0).length(),
            current.basis.get_column(1).length(), current.basis.get_column(2).length()};
        Vector3 origin = pivot;
        if (mode == 6 && resource.billboard_light) {
            const Vector3 light = object_inverse.xform(*resource.billboard_light).normalized();
            const auto shift = space::sunlight_glow_offset(
                {static_cast<float>(light.x), static_cast<float>(light.y), static_cast<float>(light.z)},
                {static_cast<float>(back.x), static_cast<float>(back.y), static_cast<float>(back.z)},
                resource.billboard_distances[bone], static_cast<float>(scale.z));
            if (shift) origin += Vector3(shift->x, shift->y, shift->z);
        }
        const Transform3D desired(Basis(right * scale.x, up * scale.y, back * scale.z), origin);
        if (std::abs(current.basis.determinant()) < 1e-8F) continue;
        const Transform3D delta = desired * current.affine_inverse();
        // The palette is animated absolute * inverse bind. Move children
        // with the billboard parent, including rigid particle attachments.
        static_cast<void>(visit_skin_descendants(resource.bone_parents, bone, [&](const std::size_t child) {
            palettes[child] = delta * palettes[child];
            models[child] = delta * models[child];
        }));
    }
    SkinPoseTimer upload(skin_profile_ ? &skin_work_.upload_ms : nullptr);
    if (skin_profile_ && resource.bone_count) ++skin_work_.billboard_uploads;
    if (render_categories::enabled) {
        ++skin_census_.billboard_refreshes;
        skin_census_.billboard_bone_writes += resource.bone_count;
    }
    for (std::size_t bone = 0; bone < resource.bone_count; ++bone) {
        if (skin_profile_) ++skin_work_.bone_uploads;
        rendering.skeleton_bone_set_transform(instance.skeleton,
            static_cast<std::int32_t>(bone), palettes[bone]);
    }
}

void GodotRenderer::Impl::bind_instance_skin(
    RenderingServer& rendering,
    Instance& instance,
    const Resource& resource,
    const PendingPose* pose,
    SkinWriteCensus* census,
    const bool without_skeleton) {
    if (!resource.skinned || resource.bone_count == 0) return;
    if (without_skeleton && resource.rigid_bone >= 0) {
        // No engine skeleton: the one bone folds into the instance transform. Unposed, the bone is at rest.
        instance.rigid_bone = resource.rigid_bone;
        instance.bone_transform = Transform3D();
        instance.light_turn.reset();
        if (pose && pose->asset_id == instance.asset_id && pose->active_palette().size() == resource.bone_count) {
            static_cast<void>(apply_skin_pose(rendering, instance, *pose, {}, nullptr, census, 2));
            instance.idle_group = pose->idle_group;
        }
        return;
    }
    // Godot sizes the 3D palette in signed float slots. Its bone-count getter
    // echoes the request even before GPU allocation and stalls the render queue.
    // Reject overflow locally. An invalid RID still rolls back proxy admission.
    if (resource.bone_count > std::numeric_limits<std::int32_t>::max() / 12U) return;
    instance.skeleton = rendering.skeleton_create();
    if (!instance.skeleton.is_valid()) return;
    rendering.skeleton_allocate_data(instance.skeleton,
        static_cast<std::int32_t>(resource.bone_count), false);
    rendering.instance_attach_skeleton(instance.rid, instance.skeleton);
    const Transform3D identity;
    for (std::size_t index = 0; index < resource.bone_count; ++index) {
        rendering.skeleton_bone_set_transform(instance.skeleton,
            static_cast<std::int32_t>(index), identity);
    }
    if (pose && pose->asset_id == instance.asset_id
        && pose->active_palette().size() == resource.bone_count) {
        static_cast<void>(apply_skin_pose(rendering, instance, *pose, {}, nullptr, census, 2));
        // The skeleton now shows the retained pose, so it holds that pose's idle placement.
        instance.idle_group = resource.billboard_modes.empty() ? pose->idle_group : 0;
    }
}

} // namespace eawr::presentation::godot_backend
