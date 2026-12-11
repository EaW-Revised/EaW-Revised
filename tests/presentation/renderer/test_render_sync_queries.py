"""The renderer adapter asks the render thread nothing it already knows (docs/performance/render-sync.md).

With a separate render thread each value-returning engine call makes the presentation thread wait. The adapter creates
every mesh surface itself and every shader it reflects gets its code once, so it counts surfaces and reads each
shader's uniform list once. These checks count the calls against a stand-in server, without Godot.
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
    'mesh_get_surface_count': {'renderer_fog.cpp': 1, 'renderer_instances.cpp': 1, 'renderer_materials.cpp': 2},
    'get_shader_parameter_list': {'shader_parameter_list.hpp': 1},
    'global_shader_parameter_get_list': {},
}

STAND_INS = {
    'godot_cpp/variant/rid.hpp': r'''
#pragma once
#include <cstdint>
namespace godot {
struct RID {
    std::uint64_t id{};
    std::uint64_t get_id() const { return id; }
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
#include <vector>
#include "godot_cpp/variant/dictionary.hpp"
#include "godot_cpp/variant/rid.hpp"
#include "godot_cpp/variant/typed_array.hpp"
namespace godot {
struct RenderingServer {
    std::map<std::uint64_t, int> uniforms;   // shader RID -> reflected uniforms (0: the compiler refused it)
    int list_reads{}, surface_queries{};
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
#include <iostream>

using godot::RID;
using godot::RenderingServer;

struct GodotRenderer {
    struct Impl {
        struct Resource { RID mesh{7}; RID material{8}; std::int32_t surface_count{}; };
        void set_surface_material(RenderingServer& rendering, const Resource& resource, const RID& material) const;
    };
};

__SET_SURFACE_MATERIAL__

int main() {
    using namespace eawr::presentation;
    using namespace eawr::presentation::godot_backend;
    int failed = 0;
    const auto check = [&](bool pass, const char* name) {
        if (!pass) { std::cerr << name << '\n'; ++failed; }
    };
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

    def test_counts_against_a_stand_in_server(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        swap = block(source('renderer_fog.cpp'), 'void GodotRenderer::Impl::set_surface_material(', '\n}\n')
        numbering = block(source('renderer_mesh_upload.cpp'),
                          '            if (!submesh.vertices.empty() && !submesh.indices.empty()) {', '\n            }\n')
        with tempfile.TemporaryDirectory(prefix='eawr-render-sync-') as temp:
            directory = Path(temp)
            for name, text in STAND_INS.items():
                (directory / name).parent.mkdir(parents=True, exist_ok=True)
                (directory / name).write_text(text, encoding='utf-8')
            program = directory / 'render_sync.cpp'
            executable = directory / ('render_sync.exe' if os.name == 'nt' else 'render_sync')
            program.write_text(HARNESS.replace('__CACHE_HEADER__', (ADAPTER / 'shader_parameter_list.hpp').as_posix())
                               .replace('__SET_SURFACE_MATERIAL__', swap).replace('__ADD_SURFACE__', numbering),
                               encoding='utf-8')
            compile_fixture(toolchain, program, executable, (directory, ROOT / 'include'))
            ran = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == '__main__':
    unittest.main()
