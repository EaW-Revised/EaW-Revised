"""WLAN-19: a wreck keeps the side that owned its unit and induces the idle of troops that arrive after the death."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from native_cpp_fixture import compile_fixture, select_toolchain

VIEW = 'apps/viewer/src/live_session_presence.cpp'
POLICY = 'src/presentation/animation/land_presence.cpp'


def function(path, signature):
    source = (ROOT / path).read_text()
    start = source.index(signature)
    return source[start:source.index('\n}', source.index('{', start)) + 2]


def helpers(path):
    source = (ROOT / path).read_text()
    start = source.index('namespace {\n')
    return source[start:source.index('} // namespace\n', start) + len('} // namespace\n')]


HARNESS = r"""
#include "eawr/presentation/animation/land_presence.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eawr::core {
bool iequals(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}
}
namespace eawr::presentation::animation {
__POLICY__
}

namespace eawr::sim {
using EntityId = std::uint64_t;
namespace math {
struct Fixed {
    static constexpr std::int64_t scale = 65536;
    std::int64_t value{};
    static constexpr Fixed from_int(std::int64_t v) { return {v * scale}; }
    constexpr std::int64_t raw() const { return value; }
};
struct Vec3 { Fixed x, y, z; };
struct Mat3x4 { std::array<std::array<Fixed, 4>, 3> rows{}; };
}
namespace tactical {
using TypeId = std::uint32_t;
using PlayerId = std::uint32_t;
inline constexpr std::uint32_t logical_frames_per_second = 30;
enum class LandWalkState { stopped, moving };
struct DurabilityState { math::Fixed hull; };
struct TacticalInstance {
    EntityId entity_id{};
    TypeId type_id{};
    PlayerId owner{};
    math::Mat3x4 fixed_transform{};
    std::optional<DurabilityState> durability{};
    EntityId presentation_attack_target{};
    bool arrival_hidden() const noexcept { return false; }
};
struct SnapshotPlayer { PlayerId id{}; int team{}; };
struct TacticalSnapshot {
    std::vector<TacticalInstance> rows;
    std::vector<SnapshotPlayer> sides;
    std::span<const TacticalInstance> instances() const { return rows; }
    const TacticalSnapshot& relations() const { return *this; }
    bool allied(PlayerId owner, PlayerId target) const;
};
bool TacticalSnapshot::allied(PlayerId owner, PlayerId target) const {
    const auto team = [&](PlayerId id) {
        for (const auto& player : sides) if (player.id == id) return player.team;
        return -1;
    };
    return team(owner) == team(target);
}
}
}
namespace eawr::platform {
struct LiveLandMemberMotion {
    sim::EntityId entity{};
    sim::tactical::LandWalkState state{};
    sim::math::Fixed speed{};
    sim::EntityId squad_object{};
};
struct LiveLandMotion { std::uint64_t tick{}; std::vector<LiveLandMemberMotion> members; };
}
namespace eawr::skirmish {
std::map<std::string, sim::tactical::TypeId> type_ids;
sim::tactical::TypeId type_id(const std::string& name) { return type_ids.at(name); }
}

