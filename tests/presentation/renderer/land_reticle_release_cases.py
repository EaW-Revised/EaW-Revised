"""Exercise the actual right-release dispatch up to the ordinary world-order path.

The fixture supplies the drawn hits, ray result, admission response and recording
sink. It uses the viewer's release block and the real host and part selectors.
"""

import os
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from native_cpp_fixture import compile_fixture, select_toolchain


HARNESS = r"""
#undef NDEBUG
#include "land_hardpoint_ui.hpp"
#include "eawr/presentation/ui/land_garrison_click.hpp"
#include <cassert>
#include <string>

namespace eawr::presentation::ui {
std::optional<std::size_t> mesh;
std::optional<std::size_t> pick_index(const PickRay&, std::span<const BattleUnit>, PickWork*) noexcept { return mesh; }
}

using namespace eawr;
using namespace eawr::presentation;
using namespace eawr::presentation::godot_backend;
using Ids = std::vector<sim::EntityId>;
struct Marker { sim::EntityId entity; unsigned hardpoint; sim::EntityId selection; };
struct Fixture {
    sim::tactical::LandSessionContent content;
    std::vector<ui::BattleUnit> units_;
    std::optional<Marker> marker = Marker{9, 0, 7};
    std::optional<sim::EntityId> icon;
    bool land = true;
    Ids selected{1};
    std::vector<ui::TacticalIntent> sent;
    int orders_ = 0, refused_ = 0, feedback = 0;
    std::optional<ui::WorldPick> ordinary;

    Fixture() {
        eawr::units::LandGarrisonData host;
        host.host = true;
        content.garrisons = {{10, host}, {20, host}};
        ui::BattleUnit carrier;
        carrier.own = true;
        carrier.entity = 7; carrier.type = 10; carrier.part_type = 20;
        carrier.part = 8; units_.push_back(carrier);
        carrier.part = 9; units_.push_back(carrier);
        carrier.entity = 11; carrier.part = 12; units_.push_back(carrier);
    }

    auto reticle_at(int) const { return marker; }
    auto icon_at(int) const { return icon; }
    auto mode() const { return ui::OrderMode::none; }
    const Ids& units() const { return selected; }
    bool land_terrain() const { return land; }
    auto land_garrison_click(const ui::BattleUnit& hit, ui::RightRelease gesture, ui::OrderMode mode,
                             ui::Modifiers modifiers, const Ids& roots) const {
        auto intent = ui::land_garrison_click(hit, gesture, mode, modifiers, roots, content);
        // Stand in for the feed's eligibility query. Root 2 cannot enter this host.
        if (intent && intent->verb == ui::TacticalVerb::land_garrison) std::erase(intent->units, 2);
        return intent;
    }
    Fixture* command_sink() { return this; }
    bool issue(const ui::TacticalIntent& intent) { sent.push_back(intent); return true; }
    int order_tick() const { return 1; }
    void note(const std::string&) {}
    void negative_feedback() { ++feedback; }

    void release(std::optional<std::size_t> underlying) {
        ui::mesh = underlying;
        const auto pick_ray = std::optional{ui::PickRay{}};
        const auto gesture = ui::RightRelease::click;
        const ui::Modifiers modifiers{};
        const int at = 0;
        auto *world_ui_ = this, *input = this;
        auto &selection_ = *this, &live = *this;
        __RELEASE__
        // Reaching here would let an unselected friendly host also order a move.
        auto& pick = ordinary.emplace();
        if (over) {
            pick.entity = over->entity;
            pick.hostile = over->hostile;
            pick.own = over->own;
        }
        __AIM__
    }
};

int main() {
    for (auto mesh : {std::optional<std::size_t>{}, std::optional<std::size_t>{0}, std::optional<std::size_t>{2}}) {
        Fixture board;
        board.selected = {1, 2};
        board.release(mesh);
        assert(!board.ordinary && board.orders_ == 1 && board.sent.size() == 1);
        const auto& order = board.sent.front();
        assert(order.verb == ui::TacticalVerb::land_garrison && order.target == 9 && order.units == Ids{1});
        assert(order.hardpoint == sim::tactical::attack_hull);

        Fixture unload;
        unload.selected = {7};
        unload.release(mesh);
        assert(!unload.ordinary && unload.orders_ == 1 && unload.sent.size() == 1);
        assert(unload.sent.front().verb == ui::TacticalVerb::land_unload && unload.sent.front().units == Ids{9});

        Fixture refused;
        refused.selected = {2};
        refused.release(mesh);
        assert(!refused.ordinary && refused.sent.empty() && refused.refused_ == 1 && refused.feedback == 1);
    }
    Fixture hull;
    hull.marker.reset();
    hull.release(1);
    assert(!hull.ordinary && hull.sent.size() == 1 && hull.sent.front().target == 9);
    Fixture icon;
    icon.marker.reset();
    icon.icon = 11;
    icon.release(1);
    assert(icon.sent.empty() && icon.ordinary && icon.ordinary->entity == 11);
    Fixture team;
    team.units_[1].part_type = 30;
    auto& company = team.content.companies.emplace_back();
    company.type = 10;
    company.company.team_garrison.host = true;
    team.icon = 11;
    team.release(2);
    assert(!team.ordinary && team.sent.size() == 1 && team.sent.front().target == 7);
    Fixture hostile;
    hostile.units_[1].own = false;
    hostile.units_[1].hostile = true;
    hostile.release(2);
    assert(hostile.sent.empty() && hostile.ordinary && hostile.ordinary->entity == 9 && hostile.ordinary->hardpoint == 0);
    Fixture neutral;
    neutral.units_[1].own = false;
    neutral.units_[1].neutral = true;
    neutral.release(2);
    assert(neutral.sent.empty() && neutral.ordinary && neutral.ordinary->hardpoint == sim::tactical::attack_hull);
    Fixture uncontrolled;
    uncontrolled.units_[1].controlled = false;
    uncontrolled.release(2);
    assert(uncontrolled.sent.empty() && uncontrolled.ordinary && uncontrolled.ordinary->entity == 7);
    Fixture space;
    space.land = false;
    space.release(2);
    assert(space.sent.empty() && space.ordinary && space.ordinary->entity == 7);
    Fixture stale;
    stale.units_.erase(stale.units_.begin() + 1);
    stale.release(1);
    assert(stale.sent.empty() && stale.ordinary && stale.ordinary->entity == sim::invalid_entity_id);
}
"""


