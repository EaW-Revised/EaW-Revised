#include "combat_support.hpp"
#include "../../apps/sim_headless/json.hpp"
#include "../../src/sim/tactical/combat_algorithms.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace combat_test_support {

using sim_headless::Json;

// FC-06: a unit's first scan is due 30 + 0..15 frames after its creation, so an opening unit has scanned by tick 46.
inline constexpr int first_scan_done = 46;


// Objects merge key by key; anything else replaces (the fixture's default_resolution).
[[nodiscard]] Json overlay(const Json& base, const Json& top) {
    if (base.kind != Json::Kind::object || top.kind != Json::Kind::object) return top;
    Json result = base;
    for (std::size_t index = 0; index < top.keys.size(); ++index) {
        bool merged = false;
        for (std::size_t mine = 0; mine < result.keys.size(); ++mine) {
            if (result.keys[mine] == top.keys[index]) {
                result.items[mine] = overlay(result.items[mine], top.items[index]);
                merged = true;
            }
        }
        if (!merged) {
            result.keys.push_back(top.keys[index]);
            result.items.push_back(top.items[index]);
        }
    }
    return result;
}

[[nodiscard]] bool flag(const Json& json, const std::string_view key) {
    const auto* value = json.get(key);
    return value != nullptr && value->kind == Json::Kind::boolean && value->flag;
}

[[nodiscard]] std::string text(const Json& json, const std::string_view key) {
    const auto* value = json.get(key);
    return value != nullptr && value->text() != nullptr ? *value->text() : std::string();
}

[[nodiscard]] std::optional<Fixed> number(const Json* json) {
    if (json == nullptr || json->digits() == nullptr) return std::nullopt;
    auto value = Fixed::from_decimal(*json->digits());
    return value ? std::optional(value.value()) : std::nullopt;
}

[[nodiscard]] Fixed number(const Json& json, const std::string_view key) { return number(json.get(key)).value_or(Fixed{}); }

[[nodiscard]] math::Vec3 vector(const Json* json) {
    if (json == nullptr || json->array() == nullptr || json->array()->size() != 3) return {};
    const auto& items = *json->array();
    return {number(&items[0]).value_or(Fixed{}), number(&items[1]).value_or(Fixed{}), number(&items[2]).value_or(Fixed{})};
}

class FixtureWorld final : public tactical::OpportunityWorld {
public:
    FixtureWorld(const Json& resolved, const Json& state, std::map<std::string, eawr::sim::EntityId>& ids)
        : ids_(ids) {
        const auto& weapon = *resolved.get("weapon");
        range_ = number(weapon, "range");
        turret_ = flag(weapon, "is_turret");
        shooter_ = vector(resolved.get("shooter_position"));
        in_nebula_ = flag(resolved, "shooter_in_nebula");
        start_ = static_cast<std::uint32_t>(number(resolved, "player_start_index").trunc_to_integer());
        retained_succeeds_ = text(state, "retained_target_attempt") == "success";
        for (const auto& player : *resolved.get("players")->array()) {
            const auto index = static_cast<std::size_t>(number(player, "index").trunc_to_integer());
            if (players_.size() <= index) players_.resize(index + 1);
            const auto relation = text(player, "relation");
            players_[index].relation = relation == "owner" ? tactical::PlayerRelation::owner
                : relation == "enemy"                      ? tactical::PlayerRelation::hostile
                                                           : tactical::PlayerRelation::other;
            const auto* sees = player.get("can_see_shooter_in_nebula");
            players_[index].sees_in_nebula = sees == nullptr || sees->flag;
        }
        const auto& defaults = *resolved.get("candidate_defaults");
        if (const auto* streams = state.get("candidate_streams")) {
            for (std::size_t index = 0; index < streams->keys.size(); ++index) {
                const auto player = static_cast<std::size_t>(std::stoul(streams->keys[index]));
                if (players_.size() <= player) players_.resize(player + 1);
                for (const auto& entry : *streams->items[index].array()) {
                    players_[player].stream.push_back(overlay(defaults, entry));
                    static_cast<void>(id(text(entry, "id")));
                }
            }
        }
    }

    eawr::sim::EntityId id(const std::string& name) {
        return ids_.emplace(name, static_cast<eawr::sim::EntityId>(ids_.size() + 1)).first->second;
    }

    [[nodiscard]] std::size_t player_count() const override { return players_.size(); }
    [[nodiscard]] tactical::PlayerRelation relation(const std::size_t index) const override {
        return players_[index].relation;
    }
    [[nodiscard]] bool nebula_fogged(const std::size_t index) const override {
        return in_nebula_ && !players_[index].sees_in_nebula;
    }
    [[nodiscard]] std::span<const eawr::sim::EntityId> candidates(const std::size_t index) override {
        listed_.clear();
        for (const auto& entry : players_[index].stream) listed_.push_back(id(text(entry, "id")));
        return listed_;
    }
    [[nodiscard]] tactical::OpportunityCandidate candidate(const eawr::sim::EntityId listed) const override {
        tactical::OpportunityCandidate candidate;
        candidate.id = listed;
        if (const auto* found = find(listed)) {
            const auto& entry = *found;
            candidate.suitable = flag(entry, "model_present") && flag(entry, "valid_target_type") && !flag(entry, "in_limbo")
                && !flag(entry, "dead") && !(flag(entry, "stealth_hidden") && !flag(entry, "shooter_can_target_stealth"))
                && !flag(entry, "marker_object") && flag(entry, "hero_clash_compatible") && !flag(entry, "in_transport")
                && !flag(entry, "fogged_to_shooter_owner");
            candidate.pointable = !turret_ || flag(entry, "can_point");
            candidate.eligible = flag(entry, "projectile_collidable") && !flag(entry, "weapon_category_restricted");
            const auto priority = number(entry, "priority");
            if (priority.raw() != -one) candidate.priority = priority;
            candidate.opportunity_fire_disabled = flag(entry, "opportunity_fire_disabled_on_candidate");
        }
        return candidate;
    }
    [[nodiscard]] bool aim_acceptable(const tactical::OpportunityCandidate& candidate) override {
        const auto* entry = find(candidate.id);
        if (entry == nullptr) return false;
        // Fallback aim point: the candidate's position plus its soft radius (R-10, R-11).
        auto limit = math::add(range_, number(*entry, "soft_radius"));
        return limit && flag(*entry, "can_point")
            && tactical::within_range(shooter_, vector(entry->get("position")), limit.value(), tactical::RangeMetric::spatial);
    }
    [[nodiscard]] bool attempt(const eawr::sim::EntityId target, const bool retained) override {
        if (retained) return retained_succeeds_;
        const auto* entry = find(target);
        return entry != nullptr && flag(*entry, "fire_attempt_succeeds");
    }
    [[nodiscard]] std::uint32_t draw_player_start(std::uint32_t) override {
        ++draws;
        return start_;
    }

    std::uint32_t draws{};

private:
    struct Slot {
        tactical::PlayerRelation relation{tactical::PlayerRelation::absent};
        bool sees_in_nebula{true};
        std::vector<Json> stream;
    };

    [[nodiscard]] const Json* find(const eawr::sim::EntityId target) const {
        for (const auto& player : players_) {
            for (const auto& entry : player.stream) {
                const auto found = ids_.find(text(entry, "id"));
                if (found != ids_.end() && found->second == target) return &entry;
            }
        }
        return nullptr;
    }

    std::map<std::string, eawr::sim::EntityId>& ids_;
    std::vector<eawr::sim::EntityId> listed_;
    std::vector<Slot> players_;
    Fixed range_{};
    bool turret_{};
    math::Vec3 shooter_{};
    bool in_nebula_{};
    std::uint32_t start_{};
    bool retained_succeeds_{};
};

void test_note_cases(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    auto document = sim_headless::JsonReader(bytes).document();
    expect(document.has_value(), "targeting cases parse");
    if (!document) return;
    const auto& defaults = *document->get("defaults");
    std::size_t count = 0;
    for (const auto& item : *document->get("cases")->array()) {
        const auto name = text(item, "id");
        const auto state = *item.get("initial_state");
        // Case-level keys (shooter flags, ...) and initial-state keys both overlay the defaults.
        auto resolved = overlay(defaults, state);
        for (std::size_t index = 0; index < item.keys.size(); ++index) {
            if (defaults.get(item.keys[index]) != nullptr) resolved = overlay(resolved, Json{Json::Kind::object, false, {}, {item.keys[index]}, {item.items[index]}});
        }
        std::map<std::string, eawr::sim::EntityId> ids;
        FixtureWorld world(resolved, state, ids);
        tactical::OpportunityState opportunity;
        opportunity.last_scan_frame = static_cast<std::uint64_t>(number(resolved, "last_scan_frame").trunc_to_integer());
        if (const auto* retained = state.get("retained_target"); retained != nullptr && retained->text() != nullptr) {
            opportunity.target = world.id(*retained->text());
        }
        const auto& weapon = *resolved.get("weapon");
        tactical::OpportunityGates gates;
        gates.admitted = text(resolved, "service_gates") == "admitted" && flag(weapon, "opportunity_when_idle")
            && !flag(weapon, "requires_manual_target") && !flag(resolved, "primary_or_manual_fired");
        gates.parent_suppressed = flag(resolved, "shooter_stealth_active") || flag(resolved, "opportunity_fire_disabled");
        gates.logical_fps = static_cast<std::uint32_t>(number(resolved, "logical_fps").trunc_to_integer());
        std::vector<std::pair<std::uint64_t, eawr::sim::EntityId>> events;
        for (const auto& tick : *item.get("ticks")->array()) {
            const auto frame = static_cast<std::uint64_t>(number(tick, "frame").trunc_to_integer());
            const auto outcome = tactical::service_opportunity(frame, gates, opportunity, world);
            if (outcome.acquired) events.emplace_back(frame, opportunity.target);
        }
        std::vector<std::pair<std::uint64_t, eawr::sim::EntityId>> expected;
        for (const auto& event : *item.get("expected_events")->array()) {
            expect(text(event, "type") == "opportunity_target_acquired", name + ": only acquisition events are expected");
            expected.emplace_back(static_cast<std::uint64_t>(number(event, "frame").trunc_to_integer()), world.id(text(event, "target")));
        }
        expect(events == expected, name + ": acquisition events");
        const auto* final_target = item.get("expected_final_target");
        const auto want = final_target != nullptr && final_target->text() != nullptr ? world.id(*final_target->text()) : 0;
        expect(opportunity.target == want, name + ": final target");
        expect(opportunity.last_scan_frame == static_cast<std::uint64_t>(number(item, "expected_last_scan_frame").trunc_to_integer()),
            name + ": last scan frame");
        expect(world.draws == static_cast<std::uint32_t>(number(item, "expected_player_start_draw_count").trunc_to_integer()),
            name + ": player-start draws");
        ++count;
    }
    expect(count == 8, "all eight targeting cases ran");
}

