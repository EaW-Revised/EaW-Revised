"""Run production clip preparation, retirement and reuse against engine-free stand-ins."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from native_cpp_fixture import compile_fixture, select_toolchain
from tests.presentation.renderer.pose_handover_harness import HARNESS as HANDOVER_HARNESS, slices
from tests.presentation.renderer.pose_threads_harness import HARNESS as POSE_HARNESS


def function(path, signature):
    source = (ROOT / path).read_text()
    start = source.index(signature)
    return source[start:source.index('\n}', source.index('{', start)) + 2]


HARNESS = r"""
#include "eawr/presentation/animation/land_treads.hpp"
#include "eawr/presentation/space/held_poses.hpp"
#include "eawr/sim/math/geometry.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>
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
struct FrameTimer { explicit FrameTimer(double*, bool = false) {} void finish() {} };
namespace sim { using EntityId = std::uint64_t; using AssetId = std::uint64_t;
inline constexpr EntityId invalid_entity_id = 0;
namespace math = eawr::sim::math;
struct RenderInstance { EntityId entity_id{}; AssetId asset_id{}; };
}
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
namespace assets {
struct Model {};
core::Result<int> load_animation(int, const std::string&) { return {1}; }
}
namespace scene { struct Placement { std::string object_id, model_path; }; }
struct ComposeContext { int filesystem{}; };
namespace animation {
namespace land_treads = eawr::presentation::animation::land_treads;
using Matrix = std::array<float, 16>;
struct BonePose { Matrix skin_asset{}, model_asset{}; bool visible = true; };
struct Pose { std::vector<BonePose> bones; };
struct ClipPosition { std::uint64_t position{}; std::uint32_t subdivisions = 1;
    friend bool operator==(const ClipPosition&, const ClipPosition&) = default; };
struct DeathFrame { ClipPosition position; float blend_from{}; bool shown = true; };
namespace clip_types { constexpr std::size_t idle = 0, attack_idle = 6; }
enum class DeathStart { removed, play };
DeathStart death_start(bool bound, bool) { return bound ? DeathStart::play : DeathStart::removed; }
struct Player {
    Player() = default;
    Player(Player&& other) noexcept : visible_end(other.visible_end), skeleton(other.skeleton), samples(other.samples.load()) {}
    static core::Result<Player> create(const assets::Model&, const int*) { return {Player{}}; }
    float frames_per_second() const { return 1.0F; }
    bool visible_end{};
    int skeleton{};
    std::size_t bone_count() const { return 2; }
    bool blend_compatible(const Player& other) const { return skeleton == other.skeleton; }
    core::Result<int> layer_position(std::uint64_t, std::uint32_t, Pose&) const { return {0}; }
    core::Result<int> sample_transition(std::uint64_t, std::uint32_t, std::span<const BonePose> previous,
                                       float weight, Pose& output) const {
        assert(weight == 1.0F);
        output.bones.assign(previous.begin(), previous.end());
        return {0};
    }
    mutable std::atomic<int> samples{};
    std::uint32_t playable_frames() const { return 3; }
    core::Result<int> sample_position(std::uint64_t position, std::uint32_t subdivisions, Pose& output) const;
    core::Result<int> sample_blend(std::uint64_t, const Player&, std::uint64_t, std::uint32_t, float, Pose&) const { return {}; }
    static Matrix identity_matrix() noexcept { return {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1}; }
    core::Result<int> apply_bone_transform(Pose&, std::size_t, const Matrix&) const { return {0}; }
};
core::Result<Pose> sample_death_frame(const Player& player, const DeathFrame& frame) {
    ++player.samples;
    Pose pose; pose.bones.resize(2);
    // The root is always visible but weights no geometry. Middle pose hides
    // the piece transiently; end visibility belongs to the authored variant.
    pose.bones[1].visible = frame.position.position >= 3 * frame.position.subdivisions
        ? player.visible_end : frame.position.position != frame.position.subdivisions;
    for (auto& bone : pose.bones) { bone.skin_asset.fill(1.0F); bone.model_asset.fill(1.0F); }
    return {std::move(pose)};
}
core::Result<int> Player::sample_position(std::uint64_t position, std::uint32_t subdivisions, Pose& output) const {
    auto pose = sample_death_frame(*this, {{position, subdivisions}, 0.0F});
    output.bones.assign(pose.value().bones.begin(), pose.value().bones.end());
    return {0};
}

}
namespace particles {
namespace lane { inline void guard_main() {} }
class StepExecutor {
public:
    virtual ~StepExecutor() = default;
    virtual bool run(std::size_t, const std::function<void(std::size_t)>&) const = 0;
};
}
struct Executor : particles::StepExecutor {
    unsigned count; mutable unsigned runs{}; bool fail{};
    explicit Executor(unsigned workers) : count(workers) {}
    bool run(std::size_t size, const std::function<void(std::size_t)>& task) const override {
        ++runs;
        if (fail) { if (size) task(0); return false; }
        std::vector<std::thread> jobs;
        for (unsigned worker = 0; worker < count; ++worker)
            jobs.emplace_back([&, worker] { for (auto i = worker; i < size; i += count) task(i); });
        for (auto& job : jobs) job.join();
        return true;
    }
};
struct GodotRenderer {
    std::map<sim::EntityId, std::array<float,2>> offsets;
    unsigned writes{};
    void set_tread_offset(sim::EntityId entity, std::array<float,2> value) {
        ++writes;
        offsets[entity] = value;
    }
    std::map<sim::EntityId, float> submitted, influence;
    std::map<sim::AssetId, std::vector<std::uint8_t>> usage;
    std::set<sim::EntityId> instances, palettes;
    std::map<sim::EntityId, std::array<float,3>> colours;
    std::vector<sim::AssetId> released;
    std::vector<sim::EntityId> uploads;
    std::span<const std::uint8_t> skin_geometry_bones_view(sim::AssetId id) const {
        const auto found = usage.find(id); return found == usage.end() ? std::span<const std::uint8_t>{} : found->second;
    }
    struct PreparedSkinPose {
        std::vector<animation::BonePose> bones;
        explicit operator bool() const noexcept { return !bones.empty(); }
    };
    static inline std::atomic<unsigned> preparations{};
    static PreparedSkinPose prepare_skin_pose(std::span<const animation::BonePose> bones) {
        ++preparations;
        return {std::vector<animation::BonePose>(bones.begin(), bones.end())};
    }
    core::Result<int> set_prepared_skin_pose(sim::EntityId entity, sim::AssetId asset, const PreparedSkinPose& pose) {
        return set_skin_pose(entity, asset, pose.bones);
    }
    core::Result<int> set_skin_pose(sim::EntityId entity, sim::AssetId, std::span<const animation::BonePose> bones) {
        submitted[entity] = bones[1].skin_asset[12];
        influence[entity] = bones[1].visible ? bones[1].skin_asset[0] : 0.0F;
        palettes.insert(entity); uploads.push_back(entity); return {0};
    }
    void forget_instance_pose(sim::EntityId id) { instances.erase(id); palettes.erase(id); colours.erase(id); }
    void set_unit_colorization(sim::EntityId id, std::array<float,3> value) { colours[id] = value; }
    int release(sim::AssetId id) { released.push_back(id); return 0; }
    std::vector<int> resources() const { return {}; }
};
void prune_effect_clock_assets(std::vector<sim::AssetId>&, const std::vector<int>&) {}
struct SpacePopulation {
    __LIVE_CLIP_BINDINGS__
    std::map<std::string, std::string> live_clip_status_;
    std::optional<std::size_t> bind_composed_clip(ComposeContext&, const scene::Placement&, const assets::Model&,
                                                 const std::string&, bool = false);
    struct LivePose { std::optional<int> turret{}; };
    struct LiveClipPose { std::size_t ship{}; animation::ClipPosition position{}; float blend_from{}; bool alternate{};
        std::optional<std::size_t> land_type{}, outgoing_land_type{}; animation::ClipPosition outgoing_position{}; float land_blend{};
        std::optional<std::size_t> land_layer{}; animation::ClipPosition layer_position{}; bool effects{};
        std::optional<std::size_t> power_type{};
        std::span<const animation::BonePose> last_stance{};
        std::optional<std::size_t> holster_bone{}; std::array<float, 3> holster_offset{}; };
    struct GatedInstance {
        sim::RenderInstance instance; std::optional<std::size_t> live;
        std::optional<std::array<std::uint8_t,3>> colour;
    };
    struct LiveClipInstance { std::size_t ship{}; sim::EntityId entity{}; sim::AssetId asset{};
        std::int32_t skin_attachment{-1}; };
    struct AnimatedInstance { sim::EntityId entity{}; sim::AssetId asset{}; std::size_t idle{}; };
    struct HeldClip { animation::ClipPosition position; std::vector<animation::BonePose> bones; bool hidden{}; };
    struct ParkedShip { std::vector<GatedInstance> pieces; std::vector<LiveClipInstance> clips;
        std::vector<AnimatedInstance> animated; };
    struct PreparedLiveClip {
        const animation::Player* player{}; bool terminal{}, cached{}, hidden{}, consumed{};
        std::span<const std::size_t> clips;
        std::vector<std::pair<std::span<const std::uint8_t>, std::int32_t>> geometry;
        animation::Pose sample;
        bool pose{}; GodotRenderer::PreparedSkinPose palette; std::string failure;
        GodotRenderer::PreparedSkinPose visible_skin, hidden_skin;
        double fighter_sample_ms{}, fighter_palette_ms{};
    };
    eawr::presentation::space::HeldPoses<sim::EntityId, sim::AssetId, GodotRenderer::PreparedSkinPose> held_poses_;
    std::vector<PreparedLiveClip> prepared_clips_;
    std::vector<std::uint8_t> diagnostic_fighters_;
    std::vector<std::size_t> active_clips_;
    std::span<const LiveClipPose> pending_clip_poses_;
    void prepare_live_clip(std::size_t);
    bool arrival_sample{};
    void schedule_arrival_sample() { arrival_sample = true; }

