#pragma once

// The galactic mode's view model: what the galaxy scene draws, built from one
// snapshot for one local seat. Engine-free, so a root contract test can check
// it without Godot.
//
// Coop (ADR-020, docs/galactic-architecture.md section 9): the view reads the
// local seat and its faction separately. Ownership colours and relations come
// from the faction (the player the seat sits in); camera and selection belong
// to the seat. A seat is never taken for an owner.

#include "galaxy_snapshot_stub.hpp"
#include "fleet_visibility.hpp"
#include "eawr/sim/galactic/snapshot.hpp"

#include "eawr/presentation/renderer.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::viewer::galactic {

struct ViewResult;

// Fixture startup only. Travel stays with locomotion; all fixture fleets begin in orbit.
inline constexpr PlayerId synthetic_neutral_owner = 4;
[[nodiscard]] sim::galactic::GalacticSetup synthetic_live_setup();

// Immutable simulation values supply every dynamic field. Metadata supplies art/faction
// names and the admitted seat roster; explicit scene-only objects never enter the sim.
// `projection` (#8428) is the local player's observed fleets of this same publication and visibility when the caller has
// already projected them (the fleet HUD's projection without departing-transport exclusions); the view reads only its
// presence rows and card fleets, which the HUD's traits, capacity and ranks never change. Null projects here.
[[nodiscard]] ViewResult build_live_view(const sim::galactic::GalacticSnapshot& snapshot,
    const GalaxySnapshotStub& metadata, SeatId seat, PlayerId neutral_owner,
    std::span<const ObjectId> scene_objects = {}, FleetMapVisibility visibility = {},
    const sim::galactic::FleetIntelligence* projection = nullptr);

// Source basis (X, Y on the galaxy plane, Z up), floats for presentation only.
struct Vec3 final {
    float x{};
    float y{};
    float z{};
    friend constexpr bool operator==(const Vec3&, const Vec3&) noexcept = default;
};

struct Rgb final {
    float r{};
    float g{};
    float b{};
    friend constexpr bool operator==(const Rgb&, const Rgb&) noexcept = default;
};

// Stock `Color` of the Neutral faction, for planets the snapshot gives no owner
// (fixture data until the galactic loaders supply faction data).
inline constexpr std::array<std::uint8_t, 4> neutral_colour{100, 100, 100, 255};

struct LocalView final {
    SeatId seat{};
    // The player the seat is seated in: the faction it commands.
    PlayerId player{};
    std::string faction;
    // Every active seat commanding the same player, the local seat included,
    // in ascending seat order (two in coop).
    std::vector<SeatId> faction_seats;
};

// How an owner relates to the local faction (never to the local seat).
enum class Relation : std::uint8_t { own, other, neutral };
[[nodiscard]] std::string_view to_string(Relation relation) noexcept;

struct PlanetView final {
    ObjectId id{};
    std::string name;
    std::string model; // what is drawn: the destroyed model while the planet is destroyed and the type authors one
    std::string destroyed_model; // the type's authored destroyed-state model (empty: none), preloaded with the scene
    Vec3 position;
    float scale{1.0F};
    std::optional<PlayerId> owner;
    std::string owner_faction;
    Rgb colour;
    Relation relation{Relation::neutral};
    PlanetAbilityMetadata ability{};
    PlanetWeatherMetadata weather{};
    PlanetInfoMetadata info{};
};

struct RouteView final {
    ObjectId id{};
    ObjectId from{};
    ObjectId to{};
    Vec3 a;
    Vec3 b;
    // WGP-11: a route between two planets of the same faction is typed;
    // different owners, or a neutral or empty end, give a neutral route.
    bool typed{};
    Rgb colour;
};

// One marker per faction per orbited planet (WGUI-28 keeps one representative
// per faction), plus one per fleet in transit.
struct FleetMarker final {
    ObjectId planet{};  // the orbited planet; 0 in transit
    ObjectId fleet{};   // the representative (lowest ID) fleet
    PlayerId owner{};
    std::string faction;
    Rgb colour;
    Relation relation{Relation::other};
    Vec3 position;
    bool transit{};
    std::uint32_t fleets{};
    std::uint32_t members{};
    ObjectId destination{};
    Vec3 facing;
    friend bool operator==(const FleetMarker&, const FleetMarker&) = default;
};