// --- Session cases -----------------------------------------------------------------------------
// #5906: the scan looks at a candidate only when it reaches it, and the aim test (which may draw) sees the same candidates
// in the same order as before.
void test_scan_stops_at_first_choice() {
    class Listed final : public tactical::OpportunityWorld {
    public:
        // Priorities by ID from 1; nothing for a candidate the scan must skip.
        explicit Listed(std::vector<std::optional<Fixed>> priorities) : priorities_(std::move(priorities)) {
            for (std::size_t index = 0; index < priorities_.size(); ++index) ids_.push_back(index + 1);
        }
        [[nodiscard]] std::size_t player_count() const override { return 1; }
        [[nodiscard]] tactical::PlayerRelation relation(std::size_t) const override { return tactical::PlayerRelation::hostile; }
        [[nodiscard]] bool nebula_fogged(std::size_t) const override { return false; }
        [[nodiscard]] std::span<const eawr::sim::EntityId> candidates(std::size_t) override { return ids_; }
        [[nodiscard]] tactical::OpportunityCandidate candidate(const eawr::sim::EntityId id) const override {
            looked_at.push_back(id);
            tactical::OpportunityCandidate candidate;
            candidate.id = id;
            candidate.suitable = candidate.eligible = true;
            candidate.priority = priorities_[static_cast<std::size_t>(id - 1)];
            return candidate;
        }
        [[nodiscard]] bool aim_acceptable(const tactical::OpportunityCandidate& candidate) override {
            aimed.push_back(candidate.id);
            return true;
        }
        [[nodiscard]] bool attempt(eawr::sim::EntityId, bool) override { return true; }
        [[nodiscard]] std::uint32_t draw_player_start(std::uint32_t) override { return 0; }
        mutable std::vector<eawr::sim::EntityId> looked_at;
        std::vector<eawr::sim::EntityId> aimed;

    private:
        std::vector<std::optional<Fixed>> priorities_;
        std::vector<eawr::sim::EntityId> ids_;
    };
    using Ids = std::vector<eawr::sim::EntityId>;
    const auto rank = [](const std::int64_t value) { return std::optional(Fixed::from_raw(value * one)); };
    Listed world({rank(5), std::nullopt, rank(7), rank(1), rank(1), rank(2)});
    tactical::OpportunityState state;
    const auto outcome = tactical::service_opportunity(100, {}, state, world);
    expect(outcome.acquired && state.target == 4, "R-09: the first candidate of priority 1 is taken");
    expect(world.looked_at == Ids{1, 2, 3, 4}, "#5906: no candidate after a priority 1 choice is looked at");
    expect(world.aimed == Ids{1, 4}, "R-10: only a better candidate reaches the aim test, in list order");
}

// #495 (space-visibility V-19): a revealing unit that fires from the fog shows itself to the
// player it fires at, on a fog grid; a unit without REVEAL does not, and neither does the exact test.
void test_fire_reveal() {
    tactical::FogRules grid;
    grid.map_left = units(-6500);
    grid.map_top = units(6500);
    grid.cell_size = units(100);
    grid.cells_wide = 130;
    grid.cells_tall = 130;
    grid.ramp_down_step = tactical::fog_ramp_down_step(units(6)).value();
    const auto seen_by_target_owner = [](const tactical::TacticalSnapshot& snapshot, const eawr::sim::EntityId id) {
        const auto seen = snapshot.visible_entities(2);
        return std::binary_search(seen.begin(), seen.end(), id);
    };
    // The shooter reveals (2000) and sees the fighter; the fighter's owner has no sensor.
    const auto first_shot = [&](tactical::TacticalSession& value, bool& seen_before, bool& seen_at_shot) {
        const eawr::sim::InlineExecutor executor;
        seen_before = seen_by_target_owner(*value.snapshot(), 1);
        for (int tick = 0; tick < 200; ++tick) {
            auto stepped = value.step(executor);
            if (!stepped) return false;
            const auto& snapshot = *stepped.value().snapshot;
            const auto events = snapshot.combat_events();
            const bool fired = std::any_of(events.begin(), events.end(), [](const tactical::CombatEvent& event) {
                return event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1;
            });
            if (fired) {
                seen_at_shot = seen_by_target_owner(snapshot, 1);
                return true;
            }
            seen_before = seen_before || seen_by_target_owner(snapshot, 1);
        }
        return false;
    };
    const auto staged = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(250, 20), true)});
    const std::vector<tactical::SensorProfile> revealing{{shooter_type, units(2000)}};
    for (const bool cells : {true, false}) {
        auto value = tactical::TacticalSession::create(staged, revealing, {}, {},
            cells ? std::optional(grid) : std::nullopt, table()).value();
        bool before = true;
        bool at_shot = false;
        expect(first_shot(value, before, at_shot), "V-19: the shooter fires");
        expect(!before, "V-19: the shooter is fogged to the fighter's owner before it fires");
        expect(at_shot == cells, cells ? "V-19: its shot shows it to the fighter's owner on a fog grid"
                                       : "V-19: without a fog grid a shot reveals nothing");
    }
    // A shooter without REVEAL, spotted for by a revealing ally, stays fogged when it fires.
    auto quiet = tactical::TacticalSession::create(
        setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(250, 20), true),
            unit(3, transport_type, 1, at(-300, 0))}),
        std::vector<tactical::SensorProfile>{{transport_type, units(2000)}}, {}, {}, grid, table()).value();
    bool before = true;
    bool at_shot = true;
    expect(first_shot(quiet, before, at_shot), "V-19: the non-revealing shooter fires on its ally's contact");
    expect(!before && !at_shot, "V-19: a shooter without REVEAL is not revealed by firing");
}

void test_priority_beats_distance() {
    // S-01 on the remake: the farther Y-Wing-like bomber (2.0) over the nearer fighter (3.0).
    auto value = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(200, 20), true),
        unit(3, bomber_type, 2, at(420, -30), true)}));
    const auto events = run(value, 150);
    expect(!events.empty() && events.front().kind == tactical::CombatEventKind::target_acquired
            && events.front().target == 3, "S-01: the bomber is acquired first");
    expect(std::all_of(events.begin(), events.end(), [](const Shot& shot) { return shot.target == 3; }),
        "S-01: every shot goes to the bomber");
    expect(opportunity_target(value, 1) == 3, "S-01: the bomber is still the target at the end");
}

void test_retention_and_replacement() {
    auto value = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(250, 20), true)}));
    const auto before = run(value, 150);
    expect(!before.empty() && before.front().target == 2, "S-02: the fighter is acquired first");
    auto bomber = value.stage_spawn(unit(0, bomber_type, 2, at(180, -25), true));
    expect(static_cast<bool>(bomber) && bomber.value() == 3, "S-02: the bomber is staged with the next ID");
    const auto held = run(value, 60);
    expect(std::all_of(held.begin(), held.end(), [](const Shot& shot) { return shot.target == 2; }),
        "S-02: the fighter is kept while it can be fired at (R-02)");
    // S-03: the fighter is removed; the target clears at the next frame and the bomber is taken
    // at the first service the fire countdown admits.
    const auto countdown = value.combat_state(1)->weapons[0].countdown;
    const auto removed_at = value.completed_tick();
    expect(static_cast<bool>(value.stage_remove(2)), "S-03: the fighter is removed");
    const auto next = run(value, 1);
    const auto first_service = removed_at + std::max<std::uint32_t>(countdown, 1) - 1;
    if (first_service > removed_at) {
        expect(opportunity_target(value, 1) == 0, "S-03: the removed target clears at the next frame");
        expect(next.empty(), "S-03: nothing fires before the countdown ends");
    }
    const auto after = run(value, 120);
    std::vector<Shot> all = next;
    all.insert(all.end(), after.begin(), after.end());
    expect(!all.empty() && all.front().kind == tactical::CombatEventKind::target_acquired && all.front().target == 3
            && all.front().tick == first_service,
        "S-03: the bomber is acquired at the first admitted service after the removal");
}

void test_fire_cycle() {
    auto value = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(300, 0), true)}));
    std::vector<std::uint64_t> shots;
    for (const auto& event : run(value, 600)) {
        if (event.kind == tactical::CombatEventKind::weapon_fired) shots.push_back(event.tick);
    }
    expect(shots.size() >= 6, "fire cycle: the hardpoint keeps firing");
    for (std::size_t index = 1; index < shots.size(); ++index) {
        const auto gap = shots[index] - shots[index - 1];
        if (index % 2 == 1) {
            expect(gap == 15, "fire cycle: the second shot of a burst follows after the pulse delay");
        } else {
            expect(gap >= 15 && gap <= 105, "fire cycle: a burst follows the last after a 0.5 to 3.5 s recharge");
        }
    }
}

