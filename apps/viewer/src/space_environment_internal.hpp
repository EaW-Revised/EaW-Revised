#pragma once

// Private to the space environment translation units (space_environment*.cpp):
// the environment's State, its default view, and the helpers the units share.
#include "viewer_path.hpp"
#include "space_environment.hpp"
#include "capture_viewport.hpp"
#include "fog_mode.hpp"
#include "space_fog_units.hpp"
#include "sky_additive.hpp"
#include "sky_dome_shader.hpp"
#include "space_populate.hpp"
#include "idle_clips.hpp"

#include "eawr/core/diagnostic.hpp"
#include "eawr/presentation/animation/degraded_clips.hpp"
#include "eawr/presentation/camera/constants_source.hpp"
#include "eawr/presentation/camera/overview.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/presentation/space/environment_scene.hpp"
#include "eawr/presentation/space/space.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/sim/replay.hpp"
#include "eawr/sim/snapshot.hpp"

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <deque>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <span>
#include <sstream>
#include <string_view>
#include <utility>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace space_environment_detail {

namespace tactical = presentation::camera;
namespace camera_input = viewer::camera_input;

// Live create/destroy: each cycle draws the composed sky, releases every sky
// asset while its instances exist, then uploads again.
inline constexpr std::size_t lifecycle_cycles = 3;

// Q24 render instance matrix of a source-basis transform; empty when a value
// is not finite or leaves the Q24 range (space::placed_matrix_problem says which).
[[nodiscard]] inline std::optional<sim::math::Mat3x4> instance_matrix(const space::Affine& source) {
    const space::Affine render = space::render_affine(source);
    sim::math::Mat3x4 result{};
    constexpr double scale = static_cast<double>(sim::math::Fixed::scale);
    constexpr double limit = space::placed_matrix_limit * scale;
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            const double value = static_cast<double>(render[row * 4 + column]) * scale;
            if (!std::isfinite(value) || std::abs(value) > limit) return std::nullopt;
            result.rows[row][column] = sim::math::Fixed::from_raw(static_cast<std::int64_t>(std::llround(value)));
        }
    }
    return result;
}

[[nodiscard]] std::vector<MaterialBinding> meshgloss_bindings(
    const space::MeshGlossMaterial& material, const space::SkyLightPolicy& policy);
using sky_additive::meshadditive_bindings;
struct AdditiveControl;
[[nodiscard]] space::SkyLightPolicy light_probe_policy();
[[nodiscard]] AdditiveControl parse_additive_control(std::string_view control);
[[nodiscard]] std::filesystem::path sibling(const std::filesystem::path& capture, const std::string& suffix);
[[nodiscard]] bool shadow_control(std::string_view control);
[[nodiscard]] bool caster_control(std::string_view control);
[[nodiscard]] std::string number(double value, int precision = 6);
[[nodiscard]] std::string report_strings(const std::vector<std::string>& values);
[[nodiscard]] std::string json(std::string_view value);
[[nodiscard]] std::string hash_bytes(std::span<const std::byte> bytes);
[[nodiscard]] std::optional<std::string> probe_reference(
    const vfs::Vfs& filesystem, std::string_view root,
    std::string_view name, std::span<const std::string_view> suffixes);
[[nodiscard]] std::optional<std::string> probe_texture(
    const vfs::Vfs& filesystem, std::string_view root, std::string_view name);
[[nodiscard]] core::Result<assets::Texture> prepare_environment_image(
    const vfs::Vfs& filesystem, std::string_view path);
[[nodiscard]] std::optional<space::Rgb8Image> rgb_of(const std::vector<std::byte>& png);
[[nodiscard]] std::string write_file(const std::filesystem::path& path, std::span<const std::byte> bytes);
[[nodiscard]] tactical::TacticalFrame tactical_frame(const FixedCamera& source);
[[nodiscard]] FixedCamera fixed_camera(const tactical::TacticalFrame& source);

