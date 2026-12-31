"""The renderer adapter asks the render thread nothing it already knows (docs/performance/render-sync.md).

With a separate render thread each value-returning engine call makes the presentation thread wait. The adapter creates
every mesh surface itself and every shader it reflects gets its code once, so it counts surfaces and reads each
shader's uniform list once, and its text once for the fog stage contract. These checks count the calls against a stand-in server, without Godot.
"""

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from native_cpp_fixture import compile_fixture, select_toolchain

ADAPTER = ROOT / 'src/presentation/godot'

# The calls that remain, per file. They compare the adapter's bookkeeping with the engine's state (evidence reports and
# the one-time prewarm check) or are the single reader that keeps the answer.
ALLOWED = {
    'skeleton_get_bone_count': {'renderer_instances.cpp': 2},
    'skeleton_bone_get_transform': {'renderer_instances.cpp': 2},
    'mesh_get_surface_count': {'renderer_fog.cpp': 1, 'renderer_instances.cpp': 1, 'renderer_materials.cpp': 2},
    'get_shader_parameter_list': {'shader_parameter_list.hpp': 1},
    'shader_get_code': {'renderer_fog.cpp': 2, 'shader_parameter_list.hpp': 1},
    'global_shader_parameter_get_list': {},
    'get_video_adapter_name': {'renderer.cpp': 1},
    'get_video_adapter_vendor': {'renderer.cpp': 1},
    'get_video_adapter_api_version': {'renderer.cpp': 1},
}

STAND_INS = {
    'godot_cpp/variant/rid.hpp': r'''
#pragma once
#include <cstdint>
namespace godot {
struct RID {
    std::uint64_t id{};
    std::uint64_t get_id() const { return id; }
    bool is_valid() const { return id != 0; }
    bool operator==(const RID&) const = default;
};
}
''',
    'godot_cpp/variant/dictionary.hpp': r'''
#pragma once
namespace godot { struct Dictionary {}; }
''',
    'godot_cpp/variant/typed_array.hpp': r'''
#pragma once
#include <vector>
namespace godot {
template <class T> struct TypedArray {
    std::vector<T> values;
    bool is_empty() const { return values.empty(); }
};
}
''',
    'godot_cpp/classes/rendering_server.hpp': r'''
#pragma once
#include <map>
#include <string>
#include <vector>
#include "godot_cpp/variant/dictionary.hpp"
#include "godot_cpp/variant/rid.hpp"
#include "godot_cpp/variant/typed_array.hpp"
namespace godot {
struct RenderingServer {
    std::map<std::uint64_t, int> uniforms;   // shader RID -> reflected uniforms (0: the compiler refused it)
    std::map<std::uint64_t, std::string> texts;
    int list_reads{}, surface_queries{}, text_reads{};
    std::string shader_get_code(const RID& shader) { ++text_reads; return texts[shader.id]; }
    int names{}, vendors{}, versions{};
    static RenderingServer* get_singleton() { static RenderingServer adapter; return &adapter; }
    const char* get_current_rendering_method() { return "mobile"; }
    const char* get_video_adapter_vendor() { ++vendors; return "vendor"; }
    const char* get_video_adapter_name() { ++names; return "card"; }
    const char* get_video_adapter_api_version() { ++versions; return "api"; }
    std::vector<std::int32_t> material_surfaces;
    TypedArray<Dictionary> get_shader_parameter_list(const RID& shader) {
        ++list_reads;
        TypedArray<Dictionary> list;
        list.values.resize(static_cast<std::size_t>(uniforms[shader.id]));
        return list;
    }
    std::int32_t mesh_get_surface_count(const RID&) { ++surface_queries; return 3; }
    void mesh_surface_set_material(const RID&, std::int32_t surface, const RID&) { material_surfaces.push_back(surface); }
};
}
''',
}