CARD_HARNESS = r"""
#undef NDEBUG
#include "eawr/presentation/audio/command_cues.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include <cassert>
#include <string>

using namespace eawr;
using namespace eawr::presentation;
struct LiveSessionView {
    std::vector<ui::TacticalIntent> sent;
    bool view_only() const { return false; }
    LiveSessionView* command_sink() { return this; }
    bool issue(const ui::TacticalIntent& intent) { sent.push_back(intent); return true; }
    bool land_passenger_exit_open(sim::EntityId host, sim::EntityId occupant) const {
        return host == 9 && occupant == 1;
    }
};
struct BattleInput {
    struct Acknowledgement { audio::CommandCue cue{}; };
    std::vector<Acknowledgement> acknowledgements_;
    void note(const std::string&) {}
    void negative_feedback();
    bool release_occupant(sim::EntityId, sim::EntityId, LiveSessionView&);
};
__FEEDBACK__
__CARD__
int main() {
    BattleInput input;
    LiveSessionView live;
    assert(!input.release_occupant(9, 3, live));
    assert(live.sent.empty() && input.acknowledgements_.size() == 1);
    assert(input.acknowledgements_.front().cue == audio::CommandCue::negative);
    assert(input.release_occupant(9, 1, live));
    assert(live.sent.size() == 1 && input.acknowledgements_.size() == 1);
    const auto& order = live.sent.front();
    assert(order.verb == ui::TacticalVerb::land_unload && order.target == 1);
    assert(order.units == std::vector<sim::EntityId>{9});
}
"""


def passenger_card_source():
    def method(file, signature):
        source = (ROOT / "apps/viewer/src" / file).read_text(encoding="utf-8")
        begin = source.index(signature)
        return source[begin:source.index("\n}", begin) + 2]

    feedback = method("battle_input_commands.cpp", "void BattleInput::negative_feedback(")
    card = method("battle_input_cards.cpp", "bool BattleInput::release_occupant(")
    return CARD_HARNESS.replace("__FEEDBACK__", feedback).replace("__CARD__", card)


class LandReticleReleaseCases:
    def test_land_passenger_card_release(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest("requires a C++ compiler for the passenger card contract")
        with tempfile.TemporaryDirectory(prefix="land-passenger-card-") as directory:
            cpp = Path(directory) / "card.cpp"
            executable = Path(directory) / ("card.exe" if os.name == "nt" else "card")
            cpp.write_text(passenger_card_source(), encoding="utf-8")
            compile_fixture(toolchain, cpp, executable, include_dirs=(ROOT / "include",))
            ran = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_land_reticle_right_release(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest("requires a C++ compiler for the verbatim viewer release contract")
        viewer = ROOT / "apps/viewer/src"
        source = (viewer / "battle_input_commands.cpp").read_text(encoding="utf-8")
        method = source.index("void BattleInput::right_release(")
        begin = source.index("if (!pick_ray) return;", method)
        end = source.index("over = ui::right_click_target(", begin)
        aim = source.index("if (reticle && over != nullptr) aim_reticle(", end)
        selection = source.index("input->set_selection(", aim)
        with tempfile.TemporaryDirectory(prefix="land-reticle-release-") as directory:
            cpp = Path(directory) / "release.cpp"
            executable = Path(directory) / ("release.exe" if os.name == "nt" else "release")
            code = HARNESS.replace("__RELEASE__", source[begin:end]).replace("__AIM__", source[aim:selection])
            cpp.write_text(code, encoding="utf-8")
            compile_fixture(toolchain, cpp, executable, include_dirs=(ROOT / "include", viewer))
            ran = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
