#pragma once

#include "eawr/core/result.hpp"
#include "eawr/diagnostics/memory_capacity.hpp"

#include "eawr/assets/map.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/animation/idle_playback.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/presentation/live/unit_fade.hpp"
#include "eawr/presentation/proxy_reservation.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "eawr/scene/hardpoint_state.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/snapshot.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::vfs { class Vfs; }
namespace eawr::presentation::particles { class StepExecutor; }

namespace eawr::presentation::godot_backend {

class GodotRenderer;

// The live view's existing population operations, independent of battle domain.
// Implementations own model slots, playback and uploads; consumers borrow queries
// for the presented frame and submit the same ordered pose batches as before.
class BattleScene {
public:
    struct PlacedUnit final {
        std::string object_id;
        assets::SourceVec3 position{};
        float yaw_degrees{};
        // #80: a live-session unit when nonzero. Any drawable type is
        // accepted, one that draws nothing is reported, not fatal, and its
        // pieces follow pose_live() from the session's snapshots.
        sim::EntityId live_entity{};
        std::optional<std::array<std::uint8_t, 3>> team_colour{};
        // Without team_colour: the map record whose placement's colour it takes.
        std::optional<std::uint32_t> colour_record{};
        // #81: a live ship that plays this clip (a death clone's DIE
        // clip) under pose_live_clips() instead of its idle clip.
        std::string clip{};
        // #76: a second clip it switches to (a SPOILER_LOCK craft's UNDEPLOY beside its DEPLOY
        // clip, AB-31); LiveClipPose::alternate picks it.
        std::string alternate_clip{};
        // #6554: the clip is a SUPER_LASER's attack clip, played over the model's idle clip (which keeps playing
        // whenever the attack clip is not posed), unlike a death or S-foil clip that replaces it.
        bool clip_over_idle{};
        bool land_motion{};
        std::vector<std::pair<std::string, std::uint32_t>> duel_clips{};
        // #81: a death clone (counted apart from the session's units), with
        // or without a clip.
        bool death_clone{};
        // #391: a hardpoint's breakoff prop (counted apart as well).
        bool breakoff{};
        // #79: a slot for a craft launched after tick zero (counted apart as well).
        bool launch_slot{};
        bool placement_preview{}; // WR-12: a visual clone, with attached particle emitters hidden
        // #456: a model slot for a projectile in flight (BattleEffects' pools; counted apart).
        bool projectile_slot{};
        bool beacon_model{}; // HCB-12: reusable beacon model, counted apart from session units.
        bool ability_proxy_owner{}; // WAB-75: explicit ability-created visual slot.
        bool construction{};
        // #427: its type has a DEFEND ability, so its SHIELD sub-object is composed as the
        // shield shell pose_live() shows while LivePose::defend_active (BP-22).
        bool defend_shell{};
        // WST-12: its type has STEALTH, so its STEALTH sub-object is composed as the cloak
        // pose_live() shows while LivePose::stealth_active, hiding BASEMESH and the hardpoints.
        bool stealth_shell{};
    };

    struct LivePose final {
        std::size_t ship{};
        sim::math::Vec3 position{};
        sim::math::Fixed yaw_degrees{};
        sim::math::Fixed roll_degrees{};
        // R-ROT-01's pitch (positive lowers the nose): a squadron craft's climb or dive (#506,
        // space-fighters FM-02) or a tumbling breakoff prop's (#391); zero for a ship.
        sim::math::Fixed pitch_degrees{};
        // Hardpoint states in the type's HardPoints order; empty keeps them.
        std::vector<scene::HardpointState> hardpoints{};
        // #427: the unit's DEFEND ability runs, so its shield shell shows (BP-22).
        bool defend_active{};
        // LBS-12: the unit's land base shield is up: its dome shows, true in the upgraded colour. Empty: no dome.
        std::optional<bool> dome_upgraded{};
        // WST-12: the unit's cloak is on: the STEALTH sub-object shows instead of the hull.
        bool stealth_active{};
        bool blast_charging{};
        bool blast_charged{};
        std::optional<double> construction_hull{};
        // WBS-03: the alternate the type's damage stages pick at this health (land buildings and empty pads).
        std::optional<std::uint32_t> damage_alternate{};
        // Reusable launch slots bind to the simulation unit currently occupying them.
        sim::EntityId entity{};
        struct TurretPose { sim::math::Fixed yaw{}, pitch{}; bool xy_only{}, barrel{}; };
        std::optional<TurretPose> turret{};
        struct HardpointTurretPose { std::uint32_t hardpoint{}; TurretPose angles{}; };
        std::vector<HardpointTurretPose> hardpoint_turrets{};
        // The slot is posed for what follows it, but instances() leaves its pieces out: the caller lists them itself once
        // the frame's camera is final.
        bool pieces_later{};
    };

