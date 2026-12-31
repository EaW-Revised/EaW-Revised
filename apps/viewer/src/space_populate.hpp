#pragma once

#include "undrawn_live_log.hpp"
#include "idle_clips.hpp"
#include "battle_memory.hpp"
#include "space_camera_fade.hpp"
#include "battle_scene.hpp"
#include "compose_texture_cache.hpp"
#include "load_job.hpp"

#include "eawr/assets/map.hpp"
#include "eawr/data/xml_fwd.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/animation/land_treads.hpp"
#include "eawr/presentation/animation/player_share.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/presentation/lighting/lighting.hpp"
#include "eawr/presentation/space/compose_slot_pages.hpp"
#include "eawr/presentation/space/held_poses.hpp"
#include "eawr/presentation/space/population_index.hpp"
#include "eawr/presentation/live/unit_fade.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/space_population.hpp"
#include "eawr/scene/texture_prefetch.hpp"
#include "eawr/sim/snapshot.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <tuple>
#include <vector>

namespace eawr::battle { struct BattleStart; }

namespace eawr::presentation::godot_backend {

class LandDamageAssets;
class SurfaceBindPoses;

// `--eawr-populate` on a kind-2 (space) map (P1-11 #32). The static scene
// builder reads the map (Space_Model_Name chain); scene::classify_space_placements
// classifies map props and scene::classify_live_unit classifies composed units.
// Every drawn surface is uploaded through its legacy
// selector with its authored material values: one renderer asset per (model,
// surface and team colour), shared by placements, posed at bind. With a
// lighting policy the scene light is set before those uploads, so with shadows
// on the hulls compile the shadow-receiving variant and the directional light
// casts. Placements that are not drawn are reported with their reason; nothing
// is substituted. SpaceEnvironment owns the renderer and calls in.
class SpacePopulation : public BattleScene {
public:
    [[nodiscard]] sim::tactical::BattleDomain domain() const noexcept override {
        return sim::tactical::BattleDomain::space;
    }
    [[nodiscard]] std::optional<ui::Vec3f> ground_point(const ui::PickRay& ray) const noexcept override {
        return ui::battle_plane_point(ray);
    }
    // Clear of the sky surfaces (1..), the foreground controls (1000) and the
    // space fog units (2001..).
    static constexpr sim::AssetId first_asset = 10001;
    static constexpr sim::EntityId first_entity = 10001;

    struct Options final {
        struct DebugShip final {
            std::string object_id;
            std::uint32_t spawn_record{55};
            // --eawr-space-hardpoint-state <HardPoint id>=<state>, applied in order.
            std::vector<std::pair<std::string, scene::HardpointState>> hardpoint_states{};
        };
        std::string map_sha256;
        const data::Catalog* catalog{};
        float mesh_detail{1.0F};
        lighting::Policy policy{lighting::Policy::off};
        bool shadows{};
        lighting::Environment environment{lighting::alo_viewer_default_environment()};
        // Off on a land map: the map owns the light and the shadow settings (the drawn record, a change by a script), and the
        // units take what the renderer has. A model that is composed during the battle must not set them again.
        bool sets_light{true};
        std::string environment_source{"default"};
        std::uint32_t animation_frames{60};
        // --eawr-camera-interactive: the idle clock is the view's real time
        // and never holds; otherwise it holds at animation_frames - 1.
        bool live_clock{};
        // --eawr-map-idle-offset: 30 Hz ticks added to the idle clock, so a
        // fixed capture can show any moment of the idle clips.
        std::uint32_t idle_offset{};
        std::function<std::optional<std::array<std::uint8_t, 3>>(const scene::Placement&)> team_colour;
        bool player_colours{}; // WGT-120: the map's objects show their owners' colours (a skirmish)
        bool reject_upload_for_test{};
        // --eawr-space-populate-reject-upload-model <path fragment>: every surface upload of a model whose path contains the
        // fragment (any case) is refused, so a live unit's hull can be left wholly un-uploaded (pick volume regression).
        std::string reject_upload_model_for_test;
        std::optional<DebugShip> debug_ship;
        // --eawr-space-place-at (#70 movement evidence): inert FoC space units at explicit
        // source positions and yaws, such as the samples of a movement trace. Not composed
        // with debug_ship.
        using PlacedShip = BattleScene::PlacedUnit;
        std::vector<PlacedShip> placed_ships;
        // #80: TED records whose objects the live session owns; the session's
        // snapshot draws them (as placed ships), so the static map does not.
        std::vector<std::uint32_t> session_records;
        const battle::BattleStart* battle_start{};
        // Re-plans the attached particle effects over scene() with the
        // current hardpoint states, starting and stopping their emitters
        // (#136). Called once at the end of compose and after each
        // set_hardpoint_state that changes a state; false fails the caller.
        std::function<bool(SpacePopulation&)> attached_effects;
        // BLD-10: the placements compose has uploaded, of all it decided on (done, total), for the
        // battle loading screen's bar. Called before each placement and once at the end.
        std::function<void(std::size_t, std::size_t)> progress;
        // Bytes of decoded textures the initial compose keeps between surfaces (compose_texture_cache.hpp).
        // Unbounded keeps every decoded texture until the compose returns.
        std::uint64_t compose_texture_budget_bytes{ComposeTextureCache::unbounded_bytes};
        // Initial compose only: drop the compose cache's model pins after the scene build and after each placement
        // decision (VfsAssetCache::release_raw_pins), so the load's model budget can bound them. Off keeps every
        // model pinned until the compose returns.
        bool release_compose_pins{};
        // Initial compose only: decode the hull base textures of the drawn ships ahead of the compose steps on reader
        // threads (scene::TexturePrefetch); the steps take them in their own order and upload on this thread. Off = every
        // texture is decoded by the step that asks for it. `texture_prefetch_solid_state`: the texture volumes reported
        // no seek penalty (reader count rule); `texture_prefetch_readers` nonzero fixes the count (A/B, tests).
        bool attract_texture_plan{}; // main-menu battle only: release textures past their final use early, plan attachments
        bool texture_prefetch{};
        bool texture_prefetch_solid_state{};
        unsigned texture_prefetch_readers{};
        // Initial compose only: the placed ships' models decode on reader threads (scene::ModelPrefetch) ahead of the
        // classification steps, which ask the model store for each ship's model in ship order; a step then takes a decoded
        // model instead of reading, parsing and hashing a large one on this thread. `model_prefetch_solid_state`: the model
        // volumes reported no seek penalty (reader count rule).
        bool model_prefetch{};
        bool model_prefetch_solid_state{};
        // Staged initial compose on solid state volumes only: the model of each drawn ship and its attached models are read
        // ahead of the ship's own steps, a few ships at a time, inside ModelPrefetch's window. The steps keep their order.
        bool compose_models_ahead{};
        // Initial space compose only: a type's ship is built once and every other ship of that type, of any player, takes
        // that build at its own pose. Off builds it once per type and pose (A/B control).
        bool share_ship_builds{true};
        bool compose_digest{}; // print one line that covers every composed ship and piece (comparison runs)
    };

    explicit SpacePopulation(Options options);
    ~SpacePopulation() override;
    SpacePopulation(const SpacePopulation&) = delete;
    SpacePopulation& operator=(const SpacePopulation&) = delete;

    // The lighting environment for `--eawr-environment default|map`, as the
    // land path reads it: alo-viewer's default, or the map's environment 0
    // under the candidate TED mapping. Nullopt with `failure` set otherwise.
    [[nodiscard]] static std::optional<lighting::Environment> environment(
        const assets::Map& map, std::string_view choice, std::string& failure);