void test_attack_order() {
    auto value = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(300, 20), true),
        unit(3, bomber_type, 2, at(420, -30), true)}));
    expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    const auto events = run(value, 150);
    const auto state = value.combat_state(1);
    expect(state && state->attack_target == 2 && state->direct, "attack order sets the unit's direct target");
    const auto publication = value.snapshot();
    const auto shooter = std::find_if(publication->instances().begin(), publication->instances().end(),
        [](const auto& item) { return item.entity_id == 1; });
    expect(shooter != publication->instances().end() && shooter->presentation_attack_target == 2,
        "BCAM-05: the immutable snapshot publishes the active attack target");
    expect(!events.empty() && std::all_of(events.begin(), events.end(), [](const Shot& shot) {
        return shot.kind == tactical::CombatEventKind::weapon_fired && shot.target == 2;
    }), "the hardpoint fires at the ordered fighter, not the better-priority bomber, and acquires nothing");
    expect(static_cast<bool>(value.submit({{150, 1, 1}, {1}, tactical::StopPayload{}})), "stop order is queued");
    static_cast<void>(run(value, 1));
    const auto stopped = value.combat_state(1);
    expect(stopped && !stopped->direct && stopped->attack_target == 0, "another order ends the attack order");

    // WCC-25: the submitted collidable/invalid-type reproduction must reach assignment,
    // rather than constructing an impossible direct target in a combat state.
    for (const int gate : {0, 1, 2, 3}) {
        auto profiles = table();
        auto& candidate = profiles.profiles[3];
        if (gate == 1) candidate.valid_target = false;
        if (gate == 2) candidate.living_projectile_collision = false;
        if (gate == 3) candidate.special_weapon = true;
        std::vector<std::string> reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            auto ordered = session(setup({unit(1, gunship_type, 1, at(0, 0)),
                unit(2, transport_type, 2, at(300, 0))}), profiles);
            expect(static_cast<bool>(ordered.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})),
                "WCC-25: direct assignment probe is queued");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            int accepted = 0, rejected = 0, direct_ticks = 0, shots = 0;
            for (int tick = 0; tick < 150; ++tick) {
                auto stepped = ordered.step(executor);
                expect(static_cast<bool>(stepped), "WCC-25: direct assignment probe steps");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256);
                const auto states = ordered.units();
                expect(!states.empty() && states.front().order.kind == tactical::OrderKind::attack
                    && states.front().order.target == 2, "WCC-25: assignment refusal retains the outer attack order");
                for (const auto& event : stepped.value().snapshot->events()) {
                    if (event.kind == tactical::EventKind::order_accepted) ++accepted;
                    if (event.kind == tactical::EventKind::order_rejected) ++rejected;
                }
                const auto combat = ordered.combat_state(1);
                if (combat && combat->direct && combat->attack_target == 2) ++direct_ticks;
                for (const auto& event : stepped.value().snapshot->combat_events()) {
                    if (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1 && event.target == 2) ++shots;
                }
            }
            expect(accepted == 1 && rejected == 0, "WCC-25: outer order accepts silent assignment refusal");
            expect(direct_ticks == (gate == 1 ? 0 : 150), "WCC-25: invalid types refuse direct assignment");
            expect(gate == 1 ? shots == 0 : shots > 0, "WCC-25: invalid types receive no ordered fire");
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "WCC-25: submitted direct orders equal on 1/2/4/8 workers");
        }
    }

    auto profiles = table();
    profiles.profiles[3].valid_target = false;
    auto moving_result = tactical::TacticalSession::create(setup({unit(1, gunship_type, 1, at(0, 0)),
        unit(2, transport_type, 2, at(2000, 0))}), sensors(5000), {}, turning_motion_all(), std::nullopt, profiles);
    expect(static_cast<bool>(moving_result), "WCC-25: refused assignment movement probe is created");
    if (moving_result) {
        auto moving = std::move(moving_result).value();
        expect(static_cast<bool>(moving.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})),
            "WCC-25: refused assignment movement order is queued");
        static_cast<void>(run(moving, 10));
        expect(moving.motion_state(1) && moving.motion_state(1)->kind == tactical::MotionKind::path,
            "WCC-25: silent assignment refusal retains approach movement");
        expect(moving.combat_state(1) && moving.combat_state(1)->attack_target == 0 && !moving.combat_state(1)->direct,
            "WCC-25: approach movement never assigns the invalid target");
    }
    std::vector<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto held = session(setup({unit(1, gunship_type, 1, at(0, 0)),
            unit(2, transport_type, 2, at(300, 0)), unit(3, bomber_type, 2, at(400, 0))}), profiles);
        expect(static_cast<bool>(held.submit({{0, 1, 0}, {1}, tactical::AttackPayload{3}})),
            "WCC-25: prior valid attack is queued");
        expect(static_cast<bool>(held.submit({{1, 1, 1}, {1}, tactical::AttackPayload{2}})),
            "WCC-25: invalid replacement attack is queued");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 150; ++tick) {
            auto stepped = held.step(executor);
            expect(static_cast<bool>(stepped), "WCC-25: held target assignment probe steps");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
            const auto combat = held.combat_state(1);
            expect(combat && combat->direct && combat->attack_target == 3,
                "WCC-25: refused assignment preserves the previous direct target");
            for (const auto& event : stepped.value().snapshot->combat_events()) {
                if (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1)
                    expect(event.target == 3, "WCC-25: refused assignment never redirects previous fire");
            }
        }
        if (workers == 1) reference = hashes;
        else expect(hashes == reference, "WCC-25: preserved direct targets equal on 1/2/4/8 workers");
    }
}

void test_ship_level_choice() {
    // Before any rebuild the collection tree examines a player's units in the reverse of the
    // order they joined it, the higher ID first (space-targeting CO-03, CO-04). Fighter (3.0,
    // nearer) then bomber (2.0): the strictly better priority wins. Bomber then fighter: a
    // candidate that is not better is taken when it is nearer (FoC's better-target rule).
    auto first = session(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(420, 0), true),
        unit(3, fighter_type, 2, at(200, 0), true)}));
    static_cast<void>(run(first, first_scan_done));
    expect(first.combat_state(1)->attack_target == 2, "ship level: a better priority replaces the best so far");
    auto second = session(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(200, 0), true),
        unit(3, bomber_type, 2, at(420, 0), true)}));
    const auto events = run(second, 60);
    expect(second.combat_state(1)->attack_target == 2 && !second.combat_state(1)->direct,
        "ship level: a nearer candidate with a worse priority is taken");
    expect(std::any_of(events.begin(), events.end(), [](const Shot& shot) {
        return shot.kind == tactical::CombatEventKind::weapon_fired && shot.shooter == 1 && shot.target == 2;
    }), "ship level: the object weapon fires at the ship-level target");
    // Out of Targeting_Max_Attack_Distance: no target.
    auto far = session(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(1001, 0), true)}));
    static_cast<void>(run(far, 5));
    expect(far.combat_state(1)->attack_target == 0, "ship level: nothing beyond the attack distance");
}

// WCC-16: the better-target test calls a unit damaged by its displayed health, which on a type that
// dies with its hardpoints is the lesser of the hull fraction and the combined hardpoint fraction.
void test_displayed_health_damaged() {
    const auto durability = [](const bool dies_with_hardpoints) {
        tactical::HardpointProfile hardpoint;
        hardpoint.role = tactical::HardpointRole::weapon;
        hardpoint.destroyable = true;
        hardpoint.max_health = units(100);
        tactical::DurabilityTable result;
        result.rules.hull_vs_hardpoints = Fixed::from_decimal("0.2").value();
        result.rules.damaged_fraction = Fixed::from_decimal("0.33").value();
        result.profiles.push_back({fighter_type, units(1000), std::nullopt, dies_with_hardpoints, {hardpoint}});
        result.profiles.push_back({bomber_type, units(1000), std::nullopt, false, {}});
        return result;
    };
    // The fighter (priority 3.0) is examined first; the bomber (2.0) wins on priority unless the
    // fighter counts as damaged. 80 of its hardpoint's 100 is lost: S/T = 0.2 is at most 0.33, while
    // the hull stays at its cap 0.4, above the threshold.
    const auto chosen = [&](const bool dies_with_hardpoints, const std::optional<std::int64_t> hull_hit,
                            const std::optional<std::int64_t> hardpoint_hit) {
        auto created = tactical::TacticalSession::create(
            setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(420, 0), true),
                unit(3, fighter_type, 2, at(200, 0), true)}),
            sensors(), durability(dies_with_hardpoints), {}, std::nullopt, table());
        expect(static_cast<bool>(created), "WCC-16: the durability session is created");
        auto value = std::move(created).value();
        if (hardpoint_hit) {
            expect(static_cast<bool>(value.submit({{0, 2, 0}, {3}, tactical::DamagePayload{units(*hardpoint_hit), 0}})),
                "WCC-16: hardpoint damage is submitted");
        }
        if (hull_hit) {
            expect(static_cast<bool>(value.submit({{0, 2, 1}, {3}, tactical::DamagePayload{units(*hull_hit)}})),
                "WCC-16: hull damage is submitted");
        }
        static_cast<void>(run(value, 60));
        return value.combat_state(1)->attack_target;
    };
    expect(chosen(true, std::nullopt, std::nullopt) == 2, "WCC-16: undamaged, the better priority wins");
    expect(chosen(true, std::nullopt, 80) == 3,
        "WCC-16: a ship that lost most of its hardpoints is damaged although its hull is above the threshold");
    expect(chosen(false, std::nullopt, 80) == 2,
        "WCC-16: a type that does not die with its hardpoints shows its hull only");
    expect(chosen(true, std::nullopt, 50) == 2, "WCC-16: hardpoints above the threshold are not damaged");
    expect(chosen(true, 700, std::nullopt) == 3, "WCC-16: a low hull is still damaged");
}