struct Bounds final {
    Vec3 min;
    Vec3 max;
};

// One fleet the map shows the local player (the admitted rows of build_live_view, before the markers group them).
struct ShownFleet final {
    ObjectId fleet{};
    PlayerId owner{};
    friend bool operator==(const ShownFleet&, const ShownFleet&) = default;
};

struct GalaxyView final {
    std::uint64_t tick{};
    LocalView local;
    std::vector<PlanetView> planets;
    std::vector<RouteView> routes;
    std::vector<FleetMarker> fleets;
    // Every fleet the map admits for the local player, by id: what a presentation reader may name (the developer console).
    // Live views only; a fleet with no members is a hidden or script-only object and is never listed.
    std::vector<ShownFleet> shown_fleets;
    // Union of the planets' world boxes (position +- skeleton_planet_radius x scale).
    Bounds bounds;
};

// The skeleton's planet extent and orbit-marker offset in world units per unit
// of planet scale. Project values: the real model bounds and the fleet model
// arrive with the planet and fleet presentation work (WGP-04, WGP-16).
inline constexpr float skeleton_planet_radius = 9.0F;
inline constexpr float skeleton_orbit_offset = 18.0F;

struct ViewResult final {
    std::optional<GalaxyView> view;
    std::string failure;
};

// Validates the snapshot's references and builds the view for `local_seat`,
// which must be an active seat of the snapshot.
[[nodiscard]] ViewResult build_view(const GalaxySnapshotStub& snapshot, SeatId local_seat);

// A basic orbit camera over the galaxy plane, one per seat. Angles in degrees;
// pitch is the downward angle from the plane. The full galactic camera (planet
// focus, zoom flights, WGUI-57..65) is separate work.
struct OrbitCamera final {
    Vec3 target;
    float yaw_degrees{};
    float pitch_degrees{60.0F};
    float distance{1000.0F};
};

// #5617: the flattest overview pitch (degrees above the galaxy plane); the single tuning point for the tilt floor.
inline constexpr float orbit_min_pitch = 10.0F;
inline constexpr float orbit_max_pitch = 89.0F;
inline constexpr float orbit_min_distance = 60.0F;
inline constexpr float orbit_max_distance = 6000.0F;
// #5617: farthest overview zoom-out as a multiple of the authored overview pullback (1 = the old and still the
// zoom-in limit), one wheel notch multiplies the pullback by overview_zoom_step, and the eye never goes beyond
// overview_zoom_max_distance, chosen so the far half of the galaxy (the eye distance plus the fitted galaxy radius,
// at most about a quarter of the pullback) stays inside the 10000 far plane even at the lowest pitch.
inline constexpr float overview_zoom_out_max_factor = 1.8F;
inline constexpr float overview_zoom_step = 1.12F;
inline constexpr float overview_zoom_max_distance = 8000.0F;
// WGP-194: the two GUI events the original starts itself on the map, named by no XML tag (debug build; stock
// sfxeventsgui.xml defines both). A planet becoming selected plays the first; each planet zoom flight, in or out, the second.
inline constexpr std::string_view planet_select_cue = "Planet_Dialog_Appears";
inline constexpr std::string_view planet_zoom_cue = "GUI_Zoom";

// Frames the whole galaxy at the given aspect and vertical field of view.
[[nodiscard]] OrbitCamera overview_camera(const GalaxyView& view, float aspect, float vertical_fov_degrees);
// Pan in camera-relative galaxy-plane units, rotate, zoom by a factor; the
// target stays on the plane and inside the panning box.
void pan(OrbitCamera& camera, const GalaxyView& view, float right, float forward);
void orbit(OrbitCamera& camera, float yaw_degrees, float pitch_degrees);
void zoom(OrbitCamera& camera, float factor);
// WGUI-58: the panning box is the union of the planet boxes padded on each
// side by 0.15 x its half-size.
[[nodiscard]] Bounds pan_bounds(const GalaxyView& view);