    // False when nothing can be composed (for example, no catalog); failure()
    // says why. Individual failed surface uploads are reported and skipped.
    [[nodiscard]] bool compose(GodotRenderer& renderer, const assets::Map& map, const vfs::Vfs& filesystem,
                               const FixedCamera& camera, std::span<const std::uint32_t> environment_records,
                               sim::AssetId first_asset, sim::EntityId first_entity,
                               const EnqueueLoadStep& enqueue = {});
    // Runs once in the next staged compose, on its thread, when every ship is classified and none is composed yet: from
    // there on live_ship_emitter_assets() answers what it answers after the compose.
    void on_classified(std::function<void()> action) { on_classified_ = std::move(action); }
    // Runs once in the next compose of a whole battle, before the first texture of a ship is made, with the files the ships
    // need (#13663). The environment is on the card by then. A compose that fails or is dropped before it forgets it.
    void on_files_counted(std::function<void(const BattleFiles&)> action) { on_files_counted_ = std::move(action); }
    // Append newly demanded slots without replacing any existing ship, piece or playback state.
    [[nodiscard]] bool append_live_ships(GodotRenderer& renderer, const vfs::Vfs& filesystem,
                                        std::span<const Options::PlacedShip> ships) override;
    // #5097: the arrival read-ahead (BattleScene::arrival_ahead_*). A worker runs the engine-free half of the
    // classification of the ships (model decode, scene build, the textures each drawn surface asks for) and a session-long
    // scene::TexturePrefetch decodes those textures; append_live_ships then takes them while a ticket is in use.
    [[nodiscard]] std::uint64_t arrival_ahead_begin(const vfs::Vfs& filesystem, std::span<const Options::PlacedShip> ships) override;
    void prefetch_textures(GodotRenderer& renderer, const std::set<std::string>& objects) const override;
    void prewarm_map_textures(GodotRenderer& renderer, std::span<const sim::EntityId> props) const;
    void prefetch_damage_textures(GodotRenderer& renderer, const LandDamageAssets& damage) const;
    [[nodiscard]] AheadState arrival_ahead_poll(std::uint64_t ticket) override;
    void arrival_ahead_use(std::uint64_t ticket, bool on) override;
    void arrival_ahead_release(std::uint64_t ticket) override;
    [[nodiscard]] AheadStats arrival_ahead_stats() const override;
    // #5097 PR 2 (BattleScene::begin_live_append): the same classify / per-surface / commit steps as the initial load,
    // queued here and run a few at a time by step_live_append.
    [[nodiscard]] bool begin_live_append(GodotRenderer& renderer, const vfs::Vfs& filesystem,
        std::span<const Options::PlacedShip> ships, std::uint64_t ticket) override;
    [[nodiscard]] AppendState step_live_append(double budget_ms) override;
    [[nodiscard]] std::optional<std::uint64_t> live_copy_bytes(const GodotRenderer&, std::size_t) const override;
    [[nodiscard]] ProxyResult append_model_proxies(GodotRenderer& renderer,
        std::size_t recipe_ship, std::span<const Options::PlacedShip> ships) override;
    void pose_units(GodotRenderer& renderer, std::uint32_t sample,
        const particles::StepExecutor* workers = nullptr);
    // Live frames first capture a disappearing model's last submitted palette,
    // then consume this same idle sample once before current live posing.
    void defer_unit_sample(std::uint32_t sample) noexcept override { pending_unit_sample_ = sample; }
    void pose_pending_units(GodotRenderer& renderer, const particles::StepExecutor* workers = nullptr) override;
    void pose_shown_units(GodotRenderer& renderer, std::span<const BattleScene::LivePose> poses,
        const particles::StepExecutor* workers = nullptr) override;

