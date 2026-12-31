#include "renderer_internal.hpp"
#include "renderer_battle_trial.hpp"
#include "floating_depth.hpp" // include-guard: keep (holds_floating_depth)
#include <godot_cpp/classes/performance.hpp>
#include <chrono>
#include "eawr/presentation/translated_camera.hpp"
#include "eawr/core/json_text.hpp"
#include <ostream>
#include "eawr/assets/geometry_stripped.hpp"
#include "eawr/presentation/lighting/lighting.hpp"
#include "eawr/presentation/lighting/wind.hpp"
#include "eawr/presentation/shader_material_route.hpp"
#include "eawr/presentation/shader_material_activation.hpp"
#include <godot_cpp/variant/utility_functions.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <godot_cpp/classes/os.hpp>
#include <string>
#include <utility>

namespace eawr::presentation::godot_backend {
namespace {
namespace route = shader_material::routing;
using Engine = shader_bindings::EngineInput;
using Matrix = route::Matrix;
// The engine inputs one translated surface is evaluated with. Only the words written through add() are ever read, so the
// storage is left uninitialised: the per-instance cost is the values actually added, not the capacity.
struct Current final {
    std::array<std::array<std::uint32_t, 16U>, 16U> words;
    std::array<shader_evaluation::EngineInput, 32U> inputs;
    std::array<std::uint32_t, 288U> bones; // written and read only for a program with bone_inputs
    std::size_t count{}, owned{};
    void add(Engine input, std::span<const float> value) {
        if (count == inputs.size() || owned == words.size() || value.size() > words[0U].size()
            || std::any_of(value.begin(), value.end(), [](float item) { return !std::isfinite(item); })) return;
        auto& storage = words[owned++];
        for (std::size_t i = 0U; i < value.size(); ++i) storage[i] = std::bit_cast<std::uint32_t>(value[i]);
        inputs[count] = {input, {assets::EffectValueKind::floating, {storage.data(), value.size()}}}; ++count;
    }
    // A scene-domain input: the words live in the renderer's per-frame block and are referenced, not copied.
    void add_shared(Engine input, std::span<const std::uint32_t> value) {
        if (count == inputs.size()) return;
        inputs[count] = {input, {assets::EffectValueKind::floating, value}}; ++count;
    }
    void replace_shared(Engine input, std::span<const std::uint32_t> value) {
        for (auto& item : std::span(inputs).first(count)) if (item.input == input) item.value.words = value;
    }
    // SKINMATRIXARRAY of a surface whose vertices are already posed: all 24 bones are the object's own transform (SAC-27).
    // A row of the source's 4x3 transform is a column of `world` without its last lane.
    void add_posed_bones(const Matrix& world) {
        if (count == inputs.size() || std::any_of(world.begin(), world.end(), [](float item) { return !std::isfinite(item); })) return;
        for (std::size_t word = 0U; word < bones.size(); ++word) {
            const auto part = word % 12U;
            bones[word] = std::bit_cast<std::uint32_t>(world[part / 3U * 4U + part % 3U]);
        }
        add_shared(Engine::skin_palette, bones);
    }
    std::span<const shader_evaluation::EngineInput> values() const { return {inputs.data(), count}; }
};
Matrix matrix(const Transform3D& transform) {
    Matrix value{};
    for (int column = 0; column < 3; ++column) {
        const auto axis = transform.basis.get_column(column);
        for (int row = 0; row < 3; ++row) value[static_cast<std::size_t>(column * 4 + row)] = static_cast<float>(axis[row]);
    }
    value[12U] = static_cast<float>(transform.origin.x); value[13U] = static_cast<float>(transform.origin.y);
    value[14U] = static_cast<float>(transform.origin.z); value[15U] = 1.0F; return value;
}
bool invertible(const Transform3D& value) {
    const auto determinant = value.basis.determinant(); return determinant != 0 && std::isfinite(determinant);
}
// The sun's world vector toward the light in the source basis (the basis the translated materials run in), or nothing before
// a translation holds one.
void current(Current& output, const FixedCamera& camera, const Transform3D& camera_render, const Transform3D& object_render,
    const std::array<float, 3U>& sun_toward, const bool bone_inputs) {
    Basis source_to_render;
    source_to_render.set_column(0, Vector3(1, 0, 0)); source_to_render.set_column(1, Vector3(0, 0, -1));
    source_to_render.set_column(2, Vector3(0, 1, 0));
    const Transform3D basis(source_to_render, Vector3());
    const auto world = basis.affine_inverse() * object_render * basis;
    output.add(Engine::world, matrix(world));
    if (bone_inputs) output.add_posed_bones(matrix(world));
    if (invertible(world)) {
        const auto inverse = matrix(world.affine_inverse());
        output.add(Engine::world_inverse, inverse);
        // DIR_LIGHT_OBJ_VEC_0 (S-38): the sun vector through the model inverse, normalized.
        output.add(Engine::sun_object_direction,
            lighting::object_space_light_vector({sun_toward[0], sun_toward[1], sun_toward[2]}, inverse));
    }
    const auto eye = basis.affine_inverse().xform(camera_render.origin);
    const std::array eye_value{static_cast<float>(eye.x), static_cast<float>(eye.y), static_cast<float>(eye.z), 1.0F};
    output.add(Engine::eye_position, eye_value);
    if (invertible(world)) {
        const auto local_eye = world.affine_inverse().xform(eye);
        const std::array value{static_cast<float>(local_eye.x), static_cast<float>(local_eye.y), static_cast<float>(local_eye.z), 1.0F};
        output.add(Engine::eye_object_position, value);
    }
    if (!invertible(camera_render)) return;
    // The z axis of the original's view points back to the camera, as the engine's does. Grass.fx turns its cards by it (G-03).
    const auto view = camera_render.affine_inverse() * basis;
    const auto world_view = view * world;
    output.add(Engine::view, matrix(view)); output.add(Engine::view_inverse, matrix(view.affine_inverse()));
    output.add(Engine::world_view, matrix(world_view));
    if (invertible(world_view)) output.add(Engine::world_view_inverse, matrix(world_view.affine_inverse()));
    const auto projection = route::source_projection(camera);
    if (!projection) return;
    output.add(Engine::projection, *projection);
    output.add(Engine::view_projection, route::multiply(*projection, matrix(view)));
    output.add(Engine::world_view_projection, route::multiply(*projection, matrix(world_view)));
    // The source uses row-vector matrices. Column-major render coefficients
    // are the logical row order of their transpose; P5 owns CTAB packing.
    // Unsourced lighting/fog/clock/skin inputs remain absent and refuse.
}
Variant numeric_value(const assets::ParameterValue& source) {
    Variant result;
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, std::int32_t> || std::is_same_v<T, float>) result = value;
        else if constexpr (std::is_same_v<T, assets::Vec3f>) result = Vector3(value.x, value.y, value.z);
        else if constexpr (std::is_same_v<T, assets::Vec4f>) result = Vector4(value.x, value.y, value.z, value.w);
    }, source); return result;
}
bool same_surface(const route::Surface& left, const route::Surface& right) {
    if (left.program != right.program || left.overrides.size() != right.overrides.size()
        || left.textures.size() != right.textures.size()) return false;
    for (std::size_t i = 0U; i < left.overrides.size(); ++i) {
        const auto& a = left.overrides[i]; const auto& b = right.overrides[i];
        if (a.parameter != b.parameter || a.count != b.count || a.kind != b.kind || a.words != b.words) return false;
    }
    for (std::size_t i = 0U; i < left.textures.size(); ++i)
        if (left.textures[i].uniform != right.textures[i].uniform || left.textures[i].resource != right.textures[i].resource) return false;
    return true;
}
// SAC-40: the box of a whole plant, which the land map binds for our own adapters, in the render basis of the model.
struct Plant final { Vector3 centre, half; };
std::optional<Plant> plant(const MaterialDescription& material) {
    namespace bindings = legacy::bindings;
    if (!bindings::find(material, "eawr_bend_box_min") || !bindings::find(material, "eawr_bend_box_max")) return std::nullopt;
    const auto low = bindings::vector_or(material, "eawr_bend_box_min", {}), high = bindings::vector_or(material, "eawr_bend_box_max", {});
    return Plant{Vector3(low[0] + high[0], low[1] + high[1], low[2] + high[2]) * 0.5F, Vector3(high[0] - low[0], high[1] - low[1], high[2] - low[2]) * 0.5F};
}
// WIND_BEND_VECTOR of one placed plant (W-02, W-04); nothing bends without a wind or without a height.
std::array<float, 4U> bend(const Plant& plant, const Transform3D& object, const std::array<float, 3U>& wind, const float seconds) {
    const float height = 2.0F * static_cast<float>(object.basis.rows[1].abs().dot(plant.half));
    if (!(height > 0.0F)) return {};
    const auto centre = object.xform(plant.centre);
    const auto value = lighting::wind::bend_vector({wind[0], -wind[2], wind[1]}, static_cast<float>(centre.x), static_cast<float>(-centre.z), seconds);
    return {value.x, value.y, value.z, 1.0F / (height * height)};
}
// Whether our own adapter of this effect takes the land fog of war at the object's own place (FOW-06).
bool darkens_at_place(const std::string_view shader) {
    const auto identity = route::effect_identity(shader);
    if (!identity) return false;
    for (const legacy::Family& family : legacy::registry()) {
        if (!family.fog_of_war_at_place) continue;
        if (const auto own = route::effect_identity(family.program); own && own.value() == identity.value()) return true;
    }
    return false;
}
using enum shader_material::changes::Change;
using shader_material::changes::dependency;
struct Register final {
    const shader_material::Uniform* uniform{};
    bool vertex{};
};
struct RegisterPlan final {
    std::vector<StringName> material_names, instance_names;
    std::vector<Register> material, instance;
    unsigned reads{}, remaining{}, instance_reads{};
    explicit RegisterPlan(const shader_material::Program& program) {
        for (const auto& binding : program.material.bindings) material_names.emplace_back(binding.name.c_str());
        for (const auto& binding : program.instance_defaults) instance_names.emplace_back(binding.name.c_str());
        for (const auto* stage : {&program.vertex, &program.fragment}) {
            for (const auto& reg : stage->uniforms) {
                (reg.instance ? instance : material).push_back({&reg, stage == &program.vertex});
                reads |= reg.reads;
                if (reg.instance) instance_reads |= reg.reads;
                if (!reg.derived) remaining |= reg.reads;
            }
        }
        // The blend switch can read LIGHT_SCALE.a even when no shader register does.
        if (program.blend_follows_alpha) { reads |= object; remaining |= object; instance_reads |= object; }
    }
};
struct Numeric final {
    std::array<std::uint32_t, 4> lanes{};
    bool valid{};
    bool replace(const Register& entry, const shader_material::Instance& evaluated) {
        const auto& reg = *entry.uniform;
        const auto& source = entry.vertex ? evaluated.vertex.words : evaluated.fragment.words;
        const auto* words = source.data() + reg.word;
        if (valid && std::equal(words, words + reg.type.width, lanes.begin())) return false;
        std::copy_n(words, reg.type.width, lanes.begin());
        valid = true;
        return true;
    }
};
struct ObjectInputs final {
    std::array<float, 4> bend{}; // SAC-40
    std::array<float, 3> light{1.0F, 1.0F, 1.0F};
    float opacity{1.0F};
    std::optional<std::array<float, 3>> colour;
    bool operator==(const ObjectInputs&) const = default;
};
// A renderer can own a world and a separate sky/planet scene, each with its own
// irradiance and fog. A process-global camera would also leak across viewports.
struct SceneInputs final {
    Current inputs;
    std::size_t count{}, owned{};
    std::optional<std::uint64_t> submit;
    std::uint64_t revision{}, camera{}, lighting{}, time{}, cloud_revision{};
    struct Saved final { std::array<std::uint32_t, 48> words{}; std::size_t size{}; };
    std::array<Saved, static_cast<std::size_t>(Engine::wind_grass) + 1U> previous{};
    void remember() {
        count = inputs.count;
        owned = inputs.owned;
        ++revision;
        std::uint64_t present{};
        for (const auto& item : inputs.values()) {
            const auto group = dependency(item.input);
            if (group & motion) continue;
            const auto index = static_cast<std::size_t>(item.input);
            present |= std::uint64_t{1} << index;
            auto& old = previous[index];
            const auto words = item.value.words;
            if (old.size == words.size() && std::equal(words.begin(), words.end(), old.words.begin())) continue;
            std::copy(words.begin(), words.end(), old.words.begin());
            old.size = words.size();
            if (group == clouds) cloud_revision = revision;
            else (group == view ? camera : group == clock_value ? time : lighting) = revision;
        }
        for (std::size_t index = 0U; index < previous.size(); ++index) {
            if (!previous[index].size || (present & (std::uint64_t{1} << index))) continue;
            previous[index].size = 0U;
            camera = lighting = time = cloud_revision = revision; // a provider disappeared: revalidate, never retain stale values
        }
    }
    unsigned changes(std::uint64_t since) const {
        return (since ? 0U : first_upload) | (camera > since ? view : 0U)
            | (lighting > since ? environment : 0U) | (time > since ? clock_value : 0U)
            | (cloud_revision > since ? clouds : 0U);
    }
};
} // namespace
struct GodotRenderer::Impl::TranslatedValues final {
    std::array<Numeric, 16> values{};
    ObjectInputs events{};
    std::uint64_t revision{};
    bool from_model{};
    bool transform_checked{};
    bool last_direct{};
    bool last_mirrored{};
    bool last_singular{};
    Transform3D bone{}; // of a piece without a skeleton, as it was sent last
};
struct GodotRenderer::Impl::TranslationState final {
    bool census{};
    std::size_t palette_refusals{};
    std::array<SceneInputs, 2> scenes{};
    shader_material::CameraColumns camera_columns;
    void invalidate() { for (auto& scene : scenes) scene.submit.reset(); }
    struct Prepared final {
        std::shared_ptr<route::Surface> surface;
        const RegisterPlan* plan{};
        // The last publication is per pair of material RIDs. When hulls
        // alternate, neither may rely on what it personally wrote last.
        struct Published {
            std::vector<Numeric> values;
            std::uint64_t revision{}, camera_revision{};
        };
        std::shared_ptr<Published> published{std::make_shared<Published>()};
        // The last output belongs to the evaluator. A second hull can overwrite
        // both its colour registers and its choice of pass in this same frame.
        struct LastEvaluation {
            std::uint64_t revision{};
            ObjectInputs events{};
            route::FogPair usable_fog{}, refused_fog{};
        };
        std::shared_ptr<LastEvaluation> last{std::make_shared<LastEvaluation>()};
        ShaderScene scene{ShaderScene::world};
        bool uploaded_blend{}; // the pass of the asset's own material; the other one is Resource::second
        bool fog_of_war_at_place{}; // the effect our own adapter darkens as a whole (FOW-06)
        bool shadow_receiver{};
        bool second_shadow_receiver{}; // the same for Resource::second
        std::optional<Plant> plant; // SAC-40
        bool merged{}; // BML-01: its vertices are placed before the effect sees them
        Transform3D mesh{}; // SAC-36: the bone of a rigid part in the rest pose; its vertices go back by it before the effect sees them
    };
    std::shared_ptr<const shader_activation::Generation> generation;
    ShaderTextureResolver textures;
    ShaderAdmission admission;
    [[nodiscard]] bool tries(const std::string_view shader) const { return !admission || admission(shader); }
    FixedCamera camera;
    // Generation owns the immutable programs. Map nodes stay put until the renderer drops the generation.
    std::map<const shader_material::Program*, RegisterPlan> plans;
    std::map<sim::AssetId, Prepared> surfaces;
    // Direct-mapped cache for per-instance lookup of `surfaces` (invalidated in O(1) via surface_generation).
    struct SurfaceSlot final {
        sim::AssetId asset{};
        std::uint64_t generation{};
        Prepared* prepared{};
    };
    std::uint64_t surface_generation{1U};
    std::array<SurfaceSlot, 256> surface_cache{};
    [[nodiscard]] Prepared* find_surface(const sim::AssetId asset) noexcept {
        if (surfaces.empty()) return nullptr;
        auto& slot = surface_cache[static_cast<std::size_t>((asset ^ (asset >> 8)) & 255U)];
        if (slot.generation == surface_generation && slot.asset == asset) return slot.prepared;
        const auto found = surfaces.find(asset);
        slot.asset = asset;
        slot.generation = surface_generation;
        slot.prepared = found == surfaces.end() ? nullptr : &found->second;
        return slot.prepared;
    }
    // Loading only. A texture is a search hint, never a sufficient test for equality.
    using HullKey = std::pair<const shader_material::Program*, std::string>;
    std::multimap<HullKey, sim::AssetId> hulls;
    TranslationWork work;
    std::optional<int> trial_samples;
    // Scene-domain inputs, written once per frame by the viewer and referenced by every surface evaluated that frame.
    // TIME: the scene effect clock in seconds (the value the hand adapters read as eawr_effect_time). A scene's clock
    // starts at 0 (legacy #3824, W-01), so a surface bound before the first set_effect_clock call sees 0 s.
    std::array<std::uint32_t, 1U> clock{};
    // The one writer that owns the clock for this generation (its address; never dereferenced) and whether a disagreeing
    // second writer was reported.
    const void* clock_writer{};
    bool clock_conflict_reported{};
    // FOG_VALS: the pair of the environment's fog range (S-37), then two lanes no installed effect reads. It says nothing about
    // whether there is fog: the blend has its own switch. The background gets the same pair and never blends.
    std::array<std::uint32_t, 4U> fog{};
    std::array<std::uint32_t, 4U> fog_u{}, fog_v{}, cloud_u{}, cloud_v{}, grass_wind{};
    // Scene lighting in the source basis (S-38), rewritten whenever the scene sets its lighting and referenced by every
    // surface: DIR_LIGHT_VEC_0 (toward the sun, w = 0), DIR_LIGHT_SPECULAR_0 (rgb, 0), DIR_LIGHT_DIFFUSE_0 and GLOBAL_AMBIENT (rgb, 1), SPH_LIGHT_ALL and SPH_LIGHT_FILL
    // (red, green, blue 4x4 irradiance matrices each), and the sun vector as floats for the per-object vector.
    std::array<std::uint32_t, 4U> sun_vec{}, sun_specular{}, sun_diffuse{}, ambient{};
    std::array<std::uint32_t, 48U> sph_all{}, sph_fill{};
    std::array<float, 3U> sun_toward{0.0F, 1.0F, 0.0F};
    // The background scene of a space map (ShaderScene): its own irradiance.
    std::array<std::uint32_t, 48U> background_sph_all{}, background_sph_fill{};
};
// LIGHT_SCALE of a drawn object: its own light-scale record RGB (set_light_scale, the same record the hand adapters read as
// eawr_unit_light_scale) and its opacity as alpha (SAC-33). The record is (1, 1, 1, 1) when the object has none (A-13).
// SAC-29: like the batch and grass adapters, keep full opacity at all distances. Their vertex fade is
// saturate(distance * slope + offset). No bend is no wind.
void add_object_values(Current& output, const std::array<float, 3U>& rgb, const float alpha = 1.0F,
    const std::array<float, 4U>& bend = {}) {
    for (const auto& item : shader_material::object_values(rgb, alpha, bend)) output.add(item.input, item.value);
}
void GodotRenderer::Impl::apply_translation_lighting() {
    if (!translation_) return;
    translation_->invalidate();
    // The scene's lighting is in the render basis (the hand adapters' basis); the translated materials run in the source
    // basis, so it converts back once here, never per surface. Before the first set_lighting the hand adapters keep the
    // frozen P0 hemisphere constants, and so do the translated ones.
    GodotRenderer::LightingState state;
    if (lighting_) state = *lighting_;
    else {
        const auto all = lighting::hemisphere_matrices(), fill = lighting::hemisphere_fill_matrices();
        for (std::size_t channel = 0U; channel < 3U; ++channel) { state.sph[channel] = all.rgb[channel]; state.sph_fill[channel] = fill.rgb[channel]; }
        state.sun_diffuse = lighting::hemisphere_directional;
        state.toward_light = lighting::hemisphere_light_direction;
        state.specular = lighting::hemisphere_directional;
    }
    const auto words = [](std::span<std::uint32_t> out, const lighting::IrradianceMatrices& matrices) {
        for (std::size_t channel = 0U; channel < 3U; ++channel)
            for (std::size_t i = 0U; i < 16U; ++i) out[channel * 16U + i] = std::bit_cast<std::uint32_t>(matrices.rgb[channel][i]);
    };
    lighting::IrradianceMatrices render_all, render_fill;
    for (std::size_t channel = 0U; channel < 3U; ++channel) { render_all.rgb[channel] = state.sph[channel]; render_fill.rgb[channel] = state.sph_fill[channel]; }
    words(translation_->sph_all, lighting::render_to_source(render_all));
    words(translation_->sph_fill, lighting::render_to_source(render_fill));
    // A unit vector toward the light (R-LIT-01); the P0 constants are not exactly unit, the scene's lighting is.
    const auto length = std::sqrt(state.toward_light[0] * state.toward_light[0] + state.toward_light[1] * state.toward_light[1]
        + state.toward_light[2] * state.toward_light[2]);
    const float scale = length > 0.0F && std::isfinite(length) ? 1.0F / length : 1.0F;
    const auto toward = lighting::render_to_source(lighting::Vec3{state.toward_light[0] * scale, state.toward_light[1] * scale,
        state.toward_light[2] * scale});
    translation_->sun_toward = {toward.x, toward.y, toward.z};
    translation_->sun_vec = {std::bit_cast<std::uint32_t>(toward.x), std::bit_cast<std::uint32_t>(toward.y),
        std::bit_cast<std::uint32_t>(toward.z), 0U};
    // R-LIT-03, R-LIT-05: the sun's diffuse (colour x intensity) and the ambient colour, both with w = 1. The ambient is the one
    // the hand adapters read: the independent ambient override set_ambient_light stores wins over the lighting's.
    const auto& ambient = ambient_ ? *ambient_ : state.ambient;
    const auto background = lighting::background_irradiance(render_all, render_fill, ambient);
    words(translation_->background_sph_all, lighting::render_to_source(background.all));
    words(translation_->background_sph_fill, lighting::render_to_source(background.fill));
    translation_->sun_diffuse = {std::bit_cast<std::uint32_t>(state.sun_diffuse[0]), std::bit_cast<std::uint32_t>(state.sun_diffuse[1]),
        std::bit_cast<std::uint32_t>(state.sun_diffuse[2]), std::bit_cast<std::uint32_t>(1.0F)};
    translation_->ambient = {std::bit_cast<std::uint32_t>(ambient[0]), std::bit_cast<std::uint32_t>(ambient[1]),
        std::bit_cast<std::uint32_t>(ambient[2]), std::bit_cast<std::uint32_t>(1.0F)};
    translation_->sun_specular = {std::bit_cast<std::uint32_t>(state.specular[0]), std::bit_cast<std::uint32_t>(state.specular[1]),
        std::bit_cast<std::uint32_t>(state.specular[2]), 0U};
}
template <class State> void add_lighting(Current& output, const State& state, const bool background) {
    output.add_shared(Engine::sun_direction, state.sun_vec);
    output.add_shared(Engine::sun_specular, state.sun_specular);
    output.add_shared(Engine::sun_diffuse, state.sun_diffuse);
    output.add_shared(Engine::ambient, state.ambient);
    output.add_shared(Engine::fog_u, state.fog_u);
    output.add_shared(Engine::fog_v, state.fog_v);
    output.add_shared(Engine::cloud_u, state.cloud_u);
    output.add_shared(Engine::cloud_v, state.cloud_v);
    output.add_shared(Engine::wind_grass, state.grass_wind);
    output.add_shared(Engine::fog, state.fog);
    if (background) {
        output.add_shared(Engine::sh_all, state.background_sph_all);
        output.add_shared(Engine::sh_fill, state.background_sph_fill);
        return;
    }
    output.add_shared(Engine::sh_all, state.sph_all);
    output.add_shared(Engine::sh_fill, state.sph_fill);
}
void GodotRenderer::Impl::apply_translation_weather() {
    using Words = std::array<std::uint32_t, 4U>;
    translation_->invalidate();
    translation_->cloud_u = std::bit_cast<Words>(cloud_coordinates_.u);
    translation_->cloud_v = std::bit_cast<Words>(cloud_coordinates_.v);
    translation_->grass_wind = wind_ ? std::bit_cast<Words>(route::grass_wind(wind_->wind)) : Words{};
}
void GodotRenderer::Impl::set_translation_grid() {
    translation_->invalidate();
    const auto [u, v] = fog_->cache->bound_uv_rows();
    translation_->fog_u = std::bit_cast<std::array<std::uint32_t, 4U>>(u);
    translation_->fog_v = std::bit_cast<std::array<std::uint32_t, 4U>>(v);
}
void GodotRenderer::Impl::apply_translation_fog() {
    if (!translation_) return;
    translation_->invalidate();
    translation_->fog = {std::bit_cast<std::uint32_t>(effect_fog_.x), std::bit_cast<std::uint32_t>(effect_fog_.y), 0U, 0U};
}
void GodotRenderer::set_shader_generation(std::shared_ptr<const shader_activation::Generation> generation,
    ShaderTextureResolver textures, ShaderAdmission admission) {
    if (!impl_->resources_.empty()) {
        impl_->diagnostics_.push({.code = "EAWR-SHADER-ROUTE-0002", .message = "shader generation must be installed before surface uploads", .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
        return;
    }
    if (!generation) { impl_->translation_.reset(); return; }
    auto state = std::make_shared<Impl::TranslationState>(); state->generation = std::move(generation);
    const auto args = OS::get_singleton()->get_cmdline_user_args();
    state->census = args.has("--eawr-translated-batch-census");
    state->textures = std::move(textures); state->admission = std::move(admission); impl_->translation_ = std::move(state);
    impl_->apply_translation_fog();
    impl_->apply_translation_weather();
    if (impl_->fog_) impl_->set_translation_grid();
    impl_->apply_translation_lighting();
}
bool GodotRenderer::admitted_shader(std::string_view shader) const {
    if (!impl_->translation_ || !impl_->translation_->tries(shader)) return false;
    const auto identity = route::mounted_identity(*impl_->translation_->generation, shader);
    return identity && shader_material::find(*impl_->translation_->generation, identity.value());
}
void GodotRenderer::visit_shader_samplers(const std::string_view shader,
    const std::function<void(std::string_view, std::string_view)>& visit) const {
    if (!impl_->translation_ || !impl_->translation_->tries(shader)) return;
    const auto& generation = *impl_->translation_->generation;
    const auto identity = route::mounted_identity(generation, shader);
    if (!identity) return;
    // A higher variant can be refused during binding. Include its possible replacements
    // without binding geometry, evaluating registers or decoding images here.
    for (std::size_t rank = 0;; ++rank) {
        const auto* resident = shader_material::find(generation, identity.value(), rank);
        if (!resident) return;
        for (const auto& sampler : resident->program.textures)
            if (!sampler.engine) visit(sampler.parameter, sampler.default_name);
    }
}
GodotRenderer::TranslationWork GodotRenderer::translation_work() const {
    if (!impl_->translation_) return {};
    auto work = impl_->translation_->work;
    // The total is only ever this sum: nothing raises it on its own.
    work.parameter_calls = work.scene_camera_calls + work.material_calls + work.instance_calls + work.group_creation_calls;
    work.late_refusals = impl_->translation_->generation->late_refusals->size();
    return work;
}
void GodotRenderer::write_translation_memory(std::ostream& output) const {
    const auto* state = impl_->translation_.get();
    if (!state || !state->census) return;
    // Vector storage includes the element objects. Keep string payloads separate:
    // short strings can live inside an element and must not be added twice.
    const auto storage = [](const auto& items) { return items.capacity() * sizeof(items.front()); };
    const auto evaluation = [&](const shader_evaluation::Output& stage) {
        auto bytes = storage(stage.words) + storage(stage.states) + storage(stage.preshaders)
            + storage(stage.state_words) + storage(stage.state_expressions) + storage(stage.state_results);
        for (const auto& words : stage.state_words) bytes += storage(words);
        for (const auto* runs : {&stage.preshaders, &stage.state_expressions})
            for (const auto& run : *runs) bytes += storage(run.input) + storage(run.output) + storage(run.scratch);
        return bytes;
    };
    struct Usage final { std::size_t surfaces{}, secondary{}, evaluated_text{}, main_text{}, second_text{}; };
    std::map<const shader_material::Program*, Usage> usage;
    std::set<const route::Surface*> evaluators;
    std::set<const void*> publications, partners;
    std::size_t fixed{}, evaluation_bytes{}, inputs{}, values{}, bindings{}, names{}, second{}, instances{}, plans{};
    const auto count_bindings = [&](const std::vector<MaterialBinding>& list) {
        bindings += storage(list);
        for (const auto& binding : list) names += binding.name.size();
    };
    for (const auto& [asset, prepared] : state->surfaces) {
        const auto& surface = *prepared.surface;
        const auto& instance = surface.instance;
        auto& row = usage[surface.program];
        ++row.surfaces;
        row.evaluated_text += instance.material.program_text().size();
        fixed += sizeof(prepared);
        if (evaluators.emplace(&surface).second) {
            fixed += sizeof(surface) + sizeof(*prepared.last);
            evaluation_bytes += evaluation(instance.vertex) + evaluation(instance.fragment);
            inputs += storage(surface.overrides) + storage(surface.inputs) + storage(surface.coloured) + storage(surface.textures);
            count_bindings(instance.material.bindings);
            count_bindings(instance.parameters);
        }
        if (publications.emplace(prepared.published.get()).second)
            values += sizeof(*prepared.published) + storage(prepared.published->values);
        const auto& resource = impl_->resources_.at(asset);
        row.main_text += resource.description.program_text().size();
        count_bindings(resource.description.bindings);
        if (resource.second) {
            ++row.secondary;
            row.second_text += resource.second->description.program_text().size();
            if (partners.emplace(resource.second.get()).second) {
                second += sizeof(*resource.second);
                count_bindings(resource.second->description.bindings);
            }
        }
    }
    for (const auto& entry : impl_->instances_)
        if (entry.second.translated_values) instances += sizeof(*entry.second.translated_values);
    for (const auto& entry : state->plans) {
        const auto& plan = entry.second;
        plans += sizeof(plan) + storage(plan.material_names) + storage(plan.instance_names)
            + storage(plan.material) + storage(plan.instance);
    }
    // SH-42 counting (proposal 2): structures that outlive an asset's release. `texture_recipe_keys` never shrinks while
    // the renderer lives (keep_texture inserts a node per distinct content digest pair); `texture_recipe_dead` counts the
    // nodes whose recipe is gone. Every battle and the galaxy build their own renderer and drop it at their end, and the
    // map goes with it, so the count is bounded by the distinct textures of one session and needs no sweep. `failed_second_materials` are retained see-through partners whose material upload refused
    // (renderer_translation.cpp make_second_material); they stay with the asset until it is freed. `preparing_instances`
    // are hidden partner instances still awaiting their service count. Shader-cache figures come from GodotShaderCache.
    std::size_t recipe_dead = 0U;
    for (const auto& [key, weak] : impl_->texture_recipes_) { static_cast<void>(key); if (weak.expired()) ++recipe_dead; }
    std::size_t failed_seconds = 0U;
    for (const auto& [asset, resource] : impl_->resources_) {
        static_cast<void>(asset);
        if (resource.second && !resource.second->material.is_valid()) ++failed_seconds;
    }
    const auto cache = impl_->shader_cache_ ? impl_->shader_cache_->memory() : GodotShaderCache::Memory{};
    // SH-42 #13184 verification: old answer (from the re-tokenised source) vs the stored engine_supplied flag,
    // for every uniform of every cached shader. mismatches must be 0.
    const auto flag = impl_->shader_cache_ ? impl_->shader_cache_->flag_check() : GodotShaderCache::FlagCheck{};
    output << "  \"translation_memory\":{\"scope\":\"live at report, object and vector bytes excluding allocator and engine\""
        << ",\"evaluators\":" << evaluators.size() << ",\"partners\":" << partners.size()
        << ",\"surfaces\":" << fixed << ",\"evaluation\":" << evaluation_bytes << ",\"inputs\":" << inputs
        << ",\"register_values\":" << values << ",\"binding_arrays\":" << bindings << ",\"binding_name_characters\":" << names
        << ",\"second_materials\":" << second << ",\"instance_values\":" << instances << ",\"register_plans\":" << plans
        << ",\"texture_recipe_keys\":" << impl_->texture_recipes_.size() << ",\"texture_recipe_dead\":" << recipe_dead
        << ",\"failed_second_materials\":" << failed_seconds << ",\"preparing_instances\":" << impl_->preparing_.size()
        << ",\"cache_entries\":" << cache.entries << ",\"cache_source_bytes\":" << cache.source_bytes
        << ",\"cache_refused_full\":" << cache.refused_full
        << ",\"cache_uniform_entries\":" << cache.uniform_entries << ",\"cache_uniform_vector_bytes\":" << cache.uniform_vector_bytes
        << ",\"cache_uniform_characters\":" << cache.uniform_characters
        << ",\"flag_check_shaders\":" << flag.shaders << ",\"flag_check_uniforms\":" << flag.uniforms
        << ",\"flag_check_supplied\":" << flag.supplied << ",\"flag_check_mismatches\":" << flag.mismatches
        << ",\"programs\":[";
    bool first = true;
    for (const auto& [program, row] : usage) {
        output << (first ? "" : ",") << "{\"effect\":" << core::json_quote(program->vertex.updates.source.logical_path)
            << ",\"surfaces\":" << row.surfaces << ",\"second_materials\":" << row.secondary
            << ",\"solid_bytes\":" << program->material.program_text().size()
            << ",\"blend_bytes\":" << (program->blend_on_program ? program->blend_on_program->size() : 0U)
            << ",\"previous_evaluation_bytes\":" << row.evaluated_text << ",\"previous_primary_bytes\":" << row.main_text
            << ",\"previous_secondary_bytes\":" << row.second_text << "}";
        first = false;
    }
    output << "]},\n";
}
bool GodotRenderer::usable_shader(const assets::Submesh& surface, ComposeTextureCache* compose) {
    if (!impl_->translation_) return false;
    std::vector<BindingTexture> textures;
    auto prepared = impl_->prepare_translation(surface, textures, {}, ShaderScene::world, compose);
    return prepared && bool(prepared.value());
}
std::string GodotRenderer::shader_refusal(const assets::Submesh& surface, std::string* const technique) {
    if (technique) technique->clear();
    if (!impl_->translation_) return {};
    std::vector<BindingTexture> textures;
    const auto prepared = impl_->prepare_translation(surface, textures);
    if (technique && prepared && prepared.value()) {
        const auto identity = route::mounted_identity(*impl_->translation_->generation, surface.shader);
        for (const auto& effect : impl_->translation_->generation->effects) if (identity && effect.input.effect == identity.value())
            *technique = shader_activation::technique_label(effect, prepared.value()->technique);
    }
    return prepared ? std::string{} : prepared.error().code + ": " + prepared.error().message;
}
bool GodotRenderer::shader_translation_enabled() const { return bool(impl_->translation_); }
void GodotRenderer::set_effect_clock(const void* writer, const float seconds) {
    auto& state = impl_->translation_;
    if (!state || !writer || !std::isfinite(seconds)) return;
    const auto words = std::bit_cast<std::uint32_t>(seconds);
    // The first writer of a generation owns the scene clock (one clock per scene, FD-74); another writer that disagrees is
    // refused, so the surfaces never see two clocks alternate within one scene.
    if (!state->clock_writer) state->clock_writer = writer;
    if (state->clock_writer == writer) {
        if (state->clock[0U] != words) state->invalidate();
        state->clock[0U] = words;
        return;
    }
    if (words == state->clock[0U] || state->clock_conflict_reported) return;
    state->clock_conflict_reported = true;
    impl_->diagnostics_.push({.code = "EAWR-SHADER-ROUTE-0007",
        .message = "a second scene owner set a different effect clock than the one that owns it; the first writer's clock is kept",
        .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
}
bool GodotRenderer::Impl::batch_translated_asset(const sim::AssetId asset) const {
    return translation_ && translation_->surfaces.contains(asset);
}
bool GodotRenderer::Impl::translated_takes_bone(const sim::AssetId asset) const {
    if (!translation_) return false;
    const auto found = translation_->surfaces.find(asset);
    return found != translation_->surfaces.end() && !found->second.surface->program->bone_inputs
        && !found->second.fog_of_war_at_place; // that darkening asks for the place of the object
}
bool GodotRenderer::Impl::translated_colorizes(const sim::AssetId asset) const {
    if (!translation_) return false;
    const auto found = translation_->surfaces.find(asset);
    return found != translation_->surfaces.end() && found->second.surface->program->colorization.has_value();
}
bool GodotRenderer::translated_colorizes(const sim::AssetId asset) const { return impl_->translated_colorizes(asset); }
bool GodotRenderer::translated_asset(const sim::AssetId asset) const {
    return impl_->batch_translated_asset(asset);
}
void GodotRenderer::Impl::translated_fog_of_war(RenderingServer& rendering, const sim::AssetId asset_id, const RID& material,
    const bool on, const std::optional<assets::Vec3f>& land_prop_rgb) const {
    const auto& prepared = translation_->surfaces.at(asset_id);
    const auto apply = [&](const RID& target) {
        rendering.material_set_param(target, StringName("eawr_fog_of_war"), on ? (land_prop_rgb ? 2 : 1) : 0);
        if (!on) return;
        rendering.material_set_param(target, StringName("eawr_fog_at_place"), land_prop_rgb.has_value() && prepared.fog_of_war_at_place);
        if (land_prop_rgb) rendering.material_set_param(target, StringName("eawr_land_fog_rgb"), Vector3(land_prop_rgb->x, land_prop_rgb->y, land_prop_rgb->z));
    };
    apply(material);
    // An object that fades is darkened like one that does not (SAC-33).
    if (const auto& second = resources_.at(asset_id).second; second && second->material.is_valid()) apply(second->material);
}
// Like our own shaders: whoever is lit takes the shadow, also where no fog of war is drawn (a revealed map, a map on its own).
void GodotRenderer::Impl::translated_shadows(RenderingServer& rendering, const sim::AssetId asset_id) const {
    const auto& prepared = translation_->surfaces.at(asset_id);
    if (prepared.scene != ShaderScene::world) return;
    const auto& resource = resources_.at(asset_id);
    const bool on = lighting_ && lighting_->shadows;
    if (prepared.shadow_receiver) rendering.material_set_param(resource.material, StringName("eawr_receive_shadows"), on);
    if (prepared.second_shadow_receiver && resource.second && resource.second->material.is_valid())
        rendering.material_set_param(resource.second->material, StringName("eawr_receive_shadows"), on);
}
void GodotRenderer::Impl::set_translation_camera(const FixedCamera& camera) { translation_->camera = camera; translation_->invalidate(); }
// Streaming and residency can reconfigure the same material RID with its original bindings.
void GodotRenderer::Impl::reset_translation_material(const sim::AssetId asset) {
    if (auto found = translation_->surfaces.find(asset); found != translation_->surfaces.end()) {
        found->second.published->revision = found->second.published->camera_revision = 0U;
        for (auto& value : found->second.published->values) value.valid = false;
    }
}
void GodotRenderer::Impl::retire_translation(const sim::AssetId asset) {
    if (translation_->surfaces.erase(asset)) {
        ++translation_->surface_generation;
        // A later upload is allowed to reuse this asset number.
        translation_->hulls.clear();
        batch_mark_asset(asset);
    }
}
namespace {
void log_translation(const std::string& line) {
    if (!line.empty()) godot::UtilityFunctions::print(godot::String::utf8(("EAWR shader translation: " + line).c_str()));
}
} // namespace
// Every question whether a surface can be translated comes through here, so a refusal is named wherever it is found (SAC-15).
// What a surface is drawn with is named by its upload alone (SAC-37): a mere question may bind it for another place than the
// upload does, and a planet refuses what the world would take.
core::Result<std::unique_ptr<route::Surface>> GodotRenderer::Impl::prepare_translation(
    const assets::Submesh& surface, std::vector<GodotRenderer::BindingTexture>& resolved,
    std::span<const MaterialBinding> overrides, const GodotRenderer::ShaderScene scene, ComposeTextureCache* compose) {
    auto prepared = bind_translation(surface, resolved, overrides, scene, compose);
    if (!prepared) log_translation(route::late_refusal(*translation_->generation, surface.shader, prepared.error()));
    return prepared;
}
core::Result<std::unique_ptr<route::Surface>> GodotRenderer::Impl::bind_translation(
    const assets::Submesh& surface, std::vector<GodotRenderer::BindingTexture>& resolved,
    std::span<const MaterialBinding> overrides, const GodotRenderer::ShaderScene scene, ComposeTextureCache* compose) {
    using Result = core::Result<std::unique_ptr<route::Surface>>;
    if (!translation_->tries(surface.shader)) return Result::success({});
    const auto identity = route::mounted_identity(*translation_->generation, surface.shader);
    if (!identity) return Result::failure(identity.error());
    if (!shader_material::find(*translation_->generation, identity.value())) return Result::success({});
    Current initial; current(initial, translation_->camera, view_transform_, Transform3D(), translation_->sun_toward, true);
    initial.add_shared(Engine::time, translation_->clock); add_object_values(initial, {1.0F, 1.0F, 1.0F});
    add_lighting(initial, *translation_, scene != ShaderScene::world);
    return route::bind(translation_->generation, surface.shader, surface.parameters, initial.values(),
        [&](std::string_view declared) -> std::optional<std::string> {
            if (const auto texel = route::unset_texel_value(declared)) { // UMT-03: the material sets no texture here
                assets::Texture unset;
                unset.source.logical_path = std::string(declared);
                unset.width = unset.height = 1U;
                unset.has_alpha = true;
                assets::MipLevel level{1U, 1U, 4U, {}};
                for (const std::uint8_t channel : *texel) level.bytes.push_back(std::byte{channel});
                unset.mips.push_back(std::move(level));
                resolved.push_back({{}, std::move(unset)});
                return std::string(declared);
            }
            auto loaded = translation_->textures ? translation_->textures(declared, compose) : std::nullopt;
            if (!loaded) return {};
            const auto texture_identity = loaded->first;
            resolved.push_back({{}, {}, std::move(loaded->second)}); return texture_identity;
        }, [&](Engine input) -> std::optional<std::string> {
            if (input != Engine::cloud_texture) return {};
            // MCL-12. No layer means a neutral multiplier. A live one uses
            // the scene's existing texture, never a second file lookup.
            return std::string(shared_textures_.contains("map-clouds") ? route::cloud_layer : route::unset_white);
        }, overrides, [&](const shader_material::Program& program) -> std::optional<core::Diagnostic> {
            // Texture lookups of a refused higher variant must not stay in the next variant's binding list.
            resolved.clear();
            const auto refusal = route::surface_refusal(program, bool(fog_), surface);
            const char* code = refusal == route::ProviderRefusal::fog_variant ? "EAWR-SHADER-ROUTE-0003"
                : refusal == route::ProviderRefusal::vertex_attributes ? "EAWR-SHADER-ROUTE-0005"
                : refusal == route::ProviderRefusal::skinning || refusal == route::ProviderRefusal::bone_weights ? "EAWR-SHADER-ROUTE-0006"
                : refusal == route::ProviderRefusal::colorization ? "EAWR-SHADER-ROUTE-0004" : "EAWR-SHADER-ROUTE-0009";
            if (refusal == route::ProviderRefusal::none) return {};
            return core::Diagnostic{.code = code, .message = std::string(route::provider_refusal_text(refusal)),
                .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
        }, [&](const route::Surface& bound) -> std::optional<core::Diagnostic> {
            if (scene != ShaderScene::planet || !shader_material::blends_with_depth(*bound.program, bound.instance)) return {};
            return core::Diagnostic{.code = "EAWR-SHADER-ROUTE-0008", .message = "a blended planet that writes depth would hide what stands inside it",
                .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
        });
}
core::Result<std::optional<GodotRenderer::TranslatedPass>> GodotRenderer::upload_shader_material(const sim::AssetId asset, const assets::Model& model,
    const ShaderScene scene, const float depth_scale) {
    using Result = core::Result<std::optional<TranslatedPass>>;
    if (!impl_->translation_ || assets::geometry_stripped(model)) return Result::success({});
    // Every sampled native image is carried by a named binding. This unused
    // base slot cannot replace an absent authored or engine texture.
    assets::Texture unused;
    unused.width = 1U; unused.height = 1U;
    unused.mips.push_back({1U, 1U, 4U, std::vector<std::byte>(4U, std::byte{255U})});
    const auto uploaded = impl_->upload_translation(asset, model, unused, {}, nullptr, scene, nullptr, depth_scale);
    if (!uploaded) return Result::failure(uploaded.error());
    if (!uploaded.value()) return Result::success({});
    const auto& surface = *impl_->translation_->surfaces.at(asset).surface;
    return Result::success(TranslatedPass{surface.instance.material.pass, surface.program->writes_depth});
}
core::Result<bool> GodotRenderer::Impl::upload_translation(const sim::AssetId asset, const ModelView& model,
    const assets::Texture& texture, ModelUpload retained_model, const MaterialDescription* overrides,
    const GodotRenderer::ShaderScene scene, ComposeTextureCache* compose, const float depth_scale) {
    using Result = core::Result<bool>;
    if (!translation_) return Result::success(false);
    const assets::Submesh* selected{};
    std::size_t surfaces{};
    for (const auto& mesh : model.meshes) if (mesh.visible) for (const auto& surface : mesh.submeshes) {
        selected = &surface; ++surfaces;
    }
    if (surfaces == 1U) {
        std::vector<GodotRenderer::BindingTexture> resolved;
        auto prepared = prepare_translation(*selected, resolved,
            overrides ? std::span<const MaterialBinding>{overrides->bindings} : std::span<const MaterialBinding>{}, scene, compose);
        if (prepared && prepared.value()) {
            auto surface = std::move(prepared).value();
            for (std::size_t i = 0U; i < resolved.size(); ++i) resolved[i].binding = surface->textures[i].uniform;
            const auto prior = translation_->surfaces.find(asset);
            if (prior != translation_->surfaces.end()) {
                if (!same_surface(*surface, *prior->second.surface))
                    return Result::failure({.code = std::string(diagnostic_codes::duplicate_asset),
                        .message = "translated surface parameters changed under a live asset ID", .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                // View/projection inputs can change between repeated uploads.
                // Compare geometry and decoded images against the original
                // upload while checking authored overrides separately above.
                const auto existing = resources_.find(asset);
                if (existing == resources_.end())
                    return Result::failure({.code = std::string(diagnostic_codes::duplicate_asset),
                        .message = "translated asset retention has no renderer resource", .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                auto retained = upload_resource(asset, model, texture, existing->second.description, resolved, std::move(retained_model));
                return retained ? Result::success(true) : Result::failure(retained.error());
            }
            const auto compiled = [this] {
                const auto stats = shader_cache_ ? shader_cache_->stats() : GodotShaderCache::Stats{};
                return stats.entries + stats.refused_full;
            };
            const auto before = compiled();
            // The stream can follow a rigid bone exactly. Blended skin and billboard
            // vertices can leave the bind bounds, so keep those translated pieces eager.
            const bool streamable = selected->skin_bones.empty() && std::ranges::none_of(model.bones,
                [](const assets::Bone& bone) { return (bone.billboard & 15U) != 0; });
            auto drawn = shader_material::drawn_material(*surface->program, surface->instance);
            // The one text that is not prepared with the effect: a map has few skies and planets, and it is made before the map shows.
            const bool banded = depth_scale != 1.0F && holds_floating_depth(*RenderingServer::get_singleton());
            bool own_text{};
            if (scene == ShaderScene::sky || banded) {
                auto placed = shader_material::background_program(drawn.shared_program);
                own_text = placed != drawn.shared_program;
                drawn.shared_program = std::move(placed);
            }
            // The mesh of a map or of a unit may set the value itself, as the effect's own update does (G-10).
            if (drawn.clump_centres) for (const auto& parameter : selected->parameters) {
                if (parameter.name != "BendScale") continue;
                if (const auto* number = std::get_if<float>(&parameter.value)) drawn.clump_bend = *number;
                else if (const auto* whole = std::get_if<std::int32_t>(&parameter.value)) drawn.clump_bend = static_cast<float>(*whole);
            }
            auto uploaded = upload_resource(asset, model, texture, drawn, resolved, retained_model, {}, streamable);
            if (own_text) UtilityFunctions::print("EAWR translated background: ", String::utf8(selected->shader.c_str()), " got a text of its own");
            else translation_->work.late_compiles += compiled() - before;
            if (uploaded) {
                if (scene != ShaderScene::world)
                    RenderingServer::get_singleton()->material_set_param(resources_.at(asset).material,
                        StringName(std::string(shader_material::background_uniform).c_str()), scene == ShaderScene::sky ? 2.0F : 1.0F);
                if (banded)
                    RenderingServer::get_singleton()->material_set_param(resources_.at(asset).material,
                        StringName(std::string(shader_material::depth_scale_uniform).c_str()), depth_scale);
                TranslationState::Prepared retained;
                retained.plan = &translation_->plans.try_emplace(surface->program, *surface->program).first->second;
                retained.surface = std::move(surface); retained.scene = scene;
                retained.last->usable_fog = translation_->fog; // it was bound with it
                retained.published->values.resize(retained.surface->instance.material.bindings.size());
                retained.uploaded_blend = retained.surface->instance.blend_on;
                const auto& program = *retained.surface->program;
                retained.fog_of_war_at_place = darkens_at_place(selected->shader);
                const bool receives = program.before_unit_shadows; // whatever our own shader of that name does
                retained.shadow_receiver = receives && (retained.uploaded_blend ? program.blend_on_shadow_receiver : program.shadow_receiver);
                retained.second_shadow_receiver = receives && (retained.uploaded_blend ? program.shadow_receiver : program.blend_on_shadow_receiver);
                log_translation(route::lower_technique(*translation_->generation, selected->shader, *retained.surface));
                translation_->surfaces[asset] = std::move(retained); ++translation_->work.uploaded;
                ++translation_->surface_generation;
                auto& kept = translation_->surfaces.at(asset);
                // S-42: the original draws this phase after the ground and before silhouettes, water and everything see-through.
                if (scene == ShaderScene::world && program.opaque_phase && shader_material::blends_with_depth(program, kept.surface->instance))
                    static_cast<void>(set_material_priority(asset, shader_material::solid_phase_priority(program)));
                if (program.reads_bend && overrides) kept.plant = plant(*overrides);
                kept.merged = overrides && overrides->merged_object && !program.bends; // a plant keeps its own space (BML-02)
                auto& server = *RenderingServer::get_singleton();
                const auto& uploaded_resource = resources_.at(asset);
                if (uploaded_resource.rigid_bone >= 0 && invertible(uploaded_resource.rigid_rest))
                    kept.mesh = uploaded_resource.rigid_rest;
                if (scene == ShaderScene::world && compose && stream_uploads_ && !play_uploads_
                    && program.blend_follows_alpha && program.batch == shader_material::BatchSupport::transform
                    && !drawn.clump_centres && !kept.merged && !kept.plant && !kept.fog_of_war_at_place)
                    share_hull(server, asset);
                if (uploaded_resource.second) {
                    prepare_second_material(server, asset, uploaded_resource);
                } else if (scene == ShaderScene::world && program.blend_follows_alpha) {
                    auto other = kept.surface->instance.material;
                    other.pass = kept.uploaded_blend ? program.material.pass : program.blend_on_pass;
                    other.shared_program = kept.uploaded_blend ? program.material.shared_program : program.blend_on_program;
                    const auto known = compiled();
                    make_second_material(*RenderingServer::get_singleton(), asset, std::move(other));
                    translation_->work.late_compiles += compiled() - known;
                }
                if (kept.merged) for (const RID& material : {resources_.at(asset).material,
                        resources_.at(asset).second ? resources_.at(asset).second->material : RID()})
                    if (material.is_valid()) RenderingServer::get_singleton()->material_set_param(material, StringName(std::string(shader_material::merged_uniform).c_str()), true);
                if (const auto& resource = uploaded_resource; kept.mesh != Transform3D()) {
                    Transform3D source_to_render;
                    source_to_render.basis.set_column(1, Vector3(0, 0, -1)); source_to_render.basis.set_column(2, Vector3(0, 1, 0));
                    const auto place = source_to_render.affine_inverse() * resource.rigid_rest * source_to_render;
                    const std::array values{std::pair{shader_material::mesh_frame_uniform, Projection(place.affine_inverse())},
                        std::pair{shader_material::mesh_place_uniform, Projection(place)}};
                    for (const RID& material : {resource.material, resource.second ? resource.second->material : RID()})
                        for (const auto& [name, value] : values)
                            if (material.is_valid()) RenderingServer::get_singleton()->material_set_param(material, StringName(std::string(name).c_str()), value);
                }
                translated_shadows(*RenderingServer::get_singleton(), asset);
                batch_mark_asset(asset);
                return Result::success(true);
            }
            log_translation(route::late_refusal(*translation_->generation, selected->shader, uploaded.error()));
            diagnostics_.push(uploaded.error());
        } else if (!prepared) {
            if (prepared.error().code == "EAWR-SHADER-ROUTE-0006") ++translation_->palette_refusals;
            diagnostics_.push(prepared.error());
        }
    }
    return Result::success(false);
}
core::Result<void> GodotRenderer::Impl::upload(const sim::AssetId asset, const ModelView& model,
    const assets::Texture& texture, const MaterialDescription& description,
    std::span<const GodotRenderer::BindingTexture> binding_textures, ModelUpload retained_model,
    const std::shared_ptr<const assets::Texture>& cached, ComposeTextureCache* compose) {
    const auto declined = [&] { // no visible surface of this upload is the translation's to try
        for (const auto& mesh : model.meshes) if (mesh.visible) for (const auto& surface : mesh.submeshes)
            if (translation_->tries(surface.shader)) return false;
        return true;
    };
    if (!translation_ || description.own_program_only || (translation_->admission && declined()))
        return upload_resource(asset, model, texture, description, binding_textures, std::move(retained_model), cached);
    auto native = upload_translation(asset, model, texture, retained_model, &description, ShaderScene::world, compose);
    if (!native) return core::Result<void>::failure(native.error());
    if (native.value()) return core::Result<void>::success();
    // The caller's existing adapter is the only possible fallback. An empty
    // unknown-effect description fails ordinary validation; no generic shader
    // is selected here, and no compiler/cache is reachable from this module.
    auto fallback = upload_resource(asset, model, texture, description, binding_textures, std::move(retained_model), cached);
    if (!fallback) ++translation_->work.refused;
    else if (description.program == "eawr_missing_effect") ++translation_->work.missing_green;
    else ++translation_->work.approximated;
    return fallback;
}
void GodotRenderer::Impl::share_hull(RenderingServer& rendering, const sim::AssetId asset) {
    auto& state = *translation_;
    auto& kept = state.surfaces.at(asset);
    auto& resource = resources_.at(asset);
    if (!resource.shared_shader || !resource.recipe || !detail::texture_sharing()) return;
    const auto& requests = kept.surface->textures;
    const TranslationState::HullKey key{kept.surface->program, requests.empty() ? std::string{} : requests.front().resource};
    const auto [begin, end] = state.hulls.equal_range(key);
    bool evaluator = false;
    for (auto it = begin; it != end; ++it) {
        const auto& prior = state.surfaces.at(it->second);
        if (prior.last->revision || kept.uploaded_blend != prior.uploaded_blend || kept.last->usable_fog != prior.last->usable_fog
            || !same_surface(*kept.surface, *prior.surface)) continue;
        // The generated program sends every object-dependent register to
        // instance_geometry_set_shader_parameter. Only scratch is shared here.
        if (!evaluator) {
            kept.surface = prior.surface;
            kept.last = prior.last;
            evaluator = true;
        }
        if (kept.mesh != prior.mesh) continue;
        const auto& owner = resources_.at(it->second);
        if (!owner.second || !owner.second->shared_shader || !owner.second->material.is_valid()
            || resource.shader != owner.shader || fog_consumers_.contains(it->second)
            || resource.priority != owner.priority || resource.stream_pending != owner.stream_pending
            || resource.recipe->texture != owner.recipe->texture || resource.recipe->bindings != owner.recipe->bindings
            || resource.texture != owner.texture || resource.binding_textures != owner.binding_textures) continue;
        // The primary was needed for upload. Rebind the mesh and avoid
        // allocating a second pass. Keep this asset's own texture leases.
        if (resource.mesh.is_valid()) set_surface_material(rendering, resource, owner.material);
        rendering.free_rid(resource.material);
        resource.material = owner.material;
        resource.second = owner.second;
        ++resource.second->owners;
        resource.acquire_pair_samplers();
        kept.published = prior.published;
        return;
    }
    state.hulls.emplace(key, asset);
}

// Only exceptional asset-level overrides and failed stream reads diverge.
// Colour, opacity and movement never take this path. Preserve the current
// uniforms, including the last camera, instead of restoring upload defaults.
bool GodotRenderer::Impl::separate_hull(RenderingServer& rendering, const sim::AssetId asset, Resource& resource) {
    if (!resource.second) return true;
    if (translation_) translation_->hulls.clear();
    if (resource.second->owners == 1U) return true;
    const auto copy = [&](const auto& pass) {
        const RID result = rendering.material_create();
        if (!result.is_valid()) return RID{};
        rendering.material_set_shader(result, pass.shader);
        for (const auto& uniform : pass.shared_shader->uniforms) {
            // The neighbouring hull may be the only one with a texture
            // lease. Never copy its local samplers into an unloaded asset.
            if (!resource.sampler_user && std::ranges::any_of(resource.recipe->bindings,
                    [&](const auto& entry) { return entry.first == uniform.name; })) continue;
            const StringName name(uniform.name.c_str());
            const Variant value = rendering.material_get_param(pass.material, name);
            if (value.get_type() != Variant::NIL) rendering.material_set_param(result, name, value);
        }
        return result;
    };
    auto& published = translation_->surfaces.at(asset).published;
    auto publication = std::make_shared<TranslationState::Prepared::Published>(*published);
    auto second = std::make_shared<Resource::Second>(*resource.second);
    second->owners = 1U;
    second->sampler_users = resource.sampler_user ? 1U : 0U;
    second->material = copy(*resource.second);
    if (!second->material.is_valid()) return false;
    const auto primary = copy(resource);
    if (!primary.is_valid()) {
        rendering.free_rid(second->material);
        return false;
    }
    const auto pass = second->description.pass;
    rendering.material_set_render_priority(second->material,
        render_pass_priority(pass == RenderPass::transparent ? RenderPass::opaque : pass));
    release_pair_samplers(rendering, resource);
    published = std::move(publication);
    resource.material = primary;
    rendering.material_set_render_priority(resource.material, resource.priority.value_or(render_pass_priority(resource.pass)));
    --resource.second->owners;
    resource.second = std::move(second);
    for (const auto& item : preparing_)
        if (item.asset == asset) rendering.instance_geometry_set_material_override(item.instance, resource.second->material);
    if (resource.mesh.is_valid()) set_surface_material(rendering, resource, resource.material);
    for (auto& [entity, instance] : instances_) {
        static_cast<void>(entity);
        if (instance.asset_id != asset || !instance.second_material.is_valid()) continue;
        instance.second_material = resource.second->material;
        rendering.instance_geometry_set_material_override(instance.rid, instance.second_material);
    }
    return true;
}
void GodotRenderer::Impl::bind_translation_group(RenderingServer& rendering, const RID group, const hull_batching::Key& key) {
    const auto found = translation_->surfaces.find(key.asset);
    if (found == translation_->surfaces.end()) return;
    auto& surface = *found->second.surface;
    // The only non-transform parameters are the exact group colours. Reuse the evaluator
    // for authored defaults, narrower vectors and register padding, once on group creation.
    const auto rgb = [](const std::array<std::uint32_t, 3>& bits) {
        return std::array{std::bit_cast<float>(bits[0]), std::bit_cast<float>(bits[1]), std::bit_cast<float>(bits[2])};
    };
    found->second.last->revision = 0U;
    Current inputs;
    current(inputs, translation_->camera, view_transform_, Transform3D(), translation_->sun_toward, false);
    inputs.add_shared(Engine::time, translation_->clock);
    add_lighting(inputs, *translation_, false);
    add_object_values(inputs, key.has_light ? rgb(key.light) : std::array{1.0F, 1.0F, 1.0F});
    std::optional<std::array<float, 3>> colour;
    if (key.has_colour) colour = rgb(key.colour);
    std::optional<core::Diagnostic> refused; // the update of its members names it
    if (auto result = route::with_fog_pair(translation_->fog, found->second.last->usable_fog, [&](const route::FogPair& fog) {
            inputs.replace_shared(Engine::fog, fog);
            return surface.update(inputs.values(), colour);
        }, refused); !result) {
        diagnostics_.push(result.error());
        rendering.instance_set_visible(group, false);
        return;
    }
    rendering.instance_geometry_set_shader_parameter(group, StringName("eawr_from_model"), true);
    ++translation_->work.group_creation_calls;
    for (const auto& entry : found->second.plan->instance) {
        if (entry.uniform->derived) continue;
        const auto i = entry.uniform->binding;
        ++translation_->work.group_creation_calls;
        rendering.instance_geometry_set_shader_parameter(group, found->second.plan->instance_names[i],
            numeric_value(surface.instance.parameters[i].value));
    }
}
// Diagnostic only. The server reports compilations by cause, without naming the
// shader. Record the first submission of each candidate beside the frame trace.
// The engine can still cull a submitted object or specialize it later.
struct GodotRenderer::Impl::PipelineTrace final {
    struct VariantKey final {
        std::uint64_t shader{};
        RenderPass pass{};
        bool grouped{}, skeleton{}, skin_arrays{}, uv2{}, custom0{}, shadows{}, casts{}, partner{};
        int samples{};
        auto operator<=>(const VariantKey&) const = default;
        [[nodiscard]] std::string label() const {
            return " shader=" + std::to_string(shader) + " pass=" + std::to_string(static_cast<int>(pass))
                + " group=" + std::to_string(grouped) + " skeleton=" + std::to_string(skeleton)
                + " skin_arrays=" + std::to_string(skin_arrays) + " uv2=" + std::to_string(uv2)
                + " custom0=" + std::to_string(custom0) + " shadows=" + std::to_string(shadows)
                + " casts=" + std::to_string(casts) + " partner=" + std::to_string(partner)
                + " msaa_mode=" + std::to_string(samples);
        }
    };
    std::set<VariantKey> submitted, prepared;
    static VariantKey key(const Resource& resource, const RID shader, const RenderPass pass, const bool grouped,
        const bool skeleton, const bool shadows, const bool casts, const bool partner, const int samples) {
        return {static_cast<std::uint64_t>(shader.get_id()), pass, grouped, skeleton,
            resource.census_rigid_surfaces != 0 || resource.census_palette_surfaces != 0,
            legacy::clump_centres(resource.description), legacy::carries_custom0(resource.description),
            shadows, casts, partner, samples};
    }
    struct Fade final { std::uint64_t first_tick{}, last_submit{}; };
    std::unordered_map<sim::EntityId, Fade> fades;
};
namespace {
using TrialCounts = std::array<std::int64_t, 4>;
TrialCounts trial_counters() {
    using Perf = godot::Performance;
    TrialCounts counts{};
    auto* perf = Perf::get_singleton();
    std::size_t i{};
    for (const auto cause : {Perf::PIPELINE_COMPILATIONS_MESH, Perf::PIPELINE_COMPILATIONS_SURFACE,
             Perf::PIPELINE_COMPILATIONS_DRAW, Perf::PIPELINE_COMPILATIONS_SPECIALIZATION})
        counts[i++] = static_cast<std::int64_t>(perf->get_monitor(cause));
    return counts;
}
} // namespace

void GodotRenderer::prepare_battle_pipelines(const std::function<void(std::function<bool()>)>& enqueue, BattleAA settings) {
    if (!impl_ || !impl_->translation_) return;
    auto& scene = *impl_;
    scene.translation_->hulls.clear();
    const auto* target = scene.owner_.get_viewport();
    if (!target) return;
    const auto samples = static_cast<int>(target->get_msaa_3d());
    using Trace = Impl::PipelineTrace;
    std::set<Trace::VariantKey> scheduled;
    const bool shadows = scene.lighting_ && scene.lighting_->shadows;
    for (const auto& [asset, prepared] : scene.translation_->surfaces) {
        if (prepared.scene != ShaderScene::world) continue;
        const auto found = scene.resources_.find(asset);
        if (found == scene.resources_.end() || !found->second.mesh.is_valid()) continue;
        const auto& resource = found->second;
        const auto& program = *prepared.surface->program;
        const bool rigid = scene.skeleton_free_piece(asset, resource);
        const auto plan = [&](const bool partner, const bool group, const bool skeleton) {
            const auto shader = partner ? resource.second->shader : resource.shader;
            const auto pass = partner ? resource.second->description.pass : resource.pass;
            const bool casts = program.shadow_pass(pass) && !scene.non_casting_.contains(asset)
                && render_categories::engine_casts(true);
            const auto planned = Trace::key(resource, shader, pass, group, skeleton, shadows, casts, partner, samples);
            if (!scheduled.insert(planned).second) return;
            // Each queued callback issues at most one synchronous draw. The load
            // job checks its 8 ms budget between callbacks and owns this renderer.
            auto step = [this, asset, key = planned, settings]() mutable {
                auto& state = *impl_;
                const auto own = state.resources_.find(asset);
                auto* server = RenderingServer::get_singleton();
                auto* viewport = state.owner_.get_viewport();
                if (own == state.resources_.end() || !own->second.mesh.is_valid() || !server || !viewport) return true;
                // A resize or an Options change can land between scheduling
                // and this step. Record the layout the trial actually draws.
                const auto aa = settings(*viewport);
                key.samples = aa.first;
                const auto& loaded = own->second;
                if (key.partner && !loaded.second) return true;
                const auto material = key.partner ? loaded.second->material : loaded.material;
                if (!material.is_valid()) return true;
                using Clock = std::chrono::steady_clock;
                const auto start = Clock::now();
                const auto before = state.pipeline_trace_ ? trial_counters() : TrialCounts{};
                const auto trial = battle_trial::draw(*server, *viewport, {loaded.mesh, material, state.sun_light_,
                    key.skeleton ? static_cast<int>(loaded.bone_count) : 0, key.grouped, key.casts, key.shadows, key.samples, aa.second});
                if (!trial.incomplete) state.translation_->trial_samples = key.samples;
                if (trial.incomplete) {
                    const auto note = std::string("EAWR optional pipeline warmup missed ") + trial.incomplete
                        + key.label() + ". The admitted material stays in use.";
                    UtilityFunctions::print(String::utf8(note.c_str()));
                }
                if (state.pipeline_trace_) {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
                    const auto after = trial_counters();
                    if (!trial.incomplete)
                        state.pipeline_trace_->prepared.insert(key);
                    const auto line = std::string("EAWR pipeline prewarm") + key.label()
                        + " asset=" + std::to_string(asset) + " visible=" + std::to_string(trial.visible)
                        + " shadow=" + std::to_string(trial.shadow) + " mesh=" + std::to_string(after[0] - before[0])
                        + " surface=" + std::to_string(after[1] - before[1]) + " draw=" + std::to_string(after[2] - before[2])
                        + " specialization=" + std::to_string(after[3] - before[3]) + " us=" + std::to_string(elapsed);
                    UtilityFunctions::print(String::utf8(line.c_str()));
                }
                return true; // optional work never participates in admission
            };
            if (enqueue) enqueue(std::move(step));
            else step();
        };
        // One-bone meshes keep their bone and weight streams even without a
        // skeleton. A piece can still acquire a skeleton when the pose changes.
        const bool skinned = resource.skinned && resource.bone_count != 0;
        plan(false, false, skinned && !rigid);
        if (rigid) plan(false, false, true);
        if (resource.second && resource.second->material.is_valid()) {
            plan(true, false, skinned && !rigid);
            if (rigid) plan(true, false, true);
        }
        if (scene.batch_active() && program.batch == shader_material::BatchSupport::transform && !program.bone_inputs
            && !prepared.uploaded_blend && !resource.census_palette_surfaces && resource.billboard_modes.empty()
            && resource.pass == RenderPass::opaque && resource.batch_bounds) plan(false, true, false);
    }
}
void GodotRenderer::Impl::enable_pipeline_trace() {
    if (OS::get_singleton()->get_cmdline_user_args().has("--eawr-trace-battle-pipelines"))
        pipeline_trace_ = std::make_shared<PipelineTrace>();
}
void GodotRenderer::Impl::trace_submitted_materials(const std::uint64_t tick) {
    auto& trace = *pipeline_trace_;
    const auto* target = owner_.get_viewport();
    if (!target) return;
    const auto samples = static_cast<int>(target->get_msaa_3d());
    const bool sample = submit_serial_ % 600 == 0;
    std::string opacity_lines;
    for (const auto& [entity, instance] : instances_) {
        if (!instance.visible) continue;
        const auto found = resources_.find(instance.asset_id);
        if (found == resources_.end()) continue;
        const auto& resource = found->second;
        const auto* second = instance.second_material.is_valid() ? resource.second.get() : nullptr;
        const bool translated = batch_translated_asset(instance.asset_id);
        if (instance.opacity < 1.0F) {
            auto& fade = trace.fades[entity];
            if (fade.last_submit == 0 || fade.last_submit + 1 != submit_serial_) fade.first_tick = tick;
            fade.last_submit = submit_serial_;
            if (sample) {
                if (!opacity_lines.empty()) opacity_lines.push_back('\n');
                opacity_lines += "EAWR opacity tick=" + std::to_string(tick)
                    + " entity=" + std::to_string(entity) + " asset=" + std::to_string(instance.asset_id)
                    + " alpha_bits=" + std::to_string(std::bit_cast<std::uint32_t>(instance.opacity))
                    + " since=" + std::to_string(fade.first_tick) + " translated=" + std::to_string(translated)
                    + " proxy=" + std::to_string(instance.reserved_proxy) + " partner=" + std::to_string(bool(second));
            }
        }
        if (!shown(instance, true) || !resource.mesh.is_valid()) continue;
        const auto fog = fog_consumers_.find(instance.asset_id);
        const bool fog_shader = !second && fog != fog_consumers_.end() && fog->second.shader.is_valid();
        const auto shader = second ? second->shader : fog_shader ? fog->second.shader : resource.shader;
        const auto pass = second ? second->description.pass : resource.pass;
        const bool skeleton = !instance.batch_hidden && instance.skeleton.is_valid();
        const bool shadows = lighting_ && lighting_->shadows;
        const auto* program = translated ? translation_->surfaces.at(instance.asset_id).surface->program : nullptr;
        const bool casts = (!program || program->shadow_pass(pass))
            && instance.created_casts && instance.opacity >= 1.0F && render_categories::engine_casts(true);
        const auto key = PipelineTrace::key(resource, shader, pass, instance.batch_hidden, skeleton, shadows,
            casts, bool(second), samples);
        if (!trace.submitted.insert(key).second) continue;
        std::string_view effect = resource.filter_program;
        if (effect.empty()) effect = resource.description.route == MaterialRoute::modern_spatial
            ? std::string_view("modern") : std::string_view(resource.description.program);
        if (program) effect = program->vertex.updates.source.logical_path;
        const auto message = std::string("EAWR pipeline candidate tick=") + std::to_string(tick)
            + " submit=" + std::to_string(submit_serial_) + " frame=" + std::to_string(godot::Engine::get_singleton()->get_process_frames())
            + " asset=" + std::to_string(instance.asset_id) + key.label()
            + " material=" + std::to_string((second ? second->material : fog_shader ? fog->second.material : resource.material).get_id())
            + " translated=" + std::to_string(translated) + " prepared=" + std::to_string(trace.prepared.contains(key))
            + " effect=" + core::json_quote(effect.substr(0, 160));
        UtilityFunctions::print(String::utf8(message.c_str()));
    }
    // One diagnostic write per sample. A large battle can have over a
    // thousand pieces fading together, each still on its own log line.
    if (!opacity_lines.empty()) UtilityFunctions::print(String::utf8(opacity_lines.c_str()));
    if (sample) std::erase_if(trace.fades, [&](const auto& row) { return row.second.last_submit != submit_serial_; });
}
void GodotRenderer::Impl::report_translation_batches() const {
    if (!translation_->census || (batch_serial_ > 5 && batch_serial_ % 600 != 0)) return;
    using Support = shader_material::BatchSupport;
    std::map<std::string, std::size_t> counts;
    counts["palette_upload_refusals"] = translation_->palette_refusals;
    for (const auto& [entity, instance] : instances_) {
        if (!instance.visible) continue;
        const auto found = translation_->surfaces.find(instance.asset_id);
        if (found == translation_->surfaces.end()) continue;
        const auto reason = [&]() {
            if (instance.batch_hidden) return "grouped";
            if (distance_fades_.contains(entity) || opacities_.contains(entity)) return "fade";
            switch (found->second.surface->program->batch) {
            case Support::pass: return "pass";
            case Support::preshader: {
                // A shared surface may last have been evaluated for a different instance.
                // Use the material actually selected on this instance for the pass split.
                const auto& program = *found->second.surface->program;
                const bool blended = found->second.uploaded_blend != instance.second_material.is_valid();
                const auto pass = blended ? program.blend_on_pass : program.material.pass;
                switch (pass) {
                case RenderPass::opaque: return "preshader_opaque";
                case RenderPass::alpha_tested: return "preshader_alpha_tested";
                case RenderPass::transparent: return "preshader_transparent";
                case RenderPass::post: return "preshader_post";
                }
                return "preshader_unknown";
            }
            case Support::palette: return "palette";
            case Support::one_row_column_matrix: return "one_row_column_matrix";
            case Support::unsupported: return "inputs";
            case Support::slots: return "slots";
            case Support::wind: return "wind";
            case Support::transform: break;
            }
            const auto resource = resources_.find(instance.asset_id);
            if (resource != resources_.end() && resource->second.census_palette_surfaces) return "palette";
            if (instance.object_transform.basis.determinant() <= 0) return "mirrored_or_singular";
            if (resource != resources_.end() && resource->second.rigid_bone >= 0 && instance.rigid_bone < 0
                && batch_reject(entity, instance) == BatchReject::posed) return "one_posed_bone";
            return batch_reject(entity, instance) == BatchReject::eligible ? "single" : "excluded";
        };
        ++counts[reason()];
    }
    auto message = std::string("EAWR translated batches submit=") + std::to_string(batch_serial_);
    for (const auto& [name, count] : counts) message += " " + name + "=" + std::to_string(count);
    UtilityFunctions::print(String::utf8(message.c_str()));
}
void GodotRenderer::Impl::update_translation(RenderingServer& rendering, const sim::EntityId entity,
    Instance& instance, const Resource& resource, const bool moved) {
    auto* const prepared_ptr = translation_->find_surface(instance.asset_id);
    if (prepared_ptr == nullptr) return;
    auto& prepared = *prepared_ptr;
    auto& surface = *prepared.surface;
    auto& work = translation_->work;
    if (instance.batch_hidden) ++work.grouped;
    const auto eligible = [&](const bool value) {
        if (instance.translated_groupable == value) return;
        instance.translated_groupable = value;
        batch_mark(entity);
    };
    auto& scene = translation_->scenes[prepared.scene == ShaderScene::world ? 0U : 1U];
    if (scene.submit != work_.submits) {
        if (const auto trial = std::exchange(translation_->trial_samples, {})) {
            const auto* target = owner_.get_viewport();
            if (target && *trial != static_cast<int>(target->get_msaa_3d()))
                UtilityFunctions::print("EAWR pipeline MSAA differs: prepared=", *trial,
                    " drawn=", static_cast<int>(target->get_msaa_3d()));
        }
        auto& inputs = scene.inputs;
        inputs.count = inputs.owned = 0U;
        current(inputs, translation_->camera, view_transform_, Transform3D(), translation_->sun_toward, true);
        inputs.add_shared(Engine::time, translation_->clock);
        add_lighting(inputs, *translation_, prepared.scene != ShaderScene::world);
        scene.remember();
        scene.submit = work_.submits;
        ++work.scene_updates;
    }
    if (!instance.translated_values) instance.translated_values = std::make_shared<TranslatedValues>();
    auto& saved = *instance.translated_values;
    const bool bone_changed = !(saved.bone == instance.bone_transform);
    const bool transform_changed = moved || bone_changed || !saved.transform_checked;
    // A piece without a skeleton is placed by object times bone, in MODEL_MATRIX and here (SAC-38). The effect's own world matrix is this
    // one times the place of the mesh in the rest pose, here and in the shader (SAC-36).
    const bool has_projection = scene.previous[static_cast<std::size_t>(Engine::projection)].size != 0U;
    Transform3D place;
    bool place_computed = false;
    bool direct = false;
    if (!transform_changed) {
        direct = saved.last_direct && has_projection;
        if (direct) ++work.model_surfaces;
        else if (prepared.plan->reads & motion) {
            ++work.cpu_surfaces;
            if (saved.last_mirrored) ++work.mirrored;
            if (saved.last_singular) ++work.singular;
        }
    } else {
        place = world_transform(instance);
        place_computed = true;
        const auto determinant = place.basis.determinant();
        const bool positive_finite = determinant > 0 && std::isfinite(determinant) && place.is_finite();
        saved.transform_checked = true;
        saved.last_direct = surface.program->derive_transform && positive_finite;
        saved.last_mirrored = determinant < 0;
        saved.last_singular = determinant == 0 || !std::isfinite(determinant);
        direct = saved.last_direct && has_projection;
        if (direct) ++work.model_surfaces;
        else if (prepared.plan->reads & motion) {
            ++work.cpu_surfaces;
            if (saved.last_mirrored) ++work.mirrored;
            if (saved.last_singular) ++work.singular;
        }
    }
    if (direct && translation_->camera_columns.shared()) {
        work.scene_camera_calls += translation_->camera_columns.publish(prepared.scene != ShaderScene::world, scene.revision,
            scene.inputs.values(), [&](const char* name, const auto& value) {
                rendering.global_shader_parameter_set(StringName(name),
                    Vector4(std::bit_cast<float>(value[0]), std::bit_cast<float>(value[1]),
                        std::bit_cast<float>(value[2]), std::bit_cast<float>(value[3])));
            });
    } else if (direct && prepared.published->camera_revision != scene.revision) {
        const auto dirty = scene.changes(prepared.published->camera_revision);
        const auto send = [&](const char* name, const Variant& value) {
            const StringName key(name);
            rendering.material_set_param(resource.material, key, value);
            ++work.scene_camera_calls;
            if (resource.second && resource.second->material.is_valid()) {
                rendering.material_set_param(resource.second->material, key, value);
                ++work.scene_camera_calls;
            }
        };
        if (!prepared.published->camera_revision) send("eawr_private_camera", true);
        // A light's depth draw still needs the main camera's constants for
        // translated clipping, alpha and UV calculations.
        for (const auto& item : scene.inputs.values()) {
            if (!(dependency(item.input) & dirty)) continue;
            const auto words = item.value.words;
            if (item.input == Engine::view || item.input == Engine::projection) {
                Matrix value{};
                for (std::size_t j = 0U; j < value.size(); ++j) value[j] = std::bit_cast<float>(words[j]);
                send(item.input == Engine::view ? "eawr_private_view" : "eawr_private_projection", godot_matrix(value));
            } else if (item.input == Engine::eye_position || item.input == Engine::sun_direction) {
                send(item.input == Engine::eye_position ? "eawr_private_eye" : "eawr_private_sun",
                    Vector4(std::bit_cast<float>(words[0]), std::bit_cast<float>(words[1]),
                        std::bit_cast<float>(words[2]), std::bit_cast<float>(words[3])));
            }
        }
        prepared.published->camera_revision = scene.revision;
    }
    const auto reads = direct ? prepared.plan->remaining : prepared.plan->reads;
    ObjectInputs events;
    if (reads & object) {
        if (!light_scales_.empty()) {
            if (const auto light = light_scales_.find(entity); light != light_scales_.end()) events.light = light->second;
        }
        if (!colorizations_.empty()) {
            if (const auto colour = colorizations_.find(entity); colour != colorizations_.end()) events.colour = colour->second;
        }
        events.opacity = instance.opacity;
        if (prepared.plant && wind_) events.bend = bend(*prepared.plant, instance.object_transform, wind_->wind, wind_->scene_time);
    }
    unsigned changed = scene.changes(saved.revision);
    if (moved || bone_changed) changed |= motion;
    if (events != saved.events) changed |= object;
    const bool switch_path = surface.program->derive_transform && (!saved.revision || saved.from_model != direct);
    if (switch_path) changed |= first_upload;
    // A material already published for this sample includes the clock and
    // cloud offsets. Keep each placement's own registers until an input to
    // one of them changes, even when the program also reads its transform.
    const bool published = prepared.published->revision == scene.revision;
    const auto needed = published ? reads & prepared.plan->instance_reads : reads;
    if (!(changed & needed) && !switch_path && saved.revision && prepared.published->revision) {
        if (published) saved.revision = scene.revision;
        ++work.cached;
        return;
    }
    const bool previously_valid = surface.instance.valid;
    // Identical instances of a time-driven effect share the preshader output.
    // There is one bounded slot per material, never a cache keyed by clock samples.
    const bool shared = !(reads & motion) && prepared.last->revision == scene.revision && events == prepared.last->events && surface.instance.valid;
    const auto evaluate = [&](const route::FogPair& fog) -> core::Result<void> {
        ++work.evaluations;
        if (!(reads & motion)) {
            prepared.last->revision = scene.revision;
            prepared.last->events = events;
            // The input spans refer to storage in this scene. Replace just the trailing object fields.
            auto& inputs = scene.inputs;
            inputs.count = scene.count;
            inputs.owned = scene.owned;
            add_object_values(inputs, events.light, events.opacity, events.bend);
            inputs.replace_shared(Engine::fog, fog);
            return surface.update(inputs.values(), events.colour);
        }
        prepared.last->revision = 0U;
        if (!place_computed) {
            place = world_transform(instance);
            place_computed = true;
        }
        Current inputs;
        current(inputs, translation_->camera, view_transform_, prepared.merged ? Transform3D() : place * prepared.mesh, translation_->sun_toward,
            surface.program->bone_inputs);
        inputs.add_shared(Engine::time, translation_->clock);
        add_lighting(inputs, *translation_, prepared.scene != ShaderScene::world);
        add_object_values(inputs, events.light, events.opacity, events.bend);
        inputs.replace_shared(Engine::fog, fog);
        return surface.update(inputs.values(), events.colour);
    };
    std::optional<core::Diagnostic> refused;
    const auto updated = shared ? core::Result<void>::success() : route::with_fog_pair(translation_->fog, prepared.last->usable_fog, evaluate, refused);
    if (refused && std::exchange(prepared.last->refused_fog, translation_->fog) != translation_->fog) diagnostics_.push(*refused);
    if (!updated) {
        eligible(false);
        saved.revision = 0U;
        if (previously_valid) diagnostics_.push(updated.error());
        instance.translation_failed = true;
        apply_visibility(rendering, instance, instance.visible);
        return;
    }
    instance.translation_failed = false;
    if (switch_path) {
        rendering.instance_geometry_set_shader_parameter(instance.rid, StringName("eawr_from_model"), direct);
        saved.from_model = direct;
        ++work.instance_calls;
    }
    if (changed & reads & motion) ++work.transform_updates;
    if (changed & object) ++work.object_updates;
    const RID second = surface.instance.blend_on != prepared.uploaded_blend && resource.second ? resource.second->material : RID();
    if (prepared.published->revision != scene.revision) {
        const auto dirty = scene.changes(prepared.published->revision);
        for (const auto& entry : prepared.plan->material) {
            if (!(entry.uniform->reads & dirty)) continue;
            const auto index = entry.uniform->binding;
            if (!prepared.published->values[index].replace(entry, surface.instance)) continue;
            const auto value = numeric_value(surface.instance.material.bindings[index].value);
            rendering.material_set_param(resource.material, prepared.plan->material_names[index], value);
            ++work.material_calls;
            if (resource.second && resource.second->material.is_valid()) {
                rendering.material_set_param(resource.second->material, prepared.plan->material_names[index], value);
                ++work.material_calls;
            }
            if (entry.uniform->computed) ++work.computed_updates;
        }
        prepared.published->revision = scene.revision;
    }
    // Keep the private RID current for an immediate return on fade, colour or pose changes.
    eligible(direct && prepared.scene == ShaderScene::world
        && surface.program->batch == shader_material::BatchSupport::transform && !surface.program->bone_inputs
        && !surface.instance.blend_on && !second.is_valid() && resource.census_palette_surfaces == 0);
    if (second != instance.second_material) {
        rendering.instance_geometry_set_material_override(instance.rid, second);
        instance.second_material = second;
    }
    for (const auto& entry : prepared.plan->instance) {
        if ((direct && entry.uniform->derived) || !(entry.uniform->reads & changed)) continue;
        const auto index = entry.uniform->binding;
        if (!saved.values[index].replace(entry, surface.instance)) continue;
        rendering.instance_geometry_set_shader_parameter(instance.rid, prepared.plan->instance_names[index],
            numeric_value(surface.instance.parameters[index].value));
        ++work.instance_calls;
        if (entry.uniform->computed) ++work.computed_updates;
    }
    saved.events = events;
    saved.bone = instance.bone_transform;
    saved.revision = scene.revision;
    apply_visibility(rendering, instance, instance.visible);
}
void GodotRenderer::Impl::follow_pose(const sim::EntityId entity, const Resource& resource) {
    if (resource.rigid_bone < 0) return;
    // A scene that submits every frame poses its objects first, and that submission writes the values.
    if (static_cast<std::uint64_t>(godot::Engine::get_singleton()->get_process_frames()) == translated_frame_ + 1U) return;
    const auto instance = instances_.find(entity);
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering || instance == instances_.end() || !batch_translated_asset(instance->second.asset_id)) return;
    // What counts is the bone in the values that were written last. A part that got a skeleton has none any more: its place is then
    // the object's (SAC-38).
    const auto& saved = instance->second.translated_values;
    if (saved && saved->bone == instance->second.bone_transform) return;
    if (const auto own = resources_.find(instance->second.asset_id); own != resources_.end())
        update_translation(*rendering, entity, instance->second, own->second);
}
void GodotRenderer::Impl::make_second_material(RenderingServer& rendering, const sim::AssetId asset, MaterialDescription description) {
    auto& resource = resources_.at(asset);
    if (resource.second) return;
    Resource made; // only its shader and material are used
    made.texture = resource.texture; made.binding_textures = resource.binding_textures;
    MaterialRefusal refusal;
    const auto uploaded = upload_material(rendering, description, made, refusal);
    auto second = std::make_shared<Resource::Second>();
    second->description = std::move(description);
    second->shader = made.shader; second->material = made.material; second->shared_shader = made.shared_shader;
    second->cutout = made.cutout;
    resource.second = std::move(second); // free_resource releases it with the asset, also after a refusal
    resource.acquire_pair_samplers();
    if (uploaded != MaterialUpload::success) {
        if (resource.second->material.is_valid()) rendering.free_rid(resource.second->material);
        resource.second->material = RID();
        diagnostics_.push({.code = std::string(diagnostic_codes::shader_compile_failed),
            .message = "the see-through material of a fading object could not be made; the object stays solid until it is hidden",
            .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
        return;
    }
    configure_second_material(rendering, resource);
    ++translation_->work.second_materials;
    prepare_second_material(rendering, asset, resource);
}
void GodotRenderer::Impl::prepare_second_material(RenderingServer& rendering, const sim::AssetId asset, const Resource& resource) {
    // A mesh whose loading is deferred (GM-05) comes here again when it is admitted.
    if (!resource.second || !resource.second->material.is_valid() || !resource.mesh.is_valid()) return;
    Preparing item{rendering.instance_create2(resource.mesh, scenario_), {}, asset, 4U};
    rendering.instance_set_visible(item.instance, false);
    // With a skeleton the engine draws other vertex data.
    if (resource.skinned && resource.bone_count != 0U && !skeleton_free_piece(asset, resource)) {
        item.skeleton = rendering.skeleton_create();
        rendering.skeleton_allocate_data(item.skeleton, static_cast<std::int32_t>(resource.bone_count), false);
        for (std::size_t bone = 0U; bone < resource.bone_count; ++bone)
            rendering.skeleton_bone_set_transform(item.skeleton, static_cast<std::int32_t>(bone), Transform3D());
        rendering.instance_attach_skeleton(item.instance, item.skeleton);
    }
    rendering.instance_geometry_set_material_override(item.instance, resource.second->material);
    preparing_.push_back(item);
    ++translation_->work.second_meshes;
}
void GodotRenderer::Impl::drop_prepared(RenderingServer& rendering, const std::optional<sim::AssetId> asset) {
    std::erase_if(preparing_, [&](const Preparing& item) {
        if (asset ? item.asset != *asset : item.submits != 0U) return false;
        rendering.free_rid(item.instance);
        if (item.skeleton.is_valid()) rendering.free_rid(item.skeleton);
        return true;
    });
}
void GodotRenderer::Impl::configure_second_material(RenderingServer& rendering, const Resource& resource) const {
    if (!resource.second || !resource.second->material.is_valid()) return;
    configure_material(rendering, resource.second->description, resource.second->material, resource.texture, resource.binding_textures);
    // It stays a solid part: before everything see-through, and among the solid parts our own shaders draw (SAC-33).
    if (resource.second->description.pass == RenderPass::transparent)
        rendering.material_set_render_priority(resource.second->material, render_pass_priority(RenderPass::opaque));
}
void GodotRenderer::Impl::service_second_materials(RenderingServer& rendering) {
    for (auto& item : preparing_) --item.submits;
    drop_prepared(rendering, {});
}
} // namespace eawr::presentation::godot_backend