// Clean-room modern_spatial adapter for eawr-space-sky-meshgloss-v1: the
// MeshGloss sph_t0/sph_t0_p0 arithmetic of docs/behaviour/meshgloss-programmable.md
// fed with the surface's authored Emissive, Diffuse and Specular (Shininess is
// recorded, not consumed: the selected path's exponent is a fixed 16). The
// irradiance matrices, light-zero direction/specular and light scale are the
// declared sky light policy (space-sky-unlit-v1 unless a labelled control),
// under names the renderer's scene lighting never writes. The eye is the live
// camera. Render state is the sky preview policy shared with the diffuse
// adapter (seen from inside, never writes depth); only light-scale alpha 1 is
// admitted, which is MeshGloss's own opaque (non-blending) case.
constexpr std::string_view meshgloss_sky_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, cull_disabled, depth_draw_never;
uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;
uniform vec4 Emissive;
uniform vec4 Diffuse;
uniform vec4 Specular;
uniform vec4 eawr_sky_sph_r0;
uniform vec4 eawr_sky_sph_r1;
uniform vec4 eawr_sky_sph_r2;
uniform vec4 eawr_sky_sph_r3;
uniform vec4 eawr_sky_sph_g0;
uniform vec4 eawr_sky_sph_g1;
uniform vec4 eawr_sky_sph_g2;
uniform vec4 eawr_sky_sph_g3;
uniform vec4 eawr_sky_sph_b0;
uniform vec4 eawr_sky_sph_b1;
uniform vec4 eawr_sky_sph_b2;
uniform vec4 eawr_sky_sph_b3;
uniform vec3 eawr_sky_light_direction;
uniform vec3 eawr_sky_light_specular;
uniform vec4 eawr_sky_light_scale;
varying vec4 eawr_vertex_diffuse;
varying vec3 eawr_vertex_specular;

void vertex() {
    vec3 position_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    vec3 normal_world = normalize(mat3(MODEL_MATRIX) * NORMAL);
    vec4 normal_h = vec4(normal_world, 1.0);
    mat4 sph_r = mat4(eawr_sky_sph_r0, eawr_sky_sph_r1, eawr_sky_sph_r2, eawr_sky_sph_r3);
    mat4 sph_g = mat4(eawr_sky_sph_g0, eawr_sky_sph_g1, eawr_sky_sph_g2, eawr_sky_sph_g3);
    mat4 sph_b = mat4(eawr_sky_sph_b0, eawr_sky_sph_b1, eawr_sky_sph_b2, eawr_sky_sph_b3);
    vec3 irradiance = vec3(
        dot(normal_h, sph_r * normal_h),
        dot(normal_h, sph_g * normal_h),
        dot(normal_h, sph_b * normal_h));
    vec3 eye_direction = normalize(CAMERA_POSITION_WORLD - position_world);
    vec3 half_direction = normalize(eye_direction + eawr_sky_light_direction);
    float specular_factor = pow(max(dot(normal_world, half_direction), 0.0), 16.0);
    // Both are colour outputs of the vertex stage, which hold 0..1 (MGL-02).
    eawr_vertex_diffuse = clamp(vec4(
        Diffuse.rgb * irradiance * eawr_sky_light_scale.rgb + Emissive.rgb,
        eawr_sky_light_scale.a), 0.0, 1.0);
    eawr_vertex_specular = clamp(Specular.rgb * (specular_factor * eawr_sky_light_specular), 0.0, 1.0);
}

void fragment() {
    vec4 base_sample = texture(BaseTexture, UV);
    ALBEDO = clamp(2.0 * eawr_vertex_diffuse.rgb * base_sample.rgb
        + eawr_vertex_specular * base_sample.a, 0.0, 1.0); // MGL-01: stored values
}
)GODOT";

// The MeshAdditive adapter (shader text, program choice, bindings) is shared with
// the land sky: sky_additive.hpp.
using sky_additive::meshadditive_sky_shader;

// Skydome.fx: its programs and bindings live in sky_dome_shader.hpp, shared with the galaxy view.

// BP-75: FoC draws its background scene (the backdrop planets) first and then clears depth, so every world surface
// draws over a planet, wherever it stands. The planet body here is opaque and writes depth like a world model; this
// pass runs after the environment's own layers (priority below every world pass) and, where the drawn depth is this
// body's own, writes the empty depth back (reverse Z: 0 is the far plane) without touching the colour. The tolerance
// covers the copy's precision; a world surface that close in front of the planet keeps its colour either way.
inline constexpr std::string_view background_depth_reset_shader = R"GODOT(shader_type spatial;
render_mode unshaded, fog_disabled, shadows_disabled, cull_back, blend_mix, depth_draw_always, depth_test_disabled;
uniform sampler2D eawr_drawn_depth : hint_depth_texture, filter_nearest;
void fragment() {
    float drawn = texture(eawr_drawn_depth, SCREEN_UV).r;
    if (abs(drawn - FRAGCOORD.z) > max(2.0e-7, FRAGCOORD.z * 1.0e-3)) discard;
    ALBEDO = vec3(0.0);
    ALPHA = 0.0;
    DEPTH = 0.0;
}
)GODOT";
// After the sky (-128) and the environment's transparent layers (-127), before every world pass (-16 and up).
inline constexpr std::int32_t background_depth_reset_priority = -123;


