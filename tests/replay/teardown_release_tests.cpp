// The tick's teardown phase (docs/simulation.md, `teardown`): the survivors' heap memory is freed in the fixed
// 64 index ranges instead of one serial pass. These checks count work, never time: every element is reset exactly
// once for 1, 2, 4 and 8 workers, the vectors keep their size and capacity, a small tick issues no phase, and the
// result does not depend on which thread ran a range.

#include "../support/check.hpp"
#include "../../src/sim/tactical/checkpoint_fields_internal.hpp"
#include "../../src/sim/tactical/session_release.hpp"
#include "../../src/sim/tactical/session_types.hpp"

#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace tactical = eawr::sim::tactical;
namespace sd = eawr::sim::tactical::session_detail;
using eawr::sim::PartitionExecutor;
using eawr::sim::tick_partition_count;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAIL: ");
}

// Counts the executor's named phases; forwards the work to the wrapped executor.
class RecordingExecutor final : public PartitionExecutor {
public:
    explicit RecordingExecutor(const PartitionExecutor& inner) : inner_(inner) {}
    [[nodiscard]] std::size_t worker_count() const noexcept override { return inner_.worker_count(); }
    [[nodiscard]] eawr::core::Result<void> execute(
        const std::size_t count, const std::function<void(std::size_t)>& partition) const override {
        return inner_.execute(count, partition);
    }
    [[nodiscard]] eawr::core::Result<void> execute_phase(
        const std::string_view phase, const std::size_t count, const std::function<void(std::size_t)>& partition) const override {
        const std::lock_guard lock(mutex_);
        phases_.emplace_back(std::string(phase), count);
        return inner_.execute_phase(phase, count, partition);
    }
    [[nodiscard]] std::vector<std::pair<std::string, std::size_t>> phases() const { return phases_; }

private:
    const PartitionExecutor& inner_;
    mutable std::mutex mutex_;
    mutable std::vector<std::pair<std::string, std::size_t>> phases_;
};

// An element that records each reset (a move assignment from a fresh element) and owns heap memory.
struct Counted {
    static inline std::atomic<std::size_t> resets{0};
    std::uint64_t value{};
    std::vector<std::uint64_t> heap;
    Counted() = default;
    Counted(const Counted&) = default;
    Counted(Counted&&) noexcept = default;
    Counted& operator=(const Counted&) = default;
    Counted& operator=(Counted&& other) noexcept {
        resets.fetch_add(1, std::memory_order_relaxed);
        value = other.value;
        heap = std::move(other.heap);
        return *this;
    }
};

std::vector<Counted> filled(const std::size_t count, const std::uint64_t salt) {
    std::vector<Counted> values(count);
    for (std::size_t index = 0; index < count; ++index) {
        values[index].value = salt + index + 1;
        values[index].heap.assign(1 + index % 5, salt);
    }
    return values;
}

bool all_reset(const std::vector<Counted>& values) {
    for (const auto& value : values) if (value.value != 0 || !value.heap.empty()) return false;
    return true;
}

void test_every_element_once(const PartitionExecutor& executor, const std::size_t workers) {
    const std::string label = " (" + std::to_string(workers) + " workers)";
    RecordingExecutor recording(executor);
    // Sizes that do not divide by 64, and one empty vector in the list.
    auto first = filled(1001, 10);
    auto second = filled(777, 20);
    std::vector<Counted> empty;
    const auto first_capacity = first.capacity();
    Counted::resets = 0;
    std::array<std::vector<Counted>*, 3> list{&first, &empty, &second};
    const auto released = sd::release_elements<Counted>(recording, "teardown",
        std::span<std::vector<Counted>* const>(list.data(), list.size()));
    expect(released == 1001 + 777, "the work count is the number of elements" + label);
    expect(Counted::resets.load() == 1001 + 777, "every element is reset exactly once" + label);
    expect(first.size() == 1001 && second.size() == 777 && empty.empty(), "sizes are kept" + label);
    expect(first.capacity() == first_capacity, "capacity is kept" + label);
    expect(all_reset(first) && all_reset(second), "every element is back to its default" + label);
    const auto phases = recording.phases();
    expect(phases.size() == 1 && phases[0].first == "teardown" && phases[0].second == tick_partition_count,
        "one 64-partition teardown phase" + label);
}

