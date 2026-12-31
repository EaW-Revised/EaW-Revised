#include "renderer_internal.hpp"
#include "sort_box.hpp"
#include "eawr/presentation/lighting/clump_turn.hpp"
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <unordered_set>

#include <godot_cpp/variant/packed_float32_array.hpp>

// Instanced hull submission (opt-in, default off): rest-pose, opaque, identically stated pieces of
// one asset share one multimesh draw instead of one mesh instance each. The retained per-entity
// Instance stays (hidden while batched), so every per-entity path keeps working and leaving a
// group is a visibility flip. Presentation only; nothing here reads or writes simulation state.

namespace eawr::presentation::godot_backend {

namespace {
using hull_batching::Key;
using Change = hull_batching::Registry::Change;

constexpr std::uint32_t first_capacity = 8;
constexpr std::uint64_t audit_period = 64;

std::uint32_t bits(const float value) { return std::bit_cast<std::uint32_t>(value); }

void store_transform(float* destination, const Transform3D& transform) {
    for (int row = 0; row < 3; ++row) {
        destination[row * 4 + 0] = static_cast<float>(transform.basis.rows[row][0]);
        destination[row * 4 + 1] = static_cast<float>(transform.basis.rows[row][1]);
        destination[row * 4 + 2] = static_cast<float>(transform.basis.rows[row][2]);
    }
    destination[3] = static_cast<float>(transform.origin.x);
    destination[7] = static_cast<float>(transform.origin.y);
    destination[11] = static_cast<float>(transform.origin.z);
}

std::array<float, 4> world_sphere(const std::array<float, 4>& local, const Transform3D& transform) {
    const Vector3 centre = transform.xform(Vector3(local[0], local[1], local[2]));
    const auto column = [&](const int index) {
        const Vector3 value = transform.basis.get_column(index);
        return std::array{static_cast<float>(value.x), static_cast<float>(value.y), static_cast<float>(value.z)};
    };
    return {static_cast<float>(centre.x), static_cast<float>(centre.y), static_cast<float>(centre.z),
        space::stretched_radius(local[3], column(0), column(1), column(2))};
}
} // namespace

bool GodotRenderer::Impl::batch_active() const noexcept {
    return hull_batching::enabled && (render_categories::ablation == "off" || render_categories::ablation == "none");
}

void GodotRenderer::Impl::batch_mark(const sim::EntityId entity) {
    if (!batch_active()) return;
    auto* const instance = instance_lookup_.find(instances_, entity);
    if (instance == nullptr || instance->second.batch_dirty) return;
    instance->second.batch_dirty = true;
    batch_dirty_.push_back(entity);
}

void GodotRenderer::Impl::batch_mark_asset(const sim::AssetId asset) {
    if (!batch_active()) return;
    for (const auto& [entity, instance] : instances_)
        if (instance.asset_id == asset) batch_mark(entity);
}

bool GodotRenderer::Impl::rest_pose(const sim::EntityId entity, const Instance& instance, const Resource& resource) const {
    // Without an applied pose bind_instance_skin leaves every bone at identity: the bind-pose mesh.
    const auto pose = skin_poses_.find(entity);
    if (pose == skin_poses_.end() || !resource.skinned || pose->second.asset_id != instance.asset_id) return true;
    const auto& palette = pose->second.active_palette();
    if (palette.size() != resource.bone_count) return true;
    const Transform3D identity;
    for (std::size_t bone = 0; bone < palette.size(); ++bone) {
        if (bone >= resource.skin_used_bones.size() || !resource.skin_used_bones[bone]) continue;
        if (!transform_from(palette[bone]).is_equal_approx(identity)) return false;
    }
    return true;
}

GodotRenderer::Impl::BatchReject GodotRenderer::Impl::batch_reject(const sim::EntityId entity, const Instance& instance) const {
    // A reserved proxy (a pooled projectile or fighter model) joins like any other piece while it is shown; its show, hide
    // and pose copy mark it, so a hidden or posed proxy leaves its group in the same submit (#8472).
    if (!instance.visible || (instance.shadow_only && !shown(instance, true))) return BatchReject::hidden;
    if (!instance.rid.is_valid()) return BatchReject::no_rid;
    const auto* const found = const_cast<detail::InstanceLookup<decltype(resources_), 4096>&>(skin_resource_lookup_).find(
        const_cast<decltype(resources_)&>(resources_), instance.asset_id);
    if (found == nullptr) return BatchReject::no_resource;
    const Resource& resource = found->second;
    if (instance.translated_parameters || (batch_translated_asset(instance.asset_id)
        && (!instance.translated_groupable || (!distance_fades_.empty() && distance_fades_.contains(entity))))) return BatchReject::translated;
    // A silhouette overlay is per instance (its colour is the owner's), so such a piece never joins a shared multimesh.
    if (!silhouettes_.empty() && silhouettes_.contains(entity)) return BatchReject::translated;
    // A MultiMesh would share one UV phase across independent tracks.
    if (!tread_offsets_.empty() && tread_offsets_.contains(entity)) return BatchReject::posed;
    if (!resource.mesh.is_valid() || !resource.batch_bounds) return BatchReject::no_mesh;
    if (resource.pass != RenderPass::opaque) return BatchReject::non_opaque;
    if (!resource.billboard_modes.empty()) return BatchReject::billboard;
    if (!opacities_.empty() && opacities_.contains(entity)) return BatchReject::opacity;
    // A skeleton-free piece (its whole model on one bone) carries the bone in its group slot (object x bone), so a moved bone
    // does not keep it out of a group; every other piece must be at rest.
    if (instance.rigid_bone < 0 && !rest_pose(entity, instance, resource)) return BatchReject::posed;
    return BatchReject::eligible;
}

std::optional<Key> GodotRenderer::Impl::batch_key(const sim::EntityId entity, const Instance& instance, bool* pose_exit) const {
    if (pose_exit) *pose_exit = false;
    if (!batch_active()) return std::nullopt;
    const BatchReject reject = batch_reject(entity, instance);
    if (reject == BatchReject::posed) {
        if (pose_exit) *pose_exit = true;
        return std::nullopt;
    }
    if (reject != BatchReject::eligible) return std::nullopt;
    ++batch_counters_.key_builds;
    Key key;
    key.asset = instance.asset_id;
    key.casts = instance.created_casts && render_categories::engine_casts(true);
    if (!colorizations_.empty()) {
        if (const auto colour = colorizations_.find(entity); colour != colorizations_.end()) {
            key.has_colour = true;
            key.colour = {bits(colour->second[0]), bits(colour->second[1]), bits(colour->second[2])};
        }
    }
    if (!light_scales_.empty()) {
        if (const auto light = light_scales_.find(entity); light != light_scales_.end()) {
            key.has_light = true;
            key.light = {bits(light->second[0]), bits(light->second[1]), bits(light->second[2])};
        }
    }
    key.mirrored = instance.mirrored;
    return key;
}

void GodotRenderer::Impl::batch_write_transform(const sim::EntityId entity, Instance& instance) {
    static_cast<void>(entity);
    if (auto* const rendering = instance.shadow_only ? RenderingServer::get_singleton() : nullptr) place_caster(*rendering, instance);
    BatchGroup* target_ptr = instance.batch_group_ptr;
    if (target_ptr == nullptr) {
        const auto group = batch_groups_.find(instance.batch_group);
        if (group == batch_groups_.end()) return;
        target_ptr = &group->second;
    }
    auto& target = *target_ptr;
    if (instance.batch_slot >= target.members) return;
    const Transform3D world = world_transform(instance);
    store_transform(target.transforms.data() + static_cast<std::size_t>(instance.batch_slot) * 12, world);
    target.spheres[instance.batch_slot] = world_sphere(target.local_sphere, world);
    if (instance.shadow_only) {
        target.casters.resize(target.capacity);
        target.casters[instance.batch_slot] = caster_sphere(instance);
    }
    target.dirty = true;
}

void GodotRenderer::Impl::batch_apply(RenderingServer& rendering, std::vector<Change> changes) {
    for (const Change& change : changes) {
        switch (change.kind) {
        case Change::Kind::create: {
            const auto resource = resources_.find(change.key.asset);
            if (resource == resources_.end()) break;
            BatchGroup group;
            group.asset = change.key.asset;
            group.casts = change.key.casts;
            group.capacity = first_capacity;
            const AABB& bounds = *resource->second.batch_bounds;
            const Vector3 centre = bounds.get_center();
            group.local_sphere = {static_cast<float>(centre.x), static_cast<float>(centre.y), static_cast<float>(centre.z),
                static_cast<float>(bounds.size.length() * 0.5)};
            group.transforms.assign(static_cast<std::size_t>(group.capacity) * 12, 0.0F);
            group.spheres.assign(group.capacity, {});
            group.multimesh = rendering.multimesh_create();
            rendering.multimesh_set_mesh(group.multimesh, resource->second.mesh);
            rendering.multimesh_set_visible_instances(group.multimesh, 0);
            group.instance = rendering.instance_create();
            rendering.instance_set_base(group.instance, group.multimesh);
            group.mirrored = change.key.mirrored;
            if (group.mirrored) rendering.instance_set_layer_mask(group.instance, 1U | GodotRenderer::mirror_layer);
            rendering.instance_set_scenario(group.instance, scenario_);
            if (const auto setting = shadow_setting(change.key.asset, change.key.casts); setting != RenderingServer::SHADOW_CASTING_SETTING_ON)
                rendering.instance_geometry_set_cast_shadows_setting(group.instance, setting);
            if (change.key.has_colour)
                rendering.instance_geometry_set_shader_parameter(group.instance, StringName("eawr_unit_colorization"),
                    Vector4(std::bit_cast<float>(change.key.colour[0]), std::bit_cast<float>(change.key.colour[1]),
                        std::bit_cast<float>(change.key.colour[2]), 1.0F));
            if (change.key.has_light)
                rendering.instance_geometry_set_shader_parameter(group.instance, StringName("eawr_unit_light_scale"),
                    Vector3(std::bit_cast<float>(change.key.light[0]), std::bit_cast<float>(change.key.light[1]),
                        std::bit_cast<float>(change.key.light[2])));
            if (translation_) bind_translation_group(rendering, group.instance, change.key);
            batch_groups_.emplace(change.group, std::move(group));
            break;
        }
        case Change::Kind::join: {
            const auto group = batch_groups_.find(change.group);
            auto* const instance = instance_lookup_.find(instances_, change.entity);
            if (group == batch_groups_.end() || instance == nullptr) break;
            auto& target = group->second;
            if (change.slot >= target.capacity) {
                target.capacity = std::max(target.capacity * 2, change.slot + 1);
                target.transforms.resize(static_cast<std::size_t>(target.capacity) * 12, 0.0F);
                target.spheres.resize(target.capacity);
            }
            ++target.members;
            instance->second.batch_group = change.group;
            instance->second.batch_group_ptr = &target;
            instance->second.batch_slot = change.slot;
            instance->second.batch_hidden = true;
            parked_.forget(instance->second); // drawn by the group from here on; leaving it sends the place again
            apply_visibility(rendering, instance->second, instance->second.visible);
            batch_write_transform(change.entity, instance->second);
            target.surfaces = std::max<std::uint64_t>(target.surfaces, instance->second.category_surfaces);
            break;
        }
        case Change::Kind::leave: {
            auto* const instance = instance_lookup_.find(instances_, change.entity);
            if (instance != nullptr && !change.forgotten) {
                instance->second.batch_group = 0;
                instance->second.batch_group_ptr = nullptr;
                instance->second.batch_hidden = false;
                send_place(rendering, instance->second);
                apply_visibility(rendering, instance->second, instance->second.visible);
            } else if (instance != nullptr) {
                instance->second.batch_group = 0;
                instance->second.batch_group_ptr = nullptr;
                instance->second.batch_hidden = false;
            }
            const auto group = batch_groups_.find(change.group);
            if (group == batch_groups_.end()) break;
            auto& target = group->second;
            const std::uint32_t last = target.members - 1;
            if (change.moved) {
                std::memcpy(target.transforms.data() + static_cast<std::size_t>(change.slot) * 12,
                    target.transforms.data() + static_cast<std::size_t>(last) * 12, 12 * sizeof(float));
                target.spheres[change.slot] = target.spheres[last];
                if (last < target.casters.size()) target.casters[change.slot] = target.casters[last];
                if (auto* const moved = instance_lookup_.find(instances_, *change.moved))
                    moved->second.batch_slot = change.slot;
            }
            --target.members;
            target.dirty = true;
            break;
        }
        case Change::Kind::drop: {
            const auto group = batch_groups_.find(change.group);
            if (group == batch_groups_.end()) break;
            if (group->second.instance.is_valid()) rendering.free_rid(group->second.instance);
            if (group->second.multimesh.is_valid()) rendering.free_rid(group->second.multimesh);
            batch_groups_.erase(group);
            break;
        }
        }
    }
}

void GodotRenderer::Impl::batch_update(RenderingServer& rendering, const bool advance) {
    if (!batch_active()) return;
    if (advance) ++batch_serial_;
    std::vector<sim::EntityId> dirty;
    dirty.swap(batch_dirty_);
    for (const auto entity : dirty) {
        auto* const instance = instance_lookup_.find(instances_, entity);
        if (instance == nullptr) continue;
        instance->second.batch_dirty = false;
        bool pose_exit = false;
        const auto key = batch_key(entity, instance->second, &pose_exit);
        batch_registry_.observe(entity, key, batch_serial_, pose_exit);
    }
    // Missed-hook safety net: a group's members must still match its key; repair and count.
    if (advance && batch_serial_ % audit_period == 0) {
        ++batch_counters_.audits;
        struct Repair { sim::EntityId entity; std::optional<Key> key; bool pose_exit; };
        std::vector<Repair> repairs;
        batch_registry_.each_group([&](std::uint32_t id, const Key& key, std::size_t) {
            const auto* members = batch_registry_.member_list(id);
            for (const auto entity : *members) {
                auto* const instance = instance_lookup_.find(instances_, entity);
                if (instance == nullptr) continue;
                bool pose_exit = false;
                const auto current = batch_key(entity, instance->second, &pose_exit);
                if (!current || !(*current == key)) repairs.push_back({entity, current, pose_exit});
            }
        });
        for (const auto& [entity, key, pose_exit] : repairs) {
            ++batch_counters_.repairs;
            batch_registry_.observe(entity, key, batch_serial_, pose_exit);
        }
    }
    batch_apply(rendering, batch_registry_.reconcile(batch_serial_));
    if (translation_ && advance) report_translation_batches();
    if (advance && batch_serial_ == 120) {
        const auto message = std::string("EAWR instanced hulls: renderer active, members=")
            + std::to_string(batch_registry_.member_total());
        godot::UtilityFunctions::print(godot::String::utf8(message.c_str()));
    }
    if (advance && batch_serial_ % 1200 == 0 && batch_counters_.slots_seen != 0) {
        const auto message = std::string("EAWR instanced hulls: view cull ") + (hull_batching::cull ? "on" : "off") + ", uploaded "
            + std::to_string(batch_counters_.slots_drawn) + " of " + std::to_string(batch_counters_.slots_seen) + " member slots in "
            + std::to_string(batch_counters_.uploads) + " group uploads, buffer rows " + std::to_string(batch_counters_.buffer_rows);
        godot::UtilityFunctions::print(godot::String::utf8(message.c_str()));
    }
    const std::array<float, 3> sweep = shadow_sweep();
    const bool cull = hull_batching::cull && view_cull_.has_value();
    for (auto& [id, group] : batch_groups_) {
        static_cast<void>(id);
        // A group is looked at again when a member moved or joined, or when the view or the light changed.
        const bool view_changed = (cull || caster_limit_) && group.cull_serial != view_serial_;
        if (!group.dirty && !view_changed) continue;
        const bool was_dirty = group.dirty;
        group.dirty = false;
        group.cull_serial = view_serial_;
        ++batch_counters_.flushes;
        const bool shadow_meshes = caster_limit_ && group.casters.size() >= group.members;
        if (!was_dirty && cull && !shadow_meshes && group.drawn == group.members && group.members > 0) {
            const std::array<float, 3> group_sweep = group.casts ? sweep : std::array<float, 3>{};
            bool all_visible = true;
            for (std::uint32_t slot = 0; slot < group.members; ++slot) {
                const auto& sphere = group.spheres[slot];
                if (!view_cull_->visible({sphere[0], sphere[1], sphere[2]}, sphere[3], group_sweep)) {
                    all_visible = false;
                    break;
                }
            }
            if (all_visible) {
                batch_counters_.slots_seen += group.members;
                batch_counters_.slots_drawn += group.members;
                continue;
            }
        }
        Vector3 low(1e30F, 1e30F, 1e30F), high(-1e30F, -1e30F, -1e30F);
        std::uint32_t drawn = 0;
        if (cull || shadow_meshes) {
            // Keep scratch at its high-water mark. Shrinking to the drawn count would zero all
            // the culled slots again on the next resize. Only the written prefix is read below.
            const auto floats = static_cast<std::size_t>(group.members) * 12;
            if (batch_rows_.size() < floats) batch_rows_.resize(floats);
            float* const out = batch_rows_.data();
            // Only the members whose sphere (swept along the light when the group casts) reaches the widened frustum are
            // uploaded: the others cannot show a pixel of themselves or of their shadow, and the group's own box shrinks
            // to the ones drawn, so the engine culls it per cascade with the right size.
            const std::array<float, 3> group_sweep = group.casts ? sweep : std::array<float, 3>{};
            for (std::uint32_t slot = 0; slot < group.members; ++slot) {
                const auto& sphere = group.spheres[slot];
                if (cull && !view_cull_->visible({sphere[0], sphere[1], sphere[2]}, sphere[3], group_sweep)
                    && !(group.mirrored && in_mirror(sphere))) continue;
                if (shadow_meshes && lighting::caster_reach::beyond(*caster_limit_, caster_toward_, group.casters[slot])) continue;
                std::memcpy(out + static_cast<std::size_t>(drawn) * 12, group.transforms.data() + static_cast<std::size_t>(slot) * 12,
                    12 * sizeof(float));
                low = Vector3(std::min<real_t>(low.x, sphere[0] - sphere[3]), std::min<real_t>(low.y, sphere[1] - sphere[3]),
                    std::min<real_t>(low.z, sphere[2] - sphere[3]));
                high = Vector3(std::max<real_t>(high.x, sphere[0] + sphere[3]), std::max<real_t>(high.y, sphere[1] + sphere[3]),
                    std::max<real_t>(high.z, sphere[2] + sphere[3]));
                ++drawn;
            }
        } else {
            drawn = group.members;
            for (std::uint32_t slot = 0; slot < group.members; ++slot) {
                const auto& sphere = group.spheres[slot];
                low = Vector3(std::min<real_t>(low.x, sphere[0] - sphere[3]), std::min<real_t>(low.y, sphere[1] - sphere[3]),
                    std::min<real_t>(low.z, sphere[2] - sphere[3]));
                high = Vector3(std::max<real_t>(high.x, sphere[0] + sphere[3]), std::max<real_t>(high.y, sphere[1] + sphere[3]),
                    std::max<real_t>(high.z, sphere[2] + sphere[3]));
            }
        }
        batch_counters_.slots_seen += group.members;
        batch_counters_.slots_drawn += drawn;
        const auto rows = std::span<const float>(cull || shadow_meshes ? batch_rows_ : group.transforms).first(static_cast<std::size_t>(drawn) * 12);
        const bool same_rows = drawn != 0 && group.drawn == drawn
            && group.upload_buffer.size() >= static_cast<int64_t>(rows.size())
            && std::memcmp(rows.data(), group.upload_buffer.ptr(), rows.size_bytes()) == 0;
        const auto plan = hull_batching::plan_buffer(group.buffer_capacity, group.drawn, drawn, same_rows);
        group.drawn = drawn;
        if (plan.flush == hull_batching::Flush::nothing) continue;
        if (plan.flush == hull_batching::Flush::upload) {
            if (plan.capacity != group.buffer_capacity) {
                group.buffer_capacity = plan.capacity;
                rendering.multimesh_allocate_data(group.multimesh, static_cast<int32_t>(group.buffer_capacity),
                    RenderingServer::MULTIMESH_TRANSFORM_3D, false, false);
                group.upload_buffer.resize(static_cast<int64_t>(group.buffer_capacity) * 12);
            }
            std::memcpy(group.upload_buffer.ptrw(), rows.data(), rows.size_bytes());
            rendering.multimesh_set_buffer(group.multimesh, group.upload_buffer);
            rendering.multimesh_set_custom_aabb(group.multimesh, AABB(low, high - low));
            ++batch_counters_.uploads;
            batch_counters_.buffer_rows += group.buffer_capacity;
        }
        // A transform update preserves the visible count. Every growth also changes the count.
        if (plan.count_changed) rendering.multimesh_set_visible_instances(group.multimesh, static_cast<int32_t>(drawn));
    }
}

std::array<float, 3> GodotRenderer::Impl::shadow_sweep() const {
    std::array<float, 3> sweep{};
    if (!lighting_ || !lighting_->shadows || !hull_batching::cull_sweep) return sweep;
    const auto& toward = lighting_->toward_light;
    const float length = std::sqrt(toward[0] * toward[0] + toward[1] * toward[1] + toward[2] * toward[2]);
    if (!(length > 0.0F)) return sweep;
    const float reach = 1.0e5F + 4.0F * lighting_->shadow_max_distance;
    for (int axis = 0; axis < 3; ++axis) sweep[axis] = -toward[axis] / length * reach;
    return sweep;
}

bool GodotRenderer::Impl::place_seen(const Instance& instance, const std::array<float, 4>& sphere) const {
    return view_cull_->visible({sphere[0], sphere[1], sphere[2]}, sphere[3], instance.created_casts ? sweep_ : std::array<float, 3>{})
        || (instance.mirrored && in_mirror(sphere));
}

void GodotRenderer::Impl::note_bounds(Instance& instance, const Resource& resource) {
    instance.local_sphere[3] = -1.0F;
    if (const auto& bounds = resource.batch_bounds) {
        const Vector3 centre = bounds->get_center();
        instance.local_sphere = {static_cast<float>(centre.x), static_cast<float>(centre.y), static_cast<float>(centre.z),
            static_cast<float>(bounds->size.length() * 0.5)};
    }
    instance.wind_push = wind_push(resource);
    if (instance.wind_room != std::array<float, 3>{}) instance.wind_room[1] = -1.0F; // of another mesh: it is sent again
    if (instance.boxed_middle) instance.wind_room[1] = -1.0F;
    parked_.unbound(instance);
}

float GodotRenderer::clump_bend(const sim::AssetId asset) const {
    const auto resource = impl_->resources_.find(asset);
    return resource == impl_->resources_.end() ? 1.0F : legacy::clump_bend(resource->second.description);
}

float GodotRenderer::Impl::wind_push(const Resource& resource) const {
    if (!(resource.clump_tip > 0.0F) || !wind_) return 0.0F;
    const auto& wind = wind_->wind;
    return lighting::clump_turn::wind_push(legacy::clump_bend(resource.description), std::hypot(wind[0], wind[1], wind[2]), resource.clump_tip);
}

// The engine leaves an object out by its box and sorts it by the middle of that box. The wind needs more room than the mesh (G-10),
// a merged prop another middle (BML-06); an object may need both.
void GodotRenderer::Impl::send_engine_box(RenderingServer& rendering, Instance& instance, const Transform3D& world) const {
    lighting::clump_turn::Place place{};
    for (int axis = 0; axis < 3; ++axis) for (int row = 0; row < 3; ++row)
        place[static_cast<std::size_t>(4 * axis + row)] = static_cast<float>(world.basis.rows[row][axis]);
    const auto room = lighting::clump_turn::room_before(place, instance.wind_push);
    std::optional<Vector3> middle; // an object without thickness has no such point: it keeps its own middle
    if (instance.sort_middle && std::abs(world.basis.determinant()) > 1.0e-12F) middle = world.affine_inverse().xform(*instance.sort_middle);
    if (room == instance.wind_room && middle == instance.boxed_middle) return;
    const bool always = !std::isfinite(room[0]);
    if (always || !std::isfinite(instance.wind_room[0])) rendering.instance_set_ignore_culling(instance.rid, always);
    AABB box; // an empty one gives the object the box of its mesh again
    const auto resource = resources_.find(instance.asset_id);
    if (((!always && instance.wind_push > 0.0F) || middle) && resource != resources_.end() && resource->second.batch_bounds) {
        const Vector3 side = always ? Vector3() : Vector3(room[0], room[1], room[2]);
        box = AABB(resource->second.batch_bounds->position - side, resource->second.batch_bounds->size + side * 2.0F);
        if (middle) {
            const auto numbers = [](const Vector3& value) { return std::array{static_cast<float>(value.x), static_cast<float>(value.y), static_cast<float>(value.z)}; };
            const auto wide = sort_box::around({numbers(box.position), numbers(box.get_end())}, numbers(*middle));
            const Vector3 low(wide.low[0], wide.low[1], wide.low[2]);
            box = AABB(low, Vector3(wide.high[0], wide.high[1], wide.high[2]) - low);
        }
    }
    rendering.instance_set_custom_aabb(instance.rid, box);
    instance.wind_room = room;
    instance.boxed_middle = middle;
}

void GodotRenderer::Impl::send_place(RenderingServer& rendering, Instance& instance) {
    place_caster(rendering, instance);
    const Transform3D world = world_transform(instance);
    if (instance.wind_push > 0.0F || instance.wind_room != std::array<float, 3>{} || instance.sort_middle || instance.boxed_middle)
        send_engine_box(rendering, instance, world);
    auto sphere = world_sphere(instance.local_sphere, world);
    sphere[3] += instance.wind_push;
    // An engine skeleton moves the mesh outside its own bounds, and the diagnostic modes read the engine's places.
    if (!hull_batching::cull || !view_cull_ || instance.skeleton.is_valid() || instance.local_sphere[3] < 0.0F
        || render_categories::ablation != "off") {
        parked_.unbound(instance);
    } else if (!parked_.place(instance, sphere,
                   [this](const Instance& object, const std::array<float, 4>& sphere) { return place_seen(object, sphere); })) {
        return;
    }
    rendering.instance_set_transform(instance.rid, world);
}

void GodotRenderer::Impl::update_caster_limit(RenderingServer& rendering) {
    using namespace lighting::caster_reach;
    const auto before = caster_limit_;
    const Point before_toward = caster_toward_;
    if (!lighting_ || !lighting_->shadows || !lighting_->caster_reach || !reach_view_) caster_limit_.reset();
    else {
        const Point toward = unit(wide(lighting_->toward_light));
        const double wanted = sunward_edge(*reach_view_, lighting_->caster_reach->ground, toward) + lighting_->caster_reach->distance;
        // Along another light the old limit says nothing.
        caster_limit_ = caster_limit_ && toward == caster_toward_ ? held(*caster_limit_, wanted) : wanted;
        if (!std::isfinite(*caster_limit_)) caster_limit_.reset();
        caster_toward_ = toward;
    }
    // Two directions can have the same limit and still leave out different pieces.
    if (before != caster_limit_ || before_toward != caster_toward_)
        for (CasterPiece& piece : caster_pieces_) leave_out_caster(rendering, piece);
}

// An engine skeleton moves the mesh outside its own bounds, so such a piece always casts, also in a group.
bool GodotRenderer::Impl::always_casts(const Instance& instance) noexcept { return instance.skeleton.is_valid() || instance.local_sphere[3] < 0.0F; }

// The original decides for an object as a whole, so the trunk of a tree casts as long as the crown reaches back to the limit.
std::array<float, 4> GodotRenderer::Impl::caster_sphere(const Instance& instance) const {
    if (always_casts(instance)) return {0.0F, 0.0F, 0.0F, std::numeric_limits<float>::infinity()}; // no limit is beyond it
    return instance.object_sphere ? world_sphere(*instance.object_sphere, instance.object_transform)
                                  : world_sphere(instance.local_sphere, world_transform(instance));
}

void GodotRenderer::Impl::set_object_sphere(const sim::EntityId entity_id, const std::array<float, 4>& sphere) {
    object_spheres_.insert_or_assign(entity_id, sphere);
    const auto instance = instances_.find(entity_id);
    if (instance == instances_.end()) return;
    instance->second.object_sphere = sphere;
    batch_write_transform(entity_id, instance->second);
}

void GodotRenderer::Impl::place_caster(RenderingServer& rendering, Instance& instance) {
    if (!instance.shadow_only) return;
    if (always_casts(instance)) {
        forget_caster(instance);
        if (std::exchange(instance.light_far, false)) apply_visibility(rendering, instance, instance.visible);
        return;
    }
    if (instance.caster_slot == 0) {
        caster_pieces_.push_back({&instance, {}, instance.light_far});
        instance.caster_slot = static_cast<std::uint32_t>(caster_pieces_.size());
    }
    CasterPiece& piece = caster_pieces_[instance.caster_slot - 1];
    piece.sphere = caster_sphere(instance);
    leave_out_caster(rendering, piece);
}

void GodotRenderer::Impl::forget_caster(Instance& instance) {
    if (instance.caster_slot == 0) return;
    caster_pieces_[instance.caster_slot - 1] = caster_pieces_.back();
    caster_pieces_[instance.caster_slot - 1].instance->caster_slot = instance.caster_slot;
    caster_pieces_.pop_back();
    instance.caster_slot = 0;
}

// A piece that a group draws keeps the flag for the day it leaves the group; the group itself leaves it out in batch_update.
void GodotRenderer::Impl::leave_out_caster(RenderingServer& rendering, CasterPiece& piece) {
    const bool left_out = caster_limit_ && lighting::caster_reach::beyond(*caster_limit_, caster_toward_, piece.sphere);
    if (left_out == piece.left_out) return;
    piece.left_out = left_out;
    ++caster_switches_;
    piece.instance->light_far = left_out;
    apply_visibility(rendering, *piece.instance, piece.instance->visible);
}

GodotRenderer::CasterReachStats GodotRenderer::Impl::caster_reach_stats() const {
    GodotRenderer::CasterReachStats stats{.pieces = caster_pieces_.size(), .limit = caster_limit_, .switches = caster_switches_};
    for (const CasterPiece& piece : caster_pieces_) if (piece.left_out) ++stats.left_out;
    return stats;
}

void GodotRenderer::Impl::view_changed(RenderingServer& rendering) {
    ++view_serial_;
    sweep_ = shadow_sweep();
    update_caster_limit(rendering);
    if (!view_cull_) return;
    parked_.recheck([this](const Instance& object, const std::array<float, 4>& sphere) { return place_seen(object, sphere); },
        [&rendering](const Instance& object) { rendering.instance_set_transform(object.rid, world_transform(object)); });
}

void GodotRenderer::Impl::batch_forget(RenderingServer* rendering, const sim::EntityId entity, Instance& instance) {
    if (!hull_batching::enabled) return;
    batch_registry_.forget(entity);
    instance.batch_dirty = false;
    if (rendering) batch_apply(*rendering, batch_registry_.take_changes());
    else static_cast<void>(batch_registry_.take_changes());
}

void GodotRenderer::Impl::batch_shutdown(RenderingServer& rendering) {
    for (auto& [entity, instance] : instances_) {
        static_cast<void>(entity);
        instance.batch_group_ptr = nullptr;
    }
    for (auto& [id, group] : batch_groups_) {
        static_cast<void>(id);
        if (group.instance.is_valid()) rendering.free_rid(group.instance);
        if (group.multimesh.is_valid()) rendering.free_rid(group.multimesh);
    }
    batch_groups_.clear();
}

// B stage 0: why each retained piece does or does not draw through a hull group. Read-only; runs on the render
// counters' cadence (the source reader), never on the product path. The reason order is batch_reject's, so
// the census cannot drift from the key.
void GodotRenderer::Impl::batch_census(render_categories::BatchCensus& census) const {
    using Reason = render_categories::BatchReason;
    census = {};
    census.valid = true;
    census.skin_writes = skin_census_;
    census.submit_serial = batch_serial_;
    const bool batching = batch_active();
    std::unordered_set<sim::AssetId> assets, posed_assets;
    std::unordered_set<std::uint64_t> bone_sets;
    for (const auto& [entity, instance] : instances_) {
        const auto found = resources_.find(instance.asset_id);
        const Resource* const resource = found == resources_.end() ? nullptr : &found->second;
        if (instance.rigid_bone >= 0) ++census.skeleton_free_instances;
        if (instance.skeleton.is_valid()) {
            ++census.skeleton_instances;
            if (instance.shared_idle_skeleton) ++census.shared_idle_instances;
            if (resource) census.skeleton_bones += resource->bone_count;
        }
        const std::size_t role = std::min(static_cast<std::size_t>(instance.category_role), render_categories::role_count - 1);
        Reason reason = Reason::hidden;
        if (instance.visible) {
            const auto state = batch_registry_.state_of(entity, batch_serial_);
            if (batching && state == hull_batching::Registry::State::grouped) reason = Reason::batched;
            else switch (batch_reject(entity, instance)) {
            case BatchReject::hidden: reason = Reason::hidden; break;
            case BatchReject::no_rid: reason = Reason::no_rid; break;
            case BatchReject::no_resource: reason = Reason::no_resource; break;
            case BatchReject::no_mesh: reason = Reason::no_mesh; break;
            case BatchReject::translated: reason = Reason::translated; break;
            case BatchReject::non_opaque: reason = Reason::non_opaque; break;
            case BatchReject::billboard: reason = Reason::billboard; break;
            case BatchReject::opacity: reason = Reason::opacity; break;
            case BatchReject::posed: reason = Reason::posed; break;
            case BatchReject::eligible:
                if (!batching) reason = Reason::batch_off;
                else switch (state) {
                case hull_batching::Registry::State::blocked: reason = Reason::sticky; break;
                case hull_batching::Registry::State::alone: reason = Reason::alone; break;
                case hull_batching::Registry::State::maturing: reason = Reason::maturing; break;
                case hull_batching::Registry::State::absent:
                case hull_batching::Registry::State::no_key:
                case hull_batching::Registry::State::grouped: reason = Reason::unobserved; break;
                }
                break;
            }
        }
        const auto index = static_cast<std::size_t>(reason);
        ++census.pieces[index];
        census.surfaces[index] += instance.category_surfaces;
        ++census.by_role[index][role];
        if (!instance.visible) continue;
        ++census.visible;
        if (!resource) continue;
        const bool translated = instance.translated_parameters || batch_translated_asset(instance.asset_id);
        const bool non_opaque = resource->pass != RenderPass::opaque;
        const bool billboard = !resource->billboard_modes.empty();
        const bool opacity = opacities_.contains(entity);
        census.flag_translated += translated;
        census.flag_non_opaque += non_opaque;
        census.flag_billboard += billboard;
        census.flag_opacity += opacity;
        census.flag_proxy += instance.reserved_proxy;
        census.flag_skinned += resource->skinned;
        census.flag_palette_surfaces += resource->census_palette_surfaces > 0;
        census.surfaces_rigid += resource->census_rigid_surfaces;
        census.surfaces_palette += resource->census_palette_surfaces;
        census.surfaces_plain += resource->census_plain_surfaces;
        census.rigid_bone_sets += resource->census_rigid_bones;
        assets.insert(instance.asset_id);
        // Bones that left bind pose (the rest_pose() test, but counted).
        std::uint64_t moved = 0, set_hash = 1469598103934665603ULL ^ instance.asset_id;
        const auto pose = skin_poses_.find(entity);
        if (resource->skinned && pose != skin_poses_.end() && pose->second.asset_id == instance.asset_id) {
            const auto& palette = pose->second.active_palette();
            if (palette.size() == resource->bone_count) {
                const Transform3D identity;
                for (std::size_t bone = 0; bone < palette.size(); ++bone) {
                    if (bone >= resource->skin_used_bones.size() || !resource->skin_used_bones[bone]) continue;
                    if (transform_from(palette[bone]).is_equal_approx(identity)) continue;
                    ++moved;
                    set_hash = (set_hash ^ (bone + 1)) * 1099511628211ULL;
                }
            }
        }
        if (moved == 0) continue;
        ++census.flag_posed;
        ++census.moved_bones[render_categories::census_bucket(moved)];
        posed_assets.insert(instance.asset_id);
        bone_sets.insert(set_hash);
        if (resource->census_palette_surfaces == 0) ++census.posed_rigid_only;
        else ++census.posed_with_palette_surfaces;
        if (resource->census_palette_surfaces == 0 && !non_opaque && !billboard && !translated && !opacity) {
            ++census.posed_groupable;
            census.posed_groupable_surfaces += instance.category_surfaces;
        }
    }
    census.distinct_assets = assets.size();
    census.distinct_posed_assets = posed_assets.size();
    census.distinct_posed_bone_sets = bone_sets.size();
    std::unordered_set<std::uint64_t> group_assets;
    batch_registry_.each_group([&](std::uint32_t, const Key& key, std::size_t size) {
        const std::size_t bucket = size <= 2 ? 0 : size <= 4 ? 1 : size <= 8 ? 2 : size <= 16 ? 3 : 4;
        ++census.group_sizes[bucket];
        census.group_size_members[bucket] += size;
        group_assets.insert(key.asset);
        census.groups_with_colour += key.has_colour;
    });
    census.groups_distinct_assets = group_assets.size();
}

void GodotRenderer::Impl::batch_fill_sample(render_categories::Sample& sample) const {
    if (!hull_batching::enabled) return;
    sample.batch_enabled = true;
    sample.batch_active = batch_active();
    std::uint64_t collapsed = 0;
    for (const auto& [id, group] : batch_groups_) {
        static_cast<void>(id);
        sample.batch_groups += 1;
        sample.batch_members += group.members;
        if (group.members) collapsed += static_cast<std::uint64_t>(group.members - 1) * group.surfaces;
    }
    sample.batch_collapsed_surfaces += collapsed;
    const auto& stats = batch_registry_.stats();
    sample.batch_joins += stats.joins;
    sample.batch_leaves += stats.leaves;
    sample.batch_sticky += stats.sticky_blocks;
    sample.batch_flushes += batch_counters_.flushes;
    sample.batch_repairs += batch_counters_.repairs;
    sample.batch_key_builds += batch_counters_.key_builds;
}

} // namespace eawr::presentation::godot_backend