    // #80: where a live-session unit is drawn this frame. `ship` indexes
    // Options::placed_ships; position (source units), the facing yaw and
    // the bank roll (degrees, #351) are the simulation's, converted by
    // live_unit_transform().
    using LivePose = BattleScene::LivePose;
    // Set the roots and visibility first. Mounted pieces need the final skeleton
    // of this frame before compose_live_pieces can publish instances().
    [[nodiscard]] bool pose_live(std::span<const LivePose> poses, const particles::StepExecutor* workers = nullptr) override;
    [[nodiscard]] bool compose_live_pieces(const particles::StepExecutor* workers = nullptr) override;
    void pose_land_treads(GodotRenderer& renderer) override;
    void trace_frames(bool enabled) noexcept override { trace_frames_ = enabled; }
    [[nodiscard]] double compose_ms() const noexcept { return compose_ms_; }
    [[nodiscard]] double refresh_ms() const noexcept { return refresh_ms_; }
    [[nodiscard]] double idle_frame_ms() const noexcept { return idle_frame_ms_; }
    [[nodiscard]] double idle_sample_ms() const noexcept { return idle_sample_ms_; }
    [[nodiscard]] double idle_upload_ms() const noexcept { return idle_upload_ms_; }
    [[nodiscard]] const SkinPoseWork& idle_skin_work() const noexcept { return idle_skin_work_; }
    [[nodiscard]] std::size_t idle_placement_count() const noexcept { return idle_placements_.size(); }
    [[nodiscard]] std::size_t idle_surface_count() const noexcept { return animated_instances_.size(); }
    // PF idle skin, last idle sample (all 0 on a frame that did not sample): placements uploaded / skipped as
    // unchanged, instances the upload loops visited, placements the renderer reported disturbed.
    [[nodiscard]] std::size_t idle_placements_uploaded() const noexcept { return idle_uploaded_; }
    [[nodiscard]] std::size_t idle_placements_skipped() const noexcept { return idle_skipped_; }
    [[nodiscard]] std::size_t idle_instances_visited() const noexcept { return idle_visited_; }
    [[nodiscard]] std::size_t idle_placements_disturbed() const noexcept { return idle_disturbed_; }
    // Reports per cause (IdleDisturbance order) in the last idle sample.
    [[nodiscard]] const std::array<std::uint64_t, 9>& idle_disturbance_causes() const noexcept { return idle_causes_; }
    // #81: the clip a live ship with PlacedShip::clip bound at compose; null
    // when it has none or it did not bind (the report says why).
    [[nodiscard]] const animation::Player* live_clip(std::size_t ship, bool alternate = false) const noexcept override;
    [[nodiscard]] std::optional<animation::ClipPosition> capture_point_clip(std::size_t ship, bool transition,
        std::string_view faction, std::uint32_t pick, double tick) override;
    [[nodiscard]] std::string capture_point_state(std::size_t ship) const override;
    [[nodiscard]] const animation::Player* base_power_clip(std::size_t ship, std::size_t type) const noexcept override;
    // WBP-55: a capture point's clips show and hide its model proxies, so its emitters run on them.
    [[nodiscard]] bool live_capture_point(std::size_t ship) const noexcept { return capture_clips_.contains(ship); }
    [[nodiscard]] const animation::Player* live_build_clip(std::size_t ship) const noexcept;
    [[nodiscard]] const animation::Player* land_clip(std::size_t ship, std::size_t type) const noexcept override;
    [[nodiscard]] const std::string* land_clip_stem(std::size_t ship, std::size_t type) const noexcept override;
    [[nodiscard]] std::size_t land_attack_clips(std::size_t ship) const noexcept override;
    [[nodiscard]] bool land_attack_layered(std::size_t ship) const noexcept override;
    [[nodiscard]] std::optional<std::size_t> land_holster_bone(std::size_t ship) const noexcept override;
    [[nodiscard]] std::span<const animation::BonePose> land_death_source(sim::EntityId entity,
        std::size_t ship, std::size_t type, std::size_t clone) const noexcept override;
    [[nodiscard]] std::optional<animation::ClipPosition> land_idle_position(std::size_t ship, std::uint64_t tick) const noexcept override;
    // #81: poses those ships' skinned pieces at `position` of their clip,
    // blended from a captured infantry stance or the bind pose by `blend_from` (0 is the clip's pose).
    // Bones the clip hides are collapsed to their origin. False (failure()
    // set) when the renderer refuses a pose.
    using LiveClipPose = BattleScene::LiveClipPose;
    [[nodiscard]] bool pose_live_clips(GodotRenderer& renderer, std::span<const LiveClipPose> poses,
        const particles::StepExecutor* workers = nullptr) override;
    [[nodiscard]] bool live_clip_terminal_hidden(std::size_t ship) const noexcept override;
    [[nodiscard]] std::span<const animation::BonePose> terminal_clip_bones(std::size_t ship) const noexcept;
    [[nodiscard]] std::span<const animation::BonePose> held_clip_bones(std::size_t ship,
        animation::ClipPosition position, float blend_from) const noexcept;
    [[nodiscard]] bool pose_live_turrets(GodotRenderer& renderer, std::span<const LivePose> poses,
        std::span<const LiveClipPose> clips, const particles::StepExecutor* workers = nullptr) override;
    // While on, the two calls above work the poses out but keep them until send_held_poses(), which must follow in the same
    // frame, before the submit. False (failure() set) when the renderer refuses a pose, as the two calls answer otherwise.
    void hold_live_poses(bool on) noexcept { held_poses_.hold(on); }
    [[nodiscard]] bool send_held_poses(GodotRenderer& renderer);
    void drop_held_poses() noexcept { held_poses_.drop(); } // a frame that ends early: stops holding, forgets what waits
    // #81: a live ship that is gone for good (a death clone removed or faded
    // out): drops its pieces and instance poses. Reusable launch clones keep
    // immutable compose templates and shared uploads until restored for a new owner.
    void retire_live_ship(GodotRenderer& renderer, std::size_t ship, bool reusable = false) override;
    void restore_live_ship(GodotRenderer& renderer, std::size_t ship) override;
    void rest_live_ship(GodotRenderer& renderer, std::size_t ship) override;
    // #4218: the unit now on `ship` takes its particle seeds (the placement ordinals) and its idle start from
    // `identity_ship`, the slot the session's reservation policy bound it to; the same ship is the identity of an
    // unreused slot. Integer state only: no instance or allocation per frame.
    void bind_live_identity(std::size_t ship, std::size_t identity_ship) override;
    // The placed ships that compose drew; the others are listed with a reason
    // in the report.
    [[nodiscard]] bool live_ship_drawn(std::size_t ship) const noexcept override;
    void apply_camera_fade(GodotRenderer& renderer, const viewer::SpaceCameraFade& fade,
                           const std::set<std::size_t>& retreat_slots);
    // The model's opacity before the camera pass: fog, cloak, nebula, retreat.
    [[nodiscard]] float live_ship_opacity(const std::size_t ship) const noexcept { return piece_index_.opacity(ship); }
    [[nodiscard]] bool live_attachment_bound(std::size_t ship, std::size_t slot) const override;
    bool hide_sub_object(sim::EntityId entity, std::string_view name, bool hidden) override;
    // Whether the unit emitters have anything to do for this slot besides stopping what it runs:
    // it is drawn and not retired, and is posed this frame or is a death clone (which they step
    // on its clip). A slot that fails this and runs nothing needs no visit (5000+ pooled slots).
    [[nodiscard]] bool live_ship_emitter_visit(std::size_t ship) const noexcept;
    // WBS-05: a shown land unit, building or empty pad whose model carries effects for its current alternate.
    [[nodiscard]] bool live_damage_effects(std::size_t ship) const noexcept;
    [[nodiscard]] bool any_live_damage_effects() const noexcept;
    [[nodiscard]] std::optional<std::uint32_t> live_highest_alternate(std::size_t ship) const noexcept override;
    // The slots the last pose_live() posed, in pose order: live_ship_emitter_visit is false for every other slot that
    // holds no death clone. Null before the first pose_live() of a composed population, when every slot counts as shown.
    [[nodiscard]] const std::vector<std::size_t>* live_posed_ships() const noexcept { return posed_known_ ? &posed_ships_ : nullptr; }
    // Whether this slot holds a death clone (fixed at compose).
    [[nodiscard]] bool live_ship_is_death_clone(std::size_t ship) const noexcept;
    // #82: a drawn live ship's pick volume this frame: the box of its composed
    // pieces in its model space (source basis) and the model transform the
    // last pose_live() gave it. Empty when it is not drawn or not posed.
    using LiveShipBox = BattleScene::LiveShipBox;
    [[nodiscard]] std::optional<LiveShipBox> live_ship_box(std::size_t ship) const override;
    // A model whose own surfaces are see-through meshes in one fixed pose: no clip, turret, hardpoint art or alternate, and
    // nothing that casts a shadow. Its surfaces need a place and nothing else. `reach` is how far they reach from its
    // origin (source units, its scale included); `bare` says that no effect follows the model either. Empty for any other
    // model and for a slot that draws nothing.
    struct PlainSurfaces final {
        float reach{};
        bool bare{};
    };
    [[nodiscard]] std::optional<PlainSurfaces> plain_surfaces(std::size_t ship) const;
    // The instances pose_live() would list for such a model at `pose`. Reads composed state only.
    struct PlainModel final {
        sim::math::Mat3x4 transform{};
        std::vector<sim::RenderInstance> pieces;
    };
    [[nodiscard]] bool place_plain_model(const LivePose& pose, PlainModel& placed) const;
    // The same for a model already placed that only moved to `position`.
    [[nodiscard]] bool move_plain_model(std::size_t ship, const sim::math::Vec3& position, PlainModel& placed) const;
    // GodotRenderer::listing_loads for any of its surfaces.
    [[nodiscard]] bool listing_loads(const GodotRenderer& renderer, std::size_t ship) const;
    [[nodiscard]] std::optional<sim::math::Vec3> live_hardpoint_anchor(
        sim::EntityId entity, std::size_t slot, std::uint32_t bone) const override;
    // MM-17: composition's model identity, independent of fog, posing or current visibility.
    // Missing population/placement information is unknown, not a model-free object.
    [[nodiscard]] std::optional<bool> live_ship_model_present(std::size_t ship) const noexcept override {
        return composed_ && scene_ && ship < live_models_.size() ? live_models_[ship] : std::nullopt;
    }
    // #394: what the emitters that follow a drawn live ship read each frame:
    // its composed placement (model and proxy references), its hardpoints and
    // their current states, and the model transform the last pose_live() gave
    // it (source basis, scale included) while it is shown. Empty when the ship
    // was not drawn or is retired.
    struct LiveShipEmitterView final {
        const scene::Placement* placement{};
        std::span<const scene::HardpointAttachment> hardpoints;
        std::span<const scene::HardpointState> states;
        std::optional<sim::math::Mat3x4> model_to_world;
        bool death_clone{};
        // #456: a model projectile's slot; its pose between samples comes from the projectile.
        bool projectile{};
        sim::EntityId entity{};
        // #4218: the placement whose ordinals seed this unit's emitters (the ship's own unless a reused slot
        // carries the identity of the slot the reservation policy would have given the unit).
        const scene::Placement* identity{};
        // A model projectile's Idle_Anim_00 playback, as its XML declares it: its emitters ride the bones of
        // that clip (placement->idle_animation). Nullopt for every other unit.
        std::optional<animation::IdlePlayback> idle_playback;
        // BP-77: the BUILD player for catch-up and the pose drawn this frame.
        const animation::Player* build_clip{};
        std::span<const animation::BonePose> build_bones{};
        bool land_construction{};
        // BP-78: build_clip and build_bones are an attack clip's, not a construction's.
        bool attack_clip{};
        // WBS-05: the shown alternate of a type with damage stages; its _ALT<n> proxies run.
        std::optional<std::uint32_t> alternate;
        bool alternate_fell{}, construction_child{}; // WBS-07
        bool land_stage{}; // WBS-05: an alternate in a land battle, where the stage's effects run alone
        std::optional<std::uint32_t> wreck_alternate; // UA-18: the damage look a land wreck shows
    };
    // #421: the model transform pose_live() gives a drawn live ship at `pose`; nullopt when the
    // ship is not drawn or retired, or the transform leaves the Q24 range.
    [[nodiscard]] std::optional<sim::math::Mat3x4> live_transform(const LivePose& pose) const;
    struct ProjectileShift final {
        std::size_t ship{};
        assets::Vec3f offset{}; // source coordinates
    };
    void shift_live_projectiles(std::span<const ProjectileShift> shifts, std::span<sim::RenderInstance> instances);
    [[nodiscard]] std::size_t live_ship_count() const noexcept { return live_decisions_.size(); }
    [[nodiscard]] std::span<const PlacedUnit> placed_units() const noexcept override {
        return options_.placed_ships;
    }
    // Composed asset references, including unshown reinforcement/death/projectile
    // slots. Loading consumers may prepare immutable data without posing owners.
    [[nodiscard]] bool diagnostic_fighter(std::size_t ship) const noexcept {
        return ship < diagnostic_fighters_.size() && diagnostic_fighters_[ship] != 0;
    }
    [[nodiscard]] std::optional<LiveShipEmitterView> live_ship_emitter_assets(std::size_t ship) const;
    [[nodiscard]] std::optional<LiveShipEmitterView> live_ship_emitter_view(std::size_t ship) const;
    struct LiveBoneFrame final { sim::math::Mat3x4 transform; bool visible{}; };
    // PS-02: the same posed bone and model transform as the drawn hull.
    // `retiring` lists ships whose retirement is still owed this frame: they answer nullopt like retired ones.
    [[nodiscard]] std::optional<LiveBoneFrame> live_bone_frame(sim::EntityId entity, std::uint32_t bone,
        std::span<const std::size_t> retiring = {}, const LivePose* root_pose = nullptr) const;
    // The bone of that name on the death clone drawn for `unit`: where a bolt or smoke stays after its victim died. Without
    // the bone, the clone's own frame (`named` false). Nullopt: no clone of the unit is drawn.
    struct CloneBoneFrame final { LiveBoneFrame frame; bool named{}; };
    [[nodiscard]] std::optional<CloneBoneFrame> clone_bone_frame(sim::EntityId unit, std::string_view bone,
        std::span<const std::size_t> retiring = {}) const;
    // #427: the entities of a live ship's own model surfaces (hull, engine and damage-decal
    // surfaces), without its hardpoints' attached models and its shield shell: what its
    // light scale reaches (BP-21).
    [[nodiscard]] std::span<const sim::EntityId> live_hull_entities(std::size_t ship) const override;
    // Borrowed entity spans remain valid until composition, retirement or release.
    // #535: every entity of a live ship's composed pieces: its hull surfaces, its hardpoints'
    // attached models and its shield shell alike, the set the fog fade's opacity is offered to
    // (space-fog-presentation.md FW-19); each piece's adapter decides whether it dithers.
    [[nodiscard]] std::span<const sim::EntityId> live_ship_entities(std::size_t ship) const override;
    // FW-19: propagate only changed ship opacity, including currently gated pieces.
    void set_live_opacity(GodotRenderer& renderer, std::size_t ship, float opacity) override;
    void set_live_colour(GodotRenderer& renderer, std::size_t ship,
        const std::optional<std::array<std::uint8_t, 3>>& colour) override;
    // One reusable lookup for a frame containing fog transitions.
    void prepare_fog_model_capture() override;
    // FW-26: independent non-shield pieces, retained uploads and frozen skin
    // palettes. These copies never enter picking, bars or emitter providers.
    [[nodiscard]] bool remember_fog_model(GodotRenderer& renderer, sim::EntityId entity, std::size_t ship,
        std::span<const animation::BonePose> neutral_pose = {},
        std::optional<std::array<float, 3>> neutral_colour = {},
        // FW-25: first knowledge uses the immutable composed start placement with
        // the art of this damage stage, before the object has ever been submitted.
        std::optional<std::uint32_t> initial_stage = {}) override;
    void draw_fog_models(GodotRenderer& renderer, const live::FogGhosts& memory,
                         std::vector<sim::RenderInstance>& output) override;
    [[nodiscard]] std::size_t fog_model_pieces(sim::EntityId entity) const noexcept override;
    [[nodiscard]] std::optional<std::uint32_t> fog_model_alternate(sim::EntityId entity) const noexcept override;
    [[nodiscard]] std::optional<std::array<float, 3>> fog_model_neutral_colour(sim::EntityId entity) const noexcept override;
    void release(GodotRenderer& renderer);