// Render-basis camera for the renderer: (x, y, z) source -> (x, z, -y).
[[nodiscard]] presentation::FixedCamera fixed_camera(
    const OrbitCamera& camera, std::uint32_t width, std::uint32_t height, float vertical_fov_degrees);
[[nodiscard]] std::array<float, 3> render_point(const Vec3& source) noexcept;
[[nodiscard]] float galactic_vertical_fov(std::uint32_t width, std::uint32_t height) noexcept;
// #9053: a layer whose render target still has its old size (own) cannot draw the common camera of the new window size
// (camera) without stretching, so it draws with a COVERING camera: the vertical angle is raised just enough that its
// frustum contains the whole frustum of the common camera (the angle of the common camera when the old target is the
// wider one). The layer's picture is shown scaled about the screen centre by stale_layer_scale (>= 1 in both axes, so it
// overflows the window and the overflow is cropped, never an uncovered edge), which puts every point exactly where the
// common camera puts it: every layer, the HUD and picking agree on every frame, at any aspect. Equal sizes: the common
// camera and the scale (1, 1). The picture is a little coarser in one axis while it waits, for a few frames.
[[nodiscard]] float stale_layer_vertical_fov(std::uint32_t own_width, std::uint32_t own_height,
    std::uint32_t camera_width, std::uint32_t camera_height) noexcept;
[[nodiscard]] std::array<float, 2> stale_layer_scale(std::uint32_t own_width, std::uint32_t own_height,
    std::uint32_t camera_width, std::uint32_t camera_height) noexcept;

// #9053: the four layers' pictures are drawn in a chain (layer 1 into the target of layer 2, 2 into 3, 3 into 0, 0 on the
// window). Given each layer's own target size, the scale of each layer's picture inside its destination (the next
// layer's target, or the window for layer 0) so that every layer ends up where the common camera of camera_width x
// camera_height puts it: the product along the chain is that layer's stale_layer_scale. (1, 1) for a layer and the layer
// above it that have the camera's size.
[[nodiscard]] std::array<std::array<float, 2>, 4> layer_picture_scales(
    const std::array<std::array<std::uint32_t, 2>, 4>& own_sizes, std::uint32_t camera_width,
    std::uint32_t camera_height) noexcept;

// Replaceable presentation policy (WGUI-57..65); no simulation state is owned.
struct CameraConstants final {
    float scroll_plane{10.0F};
    float right_scroll_factor{0.25F};
    float initial_pitch{-30.0F};
    float focused_pitch{-35.0F};
    float initial_pullback{700.0F};
    float focused_pullback{3.0F};
    Vec3 focused_offset{0.0F, 0.0F, 1.05F};
    float zoom_seconds{0.65F};
    // WGUI-129: GMC_Battle_Zoom_Time / GMC_Battle_Fade_Time, the conflict zoom-in's own scroll (loaded from GameConstants).
    float battle_zoom_seconds{1.0F};
    float battle_fade_seconds{0.5F};
    float focused_light{0.5F};
    Vec3 out_angles{0.0F, 160.0F, 58.0F};
    Vec3 in_angles{0.0F, 235.0F, 18.0F};
    // #5601 (project deviation, presentation only): degrees one Ctrl+middle-drag mouse unit (1/100 of the viewport
    // height) tilts the overview camera.
    float tilt_degrees_per_unit{1.25F};
};