    struct Index {
        std::vector<std::vector<std::size_t>> pieces_, clips_;
        void reset_opacity(std::size_t) {}
        std::span<const std::size_t> pieces(std::size_t ship) const { return pieces_[ship]; }
        std::span<const std::size_t> clips(std::size_t ship) const { return clips_[ship]; }
    } piece_index_;
    std::vector<bool> live_retired_, live_death_clone_, live_shown_;
    struct Track {
        sim::EntityId piece{};
        std::uint32_t mesh{};
        animation::land_treads::Drive drive{};
        animation::land_treads::Motion motion{};
    };
    std::map<std::size_t, std::vector<Track>> land_treads_;
    struct Ship { sim::EntityId live_entity{}; };
    void pose_land_treads(GodotRenderer&);
    std::vector<std::set<std::uint32_t>> live_script_hidden_meshes_;
    std::vector<std::optional<sim::math::Mat3x4>> live_transforms_;
    std::vector<std::optional<std::size_t>> live_clips_, live_alternate_clips_;
    struct CapturePointClips { std::shared_ptr<const animation::Player> current; };
    std::map<std::size_t, CapturePointClips> capture_clips_;
    std::map<std::size_t, std::size_t> base_power_clips_;
    std::vector<std::shared_ptr<const animation::Player>> clips_;
    std::vector<std::vector<animation::BonePose>> contact_bones_;
    std::vector<std::uint8_t> clip_effects_;
    std::map<sim::EntityId,std::size_t> contact_live_ships_;
    std::vector<sim::EntityId> contact_ship_entity_;
    std::vector<GatedInstance> pieces_;
    std::vector<LiveClipInstance> live_clip_instances_;
    std::vector<AnimatedInstance> animated_instances_;
    std::map<std::size_t,HeldClip> held_clips_;
    std::map<std::size_t,ParkedShip> parked_ships_;
    std::vector<sim::AssetId> uploaded_, effect_clock_assets_;
    std::map<sim::AssetId,int> passes_;
    std::uint64_t live_clip_hidden_bones_{}, live_clip_poses_{};
    std::size_t live_released_assets_{};
    std::string failure_;
    const animation::Player* live_clip(std::size_t, bool = false) const noexcept;
    using Placement = Ship;
    const animation::Player* base_power_clip(std::size_t ship, std::size_t type) const {
        const auto found = base_power_clips_.find(ship);
        return found != base_power_clips_.end() && found->second == type ? live_clip(ship) : nullptr;
    }
    struct Options { std::vector<Placement> placed_ships; } options_;
    std::set<std::size_t> bound;
    const animation::Player* land_clip(std::size_t ship, std::size_t type) const {
        return bound.contains(type) ? live_clip(ship) : nullptr;
    }
    __STANCE__
    std::span<const animation::BonePose> land_death_source(sim::EntityId, std::size_t, std::size_t, std::size_t) const noexcept;
    bool send_held_poses(GodotRenderer&);
    void rebuild_piece_index() {
        piece_index_.pieces_.assign(live_clips_.size(), {}); piece_index_.clips_.assign(live_clips_.size(), {});
        for (std::size_t i = 0; i < pieces_.size(); ++i) piece_index_.pieces_[*pieces_[i].live].push_back(i);
        for (std::size_t i = 0; i < live_clip_instances_.size(); ++i) piece_index_.clips_[live_clip_instances_[i].ship].push_back(i);
    }
    void refresh_instances() {}
    bool pose_live_clips(GodotRenderer&, std::span<const LiveClipPose>, const particles::StepExecutor* = nullptr);
    bool live_clip_terminal_hidden(std::size_t) const noexcept;
    std::span<const animation::BonePose> terminal_clip_bones(std::size_t) const noexcept;
    std::span<const animation::BonePose> held_clip_bones(std::size_t, animation::ClipPosition, float) const noexcept;
    void retire_live_ship(GodotRenderer&, std::size_t, bool = false);
    void restore_live_ship(GodotRenderer&, std::size_t);
};
using BattleScene = SpacePopulation;
struct LiveSessionView {
    struct DeathClone { std::size_t ship{}; bool remove_upon_death{}, infantry_copy{}; std::string clip; };
    struct { bool land{}; } options_;
    struct ActiveClone { sim::EntityId unit{}, death_tick{}; BattleScene::LivePose pose{};
        std::optional<std::uint64_t> hidden_since{}; std::vector<animation::BonePose> last_stance{}; };
    std::map<sim::EntityId, DeathClone> death_clones_;
    std::vector<ActiveClone> active_clones_, retiring_clones_;
    std::vector<std::string> retired_clone_rows_;
    double presented_tick_{};
    std::string json(const char* text) { return text; }
    void retire_clones(BattleScene&, GodotRenderer&) {}
    void record_death_sounds(ActiveClone&, const std::string&, const animation::ClipPosition&) {}
    void record_wreck_end(const BattleScene&, const ActiveClone&) {}
    std::optional<animation::DeathFrame> clone_death_frame(const DeathClone&, const animation::Player*, std::uint64_t tick) {
        return animation::DeathFrame{{tick,1}, tick == 0 ? 1.0F : 0.0F};
    }
    void compose_frame_wrecks(BattleScene&, GodotRenderer&, std::vector<BattleScene::LivePose>&,
                              std::vector<BattleScene::LiveClipPose>&);
};
__FUNCTIONS__
void shared_wreck_clips() {
    SpacePopulation p;
    GodotRenderer renderer;
    ComposeContext context;
    assets::Model model;
    const scene::Placement wreck{"wreck", "wreck.alo"};
    const auto bind = [&](const std::string& path) { return p.bind_composed_clip(context, wreck, model, path); };
    for (std::size_t ship = 0; ship < 2; ++ship) {
        p.live_clips_.push_back(bind("primary.ala"));
        p.live_alternate_clips_.push_back(bind("alternate.ala"));
        p.pieces_.push_back({{ship + 10, 100}, ship, std::nullopt});
        p.live_clip_instances_.push_back({ship, ship + 10, 100});
    }
    p.live_retired_.resize(2, false);
    p.live_death_clone_.resize(2, true);
    p.live_shown_.resize(2, true);
    p.live_transforms_.resize(2);
    p.contact_bones_.resize(2);
    p.rebuild_piece_index();
    const auto* primary = p.live_clip(0);
    const auto* alternate = p.live_clip(0, true);
    assert(primary && alternate && primary != alternate);
    assert(p.live_clip(1) == primary && p.live_clip(1, true) == alternate);

    LiveSessionView view;
    view.death_clones_[51] = {1, true};
    view.active_clones_.push_back({51, 1});
    const auto frame = [&](std::uint64_t tick) {
        view.presented_tick_ = tick;
        std::vector<BattleScene::LivePose> live;
        std::vector<BattleScene::LiveClipPose> clips;
        view.compose_frame_wrecks(p, renderer, live, clips);
        assert(live.size() == 1 && clips.size() == 1);
        assert(clips.front().ship == 1 && clips.front().position.position == tick);
    };
    frame(1);
    p.retire_live_ship(renderer, 0, false);
    assert(!p.live_clip(0) && !p.live_clip(0, true));
    frame(2);
    assert(p.live_clip(1) == primary && p.live_clip(1, true) == alternate);
    const auto later = bind("primary.ala");
    const auto later_alternate = bind("alternate.ala");
    assert(later && p.clips_[*later].get() == primary);
    assert(later_alternate && p.clips_[*later_alternate].get() == alternate);
}