// `meshadditive-synthetic` is a labelled control, never the shipped sky: it
// passes space::meshadditive_material_routes() so an exact MeshAdditive.fx
// non-billboard surface can be planned and drawn. Tokens after the name are
// separated by spaces: time=<seconds>, light-scale=<r>,<g>,<b>,<a> (declared
// inputs overriding space-sky-meshadditive-inputs-v1) and `occluder` (the
// foreground depth control). Anything else fails closed.
constexpr std::string_view meshadditive_control = "meshadditive-synthetic";

struct AdditiveControl final {
    bool enabled{};
    std::string base{"none"};
    space::MeshAdditiveInputs inputs = space::meshadditive_default_inputs();
    std::string failure;
};

constexpr sim::AssetId occluder_asset = 1000;
constexpr sim::EntityId occluder_entity = 1000;

constexpr std::array<std::string_view, 1> model_suffixes{".alo"};

// Declared duration of the terminal probe step: a test constant, not an
// original input cadence.
constexpr float terminal_step_seconds = 0.05F;
constexpr std::uint32_t settle_frame_count = 3;
constexpr std::size_t selftest_check_count = 18;

// Validated Space_Mode constants for both the default pose and laser clips.
// A failed load prevents ready() from admitting the environment view.
struct TacticalLoad final {
    space::TacticalDefaults values;
    std::optional<tactical::Constants> constants;
    std::string source{"project fallback (Space_Mode XML did not load)"};
    std::string failure;
};

// Hand-over state of the attract load's environment steps (sky models, scene cache, built placements).
struct ReadyScratch;

class EnvironmentView final {
public:
    void owner_census(diagnostics::OwnerCensus& output) const;
    explicit EnvironmentView(const SpaceEnvironment::Options& options) : options_(options) {}
    EnvironmentView(const EnvironmentView&) = delete;
    EnvironmentView& operator=(const EnvironmentView&) = delete;
    ~EnvironmentView() { release(); }