// WCC-14, WCC-15: a held scanned target whose estimated time to death is within the scanner's
// Targeting_Stickiness_Time_Threshold is kept although a scan finds a better one; at a longer time
// the better one replaces it. The fighter (3.0) is held; the bomber (2.0) is the better find.
void test_target_stickiness() {
    namespace d = tactical::detail;
    auto profiles = table();
    profiles.profiles[4].stickiness = units(5);
    tactical::HardpointProfile weapon_point;
    weapon_point.role = tactical::HardpointRole::weapon;
    weapon_point.destroyable = true;
    weapon_point.max_health = units(400);
    const tactical::DurabilityProfile tracked{fighter_type, units(1000), std::nullopt, false, {}};
    auto hardpointed = tracked;
    hardpointed.hardpoints = {weapon_point, weapon_point};
    auto untracked = tracked;
    auto tracked_profile = tracked;
    tracked_profile.damage_tracking = true;
    hardpointed.damage_tracking = true;
    tactical::CombatState state;
    state.attack_target = 2;
    d::CombatUnit scanner, held, better;
    scanner.id = 1; scanner.owner = 1; scanner.profile = &profiles.profiles[4]; scanner.combat = &state;
    held.id = 2; held.type_id = fighter_type; held.owner = 2;
    held.profile = &profiles.profiles[1]; held.visible_to = 1; held.position = at(200, 0);
    better.id = 3; better.type_id = bomber_type; better.owner = 2;
    better.profile = &profiles.profiles[2]; better.visible_to = 1; better.position = at(420, 0);
    const auto players = setup({}).players;
    const std::array<tactical::SnapshotPlayer, 2> relations{{{1, 1, false}, {2, 2, false}}};
    tactical::DurabilityRules rules;
    rules.damaged_fraction = Fixed::from_decimal("0.33").value();
    d::CombatWorld world;
    world.players = players; world.relationships = relations; world.table = &profiles; world.rules = &rules;
    const std::array<tactical::SpaceBody, 3> bodies{{{1, 1, scanner.position},
        {2, 2, held.position}, {3, 2, better.position}}};
    world.index = tactical::SpaceIndex::build(bodies).value();
    const auto chosen = [&](const tactical::DurabilityProfile* profile, const tactical::DurabilityState& health,
                            const d::FormationAttackContext* formation = nullptr) {
        auto target = held;
        target.durability_profile = profile;
        target.durability = &health;
        world.units = {scanner, target, better};
        return d::target_combat(world, world.units[0], {}, 0, {}, formation).attack_target;
    };
    const auto health = [](const std::int64_t hull, const std::int64_t shields, const std::int64_t rate,
                            std::vector<Fixed> hardpoints = {}) {
        tactical::DurabilityState result;
        result.hull = units(hull);
        result.shields = units(shields);
        result.damage_rate = units(rate);
        result.hardpoints = std::move(hardpoints);
        return result;
    };
    expect(chosen(nullptr, health(500, 0, 100)) == 3, "WCC-14: without durability the better find replaces the target");
    expect(chosen(&tracked_profile, health(500, 0, 100)) == 2, "WCC-15: 500 / 100 = 5 s is within 5 s: kept");
    expect(chosen(&tracked_profile, health(400, 100, 100)) == 2, "WCC-15: the shield counts toward the time");
    expect(chosen(&tracked_profile, health(600, 0, 100)) == 3, "WCC-15: 6 s is beyond 5 s: replaced");
    expect(chosen(&tracked_profile, health(500, 0, 0)) == 3, "WCC-15: a zero rate never dies: replaced");
    expect(chosen(&untracked, health(500, 0, 100)) == 3, "WCC-15: a target without damage tracking is never sticky");
    // Destroyable hardpoints replace the hull: 300 + a destroyed 0 + 200 shield = 500 over 100.
    expect(chosen(&hardpointed, health(1000, 200, 100, {units(300), Fixed{}})) == 2,
        "WCC-15: the destroyable hardpoints' health, not the hull's, counts");
    expect(chosen(&hardpointed, health(400, 0, 100, {units(300), units(300)})) == 3,
        "WCC-15: 600 hardpoint health over 100 is 6 s: replaced although the hull alone would be 4 s");
    // A type that authors no threshold has 0 (debug build): only a time of 0 is sticky.
    profiles.profiles[4].stickiness = Fixed{};
    expect(chosen(&tracked_profile, health(500, 0, 100)) == 3, "WCC-15: an unauthored threshold is 0");
    expect(chosen(&hardpointed, health(800, 0, 100, {Fixed{}, Fixed{}})) == 2,
        "WCC-15: destroyed hardpoints give 0 s, within a 0 threshold");
    // A squadron craft's scan uses its leader's type's threshold.
    auto leader = scanner;
    auto leader_profile = profiles.profiles[4];
    leader_profile.stickiness = units(5);
    leader.profile = &leader_profile;
    const d::FormationAttackContext formation{false, false, false, &leader};
    expect(chosen(&tracked_profile, health(500, 0, 100), &formation) == 2,
        "WCC-15: a squadron craft reads its leader's threshold");
    profiles.profiles[4].stickiness = units(5);

    // A squadron's team container: the sum over its tracked craft (an untracked craft adds 0).
    const auto squadron = [&](const std::int64_t first_hull, const std::int64_t second_hull, const bool third_tracked) {
        auto container = held;
        container.id = 2;
        std::vector<d::CombatUnit> craft;
        std::vector<tactical::DurabilityState> states{health(first_hull, 0, 100), health(second_hull, 0, 100), health(50, 0, 100)};
        for (const eawr::sim::EntityId id : {4U, 5U, 6U}) {
            auto member = held;
            member.id = id;
            member.durability_profile = id == 6 && !third_tracked ? &untracked : &tracked_profile;
            member.durability = &states[id - 4];
            craft.push_back(member);
        }
        world.units = {scanner, container, better, craft[0], craft[1], craft[2]};
        world.teams = {{2, {4, 5, 6}}};
        const auto result = d::target_combat(world, world.units[0], {}, 0, {}).attack_target;
        world.teams.clear();
        return result;
    };
    expect(squadron(200, 300, false) == 2, "WCC-15: 2 s + 3 s over the squadron's craft is within 5 s");
    expect(squadron(300, 300, false) == 3, "WCC-15: 3 s + 3 s is beyond 5 s");
    expect(squadron(200, 300, true) == 3, "WCC-15: every tracked craft adds its time");
}

// WCC-82 (AB-42) and WCC-15 through a session: scripted hits feed a tracked unit's 30-frame rate
// window, and the held fighter is kept while it will die within 5 s at that rate, though a damaged
// bomber (the better find, WCC-16) is in range. Hashes agree for 1/2/4/8 workers.
void test_target_stickiness_session() {
    const auto run_case = [](const std::int64_t fighter_hull, const bool tracked, const std::size_t workers,
                              std::vector<std::string>* hashes, const bool damage_rules = false) {
        tactical::DurabilityTable health;
        health.rules.hull_vs_hardpoints = Fixed::from_decimal("0.2").value();
        health.rules.damaged_fraction = Fixed::from_decimal("0.33").value();
        if (damage_rules) {
            health.damage.emplace();
            health.damage->shield_recharge_frames = 1;
        }
        tactical::DurabilityProfile fighter{fighter_type, units(fighter_hull), std::nullopt, false, {}};
        fighter.damage_tracking = tracked;
        tactical::DurabilityProfile bomber{bomber_type, units(1000), std::nullopt, false, {}};
        bomber.damage_tracking = true;
        health.profiles = {fighter, bomber};
        auto profiles = table();
        profiles.profiles[4].stickiness = units(5);
        // Initially the healthy fighter wins. The bomber becomes the better find only after its
        // scripted hit (WCC-16), while the fighter remains above the damaged-health threshold.
        profiles.priority_sets[0].rows = {{fighter_type, units(2)}, {bomber_type, units(3)}, {transport_type, units(1)}};
        auto created = tactical::TacticalSession::create(
            setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(200, 0), true),
                unit(3, bomber_type, 2, at(420, 0), true)}),
            sensors(), health, {}, std::nullopt, profiles);
        expect(static_cast<bool>(created), "WCC-15: the stickiness session is created");
        if (!created) return std::vector<eawr::sim::EntityId>{};
        auto session = std::move(created).value();
        // 100 damage every 30 frames: the fighter's rate is 100 a second from tick 30 on. The bomber
        // is damaged from tick 35 on: from then each scan finds it better than the fighter.
        const std::array<std::tuple<std::uint64_t, eawr::sim::EntityId, std::int64_t>, 4> hits{{
            {1, 2, 100}, {31, 2, 100}, {35, 3, 700}, {61, 2, 100}}};
        for (const auto& [tick, target, amount] : hits) {
            expect(static_cast<bool>(session.submit({{tick, 2, 0}, {target}, tactical::DamagePayload{units(amount)}})),
                "WCC-82: a scripted hit is submitted");
        }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<eawr::sim::EntityId> targets;
        for (int tick = 0; tick < 80; ++tick) {
            auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "WCC-15: the stickiness session steps");
            if (!stepped) break;
            if (hashes != nullptr) hashes->push_back(stepped.value().state_sha256);
            targets.push_back(session.combat_state(1)->attack_target);
            if (tick == 30) {
                const auto fighter_state = session.durability_state(2);
                expect(fighter_state && (fighter_state->damage_rate == (tracked ? units(100) : Fixed{}))
                        && fighter_state->window_damage == Fixed{},
                    "WCC-82: the window's 100 becomes the rate at tick 30, for a tracked unit only");
            }
        }
        return targets;
    };
    // 600 hull: after each hit the fighter has at most 500 left at 100 a second, within 5 s.
    std::vector<std::string> reference;
    const auto kept = run_case(600, true, 1, &reference);
    // The gunship takes the fighter at its first scan (FC-06) and keeps it from then on.
    const auto taken = std::find_if(kept.begin(), kept.end(), [](const auto id) { return id != 0; });
    expect(kept.size() == 80 && taken - kept.begin() < first_scan_done
            && std::all_of(taken, kept.end(), [](const auto id) { return id == 2; }),
        "WCC-15: the dying fighter is kept while the damaged bomber is in range");
    for (const std::size_t workers : {std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        std::vector<std::string> hashes;
        static_cast<void>(run_case(600, true, workers, &hashes));
        expect(hashes == reference, "WCC-15: stickiness hashes agree with " + std::to_string(workers) + " workers");
    }
    // 2000 hull: 1800 left at 100 a second is 18 s, so the first scan after tick 35 takes the bomber.
    const auto replaced = run_case(2000, true, 1, nullptr);
    expect(replaced.size() == 80 && replaced[34] == 2 && replaced.back() == 3,
        "WCC-15: a fighter far from death is replaced by the damaged bomber");
    const auto untracked = run_case(600, false, 1, nullptr);
    expect(untracked.size() == 80 && untracked.back() == 3, "WCC-15: an untracked fighter is never sticky");
    expect(run_case(600, true, 1, nullptr, true) == kept,
        "WCC-82: scripted hits track the same damage with and without optional damage rules");
}