HARNESS = r'''
#include "__CACHE_HEADER__"
#include "eawr/core/result.hpp"
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>

using godot::RID;
using godot::RenderingServer;
struct BackendInfo { std::string engine, rendering_method, adapter_vendor, adapter_name, driver_api; };
std::string utf8(const char* value) { return value; }

struct GodotRenderer {
    struct Impl {
        static BackendInfo read_backend_info();
        __DEVICE_MEMBER__
        struct Resource { RID mesh{7}; RID material{8}; std::int32_t surface_count{}; };
        void set_surface_material(RenderingServer& rendering, const Resource& resource, const RID& material) const;
    };
};

__DEVICE_READER__
__SET_SURFACE_MATERIAL__

// The registration of a fog material whose shader someone else owns: the renderer's own functions on a stand-in fog runtime.
namespace eawr::presentation::godot_backend::external {
using godot::RID;
using godot::RenderingServer;
namespace fog { using ConsumerId = std::uint64_t; }
namespace fog_diagnostic_codes { inline constexpr std::string_view unsupported_consumer = "unsupported"; }
core::Diagnostic diagnostic(const std::string_view code, std::string message) {
    core::Diagnostic result;
    result.code = std::string(code);
    result.message = std::move(message);
    return result;
}
struct Backend {
    fog::ConsumerId next{1};
    fog::ConsumerId register_material(const RID&) { return next++; }
    void forget_material(fog::ConsumerId) {}
};
struct Cache {
    bool refuses{};
    core::Result<void> add_consumer(fog::ConsumerId) {
        return refuses ? core::Result<void>::failure(diagnostic("cache", "not attached")) : core::Result<void>::success();
    }
    core::Result<void> remove_consumer(fog::ConsumerId) { return core::Result<void>::success(); }
};
struct Fog {
    std::unique_ptr<Backend> backend = std::make_unique<Backend>();
    std::unique_ptr<Cache> cache = std::make_unique<Cache>();
};
struct GodotRenderer {
    using ExternalFogHandle = std::uint64_t;
    struct Impl {
        struct ExternalFogConsumer { RID material; RID shader; fog::ConsumerId id{}; };
        struct Diagnostics { int count{}; void push(const core::Diagnostic&) { ++count; } } diagnostics_;
        std::optional<Fog> fog_;
        std::map<ExternalFogHandle, ExternalFogConsumer> external_fog_consumers_;
        ExternalFogHandle next_external_fog_handle_{1};

        core::Diagnostic make_diagnostic(const std::string_view code, std::string message) const {
            return diagnostic(code, std::move(message));
        }
        // The same two readers in the same order as the renderer's check.
        static std::optional<std::string> fog_uniform_problem(RenderingServer& rendering, const RID& shader) {
            if (shader_parameter_list(rendering, shader).is_empty()) return "has no uniforms";
            return fog_declaration_problem(rendering, shader, [](const std::string& text) {
                return text == "good" ? std::optional<std::string>{} : std::optional<std::string>{"refused: " + text};
            });
        }
        core::Result<ExternalFogHandle> register_external_fog_material(const RID& material, const RID& shader);
        void unregister_external_fog_material(ExternalFogHandle handle);
        std::optional<core::Diagnostic> attach_external_fog_consumer(ExternalFogConsumer& consumer);
        void detach_external_fog_consumer(ExternalFogConsumer& consumer);
    };
};
__EXTERNAL_FOG__
} // namespace eawr::presentation::godot_backend::external

int main() {
    using namespace eawr::presentation;
    using namespace eawr::presentation::godot_backend;
    int failed = 0;
    const auto check = [&](bool pass, const char* name) {
        if (!pass) { std::cerr << name << '\n'; ++failed; }
    };
    auto& adapter = *RenderingServer::get_singleton();
    for (int owner = 1; owner <= 2; ++owner) {
        GodotRenderer::Impl renderer;
        for (int frame = 0; frame < 162; ++frame) {
            check(renderer.backend_.adapter_name == "card" && renderer.backend_.adapter_vendor == "vendor"
                && renderer.backend_.driver_api == "api", "renderer retains the adapter identity");
        }
        check(adapter.names == owner && adapter.vendors == owner && adapter.versions == owner,
            "each renderer reads the adapter once");
    }
    RenderingServer server;
    server.uniforms = {{1, 4}, {2, 2}, {3, 0}};
    for (int pass = 0; pass < 3; ++pass)
        check(shader_parameter_list(server, RID{1}).values.size() == 4, "the kept list is the engine's list");
    check(server.list_reads == 1, "one engine read per shader");
    check(shader_parameter_list(server, RID{2}).values.size() == 2 && server.list_reads == 2, "each shader is read itself");
    check(shader_parameter_list(server, RID{3}).is_empty() && shader_parameter_list(server, RID{3}).is_empty()
        && server.list_reads == 4, "an empty list (compile refused) is asked again");
    forget_shader_parameter_list(RID{1});
    server.uniforms[1] = 5;
    check(shader_parameter_list(server, RID{1}).values.size() == 5 && server.list_reads == 5,
        "a forgotten shader is read again");

    // The fog stage contract reads the text of a shader once, however many consumers share it (#13250).
    server.texts = {{11, "good"}, {12, "good"}, {13, "bad"}};
    const auto problem = [&](const std::uint64_t id) {
        return fog_declaration_problem(server, RID{id}, [](const std::string& text) {
            return text == "good" ? std::optional<std::string>{} : std::optional<std::string>{"refused: " + text};
        });
    };
    for (int consumer = 0; consumer < 5; ++consumer) check(!problem(11), "an accepted text stays accepted");
    check(server.text_reads == 1, "one text read per accepted shader");
    check(!problem(12) && server.text_reads == 2, "each shader's text is read itself");
    check(problem(13) == "refused: bad" && problem(13) == "refused: bad" && server.text_reads == 4,
        "a refused text is read and refused again, with the same message");
    server.texts[13] = "good";
    check(!problem(13) && !problem(13) && server.text_reads == 5, "a refusal does not outlive its text");
    server.texts[11] = "changed";
    forget_shader_parameter_list(RID{11}); // freed and made again under the same id, or its code set anew by its owner
    check(problem(11) == "refused: changed" && server.text_reads == 6, "no old answer for a forgotten shader");
    check(!problem(12) && server.text_reads == 6, "forgetting one shader keeps the others");

    // Nothing stays about a shader that someone else owns, whichever way its registration ends.
    {
        auto& kept = detail::shader_parameter_list_cache();
        const auto nothing = [&](const std::uint64_t id) { return !kept.lists.contains(id) && !kept.fog_declarations.contains(id); };
        external::GodotRenderer::Impl renderer;
        renderer.fog_.emplace();
        adapter.uniforms = {{21, 5}, {22, 5}, {23, 5}, {24, 0}, {25, 5}};
        adapter.texts = {{21, "good"}, {22, "bad"}, {23, "good"}, {24, "good"}, {25, "good"}};
        const auto first = renderer.register_external_fog_material(RID{31}, RID{21});
        check(first.has_value() && nothing(21), "nothing stays after a registration");
        check(adapter.text_reads == 1 && adapter.list_reads == 1, "a registration reads the shader once");
        const auto duplicate = renderer.register_external_fog_material(RID{31}, RID{23});
        check(!duplicate && duplicate.error().message == "external fog material RID is already registered" && nothing(23),
            "nothing stays after a refused duplicate material");
        renderer.unregister_external_fog_material(first.value());
        check(renderer.external_fog_consumers_.empty() && nothing(21), "nothing stays after an unregistration");
        const int texts = adapter.text_reads, lists = adapter.list_reads;
        check(renderer.register_external_fog_material(RID{31}, RID{21}).has_value() && adapter.text_reads == texts + 1
            && adapter.list_reads == lists + 1 && nothing(21), "a second registration of the same id reads the shader again");
        adapter.texts[21] = "changed";
        const auto changed = renderer.register_external_fog_material(RID{32}, RID{21});
        check(!changed && changed.error().message == "external fog material refused: changed" && nothing(21),
            "a text set anew by its owner is refused for what it says now");
        const auto refused = renderer.register_external_fog_material(RID{33}, RID{22});
        check(!refused && refused.error().message == "external fog material refused: bad" && nothing(22),
            "nothing stays after a refused text");
        check(!renderer.register_external_fog_material(RID{34}, RID{24}) && nothing(24), "nothing stays after a refused compile");
        renderer.fog_->cache->refuses = true;
        const auto unattached = renderer.register_external_fog_material(RID{35}, RID{25});
        check(!unattached && unattached.error().message == "not attached" && renderer.diagnostics_.count == 1
            && renderer.external_fog_consumers_.size() == 1 && nothing(25), "nothing stays after a failed attachment");
        check(kept.fog_declarations.contains(12) && !problem(12) && server.text_reads == 6,
            "the renderer's own shaders are still read once");
    }

    // Surfaces as upload_mesh numbers them: one without a vertex or an index stream takes no index.
    struct Stream { bool vertices_empty, indices_empty; };
    GodotRenderer::Impl::Resource target;
    for (const Stream& stream : {Stream{false, false}, Stream{true, false}, Stream{false, false}, Stream{false, true},
                                 Stream{false, false}}) {
        struct Part { bool is_empty; bool empty() const { return is_empty; } };
        const struct { Part vertices, indices; } submesh{{stream.vertices_empty}, {stream.indices_empty}};
        RenderingServer& rendering = server;
__ADD_SURFACE__
    }
    check(target.surface_count == 3 && server.material_surfaces == std::vector<std::int32_t>{0, 1, 2},
        "every accepted surface gets the next index");
    server.material_surfaces.clear();
    GodotRenderer::Impl{}.set_surface_material(server, target, RID{9});
    check(server.material_surfaces == std::vector<std::int32_t>{0, 1, 2}, "the material swap reaches every surface");
    check(server.surface_queries == 0, "no surface-count query in upload numbering or the material swap");
    return failed;
}
'''


