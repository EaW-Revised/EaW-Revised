// Engine-free stand-ins execute the production renderer proxy transaction.
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <unordered_set>
#include <set>
#include <span>
#include <unordered_map>
#include "instance_lookup.hpp"
#include "submission_plan.hpp"
#include <utility>
#include <vector>
#include "eawr/presentation/presentation_budget.hpp"
#include "eawr/presentation/proxy_reservation.hpp"
#include "eawr/presentation/render_churn.hpp"

namespace eawr::presentation::godot_backend {
struct RID { int value{}; bool is_valid() const { return value != 0; } };
struct Transform3D {
    float values[12]{1,0,0,0, 0,1,0,0, 0,0,1,0};
    bool is_equal_approx(const Transform3D& rhs) const {
        for (int i = 0; i < 12; ++i) if (!(std::abs(values[i] - rhs.values[i]) < 1e-5F)) return false;
        return true;
    }
};
static Transform3D transform_from(const Transform3D& pose) { return pose; }
struct RenderingServer {
    enum { SHADOW_CASTING_SETTING_OFF };
    std::set<int> live;
    std::map<int, int> bones;
    int serial{}, fail_on{};
    static RenderingServer* get_singleton() { static RenderingServer server; return &server; }
    RID instance_create() { return create(); }
    RID skeleton_create() { return create(); }
    void skeleton_allocate_data(RID rid, int count, bool) { bones[rid.value] = count; }
    void instance_attach_skeleton(RID rid, RID skeleton) { assert(live.contains(rid.value) && bones.contains(skeleton.value)); }
    void skeleton_bone_set_transform(RID rid, int index, const Transform3D&) { assert(index < bones.at(rid.value)); }
    RID create() { ++serial; if (serial == fail_on) return {}; live.insert(serial); return {serial}; }
    void free_rid(RID rid) { assert(live.erase(rid.value) == 1); bones.erase(rid.value); }
    void instance_set_base(RID, RID) {}
    void instance_set_scenario(RID, RID) {}
    void instance_set_visible(RID, bool) {}
    void instance_geometry_set_cast_shadows_setting(RID, int) {}
    std::uint64_t mesh_get_surface_count(RID) { return 1; }
};
enum class IdleDisturbance : std::uint8_t { missing_instance, bind_failed, asset_mismatch, billboard, other_bind, cleared, copied, removed, replaced };
class GodotRenderer {
public:
    using ProxyOutcome = presentation::ProxyOutcome;
    using ProxyResult = presentation::ProxyResult;
    struct ProxyInstance { sim::EntityId entity{}, source{}; sim::AssetId asset{}; bool fixed_projectile_pose{}; };
    struct Impl {
        struct Instance {
            sim::AssetId asset_id{}; RID rid{}, skeleton{}; bool visible{}, applied_visible{true}, created_casts{true}, reserved_proxy{};
            std::uint64_t category_surfaces{};
            render_categories::Role category_role{render_categories::Role::unknown};
            bool category_casts{true};
            std::uint64_t idle_group{};
            std::int32_t rigid_bone{-1};
            Transform3D bone_transform{};
            std::optional<Transform3D> light_turn{};
            detail::PlacedPiece placement{};
        };
        using InstanceMap = std::unordered_map<sim::EntityId, Instance>;
        struct Resource {
            RID mesh{1000}; bool skinned{}; std::size_t bone_count{}; std::int32_t surface_count{1};
            std::int32_t rigid_bone{-1};
            std::vector<int> billboard_modes{};
        };
        struct Pending {
            sim::AssetId asset_id{};
            std::uint64_t idle_group{};
            std::vector<Transform3D> palette{};
            const auto& active_palette() const { return palette; }
        };
        using PendingPose = Pending;
        struct SkinWriteCensus {};
        std::set<sim::AssetId> translated;
        bool batch_translated_asset(sim::AssetId asset) const { return translated.contains(asset); }
        std::set<sim::AssetId> bone_placed; // translated, and the bone may place it (SAC-38)
        bool translated_takes_bone(sim::AssetId asset) const { return bone_placed.contains(asset); }
        bool skeleton_free_piece(sim::AssetId, const Resource&) const;
        void bind_instance_skin(RenderingServer&, Instance&, const Resource&, const PendingPose*,
                                SkinWriteCensus* = nullptr, bool = false);
        RID scenario_{2000};
        InstanceMap instances_;
        eawr::presentation::godot_backend::detail::InstanceLookup<InstanceMap, 4> instance_lookup_;
        eawr::presentation::godot_backend::detail::IdleInstanceMisses<4> idle_misses_;
        detail::SubmissionPresence presence_;
        std::map<sim::AssetId, Resource> resources_;
        std::map<sim::EntityId, Pending> skin_poses_;
        std::map<sim::EntityId, render_categories::Role> category_roles_;
        std::map<sim::EntityId, int> diagnostic_owners_;
        std::map<sim::EntityId, int> light_scales_, colorizations_, holograms_, opacities_, distance_fades_, sort_places_, object_spheres_;
        struct { std::set<sim::EntityId> forgotten; void forget(sim::EntityId entity) { forgotten.insert(entity); } } fading_objects_;
        std::map<sim::EntityId, int> tread_offsets_;
        std::map<sim::EntityId, std::uint32_t> silhouettes_; // occlusion silhouettes (legacy #9822): forget_instance_pose clears them
        std::set<sim::EntityId> mirrored_entities_; // drawn in the water's mirror picture
        std::set<sim::AssetId> non_casting_;
        std::unordered_set<sim::EntityId> billboard_candidates_;
        void note_billboard_candidate(sim::EntityId entity, sim::AssetId asset) { // as renderer.cpp
            const auto resource = resources_.find(asset);
            if (resource != resources_.end() && !resource->second.billboard_modes.empty()) billboard_candidates_.insert(entity);
        }
        struct Reservations {
            PayloadBudget fallback;
            PresentationBudget* budget{&fallback};
            std::unordered_map<sim::EntityId, std::size_t> charges;
        } proxy_;
        void copy_instance_pose(sim::EntityId source, sim::EntityId target, float) {
            if (const auto role = category_roles_.find(source); role != category_roles_.end())
                category_roles_.insert_or_assign(target, role->second);
            skin_poses_[target] = skin_poses_.contains(source) ? skin_poses_.at(source) : Pending{};
            skin_poses_[target].idle_group = 0;
            light_scales_[target] = 1;
            colorizations_[target] = 1;
            opacities_[target] = 1;
            distance_fades_[target] = 1;
            sort_places_[target] = 1; // a removed object leaves no place in the order behind (BML-06)
            object_spheres_[target] = 1; // nor its size (DEV-64)
            mirrored_entities_.insert(target); // nor its part in the mirror picture (LWD-17)
        }
        static bool apply_skin_pose(RenderingServer&, Instance& instance, const PendingPose& pose,
                                    std::span<const std::uint8_t>, void*, SkinWriteCensus*, std::size_t) {
            if (instance.rigid_bone >= 0) instance.bone_transform = pose.palette.at(instance.rigid_bone);
            return true;
        }
        void batch_forget(RenderingServer*, sim::EntityId, Instance&) {} // Batching is not exercised by this harness.
        struct { void forget(Instance&) {} } parked_; // Nor is waiting out of view.
        void forget_caster(Instance&) {} // Nor the limit for far shadow meshes.
        void note_bounds(Instance&, const Resource&) {}
        void note_idle_unbound(Instance& instance, IdleDisturbance) { instance.idle_group = 0; } // Proxies are never idle-bound.
        void note_idle_unposed(Pending&, IdleDisturbance) {}
        void clear_occlusion_silhouette(sim::EntityId entity) { silhouettes_.erase(entity); }
        static void release_instance_skeleton(RenderingServer* server, Instance& instance) {
            if (server && instance.skeleton.is_valid()) server->free_rid(instance.skeleton);
            instance.skeleton = {};
        }
        InstanceMap::iterator remove_instance(RenderingServer*, InstanceMap::iterator);
        void forget_instance_pose(sim::EntityId entity);
    };
    std::unique_ptr<Impl> impl_{std::make_unique<Impl>()};
    ProxyResult reserve_proxy_instances(std::span<const ProxyInstance>, const std::function<bool()>& = {});
    bool set_proxy_budget(PresentationBudget*);
    ResourceBudgetSnapshot proxy_budget() const;
};

__FUNCTIONS__
} // namespace eawr::presentation::godot_backend