// WTA-21: a unit's Set_Targeting_Priorities override replaces its type's priority set in every target choice.
void test_targeting_set_override() {
    namespace d = tactical::detail;
    auto profiles = table();
    const auto prefer = [&](const tactical::TypeId first) {
        tactical::PrioritySet set;
        set.unlisted = units(9);
        set.rows = {{transport_type, units(first == transport_type ? 1 : 2)}, {bomber_type, units(first == bomber_type ? 1 : 2)}};
        std::sort(set.rows.begin(), set.rows.end(), [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
        profiles.priority_sets.push_back(std::move(set));
        return static_cast<std::uint32_t>(profiles.priority_sets.size() - 1);
    };
    const auto prefer_transport = prefer(transport_type);
    const auto prefer_bomber = prefer(bomber_type);
    tactical::CombatState state;
    d::CombatUnit scanner, candidate, alternate;
    scanner.id = 1; scanner.owner = 1; scanner.profile = &profiles.profiles[4]; scanner.combat = &state;
    candidate.id = 2; candidate.type_id = transport_type; candidate.owner = 2;
    candidate.profile = &profiles.profiles[3]; candidate.visible_to = 1; candidate.position = at(300, 0);
    alternate.id = 3; alternate.type_id = bomber_type; alternate.owner = 2;
    alternate.profile = &profiles.profiles[2]; alternate.visible_to = 1; alternate.position = at(400, 0);
    const auto players = setup({}).players;
    const std::array<tactical::SnapshotPlayer, 2> relations{{{1, 1, false}, {2, 2, false}}};
    d::CombatWorld world;
    world.players = players; world.relationships = relations; world.table = &profiles;
    world.units = {scanner, candidate, alternate};
    const std::array<tactical::SpaceBody, 3> bodies{{{1, 1, scanner.position},
        {2, 2, candidate.position}, {3, 2, alternate.position}}};
    world.index = tactical::SpaceIndex::build(bodies).value();
    const auto chosen = [&](const std::optional<std::uint32_t> override_set) {
        scanner.priority_override = override_set;
        return d::target_combat(world, scanner, {}, 0, {}).attack_target;
    };
    expect(chosen(prefer_transport) == 2, "WTA-21: an override that ranks the transport first takes the transport");
    expect(chosen(prefer_bomber) == 3, "WTA-21: an override that ranks the bomber first takes the bomber, though it is farther");
    expect(d::target_priority(world, profiles.profiles[4], candidate, prefer_bomber) == units(2)
            && d::target_priority(world, profiles.profiles[4], alternate, prefer_bomber) == units(1),
        "WTA-21: the override's rows score the candidates in place of the type's set");
    scanner.priority_override = prefer_bomber;
    expect(scanner.priority_set() == std::optional<std::uint32_t>(prefer_bomber),
        "WTA-21: the unit's effective set is its override while one is held");
    scanner.priority_override.reset();
    expect(scanner.priority_set() == profiles.profiles[4].priority_set,
        "WTA-21: without an override the effective set is the type's own");
}

// WTA-21 through a session: replay opcode 54 puts a priority set on the unit; its next scans use it in place of the type's
// set; the override is hashed, checkpointed and equal for 1/2/4/8 workers; an index the table lacks changes nothing.
// The fighter and the bomber stand at the same distance from the gunship, so the set alone decides the pick (a nearer
// candidate with a worse priority is taken, so a nearer one would decide it in some scan orders).
void test_targeting_set_session() {
    struct Outcome {
        eawr::sim::EntityId target{};
        std::vector<std::string> hashes;
        std::vector<std::uint8_t> bytes;
    };
    const auto run = [](const std::optional<std::uint32_t> set, const std::size_t workers, const bool checkpoint = false) {
        auto profiles = table();
        profiles.priority_sets[0].rows = {{fighter_type, units(2)}, {bomber_type, units(3)}, {transport_type, units(1)}};
        tactical::PrioritySet rival = profiles.priority_sets[0]; // the bomber is the better find
        rival.rows = {{fighter_type, units(3)}, {bomber_type, units(2)}, {transport_type, units(1)}};
        profiles.priority_sets.push_back(rival);
        auto value = session(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(200, 0), true),
            unit(3, bomber_type, 2, at(0, 200), true)}), profiles);
        if (set) expect(value.submit({{0, 1, 0}, {1}, tactical::ScriptTargetingSetPayload{*set}}).has_value(),
            "WTA-21: the set command submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        Outcome outcome;
        for (int tick = 0; tick < 60; ++tick) {
            auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "WTA-21: the session steps");
            if (!stepped) break;
            outcome.hashes.push_back(stepped.value().state_sha256);
        }
        outcome.target = value.combat_state(1)->attack_target;
        outcome.bytes = value.canonical_state_bytes();
        if (checkpoint) {
            const auto saved = value.save_checkpoint_state();
            expect(saved.has_value(), "WTA-21: a unit holding an override checkpoints");
            if (saved) {
                auto restored = [&] {
                    auto again = table();
                    again.priority_sets[0].rows = {{fighter_type, units(2)}, {bomber_type, units(3)}, {transport_type, units(1)}};
                    again.priority_sets.push_back(rival);
                    return session(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(200, 0), true),
                        unit(3, bomber_type, 2, at(0, 200), true)}), again);
                }();
                expect(restored.load_checkpoint_state(saved.value()).has_value(), "WTA-21: the checkpoint restores");
                expect(restored.canonical_state_bytes() == outcome.bytes, "WTA-21: the checkpoint preserves canonical state");
            }
        }
        return outcome;
    };
    const auto baseline = run(std::nullopt, 1);
    expect(baseline.target == 2, "WTA-21: without an override the type's set picks the fighter");
    const auto overridden = run(1U, 1, true);
    expect(overridden.target == 3, "WTA-21: the override set picks the bomber");
    expect(overridden.bytes != baseline.bytes, "WTA-21: the override is part of the canonical state");
    for (const std::size_t workers : {std::size_t{2}, std::size_t{4}, std::size_t{8}})
        expect(run(1U, workers).hashes == overridden.hashes, "WTA-21: the override hashes agree with " + std::to_string(workers) + " workers");
    const auto unknown = run(9U, 1);
    expect(unknown.target == 2 && unknown.hashes.size() == baseline.hashes.size(),
        "WTA-21: an override index the table lacks is ignored and the session goes on");
}

void test_ship_level_suitability() {
    // A visible terminal-priority target competes with a collidable bomber. Test ship
    // acquisition and object fire independently of the hardpoint opportunity service.
    for (const int gate : {0, 1, 2, 3, 4}) {
        auto profiles = table();
        auto& candidate = profiles.profiles[3];
        if (gate == 1) candidate.living_projectile_collision = false;
        if (gate == 2) candidate.valid_target = false;
        if (gate >= 3) candidate.special_weapon = true;
        if (gate == 4) candidate.star_base = true;
        const bool admitted = gate == 0 || gate == 4;
        std::vector<std::string> reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            auto value = session(setup({unit(1, gunship_type, 1, at(0, 0)),
                unit(2, transport_type, 2, at(300, 0)), unit(3, bomber_type, 2, at(400, 0))}), profiles);
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            bool fired = false;
            for (int tick = 0; tick < 150; ++tick) {
                auto stepped = value.step(executor);
                expect(static_cast<bool>(stepped), "WCC-25: ship admission step succeeds");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256);
                if (tick >= first_scan_done)
                    expect(value.combat_state(1)->attack_target == (admitted ? 2U : 3U),
                        "WCC-25: ship-level choice rejects invalid types and keeps valid targets/star bases");
                for (const auto& event : stepped.value().snapshot->combat_events()) {
                    if (event.shooter != 1 || event.kind != tactical::CombatEventKind::weapon_fired) continue;
                    fired = true;
                    expect(event.target == (admitted ? 2U : 3U), "WCC-25: object weapon fires at the admitted target");
                }
            }
            expect(fired, "WCC-25: a suitable enemy receives object-weapon fire");
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "WCC-25: every tick equals 1/2/4/8 workers");
        }
    }
    namespace d = tactical::detail;
    auto profiles = table();
    tactical::CombatState state;
    d::CombatUnit scanner, candidate, alternate;
    scanner.id = 1; scanner.owner = 1; scanner.profile = &profiles.profiles[4]; scanner.combat = &state;
    candidate.id = 2; candidate.type_id = transport_type; candidate.owner = 2;
    candidate.profile = &profiles.profiles[3]; candidate.visible_to = 1; candidate.position = at(300, 0);
    alternate.id = 3; alternate.type_id = bomber_type; alternate.owner = 2;
    alternate.profile = &profiles.profiles[2]; alternate.visible_to = 1; alternate.position = at(400, 0);
    const auto players = setup({}).players;
    const std::array<tactical::SnapshotPlayer, 2> relations{{{1, 1, false}, {2, 2, false}}};
    d::CombatWorld world;
    world.players = players; world.relationships = relations; world.table = &profiles;
    world.units = {scanner, candidate, alternate};
    const std::array<tactical::SpaceBody, 3> bodies{{{1, 1, scanner.position},
        {2, 2, candidate.position}, {3, 2, alternate.position}}};
    world.index = tactical::SpaceIndex::build(bodies).value();
    const auto chosen = [&] { return d::target_combat(world, scanner, {}, 0, {}).attack_target; };
    world.units[1].in_limbo = true;
    expect(chosen() == 3, "WCC-25: a visible limbo candidate is rejected");
    world.units[1].in_limbo = false;
    profiles.profiles[3].living_projectile_collision = false;
    profiles.profiles[3].valid_target = false;
    world.teams = {{2, {}}};
    expect(chosen() == 2, "WCC-25: team containers bypass collision and valid-type admission");
    world.units[1].in_limbo = true;
    expect(chosen() == 3, "WCC-25: team containers still reject limbo");
    world.units[1].in_limbo = false;
    world.teams.clear();
    state.attack_target = 2;
    expect(chosen() == 3, "WCC-14/25: an unsuitable held terminal-priority target may be replaced");
    profiles.profiles[3].valid_target = true;
    state.direct = true;
    expect(chosen() == 2, "WCC-25: a valid noncollidable direct target retains its separate scan admission");
}