    [[nodiscard]] bool ready(Node3D& host, const assets::Map& map, const vfs::Vfs& filesystem,
                              const assets::ObjectTypeCatalog& catalog, bool catalog_loaded,
                              const std::string& catalog_failure, const EnqueueLoadStep& enqueue = {});
    [[nodiscard]] bool prepare_ready(Node3D& host, const assets::Map& map, const vfs::Vfs& filesystem,
                                    const assets::ObjectTypeCatalog& catalog, bool catalog_loaded,
                                    const std::string& catalog_failure);
    // The pieces prepare_ready runs back to back; the attract load runs each as its own load step.
    [[nodiscard]] bool prepare_head(Node3D& host, const assets::Map& map, const vfs::Vfs& filesystem,
                                    const std::string& catalog_failure);
    void prepare_renderer(Node3D& host, const vfs::Vfs& filesystem);
    void prepare_sky(bool secondary, const assets::Map& map, const vfs::Vfs& filesystem,
                     const assets::ObjectTypeCatalog& catalog, bool catalog_loaded, ReadyScratch& scratch);
    void prepare_scene(const assets::Map& map, const vfs::Vfs& filesystem, const std::string& catalog_failure,
                       ReadyScratch& scratch);
    [[nodiscard]] bool prepare_placement(const assets::Map& map, const vfs::Vfs& filesystem,
                                         const scene::Placement& placement, ReadyScratch& scratch);
    [[nodiscard]] bool populate_ready(const assets::Map& map, const EnqueueLoadStep& enqueue);
    [[nodiscard]] bool finish_ready();
    [[nodiscard]] std::optional<int> process(double delta);
    // Why ready() returned false (empty otherwise): the cause the report also carries.
    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    // The player closed the window: stops the live session, releases the scene and writes the
    // report as a finished run does (status "space_environment_closed"). Idempotent; the run
    // ends by the engine's own quit, so no process() follows.
    void close();
    void camera_event(const viewer::camera_input::RawEvent& event);
    void camera_focus(bool focused);
    void camera_pointer_left();
    void camera_sample_pointer(float x, float y);
    void camera_clear_pointer_sample();
    void camera_user_lock(bool locked) noexcept {
        camera_user_locked_ = locked;
        if (bridge_) bridge_->set_user_locked(locked);
    }
    [[nodiscard]] std::optional<std::array<float, 2>> camera_pointer_hold() const;
    [[nodiscard]] std::optional<std::array<float, 2>> camera_take_pointer_hold_warp();
    void camera_viewport(float width, float height);
    // The attract's locked view moves its eye and look-at (SpaceEnvironment::set_attract_pose).
    void set_attract_pose(const std::array<float, 3>& eye, const std::array<float, 3>& target);
    // #82: see SpaceEnvironment::live_camera_frame and the rest.
    [[nodiscard]] std::optional<tactical::TacticalFrame> drawn_frame() const;
    [[nodiscard]] std::optional<tactical::TacticalFrame> effects_frame() const;
    [[nodiscard]] std::pair<bool, bool> pointer_mode(bool ctrl) const;
    void focus(float source_x, float source_y);
    // OPC-13: a script's Point_Camera_At moves the player's camera, also under a story cinematic (focus stays still then).
    void point_at(float source_x, float source_y);
    // TSC-04: the player's camera put at its farthest zoom; its frame is where a story cinematic hands back to. Empty
    // without an interactive camera.
    [[nodiscard]] std::optional<tactical::TacticalFrame> hand_back_frame();
    // The interactive camera's pivot (render space); empty without one.
    [[nodiscard]] std::optional<std::array<float, 3>> camera_pivot() const;
    [[nodiscard]] std::optional<eawr::viewer::BattleSaveCamera> camera_save_view() const;
    [[nodiscard]] std::optional<presentation::camera::SourceTargetBounds> camera_bounds() const;
    void overview_key();
    void show_distance_fog(const bool shown) { if (renderer_) renderer_->show_distance_fog(shown); }
    void movie(bool on, const std::array<float, 3>& target);
    void movie_eye(const std::array<float, 3>& eye) noexcept { movie_eye_ = eye; }
    // #6448 J1: called once per frame after the live step has composed the frame's poses and before the
    // frame is submitted. Returns true when it moved a subject-attached camera input (battlecam pose or
    // follow focus), which recomposes the drawn camera from the current frame's poses.
    void set_finalize_camera(std::function<bool()> hook) { finalize_camera_ = std::move(hook); }
    void movie_fov(std::optional<float> fov) noexcept {
        movie_fov_ = fov;
        movie_cinematic_fov_ = false;
        movie_cinematic_horizontal_.reset();
        if (locked_view_) locked_frame_.vertical_fov_degrees = fov.value_or(locked_default_fov_);
    }
    // TSC-15, BCAM-31: the movie camera is a cinematic's: it draws `horizontal_degrees` (the controller's angle when absent)
    // across the screen's width. Cleared with the movie and by movie_fov.
    void movie_cinematic_fov(const std::optional<float> horizontal_degrees) noexcept {
        movie_fov_.reset();
        movie_cinematic_fov_ = true;
        movie_cinematic_horizontal_ = horizontal_degrees;
    }
    // BCAM-29: an authored roll (radians) of the movie camera about its view axis; cleared with the movie.
    void movie_roll(std::optional<float> roll) noexcept { movie_roll_ = roll; }
    // FS-R09: the cinematic camera's own clip distances (the Unlocked definition's), applied while the movie camera
    // owns the view; cleared with it.
    void movie_clip(std::optional<std::pair<float, float>> clip) noexcept { movie_clip_ = clip; }
    [[nodiscard]] bool battlecam_key(const viewer::camera_input::RawEvent& event) const noexcept {
        return bridge_ && bridge_->cinematic_key(event, viewer::camera_input::Action::battlecam);
    }
    [[nodiscard]] bool preview_key(const viewer::camera_input::RawEvent& event) const noexcept {
        return bridge_ && bridge_->cinematic_key(event, viewer::camera_input::Action::unit_preview);
    }
    [[nodiscard]] bool movie() const noexcept { return movie_; }
    [[nodiscard]] std::uint64_t scroll_serial() const noexcept { return bridge_ ? bridge_->scroll_serial() : 0U; }
    [[nodiscard]] std::string overview_level() const;
    // #888 perf trace: the last frame's snapshot build and submit.
    [[nodiscard]] double submit_ms() const noexcept { return submit_ms_; }
    [[nodiscard]] std::array<double, 9> submit_stages() const noexcept {
        if (!renderer_) return {};
        const auto timing = renderer_->submit_timings();
        return {submit_snapshot_ms_, timing.planning_ms, timing.instances_ms, timing.tail_ms, timing.transform_calls_ms,
                timing.sweep_ms, timing.batch_ms, timing.fog_ms, timing.index_rebuilt ? 1.0 : 0.0};
    }
    [[nodiscard]] std::array<std::uint64_t, 3> submit_counts() const noexcept { return submit_counts_; }
    [[nodiscard]] TranslationCounters translation_counts() const {
        return renderer_ ? renderer_->translation_work().counters() : TranslationCounters{};
    }
    [[nodiscard]] std::size_t submit_pieces() const noexcept { return snapshot_ ? snapshot_->instances().size() : 0U; }
    [[nodiscard]] std::uint64_t submit_sent() const noexcept { return submit_sent_; }

private:
    struct Item final {
        std::string role;
        std::string object;
        std::optional<std::uint32_t> record;
        std::string model;
        std::string mesh;
        std::string shader;
        std::string route;
        std::uint32_t billboard{};
        std::string texture;
        std::string status{"not_drawn"};
        std::string cause;
        sim::AssetId asset{};
        RenderPass pass{RenderPass::opaque};
    };
    struct Placed final {
        std::string role;
        std::string object;
        std::optional<std::uint32_t> record;
        std::string model_path;
        const assets::Model* model{};
        space::Affine transform = space::identity_affine;
        float scale{1.0F};
        // World radius of the object's plain surfaces; its glow sits behind it.
        float radius{};
        std::optional<std::size_t> idle;
    };
    struct EnvironmentIdle final {
        std::string object;
        std::string clip_path;
        std::shared_ptr<const animation::Player> player;
        IdlePlacement playback;
        std::vector<std::pair<sim::EntityId, sim::AssetId>> instances;
        animation::IdlePose pose;
    };