void tread_frames() {
    SpacePopulation p;
    GodotRenderer r;
    using F = sim::math::Fixed;
    sim::math::Mat3x4 transform;
    transform.rows[0][1] = F::from_raw(-F::scale); // -Y points along world X
    transform.rows[1][0] = F::from_raw(F::scale);
    p.options_.placed_ships = {{100}, {101}};
    p.live_transforms_ = {transform, transform};
    p.live_retired_ = {false, false};
    p.live_shown_ = {true, true};
    p.live_script_hidden_meshes_.resize(2);
    p.land_treads_[0] = {{8, 1, {1, 0.125}}, {9, 2, {-1, 0.125}}};
    p.land_treads_[1] = {{18, 1, {1, 0.125}}, {19, 2, {-1, 0.125}}};
    p.pose_land_treads(r);
    p.live_transforms_[0]->rows[0][3] = F::from_raw(F::scale);
    p.pose_land_treads(r);
    p.pose_land_treads(r);
    assert(r.writes == 6 && r.offsets.size() == 4);
    assert(r.offsets.at(8)[0] == 0.125F && r.offsets.at(9)[0] == 0.125F);
    assert(r.offsets.at(18)[0] == 0 && r.offsets.at(19)[0] == 0);
    p.live_shown_[0] = false;
    p.live_transforms_[0]->rows[0][3] = F::from_raw(10 * F::scale);
    p.pose_land_treads(r);
    assert(r.writes == 6);
    p.live_shown_[0] = true;
    p.pose_land_treads(r);
    assert(r.offsets.at(8)[0] == 0.125F);
    p.live_transforms_[0]->rows[0][0] = F::from_raw(-F::scale);
    p.live_transforms_[0]->rows[1][0] = {};
    p.live_transforms_[0]->rows[0][1] = {};
    p.live_transforms_[0]->rows[1][1] = F::from_raw(-F::scale);
    p.pose_land_treads(r);
    const double arc = 0.125 * std::acos(-1.0) / 2;
    assert(std::abs(r.offsets.at(8)[0] - (1.125 - arc)) < 1e-6);
    assert(std::abs(r.offsets.at(9)[0] - (0.125 + arc)) < 1e-6);
    p.live_script_hidden_meshes_[0].insert(1);
    p.live_transforms_[0]->rows[1][3] = F::from_raw(F::scale);
    p.pose_land_treads(r);
    assert(std::abs(r.offsets.at(8)[0] - (1.125 - arc)) < 1e-6);
    assert(std::abs(r.offsets.at(9)[0] - (0.25 + arc)) < 1e-6);
    p.live_script_hidden_meshes_[0].clear();
    p.options_.placed_ships[0].live_entity = 102;
    p.pose_land_treads(r);
    assert(r.offsets.at(8)[0] == 0 && r.offsets.at(9)[0] == 0);
}
int main() {
    tread_frames();
    shared_wreck_clips();
    for (const unsigned workers : {1,2,4,8}) {
        Executor executor(workers); SpacePopulation population; GodotRenderer renderer;
        population.live_retired_.resize(260, false); population.live_death_clone_.resize(260, true);
        population.live_shown_.resize(260, true); population.live_transforms_.resize(260, sim::math::Mat3x4{});
        population.live_alternate_clips_.resize(260); population.contact_bones_.resize(260);
        for (std::size_t ship = 0; ship < 260; ++ship) {
            auto player = std::make_shared<animation::Player>(); player->visible_end = ship == 1;
            population.clips_.push_back(player); population.live_clips_.push_back(ship);
            population.pieces_.push_back({{ship+10, ship+100}, ship, std::array<std::uint8_t,3>{10,20,30}});
            population.live_clip_instances_.push_back({ship,ship+10,ship+100});
            population.uploaded_.push_back(ship+100); renderer.usage[ship+100] = {0,1};
            renderer.instances.insert(ship+10); population.contact_live_ships_[ship+1000] = ship;
            population.contact_ship_entity_.push_back(ship+1000);
        }
        // Unknown/unskinned extra geometry must veto terminal retirement.
        population.pieces_.push_back({{9999,99999}, 3, std::nullopt});
        population.rebuild_piece_index();
        std::vector<SpacePopulation::LiveClipPose> requests{{0,{3,1},0,false}, {1,{3,1},0,false},
            {2,{1,1},0,false}, {3,{3,1},0,false}, {4,{3,1},0.1F,false}};
        for (std::size_t ship = 5; ship < 260; ++ship) requests.push_back({ship,{3,1},0,false});
        assert(population.pose_live_clips(renderer, requests, &executor));
        assert(executor.runs == 1);
        const auto clean = [&] {
            assert(population.pending_clip_poses_.empty() && population.active_clips_.empty());
            for (const auto& row : population.prepared_clips_)
                assert(!row.player && !row.pose && row.clips.empty() && row.geometry.empty() && row.sample.bones.empty());
        };
        clean();
        assert(population.live_clip_terminal_hidden(0));
        assert(!population.live_clip_terminal_hidden(1)); // visible end pose
        assert(!population.live_clip_terminal_hidden(2)); // transient mid-clip hide
        assert(!population.live_clip_terminal_hidden(3)); // unposed/static extra geometry
        assert(!population.live_clip_terminal_hidden(4)); // blend still active
        {
            // Held clip poses outlive the frame's scratch. The first terminal pose arrives although the next frame, which
            // samples and uploads nothing for it, is already the cached one.
            Executor hands(workers); SpacePopulation late = population; GodotRenderer now = renderer, later = renderer;
            for (auto& clip : late.clips_) clip = std::make_shared<animation::Player>();
            SpacePopulation direct = late; late.held_clips_.clear(); direct.held_clips_.clear();
            for (auto* r : {&now, &later}) { r->uploads.clear(); r->submitted.clear(); }
            assert(direct.pose_live_clips(now, requests, &hands));
            late.held_poses_.hold(true);
            assert(late.pose_live_clips(later, requests, &hands));
            assert(later.uploads.empty() && late.pending_clip_poses_.empty() && late.active_clips_.empty());
            for (const auto& row : late.prepared_clips_) assert(!row.player && !row.pose && row.sample.bones.empty());
            late.held_poses_.hold(false);
            assert(late.send_held_poses(later) && late.held_poses_.empty());
            assert(later.uploads == now.uploads && later.submitted == now.submitted && later.uploads.size() >= 260);
            const auto sent = later.uploads.size();
            late.held_poses_.hold(true);
            assert(late.pose_live_clips(later, std::span(requests).first(2), &hands));
            late.held_poses_.hold(false);
            assert(late.held_poses_.empty() && late.send_held_poses(later) && later.uploads.size() == sent);
            assert(later.palettes.contains(10) && later.submitted.at(10) == now.submitted.at(10));
        }
        const auto* bone_data = population.prepared_clips_[2].sample.bones.data();
        const auto bone_capacity = population.prepared_clips_[2].sample.bones.capacity();
        const auto* geometry_data = population.prepared_clips_[0].geometry.data();
        const auto uploads = renderer.uploads.size();
        const auto* scratch = population.prepared_clips_.data();
        assert(scratch != nullptr && population.prepared_clips_.capacity() >= 260);
        assert(population.pose_live_clips(renderer, {}, &executor));
        assert(population.prepared_clips_.data() == scratch && executor.runs == 1);

        const auto* retained = population.live_clip(0);
        assert(population.pose_live_clips(renderer, std::span(requests).first(2), &executor));
        assert(retained->samples == 1 && population.live_clip(1)->samples == 1);
        assert(population.prepared_clips_.data() == scratch && executor.runs == 1);
        assert(renderer.uploads.size() == uploads); // held poses do not cross renderer API
        clean();
        assert(population.prepared_clips_[2].sample.bones.data() == bone_data);
        assert(population.pose_live_clips(renderer, requests, &executor));
        clean();
        assert(population.prepared_clips_[2].sample.bones.data() == bone_data);
        assert(population.prepared_clips_[2].sample.bones.capacity() == bone_capacity);
        assert(population.prepared_clips_[0].geometry.data() == geometry_data);
        Executor failed(workers); failed.fail = true;
        assert(!population.pose_live_clips(renderer, requests, &failed));
        clean();
        assert(population.pose_live_clips(renderer, requests, &executor));
        clean();
        assert(population.held_clip_bones(0,{3,1},0).size() == 2);
        assert(population.held_clip_bones(0,{1,1},0).empty()); // catch-up reads its own sample
        population.animated_instances_.push_back({10,100,0});
        population.land_treads_[0] = {{10, 0, {1, 0.125}, {1000, {}, 0.875}}};
        population.retire_live_ship(renderer, 0, true);
        assert(population.live_retired_[0] && population.contact_bones_[0].empty());
        assert(population.animated_instances_.empty());
        const auto before_retired = retained->samples.load();
        assert(population.pose_live_clips(renderer, std::span(requests).first(1), &executor));
        assert(retained->samples == before_retired && population.contact_bones_[0].empty());
        assert(!population.contact_live_ships_.contains(1000) && !population.live_transforms_[0]);
        assert(population.contact_ship_entity_[0] == sim::invalid_entity_id && population.contact_ship_entity_[1] == 1001);
        assert(!renderer.instances.contains(10) && !renderer.palettes.contains(10));
        assert(population.piece_index_.pieces(0).empty() && population.piece_index_.clips(0).empty());
        assert(!population.live_clip_terminal_hidden(0) && renderer.released.empty());
        population.restore_live_ship(renderer, 0);
        const auto& track = population.land_treads_.at(0).at(0);
        assert(track.motion.phase == 0 && track.motion.owner == 0 && track.drive.cycles == 0.125);
        assert(!population.live_retired_[0] && population.piece_index_.pieces(0).size() == 1);
        assert(population.animated_instances_.size() == 1 && population.arrival_sample);
        assert(renderer.colours.at(10)[0] == 10.0F / 255.0F);
        requests[0].position = {0,1};
        assert(population.pose_live_clips(renderer, std::span(requests).first(1), &executor));
        assert(retained->samples == 2 && !population.live_clip_terminal_hidden(0));
        // A later retirement drops this slot and its upload. Both clip indices can be
        // shared by other soldiers, including one whose fall starts after this retirement.
        population.live_clips_[2] = population.live_clips_[0];
        population.live_alternate_clips_[0] = population.live_clips_[1];
        const auto* alternate = population.live_clip(1);
        population.retire_live_ship(renderer, 0, false);
        assert(population.land_treads_.empty());
        assert(renderer.released == std::vector<sim::AssetId>{100} && !population.live_clip(0));
        assert(!population.live_alternate_clips_[0] && population.live_clip(1) == alternate);
        assert(population.live_clip(2) == retained);
        assert(population.pose_live_clips(renderer, std::span(requests).subspan(2, 1), &executor));
        assert(retained->samples == 3 && population.contact_bones_[2].size() == 2);
        // Sampling remains necessary for contacts even with no palette consumer.
        SpacePopulation contacts; GodotRenderer unused;
        auto contact_player = std::make_shared<animation::Player>();
        contacts.clips_.push_back(contact_player); contacts.live_clips_ = {0};
        contacts.live_alternate_clips_.resize(1); contacts.live_retired_ = {false};
        contacts.live_death_clone_ = {false}; contacts.live_shown_ = {true};
        contacts.contact_bones_.resize(1); contacts.rebuild_piece_index();
        const SpacePopulation::LiveClipPose contact_request{0,{1,1},0,false};
        const auto preparations = GodotRenderer::preparations.load();
        assert(contacts.pose_live_clips(unused, std::span(&contact_request,1), &executor));
        assert(contact_player->samples == 1 && contacts.contact_bones_[0].size() == 2);
        assert(unused.uploads.empty() && GodotRenderer::preparations == preparations);
        // One-worker admission uses the BASE serial upload and retains its buffers.
        contacts.live_clip_instances_.push_back({0,42,100});
        contacts.rebuild_piece_index();
        const auto capacity = contacts.prepared_clips_.capacity();
        assert(contacts.pose_live_clips(unused, std::span(&contact_request,1), nullptr));
        assert(contact_player->samples == 2 && unused.uploads == std::vector<sim::EntityId>{42});
        assert(GodotRenderer::preparations == preparations && contacts.prepared_clips_.capacity() == capacity);

        // A rigid attachment disappears while the same bone still weights a
        // visible skin. A second skin connected to the hidden bone vanishes
        // as a whole. Catch restores all three without changing the source.
        contacts.live_clip_instances_.push_back({0,45,103,2});
        contacts.live_clip_instances_.push_back({0,46,104,1});
        contacts.rebuild_piece_index();
        for (const bool threaded : {false,true}) {
            auto request = contact_request;
            auto source_pose = contacts.contact_bones_[0];
            source_pose[1].visible = false;
            source_pose.push_back(source_pose.front()); // visible hand
            request.last_stance = source_pose;
            request.blend_from = 1.0F;
            const auto pose = [&] {
                assert(contacts.pose_live_clips(unused, std::span(&request,1), threaded ? &executor : nullptr));
            };
            pose();
            assert(!contacts.contact_bones_[0][1].visible && contacts.contact_bones_[0][1].skin_asset[0] == 1.0F);
            assert(unused.influence.at(42) == 0.0F && unused.influence.at(45) == 1.0F);
            assert(unused.influence.at(46) == 0.0F && unused.submitted.at(46) == 0.0F);
            source_pose[1].visible = true;
            pose();
            for (const auto id : {42U,45U,46U}) assert(unused.influence.at(id) == 1.0F);
        }
        contacts.contact_bones_[0].resize(2);

        // A visible member is lost while posing. Only that occupant and skeleton can seed the copy.
        contacts.options_.placed_ships.push_back({51});
        contacts.bound = {5};
        assert(!contacts.land_stance(0)); // ATTACK is not a standing fallback
        contacts.bound.insert(6);
        assert(contacts.land_stance(0) == 6);
        contacts.bound.insert(0);
        assert(contacts.land_stance(0) == 0);
        contacts.live_clips_.push_back(1);
        auto copy = std::make_shared<animation::Player>();
        contacts.clips_.push_back(copy);
        contacts.live_death_clone_.push_back(true); contacts.live_retired_.push_back(false);
        contacts.contact_bones_.resize(2);
        contacts.contact_bones_[0][1].visible = true;
        contacts.contact_bones_[0][1].skin_asset[12] = 8.0F;
        contacts.live_shown_[0] = false;
        assert(contacts.land_death_source(51,0,5,1).empty());
        contacts.live_shown_[0] = true;
        assert(contacts.land_death_source(50,0,5,1).empty());
        copy->skeleton = 1;
        assert(contacts.land_death_source(51,0,5,1).empty()); // equal bone counts
        copy->skeleton = 0;
        const auto source = contacts.land_death_source(51,0,5,1);
        assert(source.size() == 2);
        LiveSessionView view;
        view.death_clones_[51] = {1,false,true};
        view.active_clones_.push_back({51,1});
        view.active_clones_.front().last_stance.assign(source.begin(),source.end());
        contacts.contact_bones_[0].clear(); // old slot no longer provides the pose
        contacts.live_clip_instances_.push_back({1,43,101});
        contacts.live_clip_instances_.push_back({1,44,102});
        contacts.rebuild_piece_index();
        std::vector<BattleScene::LiveClipPose> clips;
        std::vector<BattleScene::LivePose> live;
        view.compose_frame_wrecks(contacts,unused,live,clips);
        assert(clips.size() == 1 && clips.front().blend_from == 1.0F);
        assert(contacts.pose_live_clips(unused,clips,&executor));
        assert(unused.submitted.at(43) == 8.0F && unused.submitted.at(44) == 8.0F);
        assert(contacts.contact_bones_[1][1].skin_asset[12] == 8.0F);
        unused.submitted.clear();
        assert(contacts.pose_live_clips(unused,clips,nullptr));
        assert(unused.submitted.at(43) == 8.0F && unused.submitted.at(44) == 8.0F);
        clips.clear(); view.presented_tick_ = 1;
        view.compose_frame_wrecks(contacts,unused,live,clips);
        assert(clips.front().last_stance.empty() && view.active_clones_.front().last_stance.empty());
        clips.clear(); view.presented_tick_ = 0;
        view.compose_frame_wrecks(contacts,unused,live,clips);
        assert(clips.front().blend_from == 0.0F); // no stance, sample DIE directly
        clips.clear(); view.death_clones_[51].infantry_copy = false;
        view.compose_frame_wrecks(contacts,unused,live,clips);
        assert(clips.front().blend_from == 1.0F && clips.front().last_stance.empty());
    }
}
"""


EMITTER_HARNESS = r"""
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <vector>
#include <utility>
namespace animation { struct BonePose { bool visible = true; }; }
struct Life {
    std::optional<int> attached;
    std::vector<int> drains;
    static inline std::vector<int> released;
    auto active() const { return attached; }
    const auto& draining() const { return drains; }
    int release_all() {
        released.insert(released.end(), drains.begin(), drains.end());
        if (attached) released.push_back(*attached);
        attached.reset(); drains.clear(); return 0;
    }
};
struct Registry {
    std::set<int> ended, loops;
    bool exhausted(int handle) const { return !loops.contains(handle) && ended.contains(handle); }
};
struct UnitEmitters {
    struct CloneProxy { std::size_t bone{}; std::optional<Life> life; std::optional<int> last; };
    struct Ship { std::vector<CloneProxy> clone; bool clone_planned = true; };
    std::vector<Ship> ships_;
    std::vector<CloneProxy> clone_orphans_;
    Registry registry;
    Registry* registry_ = &registry;
    void orphan_clone(Ship&);
    bool retire_clone(std::size_t, std::span<const animation::BonePose>);
};
__FUNCTIONS__
int main() {
    UnitEmitters emitters;
    emitters.ships_.resize(1);
    emitters.ships_[0].clone = {{0,Life{10,{}},123}, {1,Life{std::nullopt,{11}},456},
        {1,Life{std::nullopt,{}},789}};
    std::vector<animation::BonePose> bones{{true},{false}};
    assert(!emitters.retire_clone(0,bones)); // visible burning effect must keep its owner
    assert(emitters.clone_orphans_.empty() && emitters.ships_[0].clone.size() == 3);
    bones[0].visible = false;
    assert(emitters.retire_clone(0,bones));
    assert(emitters.ships_[0].clone.empty() && !emitters.ships_[0].clone_planned);
    assert(emitters.clone_orphans_.size() == 2); // empty terminal lifecycle discarded
    assert(emitters.clone_orphans_[0].last == 123 && emitters.clone_orphans_[1].last == 456);
    assert(emitters.clone_orphans_[0].life->active() == 10);
    assert(emitters.clone_orphans_[1].life->draining() == std::vector<int>{11});
    assert(!emitters.retire_clone(0,bones)); // unplanned reused slot cannot suppress a future birth

    // Exhausted visible effects no longer pin terminal hidden geometry. Keep
    // hidden drains on their original orphan path with their last frame.
    emitters.ships_[0].clone_planned = true;
    emitters.ships_[0].clone = {{0,Life{20,{21}},100}, {1,Life{std::nullopt,{22}},200}};
    bones[0].visible = true;
    emitters.registry.ended = {20};
    assert(!emitters.retire_clone(0,bones)); // live child/drain still needs its owner
    assert(emitters.ships_[0].clone[0].life->active() == 20);
    assert(emitters.clone_orphans_.size() == 2); // failed approval changes nothing
    assert(Life::released.empty());
    emitters.registry.ended.insert(21);
    assert(emitters.retire_clone(0,bones));
    assert(emitters.ships_[0].clone.empty() && !emitters.ships_[0].clone_planned);
    assert(emitters.clone_orphans_.size() == 3);
    assert(emitters.clone_orphans_.back().last == 200);
    assert(emitters.clone_orphans_.back().life->draining() == std::vector<int>{22});
    assert((std::multiset<int>(Life::released.begin(), Life::released.end()) == std::multiset<int>{20,21}));
    Life::released.clear();

    emitters.ships_[0].clone_planned = true;
    emitters.ships_[0].clone = {{0,Life{std::nullopt,{}},100}};
    assert(!emitters.retire_clone(0,bones)); // no generation yet: do not lose a future birth
    emitters.ships_[0].clone = {{0,Life{30,{}},100}};
    assert(!emitters.retire_clone(0,bones)); // live finite effect
    // Registry semantics (including empty intervals and looping roots) are
    // exercised with real systems in render_batch_tests.cpp:586-619.
    emitters.registry.ended.insert(40);
    emitters.registry.loops.insert(40);
    emitters.ships_[0].clone = {{0,Life{40,{}},100}};
    assert(!emitters.retire_clone(0,bones)); // an empty looping root never exhausts
    assert(Life::released.empty());
    emitters.ships_[0].clone = {{bones.size(),Life{40,{}},100}};
    emitters.registry.loops.clear(); // even proven exhaustion cannot validate a missing bone
    assert(!emitters.retire_clone(0,bones));
    assert(Life::released.empty());
    emitters.ships_[0].clone = {{0,Life{30,{}},100}};
    emitters.registry.ended.insert(30);
    emitters.ships_[0].clone.push_back({0,Life{31,{}},200});
    assert(!emitters.retire_clone(0,bones)); // another proxy can veto without releasing the first
    assert(emitters.ships_[0].clone[0].life->active() == 30);
    assert(Life::released.empty());
    emitters.registry.ended.insert(31);
    assert(emitters.retire_clone(0,bones));
    assert(emitters.clone_orphans_.size() == 3); // no empty exhausted effects moved to drains
    assert((std::multiset<int>(Life::released.begin(), Life::released.end()) == std::multiset<int>{30,31}));
}
"""


BRIGHTNESS_HARNESS = r"""
#include "eawr/presentation/live/engine_brightness.hpp"
#include <bit>
#include <cassert>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>
namespace live = eawr::presentation::live;
struct Registry {
    std::map<int,float> sent; std::set<int> stopped; unsigned writes{};
    bool set_brightness(int handle, float value) { if(stopped.contains(handle)) return false; sent[handle]=value; ++writes; return true; }
    int release(int) { return 0; }
};
struct UnitEmitters {
    struct Running { int handle{}; bool engine{}; std::optional<float> applied_brightness{}; };
    struct Ship { std::vector<Running> running; float engine_brightness{1.0F}; bool reconciled=true; };
    Registry registry; Registry* registry_=&registry; std::map<std::string,int> stopped_;
    void send_brightness(Ship&, float, float);
};
__FUNCTIONS__
int main() {
    UnitEmitters emitters; UnitEmitters::Ship ship; ship.engine_brightness=0.5F; ship.running={{1,true},{2,false}};
    const auto seen=[&](float model, float engine, float smoke, float projectile=1.0F) {
        emitters.send_brightness(ship,projectile,model);
        return emitters.registry.sent[1]==engine && emitters.registry.sent[2]==smoke;
    };
    assert(seen(1.0F,0.5F,1.0F));
    const unsigned writes=emitters.registry.writes;
    assert(seen(0.3F,0.5F,1.0F)); // the hull fades, for whatever reason; its lights do not
    assert(seen(0.02F,0.5F,1.0F)); // far out on the escape flight of a retreat, where the hull is still drawn
    assert(seen(0.01F,0.5F,1.0F) && emitters.registry.writes==writes); // unchanged, so not sent again
    assert(seen(0.009F,0.0F,0.0F));
    assert(seen(0.0F,0.0F,0.0F)); // a cloak colour without strength on a ship that is in sight
    assert(seen(1.0F,0.5F,1.0F));
    assert(seen(1.0F,0.125F,0.25F,0.25F)); // a projectile keeps its own fade
    emitters.registry.stopped={2}; emitters.send_brightness(ship,1.0F,0.0F);
    assert(ship.running.size()==1 && !ship.reconciled && emitters.registry.sent[1]==0.0F);
}
"""


LIFECYCLE_HARNESS = r"""
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>
namespace particles::lane { inline void guard_main() {} }
namespace animation { struct Player {}; struct DeathFrame { bool shown = true; }; }
struct GodotRenderer {};
struct SpacePopulation {
    struct LivePose { std::size_t ship{}; };
    animation::Player player;
    std::set<std::size_t> hidden;
    std::vector<std::pair<std::size_t,bool>> retired;
    const animation::Player* live_clip(std::size_t) const { return &player; }
    bool live_clip_terminal_hidden(std::size_t ship) const { return hidden.contains(ship); }
    void retire_live_ship(GodotRenderer&, std::size_t ship, bool reusable) { retired.emplace_back(ship,reusable); }
};
using BattleScene = SpacePopulation;
struct LiveSessionView {
    struct DeathClone {
        std::size_t ship{};
        bool end_effects{};
        struct { std::optional<std::uint64_t> persistence_ticks; } playback{};
    };
    struct ActiveClone { std::uint64_t unit{}, death_tick{}; SpacePopulation::LivePose pose;
                         std::optional<std::uint64_t> hidden_since; };
    struct CloneFrame { SpacePopulation::LivePose pose; std::optional<animation::DeathFrame> death; };
    std::vector<ActiveClone> active_clones_, retiring_clones_;
    std::set<std::uint64_t> terminal_source_leases_;
    std::map<std::uint64_t,DeathClone> death_clones_;
    std::vector<std::size_t> damage_clone_ships_;
    std::vector<DeathClone> launch_clones_;
    double presented_tick_ = 12;
    static std::optional<animation::DeathFrame> clone_death_frame(const DeathClone&, const animation::Player*,
                                                                std::uint64_t) { return animation::DeathFrame{}; }
    void retire_clones(SpacePopulation&, GodotRenderer&, const std::function<bool(std::size_t)>& = {});
    std::optional<CloneFrame> clone_frame(const SpacePopulation&, std::size_t, double) const;
};
__FUNCTIONS__
int main() {
    LiveSessionView view; SpacePopulation population; GodotRenderer renderer;
    view.death_clones_ = {{42,{7}},{43,{8}}}; view.launch_clones_ = {{7}};
    view.active_clones_ = {{42,10,{7},std::nullopt},{43,10,{8},std::nullopt}};
    population.hidden = {7,8};
    std::vector<std::size_t> approvals;
    view.retire_clones(population,renderer,[&](std::size_t ship) { approvals.push_back(ship); return ship == 7; });
    assert(approvals == std::vector<std::size_t>({7,8}));
    assert(view.active_clones_[0].hidden_since == 3 && !view.active_clones_[1].hidden_since);
    view.death_clones_.at(43).end_effects = true;
    view.death_clones_.at(43).playback.persistence_ticks = 5;
    view.retire_clones(population,renderer,[](std::size_t) { return true; });
    assert(!view.active_clones_[1].hidden_since); // keep the timer for the closing explosion or sound
    assert(population.retired.empty()); // selection does not release before the frame drops geometry
    assert(view.clone_frame(population,7,11) && !view.clone_frame(population,7,12));
    view.retiring_clones_.push_back(view.active_clones_[0]);
    view.active_clones_.erase(view.active_clones_.begin());
    assert(view.clone_frame(population,7,11) && !view.clone_frame(population,7,12));
    // The same production retirement function chooses warm pooling for a launch
    // clone and permanent release for an ordinary start unit; historical samples
    // remain accessible until the emitter catch-up call commits the retirement.
    view.retire_clones(population,renderer);
    assert(view.retiring_clones_.empty() && !view.clone_frame(population,7,11));
    assert((population.retired == std::vector<std::pair<std::size_t,bool>>{{7,true}}));
    assert(view.terminal_source_leases_ == std::set<std::uint64_t>{42});
    view.active_clones_[0].hidden_since = 3; // terminal non-launch units reserve nothing
    view.retiring_clones_.push_back(view.active_clones_[0]); view.active_clones_.clear();
    view.retire_clones(population,renderer);
    assert((population.retired == std::vector<std::pair<std::size_t,bool>>{{7,true},{8,false}}));
    // Ordinary finite expiry must still return its source lease.
    view.death_clones_.emplace(44, LiveSessionView::DeathClone{9});
    view.launch_clones_.push_back({9});
    view.retiring_clones_.push_back({44,10,{9},std::nullopt});
    view.retire_clones(population,renderer);
    assert(view.terminal_source_leases_ == std::set<std::uint64_t>{42});
    assert((population.retired.back() == std::pair<std::size_t,bool>{9,true}));
    // Damage-specific clones are reusable even when they are not launch clones.
    view.death_clones_.emplace(45, LiveSessionView::DeathClone{10});
    view.damage_clone_ships_.push_back(10);
    view.retiring_clones_.push_back({45,10,{10},std::nullopt});
    view.retire_clones(population,renderer);
    assert((population.retired.back() == std::pair<std::size_t,bool>{10,true}));
}
"""


MATERIAL_GUARD_HARNESS = r"""
#include <cassert>
#include <cstdint>
#include <map>
#include <span>
#include <vector>
namespace sim { using AssetId = std::uint64_t; }
enum class MaterialRoute { legacy, modern_spatial };
struct Description { MaterialRoute route = MaterialRoute::legacy; bool wind{}; };
namespace legacy { bool reads_wind(const Description& description) { return description.wind; } }
struct GodotRenderer {
    struct Impl {
        struct Resource {
            bool skinned = true, hidden_geometry_collapses = true;
            Description description;
            std::vector<std::uint8_t> skin_used_bones{1};
        };
        std::map<sim::AssetId, Resource> resources_;
        std::vector<std::uint8_t> skin_geometry_bones(sim::AssetId) const;
        std::span<const std::uint8_t> skin_geometry_bones_view(sim::AssetId) const;
    };
};
__FUNCTIONS__
int main() {
    GodotRenderer::Impl renderer;
    auto& resource = renderer.resources_[1];
    const auto original = resource.skin_used_bones;
    assert(renderer.skin_geometry_bones(1) == original);
    assert(renderer.skin_geometry_bones_view(1).data() == resource.skin_used_bones.data());
    resource.skinned = false;
    assert(renderer.skin_geometry_bones(1).empty());
    assert(renderer.skin_geometry_bones_view(1).empty());
    resource.skinned = true;
    resource.hidden_geometry_collapses = false;
    assert(renderer.skin_geometry_bones(1).empty());
    assert(renderer.skin_geometry_bones_view(1).empty());
    resource.hidden_geometry_collapses = true;
    resource.description.route = MaterialRoute::modern_spatial;
    assert(renderer.skin_geometry_bones(1).empty());
    assert(renderer.skin_geometry_bones_view(1).empty());
    resource.description.route = MaterialRoute::legacy;
    resource.description.wind = true;
    assert(renderer.skin_geometry_bones(1).empty());
    assert(renderer.skin_geometry_bones_view(1).empty());
    resource.description.wind = false;
    assert(renderer.skin_geometry_bones(1) == original);
    assert(renderer.skin_geometry_bones_view(1).data() == resource.skin_used_bones.data());
    assert(renderer.skin_geometry_bones(2).empty());
    assert(renderer.skin_geometry_bones_view(2).empty());
    assert(renderer.resources_.size() == 1 && resource.skin_used_bones == original);
}
"""


TOPOLOGY_HARNESS = r"""
#include "__HEADER__"
#include <cassert>
#include <limits>
using namespace eawr;
using presentation::godot_backend::detail::hidden_skin_geometry_collapses;

