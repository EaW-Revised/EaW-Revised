"""The godot.log "undrawn live unit" line skips what is drawn without a slot (legacy #13212), without Godot.

Compile the production note_slotless and the land prepare's scope line against stand-ins. A land object the map
draws (or a company container) prints no line; a unit with no model slot and no map copy still does.
"""
import os
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from native_cpp_fixture import compile_fixture, fixture_directory, select_toolchain  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent))
from viewer_mode_sources import source_text  # noqa: E402


def extract_function(source, signature):
    """Take an unindented function through its own closing brace."""
    start = source.index(signature)
    body = source.index('{', start)
    return source[start:source.index('\n}', body) + 2]


HARNESS = r'''
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace sim { using EntityId = std::uint64_t; }
namespace tactical { using TypeId = std::uint32_t; using PlayerId = std::uint32_t; }
namespace units { struct UnitType { std::string id; }; }
enum class UndrawnRow { no_slot, slot_growth_failed };

// The scope as the view holds it: what the land prepare built from the start and the tables.
struct UndrawnElsewhere {
    std::set<sim::EntityId> entities;
    std::set<tactical::TypeId> types;
    bool drawn(sim::EntityId entity, tactical::TypeId type) const { return entities.contains(entity) || types.contains(type); }
};

struct ArrivalSlots {
    std::set<std::pair<tactical::PlayerId, tactical::TypeId>> failed;
    std::string failure;
};

struct LiveSessionView {
    std::map<tactical::TypeId, const units::UnitType*> presentation_types_;
    std::map<tactical::TypeId, std::string> land_object_names_;
    ArrivalSlots arrival_slots_;
    UndrawnElsewhere undrawn_elsewhere_;
    std::vector<std::string> lines;
    void note_undrawn(const std::string& name, UndrawnRow, sim::EntityId, const std::string&) { lines.push_back(name); }
    void note_slotless(sim::EntityId entity, tactical::TypeId type, tactical::PlayerId owner);
};

__NOTE_SLOTLESS__

int main() {
    LiveSessionView view;
    view.land_object_names_ = {{1, "Prop_Crate"}, {2, "Prop_Statue"}};
    view.undrawn_elsewhere_.entities = {302};   // the map draws the crate on entity 302
    view.undrawn_elsewhere_.types = {7};        // a company container type
    view.note_slotless(302, 1, 0);
    if (!view.lines.empty()) return 1;          // map-drawn prop: silent
    view.note_slotless(500, 7, 1);
    if (!view.lines.empty()) return 2;          // company container: silent
    view.note_slotless(303, 2, 0);
    if (view.lines != std::vector<std::string>{"Prop_Statue"}) return 3;  // no slot, no map copy: logged
    view.note_slotless(600, 9, 1);
    if (view.lines.size() != 2 || view.lines.back() != "type 9") return 4;  // an unnamed real gap: logged by number
    return 0;
}
'''


class LiveUndrawnScope(unittest.TestCase):
    def test_note_slotless_skips_objects_drawn_without_a_slot(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        source = source_text('apps/viewer/src/live_session_fighters.cpp')
        text = HARNESS.replace('__NOTE_SLOTLESS__', extract_function(source, 'void LiveSessionView::note_slotless('))
        with fixture_directory('eawr-undrawn-scope-') as directory:
            cpp = directory / 'undrawn_scope.cpp'
            exe = directory / ('undrawn_scope' + ('.exe' if os.name == 'nt' else ''))
            cpp.write_text(text, encoding='utf-8')
            compile_fixture(toolchain, cpp, exe)
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_land_prepare_builds_the_scope_from_the_start_and_tables(self):
        land = source_text('apps/viewer/src/live_session_land.cpp')
        self.assertIn('undrawn_elsewhere_ = UndrawnElsewhere(*start_, *tables_);', land)


if __name__ == '__main__':
    unittest.main()
