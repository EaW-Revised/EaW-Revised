"""Execute production prewarm array setup against the CPU mesh-array contract."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / 'src/presentation/godot/renderer_materials.cpp'
sys.path.insert(0, str(ROOT / 'tools'))
from native_cpp_fixture import compile_fixture, select_toolchain


HARNESS = r'''
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <variant>
#include <vector>
struct Vector3 { float x, y, z; Vector3(float a, float b, float c): x(a), y(b), z(c) {} };
struct Vector2 { float x{}, y{}; };
struct Color { float r, g, b, a; Color(float w, float x, float y, float z): r(w), g(x), b(y), a(z) {} };
template<class T> struct Packed : std::vector<T> {
    using std::vector<T>::vector;
    T* ptrw() { return this->data(); }
};
using PackedVector3Array = Packed<Vector3>;
using PackedVector2Array = Packed<Vector2>;
using PackedColorArray = Packed<Color>;
using PackedFloat32Array = Packed<float>;
using PackedByteArray = Packed<std::uint8_t>;
using PackedInt32Array = Packed<std::int32_t>;
using Value = std::variant<std::monostate, PackedVector3Array, PackedVector2Array,
    PackedColorArray, PackedFloat32Array, PackedByteArray, PackedInt32Array>;
struct Array : std::vector<Value> {};
struct RID { unsigned id{}; bool is_valid() const { return id != 0; } };
template<class T> struct BitField {
    std::int64_t value;
    explicit BitField(std::int64_t bits): value(bits) {}
};
struct RenderingServer {
    enum ArrayType { ARRAY_VERTEX, ARRAY_NORMAL, ARRAY_TANGENT, ARRAY_COLOR,
        ARRAY_TEX_UV, ARRAY_TEX_UV2, ARRAY_CUSTOM0, ARRAY_CUSTOM1, ARRAY_CUSTOM2,
        ARRAY_CUSTOM3, ARRAY_BONES, ARRAY_WEIGHTS, ARRAY_INDEX, ARRAY_MAX };
    enum ArrayFormat { ARRAY_CUSTOM_RGB_FLOAT = 6, ARRAY_FORMAT_CUSTOM0_SHIFT = 13 };
    enum { PRIMITIVE_TRIANGLES = 3 };
    struct Upload { int mesh; bool accepted; bool floats; std::size_t elements; };
    std::vector<Upload> uploads;
    std::array<bool, 10> live{};
    unsigned invalid_frees{};
    // References established by production prewarm: child slot -> parent slot.
    // A referenced object must outlive its dependents, including a viewport's
    // scenario and camera and both mesh instances' materials through the meshes.
    void free_rid(RID rid) {
        const auto slot = rid.id - 1;
        if (!live[slot]) ++invalid_frees;
        for (const auto& edge : std::array<std::array<unsigned, 2>, 10>{{
            {1,0}, {2,1}, {7,1}, {6,2}, {5,3}, {6,3}, {8,3}, {5,4}, {8,7}, {8,9}}})
            if (edge[1] == slot && live[edge[0]]) ++invalid_frees;
        live[slot] = false;
    }
    // Independent boundary rule: Mesh ARRAY_CUSTOM0 is slot 6; RGB_FLOAT
    // requires three float elements per vertex, never an opaque byte array.
    static bool accepts(const Array& arrays, BitField<ArrayFormat> format) {
        if (arrays.size() != ARRAY_MAX) return false;
        const auto* vertices = std::get_if<PackedVector3Array>(&arrays[ARRAY_VERTEX]);
        const auto* custom = std::get_if<PackedFloat32Array>(&arrays[ARRAY_CUSTOM0]);
        const auto custom_format = (format.value >> ARRAY_FORMAT_CUSTOM0_SHIFT) & 7;
        if (!vertices || !custom || custom_format != ARRAY_CUSTOM_RGB_FLOAT
            || custom->size() != vertices->size() * 3) return false;
        const auto* bones = std::get_if<PackedInt32Array>(&arrays[ARRAY_BONES]);
        const auto* weights = std::get_if<PackedFloat32Array>(&arrays[ARRAY_WEIGHTS]);
        return (!bones && !weights) || (bones && weights
            && bones->size() == vertices->size() * 4 && weights->size() == vertices->size() * 4);
    }
    void mesh_add_surface_from_arrays(int mesh, int, const Array& arrays, int, int,
        BitField<ArrayFormat> format) {
        const bool floats = std::holds_alternative<PackedFloat32Array>(arrays[ARRAY_CUSTOM0]);
        const auto elements = std::visit([](const auto& value) -> std::size_t {
            if constexpr (requires { value.size(); }) return value.size();
            else return 0;
        }, arrays[ARRAY_CUSTOM0]);
        uploads.push_back({mesh, accepts(arrays, format), floats, elements});
    }
};
__PRODUCTION_BUILDERS__
__PRODUCTION_TEMPORARY__
int main() {
    RenderingServer server;
    auto* rendering = &server;
    const int mesh = 0, skinned_mesh = 1;
    // The entire setup and both upload calls below are extracted verbatim.
    __PRODUCTION__
    auto wrong_type = arrays;
    wrong_type[RenderingServer::ARRAY_CUSTOM0] = PackedByteArray(36);
    auto wrong_count = arrays;
    wrong_count[RenderingServer::ARRAY_CUSTOM0] = PackedFloat32Array(36);
    std::cout << std::boolalpha << "{\"uploads\":[";
    bool first = true;
    for (const auto& call : server.uploads) {
        std::cout << (first ? "" : ",") << "{\"mesh\":" << call.mesh
            << ",\"accepted\":" << call.accepted << ",\"floats\":" << call.floats
            << ",\"elements\":" << call.elements << "}";
        first = false;
    }
    unsigned cleanup_errors = 0, cleanup_leaks = 0;
    for (unsigned mask = 0; mask < 1024; ++mask) {
        RenderingServer cleanup;
        {
            Temporary owned{cleanup, {}};
            for (unsigned slot = 0; slot < 10; ++slot) if (mask & (1U << slot)) {
                cleanup.live[slot] = true;
                owned.rids[slot].id = slot + 1;
            }
        }
        cleanup_errors += cleanup.invalid_frees;
        for (const bool alive : cleanup.live) cleanup_leaks += alive ? 1U : 0U;
    }
    std::cout << "],\"wrong_type_accepted\":" << RenderingServer::accepts(wrong_type, format)
        << ",\"wrong_count_accepted\":" << RenderingServer::accepts(wrong_count, format)
        << ",\"allocation_subsets\":1024,\"cleanup_errors\":" << cleanup_errors
        << ",\"cleanup_leaks\":" << cleanup_leaks << "}";
}
'''


TRIAL = r'''
#include <array>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <set>
namespace godot {
struct RID { unsigned id{}; bool is_valid() const { return id != 0; } };
struct Vector3 { float x{}, y{}, z{}; };
struct AABB { Vector3 a, b; };
struct Transform3D { Vector3 origin; };
using StringName = std::string_view;
struct Viewport {
    enum MSAA { MSAA_DISABLED, MSAA_2X, MSAA_4X, MSAA_8X };
    enum { SCREEN_SPACE_AA_DISABLED, SCREEN_SPACE_AA_SMAA };
    int samples{2};
    unsigned get_instance_id() const { return 7; }
    const Viewport* get_texture() const { return this; }
    struct Size { float x{3840}, y{2160}; };
    Size get_size() const { return {}; }
    int get_msaa_3d() const { return samples; }
    int get_screen_space_aa() const { return 1; }
};
struct RenderingServer {
    enum { VIEWPORT_MSAA_DISABLED, VIEWPORT_SCREEN_SPACE_AA_DISABLED, MULTIMESH_TRANSFORM_3D,
           SHADOW_CASTING_SETTING_OFF, VIEWPORT_UPDATE_ALWAYS, VIEWPORT_RENDER_INFO_TYPE_VISIBLE,
           VIEWPORT_RENDER_INFO_TYPE_SHADOW, VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME };
    std::set<unsigned> live;
    unsigned next{}, fail{}, draws{}, transforms{};
    bool active{}, grouped{}, bones{}, casts{true}, visible{true}, shadow{true}, sun{};
    int msaa{}, aa{}, expected_samples{2};
    RID make() {
        if (++next == fail) return {};
        live.insert(next);
        return {next};
    }
    RID scenario_create() { return make(); }
    RID camera_create() { return make(); }
    RID viewport_create() { return make(); }
    RID multimesh_create() { return make(); }
    RID skeleton_create() { return make(); }
    RID instance_create2(RID base, RID) {
        if (base.id == 100) sun = true;
        else if (base.id != 101 && !live.contains(base.id)) std::abort();
        return make();
    }
    void camera_set_orthogonal(RID, float, float, float) {}
    void viewport_set_size(RID, int, int) {}
    void viewport_set_scenario(RID, RID) {}
    void viewport_attach_camera(RID, RID) {}
    void viewport_set_msaa_3d(RID, int n) { msaa = n; }
    void viewport_set_screen_space_aa(RID, int n) { aa = n; }
    void multimesh_allocate_data(RID, int n, int, bool, bool) { if (n != 2) std::abort(); }
    void multimesh_set_mesh(RID, RID mesh) { if (mesh.id != 101) std::abort(); }
    void multimesh_instance_set_transform(RID, int i, Transform3D) { transforms |= 1U << i; }
    void skeleton_allocate_data(RID, int, bool) {}
    void skeleton_bone_set_transform(RID, int, Transform3D) {}
    void instance_attach_skeleton(RID, RID) { bones = true; }
    void instance_geometry_set_material_override(RID, RID mat) { if (mat.id != 102) std::abort(); }
    void instance_geometry_set_shader_parameter(RID, StringName key, bool on) { grouped = on && key == "eawr_from_model"; }
    void instance_geometry_set_cast_shadows_setting(RID, int) { casts = false; }
    void instance_set_custom_aabb(RID, AABB) {}
    void viewport_set_update_mode(RID, int) {}
    void viewport_set_active(RID, bool value) { active = value; }
    void force_sync() {}
    void force_draw(bool, double) {
        if (!active || msaa != expected_samples || aa != 1 || !sun) std::abort();
        ++draws;
    }
    int viewport_get_render_info(RID, int type, int) const {
        if (!active || draws != 1) std::abort();
        return type == VIEWPORT_RENDER_INFO_TYPE_VISIBLE ? visible : shadow && casts;
    }
    void free_rid(RID rid) { if (!live.erase(rid.id)) std::abort(); }
};
}
__TRIAL__
#include <string>
#include <compare>
#include <cstdio>
using RenderPass = int;
struct Resource { unsigned census_rigid_surfaces{1}, census_palette_surfaces{}, description{}; };
namespace legacy {
bool clump_centres(unsigned) { return false; }
bool carries_custom0(unsigned) { return true; }
}
struct Trace {
    struct RID { unsigned get_id() const { return 52; } };
    __TRACE__
};
#include "__PROFILE__"
#include <algorithm>
#include <map>
#include <vector>
#include <utility>
using namespace eawr::presentation::godot_backend;
struct Settings {
    std::optional<RenderProfile> profile;
    RenderScene scene{RenderScene::space_battle};
    AaOverride override_aa{};
    float supersampling{1};
    struct { bool pending{}; std::uint64_t device_local_bytes{9ULL << 30}, budget_bytes{9ULL << 30}; } memory;
    std::vector<std::uint64_t> extra_viewports{11, 12}, loading_viewports{12};
    std::map<unsigned, AaViewportState> targets;
} settings;
[[maybe_unused]] Settings& render_state() { return settings; }
namespace render_profile_detail {
__MSAA__
[[maybe_unused]] RenderSettings settings_of(const godot::Viewport& target) {
    return settings.targets.at(target.get_instance_id()).decision.settings;
}
}
__PREDICT__
struct Battle {
    godot::Viewport viewport;
    Trace::VariantKey prepared{};
    void prepare_battle_pipelines(int, std::pair<int,int> (*predict)(godot::Viewport&)) {
        using namespace eawr::presentation::godot_backend::battle_trial;
        godot::RenderingServer server;
        auto aa = predict(viewport);
        server.expected_samples = aa.first;
        if (draw(server, viewport, Input{{101}, {102}, {100}, 0, true, true, true, aa.first, aa.second}).incomplete) std::abort();
        prepared = Trace::key({}, {}, 0, server.grouped, server.bones, server.shadow, server.casts, false, server.msaa);
    }
};
int main() {
    // At frame zero the budget result can be ready but still waiting for the
    // first process callback. Exercise the map's actual final loading step.
    Battle battle;
    struct { Battle* renderer; } state{&battle};
    struct { int enqueue{}; } context;
    battle.viewport.samples = 0;
    for (int chosen : {2, 0, 3, 1}) {
        [[maybe_unused]] auto refresh_render_viewport_sizes = [&] { battle.viewport.samples = chosen; };
        __MAP_PREPARATION__
        refresh_render_viewport_sizes(); // first battle frame
        const auto drawn = Trace::key({}, {}, 0, true, false, true, true, false, battle.viewport.get_msaa_3d());
        if (battle.prepared != drawn) {
            std::fprintf(stderr, "prepared%s drawn%s\n", battle.prepared.label().c_str(), drawn.label().c_str());
            return 6;
        }
    }
    settings.profile = RenderProfile::high;
    const auto request = render_settings(*settings.profile);
    for (const unsigned gib : {9U, 8U}) {
        settings.extra_viewports = {11,12};
        settings.loading_viewports = {12};
        const auto bytes = settings.memory.budget_bytes = std::uint64_t(gib) << 30;
        auto& live = settings.targets[battle.viewport.get_instance_id()];
        live = {};
        std::uint64_t frame{};
        auto refresh_render_viewport_sizes = [&] {
            const auto next = apply_render_state(live, request, live.decision.settings, 3840, 2160,
                settings.memory.device_local_bytes, ++frame, settings.extra_viewports.size()+1, bytes);
            battle.viewport.samples = render_profile_detail::msaa(next.settings.msaa_samples);
        };
        __MAP_PREPARATION__
        if (battle.viewport.samples != 2 || live.applied_frame != 1) return 8;
        settings.extra_viewports.pop_back();
        settings.loading_viewports.clear();
        refresh_render_viewport_sizes();
        if (live.recover != (gib == 9)) return 7;
        if (live.recover) refresh_render_viewport_sizes();
        if (live.decision.settings.msaa_samples != (gib == 9 ? 8U : 4U)) return 10; // never fewer than while loading
        if (battle.prepared.samples != battle.viewport.samples) {
            std::fprintf(stderr, "%u GiB loading planet: prepared=%d drawn=%d\n",
                gib, battle.prepared.samples, battle.viewport.samples);
            return 9;
        }
    }
    using namespace eawr::presentation::godot_backend::battle_trial;
    for (bool grouped : {false, true}) for (bool shadows : {false, true}) for (int bones : {0, 1}) {
        if (grouped && bones) continue;
        Input input{{101}, {102}, {100}, bones, grouped, true, shadows};
        godot::RenderingServer good;
        good.shadow = shadows;
        if (draw(good, {}, input).incomplete || good.draws != 1 || good.active || !good.live.empty()
            || good.grouped != grouped || good.transforms != (grouped ? 3U : 0U) || good.bones != bool(bones)) return 1;
        for (unsigned n = 1; n <= good.next; ++n) {
            godot::RenderingServer bad;
            bad.fail = n;
            if (!draw(bad, {}, input).incomplete || !bad.live.empty() || bad.draws) return 2;
        }
        godot::RenderingServer blank;
        blank.visible = false;
        if (!draw(blank, {}, input).incomplete) return 3;
        godot::RenderingServer missing;
        missing.shadow = false;
        if (!!draw(missing, {}, input).incomplete != shadows) return 4;
        input.casts = false;
        godot::RenderingServer transparent;
        if (draw(transparent, {}, input).incomplete || transparent.casts) return 5;
    }
}
'''


class PrewarmMeshLayoutContracts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = SOURCE.read_text(encoding='utf-8')
        method = source.split('GodotRenderer::begin_shader_prewarm(', 1)[1]
        production_temporary = 'struct Temporary final {' + source.split('struct Temporary final {', 1)[1].split(
            '\n};', 1)[0] + '\n};'
        if 'Array prewarm_mesh_arrays(' in source:
            builder_start = source.index('Array prewarm_mesh_arrays(')
            builder_end = source.index('core::Result<std::shared_ptr<const shader_activation::Artifact>>', builder_start)
            builders = source[builder_start:builder_end]
            start = method.index('    const auto format = prewarm_mesh_format();')
        else:
            # Retain the pre-extraction source as an executable regression
            # baseline: exactly the same setup and upload boundary is tested.
            builders = ''
            start = method.index('    Array arrays;')
        end = method.index('    if (rendering->mesh_get_surface_count', start)
        production = method[start:end]
        toolchain = select_toolchain()
        if toolchain is None:
            raise unittest.SkipTest('requires a C++ compiler on the validation host')
        with tempfile.TemporaryDirectory(prefix='eawr-prewarm-layout-') as temporary:
            directory = Path(temporary)
            cpp, executable = directory / 'layout.cpp', directory / 'layout.exe'
            cpp.write_text(HARNESS.replace('__PRODUCTION_BUILDERS__', builders)
                           .replace('__PRODUCTION_TEMPORARY__', production_temporary)
                           .replace('__PRODUCTION__', production), encoding='utf-8')
            compile_fixture(toolchain, cpp, executable)
            completed = subprocess.run([str(executable)], check=True, capture_output=True,
                                       text=True, timeout=10)
            cls.evidence = json.loads(completed.stdout)

    def test_rigid_and_skinned_prewarm_arrays_match_declared_custom_format(self):
        self.assertEqual([row['mesh'] for row in self.evidence['uploads']], [0, 1])
        for upload in self.evidence['uploads']:
            with self.subTest(mesh=upload['mesh']):
                self.assertTrue(upload['accepted'], 'CUSTOM0 requires three float elements per vertex')
                self.assertTrue(upload['floats'])
                self.assertEqual(upload['elements'], 9)

    def test_boundary_rejects_bytes_and_byte_count_used_as_float_count(self):
        self.assertFalse(self.evidence['wrong_type_accepted'])
        self.assertFalse(self.evidence['wrong_count_accepted'])

    def test_production_cleanup_keeps_dependencies_alive_for_all_allocation_subsets(self):
        self.assertEqual(self.evidence['allocation_subsets'], 1024)
        self.assertEqual(self.evidence['cleanup_errors'], 0)
        self.assertEqual(self.evidence['cleanup_leaks'], 0)

    def test_last_loaded_hull_releases_both_samplers_before_the_pool(self):
        # Use the actual eviction and permanent release sequences. The pool
        # rejects a final release while a live material still names the RID.
        upload = SOURCE.with_name("renderer_upload.cpp").read_text(encoding="utf-8")
        eviction = upload[upload.index("void GodotRenderer::Impl::evict_resource("):]
        eviction = eviction[eviction.index("resource.surface_count = 0;"):eviction.index("resource.gpu_items.clear();")]
        release = upload[upload.index("void GodotRenderer::Impl::free_resource("):]
        release = release[release.index("if (resource.mesh.is_valid())"):release.index("\n}")]
        start = upload.index("void GodotRenderer::Impl::release_pair_samplers(")
        methods = upload[start:upload.index("\n}", start)+2].replace("GodotRenderer::Impl::", "")
        header = SOURCE.with_name("renderer_internal.hpp").read_text(encoding="utf-8")
        start = header.index("void acquire_pair_samplers()")
        acquire = header[start:header.index("\n        }", start)+10]
        code = r"""
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>
#include <utility>
struct RID { int id{}; bool is_valid() const { return id!=0; } };
using StringName = std::string;
using Variant = RID;
namespace detail {
enum class GpuCategory { texture };
struct GpuItem { GpuCategory category{GpuCategory::texture}; };
struct Ledger { void remove(GpuItem) {} };
Ledger gpu_memory_ledger() { return {}; }
}
struct Resource {
    struct Second { RID material{2}, shader{}; bool shared_shader{true}; unsigned owners{2}, sampler_users{2}; };
    std::shared_ptr<Second> second{std::make_shared<Second>()};
    RID material{1}, shader{}, mesh{};
    bool shared_shader{true}, sampler_user{true};
    RID texture{3};
    __ACQUIRE__
    int surface_count{};
    std::vector<std::pair<std::string,RID>> binding_textures{{"diffuse",{3}}};
    std::vector<detail::GpuItem> gpu_items{{}};
};
struct RenderingServer {
    int leases{2};
    int bound[3]{0,3,3};
    void material_set_param(RID pass, StringName name, RID rid) {
        if (name!="diffuse") std::abort();
        bound[pass.id]=rid.id;
    }
    void free_rid(RID rid) { bound[rid.id]=0; }
};
void forget_shader_parameter_list(RID) {}
void release_texture(RenderingServer& server, detail::GpuItem) {
    if (!--server.leases && (server.bound[1] || server.bound[2])) {
        std::fprintf(stderr,"last texture freed with solid=%d fade=%d\n",server.bound[1],server.bound[2]);
        std::exit(1);
    }
}
struct Fixture {
__METHODS__
void evict(RenderingServer& rendering, Resource& resource) {
__EVICT__
    resource.gpu_items.clear();
    resource.binding_textures.clear();
    resource.texture = {};
}
void release(RenderingServer& rendering, Resource& resource) {
__RELEASE__
}
};
int main(int argc, char**) {
    RenderingServer server;
    Resource a, b=a;
    Fixture fixture;
    fixture.evict(server,a);
    if (server.leases!=1 || server.bound[1]!=3 || server.bound[2]!=3) return 2;
    if (argc==1) fixture.evict(server,b);
    else fixture.release(server,b);
    if (server.leases || server.bound[1] || server.bound[2]) return 3;
    if (a.second->sampler_users || a.sampler_user) return 4;
    // A failed read holds a partial set but never publishes it.
    a.gpu_items.emplace_back();
    server.leases = 1;
    fixture.evict(server,a);
    if (server.leases || a.second->sampler_users) return 5;
    // Re-admission owns one lease across the two passes.
    a.texture = {4};
    a.gpu_items.emplace_back();
    a.binding_textures.emplace_back("diffuse",a.texture);
    server.leases = 1;
    a.acquire_pair_samplers();
    server.bound[1] = server.bound[2] = 4;
    if (a.second->sampler_users != 1) return 6;
    if (argc==1) fixture.release(server,b);
    if (server.leases!=1 || server.bound[1]!=4 || server.bound[2]!=4) return 7;
    fixture.release(server,a);
    if (server.leases || a.second->owners || a.second->sampler_users) return 8;
}
"""
        with tempfile.TemporaryDirectory(prefix="eawr-two-leases-") as tmp:
            cpp, executable = Path(tmp) / "leases.cpp", Path(tmp) / "leases.exe"
            cpp.write_text(code.replace("__ACQUIRE__", acquire).replace("__METHODS__", methods).replace("__EVICT__", eviction)
                           .replace("__RELEASE__", release), encoding="utf-8")
            compile_fixture(select_toolchain(), cpp, executable)
            for args in ([], ["release"]):
                with self.subTest(args=args):
                    subprocess.run([str(executable), *args], check=True, timeout=10)

    def test_prop_publication_follows_the_sun_clouds_and_clock_independently(self):
        # Exercise the renderer's real revision, skip and publication paths.
        # Stand in for Godot and supply the numeric results of each evaluation.
        code = SOURCE.with_name("renderer_translation.cpp").read_text(encoding="utf-8")
        update = code[code.index("void GodotRenderer::Impl::update_translation("):]
        harness = r"""