void test_small_tick_issues_no_phase() {
    const eawr::sim::InlineExecutor inline_executor;
    RecordingExecutor recording(inline_executor);
    auto values = filled(sd::release_parallel_cutoff - 1, 3);
    Counted::resets = 0;
    std::array<std::vector<Counted>*, 1> list{&values};
    const auto released = sd::release_elements<Counted>(recording, "teardown",
        std::span<std::vector<Counted>* const>(list.data(), list.size()));
    expect(released == 0 && Counted::resets.load() == 0, "below the cutoff nothing is reset");
    expect(recording.phases().empty(), "below the cutoff no phase is issued");
    expect(values[0].value == 4 && !values[0].heap.empty(), "below the cutoff the elements are untouched");
    auto at_cutoff = filled(sd::release_parallel_cutoff, 3);
    list[0] = &at_cutoff;
    expect(sd::release_elements<Counted>(recording, "teardown", std::span<std::vector<Counted>* const>(list.data(), 1))
            == sd::release_parallel_cutoff,
        "at the cutoff every element is reset");
}

// The real element type: a unit that owns heap memory in several components ends up default-constructed.
void test_live_units(const PartitionExecutor& executor, const std::size_t workers) {
    const std::string label = " (" + std::to_string(workers) + " workers)";
    std::vector<sd::LiveUnit> units(600);
    for (std::size_t index = 0; index < units.size(); ++index) {
        auto& unit = units[index];
        unit.state.entity_id = 2 * (index + 1);
        { tactical::CarriedObject object; object.entity_id = index + 1; unit.state.contained.push_back(object); }
        unit.combat.emplace();
        unit.waypoints.emplace();
        unit.waypoints->points.emplace_back();
        unit.position_history.emplace();
    }
    std::array<std::vector<sd::LiveUnit>*, 1> list{&units};
    const auto released = sd::release_elements<sd::LiveUnit>(executor, "teardown",
        std::span<std::vector<sd::LiveUnit>* const>(list.data(), 1));
    expect(released == 600, "all live units are reset" + label);
    bool clean = units.size() == 600;
    for (const auto& unit : units) {
        clean = clean && unit.state.entity_id == 0 && unit.state.contained.empty() && !unit.combat
            && !unit.waypoints && !unit.position_history;
    }
    expect(clean, "a reset live unit is default-constructed" + label);
}

