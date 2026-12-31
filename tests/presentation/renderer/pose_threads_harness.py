"""Engine-free stand-ins for executing the production pose/visibility call sites."""

HARNESS = r'''
#include "eawr/presentation/space/held_poses.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>
const auto caller = std::this_thread::get_id();
namespace godot { struct Engine { static Engine* get_singleton() { static Engine engine; return &engine; }
    std::uint64_t get_process_frames() const { return 0; } }; }
namespace render_categories {
inline std::string_view ablation{"off"};
inline bool fighter_experiment() { return false; }
struct FighterWork final { std::uint64_t idle_samples{}, clip_samples{}; double sample_cpu_ms{}, palette_cpu_ms{}; };
inline FighterWork fighter_work;
inline std::set<std::uint64_t> fighter_entities;
inline void begin_fighter_frame(std::uint64_t) {}
}
namespace diagnostic_switches { struct Switches { bool particles{}, turrets{}, skeletons{}, shadows{}; }; inline Switches active{}; }
namespace idle_pose { inline bool pose_hidden{}; }
#include <string_view>
namespace core {
struct Error { std::string text; };
std::string format_diagnostic(const Error& error) { return error.text; }
template<class T> struct Result {
    std::optional<T> data;
    explicit operator bool() const { return data.has_value(); }
    T& value() { return *data; }
    Error error() const { return {"sample failed"}; }
};
}
namespace sim {
namespace tactical { enum class BattleDomain { space, land }; }
using EntityId = std::uint64_t; using AssetId = std::uint64_t;
struct RenderInstance {
    EntityId entity_id{}; AssetId asset_id{};
    friend bool operator==(const RenderInstance&, const RenderInstance&) = default;
};
namespace math {
struct Fixed { int value{}; static constexpr int scale = 256; int raw() const { return value; } };
}
}
namespace animation {
using Matrix = std::array<float,16>;
struct BonePose { Matrix skin_asset{}, model_asset{}; bool visible = true; };
__CLONE_ART__
struct Pose { std::vector<BonePose> bones; };
struct Player {
    mutable std::atomic<unsigned> calls{};
    bool fail_first{};
    static Matrix identity_matrix() { Matrix m{}; m[0]=m[5]=m[10]=m[15]=1; return m; }
    static Matrix multiply(const Matrix& a, const Matrix& b) {
        Matrix result{};
        for (unsigned i=0;i<16;++i) result[i]=a[i]+b[i];
        return result;
    }
    bool apply_bone_transform(Pose& pose, std::size_t bone, const Matrix& matrix) const {
        if (bone >= pose.bones.size()) return false;
        pose.bones[bone].model_asset=multiply(pose.bones[bone].model_asset,matrix);
        pose.bones[bone].skin_asset=pose.bones[bone].model_asset;
        return true;
    }
};
namespace detail {
// Defer all output in this double to catch contacts or palettes read before scope exit.
struct BoneTransformBatch {
    const Player& player;
    Pose& pose;
    Pose pending;
    BoneTransformBatch(const Player& p,Pose& out): player(p),pose(out),pending(out) {}
    ~BoneTransformBatch() { pose=std::move(pending); }
    bool apply(std::size_t bone,const Matrix& transform) {
        return player.apply_bone_transform(pending,bone,transform);
    }
};
}
core::Result<int> sample_idle(const Player& player, int, unsigned start, std::uint64_t tick, unsigned, Pose& pose) {
    const bool fail=++player.calls == 1 && player.fail_first;
    pose.bones.resize(3);
    for (unsigned i=0;i<3;++i) {
        auto& b=pose.bones[i]; b.model_asset=b.skin_asset=Player::identity_matrix();
        b.model_asset[12]=b.skin_asset[12]=static_cast<float>(tick+start+i);
        b.model_asset[1]=b.skin_asset[1]=-0.0F; b.visible=i!=2;
    }
    if (fail) return {}; // A failed attempt can leave the destination dirty.
    return {0};
}
core::Result<Pose> sample_idle(const Player& player, int playback, unsigned start, std::uint64_t tick, unsigned rate) {
    Pose pose;
    if (!sample_idle(player,playback,start,tick,rate,pose)) return {};
    return {std::move(pose)};
}
}
namespace particles {
constexpr unsigned map_owner_ticks_per_second=30;
class StepExecutor {
public:
    virtual ~StepExecutor()=default;
    virtual bool run(std::size_t,const std::function<void(std::size_t)>&) const=0;
};
}
struct Executor : particles::StepExecutor {
    unsigned count; bool fail_partial{}; mutable unsigned runs{};
    mutable std::vector<std::size_t> batches;
    explicit Executor(unsigned n) : count(n) {}
    bool run(std::size_t size,const std::function<void(std::size_t)>& task) const override {
        ++runs; batches.push_back(size);
        if (fail_partial) { if(size) task(0); return false; }
        std::vector<std::thread> jobs;
        for(unsigned w=0;w<count;++w) jobs.emplace_back([&,w] {
            for(std::size_t i=w;i<size;i+=count) { std::this_thread::yield(); task(i); }
        });
        for(auto& job:jobs) job.join();
        return true;
    }
};
namespace space {
float environment_effect_time(std::uint64_t tick) { return static_cast<float>(tick); }
template<class Visible>
__VISIBILITY__
}
struct SkinPoseWork { unsigned validations{}, builds{}; double validation_ms{},build_ms{}; };
struct FrameTimer { explicit FrameTimer(double*, bool = false) {} void finish() {} };
struct PerfTrace { static bool fine_particle_timings() { return true; } };
std::vector<std::uint32_t> bytes(std::span<const animation::BonePose> bones) {
    std::vector<std::uint32_t> result;
    for(const auto& bone:bones) {
        for(float value:bone.skin_asset) result.push_back(std::bit_cast<std::uint32_t>(value));
        for(float value:bone.model_asset) result.push_back(std::bit_cast<std::uint32_t>(value));
        result.push_back(bone.visible);
    }
    return result;
}
struct GodotRenderer {
    struct PreparedSkinPose {
        std::shared_ptr<const std::vector<animation::BonePose>> bones;
        explicit operator bool() const { return bool(bones); }
    };
    struct Upload {
        sim::EntityId entity; sim::AssetId asset; std::vector<std::uint32_t> bones;
        friend bool operator==(const Upload&,const Upload&)=default;
    };
    static inline std::atomic<unsigned> builds{};
    std::vector<Upload> uploads;
    std::vector<std::uint64_t> disturbed;   // placements the renderer would report as disturbed
    sim::EntityId fail_entity{~sim::EntityId{0}};
    static bool same_skin_pose(const PreparedSkinPose& a, const PreparedSkinPose& b) noexcept {
        return a && b && bytes(*a.bones)==bytes(*b.bones);
    }
    std::array<std::uint64_t,9> idle_skin_disturbance_reasons() const { return {}; }
    void take_idle_skin_disturbance(std::vector<std::uint64_t>& groups) {
        assert(std::this_thread::get_id()==caller);
        groups.insert(groups.end(),disturbed.begin(),disturbed.end()); disturbed.clear();
    }
    bool throw_on_upload{}, batch_open{}; unsigned batch_ends{};
    static PreparedSkinPose prepare_skin_pose(std::span<const animation::BonePose> bones,SkinPoseWork* work=nullptr) {
        ++builds;
        if(work) { ++work->validations; ++work->builds; }
        return {std::make_shared<const std::vector<animation::BonePose>>(bones.begin(),bones.end())};
    }
    core::Result<int> set_prepared_skin_pose(sim::EntityId entity,sim::AssetId asset,const PreparedSkinPose& pose,std::uint64_t = 0) {
        assert(std::this_thread::get_id()==caller && pose);
        if (throw_on_upload) throw std::runtime_error("injected publication failure");
        if (entity==fail_entity) return {};
        uploads.push_back({entity,asset,bytes(*pose.bones)}); return {0};
    }
    core::Result<int> set_skin_pose(sim::EntityId entity,sim::AssetId asset,
        std::span<const animation::BonePose> bones) {
        assert(std::this_thread::get_id()==caller);
        uploads.push_back({entity,asset,bytes(bones)}); return {0};
    }
    core::Result<int> set_material_scalar(sim::AssetId,const char*,float) {
        assert(std::this_thread::get_id()==caller); return {0};
    }
    bool shader_translation_enabled() const { return false; }
    void set_effect_clock(const void*, float) { assert(std::this_thread::get_id()==caller); }
    void prepare_shared_idle_surface(std::uint64_t, sim::EntityId, sim::AssetId) { assert(std::this_thread::get_id()==caller); }
    void begin_skin_batch(bool) { assert(std::this_thread::get_id()==caller && !batch_open); batch_open=true; }
    SkinPoseWork end_skin_batch() { assert(batch_open); batch_open=false; ++batch_ends; return {}; }
};
namespace scene {
enum class HardpointState { intact,damaged,destroyed };
struct HardpointArt { bool attached_model,damage_decal; };
HardpointArt hardpoint_art(HardpointState state) { return {state!=HardpointState::destroyed,state==HardpointState::damaged}; }
struct HardpointAttachment { std::string attached_model; };
struct SpacePlacementDecision { std::vector<HardpointAttachment> hardpoints; };
// The rule itself is tested in space_population_tests.
bool cloak_hides_hardpoint(std::span<const HardpointAttachment> all, std::span<const HardpointState> states, std::size_t index) {
    for(std::size_t i=0;i<index;++i) if(all[i].attached_model==all[index].attached_model && hardpoint_art(states[i]).attached_model) return false;
    return true;
}
}
struct SpacePopulation {
    sim::tactical::BattleDomain battle=sim::tactical::BattleDomain::space;
    sim::tactical::BattleDomain domain() const { return battle; }
    struct LivePose {
        struct TurretPose { sim::math::Fixed yaw{},pitch{}; bool xy_only{},barrel{}; };
        struct Hardpoint { std::uint32_t hardpoint{}; TurretPose angles; };
        std::size_t ship{}; std::optional<TurretPose> turret; std::vector<Hardpoint> hardpoint_turrets;
    };
    struct LiveClipPose { std::size_t ship{}; };
    struct IdlePlacement { std::size_t clip{}; int playback{}; unsigned start_frame{}; };
    struct AnimatedInstance { sim::EntityId entity{}; sim::AssetId asset{}; std::size_t idle{}; };
    struct TurretBinding {
        std::shared_ptr<const animation::Player> player;
        animation::Pose pose; std::vector<animation::BonePose> bind_bones;
        std::size_t turret{}; std::optional<std::size_t> barrel,idle;
        std::optional<LivePose::TurretPose> applied; bool parent_model{};
    };
    struct HardpointGate {
        enum class Art { hull,attached_model,damage_decal };
        std::size_t decision{},hardpoint{}; Art art=Art::hull; std::optional<std::uint32_t> bone{};
    };
    struct Piece {
        sim::RenderInstance instance;
        std::optional<std::size_t> live;
        std::optional<bool> alternate,blast_charged;
        bool shield{},cloak{},cloak_hidden{};
        std::optional<HardpointGate> gate;
        std::optional<std::uint32_t> model_mesh{};
        bool skinned=true;
        bool cloak_shown{};
        std::optional<bool> dome_upgraded{};
    };
    using GatedInstance = Piece;
    struct Index {
        std::vector<std::vector<std::size_t>> rows;
        mutable std::size_t queries{};
        std::span<const std::size_t> pieces(std::size_t ship) const {
            // Production queries increment shared counters; they must stay on the caller.
            assert(std::this_thread::get_id()==caller);
            ++queries;
            if(ship>=rows.size()) return {};
            return rows[ship];
        }
    } piece_index_;
    struct Marks {
        std::set<std::pair<std::size_t,std::size_t>> values;
        void clear() { values.clear(); }
        void mark(std::size_t a,std::size_t b) { values.emplace(a,b); }
        std::size_t count() const { return values.size(); }
    } attachment_marks_;
    struct Options { bool live_clock=true; unsigned animation_frames=10,idle_offset=3; } options_;
    bool trace_frames_=true;
    double idle_frame_ms_{},idle_sample_ms_{},idle_upload_ms_{},refresh_ms_{};
    SkinPoseWork idle_skin_work_;
    std::optional<unsigned> animation_sample_,effect_sample_,last_unit_sample_;
    std::vector<sim::AssetId> effect_clock_assets_, shield_assets_;
    void set_shield_time(GodotRenderer&,float) {}
    std::vector<IdlePlacement> idle_placements_;
    // Caller-owned scratch; workers write disjoint rows and publication stays ordered.
    struct PreparedIdle {
        std::optional<animation::Pose> pose;
        GodotRenderer::PreparedSkinPose palette;
        SkinPoseWork work;
        double fighter_sample_ms{}, fighter_palette_ms{};
        bool failed{};
        bool unchanged{};
    };
    struct PreparedTurretBinding {
        sim::EntityId entity;
        sim::AssetId asset;
        GodotRenderer::PreparedSkinPose palette;
    };
    eawr::presentation::space::HeldPoses<sim::EntityId, sim::AssetId, GodotRenderer::PreparedSkinPose> held_poses_;
    bool send_held_poses(GodotRenderer&);
    std::vector<PreparedIdle> prepared_idle_;
    std::vector<std::uint8_t> idle_consumed_;
    std::vector<std::uint8_t> idle_clean_, idle_bind_failed_;
    std::vector<GodotRenderer::PreparedSkinPose> idle_last_palette_;
    std::vector<std::uint64_t> idle_disturbed_groups_;
    std::vector<std::uint8_t> idle_wanted_, idle_stale_ships_;
    std::optional<std::uint32_t> idle_posed_sample_;
    bool idle_on_show_{};
    std::size_t idle_uploaded_{}, idle_skipped_{}, idle_visited_{}, idle_disturbed_{};
    std::array<std::uint64_t,9> idle_causes_{}, idle_causes_seen_{};
    std::vector<std::vector<PreparedTurretBinding>> turret_staged_;
    struct TurretRow { std::size_t pose; std::span<const std::size_t> pieces; };
    std::vector<TurretRow> turret_piece_rows_;
    std::vector<std::size_t> ordinary_turret_rows_, hardpoint_turret_rows_;
    std::vector<std::optional<std::size_t>> prepared_transforms_;
    std::optional<std::size_t> live_transform(const LivePose& pose) const {
        if(pose.ship%7==0) return {};
        return pose.ship+1;
    }
    bool prepare_live_transforms(std::span<const LivePose>,const particles::StepExecutor&);
    std::vector<std::string> turret_errors_;
    std::vector<std::uint8_t> turret_succeeded_, turret_ships_;
    std::vector<std::size_t> active_clips_;

    std::vector<std::shared_ptr<const animation::Player>> clips_;
    std::map<std::size_t,std::size_t> idle_live_ships_;
    std::vector<std::uint8_t> diagnostic_fighters_;
    bool diagnostic_fighter(std::size_t ship) const noexcept { return ship < diagnostic_fighters_.size() && diagnostic_fighters_[ship] != 0; }
    std::vector<bool> live_retired_, live_death_clone_;
    std::vector<AnimatedInstance> animated_instances_;
    std::vector<std::uint32_t> idle_instance_offsets_,idle_instance_indices_,idle_uploaded_indices_;
    std::size_t idle_instance_indexed_count_{};
    bool idle_instance_index_dirty_=true;
    void ensure_idle_instance_index();
    std::vector<std::vector<animation::BonePose>> contact_bones_;
    std::vector<std::string> upload_failures_;
    std::uint64_t idle_sample_failures_{};
    std::vector<std::optional<TurretBinding>> turret_bindings_,parent_hardpoint_turret_bindings_;
    std::vector<std::map<std::uint32_t,TurretBinding>> hardpoint_turret_bindings_;
    std::vector<Piece> pieces_;
    std::string failure_;
    std::vector<sim::RenderInstance> instances_;
    std::vector<std::uint8_t> piece_visibility_, piece_counts_;
    std::vector<std::size_t> frame_pieces_;
    // PopulationIndex::gather's result (population_index_contracts holds it to this walk).
    void gather_frame_pieces() {
        frame_pieces_.clear();
        for(std::size_t i=0;i<pieces_.size();++i)
            if(!pieces_[i].live || *pieces_[i].live>=live_shown_.size() || live_shown_[*pieces_[i].live]) frame_pieces_.push_back(i);
    }
    std::vector<bool> live_shown_,live_alternates_,live_defend_,live_stealth_,live_blast_charged_,live_blast_charging_;
    std::vector<std::set<std::uint32_t>> live_script_hidden_meshes_;
    std::vector<std::vector<scene::HardpointState>> hardpoint_states_;
    std::vector<scene::SpacePlacementDecision> decisions_;
    std::vector<std::optional<std::size_t>> live_decisions_;
    std::map<std::string,std::uint64_t> blast_meshes_shown_;
    std::uint64_t instance_count_{},attachments_drawn_{},base_shield_domes_shown_{},shield_shells_shown_{},stealth_shells_shown_{};
    void pose_units(GodotRenderer&,std::uint32_t,const particles::StepExecutor*);
    void take_idle_disturbance(GodotRenderer&);
    void pose_shown_units(GodotRenderer&,std::span<const LivePose>,const particles::StepExecutor*);
    void pose_stale_idle(GodotRenderer&,const particles::StepExecutor*);
    void pose_idle_rows(GodotRenderer&,std::uint32_t,const particles::StepExecutor*);
    bool pose_live_turrets(GodotRenderer&,std::span<const LivePose>,std::span<const LiveClipPose>,const particles::StepExecutor*);
    bool attached_art_shown(const GatedInstance&) const;
    bool switched_off_by_cloak(const GatedInstance&,bool) const;
    void reuse_attachments(std::size_t,std::size_t);
    std::map<std::size_t,bool> live_domes_;
    void refresh_instances(const particles::StepExecutor*,bool pieces_gathered=false);
};
__FUNCTIONS__

SpacePopulation idle_population(bool fail_first=false) {
    SpacePopulation p; auto player=std::make_shared<animation::Player>(); player->fail_first=fail_first;
    p.clips_.push_back(player); p.live_retired_={false,false,true,false}; p.contact_bones_.resize(4);
    for(unsigned i=0;i<4;++i) { p.idle_placements_.push_back({0,0,i}); p.idle_live_ships_[i]=i; }
    p.animated_instances_={{20,40,0},{21,41,0},{22,42,2}}; p.effect_clock_assets_={90};
    return p;
}
SpacePopulation::TurretBinding binding() {
    SpacePopulation::TurretBinding b; b.player=std::make_shared<animation::Player>();
    b.pose.bones.resize(3);
    for(auto& bone:b.pose.bones) bone.skin_asset=bone.model_asset=animation::Player::identity_matrix();
    b.pose.bones[2].visible=false; b.bind_bones=b.pose.bones; b.barrel=1;
    return b;
}
SpacePopulation turret_population() {
    SpacePopulation p; p.turret_bindings_.resize(3); p.parent_hardpoint_turret_bindings_.resize(3);
    p.hardpoint_turret_bindings_.resize(3); p.contact_bones_.resize(3); p.piece_index_.rows.resize(3);
    for(unsigned ship=0;ship<3;++ship) {
        p.turret_bindings_[ship]=binding(); p.contact_bones_[ship]=p.turret_bindings_[ship]->bind_bones;
        SpacePopulation::Piece hull; hull.instance={10+ship*10,100+ship}; hull.live=ship;
        if(ship==2) hull.shield=true; // no ordinary consumer for this ship
        p.piece_index_.rows[ship].push_back(p.pieces_.size()); p.pieces_.push_back(hull);
    }
    SpacePopulation::Piece attachment; attachment.instance={11,201}; attachment.live=0;
    attachment.gate=SpacePopulation::HardpointGate{0,7,SpacePopulation::HardpointGate::Art::attached_model};
    p.piece_index_.rows[0].push_back(p.pieces_.size()); p.pieces_.push_back(attachment);
    p.hardpoint_turret_bindings_[0][7]=binding();
    auto parent=binding(); parent.parent_model=true;
    p.hardpoint_turret_bindings_[0][8]=parent; p.parent_hardpoint_turret_bindings_[0]=binding();
    p.hardpoint_turret_bindings_[1][9]=binding(); // requested, but has no matching piece
    return p;
}
std::vector<SpacePopulation::LivePose> requests() {
    using Angles=SpacePopulation::LivePose::TurretPose;
    const Angles a{{1024},{512},false,true};
    return {{0,a,{{7,a},{8,a}}},{1,a,{{9,a}}},{2,a,{}}};
}
void check_land_turrets(const particles::StepExecutor* workers) {
    auto p=turret_population();
    p.battle=sim::tactical::BattleDomain::land;
    GodotRenderer r;
    auto units=requests();
    units.resize(1);
    auto& tank=units.front();
    tank.hardpoint_turrets.clear();
    // Mixed surfaces on both hull and attachment. The renderer refuses skin uploads to plain meshes.
    const auto attached=p.pieces_.back();
    for (auto piece : {p.pieces_.front(),attached}) {
        piece.skinned=false;
        piece.instance.entity_id+=1000;
        p.piece_index_.rows[0].push_back(p.pieces_.size());
        p.pieces_.push_back(piece);
    }
    // The clip has just sampled the hull. Its translation must survive yaw and barrel pitch.
    const std::array<SpacePopulation::LiveClipPose,1> clips{{{0}}};
    auto& hull=p.contact_bones_[0];
    hull[0].model_asset[12]=17;
    assert(p.pose_live_turrets(r,units,clips,workers));
    const auto& body=*p.turret_bindings_[0];
    assert(body.applied && body.applied->yaw.raw()==tank.turret->yaw.raw());
    assert(hull[0].model_asset[12]==17 && hull[0].model_asset[1]>0 && hull[1].model_asset[2]<0);
    assert(r.uploads.size()==1 && r.uploads[0].bones==bytes(body.pose.bones));
    const auto aimed=hull[0].model_asset[1];
    // No clip on the next sample. Restore bind, even after an omitted (fogged) frame.
    r.uploads.clear();
    assert(p.pose_live_turrets(r,{},{},workers) && r.uploads.empty());
    assert(p.pose_live_turrets(r,units,{},workers));
    assert(hull[0].model_asset[12]==0 && hull[0].model_asset[1]==aimed);
    if (workers) {
        auto rejected=turret_population();
        rejected.battle=sim::tactical::BattleDomain::land;
        GodotRenderer failing;
        failing.fail_entity=10;
        assert(!rejected.pose_live_turrets(failing,units,{},workers));
        assert(!rejected.turret_bindings_[0]->applied);
    }

    // An unresolved object bone must not compound a valid inline mount's previous rotation.
    p.turret_bindings_[0].reset();
    tank.hardpoint_turrets={{8,*tank.turret}};
    r.uploads.clear();
    assert(p.pose_live_turrets(r,units,{},workers));
    assert(p.pose_live_turrets(r,units,{},workers));
    assert(r.uploads.size()==2 && r.uploads[0]==r.uploads[1]);

    // A mount-only body with two inert slots and six independently posed attached guns.
    tank.turret.reset();
    tank.hardpoint_turrets.clear();
    auto& mounts=p.hardpoint_turret_bindings_[0];
    for (std::uint32_t slot=2;slot<=7;++slot) {
        if (slot!=7) {
            auto piece=attached;
            piece.gate->hardpoint=slot;
            piece.instance.entity_id=100+slot;
            p.piece_index_.rows[0].push_back(p.pieces_.size());
            p.pieces_.push_back(piece);
            mounts[slot]=binding();
        }
        SpacePopulation::LivePose::TurretPose angles;
        angles.yaw.value=static_cast<int>(slot)*sim::math::Fixed::scale;
        tank.hardpoint_turrets.push_back({slot,angles});
    }
    r.uploads.clear();
    assert(p.pose_live_turrets(r,units,{},workers) && r.uploads.size()==6);
    float previous=0;
    for (std::uint32_t slot=2;slot<=7;++slot) {
        const auto& mount=mounts.at(slot);
        const auto& upload=r.uploads[slot-2];
        assert(upload.entity==(slot==7 ? 11 : 100+slot) && upload.bones==bytes(mount.pose.bones));
        assert(mount.applied && mount.pose.bones[0].model_asset[1]>previous);
        previous=mount.pose.bones[0].model_asset[1];
    }
}
SpacePopulation visibility_population() {
    SpacePopulation p;
    p.live_shown_={true,true,false}; p.live_alternates_={false,true,false};
    p.live_defend_={true,false,false}; p.live_stealth_={false,true,false};
    p.live_blast_charged_={true,false,false}; p.live_blast_charging_={false,true,false};
    p.hardpoint_states_={{scene::HardpointState::intact,scene::HardpointState::destroyed,scene::HardpointState::damaged}};
    p.decisions_={{{{"one"},{"two"},{"three"}}}};
    for(unsigned i=0;i<513;++i) {
        SpacePopulation::Piece piece; piece.instance={i+1,i+1000}; piece.live=i%3;
        if(i%11==0) piece.shield=true;
        if(i%13==0) piece.cloak=true;
        if(i%7==0) piece.cloak_hidden=true;
        if(i%17==0) piece.blast_charged=i%2==0;
        if(i%19==0) piece.alternate=i%2==0;
        if(i%5==0) piece.gate=SpacePopulation::HardpointGate{0,i%3,SpacePopulation::HardpointGate::Art::attached_model};
        p.pieces_.push_back(piece);
    }
    return p;
}
void same_contacts(const SpacePopulation& a,const SpacePopulation& b) {
    assert(a.contact_bones_.size()==b.contact_bones_.size());
    for(std::size_t i=0;i<a.contact_bones_.size();++i) assert(bytes(a.contact_bones_[i])==bytes(b.contact_bones_[i]));
}
void check_idle_reuse(const Executor& executor, const Executor& interrupted) {
    auto serial=idle_population(), parallel=idle_population();
    const auto compare=[&](unsigned tick, const Executor& runner) {
        GodotRenderer expected,actual;
        serial.pose_units(expected,tick,nullptr);
        parallel.pose_units(actual,tick,&runner);
        assert(expected.uploads==actual.uploads);
        assert(serial.idle_sample_failures_==parallel.idle_sample_failures_);
        same_contacts(serial,parallel);
    };
    compare(20,executor);
    const auto* first=parallel.contact_bones_[0].data();
    const auto palette=parallel.idle_last_palette_[0];
    const auto palette_bytes=bytes(*palette.bones);
    compare(21,executor);
    const auto* second=parallel.contact_bones_[0].data();
    assert(first!=second && parallel.prepared_idle_[0].pose->bones.data()==first);
    compare(22,executor);
    assert(parallel.contact_bones_[0].data()==first && parallel.prepared_idle_[0].pose->bones.data()==second);
    assert(bytes(*palette.bones)==palette_bytes);
    // Discard a completed first row on an interrupted dispatch, including its profiling counters.
    compare(23,interrupted);
    assert(parallel.idle_skin_work_.builds==1 && parallel.idle_skin_work_.validations==1);
    const auto prior=bytes(parallel.contact_bones_[0]);
    for (auto* p : {&serial,&parallel}) {
        auto failing=std::make_shared<animation::Player>();
        failing->fail_first=true;
        p->clips_.push_back(failing);
        p->idle_placements_[0].clip=1;
    }
    compare(24,executor);
    assert(parallel.idle_sample_failures_==1 && bytes(parallel.contact_bones_[0])==prior);
    assert(!parallel.prepared_idle_[0].pose && !parallel.idle_clean_[0]);
    compare(25,executor);
    for (auto* p : {&serial,&parallel}) {
        p->live_retired_[0]=true;
        p->contact_bones_[0].clear();
    }
    compare(26,executor);
    assert(parallel.contact_bones_[0].empty() && !parallel.prepared_idle_[0].pose);
    // Two placements map to one live ship. The later successful sample wins in both paths.
    for (auto* p : {&serial,&parallel}) {
        p->live_retired_[0]=false;
        p->idle_live_ships_[1]=0;
    }
    compare(27,executor);
    compare(28,executor);
}
// A population that poses ships when they are shown holds, for every ship it shows, the bones and the palettes of one
// that poses every ship in every step: ships come and go, change their slot's identity, retire, return and lose skeletons.
void check_idle_on_show(const Executor& executor) {
    constexpr unsigned ships=24, map_props=2;
    const auto build=[] {
        SpacePopulation p; p.clips_.push_back(std::make_shared<animation::Player>());
        p.live_retired_.assign(ships,false); p.live_shown_.assign(ships,true); p.contact_bones_.resize(ships);
        sim::EntityId entity=100;
        for(unsigned i=0;i<ships+map_props;++i) {
            p.idle_placements_.push_back({0,0,i*31U}); if(i<ships) p.idle_live_ships_[i]=i;
            for(unsigned piece=0;piece<=i%3;++piece) p.animated_instances_.push_back({entity++,40+piece,i});
        }
        return p;
    };
    struct Side { SpacePopulation p; GodotRenderer r; std::map<sim::EntityId,std::vector<std::uint32_t>> held; std::size_t uploads{}; };
    Side every{build(),{},{},{}}, shown{build(),{},{},{}};
    unsigned seed=7;
    const auto roll=[&seed](unsigned range) { seed=seed*1664525U+1013904223U; return (seed>>16U)%range; };
    unsigned tick=1, compared=0, first_shown=0;
    std::vector<bool> listed(ships,false);
    for(unsigned frame=0;frame<260;++frame) {
        if(roll(3)==0) ++tick;
        const auto before=listed;
        for(unsigned ship=0;ship<ships;++ship) if(roll(12)==0) listed[ship]=!listed[ship];
        const bool rebind=roll(9)==0, retire=roll(17)==0, disturb=roll(7)==0;
        const unsigned picked=roll(ships), start=roll(1000);
        std::vector<SpacePopulation::LivePose> poses;
        for(auto* side:{&every,&shown}) {
            auto& p=side->p;
            const auto apply=[&] {
                side->uploads+=side->r.uploads.size();
                for(const auto& upload:side->r.uploads) side->held[upload.entity]=upload.bones;
                side->r.uploads.clear();
            };
            const auto lose=[&](unsigned placement) {
                for(const auto& instance:p.animated_instances_) if(instance.idle==placement) side->held.erase(instance.entity);
                side->r.disturbed.push_back(placement+1U);
            };
            p.pose_units(side->r,tick,&executor); apply();
            // Growth, rebinding and a returning slot ask for the sample again, after the first idle pass of the frame.
            if(rebind) { p.idle_placements_[picked].start_frame=start; p.animation_sample_.reset(); }
            if(retire) { p.live_retired_[picked]=!p.live_retired_[picked]; p.live_shown_[picked]=false; lose(picked); p.animation_sample_.reset(); }
            if(disturb) { lose(frame%ships); p.animation_sample_.reset(); }
            p.pose_units(side->r,tick,&executor); apply();
            poses.clear();
            for(unsigned ship=0;ship<ships;++ship) if(listed[ship] && !p.live_retired_[ship]) { poses.emplace_back(); poses.back().ship=ship; }
            if(side==&shown) { p.pose_shown_units(side->r,poses,&executor); apply(); }
            p.live_shown_.assign(ships,false);
            for(const auto& pose:poses) p.live_shown_[pose.ship]=true;
        }
        for(const auto& pose:poses) {
            assert(bytes(every.p.contact_bones_[pose.ship])==bytes(shown.p.contact_bones_[pose.ship]));
            for(const auto& instance:every.p.animated_instances_) if(instance.idle==pose.ship)
                assert(every.held.at(instance.entity)==shown.held.at(instance.entity));
            ++compared; if(!before[pose.ship]) ++first_shown;
        }
        for(const auto& instance:every.p.animated_instances_) if(instance.idle>=ships)
            assert(every.held.at(instance.entity)==shown.held.at(instance.entity)); // a placement without a ship is always posed
    }
    assert(compared>1000 && first_shown>50 && shown.uploads*4<every.uploads*3);
    // The bisecting switch poses hidden ships again.
    idle_pose::pose_hidden=true;
    shown.p.pose_units(shown.r,tick+1,&executor);
    assert(std::none_of(shown.p.idle_stale_ships_.begin(),shown.p.idle_stale_ships_.end(),[](auto stale) { return stale!=0; }));
    idle_pose::pose_hidden=false;
}
void same_visibility(const SpacePopulation& a,const SpacePopulation& b) {
    assert(a.instances_==b.instances_);
    assert(a.instance_count_==b.instance_count_ && a.attachments_drawn_==b.attachments_drawn_);
    assert(a.shield_shells_shown_==b.shield_shells_shown_ && a.stealth_shells_shown_==b.stealth_shells_shown_);
    assert(a.blast_meshes_shown_==b.blast_meshes_shown_ && a.attachment_marks_.values==b.attachment_marks_.values);
}
int main() {
    // A publication exception still ends the active batch exactly once.
    auto throwing=idle_population(); GodotRenderer throwing_renderer; Executor throwing_executor(1);
    throwing_renderer.throw_on_upload=true;
    bool caught=false;
    try { throwing.pose_units(throwing_renderer,12,&throwing_executor); }
    catch (const std::runtime_error&) { caught=true; }
    assert(caught && !throwing_renderer.batch_open && throwing_renderer.batch_ends==1);
    GodotRenderer::builds=0;
    auto idle=idle_population(); GodotRenderer idle_renderer; idle.pose_units(idle_renderer,12,nullptr);
    auto turret=turret_population(); GodotRenderer turret_renderer; const auto poses=requests();
    assert(turret.pose_live_turrets(turret_renderer,poses,{},nullptr));
    assert(turret_renderer.uploads.size()==4);
    assert(turret_renderer.uploads[0].entity==10 && turret_renderer.uploads[1].entity==20
        && turret_renderer.uploads[2].entity==11 && turret_renderer.uploads[3].entity==10);
    auto visibility=visibility_population(); visibility.refresh_instances(nullptr);
    assert(GodotRenderer::builds==0 && visibility.piece_visibility_.empty());
    check_land_turrets(nullptr);
    {
        // LBS-12: dome and cone share a colour and switch together. The two surfaces count as one base shield.
        SpacePopulation p; p.live_shown_={true}; p.live_defend_={true}; p.live_stealth_={false}; p.live_alternates_={false};
        p.live_blast_charged_={false}; p.live_blast_charging_={false};
        for (const auto offset : {0U,2U}) for (const bool upgraded : {false,true}) {
            SpacePopulation::Piece dome; dome.instance={offset + (upgraded ? 2U : 1U),900}; dome.live=0; dome.shield=true;
            dome.dome_upgraded=upgraded; p.pieces_.push_back(dome);
        }
        Executor workers(2);
        for (const particles::StepExecutor* run : {static_cast<const particles::StepExecutor*>(nullptr),
                static_cast<const particles::StepExecutor*>(&workers)}) {
            p.live_domes_.clear(); p.refresh_instances(run); assert(p.instances_.empty());
            for (const bool upgraded : {false,true}) {
                p.live_domes_={{0,upgraded}}; p.refresh_instances(run);
                assert(p.instances_.size()==2 && p.instances_[0].entity_id==(upgraded ? 2U : 1U));
                assert(p.instances_[1].entity_id==(upgraded ? 4U : 3U));
                assert(p.instance_count_==0 && p.base_shield_domes_shown_==1 && p.shield_shells_shown_==0);
            }
        }
    }
    {
        auto p=visibility_population(); p.live_script_hidden_meshes_.resize(3);
        p.pieces_[3].model_mesh=8; p.refresh_instances(nullptr);
        const auto has_piece=[&] { return std::any_of(p.instances_.begin(), p.instances_.end(),
            [](const auto& instance) { return instance.entity_id==4; }); };
        assert(has_piece());
        p.live_script_hidden_meshes_[0].insert(8); p.refresh_instances(nullptr); assert(!has_piece());
        Executor workers(2); p.refresh_instances(&workers); assert(!has_piece());
        p.live_script_hidden_meshes_[0].clear(); p.refresh_instances(nullptr); assert(has_piece());
    }
    {
        // PF idle skin: a clean placement with a byte-equal palette is not visited again.
        Executor executor(2); auto p=idle_population(); GodotRenderer r;
        p.pose_units(r,12,&executor);
        assert(r.uploads.size()==2 && p.idle_uploaded_==1 && p.idle_skipped_==0 && p.idle_visited_==2);
        const auto first=r.uploads; r.uploads.clear();
        p.animation_sample_.reset(); p.pose_units(r,12,&executor);
        assert(r.uploads.empty() && p.idle_skipped_==1 && p.idle_uploaded_==0 && p.idle_visited_==0);
        same_contacts(p,idle);   // contacts are still sampled for a skipped placement
        // A report for placement 0 (group 1) uploads it again; one for a placement without instances does not.
        r.disturbed={2}; p.animation_sample_.reset(); p.pose_units(r,12,&executor);
        assert(r.uploads.empty() && p.idle_skipped_==1 && p.idle_disturbed_==1);
        r.disturbed={1}; p.animation_sample_.reset(); p.pose_units(r,12,&executor);
        assert(r.uploads==first && p.idle_uploaded_==1 && p.idle_skipped_==0 && p.idle_visited_==2);
        // A changed pose uploads; an unchanged one after it skips again.
        r.uploads.clear(); p.animation_sample_.reset(); p.pose_units(r,13,&executor);
        assert(r.uploads.size()==2 && p.idle_uploaded_==1);
        r.uploads.clear(); p.animation_sample_.reset(); p.pose_units(r,13,&executor);
        assert(r.uploads.empty() && p.idle_skipped_==1);
        // A bind that fails leaves the placement dirty: the next sample uploads it again, then it settles.
        r.fail_entity=21; r.uploads.clear(); p.animation_sample_.reset(); p.pose_units(r,14,&executor);
        assert(p.upload_failures_.size()==1 && p.idle_uploaded_==1);
        r.fail_entity=~sim::EntityId{0}; r.uploads.clear(); p.animation_sample_.reset(); p.pose_units(r,14,&executor);
        assert(r.uploads.size()==2 && p.idle_uploaded_==1 && p.idle_skipped_==0);
        r.uploads.clear(); p.animation_sample_.reset(); p.pose_units(r,14,&executor);
        assert(r.uploads.empty() && p.idle_skipped_==1);
        // The serial path never vouches for a placement: the next worker sample uploads it.
        p.animation_sample_.reset(); p.pose_units(r,14,nullptr);
        r.uploads.clear(); p.animation_sample_.reset(); p.pose_units(r,14,&executor);
        assert(r.uploads.size()==2 && p.idle_skipped_==0);
        // A new placement and a shrunk placement list resize the flags without trusting stale entries.
        p.idle_placements_.push_back({0,0,9}); p.animated_instances_.push_back({23,43,4}); p.live_retired_.push_back(false);
        p.contact_bones_.resize(5); r.uploads.clear(); p.animation_sample_.reset(); p.pose_units(r,14,&executor);
        assert(p.idle_skipped_==1 && p.idle_uploaded_==1 && r.uploads.size()==1 && r.uploads[0].entity==23);
    }
    for(unsigned workers:{1,2,4,8}) {
        Executor executor(workers); auto p=idle_population(); GodotRenderer renderer;
        GodotRenderer::builds=0; p.pose_units(renderer,12,&executor);
        assert(renderer.uploads==idle_renderer.uploads && GodotRenderer::builds==1);
        same_contacts(p,idle); assert(p.idle_sample_failures_==0 && p.upload_failures_.empty());
        assert(p.clips_[0]->calls==3); // unused palette row still samples for contacts
        const auto runs=executor.runs; p.pose_units(renderer,12,&executor); assert(executor.runs==runs);
        Executor failed(workers); failed.fail_partial=true;
        auto retry=idle_population(true); GodotRenderer retry_renderer;
        retry.pose_units(retry_renderer,12,&failed);
        assert(retry.idle_sample_failures_==0 && retry_renderer.uploads==idle_renderer.uploads);
        same_contacts(retry,idle); // resets failed preparation before serial rebuild
        check_idle_reuse(executor,failed);
        check_idle_on_show(executor);
        check_land_turrets(&executor);

        auto t=turret_population(); GodotRenderer r; GodotRenderer::builds=0;
        assert(t.pose_live_turrets(r,poses,{},&executor));
        assert(r.uploads==turret_renderer.uploads && GodotRenderer::builds==4); same_contacts(t,turret);
        assert(t.turret_piece_rows_.empty());
        // A hull edit can be followed by an independent attachment and another hull edit.
        // On failure the successful prefix remains in the binding, but contacts stay unpublished.
        for (const bool invalid_barrel : {false,true}) {
            auto serial=turret_population(),parallel=turret_population();
            auto mixed_poses=poses;
            mixed_poses[0].hardpoint_turrets.insert(mixed_poses[0].hardpoint_turrets.begin(),{8,*poses[0].turret});
            mixed_poses[0].hardpoint_turrets.back().hardpoint=10;
            for (auto* p : {&serial,&parallel}) {
                auto& bindings=p->hardpoint_turret_bindings_[0];
                bindings[10]=bindings.at(8);
                if (invalid_barrel) bindings[10].barrel=99;
            }
            GodotRenderer sr,pr;
            assert(serial.pose_live_turrets(sr,mixed_poses,{},nullptr)==!invalid_barrel);
            assert(parallel.pose_live_turrets(pr,mixed_poses,{},&executor)==!invalid_barrel);
            assert(bytes(serial.parent_hardpoint_turret_bindings_[0]->pose.bones)
                ==bytes(parallel.parent_hardpoint_turret_bindings_[0]->pose.bones));
            same_contacts(serial,parallel);
            if (!invalid_barrel) assert(sr.uploads==pr.uploads);
        }
        auto duplicate=poses; duplicate.push_back(poses[0]);
        auto expected=turret_population(),actual=turret_population(); GodotRenderer er,ar;
        assert(expected.pose_live_turrets(er,duplicate,{},nullptr));
        const auto before=executor.runs;
        assert(actual.pose_live_turrets(ar,duplicate,{},&executor) && executor.runs==before);
        assert(ar.uploads==er.uploads); same_contacts(actual,expected);
        auto invalid=turret_population(); invalid.contact_bones_[1].clear(); GodotRenderer ir;
        assert(!invalid.pose_live_turrets(ir,poses,{},&executor));
        assert(invalid.turret_piece_rows_.empty());
        assert(ir.uploads.size()==1 && ir.uploads[0].entity==10 && !invalid.failure_.empty());
        auto interrupted=turret_population(); GodotRenderer stopped;
        assert(!interrupted.pose_live_turrets(stopped,poses,{},&failed) && stopped.uploads.empty());
        assert(interrupted.turret_piece_rows_.empty());

        // Most requests have no turret work. Keep the two upload phases ordered even
        // when their active rows are interleaved and the first active row has no consumer.
        auto sparse=turret_population(); Executor compact(workers); GodotRenderer sr;
        std::vector<SpacePopulation::LivePose> mixed(1025);
        for(std::size_t i=0;i<mixed.size();++i) mixed[i].ship=i+10;
        mixed[100].turret=poses[0].turret; // out of range
        mixed[200].ship=2; // bound ship without any angles
        assert(sparse.pose_live_turrets(sr,mixed,{},&compact) && compact.runs==0);
        assert(sparse.piece_index_.queries==0 && sparse.turret_piece_rows_.empty());
        mixed[200]=poses[2];
        mixed[511]=poses[0]; mixed[511].turret.reset();
        mixed[991]=poses[1]; mixed[991].hardpoint_turrets.clear();
        auto reference=turret_population(); GodotRenderer rr;
        assert(reference.pose_live_turrets(rr,mixed,{},nullptr));
        assert(sparse.pose_live_turrets(sr,mixed,{},&compact));
        assert((compact.batches==std::vector<std::size_t>{2,1}));
        assert(sparse.piece_index_.queries==3 && sparse.turret_piece_rows_.empty());
        assert(sr.uploads==rr.uploads && sr.uploads.size()==3 && sr.uploads[0].entity==20);
        same_contacts(sparse,reference);
        // Even a duplicate with no angles preserves the serial fallback.
        mixed[300].ship=1;
        assert(sparse.pose_live_turrets(sr,mixed,{},&compact) && compact.runs==2);
        // A hardpoint-only frame skips the empty ordinary phase and recovers after failure.
        const auto hp_only=std::span(mixed).subspan(511,1);
        auto hp=turret_population(); GodotRenderer hp_uploads;
        assert(!hp.pose_live_turrets(hp_uploads,hp_only,{},&failed));
        assert(hp_uploads.uploads.empty() && hp.turret_piece_rows_.empty());
        assert(hp.pose_live_turrets(hp_uploads,hp_only,{},&compact));
        assert(compact.runs==3 && compact.batches.back()==1 && hp_uploads.uploads.size()==2);

        // Independent transform blocks preserve holes and tail indices as the roster changes.
        auto transforms=turret_population(); Executor tiled(workers);
        assert(!transforms.prepare_live_transforms(mixed,failed));
        for(const auto count:{1025U,16U,17U,1U,0U,257U}) {
            const auto view=std::span(mixed).first(count);
            assert(transforms.prepare_live_transforms(view,tiled));
            assert(tiled.batches.back()==(count+15U)/16U && transforms.prepared_transforms_.size()==count);
            for(std::size_t i=0;i<count;++i)
                assert(transforms.prepared_transforms_[i]==transforms.live_transform(view[i]));
        }

        // Warm buffers survive changed request counts and a failed phase.
        const auto staged_capacity=t.turret_staged_[0].capacity();
        const auto staged_data=t.turret_staged_[0].data();
        for (const auto count : {1U,0U,3U}) {
            auto serial=turret_population(); GodotRenderer expected_rows,actual_rows;
            const auto subset=std::span(poses).first(count);
            assert(serial.pose_live_turrets(expected_rows,subset,{},nullptr));
            // Held poses reach the renderer later, all of them and in the same order.
            t.held_poses_.hold(true);
            assert(t.pose_live_turrets(actual_rows,subset,{},&executor));
            assert(actual_rows.uploads.empty() && t.held_poses_.empty()==expected_rows.uploads.empty());
            t.held_poses_.hold(false);
            assert(t.send_held_poses(actual_rows) && t.held_poses_.empty());
            if(count) {
                GodotRenderer refusing; refusing.fail_entity=expected_rows.uploads.front().entity;
                auto refused=turret_population(); refused.held_poses_.hold(true);
                assert(refused.pose_live_turrets(refusing,subset,{},&executor));
                assert(!refused.send_held_poses(refusing) && refused.held_poses_.empty() && !refused.failure_.empty());
            }
            assert(actual_rows.uploads==expected_rows.uploads);
            if(count) {
                // A clip's pose held for the same hull goes first, so the turret's stays; a throw leaves none waiting.
                const std::array<SpacePopulation::LiveClipPose,1> clips{{{0}}};
                auto direct=turret_population(),held=turret_population(); GodotRenderer now,later,throwing_rows;
                assert(direct.pose_live_turrets(now,subset,clips,&executor));
                const auto clip=GodotRenderer::prepare_skin_pose(held.contact_bones_[0]);
                held.held_poses_.hold(true);
                assert(held.held_poses_.take(10,100,clip));
                assert(held.pose_live_turrets(later,subset,clips,&executor) && later.uploads.empty());
                assert(held.send_held_poses(later) && later.uploads.size()==now.uploads.size()+1);
                assert(later.uploads.front().entity==10 && later.uploads.front().bones==bytes(*clip.bones));
                assert(std::equal(now.uploads.begin(),now.uploads.end(),later.uploads.begin()+1));
                const auto last=std::find_if(later.uploads.rbegin(),later.uploads.rend(),[](const auto& u) { return u.entity==10; });
                assert(last->bones!=later.uploads.front().bones);
                assert(held.held_poses_.take(10,100,clip));
                throwing_rows.throw_on_upload=true; bool threw=false;
                try { static_cast<void>(held.send_held_poses(throwing_rows)); } catch(const std::runtime_error&) { threw=true; }
                assert(threw && held.held_poses_.empty());
            }
            assert(t.turret_staged_[0].capacity()==staged_capacity);
            assert(t.turret_staged_[0].data()==staged_data);
        }
        GodotRenderer recovered;
        assert(interrupted.pose_live_turrets(recovered,poses,{},&executor));
        assert(recovered.uploads==turret_renderer.uploads);
        const auto idle_data=p.prepared_idle_.data();
        for (unsigned tick : {13U,14U}) {
            auto serial=idle_population(); GodotRenderer expected_rows,actual_rows;
            serial.pose_units(expected_rows,tick,nullptr);
            p.pose_units(actual_rows,tick,&executor);
            assert(actual_rows.uploads==expected_rows.uploads);
            same_contacts(p,serial);
            assert(p.prepared_idle_.data()==idle_data);
        }
        auto v=visibility_population(); v.refresh_instances(&executor); same_visibility(v,visibility);
        const auto counts_data=v.piece_counts_.data();
        v.live_defend_[0]=false; v.live_stealth_[1]=false;
        auto serial_visibility=visibility_population();
        serial_visibility.live_defend_[0]=false; serial_visibility.live_stealth_[1]=false;
        // Reset accumulated diagnostics equally before comparing the next frame.
        v.blast_meshes_shown_.clear(); v.shield_shells_shown_=v.stealth_shells_shown_=0;
        serial_visibility.refresh_instances(nullptr); v.refresh_instances(&executor);
        same_visibility(v,serial_visibility); assert(v.piece_counts_.data()==counts_data);
        {
            // HPT-07 / UA-12: the current socket hides its art on both a clone and a live ship.
            auto clone_population=[] {
                SpacePopulation p; p.live_shown_={true,true}; p.live_death_clone_={true,false};
                p.hardpoint_states_={{scene::HardpointState::intact}}; p.contact_bones_.resize(2);
                for(auto& bones:p.contact_bones_) bones.resize(3);
                p.contact_bones_[0][2].visible=false; p.contact_bones_[1][2].visible=false;
                for(unsigned ship=0;ship<2;++ship) {
                    SpacePopulation::Piece art; art.instance={ship+1,ship+500}; art.live=ship;
                    art.gate=SpacePopulation::HardpointGate{0,0,SpacePopulation::HardpointGate::Art::attached_model,2U};
                    p.pieces_.push_back(art);
                }
                return p;
            };
            auto serial_clone=clone_population(); serial_clone.refresh_instances(nullptr);
            assert(serial_clone.instances_.empty());
            auto worker_clone=clone_population(); worker_clone.refresh_instances(&executor); same_visibility(worker_clone,serial_clone);
            serial_clone.contact_bones_[1][2].visible=true; serial_clone.refresh_instances(nullptr);
            assert(serial_clone.instances_.size()==1 && serial_clone.instances_[0].entity_id==2);
            serial_clone.contact_bones_[0][2].visible=true; serial_clone.refresh_instances(nullptr);
            assert(serial_clone.instances_.size()==2);
            serial_clone.hardpoint_states_[0][0]=scene::HardpointState::destroyed;
            serial_clone.refresh_instances(nullptr);
            assert(serial_clone.instances_.empty());
        }
        {
            // WST-12: a cloaked ship keeps the second of two turrets that share one model file; everything else goes.
            auto cloaked_population=[] {
                SpacePopulation p; p.live_shown_={true}; p.live_stealth_={true};
                p.hardpoint_states_={{scene::HardpointState::intact,scene::HardpointState::intact,scene::HardpointState::intact}};
                p.decisions_={{{{"gun"},{"turret"},{"turret"}}}};
                for(unsigned i=0;i<4;++i) {
                    SpacePopulation::Piece piece; piece.instance={i+1,i+700}; piece.live=0; piece.cloak_hidden=true;
                    if(i<3) piece.gate=SpacePopulation::HardpointGate{0,i,SpacePopulation::HardpointGate::Art::attached_model};
                    p.pieces_.push_back(piece); // the last one is the hull
                }
                SpacePopulation::Piece shell; shell.instance={5,704}; shell.live=0; shell.cloak_shown=true; p.pieces_.push_back(shell);
                return p;
            };
            auto serial_cloak=cloaked_population(); serial_cloak.refresh_instances(nullptr);
            assert(serial_cloak.instances_.size()==2 && serial_cloak.instances_[0].entity_id==3 && serial_cloak.instances_[1].entity_id==5);
            auto worker_cloak=cloaked_population(); worker_cloak.refresh_instances(&executor); same_visibility(worker_cloak,serial_cloak);
            serial_cloak.hardpoint_states_[0][1]=scene::HardpointState::destroyed; serial_cloak.refresh_instances(nullptr);
            assert(serial_cloak.instances_.size()==1 && serial_cloak.instances_[0].entity_id==5);
            serial_cloak.live_stealth_[0]=false; serial_cloak.refresh_instances(nullptr);
            assert(serial_cloak.instances_.size()==3); // the two turrets that are left and the hull, without the shell of the cloak
            for(const auto& drawn:serial_cloak.instances_) assert(drawn.entity_id!=5);
            // A second ship that takes over the finished layout: its decision was copied before the models were attached.
            auto two=cloaked_population();
            two.live_shown_={true,true}; two.live_stealth_={true,true}; two.live_decisions_={0,1};
            two.hardpoint_turret_bindings_.resize(2); two.hardpoint_turret_bindings_[0][2];
            two.decisions_.push_back({{{""},{""},{""}}}); two.hardpoint_states_.push_back(two.hardpoint_states_[0]);
            for(unsigned i=0;i<3;++i) {
                auto piece=two.pieces_[i]; piece.instance.entity_id+=10; piece.live=1; piece.gate->decision=1; two.pieces_.push_back(piece);
            }
            two.reuse_attachments(1,0);
            assert(two.hardpoint_turret_bindings_[1].size()==1);
            const auto turrets=[&] {
                two.refresh_instances(nullptr); std::vector<std::uint64_t> ids;
                for(const auto& drawn:two.instances_) if(drawn.entity_id!=5) ids.push_back(drawn.entity_id);
                return ids;
            };
            assert((turrets()==std::vector<std::uint64_t>{3,13})); // each ship keeps its second turret
            two.hardpoint_states_[0][1]=scene::HardpointState::destroyed;
            assert((turrets()==std::vector<std::uint64_t>{13})); // the first one is gone on one ship only
        }
        auto fallback=visibility_population(); fallback.refresh_instances(&failed); same_visibility(fallback,visibility);
        fallback.pieces_.clear(); fallback.refresh_instances(&executor);
        assert(fallback.instances_.empty() && fallback.piece_visibility_.empty() && fallback.attachments_drawn_==0);
    }
}
'''