assets::Model rigid_model() {
    assets::Model model;
    model.bones.resize(3);
    assets::Mesh mesh;
    mesh.bone = 0;
    assets::Submesh surface;
    surface.vertices.resize(3);
    surface.vertices[1].position.x = 1;
    surface.vertices[2].position.y = 1;
    surface.indices = {0, 1, 2};
    mesh.submeshes.push_back(surface);
    model.meshes.push_back(mesh);
    return model;
}

int main() {
    auto model = rigid_model();
    assert(hidden_skin_geometry_collapses(model));
    auto& mesh = model.meshes[0];
    auto& surface = mesh.submeshes[0];
    mesh.bone = -1;
    assert(!hidden_skin_geometry_collapses(model)); // unskinned geometry remains drawn
    surface.skin_bones = {0, 1, 2};
    for (std::size_t index = 0; index < 3; ++index) {
        surface.vertices[index].bone_indices[0] = static_cast<std::uint32_t>(index);
        surface.vertices[index].bone_weights[0] = 1;
    }
    // All three bases are hidden, but their retained origins span area 0.5.
    // The shortcut must leave this triangle submitted despite hidden bones.
    std::array<std::array<float, 16>, 3> palette{};
    for (auto& bone : palette) bone[15] = 1;
    palette[1][12] = 1;
    palette[2][13] = 1;
    const auto transformed = [&](const assets::Vertex& vertex) {
        assets::Vec3f point{};
        for (std::size_t influence = 0; influence < 4; ++influence) {
            const float weight = vertex.bone_weights[influence];
            if (weight == 0) continue;
            const auto& m = palette[surface.skin_bones[vertex.bone_indices[influence]]];
            point.x += weight * (m[0] * vertex.position.x + m[4] * vertex.position.y
                + m[8] * vertex.position.z + m[12]);
            point.y += weight * (m[1] * vertex.position.x + m[5] * vertex.position.y
                + m[9] * vertex.position.z + m[13]);
        }
        return point;
    };
    const auto a = transformed(surface.vertices[0]);
    const auto b = transformed(surface.vertices[1]);
    const auto c = transformed(surface.vertices[2]);
    assert(0.5F * std::abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) == 0.5F);
    assert(!hidden_skin_geometry_collapses(model));
    surface.vertices[1].bone_indices[0] = 0;
    assert(hidden_skin_geometry_collapses(model)); // two vertices collapse to one point
    surface.vertices[1].bone_indices[0] = 1;
    surface.skin_bones[1] = 0;
    assert(hidden_skin_geometry_collapses(model)); // compare mapped global bone indices
    surface.skin_bones[1] = 1;
    surface.vertices[1].bone_indices[0] = 0;
    surface.vertices[2].bone_weights.fill(0);
    assert(!hidden_skin_geometry_collapses(model)); // even the unmatched vertex needs valid weights
    surface.vertices[2].bone_weights[0] = std::numeric_limits<float>::quiet_NaN();
    assert(!hidden_skin_geometry_collapses(model));
    surface.vertices[2].bone_weights[0] = -1;
    assert(!hidden_skin_geometry_collapses(model));
    surface.vertices[2].bone_weights[0] = 1;
    surface.vertices[2].bone_indices[0] = 99;
    assert(!hidden_skin_geometry_collapses(model));
    surface.vertices[2].bone_indices[0] = 2;
    surface.skin_bones[2] = 99;
    assert(!hidden_skin_geometry_collapses(model));
    surface.skin_bones[2] = 2;
    surface.indices[2] = 3;
    assert(!hidden_skin_geometry_collapses(model));
    surface.indices[2] = 2;
    surface.vertices[2].position.x = std::numeric_limits<float>::infinity();
    assert(!hidden_skin_geometry_collapses(model));
    surface.vertices[2].position.x = 0;
    surface.indices.clear();
    assert(hidden_skin_geometry_collapses(model)); // non-indexed triangle upload
    surface.vertices.push_back({});
    assert(!hidden_skin_geometry_collapses(model)); // incomplete triangle
    auto billboard = rigid_model();
    for (const std::uint32_t mode : {1U, 4U, 6U, 9U}) {
        billboard.bones[2].billboard = mode;
        assert(!hidden_skin_geometry_collapses(billboard));
    }
    auto mixed = rigid_model();
    auto unskinned = mixed.meshes[0];
    unskinned.bone = -1;
    mixed.meshes.push_back(unskinned);
    assert(!hidden_skin_geometry_collapses(mixed));
    mixed.meshes.back().visible = false;
    assert(hidden_skin_geometry_collapses(mixed)); // upload ignores invisible source meshes
    auto invalid = rigid_model();
    invalid.meshes[0].bone = 3;
    assert(!hidden_skin_geometry_collapses(invalid));
    assert(!hidden_skin_geometry_collapses(assets::Model{}));
    auto no_bones = rigid_model();
    no_bones.meshes[0].bone = -1;
    no_bones.meshes[0].submeshes[0].skin_bones = {0};
    for (auto& vertex : no_bones.meshes[0].submeshes[0].vertices) vertex.bone_weights[0] = 1;
    assert(hidden_skin_geometry_collapses(no_bones));
    no_bones.bones.clear();
    assert(!hidden_skin_geometry_collapses(no_bones)); // palette with no skeleton

}
"""


class TerminalWrecks(unittest.TestCase):
    def test_instant_removal_and_two_readers_of_a_full_frame(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        src = ROOT / 'apps/viewer/src'
        death = (src / 'live_session_death.cpp').read_text()
        header = (src / 'live_session_view.hpp').read_text()
        frame = (src / 'live_session_frame.cpp').read_text()
        clips = (ROOT / 'src/presentation/animation/unit_clips.cpp').read_text()
        land = function(src / 'battle_audio_events.cpp', 'void BattleAudio::present_land_sfx(')
        # Keep the actual snapshot gate and closing sound delivery, omitting unrelated snapshot services.
        gate = land[land.index('    const auto once ='):land.index('    land_flyby_through_ = static_cast')]
        tail = land[land.index('    wreck_ends();'):land.index('    // advance_land_sfx')]
        harness = r"""