    void compose_object(const Placed& placed, const std::vector<space::SceneSurface>& surfaces);
    // SKY-12388: the particle points of a sky model. A still cloud is drawn as one more sky layer; any other point is
    // listed with why it is not drawn.
    void compose_sky_points(const Placed& placed);
    void upload(Item item, const space::SceneSurface& surface, const assets::Model& geometry,
                const space::Affine& transform, const assets::Model* planned_from,
                bool sunlight_glow = false, std::optional<std::size_t> idle = std::nullopt);
    // BP-75: a second draw of an opaque backdrop planet body that puts the depth where the body shows back to empty, so
    // the world's transparent surfaces draw over the planet wherever they are (FoC clears depth after its background).
    void upload_background_depth_reset(const Item& body, const assets::Model& geometry, const sim::math::Mat3x4& matrix,
                                       std::optional<std::size_t> idle);
    [[nodiscard]] std::shared_ptr<const assets::Texture> texture(const std::string& declared, std::string& logical,
                                                         std::string& failure);
    [[nodiscard]] bool fail(std::string message) {
        failure_ = std::move(message);
        status_ = "failed";
        release();
        static_cast<void>(write_report());
        return false;
    }
    void release() {
        if (!renderer_) return;
        // MT-10. The terminal report follows teardown, which releases the population first.
        if (!filtered_battle_surfaces_) filtered_battle_surfaces_ = renderer_->filtered_battle_surfaces();
        if (!effects_released_ && options_.effects.release) {
            options_.effects.release();
            effects_released_ = true;
        }
        if (populate_result_ && populate_result_->release) populate_result_->release(*renderer_);
        for (auto& idle : environment_idle_) {
            for (const auto& [entity, asset] : idle.instances) {
                static_cast<void>(asset);
                renderer_->clear_skin_pose(entity);
            }
            // Keep the clip identity, sampled time and instance count for the
            // terminal report, which is written after rendering resources release.
            idle.player.reset();
        }
        for (const sim::AssetId asset : assets_) static_cast<void>(renderer_->release(asset));
        assets_.clear();
    }
    // Visible environment records followed by the last published population.
    [[nodiscard]] std::shared_ptr<const sim::RenderSnapshot> make_snapshot() const;
    // TSW-15: stops drawing the listed environment records; true when one that was shown is now hidden. A record the
    // environment view does not draw (an ordinary scene prop) is ignored here.
    bool hide_records(std::span<const std::uint32_t> records);
    [[nodiscard]] bool initialize_idle();
    [[nodiscard]] bool bind_idle(const scene::Placement& placement, const assets::Model& model,
                                 const vfs::Vfs& filesystem, Placed& placed);
    [[nodiscard]] std::optional<int> advance_effects(std::uint32_t tick);
    [[nodiscard]] bool write_report() const;
    // Puts a live source's stop message on screen once and prints it (#316 review 2).
    void show_live_error(const std::string& message);

