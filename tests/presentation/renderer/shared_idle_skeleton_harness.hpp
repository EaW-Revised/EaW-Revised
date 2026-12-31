// Execute the renderer's real bind and skeleton lifetime code with an in-memory RenderingServer.
#include <algorithm>
#include <array>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include "instance_lookup.hpp"
#include "bone_placement.hpp"
#include "fade_order.hpp"
#include <set>
#include <vector>
#include "eawr/presentation/skin_pose.hpp"
using namespace eawr::presentation;
namespace detail = eawr::presentation::godot_backend::detail;
namespace sim { using EntityId = std::uint64_t; using AssetId = std::uint64_t; }
struct RID { int id{}; bool is_valid() const { return id != 0; } friend bool operator==(RID, RID) = default; };
struct Transform3D {
    animation::Matrix value{};
    Transform3D() { value[0] = value[5] = value[10] = value[15] = 1; }
    explicit Transform3D(const animation::Matrix& m) : value(m) {}
    friend bool operator==(const Transform3D&, const Transform3D&) = default;
    // Stand-in for the engine product: the test only needs it to differ per operand (value[12] = x translation sum).
    friend Transform3D operator*(const Transform3D& a, const Transform3D& b) {
        Transform3D r; r.value[12] = a.value[12] + b.value[12]; return r;
    }
    friend bool operator==(const Transform3D& a, const animation::Matrix& b) { return a.value == b; }
};
bool operator==(const std::vector<Transform3D>& a, const std::vector<animation::Matrix>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
        [](const auto& x, const auto& y) { return x == y; });
}
Transform3D transform_from(const animation::Matrix& m) { return Transform3D(m); }
struct RenderingServer {
    std::map<int, std::vector<Transform3D>> skeletons;
    std::map<int, int> attached;
    std::map<int, bool> visibility;
    std::map<int, Transform3D> transforms;
    std::map<int, int> transform_writes;
    int next{100};
    static RenderingServer* get_singleton() { static RenderingServer s; return &s; }
    bool refuse_skeleton{};
    RID skeleton_create() { if (refuse_skeleton) return {}; RID r{++next}; skeletons[r.id] = {}; return r; }
    void skeleton_allocate_data(RID r, int n, bool) { skeletons.at(r.id).resize(n); }
    void skeleton_bone_set_transform(RID r, int n, const Transform3D& m) { skeletons.at(r.id).at(n) = m; }
    void instance_attach_skeleton(RID i, RID r) { attached[i.id] = r.id; }
    std::map<int, int> bases;
    void instance_set_base(RID i, RID mesh) { bases[i.id] = mesh.id; }
    void instance_geometry_set_material_override(RID, RID) {} // no object fades in this fixture
    void instance_set_visible(RID i, bool visible) { visibility[i.id] = visible; }
    void instance_set_transform(RID i, const Transform3D& t) { transforms[i.id] = t; ++transform_writes[i.id]; }
    void free_rid(RID r) {
        const auto erased = skeletons.erase(r.id);
        if (!erased) { const auto removed = attached.erase(r.id); assert(removed == 1); }
    }
};
namespace core { template<class T> struct Result; template<> struct Result<void> {
    bool ok; explicit operator bool() const { return ok; } static Result success() { return {true}; }
}; }
namespace diagnostic_codes { constexpr int invalid_skin_pose = 1; }
core::Result<void> failure(int, const char*) { return {false}; }
namespace hull_batching { inline bool enabled = __BATCHING__; }
enum class ResourceKind { gpu_proxy };
namespace render_churn {
enum class Event { freed };
inline int owner(int, bool = false) { return 0; }
inline void record(int, Event) {}
}
namespace render_categories {
struct Owner { int categories{}; }; inline bool fighter_experiment() { return false; }
inline std::string ablation{"off"}; inline bool enabled = true; inline bool engine_visible(int, bool requested) { return requested; }
inline bool engine_casts(bool requested) { return requested; }
inline bool authored_fighter(int) { return false; } inline void begin_fighter_frame(std::uint64_t) {}
struct Work { double binding_cpu_ms{}; int bindings{}; }; inline Work fighter_work;
}
struct Engine { static Engine* get_singleton() { static Engine e; return &e; } std::uint64_t get_process_frames() { return 0; } };
namespace godot { using ::Engine; }
enum class IdleDisturbance : std::uint8_t { missing_instance, bind_failed, asset_mismatch, billboard, other_bind, cleared, copied, removed, replaced };
struct GodotRenderer { struct Impl {
    struct SharedIdleSkeleton { RID rid; std::uint64_t group{}; std::vector<animation::Matrix> palette;
        std::vector<std::uint8_t> valid_bones; ~SharedIdleSkeleton(); };
    struct SharedIdlePlan { std::size_t surfaces{}; std::vector<std::uint8_t> used; };
    struct SharedIdleBatchEntry {
        std::shared_ptr<SharedIdleSkeleton> skeleton;
        const SkinPosePalette<Transform3D>* prev_prepared{};
        std::vector<std::uint8_t> diff;
    };
    SharedIdlePlan& shared_idle_plan_slot(const std::uint64_t group) { return shared_idle_plans_[group]; }
    const SharedIdlePlan* find_shared_idle_plan(const std::uint64_t group) const noexcept {
        const auto found = shared_idle_plans_.find(group);
        return found == shared_idle_plans_.end() ? nullptr : &found->second;
    }
    struct TranslatedValues { Transform3D bone; };
    struct Instance { sim::AssetId asset_id{}; RID rid, skeleton; std::shared_ptr<SharedIdleSkeleton> shared_idle_skeleton; bool reserved_proxy{}, visible{true};
        bool applied_visible{true}, band_hidden{}, group_hidden{}, part_hidden{}, batch_hidden{}, faded_out{}, shadow_only{}; int category_role{}; std::uint64_t idle_group{};
        Transform3D object_transform; std::uint32_t batch_group{}; std::int32_t rigid_bone{-1}; Transform3D bone_transform; std::optional<Transform3D> light_turn; bool light_far{}; int placement{};
        RID second_material; float opacity{1.0F}; std::shared_ptr<TranslatedValues> translated_values; bool translated_groupable{}, translation_failed{}; };
    struct { void activate(int) {} void erase(int) {} } presence_; // No submissions in this lifetime fixture.
    static Transform3D world_transform(const Instance& instance) noexcept {
        return instance.rigid_bone >= 0 ? instance.object_transform * instance.bone_transform : instance.object_transform;
    }
    struct Resource { std::vector<int> billboard_modes; std::vector<std::uint8_t> skin_used_bones;
        bool skinned{true}; std::size_t bone_count{2}; std::int32_t rigid_bone{-1}; RID mesh{}; };
    struct PendingPose { sim::AssetId asset_id{}; std::vector<animation::Matrix> palette;
        std::shared_ptr<const SkinPosePalette<Transform3D>> prepared; std::uint64_t idle_group{};
        const auto& active_palette() const { return prepared ? prepared->palette : palette; } };
    using InstanceMap = std::map<sim::EntityId, Instance>;
    InstanceMap instances_;
    eawr::presentation::godot_backend::detail::InstanceLookup<InstanceMap, 4> instance_lookup_;
    eawr::presentation::godot_backend::detail::IdleInstanceMisses<4> idle_misses_;
    struct Budget { void release(ResourceKind, std::size_t) {} };
    struct Proxy { std::map<sim::EntityId, std::size_t> charges; Budget* budget{}; } proxy_;
    std::map<sim::AssetId, Resource> resources_;
    eawr::presentation::godot_backend::detail::InstanceLookup<std::map<sim::AssetId, Resource>, 4> skin_resource_lookup_;
    std::map<sim::EntityId, PendingPose> skin_poses_;
    std::map<sim::EntityId, render_categories::Owner> diagnostic_owners_;
    std::unordered_map<std::uint64_t, SharedIdlePlan> shared_idle_plans_;
    std::unordered_map<const SkinPosePalette<Transform3D>*, SharedIdleBatchEntry> shared_idle_batch_;
    std::vector<std::uint8_t> skin_changes_;
    SkinPoseWork skin_work_{}; SkinWriteCensus skin_census_{}; bool skin_profile_{}, skin_batch_active_{true};
    void prepare_shared_idle_surface(std::uint64_t, sim::EntityId, sim::AssetId);
    static void release_instance_skeleton(RenderingServer*, Instance&);
    static void retire_replaced_skeleton(RenderingServer&, Instance&);
    static bool detach_shared_idle(RenderingServer&, Instance&);
    void give_skeleton(RenderingServer&, Instance&, const std::vector<animation::Matrix>&);
    std::set<sim::AssetId> translated;
    bool batch_translated_asset(sim::AssetId asset) const { return translated.contains(asset); }
    bool translation_{true};
    std::uint64_t translated_frame_{}; // the last submission was in this frame, so no other one follows a pose
    void follow_pose(sim::EntityId, const Resource&);
    // The world matrix that an effect without the engine's own gets from us, as the submission or a pose wrote it last.
    std::map<sim::EntityId, Transform3D> registers;
    void update_translation(RenderingServer&, sim::EntityId entity, Instance& instance, const Resource&) {
        if (!batch_translated_asset(instance.asset_id)) return;
        if (!instance.translated_values) instance.translated_values = std::make_shared<TranslatedValues>();
        instance.translated_values->bone = instance.bone_transform;
        registers[entity] = world_transform(instance);
    }
    core::Result<void> bind_skin_pose(sim::EntityId, sim::AssetId, const Resource&, std::shared_ptr<const SkinPosePalette<Transform3D>>, std::uint64_t);
    core::Result<void> bind_skin_pose_body(sim::EntityId, sim::AssetId, const Resource&, std::shared_ptr<const SkinPosePalette<Transform3D>>, std::uint64_t, bool&);
    std::vector<std::uint64_t> idle_disturbed_;
    std::array<std::uint64_t, 9> idle_reasons_{};
    void note_idle_unbound(Instance& instance, const IdleDisturbance reason) {
        if (!instance.idle_group) return;
        idle_disturbed_.push_back(instance.idle_group);
        ++idle_reasons_[static_cast<std::size_t>(reason)];
        instance.idle_group = 0;
    }
    void note_idle_unposed(PendingPose& pose, const IdleDisturbance reason) {
        if (!pose.idle_group) return;
        idle_disturbed_.push_back(pose.idle_group);
        ++idle_reasons_[static_cast<std::size_t>(reason)];
        pose.idle_group = 0;
    }
    void note_idle_missed(const std::uint64_t group, const IdleDisturbance reason) {
        idle_disturbed_.push_back(group);
        ++idle_reasons_[static_cast<std::size_t>(reason)];
    }
    void track_idle_binding(sim::EntityId, sim::AssetId, const Resource&, std::uint64_t, bool);
    bool apply_skin_pose(RenderingServer&, Instance&, const PendingPose&,
        std::span<const std::uint8_t> = {}, SkinPoseWork* = nullptr, SkinWriteCensus* = nullptr, std::size_t = 1);
    void bind_instance_skin(RenderingServer&, Instance&, const Resource&, const PendingPose*, SkinWriteCensus* = nullptr, bool = false);
    void clear_skin_pose(sim::EntityId);
    void set_instance_visible(sim::EntityId, bool);
    void note_billboard_candidate(sim::EntityId, sim::AssetId) {}
    void note_bounds(Instance&, const Resource&) {}
    void note_sort_place(RenderingServer&, sim::EntityId, Instance&, const Resource&) const {}
    void apply_unit_opacity(RenderingServer&, sim::EntityId, Instance&) {}
    void apply_occlusion_silhouette(RenderingServer&, sim::EntityId, const Instance&) const {} // no unit has one here
    bool skeleton_free_piece(sim::AssetId, const Resource& resource) const { return resource.skinned && resource.rigid_bone >= 0; }
    struct Source { sim::EntityId entity_id{}; sim::AssetId asset_id{}; };
    // The submission's branch for an entity whose asset changed, taken from the renderer source.
    void replace_asset(RenderingServer* rendering, const Source source) {
        const auto instance = instances_.find(source.entity_id);
        const Resource* resource = &resources_.at(source.asset_id);
__REPLACE__
    }
__VISIBILITY__
    detail::FadingObjects fading_objects_;
    void fading_part_returned(sim::EntityId);
    void follow_fading_objects() {} // the engine's own signal before a picture
    void refresh_billboards(RenderingServer&, sim::EntityId, Instance&, const Resource&) {}
    std::map<sim::EntityId, int> marks;
    void batch_mark(sim::EntityId entity) { ++marks[entity]; }
    // Parking out of view is covered by population_index_contracts; here every place is sent.
    struct { void forget(Instance&) {} } parked_;
    void forget_caster(Instance&) {} // no shadow mesh here is left out for its distance
    void send_place(RenderingServer& rendering, Instance& instance) { rendering.instance_set_transform(instance.rid, world_transform(instance)); }
    std::map<int, int> slot_writes;
    void batch_write_transform(sim::EntityId, const Instance& instance) { ++slot_writes[instance.rid.id]; }
    // Records what is still alive when a removal tells batching to forget the piece: the order matters.
    struct Forgot { sim::EntityId entity; bool rid_live, skeleton_live; };
    std::vector<Forgot> forgot;
    void batch_forget(RenderingServer* rendering, sim::EntityId entity, Instance& instance) {
        forgot.push_back({entity, rendering && rendering->attached.contains(instance.rid.id),
            rendering && rendering->skeletons.contains(instance.skeleton.id)});
    }
    InstanceMap::iterator remove_instance(RenderingServer*, InstanceMap::iterator);
}; };
__FUNCTIONS__
int main() {
    auto& s = *RenderingServer::get_singleton(); GodotRenderer::Impl r;
    r.resources_[1] = {{}, {1, 1}};
    for (int id = 1; id <= 3; ++id) {
        auto skeleton = s.skeleton_create(); s.skeleton_allocate_data(skeleton, 2, false);
        r.instances_[id] = {1, RID{id}, skeleton, {}}; s.instance_attach_skeleton(RID{id}, skeleton);
    }
    auto make = [](float a, float b) { auto p = std::make_shared<SkinPosePalette<Transform3D>>();
        p->palette.resize(2); p->palette[0].fill(a); p->palette[1].fill(b); return p; };
    auto x = make(1, 2); auto y = make(3, 4);
    std::uint64_t shared_idle_group = 1;
    auto begin = [&] { r.idle_misses_.clear(); r.shared_idle_plans_.clear(); r.shared_idle_batch_.clear(); };
    auto plan = [&](int id) { r.prepare_shared_idle_surface(1, id, 1); };
    auto attached = [&](int id) {
        const auto& instance = r.instances_.at(id);
        assert(instance.skeleton.is_valid());
        assert(s.attached.at(instance.rid.id) == instance.skeleton.id);
    };
    auto bind_asset = [&](int id, int asset, auto p) {
        const auto result = r.bind_skin_pose(id, asset, r.resources_.at(asset), p, shared_idle_group);
        assert(result);
        attached(id);
    };
    auto bind = [&](int id, auto p) { bind_asset(id, 1, p); };
    begin(); plan(1); plan(2); plan(3); bind(1, x); bind(2, x); bind(3, x);
    // Hull batching composes with sharing. A fresh pose is a change for batching; an equal
    // palette in a new object is not; a changed palette is. Batching off never marks.
    assert(r.marks.size() == (hull_batching::enabled ? 3U : 0U));
    if (hull_batching::enabled) for (int id = 1; id <= 3; ++id) assert(r.marks.at(id) == 1);
    auto same = make(1, 2);
    begin(); plan(1); plan(2); plan(3); bind(1, same); bind(2, same); bind(3, same);
    if (hull_batching::enabled) for (int id = 1; id <= 3; ++id) assert(r.marks.at(id) == 1);
    // One still-attached surface misses the next update. The other updates the shared skeleton.
    begin(); plan(1); plan(3); bind(1, y); bind(3, y);
    if (hull_batching::enabled) { assert(r.marks.at(1) == 2 && r.marks.at(3) == 2 && r.marks.at(2) == 1); }
    assert(r.instances_.at(1).skeleton == r.instances_.at(3).skeleton);
    // Bind the absent surface independently to the same palette it last retained.
    const auto old_group = r.instances_.at(1).skeleton;
    shared_idle_group = 0; bind(2, x);
    assert(s.attached.at(2) != old_group.id);
    attached(1); attached(3);
    assert(s.skeletons.at(r.instances_.at(2).skeleton.id) == x->palette);
    assert(s.skeletons.at(r.instances_.at(1).skeleton.id) == y->palette);

    // Different surfaces use disjoint bones. Both must get their exact matrices
    // when their usage union changes, including a newly used unchanged bone.
    r.resources_[2] = {{}, {0, 1}};
    r.resources_[1].skin_used_bones = {1, 0};
    r.instances_.at(2).asset_id = 2;
    shared_idle_group = 1; begin(); plan(1); r.prepare_shared_idle_surface(1, 2, 2);
    bind(1, x); bind_asset(2, 2, x);
    auto shared = r.instances_.at(1).skeleton;
    assert(shared == r.instances_.at(2).skeleton);
    assert(s.attached.at(1) == shared.id && s.attached.at(2) == shared.id);
    assert(s.skeletons.at(shared.id) == x->palette);
    // Hidden then visible is represented by a collapsed and restored matrix.
    auto hidden = make(1, 2); std::fill_n(hidden->palette[1].begin(), 12, 0.0F);
    // Only bone 1 moves. Surface 1 uses bone 0 alone: it must not be marked for batching. Surface 2 uses bone 1.
    const int marks_unused = hull_batching::enabled ? r.marks.at(1) : 0, marks_used = hull_batching::enabled ? r.marks.at(2) : 0;
    begin(); plan(1); r.prepare_shared_idle_surface(1, 2, 2);
    bind(1, hidden); bind_asset(2, 2, hidden);
    assert(s.skeletons.at(shared.id) == hidden->palette);
    if (hull_batching::enabled) assert(r.marks.at(1) == marks_unused && r.marks.at(2) == marks_used + 1);
    begin(); plan(1); r.prepare_shared_idle_surface(1, 2, 2);
    bind(1, x); bind_asset(2, 2, x);
    assert(s.skeletons.at(shared.id) == x->palette);
    if (hull_batching::enabled) assert(r.marks.at(1) == marks_unused && r.marks.at(2) == marks_used + 2);
    // Hiding a surface does not stop its shared pose from updating; showing it
    // again must expose the current bone output, not its last visible pose.
    r.set_instance_visible(2, false);
    assert(!s.visibility.at(2));
    begin(); plan(1); r.prepare_shared_idle_surface(1, 2, 2);
    bind(1, y); bind_asset(2, 2, y);
    r.set_instance_visible(2, true);
    assert(s.visibility.at(2));
    assert(s.skeletons.at(r.instances_.at(2).skeleton.id) == y->palette);
    begin(); plan(1); r.prepare_shared_idle_surface(1, 2, 2);
    bind(1, x); bind_asset(2, 2, x);

    // The replacement funnel releases one reference without freeing the other, and lets go of it first.
    r.retire_replaced_skeleton(s, r.instances_.at(2));
    assert(!r.instances_.at(2).skeleton.is_valid());
    assert(s.attached.at(2) == 0);
    attached(1);
    assert(s.skeletons.at(shared.id) == x->palette);
    // The replacement constructor must restore the retained pose even if its
    // bytes have not changed since the last update.
    r.bind_instance_skin(s, r.instances_.at(2), r.resources_.at(2), &r.skin_poses_.at(2));
    attached(2);
    auto replacement = r.instances_.at(2).skeleton;
    assert(s.skeletons.at(replacement.id) == x->palette);
    shared_idle_group = 0; r.resources_[2].skin_used_bones = {1, 1};
    auto replacement_pose = make(7, 8);
    bind_asset(2, 2, replacement_pose);
    assert(s.skeletons.at(replacement.id) == replacement_pose->palette);
    assert(s.skeletons.at(shared.id) == x->palette);

    // A live turret or clip writes a separate pose after the shared idle pose.
    shared_idle_group = 1; begin(); plan(1); r.prepare_shared_idle_surface(1, 2, 2);
    bind(1, x); bind_asset(2, 2, x);
    assert(r.instances_.at(1).skeleton == r.instances_.at(2).skeleton);
    auto independent = make(11, 12);
    auto& pending = r.skin_poses_.at(2);
    pending.palette = independent->palette; pending.prepared.reset();
    skin_palette_changes(x->palette, independent->palette, r.skin_changes_, false);
    shared_idle_group = 0;
    bind_asset(2, 2, nullptr);
    assert(r.instances_.at(1).skeleton != r.instances_.at(2).skeleton);
    attached(1); attached(2);
    assert(s.attached.at(1) != s.attached.at(2));
    assert(s.skeletons.at(r.instances_.at(1).skeleton.id) == x->palette);
    assert(s.skeletons.at(r.instances_.at(2).skeleton.id) == independent->palette);
    // Rejoin, then clear only this instance and preserve its sibling's pose.
    shared_idle_group = 1; begin(); plan(1); r.prepare_shared_idle_surface(1, 2, 2);
    bind(1, x); bind_asset(2, 2, x);
    const auto before_clear = r.instances_.at(1).skeleton;
    s.refuse_skeleton = true;
    r.clear_skin_pose(2);
    assert(s.attached.at(2) == before_clear.id && r.skin_poses_.at(2).prepared == x);
    assert(s.skeletons.at(before_clear.id) == x->palette);
    s.refuse_skeleton = false;
    r.clear_skin_pose(2);
    attached(1); attached(2);
    assert(s.attached.at(2) != before_clear.id);
    assert(!r.skin_poses_.contains(2));
    assert(s.skeletons.at(r.instances_.at(2).skeleton.id) == std::vector<Transform3D>(2));
    assert(s.skeletons.at(r.instances_.at(1).skeleton.id) == x->palette);

    // A newly introduced hardpoint uses a bone absent from the old union;
    // the pose itself has not changed, but that bone must still be uploaded.
    r.resources_[3] = {{}, {1, 0}}; r.resources_[4] = {{}, {1, 0}};
    for (int id = 4; id <= 5; ++id) {
        auto skel = s.skeleton_create(); s.skeleton_allocate_data(skel, 2, false);
        r.instances_[id] = {static_cast<sim::AssetId>(id - 1), RID{id}, skel, {}};
        s.instance_attach_skeleton(RID{id}, skel);
    }
    auto newly_used = make(1, 0); // equals the group's default cached bytes for bone 1
    shared_idle_group = 2; begin(); r.prepare_shared_idle_surface(2, 4, 3);
    r.prepare_shared_idle_surface(2, 5, 4);
    bind_asset(4, 3, newly_used);
    bind_asset(5, 4, newly_used);
    auto union_skeleton = r.instances_.at(4).skeleton;
    assert(s.skeletons.at(union_skeleton.id)[1] != newly_used->palette[1]);
    r.resources_[4].skin_used_bones = {0, 1};
    begin(); r.prepare_shared_idle_surface(2, 4, 3); r.prepare_shared_idle_surface(2, 5, 4);
    bind_asset(4, 3, newly_used);
    bind_asset(5, 4, newly_used);
    assert(s.skeletons.at(union_skeleton.id) == newly_used->palette);
    // The batch owns a temporary reference. Drop it before retiring members.
    begin();
    r.remove_instance(&s, r.instances_.find(4));
    // Batching forgets the piece while its instance and the shared skeleton still exist, then both are released.
    assert(r.forgot.size() == 1 && r.forgot[0].entity == 4 && r.forgot[0].rid_live && r.forgot[0].skeleton_live);
    assert(!s.attached.contains(4));
    assert(s.skeletons.contains(union_skeleton.id));
    attached(5);
    assert(r.detach_shared_idle(s, r.instances_.at(5)));
    assert(!r.instances_.at(5).shared_idle_skeleton && r.instances_.at(5).skeleton == union_skeleton);
    r.remove_instance(&s, r.instances_.find(5));
    assert(r.forgot.size() == 2 && r.forgot[1].entity == 5 && r.forgot[1].rid_live && r.forgot[1].skeleton_live);
    assert(!s.attached.contains(5));
    assert(!s.skeletons.contains(union_skeleton.id));

    // PF idle skin: the renderer reports a placement as soon as one of its instances stops holding its idle palette.
    r.resources_[5] = {{}, {1, 1}};
    for (int id = 10; id <= 12; ++id) {
        auto skel = s.skeleton_create(); s.skeleton_allocate_data(skel, 2, false);
        r.instances_[id] = {5, RID{id}, skel, {}}; s.instance_attach_skeleton(RID{id}, skel);
    }
    // Distinct placements reported since the last call (one cause can report an instance and its retained pose).
    const auto reported = [&] { auto list = r.idle_disturbed_; r.idle_disturbed_.clear();
        std::sort(list.begin(), list.end()); list.erase(std::unique(list.begin(), list.end()), list.end()); return list; };
    const std::vector<std::uint64_t> seven{7};
    r.idle_disturbed_.clear();
    shared_idle_group = 7; begin();
    for (int id = 10; id <= 12; ++id) r.prepare_shared_idle_surface(7, id, 5);
    for (int id = 10; id <= 12; ++id) { bind_asset(id, 5, x); assert(r.instances_.at(id).idle_group == 7); }
    assert(reported().empty());
    // A live pose written over one instance reports the placement once, then stays quiet.
    shared_idle_group = 0; bind_asset(11, 5, y);
    assert(r.instances_.at(11).idle_group == 0 && reported() == seven);
    bind_asset(11, 5, x); assert(reported().empty());
    // Clearing a pose, retiring an instance and an idle bind that lands nowhere all report.
    r.clear_skin_pose(12); assert(r.instances_.at(12).idle_group == 0 && reported() == seven);
    // Retiring an instance reports nothing: its retained pose still is the placement's palette.
    r.remove_instance(&s, r.instances_.find(10)); assert(reported().empty());
    assert(r.skin_poses_.at(10).idle_group == 7);
    shared_idle_group = 7;
    // An idle bind to an entity without an instance keeps the pose and reports nothing; the instance built
    // from that pose later starts out holding the placement's palette.
    begin(); r.prepare_shared_idle_surface(7, 99, 5);
    const auto missing = r.bind_skin_pose(99, 5, r.resources_.at(5), x, 7);
    assert(missing && reported().empty() && r.skin_poses_.at(99).idle_group == 7);
    r.instances_[99] = {5, RID{99}, RID{}, {}};
    r.bind_instance_skin(s, r.instances_.at(99), r.resources_.at(5), &r.skin_poses_.at(99));
    assert(r.instances_.at(99).idle_group == 7 && s.skeletons.at(r.instances_.at(99).skeleton.id) == x->palette);
    // An instance can appear after preflight. It must get the pose, even when
    // a removal just before insertion left the instance count unchanged.
    begin(); r.prepare_shared_idle_surface(7, 95, 5);
    r.instances_[95] = {5, RID{95}, RID{}, {}};
    r.bind_instance_skin(s, r.instances_.at(95), r.resources_.at(5), nullptr);
    bind_asset(95, 5, x);
    assert(r.instances_.at(95).idle_group == 7 && s.skeletons.at(r.instances_.at(95).skeleton.id) == x->palette);
    begin(); r.prepare_shared_idle_surface(7, 94, 5);
    r.remove_instance(&s, r.instances_.find(95));
    r.instances_[94] = {5, RID{94}, RID{}, {}};
    r.bind_instance_skin(s, r.instances_.at(94), r.resources_.at(5), nullptr);
    bind_asset(94, 5, y);
    assert(r.instances_.at(94).idle_group == 7 && s.skeletons.at(r.instances_.at(94).skeleton.id) == y->palette);
    assert(reported().empty());
    // Entities that never get an instance take the short path: the pose is retained and marked, nothing is applied.
    const auto instances_before = r.instances_.size();
    assert(r.bind_skin_pose(97, 5, r.resources_.at(5), x, 7) && r.skin_poses_.at(97).idle_group == 7);
    assert(r.bind_skin_pose(97, 5, r.resources_.at(5), y, 7) && r.skin_poses_.at(97).prepared == y);
    assert(reported().empty() && r.instances_.size() == instances_before);
    assert(r.bind_skin_pose(97, 5, r.resources_.at(5), x, 0) && r.skin_poses_.at(97).idle_group == 0 && reported() == seven);
    // A billboard surface without an instance is not short-pathed or marked: it is reported like one with an
    // instance, and the instance built later does not count as holding the palette either.
    r.resources_[5].billboard_modes = {1};
    assert(r.bind_skin_pose(96, 5, r.resources_.at(5), x, 7) && r.skin_poses_.at(96).idle_group == 0 && reported() == seven);
    r.instances_[96] = {5, RID{96}, RID{}, {}};
    r.bind_instance_skin(s, r.instances_.at(96), r.resources_.at(5), &r.skin_poses_.at(96));
    assert(r.instances_.at(96).idle_group == 0 && reported().empty());
    r.resources_[5].billboard_modes.clear();
    // A non-idle write clears the pose's and the instance's mark and reports the placement.
    shared_idle_group = 0; bind_asset(99, 5, y);
    assert(r.skin_poses_.at(99).idle_group == 0 && r.instances_.at(99).idle_group == 0 && reported() == seven);
    shared_idle_group = 7;
    // A billboard surface never counts as holding the idle palette, so its placement re-uploads every sample.
    r.resources_[5].billboard_modes = {1};
    begin(); bind_asset(11, 5, x);
    assert(r.instances_.at(11).idle_group == 0 && reported() == seven);
    r.resources_[5].billboard_modes.clear();
    begin(); bind_asset(11, 5, x);
    assert(r.instances_.at(11).idle_group == 7 && reported().empty());
    // Re-binding the same instance under another placement reports the old one.
    shared_idle_group = 8; begin(); bind_asset(11, 5, x);
    assert(r.instances_.at(11).idle_group == 8 && reported() == seven);

    // Direct reference releases also free the group exactly at the last owner.
    const auto group_one = r.instances_.at(1).skeleton;
    r.release_instance_skeleton(&s, r.instances_.at(1));
    assert(s.skeletons.contains(group_one.id));
    attached(3);
    r.release_instance_skeleton(&s, r.instances_.at(3));
    assert(!s.skeletons.contains(group_one.id));

    // Compare the prepared rigid path with the full census path. The unused bone
    // still reaches the retained palette. Signed zero dirties the batch key but
    // is an equal transform and must not write the RID or the batch slot again.
    for (const bool census : {true, false}) {
        GodotRenderer::Impl p;
        p.skin_batch_active_ = false;
        render_categories::enabled = census;
        const int id = census ? 151 : 152;
        auto& resource = p.resources_[50];
        resource.rigid_bone = 1; resource.skin_used_bones = {0, 1};
        auto& instance = p.instances_[id];
        instance.asset_id = 50; instance.rid = RID{id};
        p.bind_instance_skin(s, instance, resource, nullptr, nullptr, true);
        const auto send = [&](const auto& next) {
            assert(p.bind_skin_pose(id, 50, resource, next, 0));
            assert(p.skin_poses_.at(id).prepared == next);
        };
        send(make(3, 5));
        assert(s.transform_writes[id] == 1 && instance.bone_transform == make(3, 5)->palette[1]);
        instance.idle_group = 8; p.skin_poses_.at(id).idle_group = 9;
        send(make(4, 5));
        assert((p.idle_disturbed_ == std::vector<std::uint64_t>{8, 9}));
        assert(instance.idle_group == 0 && p.skin_poses_.at(id).idle_group == 0);
        assert(s.transform_writes[id] == 1 && p.marks[id] == (hull_batching::enabled ? 1 : 0));
        instance.batch_group = 2;
        send(make(4, 0.0F)); send(make(4, -0.0F));
        assert(p.slot_writes[id] == 1 && s.transform_writes[id] == 1);
        assert(p.marks[id] == (hull_batching::enabled ? 3 : 0));
        assert(p.skin_changes_.empty() == !census);
        assert(p.skin_census_.rigid_binds[1] == (census ? 4U : 0U));
        // A missing instance keeps its pose. An instance backed by a real
        // skeleton, even for this same resource, must use the general binder.
        auto retained = make(9, 6);
        assert(p.bind_skin_pose(id + 10, 50, resource, retained, 0));
        auto& replacement = p.instances_[id + 10];
        replacement.asset_id = 50; replacement.rid = RID{id + 10};
        p.bind_instance_skin(s, replacement, resource, &p.skin_poses_.at(id + 10), nullptr, false);
        assert(s.skeletons.at(replacement.skeleton.id)[1] == retained->palette[1]);
        auto fresh = make(11, 12);
        assert(p.bind_skin_pose(id + 10, 50, resource, fresh, 0));
        assert(s.skeletons.at(replacement.skeleton.id)[1] == fresh->palette[1]);
        p.release_instance_skeleton(&s, replacement);
    }
    render_categories::enabled = true;

    // Skeleton-free rigid piece: no skeleton, the one bone moves the instance transform, an unchanged bone
    // writes nothing, a bone elsewhere writes nothing, and clearing the pose returns the bone to rest.
    {
        r.resources_[40] = {{}, {0, 1}}; r.resources_[40].rigid_bone = 1;
        r.instances_[140] = {40, RID{140}, RID{}, {}};
        auto& piece = r.instances_.at(140);
        piece.object_transform.value[12] = 100;
        shared_idle_group = 0;
        const auto skeletons_before = s.skeletons.size();
        r.bind_instance_skin(s, piece, r.resources_.at(40), nullptr, nullptr, true);
        assert(piece.rigid_bone == 1 && !piece.skeleton.is_valid() && s.skeletons.size() == skeletons_before);
        auto writes = [&] { return s.transform_writes[140]; };
        auto m = make(0, 5);  // bone 1 moves
        assert(r.bind_skin_pose(140, 40, r.resources_.at(40), m, 0));
        assert(piece.bone_transform == m->palette[1] && writes() == 1);
        assert(s.transforms.at(140) == GodotRenderer::Impl::world_transform(piece) && !(piece.bone_transform == Transform3D()));
        // Same pose again: no write. A pose that moves only bone 0: no write.
        assert(r.bind_skin_pose(140, 40, r.resources_.at(40), make(0, 5), 0) && writes() == 1);
        assert(r.bind_skin_pose(140, 40, r.resources_.at(40), make(9, 5), 0) && writes() == 1);
        // A moved bone: one write, and the engine instance carries object x bone.
        auto moved = make(0, 6);
        assert(r.bind_skin_pose(140, 40, r.resources_.at(40), moved, 0));
        assert(writes() == 2 && piece.bone_transform == moved->palette[1]);
        assert(s.transforms.at(140) == GodotRenderer::Impl::world_transform(piece));
        // A batched member's hidden engine instance is resynced when it leaves, not on each pose.
        piece.batch_group = 3;
        auto moved_again = make(0, 7);
        assert(r.bind_skin_pose(140, 40, r.resources_.at(40), moved_again, 0));
        assert(writes() == 2 && piece.bone_transform == moved_again->palette[1]);
        piece.batch_group = 0;
        r.clear_skin_pose(140);
        assert(piece.bone_transform == Transform3D() && writes() == 3);
        assert(s.transforms.at(140) == GodotRenderer::Impl::world_transform(piece) && s.skeletons.size() == skeletons_before);
        // T-10: a piece turned towards the light keeps that turn in every pose and without one; a new instance starts without it.
        Transform3D turn; turn.value[12] = 50;
        piece.light_turn = turn;
        assert(r.bind_skin_pose(140, 40, r.resources_.at(40), moved, 0));
        assert(piece.bone_transform == transform_from(moved->palette[1]) * turn && !(piece.bone_transform == moved->palette[1]) && writes() == 4);
        assert(s.transforms.at(140) == GodotRenderer::Impl::world_transform(piece));
        r.clear_skin_pose(140);
        assert(piece.bone_transform == turn && writes() == 5);
        r.bind_instance_skin(s, piece, r.resources_.at(40), nullptr, nullptr, true);
        assert(!piece.light_turn && piece.bone_transform == Transform3D());
        s.transform_writes[140] = 3;
        // A retained pose is applied when the instance is built (replacement funnel).
        assert(r.bind_skin_pose(140, 40, r.resources_.at(40), moved, 0));
        piece.rigid_bone = -1; piece.bone_transform = Transform3D();
        r.bind_instance_skin(s, piece, r.resources_.at(40), &r.skin_poses_.at(140), nullptr, true);
        assert(piece.rigid_bone == 1 && piece.bone_transform == moved->palette[1] && !piece.skeleton.is_valid());
        // Without the switch the same resource gets a skeleton.
        piece.rigid_bone = -1; piece.bone_transform = Transform3D();
        r.bind_instance_skin(s, piece, r.resources_.at(40), &r.skin_poses_.at(140), nullptr, false);
        assert(piece.rigid_bone == -1 && piece.skeleton.is_valid());
    }

    // SAC-38: a translated piece on one bone keeps its place without a skeleton while the bone turns and shifts, and poses
    // its vertices again from the first bone that does anything else. Our own effects never need that.
    for (const bool translated : {true, false}) {
        const int asset = translated ? 42 : 43, id = translated ? 142 : 143;
        r.resources_[asset] = {{}, {0, 1}}; r.resources_[asset].rigid_bone = 1;
        if (translated) r.translated.insert(asset);
        r.instances_[id] = {static_cast<sim::AssetId>(asset), RID{id}, RID{}, {}};
        auto& piece = r.instances_.at(id);
        piece.object_transform.value[12] = 100;
        const auto pose = [&](const animation::Matrix& bone) {
            auto p = make(0, 0); p->palette[0] = Transform3D().value; p->palette[1] = bone;
            assert(r.bind_skin_pose(id, asset, r.resources_.at(asset), p, 0));
        };
        animation::Matrix turned{0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 3, 4, 5, 1};
        r.bind_instance_skin(s, piece, r.resources_.at(asset), nullptr, nullptr, true);
        pose(turned);
        assert(piece.rigid_bone == 1 && !piece.skeleton.is_valid() && piece.bone_transform == turned);
        const int writes = s.transform_writes[id];
        auto hidden = turned; hidden[0] = hidden[1] = hidden[4] = hidden[5] = hidden[10] = 0; // scaled to nothing
        piece.batch_group = translated ? 4U : 0U;
        pose(hidden);
        if (!translated) { assert(piece.rigid_bone == 1 && !piece.skeleton.is_valid()); continue; }
        assert(piece.rigid_bone == -1 && piece.bone_transform == Transform3D());
        attached(id);
        assert(s.skeletons.at(piece.skeleton.id)[0] == Transform3D() && s.skeletons.at(piece.skeleton.id)[1] == hidden);
        assert(s.transform_writes[id] == writes); // the group writes the place when the piece leaves it
        piece.batch_group = 0;
        pose(turned); // back to a plain turn: it stays with its skeleton
        assert(piece.rigid_bone == -1 && s.skeletons.at(piece.skeleton.id)[1] == turned);
        // Outside a group the place becomes the object's own at once. A pose that is already there when the piece is made counts.
        auto grown = turned; grown[0] = 0; grown[1] = 2;
        pose(grown);
        r.release_instance_skeleton(&s, piece);
        r.bind_instance_skin(s, piece, r.resources_.at(asset), &r.skin_poses_.at(id), nullptr, true);
        attached(id);
        assert(piece.rigid_bone == -1 && s.transforms.at(id) == piece.object_transform);
    }
    // SAC-36: a part whose bone first moves and then scales ends like a part that only ever had the scale, with its skeleton and with the
    // world matrix that its effect gets from us. The submission comes before the poses, as in the unit preview. Alone and in a group, on
    // the short way of a pose and on the long one.
    for (const bool census : {true, false}) for (const std::uint32_t group : {0U, 4U}) {
        render_categories::enabled = r.skin_batch_active_ = census;
        for (const int asset : {44, 45}) {
            r.resources_[asset] = {{}, {0, 1}}; r.resources_[asset].rigid_bone = 1;
            r.translated.insert(asset);
        }
        const animation::Matrix moved{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 10, 0, 0, 1}, grown{2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1};
        const int first = 200 + (census ? 0 : 10) + static_cast<int>(group) * 5;
        const auto pose = [&](const int id, const int asset, const animation::Matrix& bone) {
            auto p = make(0, 0); p->palette[0] = Transform3D().value; p->palette[1] = bone;
            assert(r.bind_skin_pose(id, asset, r.resources_.at(asset), p, 0));
        };
        const auto submitted = [&](const int id) -> auto& {
            r.instances_[id] = {44, RID{id}, RID{}, {}};
            auto& piece = r.instances_.at(id);
            piece.object_transform.value[12] = 100;
            r.bind_instance_skin(s, piece, r.resources_.at(44), nullptr, nullptr, true);
            r.update_translation(s, id, piece, r.resources_.at(44));
            piece.batch_group = group;
            return piece;
        };
        auto& scaled = submitted(first);
        pose(first, 44, grown);
        auto& both = submitted(first + 1);
        pose(first + 1, 44, moved);
        assert(both.rigid_bone == 1 && r.registers.at(first + 1).value[12] == 110);
        pose(first + 1, 44, grown);
        assert(scaled.rigid_bone == -1 && both.rigid_bone == -1);
        assert(s.skeletons.at(both.skeleton.id) == s.skeletons.at(scaled.skeleton.id));
        assert(r.registers.at(first + 1) == r.registers.at(first) && r.registers.at(first) == scaled.object_transform);
        if (!group) assert(s.transforms.at(first + 1) == s.transforms.at(first));
        // Taken away, a pose leaves the matrix of a part that never had one.
        auto& rested = submitted(first + 2);
        pose(first + 2, 44, moved);
        r.clear_skin_pose(first + 2);
        assert(rested.rigid_bone == 1 && r.registers.at(first + 2) == rested.object_transform);
        // The way back from a skeleton to the bone is another model. It starts without the old values.
        both.batch_group = 0;
        r.replace_asset(&s, {static_cast<sim::EntityId>(first + 1), 45});
        assert(both.rigid_bone == 1 && !both.skeleton.is_valid() && !both.translated_values);
        r.update_translation(s, first + 1, both, r.resources_.at(45));
        assert(r.registers.at(first + 1) == both.object_transform);
        pose(first + 1, 45, moved);
        assert(r.registers.at(first + 1).value[12] == 110);
    }
    render_categories::enabled = false;
    r.skin_batch_active_ = true;
    // SAC-33: the parts of a fading ship are hidden for a picture and shown again with the strength they had. They get new ranks, so
    // two ships never share one.
    {
        const std::array<sim::EntityId, 2> one{230, 231}, other{232, 233};
        for (const auto id : {230, 231, 232, 233}) {
            r.instances_[id] = {1, RID{id}, RID{}, {}};
            r.instances_.at(id).opacity = 0.5F;
        }
        r.fading_objects_.set(one, 0.5F);
        r.fading_objects_.set(other, 0.5F);
        std::map<sim::EntityId, float> ranks;
        const auto picture = [&](const float apart) {
            ranks.clear();
            r.fading_objects_.order<sim::EntityId>(
                [&](const sim::EntityId id) -> std::optional<detail::FadingObjects::Drawn<sim::EntityId>> {
                    if (!r.instances_.at(id).visible) return {};
                    return {{id < 232 ? 0.0F : apart, true, id}};
                },
                [&](const sim::EntityId id, const std::optional<float> offset) { ranks[id] = *offset - (id < 232 ? 0.0F : apart); });
        };
        using Ranks = std::map<sim::EntityId, float>;
        picture(-10.0F);
        assert((ranks == Ranks{{230, 0.0F}, {231, 1.0F}, {232, 2.0F}, {233, 3.0F}}));
        for (const auto id : one) r.set_instance_visible(id, false);
        picture(10.0F);
        assert((ranks == Ranks{{232, 0.0F}, {233, 1.0F}}));
        for (const auto id : other) r.set_instance_visible(id, false);
        picture(10.0F);
        assert(ranks.empty() && r.fading_objects_.idle());
        for (const auto id : {230, 231, 232, 233}) r.set_instance_visible(id, true);
        assert(!r.fading_objects_.idle());
        picture(10.0F);
        assert((ranks == Ranks{{232, 0.0F}, {233, 1.0F}, {230, 2.0F}, {231, 3.0F}}));
        for (const auto id : one) r.fading_objects_.forget(id);
        for (const auto id : other) r.fading_objects_.forget(id);
    }
    {
        using eawr::presentation::godot_backend::detail::turns_and_shifts;
        const animation::Matrix rest = Transform3D().value;
        assert(turns_and_shifts(rest));
        auto bone = rest; bone[0] = 1.0002F; assert(turns_and_shifts(bone));
        bone = rest; bone[5] = 1.01F; assert(!turns_and_shifts(bone));
        bone = rest; bone[10] = -1; assert(!turns_and_shifts(bone));       // mirrored
        bone = rest; bone[4] = 0.01F; assert(!turns_and_shifts(bone));     // sheared
        bone = rest; bone[13] = std::numeric_limits<float>::infinity(); assert(!turns_and_shifts(bone));
        bone[13] = 0; bone[0] = std::numeric_limits<float>::quiet_NaN(); assert(!turns_and_shifts(bone));
    }

    // A replaced asset never leaves its instance attached to the freed skeleton: an unskinned or a rigid asset
    // attaches none, a skinned one attaches its own.
    r.resources_[60] = {{}, {1, 1}};
    r.resources_[61] = {{}, {}, false, 0, -1, RID{610}};
    r.resources_[62] = {{}, {0, 1}, true, 2, 1, RID{620}};
    r.resources_[63] = {{}, {1, 1}, true, 2, -1, RID{630}};
    for (const int asset : {61, 62, 63}) {
        r.instances_[160] = {60, RID{160}, RID{}, {}};
        auto& piece = r.instances_.at(160);
        r.bind_instance_skin(s, piece, r.resources_.at(60), nullptr);
        const auto old = piece.skeleton;
        assert(old.is_valid() && s.attached.at(160) == old.id);
        r.replace_asset(&s, {160, static_cast<sim::AssetId>(asset)});
        assert(!s.skeletons.contains(old.id) && s.bases.at(160) == asset * 10);
        assert(s.attached.at(160) == piece.skeleton.id && piece.skeleton.is_valid() == (asset == 63));
        assert(piece.rigid_bone == (asset == 62 ? 1 : -1));
        r.remove_instance(&s, r.instances_.find(160));
    }

    // A refused shared bind keeps the pose that was really shown. An out-of-range rigid bone makes the upload refuse.
    for (int id = 170; id <= 171; ++id) {
        r.instances_[id] = {60, RID{id}, RID{}, {}};
        r.bind_instance_skin(s, r.instances_.at(id), r.resources_.at(60), nullptr);
    }
    shared_idle_group = 17;
    const auto plan_pair = [&] { begin(); for (int id = 170; id <= 171; ++id) r.prepare_shared_idle_surface(17, id, 60); };
    plan_pair(); bind_asset(170, 60, x); bind_asset(171, 60, x);
    plan_pair(); r.instances_.at(170).rigid_bone = 9;
    assert(!r.bind_skin_pose(170, 60, r.resources_.at(60), y, 17));
    assert(r.skin_poses_.at(170).prepared == x && r.skin_poses_.at(170).asset_id == 60);
    assert(s.skeletons.at(r.instances_.at(170).skeleton.id) == x->palette);
    const int marks_refused = r.marks[170];
    r.instances_.at(170).rigid_bone = -1;
    plan_pair(); bind_asset(170, 60, y); bind_asset(171, 60, y);
    assert(r.marks[170] == marks_refused + (hull_batching::enabled ? 1 : 0));
    assert(s.skeletons.at(r.instances_.at(170).skeleton.id) == y->palette);
    // Detachment itself preserves the shared output before any private writes.
    assert(r.detach_shared_idle(s, r.instances_.at(170)));
    assert(r.instances_.at(170).skeleton != r.instances_.at(171).skeleton);
    assert(s.skeletons.at(r.instances_.at(170).skeleton.id) == y->palette);
}