def source(name: str) -> str:
    return (ADAPTER / name).read_text(encoding='utf-8').replace('\r\n', '\n')


def block(text: str, opening: str, closing: str) -> str:
    start = text.index(opening)
    return text[start:text.index(closing, start) + len(closing)]


def stand_in_program(directory: Path) -> Path:
    """The program of the counting test, with the adapter's own functions in it, and the stand-in headers beside it."""
    renderer, fog = source('renderer.cpp'), source('renderer_fog.cpp')
    parts = {
        '__CACHE_HEADER__': (ADAPTER / 'shader_parameter_list.hpp').as_posix(),
        '__DEVICE_READER__': block(renderer, 'BackendInfo GodotRenderer::Impl::read_backend_info()', '\n}\n'),
        '__DEVICE_MEMBER__': block(source('renderer_internal.hpp'), 'const BackendInfo backend_', ';'),
        '__SET_SURFACE_MATERIAL__': block(fog, 'void GodotRenderer::Impl::set_surface_material(', '\n}\n'),
        '__ADD_SURFACE__': block(source('renderer_mesh_upload.cpp'),
                                 '            if (!submesh.vertices.empty() && !submesh.indices.empty()) {', '\n            }\n'),
        '__EXTERNAL_FOG__': '\n'.join(block(fog, opening, '\n}\n') for opening in (
            '[[nodiscard]] core::Result<GodotRenderer::ExternalFogHandle> GodotRenderer::Impl::register_external_fog_material(',
            'void GodotRenderer::Impl::unregister_external_fog_material(',
            '[[nodiscard]] std::optional<core::Diagnostic> GodotRenderer::Impl::attach_external_fog_consumer(',
            'void GodotRenderer::Impl::detach_external_fog_consumer(')),
    }
    for name, text in STAND_INS.items():
        (directory / name).parent.mkdir(parents=True, exist_ok=True)
        (directory / name).write_text(text, encoding='utf-8')
    text = HARNESS
    for mark, part in parts.items():
        text = text.replace(mark, part)
    program = directory / 'render_sync.cpp'
    program.write_text(text, encoding='utf-8')
    return program