    const SpaceEnvironment::Options& options_;
    Node3D* host_{};
    std::string live_error_;
    const vfs::Vfs* filesystem_{};
    // MT-09: whether the mounted effect a surface names samples anisotropically, asked once per effect.
    [[nodiscard]] bool samples_anisotropically(const std::string& effect);
    std::map<std::string, bool> effect_anisotropy_;
    std::unique_ptr<GodotRenderer> renderer_;
    FixedCamera camera_;
    std::unique_ptr<viewer::MapCameraBridge> bridge_;
    bool camera_user_locked_{};
    // MAT-10: the attract's saved frame; the camera never changes but for the window's size.
    bool locked_view_{};
    // The attract's frame before the view's own adjustments (window size, eye and look-at).
    tactical::TacticalFrame locked_frame_{};
    float locked_default_fov_{};
    bool attract_pose_pending_{};
    // #82: FoC's tactical overview over an interactive space map camera, and the clock its wheel
    // clicks are timed on. Absent for a locked (capture) camera and the camera self-tests.
    std::optional<tactical::TacticalOverview> overview_;
    bool movie_{};
    std::function<bool()> finalize_camera_;
    double movie_seconds_{};
    std::array<float, 3> movie_target_{};
    std::array<float, 3> movie_eye_{};
    std::optional<float> movie_fov_;
    bool movie_cinematic_fov_{};
    std::optional<float> movie_cinematic_horizontal_;
    std::optional<float> movie_roll_;
    std::optional<std::pair<float, float>> movie_clip_;
    std::string overview_status_{"unavailable"};
    std::chrono::steady_clock::time_point overview_clock_{std::chrono::steady_clock::now()};
    std::string camera_source_{"default"};
    std::string camera_status_{"not_built"};
    space::DefaultCamera default_camera_;
    TacticalLoad tactical_;
    assets::Vec3f eye_source_;
    assets::Vec3f target_source_;
    assets::Vec3f up_source_{0.0F, 0.0F, 1.0F};
    std::string environment_name_;
    std::size_t environment_count_{};
    std::string primary_sky_;
    std::string secondary_sky_;
    std::optional<space::EnvironmentLight> light_;
    // The environment record's distance fog (R-FOG-01), shared with every renderer on the device.
    std::optional<lighting::DistanceFog> fog_;
    std::vector<Item> items_;
    std::vector<std::string> not_rendered_;
    std::vector<std::uint32_t> environment_records_;
    std::vector<sim::AssetId> assets_;
    std::vector<EnvironmentIdle> environment_idle_;
    std::vector<sim::RenderInstance> instances_;
    std::vector<std::pair<std::size_t, space::Affine>> sky_instances_;
    std::uint64_t bad_sky_frames_{};
    std::optional<std::uint32_t> last_bad_sky_frame_;
    std::optional<assets::Vec3f> first_bad_sky_eye_;
    // The factor that brings the primary sky out to space::environment_sky_reach; the secondary sky shares it so the
    // layers keep their order.
    std::optional<float> sky_reach_scale_;
    // TSW-15: the instances of each environment-drawn map record, and the ones a destroyed record no longer shows.
    // An instance is dropped from the submitted snapshot, never from instances_ (the sky indices stay valid).
    std::map<std::uint32_t, std::vector<std::size_t>> record_instances_;
    std::set<std::size_t> hidden_instances_;
    // BP-75: the map has a background object so far out that the original's background range can cut it.
    bool background_range_{};
    [[nodiscard]] FixedCamera view_camera(const FixedCamera& camera) const;
    // World scene records placed so far out that the original stops drawing them at some view depth (space::far_draw_end),
    // and the instances of the ones beyond it in the drawn view. Empty on nearly every map.
    struct FarRecord final {
        std::uint32_t record{};
        space::Affine transform = space::identity_affine;
        float end{};
        bool beyond{};
    };
    std::vector<FarRecord> far_records_;
    std::set<std::size_t> beyond_instances_;
    // Follows the drawn camera; true when a far record appeared or disappeared.
    bool refresh_far_records();
    // Planet and Nebula surfaces: their eawr_effect_time follows the effect
    // clock (#185), set when its tick changes.
    std::vector<sim::AssetId> effect_clock_assets_;
    std::optional<std::uint64_t> effect_tick_;
    // Mid-run captures of a live population: file name and PNG SHA-256.
    std::vector<std::pair<std::string, std::string>> live_captures_;
    // --eawr-space-sweep (evidence only, #6972): turn rate, frame count, rows kept, and per captured frame the
    // requested yaw and the steady-clock time it was read back.
    struct Sweep final {
        double degrees_per_frame{};
        std::uint32_t frames{};
        std::uint32_t row0{};
        std::uint32_t row1{};
        FixedCamera base{};
        std::vector<std::pair<double, double>> samples;
        std::chrono::steady_clock::time_point start{};
    };
    static constexpr std::uint32_t sweep_hold_frames = 6;
    std::optional<Sweep> sweep_;
    [[nodiscard]] bool parse_sweep();
    double clock_seconds_{};
    std::optional<SpacePopulateResult> populate_result_;
    std::optional<std::size_t> filtered_battle_surfaces_;
    bool effects_released_{};
    std::shared_ptr<const sim::RenderSnapshot> snapshot_;
    bool snapshot_stale_{};  // the instances changed since snapshot_ was built; rebuilt once before the next submit
    double submit_ms_{};
    double submit_snapshot_ms_{};
    std::array<std::uint64_t, 3> submit_counts_{};
    std::uint64_t submit_sent_{};
    std::map<std::string, std::pair<std::string, std::shared_ptr<const assets::Texture>>> textures_;
    std::map<std::string, std::string> texture_failures_;
    sim::AssetId next_asset_{1};
    std::uint32_t frame_{};
    bool completed_{};
    std::chrono::steady_clock::time_point timing_start_{};
    double timed_seconds_{};
    std::string capture_hash_;
    // The read-back PNG's size, reported beside the camera identity.
    std::optional<std::array<std::uint32_t, 2>> capture_size_;
    std::string catalog_failure_;
    std::string status_{"failed"};
    std::string failure_;
    // ASD-01: clips already reported as degraded, so a clip shared by many placements writes one load note.
    animation::DegradedClips degraded_clips_;
};

} // namespace space_environment_detail