enum class CameraState { overview, inward, focused, outward };
[[nodiscard]] std::string_view to_string(CameraState state) noexcept;
struct CameraLighting final {
    float level{0.5F};
    Vec3 angles{0.0F, 160.0F, 58.0F};
    friend constexpr bool operator==(const CameraLighting&, const CameraLighting&) noexcept = default;
};
// WGP-01: Y is heading about source Z; Z is elevation; X is ignored.
[[nodiscard]] Vec3 source_light_direction(Vec3 angles) noexcept;
// The planet light uniforms (eawr_effect_light_direction, eawr_effect_diffuse) exist only on a planet surface drawn by the
// planned environment-effect material. A planet drawn by the mounted compiled effect (a mod's own Planet.fx, CEM-12 alias)
// is a legacy-effect material: the mod's shader takes the scene light the renderer already holds, not these uniforms.
[[nodiscard]] constexpr bool planet_surface_takes_effect_light(const bool planet_route, const bool legacy_effect_material) noexcept {
    return planet_route && !legacy_effect_material;
}
// Billboard mode 6 is the sunlight glow (docs/behaviour/meshadditive-mode6-glow.md): the quad turns to the camera and is
// shifted toward light 0 by the bone's authored offset. The galaxy gives the light to every surface whose bone carries it, so a
// planet's second additive mesh (a stock Glow quad, a mod's atmosphere ring) rises past the limb on the lit side. The mode is the
// low nibble of the bone's billboard value, as the renderer reads it.
[[nodiscard]] constexpr bool billboard_takes_sunlight(const std::uint32_t billboard) noexcept {
    return (billboard & 15U) == 6U;
}
// A planet surface the mounted compiled planet effect draws: the close view's (alternate 1, or no alternate tag) when a mod's
// own Planet.fx aliases its Deathstar effect. The galaxy-map surface (alternate 0) keeps the planned galaxy material of the
// stock Planet.fx route: the Deathstar adapter lit the map planets with a bright washed-out half the retail map does not show
// (the retail Remake 4.0 galaxy planets are dark discs with a thin lit rim; legacy #9945).
[[nodiscard]] constexpr bool planet_surface_uses_mounted_effect(const bool alias_mounted, const int alternate) noexcept {
    return alias_mounted && alternate != 0;
}
struct ZoomGates final {
    bool tutorial_allowed{true};
    // Locks hover selection in the caller, not focus on its already selected planet (WGUI-64/65).
    bool selection_locked{};
    bool dialog_open{};
};