    // The report's populate.attached_effects. A space map's attached particle
    // effects are planned by the land attachment plan over this scene and run
    // by the map particle provider, which reports them under map_particles.
    struct AttachedEffects final {
        bool composed{};
        std::size_t records{};
        // Damage emitters of intact/damaged hardpoints and engine emitters of
        // destroyed hardpoints that the plan hid (#136, #329).
        std::size_t hardpoint_hidden{};
        // Records the plan admitted, and those the aggregate particle budget
        // (--eawr-map-particle-capacity) turned away.
        std::size_t admitted{};
        std::size_t capacity_exhausted{};
        // Admitted records whose effect could not be prepared (asset, parse
        // or emitter refusal): dropped, with the cause in map_particles.
        std::size_t dropped{};
        std::string cause{"not planned"};
    };
    void set_attached_effects(AttachedEffects summary) { attached_effects_ = std::move(summary); }

    [[nodiscard]] const std::vector<sim::RenderInstance>& instances() const noexcept override { return instances_; }

    // The presentation hook #72 drives (#136): a hardpoint's state selects
    // its art (scene::hardpoint_art). Every hardpoint of a composed placement
    // starts intact. Sets every HardPoints entry of the placement whose id
    // matches (ASCII case-insensitive), refreshes instances() and, when a
    // state changed, has Options::attached_effects start or stop the
    // hardpoint's damage emitters. False when the placement is not drawn,
    // lists no such hardpoint, or the emitters could not follow (failure()
    // says why). The hardpoint's Model_To_Attach and Damage_Decal pieces are
    // uploaded at compose, so no renderer call is needed; a consumer
    // re-submits instances().
    [[nodiscard]] bool set_hardpoint_state(std::uint64_t scene_ordinal, std::string_view hardpoint,
                                           scene::HardpointState state);
    // The composed scene: the map's placements, then the debug ship.
    [[nodiscard]] const scene::Scene* scene() const noexcept { return scene_ ? &*scene_ : nullptr; }
    // The states of a composed placement's HardPoints entries, in XML order;
    // empty when the placement is not drawn (every hardpoint intact).
    [[nodiscard]] std::span<const scene::HardpointState> hardpoint_states(std::uint64_t scene_ordinal) const;
    // True when the placement is a catalog marker (role marker): editor-only
    // in retail, so it draws neither its hull nor its model's proxies (#284).
    [[nodiscard]] bool is_marker(std::uint64_t scene_ordinal) const;
    // Whether the environment view draws this record. A ship placed by the caller never is one of them. Before the first compose
    // the scene is the map alone and nothing is claimed yet: true.
    [[nodiscard]] bool environment_draws(const std::uint32_t record_ordinal) const noexcept {
        return !scene_ || std::find(environment_records_.begin(), environment_records_.end(), record_ordinal) != environment_records_.end();
    }
    [[nodiscard]] bool owns(sim::AssetId asset) const noexcept { return passes_.contains(asset); }
    [[nodiscard]] std::optional<RenderPass> pass(sim::AssetId asset) const;
    [[nodiscard]] const std::string& failure() const noexcept override { return failure_; }
    [[nodiscard]] std::size_t live_assets() const noexcept { return uploaded_.size(); }