using namespace space_environment_detail;

struct SpaceEnvironment::State final {
    explicit State(Options value) : options(std::move(value)) {}

    Options options;
    // The default environment view; null on the evidence harness path.
    std::unique_ptr<EnvironmentView> view;
    std::unique_ptr<GodotRenderer> renderer;
    FixedCamera camera;
    space::CameraStatus camera_status{space::CameraStatus::malformed};
    std::string control{"none"};

    space::SkyPlan plan;
    bool plan_built{};
    // The MeshGloss route's external inputs; a labelled control may swap it.
    space::SkyLightPolicy sky_light = space::unlit_sky_policy();
    // The labelled meshadditive-synthetic control: route opt-in and inputs.
    AdditiveControl additive;
    std::uint64_t declared_placements{};
    std::string catalog_failure;

    // The reported control: the labelled meshadditive-synthetic control keeps
    // its name, with the scene control it carries (`+occluder`) appended.
    [[nodiscard]] std::string control_label() const {
        if (!additive.enabled) return control;
        return std::string(meshadditive_control) + (control == "none" ? "" : "+" + control);
    }

    struct Uploaded final {
        std::size_t surface{};
        sim::AssetId asset{};
        sim::EntityId entity{};
        bool submitted{true};
    };
    std::vector<Uploaded> uploaded;
    // Per plan surface: "not_attempted", "compiled", "rejected".
    std::vector<std::string> compiler;
    std::vector<std::string> upload_failure;
    std::string load_status{"not_attempted"};
    std::string material_status{"not_attempted"};
    std::string submission_status{"not_attempted"};
    std::string pixel_status{"not_attempted"};

    // The foreground control (occluder or lit receiver) shares one asset.
    std::optional<space::ScreenMask> occluder_mask;
    bool occluder_uploaded{};
    std::string foreground_role{"occluder_control"};
    // Only the sky-shadow-cast positive control lets the sky cast.
    bool sky_casts{};
    std::string lit_foreground{"not_executed"};

    std::vector<GodotRenderer::SubmissionEvidence> observed;
    std::vector<std::string> missing_submissions;

    // Requested capture/mask files, by path; a failed one names its cause.
    std::vector<std::string> artifacts_written;
    std::vector<std::string> artifacts_failed;

    std::uint32_t lifecycle_frames{};
    std::vector<std::size_t> lifecycle_instances_before;
    std::vector<std::size_t> lifecycle_resources_before;
    std::vector<std::size_t> lifecycle_instances_after;
    std::vector<std::size_t> lifecycle_released;
    std::vector<std::size_t> lifecycle_reuploaded;
    std::size_t partial_failure_remaining{};
    bool partial_failure{};
    std::optional<std::size_t> teardown_remaining;
    std::optional<std::size_t> teardown_instances;

    std::shared_ptr<const sim::RenderSnapshot> configured_snapshot;
    std::shared_ptr<const sim::RenderSnapshot> disabled_snapshot;
    std::vector<std::shared_ptr<const sim::RenderSnapshot>> isolated_snapshots;

    struct Phase final {
        std::string name;
        std::shared_ptr<const sim::RenderSnapshot> snapshot;
        std::optional<std::size_t> isolated;
        // Space fog phases (0: none). Their snapshot is made when the phase
        // starts, since painting changes the presentation grid and stream.
        std::uint8_t fog_step{};
    };
    std::deque<Phase> phases;
    bool phase_started{};
    std::uint32_t phase_frames{};
    std::map<std::string, std::vector<std::byte>> captures;
    // The configured capture's read-back size, reported beside the camera.
    std::optional<std::array<std::uint32_t, 2>> capture_size;
    std::map<std::string, std::string> capture_hashes;
    std::vector<std::optional<std::vector<std::byte>>> isolated_captures;

    space::PixelEvaluation pixels;
    std::uint32_t frame{};
    std::chrono::steady_clock::time_point timing_start{};
    double timed_seconds{};
    bool completed{};
    std::string status{"failed"};
    std::string failure;