class PlanetCamera final {
public:
    explicit PlanetCamera(CameraConstants constants = {});
    // WGP-42: a campaign position preserves XY and clamps only scroll-plane Z.
    void position(Vec3 point);
    void pan(const GalaxyView& view, float x, float y, bool forced_scroll = false);
    // Fractional viewport motion; WGUI-78 applies x4, or x1 with Ctrl.
    bool right_drag(const GalaxyView& view, float x, float y, bool held, bool control);
    bool zoom_in(const PlanetView& planet, bool renderable, ZoomGates gates = {});
    bool zoom_out(ZoomGates gates = {});
    bool toggle(const PlanetView& planet, bool renderable, ZoomGates gates = {});
    bool refocus(const PlanetView& planet, bool renderable);
    void service(std::uint64_t wall_milliseconds);
    // #9377 / WGUI-126/129: the conflict zoom-in, a scroll of its own beside the ordinary planet flight. It starts where the
    // live camera's look ray meets the planet's Z plane and moves the overview scroll to the planet along WGUI-129's progress
    // curve over GMC_Battle_Zoom_Time, in every camera state. The overview pose also takes pullback and pitch to 0.25x their
    // start; a planet view or flight keeps its own pose over the scroll. The scroll ends (snapping to the planet) once 5 world
    // units or less remain, so at once when the view is already there. It holds until end_battle_zoom().
    // animate_during_pause is Animate_During_Galactic_Mode_Pause, which speeds the fade (battle_fade).
    void begin_battle_zoom(const PlanetView& planet, bool animate_during_pause = false);
    void end_battle_zoom() noexcept { battle_.reset(); }
    [[nodiscard]] bool battle_zoom_active() const noexcept { return battle_.has_value(); }
    [[nodiscard]] bool battle_zoom_done() const noexcept { return battle_ && battle_->ended_seconds.has_value(); }
    // Seconds the finished scroll took; empty while it runs and without a battle zoom.
    [[nodiscard]] std::optional<float> battle_scroll_seconds() const noexcept {
        return battle_ ? battle_->ended_seconds : std::nullopt;
    }
    // WGUI-129: a still running scroll starts the fade when elapsed + GMC_Battle_Fade_Time reaches the zoom time; its length is
    // 0.75x the fade time on a clock the original advances more than once a frame (WGUI-189).
    // Returns the fade amount 0..1 (0 before it starts, when the scroll ended earlier, or without a battle zoom).
    [[nodiscard]] float battle_fade() const noexcept;
    // WGUI-129 progress for the normalised time a in [0,1]: 1.6a through a=0.25, then (-1+32a-16a^2)/15.
    [[nodiscard]] static float battle_progress(float a) noexcept;
    // #5601/#5617: Ctrl+middle-drag tilt. Fractional viewport motion (dragging down raises the pitch, inverted by
    // #5617); overview only; the resulting overview pitch is clamped to orbit_min_pitch..orbit_max_pitch and fades
    // out in the focused planet view.
    bool tilt(float fraction_y);
    // #5617: the same drag's sideways part. Dragging right turns the galaxy right; unclamped, wraps at 360.
    bool yaw(float fraction_x);
    // Plain middle-click: back to the authored pitch and zero yaw.
    void reset_tilt() noexcept { tilt_offset_ = 0.0F; yaw_offset_ = 0.0F; }
    [[nodiscard]] float tilt_offset() const noexcept { return tilt_offset_; }
    [[nodiscard]] float yaw_offset() const noexcept { return yaw_offset_; }
    // #5617: wheel zoom within the overview. direction > 0 zooms in, < 0 out. Returns true when it consumed the
    // notch; zooming in at the authored pullback (the limit) returns false so the caller starts the planet zoom.
    bool zoom_overview(float direction);
    [[nodiscard]] float overview_zoom() const noexcept { return overview_zoom_; }
    // Accepted planet zoom flights (inward or outward) started so far; the presenter plays the zoom cue once per new one.
    [[nodiscard]] std::uint64_t zoom_flights() const noexcept { return zoom_flights_; }
    [[nodiscard]] OrbitCamera pose() const;
    [[nodiscard]] CameraLighting lighting() const;
    [[nodiscard]] CameraState state() const noexcept { return state_; }
    [[nodiscard]] float alpha() const noexcept { return alpha_; }
    [[nodiscard]] ObjectId planet() const noexcept { return planet_; }
    [[nodiscard]] bool advanced_map() const noexcept { return advanced_map_; }
    [[nodiscard]] float radar_rate() const noexcept { return radar_rate_; }
    // WGUI-60/62 model variant request; renderer wiring belongs to planet presentation.
    [[nodiscard]] bool alternate_model() const noexcept { return state_ != CameraState::overview; }
private:
    CameraConstants constants_;
    CameraState state_{CameraState::overview};
    Vec3 scroll_;
    Vec3 target_;
    float radius_{};
    ObjectId planet_{};
    float alpha_{};
    std::optional<std::uint64_t> start_;
    bool advanced_map_{};
    float radar_rate_{1.0F};
    float tilt_offset_{};
    float yaw_offset_{};
    float overview_zoom_{1.0F};
    std::uint64_t zoom_flights_{};
    struct BattleZoom final {
        Vec3 from;  // WGUI-126: the live camera's look ray at the target's Z
        Vec3 to;
        bool animate_during_pause{};
        std::optional<std::uint64_t> start;
        float progress{};  // WGUI-129 modified progress of the last scroll step
        float elapsed_seconds{};
        std::optional<float> ended_seconds;  // elapsed time at which the scroll reached the planet
    };
    std::optional<BattleZoom> battle_;
    void service_battle_zoom(std::uint64_t wall_milliseconds);
};

// WGUI-90: centred radar-local coordinates, independent of camera bounds.
struct RadarExtents final {
    float x{380.0F};
    float y{460.0F};
    friend bool operator==(const RadarExtents&, const RadarExtents&) = default;
};
// WGUI-177: optional expansion from loaded planet positions; the retail frame stays centred.
[[nodiscard]] RadarExtents radar_extents(const GalaxyView& galaxy, bool fit) noexcept;
// WGUI-178: axis-aligned camera footprint in normalized radar coordinates (-1..1, Y up).
[[nodiscard]] std::optional<Bounds> radar_camera_bounds(const presentation::FixedCamera& camera, RadarExtents extents = {});
[[nodiscard]] std::optional<Vec3> radar_to_world(Vec3 local, float width, float height, RadarExtents extents = {});
[[nodiscard]] std::optional<Vec3> world_to_radar(Vec3 world, float width, float height, RadarExtents extents = {});

} // namespace eawr::viewer::galactic