    // The report's "populate" and "lighting" members, each followed by ",\n".
    [[nodiscard]] diagnostics::MemoryCapacity memory_capacity() const override;
    void owner_census(diagnostics::OwnerCensus& output) const override;
    void write_report(std::ostream& output, std::string_view key = "populate") const;

private:
    struct ComposeContext;
    struct ComposeOwner;
    struct ComposeBatch;
    // Starts the batch's texture read-ahead and hints it the hull base textures of the drawn decisions, in decision order.
    void start_texture_prefetch(ComposeContext& context, ComposeBatch& batch);
    // start_texture_prefetch in parts: begin makes the read-ahead, offer_texture_prefetch offers the textures of decisions
    // [first, last) in decision order (the staged load offers them a slice per step).
    void begin_texture_prefetch(ComposeContext& context, ComposeBatch& batch);
    void offer_texture_prefetch(ComposeContext& context, ComposeBatch& batch, std::size_t first, std::size_t last);
    // A live append (begin_live_append) runs enqueue_compose_range for the ships past these counts.
    struct AppendRange final {
        std::size_t first_ship{}, ship_count{}, first_decision{}, first_piece{}, first_clip{};
    };
    bool enqueue_compose_range(std::shared_ptr<ComposeOwner> owner, sim::AssetId first_asset_id,
                               sim::EntityId first_entity_id, const EnqueueLoadStep& enqueue,
                               const AppendRange* append_range = nullptr, ComposeBatch* shared_batch = nullptr);
    struct PendingAppend;
    std::unique_ptr<PendingAppend> pending_append_;
    AppendState last_append_{AppendState::idle};
    // Finishes a pending live append at once (every other append and proxy copy calls it first).
    void complete_live_append();
    struct SurfaceUpload;
    void prepare_compose_slots(bool appending);
    void report_compose_digest(const ComposeBatch& batch) const;
    bool classify_arrivals(ComposeContext& context, std::size_t first_ship, std::size_t first_decision);
    // classify_arrivals one ship at a time, then its closing pass (the attract load runs them as separate steps).
    bool classify_arrival(ComposeContext& context, std::size_t ship_index, ComposeBatch* initial = nullptr);
    void log_undrawn(const Options::PlacedShip& ship, UndrawnRow row, const std::string& detail);
    void log_unknown_shaders(const std::string& type, const std::string& model, const std::map<std::string, std::size_t>& surfaces);
    void log_unknown_shaders(const scene::Placement& placement); // a drawn placement's left-out surfaces
    void reject_upload(std::string detail);
    bool finish_classify(ComposeContext& context, std::size_t first_decision);
    std::optional<std::size_t> bind_composed_idle(ComposeContext& context, ComposeBatch& batch,
        const scene::Placement& placement, const assets::Model& model);
    std::optional<std::size_t> bind_composed_clip(ComposeContext& context, const scene::Placement& placement,
        const assets::Model& model, const std::string& path, bool deployment = false);
    const SurfaceUpload* upload_composed_surface(ComposeContext& context, ComposeBatch& batch, const std::string& path,
        std::uint32_t mesh_index, std::uint32_t submesh_index,
        const scene::LegacySelector& selector, const std::string& texture_path);
    // The stock planet material on a unit or prop surface (scene::Surface::planet_effect): the same one-upload-per-
    // surface cache as upload_composed_surface. `resolved` is the surface's scene texture bindings (declared names
    // already resolved to logical paths). A surface the environment planet adapter cannot plan is not an upload
    // failure: nullptr with `skipped` naming why (the surface stays undrawn and is reported, as before this route).
    const SurfaceUpload* upload_composed_planet_surface(ComposeContext& context, ComposeBatch& batch,
        const std::string& path, std::uint32_t mesh_index, std::uint32_t submesh_index,
        std::span<const scene::TextureBinding> resolved, std::string& skipped);
    // Decodes the base texture the upload of this surface will ask for into the batch's texture cache, as its own load
    // step ahead of the upload (the upload then finds it held). A no-op where the upload would not decode it.
    // True while the prewarm of this surface's base texture would wait for a read-ahead decode (the caller yields a frame
    // and asks again); false wherever the prewarm decodes nothing or the texture is not being decoded.
    [[nodiscard]] static bool prewarm_composed_texture_waits(ComposeBatch& batch, const std::string& path,
        std::uint32_t mesh_index, std::uint32_t submesh_index, const scene::LegacySelector& selector,
        const std::string& texture_path);
    void prewarm_composed_texture(ComposeContext& context, ComposeBatch& batch, const std::string& path,
        std::uint32_t mesh_index, std::uint32_t submesh_index,
        const scene::LegacySelector& selector, const std::string& texture_path);
    IdlePlacement composed_idle_placement(ComposeContext& context, const scene::Placement& placement, std::size_t clip);
    void compose_hull_pieces(ComposeContext& context, ComposeBatch& batch, scene::SpacePlacementDecision& decision,
        std::size_t decision_index, const scene::Placement& placement, const assets::Model* model,
        const std::optional<std::size_t>& live_ship, const std::optional<std::array<std::uint8_t, 3>>& colour,
        bool cloak_ship, const EnqueueLoadStep* split = nullptr, std::shared_ptr<void> keepalive = {});
    void compose_dome_pieces(ComposeContext& context, ComposeBatch& batch, const scene::SpacePlacementDecision& decision,
        const scene::Placement& placement, const assets::Model& model, std::size_t ship); // LBS-12
    void compose_shell_pieces(ComposeContext& context, ComposeBatch& batch, scene::SpacePlacementDecision& decision,
        const scene::Placement& placement, const assets::Model* model, const std::optional<std::size_t>& live_ship,
        bool cloak_ship);
    void compose_piece_animation(ComposeContext& context, ComposeBatch& batch, const scene::Placement& placement,
        const assets::Model* model, const std::optional<std::size_t>& live_ship, std::size_t first_piece);
    void compose_hardpoint_pieces(ComposeContext& context, ComposeBatch& batch,
        scene::SpacePlacementDecision& decision, std::size_t decision_index, const scene::Placement& placement,
        const assets::Model* model, const std::optional<std::size_t>& live_ship,
        const std::optional<std::array<std::uint8_t, 3>>& colour, bool cloak_ship,
        std::size_t first_hardpoint = 0, std::size_t end_hardpoint = static_cast<std::size_t>(-1));
    void compose_draw_pieces(ComposeContext& context, ComposeBatch& batch, std::size_t first_decision, bool appending);
    // Commits the batch's pieces from where it stopped; with a budget it returns false once that many milliseconds
    // passed (between pieces) and the next call goes on. The farthest corner of the debug range is batch.commit.farthest.
    bool commit_composed_pieces(ComposeContext& context, ComposeBatch& batch, sim::EntityId& next_entity,
                                double budget_ms = 0.0);
    // `first_piece` and `first_clip` (the sizes before the range was committed) matter only when appending: the closing
    // pass then adds the new ships' rows instead of rebuilding the index of every ship composed so far.
    bool finish_composed_range(ComposeContext& context, bool appending, sim::AssetId next_asset,
        sim::EntityId next_entity, std::size_t receiving_before, std::size_t variant_failures_before,
        float debug_farthest, std::size_t first_piece = 0, std::size_t first_clip = 0);
    [[nodiscard]] bool compose_range(ComposeContext&, std::size_t first_ship, std::size_t first_decision,
                                    sim::AssetId first_asset, sim::EntityId first_entity);
    void schedule_arrival_sample() noexcept;
    // The idle pass over the placements idle_wanted_ marks, and the reports it needs from the renderer first.
    void take_idle_disturbance(GodotRenderer& renderer);
    void pose_idle_rows(GodotRenderer& renderer, std::uint32_t held_sample, const particles::StepExecutor* workers);
    // Brings the ships idle_stale_ships_ marks with 2 to the last idle sample.
    void pose_stale_idle(GodotRenderer& renderer, const particles::StepExecutor* workers);
    assets::Source compose_source_;
    FixedCamera compose_camera_{};
    sim::AssetId next_arrival_asset_{std::numeric_limits<sim::AssetId>::max() / 32U};
    sim::EntityId next_arrival_piece_{std::numeric_limits<sim::EntityId>::max() / 32U};
    [[nodiscard]] std::optional<SurfaceUpload> upload_surface(
        GodotRenderer& renderer, const vfs::Vfs& filesystem, scene::VfsAssetCache& cache,
        ComposeTextureCache& textures, SurfaceBindPoses& poses, sim::AssetId& next_asset,
        std::string_view model_path, std::uint32_t mesh_index, std::uint32_t submesh_index,
        const scene::LegacySelector& selector, const std::string& texture_path,
        const std::optional<std::array<std::uint8_t, 3>>& colour, const std::string& identity);
    // Planet.fx (t0 fallback) through space::plan_environment_effect with the scene light the legacy materials get.
    // nullopt with `skipped` set: the planner or a texture refused the surface; nullopt with it empty: the upload failed.
    [[nodiscard]] std::optional<SurfaceUpload> upload_planet_surface(
        GodotRenderer& renderer, const vfs::Vfs& filesystem, scene::VfsAssetCache& cache,
        ComposeTextureCache& textures, sim::AssetId& next_asset,
        std::string_view model_path, std::uint32_t mesh_index, std::uint32_t submesh_index,
        std::span<const scene::TextureBinding> resolved, const std::string& identity, std::string& skipped);
    // The bind-pose pose and model-space bounds of one surface, read from the model's own geometry: no renderer and no
    // upload are involved, so a surface that failed to upload measures the same as one that uploaded.
    [[nodiscard]] static SurfaceUpload measure_surface(const std::shared_ptr<const assets::Model>& owner,
        std::uint32_t mesh_index, std::uint32_t submesh_index, SurfaceBindPoses* poses);
    // A drawn surface the renderer refused still belongs to its live unit's selection volume: queues its measured bounds
    // on the batch (grown into live_bounds_ / live_hull_bounds_ at commit) without making a piece, so a skipped surface
    // changes only what is drawn. `local` is the surface's frame in the ship's model space; `hull` counts it for the hull box.
    static void keep_unuploaded_bounds(ComposeBatch& batch, scene::VfsAssetCache& cache, std::string_view model_path,
        std::uint32_t mesh_index, std::uint32_t submesh_index, const std::optional<std::size_t>& live_ship,
        const sim::math::Mat3x4& local, bool hull);
    // What every surface upload records once the renderer has it: the asset, its pass and its bind-pose bounds.
    [[nodiscard]] SurfaceUpload register_surface_upload(sim::AssetId asset, const std::shared_ptr<const assets::Model>& model,
        std::uint32_t mesh_index, std::uint32_t submesh_index, RenderPass pass, bool effect_clock, SurfaceBindPoses* poses = nullptr);
    [[nodiscard]] std::optional<SurfaceUpload> upload_shell(
        GodotRenderer& renderer, const vfs::Vfs& filesystem, scene::VfsAssetCache& cache,
        ComposeTextureCache& textures, sim::AssetId& next_asset, std::string_view model_path, std::uint32_t mesh_index,
        std::uint32_t submesh_index, std::string& status, bool neutral_distortion = false,
        const std::optional<std::array<float, 4>>& colour = std::nullopt);
    // A piece of hardpoint art: shown by the state of hardpoint `hardpoint`
    // of decisions_[decision].
    struct HardpointGate final {
        enum class Art : std::uint8_t { attached_model, damage_decal, engine_particle };
        std::size_t decision{};
        std::size_t hardpoint{};
        Art art{Art::attached_model};
        // An attached model's bone in its owner's skeleton; a death clone's clip can hide it (UA-12).
        std::optional<std::uint32_t> bone{};
    };
    struct GatedInstance final {
        sim::RenderInstance instance;
        std::optional<HardpointGate> gate;
        // A live ship's piece (#80): its ship and its frame in the ship's model space.
        std::optional<std::size_t> live;
        sim::math::Mat3x4 local{sim::math::identity_matrix()};
        // #427: its ship's shield shell, drawn while the ship's DEFEND runs.
        bool shield{};
        // LBS-12: a shield piece of a land base shield's dome, in the normal (false) or upgraded (true) colour; drawn while
        // live_domes_ has that state for its ship, whatever DEFEND does.
        std::optional<bool> dome_upgraded{};
        std::optional<std::uint32_t> alternate{};
        // WST-12: its ship's STEALTH sub-object (shown while cloaked), or a BASEMESH surface or
        // attached hardpoint model (hidden while cloaked, see switched_off_by_cloak).
        bool cloak{};
        bool cloak_hidden{};
        std::optional<bool> blast_charged{}; // BP-74: false=buildup, true=charged
        std::optional<std::array<std::uint8_t, 3>> colour; // current tint, restored on slot reuse
        bool colorizable{};
        std::optional<std::uint32_t> model_mesh{};
        bool skinned{}; // A model can mix plain surfaces with rigid-bone and weighted surfaces.
        bool cloak_shown{}; // WST-12: a STEALTH surface with an ordinary effect, drawn only while its ship is cloaked