namespace eawr::presentation::godot_backend {
namespace tactical = sim::tactical;
__HELPERS__
struct UnitRow { std::string id; };
struct Tables { std::vector<UnitRow> units; };
struct DeathClone { std::size_t ship{}; std::string type; };
struct LivePose { sim::math::Vec3 position{}; };
struct ActiveClone {
    sim::EntityId unit{};
    std::uint64_t death_tick{};
    LivePose pose{};
    std::optional<tactical::PlayerId> owner;
};
struct LiveSessionView {
    const Tables* tables_{};
    std::map<std::string, animation::PresenceType> types;
    std::map<sim::EntityId, DeathClone> death_clones_;
    std::vector<ActiveClone> active_clones_, retiring_clones_;
    std::map<std::uint64_t, std::shared_ptr<const tactical::TacticalSnapshot>> history;
    std::shared_ptr<const tactical::TacticalSnapshot> ability_snapshot_;
    std::map<sim::EntityId, animation::PresenceMemory> land_presence_;
    std::map<sim::EntityId, std::size_t> land_presence_wanted_;
    std::set<sim::EntityId> land_presence_held_;
    std::map<sim::EntityId, std::size_t> land_presence_playing_;
    std::optional<std::uint64_t> land_presence_tick_;
    double land_presence_relaxation_{5.0};
    std::shared_ptr<const tactical::TacticalSnapshot> snapshot_at(std::uint64_t tick) const {
        const auto found = history.find(tick);
        return found == history.end() ? nullptr : found->second;
    }
    const animation::PresenceType* land_presence_type(const std::string& name) { return &types[name]; }
    const animation::PresenceType* land_presence_type(tactical::TypeId id) {
        for (const auto& [name, type] : skirmish::type_ids)
            if (type == id) return land_presence_type(name);
        return nullptr;
    }
    void bind_presence_owner(ActiveClone&) const;
    void advance_land_presence(const platform::LiveLandMotion&, const tactical::TacticalSnapshot*);
};
__VIEW__
}

using namespace eawr;
using namespace eawr::presentation;
using godot_backend::ActiveClone;
using sim::math::Fixed;
constexpr std::size_t celebrate = 40;
constexpr sim::EntityId walker = 10, near_trooper = 20, far_trooper = 21;

sim::tactical::TacticalInstance row(sim::EntityId id, const char* type, sim::tactical::PlayerId owner, double x) {
    sim::tactical::TacticalInstance unit;
    unit.entity_id = id;
    unit.type_id = skirmish::type_id(type);
    unit.owner = owner;
    unit.fixed_transform.rows[0][3] = Fixed{static_cast<std::int64_t>(x * Fixed::scale)};
    return unit;
}

struct Battle {
    godot_backend::Tables tables{{{"AT_AT_Walker"}, {"Rebel_Trooper"}}};
    godot_backend::LiveSessionView view;
    std::map<sim::EntityId, double> troopers;
    bool walker_alive = true;
    std::uint64_t tick = 0;
    Battle() {
        skirmish::type_ids = {{"AT_AT_Walker", 1}, {"Rebel_Trooper", 2}, {"Walker_Ordinary_Clone", 3},
                              {"AT_AT_Walker_Cable_Attack_Death_Clone", 4}};
        view.tables_ = &tables;
        view.types["AT_AT_Walker"] = {};
        view.types["Walker_Ordinary_Clone"] = {};
        view.types["AT_AT_Walker_Cable_Attack_Death_Clone"] = {true, 200.0, false, {}};
        view.types["Rebel_Trooper"] = {false, 0.0, true, {{celebrate, {"AT_AT_Walker_Cable_Attack_Death_Clone"}}}};
        // The clone prepared while the walker stands is not a presence; the killing blow chooses one that is.
        view.death_clones_[walker] = {0, "Walker_Ordinary_Clone"};
    }
    std::shared_ptr<const sim::tactical::TacticalSnapshot> snapshot() const {
        auto snapshot = std::make_shared<sim::tactical::TacticalSnapshot>();
        snapshot->sides = {{1, 0}, {2, 1}};
        if (walker_alive) snapshot->rows.push_back(row(walker, "AT_AT_Walker", 1, 0));
        for (const auto& [id, x] : troopers) snapshot->rows.push_back(row(id, "Rebel_Trooper", 2, x));
        return snapshot;
    }
    void step() {
        ++tick;
        const auto latest = snapshot();
        view.history[tick] = latest;
        platform::LiveLandMotion motion{tick, {}};
        for (const auto& [id, x] : troopers) motion.members.push_back({id, sim::tactical::LandWalkState::stopped, {}, 0});
        view.advance_land_presence(motion, latest.get());
        view.ability_snapshot_ = latest;
    }
    void kill_walker(bool history_kept) {
        walker_alive = false;
        ++tick;
        view.history[tick] = snapshot();
        if (!history_kept) view.history.erase(tick - 1);
        view.death_clones_[walker] = {0, "AT_AT_Walker_Cable_Attack_Death_Clone"};
        ActiveClone active{walker, tick, {}, std::nullopt};
        view.bind_presence_owner(active);
        view.active_clones_.push_back(active);
        view.ability_snapshot_ = view.history[tick];
    }
    bool celebrates(sim::EntityId id) const {
        const auto found = view.land_presence_wanted_.find(id);
        return found != view.land_presence_wanted_.end() && found->second == celebrate;
    }
};