#include "wreck_end.hpp"
#include "eawr/presentation/audio/animation_sfx.hpp"
#include "eawr/presentation/audio/land_sfx.hpp"
#include "eawr/sim/math/geometry.hpp"
#include <algorithm>
#include <cassert>
#include <map>
#include <optional>
#include <span>
#include <vector>
using namespace eawr;
using presentation::godot_backend::WreckEnd;
namespace tactical = sim::tactical;
__CLIPS__
namespace anim = presentation::animation;
namespace audio = presentation::audio;
const std::array<std::string, 1> entries{"Damage_Normal, NormalWreck"};
struct BattleScene {
    struct LivePose {
        struct { sim::math::Fixed x{}, y{}, z{}; } position;
        sim::math::Fixed yaw_degrees{}, roll_degrees{}, pitch_degrees{};
    };
};
struct LiveSessionView {
    struct { bool reveal = true; } options_;
    struct { struct { int get() { return 0; } } fog; } battle_frame_;
    struct { bool point_visible(auto, auto, auto) { return true; } } snapshot_index_;
    std::map<std::string, bool> instant_wrecks_;
    std::vector<WreckEnd> wreck_ends_;
    std::uint64_t wreck_end_sequence_{};
    void push_wreck_end(sim::EntityId, const std::string&, double, const BattleScene::LivePose&);
    __READ__
    void prepare() {
        // Only DIE_00 exists. The authored index 1 cannot play.
        const auto paths = anim::model_clip_paths("wreck.alo", anim::clip_types::die,
            [](const std::string& path) { return path == "wreck_die_00.ala"; });
        assert(paths.size() == 1);
        const auto variant = anim::death_clip_variant(paths.size(), 1, 0);
        const bool removed = anim::death_start(variant.has_value(), true) == anim::DeathStart::removed;
        struct { std::string type; bool end_effects; } death{"NormalWreck", true};
        __PREPARE__
    }
    void bind(sim::EntityId unit) {
        const auto wanted = anim::death_clone_type(entries, "Damage_Normal", 0);
        const std::uint64_t death_tick = 31;
        BattleScene::LivePose pose{};
        __BIND__
        assert(false);
    }
    void next() { __CLEAR__ }
    bool paused_ = false;
    bool paused() const { return paused_; }
    const auto& time() const { return *this; }
};
__PUSH__
struct LandAudio {
    std::optional<std::uint64_t> land_sfx_through_;
    std::uint64_t wreck_end_heard_{}, land_flyby_through_{};
    audio::SfxEvent cue_{};
    std::map<std::string, const audio::SfxEvent*> wreck_end_cues_{{"normalwreck", &cue_}};
    std::vector<sim::EntityId> heard;
    void play(const audio::SfxEvent*, const audio::Vec3& at, bool, std::string_view reason) {
        assert(reason == "land_wreck_end");
        heard.push_back(static_cast<sim::EntityId>(at[0]));
    }
    void present(const LiveSessionView& live, std::uint64_t now) {
        __GATE__
        __TAIL__
    }
};
int main() {
    LiveSessionView view;
    view.prepare();
    std::map<sim::EntityId, std::string> starts;
    for (sim::EntityId i = 1; i <= 257; ++i) {
        starts.emplace(i, anim::wreck_effect_key(entries, "Hull", "Damage_Normal", 0));
        view.bind(i);
    }
    std::uint64_t sounds{}, effects{};
    for (auto cursor : {&sounds, &effects}) {
        auto ends = view.wreck_ends_after(*cursor);
        assert(ends.size() == 257);
        sim::EntityId expected = 1;
        for (const auto& end : ends) {
            assert(end.unit == expected++ && end.type == "NormalWreck" && end.presented_tick == 30);
            assert(starts.at(end.unit) == "normalwreck");
            *cursor = end.sequence;
        }
        assert(view.wreck_ends_after(*cursor).empty());
    }
    view.next();
    assert(view.wreck_ends_after(0).empty());
    view.bind(258);
    for (auto cursor : {sounds, effects}) {
        auto ends = view.wreck_ends_after(cursor);
        assert(ends.size() == 1 && ends.front().unit == 258);
    }

    LiveSessionView timed;
    LandAudio listener;
    listener.present(timed, 100); // Presented at 99.75, no endings yet.
    timed.next();
    for (sim::EntityId i = 1; i <= 257; ++i) {
        BattleScene::LivePose pose{};
        pose.position.x = sim::math::Fixed::from_raw(static_cast<std::int64_t>(i) * sim::math::Fixed::scale);
        timed.push_wreck_end(i, "NormalWreck", 100, pose);
    }
    listener.present(timed, 100); // Presentation reached 100 before snapshot 101.
    assert(listener.heard.size() == 257);
    for (sim::EntityId i = 1; i <= 257; ++i) assert(listener.heard[i - 1] == i);
    listener.present(timed, 100);
    timed.next();
    listener.present(timed, 101);
    assert(listener.heard.size() == 257);
    timed.paused_ = true;
    timed.push_wreck_end(258, "NormalWreck", 101, {});
    listener.present(timed, 101);
    timed.next();
    timed.paused_ = false;
    listener.present(timed, 102);
    assert(listener.heard.size() == 257);
}
"""
        start = header.index('[[nodiscard]] std::span<const WreckEnd> wreck_ends_after')
        bind = death.index('    const auto removed = [&]', death.index('void LiveSessionView::bind_death_clone'))
        harness = (harness.replace('__READ__', header[start:header.index('\n    }', start) + 6])
                   .replace('__GATE__', gate).replace('__TAIL__', tail)
                   .replace('__CLIPS__', clips[:clips.index('std::optional<std::string> death_leftover_type')] + '}')
                   .replace('__PREPARE__', next(line for line in death.splitlines() if 'instant_wrecks_.emplace' in line))
                   .replace('__BIND__', death[bind:death.index('    auto& population', bind)])
                   .replace('__CLEAR__', next(line for line in frame.splitlines() if 'wreck_ends_.clear()' in line))
                   .replace('__PUSH__', function(src / 'live_session_death.cpp', 'void LiveSessionView::push_wreck_end(')))
        with tempfile.TemporaryDirectory(prefix='eawr-wreck-ends-') as temp:
            cpp = Path(temp) / 'ends.cpp'
            exe = Path(temp) / ('ends.exe' if os.name == 'nt' else 'ends')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe, include_dirs=(ROOT / 'include', src))
            subprocess.run([str(exe)], check=True, timeout=30)

    def test_pose_call_sites_workers_fallback_and_ordered_publication(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        animation_path = 'apps/viewer/src/space_populate_animation.cpp'
        functions = [function(animation_path, signature) for signature in (
            'void SpacePopulation::pose_units(', 'void SpacePopulation::take_idle_disturbance(',
            'void SpacePopulation::pose_shown_units(', 'void SpacePopulation::pose_stale_idle(',
            'void SpacePopulation::ensure_idle_instance_index(',
            'void SpacePopulation::pose_idle_rows(', 'bool SpacePopulation::pose_live_turrets(',
            'bool SpacePopulation::send_held_poses(', 'bool SpacePopulation::prepare_live_transforms(')]
        functions.append(function('apps/viewer/src/space_populate.cpp',
                                  'bool SpacePopulation::attached_art_shown('))
        functions.append(function('apps/viewer/src/space_populate.cpp',
                                  'bool SpacePopulation::switched_off_by_cloak('))
        functions.append(function('apps/viewer/src/space_populate.cpp',
                                  'void SpacePopulation::reuse_attachments('))
        functions.append(function('apps/viewer/src/space_populate.cpp',
                                  'void SpacePopulation::refresh_instances('))
        visibility = function('include/eawr/presentation/space/population_index.hpp',
                              '[[nodiscard]] bool prepare_population_visibility(')
        clone_art = function('src/presentation/animation/unit_clips.cpp', 'bool attached_art_shown(')
        harness = (POSE_HARNESS.replace('__VISIBILITY__', visibility).replace('__CLONE_ART__', clone_art)
                   .replace('__FUNCTIONS__', '\n'.join(functions)))
        with tempfile.TemporaryDirectory(prefix='eawr-pose-workers-') as temp:
            directory = Path(temp)
            cpp = directory / 'pose_workers.cpp'
            exe = directory / ('pose_workers.exe' if os.name == 'nt' else 'pose_workers')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe, include_dirs=(ROOT / 'include',))
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_a_frame_that_ends_early_joins_the_particles_and_keeps_no_pose(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        harness = HANDOVER_HARNESS
        for marker, body in slices((ROOT / 'apps/viewer/src/map_mode_ready_population.cpp').read_text(encoding='utf-8'), function(
                'apps/viewer/src/space_populate_animation.cpp', 'bool SpacePopulation::send_held_poses(')).items():
            harness = harness.replace(marker, body)
        with tempfile.TemporaryDirectory(prefix='eawr-pose-handover-') as temp:
            directory = Path(temp)
            cpp = directory / 'pose_handover.cpp'
            exe = directory / ('pose_handover.exe' if os.name == 'nt' else 'pose_handover')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe, include_dirs=(ROOT / 'include',))
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_independent_material_deformation_vetoes_terminal_geometry(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        harness = MATERIAL_GUARD_HARNESS.replace('__FUNCTIONS__', function(
            'src/presentation/godot/renderer_instances.cpp',
            'std::vector<std::uint8_t> GodotRenderer::Impl::skin_geometry_bones(') + '\n' + function(
            'src/presentation/godot/renderer_instances.cpp',
            'std::span<const std::uint8_t> GodotRenderer::Impl::skin_geometry_bones_view('))
        with tempfile.TemporaryDirectory(prefix='eawr-wreck-material-') as temp:
            directory = Path(temp)
            cpp = directory / 'wreck_material.cpp'
            exe = directory / ('wreck_material.exe' if os.name == 'nt' else 'wreck_material')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_hidden_bones_require_uploaded_triangle_collapse(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        key = 'INCLUDE' if toolchain.msvc else 'CPLUS_INCLUDE_PATH'
        previous = toolchain.environment.get(key, '')
        toolchain.environment[key] = str(ROOT / 'include') + (os.pathsep + previous if previous else '')
        header = ROOT / 'src/presentation/godot/mesh_hidden_geometry.hpp'
        harness = TOPOLOGY_HARNESS.replace('__HEADER__', header.as_posix())
        with tempfile.TemporaryDirectory(prefix='eawr-wreck-topology-') as temp:
            directory = Path(temp)
            cpp = directory / 'wreck_topology.cpp'
            exe = directory / ('wreck_topology.exe' if os.name == 'nt' else 'wreck_topology')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_ordered_approval_history_cutoff_and_reusable_choice(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        path = 'apps/viewer/src/live_session_death.cpp'
        harness = LIFECYCLE_HARNESS.replace('__FUNCTIONS__', '\n'.join(function(path, signature) for signature in (
            'std::optional<LiveSessionView::CloneFrame> LiveSessionView::clone_frame(',
            'void LiveSessionView::retire_clones(')))
        with tempfile.TemporaryDirectory(prefix='eawr-wreck-lifecycle-') as temp:
            directory = Path(temp)
            cpp = directory / 'wreck_lifecycle.cpp'
            exe = directory / ('wreck_lifecycle.exe' if os.name == 'nt' else 'wreck_lifecycle')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_visible_effect_exhaustion_and_hidden_last_frame_drains(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        path = 'apps/viewer/src/unit_emitters_frame.cpp'
        harness = EMITTER_HARNESS.replace('__FUNCTIONS__', '\n'.join(function(path, signature) for signature in (
            'void UnitEmitters::orphan_clone(', 'bool UnitEmitters::retire_clone(')))
        with tempfile.TemporaryDirectory(prefix='eawr-wreck-drain-') as temp:
            directory = Path(temp)
            cpp = directory / 'wreck_drain.cpp'
            exe = directory / ('wreck_drain.exe' if os.name == 'nt' else 'wreck_drain')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_the_emitters_of_a_fading_ship_keep_their_light(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        harness = BRIGHTNESS_HARNESS.replace('__FUNCTIONS__', function(
            'apps/viewer/src/unit_emitters_frame.cpp', 'void UnitEmitters::send_brightness('))
        with tempfile.TemporaryDirectory(prefix='eawr-emitter-light-') as temp:
            directory = Path(temp)
            cpp = directory / 'emitter_light.cpp'
            exe = directory / ('emitter_light.exe' if os.name == 'nt' else 'emitter_light')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe, include_dirs=(ROOT / 'include',))
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_terminal_visibility_workers_release_and_reuse(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        path = 'apps/viewer/src/space_populate_animation.cpp'
        signatures = ('const animation::Player* SpacePopulation::live_clip(',
                      'std::span<const animation::BonePose> SpacePopulation::land_death_source(',
                      'bool SpacePopulation::live_clip_terminal_hidden(',
                      'std::span<const animation::BonePose> SpacePopulation::terminal_clip_bones(',
                      'std::span<const animation::BonePose> SpacePopulation::held_clip_bones(',
                      'void SpacePopulation::prepare_live_clip(',
                      'bool SpacePopulation::pose_live_clips(', 'bool SpacePopulation::send_held_poses(',
                      'void SpacePopulation::pose_land_treads(',
                      'void SpacePopulation::retire_live_ship(',
                      'void SpacePopulation::restore_live_ship(')
        scene = (ROOT / 'apps/viewer/src/battle_scene.hpp').read_text()
        start = scene.index('std::optional<std::size_t> land_stance(')
        harness = HARNESS.replace('__STANCE__', scene[start:scene.index('\n    }', start) + 6])
        header = (ROOT / 'apps/viewer/src/space_populate.hpp').read_text()
        start = header.index('struct LiveClipBinding ')
        harness = harness.replace('__LIVE_CLIP_BINDINGS__', header[start:header.index('live_clip_bindings_;', start) + len('live_clip_bindings_;')])
        functions = ['namespace space {\ntemplate<class Vector>\n' + function(
            'include/eawr/presentation/space/population_index.hpp', 'void reserve_geometric(') + '\n}']
        functions += [function(path, signature) for signature in signatures]
        functions.append(function('apps/viewer/src/space_populate_arrivals.cpp',
                                  'std::optional<std::size_t> SpacePopulation::bind_composed_clip('))
        functions.append(function('apps/viewer/src/live_session_frame.cpp', 'void LiveSessionView::compose_frame_wrecks('))
        harness = harness.replace('__FUNCTIONS__', '\n'.join(functions))
        with tempfile.TemporaryDirectory(prefix='eawr-terminal-wreck-') as temp:
            directory = Path(temp)
            cpp = directory / 'terminal_wreck.cpp'
            exe = directory / ('terminal_wreck.exe' if os.name == 'nt' else 'terminal_wreck')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe, include_dirs=(ROOT / 'include',))
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