    struct LiveClipPose final {
        std::size_t ship{};
        animation::ClipPosition position{};
        float blend_from{};
        bool alternate{}; // PlacedShip::alternate_clip (#76)
        std::optional<std::size_t> land_type{};
        std::optional<std::size_t> outgoing_land_type{};
        animation::ClipPosition outgoing_position{};
        float land_blend{};
        // UA-15: the firing clip played as a layer over the land clip above, blend included.
        std::optional<std::size_t> land_layer{};
        animation::ClipPosition layer_position{};
        // BP-78: an attack clip that also runs the model's proxies on the bones it shows.
        bool effects{};
        // UA-05, LBS-12: power_down, power_up, shield_on or shield_off takes the place of the clips above.
        std::optional<std::size_t> power_type{};
        // Borrowed from the active infantry clone until the joined clip pass returns.
        std::span<const animation::BonePose> last_stance{};
        // WLAN-20: the holster bone and the translation it takes on top of the pose above.
        std::optional<std::size_t> holster_bone{};
        std::array<float, 3> holster_offset{};
    };

    struct LiveShipBox final {
        sim::math::Mat3x4 model_to_world{};
        std::array<float, 3> low{};
        std::array<float, 3> high{};
        std::array<float, 3> hull_low{}; // #8313: bounds of the hull pieces alone (no shield bubble)
        std::array<float, 3> hull_high{};
        bool has_hull{};
    };

    struct Update final {
        // This frame's population instances; they replace the previous ones.
        std::optional<std::vector<sim::RenderInstance>> instances;
        // Capture this frame too, to the capture path with this suffix before
        // its extension.
        std::optional<std::string> capture_suffix;
        // Keep running past the timed frames (the live run is not done yet).
        bool hold{};
        // #453 BEP-03: the player quit; the run ends this frame, timed frames or not.
        bool quit{};
        // The live source stopped (the simulation thread failed): the view keeps the last
        // instances and shows this on screen. An interactive view keeps running; a capture run
        // fails with it.
        std::optional<std::string> error;
        // TSW-15: the map records of environment-drawn objects (a planet backdrop) the battle has destroyed so far, in
        // the order seen; the environment view stops drawing them. Cumulative, so a frame may repeat a record. A view of the
        // debris props' own list (no per-frame copy): valid only for the frame that returned it.
        std::span<const std::uint32_t> hidden_environment_records;
        // N1: work this frame still owes the live step: the unit emitters' last batch is running on the particle
        // workers while the caller did other work. The view calls it once, after its instance copy and submit and
        // before any capture or the end of the step, then nothing else of the frame is outstanding. Empty when the
        // frame is already complete. A failure fails the live step like a failed frame does.
        std::function<core::Result<void>()> finish;
    };

    virtual ~BattleScene() = default;
    [[nodiscard]] virtual diagnostics::MemoryCapacity memory_capacity() const {
        diagnostics::MemoryCapacity result; result.complete = false; return result;
    }
    virtual void owner_census(diagnostics::OwnerCensus&) const {}
    [[nodiscard]] virtual sim::tactical::BattleDomain domain() const noexcept = 0;
    // Start the streamed textures of every placed ship of these object types (GodotRenderer::prefetch_textures).
    virtual void prefetch_textures(GodotRenderer&, const std::set<std::string>&) const {}
    // Source coordinates (+Z up). Space supplies the existing battle plane.
    [[nodiscard]] virtual std::optional<ui::Vec3f> ground_point(const ui::PickRay& ray) const noexcept = 0;

    // The existing screen-to-plane query used to place world UI at a unit's height.
    [[nodiscard]] std::optional<ui::Vec3f> point_at_height(const ui::PickRay& pick, const float height) const {
        if (std::abs(pick.direction[2]) < 1.0e-6F) return std::nullopt;
        const float distance = (height - pick.origin[2]) / pick.direction[2];
        if (distance < 0.0F) return std::nullopt;
        return ui::Vec3f{pick.origin[0] + distance * pick.direction[0],
                        pick.origin[1] + distance * pick.direction[1], height};
    }