class RenderSyncQueries(unittest.TestCase):
    def test_no_query_outside_the_listed_sites(self):
        for call, allowed in ALLOWED.items():
            found = {}
            for path in sorted(ADAPTER.rglob('*')):
                if path.suffix not in ('.cpp', '.hpp'):
                    continue
                code = re.sub(r'//[^\n]*', '', path.read_text(encoding='utf-8'))
                # A member call only: `forget_shader_parameter_list(` ends in the same letters and is not one.
                count = len(re.findall(r'(?:\.|->)' + call + r'\s*\(', code))
                if count:
                    found[path.name] = count
            self.assertEqual(found, allowed, f'{call}: a call waits for the render thread; keep the fact instead')

    def test_a_shader_owned_elsewhere_is_read_inside_the_scope_that_keeps_nothing(self):
        body = block(source('renderer_fog.cpp'), 'GodotRenderer::Impl::register_external_fog_material(', '\n}\n')
        # At the function's own level, so that every later return leaves it.
        scope = body.index('\n    const ForeignShaderRead reading(shader);\n')
        self.assertLess(scope, body.index('fog_uniform_problem(*rendering, shader)'))
        self.assertEqual(source('renderer_fog.cpp').count('ForeignShaderRead'), 1)

    def test_a_freed_particle_shader_leaves_the_list_cache(self):
        # Particle shaders are freed and made again all battle long; a kept list per dead shader would only grow (#10110).
        text = source('particle_adapter.cpp')
        for opening, closing, shader in (('std::optional<RID> acquire_shader(', '\n    }\n', 'shader'),
                                         ('void release_shader(', '\n    }\n', 'found->second.rid')):
            body = block(text, opening, closing)
            free = f'free_rid(rendering, {shader});'
            self.assertEqual(body.count(free), 1, opening)
            self.assertLess(body.index(f'forget_shader_parameter_list({shader});'), body.index(free), opening)

    def test_every_freed_model_shader_leaves_the_list_cache(self):
        # The model shaders whose parameter lists the renderer reads: the line before each free drops the list (#10110).
        frees = {'renderer.cpp': ('shader', 1), 'renderer_fog.cpp': ('consumer.shader', 3),
                 'renderer_materials.cpp': ('resource.shader', 1), 'renderer_upload.cpp': ('resource.shader', 1)}
        for name, (shader, count) in frees.items():
            lines = source(name).splitlines()
            found = [index for index, line in enumerate(lines)
                     if re.search(r'free_rid\((?:\*rendering, )?' + re.escape(shader) + r'[,)]', line)]
            self.assertEqual(len(found), count, name)
            for index in found:
                self.assertEqual(lines[index - 1].strip(), f'forget_shader_parameter_list({shader});', name)

    def test_counts_against_a_stand_in_server(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        renderer = source('renderer.cpp')
        self.assertEqual(renderer.count('read_backend_info('), 1)
        self.assertIn('const BackendInfo& info = backend_;', renderer)
        self.assertIn('GodotRenderer::backend_info() const { return impl_->backend_; }', renderer)
        with tempfile.TemporaryDirectory(prefix='eawr-render-sync-') as temp:
            directory = Path(temp)
            program = stand_in_program(directory)
            executable = directory / ('render_sync.exe' if os.name == 'nt' else 'render_sync')
            compile_fixture(toolchain, program, executable, (directory, ROOT / 'include'))
            ran = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == '__main__':
    unittest.main()