int main() {
    using namespace eawr::presentation;
    using namespace eawr::presentation::godot_backend;
    render_categories::enabled = true;
    auto* server = RenderingServer::get_singleton();
    GodotRenderer renderer;
    renderer.impl_->resources_[1] = {{1000}, true, 3};
    renderer.impl_->resources_[2] = {{1001}, false, 0};
    renderer.impl_->category_roles_[100] = render_categories::Role::effect;
    renderer.impl_->non_casting_.insert(2);
    std::vector<GodotRenderer::ProxyInstance> proxies;
    for (std::uint64_t id = 1; id <= 33; ++id) proxies.push_back({id, 100, 1});
    PayloadBudget budget;
    budget.set_limit(ResourceKind::gpu_proxy, 0, true);
    assert(renderer.set_proxy_budget(&budget));
    auto result = renderer.reserve_proxy_instances(proxies);
    assert(result.outcome == ProxyOutcome::refused_budget && result.bytes > 0 && server->live.empty());
    assert(budget.snapshot(ResourceKind::gpu_proxy).reserved_bytes == 0);
    // A count that overflows Godot's 12-float stride never reaches the server.
    budget.set_limit(ResourceKind::gpu_proxy, std::numeric_limits<std::size_t>::max(), true);
    renderer.impl_->resources_[1].bone_count = std::numeric_limits<std::int32_t>::max() / 12U + 1U;
    result = renderer.reserve_proxy_instances(proxies);
    assert(result.outcome == ProxyOutcome::allocation_failed && server->live.empty());
    assert(budget.snapshot(ResourceKind::gpu_proxy).reserved_bytes == 0);
    renderer.impl_->resources_[1].bone_count = 3;
    budget.set_limit(ResourceKind::gpu_proxy, 1024 * 1024, true);
    // Refuse after a real instance and skeleton have already been created.
    int attempts = 0;
    renderer.impl_->tread_offsets_[proxies.front().entity] = 1;
    result = renderer.reserve_proxy_instances(proxies, [&] { return ++attempts < 3; });
    assert(renderer.impl_->tread_offsets_.empty());
    assert(result.outcome == ProxyOutcome::allocation_failed && server->live.empty());
    assert(renderer.impl_->instances_.empty() && renderer.impl_->skin_poses_.empty());
    assert(renderer.impl_->light_scales_.empty() && renderer.impl_->colorizations_.empty() && renderer.impl_->holograms_.empty() && renderer.impl_->opacities_.empty() && renderer.impl_->distance_fades_.empty() && renderer.impl_->silhouettes_.empty());
    assert(renderer.impl_->sort_places_.empty() && renderer.impl_->object_spheres_.empty() && renderer.impl_->mirrored_entities_.empty());
    assert(budget.snapshot(ResourceKind::gpu_proxy).reserved_bytes == 0);
    // A backend RID failure (separate from budget pressure) rolls back too.
    server->fail_on = server->serial + 4; // second proxy's skeleton
    result = renderer.reserve_proxy_instances(proxies);
    assert(result.outcome == ProxyOutcome::allocation_failed && result.reason == "proxy_skeleton_allocation");
    assert(server->live.empty() && budget.snapshot(ResourceKind::gpu_proxy).reserved_bytes == 0);
    server->fail_on = 0;
    result = renderer.reserve_proxy_instances(proxies);
    assert(result.outcome == ProxyOutcome::reserved && renderer.impl_->instances_.size() == 33);
    assert(server->live.size() == 66 && renderer.impl_->resources_.size() == 2);
    assert(renderer.impl_->instances_.at(1).reserved_proxy);
    assert(renderer.impl_->instances_.at(1).category_role == render_categories::Role::effect);
    assert(renderer.impl_->instances_.at(1).category_casts);
    assert(renderer.proxy_budget().probe_available && renderer.proxy_budget().reserved_bytes == result.bytes);
    assert(!renderer.set_proxy_budget(nullptr));
    const auto held = server->live;
    const auto retained_bytes = result.bytes;
    const auto duplicate = renderer.reserve_proxy_instances(proxies);
    assert(duplicate.outcome == ProxyOutcome::invalid_recipe && server->live == held);
    std::vector<GodotRenderer::ProxyInstance> another{{50, 100, 2}, {51, 100, 2}};
    budget.set_limit(ResourceKind::gpu_proxy, retained_bytes, true);
    result = renderer.reserve_proxy_instances(another);
    assert(result.outcome == ProxyOutcome::refused_budget && server->live == held);
    budget.set_limit(ResourceKind::gpu_proxy, 1024 * 1024, true);
    server->fail_on = server->serial + 2;
    result = renderer.reserve_proxy_instances(another);
    assert(result.outcome == ProxyOutcome::allocation_failed && server->live == held);
    assert(renderer.proxy_budget().reserved_bytes == retained_bytes);
    server->fail_on = 0;
    result = renderer.reserve_proxy_instances(another);
    assert(result.outcome == ProxyOutcome::reserved && server->live.size() == 68);
    assert(renderer.impl_->instances_.at(50).category_role == render_categories::Role::effect);
    assert(!renderer.impl_->instances_.at(50).category_casts);
    assert(!renderer.impl_->instances_.at(50).created_casts && renderer.impl_->instances_.at(1).created_casts);
    // Residency eviction and asset unload both call the production removal
    // funnel directly, bypassing forget_instance_pose. Repeated regrowth must
    // not accumulate a stale charge or silently retain a charged entity.
    const auto instance_owner = static_cast<std::size_t>(render_churn::Owner::instance);
    const auto skeleton_owner = static_cast<std::size_t>(render_churn::Owner::skeleton);
    const auto freed_instances = render_churn::total[instance_owner].freed;
    const auto freed_skeletons = render_churn::total[skeleton_owner].freed;
    for (int cycle = 0; cycle < 2; ++cycle) {
        while (!renderer.impl_->instances_.empty())
            renderer.impl_->remove_instance(server, renderer.impl_->instances_.begin());
        assert(renderer.impl_->proxy_.charges.empty());
        assert(renderer.proxy_budget().reserved_bytes == 0 && server->live.empty());
        result = renderer.reserve_proxy_instances(proxies);
        assert(result.outcome == ProxyOutcome::reserved);
        result = renderer.reserve_proxy_instances(another);
        assert(result.outcome == ProxyOutcome::reserved && server->live.size() == 68);
    }
    assert(render_churn::total[instance_owner].freed - freed_instances == std::uint64_t{70});
    assert(render_churn::total[skeleton_owner].freed - freed_skeletons == std::uint64_t{66});
    for (const auto& proxy : proxies) renderer.impl_->forget_instance_pose(proxy.entity);
    for (const auto& proxy : another) renderer.impl_->forget_instance_pose(proxy.entity);
    assert(server->live.empty() && renderer.proxy_budget().reserved_bytes == 0);
    // Same geometry as a projectile, a launch/clone and incompatible projectile
    // recipes. Every one retains the same conservative reservation charge.
    auto& impl = *renderer.impl_;
    for (std::uint64_t id = 3; id <= 6; ++id) {
        impl.resources_[id] = impl.resources_.at(1);
        impl.resources_[id].rigid_bone = 1;
    }
    impl.resources_[4].billboard_modes = {1};
    impl.resources_[5].rigid_bone = 3; // out of range
    impl.translated.insert(6);
    impl.resources_[7] = impl.resources_.at(3);
    impl.translated.insert(7);
    assert(impl.skeleton_free_piece(3, impl.resources_.at(3)) && !impl.skeleton_free_piece(6, impl.resources_.at(6))
        && !impl.skeleton_free_piece(7, impl.resources_.at(7)));
    impl.bone_placed.insert(7);
    assert(impl.skeleton_free_piece(7, impl.resources_.at(7)));
    auto& source = impl.skin_poses_[100];
    source.asset_id = 3;
    source.palette.resize(3);
    source.palette[1].values[3] = 1e-12F; // bind/inverse-bind roundoff survives the fast path
    for (const int id : {101, 102, 103, 104}) impl.skin_poses_[id] = source;
    impl.skin_poses_[101].palette[1].values[0] = -1.0F; // mirrored
    impl.skin_poses_[102].palette[1].values[5] = 0.0F;  // collapsed
    impl.skin_poses_[103].palette[1].values[3] = 7.0F;  // displaced
    impl.skin_poses_[104].palette.resize(1);             // malformed
    const std::vector<GodotRenderer::ProxyInstance> mixed{
        {71,100,3,true}, {72,100,3,false}, {73,100,4,true},
        {74,100,5,true}, {75,100,6,true}, {76,100,1,true},
        {77,101,3,true}, {78,102,3,true}, {79,103,3,true}, {80,104,3,true}};
    const auto charge = retained_bytes / proxies.size();
    budget.set_limit(ResourceKind::gpu_proxy, charge * mixed.size() - 1, true);
    result = renderer.reserve_proxy_instances(mixed);
    assert(result.outcome == ProxyOutcome::refused_budget && server->live.empty());
    budget.set_limit(ResourceKind::gpu_proxy, charge * mixed.size(), true);
    server->fail_on = server->serial + 3; // The following non-projectile's skeleton.
    result = renderer.reserve_proxy_instances(mixed);
    assert(result.outcome == ProxyOutcome::allocation_failed && result.reason == "proxy_skeleton_allocation");
    assert(impl.instances_.empty() && server->live.empty() && renderer.proxy_budget().reserved_bytes == 0);
    server->fail_on = 0;
    result = renderer.reserve_proxy_instances(mixed);
    assert(result.outcome == ProxyOutcome::reserved && result.bytes == charge * mixed.size());
    assert(server->live.size() == 19 && server->bones.size() == 9);
    // set_camera re-aims only noted billboard candidates: the billboard proxy is one, the rest are not.
    assert(impl.billboard_candidates_ == std::unordered_set<eawr::sim::EntityId>{73});
    const auto& rigid = impl.instances_.at(71);
    assert(rigid.rigid_bone == 1 && !rigid.skeleton.is_valid() && rigid.bone_transform.values[3] == 1e-12F);
    for (const auto& copy : mixed) {
        const auto& instance = impl.instances_.at(copy.entity);
        if (copy.entity != 71) assert(instance.rigid_bone < 0 && instance.skeleton.is_valid());
        assert(instance.reserved_proxy && !instance.visible && impl.proxy_.charges.at(copy.entity) == charge);
        impl.forget_instance_pose(copy.entity);
    }
    assert(server->live.empty() && server->bones.empty() && renderer.proxy_budget().reserved_bytes == 0);
    assert(renderer.set_proxy_budget(nullptr) && !renderer.proxy_budget().probe_available);
}