// T-08: a space object without a locomotor ends its hold on its own target when that leaves its reach. An order
// holds, and so does the choice of a ship that can move. A speed and a turn rate without a locomotor (the Eclipse) don't
// make it one that can move; the tactical super weapon behaviour (Death Star II) does.
void test_immobile_target_reach() {
    enum class Case { alone, other, ordered, mobile, station, speed_only, super_weapon };
    const auto fly_off = [](const Case kind, const std::size_t workers, std::vector<std::string>& hashes) {
        auto profiles = table();
        auto& rows = profiles.priority_sets[0].rows;
        rows.insert(rows.begin(), {shooter_type, units(1)}); // priority 1.0: no scan replaces it while it is suitable
        profiles.profiles[4].star_base = kind == Case::station;
        if (kind == Case::super_weapon) profiles.profiles[4].tactical_super_weapon = tactical::TswProfile{};
        auto motion = turning_motion();
        if (kind == Case::mobile || kind == Case::speed_only) {
            auto own = motion.profiles.front();
            own.type_id = gunship_type;
            motion.profiles.push_back(own);
        }
        if (kind == Case::mobile) motion.hyperspace_cancel_types = {gunship_type};
        std::vector<tactical::UnitState> list{unit(1, gunship_type, 1, at(0, 0)), unit(2, shooter_type, 2, at(900, 0))};
        if (kind != Case::alone) list.push_back(unit(3, fighter_type, 2, at(0, 400)));
        const auto create = [&] {
            auto created = tactical::TacticalSession::create(setup(list), sensors(5000), {}, motion, std::nullopt, profiles);
            expect(static_cast<bool>(created), "T-08: the session is created");
            return std::move(created).value();
        };
        auto value = create();
        // The target flies off once the gunship's first scan has taken it.
        constexpr int held_by = first_scan_done;
        expect(static_cast<bool>(value.submit({{held_by, 2, 0}, {2}, tactical::MovePayload{at(3000, 0)}})), "T-08: the target flies off");
        if (kind == Case::ordered)
            expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "T-08: the attack is ordered");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        bool in_reach = true, left = false, shot_other = false;
        for (int tick = 0; tick < 240 + held_by; ++tick) {
            const auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "T-08: the session steps");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
            const auto states = value.units();
            const auto target = std::find_if(states.begin(), states.end(), [](const auto& state) { return state.entity_id == 2; });
            const auto held = value.combat_state(1)->attack_target;
            if (target->position.x <= units(1000)) {
                if (tick >= held_by) in_reach = in_reach && held == 2;
            } else {
                left = true;
                const bool drops_to_other = kind == Case::other || kind == Case::speed_only;
                const eawr::sim::EntityId expected = kind == Case::alone ? 0 : drops_to_other ? 3 : 2;
                expect(held == expected, "T-08: the target after the held one left reach, case "
                    + std::to_string(static_cast<int>(kind)) + " tick " + std::to_string(tick));
                expect(value.combat_state(1)->direct == (kind == Case::ordered), "T-08: only the ordered target is an order");
            }
            for (const auto& event : stepped.value().snapshot->combat_events())
                shot_other = shot_other || (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1 && event.target == 3);
            if (tick == held_by + 20 || tick == held_by + 200) {
                const auto saved = value.save_checkpoint_state();
                expect(static_cast<bool>(saved), "T-08: a checkpoint saves");
                if (!saved) break;
                auto fresh = create();
                expect(fresh.load_checkpoint_state(saved.value()).has_value()
                    && fresh.canonical_state_bytes() == value.canonical_state_bytes(), "T-08: the checkpoint restores the hold");
                value = std::move(fresh);
            }
        }
        expect(in_reach, "T-08: the target is held while it is in reach");
        expect(left, "T-08: the target leaves reach");
        expect(shot_other == (kind == Case::other || kind == Case::speed_only), "T-08: the object weapon turns to the target in reach");
    };
    for (const auto kind : {Case::alone, Case::other, Case::ordered, Case::mobile, Case::station, Case::speed_only,
             Case::super_weapon}) {
        std::vector<std::string> reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            std::vector<std::string> hashes;
            fly_off(kind, workers, hashes);
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "T-08: every tick equals 1/2/4/8 workers");
        }
    }

    namespace d = tactical::detail;
    auto profiles = table();
    profiles.profiles[4].min_attack_distance = units(300);
    tactical::CombatState state;
    d::CombatUnit scanner, candidate;
    scanner.id = 1; scanner.owner = 1; scanner.profile = &profiles.profiles[4]; scanner.combat = &state;
    scanner.immobile = true;
    candidate.id = 2; candidate.type_id = bomber_type; candidate.owner = 2;
    candidate.profile = &profiles.profiles[2]; candidate.visible_to = 1;
    const auto players = setup({}).players;
    const std::array<tactical::SnapshotPlayer, 2> relations{{{1, 1, false}, {2, 2, false}}};
    const auto chosen = [&](const std::int64_t distance, const eawr::sim::EntityId held) {
        state = {};
        state.attack_target = held;
        candidate.position = at(distance, 0);
        d::CombatWorld world;
        world.players = players; world.relationships = relations; world.table = &profiles;
        world.units = {scanner, candidate};
        const std::array<tactical::SpaceBody, 2> bodies{{{1, 1, scanner.position}, {2, 2, candidate.position}}};
        world.index = tactical::SpaceIndex::build(bodies).value();
        return d::target_combat(world, scanner, {}, 0, {}).attack_target;
    };
    for (const eawr::sim::EntityId held : {0U, 2U}) {
        expect(chosen(299, held) == 0, "T-08: a target inside the minimum attack distance is neither taken nor held");
        expect(chosen(300, held) == 2 && chosen(1000, held) == 2, "T-08: both ends of the reach are inclusive");
        expect(chosen(1001, held) == 0, "T-08: a target beyond the attack distance is neither taken nor held");
    }

    // T-09/T-10: an object without a locomotor or a ship takes the target's best hardpoint with the
    // scanned target (here the nearest, with no ranks); a shooter that is neither takes none with it.
    auto hardpointed = profiles.profiles[2];
    hardpointed.hardpoints = {{0, at(60, 0), true}, {1, at(-60, 0), true}};
    candidate.profile = &hardpointed;
    const auto attached = [&](const bool immobile, const bool ship = false) {
        state = {};
        scanner.immobile = immobile;
        scanner.ship = ship;
        candidate.position = at(500, 0);
        candidate.transform = math::to_matrix(math::identity_quat(), candidate.position).value();
        d::CombatWorld world;
        world.players = players; world.relationships = relations; world.table = &profiles;
        world.units = {scanner, candidate};
        const std::array<tactical::SpaceBody, 2> bodies{{{1, 1, scanner.position}, {2, 2, candidate.position}}};
        world.index = tactical::SpaceIndex::build(bodies).value();
        const auto result = d::target_combat(world, scanner, {}, 0, {});
        return std::pair{result.attack_target, result.attack_hardpoint};
    };
    expect(attached(true) == std::pair<eawr::sim::EntityId, std::uint32_t>{2, 1},
        "T-09: the scan takes the target with its best hardpoint for an object without a locomotor");
    expect(attached(false, true) == std::pair<eawr::sim::EntityId, std::uint32_t>{2, 1},
        "T-10: the scan takes the target with its best hardpoint for a ship");
    expect(attached(false) == std::pair<eawr::sim::EntityId, std::uint32_t>{2, tactical::no_hardpoint},
        "T-09: a scan attaches no hardpoint for a shooter that is neither");
    scanner.ship = false;
}