        [[nodiscard]] std::optional<std::uint32_t> attachment_bone() const noexcept {
            if (gate && gate->art == HardpointGate::Art::attached_model) return gate->bone;
            return std::nullopt;
        }
    };
    // An attachment follows its socket's visibility on live units and death clones (HPT-07, UA-12).
    [[nodiscard]] bool attached_art_shown(const GatedInstance& piece) const;
    // Whether this piece is left out because its ship is cloaked, or because it is not (WST-12).
    [[nodiscard]] bool switched_off_by_cloak(const GatedInstance& piece, bool cloaked) const;
    // A ship that takes over the finished hardpoint art of `source` takes its turrets and the files it attached; its own damage stays.
    void reuse_attachments(std::size_t ship, std::size_t source);
    void rebuild_piece_index();
    void append_piece_index(std::size_t first_piece, std::size_t first_clip);
    void refresh_instances(const particles::StepExecutor* workers = nullptr, bool pieces_gathered = false);
    // Fills frame_pieces_ with the pieces the shown ships and the map own (PopulationIndex::gather).
    void gather_frame_pieces();
    [[nodiscard]] std::size_t hidden_decals(std::size_t decision) const;

    Options options_;
    bool trace_frames_{};
    double compose_ms_{};
    double refresh_ms_{};
    double idle_frame_ms_{};
    double idle_sample_ms_{};
    double idle_upload_ms_{};
    SkinPoseWork idle_skin_work_{};
    std::optional<scene::Scene> scene_;
    std::vector<scene::SpacePlacementDecision> decisions_;
    // Every composed piece, and those the hardpoint states show.
    std::vector<GatedInstance> pieces_;
    struct Tread {
        sim::EntityId piece{};
        std::uint32_t mesh{};
        animation::land_treads::Drive drive{};
        animation::land_treads::Motion motion{};
    };
    std::map<std::size_t, std::vector<Tread>> land_treads_;
    std::vector<std::uint32_t> live_alternates_;
    std::vector<std::uint32_t> live_alternate_counts_;
    std::vector<std::uint8_t> live_damage_stages_; // WBS-01: the type authors damage stages, so every alternate loads
    std::vector<std::uint8_t> live_has_alternates_; // WBS-03: the model names an alternate, so live_alternate_counts_ holds
    std::vector<std::uint32_t> live_effect_alternates_; // WBS-05: bit n: the model has effects for alternate n
    std::vector<std::uint8_t> live_alternate_fell_; // WBS-07: the shown alternate was reached from a higher one
    space::PopulationIndex piece_index_;
    space::AttachmentMarks attachment_marks_;
    std::vector<std::uint8_t> compose_errors_;
    std::vector<std::uint8_t> piece_visibility_;
    std::vector<std::uint8_t> piece_counts_;
    std::vector<std::size_t> frame_pieces_;
    std::vector<sim::RenderInstance> instances_;
    struct FogPiece {
        sim::EntityId source{};
        sim::RenderInstance instance;
        std::optional<std::uint32_t> alternate{};
        std::optional<std::array<float, 3>> neutral_colour{}; // FW-30
    };
    std::map<sim::EntityId, std::vector<FogPiece>> fog_models_;
    std::vector<sim::EntityId> fog_drawn_entities_;
    std::optional<std::uint32_t> pending_unit_sample_;
    std::optional<std::uint32_t> last_unit_sample_;
    sim::EntityId next_fog_piece_{std::numeric_limits<sim::EntityId>::max() / 16U};
    // Aligned with decisions_, then with each decision's hardpoints.
    std::vector<std::vector<scene::HardpointState>> hardpoint_states_;
    std::vector<sim::AssetId> uploaded_;
    // AVC-02: only animated additive materials, never static placement transforms.
    std::vector<sim::AssetId> effect_clock_assets_;
    std::optional<std::uint32_t> effect_sample_;
    std::map<sim::AssetId, RenderPass> passes_;
    // "<model> surface <n> shader <name>: <diagnostic>" per failed upload.
    std::vector<std::string> upload_failures_;
    std::uint64_t surfaces_uploaded_{};
    std::uint64_t instance_count_{};
    std::uint64_t attachments_drawn_{};
    std::uint64_t skinned_instances_{};
    std::uint64_t team_colour_variants_{};
    std::map<std::string, std::uint64_t> team_colour_status_;
    std::map<std::string, std::uint64_t> animation_status_;
    std::map<std::string, std::string> bound_idle_hulls_;
    std::map<std::string, std::string> static_hulls_;
    // One per animated placement (#145, idle_clips.hpp); instances index it.
    struct AnimatedInstance final { sim::EntityId entity{}; sim::AssetId asset{}; std::size_t idle{}; };
    std::vector<std::shared_ptr<const animation::Player>> clips_;
    std::vector<IdlePlacement> idle_placements_;
    // Caller-owned scratch; workers write disjoint rows and publication stays ordered.
    std::vector<std::uint8_t> diagnostic_fighters_;
    struct PreparedIdle {
        double fighter_sample_ms{}, fighter_palette_ms{};
        std::optional<animation::Pose> pose;
        GodotRenderer::PreparedSkinPose palette;
        SkinPoseWork work;
        bool failed{};
        bool unchanged{}; // palette byte-equal to the last upload of a clean placement
    };
    struct PreparedTurretBinding {
        sim::EntityId entity;
        sim::AssetId asset;
        GodotRenderer::PreparedSkinPose palette;
    };
    std::vector<PreparedIdle> prepared_idle_;
    std::vector<std::uint8_t> idle_consumed_;
    // PF idle skin: per placement, 1 while every instance holds idle_last_palette_ (set after a clean upload,
    // cleared by a renderer disturbance report, a failed or missing pose, or the serial path).
    std::vector<std::uint8_t> idle_clean_;
    std::vector<GodotRenderer::PreparedSkinPose> idle_last_palette_;
    std::vector<std::uint64_t> idle_disturbed_groups_;
    std::vector<std::uint8_t> idle_bind_failed_;
    std::vector<std::uint8_t> idle_wanted_;      // per placement: this pass poses it
    // Per placed ship: 1 while its idle pose is older than idle_posed_sample_ (it was hidden), 2 while it is being caught up.
    std::vector<std::uint8_t> idle_stale_ships_;
    std::optional<std::uint32_t> idle_posed_sample_; // the last sample the idle pass ran for
    bool idle_on_show_{};                        // the caller poses ships when they are shown (pose_shown_units)
    std::size_t idle_uploaded_{}, idle_skipped_{}, idle_visited_{}, idle_disturbed_{};
    std::array<std::uint64_t, 9> idle_causes_{}, idle_causes_seen_{};
    std::vector<std::vector<PreparedTurretBinding>> turret_staged_;
    struct TurretRow {
        std::size_t pose;
        std::span<const std::size_t> pieces;
    };
    std::vector<TurretRow> turret_piece_rows_;
    std::vector<std::size_t> ordinary_turret_rows_, hardpoint_turret_rows_;
    std::vector<std::string> turret_errors_;
    std::vector<std::uint8_t> turret_succeeded_, turret_ships_;
    std::vector<std::size_t> active_clips_;
    std::vector<std::optional<sim::math::Mat3x4>> prepared_transforms_;