    [[nodiscard]] virtual bool append_live_ships(GodotRenderer& renderer, const vfs::Vfs& filesystem,
                                        std::span<const PlacedUnit> ships) = 0;
    // #5097: read the models and textures a later append_live_ships of `ships` will ask for on worker threads, so
    // that append finds them decoded and only uploads. A ticket (0 = unsupported or refused) is polled until
    // ready, spent by one append (`use`) and released. Presentation only; nothing here touches the renderer or the scene.
    enum class AheadState : std::uint8_t { pending, ready, failed };
    struct AheadStats final {
        std::uint64_t planned{}, decoded{}, unplanned{}, held_bytes_peak{};
        double preflight_ms{};
    };
    [[nodiscard]] virtual std::uint64_t arrival_ahead_begin(const vfs::Vfs&, std::span<const PlacedUnit>) { return 0; }
    [[nodiscard]] virtual AheadState arrival_ahead_poll(std::uint64_t) { return AheadState::failed; }
    // While `use` is set, the next appends take their textures from the read-ahead of the ticket.
    virtual void arrival_ahead_use(std::uint64_t, bool) {}
    virtual void arrival_ahead_release(std::uint64_t) {}
    [[nodiscard]] virtual AheadStats arrival_ahead_stats() const { return {}; }
    // #5097 PR 2: append_live_ships spread over frames. begin stages the ships (their slots exist at once, nothing is
    // drawn); each step runs queued compose steps for about `budget_ms` (negative: all of them) and says where it is.
    // Any other append, or a later begin, first finishes a pending one, so the scene is never appended to out of order.
    // `ticket` (0 = none) is a read-ahead ticket whose decoded textures the steps take.
    enum class AppendState : std::uint8_t { idle, pending, done, failed };
    [[nodiscard]] virtual bool begin_live_append(GodotRenderer&, const vfs::Vfs&, std::span<const PlacedUnit>, std::uint64_t) {
        return false;
    }
    [[nodiscard]] virtual AppendState step_live_append(double) { return AppendState::idle; }
    // All model slots, including those appended by independent projectile pools.
    // The borrowed span is invalidated by a subsequent append.
    [[nodiscard]] virtual std::span<const PlacedUnit> placed_units() const noexcept = 0;
    [[nodiscard]] virtual std::optional<std::uint64_t> live_copy_bytes(const GodotRenderer&, std::size_t) const {
        return std::nullopt;
    }
    [[nodiscard]] virtual ProxyResult append_model_proxies(GodotRenderer&, std::size_t,
        std::span<const PlacedUnit>) { return {ProxyOutcome::invalid_recipe, 0, "proxy_append_unsupported"}; }
    // #10181: put the clip-driven pieces of `ship` back to the pose a freshly composed model starts in. A proxy copy takes
    // its source's last pose, which can be mid S-foil, deploy or death clip.
    virtual void rest_live_ship(GodotRenderer&, std::size_t) {}
    virtual void bind_live_identity(std::size_t ship, std::size_t identity_ship) = 0;
    virtual void defer_unit_sample(std::uint32_t sample) noexcept = 0;
    virtual void draw_fog_models(GodotRenderer& renderer, const live::FogGhosts& memory,
                         std::vector<sim::RenderInstance>& output) = 0;
    [[nodiscard]] virtual const std::string& failure() const noexcept = 0;
    [[nodiscard]] virtual std::size_t fog_model_pieces(sim::EntityId entity) const noexcept = 0;
    // Report only: the damage stage the copy in the fog shows; empty when none of its pieces belongs to one.
    [[nodiscard]] virtual std::optional<std::uint32_t> fog_model_alternate(sim::EntityId) const noexcept { return {}; }
    // FW-30: the neutral colour the copy was given, or nothing for a copy that keeps the colour it had.
    [[nodiscard]] virtual std::optional<std::array<float, 3>> fog_model_neutral_colour(sim::EntityId) const noexcept { return {}; }
    [[nodiscard]] virtual const std::vector<sim::RenderInstance>& instances() const noexcept = 0;
    [[nodiscard]] virtual const animation::Player* live_clip(std::size_t ship, bool alternate = false) const noexcept = 0;
    // WBP-55: points a capture point's ship at its faction's idle or transition clip and returns the looping position
    // to pose it at; none for a ship without such clips. A variant the model does not have leaves the current clip.
    [[nodiscard]] virtual std::optional<animation::ClipPosition> capture_point_clip(std::size_t, bool /*transition*/,
        std::string_view /*faction*/, std::uint32_t /*pick*/, double /*tick*/) { return std::nullopt; }
    // UA-05, LBS-12: the object's power transition or shield clip, null when absent.
    [[nodiscard]] virtual const animation::Player* base_power_clip(std::size_t, std::size_t) const noexcept { return nullptr; }
    // Report only: a capture point ship's clip length and the bones its last pose shows.
    [[nodiscard]] virtual std::string capture_point_state(std::size_t) const { return {}; }
    // The second number is a clip type, or a clip_variant() of one (live/land_attack_clips.hpp).
    [[nodiscard]] virtual const animation::Player* land_clip(std::size_t, std::size_t) const noexcept { return nullptr; }
    // UA-16: how many ATTACK clips the ship's model bound, and UA-15: whether its type plays them as a layer.
    [[nodiscard]] virtual std::size_t land_attack_clips(std::size_t) const noexcept { return 0; }
    [[nodiscard]] virtual bool land_attack_layered(std::size_t) const noexcept { return false; }
    // The lowercase .ala stem of a bound land clip (the key of AnimationSFXMaps.txt).
    [[nodiscard]] virtual const std::string* land_clip_stem(std::size_t, std::size_t) const noexcept { return nullptr; }
    // WLAN-20: the bone a land ship's Holster_Weapon_Bone_Name names in its model; none without HOLSTER_WEAPON or the bone.
    [[nodiscard]] virtual std::optional<std::size_t> land_holster_bone(std::size_t) const noexcept { return {}; }
    // WBS-03: the highest alternate the ship's model has any part for; empty when it has none or is not composed.
    [[nodiscard]] virtual std::optional<std::uint32_t> live_highest_alternate(std::size_t) const noexcept { return {}; }
    // Both are standing loops. Never manufacture a shot, stride or death to fill a missing idle.
    [[nodiscard]] std::optional<std::size_t> land_stance(const std::size_t ship) const noexcept {
        for (const auto type : {animation::clip_types::idle, animation::clip_types::attack_idle})
            if (land_clip(ship, type)) return type;
        return {};
    }
    [[nodiscard]] virtual std::span<const animation::BonePose> land_death_source(
        sim::EntityId, std::size_t, std::size_t, std::size_t) const noexcept { return {}; }
    [[nodiscard]] virtual std::optional<animation::ClipPosition> land_idle_position(std::size_t, std::uint64_t) const noexcept { return {}; }
    [[nodiscard]] virtual bool live_clip_terminal_hidden(std::size_t ship) const noexcept = 0;
    [[nodiscard]] virtual std::span<const sim::EntityId> live_hull_entities(std::size_t ship) const = 0;
    [[nodiscard]] virtual std::optional<LiveShipBox> live_ship_box(std::size_t ship) const = 0;
    [[nodiscard]] virtual std::optional<sim::math::Vec3> live_hardpoint_anchor(
        sim::EntityId, std::size_t, std::uint32_t) const { return std::nullopt; }
    [[nodiscard]] virtual bool live_ship_drawn(std::size_t ship) const noexcept = 0;
    [[nodiscard]] virtual bool live_attachment_bound(std::size_t, std::size_t) const { return false; }
    virtual bool hide_sub_object(sim::EntityId, std::string_view, bool) { return false; }
    [[nodiscard]] virtual std::span<const sim::EntityId> live_ship_entities(std::size_t ship) const = 0;
    [[nodiscard]] virtual std::optional<bool> live_ship_model_present(std::size_t ship) const noexcept = 0;
    [[nodiscard]] virtual bool pose_live(std::span<const LivePose> poses, const particles::StepExecutor* workers = nullptr) = 0;
    // Publish instances after clip sampling and procedural bone edits have finished.
    [[nodiscard]] virtual bool compose_live_pieces(const particles::StepExecutor* workers = nullptr) = 0;
    virtual void pose_land_treads(GodotRenderer&) {}
    [[nodiscard]] virtual bool pose_live_clips(GodotRenderer& renderer, std::span<const LiveClipPose> poses,
        const particles::StepExecutor* workers = nullptr) = 0;
    [[nodiscard]] virtual bool pose_live_turrets(GodotRenderer& renderer, std::span<const LivePose> poses,
        std::span<const LiveClipPose> clips, const particles::StepExecutor* workers = nullptr) = 0;
    virtual void pose_pending_units(GodotRenderer& renderer, const particles::StepExecutor* workers = nullptr) = 0;
    // Poses the ships of this frame's list whose idle pose was left behind while they were hidden. Call it with the
    // complete list, before pose_live().
    virtual void pose_shown_units(GodotRenderer&, std::span<const LivePose>, const particles::StepExecutor* = nullptr) {}
    virtual void prepare_fog_model_capture() = 0;
    [[nodiscard]] virtual bool remember_fog_model(GodotRenderer& renderer, sim::EntityId entity, std::size_t ship,
        std::span<const animation::BonePose> neutral_pose = {},
        std::optional<std::array<float, 3>> neutral_colour = {},
        // FW-25: first knowledge uses the immutable composed start placement with
        // the art of this damage stage, before the object has ever been submitted.
        std::optional<std::uint32_t> initial_stage = {}) = 0;
    virtual void restore_live_ship(GodotRenderer& renderer, std::size_t ship) = 0;
    virtual void retire_live_ship(GodotRenderer& renderer, std::size_t ship, bool reusable = false) = 0;
    virtual void set_live_opacity(GodotRenderer& renderer, std::size_t ship, float opacity) = 0;
    virtual void set_live_colour(GodotRenderer& renderer, std::size_t ship,
        const std::optional<std::array<std::uint8_t, 3>>& colour) = 0;
    virtual void trace_frames(bool enabled) noexcept = 0;
};

} // namespace eawr::presentation::godot_backend