// #5902: a unit gathered over an old copy keeps that copy's memory and none of its values.
void test_gather_over_an_old_copy() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
    for (std::uint64_t id = 1; id <= 2; ++id) {
        tactical::UnitState unit;
        unit.entity_id = id;
        unit.type_id = 1;
        unit.owner = 1;
        setup.units.push_back(unit);
    }
    auto created = tactical::TacticalSession::create(setup);
    expect(static_cast<bool>(created), "the gather fixture creates");
    if (!created) return;
    auto& state = tactical::checkpoint_detail::Access::state_for_testing(created.value());
    const auto full = state.handles.at(1), bare = state.handles.at(2);
    tactical::CombatState combat;
    combat.weapons.resize(6);
    combat.weapons[2].countdown = 17;
    tactical::DurabilityState health;
    health.hardpoints.resize(5);
    tactical::MotionState motion;
    motion.nodes.resize(4);
    tactical::AbilityState abilities;
    abilities.slots.resize(3);
    sd::Waypoints route;
    route.value.points.resize(2);
    state.registry.emplace_or_replace<sd::Combat>(full, combat);
    state.registry.emplace_or_replace<sd::Health>(full, health);
    state.registry.emplace_or_replace<sd::Motion>(full, motion);
    state.registry.emplace_or_replace<sd::Abilities>(full, abilities);
    state.registry.emplace_or_replace<sd::Waypoints>(full, route);
    state.registry.remove<sd::Combat, sd::Health, sd::Motion, sd::Abilities, sd::Waypoints>(bare);
    // Every member differs from a gathered unit's, the derived scratch members included.
    const auto dirty = [] {
        sd::LiveUnit unit;
        unit.state.entity_id = 99;
        unit.state.contained.resize(3);
        unit.durability.emplace().hardpoints.resize(9);
        unit.motion.emplace().nodes.resize(9);
        unit.speed = unit.roll = eawr::sim::math::Fixed::from_raw(5);
        unit.combat.emplace().weapons.resize(9);
        unit.combat->weapons.front().countdown = 3;
        unit.combat->attack_target = 7;
        unit.formation.emplace();
        unit.abilities.emplace().slots.resize(9);
        unit.approach.emplace();
        unit.ion_stun.emplace();
        unit.arrival_vulnerable_until = 4;
        unit.upgraded_durability.emplace();
        unit.placement_cache.emplace();
        unit.matrix_builds = unit.banked_matrix_builds = 2;
        unit.asteroid_contact = 1;
        unit.engines_recovered = true;
        unit.nebula.emplace();
        unit.cause_damage_mode = unit.take_damage_mode = eawr::sim::math::Fixed::from_raw(3);
        unit.in_tractor_beam = true;
        unit.corrupt.emplace();
        unit.waypoints.emplace().points.resize(9);
        unit.banked_placement_cache.emplace();
        unit.garrison_unit = unit.script_invulnerable = unit.hold_fire = unit.suspended_locomotor = true;
        unit.sighting.emplace();
        unit.position_history.emplace();
        unit.script_view.emplace();
        return unit;
    };
    const auto saved = [](const sd::LiveUnit& unit) {
        tactical::checkpoint_detail::Writer out;
        out(unit);
        return out.bytes;
    };
    const auto scratch_clear = [](const sd::LiveUnit& unit) {
        const sd::LiveUnit fresh;
        return !unit.placement_cache && !unit.banked_placement_cache && unit.matrix_builds == 0 && unit.banked_matrix_builds == 0
            && !unit.engines_recovered && !unit.in_tractor_beam && unit.cause_damage_mode == fresh.cause_damage_mode
            && unit.take_damage_mode == fresh.take_damage_mode;
    };
    for (const auto& [id, handle] : {std::pair{std::uint64_t{1}, full}, std::pair{std::uint64_t{2}, bare}}) {
        auto old = dirty();
        const auto* weapons = old.combat->weapons.data();
        const auto* hardpoints = old.durability->hardpoints.data();
        const auto* nodes = old.motion->nodes.data();
        const auto* slots = old.abilities->slots.data();
        const auto* points = old.waypoints->points.data();
        const auto fresh = state.live_at(id, handle);
        const auto refilled = state.live_at(id, handle, &old);
        expect(saved(refilled) == saved(fresh), "a unit gathered over an old copy equals a fresh one");
        expect(scratch_clear(refilled), "no derived scratch value of the old copy survives");
        expect(refilled.combat.has_value() == (id == 1), "a component the unit lacks stays absent");
        if (id == 1) {
            expect(refilled.combat->weapons.data() == weapons && refilled.durability->hardpoints.data() == hardpoints
                    && refilled.motion->nodes.data() == nodes && refilled.abilities->slots.data() == slots
                    && refilled.waypoints->points.data() == points,
                "the old copy's lists are reused");
        }
    }
}

} // namespace

int main() {
    test_gather_over_an_old_copy();
    test_small_tick_issues_no_phase();
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        test_every_element_once(pool, workers);
        test_live_units(pool, workers);
    }
    {
        eawr::sim::InlineExecutor inline_executor;
        test_every_element_once(inline_executor, 1);
        test_live_units(inline_executor, 1);
    }
    if (failures != 0) {
        std::cerr << failures << " teardown release check(s) failed\n";
        return 1;
    }
    std::cout << "teardown release contracts passed\n";
    return 0;
}