namespace {
// The axes of a yaw, then a pitch, as unit vectors (forward, left, up).
std::array<math::Vec3, 3> aim_axes(const Fixed yaw, const Fixed pitch) {
    const auto turn = math::sin_cos_turn(yaw), rise = math::sin_cos_turn(pitch);
    const auto times = [](const Fixed a, const Fixed b) { return math::multiply(a, b).value(); };
    const auto minus = [](const Fixed value) { return Fixed::from_raw(-value.raw()); };
    return {math::Vec3{times(turn.cosine, rise.cosine), times(turn.sine, rise.cosine), rise.sine},
        math::Vec3{minus(turn.sine), turn.cosine, Fixed{}},
        math::Vec3{minus(times(turn.cosine, rise.sine)), minus(times(turn.sine, rise.sine)), rise.cosine}};
}

math::Mat3x4 aim_matrix(const std::array<math::Vec3, 3>& columns, const math::Vec3& position) {
    math::Mat3x4 made{};
    for (std::size_t column = 0; column < 3; ++column) {
        made.rows[0][column] = columns[column].x;
        made.rows[1][column] = columns[column].y;
        made.rows[2][column] = columns[column].z;
    }
    made.rows[0][3] = position.x;
    made.rows[1][3] = position.y;
    made.rows[2][3] = position.z;
    return made;
}
} // namespace

// A target of which one corner only just touches the weapon's cone, or its reach, is never dropped: the last direction the
// cone admits is found to one raw unit of a turn, one hardpoint stands there and everything else of the target beyond it.
void test_search_aim_keeps_a_touching_target() {
    namespace detail = tactical::detail;
    using UnitCombat = detail::combat_detail::UnitCombat;
    const auto raw = [](const std::int64_t value) { return Fixed::from_raw(value); };
    const auto shifted = [](const math::Vec3& from, const math::Vec3& along, const Fixed length) {
        const auto axis = [&](const Fixed a, const Fixed b) { return math::add(a, math::multiply(b, length).value()).value(); };
        return math::Vec3{axis(from.x, along.x), axis(from.y, along.y), axis(from.z, along.z)};
    };
    const auto offset = [](const math::Vec3& to, const math::Vec3& from) {
        return math::Vec3{math::subtract(to.x, from.x).value(), math::subtract(to.y, from.y).value(), math::subtract(to.z, from.z).value()};
    };
    auto profiles = table();
    auto& weapon = profiles.profiles[0].weapons.front();
    weapon.cone_height = units(360);
    weapon.fire_a = {};
    weapon.has_fire_b = false;
    auto& target_profile = profiles.profiles[3];
    target_profile.target_bones.clear();
    tactical::CombatState state;
    detail::CombatUnit shooter;
    shooter.id = 1;
    shooter.owner = 1;
    shooter.team = 1;
    shooter.profile = &profiles.profiles[0];
    shooter.combat = &state;
    shooter.position = at(120, -340, 15);
    detail::CombatUnit target;
    target.id = 2;
    target.type_id = transport_type;
    target.owner = 2;
    target.team = 2;
    target.profile = &target_profile;
    const auto whole = raw(one);
    const std::array<math::Vec3, 3> upright{math::Vec3{whole, {}, {}}, math::Vec3{{}, whole, {}}, math::Vec3{{}, {}, whole}};
    // The parts as hardpoints 1, 2, ... of a target standing far from all of them, so its own position never helps.
    const auto stage = [&](const std::vector<math::Vec3>& parts, const math::Vec3& position) {
        target.position = position;
        target.transform = aim_matrix(upright, position);
        target_profile.hardpoints.clear();
        for (const auto& part : parts) {
            tactical::TargetHardpoint hardpoint;
            hardpoint.hardpoint = static_cast<std::uint32_t>(target_profile.hardpoints.size() + 1U);
            hardpoint.position = offset(part, position);
            target_profile.hardpoints.push_back(hardpoint);
        }
    };
    struct Answer { bool dropped, same, first; };
    const auto ask = [&] {
        detail::CombatWorld world;
        world.table = &profiles;
        world.units = {shooter, target};
        UnitCombat combat(world, world.units.front());
        const auto scan = combat.aim_scan(weapon, shooter.position);
        const auto& foe = world.units.back();
        tactical::CombatRandom plain_draws(5, 9, 1, 0), scan_draws(5, 9, 1, 0);
        const auto plain = combat.choose_aim(weapon, shooter.position, foe, plain_draws, tactical::RangeMetric::spatial);
        const auto quick = combat.choose_aim(weapon, shooter.position, foe, scan_draws, tactical::RangeMetric::spatial, &scan);
        return Answer{combat.parts_out_of_aim(scan, foe, Fixed{}, tactical::RangeMetric::spatial),
            plain_draws.draws() == scan_draws.draws() && plain.has_value() == quick.has_value()
                && (!plain || (plain->point == quick->point && plain->hardpoint == quick->hardpoint)),
            quick.has_value() && quick->hardpoint == 1U};
    };
    std::size_t touching = 0;
    for (const std::int64_t width : {2, 40, 90, 160, 179, 180, 181, 200, 300}) {
        for (const std::int64_t facing : {0, 1, 5, 11, 16, 23}) {
            for (const bool boned : {false, true}) {
                weapon.range = units(3000);
                weapon.cone_width = units(width);
                if (boned) weapon.fire_axes = aim_axes(raw(one * 5 / 16), raw(one / 64));
                else weapon.fire_axes.reset();
                shooter.transform = aim_matrix(aim_axes(raw(one * facing / 24), raw(one / 100)), shooter.position);
                const auto world_axis = [&](const math::Vec3& local) { return math::transform_vector(shooter.transform, local).value(); };
                const auto ahead = world_axis(boned ? (*weapon.fire_axes)[0] : upright[0]);
                const auto aside = world_axis(boned ? (*weapon.fire_axes)[1] : upright[1]);
                const auto placed = [&](const std::int64_t angle, const std::int64_t distance) {
                    const auto turn = math::sin_cos_turn(raw(angle));
                    return shifted(shifted(shooter.position, ahead, math::multiply(turn.cosine, units(distance)).value()),
                        aside, math::multiply(turn.sine, units(distance)).value());
                };
                detail::CombatWorld world;
                world.table = &profiles;
                world.units = {shooter, target};
                UnitCombat combat(world, world.units.front());
                for (const std::int64_t side : {-1, 1}) {
                    std::int64_t inside = 0, beyond = one * 499 / 1000;
                    while (beyond - inside > 1) {
                        const auto middle = (inside + beyond) / 2;
                        (combat.pointable(weapon, shooter.position, placed(side * middle, 1000)) ? inside : beyond) = middle;
                    }
                    const auto touch = placed(side * inside, 1000);
                    // Further out on the same side, all of it refused by the cone.
                    const auto away = [&](const std::int64_t more, const std::int64_t distance) {
                        return placed(side * (inside + (one / 2 - inside) * more / 10), distance);
                    };
                    stage({touch}, away(9, 2000));
                    const auto point = ask();
                    expect(!point.dropped && point.same && point.first, "a point on the edge of the cone is still aimed at");
                    stage({touch, away(1, 1010), away(2, 1060), away(3, 1020)}, away(9, 2000));
                    const auto corner = ask();
                    expect(!corner.dropped && corner.same, "a target with one corner on the edge of the cone is still tried");
                    expect(corner.first, "and the weapon aims at that corner");
                    // A little further (0.04 degrees) nothing is left in the cone, and the box says so.
                    stage({placed(side * (inside + 2000), 1000)}, away(9, 2000));
                    const auto past = ask();
                    expect(past.dropped && past.same, "a point just past the edge of the cone is dropped");
                    ++touching;
                }
            }
        }
    }
    expect(touching == 9U * 6U * 2U * 2U, "every edge was touched");
    // The reach: the nearest corner exactly at it, then one raw unit beyond.
    weapon.range = units(1000);
    weapon.cone_width = units(160);
    weapon.fire_axes.reset();
    shooter.transform = aim_matrix(upright, shooter.position);
    const auto forward = [&](const std::int64_t distance) { return shifted(shooter.position, upright[0], raw(distance)); };
    stage({forward(1000 * one), forward(1100 * one), forward(1300 * one)}, forward(9000 * one));
    const auto reached = ask();
    expect(!reached.dropped && reached.same && reached.first, "a corner exactly at the reach is still aimed at");
    stage({forward(1000 * one + 1), forward(1100 * one), forward(1300 * one)}, forward(9000 * one));
    const auto short_of = ask();
    expect(short_of.dropped && short_of.same, "one raw unit past the reach the target is dropped");
}