    std::map<std::size_t, std::size_t> idle_live_ships_;
    std::map<sim::EntityId, std::size_t> contact_live_ships_;
    std::vector<sim::EntityId> contact_ship_entity_; // last entity recorded in contact_live_ships_ for each ship slot
    std::vector<std::vector<animation::BonePose>> contact_bones_;
    space::HeldPoses<sim::EntityId, sim::AssetId, GodotRenderer::PreparedSkinPose> held_poses_;
    std::vector<std::uint8_t> clip_effects_; // BP-78: ships posed by an attack clip in the last pose_live_clips()
    // #10181: the pose each clip-driven upload was composed in, which a proxy copy is put back to.
    std::map<sim::AssetId, std::vector<animation::BonePose>> clip_rest_;
    struct TurretBinding {
        std::shared_ptr<const animation::Player> player;
        animation::Pose pose;
        std::vector<animation::BonePose> bind_bones;
        std::size_t turret{};
        std::optional<std::size_t> barrel, idle, muzzle;
        std::optional<LivePose::TurretPose> applied;
        // Reports read the same owner socket as the surfaces. Inline guns use the hull root.
        std::optional<std::size_t> attachment_bone;
        bool parent_model{};
    };
    space::ComposeSlotPages<std::optional<TurretBinding>> turret_bindings_;
    // Bind-pose Players shared by model path (pf-mem-9); compose runs on the owner thread only, so no lock.
    // Bounded by the distinct model paths composed; cleared with the other compose slots.
    animation::PlayerShare bind_players_;
    // Idle clips bound once per (model, clip) for the population's life, like clips_ they index.
    struct IdleClipBinding final { std::optional<std::size_t> clip; std::string status; };
    std::map<std::pair<std::string, std::string>, IdleClipBinding> idle_clip_bindings_;
    // Cache the player independently of each ship's slot, which retirement can clear.
    struct LiveClipBinding final { std::shared_ptr<const animation::Player> player; std::string status; };
    std::map<std::tuple<std::string, std::string, bool>, LiveClipBinding> live_clip_bindings_;
    // Each attached model owns its own skeleton; hardpoint indices follow HardPoints.
    space::ComposeSlotPages<std::map<std::uint32_t, TurretBinding>> hardpoint_turret_bindings_;
    space::ComposeSlotPages<std::optional<TurretBinding>> parent_hardpoint_turret_bindings_;
    std::vector<AnimatedInstance> animated_instances_;
    // CSR index from idle placement index -> animated_instances_ indices (rebuilt lazily when animated_instances_ mutates).
    std::vector<std::uint32_t> idle_instance_offsets_;
    std::vector<std::uint32_t> idle_instance_indices_;
    std::vector<std::uint32_t> idle_uploaded_indices_;
    std::size_t idle_instance_indexed_count_{};
    bool idle_instance_index_dirty_{true};
    void ensure_idle_instance_index();
    std::map<std::string, animation::IdlePlayback> idle_playbacks_;
    // Object id -> the idle playback of a model projectile type, read whenever a slot of that type is classified.
    std::map<std::string, animation::IdlePlayback> projectile_idle_playbacks_;
    // Object id -> the Idle_Anim_00_Rate_Mod text that did not parse (rate 1 kept).
    std::map<std::string, std::string> idle_rate_rejected_;
    std::uint64_t idle_sample_failures_{};
    std::uint64_t animated_placements_{};
    std::optional<std::uint32_t> animation_sample_;
    std::uint64_t shadow_receiving_{};
    std::uint64_t shadow_variant_failures_{};
    float shadow_max_distance_{};
    GodotRenderer::LightingState lighting_;
    AttachedEffects attached_effects_;
    std::string failure_;
    std::string debug_ship_status_{"not_requested"};
    // #80: per placed ship, its decision index when drawn, and whether the
    // last pose_live() listed it; the reasons a live ship was not drawn.
    std::vector<std::optional<std::size_t>> live_decisions_;
    std::vector<std::optional<bool>> live_models_;
    std::map<std::string, std::shared_ptr<const std::vector<std::string>>> model_mesh_names_;
    std::vector<std::shared_ptr<const std::vector<std::string>>> live_mesh_names_;
    space::ComposeSlotPages<std::set<std::uint32_t>> live_script_hidden_meshes_;
    std::vector<bool> live_shown_;
    std::vector<bool> live_pieces_later_;   // LivePose::pieces_later of the shown slots
    std::vector<std::size_t> posed_ships_;  // the slots the last pose_live() set in live_shown_
    bool posed_known_{};
    std::vector<bool> live_death_clone_;  // per placed ship, PlacedShip::death_clone (fixed at compose)
    // #427: per placed ship, whether the last pose_live() gave it an active DEFEND; the
    // shield shell uploads and, per object id, what became of its shell.
    std::vector<bool> live_defend_;
    // WST-12: per placed ship, whether the last pose_live() gave it an active cloak; per object
    // id, what became of its STEALTH sub-object.
    std::vector<bool> live_stealth_;
    std::vector<bool> live_blast_charging_;
    std::vector<bool> live_blast_charged_;
    std::map<std::string, std::uint64_t> blast_meshes_shown_;
    std::map<std::string, std::string> stealth_shells_;
    std::uint64_t stealth_shells_shown_{};
    std::vector<sim::AssetId> shield_assets_;
    void set_shield_time(GodotRenderer& renderer, float seconds); // the shields' own binding of the effect clock (BP-23)
    std::map<std::string, std::string> shield_shells_;
    std::uint64_t shield_shells_shown_{};
    // LBS-12: the ships whose dome the last pose_live() raised, with the upgraded flag; empty without a raised base shield.
    std::map<std::size_t, bool> live_domes_;
    std::map<std::string, std::string> base_shield_domes_; // per object id, what became of its dome
    std::uint64_t base_shield_domes_shown_{};
    // #82: each live ship's model-space box (min, max) and last pose transform.
    std::vector<std::optional<std::pair<std::array<float, 3>, std::array<float, 3>>>> live_bounds_;
    // #8313: the same box over hull pieces only (no shield bubble, cloak or gate piece): the bar anchor's model bounds.
    std::vector<std::optional<std::pair<std::array<float, 3>, std::array<float, 3>>>> live_hull_bounds_;
    std::vector<std::optional<sim::math::Mat3x4>> live_transforms_;
    std::vector<bool> backdrop_ships_;
    struct MapObject final {
        std::array<float, 3> position{};
        std::vector<sim::EntityId> parts;
        float opacity{1.0F};
    };
    std::vector<MapObject> camera_objects_;
    std::set<std::size_t> camera_faded_ships_;
    std::vector<std::string> live_undrawn_;
    std::vector<std::string> launch_slots_undrawn_;
    std::vector<std::string> projectile_slots_undrawn_;
    // #8799: godot.log lines for live units without a drawn placement, a refused upload or a shader nothing draws.
    UndrawnLiveLog undrawn_log_;
    // #81: per placed ship, the index in clips_ of its PlacedShip::clip, and
    // the skinned pieces that clip poses; "<object> <clip>" -> binding status.
    struct LiveClipInstance final {
        std::size_t ship{};
        sim::EntityId entity{};
        sim::AssetId asset{};
        std::int32_t skin_attachment{-1}; // Explicit non-root connection on a weighted mesh.
    };
    std::vector<std::optional<std::size_t>> live_clips_;
    std::vector<std::optional<std::size_t>> live_alternate_clips_; // #76
    // One row per clip type, then the ship's melee duel clips. Empty for a ship without land motion.
    std::vector<std::vector<std::optional<std::size_t>>> land_clips_;
    // UA-16: the ATTACK clips after the first, in index order (the first is in land_clips_). UA-15: the layered types.
    struct LandAttack final { std::vector<std::size_t> further; bool layered{}; };
    std::vector<LandAttack> land_attacks_;
    [[nodiscard]] std::optional<std::size_t> land_clip_index(std::size_t ship, std::size_t selector) const noexcept;
    std::vector<std::optional<IdlePlacement>> land_idle_;
    std::map<std::size_t, std::size_t> land_holster_bones_; // WLAN-20: ship -> holster bone
    std::map<std::pair<std::string, std::string>, std::size_t> land_clip_bindings_;
    std::map<std::size_t, std::string> land_clip_stems_; // clip index -> lowercase .ala stem, node-stable
    // WBP-55: the faction clips of each capture point ship, by variant (null: that one did not bind).
    struct CapturePointClips final {
        std::vector<std::pair<std::string, std::uint32_t>> factions; // Faction_Anim_Subindex rows
        std::vector<std::shared_ptr<const animation::Player>> idle, transition;
        std::shared_ptr<const animation::Player> current;
        double since{}; // the tick the current clip started
    };
    std::map<std::size_t, CapturePointClips> capture_clips_;
    bool bind_capture_point_clips(ComposeContext& context, std::size_t ship, const scene::Placement& placement,
        const assets::Model& model);
    // UA-05 and LBS-12: power transitions and the generator's separate, looping shield clips.
    struct BasePowerClipSet final {
        std::shared_ptr<const animation::Player> down, up;
        std::shared_ptr<const animation::Player> shield_on, shield_off;
    };
    std::map<std::size_t, BasePowerClipSet> base_power_clips_;
    bool bind_base_power_clips(ComposeContext& context, std::size_t ship, const scene::Placement& placement,
        const assets::Model& model);
    std::vector<LiveClipInstance> live_clip_instances_;
    struct HeldClip {
        animation::ClipPosition position;
        std::vector<animation::BonePose> bones;
        bool hidden{};
    };
    std::map<std::size_t, HeldClip> held_clips_;
    struct PreparedLiveClip {
        double fighter_sample_ms{}, fighter_palette_ms{};
        const animation::Player* player{};
        bool terminal{}, cached{}, hidden{}, consumed{};
        std::span<const std::size_t> clips;
        std::vector<std::pair<std::span<const std::uint8_t>, std::int32_t>> geometry;
        animation::Pose sample;
        bool pose{};
        GodotRenderer::PreparedSkinPose palette;
        GodotRenderer::PreparedSkinPose visible_skin, hidden_skin;
        std::string failure;
    };
    std::vector<PreparedLiveClip> prepared_clips_;
    std::span<const LiveClipPose> pending_clip_poses_;
    void prepare_live_clip(std::size_t index);
    [[nodiscard]] bool prepare_live_transforms(std::span<const LivePose> poses, const particles::StepExecutor& workers);
    // Immutable compose templates for reusable launch-clone slots. No per-instance
    // renderer state or pose survives parking; shared mesh uploads stay warm.
    struct ParkedShip {
        std::vector<GatedInstance> pieces;
        std::vector<LiveClipInstance> clips;
        std::vector<AnimatedInstance> animated;
    };
    std::map<std::size_t, ParkedShip> parked_ships_;
    std::map<std::string, std::string> live_clip_status_;
    std::uint64_t live_clip_poses_{};
    std::uint64_t live_clip_hidden_bones_{};
    std::vector<bool> live_retired_;
    std::vector<std::size_t> live_identity_;  // by live ship; a short vector or the ship's own index = its own slot
    [[nodiscard]] const scene::Placement* live_placement(std::size_t ship) const noexcept;
    std::size_t live_released_assets_{};
    std::size_t session_records_skipped_{};
    std::vector<std::uint32_t> skipped_session_records_;
    std::vector<std::uint32_t> environment_records_; // retained for later arrival composition
    // Historical compose assignments: reports are also written after release.
    std::vector<std::vector<sim::AssetId>> hull_surface_assets_;
    // The debug object's XML type and placed yaw (its marker's own yaw).
    std::string debug_ship_type_{"SpaceUnit"};
    float debug_ship_yaw_{};
    std::size_t map_placements_{};
    std::function<void()> on_classified_;
    std::function<void(const BattleFiles&)> on_files_counted_;
    struct FileCount final {
        BattleFiles files;
        std::set<std::string> models, textures;
        std::map<std::string, std::uint64_t> mounted; // with the bytes of their files
        std::set<std::pair<std::string, std::size_t>> surfaces; // of a model
        std::set<std::pair<std::string, std::string>> types; // object and model
    };
    void count_files(ComposeContext& context, FileCount& count, std::size_t first, std::size_t last);
    // Set once compose has planned the attached effects; a state change
    // re-plans them only from then on.
    bool composed_{};

    // The arrival read-ahead (#5097). Declared last: the readers and the workers end before anything they read.
    struct AheadPlan final {
        std::vector<std::pair<std::string, scene::TextureProcessing>> textures;
        std::vector<std::string> models;     // attached hardpoint models, decoded ahead
        std::shared_ptr<scene::VfsAssetCache> pin; // keeps the decoded models of the plan alive until the append used them
        double milliseconds{};
        bool drawn{};
    };
    struct AheadTicket final {
        std::future<AheadPlan> plan;
        AheadPlan result;
        AheadState state{AheadState::pending};
        bool offered{};
    };
    std::map<std::uint64_t, AheadTicket> ahead_tickets_;
    std::unique_ptr<scene::TexturePrefetch> ahead_prefetch_;
    scene::TexturePrefetch* ahead_in_use_{};
    std::uint64_t next_ahead_ticket_{1};
    double ahead_preflight_ms_{};
};

} // namespace eawr::presentation::godot_backend