int late_recipient(bool history_kept) {
    Battle battle;
    for (int i = 0; i < 40; ++i) battle.step();
    battle.kill_walker(history_kept);
    const auto& wreck = battle.view.active_clones_.front();
    if (wreck.owner != std::optional<sim::tactical::PlayerId>{1}) {
        std::puts("the wreck lost the side that owned the walker");
        return 1;
    }
    // Rebels arrive at an enemy wreck that nobody reacting saw fall.
    for (int i = 0; i < 20; ++i) battle.step();
    battle.troopers = {{near_trooper, 150}, {far_trooper, 300}};
    std::optional<std::uint64_t> first;
    for (int i = 0; i < 30 && !first; ++i) {
        battle.step();
        if (battle.celebrates(near_trooper)) first = battle.tick;
    }
    if (!first) {
        std::puts("rebels who arrive after the death do not celebrate at the enemy wreck");
        return 1;
    }
    assert(!battle.celebrates(far_trooper));
    // The wreck keeps the record alive while the troops stay in range; it lapses 150 ticks after the last service.
    for (int i = 0; i < 40; ++i) {
        battle.step();
        assert(battle.celebrates(near_trooper) && !battle.celebrates(far_trooper));
    }
    std::uint64_t last = 0;
    for (std::uint64_t t = battle.tick; t > battle.tick - 30; --t)
        if (presentation::animation::presence_service_due(t, std::numeric_limits<sim::EntityId>::max() - walker)) last = t;
    battle.troopers[near_trooper] = 500;
    while (battle.tick < last + 148) {
        battle.step();
        assert(battle.celebrates(near_trooper));
    }
    battle.step();
    assert(!battle.celebrates(near_trooper));
    // A retiring wreck still counts for its side; once it is gone its record stops choosing at once.
    battle.troopers[near_trooper] = 150;
    battle.view.retiring_clones_.push_back(battle.view.active_clones_.front());
    battle.view.active_clones_.clear();
    for (int i = 0; i < 30 && !battle.celebrates(near_trooper); ++i) battle.step();
    assert(battle.celebrates(near_trooper));
    battle.view.retiring_clones_.clear();
    battle.step();
    assert(!battle.celebrates(near_trooper) && battle.view.land_presence_.contains(near_trooper));
    return 0;
}

int main() {
    if (late_recipient(true)) return 1;
    // The snapshot before the death has left the history: the last snapshot the view drew still has the walker.
    if (late_recipient(false)) return 1;
    std::puts("late recipient ok");
    return 0;
}
"""


class LandPresenceOwner(unittest.TestCase):
    def test_wreck_owner_bound_at_death_late_recipient_and_expiry(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest('requires C++ compiler')
        policy = '\n'.join(function(POLICY, signature) for signature in (
            'std::optional<std::size_t> presence_clip_type(', 'std::int32_t presence_relaxation_ticks(',
            'bool presence_service_due(', 'bool presence_reaches(',
            'void PresenceMemory::react(', 'void PresenceMemory::service('))
        view = '\n'.join(function(VIEW, signature) for signature in (
            'void LiveSessionView::bind_presence_owner(', 'void LiveSessionView::advance_land_presence('))
        harness = (HARNESS.replace('__POLICY__', policy).replace('__HELPERS__', helpers(VIEW))
                   .replace('__VIEW__', view))
        with tempfile.TemporaryDirectory(prefix='eawr-presence-owner-') as temp:
            directory = Path(temp)
            cpp = directory / 'presence_owner.cpp'
            exe = directory / ('presence_owner.exe' if os.name == 'nt' else 'presence_owner')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe, (ROOT / 'include',))
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn('late recipient ok', run.stdout)


if __name__ == '__main__':
    unittest.main()