    // P1 #30 space tactical camera; null without Options::map_camera.
    std::unique_ptr<viewer::MapCameraBridge> bridge;
    Node3D* host{};
    std::string camera_source{"--eawr-space-camera (synthetic capture input; no corpus camera is frozen)"};
    FixedCamera camera_initial;
    std::uint64_t focus_notifications{};
    std::uint64_t resize_notifications{};
    bool settle_started{};
    std::uint32_t settle_frames{};
    std::uint64_t steps_at_freeze{};
    bool terminal_held_at_step{};
    bool resize_active_at_capture{};
    Vector2i window_size{};
    std::array<float, 3> mark{};
    float zoom_mark{};
    float target_zoom_mark{};
    float distance_mark{};
    float distance_step{};
    float yaw_mark{};
    float pitch_mark{};
    float orbit_radius_mark{};
    std::uint64_t generation_mark{};
    bool pan_moved{};
    bool edge_changed_only_target{};
    std::vector<std::pair<std::string, bool>> checks;
    bool compare_started{};
    std::uint32_t compare_frames{};
    std::vector<std::byte> interactive_capture;
    std::string drawn_status{"not_attempted"};
    std::uint64_t drawn_changed_pixels{};
    std::uint64_t drawn_sampled_pixels{};

    // P1-07 #28 opt-in synthetic space fog; inert unless options.fog is set.
    std::optional<SpaceFogUnits> fog_units;
    std::vector<sim::RenderInstance> sky_instances;
    std::uint64_t fog_renderer_stream{};
    struct FogUnitEvidence final {
        bool potentially_visible{};
        std::uint64_t mask_pixels{};
        std::uint64_t interior_pixels{};
        std::uint64_t lit_interior{};
        std::uint64_t dark_interior{};
        std::uint64_t changed_interior{};
        std::array<double, 3> mean_rgb{};
        bool submitted{};
        bool fog_material{};
    };
    std::vector<FogUnitEvidence> fog_evidence;
    std::string fog_status{"not_requested"};
    std::string fog_failure;
    std::uint64_t fog_outside_pixels{};
    std::uint64_t fog_changed_outside{};
    std::uint64_t fog_differing_outside{};
    std::map<std::string, std::string> fog_phase_hashes;
    std::map<std::string, std::uint64_t> fog_phase_uploads;
    std::map<std::string, std::uint64_t> fog_phase_updates;
    std::map<std::string, std::uint64_t> fog_phase_revisions;
    std::vector<GodotRenderer::SubmissionEvidence> fog_observed;
    std::vector<GodotRenderer::FogConsumerEvidence> fog_consumers;
    std::optional<GodotRenderer::FogStatus> fog_final;
    [[nodiscard]] static std::string_view fog_label(const std::uint8_t step) {
        return step == 1 ? "source" : (step == 2 ? "painted" : "restored");
    }
    [[nodiscard]] std::shared_ptr<const sim::RenderSnapshot> fog_phase_snapshot(std::uint8_t step);
    [[nodiscard]] bool fog_bound();
    void evaluate_fog();
    void write_fog_report(std::ostream& output) const;

    [[nodiscard]] bool interactive() const { return bridge && !bridge->controller().capture_locked(); }
    [[nodiscard]] bool activate_camera(Node3D& node);
    void record_submissions();
    void selftest_tick(std::uint32_t tick);
    [[nodiscard]] bool selftest_passed() const {
        return !options.camera_selftest || (checks.size() == selftest_check_count
            && std::all_of(checks.begin(), checks.end(), [](const auto& entry) { return entry.second; }));
    }
    [[nodiscard]] std::optional<int> interactive_process(double delta);
    [[nodiscard]] std::optional<int> finish_interactive();
    [[nodiscard]] std::optional<int> fail(std::string message) {
        completed = true;
        static_cast<void>(give_up(std::move(message)));
        return 2;
    }

    bool give_up(std::string message, std::string outcome = "failed") {
        failure = std::move(message);
        status = std::move(outcome);
        release_all();
        static_cast<void>(write_report());
        return false;
    }
    [[nodiscard]] bool persist(const std::filesystem::path& path, const std::span<const std::byte> bytes) {
        const std::string problem = write_file(path, bytes);
        if (problem.empty()) {
            artifacts_written.push_back(ViewerPath::utf8(path));
            return true;
        }
        artifacts_failed.push_back(ViewerPath::utf8(path) + ": " + problem);
        return false;
    }
    void release_all();
    [[nodiscard]] bool upload_all(const std::string& control_name);
    [[nodiscard]] bool compose_occluder();
    [[nodiscard]] bool compose_receiver();
    [[nodiscard]] std::optional<int> lifecycle_step();
    [[nodiscard]] std::optional<int> finish();
    void write_plan_report(std::ostream& output) const;
    void write_surfaces_report(std::ostream& output) const;
    void write_submission_report(std::ostream& output) const;
    [[nodiscard]] bool write_report() const;
    void write_camera_report(std::ostream& output, int precision) const;
};

} // namespace eawr::presentation::godot_backend