#include "eawr/presentation/shader_material.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
using namespace eawr;
using namespace eawr::presentation;
using StringName = std::string;
using Engine = shader_bindings::EngineInput;
using Matrix = std::array<float, 16>;
__CURRENT__
__PLAN__
struct Counts { unsigned cached{}, material_calls{}, instance_calls{}, computed_updates{}; };
struct Material { bool is_valid() const { return true; } };
struct Draw {
    void material_set_param(Material, const StringName&, int) {}
    void instance_geometry_set_shader_parameter(int, const StringName&, int) {}
};
int numeric_value(const auto&) { return 0; }
int main() {
    constexpr unsigned count = 64;
    for (bool mixed : {false, true}) {
        shader_material::Program program;
        program.material.bindings.resize(2);
        program.instance_defaults.resize(1);
        auto& regs = program.vertex.uniforms;
        using shader_lowering::Scalar;
        regs.push_back({"time", {Scalar::floating,1}, 0, 0, false, first_upload | clock_value, true});
        regs.push_back({"cloud", {Scalar::floating,1}, 1, 1, false, first_upload | dependency(Engine::cloud_u)});
        const auto local = dependency(Engine::sun_object_direction) | (mixed ? clock_value : 0U);
        regs.push_back({"local", {Scalar::floating,1}, 2, 0, true, first_upload | local, true});
        RegisterPlan plan(program);
        struct Publication { std::uint64_t revision{}; Numeric values[2]; } publication;
        struct { RegisterPlan* plan; Publication* published; } prepared{&plan, &publication};
        struct { shader_material::Program* program; shader_material::Instance instance; } surface{&program, {}};
        surface.instance.material.bindings.resize(2);
        surface.instance.parameters.resize(1);
        struct Resource { Material material{}; Resource* second{}; } resource;
        struct Saved { std::uint64_t revision{}; Numeric values[1]; ObjectInputs events{}; int bone{}; bool from_model{}; };
        std::array<Saved, count> props{};
        SceneInputs scene;
        Counts work;
        Draw rendering;
        const auto visit = [&](unsigned i, unsigned sun, unsigned cloud, unsigned tick) {
            auto& saved = props[i];
            const struct { unsigned rid; int bone_transform{}; } instance{i};
            const auto reads = plan.reads;
            const bool moved = false, direct = false;
            const bool bone_changed = !(saved.bone == instance.bone_transform);
            ObjectInputs events;
            __SKIP__
            surface.instance.vertex.words = {tick, cloud, sun + i + (mixed ? tick : 0U)};
            __MATERIAL__
            __INSTANCE__
        };
        const auto frame = [&](unsigned sun, unsigned cloud, unsigned tick, unsigned shared, unsigned own, unsigned cached) {
            work = {};
            scene.inputs.count = 0;
            scene.inputs.add_shared(Engine::sun_direction, {&sun, 1});
            scene.inputs.add_shared(Engine::cloud_u, {&cloud, 1});
            scene.inputs.add_shared(Engine::time, {&tick, 1});
            scene.remember();
            for (unsigned i = 0; i < count; ++i) visit(i, sun, cloud, tick);
            std::cout << sun << ' ' << cloud << ' ' << tick << " sent " << work.material_calls << ' '
                      << work.instance_calls << " cached " << work.cached << '\n';
            return work.material_calls == shared && work.instance_calls == own && work.cached == cached
                && props.back().values[0].lanes[0] == sun + count - 1 + (mixed ? tick : 0U);
        };
        if (!frame(1,1,1,2,count,0)) return 1;
        if (!frame(1,1,2,1,mixed ? count : 0,mixed ? 0 : count-1)) return 2;
        if (!frame(2,1,2,0,count,0)) return 3;
        if (!frame(2,2,2,1,0,count-1)) return 4;
        if (!frame(2,2,2,0,0,count)) return 5;
    }
}
"""
        with tempfile.TemporaryDirectory(prefix="eawr-prop-clock-") as tmp:
            cpp, executable = Path(tmp) / "props.cpp", Path(tmp) / "props.exe"
            def section(source, first, last):
                start = source.index(first)
                return source[start:source.index(last, start)]

            cpp.write_text(harness
                .replace("__CURRENT__", section(code, "struct Current final", "Matrix matrix("))
                .replace("__PLAN__", section(code, "using enum shader_material::changes::Change", "} // namespace"))
                .replace("__SKIP__", section(update, "unsigned changed =", "const bool previously_valid"))
                .replace("__MATERIAL__", section(update, "if (prepared.published->revision !=", "// Keep the private RID"))
                .replace("__INSTANCE__", section(update, "for (const auto& entry : prepared.plan->instance)", "    apply_visibility")),
                encoding="utf-8")
            compile_fixture(select_toolchain(), cpp, executable, include_dirs=(ROOT / "include",))
            subprocess.run([executable], check=True)

    def test_equal_hulls_do_not_reuse_the_other_ships_colour_or_fade(self):
        # A, B and a second copy of A visit ONE evaluator in one frame.
        # B overwrites its output. A's old stamp must no longer qualify.
        code = SOURCE.with_name("renderer_translation.cpp").read_text(encoding="utf-8")
        inputs = code[code.index("struct ObjectInputs final"):code.index("struct SceneInputs final")]
        prepared = code[code.index("struct Prepared final"):code.index("    std::shared_ptr<const shader_activation::Generation> generation;")]
        update = code[code.index("void GodotRenderer::Impl::update_translation("):]
        check = update[update.index("const bool shared ="):update.index("const auto evaluate =")]
        stamp = update[update.index("if (!(reads & motion)) {"):update.index("// The input spans")]
        harness = r"""
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>
#include <iostream>
using Numeric = int;
using RegisterPlan = int;
using Plant = int;
using Transform3D = int;
enum class ShaderScene { world };
__INPUTS__
namespace route {
using FogPair = int;
struct Surface { struct {bool valid{true};} instance; ObjectInputs output; };
}
__PREPARED__
int main() {
    Prepared a;
    a.surface = std::make_shared<route::Surface>();
    Prepared b = a;
    const struct { unsigned revision; } scene{1};
    const auto visit = [&](Prepared& prepared, ObjectInputs events) {
        auto& surface = *prepared.surface;
        constexpr unsigned reads = 0, motion = 1;
        __CHECK__
        if (!shared) {
            __STAMP__
            }
            surface.output = events;
        }
        return surface.output == events;
    };
    ObjectInputs red, blue;
    red.colour = std::array{1.f, 0.f, 0.f};
    blue.colour = std::array{0.f, 0.f, 1.f};
    for (const bool fade : {false, true}) {
        if (fade) { blue = red; blue.opacity = .375f; }
        if (!visit(a, red) || !visit(b, blue) || !visit(a, red)) {
            std::cerr << "wrong " << (fade ? "opacity" : "colour") << " on hull A after B\n";
            return 1;
        }
    }
}
"""
        with tempfile.TemporaryDirectory(prefix="eawr-two-hulls-") as tmp:
            cpp, executable = Path(tmp) / "hulls.cpp", Path(tmp) / "hulls.exe"
            cpp.write_text(harness.replace("__INPUTS__", inputs).replace("__PREPARED__", prepared)
                           .replace("__CHECK__", check).replace("__STAMP__", stamp), encoding="utf-8")
            compile_fixture(select_toolchain(), cpp, executable)
            subprocess.run([str(executable)], check=True, timeout=10)

    def test_optional_battle_draws_real_layouts_and_checks_visible_and_shadow_work(self):
        trial = SOURCE.with_name('renderer_battle_trial.hpp').read_text(encoding='utf-8')
        body = trial[trial.index('namespace eawr::'):]
        with tempfile.TemporaryDirectory(prefix='eawr-trial-') as temporary:
            directory = Path(temporary)
            cpp, executable = directory / 'trial.cpp', directory / 'trial.exe'
            renderer = SOURCE.with_name("renderer_translation.cpp").read_text(encoding="utf-8")
            trace = renderer[renderer.index("struct VariantKey final"):renderer.index("struct Fade final")]
            ready = (ROOT / "apps/viewer/src/map_mode_ready.cpp").read_text(encoding="utf-8")
            start = ready.index('\n', ready.index('MenuTimeline::mark("attract_load_composition")'))
            prepare = ready[start:ready.index("return true;", start)]
            viewer = ROOT / "apps/viewer/src"
            viewport = (viewer / "render_profile_viewport.hpp").read_text(encoding="utf-8")
            msaa = viewport[viewport.index("[[nodiscard]] inline godot::Viewport::MSAA"):viewport.index("[[nodiscard]] inline godot::Viewport::Anisotropic")]
            pos = viewport.index("inline std::pair<int, int> battle_aa(")
            predict = viewport[pos:viewport.index("\n}", pos)+2]
            cpp.write_text(TRIAL.replace('__TRIAL__', body).replace('__TRACE__', trace)
                           .replace('__PROFILE__', (viewer / "render_profile.hpp").as_posix())
                           .replace('__MSAA__', msaa).replace('__PREDICT__', predict)
                           .replace('__MAP_PREPARATION__', prepare), encoding='utf-8')
            compile_fixture(select_toolchain(), cpp, executable)
            subprocess.run([str(executable)], check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