// The aim test of a weapon search with and without the one-box test for the whole target: the same aim point, the same
// hardpoint and the same draws, for every cone width, with turned units and targets near the cone's edges and the reach.
void test_search_aim_matches_every_point_test() {
    namespace detail = tactical::detail;
    using UnitCombat = detail::combat_detail::UnitCombat;
    tactical::CombatRandom random(20261223, 1, 1, 0);
    const auto between = [&](const std::int64_t low, const std::int64_t high) {
        return low + static_cast<std::int64_t>(random.uniform(0, static_cast<std::uint32_t>(high - low)));
    };
    const auto raw = [](const std::int64_t value) { return Fixed::from_raw(value); };
    // Thousandths of a unit, so that points fall between whole units.
    const auto spread = [&](const std::int64_t extent) { return raw(between(-extent * 1000, extent * 1000) * one / 1000); };
    std::size_t skipped = 0, found = 0, missed = 0;
    bool same = true, sound = true, drawn = true;
    for (int round = 0; round < 6000; ++round) {
        auto profiles = table();
        if (round % 5 == 0) {
            // R-11: a parent with an object projectile aims at bones and hardpoints with the target's radius added.
            tactical::WeaponProfile own;
            own.shot.emplace();
            profiles.profiles[0].weapons.push_back(own);
        }
        auto& weapon = profiles.profiles[0].weapons.front();
        weapon.range = units(between(50, 3000));
        weapon.cone_width = units(round % 7 == 0 ? between(0, 3) : between(1, 400));
        weapon.cone_height = units(between(20, 360));
        if (round % 3 != 0) weapon.fire_axes = aim_axes(raw(between(-one / 2, one / 2)), raw(between(-one / 8, one / 8)));
        else weapon.fire_axes.reset();
        weapon.fire_a = {spread(200), spread(200), spread(50)};
        auto& target_profile = profiles.profiles[3];
        const std::int64_t extent = round % 4 == 0 ? 0 : round % 4 == 1 ? 20 : 600;
        const auto part = [&] { return math::Vec3{spread(extent), spread(extent), spread(extent / 2)}; };
        target_profile.target_bones.clear();
        target_profile.hardpoints.clear();
        for (auto bones = between(0, 2); bones > 0; --bones) target_profile.target_bones.push_back(part());
        for (auto parts = between(0, 8); parts > 0; --parts) {
            tactical::TargetHardpoint hardpoint;
            hardpoint.hardpoint = static_cast<std::uint32_t>(parts);
            hardpoint.position = part();
            target_profile.hardpoints.push_back(hardpoint);
        }
        tactical::CombatState state;
        detail::CombatWorld world;
        world.table = &profiles;
        detail::CombatUnit shooter;
        shooter.id = 1;
        shooter.owner = 1;
        shooter.team = 1;
        shooter.profile = &profiles.profiles[0];
        shooter.combat = &state;
        shooter.position = {spread(4000), spread(4000), spread(300)};
        shooter.transform = aim_matrix(aim_axes(raw(between(-one / 2, one / 2)), raw(between(-one / 16, one / 16))), shooter.position);
        detail::CombatUnit target;
        target.id = 2;
        target.type_id = transport_type;
        target.owner = 2;
        target.team = 2;
        target.profile = &target_profile;
        const auto reach = weapon.range.raw() / one + 60;
        target.position = {math::add(shooter.position.x, spread(reach)).value(), math::add(shooter.position.y, spread(reach)).value(),
            math::add(shooter.position.z, spread(300)).value()};
        target.transform = aim_matrix(aim_axes(raw(between(-one / 2, one / 2)), raw(between(-one / 16, one / 16))), target.position);
        target.formation_footprint = tactical::TargetFootprint{transport_type, units(between(0, 100)), {}, {}, {}, {}};
        world.units = {shooter, target};
        UnitCombat combat(world, world.units.front());
        const auto& foe = world.units.back();
        const auto midpoint = math::transform_point(shooter.transform, weapon.fire_a).value();
        const auto scan = combat.aim_scan(weapon, midpoint);
        const tactical::CombatRandom start(77, static_cast<std::uint64_t>(round), 1, 0);
        auto plain_draws = start, scan_draws = start;
        const auto plain = combat.choose_aim(weapon, midpoint, foe, plain_draws, tactical::RangeMetric::spatial);
        const auto quick = combat.choose_aim(weapon, midpoint, foe, scan_draws, tactical::RangeMetric::spatial, &scan);
        same = same && plain.has_value() == quick.has_value()
            && (!plain || (plain->point == quick->point && plain->hardpoint == quick->hardpoint));
        drawn = drawn && plain_draws.draws() == scan_draws.draws();
        ++(plain ? found : missed);
        if (!combat.parts_out_of_aim(scan, foe, target.formation_footprint->radius, tactical::RangeMetric::spatial)) continue;
        ++skipped;
        const auto outside = [&](const math::Vec3& local) {
            const auto point = math::transform_point(foe.transform, local).value();
            const auto distance = scan.parent_projectile
                ? math::add(scan.reach, target.formation_footprint->radius).value() : scan.reach;
            return !tactical::within_range(midpoint, point, distance, tactical::RangeMetric::spatial)
                || !combat.pointable(weapon, midpoint, point);
        };
        sound = sound && std::all_of(target_profile.target_bones.begin(), target_profile.target_bones.end(), outside)
            && std::all_of(target_profile.hardpoints.begin(), target_profile.hardpoints.end(),
                [&](const tactical::TargetHardpoint& hardpoint) { return outside(hardpoint.position); });
    }
    expect(sound, "a target the box test drops has no point in reach and in the cone");
    expect(same, "the search aims at the point the test of every point gives");
    expect(drawn, "the search draws as often as the test of every point");
    expect(found > 500 && missed > 2000, "the fixture aims and misses");
    expect(skipped * 10 > missed * 6, "the box test answers for most of the targets that cannot be aimed at");
}

void test_noncollidable_opportunity_target() {
    // R-08 / WHZ-51: exercise the production candidate predicate directly.
    // Collision permission and hostile ownership are independent requirements.
    {
        auto profiles = table();
        const auto staged = setup({unit(1, shooter_type, 1, at(0, 0)),
            unit(2, transport_type, 2, at(300, 0))});
        std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
        tactical::CombatState state;
        tactical::detail::CombatWorld world;
        world.players = staged.players;
        world.relationships = relationships;
        world.table = &profiles;
        tactical::detail::CombatUnit shooter;
        shooter.id = 1;
        shooter.owner = 1;
        shooter.team = 1;
        shooter.profile = &profiles.profiles[0];
        shooter.combat = &state;
        tactical::detail::CombatUnit pad;
        pad.id = 2;
        pad.type_id = transport_type;
        pad.owner = 2;
        pad.team = 2;
        pad.position = at(300, 0);
        pad.visible_to = 1;
        pad.profile = &profiles.profiles[3];
        world.units = {shooter, pad};
        world.index = tactical::SpaceIndex::build(std::array{
            tactical::SpaceBody{pad.id, pad.owner, pad.position}}).value();
        tactical::detail::combat_detail::UnitCombat combat(world, world.units.front());
        tactical::CombatRandom random(12345, 16, 1, 0);
        tactical::detail::combat_detail::UnitCombat::Opportunity opportunity(combat, 0, random);
        for (const bool neutral : {false, true}) {
            relationships[1].neutral = neutral;
            for (const bool collidable : {false, true}) {
                profiles.profiles[3].living_projectile_collision = collidable;
                const auto candidates = opportunity.candidates(1);
                expect(candidates.size() == 1, "pad predicate: one visible in-range candidate");
                if (candidates.size() != 1) continue;
                const auto candidate = opportunity.candidate(candidates.front());
                expect(candidate.suitable == !neutral, "WHZ-51: neutral ownership rejects suitability");
                expect(candidate.eligible == collidable, "R-08: collision permission gates eligibility");
                expect((candidate.suitable && candidate.eligible) == (!neutral && collidable),
                    "R-08 / WHZ-51: only a hostile collidable pad passes both predicates");
            }
        }
    }
    auto profiles = table();
    auto& pad = profiles.profiles[3];
    pad.living_projectile_collision = false;
    // The visible, in-cone pad has terminal priority 1.0; the bomber has 2.0.
    // R-08 must reject the pad before R-09 can prefer or retain it.
    auto value = session(setup({unit(1, shooter_type, 1, at(0, 0)),
        unit(2, transport_type, 2, at(300, 0)), unit(3, bomber_type, 2, at(400, 0))}), profiles);
    const auto events = run(value, 150);
    expect(std::any_of(events.begin(), events.end(), [](const Shot& shot) {
        return shot.kind == tactical::CombatEventKind::weapon_fired && shot.shooter == 1 && shot.target == 3;
    }), "R-08: a noncollidable best-priority pad does not starve a valid enemy");
    expect(std::none_of(events.begin(), events.end(), [](const Shot& shot) { return shot.target == 2; }),
        "R-08: a noncollidable pad is neither acquired nor fired at");
    expect(opportunity_target(value, 1) == 3, "R-08: the valid enemy remains the opportunity target");
    auto only_pad = session(setup({unit(1, shooter_type, 1, at(0, 0)),
        unit(2, transport_type, 2, at(300, 0))}), profiles);
    expect(run(only_pad, 150).empty() && opportunity_target(only_pad, 1) == 0,
        "R-08: without a collidable enemy the weapon remains idle");
    // A Buzz_Droids-like type is collidable but explicitly not a valid target.
    pad.living_projectile_collision = true;
    pad.valid_target = false;
    std::vector<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto invalid = session(setup({unit(1, shooter_type, 1, at(0, 0)),
            unit(2, transport_type, 2, at(300, 0)), unit(3, bomber_type, 2, at(400, 0))}), profiles);
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        bool valid_fired = false;
        bool invalid_fired = false;
        for (int tick = 0; tick < 150; ++tick) {
            auto stepped = invalid.step(executor);
            expect(static_cast<bool>(stepped), "R-08: valid-type admission step succeeds");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
            for (const auto& event : stepped.value().snapshot->combat_events()) {
                if (event.shooter != 1) continue;
                invalid_fired = invalid_fired || event.target == 2;
                valid_fired = valid_fired || (event.target == 3 && event.kind == tactical::CombatEventKind::weapon_fired);
            }
        }
        expect(!invalid_fired && valid_fired && opportunity_target(invalid, 1) == 3,
            "R-08: a hardpoint rejects an invalid terminal-priority type and keeps the valid enemy");
        if (workers == 1) reference = hashes;
        else expect(hashes == reference, "R-08: valid-type admission equals every tick on 1/2/4/8 workers");
    }
}

void test_restrictions_and_fog() {
    auto restricted = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(300, 20), true),
                                  unit(3, bomber_type, 2, at(420, -30), true)}),
        table(bomber_bit));
    const auto events = run(restricted, 150);
    expect(!events.empty() && std::all_of(events.begin(), events.end(), [](const Shot& shot) { return shot.target == 2; }),
        "Fire_Category_Restrictions: the bomber is never fired at");
    auto fogged = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(420, 0), true)}),
        table(), 100);
    expect(run(fogged, 150).empty(), "a fogged enemy is not a target (R-08)");
    auto behind = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-300, 0), true)}));
    expect(run(behind, 150).empty(), "a fixed hardpoint does not fire outside its cone");
}


} // namespace combat_test_support
